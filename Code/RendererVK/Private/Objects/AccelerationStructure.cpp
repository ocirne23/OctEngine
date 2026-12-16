module RendererVK;

import Core;
import :VK;
import :Device;

AccelerationStructure::AccelerationStructure() {}
AccelerationStructure::~AccelerationStructure()
{
    vk::Device dev = Globals::device.getDevice();
    for (Blas& blas : m_blasList)
        if (blas.handle)
            dev.destroyAccelerationStructureKHR(blas.handle);
    for (RetiredBlas& retired : m_retiredBlas)
        dev.destroyAccelerationStructureKHR(retired.handle);
    for (CompactionBatch& batch : m_compactionBatches)
        dev.destroyQueryPool(batch.queryPool);
    for (auto& slot : m_skinnedBlas)
        for (Blas& blas : slot)
            if (blas.handle)
                dev.destroyAccelerationStructureKHR(blas.handle);
    for (vk::AccelerationStructureKHR tlas : m_tlas)
        if (tlas)
            dev.destroyAccelerationStructureKHR(tlas);
}

void AccelerationStructure::initialize(uint32 maxUniqueMeshes)
{
    vk::PhysicalDeviceAccelerationStructurePropertiesKHR asProps{};
    vk::PhysicalDeviceProperties2 props2{ .pNext = &asProps };
    Globals::device.getPhysicalDevice().getProperties2(&props2);
    m_scratchAlignment = asProps.minAccelerationStructureScratchOffsetAlignment;
    if (m_scratchAlignment == 0)
        m_scratchAlignment = 256;

    // Sequential-write (ReBAR): the CPU only writes these; the alias table's reads go to the m_meshAlias mirror.
    for (uint32 f = 0; f < RendererVKLayout::NUM_FRAMES_IN_FLIGHT; ++f)
    {
        m_blasAddressBuffers[f].initialize(maxUniqueMeshes * sizeof(uint64),
            vk::BufferUsageFlagBits2::eStorageBuffer,
            vk::MemoryPropertyFlagBits::eHostVisible, false, "AS.blasAddresses", BufferHostAccess::eSequentialWrite);
        m_mappedBlasAddresses[f] = m_blasAddressBuffers[f].mapMemory<uint64>();
        zeroBlasAddresses(f, 0);
    }
    m_staticBlasAddr.assign(maxUniqueMeshes, 0);
    m_staticAddrDirtyBits.assign(maxUniqueMeshes, 0);
    m_meshAliasBuffer.initialize(maxUniqueMeshes * sizeof(uint32),
        vk::BufferUsageFlagBits2::eStorageBuffer,
        vk::MemoryPropertyFlagBits::eHostVisible, false, "AS.meshAlias", BufferHostAccess::eSequentialWrite);
    m_mappedMeshAlias = m_meshAliasBuffer.mapMemory<uint32>();
    m_meshAlias.assign(m_mappedMeshAlias.size(), 0);
}

// An entry nothing wrote must read 0 ("no BLAS"): fresh buffer memory is undefined, and the TLAS writer would chase it.
void AccelerationStructure::zeroBlasAddresses(uint32 frameIdx, size_t first)
{
    const oc::span<uint64> mapped = m_mappedBlasAddresses[frameIdx];
    if (first < mapped.size())
        memset(mapped.data() + first, 0, (mapped.size() - first) * sizeof(uint64));
    m_blasAddressBuffers[frameIdx].flushMappedMemory(m_blasAddressBuffers[frameIdx].getSize());
}

void AccelerationStructure::resizeBlasAddressBuffer(uint32 maxUniqueMeshes)
{
    for (uint32 f = 0; f < RendererVKLayout::NUM_FRAMES_IN_FLIGHT; ++f)
    {
        const oc::vector<uint64> oldAddresses(m_mappedBlasAddresses[f].begin(), m_mappedBlasAddresses[f].end());
        m_blasAddressBuffers[f].initialize(maxUniqueMeshes * sizeof(uint64),
            vk::BufferUsageFlagBits2::eStorageBuffer,
            vk::MemoryPropertyFlagBits::eHostVisible, false, "AS.blasAddresses", BufferHostAccess::eSequentialWrite);
        m_mappedBlasAddresses[f] = m_blasAddressBuffers[f].mapMemory<uint64>();
        const size_t kept = oc::min(oldAddresses.size(), m_mappedBlasAddresses[f].size());
        memcpy(m_mappedBlasAddresses[f].data(), oldAddresses.data(), kept * sizeof(uint64));
        zeroBlasAddresses(f, kept); // the grown tail (flushes the whole buffer)
    }
    if (maxUniqueMeshes > m_staticBlasAddr.size())
    {
        m_staticBlasAddr.resize(maxUniqueMeshes, 0);
        m_staticAddrDirtyBits.resize(maxUniqueMeshes, 0);
    }
    m_meshAliasBuffer.initialize(maxUniqueMeshes * sizeof(uint32),
        vk::BufferUsageFlagBits2::eStorageBuffer,
        vk::MemoryPropertyFlagBits::eHostVisible, false, "AS.meshAlias", BufferHostAccess::eSequentialWrite);
    m_mappedMeshAlias = m_meshAliasBuffer.mapMemory<uint32>();
    const size_t oldCount = oc::min(m_meshAlias.size(), m_mappedMeshAlias.size());
    m_meshAlias.resize(m_mappedMeshAlias.size(), 0);
    memcpy(m_mappedMeshAlias.data(), m_meshAlias.data(), oldCount * sizeof(uint32));
    m_meshAliasBuffer.flushMappedMemory(oldCount * sizeof(uint32));
}

void AccelerationStructure::setNumMeshes(uint32 numMeshes)
{
    if (numMeshes <= m_numAliasMeshes)
        return;
    assert(numMeshes <= m_mappedMeshAlias.size() && "mesh alias buffer behind capacity growth");
    for (uint32 m = m_numAliasMeshes; m < numMeshes; ++m)
        writeMeshAlias(m, m); // identity: owns its own BLAS until a LOD group aliases it
    m_numAliasMeshes = numMeshes;
    m_meshAliasBuffer.flushMappedMemory(m_numAliasMeshes * sizeof(uint32));
}

void AccelerationStructure::setMeshAlias(uint32 meshIdx, uint32 aliasIdx)
{
    assert(meshIdx < m_numAliasMeshes && aliasIdx < m_numAliasMeshes);
    writeMeshAlias(meshIdx, aliasIdx);
    m_meshAliasBuffer.flushMappedMemory(m_numAliasMeshes * sizeof(uint32));
}

void AccelerationStructure::markStaticBlasAddr(uint32 meshIdx, uint64 addr)
{
    if (meshIdx >= m_staticBlasAddr.size())
    {
        m_staticBlasAddr.resize(meshIdx + 1, 0);
        m_staticAddrDirtyBits.resize(meshIdx + 1, 0);
    }
    m_staticBlasAddr[meshIdx] = addr;
    constexpr uint8 allBits = uint8((1u << RendererVKLayout::NUM_FRAMES_IN_FLIGHT) - 1);
    uint8& bits = m_staticAddrDirtyBits[meshIdx];
    if (bits == allBits)
        return; // already queued for every slot (value updated in place above)
    for (uint32 f = 0; f < RendererVKLayout::NUM_FRAMES_IN_FLIGHT; ++f)
        if (!(bits & (1u << f)))
            m_staticAddrDirtyLists[f].push_back(meshIdx);
    bits = allBits;
}

void AccelerationStructure::syncFrameAddresses(uint32 frameIdx)
{
    oc::vector<uint32>& list = m_staticAddrDirtyLists[frameIdx];
    if (list.empty())
        return;
    const oc::span<uint64> mapped = m_mappedBlasAddresses[frameIdx];
    for (const uint32 meshIdx : list)
    {
        mapped[meshIdx] = m_staticBlasAddr[meshIdx];
        m_staticAddrDirtyBits[meshIdx] &= uint8(~(1u << frameIdx));
    }
    list.clear();
    m_blasAddressBuffers[frameIdx].flushMappedMemory(m_blasAddressBuffers[frameIdx].getSize());
}

void AccelerationStructure::onMeshEvicted(uint32 meshIdx)
{
    if (meshIdx >= m_numAliasMeshes)
        return;
    markStaticBlasAddr(meshIdx, 0);
    if (m_meshAlias[meshIdx] == meshIdx && meshIdx < m_blasList.size() && m_blasList[meshIdx].handle)
    {
        Globals::device.getDevice().destroyAccelerationStructureKHR(m_blasList[meshIdx].handle);
        m_blasList[meshIdx].handle = nullptr;
        m_blasList[meshIdx].buffer.destroy();
        // Anything aliased to this BLAS (authored-chain levels in other, still-resident sets) must stop
        // referencing it too - those levels go RT-invisible until this mesh re-streams and rebuilds.
        for (uint32 m = 0; m < m_numAliasMeshes; ++m)
            if (m_meshAlias[m] == meshIdx)
                markStaticBlasAddr(m, 0);
    }
}

void AccelerationStructure::onMeshRangeFreed(uint32 firstMeshIdx, uint32 count)
{
    for (uint32 meshIdx = firstMeshIdx; meshIdx < firstMeshIdx + count && meshIdx < m_numAliasMeshes; ++meshIdx)
    {
        markStaticBlasAddr(meshIdx, 0);
        if (m_meshAlias[meshIdx] == meshIdx && meshIdx < m_blasList.size() && m_blasList[meshIdx].handle)
        {
            m_retiredBlas.push_back(RetiredBlas{ m_blasList[meshIdx].handle, oc::move(m_blasList[meshIdx].buffer), m_compactionFrame });
            m_blasList[meshIdx].handle = nullptr;
            m_blasList[meshIdx].compacted = false;
        }
        // Anything aliased to a freed mesh is a LOD level of the same container, freed in the same
        // range; identity aliases leave the slots ready for reuse by a later addMeshInfos.
        writeMeshAlias(meshIdx, meshIdx);
    }
    m_meshAliasBuffer.flushMappedMemory(m_numAliasMeshes * sizeof(uint32));
}

void AccelerationStructure::freeSkinnedJobSlots(uint32 firstJob, uint32 count)
{
    for (auto& slot : m_skinnedBlas)
    {
        for (uint32 i = firstJob; i < firstJob + count && i < (uint32)slot.size(); ++i)
        {
            if (slot[i].handle)
            {
                m_retiredBlas.push_back(RetiredBlas{ slot[i].handle, oc::move(slot[i].buffer), m_compactionFrame });
                slot[i].handle = nullptr;
            }
        }
    }
}

void AccelerationStructure::ensureScratch(Buffer& scratch, vk::DeviceAddress& outAlignedAddr, vk::DeviceSize needed)
{
    const vk::DeviceSize allocSize = needed + m_scratchAlignment;
    if (scratch.getSize() < allocSize)
    {
        scratch.initialize(allocSize,
            vk::BufferUsageFlagBits2::eStorageBuffer | vk::BufferUsageFlagBits2::eShaderDeviceAddress,
            vk::MemoryPropertyFlagBits::eDeviceLocal, false, "AS.scratch");
    }
    const vk::DeviceAddress base = scratch.getDeviceAddress();
    const vk::DeviceAddress mask = (vk::DeviceAddress)m_scratchAlignment - 1;
    outAlignedAddr = (base + mask) & ~mask;
}

void AccelerationStructure::recordBuildBlas(uint32 frameIdx, vk::CommandBuffer cmd, Buffer& vertexBuffer, Buffer& indexBuffer,
    const RendererVKLayout::MeshInfo* meshInfos, const uint32* vertexCounts, oc::span<const uint32> meshIndices,
    bool allowCompaction)
{
    // Only self-aliased meshes with live geometry build a BLAS.
    oc::vector<uint32> toBuild;
    toBuild.reserve(meshIndices.size());
    uint32 maxMeshIdx = 0;
    for (const uint32 meshIdx : meshIndices)
    {
        maxMeshIdx = oc::max(maxMeshIdx, meshIdx);
        if (getMeshAlias(meshIdx) == meshIdx && meshInfos[meshIdx].indexCount > 0 && vertexCounts[meshIdx] > 0)
            toBuild.push_back(meshIdx);
    }
    if (m_blasList.size() < (size_t)maxMeshIdx + 1)
        m_blasList.resize((size_t)maxMeshIdx + 1);
    m_numBlas = oc::max(m_numBlas, maxMeshIdx + (meshIndices.empty() ? 0u : 1u));

    vk::Device dev = Globals::device.getDevice();
    const vk::DeviceAddress vbAddr = vertexBuffer.getDeviceAddress();
    const vk::DeviceAddress ibAddr = indexBuffer.getDeviceAddress();

    // Pass 1: assemble geometry + build infos, query sizes, find the total scratch requirement.
    const uint32 count = (uint32)toBuild.size();
    oc::vector<vk::AccelerationStructureGeometryKHR> geoms(count);
    oc::vector<vk::AccelerationStructureBuildGeometryInfoKHR> buildInfos(count);
    oc::vector<vk::AccelerationStructureBuildRangeInfoKHR> ranges(count);
    oc::vector<vk::AccelerationStructureBuildSizesInfoKHR> sizes(count);
    oc::vector<vk::DeviceSize> scratchOffsets(count);
    vk::DeviceSize totalScratch = 0;
    const vk::DeviceSize align = m_scratchAlignment;
    for (uint32 i = 0; i < count; i++)
    {
        const RendererVKLayout::MeshInfo& mi = meshInfos[toBuild[i]];
        const uint32 primCount = mi.indexCount / 3;

        // maxVertex must be tight: a BLAS over the whole buffer spans the scene and degrades traversal.
        // Unions: default-construct, then assign the active member.
        vk::AccelerationStructureGeometryTrianglesDataKHR tri{
            .vertexFormat = vk::Format::eR32G32B32Sfloat,
            .vertexStride = sizeof(RendererVKLayout::MeshVertex),
            .maxVertex = vertexCounts[toBuild[i]] - 1u,
            .indexType = vk::IndexType::eUint32,
        };
        tri.vertexData.deviceAddress = vbAddr;
        tri.indexData.deviceAddress = ibAddr;
        tri.transformData.deviceAddress = 0;

        geoms[i] = vk::AccelerationStructureGeometryKHR{
            .geometryType = vk::GeometryTypeKHR::eTriangles,
            // Opacity is per TLAS instance: the geometry must not be flagged opaque.
            .flags = {},
        };
        geoms[i].geometry.triangles = tri;
        buildInfos[i] = vk::AccelerationStructureBuildGeometryInfoKHR{
            .type = vk::AccelerationStructureTypeKHR::eBottomLevel,
            .flags = vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastTrace
                | (allowCompaction ? vk::BuildAccelerationStructureFlagBitsKHR::eAllowCompaction : vk::BuildAccelerationStructureFlagBitsKHR{}),
            .mode = vk::BuildAccelerationStructureModeKHR::eBuild,
            .geometryCount = 1,
            .pGeometries = &geoms[i],
        };
        uint32 maxPrim = primCount;
        sizes[i] = dev.getAccelerationStructureBuildSizesKHR(vk::AccelerationStructureBuildTypeKHR::eDevice, buildInfos[i], maxPrim);
        // One scratch region, as large as the largest build: the serialized builds share it.
        scratchOffsets[i] = 0;
        totalScratch = oc::max(totalScratch, (sizes[i].buildScratchSize + align - 1) & ~(align - 1));

        ranges[i] = vk::AccelerationStructureBuildRangeInfoKHR{
            .primitiveCount = primCount,
            .primitiveOffset = mi.firstIndex * (uint32)sizeof(RendererVKLayout::MeshIndex),
            .firstVertex = (uint32)mi.vertexOffset,
            .transformOffset = 0,
        };
    }

    if (count > 0)
    {
        ensureScratch(m_blasScratch[frameIdx], m_blasScratchAlignedAddr[frameIdx], totalScratch);

        // Pass 2: create and build each BLAS; a barrier between builds also orders the shared scratch.
        for (uint32 i = 0; i < count; i++)
        {
            Blas& blas = m_blasList[toBuild[i]];
            if (blas.handle)
                dev.destroyAccelerationStructureKHR(blas.handle);
            blas.compacted = false;
            blas.buffer.initialize(sizes[i].accelerationStructureSize,
                vk::BufferUsageFlagBits2::eAccelerationStructureStorageKHR | vk::BufferUsageFlagBits2::eShaderDeviceAddress,
                vk::MemoryPropertyFlagBits::eDeviceLocal, false, "AS.blas");

            vk::AccelerationStructureCreateInfoKHR ci{
                .buffer = blas.buffer.getBuffer(),
                .size = sizes[i].accelerationStructureSize,
                .type = vk::AccelerationStructureTypeKHR::eBottomLevel,
            };
            auto res = dev.createAccelerationStructureKHR(ci);
            assert(res.result == vk::Result::eSuccess && "Failed to create BLAS");
            blas.handle = res.value;
            Globals::device.setDebugName(blas.handle, oc::format("BLAS mesh {}", toBuild[i]).c_str());

            buildInfos[i].dstAccelerationStructure = blas.handle;
            buildInfos[i].scratchData.deviceAddress = m_blasScratchAlignedAddr[frameIdx] + scratchOffsets[i];
            const vk::AccelerationStructureBuildRangeInfoKHR* pRange = &ranges[i];
            cmd.buildAccelerationStructuresKHR(buildInfos[i], pRange);

            vk::AccelerationStructureDeviceAddressInfoKHR ai{ .accelerationStructure = blas.handle };
            const uint64 blasAddr = dev.getAccelerationStructureAddressKHR(ai);
            markStaticBlasAddr(toBuild[i], blasAddr); // published to each frame slot in its own fenced frame

            vk::MemoryBarrier2 b{
                .srcStageMask = vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR,
                .srcAccessMask = vk::AccessFlagBits2::eAccelerationStructureWriteKHR | vk::AccessFlagBits2::eAccelerationStructureReadKHR,
                .dstStageMask = vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR,
                .dstAccessMask = vk::AccessFlagBits2::eAccelerationStructureWriteKHR | vk::AccessFlagBits2::eAccelerationStructureReadKHR,
            };
            cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &b });
        }

        vk::MemoryBarrier2 bar{
            .srcStageMask = vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR,
            .srcAccessMask = vk::AccessFlagBits2::eAccelerationStructureWriteKHR,
            .dstStageMask = vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR,
            .dstAccessMask = vk::AccessFlagBits2::eAccelerationStructureReadKHR,
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &bar });

        // Read by recordCompaction once the frame-slot fence has passed.
        if (allowCompaction)
        {
            CompactionBatch batch;
            batch.meshIndices = toBuild;
            batch.handles.reserve(count);
            for (uint32 i = 0; i < count; i++)
                batch.handles.push_back(m_blasList[toBuild[i]].handle);
            batch.frameStamp = m_compactionFrame;
            auto poolRes = dev.createQueryPool(vk::QueryPoolCreateInfo{
                .queryType = vk::QueryType::eAccelerationStructureCompactedSizeKHR, .queryCount = count });
            assert(poolRes.result == vk::Result::eSuccess && "Failed to create compaction query pool");
            batch.queryPool = poolRes.value;
            Globals::device.setDebugName(batch.queryPool, "AS.compactedSize");
            cmd.resetQueryPool(batch.queryPool, 0, count);
            cmd.writeAccelerationStructuresPropertiesKHR((uint32)batch.handles.size(), batch.handles.data(),
                vk::QueryType::eAccelerationStructureCompactedSizeKHR, batch.queryPool, 0);
            m_compactionBatches.push_back(oc::move(batch));
        }
    }

    // Address fill: each aliased entry mirrors its target's address; syncFrameAddresses publishes it per slot.
    for (uint32 m = 0; m < m_numAliasMeshes; ++m)
        if (m_meshAlias[m] != m)
        {
            const uint32 target = m_meshAlias[m];
            markStaticBlasAddr(m, target < m_staticBlasAddr.size() ? m_staticBlasAddr[target] : 0);
        }
}

void AccelerationStructure::recordCompaction(uint32 frameIdx, vk::CommandBuffer cmd)
{
    (void)frameIdx;
    vk::Device dev = Globals::device.getDevice();
    m_compactionFrame++;

    // Retire originals every in-flight TLAS has moved off.
    size_t kept = 0;
    for (RetiredBlas& retired : m_retiredBlas)
    {
        if (m_compactionFrame - retired.frameStamp < RendererVKLayout::NUM_FRAMES_IN_FLIGHT)
        {
            m_retiredBlas[kept++] = oc::move(retired);
            continue;
        }
        dev.destroyAccelerationStructureKHR(retired.handle);
        retired.buffer.destroy();
    }
    m_retiredBlas.resize(kept);

    // Must be more than NUM_FRAMES_IN_FLIGHT: reading earlier makes eWait stall on the live frame.
    bool recordedCopy = false;
    while (!m_compactionBatches.empty()
        && m_compactionFrame - m_compactionBatches.front().frameStamp > RendererVKLayout::NUM_FRAMES_IN_FLIGHT)
    {
        CompactionBatch& batch = m_compactionBatches.front();
        oc::vector<uint64> compactedSizes(batch.meshIndices.size());
        // eWait is a formality: the batch completed behind the frame fence.
        const vk::Result queryResult = dev.getQueryPoolResults(batch.queryPool, 0, (uint32)compactedSizes.size(),
            compactedSizes.size() * sizeof(uint64), compactedSizes.data(), sizeof(uint64),
            vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWait);
        if (queryResult == vk::Result::eSuccess)
        {
            for (uint32 i = 0; i < (uint32)batch.meshIndices.size(); i++)
            {
                const uint32 meshIdx = batch.meshIndices[i];
                Blas& blas = m_blasList[meshIdx];
                if (blas.handle != batch.handles[i]) // rebuilt or evicted since the query: stale result
                    continue;
                const uint64 compactedSize = compactedSizes[i];
                if (compactedSize == 0 || compactedSize >= blas.buffer.getSize())
                {
                    blas.compacted = true; // no win; keep as-is
                    continue;
                }

                Buffer compactBuffer;
                compactBuffer.initialize(compactedSize,
                    vk::BufferUsageFlagBits2::eAccelerationStructureStorageKHR | vk::BufferUsageFlagBits2::eShaderDeviceAddress,
                    vk::MemoryPropertyFlagBits::eDeviceLocal, false, "AS.blasCompact");
                vk::AccelerationStructureCreateInfoKHR ci{
                    .buffer = compactBuffer.getBuffer(),
                    .size = compactedSize,
                    .type = vk::AccelerationStructureTypeKHR::eBottomLevel,
                };
                auto res = dev.createAccelerationStructureKHR(ci);
                assert(res.result == vk::Result::eSuccess && "Failed to create compacted BLAS");
                Globals::device.setDebugName(res.value, oc::format("BLAS mesh {} compacted", meshIdx).c_str());

                cmd.copyAccelerationStructureKHR(vk::CopyAccelerationStructureInfoKHR{
                    .src = blas.handle, .dst = res.value, .mode = vk::CopyAccelerationStructureModeKHR::eCompact });

                m_compactionSavedBytes += blas.buffer.getSize() - compactedSize;
                m_retiredBlas.push_back(RetiredBlas{ blas.handle, oc::move(blas.buffer), m_compactionFrame });
                blas.handle = res.value;
                blas.buffer = oc::move(compactBuffer);
                blas.compacted = true;

                vk::AccelerationStructureDeviceAddressInfoKHR ai{ .accelerationStructure = blas.handle };
                const uint64 blasAddr = dev.getAccelerationStructureAddressKHR(ai);
                // Other slots are written only in their own fenced frame (syncFrameAddresses): their TLAS compute reads them.
                markStaticBlasAddr(meshIdx, blasAddr);
                recordedCopy = true;
            }
        }
        dev.destroyQueryPool(batch.queryPool);
        m_compactionBatches.pop_front();
    }

    if (recordedCopy)
    {
        // Compact copies run in the AS-build stage (no separate copy stage without ray_tracing_maintenance1).
        for (uint32 m = 0; m < m_numAliasMeshes; ++m)
            if (m_meshAlias[m] != m)
            {
                const uint32 target = m_meshAlias[m];
                markStaticBlasAddr(m, target < m_staticBlasAddr.size() ? m_staticBlasAddr[target] : 0);
            }

        vk::MemoryBarrier2 bar{
            .srcStageMask = vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR,
            .srcAccessMask = vk::AccessFlagBits2::eAccelerationStructureWriteKHR,
            .dstStageMask = vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR | vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eAccelerationStructureReadKHR,
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &bar });
    }
}

uint64 AccelerationStructure::getBlasTotalBytes() const
{
    uint64 total = 0;
    for (const Blas& blas : m_blasList)
        if (blas.handle)
            total += blas.buffer.getSize();
    return total;
}

void AccelerationStructure::recordBuildSkinnedBlas(vk::CommandBuffer cmd, uint32 frameIdx, Buffer& vertexBuffer, Buffer& indexBuffer,
    oc::span<const SkinnedBlasBuild> builds)
{
    if (builds.empty())
        return;

    vk::Device dev = Globals::device.getDevice();
    const vk::DeviceAddress vbAddr = vertexBuffer.getDeviceAddress();
    const vk::DeviceAddress ibAddr = indexBuffer.getDeviceAddress();
    oc::vector<Blas>& slot = m_skinnedBlas[frameIdx];
    bool wroteAddresses = false;

    // Pass 1: build geometry + sizes, find total scratch, (re)allocate BLAS buffers for new entries.
    const uint32 count = (uint32)builds.size();
    oc::vector<vk::AccelerationStructureGeometryKHR>& geoms = m_skinnedGeoms;
    oc::vector<vk::AccelerationStructureBuildGeometryInfoKHR>& buildInfos = m_skinnedBuildInfos;
    oc::vector<vk::AccelerationStructureBuildRangeInfoKHR>& ranges = m_skinnedRanges;
    oc::vector<vk::DeviceSize>& scratchOffsets = m_skinnedScratchOffsets;
    geoms.assign(count, vk::AccelerationStructureGeometryKHR{});
    buildInfos.assign(count, vk::AccelerationStructureBuildGeometryInfoKHR{});
    ranges.assign(count, vk::AccelerationStructureBuildRangeInfoKHR{});
    scratchOffsets.assign(count, vk::DeviceSize{ 0 });
    vk::DeviceSize totalScratch = 0;
    const vk::DeviceSize align = m_scratchAlignment;
    slot.resize(count);
    for (uint32 i = 0; i < count; ++i)
    {
        const SkinnedBlasBuild& b = builds[i];
        const uint32 primCount = b.indexCount / 3;
        if (primCount == 0)
            continue; // parked bundle: keep its slot

        vk::AccelerationStructureGeometryTrianglesDataKHR tri{
            .vertexFormat = vk::Format::eR32G32B32Sfloat,
            .vertexStride = sizeof(RendererVKLayout::MeshVertex),
            .maxVertex = b.vertexCount - 1u,
            .indexType = vk::IndexType::eUint32,
        };
        tri.vertexData.deviceAddress = vbAddr;
        tri.indexData.deviceAddress = ibAddr;
        tri.transformData.deviceAddress = 0;

        geoms[i] = vk::AccelerationStructureGeometryKHR{ .geometryType = vk::GeometryTypeKHR::eTriangles, .flags = {} };
        geoms[i].geometry.triangles = tri;
        buildInfos[i] = vk::AccelerationStructureBuildGeometryInfoKHR{
            .type = vk::AccelerationStructureTypeKHR::eBottomLevel,
            .flags = vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastBuild,
            .mode = vk::BuildAccelerationStructureModeKHR::eBuild,
            .geometryCount = 1,
            .pGeometries = &geoms[i],
        };
        uint32 maxPrim = primCount;
        const vk::AccelerationStructureBuildSizesInfoKHR sizes = dev.getAccelerationStructureBuildSizesKHR(vk::AccelerationStructureBuildTypeKHR::eDevice, buildInfos[i], maxPrim);
        scratchOffsets[i] = 0;
        totalScratch = oc::max(totalScratch, (sizes.buildScratchSize + align - 1) & ~(align - 1));

        // Allocated once: the geometry size is constant.
        Blas& blas = slot[i];
        if (!blas.handle)
        {
            blas.buffer.initialize(sizes.accelerationStructureSize,
                vk::BufferUsageFlagBits2::eAccelerationStructureStorageKHR | vk::BufferUsageFlagBits2::eShaderDeviceAddress,
                vk::MemoryPropertyFlagBits::eDeviceLocal, false, "AS.skinnedBlas");
            vk::AccelerationStructureCreateInfoKHR ci{ .buffer = blas.buffer.getBuffer(), .size = sizes.accelerationStructureSize, .type = vk::AccelerationStructureTypeKHR::eBottomLevel };
            auto res = dev.createAccelerationStructureKHR(ci);
            assert(res.result == vk::Result::eSuccess && "Failed to create skinned BLAS");
            blas.handle = res.value;
            Globals::device.setDebugName(blas.handle, oc::format("BLAS skinned mesh {}", b.meshIdx).c_str());
            vk::AccelerationStructureDeviceAddressInfoKHR ai{ .accelerationStructure = blas.handle };
            m_mappedBlasAddresses[frameIdx][b.meshIdx] = dev.getAccelerationStructureAddressKHR(ai);
            wroteAddresses = true;
        }

        ranges[i] = vk::AccelerationStructureBuildRangeInfoKHR{
            .primitiveCount = primCount,
            .primitiveOffset = b.firstIndex * (uint32)sizeof(RendererVKLayout::MeshIndex),
            .firstVertex = b.vertexOffset,
            .transformOffset = 0,
        };
    }
    if (wroteAddresses)
        m_blasAddressBuffers[frameIdx].flushMappedMemory(m_blasAddressBuffers[frameIdx].getSize());

    ensureScratch(m_skinnedBlasScratch[frameIdx], m_skinnedBlasScratchAlignedAddr[frameIdx], totalScratch);

    // Pass 2: rebuild each BLAS in place, serialized with a barrier (which also orders their shared scratch).
    for (uint32 i = 0; i < count; ++i)
    {
        if (ranges[i].primitiveCount == 0)
            continue;
        buildInfos[i].dstAccelerationStructure = slot[i].handle;
        buildInfos[i].scratchData.deviceAddress = m_skinnedBlasScratchAlignedAddr[frameIdx] + scratchOffsets[i];
        const vk::AccelerationStructureBuildRangeInfoKHR* pRange = &ranges[i];
        cmd.buildAccelerationStructuresKHR(buildInfos[i], pRange);

        vk::MemoryBarrier2 bb{
            .srcStageMask = vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR,
            .srcAccessMask = vk::AccessFlagBits2::eAccelerationStructureWriteKHR | vk::AccessFlagBits2::eAccelerationStructureReadKHR,
            .dstStageMask = vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR,
            .dstAccessMask = vk::AccessFlagBits2::eAccelerationStructureWriteKHR | vk::AccessFlagBits2::eAccelerationStructureReadKHR,
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &bb });
    }
}

namespace
{
    // The TLAS build description, shared by the size query and the build.
    struct TlasBuildDesc
    {
        vk::AccelerationStructureGeometryKHR geom;
        vk::AccelerationStructureBuildGeometryInfoKHR buildInfo;
        explicit TlasBuildDesc(vk::DeviceAddress instanceAddr)
        {
            vk::AccelerationStructureGeometryInstancesDataKHR inst{ .arrayOfPointers = vk::False };
            inst.data.deviceAddress = instanceAddr;
            geom = vk::AccelerationStructureGeometryKHR{
                .geometryType = vk::GeometryTypeKHR::eInstances,
                .flags = vk::GeometryFlagBitsKHR::eOpaque,
            };
            geom.geometry.instances = inst;
            buildInfo = vk::AccelerationStructureBuildGeometryInfoKHR{
                .type = vk::AccelerationStructureTypeKHR::eTopLevel,
                .flags = vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastTrace,
                .mode = vk::BuildAccelerationStructureModeKHR::eBuild,
                .geometryCount = 1,
                .pGeometries = &geom,
            };
        }
    };
}

bool AccelerationStructure::ensureTlasCapacity(uint32 frameIdx, uint32 capacity)
{
    // Recreated only when the instance capacity changes.
    if (m_tlas[frameIdx] && capacity == m_tlasCapacity[frameIdx])
        return false;
    vk::Device dev = Globals::device.getDevice();
    const TlasBuildDesc desc(0);
    vk::AccelerationStructureBuildSizesInfoKHR sizes = dev.getAccelerationStructureBuildSizesKHR(vk::AccelerationStructureBuildTypeKHR::eDevice, desc.buildInfo, capacity);
    if (m_tlas[frameIdx])
        dev.destroyAccelerationStructureKHR(m_tlas[frameIdx]);
    m_tlasBuffer[frameIdx].initialize(sizes.accelerationStructureSize,
        vk::BufferUsageFlagBits2::eAccelerationStructureStorageKHR | vk::BufferUsageFlagBits2::eShaderDeviceAddress,
        vk::MemoryPropertyFlagBits::eDeviceLocal, false, "AS.tlas");
    vk::AccelerationStructureCreateInfoKHR ci{
        .buffer = m_tlasBuffer[frameIdx].getBuffer(),
        .size = sizes.accelerationStructureSize,
        .type = vk::AccelerationStructureTypeKHR::eTopLevel,
    };
    auto res = dev.createAccelerationStructureKHR(ci);
    assert(res.result == vk::Result::eSuccess && "Failed to create TLAS");
    m_tlas[frameIdx] = res.value;
    Globals::device.setDebugName(m_tlas[frameIdx], oc::format("TLAS[{}]", frameIdx).c_str());
    ensureScratch(m_tlasScratch[frameIdx], m_tlasScratchAlignedAddr[frameIdx], sizes.buildScratchSize);
    m_tlasCapacity[frameIdx] = capacity;
    return true;
}

void AccelerationStructure::recordBuildTlas(vk::CommandBuffer cmd, uint32 frameIdx, Buffer& instanceBuffer, uint32 count)
{
    assert(m_tlas[frameIdx] && "ensureTlasCapacity must precede recordBuildTlas");
    TlasBuildDesc desc(instanceBuffer.getDeviceAddress());
    desc.buildInfo.dstAccelerationStructure = m_tlas[frameIdx];
    desc.buildInfo.scratchData.deviceAddress = m_tlasScratchAlignedAddr[frameIdx];
    const vk::AccelerationStructureBuildRangeInfoKHR range{
        .primitiveCount = oc::min(count, m_tlasCapacity[frameIdx]), // 0 = an empty TLAS
        .primitiveOffset = 0,
        .firstVertex = 0,
        .transformOffset = 0,
    };
    const vk::AccelerationStructureBuildRangeInfoKHR* pRange = &range;
    cmd.buildAccelerationStructuresKHR(desc.buildInfo, pRange);
}
