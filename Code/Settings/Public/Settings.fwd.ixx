export module Settings.fwd;

// Forward declarations for interfaces that only name a settings type. Each type MUST be defined inside its domain
// module's extern "C++" block, or it is a different type to MSVC.
export extern "C++"
{
    // Settings.Render
    struct WindParams;
    struct SkyParams;
    struct CloudParams;
    struct ShadowParams;
    struct FoliageParams;
    struct GrassParams;
    struct RockParams;
    struct FarTreeParams;
    struct FogParams;
    struct PostParams;
    struct RTParams;
    struct LightGridParams;
    struct RTAOParams;
    struct TAAParams;
    struct DlssParams;
    struct MotionBlurParams;
    struct BloomParams;
    struct MeshLodParams;
    struct ParticleParams;
    struct OceanSprayParams;
    struct OceanWakeParams;
    struct ForceFieldParams;
    struct GiGridConfig;
    struct GiSettings;
    struct TextureStreamingSettings;
    struct MeshStreamingSettings;
    struct RendererSettings;

    // Settings.Clutter
    struct ClutterSettings;

    // Settings.Threading
    struct JobStressSettings;
    struct JobStatsSettings;
    struct ThreadingSettings;
}
