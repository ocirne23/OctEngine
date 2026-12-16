export module Physics:TaskScheduler;

import Core;
import Threading;

// Solver fork/join callbacks for box3d, run on the engine job system. State is per world (userTaskContext).
// box3d has already sliced each phase; a task is an opaque closure: run it exactly once, on any thread.
// The step runs on the main thread: finish() MUST block, and box3d forbids parking the step's fiber.
// JobSystem::wait() helps on main, so the blocking wait runs ready jobs instead of suspending.
export class PhysicsTaskScheduler final
{
public:

    // The plain C spelling of b3TaskCallback*, so b3WorldDef takes these without a cast.
    using TaskFn = void (*)(void* taskContext);

    // -> b3WorldDef::enqueueTask / finishTask. The job system must outlive the world (see OC_SEG_PHYSICS).
    static void* enqueue(TaskFn task, void* taskContext, void* userContext, const char* taskName);
    static void finish(void* userTask, void* userContext);

    // -> b3WorldDef::workerCount: job workers plus the stepping thread. Clamped to [1, B3_MAX_WORKERS].
    static int defaultWorkerCount();

private:

    static constexpr uint32 c_maxTasks = 256; // B3_MAX_TASKS, static_asserted against it in the .cpp

    // box3d enqueues at most B3_MAX_TASKS per step and finishes them within it, so a masked cursor never reuses a live slot.
    struct TaskSlot
    {
        TaskFn task = nullptr;
        void* context = nullptr;
        JobCounter counter;
    };

    static void runSlot(TaskSlot& slot);

    TaskSlot m_slots[c_maxTasks];
    oc::atomic<uint32> m_cursor = 0;
};
