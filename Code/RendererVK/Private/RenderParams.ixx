export module RendererVK:RenderParams;

import Core;
import Core.glm;

// Pushed parameter blocks that are not settings: OceanParams and the GPU allocation report types.

// Ocean inputs (OceanSimulationPipeline + water shading), built each frame by Procedural::OceanGenerator (Renderer::setOceanParams).
export struct OceanParams
{
    bool enabled = false;       // gates the per-frame FFT simulation + ocean draw

    // TMA spectrum (JONSWAP x Kitaigorodskii depth attenuation, Hasselmann spreading). Finite-depth dispersion.
    glm::vec2 windDirection = glm::normalize(glm::vec2(0.8f, 0.35f)); // dominant wave travel direction (XZ)
    float windSpeed   = 10.5f;  // U10 wind speed (m/s)
    float fetchKm     = 300.0f; // fetch (km)
    float depth       = 100.0f; // ocean depth D (m)
    float horizonLevelOffset = -0.5f; // vertical shift (m) of the horizon band only (it is exempt from the land cull)
    float amplitude   = 1.0f;   // artistic scale on the spectrum amplitude (1 = physical)
    float choppiness  = 1.25f;  // horizontal displacement lambda (0 = heightfield only)
    float normalStrength = 1.0f; // artistic scale on the shading slopes
    glm::vec3 cascadeSizes = glm::vec3(1536.0f, 188.0f, 25.0f); // FFT patch sizes (m). Scale them as a SET.
    float seaLevel    = 0.0f;   // world Y of the calm water plane
    float detailBias  = 0.0f;   // displacement mip bias (negative = finer)

    // Optics: Beer-Lambert extinction (1/m) of the refraction, and the in-scattered albedo.
    glm::vec3 absorption   = glm::vec3(0.42f, 0.085f, 0.04f);
    glm::vec3 scatterColor = glm::vec3(0.012f, 0.08f, 0.085f);
    float scatterStrength  = 1.0f;
    float roughness        = 0.07f; // perceptual micro-roughness (widens the sun glint)
    float glintFilter      = 0.5f;  // 1 = full variance widening, 0 = none (raw sharp GGX)
    // Capillary slope variance below the finest cascade's Nyquist. Added to alpha^2; not scaled by glintFilter.
    float microRoughness   = 0.008f;
    // Soft limit on the shading slope (ocean_wave.inc.glsl). 0 = no limit.
    float crestSlopeLimit  = 0.0f;
    // Sub-band detail (oceanDetailSlope): the finest cascade's gradient re-sampled, added to the shading slope only.
    float detailStrength   = 0.35f; // 0 = off
    float detailScale      = 0.18f; // fraction of the finest cascade's patch size (smaller = finer)
    float detailFadeDist   = 60.0f; // m from the camera (a world metre: scaled); >= 5 model metres
    float detailRotation   = 0.9f;  // radians; keeps the borrowed field off the parent's crest lines
    // Crest subsurface scattering (the wave march's water path).
    float sssStrength      = 4.0f;   // scale on the scatter colour
    float sssPower         = 1.0f;
    float undersideTransmission = 1.0f; // scale on the sky seen through Snell's window from below
    bool  hitLighting      = false; // grid lights at refraction/reflection hits (OCEAN_HIT_LIGHTS; reloads the pipeline)
    bool  rtReflections    = true;  // RT mirror of the scene on the top side (OCEAN_RT_REFLECTIONS)
    int   debugMode        = 0;     // OCEAN_DEBUG_MODE shader variant; 0 = off
    // Foam: oceanInstantFoam draws the crest foam and injects the world-space foam field.
    glm::vec3 foamColor    = glm::vec3(0.88f, 0.92f, 0.94f);
    float foamBias         = 0.6f;  // fold threshold: Jacobian below this is folding (foaming)
    float foamBreakAccel   = 0.25f; // breaking threshold (fraction of g): what makes large waves foam
    float foamSoftness     = 0.5f;  // edge width of both thresholds (small = crisp crest lines)
    float bubbleDepth      = 3.0f;  // m under the surface of the bubble cloud (deeper = darker)
    float bubbleBrightness = 1.0f;  // the cloud's albedo, x foam color
    float bubbleBlur       = 4.0f;  // m (world): the cloud reads the foam field this blurred
    // World-space foam field (ocean_foam.cs.glsl): surface foam sticks where it formed and drifts downwind.
    float foamSurfaceDecay    = 0.995f; // foam amount retention per frame
    float foamSurfaceStrength = 1.0f;   // display scale on the stuck foam (0 = only crest foam)
    float foamTexel        = 0.5f;  // level 0 texel (m, world); level l = x 4^l
    // The stuck foam's coverage (oceanStuckFoamCoverage): a threshold on its density amount / Jacobian.
    float foamThreshold    = 0.5f;  // density where the foam turns on
    float foamEdge         = 0.06f; // threshold half-width: smaller = crisper foam edges
    float foamFineWaves    = 0.25f; // 0..1: the finest cascade's share in the Jacobian the foam reads
    float foamDetail       = 1.5f;  // scale on the sub-band detail slope in the foam's lighting normal
    float foamDriftSpeed   = 0.3f;  // m/s (world) along the swell's travel: the wind drift of the surface
    float foamFlatten      = 0.6f;  // 0..1: the foam's Lambert normal eased toward up
    bool  cameraUnderwater = false; // per frame, from the CPU mirror: the camera is below the live surface.

    // Shore interaction: the baked terrain-data cascades give the water its depth (Procedural/Ocean.md).
    float shoalScale     = 0.005f; // approach band depth as a fraction of the mid cascade's patch size
    // Horizon depth: the waves and the surf band assume at least horizonDepth of water past horizonDepthRange (0 range = off).
    float horizonDepth      = 30.0f;
    float horizonDepthRange = 1500.0f;
    // Rate of the spectrum's clock relative to the frame clock (OceanGenerator sets sqrt(world scale)).
    float timeScale = 1.0f;
    // Ocean world scale (1 = the model sea). The spray and the ocean-bound fog read it.
    float worldScale = 1.0f;
    float shoreFoamDepth = 8.0f;  // water-column height (m) below which the waterline churns white; 0 = off
    float shoreFoamMax   = 0.75f; // surf band opacity cap: shore foam coverage never exceeds this, so the
                                  // refracted bottom stays visible through the lace (whitecaps unaffected)
    float swashAmp       = 0.5f;  // swash run-up: scale on the un-shoaled wave height riding through the
                                  // waterline and up the beach (waves crash and flow over; 0 = hard cutoff)
    float shoreFoamBias  = -0.33f;  // shifts the surf fold threshold: negative = sparser lace / more
                                  // transparent shore waves, positive = denser churn
    float swashFlow      = 0.33f;  // backflow: scale on the raw horizontal chop riding the swash weight -
                                  // the tongue visibly flows back seaward as the wave recedes (0 = off)
    float cullMargin     = 1.0f;  // land cull: clipmap triangles whose whole footprint is buried deeper
                                  // than this under the local water level are VS-culled (0 = off). Inside
                                  // the NEAR terrain-data cascade only (the far one is not the drawn mesh)

    // Ray tracing budget (ocean.fs.glsl traces the scene TLAS per pixel for refraction + reflection).
    float rtRefractionRange = 35.0f;  // max refracted-ray length (m): how far underwater geometry stays
                                       // visible through the surface
    float rtReflectionRange = 3000.0f; // max mirror-ray length (m): how distant scenery still reflects
    float rtReflectionMaxRough = 0.25f; // filtered roughness above which the mirror ray is skipped (the blurred sky stands in)
    float rtReflectionFog = 0.2f; // fog on mirror rays: 1 = the reflected source's own fog, 0 = off
    float rtRayCutoffDist = 0.0f; // camera distance (m) beyond which no scene rays are traced; 0 = unlimited
};

// One live GPU allocation, as Renderer::forEachGpuAllocation reports it (the Memory panel's VRAM view).
export struct GpuAllocationInfo
{
    const char* name = nullptr; // the debug name (or nullptr), VMA's own copy: valid only inside the visit
    uint64 bytes = 0;           // the allocation (alignment included)
    uint64 blockBytes = 0;      // the VkDeviceMemory it lives in (== bytes when dedicated)
    uint64 usage = 0;           // VkImageUsageFlags, or the buffer's VkBufferUsageFlags2
    uint64 bufferSize = 0;      // buffer: the requested size
    uint32 memoryFlags = 0;     // VkMemoryPropertyFlags of its memory type
    uint32 format = 0;          // image: VkFormat
    uint32 width = 0, height = 0, depth = 0; // image extent
    uint16 mips = 0, layers = 0;
    uint8 samples = 0;
    bool image = false;
    bool deviceLocal = false;   // in a DEVICE_LOCAL heap (VRAM, ReBAR included)
    bool dedicated = false;     // its own VkDeviceMemory, not a VMA block
    bool mapped = false;
};

// Renderer::gpuEnumName: which Vulkan enum / flag set a GpuAllocationInfo value is.
export enum class GpuEnum : uint8 { Format, ImageUsage, BufferUsage, MemoryProperties };

