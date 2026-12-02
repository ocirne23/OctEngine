module RendererVK;

import Core;
import Core.glm;
import File;
import :Device;
import :Allocator;
import :CommandBuffer;
import :GIProbePipeline;
import :SmokePipeline;

namespace
{
    constexpr vk::Format DENSITY_FORMAT = vk::Format::eR16Sfloat;
    // Mips 0..3: down to one texel per brick. Every one is an exact 2x2x2 mean (a box is whole bricks, and it lies on
    // whole bricks in its toroidal texture).
    constexpr uint32 MIP_LEVELS = 4;
    static_assert((1u << (MIP_LEVELS - 1)) == RendererVKLayout::SMOKE_BRICK_CELLS);
    // The clouds' half-res layout. Color: rgb = in-scatter, a = transmittance. Depth: log2 distances (first hit, weighted,
    // limit) + steps.
    constexpr vk::Format MARCH_FORMAT = vk::Format::eR16G16B16A16Sfloat;

    constexpr vk::Format VELOCITY_FORMAT = vk::Format::eR16G16B16A16Sfloat;
    struct SimPC // smoke_sim.cs.glsl
    {
        uint64 params; // RendererVKLayout::SmokeSimParams of the cascade
        float pressureKeep = 1.0f; // pass 3: the share of the pressure it reads that counts (the first iteration: the last step's)
        float _pad = 0.0f;
    };
    struct GroundPC // smoke_ground.cs.glsl
    {
        glm::vec4 box; // xyz = the box's min corner, w = the cell size
        glm::uvec2 size;
    };
    constexpr float NO_GROUND = -60000.0f; // smoke_ground.cs.glsl SMOKE_NO_GROUND
    struct ShadowPC // smoke_shadow.cs.glsl
    {
        glm::vec4 origin; // w = the cascade
        glm::vec4 axisX;  // xyz = one texel, w = the texel size
        glm::vec4 axisY;
        glm::vec4 axisZ;  // xyz = unit, w = the slice length
    };
    struct GroundFogPC // ground_fog_sim.cs.glsl
    {
        glm::ivec4 origins[SmokePipeline::GROUND_FOG_CASCADES]; // xy = this step's, zw = the last step's
        glm::vec4 flow;  // cascade 0's texel, dt, "Flow"
        glm::vec4 rates; // the formation this step, the thickness kept this step, the max thickness, the regional weight
        float rest;      // the thickness at rest
        float isNew;     // > 0.5: a new map
        float relief;    // "Relief" (m)
        float gate;      // "Formation gate" (0..1)
    };
    // smoke_march.cs.glsl and cloud_temporal.cs.glsl SMOKE_TEMPORAL: what sizes the dispatch. The march's and the temporal
    // pass's tweaks ride the frame UBO (u_smoke_*), so a lock bakes them.
    struct ViewPC
    {
        uint32 viewIndex;
        uint32 width;
        uint32 height;
    };

    auto imgInfoGeneral(vk::ImageView view) { return vk::DescriptorImageInfo{ .imageView = view, .imageLayout = vk::ImageLayout::eGeneral }; }
    auto sampledGeneral(vk::Sampler s, vk::ImageView v) { return vk::DescriptorImageInfo{ .sampler = s, .imageView = v, .imageLayout = vk::ImageLayout::eGeneral }; }
    auto sampledDepth(vk::Sampler s, vk::ImageView v) { return vk::DescriptorImageInfo{ .sampler = s, .imageView = v, .imageLayout = SCENE_DEPTH_SAMPLED_LAYOUT }; }

    vk::DescriptorSetLayoutBinding binding(uint32 idx, vk::DescriptorType type, vk::ShaderStageFlags stages = vk::ShaderStageFlagBits::eCompute, uint32 count = 1)
    {
        return vk::DescriptorSetLayoutBinding{ .binding = idx, .descriptorType = type, .descriptorCount = count, .stageFlags = stages };
    }

    vk::Sampler createSampler(vk::SamplerAddressMode addressMode, float maxLod, const char* debugName)
    {
        vk::SamplerCreateInfo info{
            .magFilter = vk::Filter::eLinear,
            .minFilter = vk::Filter::eLinear,
            .mipmapMode = vk::SamplerMipmapMode::eLinear,
            .addressModeU = addressMode,
            .addressModeV = addressMode,
            .addressModeW = addressMode,
            .anisotropyEnable = vk::False,
            .minLod = 0.0f,
            .maxLod = maxLod,
            .unnormalizedCoordinates = vk::False,
        };
        auto result = Globals::device.getDevice().createSampler(info);
        assert(result.result == vk::Result::eSuccess);
        Globals::device.setDebugName(result.value, debugName);
        return result.value;
    }
}

void SmokePipeline::buildSimLayout(ComputePipelineLayout& layout, uint32 pass)
{
    layout.computeShaderDebugFilePath = "Shaders/Sky/smoke_sim.cs.glsl";
    layout.computeShaderText = FileSystem::readFileStr(layout.computeShaderDebugFilePath);
    layout.defines.push_back({ "SIM_PASS", oc::format("{}", pass) });
    auto& b = layout.descriptorSetLayoutBindings;
    b.push_back(binding(0, vk::DescriptorType::eCombinedImageSampler));
    b.push_back(binding(1, vk::DescriptorType::eCombinedImageSampler));
    b.push_back(binding(2, vk::DescriptorType::eStorageImage));
    b.push_back(binding(3, vk::DescriptorType::eCombinedImageSampler)); // the ground map
    b.push_back(binding(4, vk::DescriptorType::eCombinedImageSampler)); // the third input
    b.push_back(binding(5, vk::DescriptorType::eCombinedImageSampler)); // the coarser cascade's velocity
    b.push_back(binding(6, vk::DescriptorType::eCombinedImageSampler)); // the coarser cascade's density
    b.push_back(binding(7, vk::DescriptorType::eStorageImage));         // the second output (the scroll, the restriction)
    b.push_back(binding(8, vk::DescriptorType::eStorageImage));         // the third output (the scroll)
    layout.pushConstantRanges.push_back(vk::PushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eCompute, .offset = 0, .size = sizeof(SimPC) });
}

void SmokePipeline::buildGroundLayout(ComputePipelineLayout& layout)
{
    layout.computeShaderDebugFilePath = "Shaders/Sky/smoke_ground.cs.glsl";
    layout.computeShaderText = FileSystem::readFileStr(layout.computeShaderDebugFilePath);
    auto& b = layout.descriptorSetLayoutBindings;
    b.push_back(binding(0, vk::DescriptorType::eUniformBuffer));
    b.push_back(binding(1, vk::DescriptorType::eCombinedImageSampler)); // the terrain-data cascades
    b.push_back(binding(2, vk::DescriptorType::eStorageImage));         // the ground map
    b.push_back(binding(3, vk::DescriptorType::eCombinedImageSampler)); // the ground fog's thickness map
    layout.pushConstantRanges.push_back(vk::PushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eCompute, .offset = 0, .size = sizeof(GroundPC) });
}

void SmokePipeline::buildShadowLayout(ComputePipelineLayout& layout)
{
    layout.computeShaderDebugFilePath = "Shaders/Sky/smoke_shadow.cs.glsl";
    layout.computeShaderText = FileSystem::readFileStr(layout.computeShaderDebugFilePath);
    layout.defines.push_back({ "MAX_SMOKE_VOLUMES", oc::format("{}", RendererVKLayout::MAX_SMOKE_VOLUMES) });
    layout.defines.push_back({ "SHADOW_SLICES", oc::format("{}", SHADOW_SLICES) });
    auto& b = layout.descriptorSetLayoutBindings;
    b.push_back(binding(0, vk::DescriptorType::eUniformBuffer));
    b.push_back(binding(1, vk::DescriptorType::eStorageBuffer)); // the table
    b.push_back(binding(2, vk::DescriptorType::eCombinedImageSampler, vk::ShaderStageFlagBits::eCompute, RendererVKLayout::MAX_SMOKE_VOLUMES));
    b.push_back(binding(3, vk::DescriptorType::eStorageImage));         // the volume (both cascades)
    b.push_back(binding(4, vk::DescriptorType::eCombinedImageSampler)); // the terrain-data cascades
    b.push_back(binding(5, vk::DescriptorType::eCombinedImageSampler)); // the ground fog's thickness map
    layout.pushConstantRanges.push_back(vk::PushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eCompute, .offset = 0, .size = sizeof(ShadowPC) });
}

void SmokePipeline::buildGroundFogLayout(ComputePipelineLayout& layout)
{
    layout.computeShaderDebugFilePath = "Shaders/Sky/ground_fog_sim.cs.glsl";
    layout.computeShaderText = FileSystem::readFileStr(layout.computeShaderDebugFilePath);
    layout.defines.push_back({ "GROUND_FOG_CASCADES", oc::format("{}", GROUND_FOG_CASCADES) });
    layout.defines.push_back({ "GROUND_FOG_RESOLUTION", oc::format("{}", GROUND_FOG_RESOLUTION) });
    auto& b = layout.descriptorSetLayoutBindings;
    b.push_back(binding(0, vk::DescriptorType::eUniformBuffer));
    b.push_back(binding(1, vk::DescriptorType::eCombinedImageSampler)); // the terrain-data cascades
    b.push_back(binding(2, vk::DescriptorType::eCombinedImageSampler)); // the last step's map
    b.push_back(binding(3, vk::DescriptorType::eStorageImage));         // this step's map
    layout.pushConstantRanges.push_back(vk::PushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eCompute, .offset = 0, .size = sizeof(GroundFogPC) });
}

void SmokePipeline::buildMarchLayout(ComputePipelineLayout& layout)
{
    layout.computeShaderDebugFilePath = "Shaders/Sky/smoke_march.cs.glsl";
    layout.computeShaderText = FileSystem::readFileStr(layout.computeShaderDebugFilePath);
    layout.defines.push_back({ "MAX_SMOKE_VOLUMES", oc::format("{}", RendererVKLayout::MAX_SMOKE_VOLUMES) });
    auto& b = layout.descriptorSetLayoutBindings;
    b.push_back(binding(0, vk::DescriptorType::eUniformBuffer));
    b.push_back(binding(1, vk::DescriptorType::eCombinedImageSampler)); // scene depth
    b.push_back(binding(2, vk::DescriptorType::eStorageImage));         // out color
    b.push_back(binding(3, vk::DescriptorType::eStorageImage));         // out depth
    b.push_back(binding(4, vk::DescriptorType::eStorageBuffer));        // the table
    b.push_back(binding(5, vk::DescriptorType::eCombinedImageSampler, vk::ShaderStageFlagBits::eCompute, RendererVKLayout::MAX_SMOKE_VOLUMES));
    b.push_back(binding(6, vk::DescriptorType::eCombinedImageSampler)); // the cloud shadow map
    b.push_back(binding(7, vk::DescriptorType::eCombinedImageSampler)); // the sun optical-depth volume
    for (uint32 i = 8; i <= 10; ++i)                                    // the local lights: the infos, the grids, the grid table
        b.push_back(binding(i, vk::DescriptorType::eStorageBuffer));
    b.push_back(binding(11, vk::DescriptorType::eCombinedImageSampler)); // the terrain-data cascades
    b.push_back(binding(12, vk::DescriptorType::eCombinedImageSampler)); // the ground fog's thickness map
    b.push_back(binding(13, vk::DescriptorType::eStorageBuffer));        // the GI probes + the sky SH: the ambient light
    b.push_back(GiVolumeDescriptors::layoutBinding(14, vk::ShaderStageFlagBits::eCompute)); // the GI irradiance volume (volume mode)
    layout.pushConstantRanges.push_back(vk::PushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eCompute, .offset = 0, .size = sizeof(ViewPC) });
}

void SmokePipeline::buildTemporalLayout(ComputePipelineLayout& layout)
{
    layout.computeShaderDebugFilePath = "Shaders/Sky/cloud_temporal.cs.glsl";
    layout.computeShaderText = FileSystem::readFileStr(layout.computeShaderDebugFilePath);
    layout.defines.push_back({ "SMOKE_TEMPORAL", "1" });
    auto& b = layout.descriptorSetLayoutBindings;
    b.push_back(binding(0, vk::DescriptorType::eUniformBuffer));
    for (uint32 i = 1; i <= 4; ++i) // this frame's march color + depth, the history color + depth
        b.push_back(binding(i, vk::DescriptorType::eCombinedImageSampler));
    b.push_back(binding(5, vk::DescriptorType::eStorageImage));
    b.push_back(binding(6, vk::DescriptorType::eStorageImage));
    b.push_back(binding(7, vk::DescriptorType::eCombinedImageSampler)); // scene depth (the shader's checkerboard path: not read)
    layout.pushConstantRanges.push_back(vk::PushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eCompute, .offset = 0, .size = sizeof(ViewPC) });
}

void SmokePipeline::buildApplyLayout(GraphicsPipelineLayout& layout)
{
    layout.vertexShader.debugFilePath = "Shaders/PostProcess/composite.vs.glsl";
    layout.fragmentShader.debugFilePath = "Shaders/Sky/smoke_apply.fs.glsl";
    layout.vertexShader.text = FileSystem::readFileStr(layout.vertexShader.debugFilePath);
    layout.fragmentShader.text = FileSystem::readFileStr(layout.fragmentShader.debugFilePath);
    layout.cullMode = vk::CullModeFlagBits::eNone;
    // out = inScatter + sceneColor * transmittance, like the cloud apply.
    layout.blendEnable = true;
    layout.srcColorBlendFactor = vk::BlendFactor::eOne;
    layout.dstColorBlendFactor = vk::BlendFactor::eSrcAlpha;
    layout.colorWriteAlpha = false; // scene colour alpha = TAA's ocean flag
    layout.depthTestEnable = false;
    layout.depthWriteEnable = false;
    auto& b = layout.descriptorSetLayoutBindings;
    b.push_back(binding(0, vk::DescriptorType::eUniformBuffer, vk::ShaderStageFlagBits::eFragment));
    for (uint32 i = 1; i <= 5; ++i) // scene depth, smoke color, smoke depth, the fog's integrated volume, the aerial LUT
        b.push_back(binding(i, vk::DescriptorType::eCombinedImageSampler, vk::ShaderStageFlagBits::eFragment));
    layout.pushConstantRanges.push_back(vk::PushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eFragment, .offset = 0, .size = sizeof(uint32) });
}

void SmokePipeline::initialize(vk::RenderPass sceneRenderPass)
{
    using namespace RendererVKLayout;
    for (uint32 pass = 0; pass < NUM_SIM_PASSES; ++pass)
    {
        if (pass == UNUSED_SIM_PASS)
            continue;
        ComputePipelineLayout simLayout;
        buildSimLayout(simLayout, pass);
        m_simPipelines[pass].initialize(simLayout);
    }
    ComputePipelineLayout groundLayout;   buildGroundLayout(groundLayout);     m_groundPipeline.initialize(groundLayout);
    ComputePipelineLayout shadowLayout;   buildShadowLayout(shadowLayout);     m_shadowPipeline.initialize(shadowLayout);
    ComputePipelineLayout fogLayout;      buildGroundFogLayout(fogLayout);     m_groundFogPipeline.initialize(fogLayout);
    ComputePipelineLayout marchLayout;    buildMarchLayout(marchLayout);       m_marchPipeline.initialize(marchLayout);
    ComputePipelineLayout temporalLayout; buildTemporalLayout(temporalLayout); m_temporalPipeline.initialize(temporalLayout);
    GraphicsPipelineLayout applyLayout;   buildApplyLayout(applyLayout);       m_applyPipeline.initialize(sceneRenderPass, applyLayout);
    const auto addressed = vk::BufferUsageFlagBits2::eStorageBuffer | vk::BufferUsageFlagBits2::eShaderDeviceAddress;
    for (uint32 f = 0; f < NUM_FRAMES_IN_FLIGHT; ++f)
    {
        m_shadowSets[f].initialize(m_shadowPipeline.getDescriptorSetLayout(), "Smoke.shadow");
        for (DescriptorSet& set : m_groundSets[f])
            set.initialize(m_groundPipeline.getDescriptorSetLayout(), "Smoke.ground");
        m_groundFogSets[f].initialize(m_groundFogPipeline.getDescriptorSetLayout(), "Smoke.groundFog");
        m_marchSets[f].initialize(m_marchPipeline.getDescriptorSetLayout(), "Smoke.march");
        m_temporalSets[f].initialize(m_temporalPipeline.getDescriptorSetLayout(), "Smoke.temporal");
        m_applySets[f].initialize(m_applyPipeline.getDescriptorSetLayout(), "Smoke.apply");
        m_tables[f].initialize(sizeof(SmokeVolumes), vk::BufferUsageFlagBits2::eStorageBuffer,
            vk::MemoryPropertyFlagBits::eHostVisible, false, "SmokeVolumes", BufferHostAccess::eSequentialWrite);
        m_mappedTables[f] = m_tables[f].mapMemory<SmokeVolumes>();
        memcpy(m_mappedTables[f].data(), &m_table, sizeof(SmokeVolumes)); // count 0: valid for a reader before the first frame
        m_tables[f].flushMappedMemory(sizeof(SmokeVolumes));
        m_simParams[f].initialize(sizeof(SmokeSimParams) * MAX_SMOKE_VOLUMES, addressed,
            vk::MemoryPropertyFlagBits::eHostVisible, false, "SmokeSimParams", BufferHostAccess::eSequentialWrite);
        m_mappedSimParams[f] = m_simParams[f].mapMemory<SmokeSimParams>();
        m_disturbers[f].initialize(sizeof(SmokeDisturber) * MAX_SMOKE_DISTURBERS, addressed,
            vk::MemoryPropertyFlagBits::eHostVisible, false, "SmokeDisturbers", BufferHostAccess::eSequentialWrite);
        m_mappedDisturbers[f] = m_disturbers[f].mapMemory<SmokeDisturber>();
        m_sources[f].initialize(sizeof(SmokeSource) * MAX_SMOKE_SOURCES, addressed,
            vk::MemoryPropertyFlagBits::eHostVisible, false, "SmokeSources", BufferHostAccess::eSequentialWrite);
        m_mappedSources[f] = m_sources[f].mapMemory<SmokeSource>();
        m_blasts[f].initialize(sizeof(SmokeBlast) * MAX_SMOKE_BLASTS, addressed,
            vk::MemoryPropertyFlagBits::eHostVisible, false, "SmokeBlasts", BufferHostAccess::eSequentialWrite);
        m_mappedBlasts[f] = m_blasts[f].mapMemory<SmokeBlast>();
    }
    markVolumeSetDirty();
    m_sampler = createSampler(vk::SamplerAddressMode::eRepeat, float(MIP_LEVELS - 1), "Smoke");
    m_linearSampler = createSampler(vk::SamplerAddressMode::eClampToEdge, 0.0f, "Smoke.linear");

    // The texture of the cascades that do not exist (one brick), the sun optical-depth volume and the ground fog's two
    // maps: to GENERAL and cleared to 0, once.
    createTexture(m_dummy, glm::uvec3(SMOKE_BRICK_CELLS), 1, "Smoke/Dummy");
    createTexture(m_shadow, glm::uvec3(SHADOW_RESOLUTION, SHADOW_RESOLUTION, SHADOW_SLICES * SHADOW_CASCADES), 1, "Smoke/SunShadow");
    for (Image3D& image : m_groundFog)
        createImage3D(image, glm::uvec3(GROUND_FOG_RESOLUTION, GROUND_FOG_RESOLUTION, 0), DENSITY_FORMAT, "Smoke/GroundFog", GROUND_FOG_CASCADES);
    CommandBuffer init;
    init.initialize(vk::CommandBufferLevel::ePrimary, "Smoke.init");
    vk::CommandBuffer cmd = init.begin(true);
    const auto clear = [&cmd](vk::Image image, uint32 layers)
    {
        const vk::ImageSubresourceRange range{ vk::ImageAspectFlagBits::eColor, 0, 1, 0, layers };
        vk::ImageMemoryBarrier2 toGeneral{
            .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
            .dstStageMask = vk::PipelineStageFlagBits2::eClear,
            .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = image,
            .subresourceRange = range,
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &toGeneral });
        cmd.clearColorImage(image, vk::ImageLayout::eGeneral, vk::ClearColorValue{ std::array<float, 4>{ 0.0f, 0.0f, 0.0f, 0.0f } }, { range });
    };
    clear(m_dummy.image, 1);
    clear(m_shadow.image, 1);
    for (const Image3D& image : m_groundFog)
        clear(image.image, GROUND_FOG_CASCADES);
    vk::MemoryBarrier2 clearToUse{
        .srcStageMask = vk::PipelineStageFlagBits2::eClear,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &clearToUse });
    init.end();
    init.submitGraphics();
    (void)Globals::device.graphicsQueueWaitIdle();
}

void SmokePipeline::reloadShaders(vk::RenderPass sceneRenderPass)
{
    bool ok = true;
    for (uint32 pass = 0; pass < NUM_SIM_PASSES; ++pass)
    {
        if (pass == UNUSED_SIM_PASS)
            continue;
        ComputePipelineLayout simLayout;
        buildSimLayout(simLayout, pass);
        ok = m_simPipelines[pass].reloadShaders(simLayout) && ok;
    }
    ComputePipelineLayout groundLayout;   buildGroundLayout(groundLayout);
    ComputePipelineLayout shadowLayout;   buildShadowLayout(shadowLayout);
    ComputePipelineLayout fogLayout;      buildGroundFogLayout(fogLayout);
    ComputePipelineLayout marchLayout;    buildMarchLayout(marchLayout);
    ComputePipelineLayout temporalLayout; buildTemporalLayout(temporalLayout);
    GraphicsPipelineLayout applyLayout;   buildApplyLayout(applyLayout);
    ok = m_groundPipeline.reloadShaders(groundLayout) && ok;
    ok = m_shadowPipeline.reloadShaders(shadowLayout) && ok;
    ok = m_groundFogPipeline.reloadShaders(fogLayout) && ok;
    ok = m_marchPipeline.reloadShaders(marchLayout) && ok;
    ok = m_temporalPipeline.reloadShaders(temporalLayout) && ok;
    ok = m_applyPipeline.reloadShaders(sceneRenderPass, applyLayout) && ok;
    if (!ok)
        printf("SmokePipeline: shader reload failed, keeping previous pipeline(s)\n");
}

SmokePipeline::~SmokePipeline()
{
    destroyCascades();
    destroyTexture(m_dummy);
    destroyTexture(m_shadow);
    for (Image3D& image : m_groundFog)
        destroyImage3D(image);
    destroyImage2D(m_marchColor);
    destroyImage2D(m_marchDepth);
    for (uint32 f = 0; f < RendererVKLayout::NUM_FRAMES_IN_FLIGHT; ++f)
    {
        destroyImage2D(m_accumColor[f]);
        destroyImage2D(m_accumDepth[f]);
    }
    vk::Device vkDevice = Globals::device.getDevice();
    if (m_sampler)
        vkDevice.destroySampler(m_sampler);
    if (m_linearSampler)
        vkDevice.destroySampler(m_linearSampler);
}

// ---- The images ----

void SmokePipeline::createTexture(Volume& volume, const glm::uvec3& cells, uint32 mipLevels, const char* debugName)
{
    volume = Volume{};
    volume.cells = cells;
    volume.mipLevels = mipLevels;
    vk::ImageCreateInfo info{
        .imageType = vk::ImageType::e3D,
        .format = DENSITY_FORMAT,
        .extent = { cells.x, cells.y, cells.z },
        .mipLevels = mipLevels,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
        .sharingMode = vk::SharingMode::eExclusive,
        .initialLayout = vk::ImageLayout::eUndefined,
    };
    (void)Globals::gpuAllocator.createImage(info, volume.image, volume.memory, debugName);

    vk::Device vkDevice = Globals::device.getDevice();
    vk::ImageViewCreateInfo viewInfo{
        .image = volume.image,
        .viewType = vk::ImageViewType::e3D,
        .format = DENSITY_FORMAT,
        .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor, .baseMipLevel = 0, .levelCount = mipLevels, .baseArrayLayer = 0, .layerCount = 1 },
    };
    auto viewResult = vkDevice.createImageView(viewInfo);
    assert(viewResult.result == vk::Result::eSuccess);
    volume.view = viewResult.value;
    Globals::device.setDebugName(volume.view, debugName);
    viewInfo.subresourceRange.levelCount = 1;
    auto storageResult = vkDevice.createImageView(viewInfo);
    assert(storageResult.result == vk::Result::eSuccess);
    volume.storageView = storageResult.value;
    Globals::device.setDebugName(volume.storageView, debugName);
}

void SmokePipeline::destroyTexture(Volume& volume)
{
    if (!volume.image)
        return;
    vk::Device vkDevice = Globals::device.getDevice();
    vkDevice.destroyImageView(volume.view);
    vkDevice.destroyImageView(volume.storageView);
    Globals::gpuAllocator.destroyImage(volume.image, volume.memory);
    volume = Volume{};
}

void SmokePipeline::createImage3D(Image3D& image, const glm::uvec3& size, vk::Format format, const char* debugName, uint32 layers)
{
    const bool is3D = size.z != 0;
    vk::ImageCreateInfo info{
        .imageType = is3D ? vk::ImageType::e3D : vk::ImageType::e2D,
        .format = format,
        .extent = { size.x, size.y, is3D ? size.z : 1u },
        .mipLevels = 1,
        .arrayLayers = layers,
        .samples = vk::SampleCountFlagBits::e1,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
        .sharingMode = vk::SharingMode::eExclusive,
        .initialLayout = vk::ImageLayout::eUndefined,
    };
    (void)Globals::gpuAllocator.createImage(info, image.image, image.memory, debugName);
    vk::ImageViewCreateInfo viewInfo{
        .image = image.image,
        .viewType = is3D ? vk::ImageViewType::e3D : layers > 1 ? vk::ImageViewType::e2DArray : vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor, .baseMipLevel = 0, .levelCount = 1, .baseArrayLayer = 0, .layerCount = layers },
    };
    auto viewResult = Globals::device.getDevice().createImageView(viewInfo);
    assert(viewResult.result == vk::Result::eSuccess);
    image.view = viewResult.value;
    Globals::device.setDebugName(image.view, debugName);
}

void SmokePipeline::destroyImage3D(Image3D& image)
{
    if (!image.image)
        return;
    Globals::device.getDevice().destroyImageView(image.view);
    Globals::gpuAllocator.destroyImage(image.image, image.memory);
    image = Image3D{};
}

// Ends with the barrier to the texture's readers.
void SmokePipeline::recordMips(vk::CommandBuffer cmd, const Volume& volume)
{
    for (uint32 mip = 1; mip < volume.mipLevels; ++mip)
    {
        // mip - 1 was written (by the simulation or the previous blit) -> read by this blit.
        vk::ImageMemoryBarrier2 srcReady{
            .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eBlit | vk::PipelineStageFlagBits2::eCopy,
            .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eBlit,
            .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = volume.image,
            .subresourceRange = { vk::ImageAspectFlagBits::eColor, mip - 1, 1, 0, 1 },
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &srcReady });
        const glm::ivec3 srcSize = glm::ivec3(volume.cells >> (mip - 1));
        const glm::ivec3 dstSize = glm::ivec3(volume.cells >> mip);
        vk::ImageBlit2 blit{
            .srcSubresource = { vk::ImageAspectFlagBits::eColor, mip - 1, 0, 1 },
            .dstSubresource = { vk::ImageAspectFlagBits::eColor, mip, 0, 1 },
        };
        blit.srcOffsets[0] = vk::Offset3D{ 0, 0, 0 };
        blit.srcOffsets[1] = vk::Offset3D{ srcSize.x, srcSize.y, srcSize.z };
        blit.dstOffsets[0] = vk::Offset3D{ 0, 0, 0 };
        blit.dstOffsets[1] = vk::Offset3D{ dstSize.x, dstSize.y, dstSize.z };
        vk::BlitImageInfo2 blitInfo{
            .srcImage = volume.image, .srcImageLayout = vk::ImageLayout::eGeneral,
            .dstImage = volume.image, .dstImageLayout = vk::ImageLayout::eGeneral,
            .regionCount = 1, .pRegions = &blit, .filter = vk::Filter::eLinear,
        };
        cmd.blitImage2(blitInfo);
    }

    vk::MemoryBarrier2 toRead{
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eBlit | vk::PipelineStageFlagBits2::eCopy,
        .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &toRead });
}

void SmokePipeline::updateVolumeArray(vk::DescriptorSet set, uint32 binding, uint32& dirtyMask, uint32 frameIdx)
{
    if ((dirtyMask & (1u << frameIdx)) == 0)
        return;
    dirtyMask &= ~(1u << frameIdx);
    oc::array<vk::DescriptorImageInfo, RendererVKLayout::MAX_SMOKE_VOLUMES> infos;
    for (uint32 c = 0; c < RendererVKLayout::MAX_SMOKE_VOLUMES; ++c)
        infos[c] = sampledGeneral(m_sampler, c < m_table.count ? m_cascades[c].density.view : m_dummy.view);
    vk::WriteDescriptorSet write{ .dstSet = set, .dstBinding = binding, .descriptorCount = (uint32)infos.size(),
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = infos.data() };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

// ---- The clipmap ----

void SmokePipeline::setClipmap(const ClipmapConfig& wanted)
{
    using namespace RendererVKLayout;
    ClipmapConfig config;
    config.firstLod = oc::min(wanted.firstLod, SMOKE_MAX_LOD);
    config.bricks = oc::clamp(wanted.bricks, 1u, SMOKE_MAX_BRICKS);
    config.heightBricks = oc::clamp(wanted.heightBricks, 1u, SMOKE_MAX_BRICKS);
    config.cascades = oc::min(oc::min(wanted.cascades, MAX_SMOKE_VOLUMES), SMOKE_MAX_LOD + 1 - config.firstLod);
    if (config.cascades == 0)
        config = ClipmapConfig{};
    if (config == m_config)
        return;
    if (Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
        return;
    destroyCascades();
    m_config = config;
    m_table = SmokeVolumes{};
    m_table.count = config.cascades;
    createCascades();
    markVolumeSetDirty();
    m_cleared = config.cascades == 0;
    m_scrolled = {};
    m_frameScrolled = m_frameStep = false;
    // A frame recorded before the next prepareFrame reads no cascade.
    for (uint32 f = 0; f < NUM_FRAMES_IN_FLIGHT; ++f)
    {
        m_mappedTables[f][0].count = 0;
        m_tables[f].flushMappedMemory(sizeof(uint32) * 4);
    }
}

void SmokePipeline::destroyCascades()
{
    for (Cascade& cascade : m_cascades)
    {
        destroyTexture(cascade.density);
        for (Image3D& image : cascade.velocity)
            destroyImage3D(image);
        for (Image3D& image : cascade.pressure)
            destroyImage3D(image);
        for (Image3D& image : cascade.scratch)
            destroyImage3D(image);
        destroyImage3D(cascade.ground);
        cascade = Cascade{};
    }
}

void SmokePipeline::createCascades()
{
    const glm::uvec3 cells(getCells());
    for (uint32 k = 0; k < m_config.cascades; ++k)
    {
        Cascade& c = m_cascades[k];
        const oc::string name = oc::format("Smoke/Cascade{}", k);
        createTexture(c.density, cells, MIP_LEVELS, (name + "/Density").c_str());
        for (Image3D& image : c.velocity)
            createImage3D(image, cells, VELOCITY_FORMAT, (name + "/Velocity").c_str());
        for (Image3D& image : c.pressure)
            createImage3D(image, cells, DENSITY_FORMAT, (name + "/Pressure").c_str());
        for (Image3D& image : c.scratch)
            createImage3D(image, cells, DENSITY_FORMAT, (name + "/Scratch").c_str());
        createImage3D(c.ground, glm::uvec3(cells.x, cells.z, 0), VELOCITY_FORMAT, (name + "/Ground").c_str()); // r = the terrain, gba = the ground fog
    }

    // One set per pass, written once (smoke_sim.cs.glsl: binding 0 / 1 / 4 = the inputs, 2 / 7 / 8 = the outputs, 3 = the
    // ground map, 5 / 6 = the coarser cascade's velocity / density). A binding a pass does not use holds a scratch image.
    static constexpr uint32 PASS_OF_SET[NumSimSets] = { 0, 1, 3, 3, 4, 5, 7, 8 };
    for (uint32 k = 0; k < m_config.cascades; ++k)
    {
        Cascade& c = m_cascades[k];
        const Cascade& coarse = m_cascades[k + 1 < m_config.cascades ? k + 1 : k]; // the coarsest: itself (not read)
        const vk::ImageView v0 = c.velocity[0].view, v1 = c.velocity[1].view, v2 = c.velocity[2].view;
        const vk::ImageView p0 = c.pressure[0].view, p1 = c.pressure[1].view;
        const vk::ImageView density = c.density.view, s0 = c.scratch[0].view, spare = c.scratch[1].view;
        const auto write = [&](ESimSet which, vk::ImageView a, vk::ImageView b, vk::ImageView third, vk::ImageView out, vk::ImageView outB, vk::ImageView outC)
        {
            DescriptorSet& set = c.sets[which];
            set.initialize(m_simPipelines[PASS_OF_SET[which]].getDescriptorSetLayout(), "Smoke.sim");
            const vk::DescriptorImageInfo infos[] = {
                sampledGeneral(m_sampler, a), sampledGeneral(m_sampler, b), imgInfoGeneral(out), sampledGeneral(m_linearSampler, c.ground.view),
                sampledGeneral(m_sampler, third), sampledGeneral(m_sampler, coarse.velocity[0].view), sampledGeneral(m_sampler, coarse.density.view),
                imgInfoGeneral(outB), imgInfoGeneral(outC),
            };
            oc::array<vk::WriteDescriptorSet, 9> writes;
            for (uint32 i = 0; i < 9; ++i)
            {
                const bool storage = i == 2 || i == 7 || i == 8;
                writes[i] = vk::WriteDescriptorSet{ .dstSet = set.getDescriptorSet(), .dstBinding = i, .descriptorCount = 1,
                    .descriptorType = storage ? vk::DescriptorType::eStorageImage : vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &infos[i] };
            }
            Globals::device.getDevice().updateDescriptorSets((uint32)writes.size(), writes.data(), 0, nullptr);
        };
        //    the set           A        B        C        the output   output B                   output C
        write(SetAdvectVelocity, v0,      v0,      v0,      v1,          spare,                     spare);
        write(SetForces,         v0,      v1,      density, v2,          spare,                     spare);
        write(SetJacobi0,        p0,      v2,      v2,      p1,          spare,                     spare);
        write(SetJacobi1,        p1,      v2,      v2,      p0,          spare,                     spare);
        write(SetProject,        v2,      p0,      p0,      v0,          spare,                     spare);
        write(SetAdvectDensity,  density, v0,      v0,      s0,          spare,                     spare);
        for (DescriptorSet& set : c.densitySets) // density, s0, v0 -> s1: written per step (recordSim)
            set.initialize(m_simPipelines[6].getDescriptorSetLayout(), "Smoke.simDensity");
        write(SetScroll,         spare,   spare,   spare,   v0,          p0,                        c.density.storageView);
        write(SetRestrict,       v0,      density, spare,   coarse.velocity[0].view, coarse.density.storageView, spare);
    }
}

void SmokePipeline::addDisturber(uint32 frameIdx, const RendererVKLayout::SmokeDisturber& disturber)
{
    const uint32 idx = oc::atomic_ref<uint32>(m_disturberCount).fetch_add(1);
    if (idx < RendererVKLayout::MAX_SMOKE_DISTURBERS)
        m_mappedDisturbers[frameIdx][idx] = disturber;
}

void SmokePipeline::addSource(uint32 frameIdx, const RendererVKLayout::SmokeSource& source)
{
    const uint32 idx = oc::atomic_ref<uint32>(m_sourceCount).fetch_add(1);
    if (idx < RendererVKLayout::MAX_SMOKE_SOURCES)
        m_mappedSources[frameIdx][idx] = source;
}

void SmokePipeline::addBlast(uint32 frameIdx, const RendererVKLayout::SmokeBlast& blast)
{
    if (m_blastCount < RendererVKLayout::MAX_SMOKE_BLASTS)
        m_mappedBlasts[frameIdx][m_blastCount++] = blast;
}

void SmokePipeline::prepareFrame(uint32 frameIdx, const FrameParams& params)
{
    using namespace RendererVKLayout;
    m_disturberCount = oc::min(m_disturberCount, MAX_SMOKE_DISTURBERS);
    m_sourceCount = oc::min(m_sourceCount, MAX_SMOKE_SOURCES);
    if (m_disturberCount != 0)
        m_disturbers[frameIdx].flushMappedMemory(m_disturberCount * sizeof(SmokeDisturber));
    if (m_sourceCount != 0)
        m_sources[frameIdx].flushMappedMemory(m_sourceCount * sizeof(SmokeSource));
    if (m_blastCount != 0)
        m_blasts[frameIdx].flushMappedMemory(m_blastCount * sizeof(SmokeBlast));

    const uint32 count = m_table.count;
    m_frameStep = count != 0 && params.simulate && params.dt > 0.0f;
    m_pressureKeep = glm::clamp(params.pressureKeep, 0.0f, 1.0f);
    if (m_frameStep)
        m_fogDrift += glm::dvec3(params.wind) * double(params.dt);
    m_frameScrolled = false;
    const glm::ivec3 cells = glm::ivec3(getCells());
    const glm::ivec3 bricks = cells / int(SMOKE_BRICK_CELLS);
    const glm::dvec3 centre(params.centre);
    const double below = glm::clamp((double)params.belowCentre, 0.0, 0.5);
    // THE BOTTOMS, finest first. The finest box's bottom lies `belowCentre` of its height under the centre, on the brick at
    // or BELOW that (a bottom that rounded up would lift the smoke off the ground). Each coarser box starts ONE OF ITS
    // BRICKS BELOW the finer one's bottom (floored to its own bricks first): the wider a box, the lower the ground it
    // must reach (terrain that falls away from the centre).
    oc::array<int, MAX_SMOKE_VOLUMES> bottomBricks{};
    for (uint32 k = 0; k < count; ++k)
    {
        const double brick = double(cellSize(m_config.firstLod + k)) * SMOKE_BRICK_CELLS;
        bottomBricks[k] = k == 0 ? (int)std::floor((centre.y - below * brick * bricks.y) / brick)
                                 : (int)std::floor(bottomBricks[k - 1] * 0.5) - 1; // a finer brick is half of this one
    }
    // THE BOXES, coarsest first (a finer one is kept inside the coarser one).
    oc::array<glm::ivec3, MAX_SMOKE_VOLUMES> minCells{};
    for (uint32 k = count; k-- > 0;)
    {
        const double brick = double(cellSize(m_config.firstLod + k)) * SMOKE_BRICK_CELLS;
        // x, z: the box's middle on the brick corner NEAREST the centre (the centre is at most half a brick off the middle;
        // an odd brick count has no middle corner: the half brick goes to the low side).
        glm::ivec3 minBrick = glm::ivec3(glm::floor(centre / brick + 0.5)) - (bricks + 1) / 2;
        minBrick.y = bottomBricks[k];
        minCells[k] = minBrick * int(SMOKE_BRICK_CELLS);
        // Inside the coarser box (its cells are two of these; both bounds are whole bricks): the bottoms of the cascades
        // lie close together, and each snaps to its own bricks.
        if (k + 1 < count)
            minCells[k] = glm::clamp(minCells[k], minCells[k + 1] * 2, minCells[k + 1] * 2 + cells);
    }
    oc::array<bool, MAX_SMOKE_VOLUMES> isNew{};
    oc::array<glm::ivec3, MAX_SMOKE_VOLUMES> scroll{};
    for (uint32 k = 0; k < count; ++k)
    {
        Cascade& c = m_cascades[k];
        const float cell = cellSize(m_config.firstLod + k);
        const glm::ivec3 minCell = minCells[k];
        scroll[k] = c.placed ? minCell - c.minCell : glm::ivec3(0);
        // No last place, or a jump of a whole box: nothing of the last map is in the new box.
        isNew[k] = !c.placed || glm::any(glm::greaterThanEqual(glm::abs(scroll[k]), cells));
        m_scrolled[k] = isNew[k] || scroll[k] != glm::ivec3(0);
        m_frameScrolled = m_frameScrolled || m_scrolled[k];
        c.minCell = minCell;
        c.placed = true;

        SmokeVolumeInfo& info = m_table.volumes[k];
        info.boxMin = glm::vec3(glm::dvec3(minCell) * double(cell));
        info.cellSize = cell;
        info.invSize = 1.0f / (glm::vec3(cells) * cell);
        info.extinction = params.extinction;
        info.wrap = glm::vec3(((minCell % cells) + cells) % cells) / glm::vec3(cells);
    }
    m_table.cells = glm::vec3(cells);
    for (uint32 k = 0; k < count; ++k)
    {
        const SmokeVolumeInfo& info = m_table.volumes[k];
        const bool coarsest = k + 1 == count;
        const SmokeVolumeInfo& coarse = m_table.volumes[coarsest ? k : k + 1];
        const glm::ivec3 minCell = m_cascades[k].minCell;
        m_mappedSimParams[frameIdx][k] = SmokeSimParams{
            .box = glm::vec4(info.boxMin, info.cellSize),
            .wind = glm::vec4(params.wind, params.dt),
            .forces = glm::vec4(params.buoyancy, 1.0f - std::exp(-params.windDrag * params.dt), params.turbulence, params.time),
            .rates = glm::vec4(std::exp(-params.dissipation * params.dt), std::exp(-params.cooling * params.dt), std::exp(-params.damping * params.dt),
                1.0f / params.turbulenceSize),
            .extra = glm::vec4(glm::clamp(params.expansionThinning, 0.0f, 1.0f), params.weight, 0.0f, glm::max(params.sourceMinCells, 1.5f)),
            .cells = glm::ivec4(cells, (coarsest ? 1 : 0) | (isNew[k] ? 2 : 0) | (params.restrictMean ? 4 : 0) | int(m_blastCount << 8)),
            .wrap = glm::ivec4(((minCell % cells) + cells) % cells, (int)m_disturberCount),
            .scroll = glm::ivec4(scroll[k], (int)m_sourceCount),
            .coarseBox = glm::vec4(coarse.boxMin, 0.0f),
            .coarseWrap = glm::vec4(coarse.wrap, 0.0f),
            .coarseInvSize = glm::vec4(coarse.invSize, 0.0f),
            .fog = glm::vec4(params.fogInClipmap && params.extinction > 0.0f ? 1.0f / params.extinction : 0.0f,
                0.0f, glm::clamp(params.fogVariation, 0.0f, 1.0f), 0.0f),
            .fogNoise = glm::vec4(glm::vec3(m_fogDrift), 1.0f / glm::max(params.fogVariationSize, 0.25f)),
            .disturbers = m_disturbers[frameIdx].getDeviceAddress(),
            .sources = m_sources[frameIdx].getDeviceAddress(),
            .blasts = m_blasts[frameIdx].getDeviceAddress(),
        };
    }
    if (count != 0)
        m_simParams[frameIdx].flushMappedMemory(count * sizeof(SmokeSimParams));
    const size_t bytes = offsetof(SmokeVolumes, volumes) + count * sizeof(SmokeVolumeInfo);
    memcpy(m_mappedTables[frameIdx].data(), &m_table, bytes);
    m_tables[frameIdx].flushMappedMemory(bytes);
}

void SmokePipeline::recordSim(CommandBuffer& commandBuffer, uint32 frameIdx, Buffer& ubo, vk::ImageView terrainView, vk::Sampler terrainSampler)
{
    vk::CommandBuffer cmd = commandBuffer.getCommandBuffer();
    const uint32 count = m_table.count;
    // Between any two of the simulation's passes, copies and blits: the first one's writes -> the next one's reads and
    // writes. Also the way in: the earlier frames' readers of the densities (the march, the shadow build), the frame
    // UBO's copy (the ground map pass).
    const auto barrier = [&cmd]()
    {
        using S = vk::PipelineStageFlagBits2;
        using A = vk::AccessFlagBits2;
        vk::MemoryBarrier2 b{
            .srcStageMask = S::eClear | S::eComputeShader | S::eFragmentShader | S::eBlit | S::eCopy,
            .srcAccessMask = A::eTransferWrite | A::eShaderStorageWrite | A::eShaderSampledRead,
            .dstStageMask = S::eComputeShader | S::eBlit | S::eCopy,
            .dstAccessMask = A::eShaderSampledRead | A::eShaderStorageWrite | A::eUniformRead | A::eTransferRead | A::eTransferWrite,
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &b });
    };

    if (!m_cleared)
    {
        // New cascades: every image to GENERAL and 0, the ground maps to "no ground".
        m_cleared = true;
        const auto clear = [&cmd](vk::Image image, uint32 mips, float value)
        {
            const vk::ImageSubresourceRange range{ vk::ImageAspectFlagBits::eColor, 0, mips, 0, 1 };
            vk::ImageMemoryBarrier2 toGeneral{
                .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
                .dstStageMask = vk::PipelineStageFlagBits2::eClear,
                .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eGeneral,
                .image = image,
                .subresourceRange = range,
            };
            cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &toGeneral });
            cmd.clearColorImage(image, vk::ImageLayout::eGeneral, vk::ClearColorValue{ std::array<float, 4>{ value, value, value, value } }, { range });
        };
        for (uint32 k = 0; k < count; ++k)
        {
            Cascade& c = m_cascades[k];
            clear(c.density.image, c.density.mipLevels, 0.0f);
            const Image3D* images[] = { &c.velocity[0], &c.velocity[1], &c.velocity[2], &c.pressure[0], &c.pressure[1], &c.scratch[0], &c.scratch[1] };
            for (const Image3D* image : images)
                clear(image->image, 1, 0.0f);
            clear(c.ground.image, 1, NO_GROUND);
        }
    }
    barrier();

    const glm::uvec3 groups(getCells() / 4u); // 4x4x4 workgroups: a box is whole bricks
    const auto dispatchSet = [&](uint32 k, uint32 pass, vk::DescriptorSet vkSet, float pressureKeep = 1.0f)
    {
        const ComputePipeline& pipeline = m_simPipelines[pass];
        const SimPC pc{ .params = m_simParams[frameIdx].getDeviceAddress() + k * sizeof(RendererVKLayout::SmokeSimParams), .pressureKeep = pressureKeep };
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline.getPipeline());
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, pipeline.getPipelineLayout(), 0, 1, &vkSet, 0, nullptr);
        cmd.pushConstants(pipeline.getPipelineLayout(), vk::ShaderStageFlagBits::eCompute, 0, sizeof(pc), &pc);
        cmd.dispatch(groups.x, groups.y, groups.z);
    };
    const auto dispatch = [&](uint32 k, uint32 pass, ESimSet which) { dispatchSet(k, pass, m_cascades[k].sets[which].getDescriptorSet()); };
    // The ground map's turn: one cascade per stepped frame, so every map follows the terrain data as it streams in.
    if (m_frameStep)
        m_groundCursor = (m_groundCursor + 1) % count;

    // Coarsest first: a cascade's scroll and its advection read the coarser one's NEW state.
    for (uint32 k = count; k-- > 0;)
    {
        Cascade& c = m_cascades[k];
        if (m_scrolled[k])
        {
            dispatch(k, 7, SetScroll); // the cells that came in <- the coarser cascade
            barrier();
        }
        if (terrainView && (m_scrolled[k] || (m_frameStep && k == m_groundCursor)))
        {
            const RendererVKLayout::SmokeVolumeInfo& info = m_table.volumes[k];
            const vk::DescriptorSet vkSet = m_groundSets[frameIdx][k].getDescriptorSet();
            oc::array<DescriptorSetUpdateInfo, 4> updates{
                DescriptorSetUpdateInfo{ .binding = 0, .type = vk::DescriptorType::eUniformBuffer,
                    .bufferInfos = { vk::DescriptorBufferInfo{ .buffer = ubo.getBuffer(), .range = RendererVKLayout::UBO_RANGE } } },
                DescriptorSetUpdateInfo{ .binding = 1, .type = vk::DescriptorType::eCombinedImageSampler,
                    .imageInfos = { vk::DescriptorImageInfo{ .sampler = terrainSampler, .imageView = terrainView, .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal } } },
                DescriptorSetUpdateInfo{ .binding = 2, .type = vk::DescriptorType::eStorageImage, .imageInfos = { imgInfoGeneral(c.ground.view) } },
                DescriptorSetUpdateInfo{ .binding = 3, .type = vk::DescriptorType::eCombinedImageSampler,
                    .imageInfos = { sampledGeneral(m_linearSampler, m_groundFog[m_groundFogCurrent].view) } },
            };
            commandBuffer.cmdUpdateDescriptorSets(m_groundPipeline.getPipelineLayout(), vk::PipelineBindPoint::eCompute, vkSet, updates);
            cmd.bindPipeline(vk::PipelineBindPoint::eCompute, m_groundPipeline.getPipeline());
            cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_groundPipeline.getPipelineLayout(), 0, 1, &vkSet, 0, nullptr);
            const glm::uvec2 size(getCells().x, getCells().z);
            const GroundPC groundPc{ .box = glm::vec4(info.boxMin, info.cellSize), .size = size };
            cmd.pushConstants(m_groundPipeline.getPipelineLayout(), vk::ShaderStageFlagBits::eCompute, 0, sizeof(groundPc), &groundPc);
            cmd.dispatch((size.x + 7) / 8, (size.y + 7) / 8, 1);
            barrier();
        }
        if (!m_frameStep)
            continue;
        dispatch(k, 0, SetAdvectVelocity); // velocity[0] -> velocity[1] (the estimate)
        barrier();
        dispatch(k, 1, SetForces);         // its correction + the forces -> velocity[2]
        barrier();
        // THE PRESSURE: two iterations from the last step's pressure[0] (x "Pressure kept between steps"), back into it
        dispatchSet(k, 3, c.sets[SetJacobi0].getDescriptorSet(), m_pressureKeep);
        barrier();
        dispatch(k, 3, SetJacobi1);
        barrier();
        dispatch(k, 4, SetProject);        // velocity[2] - grad pressure[0] -> velocity[0]
        barrier();
        dispatch(k, 5, SetAdvectDensity);  // the density -> scratch[0] (the estimate)
        barrier();
        { // its correction, the decay, the ground fog, the sources -> scratch[1]
            const Cascade& coarse = m_cascades[k + 1 < count ? k + 1 : k];
            const vk::DescriptorSet vkSet = c.densitySets[frameIdx].getDescriptorSet();
            const auto sampled = [this](vk::ImageView view) { return DescriptorSetUpdateInfo{ .type = vk::DescriptorType::eCombinedImageSampler, .imageInfos = { sampledGeneral(m_sampler, view) } }; };
            const auto storage = [](vk::ImageView view) { return DescriptorSetUpdateInfo{ .type = vk::DescriptorType::eStorageImage, .imageInfos = { imgInfoGeneral(view) } }; };
            oc::array<DescriptorSetUpdateInfo, 9> updates{
                sampled(c.density.view), sampled(c.scratch[0].view), storage(c.scratch[1].view),
                DescriptorSetUpdateInfo{ .type = vk::DescriptorType::eCombinedImageSampler, .imageInfos = { sampledGeneral(m_linearSampler, c.ground.view) } },
                sampled(c.velocity[0].view), sampled(coarse.velocity[0].view), sampled(coarse.density.view),
                storage(c.pressure[1].view), storage(c.pressure[1].view), // not used by this pass
            };
            for (uint32 i = 0; i < (uint32)updates.size(); ++i)
                updates[i].binding = i;
            commandBuffer.cmdUpdateDescriptorSets(m_simPipelines[6].getPipelineLayout(), vk::PipelineBindPoint::eCompute, vkSet, updates);
            dispatchSet(k, 6, vkSet);
        }
        barrier();
        // scratch[1] -> the density's mip 0 (both toroidal with the same wrap: a plain copy).
        const vk::ImageCopy2 region{
            .srcSubresource = { vk::ImageAspectFlagBits::eColor, 0, 0, 1 },
            .dstSubresource = { vk::ImageAspectFlagBits::eColor, 0, 0, 1 },
            .extent = { c.density.cells.x, c.density.cells.y, c.density.cells.z },
        };
        cmd.copyImage2(vk::CopyImageInfo2{
            .srcImage = c.scratch[1].image, .srcImageLayout = vk::ImageLayout::eGeneral,
            .dstImage = c.density.image, .dstImageLayout = vk::ImageLayout::eGeneral,
            .regionCount = 1, .pRegions = &region });
        barrier();
    }
    // Finest first: each cascade into the coarser one where it lies, so the coarser one carries the same smoke on.
    if (m_frameStep)
    {
        for (uint32 k = 0; k + 1 < count; ++k)
        {
            dispatch(k, 8, SetRestrict);
            barrier();
        }
    }
    for (uint32 k = 0; k < count; ++k)
    {
        if (m_frameStep || m_scrolled[k])
            recordMips(cmd, m_cascades[k].density); // ends with the barrier to the readers
    }
}

// ---- The sun shadow ----

void SmokePipeline::recordShadow(CommandBuffer& commandBuffer, uint32 frameIdx, const ShadowParams& params)
{
    const oc::span<const ShadowCascade> cascades = params.cascades;
    assert(cascades.size() == SHADOW_CASCADES);
    vk::CommandBuffer cmd = commandBuffer.getCommandBuffer();
    const vk::DescriptorSet vkSet = m_shadowSets[frameIdx].getDescriptorSet();
    updateVolumeArray(vkSet, 2, m_shadowSetsDirty, frameIdx);

    // WAR: the previous frames' readers (lit fragments, the smoke march) sampled the volume; the densities' writes.
    vk::MemoryBarrier2 toClear{
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eBlit,
        .srcAccessMask = vk::AccessFlagBits2::eShaderSampledRead | vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eClear | vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eTransferWrite | vk::AccessFlagBits2::eShaderSampledRead,
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &toClear });
    // 0 = no smoke: a column that misses the clipmap writes nothing (smoke_shadow.cs.glsl).
    const vk::ImageSubresourceRange range{ vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 };
    cmd.clearColorImage(m_shadow.image, vk::ImageLayout::eGeneral, vk::ClearColorValue{ std::array<float, 4>{ 0.0f, 0.0f, 0.0f, 0.0f } }, { range });
    vk::MemoryBarrier2 clearToBuild{
        .srcStageMask = vk::PipelineStageFlagBits2::eClear,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &clearToBuild });

    oc::array<DescriptorSetUpdateInfo, 5> updates{
        DescriptorSetUpdateInfo{ .binding = 0, .type = vk::DescriptorType::eUniformBuffer,
            .bufferInfos = { vk::DescriptorBufferInfo{ .buffer = params.ubo.getBuffer(), .range = RendererVKLayout::UBO_RANGE } } },
        DescriptorSetUpdateInfo{ .binding = 1, .type = vk::DescriptorType::eStorageBuffer, .bufferInfos = { vk::DescriptorBufferInfo{ .buffer = m_tables[frameIdx].getBuffer(), .range = vk::WholeSize } } },
        DescriptorSetUpdateInfo{ .binding = 3, .type = vk::DescriptorType::eStorageImage, .imageInfos = { imgInfoGeneral(m_shadow.storageView) } },
        DescriptorSetUpdateInfo{ .binding = 4, .type = vk::DescriptorType::eCombinedImageSampler,
            .imageInfos = { vk::DescriptorImageInfo{ .sampler = params.terrainSampler, .imageView = params.terrainView, .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal } } },
        DescriptorSetUpdateInfo{ .binding = 5, .type = vk::DescriptorType::eCombinedImageSampler,
            .imageInfos = { sampledGeneral(m_linearSampler, m_groundFog[m_groundFogCurrent].view) } },
    };
    commandBuffer.cmdUpdateDescriptorSets(m_shadowPipeline.getPipelineLayout(), vk::PipelineBindPoint::eCompute, vkSet, updates);
    cmd.bindPipeline(vk::PipelineBindPoint::eCompute, m_shadowPipeline.getPipeline());
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_shadowPipeline.getPipelineLayout(), 0, 1, &vkSet, 0, nullptr);
    static_assert(SHADOW_RESOLUTION % 8 == 0);
    for (uint32 c = 0; c < SHADOW_CASCADES; ++c)
    {
        const ShadowCascade& cascade = cascades[c];
        const ShadowPC pc{
            .origin = glm::vec4(cascade.origin, float(c)),
            .axisX = glm::vec4(cascade.axisX * cascade.texel, cascade.texel),
            .axisY = glm::vec4(cascade.axisY * cascade.texel, cascade.texel),
            .axisZ = glm::vec4(cascade.axisZ, cascade.slice),
        };
        cmd.pushConstants(m_shadowPipeline.getPipelineLayout(), vk::ShaderStageFlagBits::eCompute, 0, sizeof(pc), &pc);
        cmd.dispatch(SHADOW_RESOLUTION / 8, SHADOW_RESOLUTION / 8, 1);
    }

    vk::MemoryBarrier2 toReaders{
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &toReaders });
}

// ---- The ground fog ----

void SmokePipeline::recordGroundFog(CommandBuffer& commandBuffer, uint32 frameIdx, const GroundFogParams& params)
{
    vk::CommandBuffer cmd = commandBuffer.getCommandBuffer();
    const uint32 last = m_groundFogCurrent;
    const uint32 next = last ^ 1u;
    if (params.restart)
        m_groundFogOrigins = params.origins; // a new map: no last step to read

    // In: the earlier frames' readers of both maps (the march, the shadow build) and the last step's writes.
    vk::MemoryBarrier2 toStep{
        .srcStageMask = vk::PipelineStageFlagBits2::eClear | vk::PipelineStageFlagBits2::eComputeShader,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite | vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eShaderSampledRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead | vk::AccessFlagBits2::eShaderStorageWrite,
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &toStep });

    const vk::DescriptorSet vkSet = m_groundFogSets[frameIdx].getDescriptorSet();
    oc::array<DescriptorSetUpdateInfo, 4> updates{
        DescriptorSetUpdateInfo{ .binding = 0, .type = vk::DescriptorType::eUniformBuffer,
            .bufferInfos = { vk::DescriptorBufferInfo{ .buffer = params.ubo.getBuffer(), .range = RendererVKLayout::UBO_RANGE } } },
        DescriptorSetUpdateInfo{ .binding = 1, .type = vk::DescriptorType::eCombinedImageSampler,
            .imageInfos = { vk::DescriptorImageInfo{ .sampler = params.terrainSampler, .imageView = params.terrainView, .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal } } },
        DescriptorSetUpdateInfo{ .binding = 2, .type = vk::DescriptorType::eCombinedImageSampler, .imageInfos = { sampledGeneral(m_linearSampler, m_groundFog[last].view) } },
        DescriptorSetUpdateInfo{ .binding = 3, .type = vk::DescriptorType::eStorageImage, .imageInfos = { imgInfoGeneral(m_groundFog[next].view) } },
    };
    commandBuffer.cmdUpdateDescriptorSets(m_groundFogPipeline.getPipelineLayout(), vk::PipelineBindPoint::eCompute, vkSet, updates);
    cmd.bindPipeline(vk::PipelineBindPoint::eCompute, m_groundFogPipeline.getPipeline());
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_groundFogPipeline.getPipelineLayout(), 0, 1, &vkSet, 0, nullptr);
    GroundFogPC pc{
        .flow = glm::vec4(params.texel, params.dt, params.flow, 0.0f),
        .rates = glm::vec4(params.formation * params.dt, std::exp(-params.evaporation * params.dt), params.maxThickness, params.regional),
        .rest = params.evaporation > 0.0f ? oc::min(params.formation / params.evaporation, params.maxThickness) : params.maxThickness,
        .isNew = params.restart ? 1.0f : 0.0f,
        .relief = oc::max(params.relief, 0.5f),
        .gate = oc::clamp(params.gate, 0.0f, 1.0f),
    };
    for (uint32 c = 0; c < GROUND_FOG_CASCADES; ++c)
        pc.origins[c] = glm::ivec4(params.origins[c], m_groundFogOrigins[c]);
    cmd.pushConstants(m_groundFogPipeline.getPipelineLayout(), vk::ShaderStageFlagBits::eCompute, 0, sizeof(pc), &pc);
    static_assert(GROUND_FOG_RESOLUTION % 8 == 0);
    cmd.dispatch(GROUND_FOG_RESOLUTION / 8, GROUND_FOG_RESOLUTION / 8, GROUND_FOG_CASCADES);
    m_groundFogOrigins = params.origins;
    m_groundFogCurrent = next;

    vk::MemoryBarrier2 toReaders{
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &toReaders });
}

// ---- The march ----

void SmokePipeline::createImage2D(Image2D& image, const char* debugName)
{
    vk::ImageCreateInfo info{
        .imageType = vk::ImageType::e2D,
        .format = MARCH_FORMAT,
        .extent = { m_width, m_height, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst, // TransferDst: cleared at creation
        .sharingMode = vk::SharingMode::eExclusive,
        .initialLayout = vk::ImageLayout::eUndefined,
    };
    (void)Globals::gpuAllocator.createImage(info, image.image, image.memory, debugName);
    vk::ImageViewCreateInfo viewInfo{
        .image = image.image,
        .viewType = vk::ImageViewType::e2D,
        .format = MARCH_FORMAT,
        .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor, .baseMipLevel = 0, .levelCount = 1, .baseArrayLayer = 0, .layerCount = 1 },
    };
    auto viewResult = Globals::device.getDevice().createImageView(viewInfo);
    assert(viewResult.result == vk::Result::eSuccess);
    image.view = viewResult.value;
    Globals::device.setDebugName(image.view, debugName);
}

void SmokePipeline::destroyImage2D(Image2D& image)
{
    if (!image.image)
        return;
    Globals::device.getDevice().destroyImageView(image.view);
    Globals::gpuAllocator.destroyImage(image.image, image.memory);
    image = Image2D{};
}

void SmokePipeline::setRenderSize(uint32 fullWidth, uint32 fullHeight)
{
    destroyImage2D(m_marchColor);
    destroyImage2D(m_marchDepth);
    for (uint32 f = 0; f < RendererVKLayout::NUM_FRAMES_IN_FLIGHT; ++f)
    {
        destroyImage2D(m_accumColor[f]);
        destroyImage2D(m_accumDepth[f]);
    }
    m_width = (fullWidth + 1) / 2;
    m_height = (fullHeight + 1) / 2;
}

// The half-res images, cleared to "no smoke" (transmittance 1, far distances): the first frame's history reads valid
// data that the distance test rejects.
bool SmokePipeline::ensureImages()
{
    if (hasImages() || m_width == 0 || m_height == 0)
        return false;
    createImage2D(m_marchColor, "Smoke.marchColor");
    createImage2D(m_marchDepth, "Smoke.marchDepth");
    for (uint32 f = 0; f < RendererVKLayout::NUM_FRAMES_IN_FLIGHT; ++f)
    {
        createImage2D(m_accumColor[f], "Smoke.accumColor");
        createImage2D(m_accumDepth[f], "Smoke.accumDepth");
    }

    oc::vector<Image2D*> colors;
    oc::vector<Image2D*> depths;
    colors.push_back(&m_marchColor);
    depths.push_back(&m_marchDepth);
    for (uint32 f = 0; f < RendererVKLayout::NUM_FRAMES_IN_FLIGHT; ++f)
    {
        colors.push_back(&m_accumColor[f]);
        depths.push_back(&m_accumDepth[f]);
    }
    CommandBuffer init;
    init.initialize(vk::CommandBufferLevel::ePrimary, "Smoke.imagesInit");
    vk::CommandBuffer cmd = init.begin(true);
    const vk::ImageSubresourceRange range{ vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 };
    const vk::ClearColorValue noSmoke{ std::array<float, 4>{ 0.0f, 0.0f, 0.0f, 1.0f } };
    const vk::ClearColorValue farDepth{ std::array<float, 4>{ 30.0f, 30.0f, 30.0f, 0.0f } };
    for (uint32 pass = 0; pass < 2; ++pass)
    {
        for (Image2D* image : pass == 0 ? colors : depths)
        {
            vk::ImageMemoryBarrier2 toGeneral{
                .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
                .dstStageMask = vk::PipelineStageFlagBits2::eClear,
                .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eGeneral,
                .image = image->image,
                .subresourceRange = range,
            };
            cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &toGeneral });
            cmd.clearColorImage(image->image, vk::ImageLayout::eGeneral, pass == 0 ? noSmoke : farDepth, { range });
        }
    }
    vk::MemoryBarrier2 clearToUse{
        .srcStageMask = vk::PipelineStageFlagBits2::eClear,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead | vk::AccessFlagBits2::eShaderStorageWrite,
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &clearToUse });
    init.end();
    init.submitGraphics();
    (void)Globals::device.graphicsQueueWaitIdle();
    return true;
}

// No barriers here: the post-scene compute group's (in: this slot's images, last read by its apply and by the other
// slot's temporal pass, the clipmap, the maps, the light grid; between the phases; out: to the apply).
void SmokePipeline::recordMarchPhase(CommandBuffer& commandBuffer, uint32 frameIdx, uint32 phase, const MarchParams& params)
{
    assert(hasImages() && phase < NUM_MARCH_PHASES);
    vk::CommandBuffer cmd = commandBuffer.getCommandBuffer();
    const uint32 prevFrame = (frameIdx + RendererVKLayout::NUM_FRAMES_IN_FLIGHT - 1) % RendererVKLayout::NUM_FRAMES_IN_FLIGHT;
    const uint32 gx = (m_width + 7) / 8;
    const uint32 gy = (m_height + 7) / 8;
    auto uboInfo = vk::DescriptorBufferInfo{ .buffer = params.ubo.getBuffer(), .range = RendererVKLayout::UBO_RANGE };

    if (phase == 0)
    { // -------- March --------
        updateVolumeArray(m_marchSets[frameIdx].getDescriptorSet(), 5, m_volumeSetsDirty, frameIdx);
        const vk::DescriptorSet vkSet = m_marchSets[frameIdx].getDescriptorSet();
        const auto bufInfo = [](const Buffer& b) { return vk::DescriptorBufferInfo{ .buffer = b.getBuffer(), .range = vk::WholeSize }; };
        oc::array<DescriptorSetUpdateInfo, 15> updates{
            DescriptorSetUpdateInfo{ .binding = 0, .type = vk::DescriptorType::eUniformBuffer, .bufferInfos = { uboInfo } },
            DescriptorSetUpdateInfo{ .binding = 13, .type = vk::DescriptorType::eStorageBuffer, .bufferInfos = { bufInfo(params.giGridDataBuffer) } },
            DescriptorSetUpdateInfo{ .binding = 11, .type = vk::DescriptorType::eCombinedImageSampler,
                .imageInfos = { vk::DescriptorImageInfo{ .sampler = params.terrainSampler, .imageView = params.terrainView, .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal } } },
            DescriptorSetUpdateInfo{ .binding = 12, .type = vk::DescriptorType::eCombinedImageSampler,
                .imageInfos = { sampledGeneral(m_linearSampler, m_groundFog[m_groundFogCurrent].view) } },
            DescriptorSetUpdateInfo{ .binding = 8, .type = vk::DescriptorType::eStorageBuffer, .bufferInfos = { bufInfo(params.lightInfosBuffer) } },
            DescriptorSetUpdateInfo{ .binding = 9, .type = vk::DescriptorType::eStorageBuffer, .bufferInfos = { bufInfo(params.lightGridsBuffer) } },
            DescriptorSetUpdateInfo{ .binding = 10, .type = vk::DescriptorType::eStorageBuffer, .bufferInfos = { bufInfo(params.lightTableBuffer) } },
            DescriptorSetUpdateInfo{ .binding = 7, .type = vk::DescriptorType::eCombinedImageSampler, .imageInfos = { sampledGeneral(m_linearSampler, m_shadow.view) } },
            DescriptorSetUpdateInfo{ .binding = 1, .type = vk::DescriptorType::eCombinedImageSampler, .imageInfos = { sampledDepth(params.sceneDepthSampler, params.sceneDepthView) } },
            DescriptorSetUpdateInfo{ .binding = 2, .type = vk::DescriptorType::eStorageImage, .imageInfos = { imgInfoGeneral(m_marchColor.view) } },
            DescriptorSetUpdateInfo{ .binding = 3, .type = vk::DescriptorType::eStorageImage, .imageInfos = { imgInfoGeneral(m_marchDepth.view) } },
            DescriptorSetUpdateInfo{ .binding = 4, .type = vk::DescriptorType::eStorageBuffer, .bufferInfos = { vk::DescriptorBufferInfo{ .buffer = m_tables[frameIdx].getBuffer(), .range = vk::WholeSize } } },
            DescriptorSetUpdateInfo{ .binding = 6, .type = vk::DescriptorType::eCombinedImageSampler, .imageInfos = { sampledGeneral(params.cloudShadowSampler, params.cloudShadowView) } },
            DescriptorSetUpdateInfo{}, // [13] + [14] the GI volume: written only while it exists
            DescriptorSetUpdateInfo{},
        };
        if (!params.giVolume.empty())
            params.giVolume.fillUpdates(14, updates[13], updates[14]);
        commandBuffer.cmdUpdateDescriptorSets(m_marchPipeline.getPipelineLayout(), vk::PipelineBindPoint::eCompute, vkSet,
            oc::span<DescriptorSetUpdateInfo>(updates.data(), params.giVolume.empty() ? 13 : 15));
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, m_marchPipeline.getPipeline());
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_marchPipeline.getPipelineLayout(), 0, 1, &vkSet, 0, nullptr);
        const ViewPC pc{ .viewIndex = 0, .width = m_width, .height = m_height };
        cmd.pushConstants(m_marchPipeline.getPipelineLayout(), vk::ShaderStageFlagBits::eCompute, 0, sizeof(pc), &pc);
        cmd.dispatch(gx, gy, 1);
    }
    else
    { // -------- Temporal (read the march + accum[prev], write accum[cur]) --------
        const vk::DescriptorSet vkSet = m_temporalSets[frameIdx].getDescriptorSet();
        oc::array<DescriptorSetUpdateInfo, 8> updates{
            DescriptorSetUpdateInfo{ .binding = 0, .type = vk::DescriptorType::eUniformBuffer, .bufferInfos = { uboInfo } },
            DescriptorSetUpdateInfo{ .binding = 1, .type = vk::DescriptorType::eCombinedImageSampler, .imageInfos = { sampledGeneral(m_linearSampler, m_marchColor.view) } },
            DescriptorSetUpdateInfo{ .binding = 2, .type = vk::DescriptorType::eCombinedImageSampler, .imageInfos = { sampledGeneral(m_linearSampler, m_marchDepth.view) } },
            DescriptorSetUpdateInfo{ .binding = 3, .type = vk::DescriptorType::eCombinedImageSampler, .imageInfos = { sampledGeneral(m_linearSampler, m_accumColor[prevFrame].view) } },
            DescriptorSetUpdateInfo{ .binding = 4, .type = vk::DescriptorType::eCombinedImageSampler, .imageInfos = { sampledGeneral(m_linearSampler, m_accumDepth[prevFrame].view) } },
            DescriptorSetUpdateInfo{ .binding = 5, .type = vk::DescriptorType::eStorageImage, .imageInfos = { imgInfoGeneral(m_accumColor[frameIdx].view) } },
            DescriptorSetUpdateInfo{ .binding = 6, .type = vk::DescriptorType::eStorageImage, .imageInfos = { imgInfoGeneral(m_accumDepth[frameIdx].view) } },
            DescriptorSetUpdateInfo{ .binding = 7, .type = vk::DescriptorType::eCombinedImageSampler, .imageInfos = { sampledDepth(params.sceneDepthSampler, params.sceneDepthView) } },
        };
        commandBuffer.cmdUpdateDescriptorSets(m_temporalPipeline.getPipelineLayout(), vk::PipelineBindPoint::eCompute, vkSet, updates);
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, m_temporalPipeline.getPipeline());
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_temporalPipeline.getPipelineLayout(), 0, 1, &vkSet, 0, nullptr);
        const ViewPC pc{ .viewIndex = 0, .width = m_width, .height = m_height };
        cmd.pushConstants(m_temporalPipeline.getPipelineLayout(), vk::ShaderStageFlagBits::eCompute, 0, sizeof(pc), &pc);
        cmd.dispatch(gx, gy, 1);
    }
}

void SmokePipeline::recordApply(CommandBuffer& commandBuffer, uint32 frameIdx, const ApplyParams& params)
{
    assert(hasImages());
    vk::CommandBuffer cmd = commandBuffer.getCommandBuffer();
    const uint32 viewIndex = 0;
    const vk::DescriptorSet vkSet = m_applySets[frameIdx].getDescriptorSet();
    auto uboInfo = vk::DescriptorBufferInfo{ .buffer = params.ubo.getBuffer(), .range = RendererVKLayout::UBO_RANGE };
    oc::array<DescriptorSetUpdateInfo, 6> updates{
        DescriptorSetUpdateInfo{ .binding = 0, .type = vk::DescriptorType::eUniformBuffer, .bufferInfos = { uboInfo } },
        DescriptorSetUpdateInfo{ .binding = 1, .type = vk::DescriptorType::eCombinedImageSampler, .imageInfos = { sampledDepth(params.sceneDepthSampler, params.sceneDepthView) } },
        DescriptorSetUpdateInfo{ .binding = 2, .type = vk::DescriptorType::eCombinedImageSampler, .imageInfos = { sampledGeneral(m_linearSampler, m_accumColor[frameIdx].view) } },
        DescriptorSetUpdateInfo{ .binding = 3, .type = vk::DescriptorType::eCombinedImageSampler, .imageInfos = { sampledGeneral(m_linearSampler, m_accumDepth[frameIdx].view) } },
        DescriptorSetUpdateInfo{ .binding = 4, .type = vk::DescriptorType::eCombinedImageSampler, .imageInfos = { sampledGeneral(params.fogSampler, params.fogIntegratedView) } },
        DescriptorSetUpdateInfo{ .binding = 5, .type = vk::DescriptorType::eCombinedImageSampler, .imageInfos = { sampledGeneral(params.fogSampler, params.fogAerialView) } },
    };
    commandBuffer.cmdUpdateDescriptorSets(m_applyPipeline.getPipelineLayout(), vk::PipelineBindPoint::eGraphics, vkSet, updates);
    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, m_applyPipeline.getPipeline());
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, m_applyPipeline.getPipelineLayout(), 0, 1, &vkSet, 0, nullptr);
    cmd.pushConstants(m_applyPipeline.getPipelineLayout(), vk::ShaderStageFlagBits::eFragment, 0, sizeof(uint32), &viewIndex);
    cmd.draw(3, 1, 0, 0);
}
