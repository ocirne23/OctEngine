module RendererVK;

import Core;
import File;

import :CommandBuffer;
import :Device;
import :Layout;
import :Texture;
import :TextureManager;

ShadowMapGraphicsPipeline::ShadowMapGraphicsPipeline() {}
ShadowMapGraphicsPipeline::~ShadowMapGraphicsPipeline() {}

void ShadowMapGraphicsPipeline::buildPipelineLayout(GraphicsPipelineLayout& layout, uint32 maxTextures)
{
    layout.vertexShader.debugFilePath = "Shaders/Mesh/shadow_depth.vs.glsl";
    layout.vertexShader.text = FileSystem::readFileStr(layout.vertexShader.debugFilePath);
    // Fragment stage discards alpha-masked (cutout) fragments so foliage casts correct shadows.
    layout.fragmentShader.debugFilePath = "Shaders/Mesh/shadow_depth.fs.glsl";
    layout.fragmentShader.text = FileSystem::readFileStr(layout.fragmentShader.debugFilePath);

    layout.depthOnly = true;
    layout.depthCompareOp = vk::CompareOp::eLess; // shadow ortho projections stay standard-Z (not reversed)
    layout.depthBiasEnable = true;
    layout.depthBiasConstantFactor = 1.25f; // slope-scaled bias fights shadow acne on lit slopes
    layout.depthBiasSlopeFactor = 2.5f;
    layout.cullMode = vk::CullModeFlagBits::eFront;

    // No vertex input at all: this ONE pipeline draws MeshVertex and TerrainVertex casters, so the VS reads them from the storage
    // buffer (binding 2) by gl_VertexIndex, and the caster from the cull's buffer (binding 1) by gl_InstanceIndex (its draw slot).

    auto& descriptorSetBindings = layout.descriptorSetLayoutBindings;
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // main UBO (cascade view-projs)
        .binding = 0, .descriptorType = vk::DescriptorType::eUniformBuffer, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eVertex });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // shared transformed instances
        .binding = 1, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eVertex });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // the vertex mega-buffer
        .binding = 2, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eVertex });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // diffuse texture array (alpha-mask discard)
        .binding = 7, .descriptorType = vk::DescriptorType::eCombinedImageSampler, .descriptorCount = maxTextures, .stageFlags = vk::ShaderStageFlagBits::eFragment });
    // The texture array (the set's highest binding) is variable-count: the layout declares the fixed
    // device-limit cap, the live size comes from the descriptor set allocation. UPDATE_AFTER_BIND so the
    // TextureStreamer can rewrite swapped slots without re-recording the cached draw CB.
    layout.descriptorBindingFlags.resize(descriptorSetBindings.size());
    layout.descriptorBindingFlags.back() = vk::DescriptorBindingFlagBits::ePartiallyBound | vk::DescriptorBindingFlagBits::eVariableDescriptorCount | vk::DescriptorBindingFlagBits::eUpdateAfterBind;
    // The cascade is selected per multiview view via gl_ViewIndex, so no push constant is needed.
}

void ShadowMapGraphicsPipeline::buildDepthCasterLayout(const GraphicsPipelineLayout& main, GraphicsPipelineLayout& caster)
{
    caster = main;
    caster.vertexShader.debugFilePath = "Shaders/Trees/tree_shadow_depth.vs.glsl";
    caster.vertexShader.text = FileSystem::readFileStr(caster.vertexShader.debugFilePath);
    caster.fragmentShader.debugFilePath = "Shaders/Trees/tree_shadow_depth.fs.glsl";
    caster.fragmentShader.text = FileSystem::readFileStr(caster.fragmentShader.debugFilePath);
    // FRONT faces culled, as the main shadow pipeline: the shadow billboards are two-faced cards, and the cascade matrices
    // (lookAtRH x orthoRH_ZO, no y flip) mirror the winding. A VOXEL caster is a rectangle its vertex shader builds in clip
    // space (tree_shadow_depth.vs.glsl): the box mesh's bottom quad with its grid x / z as clip x / y is clockwise in the
    // framebuffer (no flipped viewport here) = a back face, so it stays. The FS writes each caster's depth, so the
    // rasterizer's depth bias does not reach it (the FS adds its own).
    caster.cullMode = vk::CullModeFlagBits::eFront;
    caster.indirectBindable = false; // plain indexed indirect draws, never DGC
}

void ShadowMapGraphicsPipeline::buildFarLayout(const GraphicsPipelineLayout& main, GraphicsPipelineLayout& far)
{
    far = main;
    far.vertexShader.debugFilePath = "Shaders/Trees/tree_shadow_far.vs.glsl"; // the FS stays shadow_depth.fs.glsl: flat cards
    far.vertexShader.text = FileSystem::readFileStr(far.vertexShader.debugFilePath);
    far.indirectBindable = false; // plain indexed indirect draws, never DGC
    // The record (TreeVoxelFarPipeline::InstanceGpu, 32 B) instance-rate at binding 1; the vertices stay storage reads.
    far.vertexLayoutInfo.bindingDescriptions.clear();
    far.vertexLayoutInfo.attributeDescriptions.clear();
    far.vertexLayoutInfo.bindingDescriptions.push_back(vk::VertexInputBindingDescription{ .binding = 1, .stride = 32, .inputRate = vk::VertexInputRate::eInstance });
    far.vertexLayoutInfo.attributeDescriptions.push_back(vk::VertexInputAttributeDescription{ .location = 5, .binding = 1, .format = vk::Format::eR32G32B32A32Sfloat, .offset = 0 });
    far.vertexLayoutInfo.attributeDescriptions.push_back(vk::VertexInputAttributeDescription{ .location = 6, .binding = 1, .format = vk::Format::eR32G32B32A32Uint, .offset = 16 });
}

void ShadowMapGraphicsPipeline::updateTextureDescriptor(vk::DescriptorSet descriptorSet, uint32 slotIdx, vk::ImageView view)
{
    // Streamed texture slot rewrite in the cached shadow-draw CB's set (binding 7 is UPDATE_AFTER_BIND).
    vk::DescriptorImageInfo imageInfo{ .sampler = m_sampler.getSampler(), .imageView = view, .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
    vk::WriteDescriptorSet write{ .dstSet = descriptorSet, .dstBinding = 7, .dstArrayElement = slotIdx, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void ShadowMapGraphicsPipeline::buildIndirectState(uint32 maxUniqueMeshes)
{
    // The shadow pass renders all cascades in a single multiview render pass (non-zero viewMask), where DGC
    // forbids an Indirect Execution Set. We only ever use the one depth-only pipeline anyway, so the commands
    // layout omits the EXECUTION_SET token and we bind the pipeline explicitly + pass a null execution set.
    m_indirectCommandsLayout.initialize("Shadow.dgcLayout", m_graphicsPipeline.getPipelineLayout(),
        vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment, /*useExecutionSet*/ false);

    queryPreprocessSize(maxUniqueMeshes);
}

void ShadowMapGraphicsPipeline::resizeMeshCapacity(uint32 maxUniqueMeshes)
{
    queryPreprocessSize(maxUniqueMeshes);
}

void ShadowMapGraphicsPipeline::queryPreprocessSize(uint32 maxUniqueMeshes)
{
    // The requirement depends on the PIPELINE too, so reloadShaders asks again for its new one (the static mesh
    // pipeline's stale size failed VUID-VkGeneratedCommandsInfoEXT-preprocessSize-11071 after a wireframe toggle).
    // GROW-ONLY. The scratch itself is the static mesh pass's opaque one: the Renderer hands this to
    // StaticMeshGraphicsPipeline::reserveOpaquePreprocess after every call.
    m_maxUniqueMeshes = maxUniqueMeshes;
    // With no execution set, DGC needs the pipeline it will generate draws for supplied via pNext.
    vk::GeneratedCommandsPipelineInfoEXT pipelineInfo{ .pipeline = m_graphicsPipeline.getPipeline() };
    vk::GeneratedCommandsMemoryRequirementsInfoEXT memReqInfo{
        .pNext = &pipelineInfo,
        .indirectExecutionSet = VK_NULL_HANDLE,
        .indirectCommandsLayout = m_indirectCommandsLayout.getHandle(),
        .maxSequenceCount = maxUniqueMeshes,
        .maxDrawCount = maxUniqueMeshes,
    };
    vk::MemoryRequirements2 memReq;
    Globals::device.getDevice().getGeneratedCommandsMemoryRequirementsEXT(&memReqInfo, &memReq);
    m_preprocessSize = oc::max(m_preprocessSize, memReq.memoryRequirements.size);
}

void ShadowMapGraphicsPipeline::initialize(ShadowMap& shadowMap, uint32 maxUniqueMeshes, uint32 maxTextures)
{
    m_renderPass = shadowMap.getRenderPass();
    m_sampler.initialize();
    GraphicsPipelineLayout layout;
    buildPipelineLayout(layout, maxTextures);
    m_graphicsPipeline.initialize(m_renderPass, layout);
    GraphicsPipelineLayout casterLayout;
    buildDepthCasterLayout(layout, casterLayout);
    m_depthCasterBuilt = m_depthCasterPipeline.initialize(m_renderPass, casterLayout);
    GraphicsPipelineLayout farLayout;
    buildFarLayout(layout, farLayout);
    m_farBuilt = m_farPipeline.initialize(m_renderPass, farLayout);
    buildIndirectState(maxUniqueMeshes);
}

void ShadowMapGraphicsPipeline::reloadShaders(uint32 maxTextures)
{
    if (!m_renderPass)
        return;
    GraphicsPipelineLayout layout;
    buildPipelineLayout(layout, maxTextures);
    GraphicsPipelineLayout casterLayout;
    buildDepthCasterLayout(layout, casterLayout);
    if (!m_depthCasterBuilt)
        m_depthCasterBuilt = m_depthCasterPipeline.initialize(m_renderPass, casterLayout);
    else if (!m_depthCasterPipeline.reloadShaders(m_renderPass, casterLayout))
        printf("ShadowMapGraphicsPipeline: tree depth-caster shader reload failed, keeping previous pipeline\n");
    GraphicsPipelineLayout farLayout;
    buildFarLayout(layout, farLayout);
    if (!m_farBuilt)
        m_farBuilt = m_farPipeline.initialize(m_renderPass, farLayout);
    else if (!m_farPipeline.reloadShaders(m_renderPass, farLayout))
        printf("ShadowMapGraphicsPipeline: far billboard shader reload failed, keeping previous pipeline\n");
    if (!m_graphicsPipeline.reloadShaders(m_renderPass, layout))
    {
        printf("ShadowMapGraphicsPipeline: shader reload failed, keeping previous pipeline\n");
        return;
    }
    // No execution set to rebuild: the multiview shadow pass binds its single pipeline directly.
    queryPreprocessSize(m_maxUniqueMeshes); // the new pipeline can need more scratch
}

void ShadowMapGraphicsPipeline::record(CommandBuffer& commandBuffer, RecordParams& params)
{
    oc::array<DescriptorSetUpdateInfo, 4> updates{
        DescriptorSetUpdateInfo{ .binding = 0, .type = vk::DescriptorType::eUniformBuffer,
            .bufferInfos = { vk::DescriptorBufferInfo{ .buffer = params.ubo.getBuffer(), .range = params.ubo.getSize() } } },
        DescriptorSetUpdateInfo{ .binding = 1, .type = vk::DescriptorType::eStorageBuffer,
            .bufferInfos = { vk::DescriptorBufferInfo{ .buffer = params.meshInstanceBuffer.getBuffer(), .range = params.meshInstanceBuffer.getSize() } } },
        DescriptorSetUpdateInfo{ .binding = 2, .type = vk::DescriptorType::eStorageBuffer,
            .bufferInfos = { vk::DescriptorBufferInfo{ .buffer = params.vertexBuffer.getBuffer(), .range = params.vertexBuffer.getSize() } } },
        DescriptorSetUpdateInfo{ .binding = 7, .type = vk::DescriptorType::eCombinedImageSampler },
    };
    for (uint16 texIdx = 0; texIdx < (uint16)Globals::textureManager.getNumTextures(); ++texIdx)
    {
        updates[3].imageInfos.push_back(vk::DescriptorImageInfo{
            .sampler = m_sampler.getSampler(),
            .imageView = Globals::textureManager.getViewForDescriptor(texIdx), // freed slots -> fallback
            .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
        });
    }

    vk::CommandBuffer vkCommandBuffer = commandBuffer.getCommandBuffer();
    vk::DescriptorSet descriptorSet = params.descriptorSet.getDescriptorSet();
    commandBuffer.cmdUpdateDescriptorSets(m_graphicsPipeline.getPipelineLayout(), vk::PipelineBindPoint::eGraphics, descriptorSet, updates);
    vkCommandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, m_graphicsPipeline.getPipeline());
    vkCommandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, m_graphicsPipeline.getPipelineLayout(), 0, 1, &descriptorSet, 0, nullptr);
    vkCommandBuffer.bindIndexBuffer(params.indexBuffer.getBuffer(), 0, vk::IndexType::eUint32);

    // One multiview execute renders all cascades (gl_ViewIndex selects the layer/matrix).
    // With no execution set, the target pipeline must be supplied via pNext (matches the memory-requirements query).
    // The sequence count is the cull's compacted count (see StaticMeshGraphicsPipeline).
    const uint32 maxSequences = (uint32)(params.indirectCommandBuffer.getSize() / sizeof(RendererVKLayout::IndirectDrawSequence));
    vk::GeneratedCommandsPipelineInfoEXT pipelineInfo{ .pipeline = m_graphicsPipeline.getPipeline() };
    vk::GeneratedCommandsInfoEXT generatedCommandsInfo{
        .pNext = &pipelineInfo,
        .shaderStages = vk::ShaderStageFlagBits::eVertex,
        .indirectExecutionSet = VK_NULL_HANDLE, // single pipeline, bound explicitly above (multiview disallows an execution set)
        .indirectCommandsLayout = m_indirectCommandsLayout.getHandle(),
        .indirectAddress = params.indirectCommandBuffer.getDeviceAddress(),
        .indirectAddressSize = params.indirectCommandBuffer.getSize(),
        .preprocessAddress = params.preprocessBuffer.getSize() > 0 ? params.preprocessBuffer.getDeviceAddress() : 0,
        .preprocessSize = params.preprocessBuffer.getSize(),
        .maxSequenceCount = maxSequences,
        .sequenceCountAddress = params.drawCountBuffer.getDeviceAddress(),
        .maxDrawCount = maxSequences,
    };
    vkCommandBuffer.executeGeneratedCommandsEXT(vk::False, generatedCommandsInfo);

    // THE CASTERS THAT WRITE THEIR DEPTH (count [1]): the near trees' SHADOW BILLBOARDS (always) and their VOXEL casters
    // ("Trees/Voxel shadows"). They write FragDepth, so plain indexed indirect draws over the cull's compacted list (offset 4
    // skips the pipelineIndex word). The execute left the state undefined.
    if (m_depthCasterBuilt)
    {
        constexpr vk::DeviceSize stride = sizeof(RendererVKLayout::IndirectDrawSequence);
        vkCommandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, m_depthCasterPipeline.getPipeline());
        vkCommandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, m_depthCasterPipeline.getPipelineLayout(), 0, 1, &descriptorSet, 0, nullptr);
        vkCommandBuffer.bindIndexBuffer(params.indexBuffer.getBuffer(), 0, vk::IndexType::eUint32);
        vkCommandBuffer.drawIndexedIndirectCount(params.voxelCommandBuffer.getBuffer(), offsetof(RendererVKLayout::IndirectDrawSequence, indexCount),
            params.drawCountBuffer.getBuffer(), sizeof(uint32), (uint32)(params.voxelCommandBuffer.getSize() / stride), (uint32)stride);
    }

    // THE FAR SHADOW CASTERS: one indexed indirect draw per billboard mesh over its sorted records (the unused buckets draw
    // 0 instances).
    if (m_farBuilt && params.farInstances && params.farCommands && params.farMaxDraws > 0)
    {
        vkCommandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, m_farPipeline.getPipeline());
        vkCommandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, m_farPipeline.getPipelineLayout(), 0, 1, &descriptorSet, 0, nullptr);
        vkCommandBuffer.bindVertexBuffers(1, { params.farInstances->getBuffer() }, { 0 });
        vkCommandBuffer.bindIndexBuffer(params.indexBuffer.getBuffer(), 0, vk::IndexType::eUint32);
        vkCommandBuffer.drawIndexedIndirect(params.farCommands->getBuffer(), 0, params.farMaxDraws, 5 * sizeof(uint32));
    }
}
