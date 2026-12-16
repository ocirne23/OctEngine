export module Audio:Source;

import Core;
import Core.glm;

import :Buffer;

// RAII handle to a playable sound. Mono sounds are HRTF-spatialized by position; setRelative(true) for 2D/UI.
export class AudioSource final
{
public:

    AudioSource() = default;
    AudioSource(const AudioSource&) = delete;
    AudioSource& operator=(const AudioSource&) = delete;
    AudioSource(AudioSource&& other) noexcept : m_handle(other.m_handle) { other.m_handle = 0; }
    AudioSource& operator=(AudioSource&& other) noexcept
    {
        if (this != &other)
        {
            destroy();
            m_handle = other.m_handle;
            other.m_handle = 0;
        }
        return *this;
    }
    ~AudioSource() { destroy(); }

    bool isValid() const { return m_handle != 0; }
    void destroy();

    void setBuffer(const AudioBuffer& buffer); // stops the source if it was playing another buffer

    void play(); // restarts from the beginning if already playing, resumes if paused
    void pause();
    void stop();
    bool isPlaying() const;

    void setLooping(bool loop);
    void setGain(float gain);   // linear, 1 = as recorded
    void setPitch(float pitch); // playback rate multiplier, 1 = as recorded
    void setPosition(const glm::vec3& position);
    void setVelocity(const glm::vec3& velocity); // for doppler only, position is not integrated
    void setRelative(bool relative);             // listener-relative: no HRTF/attenuation (2D/UI sounds)

    // Inverse-clamped: full volume inside referenceDistance, none further attenuated past maxDistance.
    void setAttenuation(float referenceDistance, float maxDistance, float rolloff = 1.0f);

    // Mono sources only. setReverbSend: amount sent to the shared reverb (0 = none). setLowpass: air cutoff in Hz (20000 = open).
    void setReverbSend(float send);
    void setLowpass(float hz);

private:

    friend class AudioSystem;
    explicit AudioSource(uint64 handle) : m_handle(handle) {}

    uint64 m_handle = 0; // SourceState*, 0 = invalid
};
