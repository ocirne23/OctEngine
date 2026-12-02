module RendererVK;

import Core;
import Core.glm;
import File;
import :Device;
import :Allocator;
import :CommandBuffer;
import :SmokePipeline;

namespace
{
    constexpr vk::Format DENSITY_FORMAT = vk::Format::eR16Sfloat;
    // Mips 0..3: down to one texel per brick. Every one is an exact 2x2x2 mean (a box is whole bricks); a coarser mip of
    // a box that is not a power of two in bricks is not.
    constexpr uint32 MIP_LEVELS = 4;
    static_assert((1u << (MIP_LEVELS - 1)) == RendererVKLayout::SMOKE_BRICK_CELLS);
    // The clouds' half-res layout. Color: rgb = in-scatter, a = transmittance. Depth: log2 distances (first hit, weighted,
    // limit) + steps.
    constexpr vk::Format MARCH_FORMAT = vk::Format::eR16G16B16A16Sfloat;

    struct FillPC // smoke_fill.cs.glsl
    {
        glm::uvec3 cells;
        uint32 seed;
    };
    constexpr vk::Format VELOCITY_FORMAT = vk::Format::eR16G16B16A16Sfloat;
    struct SimPC // smoke_sim.cs.glsl
    {
        glm::vec4 box;    // xyz = the box's min corner, w = the density cell size
        glm::vec4 wind;   // xyz = the wind, w = dt
        glm::vec4 source; // xyz = the centre, w = the radius
        glm::vec4 forces; // buoyancy, the pull toward the wind this step, turbulence, time
        glm::vec4 rates;  // the density kept, the source's density, the velocity kept (all this step), 1 / the turbulence size
        glm::vec4 extra;  // the vorticity confinement's strength, the smoke's weight, the temperature kept and the source's heat (this step)
        glm::uvec4 cells; // xyz = the density cells, w = the disturber count
        uint64 disturbers;
    };
    static_assert(sizeof(SimPC) == 120 && offsetof(SimPC, disturbers) == 112);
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
        glm::vec4 flow;  // cascade 0's texel, dt, "Flow", the wind's scale
        glm::vec4 rates; // the formation this step, the thickness kept this step, the max thickness, the regional weight
        float rest;      // the thickness at rest
        float isNew;     // > 0.5: a new map
        float relief;    // "Start relief" (m)
    };
    struct MarchPC // smoke_march.cs.glsl
    {
        uint32 viewIndex;
        uint32 width;
        uint32 height;
        uint32 maxSteps;
        glm::vec3 albedo;
        float maxDistance;
        float stepCells;
        float anisotropy;
        float localLights;
        float localLightShadows;
    };
    static_assert(offsetof(MarchPC, albedo) == 16 && offsetof(MarchPC, stepCells) == 32 && offsetof(MarchPC, localLightShadows) == 44);
    struct TemporalPC // cloud_temporal.cs.glsl SMOKE_TEMPORAL
    {
        uint32 viewIndex;
        uint32 width;
        uint32 height;
        float historyWeight;
        float spatialFilter;
    };

    auto imgInfoGeneral(vk::ImageView view) { return vk::DescriptorImageInfo{ .imageView = view, .imageLayout = vk::ImageLayout::eGeneral }; }
    auto sampledGeneral(vk::Sampler s, vk::ImageView v) { return vk::DescriptorImageInfo{ .sampler = s, .imageView = v, .imageLayout = vk::ImageLayout::eGeneral }; }
    auto sampledDepth(vk::Sampler s, vk::ImageView v) { return vk::DescriptorImageInfo{ .sampler = s, .imageView = v, .imageLayout = SCENE_DEPTH_SAMPLED_LAYOUT }; }

    vk::DescriptorSetLayoutBinding binding(uint32 idx, vk::DescriptorType type, vk::ShaderStageFlags stages = vk::ShaderStageFlagBits::eCompute, uint32 count = 1)
    {
        return vk::DescriptorSetLayoutBinding{ .binding = idx, .descriptorType = type, .descriptorCount = count, .stageFlags = stages };
    }

    vk::Sampler createSampler(float maxLod, const char* debugName)
    {
        vk::SamplerCreateInfo info{
            .magFilter = vk::Filter::eLinear,
            .minFilter = vk::Filter::eLinear,
            .mipmapMode = vk::SamplerMipmapMode::eLinear,
            .addressModeU = vk::SamplerAddressMode::eClampToEdge,
            .addressModeV = vk::SamplerAddressMode::eClampToEdge,
            .addressModeW = vk::SamplerAddressMode::eClampToEdge,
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

void SmokePipeline::buildFillLayout(ComputePipelineLayout& layout)
{
    layout.computeShaderDebugFilePath = "Shaders/Sky/smoke_fill.cs.glsl";
    layout.computeShaderText = FileSystem::readFileStr(layout.computeShaderDebugFilePath);
    layout.descriptorSetLayoutBindings.push_back(binding(0, vk::DescriptorType::eStorageImage));
    layout.pushConstantRanges.push_back(vk::PushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eCompute, .offset = 0, .size = sizeof(FillPC) });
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
    b.push_back(binding(12, vk::DescriptorType::eCombinedImageSampler)); // the ground fog's thickness map    layout.pushConstantRanges.push_back(vk::PushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eCompute, .offset = 0, .size = sizeof(MarchPC) });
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
    layout.pushConstantRanges.push_back(vk::PushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eCompute, .offset = 0, .size = sizeof(TemporalPC) });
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
    ComputePipelineLayout fillLayout;     buildFillLayout(fillLayout);         m_fillPipeline.initialize(fillLayout);
    for (uint32 pass = 0; pass < NUM_SIM_PASSES; ++pass)
    {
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
    for (uint32 f = 0; f < RendererVKLayout::NUM_FRAMES_IN_FLIGHT; ++f)
    {
        m_fillSets[f].initialize(m_fillPipeline.getDescriptorSetLayout(), "Smoke.fill");
        m_shadowSets[f].initialize(m_shadowPipeline.getDescriptorSetLayout(), "Smoke.shadow");
        m_groundSets[f].initialize(m_groundPipeline.getDescriptorSetLayout(), "Smoke.ground");
        m_groundFogSets[f].initialize(m_groundFogPipeline.getDescriptorSetLayout(), "Smoke.groundFog");
        m_marchSets[f].initialize(m_marchPipeline.getDescriptorSetLayout(), "Smoke.march");
        m_temporalSets[f].initialize(m_temporalPipeline.getDescriptorSetLayout(), "Smoke.temporal");
        m_applySets[f].initialize(m_applyPipeline.getDescriptorSetLayout(), "Smoke.apply");
        m_tables[f].initialize(sizeof(RendererVKLayout::SmokeVolumes), vk::BufferUsageFlagBits2::eStorageBuffer,
            vk::MemoryPropertyFlagBits::eHostVisible, false, "SmokeVolumes", BufferHostAccess::eSequentialWrite);
        m_mappedTables[f] = m_tables[f].mapMemory<RendererVKLayout::SmokeVolumes>();
        m_disturbers[f].initialize(sizeof(RendererVKLayout::SmokeDisturber) * RendererVKLayout::MAX_SMOKE_DISTURBERS,
            vk::BufferUsageFlagBits2::eStorageBuffer | vk::BufferUsageFlagBits2::eShaderDeviceAddress,
            vk::MemoryPropertyFlagBits::eHostVisible, false, "SmokeDisturbers", BufferHostAccess::eSequentialWrite);
        m_mappedDisturbers[f] = m_disturbers[f].mapMemory<RendererVKLayout::SmokeDisturber>();
    }
    markTableDirty();
    markVolumeSetDirty();
    m_sampler = createSampler(float(MIP_LEVELS - 1), "Smoke");
    m_linearSampler = createSampler(0.0f, "Smoke.linear");

    // The free slots' texture (one brick), the sun optical-depth volume and the ground fog's two maps: to GENERAL and
    // cleared to 0, once.
    createTexture(m_dummy, glm::uvec3(RendererVKLayout::SMOKE_BRICK_CELLS), 1, "Smoke/Dummy");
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
    ComputePipelineLayout fillLayout;     buildFillLayout(fillLayout);
    ComputePipelineLayout shadowLayout;   buildShadowLayout(shadowLayout);
    ComputePipelineLayout marchLayout;    buildMarchLayout(marchLayout);
    ComputePipelineLayout temporalLayout; buildTemporalLayout(temporalLayout);
    GraphicsPipelineLayout applyLayout;   buildApplyLayout(applyLayout);
    bool ok = m_fillPipeline.reloadShaders(fillLayout);
    for (uint32 pass = 0; pass < NUM_SIM_PASSES; ++pass)
    {
        ComputePipelineLayout simLayout;
        buildSimLayout(simLayout, pass);
        ok = m_simPipelines[pass].reloadShaders(simLayout) && ok;
    }
    ComputePipelineLayout groundLayout;
    buildGroundLayout(groundLayout);
    ok = m_groundPipeline.reloadShaders(groundLayout) && ok;
    ok = m_shadowPipeline.reloadShaders(shadowLayout) && ok;
    ComputePipelineLayout fogLayout;
    buildGroundFogLayout(fogLayout);
    ok = m_groundFogPipeline.reloadShaders(fogLayout) && ok;
    ok = m_marchPipeline.reloadShaders(marchLayout) && ok;
    ok = m_temporalPipeline.reloadShaders(temporalLayout) && ok;
    ok = m_applyPipeline.reloadShaders(sceneRenderPass, applyLayout) && ok;
    if (!ok)
        printf("SmokePipeline: shader reload failed, keeping previous pipeline(s)\n");
    for (uint32 slot = 0; slot < m_table.count; ++slot)
    {
        if (isUsed(slot) && m_volumes[slot].isNoise)
            fillNoise(slot, m_volumes[slot].noiseSeed); // a generator edit takes effect at once
    }
}

SmokePipeline::~SmokePipeline()
{
    for (Volume& volume : m_volumes)
        destroyTexture(volume);
    for (Retired& retired : m_retired)
    {
        destroyTexture(retired.volume);
        if (retired.sim)
            destroySim(*retired.sim);
    }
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

// ---- The store ----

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
    if (volume.sim)
        destroySim(*volume.sim);
    vk::Device vkDevice = Globals::device.getDevice();
    vkDevice.destroyImageView(volume.view);
    vkDevice.destroyImageView(volume.storageView);
    Globals::gpuAllocator.destroyImage(volume.image, volume.memory);
    volume = Volume{};
}

uint32 SmokePipeline::createVolume(const glm::ivec3& minBrick, const glm::uvec3& bricks, uint32 lod, float extinction)
{
    assert(lod <= RendererVKLayout::SMOKE_MAX_LOD);
    assert(glm::all(glm::greaterThan(bricks, glm::uvec3(0))) && glm::all(glm::lessThanEqual(bricks, glm::uvec3(RendererVKLayout::SMOKE_MAX_BRICKS))));
    uint32 slot = 0;
    while (slot < RendererVKLayout::MAX_SMOKE_VOLUMES && isUsed(slot))
        ++slot;
    if (slot == RendererVKLayout::MAX_SMOKE_VOLUMES)
        return INVALID_SLOT;

    Volume& volume = m_volumes[slot];
    createTexture(volume, bricks * RendererVKLayout::SMOKE_BRICK_CELLS, MIP_LEVELS, oc::format("Smoke/Volume{}", slot).c_str());

    const float cell = cellSize(lod);
    const float brick = cell * float(RendererVKLayout::SMOKE_BRICK_CELLS);
    RendererVKLayout::SmokeVolumeInfo& entry = m_table.volumes[slot];
    entry.boxMin = glm::vec3(minBrick) * brick;
    entry.cellSize = cell;
    entry.invSize = 1.0f / (glm::vec3(volume.cells) * cell);
    entry.extinction = extinction;
    m_table.count = oc::max(m_table.count, slot + 1);
    markTableDirty();
    markVolumeSetDirty();
    return slot;
}

void SmokePipeline::destroyVolume(uint32 slot)
{
    assert(slot < RendererVKLayout::MAX_SMOKE_VOLUMES && isUsed(slot));
    Volume& volume = m_volumes[slot];
    if (volume.fillPending)
        --m_fillsPending;
    if (volume.sim)
        --m_simCount;
    m_retired.push_back(Retired{ .volume = oc::move(volume), .framesLeft = RendererVKLayout::NUM_FRAMES_IN_FLIGHT });
    volume = Volume{};
    m_table.volumes[slot] = RendererVKLayout::SmokeVolumeInfo{};
    while (m_table.count > 0 && !isUsed(m_table.count - 1))
        --m_table.count;
    markTableDirty();
    markVolumeSetDirty();
}

void SmokePipeline::setExtinction(uint32 slot, float extinction)
{
    assert(slot < RendererVKLayout::MAX_SMOKE_VOLUMES && isUsed(slot));
    if (m_table.volumes[slot].extinction == extinction)
        return;
    m_table.volumes[slot].extinction = extinction;
    markTableDirty();
}

void SmokePipeline::fillNoise(uint32 slot, uint32 seed)
{
    assert(slot < RendererVKLayout::MAX_SMOKE_VOLUMES && isUsed(slot));
    Volume& volume = m_volumes[slot];
    volume.noiseSeed = seed;
    volume.isNoise = true;
    if (!volume.fillPending)
    {
        volume.fillPending = true;
        ++m_fillsPending;
    }
}

void SmokePipeline::updateFrame(uint32 frameIdx)
{
    // A frame recorded before the destroy may still read the texture: both frame slots have retired since after
    // NUM_FRAMES_IN_FLIGHT presents.
    for (size_t i = 0; i < m_retired.size();)
    {
        if (--m_retired[i].framesLeft != 0)
        {
            ++i;
            continue;
        }
        destroyTexture(m_retired[i].volume);
        if (m_retired[i].sim)
            destroySim(*m_retired[i].sim);
        if (i + 1 != m_retired.size())
            m_retired[i] = oc::move(m_retired.back());
        m_retired.pop_back();
    }

    if ((m_tablesDirty & (1u << frameIdx)) == 0)
        return;
    m_tablesDirty &= ~(1u << frameIdx);
    const size_t bytes = offsetof(RendererVKLayout::SmokeVolumes, volumes) + m_table.count * sizeof(RendererVKLayout::SmokeVolumeInfo);
    memcpy(m_mappedTables[frameIdx].data(), &m_table, bytes);
    m_tables[frameIdx].flushMappedMemory(bytes);
}

// ONE fill per frame (one descriptor set per frame slot): the density into mip 0, then a blit chain down the mips.
void SmokePipeline::record(CommandBuffer& commandBuffer, uint32 frameIdx)
{
    uint32 slot = 0;
    while (slot < RendererVKLayout::MAX_SMOKE_VOLUMES && !m_volumes[slot].fillPending)
        ++slot;
    if (slot == RendererVKLayout::MAX_SMOKE_VOLUMES)
    {
        m_fillsPending = 0;
        return;
    }
    Volume& volume = m_volumes[slot];
    volume.fillPending = false;
    --m_fillsPending;

    vk::CommandBuffer cmd = commandBuffer.getCommandBuffer();
    // Every mip is written again, so the old contents go (UNDEFINED); earlier frames may still sample them.
    vk::ImageMemoryBarrier2 toGeneral{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eBlit,
        .dstAccessMask = vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eTransferWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eGeneral,
        .image = volume.image,
        .subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, volume.mipLevels, 0, 1 },
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &toGeneral });

    const vk::DescriptorSet vkSet = m_fillSets[frameIdx].getDescriptorSet();
    oc::array<DescriptorSetUpdateInfo, 1> updates{
        DescriptorSetUpdateInfo{ .binding = 0, .type = vk::DescriptorType::eStorageImage, .imageInfos = { imgInfoGeneral(volume.storageView) } },
    };
    commandBuffer.cmdUpdateDescriptorSets(m_fillPipeline.getPipelineLayout(), vk::PipelineBindPoint::eCompute, vkSet, updates);
    cmd.bindPipeline(vk::PipelineBindPoint::eCompute, m_fillPipeline.getPipeline());
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_fillPipeline.getPipelineLayout(), 0, 1, &vkSet, 0, nullptr);
    const FillPC pc{ .cells = volume.cells, .seed = volume.noiseSeed };
    cmd.pushConstants(m_fillPipeline.getPipelineLayout(), vk::ShaderStageFlagBits::eCompute, 0, sizeof(pc), &pc);
    const glm::uvec3 groups = volume.cells / 4u; // whole 4x4x4 workgroups: a box is whole bricks
    cmd.dispatch(groups.x, groups.y, groups.z);
    recordMips(cmd, volume);
}

// Ends with the barrier to the volume's readers.
void SmokePipeline::recordMips(vk::CommandBuffer cmd, const Volume& volume)
{
    for (uint32 mip = 1; mip < volume.mipLevels; ++mip)
    {
        // mip - 1 was written (by the fill, the simulation's copy or the previous blit) -> read by this blit.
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
    for (uint32 slot = 0; slot < RendererVKLayout::MAX_SMOKE_VOLUMES; ++slot)
        infos[slot] = sampledGeneral(m_sampler, m_volumes[slot].view ? m_volumes[slot].view : m_dummy.view);
    vk::WriteDescriptorSet write{ .dstSet = set, .dstBinding = binding, .descriptorCount = (uint32)infos.size(),
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = infos.data() };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

// ---- The simulation ----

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

void SmokePipeline::destroySim(SimState& sim)
{
    for (Image3D& image : sim.velocity)
        destroyImage3D(image);
    for (Image3D& image : sim.pressure)
        destroyImage3D(image);
    for (Image3D& image : sim.scratch)
        destroyImage3D(image);
    destroyImage3D(sim.divergence);
    destroyImage3D(sim.ground);
}

void SmokePipeline::setSimulated(uint32 slot, bool on)
{
    assert(slot < RendererVKLayout::MAX_SMOKE_VOLUMES && isUsed(slot));
    Volume& volume = m_volumes[slot];
    if (on == bool(volume.sim))
        return;
    if (!on)
    {
        // The state alone retires (a frame in flight may still run its passes): as a volume with no texture of its own.
        --m_simCount;
        Retired retired{ .framesLeft = RendererVKLayout::NUM_FRAMES_IN_FLIGHT };
        retired.sim = oc::move(volume.sim);
        m_retired.push_back(oc::move(retired));
        return;
    }

    ++m_simCount;
    volume.sim = oc::make_unique<SimState>();
    SimState& sim = *volume.sim;
    const oc::string name = oc::format("Smoke/Sim{}", slot);
    for (Image3D& image : sim.velocity)
        createImage3D(image, volume.cells, VELOCITY_FORMAT, (name + "/Velocity").c_str());
    for (Image3D& image : sim.pressure)
        createImage3D(image, volume.cells, DENSITY_FORMAT, (name + "/Pressure").c_str());
    for (Image3D& image : sim.scratch)
        createImage3D(image, volume.cells, DENSITY_FORMAT, (name + "/Density").c_str());
    createImage3D(sim.divergence, volume.cells, DENSITY_FORMAT, (name + "/Divergence").c_str());
    createImage3D(sim.ground, glm::uvec3(volume.cells.x, volume.cells.z, 0), DENSITY_FORMAT, (name + "/Ground").c_str());

    // One set per pass: binding 0 / 1 / 4 = the inputs, 2 = the output, 3 = the ground map (smoke_sim.cs.glsl). Written once.
    const vk::DescriptorImageInfo ground = sampledGeneral(m_linearSampler, sim.ground.view);
    const auto write = [this, &ground](DescriptorSet& set, uint32 pass, vk::DescriptorImageInfo a, vk::DescriptorImageInfo b, vk::DescriptorImageInfo c,
        vk::ImageView out)
    {
        set.initialize(m_simPipelines[pass].getDescriptorSetLayout(), "Smoke.sim");
        const vk::DescriptorImageInfo outInfo = imgInfoGeneral(out);
        const vk::WriteDescriptorSet writes[] = {
            { .dstSet = set.getDescriptorSet(), .dstBinding = 0, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &a },
            { .dstSet = set.getDescriptorSet(), .dstBinding = 1, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &b },
            { .dstSet = set.getDescriptorSet(), .dstBinding = 2, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage, .pImageInfo = &outInfo },
            { .dstSet = set.getDescriptorSet(), .dstBinding = 3, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &ground },
            { .dstSet = set.getDescriptorSet(), .dstBinding = 4, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &c },
        };
        Globals::device.getDevice().updateDescriptorSets(5, writes, 0, nullptr);
    };
    const auto linear = [this](const Image3D& image) { return sampledGeneral(m_linearSampler, image.view); };
    const vk::DescriptorImageInfo density = sampledGeneral(m_sampler, volume.view);
    const vk::DescriptorImageInfo v0 = linear(sim.velocity[0]), v1 = linear(sim.velocity[1]), v2 = linear(sim.velocity[2]);
    const vk::DescriptorImageInfo p0 = linear(sim.pressure[0]), p1 = linear(sim.pressure[1]), div = linear(sim.divergence);
    //    the set               pass  A        B                       C (or any image: not read)   the output
    write(sim.advectVelocitySet, 0,   v0,      v0,                     v0,                          sim.velocity[1].view);
    write(sim.forcesSet,         1,   v0,      v1,                     density,                     sim.velocity[2].view);
    write(sim.divergenceSet,     2,   v2,      v2,                     v2,                          sim.divergence.view);
    write(sim.jacobiSets[0],     3,   p0,      div,                    div,                         sim.pressure[1].view);
    write(sim.jacobiSets[1],     3,   p1,      div,                    div,                         sim.pressure[0].view);
    write(sim.projectSet,        4,   v2,      p0,                     p0,                          sim.velocity[0].view);
    write(sim.advectDensitySet,  5,   density, v0,                     v0,                          sim.scratch[0].view);
    write(sim.densitySet,        6,   density, linear(sim.scratch[0]), v0,                          sim.scratch[1].view);
}

void SmokePipeline::setSource(uint32 slot, const glm::vec3& position, float radius, float rate, float heat)
{
    assert(slot < RendererVKLayout::MAX_SMOKE_VOLUMES && isUsed(slot));
    m_volumes[slot].source = glm::vec4(position, glm::max(radius, 0.01f));
    m_volumes[slot].sourceRate = glm::max(rate, 0.0f);
    m_volumes[slot].sourceHeat = glm::max(heat, 0.0f);
}

void SmokePipeline::addDisturber(uint32 frameIdx, const RendererVKLayout::SmokeDisturber& disturber)
{
    const uint32 idx = oc::atomic_ref<uint32>(m_disturberCount).fetch_add(1);
    if (idx < RendererVKLayout::MAX_SMOKE_DISTURBERS)
        m_mappedDisturbers[frameIdx][idx] = disturber;
}

void SmokePipeline::flushDisturbers(uint32 frameIdx)
{
    m_disturberCount = oc::min(m_disturberCount, RendererVKLayout::MAX_SMOKE_DISTURBERS);
    if (m_disturberCount != 0)
        m_disturbers[frameIdx].flushMappedMemory(m_disturberCount * sizeof(RendererVKLayout::SmokeDisturber));
}

void SmokePipeline::recordSim(CommandBuffer& commandBuffer, uint32 frameIdx, const SimParams& params)
{
    vk::CommandBuffer cmd = commandBuffer.getCommandBuffer();
    const vk::ImageSubresourceRange range{ vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 };
    // Between two passes: the first one's storage writes -> the next one's reads and writes.
    const auto passBarrier = [&cmd]()
    {
        vk::MemoryBarrier2 barrier{
            .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eShaderSampledRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead | vk::AccessFlagBits2::eShaderStorageWrite,
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &barrier });
    };
    const uint32 iterations = oc::clamp(params.pressureIterations + (params.pressureIterations & 1u), 2u, 64u); // even: the result is pressure[0]

    // This frame's ground map: a state that has none yet, else the next simulated volume after the last one.
    const auto steps = [this](uint32 slot) { return m_volumes[slot].sim && !m_volumes[slot].fillPending; };
    uint32 groundSlot = INVALID_SLOT;
    for (uint32 slot = 0; slot < m_table.count && groundSlot == INVALID_SLOT; ++slot)
    {
        if (steps(slot) && !m_volumes[slot].sim->groundWritten)
            groundSlot = slot;
    }
    for (uint32 i = 1; i <= m_table.count && groundSlot == INVALID_SLOT; ++i)
    {
        const uint32 slot = (m_groundCursor + i) % m_table.count;
        if (steps(slot))
            groundSlot = m_groundCursor = slot;
    }

    for (uint32 slot = 0; slot < m_table.count; ++slot)
    {
        Volume& volume = m_volumes[slot];
        if (!steps(slot)) // a volume waits for its fill
            continue;
        SimState& sim = *volume.sim;
        if (!sim.cleared)
        {
            // The state starts at rest: every image to GENERAL and 0, the ground map to "no ground".
            sim.cleared = true;
            Image3D* images[] = { &sim.velocity[0], &sim.velocity[1], &sim.velocity[2], &sim.pressure[0], &sim.pressure[1], &sim.divergence,
                &sim.scratch[0], &sim.scratch[1], &sim.ground };
            for (Image3D* image : images)
            {
                const float value = image == &sim.ground ? NO_GROUND : 0.0f;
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
                cmd.clearColorImage(image->image, vk::ImageLayout::eGeneral, vk::ClearColorValue{ std::array<float, 4>{ value, value, value, value } }, { range });
            }
        }
        // In: the clears above, the volume's own fill / last copy and mips, the earlier frames' readers of the density,
        // the frame UBO's copy (the ground map pass).
        vk::MemoryBarrier2 toSim{
            .srcStageMask = vk::PipelineStageFlagBits2::eClear | vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader
                | vk::PipelineStageFlagBits2::eBlit | vk::PipelineStageFlagBits2::eCopy,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite | vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eShaderSampledRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead | vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eUniformRead,
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &toSim });

        const RendererVKLayout::SmokeVolumeInfo& info = m_table.volumes[slot];
        if (slot == groundSlot && params.ubo && params.terrainView)
        {
            sim.groundWritten = true;
            const vk::DescriptorSet vkSet = m_groundSets[frameIdx].getDescriptorSet();
            oc::array<DescriptorSetUpdateInfo, 3> updates{
                DescriptorSetUpdateInfo{ .binding = 0, .type = vk::DescriptorType::eUniformBuffer,
                    .bufferInfos = { vk::DescriptorBufferInfo{ .buffer = params.ubo->getBuffer(), .range = RendererVKLayout::UBO_RANGE } } },
                DescriptorSetUpdateInfo{ .binding = 1, .type = vk::DescriptorType::eCombinedImageSampler,
                    .imageInfos = { vk::DescriptorImageInfo{ .sampler = params.terrainSampler, .imageView = params.terrainView, .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal } } },
                DescriptorSetUpdateInfo{ .binding = 2, .type = vk::DescriptorType::eStorageImage, .imageInfos = { imgInfoGeneral(sim.ground.view) } },
            };
            commandBuffer.cmdUpdateDescriptorSets(m_groundPipeline.getPipelineLayout(), vk::PipelineBindPoint::eCompute, vkSet, updates);
            cmd.bindPipeline(vk::PipelineBindPoint::eCompute, m_groundPipeline.getPipeline());
            cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_groundPipeline.getPipelineLayout(), 0, 1, &vkSet, 0, nullptr);
            const glm::uvec2 size(volume.cells.x, volume.cells.z);
            const GroundPC groundPc{ .box = glm::vec4(info.boxMin, info.cellSize), .size = size };
            cmd.pushConstants(m_groundPipeline.getPipelineLayout(), vk::ShaderStageFlagBits::eCompute, 0, sizeof(groundPc), &groundPc);
            cmd.dispatch((size.x + 7) / 8, (size.y + 7) / 8, 1);
            passBarrier();
        }
        const SimPC pc{
            .box = glm::vec4(info.boxMin, info.cellSize),
            .wind = glm::vec4(params.wind, params.dt),
            .source = volume.source,
            .forces = glm::vec4(params.buoyancy, 1.0f - std::exp(-params.windDrag * params.dt), params.turbulence, params.time),
            .rates = glm::vec4(std::exp(-params.dissipation * params.dt), volume.sourceRate * params.dt, std::exp(-params.damping * params.dt),
                1.0f / params.turbulenceSize),
            .extra = glm::vec4(params.vorticity, params.weight, std::exp(-params.cooling * params.dt), volume.sourceHeat * params.dt),
            .cells = glm::uvec4(volume.cells, m_disturberCount),
            .disturbers = m_disturbers[frameIdx].getDeviceAddress(),
        };
        const glm::uvec3 groups = volume.cells / 4u; // 4x4x4 workgroups: a box is whole bricks
        const auto dispatch = [&](uint32 pass, DescriptorSet& set)
        {
            const ComputePipeline& pipeline = m_simPipelines[pass];
            const vk::DescriptorSet vkSet = set.getDescriptorSet();
            cmd.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline.getPipeline());
            cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, pipeline.getPipelineLayout(), 0, 1, &vkSet, 0, nullptr);
            cmd.pushConstants(pipeline.getPipelineLayout(), vk::ShaderStageFlagBits::eCompute, 0, sizeof(pc), &pc);
            cmd.dispatch(groups.x, groups.y, groups.z);
        };

        dispatch(0, sim.advectVelocitySet); // velocity[0] -> velocity[1] (the estimate)
        passBarrier();
        dispatch(1, sim.forcesSet);         // its correction + the forces -> velocity[2]
        passBarrier();
        dispatch(2, sim.divergenceSet);
        for (uint32 i = 0; i < iterations; ++i)
        {
            passBarrier();
            dispatch(3, sim.jacobiSets[i & 1u]);
        }
        passBarrier();
        dispatch(4, sim.projectSet);        // velocity[2] - grad pressure[0] -> velocity[0]
        passBarrier();
        dispatch(5, sim.advectDensitySet);  // the density -> scratch[0] (the estimate)
        passBarrier();
        dispatch(6, sim.densitySet);        // its correction, the decay, the source -> scratch[1]

        // scratch[1] -> the density's mip 0, then its mips.
        vk::MemoryBarrier2 toCopy{
            .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eShaderSampledRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eCopy,
            .dstAccessMask = vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eTransferWrite,
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &toCopy });
        const vk::ImageCopy2 region{
            .srcSubresource = { vk::ImageAspectFlagBits::eColor, 0, 0, 1 },
            .dstSubresource = { vk::ImageAspectFlagBits::eColor, 0, 0, 1 },
            .extent = { volume.cells.x, volume.cells.y, volume.cells.z },
        };
        cmd.copyImage2(vk::CopyImageInfo2{
            .srcImage = sim.scratch[1].image, .srcImageLayout = vk::ImageLayout::eGeneral,
            .dstImage = volume.image, .dstImageLayout = vk::ImageLayout::eGeneral,
            .regionCount = 1, .pRegions = &region });
        recordMips(cmd, volume);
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

    // WAR: the previous frames' readers (lit fragments, the smoke march) sampled the volume; the volumes' fills.
    vk::MemoryBarrier2 toClear{
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eBlit,
        .srcAccessMask = vk::AccessFlagBits2::eShaderSampledRead | vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eClear | vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eTransferWrite | vk::AccessFlagBits2::eShaderSampledRead,
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &toClear });
    // 0 = no smoke: a column that crosses no volume writes nothing (smoke_shadow.cs.glsl).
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
        .flow = glm::vec4(params.texel, params.dt, params.flow, params.windScale),
        .rates = glm::vec4(params.formation * params.dt, std::exp(-params.evaporation * params.dt), params.maxThickness, params.regional),
        .rest = params.evaporation > 0.0f ? oc::min(params.formation / params.evaporation, params.maxThickness) : params.maxThickness,
        .isNew = params.restart ? 1.0f : 0.0f,
        .relief = oc::max(params.startRelief, 0.5f),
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

void SmokePipeline::recordMarch(CommandBuffer& commandBuffer, uint32 frameIdx, const MarchParams& params)
{
    assert(hasImages());
    vk::CommandBuffer cmd = commandBuffer.getCommandBuffer();
    const uint32 prevFrame = (frameIdx + RendererVKLayout::NUM_FRAMES_IN_FLIGHT - 1) % RendererVKLayout::NUM_FRAMES_IN_FLIGHT;
    const uint32 gx = (m_width + 7) / 8;
    const uint32 gy = (m_height + 7) / 8;
    auto uboInfo = vk::DescriptorBufferInfo{ .buffer = params.ubo.getBuffer(), .range = RendererVKLayout::UBO_RANGE };

    updateVolumeArray(m_marchSets[frameIdx].getDescriptorSet(), 5, m_volumeSetsDirty, frameIdx);
    // In: this slot's images, last read by the previous use of this slot's apply (fragment) and by the other slot's
    // temporal pass (compute) - WAR before this frame's storage writes; the volumes' fills; the light grid (compute).
    vk::MemoryBarrier2 inputBarrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eBlit,
        .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eShaderSampledRead | vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead | vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eShaderStorageRead,
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &inputBarrier });

    { // -------- March --------
        const vk::DescriptorSet vkSet = m_marchSets[frameIdx].getDescriptorSet();
        const auto bufInfo = [](const Buffer& b) { return vk::DescriptorBufferInfo{ .buffer = b.getBuffer(), .range = vk::WholeSize }; };
        oc::array<DescriptorSetUpdateInfo, 12> updates{
            DescriptorSetUpdateInfo{ .binding = 0, .type = vk::DescriptorType::eUniformBuffer, .bufferInfos = { uboInfo } },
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
        };
        commandBuffer.cmdUpdateDescriptorSets(m_marchPipeline.getPipelineLayout(), vk::PipelineBindPoint::eCompute, vkSet, updates);
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, m_marchPipeline.getPipeline());
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_marchPipeline.getPipelineLayout(), 0, 1, &vkSet, 0, nullptr);
        const MarchPC pc{ .viewIndex = 0, .width = m_width, .height = m_height, .maxSteps = params.maxSteps, .albedo = params.albedo,
            .maxDistance = params.maxDistance, .stepCells = params.stepCells, .anisotropy = params.anisotropy,
            .localLights = params.localLights, .localLightShadows = params.localLightShadows ? 1.0f : 0.0f };
        cmd.pushConstants(m_marchPipeline.getPipelineLayout(), vk::ShaderStageFlagBits::eCompute, 0, sizeof(pc), &pc);
        cmd.dispatch(gx, gy, 1);
    }

    vk::MemoryBarrier2 marchToTemporal{
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &marchToTemporal });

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
        const TemporalPC pc{ .viewIndex = 0, .width = m_width, .height = m_height, .historyWeight = params.temporalBlend, .spatialFilter = params.spatialFilter };
        cmd.pushConstants(m_temporalPipeline.getPipelineLayout(), vk::ShaderStageFlagBits::eCompute, 0, sizeof(pc), &pc);
        cmd.dispatch(gx, gy, 1);
    }

    // accum[cur] -> the apply's fragment reads (and next frame's temporal, as history)
    vk::MemoryBarrier2 temporalToApply{
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &temporalToApply });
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
