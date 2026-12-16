export module Settings.Audio;

import Core;

// "Audio/System" and "Audio/Reverb" (the one shared reverb, see Docs/Context/Audio/CONTEXT.md).
export struct AudioSettings
{
    float masterVolume = 0.2f;
    float reverbLevel = 0.6f;
    float reverbTime = 1.8f;    // s
    float reverbTone = 4500.0f; // Hz
    float reverbSize = 1.0f;
};

export namespace Settings
{
    void registerAudio(AudioSettings& s);
}
