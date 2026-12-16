module;

#pragma warning(push, 3)
#pragma warning(disable: 4701 4702 4245 4244 4310)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#define MA_NO_GENERATION
#define MA_NO_ENCODING
#include <miniaudio/miniaudio.h>
#pragma warning(pop)

#include <phonon/phonon.h>

export module Audio:Engine;

import Core;
import Core.glm;
import :Reverb;

// Internal engine state. Never re-exported from Audio.ixx.

export constexpr uint32 MaxOneShotSources = 32;
export constexpr uint32 IplFrameSize = 256; // HRTF block, frames
export constexpr uint32 SampleRate = 48000;

export struct SoundData
{
    oc::vector<float> frames; // interleaved f32
    uint32 channels = 1;
    uint32 sampleRate = SampleRate;
    uint32 frameCount() const { return uint32(frames.size() / channels); }
};

// Custom miniaudio node: HRTF on the stereo-to-mono downmix, stereo out (see CONTEXT.md, The binaural node).
export struct BinauralNode
{
    ma_node_base base; // must be first
    IPLBinauralEffect effect = nullptr;
    oc::atomic<float> dirX{ 0.0f }, dirY{ 0.0f }, dirZ{ -1.0f }; // listener-space unit direction to the source
    oc::atomic<float> blend{ 1.0f };                             // 0 = unspatialized passthrough
    // Set by setBuffer, taken by the audio thread: drops the FIFOs still holding the previous sound.
    oc::atomic<bool> flush{ false };
    // Distance: lowpass coefficient on the dry signal (1 = open), send = amount to the shared reverb. Game thread sets them.
    oc::atomic<float> lowpass{ 1.0f };
    oc::atomic<float> send{ 0.0f };
    float lowpassState = 0.0f; // audio thread
    uint64 sendWrite = 0;      // audio thread only

    float inFifo[IplFrameSize] = {};
    uint32 inCount = 0;
    float outBlock[IplFrameSize * 2] = {};
    uint32 outRead = 0, outAvail = 0;
    float scratchL[IplFrameSize] = {}, scratchR[IplFrameSize] = {};
};

export struct SourceState
{
    ma_sound sound;
    ma_audio_buffer buffer;
    BinauralNode node;
    bool soundValid = false;
    bool nodeValid = false;
    bool spatial = false; // routed through the binaural node
    const SoundData* data = nullptr;
    glm::vec3 position = glm::vec3(0.0f);
    glm::vec3 velocity = glm::vec3(0.0f);
    float gain = 1.0f;
    float pitch = 1.0f;
    bool relative = false;
    bool looping = false;
    float refDist = 1.0f;
    float maxDist = FLT_MAX;
    float rolloff = 1.0f;
};

// Shared reverb node: no input bus (sends come through the ring), one stereo output.
export struct ReverbNode
{
    ma_node_base base; // must be first
};

export constexpr uint32 SendRingSize = 8192; // frames, a power of two
// A send lands this far ahead of the reverb read, so node order within one device callback does not matter.
export constexpr uint32 SendLead = 2048;

export struct SystemState
{
    // Reverb bus: audio thread only (except reverbLevel and FdnReverb::configure).
    float sendRing[SendRingSize] = {};
    uint64 sendRead = 0;
    FdnReverb reverb;
    ReverbNode reverbNode;
    bool reverbNodeValid = false;
    oc::atomic<float> reverbLevel{ 0.0f };

    ma_engine engine;
    IPLContext iplContext = nullptr;
    IPLHRTF hrtf = nullptr;
    IPLAudioSettings iplAudioSettings = { SampleRate, (IPLint32)IplFrameSize };
    oc::vector<oc::unique_ptr<SoundData>> buffers;
    oc::vector<oc::unique_ptr<SourceState>> sources;
    glm::vec3 listenerPos = glm::vec3(0.0f);
    glm::vec3 listenerFwd = glm::vec3(0.0f, 0.0f, -1.0f);
    glm::vec3 listenerUp = glm::vec3(0.0f, 1.0f, 0.0f);
    glm::vec3 listenerVel = glm::vec3(0.0f);
};

export SystemState& audioState();
export SourceState* toState(uint64 handle);

// Game thread. Recomputes the HRTF direction, attenuation and doppler from the listener state.
export void updateSource(SourceState& s);
export void clearSourceSound(SourceState& s);
export void destroySourceState(SourceState& s);

export void binauralNodeProcess(ma_node* pNode, const float** ppFramesIn, ma_uint32* pFrameCountIn, float** ppFramesOut, ma_uint32* pFrameCountOut);
export ma_node_vtable g_binauralNodeVTable = { binauralNodeProcess, nullptr, 1, 1, 0 };
export void reverbNodeProcess(ma_node* pNode, const float** ppFramesIn, ma_uint32* pFrameCountIn, float** ppFramesOut, ma_uint32* pFrameCountOut);
export ma_node_vtable g_reverbNodeVTable = { reverbNodeProcess, nullptr, 0, 1, 0 };
