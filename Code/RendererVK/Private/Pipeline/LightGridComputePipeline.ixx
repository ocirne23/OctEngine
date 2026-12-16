export module RendererVK:LightGridComputePipeline;

import Core;
import Core.glm;

import :VK;
import :Buffer;
import :CommandBuffer;
import :ComputePipeline;
import :DescriptorSet;
import :GridClaim;
import :Layout;
import :RenderParams;
import Settings.fwd;

// ---- Clustered light grid ----
// Three steps, none on the main thread: addLight (inline, any thread: claims the grids the light's box covers in the
// lock-free GridClaim table, and appends its touches), build (a job after the frame's last light: prefix sums and the
// scatter into per-grid lists), upload (the same job, or after a growth on the main thread). The GPU then gathers
// per cell with no atomics (light_grid.cs.glsl).
export class LightGridComputePipeline final
{
public:
	// Demand from build(). The renderer grows the buffers before upload() when it outruns capacity. Failed claims count too.
	struct Demand
	{
		uint32 numGrids = 0;
		size_t gridDataBytes = 0;  // the bump-allocated grid data, incl. every cell of every grid
		uint32 numWorkgroups = 0;
		uint32 lightListSize = 0;
	};

	// tableEntries (a power of two) sizes the GPU hash table and the claim table, which are the same table.
	void initialize(uint32 tableEntries);
	uint32 getTableEntries() const { return m_gridCapacity * 4; }
	void reloadShaders();
	struct RecordParams
	{
		DescriptorSet& descriptorSet;
		Buffer& ubo;
		Buffer& outLightGridBuffer;
	};
	void record(CommandBuffer& commandBuffer, uint32 frameIdx, RecordParams& recordParams);

	// Frame start, before any addLight: snapshots the LOD params and view position, clears the claims and counts.
	void beginFrame(uint32 frameIdx, const LightGridParams& params, const glm::vec3& viewPos);
	// Per light, from any thread.
	void addLight(uint32 lightIdx, const RendererVKLayout::LightInfo& light);
	// After the last addLight of the frame (a job). lights re-walks the overflow lights.
	Demand build(oc::span<const RendererVKLayout::LightInfo> lights);
	bool hostBuffersFit(const Demand& demand) const;
	// Recreates the host buffers and the claim table. The caller waits for the GPU and re-records.
	void resizeHostBuffers(const Demand& demand);
	// Writes the grid jobs, workgroups, light list and the hash table into tableBuffer, plus the indirect dispatch.
	void upload(Buffer& tableBuffer, uint32 tableEntries);
	vk::DescriptorSetLayout getDescriptorSetLayout() const { return m_computePipeline.getDescriptorSetLayout(); }

	// One grid's build record, LIGHT_GRID_JOB_STRIDE uints in light_grid.cs.glsl: keep in sync.
	// cellSize 0 = a DEAD slot (lost a claim race): no workgroups, not in the table.
	struct GridJob
	{
		glm::ivec3 pos;
		uint32 cellSize;
		uint32 dataOffset; // uints into the grid data buffer
		uint32 lightBegin;
		uint32 lightCount; // per-cell candidates
		uint32 largeBegin;
		uint32 largeCount; // evaluated by every pixel of the grid
	};
	static_assert(sizeof(GridJob) == 9 * sizeof(uint32));

private:
	struct PerFrameData
	{
		Buffer inIndirectCommandBuffer;
		oc::span<vk::DispatchIndirectCommand> mappedIndirectCommands;
		Buffer inLightCullBuffer;    // 3 vec4 per light, MAX_LIGHTS
		oc::span<glm::vec4> mappedLightCull;
		Buffer inGridJobsBuffer;
		oc::span<GridJob> mappedGridJobs;
		Buffer inWorkgroupsBuffer;   // 2 uints per workgroup
		oc::span<uint32> mappedWorkgroups;
		Buffer inLightListBuffer;
		oc::span<uint32> mappedLightList;
	};
	using Touch = GridTouches::Touch;
	struct LightWalk // a light's grid range plus what the touch needs
	{
		glm::ivec3 gridMin, gridMax;
		glm::ivec3 boxMinCell, boxMaxCell; // floor of the box, in world units
		bool largeEverywhere;
		bool valid;
	};
	void buildComputeLayout(ComputePipelineLayout& layout);
	void createHostBuffers();
	void createClaimTables();
	LightWalk walkOf(uint32 lightIdx, const RendererVKLayout::LightInfo& light);
	bool isLargeIn(const LightWalk& walk, const glm::ivec3& gridPos, uint32 cellSize) const;
	// false = a claim met the grid capacity; the counts bumped so far are retracted.
	bool touchGrids(const LightWalk& walk, uint32 lightIdx, Touch* out);

	oc::array<PerFrameData, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_perFrameData;
	ComputePipeline m_computePipeline;

	uint32 m_gridCapacity = 0; // tableEntries / 4 (initialize)
	uint32 m_workgroupCapacity = 16384;
	uint32 m_lightListCapacity = 65536;

	// Snapshot from beginFrame (copied, so this interface needs only Settings.fwd).
	struct LodParams
	{
		float lodStart = 0.0f;
		float lodStep = 1.0f;
		float lodPower = 1.0f;
		int   minCellLog2 = 0;
		int   maxCellLog2 = 0;
		int   cellBudget = 1;
	};
	uint32 m_frameIdx = 0;
	LodParams m_params;
	glm::vec3 m_viewPos{ 0.0f };

	// The lock-free claim state (payload = the grid's cell size) + per-slot candidate counts.
	GridClaim m_claim;
	GridTouches m_touches;
	oc::vector<uint32> m_cellCounts;
	oc::vector<uint32> m_largeCounts;
	oc::vector<Touch> m_extraTouches; // build's serial re-walk of the overflow lights

	// Build scratch, reused every frame.
	oc::vector<GridJob> m_grids;
	oc::vector<uint32> m_cellCursor;
	oc::vector<uint32> m_largeCursor;
	oc::vector<uint32> m_lightList;
	oc::vector<uint32> m_workgroups;
	uint32 m_numGrids = 0; // slots in use this frame (dead ones included)
	Demand m_demand;
};
