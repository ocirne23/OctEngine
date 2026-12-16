export module Audio:System;

import Core;
import Core.glm;
import Core.Camera;

import :Buffer;
import :Source;
import :Types;

export class AudioSystem final
{
public:

    ~AudioSystem() { shutdown(); }

    bool initialize(); // opens the default output device and the Steam Audio HRTF; false on failure
    void shutdown();

    // Once per frame, with the active camera: places the listener and refreshes every source.
	void update(const Camera& camera, const glm::vec3& listenerVelocity = glm::vec3(0.0f));

    AudioBuffer createBuffer(EAudioFormat format, oc::span<const std::byte> pcmData, uint32 sampleRate);
    AudioBuffer loadSound(oc::string_view path, oc::span<const uint8> fileBytes); // WAV/FLAC/MP3 bytes; path is for the log

    AudioSource createSource();

    // Fire-and-forget playback from a pool of MaxOneShotSources; when all are busy, steals round-robin.
    void playOneShot(const AudioBuffer& buffer, const glm::vec3& position, float gain = 1.0f, float pitch = 1.0f);
    void playOneShot2D(const AudioBuffer& buffer, float gain = 1.0f, float pitch = 1.0f);

    bool isInitialized() const { return m_initialized; }

private:

    friend class AudioBuffer;
    friend class AudioSource;

    AudioSource& acquireOneShotSource();
    void detachBuffer(uint64 bufferHandle);  // buffer destroyed: stops and detaches its sources
    void releaseSource(uint64 sourceHandle);

    // Serializes source list edits only (spawn/despawn jobs and script triggers on workers). Teardown of a released
    // source runs outside it. update() walks the list on main, in a window with no create or release.
    std::mutex m_sourceMutex;
    bool m_initialized = false;
    float m_reverbTime = -1.0f, m_reverbTone = -1.0f, m_reverbSize = -1.0f; // reverb shape last configured
    uint32 m_oneShotSteal = 0;
    oc::vector<AudioSource> m_oneShotPool;
};

export namespace Globals
{
    AudioSystem audio;
}
