# Memory: the allocation tracker and the Memory panel

How every CPU allocation is attributed to a profile-scope path (`Core.MemoryTracker`), and the UI "Memory" panel that draws it as a
treemap: live bytes, churn, and the VRAM view of every GPU allocation.

**Code:** `Code/Core/Public/MemoryTracker.ixx`, `Code/Core/Private/MemoryTracker.cpp`,
`Code/Core/Public/Allocator.ixx` (the hooks), `Code/UI/Private/MemoryPanel/`.

**See also:** [CONTEXT.md](CONTEXT.md) (`Core.Allocator`: the hook contract), [OcSTL.md](OcSTL.md) (blocks have no header, over-aligned
frees), [App's CommandLine.md](../App/CommandLine.md) (`--vram-dump`: the VRAM view as a text file, unattended).

---

## The tracker (`Globals::memoryTracker`)

`Core.MemoryTracker`. **NOT re-exported from `Core.ixx`** — its only consumer is the UI Memory panel.

`Globals::memoryTracker` attributes every allocation to the **PROFILE-SCOPE PATH open on the
allocating thread.**

* The allocator hooks walk and build a `MemScopeNode` tree — `MAX_NODES` 4096, bump-allocated from a
  pool and never freed.
* Live pointers sit in a **64-shard open-addressing map** (`NUM_SHARDS` 64 × `SHARD_CAPACITY` 8192 =
  512K entries at 24 B each), preallocated, lock-striped.
* The tracked-bytes / count / dropped counters are **per shard, plain fields written under the shard
  lock** — no global atomics, which would be a contended RMW on one line for every alloc/free. The
  getters sum the 64 shards without locking.
* The spare shard bytes hold **debug counters** (`getMapStats`): cumulative allocs / frees, failed
  shard-lock attempts, and each shard's peak fill. The Memory panel shows them as per-frame rates plus
  the fullest shard's peak against the 75% insert cap.

**Construction through `#pragma init_seg`:** allocator `.CRT$XCA` → profiler `XCA1` → tracker `XCA2`
(`InitSeg.h`), so static-init allocations are tracked and these three destruct after everything else.

* **The hooks NEVER allocate** — everything is preallocated in the tracker ctor, before the hooks
  install.
* **Pools deliberately leak at exit**: the dtor only uninstalls the hooks, since later global dtors
  still free tracked memory.
* There is no hook suppression. The profiler's tracks are an inline array, so `registerTrack` binds
  the registering thread's track BEFORE its ring allocates, and the ring is attributed to a
  "Profiler track" scope.
* Unregistered threads land in `<other threads>`; overflow counts into `getDroppedAllocs` (red in the
  panel).
* **Node identity is the name-literal pointer.**

---

## The "Memory" panel (`UI:MemoryPanel`)

A squarified treemap: one box per scope path, area ∝ the selected metric, nested, coloured by
category. **A path's own bytes are the uncovered parent background.** Click zooms; the tooltip shows
live / self / churn / rate.

| Metric | Meaning |
|---|---|
| Live bytes | Currently allocated. |
| Cumulative | Total allocated since startup — the churn finder. |
| Churn/s | **ALLOCATOR BANDWIDTH**: per-path bytes/sec. |
| VRAM | **Not the tracker:** every live GPU allocation (RendererVK's `GpuAllocator` registry), by debug name. |

### Zoom and navigation

Every node has a zoom `id` (the `MemScopeNode` pointer, or the VRAM path hash) and a `parent` index;
the breadcrumb and tooltip path walk the parent indices. Left-click zooms in, right-click zooms out one level. **`sortChildren` re-points the grandchildren's
parent after each sibling sort.** The drawing reads `m_snapshotMetric`, not `m_metric`, because the
header can switch the metric after this frame's snapshot was built.

### VRAM

**VRAM** builds the tree from names, not scopes. The top level is Images / Buffers (device-local) /
Host-visible (system RAM) / VMA block slack (reserved − used). Below it, the name splits into a path —
on `/` or `\` when it has one (texture file paths), else on `.` (`GI.volumeSky`) — and **equal names
merge into one box.** The snapshot stores each name with a `'\0'` after every segment, so one byte sort
puts siblings next to each other and every segment is a C string in place. A node's zoom id is the
FNV hash of its path, so zoom survives the rebuild. The header shows used / VMA blocks and the
driver's device-local usage against the budget. VRAM mode does not sample the churn rates; switching
back reseeds them.

The VRAM tooltip lists the box's OWN allocations (up to 8; `ViewNode::firstEntry` + `liveCount` index
`m_vramEntries`, whose self entries sort first): an image's extent, format, mips / layers / MSAA and
usage; a buffer's requested size (and the allocation when larger) and usage; both the memory type
flags, mapped, and dedicated vs the VMA block size. The data is `GpuAllocationInfo` (RendererVK), the
Vulkan names come from `Renderer::gpuEnumName` (`vk::to_string`, so a hover allocates).

### Churn/s

Churn/s is computed **panel-side**, by sampling each node's cumulative counters every prepare and
folding the delta into a 0.5 s-half-life EMA keyed by `MemScopeNode` pointer (stable and
pool-bounded).

* A sample gap over 1 s only reseeds baselines, so reopening the panel never spikes.
* **Tracking-disabled FREEZES the rates** — the counters stand still, and folding zero deltas would
  decay every rate to 0.
* Sampling runs every frame whatever the metric, so switching to Churn/s shows warm data.
* Under Churn/s the header shows total bandwidth and all figures carry a "/s" suffix.

### The panel's own cost

**The tracker itself is untouched — no per-frame state on the allocation hot path.** The panel
allocates nothing per frame once warm either (it would show in its own treemap): the snapshot is a
flat vector of trivial nodes whose children sit in a contiguous index range, and the treemap layout
runs on two kept stacks.
