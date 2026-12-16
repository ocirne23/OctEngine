module;

#include <intrin.h>
#ifdef _MSC_VER // clang on ELF honours the pragma too, and lld then looks for a Synchronization.lib
#pragma comment(lib, "Synchronization.lib") // WaitOnAddress with a timeout (idle's forced sleep)
#else
#include "OcFiberCompat.h" // Linux: the Win32 fiber / thread calls below, and OcFiberSafeTls in place of /GT
#endif

module Threading;

import Core;
import Core.Log;
import Core.Windows;

import :Job;
import :MPMCQueue;
import :JobSystemState;

// FIBER_FLAG_FLOAT_SWITCH: a macro in winbase.h, doesn't cross the header-unit boundary.
static constexpr DWORD FiberFlagFloatSwitch = 0x1;

// The worker (or registered main) context of this thread. Fibers migrate across a parked wait: never cache it across one (/GT).
// On Linux (no /GT) every thread_local of this file is an OcFiberSafeTls.
#ifdef _MSC_VER
static thread_local WorkerContext* t_worker = nullptr;
#else
static OcFiberSafeTls<WorkerContext*, 0> t_worker;
#endif

// Nesting depth of inline job execution on a non-fiber thread. Capped at MaxHelpDepth so the host stack cannot grow under load;
// past the cap the thread just waits (the workers guarantee progress).
#ifdef _MSC_VER
static thread_local uint32 t_helpDepth = 0;
#else
static OcFiberSafeTls<uint32, 1> t_helpDepth;
#endif
static constexpr uint32 MaxHelpDepth = 4;

// The external helper's consecutive failed High-ring pops. Past a few, externalHelperWait sleeps timed (see idle()).
#ifdef _MSC_VER
static thread_local uint32 t_helperMissStreak = 0;
#else
static OcFiberSafeTls<uint32, 2> t_helperMissStreak;
#endif

// The innermost job on a NON-FIBER thread. On a fiber the slot is Fiber::currentJob (it travels with the fiber).
// currentJobSlot() picks the right one; re-resolve it after anything that can park.
#ifdef _MSC_VER
static thread_local Job* t_currentJob = nullptr;
#else
static OcFiberSafeTls<Job*, 3> t_currentJob;
#endif

static Job** currentJobSlot()
{
    WorkerContext* ctx = t_worker;
    return (ctx && ctx->currentFiber) ? &ctx->currentFiber->currentJob : &t_currentJob;
}

// ThreadLocalScope's pin count (debug only). Nonzero: nothing may park this fiber or run another job body here.
#ifdef _MSC_VER
static thread_local uint32 t_tlsPinDepth = 0;
#else
[[maybe_unused]] static OcFiberSafeTls<uint32, 4> t_tlsPinDepth; // read only by asserts (unevaluated outside Debug)
#endif

static void assertNotThreadLocalPinned()
{
    assert(t_tlsPinDepth == 0 && "a ThreadLocalScope is alive across a fiber park or an inline job: thread-local state would change hands");
}

void JobSystemState::debugThreadLocalPin(int delta)
{
#ifndef NDEBUG
    assert(delta > 0 || t_tlsPinDepth > 0);
    t_tlsPinDepth += uint32(delta);
#else
    (void)delta;
#endif
}

// Internal rings (free fibers/jobs, resume queue): a push can transiently fail while a preempted popper has claimed
// a cell but not republished it. The popper is running, so spinning is correct and bounded.
template<typename T>
static void pushMust(MPMCQueue<T>& queue, const T& value)
{
    while (!queue.push(value))
        _mm_pause();
}

// Worker sizing threshold in PHYSICAL cores (CONTEXT.md, Worker sizing).
static constexpr uint32 c_logicalWorkerCoreMax = 16;

// Physical core count; 0 on failure (the caller falls back to logical / 2).
#ifndef _MSC_VER
// Linux: distinct (package, core) pairs in /proc/cpuinfo.
static uint32 physicalCoreCount()
{
    FILE* cpuinfo = fopen("/proc/cpuinfo", "r");
    if (!cpuinfo)
        return 0;
    oc::vector<uint64> cores;
    char line[256];
    uint32 package = 0;
    while (fgets(line, sizeof(line), cpuinfo))
    {
        uint32 value = 0;
        if (sscanf(line, "physical id : %u", &value) == 1)
            package = value;
        else if (sscanf(line, "core id : %u", &value) == 1)
        {
            const uint64 key = (uint64(package) << 32) | value;
            if (oc::find(cores.begin(), cores.end(), key) == cores.end())
                cores.push_back(key);
        }
    }
    fclose(cpuinfo);
    return uint32(cores.size());
}
#else
static uint32 physicalCoreCount()
{
    DWORD bytes = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &bytes);
    if (bytes == 0)
        return 0;
    oc::vector<uint8> buffer(bytes);
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore,
        reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data()), &bytes))
        return 0;
    uint32 cores = 0;
    for (DWORD offset = 0; offset < bytes;)
    {
        const auto* info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data() + offset);
        cores += info->Relationship == RelationProcessorCore;
        offset += info->Size;
    }
    return cores;
}
#endif

void JobSystem::initialize(const JobSystemDesc& desc)
{
    ProfileScope scope("JobSystem::initialize", EProfileCategory::Threading);

    assert(m_numContexts == 0 && "JobSystem initialized twice");
    // Worker count: CONTEXT.md, Worker sizing. The -2 is the main thread and the window thread.
    const uint32 logical = oc::max(1u, std::thread::hardware_concurrency());
    const uint32 queried = physicalCoreCount();
    // 0 = the topology query failed; SMT is 2-way everywhere we run, so halving estimates physical.
    const uint32 physical = queried ? queried : oc::max(1u, logical / 2);
    const uint32 cores = physical <= c_logicalWorkerCoreMax ? oc::max(logical, physical) : physical;
    m_numWorkers = desc.numWorkers ? desc.numWorkers : oc::max(1u, cores - 2);
    // +2: the main thread (context 0) and the external helper slot (registerExternalHelper).
    m_numContexts = m_numWorkers + 2;
    m_numFibers = desc.numFibers;
    m_jobPoolCapacity = oc::bitCeil(desc.jobPoolCapacity);
    m_targetChunkNs = oc::max(1000u, desc.parallelForTargetChunkNs);

    m_jobPool = oc::make_unique<Job[]>(m_jobPoolCapacity);
    m_freeJobs.initialize(m_jobPoolCapacity);
    for (uint32 i = 0; i < m_jobPoolCapacity; ++i)
        m_freeJobs.push(i);

    for (uint32 p = 0; p < NumJobPriorities; ++p)
        m_readyQueues[p].initialize(desc.queueCapacity);
    for (PostUpdateBatch& b : m_postUpdate)
        b.queue.initialize(desc.postUpdateQueueCapacity);

    m_fibers = oc::make_unique<Fiber[]>(m_numFibers);
    m_freeFibers.initialize(m_numFibers);
    m_resumeQueue.initialize(m_numFibers * 2); // 2x: a ring "full" can be transient, keep it unreachable
    m_yieldQueue.initialize(m_numFibers * 2);
    for (uint32 i = 0; i < m_numFibers; ++i)
    {
        m_fibers[i].handle = CreateFiberEx(desc.fiberStackCommit, desc.fiberStackReserve, FiberFlagFloatSwitch, &JobSystem::fiberEntry, &m_fibers[i]);
        assert(m_fibers[i].handle);
        m_freeFibers.push(i);
    }

    m_contexts = oc::make_unique<WorkerContext[]>(m_numContexts);
    for (uint32 i = 0; i < m_numContexts; ++i)
    {
        m_contexts[i].index = i;
        m_contexts[i].stealSeed = (0x9e3779b9u * (i + 1)) | 1u;
        m_contexts[i].isWorker = i != 0 && i <= m_numWorkers; // 0 = main, last = external helper: both help, never own continuations
        m_contexts[i].deque.initialize(desc.dequeCapacity);
    }
    t_worker = &m_contexts[0]; // the calling (main) thread becomes the helper context
    // Main is the frame's critical path and makes most submits: ABOVE_NORMAL gets it a core back ahead of the workers.
    static constexpr int c_threadPriorityAboveNormal = 1; // THREAD_PRIORITY_ABOVE_NORMAL: a macro, does not cross the header-unit boundary
    SetThreadPriority(GetCurrentThread(), c_threadPriorityAboveNormal);

    m_running.store(true);
    m_threads.reserve(m_numWorkers);
    for (uint32 i = 1; i <= m_numWorkers; ++i)
    {
        std::thread& thread = m_threads.emplace_back(&JobSystem::workerMain, this, i);
        wchar_t threadName[24] = L"JobWorker";
        threadName[9] = wchar_t(L'0' + (i - 1) / 10);
        threadName[10] = wchar_t(L'0' + (i - 1) % 10);
        threadName[11] = 0;
        SetThreadDescription(HANDLE(thread.native_handle()), threadName);
    }
    m_timerThread = std::thread(&JobSystem::timerMain, this);
    SetThreadDescription(HANDLE(m_timerThread.native_handle()), L"JobTimer");

    char buf[128];
    sprintf_s(buf, "JobSystem: %u workers, %u fibers, %u pooled jobs", m_numWorkers, m_numFibers, m_jobPoolCapacity);
    Log::info(buf);
}

void JobSystemState::shutdown()
{
    ProfileScope scope("JobSystem::shutdown", EProfileCategory::Threading);

    if (!m_running.exchange(false)) // false since construction OR a previous shutdown: idempotent
        return;
    {
        std::lock_guard lock(m_timedMutex); // a sleeping timer thread must observe m_running == false
    }
    m_timedCv.notify_all();
    m_wakeEpoch.fetch_add(1, oc::memory_order_release);
    m_wakeEpoch.notify_all();
    for (std::thread& thread : m_threads)
        thread.join();
    m_timerThread.join();

    // nothing runs leftovers anymore - still release their captures/pool slots and unblock waiters
    for (uint32 p = 0; p < NumJobPriorities; ++p)
    {
        Job* job;
        while (m_readyQueues[p].pop(job))
            dropJob(job);
    }
    for (uint32 i = 0; i < m_numContexts; ++i)
        while (Job* job = m_contexts[i].deque.steal())
            dropJob(job);
    for (PostUpdateBatch& b : m_postUpdate)
    {
        Job* job; // post-update jobs whose kick never came
        while (b.queue.pop(job))
            dropJob(job);
    }
    for (uint32 i = 0; i < m_numFibers; ++i)
    {
        assert(m_fibers[i].state != Fiber::EState::Parked && "fiber parked across shutdown - a wait never completed");
        DeleteFiber(m_fibers[i].handle);
    }
    m_threads.clear();
    m_fibers.reset();
    m_contexts.reset();
    m_jobPool.reset();
    m_numContexts = 0;
    m_numWorkers = 0;
    m_numFibers = 0;
    t_worker = nullptr;
    Log::info("JobSystem: shut down");
}

JobSystemStats JobSystemState::collectStats() const
{
    ProfileScope scope("JobSystem stats", EProfileCategory::Threading);

    JobSystemStats stats;
    stats.numWorkers = m_numWorkers;
    stats.numFibers = m_numFibers;
    stats.numPooledInFlight = m_pooledInFlight.load(oc::memory_order_relaxed);
    stats.numInlineFallbacks = m_numInlineFallbacks.load(oc::memory_order_relaxed);
    for (uint32 i = 0; i < m_numContexts; ++i)
    {
        const WorkerContext& ctx = m_contexts[i];
        stats.numExecuted += ctx.numExecuted;
        stats.numStolen += ctx.numStolen;
        stats.numParked += ctx.numParked;
        stats.numResumed += ctx.numResumed;
        stats.numSleeps += ctx.numSleeps;
        stats.numPreempted += ctx.numPreempted;
        stats.busyNs += ctx.busyNs;
    }
    return stats;
}

void __stdcall JobSystemState::fiberEntry(void* param)
{
    Globals::jobSystem.fiberMain(*static_cast<Fiber*>(param));
}

void JobSystemState::fiberMain(Fiber& fiber)
{
    for (;;)
    {
        execute(*fiber.job);
        fiber.state = Fiber::EState::Finished;
        SwitchToFiber(fiber.returnFiber);
    }
}

void JobSystemState::runFiber(WorkerContext& ctx, Fiber* fiber)
{
    assert(fiber->debugRunning.exchange(1, oc::memory_order_acq_rel) == 0 && "fiber running on two workers");
    fiber->returnFiber = ctx.schedulerFiber;
    // Profile scopes ride the fiber: a resumed park replays them, a fresh job starts with none. profileBase = this thread's open depth.
    if (fiber->state == Fiber::EState::Parked || fiber->state == Fiber::EState::Yielded)
    {
        fiber->profileBase = Globals::profiler.resumeScopes(fiber->profileScopes);
    }
    else
    {
        fiber->profileScopes.depth = 0;
        fiber->profileBase = Globals::profiler.threadTrack()->m_openDepth;
    }
    fiber->state = Fiber::EState::Running;
    ctx.currentFiber = fiber;
    SwitchToFiber(fiber->handle);
    ctx.currentFiber = nullptr;
    assert((fiber->debugRunning.store(0, oc::memory_order_release), true));
    // read the state BEFORE publishing switchDone: the instant a parked fiber is resumable it can
    // be picked up, finish elsewhere, and have every field here rewritten for a new job
    const Fiber::EState state = fiber->state;
    if (state == Fiber::EState::Parked)
    {
        fiber->switchDone.store(1, oc::memory_order_release);
    }
    else if (state == Fiber::EState::Yielded)
    {
        // Fully switched out: resumable at once, by this worker after its resume pops or by any other.
        pushMust(m_yieldQueue, fiber);
        wakeOne();
    }
    else
    {
        assert(state == Fiber::EState::Finished);
        fiber->job = nullptr;
        m_freeFibers.push(uint32(fiber - m_fibers.get()));
        wakeOne(); // a worker that slept on fiber exhaustion can start jobs again
    }
}

void JobSystemState::workerMain(uint32 contextIndex)
{
    WorkerContext& ctx = m_contexts[contextIndex];
    t_worker = &ctx;
    // Register eagerly under the worker's own name: lazy registration would race SetThreadDescription and bill its one-time cost to the first scope.
    char profileName[16] = "JobWorker";
    profileName[9] = char('0' + (contextIndex - 1) / 10);
    profileName[10] = char('0' + (contextIndex - 1) % 10);
    profileName[11] = 0;
    Globals::profiler.registerThread(profileName, Profiler::SORT_KEY_WORKER + (contextIndex - 1));

    ctx.schedulerFiber = ConvertThreadToFiberEx(nullptr, FiberFlagFloatSwitch);
    for (;;)
    {
        Fiber* fiber;
        if (m_resumeQueue.pop(fiber)) // resumed waits first: they hold fibers and gate dependents
        {
            ctx.numResumed++;
            ctx.idleStreak = 0;
            runFiber(ctx, fiber);
            continue;
        }
        if (m_yieldQueue.pop(fiber)) // a started job that stepped aside: finish it before starting new ones
        {
            ctx.idleStreak = 0;
            runFiber(ctx, fiber);
            continue;
        }
        if (!m_running.load(oc::memory_order_relaxed))
            break;
        uint32 fiberIndex;
        if (m_freeFibers.pop(fiberIndex))
        {
            if (Job* job = getWork(ctx))
            {
                fiber = &m_fibers[fiberIndex];
                fiber->job = job;
                ctx.idleStreak = 0;
                runFiber(ctx, fiber);
                continue;
            }
            m_freeFibers.push(fiberIndex);
        }
        // A ring that looks non-empty after a miss streak is a claimed, unpublished cell: sleep (see Scheduling.md, Idle and wake).
        idle(ctx, ++ctx.idleStreak >= 4);
    }
    ConvertFiberToThread();
    t_worker = nullptr;
}

void JobSystemState::execute(Job& job)
{
    // pooled jobs never use their dependency counter - repurpose it as a double-run tripwire
    assert(!(job.flags & EJobFlag_Pooled) || job.pending.fetch_add(1, oc::memory_order_acq_rel) == 0);
    if (WorkerContext* ctx = t_worker)
        ctx->numExecuted++;
    const Clock::time_point timedStart = Clock::now();
    // Publish this job as the current one (preemptionPoint reads its priority); nested runs stack, so the outer one is restored.
    Job* const outerJob = *currentJobSlot();
    *currentJobSlot() = &job;
    if (job.name) // the scope migrates with the fiber if the body parks
    {
        ProfileScope profileScope(job.name, job.profileCategory);
        job.invoke(job.storage);
    }
    else
        job.invoke(job.storage);
    *currentJobSlot() = outerJob; // re-resolved: a fiber slot follows the fiber to whichever thread resumed it
    // The same graph node never runs concurrently with itself, so a plain EMA is race-free.
    const uint64 elapsedNs = uint64(std::chrono::nanoseconds(Clock::now() - timedStart).count());
    const uint64 us = oc::max<uint64>(1, elapsedNs / 1000);
    const uint32 old = job.costEmaUs;
    job.costEmaUs = old ? uint32(oc::min<uint64>((uint64(old) * 3 + us) / 4, UINT32_MAX)) : uint32(oc::min<uint64>(us, UINT32_MAX));
    if (WorkerContext* ctx = t_worker) // re-read: the job may have parked and migrated
        ctx->busyNs += elapsedNs;
    Job* const* successors = job.successors;
    const uint32 numSuccessors = job.numSuccessors;
    JobCounter* signal = job.signal;
    if (job.flags & EJobFlag_Pooled)
    {
        if (job.destroy)
            job.destroy(job.storage);
        releasePooledJob(&job);
    }
    uint32 numReady = 0;
    for (uint32 i = 0; i < numSuccessors; ++i)
        if (successors[i]->pending.fetch_sub(1, oc::memory_order_acq_rel) == 1)
        {
            pushReadyJob(successors[i]);
            ++numReady;
        }
    if (numReady)
    {
        // re-read t_worker: the job body may have parked and resumed on a different thread. A
        // worker pops one successor itself right after this; wake helpers for the rest.
        WorkerContext* ctx = t_worker;
        const uint32 numToWake = (ctx && ctx->isWorker) ? numReady - 1 : numReady;
        if (numToWake)
            wakeMany(numToWake);
    }
    if (signal)
        signalCounter(*signal);
}

Job* JobSystemState::getWork(WorkerContext& ctx)
{
    if (Job* job = ctx.deque.pop())
        return job;
    Job* job;
    for (uint32 p = 0; p < NumJobPriorities; ++p)
        if (m_readyQueues[p].pop(job))
            return job;
    return trySteal(ctx);
}

// A helping thread takes High and Normal only: a Low job taken inside a short join would hold the frame for its whole run.
Job* JobSystemState::getHelpWork(WorkerContext& ctx)
{
    Job* job;
    for (uint32 p = 0; p < uint32(EJobPriority::Low); ++p)
        if (m_readyQueues[p].pop(job))
            return job;
    job = trySteal(ctx);
    if (job && job->effectivePriority == EJobPriority::Low)
    {
        submitReady(job); // back to the shared Low ring (a non-worker has no deque) + wake a worker
        return nullptr;
    }
    return job;
}

Job* JobSystemState::trySteal(WorkerContext& ctx)
{
    uint32 seed = ctx.stealSeed;
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    ctx.stealSeed = seed;
    const uint32 numContexts = m_numContexts;
    uint32 victim = seed % numContexts;
    for (uint32 i = 0; i < numContexts; ++i)
    {
        if (victim != ctx.index)
            if (Job* job = m_contexts[victim].deque.steal())
            {
                ctx.numStolen++;
                return job;
            }
        if (++victim == numContexts)
            victim = 0;
    }
    return nullptr;
}

void JobSystemState::pushReadyJob(Job* job)
{
    WorkerContext* ctx = t_worker;
    if (ctx && ctx->isWorker && ctx->deque.push(job))
        return; // continuations run LIFO on the worker that made them ready
    if (m_readyQueues[uint32(job->effectivePriority)].push(job))
        return;
    // full (or transiently full behind a preempted popper): run it here rather than lose it
    m_numInlineFallbacks.fetch_add(1, oc::memory_order_relaxed);
    execute(*job);
}

void JobSystemState::submitReady(Job* job)
{
    assert(m_numContexts != 0 && "JobSystem used before initialize()");
    pushReadyJob(job);
    wakeOne();
    // High jobs also ping the sleeping window-thread helper. wakeOne's seq_cst fence pairs with the helper's announce+recheck.
    if (job->effectivePriority == EJobPriority::High && m_helperSleeping.load(oc::memory_order_relaxed))
        wakeHelper();
}

void JobSystemState::queuePostUpdate(Job* job, EPostUpdateBatch batch)
{
    if (!m_postUpdate[uint32(batch)].queue.push(job))
    {
        // full: run it out of phase rather than lose it
        m_numInlineFallbacks.fetch_add(1, oc::memory_order_relaxed);
        assert(false && "post-update queue full - raise JobSystemDesc::postUpdateQueueCapacity");
        execute(*job);
    }
}

void JobSystem::kickPostUpdateJobs()
{
    // Snapshot first: a job queued from inside a running body must land in the NEXT batch. The counter is only add()ed here,
    // on main, after joinPostUpdateJobs() emptied it.
    for (PostUpdateBatch& b : m_postUpdate)
    {
        oc::small_vector<Job*, 64> batch;
        Job* job;
        while (b.queue.pop(job))
            batch.push_back(job);
        if (batch.empty())
            continue;

        ProfileScope scope("Post-update kick", EProfileCategory::Threading);
        assert(b.counter.isDone() && "kicked twice without a joinPostUpdateJobs() between");
        b.counter.add(uint32(batch.size())); // whole batch up front: a job may finish before the last push
        b.counter.m_label = batch.back()->name;
        for (Job* batchJob : batch)
            batchJob->signal = &b.counter;
        submitReadyBatch(oc::span<Job* const>(batch.data(), batch.size()));
    }
}

void JobSystem::joinPostUpdateJobs(EPostUpdateBatch batch)
{
    // Nothing in flight: no scope, so an unused feature leaves no per-frame record. Only the kick add()s, on main, so nothing
    // can appear between the check and the wait.
    JobCounter& counter = m_postUpdate[uint32(batch)].counter;
    if (counter.isDone())
        return;

    ProfileScope scope(batch == EPostUpdateBatch::Frame ? "Post-update join" : "Post-update sim join", EProfileCategory::Wait);
    wait(counter); // main helps, so a batch still running gets finished here
}

void JobSystemState::submitReadyBatch(oc::span<Job* const> jobs)
{
    assert(m_numContexts != 0 && "JobSystem used before initialize()");
    for (Job* job : jobs)
    {
        if (!m_readyQueues[uint32(job->effectivePriority)].push(job))
        {
            m_numInlineFallbacks.fetch_add(1, oc::memory_order_relaxed);
            execute(*job);
        }
    }
    wakeMany(uint32(jobs.size()));
    if (!jobs.empty() && jobs[0]->effectivePriority == EJobPriority::High
        && m_helperSleeping.load(oc::memory_order_relaxed))
        wakeHelper(); // batches share one priority; see submitReady
}

Job* JobSystemState::allocatePooledJob()
{
    uint32 index;
    if (!m_freeJobs.pop(index))
    {
        char buf[160];
        sprintf_s(buf, "JobSystem: pool exhausted, inFlight=%d executed=%llu",
            m_pooledInFlight.load(oc::memory_order_relaxed), collectStats().numExecuted);
        Log::error(buf);
        return nullptr;
    }
    m_pooledInFlight.fetch_add(1, oc::memory_order_relaxed);
    Job* job = &m_jobPool[index];
    job->invoke = nullptr;
    job->destroy = nullptr;
    job->signal = nullptr;
    job->successors = nullptr;
    job->numSuccessors = 0;
    job->pending.store(0, oc::memory_order_relaxed);
    job->initialPending = 0;
    job->costEmaUs = 0;
    job->rankUs = 0;
    job->priority = EJobPriority::Normal;
    job->effectivePriority = EJobPriority::Normal;
    job->flags = EJobFlag_Pooled;
    job->profileCategory = EProfileCategory::Threading;
    job->name = nullptr;
    return job;
}

void JobSystemState::releasePooledJob(Job* job)
{
    m_pooledInFlight.fetch_sub(1, oc::memory_order_relaxed);
    m_freeJobs.push(uint32(job - m_jobPool.get()));
}

void JobSystemState::dropJob(Job* job)
{
    JobCounter* signal = job->signal;
    if (job->flags & EJobFlag_Pooled)
    {
        if (job->destroy)
            job->destroy(job->storage);
        releasePooledJob(job);
    }
    if (signal)
        signalCounter(*signal);
}

void JobSystemState::idle(WorkerContext& ctx, bool forceSleep)
{
    if (!forceSleep)
        for (uint32 spin = 0; spin < 8; ++spin)
        {
            for (uint32 pause = 0; pause < 8; ++pause)
                _mm_pause();
            if (anyWorkForWorker())
                return;
        }
    const uint32 epoch = m_wakeEpoch.load(oc::memory_order_acquire);
    m_numSleepers.fetch_add(1, oc::memory_order_seq_cst);
    // Recheck AFTER announcing the sleep (Dekker with wakeMany). The recheck is approximate: forceSleep turns "work seen"
    // into a TIMED sleep (see Scheduling.md, Idle and wake).
    bool timed = false;
    if (anyWorkForWorker())
    {
        if (!forceSleep)
        {
            m_numSleepers.fetch_sub(1, oc::memory_order_relaxed);
            return;
        }
        timed = true;
    }
    ctx.numSleeps++;
    if (timed)
        WaitOnAddress(&m_wakeEpoch, const_cast<uint32*>(&epoch), sizeof(epoch), 1); // 1 ms cap; oc::atomic::wait has no timeout
    else
        m_wakeEpoch.wait(epoch, oc::memory_order_acquire);
    m_numSleepers.fetch_sub(1, oc::memory_order_relaxed);
}

bool JobSystemState::anyWorkForWorker() const
{
    if (!m_running.load(oc::memory_order_relaxed))
        return true; // wake to exit
    if (!m_resumeQueue.wasEmpty() || !m_yieldQueue.wasEmpty())
        return true;
    bool anyJobs = false;
    for (uint32 p = 0; p < NumJobPriorities && !anyJobs; ++p)
        anyJobs = !m_readyQueues[p].wasEmpty();
    for (uint32 i = 0; i < m_numContexts && !anyJobs; ++i)
        anyJobs = m_contexts[i].deque.maybeNonEmpty();
    if (!anyJobs)
        return false;
    return !m_freeFibers.wasEmpty(); // jobs without a free fiber can't start; the fiber release wakes us
}

void JobSystemState::wakeMany(uint32 count)
{
    // pairs with the sleeper's seq_cst announce + recheck: at least one side sees the other
    oc::atomic_thread_fence(oc::memory_order_seq_cst);
    const uint32 sleepers = m_numSleepers.load(oc::memory_order_relaxed);
    if (!sleepers)
        return;
    // Deliberately unscoped: a scope per wake lapped the profiler ring (main wakes workers hundreds of times a frame).
    m_wakeEpoch.fetch_add(1, oc::memory_order_release);
    if (count >= sleepers)
        m_wakeEpoch.notify_all();
    else
        for (uint32 i = 0; i < count; ++i)
            m_wakeEpoch.notify_one();
}

void JobSystemState::waitCounter(JobCounter& counter)
{
    if (counter.isDone()) // fast path stays marker-free
        return;
    WorkerContext* ctx = t_worker;
    // Named after the counter's last job (m_label), so the profiler says what was waited for.
    const char* waitName = counter.m_label ? counter.m_label : "Job wait";
    if (ctx && ctx->currentFiber)
    {
        // The scope migrates with the fiber across the park.
        ProfileScope scope(waitName, EProfileCategory::Wait);
        fiberWait(counter, *ctx);
        return;
    }
    if (ctx)
    {
        ProfileScope scope(waitName, EProfileCategory::Wait);
        helpWait(counter, *ctx);
        return;
    }
    // Unregistered thread (no profiler track): block on the count, notified on the zero transition.
    uint32 count;
    while ((count = counter.m_count.load(oc::memory_order_acquire)) != 0)
        counter.m_count.wait(count, oc::memory_order_acquire);
}

void JobSystem::registerExternalHelper()
{
    assert(m_numContexts != 0 && !t_worker && "registerExternalHelper: before initialize(), or thread already registered");
    t_worker = &m_contexts[m_numWorkers + 1];
}

void JobSystem::externalHelperWait(bool (*wakeNow)(const void*), const void* user)
{
    const uint32 epoch = m_helperEpoch.load(oc::memory_order_acquire);
    m_helperSleeping.store(1, oc::memory_order_relaxed);
    // pairs with the seq_cst fence on the submit side: at least one of us sees the other
    oc::atomic_thread_fence(oc::memory_order_seq_cst);
    // Re-check every wake condition AFTER the epoch load, or a wake that ran before it is lost.
    if (!m_running.load(oc::memory_order_relaxed) || (wakeNow && wakeNow(user)))
    {
        m_helperSleeping.store(0, oc::memory_order_relaxed);
        return;
    }
    // A ring that looks non-empty after a streak of failed pops is a claimed, unpublished cell: sleep timed (see idle()).
    const bool looksNonEmpty = !m_readyQueues[uint32(EJobPriority::High)].wasEmpty();
    if (looksNonEmpty && t_helperMissStreak < 4)
    {
        m_helperSleeping.store(0, oc::memory_order_relaxed);
        return;
    }
    if (looksNonEmpty)
        WaitOnAddress(&m_helperEpoch, const_cast<uint32*>(&epoch), sizeof(epoch), 1);
    else
        m_helperEpoch.wait(epoch, oc::memory_order_acquire);
    m_helperSleeping.store(0, oc::memory_order_relaxed);
}

void JobSystemState::wakeHelper()
{
    ProfileScope scope("Helper wake", EProfileCategory::Threading); // kernel call, see wakeMany
    m_helperEpoch.fetch_add(1, oc::memory_order_release);
    m_helperEpoch.notify_one();
}

bool JobSystem::tryRunOneHighJob()
{
    WorkerContext* ctx = t_worker;
    if (!ctx || ctx->currentFiber)
        return false;
    Job* job;
    if (!m_readyQueues[uint32(EJobPriority::High)].pop(job))
    {
        ++t_helperMissStreak;
        return false;
    }
    t_helperMissStreak = 0;
    assertNotThreadLocalPinned();
    ++t_helpDepth;
    execute(*job);
    --t_helpDepth;
    return true;
}

bool JobSystemState::tryRunOneJob()
{
    WorkerContext* ctx = t_worker;
    if (!ctx || ctx->currentFiber)
        return false;
    Job* job = getWork(*ctx);
    if (!job)
        return false;
    assertNotThreadLocalPinned();
    ++t_helpDepth;
    execute(*job);
    --t_helpDepth;
    return true;
}

bool JobSystem::preemptionPoint()
{
    WorkerContext* ctx = t_worker;
    if (!ctx)
        return false;
    const Job* job = *currentJobSlot();
    if (!job || job->effectivePriority == EJobPriority::High) // not in a job, or nothing outranks it
        return false;
    const EJobPriority mine = job->effectivePriority;
    if (!hasHigherPriorityReady(mine))
        return false;
    return runHigherPriorityJobs(mine);
}

bool JobSystemState::hasHigherPriorityReady(EJobPriority mine) const
{
    // Shared rings only (deques hold mixed-priority continuations). Plus a resumed fiber: only a worker's scheduler loop runs those.
    if (!m_resumeQueue.wasEmpty())
        return true;
    for (uint32 p = 0; p < uint32(mine); ++p)
        if (!m_readyQueues[p].wasEmpty())
            return true;
    return false;
}

bool JobSystemState::runHigherPriorityJobs(EJobPriority mine)
{
    // Runs each ready job above `mine` inline, nested in the current job. A fiber needs no depth cap (nesting is bounded by
    // the priority count); a non-fiber stack keeps wait()'s cap.
    WorkerContext* ctx = t_worker;
    if (!ctx)
        return false;
    const bool onFiber = ctx->currentFiber != nullptr;
    if (!onFiber && t_helpDepth >= MaxHelpDepth)
        return false;
    assertNotThreadLocalPinned(); // the nested bodies would run on this thread's pinned TLS
    bool yielded = false;
    if (onFiber && !m_resumeQueue.wasEmpty())
    {
        yieldToResumed(*ctx);
        yielded = true;
        ctx = t_worker; // resumed, possibly on another worker
    }
    const auto popHigher = [this, mine]() -> Job*
    {
        Job* job = nullptr;
        for (uint32 p = 0; p < uint32(mine) && !m_readyQueues[p].pop(job); ++p) {}
        return job;
    };
    Job* job = popHigher();
    if (!job)
        return yielded;
    oc::optional<ProfileScope> scope;
    bool ran = yielded;
    do
    {
        if (job->flags & EJobFlag_ForeignWait)
        {
            // Its wait may be for the job suspended beneath it on this stack (see helpWait). Requeue on the SHARED ring, never this
            // worker's deque: main and the window thread only see the rings.
            if (!m_readyQueues[uint32(job->effectivePriority)].push(job))
                submitReady(job); // transiently full: the general path still never drops it
            else
            {
                wakeOne();
                if (job->effectivePriority == EJobPriority::High && m_helperSleeping.load(oc::memory_order_relaxed))
                    wakeHelper();
            }
            return ran;
        }
        if (!scope)
            scope.emplace("Pre-emption", EProfileCategory::Threading);
        ctx->numPreempted++;
        if (!onFiber)
            ++t_helpDepth;
        execute(*job);
        if (!onFiber)
            --t_helpDepth;
        ran = true;
        ctx = t_worker; // re-read: the nested job may have parked and migrated this fiber
    } while ((job = popHigher()) != nullptr);
    return ran;
}

// A resumed fiber runs only from a worker's scheduler loop, so a pre-emption point yields to it (Scheduling.md, Yielding to a resumed fiber).
void JobSystemState::yieldToResumed(WorkerContext& ctx)
{
    Fiber* fiber = ctx.currentFiber;
    fiber->state = Fiber::EState::Yielded;
    // Carry the open scopes with the fiber, as a park does; runFiber queues it once it has fully switched out.
    Globals::profiler.suspendScopes(fiber->profileScopes, fiber->profileBase);
    SwitchToFiber(fiber->returnFiber);
}

void JobSystemState::helpWait(JobCounter& counter, WorkerContext& ctx)
{
    const bool mayExecute = t_helpDepth < MaxHelpDepth;
    // Inside an open job frame on this non-fiber stack, a ForeignWait job could wait on that suspended frame: refuse it (CONTEXT.md, ForeignWait).
    const bool refuseForeignWait = t_helpDepth >= 1;
    assertNotThreadLocalPinned(); // the jobs run inline below would share this thread's TLS
    uint32 spins = 0;
    while (!counter.isDone())
    {
        if (mayExecute)
            if (Job* job = getHelpWork(ctx))
            {
                if (refuseForeignWait && (job->flags & EJobFlag_ForeignWait))
                {
                    submitReady(job); // requeue + wake; fall through to the backoff so a lone
                                      // requeued job isn't pop/pushed in a tight loop
                }
                else
                {
                    ++t_helpDepth;
                    execute(*job);
                    --t_helpDepth;
                    spins = 0;
                    continue;
                }
            }
        if (++spins < 64)
        {
            _mm_pause();
        }
        else
        {
            std::this_thread::yield();
            spins = 0;
        }
    }
}

void JobSystemState::fiberWait(JobCounter& counter, WorkerContext& ctx)
{
    assertNotThreadLocalPinned(); // the park may resume this fiber on another thread's TLS
    // Register in the same atomic as the count: the zero transition either sees the registration or never touches counter memory
    // again. The registration bit keeps the full value nonzero until its owner removes it (Scheduling.md, JobCounter invariants).
    const uint32 registered = counter.m_count.fetch_add(JobCounter::WaiterInc, oc::memory_order_acq_rel);
    assert(registered < 0xff000000u);
    Fiber* fiber = ctx.currentFiber;
    FiberWaitNode node{ fiber, nullptr };
    bool pushed = false;
    if ((registered & JobCounter::CountMask) != 0)
    {
        fiber->switchDone.store(0, oc::memory_order_relaxed); // ordered before the push's release
        fiber->state = Fiber::EState::Parked;
        FiberWaitNode* head = counter.m_waiterHead.load(oc::memory_order_acquire);
        while (head != JobCounter::takenSentinel())
        {
            node.next = head;
            if (counter.m_waiterHead.compare_exchange_weak(head, &node, oc::memory_order_release, oc::memory_order_acquire))
            {
                pushed = true;
                break;
            }
        }
    }
    if (!pushed)
    {
        // The count hit zero, or the transition claimed the list first: take our registration back out, waking anyone who saw it.
        fiber->state = Fiber::EState::Running;
        if (counter.m_count.fetch_sub(JobCounter::WaiterInc, oc::memory_order_acq_rel) == JobCounter::WaiterInc)
            counter.m_count.notify_all();
        return;
    }
    ctx.numParked++;
    // Carry the open scopes with the fiber, before the switch-out (switchDone publishes it).
    Globals::profiler.suspendScopes(fiber->profileScopes, fiber->profileBase);
    SwitchToFiber(fiber->returnFiber);
    // resumed - possibly on a different worker thread - after the counter reached zero
}

void JobSystemState::signalCounter(JobCounter& counter)
{
    const uint32 old = counter.m_count.fetch_sub(1, oc::memory_order_acq_rel);
    assert((old & JobCounter::CountMask) != 0);
    if ((old & JobCounter::CountMask) != 1)
        return;
    if (old == 1)
    {
        // No registered waiters: the fetch_sub above was our last touch of counter memory. notify_all is address-only.
        counter.m_count.notify_all();
        return;
    }
    // Registrations outstanding: their bits keep the counter alive until our fetch_sub below. Claim the whole wait list with one exchange.
    FiberWaitNode* waiters = counter.m_waiterHead.exchange(JobCounter::takenSentinel(), oc::memory_order_acq_rel);
    assert(waiters != JobCounter::takenSentinel());
    uint32 numTaken = 0;
    for (FiberWaitNode* node = waiters; node; node = node->next)
        ++numTaken; // nodes live on parked fiber stacks, valid until we resume them below
    if (numTaken)
        counter.m_count.fetch_sub(numTaken * JobCounter::WaiterInc, oc::memory_order_acq_rel); // last memory access
    counter.m_count.notify_all();
    uint32 numResumed = 0;
    while (waiters)
    {
        Fiber* fiber = waiters->fiber;
        waiters = waiters->next; // the node dies with the fiber's resume - read next first
        while (fiber->switchDone.load(oc::memory_order_acquire) == 0)
            _mm_pause(); // the fiber is still switching out on its old worker
        pushMust(m_resumeQueue, fiber);
        ++numResumed;
    }
    if (numResumed)
        wakeMany(numResumed);
}

uint32 JobSystemState::getWorkerIndex() const
{
    assert(t_worker && "getWorkerIndex on an unregistered thread");
    return t_worker ? t_worker->index : 0;
}

void JobSystemState::lockJobMutexSlow(JobMutex& mutex)
{
    for (;;)
    {
        for (uint32 spin = 0; spin < 32; ++spin)
        {
            if (mutex.tryLock())
                return;
            _mm_pause();
        }
        WorkerContext* ctx = t_worker; // re-read every round: a parked fiber resumes anywhere
        if (ctx && ctx->currentFiber)
        {
            assertNotThreadLocalPinned(); // about to park (the help branch asserts in tryRunOneJob)
            Fiber* fiber = ctx->currentFiber;
            FiberWaitNode node{ fiber, nullptr };
            while (mutex.m_listLock.exchange(1, oc::memory_order_acquire) != 0)
                _mm_pause();
            if (!(mutex.m_state.load(oc::memory_order_relaxed) & JobMutex::LockedBit))
            {
                mutex.m_listLock.store(0, oc::memory_order_release);
                continue; // freed while we queued up - race for it again
            }
            mutex.m_state.fetch_or(JobMutex::WaitersBit, oc::memory_order_relaxed);
            fiber->switchDone.store(0, oc::memory_order_relaxed);
            fiber->state = Fiber::EState::Parked;
            node.next = mutex.m_waiters;
            mutex.m_waiters = &node;
            mutex.m_listLock.store(0, oc::memory_order_release);
            ctx->numParked++;
            Globals::profiler.suspendScopes(fiber->profileScopes, fiber->profileBase);
            SwitchToFiber(fiber->returnFiber);
            // resumed by an unlock (possibly on another worker); barging: retry the lock
        }
        else if (ctx)
        {
            // registered main thread: help run jobs while the lock is held elsewhere
            if (!tryRunOneJob())
                std::this_thread::yield();
        }
        else
        {
            // unregistered thread: block on the state word (announce first - Dekker with unlock)
            mutex.m_numBlockedThreads.fetch_add(1, oc::memory_order_seq_cst);
            const uint32 state = mutex.m_state.load(oc::memory_order_seq_cst);
            if (state & JobMutex::LockedBit)
                mutex.m_state.wait(state, oc::memory_order_relaxed);
            mutex.m_numBlockedThreads.fetch_sub(1, oc::memory_order_relaxed);
        }
    }
}

void JobSystemState::unlockJobMutexSlow(JobMutex& mutex)
{
    // pop ONE parked fiber and resume it; it re-races fresh lockers (barging)
    while (mutex.m_listLock.exchange(1, oc::memory_order_acquire) != 0)
        _mm_pause();
    FiberWaitNode* node = mutex.m_waiters;
    if (node)
        mutex.m_waiters = node->next;
    if (!mutex.m_waiters)
        mutex.m_state.fetch_and(~JobMutex::WaitersBit, oc::memory_order_relaxed);
    mutex.m_listLock.store(0, oc::memory_order_release);
    if (mutex.m_numBlockedThreads.load(oc::memory_order_relaxed) != 0)
        mutex.m_state.notify_all();
    if (node)
    {
        Fiber* fiber = node->fiber; // the node dies when the fiber resumes - read first
        while (fiber->switchDone.load(oc::memory_order_acquire) == 0)
            _mm_pause();
        pushMust(m_resumeQueue, fiber);
        wakeOne();
    }
}

void JobSystemState::queueTimed(Job* job, double delaySec)
{
    const Clock::time_point due = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(oc::max(delaySec, 0.0)));
    {
        std::lock_guard lock(m_timedMutex);
        m_timedJobs.push({ due, job });
    }
    m_timedCv.notify_one();
}

void JobSystemState::timerMain()
{
    Globals::profiler.registerThread("JobTimer", Profiler::SORT_KEY_BACKGROUND + 3);
    std::unique_lock lock(m_timedMutex);
    while (m_running.load(oc::memory_order_relaxed))
    {
        if (m_timedJobs.empty())
        {
            m_timedCv.wait(lock);
            continue;
        }
        const Clock::time_point due = m_timedJobs.top().due;
        if (Clock::now() < due)
        {
            m_timedCv.wait_until(lock, due);
            continue;
        }
        Job* job = m_timedJobs.top().job;
        m_timedJobs.pop();
        lock.unlock();
        submitReady(job);
        lock.lock();
    }
    // dropped delayed jobs still release their captures/pool slots and unblock waiters
    while (!m_timedJobs.empty())
    {
        Job* job = m_timedJobs.top().job;
        m_timedJobs.pop();
        lock.unlock();
        dropJob(job);
        lock.lock();
    }
}
