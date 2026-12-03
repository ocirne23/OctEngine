module RendererVK;

import Core;
import File;
import :Device;
import :Allocator;
import :CommandBuffer;
import :Layout;
import Settings;

const OceanSprayParams& OceanSimulationPipeline::getSprayParams() const { return Globals::settings.oceanSpray; }

namespace
{
    // 2 complex values per texel. HALF: the passes are bound by memory traffic, the butterflies run in fp32
    // shared memory, and the maps they feed are RGBA16F anyway.
    constexpr vk::Format SPECTRUM_FORMAT = vk::Format::eR16G16B16A16Sfloat;
    constexpr vk::Format MAPS_FORMAT = vk::Format::eR16G16B16A16Sfloat;

    struct FoamPC { uint32 writeLayer; }; // foam ping/pong: write this layer, read the other
    struct WakePC { uint64 frame; uint32 writeLayer; uint32 _pad; }; // the slot's WakeFrame (device address); the state's ping/pong
    constexpr vk::Format WAKE_STATE_FORMAT = vk::Format::eR16G16Sfloat;

    // THE WAKE FIELD's constants.
    constexpr float c_wakeWaveTexels = 8.0f;   // a level's waves travel as a deep-water wave this many texels long
    constexpr float c_wakeSoftTexels = 1.5f;   // the finest footprint edge's half width, in level 0 texels (x 2 per softness)
    constexpr float c_wakeEdgeRate = 8.0f;     // 1/s: what the window's outer band takes of a wave that reaches it
    constexpr float c_wakeFadeSec = 5.0f;      // the readers' fade-out before the simulation stops
    constexpr float c_wakeMaxDt = 1.0f / 30.0f; // s: the longest step (a lower frame rate makes the wake slower)

    vk::ImageSubresourceRange allSubresources(uint32 mipLevels, uint32 layers)
    {
        return { vk::ImageAspectFlagBits::eColor, 0, mipLevels, 0, layers };
    }
}

OceanSimulationPipeline::~OceanSimulationPipeline()
{
    destroyImages();
}

void OceanSimulationPipeline::destroyImages()
{
    vk::Device vkDevice = Globals::device.getDevice();
    for (uint32 i = 0; i < 2; ++i)
    {
        if (m_spectrumView[i]) vkDevice.destroyImageView(m_spectrumView[i]);
        Globals::gpuAllocator.destroyImage(m_spectrumImage[i], m_spectrumMemory[i]);
        m_spectrumView[i] = nullptr; m_spectrumImage[i] = nullptr; m_spectrumMemory[i] = nullptr;
    }
    if (m_mapsView)     vkDevice.destroyImageView(m_mapsView);
    if (m_mapsMip0View) vkDevice.destroyImageView(m_mapsMip0View);
    Globals::gpuAllocator.destroyImage(m_mapsImage, m_mapsMemory);
    m_mapsView = nullptr; m_mapsMip0View = nullptr; m_mapsImage = nullptr; m_mapsMemory = nullptr;
    if (m_foamView) vkDevice.destroyImageView(m_foamView);
    Globals::gpuAllocator.destroyImage(m_foamImage, m_foamMemory);
    m_foamView = nullptr; m_foamImage = nullptr; m_foamMemory = nullptr;
    if (m_wakeView) vkDevice.destroyImageView(m_wakeView);
    Globals::gpuAllocator.destroyImage(m_wakeImage, m_wakeMemory);
    m_wakeView = nullptr; m_wakeImage = nullptr; m_wakeMemory = nullptr;
}

void OceanSimulationPipeline::buildWakeLayout(ComputePipelineLayout& layout)
{
    layout.computeShaderDebugFilePath = "Shaders/Ocean/ocean_wake.cs.glsl";
    layout.computeShaderText = FileSystem::readFileStr(layout.computeShaderDebugFilePath);
    auto& b = layout.descriptorSetLayoutBindings;
    b.push_back(vk::DescriptorSetLayoutBinding{ .binding = 0, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute }); // maps mip 0
    b.push_back(vk::DescriptorSetLayoutBinding{ .binding = 1, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute }); // the state
    layout.pushConstantRanges.push_back(vk::PushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eCompute, .offset = 0, .size = sizeof(WakePC) });
}

void OceanSimulationPipeline::buildSpectrumLayout(ComputePipelineLayout& layout)
{
    layout.computeShaderDebugFilePath = "Shaders/Ocean/ocean_spectrum.cs.glsl";
    layout.computeShaderText = FileSystem::readFileStr(layout.computeShaderDebugFilePath);
    auto& b = layout.descriptorSetLayoutBindings;
    b.push_back(vk::DescriptorSetLayoutBinding{ .binding = 0, .descriptorType = vk::DescriptorType::eUniformBuffer, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute });
    b.push_back(vk::DescriptorSetLayoutBinding{ .binding = 1, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute });
}

void OceanSimulationPipeline::buildFftLayout(ComputePipelineLayout& layout, bool columns)
{
    layout.computeShaderDebugFilePath = "Shaders/Ocean/ocean_fft.cs.glsl";
    layout.computeShaderText = FileSystem::readFileStr(layout.computeShaderDebugFilePath);
    if (columns)
        layout.defines.push_back({ "OCEAN_FFT_COLUMNS", "1" });
    auto& b = layout.descriptorSetLayoutBindings;
    b.push_back(vk::DescriptorSetLayoutBinding{ .binding = 0, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute });
    b.push_back(vk::DescriptorSetLayoutBinding{ .binding = 1, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute });
}

void OceanSimulationPipeline::buildFoamLayout(ComputePipelineLayout& layout)
{
    layout.computeShaderDebugFilePath = "Shaders/Ocean/ocean_foam.cs.glsl";
    layout.computeShaderText = FileSystem::readFileStr(layout.computeShaderDebugFilePath);
    auto& b = layout.descriptorSetLayoutBindings;
    b.push_back(vk::DescriptorSetLayoutBinding{ .binding = 0, .descriptorType = vk::DescriptorType::eUniformBuffer, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute });
    b.push_back(vk::DescriptorSetLayoutBinding{ .binding = 1, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute });
    b.push_back(vk::DescriptorSetLayoutBinding{ .binding = 2, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute });
    b.push_back(vk::DescriptorSetLayoutBinding{ .binding = 3, .descriptorType = vk::DescriptorType::eCombinedImageSampler, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute });
    layout.pushConstantRanges.push_back(vk::PushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eCompute, .offset = 0, .size = sizeof(FoamPC) });
}

void OceanSimulationPipeline::buildSprayLayout(ComputePipelineLayout& layout)
{
    layout.computeShaderDebugFilePath = "Shaders/Ocean/ocean_spray.cs.glsl";
    layout.computeShaderText = FileSystem::readFileStr(layout.computeShaderDebugFilePath);
    auto& b = layout.descriptorSetLayoutBindings;
    b.push_back(vk::DescriptorSetLayoutBinding{ .binding = 0, .descriptorType = vk::DescriptorType::eUniformBuffer, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute });
    b.push_back(vk::DescriptorSetLayoutBinding{ .binding = 1, .descriptorType = vk::DescriptorType::eCombinedImageSampler, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute }); // ocean maps
    b.push_back(vk::DescriptorSetLayoutBinding{ .binding = 2, .descriptorType = vk::DescriptorType::eCombinedImageSampler, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute }); // terrain data
    b.push_back(vk::DescriptorSetLayoutBinding{ .binding = 3, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute }); // particle counters
    b.push_back(vk::DescriptorSetLayoutBinding{ .binding = 4, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute }); // spawn requests
    // Binding 2 (terrain-data cascades) is a ping-pong pair rewritten per frame by updateTerrainDescriptor.
    layout.descriptorBindingFlags.resize(b.size());
    layout.descriptorBindingFlags[2] = vk::DescriptorBindingFlagBits::eUpdateAfterBind;
}

void OceanSimulationPipeline::updateTerrainDescriptor(uint32 frameIdx, vk::ImageView terrainView, vk::Sampler terrainSampler)
{
    vk::DescriptorImageInfo imageInfo{ .sampler = terrainSampler, .imageView = terrainView, .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
    vk::WriteDescriptorSet write{ .dstSet = m_spraySets[frameIdx].getDescriptorSet(), .dstBinding = 2, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void OceanSimulationPipeline::createImages()
{
    vk::Device vkDevice = Globals::device.getDevice();

    for (uint32 i = 0; i < 2; ++i)
    {
        vk::ImageCreateInfo info{
            .imageType = vk::ImageType::e2D,
            .format = SPECTRUM_FORMAT,
            .extent = { i == 0 ? N / 2 : N, N / 2, 1 }, // the spectrum's non-zero block; the row FFT's result

            .mipLevels = 1,
            .arrayLayers = SPECTRUM_LAYERS,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eStorage,
            .sharingMode = vk::SharingMode::eExclusive,
            .initialLayout = vk::ImageLayout::eUndefined,
        };
        (void)Globals::gpuAllocator.createImage(info, m_spectrumImage[i], m_spectrumMemory[i], "OceanSpectrum");
        vk::ImageViewCreateInfo viewInfo{
            .image = m_spectrumImage[i],
            .viewType = vk::ImageViewType::e2DArray,
            .format = SPECTRUM_FORMAT,
            .subresourceRange = allSubresources(1, SPECTRUM_LAYERS),
        };
        auto viewResult = vkDevice.createImageView(viewInfo);
        assert(viewResult.result == vk::Result::eSuccess);
        m_spectrumView[i] = viewResult.value;
        Globals::device.setDebugName(m_spectrumView[i], "OceanSpectrum");
    }

    m_mapsMipLevels = 1;
    for (uint32 s = N; s > 1; s >>= 1)
        ++m_mapsMipLevels;
    vk::ImageCreateInfo mapsInfo{
        .imageType = vk::ImageType::e2D,
        .format = MAPS_FORMAT,
        .extent = { N, N, 1 },
        .mipLevels = m_mapsMipLevels,
        .arrayLayers = MAPS_LAYERS,
        .samples = vk::SampleCountFlagBits::e1,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
        .sharingMode = vk::SharingMode::eExclusive,
        .initialLayout = vk::ImageLayout::eUndefined,
    };
    (void)Globals::gpuAllocator.createImage(mapsInfo, m_mapsImage, m_mapsMemory, "OceanMaps");
    vk::ImageViewCreateInfo mapsViewInfo{
        .image = m_mapsImage,
        .viewType = vk::ImageViewType::e2DArray,
        .format = MAPS_FORMAT,
        .subresourceRange = allSubresources(m_mapsMipLevels, MAPS_LAYERS),
    };
    auto mapsViewResult = vkDevice.createImageView(mapsViewInfo);
    assert(mapsViewResult.result == vk::Result::eSuccess);
    m_mapsView = mapsViewResult.value;
    Globals::device.setDebugName(m_mapsView, "OceanMaps");
    mapsViewInfo.subresourceRange.levelCount = 1;
    auto mip0Result = vkDevice.createImageView(mapsViewInfo);
    assert(mip0Result.result == vk::Result::eSuccess);
    m_mapsMip0View = mip0Result.value;
    Globals::device.setDebugName(m_mapsMip0View, "OceanMaps.mip0");

    // The foam field's state: the foam amount per texel, two layers per level = ping/pong: the foam pass
    // reads last frame's slot and writes the other (frame slots alternate strictly, so the roles just follow
    // frameIdx & 1).
    constexpr uint32 FOAM_STATE_LAYERS = FOAM_LEVELS * 2;
    vk::ImageCreateInfo foamInfo{
        .imageType = vk::ImageType::e2D,
        .format = vk::Format::eR16Sfloat,
        .extent = { N, N, 1 },
        .mipLevels = 1,
        .arrayLayers = FOAM_STATE_LAYERS,
        .samples = vk::SampleCountFlagBits::e1,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferDst,
        .sharingMode = vk::SharingMode::eExclusive,
        .initialLayout = vk::ImageLayout::eUndefined,
    };
    (void)Globals::gpuAllocator.createImage(foamInfo, m_foamImage, m_foamMemory, "OceanFoam");
    vk::ImageViewCreateInfo foamViewInfo{
        .image = m_foamImage,
        .viewType = vk::ImageViewType::e2DArray,
        .format = vk::Format::eR16Sfloat,
        .subresourceRange = allSubresources(1, FOAM_STATE_LAYERS),
    };
    auto foamViewResult = vkDevice.createImageView(foamViewInfo);
    assert(foamViewResult.result == vk::Result::eSuccess);
    m_foamView = foamViewResult.value;
    Globals::device.setDebugName(m_foamView, "OceanFoam");

    // The wake field's state: the waves' height and vertical velocity per texel, two layers per level = ping/pong (the
    // foam state's rule: the wake step reads the other slot's and writes this one's).
    vk::ImageCreateInfo wakeInfo{
        .imageType = vk::ImageType::e2D,
        .format = WAKE_STATE_FORMAT,
        .extent = { N, N, 1 },
        .mipLevels = 1,
        .arrayLayers = WAKE_LEVELS * 2,
        .samples = vk::SampleCountFlagBits::e1,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferDst,
        .sharingMode = vk::SharingMode::eExclusive,
        .initialLayout = vk::ImageLayout::eUndefined,
    };
    (void)Globals::gpuAllocator.createImage(wakeInfo, m_wakeImage, m_wakeMemory, "OceanWake");
    vk::ImageViewCreateInfo wakeViewInfo{
        .image = m_wakeImage,
        .viewType = vk::ImageViewType::e2DArray,
        .format = WAKE_STATE_FORMAT,
        .subresourceRange = allSubresources(1, WAKE_LEVELS * 2),
    };
    auto wakeViewResult = vkDevice.createImageView(wakeViewInfo);
    assert(wakeViewResult.result == vk::Result::eSuccess);
    m_wakeView = wakeViewResult.value;
    Globals::device.setDebugName(m_wakeView, "OceanWake");

    // One-time layout init: the spectra live in GENERAL forever; the maps rest in SHADER_READ_ONLY
    // between frames so the draw passes can sample them even before the first simulation ran; the foam
    // accumulator is cleared to zero (its previous-frame read feeds back into itself).
    {
        CommandBuffer init;
        init.initialize(vk::CommandBufferLevel::ePrimary, "Ocean.init");
        vk::CommandBuffer cmd = init.begin(true);
        oc::array<vk::ImageMemoryBarrier2, 4> barriers;
        for (uint32 i = 0; i < 2; ++i)
        {
            barriers[i] = vk::ImageMemoryBarrier2{
                .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
                .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                .dstAccessMask = vk::AccessFlagBits2::eShaderStorageRead | vk::AccessFlagBits2::eShaderStorageWrite,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eGeneral,
                .image = m_spectrumImage[i],
                .subresourceRange = allSubresources(1, SPECTRUM_LAYERS),
            };
        }
        barriers[2] = vk::ImageMemoryBarrier2{
            .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
            .dstStageMask = vk::PipelineStageFlagBits2::eVertexShader | vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .image = m_mapsImage,
            .subresourceRange = allSubresources(m_mapsMipLevels, MAPS_LAYERS),
        };
        barriers[3] = vk::ImageMemoryBarrier2{
            .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
            .dstStageMask = vk::PipelineStageFlagBits2::eClear,
            .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eTransferDstOptimal,
            .image = m_foamImage,
            .subresourceRange = allSubresources(1, FOAM_STATE_LAYERS),
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = (uint32)barriers.size(), .pImageMemoryBarriers = barriers.data() });

        const vk::ClearColorValue zero{ std::array<float, 4>{ 0.0f, 0.0f, 0.0f, 0.0f } }; // vk::ClearColorValue is spelled in std::array
        const vk::ImageSubresourceRange foamRange = allSubresources(1, FOAM_STATE_LAYERS);
        cmd.clearColorImage(m_foamImage, vk::ImageLayout::eTransferDstOptimal, &zero, 1, &foamRange);

        vk::ImageMemoryBarrier2 foamToGeneral{
            .srcStageMask = vk::PipelineStageFlagBits2::eClear,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderStorageRead | vk::AccessFlagBits2::eShaderStorageWrite,
            .oldLayout = vk::ImageLayout::eTransferDstOptimal,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = m_foamImage,
            .subresourceRange = allSubresources(1, FOAM_STATE_LAYERS),
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &foamToGeneral });

        // The wake field's state: at rest (0), GENERAL for life, like the foam's.
        const vk::ImageSubresourceRange wakeRange = allSubresources(1, WAKE_LEVELS * 2);
        const vk::ImageMemoryBarrier2 wakeToClear{
            .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
            .dstStageMask = vk::PipelineStageFlagBits2::eClear,
            .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eTransferDstOptimal,
            .image = m_wakeImage,
            .subresourceRange = wakeRange,
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &wakeToClear });
        cmd.clearColorImage(m_wakeImage, vk::ImageLayout::eTransferDstOptimal, &zero, 1, &wakeRange);
        const vk::ImageMemoryBarrier2 wakeToGeneral{
            .srcStageMask = vk::PipelineStageFlagBits2::eClear,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderStorageRead | vk::AccessFlagBits2::eShaderStorageWrite,
            .oldLayout = vk::ImageLayout::eTransferDstOptimal,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = m_wakeImage,
            .subresourceRange = wakeRange,
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &wakeToGeneral });
        init.end();
        init.submitGraphics();
        (void)Globals::device.graphicsQueueWaitIdle();
    }
}

void OceanSimulationPipeline::initialize()
{
    m_mapsSampler.initialize(); // repeat + trilinear + aniso: exactly what tiled, mipped water maps want
    createImages();

    // Displacement readback: per frame slot, GPU-written (transfer dst), host-read for buoyancy.
    // Coherent so the fence wait alone makes the copy visible (no invalidate path in Buffer), and
    // CACHED where the device has such a type (the ocean job reads all ~384 KB every frame). The RANDOM
    // access hint only PREFERS a cached type, so it is required explicitly when one exists. Measured:
    // no change on the dev machine (VMA had picked a cached type already) - the ~0.1 ms copy is the
    // GPU-written data coming from DRAM, not the memory type.
    // Zeroed so pre-first-simulation reads decode as flat water instead of garbage waves.
    constexpr vk::DeviceSize readbackBytes = (vk::DeviceSize)READBACK_RES * READBACK_RES * CASCADES * 4 * sizeof(uint16);
    vk::MemoryPropertyFlags readbackFlags = vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent;
    {
        const vk::MemoryPropertyFlags cached = readbackFlags | vk::MemoryPropertyFlagBits::eHostCached;
        const vk::PhysicalDeviceMemoryProperties memory = Globals::device.getPhysicalDevice().getMemoryProperties();
        for (uint32 t = 0; t < memory.memoryTypeCount; ++t)
            if ((memory.memoryTypes[t].propertyFlags & cached) == cached)
            {
                readbackFlags = cached;
                break;
            }
    }
    for (uint32 i = 0; i < RendererVKLayout::NUM_FRAMES_IN_FLIGHT; ++i)
    {
        (void)m_readbackBuffers[i].initialize(readbackBytes, vk::BufferUsageFlagBits2::eTransferDst,
            readbackFlags, false, "OceanReadback");
        m_readbackMapped[i] = m_readbackBuffers[i].mapMemory();
        memset(m_readbackMapped[i].data(), 0, m_readbackMapped[i].size());
    }

    ComputePipelineLayout spectrumLayout;
    buildSpectrumLayout(spectrumLayout);
    m_spectrumPipeline.initialize(spectrumLayout);
    ComputePipelineLayout fftRowsLayout;
    buildFftLayout(fftRowsLayout, false);
    m_fftRowsPipeline.initialize(fftRowsLayout);
    ComputePipelineLayout fftColumnsLayout;
    buildFftLayout(fftColumnsLayout, true);
    m_fftColumnsPipeline.initialize(fftColumnsLayout);
    ComputePipelineLayout foamLayout;
    buildFoamLayout(foamLayout);
    m_foamPipeline.initialize(foamLayout);
    ComputePipelineLayout sprayLayout;
    buildSprayLayout(sprayLayout);
    m_sprayPipeline.initialize(sprayLayout);
    ComputePipelineLayout wakeLayout;
    buildWakeLayout(wakeLayout);
    m_wakePipeline.initialize(wakeLayout);
    m_wakeBins.resize(sizeof(RendererVKLayout::WakeFrame::bins) / sizeof(uint32));
    m_wakeOrder.reserve(RendererVKLayout::MAX_DISTURBERS);

    for (uint32 i = 0; i < RendererVKLayout::NUM_FRAMES_IN_FLIGHT; ++i)
    {
        // The wake step's frame: idle until prepareWakeFrame says otherwise (the pass reads params.x first).
        (void)m_wakeFrames[i].initialize(sizeof(RendererVKLayout::WakeFrame),
            vk::BufferUsageFlagBits2::eStorageBuffer | vk::BufferUsageFlagBits2::eShaderDeviceAddress,
            vk::MemoryPropertyFlagBits::eHostVisible, false, "OceanWakeFrame", BufferHostAccess::eSequentialWrite);
        m_mappedWakeFrames[i] = m_wakeFrames[i].mapMemory<RendererVKLayout::WakeFrame>().data();
        m_mappedWakeFrames[i]->params = glm::vec4(0.0f);
        m_wakeFrames[i].flushMappedMemory(sizeof(glm::vec4));
        m_wakeFrameIdle[i] = true;
        m_wakeSets[i].initialize(m_wakePipeline.getDescriptorSetLayout(), "Ocean.wake");
        m_spectrumSets[i].initialize(m_spectrumPipeline.getDescriptorSetLayout(), "Ocean.spectrum");
        m_fftRowsSets[i].initialize(m_fftRowsPipeline.getDescriptorSetLayout(), "Ocean.fftRows");
        m_fftColumnsSets[i].initialize(m_fftColumnsPipeline.getDescriptorSetLayout(), "Ocean.fftColumns");
        m_foamSets[i].initialize(m_foamPipeline.getDescriptorSetLayout(), "Ocean.foam");
        m_spraySets[i].initialize(m_sprayPipeline.getDescriptorSetLayout(), "Ocean.spray");
    }
}

void OceanSimulationPipeline::reloadShaders()
{
    ComputePipelineLayout spectrumLayout;
    buildSpectrumLayout(spectrumLayout);
    if (!m_spectrumPipeline.reloadShaders(spectrumLayout))
        printf("OceanSimulationPipeline: spectrum shader reload failed, keeping previous pipeline\n");
    ComputePipelineLayout fftRowsLayout;
    buildFftLayout(fftRowsLayout, false);
    if (!m_fftRowsPipeline.reloadShaders(fftRowsLayout))
        printf("OceanSimulationPipeline: fft (rows) shader reload failed, keeping previous pipeline\n");
    ComputePipelineLayout fftColumnsLayout;
    buildFftLayout(fftColumnsLayout, true);
    if (!m_fftColumnsPipeline.reloadShaders(fftColumnsLayout))
        printf("OceanSimulationPipeline: fft (columns) shader reload failed, keeping previous pipeline\n");
    ComputePipelineLayout foamLayout;
    buildFoamLayout(foamLayout);
    if (!m_foamPipeline.reloadShaders(foamLayout))
        printf("OceanSimulationPipeline: foam shader reload failed, keeping previous pipeline\n");
    ComputePipelineLayout sprayLayout;
    buildSprayLayout(sprayLayout);
    if (!m_sprayPipeline.reloadShaders(sprayLayout))
        printf("OceanSimulationPipeline: spray shader reload failed, keeping previous pipeline\n");
    ComputePipelineLayout wakeLayout;
    buildWakeLayout(wakeLayout);
    if (!m_wakePipeline.reloadShaders(wakeLayout))
        printf("OceanSimulationPipeline: wake shader reload failed, keeping previous pipeline\n");
}

// ---- THE WAKE FIELD ----

void OceanSimulationPipeline::advanceWakeField(const glm::vec3& focus, float dt)
{
    const OceanWakeParams& w = Globals::settings.oceanWake;
    const float texel0 = glm::clamp(w.texel, 0.03125f, 1.0f);
    // The windows follow the focus while the sim clock runs; a new texel addresses them again (prepareWakeFrame then
    // starts the state over: m_wakeStateTexel).
    if (m_wakeWindowsValid && texel0 == m_wakeTexel && !(dt > 0.0f))
        return;
    m_wakeTexel = texel0;
    m_wakeWindowsValid = true;
    for (uint32 level = 0; level < WAKE_LEVELS; ++level)
    {
        const float texel = texel0 * (float)(1u << (2 * level));
        const glm::ivec2 origin = glm::ivec2(glm::floor(glm::vec2(focus.x, focus.z) / texel)) - glm::ivec2((int)(N / 2));
        m_wakeOriginCells[level] = origin;
        m_wakeLevels[level] = glm::vec4(glm::vec2(origin) * texel, 1.0f / (texel * (float)N), texel);
    }
}

void OceanSimulationPipeline::prepareWakeFrame(uint32 frameIdx, oc::span<const RendererVKLayout::Disturber> bodies, float dt)
{
    using namespace RendererVKLayout;
    const OceanWakeParams& w = Globals::settings.oceanWake;
    WakeFrame& frame = *m_mappedWakeFrames[frameIdx]; // write-combined: written in order, never read
    const auto idle = [&]
    {
        m_wakeRunning = false;
        m_wakeOutputValid = false;
        m_wakeWeight = 0.0f;
        if (!m_wakeFrameIdle[frameIdx])
        {
            frame.params = glm::vec4(0.0f);
            m_wakeFrames[frameIdx].flushMappedMemory(sizeof(glm::vec4));
            m_wakeFrameIdle[frameIdx] = true;
        }
    };
    if (!w.enabled || !m_oceanParams.enabled || !m_wakeWindowsValid)
    {
        m_wakeIdleSec = 1.0e9f;
        idle();
        return;
    }

    // ---- The stamps: the disturbers in the water, inside the coarsest window, the largest first ----
    const float texel0 = m_wakeTexel;
    const float coarseTexel = m_wakeLevels[WAKE_LEVELS - 1].w;
    const glm::vec2 coarseMin = glm::vec2(m_wakeLevels[WAKE_LEVELS - 1]);
    const glm::vec2 coarseMax = coarseMin + coarseTexel * (float)N;
    // The footprint softnesses (m): S[k] = the finest edge's half width x 2^k. Level l reads S[2l] (its share of the
    // depression) and S[2l + 1] (its share of the water pushed aside), and takes the next level's two away (a band).
    float soft[2 * WAKE_LEVELS + 2];
    for (uint32 k = 0; k < 2 * WAKE_LEVELS + 2; ++k)
        soft[k] = k < 2 * WAKE_LEVELS ? c_wakeSoftTexels * texel0 * (float)(1u << k) : 0.0f;
    const float stepDt = glm::max(dt, 0.0f);
    const auto stampDepth = [](const Disturber& b)
    {
        if (b.splash != 0)
            return b.halfExtents.y;
        // The body's bottom under the surface, at most its own height; a body all under the water fades out of the
        // surface's view over its own height (at least half a metre).
        const float height = 2.0f * b.halfExtents.y;
        const float under = b.waterSurface - (b.centre.y - b.halfExtents.y);
        const float over = under - height;
        const float sunk = glm::clamp(over / glm::max(height, 0.5f), 0.0f, 1.0f);
        return glm::clamp(under, 0.0f, height) * (1.0f - sunk * sunk * (3.0f - 2.0f * sunk));
    };
    m_wakeOrder.clear();
    for (uint32 i = 0; i < (uint32)bodies.size(); ++i)
    {
        const Disturber& b = bodies[i];
        if (!(b.waterSurface > 0.5f * DISTURBER_NO_WATER) || !(stampDepth(b) > 0.0f))
            continue;
        const float reach = glm::length(glm::vec2(b.halfExtents.x, b.halfExtents.z));
        if (!(b.centre.x + reach > coarseMin.x && b.centre.x - reach < coarseMax.x && b.centre.z + reach > coarseMin.y && b.centre.z - reach < coarseMax.y))
            continue; // outside every window (also a NaN centre)
        m_wakeOrder.push_back(WakeOrder{ b.splash != 0 ? b.halfExtents.x : glm::min(b.halfExtents.x, b.halfExtents.z), i });
    }
    const bool anyStamp = !m_wakeOrder.empty();
    m_wakeIdleSec = anyStamp ? 0.0f : m_wakeIdleSec + stepDt;
    const float linger = glm::max(w.linger, c_wakeFadeSec + 1.0f);
    if (!(m_wakeIdleSec < linger))
    {
        idle();
        return;
    }

    // A new texel, or a state no step wrote last frame: the field starts from rest (every read of the last state is
    // outside it).
    const bool restart = !m_wakeRunning || m_wakeStateTexel != texel0;
    m_wakeRunning = true;
    m_wakeStateTexel = texel0;
    const bool step = stepDt > 0.0f;
    // The readers' weight, from the next frame on: none before a step has written the maps' wake layers (a start in a
    // pause), and a fade over the last seconds before the simulation stops.
    m_wakeOutputValid = (m_wakeOutputValid && !restart) || step;
    m_wakeWeight = m_wakeOutputValid ? 1.0f - glm::smoothstep(linger - c_wakeFadeSec, linger, m_wakeIdleSec) : 0.0f;

    // The step's clock: the sim delta, at most c_wakeMaxDt. A level's wave speed is held under its stability bound AT THAT
    // longest step (c dt / texel <= 0.5), not at the frame's own: the waves must not go faster at a higher frame rate.
    const float simDt = glm::min(stepDt, c_wakeMaxDt);
    // THE LEVELS' WAVE SPEED. At rest: a deep-water wave c_wakeWaveTexels texels long (short waves slow, long ones fast).
    // With a FAST BODY in the level's window it FOLLOWS THE BODY: its speed x sin("Wave front angle"), so the body's
    // waves leave it as a V of that half angle - at the rest speed a ship at 20 m/s keeps its waves within a few degrees
    // of its track, and they are gone before they are clear of its foam. The body: the fastest of the ones at least half
    // as large as the largest in the window (a unit that runs past a ship at rest does not count). The speed rises to a
    // faster body's within half a second and falls back over several: the waves that are on their way keep their speed.
    const float speedScale = glm::clamp(w.speed, 0.25f, 4.0f);
    const float frontSin = std::sin(glm::radians(glm::clamp(w.frontAngle, 0.0f, 60.0f)));
    for (uint32 level = 0; level < WAKE_LEVELS; ++level)
    {
        const glm::vec4& lv = m_wakeLevels[level];
        const float cap = 0.5f * lv.w / c_wakeMaxDt;
        const float rest = glm::min(speedScale * std::sqrt(9.81f * c_wakeWaveTexels * lv.w / glm::two_pi<float>()), cap);
        const auto inWindow = [&](const Disturber& b)
        {
            const glm::vec2 uv = (glm::vec2(b.centre.x, b.centre.z) - glm::vec2(lv)) * lv.z;
            return b.splash == 0 && glm::min(uv.x, uv.y) > 0.0f && glm::max(uv.x, uv.y) < 1.0f;
        };
        float largest = 0.0f, fastest = 0.0f;
        for (const WakeOrder& o : m_wakeOrder)
            if (inWindow(bodies[o.index]))
                largest = glm::max(largest, o.size);
        for (const WakeOrder& o : m_wakeOrder)
            if (o.size >= 0.5f * largest && inWindow(bodies[o.index]))
                fastest = glm::max(fastest, glm::length(glm::vec2(bodies[o.index].velocity.x, bodies[o.index].velocity.z)));
        const float target = glm::clamp(frontSin * fastest, rest, cap);
        float& speed = m_wakeSpeed[level];
        if (restart)
            speed = target;
        else if (step)
            speed += (target - speed) * (1.0f - std::exp(-(target > speed ? 2.0f : 0.2f) * simDt));
        speed = glm::clamp(speed, rest, cap);
    }
    // THE PASS RUNS PER TEXEL PER STAMP: what a texel does not change is worked out here, once (WakeFrame's fields).
    const float maxHeight = glm::max(w.maxHeight, 0.05f);
    frame.params = glm::vec4(step ? 1.0f : 2.0f, simDt, 1.0f / (maxHeight * maxHeight), std::exp(-c_wakeEdgeRate * simDt));
    frame.params2 = glm::vec4(step ? glm::max(w.foamRate, 0.0f) / simDt : 0.0f, glm::max(w.foamSlope, 0.01f), 0.0f, 0.0f);
    m_wakeFrameIdle[frameIdx] = false;
    for (uint32 level = 0; level < WAKE_LEVELS; ++level)
    {
        const float texel = m_wakeLevels[level].w;
        const float c = m_wakeSpeed[level];
        const glm::ivec2 shift = restart ? glm::ivec2(2 * (int)N) : m_wakeOriginCells[level] - m_wakeStateCells[level];
        m_wakeStateCells[level] = m_wakeOriginCells[level];
        frame.levels[level].originShift = glm::vec4(glm::vec2(m_wakeLevels[level]), glm::vec2(glm::clamp(shift, glm::ivec2(-2 * (int)N), glm::ivec2(2 * (int)N))));
        // The damping: "Damping" of the height per wavelength travelled = x c / wavelength per second.
        frame.levels[level].wave = glm::vec4(texel, c * c * simDt / (texel * texel),
            std::exp(-glm::max(w.damping, 0.0f) * c / (c_wakeWaveTexels * texel) * simDt), 0.5f / texel);
        // The level's softnesses are R = soft[2 level] x 1, 2 (its own) and x 4, 8 (the next level's; none for the coarsest).
        const bool last = level + 1 == WAKE_LEVELS;
        const float R = soft[2 * level];
        frame.levels[level].soft = glm::vec4(0.5f / R, 0.1f * R * R, last ? 0.0f : 1.0f, (last ? 2.0f : 8.0f) * R);
    }
    if (!step) // a hold: the pass only moves the state to this slot
    {
        m_wakeFrames[frameIdx].flushMappedMemory(offsetof(WakeFrame, stamps));
        return;
    }

    oc::sort(m_wakeOrder.begin(), m_wakeOrder.end(), [](const WakeOrder& a, const WakeOrder& b) { return a.size > b.size; });
    const uint32 stampCount = oc::min((uint32)m_wakeOrder.size(), MAX_WAKE_STAMPS);
    constexpr uint32 c_binsPerLevel = OCEAN_WAKE_TILES * OCEAN_WAKE_TILES;
    for (uint32 bin = 0; bin < WAKE_LEVELS * c_binsPerLevel; ++bin)
        m_wakeBins[bin * OCEAN_WAKE_TILE_WORDS] = 0;
    // A stamp into every bin of a level that the circle around it touches (the largest stamps first: a full bin drops the rest).
    const auto binStamp = [&](uint32 level, uint32 stamp, const glm::vec2& centre, float radius)
    {
        const glm::vec4& lv = m_wakeLevels[level];
        const float invTile = 1.0f / (lv.w * (float)OCEAN_WAKE_TILE);
        const glm::ivec2 lo = glm::max(glm::ivec2(glm::floor((centre - radius - glm::vec2(lv)) * invTile)), glm::ivec2(0));
        const glm::ivec2 hi = glm::min(glm::ivec2(glm::floor((centre + radius - glm::vec2(lv)) * invTile)), glm::ivec2((int)OCEAN_WAKE_TILES - 1));
        for (int y = lo.y; y <= hi.y; ++y)
            for (int x = lo.x; x <= hi.x; ++x)
            {
                uint32* words = &m_wakeBins[(level * c_binsPerLevel + (uint32)y * OCEAN_WAKE_TILES + (uint32)x) * OCEAN_WAKE_TILE_WORDS];
                if (words[0] < OCEAN_WAKE_TILE_WORDS - 1)
                    words[++words[0]] = stamp;
            }
    };
    for (uint32 s = 0; s < stampCount; ++s)
    {
        const Disturber& b = bodies[m_wakeOrder[s].index];
        WakeStamp stamp;
        stamp.centre = glm::vec2(b.centre.x, b.centre.z);
        const float depth = stampDepth(b);
        if (b.splash != 0)
        {
            // A SPLASH goes into ONE level: the coarsest whose texel still resolves it (3 texels across its radius) and
            // whose window holds it; a coarser one widens it to 2 texels and keeps its volume.
            float radius = b.halfExtents.x;
            uint32 level = 0;
            while (level + 1 < WAKE_LEVELS && m_wakeLevels[level + 1].w * 3.0f <= radius)
                ++level;
            for (; level < WAKE_LEVELS; ++level)
            {
                const glm::vec2 uv = (stamp.centre - glm::vec2(m_wakeLevels[level])) * m_wakeLevels[level].z;
                if (glm::min(uv.x, uv.y) > 0.04f && glm::max(uv.x, uv.y) < 0.96f)
                    break;
            }
            stamp.press = depth;
            if (level < WAKE_LEVELS)
            {
                const float wide = glm::max(radius, 2.0f * m_wakeLevels[level].w);
                stamp.press *= (radius * radius) / (wide * wide);
                radius = wide;
                binStamp(level, s, stamp.centre, 3.0f * radius);
            }
            stamp.corner = 1.0f / (radius * radius);
            stamp.kind = 1;
        }
        else
        {
            const glm::vec2 half(b.halfExtents.x, b.halfExtents.z);
            const float inradius = glm::min(half.x, half.y);
            const float press = glm::clamp(b.press, 0.0f, 1.0f);
            stamp.axis = glm::vec2(std::cos(b.yaw), std::sin(b.yaw));
            stamp.corner = glm::clamp(b.cornerRadius, 0.0f, inradius);
            stamp.core = half - stamp.corner;
            stamp.inr2 = inradius * inradius;
            // The step back along the velocity, turned into the footprint's axes like a texel's offset (ocean_wake.cs.glsl).
            const glm::vec2 back = glm::vec2(b.velocity.x, b.velocity.z) * simDt;
            stamp.back = glm::vec2(back.x * stamp.axis.x - back.y * stamp.axis.y, back.x * stamp.axis.y + back.y * stamp.axis.x);
            stamp.press = depth * press * glm::clamp(w.press, 0.0f, 1.0f);
            stamp.push = depth * glm::max(b.wake, 0.0f) * glm::max(w.strength, 0.0f);
            stamp.hull = press * glm::min(depth * 4.0f, 1.0f);
            const float bound = glm::length(half) + glm::length(stamp.back);
            for (uint32 level = 0; level < WAKE_LEVELS; ++level)
            {
                // Too small for this level's softest footprint to hold (its volume rule gives it under ~3 %): a finer
                // level carries it.
                if (inradius < 0.055f * soft[2 * level])
                    continue;
                const float widest = level + 1 == WAKE_LEVELS ? soft[2 * level + 1] : soft[2 * level + 3];
                binStamp(level, s, stamp.centre, bound + widest);
            }
        }
        frame.stamps[s] = stamp;
    }
    memcpy(frame.bins, m_wakeBins.data(), m_wakeBins.size() * sizeof(uint32));
    m_wakeFrames[frameIdx].flushMappedMemory(sizeof(WakeFrame));
}

void OceanSimulationPipeline::advanceFoamField(const glm::vec3& cameraPos, float dt)
{
    const OceanParams& ocean = m_oceanParams;
    const float texel0 = glm::max(ocean.foamTexel, 0.01f);
    // A disabled ocean records no simulation, so the ping/pong state goes stale; a new texel re-addresses
    // every level. Either way the field starts over: a shift past the grid makes every read come back empty.
    const bool reset = !m_foamValid || texel0 != m_foamTexel;
    m_foamTexel = texel0;
    m_foamValid = ocean.enabled; // the first frame back after a disabled stretch resets

    // The swell travels AGAINST the wind-direction vector (the spectrum's convention), and so does the drift.
    const glm::vec2 wind = glm::length(ocean.windDirection) > 1e-4f ? glm::normalize(ocean.windDirection) : glm::vec2(1.0f, 0.0f);
    m_foamDrift -= wind * (glm::max(ocean.foamDriftSpeed, 0.0f) * dt);

    const glm::vec2 cameraQ = glm::vec2(cameraPos.x, cameraPos.z) - m_foamDrift;
    for (uint32 level = 0; level < FOAM_LEVELS; ++level)
    {
        const float texel = texel0 * (float)(1u << (2 * level));
        const glm::vec2 originCells = glm::floor(cameraQ / texel) - (float)(N / 2);
        const glm::vec2 shift = reset ? glm::vec2((float)(2 * N)) : originCells - m_foamOriginCells[level];
        m_foamOriginCells[level] = originCells;
        m_foamLevels[level] = glm::vec4(originCells * texel, shift);
    }
}

void OceanSimulationPipeline::record(CommandBuffer& commandBuffer, uint32 frameIdx, Buffer& ubo, const SprayParams& spray)
{
    vk::CommandBuffer cmd = commandBuffer.getCommandBuffer();

    const auto storageImage = [](vk::ImageView view) {
        return DescriptorSetUpdateInfo{ .type = vk::DescriptorType::eStorageImage,
            .imageInfos = { vk::DescriptorImageInfo{ .imageView = view, .imageLayout = vk::ImageLayout::eGeneral } } };
    };

    // Compute -> compute execution barrier between the simulation stages (all resources stay GENERAL).
    // Sampled read included: the foam pass samples the maps' (previous-frame) mips through a sampler.
    const auto computeBarrier = [&cmd]() {
        vk::MemoryBarrier2 barrier{
            .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderStorageRead | vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eShaderSampledRead,
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &barrier });
    };

    { // Maps: sampled last frame -> compute-accessible (the column FFT writes mip 0, foam samples the mips).
        vk::ImageMemoryBarrier2 barrier{
            .srcStageMask = vk::PipelineStageFlagBits2::eVertexShader | vk::PipelineStageFlagBits2::eFragmentShader,
            .srcAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eShaderStorageRead | vk::AccessFlagBits2::eShaderSampledRead,
            .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = m_mapsImage,
            .subresourceRange = allSubresources(m_mapsMipLevels, MAPS_LAYERS),
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier });
    }

    // ---- 1. Spectrum: TMA h0(k) + time evolution -> packed complex spectra, the non-zero (N/2)^2 block only ----
    {
        oc::array<DescriptorSetUpdateInfo, 2> updates{
            DescriptorSetUpdateInfo{ .binding = 0, .type = vk::DescriptorType::eUniformBuffer,
                .bufferInfos = { vk::DescriptorBufferInfo{ .buffer = ubo.getBuffer(), .range = RendererVKLayout::UBO_RANGE } } },
            storageImage(m_spectrumView[0]),
        };
        updates[1].binding = 1;
        vk::DescriptorSet set = m_spectrumSets[frameIdx].getDescriptorSet();
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, m_spectrumPipeline.getPipeline());
        commandBuffer.cmdUpdateDescriptorSets(m_spectrumPipeline.getPipelineLayout(), vk::PipelineBindPoint::eCompute, set, updates);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_spectrumPipeline.getPipelineLayout(), 0, 1, &set, 0, nullptr);
        cmd.dispatch(N / 16, N / 16, CASCADES);
    }
    computeBarrier();

    // ---- 2. Inverse FFT, one workgroup per line per cascade (its two layers together): the block's N/2 rows
    // (block -> row result), then all N columns (row result -> the maps' mip 0, in the samplers' layout) ----
    {
        oc::array<DescriptorSetUpdateInfo, 2> rows{ storageImage(m_spectrumView[0]), storageImage(m_spectrumView[1]) };
        rows[0].binding = 0; rows[1].binding = 1;
        vk::DescriptorSet rowsSet = m_fftRowsSets[frameIdx].getDescriptorSet();
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, m_fftRowsPipeline.getPipeline());
        commandBuffer.cmdUpdateDescriptorSets(m_fftRowsPipeline.getPipelineLayout(), vk::PipelineBindPoint::eCompute, rowsSet, rows);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_fftRowsPipeline.getPipelineLayout(), 0, 1, &rowsSet, 0, nullptr);
        cmd.dispatch(N / 2, CASCADES, 1);
        computeBarrier();

        oc::array<DescriptorSetUpdateInfo, 2> columns{ storageImage(m_spectrumView[1]), storageImage(m_mapsMip0View) };
        columns[0].binding = 0; columns[1].binding = 1;
        vk::DescriptorSet columnsSet = m_fftColumnsSets[frameIdx].getDescriptorSet();
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, m_fftColumnsPipeline.getPipeline());
        commandBuffer.cmdUpdateDescriptorSets(m_fftColumnsPipeline.getPipelineLayout(), vk::PipelineBindPoint::eCompute, columnsSet, columns);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_fftColumnsPipeline.getPipelineLayout(), 0, 1, &columnsSet, 0, nullptr);
        cmd.dispatch(N, CASCADES, 1);

        // ---- The wake field's step, beside the column FFT (no barrier between them: it writes the maps' own wake layers
        // and its state, and reads neither the spectra nor the cascades' layers). One invocation per texel per level.
        // Its frame is this slot's buffer (prepareWakeFrame), so the cached recording holds its address; an idle frame
        // returns at once. ----
        oc::array<DescriptorSetUpdateInfo, 2> wake{ storageImage(m_mapsMip0View), storageImage(m_wakeView) };
        wake[0].binding = 0; wake[1].binding = 1;
        vk::DescriptorSet wakeSet = m_wakeSets[frameIdx].getDescriptorSet();
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, m_wakePipeline.getPipeline());
        commandBuffer.cmdUpdateDescriptorSets(m_wakePipeline.getPipelineLayout(), vk::PipelineBindPoint::eCompute, wakeSet, wake);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_wakePipeline.getPipelineLayout(), 0, 1, &wakeSet, 0, nullptr);
        const WakePC wakePc{ .frame = m_wakeFrames[frameIdx].getDeviceAddress(), .writeLayer = frameIdx & 1u };
        cmd.pushConstants(m_wakePipeline.getPipelineLayout(), vk::ShaderStageFlagBits::eCompute, 0, sizeof(WakePC), &wakePc);
        cmd.dispatch(N / 8, N / 8, WAKE_LEVELS);
        computeBarrier();
    }

    // ---- 3. Foam: the world-space foam field's one amount, one dispatch layer per level (inject on
    // breaking, decay, scroll; write the maps' foam layers). The injection samples the cascades mip-filtered to each level's
    // texel (binding 3; image is GENERAL here), so a texel reads the AVERAGE local folding under it, not one
    // aliased full-res sample. ----
    {
        oc::array<DescriptorSetUpdateInfo, 4> updates{
            DescriptorSetUpdateInfo{ .binding = 0, .type = vk::DescriptorType::eUniformBuffer,
                .bufferInfos = { vk::DescriptorBufferInfo{ .buffer = ubo.getBuffer(), .range = RendererVKLayout::UBO_RANGE } } },
            storageImage(m_mapsMip0View),
            storageImage(m_foamView),
            DescriptorSetUpdateInfo{ .binding = 3, .type = vk::DescriptorType::eCombinedImageSampler,
                .imageInfos = { vk::DescriptorImageInfo{ .sampler = m_mapsSampler.getSampler(), .imageView = m_mapsView, .imageLayout = vk::ImageLayout::eGeneral } } },
        };
        updates[1].binding = 1; updates[2].binding = 2;
        vk::DescriptorSet set = m_foamSets[frameIdx].getDescriptorSet();
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, m_foamPipeline.getPipeline());
        commandBuffer.cmdUpdateDescriptorSets(m_foamPipeline.getPipelineLayout(), vk::PipelineBindPoint::eCompute, set, updates);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_foamPipeline.getPipelineLayout(), 0, 1, &set, 0, nullptr);
        // Ping/pong: write slot frameIdx & 1, read (diffuse) the other - frame slots alternate strictly.
        FoamPC foamPc{ .writeLayer = frameIdx & 1u };
        cmd.pushConstants(m_foamPipeline.getPipelineLayout(), vk::ShaderStageFlagBits::eCompute, 0, sizeof(FoamPC), &foamPc);
        cmd.dispatch(N / 8, N / 8, FOAM_LEVELS);
    }

    // ---- 4. Mip chain: blit-downsample so distant water reads prefiltered displacement/slopes ----
    {
        vk::ImageMemoryBarrier2 toSrc{
            .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eBlit,
            .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eTransferSrcOptimal,
            .image = m_mapsImage,
            .subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, 1, 0, MAPS_LAYERS },
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &toSrc });

        for (uint32 mip = 1; mip < m_mapsMipLevels; ++mip)
        {
            vk::ImageMemoryBarrier2 toDst{
                .srcStageMask = vk::PipelineStageFlagBits2::eBlit,
                .dstStageMask = vk::PipelineStageFlagBits2::eBlit,
                .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
                .oldLayout = vk::ImageLayout::eGeneral,
                .newLayout = vk::ImageLayout::eTransferDstOptimal,
                .image = m_mapsImage,
                .subresourceRange = { vk::ImageAspectFlagBits::eColor, mip, 1, 0, MAPS_LAYERS },
            };
            cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &toDst });

            const int32 srcSize = (int32)(N >> (mip - 1));
            const int32 dstSize = (int32)(N >> mip);
            vk::ImageBlit2 blit{
                .srcSubresource = { vk::ImageAspectFlagBits::eColor, mip - 1, 0, MAPS_LAYERS },
                .dstSubresource = { vk::ImageAspectFlagBits::eColor, mip, 0, MAPS_LAYERS },
            };
            blit.srcOffsets[0] = vk::Offset3D{ 0, 0, 0 };
            blit.srcOffsets[1] = vk::Offset3D{ srcSize, srcSize, 1 };
            blit.dstOffsets[0] = vk::Offset3D{ 0, 0, 0 };
            blit.dstOffsets[1] = vk::Offset3D{ oc::max(dstSize, 1), oc::max(dstSize, 1), 1 };
            vk::BlitImageInfo2 blitInfo{
                .srcImage = m_mapsImage, .srcImageLayout = vk::ImageLayout::eTransferSrcOptimal,
                .dstImage = m_mapsImage, .dstImageLayout = vk::ImageLayout::eTransferDstOptimal,
                .regionCount = 1, .pRegions = &blit, .filter = vk::Filter::eLinear,
            };
            cmd.blitImage2(blitInfo);

            vk::ImageMemoryBarrier2 dstToSrc{
                .srcStageMask = vk::PipelineStageFlagBits2::eBlit,
                .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eBlit,
                .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
                .oldLayout = vk::ImageLayout::eTransferDstOptimal,
                .newLayout = vk::ImageLayout::eTransferSrcOptimal,
                .image = m_mapsImage,
                .subresourceRange = { vk::ImageAspectFlagBits::eColor, mip, 1, 0, MAPS_LAYERS },
            };
            cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &dstToSrc });
        }

        // ---- CPU readback: displacement layers' mip READBACK_MIP -> this slot's host buffer (buoyancy).
        // The mip chain left every level TransferSrcOptimal, so the copy slots in before the final
        // transition; the host barrier pairs with beginFrame's fence wait on this slot. ----
        {
            // The mip-chain barriers only chained Blit->Blit; the buffer copy reads in the COPY stage.
            vk::ImageMemoryBarrier2 blitToCopy{
                .srcStageMask = vk::PipelineStageFlagBits2::eBlit,
                .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eCopy,
                .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
                .oldLayout = vk::ImageLayout::eTransferSrcOptimal,
                .newLayout = vk::ImageLayout::eTransferSrcOptimal,
                .image = m_mapsImage,
                .subresourceRange = { vk::ImageAspectFlagBits::eColor, READBACK_MIP, 1, 0, CASCADES },
            };
            cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &blitToCopy });

            const vk::BufferImageCopy region{
                .imageSubresource = { vk::ImageAspectFlagBits::eColor, READBACK_MIP, 0, CASCADES },
                .imageExtent = { READBACK_RES, READBACK_RES, 1 },
            };
            cmd.copyImageToBuffer(m_mapsImage, vk::ImageLayout::eTransferSrcOptimal,
                m_readbackBuffers[frameIdx].getBuffer(), 1, &region);
            vk::BufferMemoryBarrier2 toHost{
                .srcStageMask = vk::PipelineStageFlagBits2::eCopy,
                .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eHost,
                .dstAccessMask = vk::AccessFlagBits2::eHostRead,
                .buffer = m_readbackBuffers[frameIdx].getBuffer(),
                .size = vk::WholeSize,
            };
            cmd.pipelineBarrier2(vk::DependencyInfo{ .bufferMemoryBarrierCount = 1, .pBufferMemoryBarriers = &toHost });
        }

        vk::ImageMemoryBarrier2 toSampled{
            // The copy stage too: the readback copy above reads READBACK_MIP before this transition (WAR).
            .srcStageMask = vk::PipelineStageFlagBits2::eBlit | vk::PipelineStageFlagBits2::eCopy,
            .srcAccessMask = vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eTransferWrite,
            // Compute included: the spray step below samples the finished maps.
            .dstStageMask = vk::PipelineStageFlagBits2::eVertexShader | vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
            .oldLayout = vk::ImageLayout::eTransferSrcOptimal,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .image = m_mapsImage,
            .subresourceRange = allSubresources(m_mapsMipLevels, MAPS_LAYERS),
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &toSampled });
    }

    // ---- 5. Spray: breaking crests -> particle spawn requests (the particle GPU spawn path). Reads the
    // finished maps; writes the shared request buffer + counter, which the particle sim's head barrier
    // (compute -> compute) orders before the begin pass. UBO-gated (u_ocean_sprayEmitter = the emitter slot,
    // 0xFFFFFFFF = off), so it records once. ----
    if (spray.particleCounters && spray.particleRequests)
    {
        oc::array<DescriptorSetUpdateInfo, 5> updates{
            DescriptorSetUpdateInfo{ .binding = 0, .type = vk::DescriptorType::eUniformBuffer,
                .bufferInfos = { vk::DescriptorBufferInfo{ .buffer = ubo.getBuffer(), .range = RendererVKLayout::UBO_RANGE } } },
            DescriptorSetUpdateInfo{ .binding = 1, .type = vk::DescriptorType::eCombinedImageSampler,
                .imageInfos = { vk::DescriptorImageInfo{ .sampler = m_mapsSampler.getSampler(), .imageView = m_mapsView, .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal } } },
            DescriptorSetUpdateInfo{ .binding = 2, .type = vk::DescriptorType::eCombinedImageSampler,
                .imageInfos = { vk::DescriptorImageInfo{ .sampler = spray.terrainSampler, .imageView = spray.terrainView, .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal } } },
            DescriptorSetUpdateInfo{ .binding = 3, .type = vk::DescriptorType::eStorageBuffer,
                .bufferInfos = { vk::DescriptorBufferInfo{ .buffer = spray.particleCounters->getBuffer(), .range = spray.particleCounters->getSize() } } },
            DescriptorSetUpdateInfo{ .binding = 4, .type = vk::DescriptorType::eStorageBuffer,
                .bufferInfos = { vk::DescriptorBufferInfo{ .buffer = spray.particleRequests->getBuffer(), .range = spray.particleRequests->getSize() } } },
        };
        vk::DescriptorSet set = m_spraySets[frameIdx].getDescriptorSet();
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, m_sprayPipeline.getPipeline());
        commandBuffer.cmdUpdateDescriptorSets(m_sprayPipeline.getPipelineLayout(), vk::PipelineBindPoint::eCompute, set, updates);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_sprayPipeline.getPipelineLayout(), 0, 1, &set, 0, nullptr);
        constexpr uint32 GRID = RendererVKLayout::OCEAN_SPRAY_GRID;
        cmd.dispatch((GRID + 7) / 8, (GRID + 7) / 8, 1);
    }
}
