# Sound: the cue system

When and how loud a game sound plays: cues (posted, never played), the voice limits for crowds, the random feel, the listener, distance
(gain, air filter, reverb), bursts, the battle / horde / wind / day / night beds, the positional ambience (birds, crickets, owl, gusts,
the animals' fear) and the building loops. Read [CONTEXT.md](CONTEXT.md) first.

**Code:** `Game:Sound` — `GameSound` (`Code/Game/Private/Sound.ixx` / `Code/Game/Private/Sound.cpp`), a member of `GameMatch` (`m_sound`), plus the
synthesizer (`Code/Game/Private/SoundSynth.cpp`). Tweaks: "Game/Sound" (`Globals::settings.game.sound`).

**See also:** [SoundSynth.md](SoundSynth.md) (how each sound is synthesized, the sound cache, the `.wav` overrides, looking at a sound),
[`Docs/Context/Audio/CONTEXT.md`](../Audio/CONTEXT.md) (the audio engine: buffers, sources, HRTF).

## The rule: a cue is posted, never played

**No Game code starts a sound.** It posts a CUE; `GameSound::update` — once per windowed frame, at the end of
`GameMatch::updateWindowed` — decides what is heard.

| Source | How |
|---|---|
| Game code, main thread | `GameSound::post(sound, pos, gain, size, delaySec)` / `post2D(sound, gain)`: a static queue (at most 2048 entries, the cap that bounds a lobby client, which never drains it; `discardPosted` in the `GameMatch` constructor) |
| The unit and projectile components, any thread | `GameUnitComponent::reportSound` — a bounded queue, see Sound cues in [`Docs/Context/Entity/GameComponents.md`](../Entity/GameComponents.md) |

The cue sites:

| Sound (`EGameSound`) | Site |
|---|---|
| `MeleeHit`, `TurretFire` | `NpcSystem::addBeam` (every role: a client adds the server's beams there) |
| `UnitDeath` | `GameUnitComponent::tickDeathCue` / `kill` |
| `UnitReveal` | `GameUnitComponent::setSolid`, with the reveal smoke (the authority only): a shadow that the light or a field makes solid sizzles |
| `ShotFired`, `LobFired`, `ShotImpact`, `SplashImpact` | `GameProjectileComponent::spawn` / `destroy` |
| `StructurePlaced` | `spawnStructure`, a blueprint only (a load or a join replay spawns built structures: silent) |
| `StructureBuilt` | `investMaterials` (the authority), `mirrorPlace`'s built re-send (a client) |
| `StructureCollapse` | `setRubble(true)`, `removeStructureBookkeeping` (quiet for a cable or a blueprint) |
| `Thunder`, `ThunderCrack` | `tickLightning`, IN STEP with the flash: the thunder at its first stroke, a crack at every later stroke (see Thunder in [SoundSynth.md](SoundSynth.md)); the distance picks the variant (near / middle / far) |
| `Alarm` | `GameSound::updateAlarm`: the own team's built structures lost health between two samples (0.5 s) with none removed; 10 s between two alarms |
| `PlayerHurt` | `GameSound::update`: the local player's health fell |
| `BirdSong`, `CricketBout`, `OwlCall`, `WindGust` | `GameSound::updateAmbience` (The ambience is positional, below) |

## The limits

The game can have 30 000 units that attack and die at the same time. In order:

1. **The component queue is bounded** (48 positions per kind between two drains; the rest is counted).
2. **The hearing range:** a world cue farther than "Hearing range (m)" from the EAR is dropped. The ear is the
   player's body (the camera when it is detached); the CAMERA gives the direction. The distance is in the voice's
   GAIN (`attenuation`: inverse from "Full volume distance (m)", faded out over the last 40 % of the range); the
   audio engine's own falloff is off for every game voice.
3. **One start per sound per frame:** the loudest cue of each sound. Then per sound (`c_soundDefs` in `Sound.cpp`):
   `minInterval` between two starts, and `maxVoices` at a time. A sound that has its voices DROPS the new cue: it
   never cuts one of its own playing voices off (tried: a louder cue took the quietest voice of the sound - in a
   battle that cut sounds off many times a second, and every cut is a click).
4. **The voice pool:** all one-shots share "Max one-shot voices" (24). With all busy, a cue 1.25 x louder than the
   quietest voice takes it; else the cue is dropped. A voice is free when its buffer's time is over (no engine query).
5. **Variety:** up to 8 buffers per one-shot (`c_gameSoundVariants`; `c_soundDefs` uses at most 6 per sound; a start never takes one of the last two). The
   unit's SIZE (body radius over 0.5 m) makes a big body lower and louder. A variant is NOT the same sound at another
   pitch: see [SoundSynth.md](SoundSynth.md). On top of that, the random feel below.

### Bursts: the cases that are closed

Every path that can start a sound has a bound. The ones that are not in the list above:

| Case | What would happen | The bound |
|---|---|---|
| ONE sound posts thousands of cues in a frame (the melee hits of a horde, through `addBeam`) | it fills the post queue (2048), and every sound posted after it in that frame is lost: a "built", a thunder, a bird's notes | `pushPosted`: a sound keeps 32 posts between two updates; the rest is only counted, and weighs in the battle bed (as the component cues over their bound do) |
| No update for a while (the lobby or the main menu is up, the sounds are being synthesized, a hitch) | the cues of the whole gap play as one late burst, and their counts - read as one frame's - throw the battle bed to its full level | a gap of more than 0.5 s between two updates: `discardPosted` and the battle bed's sum to 0 |
| A match starts; F10 loads a save | a collapse per removed structure, a "placed" per blueprint | `discardPosted` in the `GameMatch` constructor and after the load (it drops the components' cues too). The shots a load removes are destroyed by a job after it: at most one impact sound |
| MANY sounds at once, each at a fair level | the sum goes over full scale at the output and DISTORTS: many quiet sounds become one loud noise | THE LOUDNESS LIMIT: `updateLoudnessLimit` sums everything that plays (as power: the sounds are not in step; a one-shot counts with the share of its time that is left) and holds it under "Loudness limit" (2.0) with one factor on every game voice (`m_duck`). It is SLOW both ways (down in about 0.2 s, up in over a second): a hand on the master fader for a mix that STAYS too loud, not a limiter that follows single sounds. Tried and dropped: a fast one that counted a one-shot at full gain to its last moment - every start and end of a sound jerked the volume of everything else, and the whole mix pumped. "Game/Sound/Stats" shows the sum before the limit |
| The audio thread's cost | each spatial voice is an HRTF convolution | at most "Max one-shot voices" (24, up to 48) + 5 beds + "Max building loops" (6, up to 12), whatever the game does |

## The random feel

Two columns of `c_soundDefs`, `pitchJitter` and `gainJitter`, per sound:

* **A one-shot:** every start is shifted in pitch and in volume by up to that share. The pitch shift is a RATIO (as far
  down as up) from the sum of two rolls, so most starts are near the sound's own pitch and a few are far from it.
  Large for the creatures and the impacts (each throat and each blow is its own), small for the light tower (a
  machine), **0 for the alarm, and no pitch shift for "built": a signal is the same every time.**
* **A loop:** its VOLUME drifts by up to that share for as long as it plays (`GameSound::drift`: three sines whose
  rates share no period, so the drift never repeats in step with the loop). The wind's gusts are then longer than
  its 10 s loop. A building loop drifts by itself, seeded by its structure id: one fire flares while the one next to
  it dies down. Small for the hum (a steady field), large for the fire and the wind.
* **EVERY LOOP, AND EVERY LONG NOISE ONE-SHOT (a gust, thunder), PLAYS AT PITCH 1** (`pitchJitter` 0; no pitch per
  building or by the battle's level). The engine changes a pitch by linear interpolation with no
  filter (The playback path, checked). Between two samples that is a low pass, on a sample it is none: at a pitch a
  little off 1 the highs go down and up thousands of times a second, at a rate that moves with the pitch. On a tone
  or a short hit nobody hears it; on NOISE that goes on (wind, leaves, fire, a crowd) it is a grit over the
  whole sound - "grainy". At exactly 1 the engine copies samples. Tried and dropped: a pitch drift of 1 - 7 % on
  every loop, a pitch per building.

## The listener is the player, turned like the camera

The audio engine's listener is the CAMERA (`AudioSystem::update(camera)` in main). The game's camera hangs over and
behind the player, so from there everything around the player is "in front and below": hardly any left / right,
nothing behind, and the HRTF's dull "from below" colour on every sound.

`GameSound::heardAt(pos)` moves every positional game voice (one-shots, the horde bed, building loops) before
the engine gets it: the sound's offset from the EAR (`Frame::ear`, the player) in the ear's frame - right and
forward are the camera's, laid flat on the ground; up is the world's, x "Height in the panning" (0.5) - is put on
the camera's own axes. A sound 10 m to the player's left is then 10 m to the left of the engine's listener. Every
frame, for every playing voice: the player turns while a long sound plays, and the sound stays where it is.
The DISTANCE was never the engine's (the gain holds it, from the ear).

**A sound AT the ear** (a blow on the player) would land exactly on the engine's
listener, where a sound has no direction. `heardAt` puts anything within half a metre of the ear half a metre ahead.
(The engine guards a source at its
listener too - see "No value that is not a number" in the Audio CONTEXT: this once took the whole output down.)

## The distance is more than a gain

`GameSound::applyDistance(source, dist)`, for every positional world voice (a one-shot at its start; the horde bed,
the building loops every frame). A far sound is:

| | How |
|---|---|
| quieter | the gain (`attenuation`, The limits) |
| DULLER | `AudioSource::setLowpass(18000 x e^(-dist / "Air distance (m)"))`: 90 m by default, so 13 kHz at 30 m, 5 kHz at 110 m |
| WETTER | `AudioSource::setReverbSend("Reverb send" x sqrt(dist / full volume distance))`, at most 1. The send is a share of the sound AFTER its gain, which already falls with the distance, so the share must rise - or the reverb dies as fast as the direct sound and a far sound is dry |

The room is the audio engine's ONE shared reverb ("Audio/Reverb", see The shared reverb in
[`Docs/Context/Audio/CONTEXT.md`](../Audio/CONTEXT.md)): every sound rings in the same space. So a world one-shot
keeps only a third of its BAKED reverb (`Canvas::wetScale` 0.35: a little, for its body); the loops, the flat sounds
and the thunder keep theirs. A far-field sound (thunder) sends a fixed 0.3 and has no filter: its distance is in its
samples. A sound with no place sends nothing.

## The playback path, checked

* **Sample rate:** 48 kHz in the synthesizer, the cache, the buffers, the engine and the HRTF. No conversion anywhere
  at pitch 1.
* **Samples:** 16 bit in the cache and in the buffers the engine plays (peak 0.9).
* **Pitch** (every game voice has one: the random shift, the size, a loop's drift) is miniaudio's LINEAR
  interpolation with no filter (its default for pitch, `engineConfig.pitchResampling`; miniaudio's own note: the
  filter is off because it gets unstable while the pitch moves). On a short hit or a tone it costs little; on noise
  that goes on it is an audible grit, so every loop and every long noise one-shot plays at pitch 1 (The random feel).
  To get rid of it for the rest, a sound must be played at pitch 1 (variants at their own pitch in the buffer).

## The beds: what the limits drop is not lost

| Bed | Level |
|---|---|
| **Battle** (`LoopBattle`, 2D) | Every combat cue in range adds its `crowdWeight` x attenuation. A component kind over its bound scales its cues by count / 48, so the positions that came in stand for all. The rate (per second, sampled every 0.25 s) over "Cues/s for a full battle bed" is the level: up fast, down slowly. |
| **Horde** (`LoopHorde`, at the centroid) | Units of another team within "Horde radius (m)" of the ear, weighted by nearness, over "Units for a full horde bed". A SLICED walk of `World::rootEntities()` (1/16 of the list a frame, at least 512), main thread. |
| **Wind / Day / Night** | The far BACKGROUND only (flat stereo): wind always; the day loop (leaves; no bird, they are ambience) and the night loop (a far cricket field) cross-fade with `daylight()` in the sandbox world only. What one can point at is the ambience below. |

A battle of thousands is: two loops, plus at most 24 one-shots of the nearest events.

### The battle focus: the bed and the one-shots must not say the same thing twice

A dense bed PLUS dense one-shots is noise. So while a battle is on (`battleBusy()` = the battle bed's level x "Battle
focus", 0..1), the COMBAT one-shots (the Effects group) step back:

| At full busy | |
|---|---|
| Time between two starts of a sound | 4 x its `minInterval` |
| Voices of one sound | half its `maxVoices` |
| All combat voices together | 40 % of the pool |
| Which cue may sound | only a NEAR one (loudness over 0.3 x the sound's gain: within about 3 x "Full volume distance"); a far one is in the bed |

and the two beds make room for each other and for the one-shots:

* **The horde bed steps back as the battle bed comes up** (x `1 - 0.7 x` the battle level): the horde bed is the horde
  before the fight, the battle bed is the crowd in it. Two crowd loops at full level are one noise.
* **The battle loop is the fight FURTHER AWAY**: one dull, quiet texture (A CROWD IS A TEXTURE, in
  [SoundSynth.md](SoundSynth.md)). The near, bright events are the one-shots. A bed as bright and dense as they are covers them.
* **The beds' level curve is nearly straight** (the level to the power 0.8). A square root made both beds loud from
  the first few cues or units on: a bed that is always near its full level is a drone, not a crowd that grows.

"Battle focus" 0 turns the stepping back off (every combat cue may sound); 2 makes it start at half the level.

## The ambience is positional (the sandbox world)

`GameSound::updateAmbience`. Every ambient sound in front of the background is a MONO sound at a place
in the world, through the same cue limits as everything else (so in a battle the louder combat cues take their voices).

### Perches

`m_perches`, 18: a place around the ear with one animal that sings from there again and again.

| Kind | Count | Where (from the ear, over the ground) | When | Sound |
|---|---|---|---|---|
| Bird | 8 | 12 - 65 m, 4 - 14 m up | by day (fades in over daylight 0.25 - 0.7), every 5 - 20 s | `singBird`: a run of `BirdSong` NOTES, see below |
| Cricket | 7 | 6 - 40 m, on the ground | by night, a bout every 2.5 - 6 s; **silent while the ear is within 5 m** | `CricketBout` (4 crickets: pitch, tempo, pulses) |
| Owl | 1 | 40 - 80 m, 6 - 12 m up | full night, every 12 - 35 s | `OwlCall` |
| Gust | 2 | 15 - 45 m, 2 - 12 m up | always, every 3 - 10 s | `WindGust` |

* **A perch keeps its place and its song** (`postVariant`: the cue names its variant, `startVoice` takes no random one)
  while the ear is in reach: walk past a bird and it stays in its tree, behind you. A perch farther than its leave
  distance (85 / 55 / 100 m) gets a new place near the ear and another animal.
* **A gust takes a new place every time**: the wind comes from somewhere else each time.
* The height is over `StructureSystem::groundHeightAt(..., coarse)`. No tree is looked up: a bird is in the air where
  a tree could be.

### Bird song

**NO BIRD SONG IS A RECORDING** (`GameSound::singBird`). The eight `BirdSong` buffers are single NOTES (0 a flat
whistle, 1 a rising chirp, 2 a falling chirp, 4 a long soft whistle) and fast RUNS (3, 6 a trill; 5, 7 a chatter).
A song is a row of cues made at run time, each with its own delay, pitch and level (`postVariant(sound, pos, gain, variant, pitch,
delaySec)`). A bird has a VOICE (`Perch::pitch`, 0.7 - 1.35) and a STYLE (`variant % 6`: stepped whistles, a warble,
a trill, steps down, one chirp again and again, a low chatter), but every number is rolled again for each song: how
many notes, every gap, every interval. One hears "that kind of bird", never "that sound again". **70 % of what a
bird says is a plain CALL** (one to three of its usual chirps); the full song is the rare one. Tried and dropped: a
whole song per buffer (six songs, each heard again within a minute) and songs in the day loop (the same song at the
same second of every round).

**NOTHING IS POSTED LESS THAN 0.13 s AFTER THE LAST CUE OF THE SONG.** A cue starts on a frame (in `update`), so
notes posted 50 ms apart are heard 33, 50 or 67 ms apart: an uneven rhythm, a chop. A fast run (a trill, a
chatter) is ONE buffer with every note in its place to the sample; `singBird` posts whole runs, 0.7 s or more
apart. Tried and dropped: a trill and a chatter as single ticks 50 - 130 ms apart.

### The fear: the animals go silent

`m_fear`, 0..1, in `updateBeds`: the animals are scared of the demons, and their silence is the
warning. The scare is the larger of: the enemy units in the horde radius (the horde walk's weighted count, also a
shadow that is not solid yet) over "Enemies that silence the animals" (6), and 3 x the battle bed's level. The fear
goes UP in about 1.5 s and DOWN over "Animals return (s)" (30). A bird's, a cricket's and the owl's chance to make
its sound is x `1 - fear / 0.7` (none from a fear of 0.7), rolled per perch - so they do not stop or come back at
one moment - and the night loop (the far cricket field) goes down to 15 %. **The wind and the gusts do not care**:
what is left is the wind alone.

### No water sound

**The water (the ocean, the rivers, the lakes) has NO sound.** Tried and dropped: a river rush loop on the nearest water
around the ear (two voices) with single laps on top - removed at the user's request.

## Building loops

"Max building loops" (6) voices. Every 0.25 s the nearest built, powered, non-rubble structures with a loop within
60 m get them (`loopSoundOf`): hum (the buildings that make a field: the Emitter, Bastion, Base; within 30 m),
fire (the Generator), works (the Lumberyard, Quarry, Farm, Fabricator). A voice keeps its structure by id; one that lost it
fades out before it takes another. Every loop plays at pitch 1 (The random feel); two of one type start at other
moments, so they are not in step.

**AT MOST ONE HUM, two fires and two workshops play** (the nearest of each kind). A loop is a steady sound: several
of one kind do not read as several buildings, they add up to one louder, rougher drone. Tried and dropped: a hum on
every field building, store and lens - six hums, each at its own pitch, were a wall of noise over a base. The hum is
also the quietest loop (gain 0.22): it says "a field is here" and no more.

## Not there

* A client hears no unit death when the server removes the unit before a health of 0 arrives (deaths come from the
  replicated health, not from the despawn).
* No footsteps, no interface clicks, no music.

## Stats

"Game/Sound/Stats": voices playing, cues in per second (before any limit), one-shots started per second.
