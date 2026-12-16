module;

// OpenXR + Vulkan binding. vulkan_core.h must precede openxr_platform.h so the
// XrGraphicsBindingVulkanKHR / XrSwapchainImageVulkanKHR structs see the Vk* types.
#include <vulkan/vulkan_core.h>
#define XR_USE_GRAPHICS_API_VULKAN
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

export module RendererVK:OpenXRSession;

import Core;
import Core.glm;
import Core.VrSession;
import :VK;
#ifndef _MSC_VER
import :Device;   // Linux: InitSeg.h's order as imports - the XR session goes before the device and the instance
import :Instance;
#endif

// OpenXR session (Globals::openXR). Owns the XrInstance, system, session, reference space and a single arraySize=2
// swapchain (multiview). Instance and Device query it for the runtime's required Vulkan extensions and physical device.
export class OpenXRSession final : public IVrSession
{
public:
    OpenXRSession() {}
    ~OpenXRSession() { destroy(); }
    OpenXRSession(const OpenXRSession&) = delete;

    // Phase 1: XrInstance + system and graphics requirements. Must run BEFORE the Vulkan instance/device.
    // Returns false if no runtime/HMD is available.
    bool initInstanceAndSystem();

    // Vulkan instance/device creation inputs the runtime dictates. Valid after initInstanceAndSystem().
    oc::vector<oc::string> getRequiredVulkanInstanceExtensions() const;
    oc::vector<oc::string> getRequiredVulkanDeviceExtensions() const;
    vk::PhysicalDevice getVulkanGraphicsDevice(vk::Instance vkInstance) const;

    // Phase 2: create the XrSession bound to the (already created) Vulkan device, plus the reference
    // space and the stereo swapchain. Must run AFTER the Vulkan device exists.
    bool createSession(vk::Instance vkInstance, vk::PhysicalDevice vkPhysicalDevice, vk::Device vkDevice,
        uint32 graphicsQueueFamily, uint32 graphicsQueueIndex);

    // Pump the OpenXR event queue and advance the session state machine. Call once per frame.
    void pollEvents();

    // Per-frame: wait, begin the XR frame, locate the head and eye poses. Returns true if begun (then endFrame must balance it).
    bool beginFrame();
    // World-space head view for the mono camera: T(playSpacePos) * R(baseOrientation) * headLocal. Valid after beginFrame().
    void getHeadView(const glm::vec3& playSpacePos, const glm::quat& baseOrientation, glm::mat4& outViewMatrix, glm::vec3& outPosition) const;
    // Per-eye world view matrix + position (eye 0 = left, 1 = right), same play-space base.
    void getEyeView(uint32 eye, const glm::vec3& playSpacePos, const glm::quat& baseOrientation, glm::mat4& outViewMatrix, glm::vec3& outPosition) const;
    // Per-eye asymmetric projection from the runtime's FOV, built like glm::perspective. Valid after beginFrame().
    glm::mat4 getEyeProjection(uint32 eye, float nearZ, float farZ) const;
    // Head-centred projection covering both eyes (the VR centre view). Valid after beginFrame().
    glm::mat4 getCombinedProjection(float nearZ, float farZ) const;
    // Blit the per-eye images into the eye swapchains and submit. Null sources submit an empty frame (keeps begin/end balanced).
    void endFrame(vk::Image leftSource, vk::Image rightSource, vk::Extent2D sourceExtent, vk::ImageLayout sourceLayout);

    // True once the XR instance and system are up (VR active).
    bool isEnabled() const { return m_enabled; }
    bool isSessionRunning() const { return m_sessionRunning; }
    bool exitRequested() const { return m_exitRequested; }
    // True when the app space is STAGE (floor-centred); false = LOCAL fallback.
    bool isStageSpace() const { return m_appSpaceIsStage; }

    // IVrSession (Core): opaque handles for the decoupled Input lib to build its own controller action set,
    // bridged via main.cpp. Pointer handles round-trip cleanly through void*. Null when VR is inactive.
    void* xrInstance() const override { return m_instance; }
    void* xrSession() const override { return m_session; }
    void* xrReferenceSpace() const override { return m_space; }
    int64 predictedDisplayTime() const override { return (int64)m_predictedDisplayTime; }

    void destroy();

private:

    bool loadKhrFunctions();
    int64_t selectSwapchainFormat() const;

    static constexpr uint32 VIEW_COUNT = 2; // PRIMARY_STEREO

    XrInstance m_instance = XR_NULL_HANDLE;
    XrSystemId m_systemId = XR_NULL_SYSTEM_ID;
    XrSession m_session = XR_NULL_HANDLE;
    XrSpace m_space = XR_NULL_HANDLE;      // app/world reference space (STAGE if available, else LOCAL)
    XrSpace m_viewSpace = XR_NULL_HANDLE;  // VIEW reference space (head pose)
    bool m_appSpaceIsStage = false;

    // Per-frame state produced by beginFrame() and consumed by getHeadView()/endFrame().
    XrView m_views[VIEW_COUNT] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } };
    XrPosef m_headPose{};
    bool m_headPoseValid = false;
    XrTime m_predictedDisplayTime = 0;
    bool m_frameActive = false;
    bool m_shouldRender = false;

    // One swapchain per eye (arraySize=1): the SteamVR Vulkan runtime rejects array swapchains. Each layer of the
    // 2-layer target is copied into its eye swapchain before submit.
    XrSwapchain m_swapchains[VIEW_COUNT] = { XR_NULL_HANDLE, XR_NULL_HANDLE };
    oc::vector<XrSwapchainImageVulkanKHR> m_swapchainImages[VIEW_COUNT];
    XrViewConfigurationView m_viewConfig{ XR_TYPE_VIEW_CONFIGURATION_VIEW };
    int64_t m_swapchainFormat = 0;

    XrSessionState m_sessionState = XR_SESSION_STATE_UNKNOWN;
    bool m_enabled = false;       // XR instance + system created (VR active)
    bool m_sessionRunning = false;
    bool m_exitRequested = false;
    uint32 m_frameCounter = 0;

    // Cached Vulkan handles (owned elsewhere).
    VkDevice m_vkDevice = VK_NULL_HANDLE;
    VkQueue m_vkQueue = VK_NULL_HANDLE;
    VkCommandPool m_vkCommandPool = VK_NULL_HANDLE;
    VkCommandBuffer m_clearCommandBuffer = VK_NULL_HANDLE; // M1 clear-frame scratch buffer
    uint32 m_graphicsQueueFamily = 0;

    PFN_xrGetVulkanInstanceExtensionsKHR m_pfnGetVulkanInstanceExtensions = nullptr;
    PFN_xrGetVulkanDeviceExtensionsKHR m_pfnGetVulkanDeviceExtensions = nullptr;
    PFN_xrGetVulkanGraphicsDeviceKHR m_pfnGetVulkanGraphicsDevice = nullptr;
    PFN_xrGetVulkanGraphicsRequirementsKHR m_pfnGetVulkanGraphicsRequirements = nullptr;
};

export namespace Globals
{
    // Global init order: after the Vulkan device (XCU2) so its teardown runs before the device is destroyed.
OC_INIT_SEG(OC_SEG_VK_RENDERER)
    OpenXRSession openXR;
}
