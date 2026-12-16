module;

#include <box3d/box3d.h>

module Physics;

import Core;
import Threading;

import :TaskScheduler;

// One literal name for every task, not box3d's taskName: that lives in a transient buffer and ProfileRecord keeps names by pointer.
// Not gated: the record volume is bounded by the step rate (about 15.6K records/sec at most).
void PhysicsTaskScheduler::runSlot(TaskSlot& slot)
{
    slot.task(slot.context);
}

void* PhysicsTaskScheduler::enqueue(TaskFn task, void* taskContext, void* userContext, const char*)
{
    static_assert(c_maxTasks == B3_MAX_TASKS, "the task ring must match box3d's per-step enqueue cap");
    static_assert((c_maxTasks & (c_maxTasks - 1)) == 0, "the task ring masks the cursor, so it must be a power of two");

    // The job system is always live here (see OC_SEG_PHYSICS).
    PhysicsTaskScheduler& scheduler = *static_cast<PhysicsTaskScheduler*>(userContext);
    TaskSlot& slot = scheduler.m_slots[scheduler.m_cursor.fetch_add(1, oc::memory_order_relaxed) & (c_maxTasks - 1)];
    assert(slot.counter.isDone() && "box3d enqueued more than B3_MAX_TASKS in one step - the ring wrapped onto a live task");
    slot.task = task;
    slot.context = taskContext;
    // High: the step blocks in finish() until these land.
    Globals::jobSystem.submit([&slot] { runSlot(slot); }, { "Physics Job", EProfileCategory::Physics },
        EJobPriority::High, &slot.counter);
    return &slot;
}

// One marker per fork/join point, on the stepping thread. wait() helps, so unrelated jobs run inside this scope.
void PhysicsTaskScheduler::finish(void* userTask, void*)
{
    ProfileScope scope("Physics fork/join", EProfileCategory::Physics);
    Globals::jobSystem.wait(static_cast<TaskSlot*>(userTask)->counter);
}

int PhysicsTaskScheduler::defaultWorkerCount()
{
    return int(oc::clamp<uint32>(Globals::jobSystem.getNumWorkers(), 1u, uint32(B3_MAX_WORKERS)));
}
