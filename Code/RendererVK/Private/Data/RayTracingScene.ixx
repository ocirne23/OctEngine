export module RendererVK:RayTracingScene;

import Core;
import :Layout;
import :AccelerationStructure;

// CPU bookkeeping around the acceleration structures: which meshes owe a BLAS, what each needs, and the GI TLAS
// instance capacity. Owns the AccelerationStructure.
// The build watermark: a static BLAS is built once per mesh, so takeBuildList() scans from m_blasBuiltCount. Builds
// below the watermark (a re-streamed mesh, a reused slot) must be queued explicitly. Skinned output regions and meshes
// created not raytraced never build a static BLAS (noStaticBlas).
export class RayTracingScene final
{
public:
    // onGpuIdle before the TLAS instance buffers are re-created; onTlasGrown after (re-records the GI pipeline).
    void initialize(uint32 maxUniqueMeshes, oc::function<void()> onGpuIdle, oc::function<void(uint32)> onTlasGrown)
    {
        m_onGpuIdle = oc::move(onGpuIdle);
        m_onTlasGrown = oc::move(onTlasGrown);
        m_accel.initialize(maxUniqueMeshes);
    }

    AccelerationStructure& accel() { return m_accel; }
    const AccelerationStructure& accel() const { return m_accel; }

    // ---- MeshInfo lifetime ----
    // Slots just claimed by addMeshInfos. A reused range is below the watermark, so its builds are queued.
    void onMeshInfosAdded(uint32 base, uint32 count, oc::span<const uint32> vertexCounts, bool noStaticBlas, bool reused)
    {
        if (!reused)
        {
            m_vertexCounts.resize(base + count);
            m_noStaticBlas.resize(base + count);
        }
        for (uint32 i = 0; i < count; ++i)
        {
            m_vertexCounts[base + i] = vertexCounts[i];
            m_noStaticBlas[base + i] = noStaticBlas ? 1 : 0;
            if (reused && !noStaticBlas && base + i < m_blasBuiltCount)
                m_pendingRebuilds.push_back(base + i);
        }
    }
    // Neutralizes a freed range: BLASes retire and queued rebuilds are dropped.
    void onMeshInfoRangeFreed(uint32 base, uint32 count)
    {
        for (uint32 i = base; i < base + count; ++i)
        {
            m_vertexCounts[i] = 0;
            m_noStaticBlas[i] = 0;
        }
        m_accel.onMeshRangeFreed(base, count);
        oc::erase_if(m_pendingRebuilds, [&](uint32 meshIdx) { return meshIdx >= base && meshIdx < base + count; });
    }
    // The BLAS goes with the mesh data. Safe: eviction needs the set unreferenced for longer than any in-flight TLAS.
    void onMeshEvicted(uint16 meshInfoIdx) { m_accel.onMeshEvicted(meshInfoIdx); }
    void onMeshStreamedIn(uint16 meshInfoIdx)
    {
        if (m_accel.getMeshAlias(meshInfoIdx) == meshInfoIdx) // an aliased LOD level builds nothing
            m_pendingRebuilds.push_back(meshInfoIdx);
    }

    // ---- The one-time static builds ----
    bool hasPendingBuilds(uint32 meshInfoCount) const { return m_blasBuiltCount < meshInfoCount || !m_pendingRebuilds.empty(); }
    // The queued rebuilds plus every never-built mesh up to `meshInfoCount`; moves the watermark.
    oc::vector<uint32> takeBuildList(uint32 meshInfoCount)
    {
        oc::vector<uint32> buildList = oc::move(m_pendingRebuilds);
        m_pendingRebuilds.clear();
        for (uint32 meshIdx = m_blasBuiltCount; meshIdx < meshInfoCount; ++meshIdx)
            if (!m_noStaticBlas[meshIdx])
                buildList.push_back(meshIdx);
        m_blasBuiltCount = meshInfoCount;
        return buildList;
    }
    const uint32* getVertexCounts() const { return m_vertexCounts.data(); } // BLAS maxVertex, one per MeshInfo
    bool hasStaticBlas(uint32 meshIdx) const { return meshIdx < m_noStaticBlas.size() && !m_noStaticBlas[meshIdx]; }

    // ---- The GI TLAS instance buffers ----
    uint32 getMaxTlasInstances() const { return m_maxTlasInstances; }
    // Doubles until count fits. Called before this frame writes instances, from last frame's count.
    void growTlasInstancesFor(uint32 count)
    {
        if (count <= m_maxTlasInstances)
            return;
        while (m_maxTlasInstances < count)
            m_maxTlasInstances *= 2;
        m_onGpuIdle();
        m_onTlasGrown(m_maxTlasInstances);
        printf("Renderer: grew GI TLAS instance capacity to %u\n", m_maxTlasInstances);
    }

private:
    AccelerationStructure m_accel;
    oc::function<void()> m_onGpuIdle;
    oc::function<void(uint32)> m_onTlasGrown;

    oc::vector<uint32> m_vertexCounts;    // exact per-MeshInfo vertex count (BLAS maxVertex)
    oc::vector<uint8> m_noStaticBlas;     // per MeshInfo: skinned output region or not raytraced (no static BLAS build)
    oc::vector<uint32> m_pendingRebuilds; // re-streamed / recycled meshes awaiting a build
    uint32 m_blasBuiltCount = 0;          // the one-time build watermark
    uint32 m_maxTlasInstances = RendererVKLayout::GI_INITIAL_TLAS_INSTANCES;
};
