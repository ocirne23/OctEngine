export module Audio:Types;

import Core;

export enum class EAudioFormat : uint8
{
    Mono8,
    Mono16,
    Stereo8,         // stereo: no HRTF, played listener-relative
    Stereo16,
    MonoFloat32,
    StereoFloat32,
};
