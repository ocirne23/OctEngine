module;

#include <cmath>

export module Audio:Reverb;

// The shared reverb: one feedback delay network for every spatial source (Engine.ixx). See CONTEXT.md, The shared reverb.
// Plain data, no allocation: the audio thread runs it. configure() is the game thread's and only writes numbers
// (a torn read costs one sample of the wrong decay).
export struct FdnReverb
{
    static constexpr int Lines = 8;
    static constexpr int MaxDelay = 8192; // frames
    static constexpr int Diffusers = 4;
    static constexpr int MaxDiffuser = 1024;

    float line[Lines][MaxDelay] = {};
    int length[Lines] = { 1493, 1789, 2111, 2417, 2741, 3109, 3547, 3989 };
    int at[Lines] = {};
    float tone[Lines] = {}; // each line's low pass state
    float gain[Lines] = {};
    float toneCoef = 0.5f;

    float diffuser[Diffusers][MaxDiffuser] = {};
    int diffuserLength[Diffusers] = { 227, 379, 541, 719 };
    int diffuserAt[Diffusers] = {};

    float lowCutState = 0.0f, lowCutCoef = 0.02f;

    // seconds: time to 60 dB down. toneHz: where the tail's highs start to die. size: room scale, clamped to 0.3..1.9.
    void configure(float sampleRate, float seconds, float toneHz, float size)
    {
        // Lengths in ms at size 1; odd frame counts.
        const float ms[Lines] = { 31.1f, 37.3f, 43.9f, 50.3f, 57.1f, 64.7f, 73.9f, 83.1f };
        const float diffuserMs[Diffusers] = { 4.7f, 7.9f, 11.3f, 14.9f };
        if (size < 0.3f) size = 0.3f;
        if (size > 1.9f) size = 1.9f;
        if (seconds < 0.1f) seconds = 0.1f;
        for (int i = 0; i < Lines; ++i)
        {
            int frames = (int)(ms[i] * size * sampleRate / 1000.0f) | 1;
            if (frames > MaxDelay - 1) frames = MaxDelay - 1;
            length[i] = frames;
            gain[i] = std::pow(10.0f, -3.0f * (float)frames / (seconds * sampleRate));
        }
        for (int i = 0; i < Diffusers; ++i)
        {
            int frames = (int)(diffuserMs[i] * sampleRate / 1000.0f) | 1;
            if (frames > MaxDiffuser - 1) frames = MaxDiffuser - 1;
            diffuserLength[i] = frames;
        }
        toneCoef = 1.0f - std::exp(-6.2831853f * toneHz / sampleRate);
        lowCutCoef = 1.0f - std::exp(-6.2831853f * 150.0f / sampleRate);
    }

    // Audio thread: clears all state, keeps the shape.
    void clear()
    {
        for (int i = 0; i < Lines; ++i)
        {
            for (int k = 0; k < MaxDelay; ++k)
                line[i][k] = 0.0f;
            tone[i] = 0.0f;
        }
        for (int i = 0; i < Diffusers; ++i)
            for (int k = 0; k < MaxDiffuser; ++k)
                diffuser[i][k] = 0.0f;
        lowCutState = 0.0f;
    }

    void process(float in, float& outLeft, float& outRight)
    {
        lowCutState += (in - lowCutState) * lowCutCoef;
        float x = in - lowCutState;
        for (int i = 0; i < Diffusers; ++i)
        {
            float& cell = diffuser[i][diffuserAt[i]];
            const float delayed = cell;
            const float fed = x + delayed * 0.6f;
            cell = fed;
            x = delayed - fed * 0.6f;
            if (++diffuserAt[i] >= diffuserLength[i])
                diffuserAt[i] = 0;
        }

        float out[Lines];
        for (int i = 0; i < Lines; ++i)
        {
            if (at[i] >= length[i]) // configure() may have shortened the length
                at[i] = 0;
            tone[i] += (line[i][at[i]] - tone[i]) * toneCoef;
            out[i] = tone[i];
        }
        outLeft = (out[0] - out[2] + out[4] - out[6]) * 0.5f;
        outRight = (out[1] - out[3] + out[5] - out[7]) * 0.5f;

        float mixed[Lines];
        for (int i = 0; i < Lines; ++i)
            mixed[i] = out[i];
        for (int step = 1; step < Lines; step <<= 1)
            for (int i = 0; i < Lines; i += step << 1)
                for (int k = i; k < i + step; ++k)
                {
                    const float a = mixed[k], b = mixed[k + step];
                    mixed[k] = a + b;
                    mixed[k + step] = a - b;
                }
        for (int i = 0; i < Lines; ++i)
        {
            line[i][at[i]] = x + mixed[i] * 0.35355339f * gain[i];
            if (++at[i] >= length[i])
                at[i] = 0;
        }
    }
};
