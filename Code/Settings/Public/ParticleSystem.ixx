export module Settings.ParticleSystem;

import Core;

// One built-in camera-following volume (.pfx): the "Particles/<Name>" toggle and its multipliers.
export struct ParticleBuiltinSettings
{
    bool enabled = false;
    float countScale = 1.0f;
    float sizeScale = 1.0f;
    float alphaScale = 1.0f;
    float sizeVarScale = 1.0f; // multiplies the .pfx SizeVariance, clamped to 1
};

// "Particles": ParticleSystem's built-in effects.
export struct ParticleSystemSettings
{
    ParticleBuiltinSettings rain{ false, 1.0f, 1.0f, 0.5f };
    ParticleBuiltinSettings snow{ false, 1.0f, 1.0f, 0.5f };
    ParticleBuiltinSettings dust{ true, 1.0f, 0.5f, 0.2f, 2.0f };
    ParticleBuiltinSettings underwater{ true, 2.0f, 1.0f, 0.05f };
    bool oceanSpray = true; // Effects/ocean_spray.pfx, spawned by the renderer's spray producer
    bool riverMist = true;  // Effects/river_mist.pfx, spawned by the renderer's river mist producer
};

export namespace Settings
{
    void registerParticleSystem(ParticleSystemSettings& s);
}
