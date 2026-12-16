export module Settings.Threading;

import Core;

// Attached to the global module, so the forward declarations in Settings.fwd name the same types.
extern "C++"
{

// "Threading/Stress": the JobSystemStress harness.
export struct JobStressSettings
{
    int mode = 0;
    int batchSize = 10000;
    int parallelSize = 1 << 20;
    int grainSize = 4096;
    bool runSelfTest = false;
    float lastMs = 0.0f;
    int jobsPerMs = 0;
    int violations = 0;
};

// "Threading/Stats": scheduler rates, written by the harness.
export struct JobStatsSettings
{
    int executedPerSec = 0;
    int stolenPerSec = 0;
    int parkedPerSec = 0;
    int resumedPerSec = 0;
    int sleepsPerSec = 0;
    int preemptedPerSec = 0;
    int inlineFallbacks = 0;
    int busyPercent = 0;
};

export struct ThreadingSettings
{
    JobStressSettings stress;
    JobStatsSettings stats;
};

} // extern "C++"

export namespace Settings
{
    void registerThreading(ThreadingSettings& s);
}
