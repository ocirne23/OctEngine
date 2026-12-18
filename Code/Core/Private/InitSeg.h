#pragma once

// Static-init and teardown order of engine globals (the one authority). Construction runs top to bottom, destruction
// (atexit, main thread) bottom to top. A global WITHOUT a pragma lands in plain ".CRT$XCU": it constructs after XCA and
// before every numbered XCU, so it destructs after all of them. __pragma (not #pragma) expands the macro below.

// ---- Core bootstrap: allocator first (global new/delete), then the profiler and memory tracker that hook it ----
#define OC_SEG_CORE_ALLOCATOR      ".CRT$XCA"
#define OC_SEG_CORE_PROFILER       ".CRT$XCA1"
#define OC_SEG_CORE_MEMORY_TRACKER ".CRT$XCA2"

// Settings: read by global constructors and by destructors, so it sits after the XCA bootstrap and before every engine global.
#define OC_SEG_SETTINGS            ".CRT$XCA3"

// The script host: its dtor frees the script DLLs (so after ~World: script components call into them) and uses FileSystem's
// plain-XCU globals (so before them).
#define OC_SEG_SCRIPT_HOST ".CRT$XCU05"

// ---- RendererVK internals: instance, device, renderer, data managers. Teardown runs managers first, instance last ----
#define OC_SEG_VK_INSTANCE ".CRT$XCU1"
#define OC_SEG_VK_DEVICE   ".CRT$XCU2"
#define OC_SEG_VK_RENDERER ".CRT$XCU3"
#define OC_SEG_VK_DATA     ".CRT$XCU4"

// GPU effect systems: their handles free renderer slots, so they destruct before the renderer and after ~World (XCU8).
#define OC_SEG_GPU_EFFECTS ".CRT$XCU45"

// ---- Teardown-ordered engine globals, destructing before all of the above ----
// Every EntityPtr holder must sit above jobSystem: destroying an entity reaches PerWorker::local(), which needs the live worker context.
#define OC_SEG_JOB_SYSTEM      ".CRT$XCU5"
#define OC_SEG_PHYSICS         ".CRT$XCU51" // ~PhysicsWorld fans tasks onto the job system, so it must beat ~JobSystem
#define OC_SEG_NETWORK_MANAGER ".CRT$XCU6"
#define OC_SEG_SCRIPT_EVENTS   ".CRT$XCU7" // ~World releases its undrained EntityChange queue first (it needs World's spawn templates)
#define OC_SEG_WORLD           ".CRT$XCU8"
#define OC_SEG_UI              ".CRT$XCU9"

// ---- Procedural world systems: destruct first. They free render chunks, collider bodies, and may wait on jobs ----
// Order among them is link-order-undefined; their dtors must not depend on each other.
#define OC_SEG_PROCEDURAL ".CRT$XCUA"

// Nav: its dtor waits on field-build jobs and touches no other global.
#define OC_SEG_NAV ".CRT$XCUB"

#define OC_INIT_SEG(seg) __pragma(warning(disable: 4075)) __pragma(init_seg(seg)) __pragma(warning(default: 4075))
