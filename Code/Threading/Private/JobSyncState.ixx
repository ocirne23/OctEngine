export module Threading:JobSyncState;

import Core;

import :JobTypes;

export class JobSystemState; // declared before their friend lines

export class JobMutexState
{
protected:

    friend class JobSystemState;

    static constexpr uint32 LockedBit = 1;
    static constexpr uint32 WaitersBit = 2; // parked fibers present; set/cleared under m_listLock

    oc::atomic<uint32> m_state = 0;
    oc::atomic<uint32> m_listLock = 0;
    oc::atomic<uint32> m_numBlockedThreads = 0; // unregistered threads blocked on m_state
    FiberWaitNode* m_waiters = nullptr;          // guarded by m_listLock
};

export class JobEventState
{
protected:

    JobCounter m_counter;
    oc::atomic<bool> m_signaled = false;
};

export template<typename T>
class PerWorkerState
{
protected:

    struct alignas(64) Slot
    {
        T value{};
    };

    oc::unique_ptr<Slot[]> m_slots;
    uint32 m_numSlots = 0;
};
