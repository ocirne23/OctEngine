export module Game:Sound;

import Core;
import Core.glm;
import Core.Camera;
import Audio;
import Entity;
import Settings;
import :Structures;

// THE GAME'S SOUND. Game code posts GameSound cues (main thread); the unit and projectile components report theirs from
// the entity pass; update(), once per windowed frame, decides what is heard. Nothing plays where a cue is posted.
// The limits drop cues per sound, and the drops are not lost: they feed the battle and horde beds (Sound.md, The limits).
// The sounds are synthesized at the first update (SoundSynth.cpp). A file `Sounds/Game/<name>.wav` replaces one (names in c_soundDefs).
export enum class EGameSound : uint8
{
    // One-shots in the world
    MeleeHit, UnitReveal, UnitDeath, ShotFired, LobFired, ShotImpact, SplashImpact, TurretFire,
    StructurePlaced, StructureBuilt, StructureCollapse,
    // Ambient one-shots: GameSound places them itself, around the ear
    BirdSong, CricketBout, OwlCall, WindGust,
    // One-shots with a direction but no distance (the far field)
    Thunder, ThunderCrack,
    // One-shots with no place
    Alarm, PlayerHurt,
    // Loops
    LoopWind, LoopDay, LoopNight, LoopBattle, LoopHorde, LoopHum, LoopFire, LoopWorks,
    Count,
};
export constexpr int c_gameSoundVariants = 8; // buffers per one-shot at most

// SoundSynth.cpp: one sound's samples (interleaved when stereo), peak-normalized. `rate` is the sample rate.
void synthGameSound(EGameSound sound, int variant, oc::vector<float>& out, bool& stereo, uint32& rate);
// A number that changes whenever SoundSynth.cpp does (its modification time): the key of the cached output.
uint32 synthGameSoundStamp();

export class GameSound final
{
public:
    // Queue a one-shot at a place. Main thread only. delaySec: it becomes due that much later (thunder).
    static void post(EGameSound sound, const glm::vec3& pos, float gain = 1.0f, float size = 1.0f, float delaySec = 0.0f);
    static void post2D(EGameSound sound, float gain = 1.0f);
    // One given variant at a given pitch, delaySec from now: a bird's song is a run of these (one per note).
    static void postVariant(EGameSound sound, const glm::vec3& pos, float gain, int variant, float pitch = 1.0f, float delaySec = 0.0f);
    static void discardPosted();

    struct Frame
    {
        const Camera* camera = nullptr;
        glm::vec3 ear{ 0.0f };     // distances are measured from here (the player; the camera gives the direction)
        float daylight = 1.0f;     // 0 = night .. 1 = day
        bool outdoors = false;     // the sandbox world: the day and night beds play
        int localTeam = 0;         // the alarm's team; every other team's unit is the horde
        float playerHealth = -1.0f; // < 0 = no player body
    };
    void update(const Frame& frame, const StructureSystem& structures);

private:
    void load();
    void drainCues(const Frame& frame);
    void startVoice(EGameSound sound, const glm::vec3& pos, float loudness, float size, bool positional, int variant = -1, float pitch = 1.0f);
    void updateAmbience(const Frame& frame, const StructureSystem& structures, float dt);
    void updateBeds(const Frame& frame, float dt);
    void updateHorde(const Frame& frame);
    void updateStructureLoops(const Frame& frame, const StructureSystem& structures, float dt);
    void updateAlarm(const Frame& frame, const StructureSystem& structures);
    // The engine's listener is the camera, which sits over and behind the player. Positional voices are placed relative to
    // an ear AT the player, turned like the camera on the ground (Sound.md, The listener).
    glm::vec3 heardAt(const glm::vec3& pos) const;
    // Air low pass and reverb send for a distance; the gain is in attenuation (Sound.md, The distance).
    void applyDistance(AudioSource& source, float dist) const;
    glm::vec3 m_ear{ 0.0f }, m_earRight{ 1.0f, 0.0f, 0.0f }, m_earForward{ 0.0f, 0.0f, -1.0f };
    glm::vec3 m_camPos{ 0.0f }, m_camRight{ 1.0f, 0.0f, 0.0f }, m_camUp{ 0.0f, 1.0f, 0.0f }, m_camForward{ 0.0f, 0.0f, -1.0f };
    float attenuation(float dist) const;
    float battleBusy() const; // 0..1: how much the combat one-shots step back for the battle bed
    float drift(float seed, float rate) const; // a slow -1..1 curve: a loop's pitch and volume follow it
    const AudioBuffer& bufferOf(EGameSound sound, int variant) const { return m_buffers[(int)sound * c_gameSoundVariants + variant]; }

    GameSoundSettings& m_settings = Globals::settings.game.sound;
    bool m_loaded = false;
    oc::vector<AudioBuffer> m_buffers; // [sound * c_gameSoundVariants + variant]; an invalid one = no such variant
    uint8 m_variantCount[(int)EGameSound::Count] = {};
    uint8 m_lastVariant[(int)EGameSound::Count] = {};
    uint8 m_prevVariant[(int)EGameSound::Count] = {}; // the one before the last: a new start takes neither
    double m_lastStart[(int)EGameSound::Count] = {}; // real seconds
    double m_now = 0.0;
    uint32 m_rng = 0x9e3779b9u;
    float rand01();

    struct Voice
    {
        AudioSource source;
        EGameSound sound = EGameSound::Count;
        float loudness = 0.0f;
        float gain = 0.0f; // what it plays at, before the loudness limit
        float length = 0.0f; // s, at its pitch
        glm::vec3 pos{ 0.0f }; // where it is in the world (heardAt moves it for the engine's listener every frame)
        bool positional = false;
        double end = 0.0; // real seconds: free from then on
    };
    oc::vector<Voice> m_voices;
    // Everything that plays, summed as power, must stay under "Loudness limit" or the output distorts. m_duck is the
    // factor on every game voice that holds the sum there.
    float m_duck = 1.0f;
    void updateLoudnessLimit(float dt);

    // The beds: one looping source each (2D, or the horde's at its centroid).
    struct Bed
    {
        AudioSource source;
        float gain = 0.0f;
        float level = 0.0f; // what it plays at, before the loudness limit
        bool playing = false;
    };
    enum { BedWind, BedDay, BedNight, BedBattle, BedHorde, BedCount };
    Bed m_beds[BedCount];
    void setBed(int bed, EGameSound sound, float gain, float dt, float pitch = 1.0f);
    float m_crowdAccum = 0.0f;  // weighted combat cues since the last rate sample
    float m_crowdTimer = 0.0f;
    float m_crowdLevel = 0.0f;  // 0..1, smoothed
    // The horde walk: a slice of the World's root list a frame; a full cycle publishes the count and the centroid.
    uint32 m_hordeCursor = 0;
    float m_hordeWeight = 0.0f;
    glm::vec3 m_hordeSum{ 0.0f };
    float m_hordeLevel = 0.0f;  // 0..1, the last cycle's
    float m_hordeNear = 0.0f;   // the last cycle's enemy units in the radius, weighted by nearness
    // Fear of the animals, 0..1: up when enemies come near or a fight starts, down over "Animals return (s)".
    float m_fear = 0.0f;
    glm::vec3 m_hordePos{ 0.0f };
    bool m_hordePosValid = false;

    struct LoopVoice
    {
        AudioSource source;
        uint32 structureId = 0; // 0 = free
        EGameSound sound = EGameSound::Count;
        glm::vec3 pos{ 0.0f };
        float gain = 0.0f;
        float pitch = 1.0f; // the building's own, off its id
        bool wanted = false;
    };
    oc::vector<LoopVoice> m_loops;
    float m_loopTimer = 0.0f;
    struct LoopCandidate { uint32 id; EGameSound sound; glm::vec3 pos; float dist; };
    oc::vector<LoopCandidate> m_loopCandidates; // kept: refilled at every pick

    // ---- The ambience ----
    enum EPerch : uint8 { PerchBird, PerchCricket, PerchOwl, PerchGust };
    struct Perch
    {
        glm::vec3 pos{ 0.0f };
        float timer = 0.0f;   // s to its next sound
        EPerch kind = PerchBird;
        uint8 variant = 0;    // a cricket's or an owl's own sound; a bird's song style (singBird)
        float pitch = 1.0f;   // a bird's own voice (singBird)
        bool placed = false;
    };
    void singBird(const Perch& perch);
    static constexpr int c_perches = 18; // 8 birds, 7 crickets, 1 owl, 2 gusts
    Perch m_perches[c_perches];
    bool m_perchesInit = false;

    float m_alarmTimer = 0.0f;
    float m_alarmCooldown = 0.0f;
    float m_alarmHealth = -1.0f; // the own team's built structures' health sum at the last sample (< 0 = none yet)
    int m_alarmCount = 0;
    float m_lastPlayerHealth = -1.0f;

    oc::vector<GameUnitComponent::SoundCue> m_cueScratch;
    float m_statTimer = 0.0f;
    int m_statCues = 0, m_statStarts = 0;
};
