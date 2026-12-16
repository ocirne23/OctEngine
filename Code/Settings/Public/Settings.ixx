export module Settings;

export import Settings.Tweaks;
export import Settings.Time;
export import Settings.Render;
export import Settings.World;
export import Settings.Physics;
export import Settings.Audio;
export import Settings.Spatial;
export import Settings.Network;
export import Settings.Nav;
export import Settings.Threading;
export import Settings.Terrain;
export import Settings.Clutter;
export import Settings.Trees;
export import Settings.Rocks;
export import Settings.Ocean;
export import Settings.Force;
export import Settings.ParticleSystem;
export import Settings.Weather;
export import Settings.Hud;
export import Settings.Input;
export import Settings.App;
export import Settings.Game;

import Core;
import Core.Time;

// Every tweak's value, in one aggregate. Each Settings.<Domain> module holds its plain-data types and registers them.
export struct EngineSettings
{
    TimeSettings time;

    // Settings.Render
    WindParams wind;
    SkyParams sky;
    CloudParams clouds;
    SmokeParams smoke;
    ShadowParams shadow;
    FoliageParams foliage;
    GrassParams grass;
    RockParams rock;
    FarTreeParams farTree;
    FogParams fog;
    PostParams post;
    RTParams rt;
    LightGridParams lightGrid;
    RTAOParams rtao;
    TAAParams taa;
    DlssParams dlss;
    MotionBlurParams motionBlur;
    BloomParams bloom;
    MeshLodParams lod;
    ParticleParams particles;
    OceanSprayParams oceanSpray;
    OceanWakeParams oceanWake;
    ForceFieldParams force;
    GiSettings gi;
    TextureStreamingSettings textureStreaming;
    MeshStreamingSettings meshStreaming;
    RendererSettings renderer;

    WorldSettings world;
    PhysicsSettings physics;
    AudioSettings audio;
    SpatialSettings spatial;
    NetworkSettings network;
    NavSettings nav;
    ThreadingSettings threading;

    TerrainSettings terrain;
    TerrainColliderSettings terrainCollider;
    ClutterSettings clutter;
    TreeSettings trees;
    TreeWorldSettings treeWorld;
    RockSettings rockSystem;
    OceanSettings ocean;

    ForceSystemSettings forceSystem;
    ParticleSystemSettings particleSystem;
    WeatherSettings weather;
    HudSettings hud;
    FreeFlyCameraSettings freeFlyCamera;
    GizmoSettings gizmo;
    AppControlsSettings appControls;

    GameSettings game;
};

OC_INIT_SEG(OC_SEG_SETTINGS)
export namespace Globals
{
    EngineSettings settings;
}

export namespace Settings
{
    // Called once from main, before any system initializes and before TweakRegistry::loadSaved.
    void registerAll();
}
