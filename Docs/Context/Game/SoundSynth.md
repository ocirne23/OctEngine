# The synthesized sounds

How the game's sounds are MADE: the synthesizer and its rules, the building blocks, each sound's design (hum, death grunt, sizzle,
thunder, light tower, crowd loops), the sound cache file, the `.wav` overrides, and how to LOOK at a sound (`Tools/sndsynth.ps1`,
`Tools/sndview.ps1`). When and how loud a sound plays is in [Sound.md](Sound.md). Read [CONTEXT.md](CONTEXT.md) first.

**Code:** `Code/Game/Private/SoundSynth.cpp` (all of the synthesis), `Code/Game/Private/Sound.cpp` (`GameSound::load`, `c_soundDefs`), `Code/Game/Private/Sound.ixx`
(`EGameSound`); `Tools/sndsynth.ps1`, `Tools/sndview.ps1`; `Assets/Local/Sounds/game.snd`, `Assets/Sounds/Game/*.wav`.

All 27 sounds are SYNTHESIZED (`synthGameSound` in `SoundSynth.cpp`, 48 kHz - the engine's rate) and kept in a
file, so a run synthesizes only what the file does not hold.

## The sound cache

`GameSound::load` (the first windowed frame of a match, main thread) reads `Assets/Local/Sounds/game.snd`: a header
(magic, STAMP, entry count), then per sound and variant a 12 byte record (sound, variant, stereo, rate, sample count)
and the samples as 16 bit.

* **The stamp makes the file invalid by itself**, with no number to bump by hand: it is `synthGameSoundStamp()` - a
  hash of `__TIMESTAMP__` in `SoundSynth.cpp`, the time that source file was last changed - mixed with every sound's
  name and variant count in `c_soundDefs`' order. So an edit of the synthesis, a new or moved sound and another
  variant count each give another stamp, and a file with another stamp is not read at all.
  **A change of the synthesis that is NOT in `SoundSynth.cpp` does not change the stamp** - keep all of it there.
* A sound the file does not hold (the first run, a cut file, a `Sounds/Game/*.wav` that was removed) is synthesized,
  and the whole file is written again with it. The log line "GameSound: synthesized N sounds" says when that happened.
* A sound that comes from a `.wav` is not in the file.
* The buffers are made from the 16 bit samples on EVERY run, also the one that synthesizes: a run with the cache
  sounds the same as the run that made it.
* To force a new synthesis: delete the file.

Without the file the synthesis is a one-time cost of seconds at the first windowed frame of a match.

## File overrides, and playing one sound

**A file `Assets/Sounds/Game/<name>.wav`
(`<name>2.wav`, `<name>3.wav` for the variants) replaces a synthesized sound** — the names are the first column of
`c_soundDefs`: `melee_hit`, `unit_reveal`, `unit_death`, `shot_fired`, `lob_fired`, `shot_impact`, `splash_impact`,
`turret_fire`, `structure_placed`, `structure_built`, `structure_collapse`, `thunder`, `thunder_crack`, `alarm`,
`player_hurt`, `bird_song`, `cricket_bout`, `owl_call`, `wind_gust`, `loop_wind`, `loop_day`,
`loop_night`, `loop_battle`, `loop_horde`, `loop_hum`, `loop_fire`, `loop_works`. A MONO file is spatialized (HRTF); a stereo
file plays flat, so a world sound must be mono.

**To hear a sound:** "Game/Sound" → "Play a sound" plays the pick once, flat; every pick is another variant.

## The rules of the synthesis

Each sound is a few LAYERS mixed on a
canvas, then a room (`Canvas::reverb`) and `Canvas::finish` (no offset, soft edges, peak 0.9; a sound with a value
that is not finite is made silent and logged).

> **THE RULE: NOISE IS THE SOURCE, A FILTER GIVES IT ITS PITCH.** A pure sine, a sine whose pitch slides, a regular
> tremolo, a saw wave and an FM pair are what makes a synthesized sound read as an old game console. No layer is one.
> Tried and dropped for that reason: the pitch-drop sine thump, sums of decaying sines for struck bodies and bells, a
> saw-wave voice, an FM strike for the light tower, a chord of sines for the field hum.

> **TWO MORE RULES, both found by LOOKING at the sounds** (waveform, spectrogram, energy per band):
>
> * **NOTHING UNDER 35 Hz.** `Canvas::finish` ends every sound with a 24 dB / octave high pass at 35 Hz, and the
>   brown noise (`Noise`) has no sub-bass in it (its slope starts at 40 Hz). Before this, 30 - 50 % of the energy of
>   the wind, the fire, the hum and the thunder was under 40 Hz: nothing to hear, but it takes the
>   headroom (the peak that is set to 0.9 is then mostly rumble), it moves the speaker, and every stage after it that
>   is not exactly linear turns it into a random wobble of what one does hear. For the same reason NO soft clip on a
>   whole sound that has much low sound in it (the lows then chop the highs).
>   A layer that is "the low body" of an air sound (wind, fire, night) is a TRACE, a few percent.
> * **NOTHING IS CHOPPED 30 - 150 TIMES A SECOND.** A level that changes at that rate is not heard as a change of
>   level: it is heard as ROUGHNESS, a jitter in the sound itself. This holds for a `flutter` (keep it under 20 Hz),
>   for a voice's pulses (60 - 130 a second: they only LEAN on a breath that is always there - `vocal`, `Murmur`),
>   and for bursts and clicks: a few a second are events, hundreds a second are a texture (the horde's patter: 600
>   small impulses a second), and the range between is a rattle (tried: 14 - 24 cracks in a thunder stroke of half a
>   second, 60 impulses a second in the horde, 22 blows a second in the battle, a hiss that "spits" at 60 - 140 Hz).

**A LOOP has no seam:** its events mix with a wrap, and every filter, noise bed and the reverb runs twice around with
the same noise, keeping the second round (the state at the loop's start is then the state at its end). A slow curve
in a loop is a `LoopLfo` (sines with whole cycles in the loop).

**The variants differ in CHARACTER** (the `kind` argument = the variant index, plus the variant's own random stream
for every layer's pitch, time and level): a melee hit is blunt, a claw slash, wet, or a crunch; a death grunt falls, is short, is
a long breath out, or gurgles;
the light tower's swoosh has its own length, peak and colour, and sometimes a second, smaller one inside it.

## The building blocks

| Building block | What it is | Used for |
|---|---|---|
| `thump` | a short burst of low noise into a damped low resonance (it rings a cycle or two: a thud, no note, no pitch slide) | the weight of a hit, a shot, an explosion |
| `noise` | white / pink / brown noise through a filter that glides (`Svf`: stable while its frequency moves) | slaps, air, rumble, crackle, the saw |
| `modal` | a STRUCK BODY: noise that dies away, through one resonance per mode (`c_wood`, `c_metal`, `c_tube`, `c_drum`, `c_glow`, `rockClack`). The noise drives the resonances while they ring, so a mode is a narrow band of noise, never a sine; `maxQ` bounds how near a tone it gets | the mallet, the chisel, stones, the drum |
| `vocal` | a THROAT: soft pulses whose length and strength change from one to the next, plus breath that gets louder with every pulse, through three wide formants; `VocalKey`s move the pitch, the mouth, the breath and the roughness | the single creature sounds: `makeDeathCry` (the death grunt), the player's grunt (a crowd is not made of these: see A CROWD IS A TEXTURE) |
| `whistle` | a tone with an unsteady pitch and a band of breath at the same pitch (a real whistle is a tone) | birds, crickets, the owl |
| `Canvas::reverb` | THE ROOM, by CONVOLUTION with a made impulse response (`makeImpulse`: a short gap, a few single reflections, then dense noise that dies over 0.15 - 2.7 s, its highs first; an own one per channel). A loop's tail runs over the end into the start. Tried and dropped: eight comb filters and four allpasses, the classic digital reverb of the 1980s - it rings at its combs' own pitches (horizontal lines in the spectrogram), a metallic colour on every sound | every sound that has a room |
| `flutter` | an uneven level (random values with straight lines between), where a regular tremolo would sound like a machine | the saw's teeth, a gurgle |

## The single sounds

The alarm is a war drum; "built" is two mallet blows and a soft glow of air.

The other one-shots and loops, in brief:

* Shot (`shot_fired`): a spit, a wet pop with a falling mouth resonance and air after it; variant 1 adds a smaller spit behind it.
* Lob (`lob_fired`): a mortar: the charge, the puff, the tube that rings.
* Shot impact (`shot_impact`): a splat: the hit, a few wet drops, a sizzle.
* Splash impact (`splash_impact`): an explosion: the crack, the body, its weight, debris falling back.
* Structure placed (`structure_placed`): a mallet on wood; variant 1 is a stone set down.
* Structure collapse (`structure_collapse`): beams snap, walls come down, stones settle, dust hangs.
* Player hurt (`player_hurt`): a blow to the body and the breath it knocks out.
* Owl (`owl_call`): "hoo, hoo-hoo, hooo", low and breathy, in a wood that answers.
* Wind gust (`wind_gust`): a band that rises and falls with its level, leaves on top, caught unevenly and late.
* Workshop loop (`loop_works`): three strikes (chisel, mallet), then a saw: push, pull, push, pull.
* Hearth loop (`loop_fire`): a flickering roar (pink: the roar is air, not rumble), a dry crackle, pops with weight now and then.
* Night loop (`loop_night`): far crickets, each side its own, that swell and thin, over the night air.

### The field hum (`LoopHum`)

**The field hum is the one sound made of TONES, and there tones are right**: a lantern of light is a
soft, steady glow. An open chord from 294 Hz up (nothing low), every note three tones a hair apart (they beat slowly:
a shimmer, like a glass or a choir, not one oscillator), each note coming forward and stepping back by itself, a
breath of air on top, a wide room. Every tone has a whole number of cycles in the 8 s loop. Tried and dropped: noise
through the resonances of a low chord (98 Hz and up) - a narrow band of noise does not hold its level, it wobbles a
few times a second by itself, and all of it sat at 80 - 320 Hz: a low rumble that wavers.

### The death grunt (`UnitDeath`)

**The death sound is a GRUNT, not a scream:** 0.2 - 0.4 s, low (about 80 - 130 Hz), more breath than voice, and
quieter than the hits (`c_soundDefs` gain 0.40). Half of it is the body that goes down. **A unit has NO hurt sound**
(tried, dropped: with thousands of units it was a constant chorus that said nothing the hit sound did not).

### The reveal sizzle (`UnitReveal`)

It goes with the reveal smoke: a thin high hiss that spits unevenly and is gone in
half a second, a breath of steam, a few tiny spits. SUBTLE on purpose: gain 0.16, two voices at most, 0.12 s between
two starts, and no `crowdWeight` (a crowd that walks into a field does not raise the battle bed).

### The light tower's strike (`TurretFire`)

**It is a SWOOSH, a beam that sweeps past**: a wide band of noise whose pitch and
level come up together and go down again, a brighter band an octave over it, a narrow band in its middle (the beam's
colour), a soft low body; low-passed at 6.5 kHz, under 0.45 s. **Nothing in it starts at full level**: no crack, no
pop, no thump. Tried and dropped: a bolt (a crack, a tearing noise sweep, a thump, a ringing crystal) - harsh, and
many towers were a row of pops.

### Thunder (`Thunder`, `ThunderCrack`)

**THUNDER IS ONE SOUND HEARD MANY TIMES** (`Thunder`, 10 - 12 s). The lightning channel is kilometres long and all of
it makes the same short, tearing sound at once; the ear gets the nearest part first and bright, then the farther
parts and the echoes off the land and the clouds - later, quieter, duller. So the synthesis makes the STROKE (many
cracks - 5 to 8, few on purpose - over a hiss that wavers; also a 2 x and a 3.5 x longer, smeared one) and builds
the ROLL from 18 - 26 copies of the smeared ones: after a GAP (0.5 - 0.7 s), each later, steeply low-passed (24 dB an
octave) and far under the stroke, a quarter of them loud (the surges), over low air that never holds still.
Tried and dropped: one low noise with a few swells (a wash with no shape); copies that came at once and were nearly
as loud and bright as the stroke (2.5 s of one flat wall of noise, seen in the spectrogram: no stroke in it).

**The thunder's variant is the DISTANCE**, picked by `GameMatch::tickLightning` (`postVariant`), two of each:

| Variants | Flash distance | The sound |
|---|---|---|
| 0, 1 | under 900 m | the tear, a boom under it, a long bright roll |
| 2, 3 | under 2200 m | a duller clap (low-passed at 2.2 kHz), then the roll |
| 4, 5 | farther | no stroke: the roll comes up slowly out of nothing, all of it under 450 Hz |

The cue's gain is 800 / distance (0.2 .. 1; x 0.7 for a flash with no arc). Two thunders at most play at a time.

**THE THUNDER IS IN STEP WITH THE FLASH.** It starts with the flash's first stroke, with NO delay for the distance
(true to nature a flash 2 km away is 6 s ahead of its thunder, and then nobody hears the two as one event). A flash
has one to six strokes (`lightningLevel`); `lightningStrokes` (MatchCoop.cpp, KEEP IN STEP with it) gives each one's
start and strength, and every LATER stroke gets a `ThunderCrack` - one stroke's tear and a short boom, no roll - at
the moment it lights up, as loud as it is bright (`postVariant` with the start as its delay). Near and middle
flashes only: a far one has no cracks. Variants 0, 1 are near, 2, 3 from the middle distance (duller).

### The crowd loops (`LoopBattle`, `LoopHorde`)

**A CROWD IS A TEXTURE, NOT A SUM OF EVENTS.** Many voices at once are heard as ONE sound
with a colour and a grain, so the two crowd loops are made as that one sound, from streams that never stop:

| Piece | What it is |
|---|---|
| `Murmur` | one stream of a crowd's voice: breath that pulses at a low, unsteady rate (rough, no tone), through two wide formants that wander (the mouths), let through in bursts (the syllables) |
| `dust` | sparse random impulses, most of them small; a low filter makes them a patter of feet, a few wandering resonances make them a clatter of blows - with no single event to pick out |
| `Wander` | a value that walks between random targets: every level, mouth and resonance above moves by it, so nothing in the texture is steady |
| `closeLoop` | a texture has no whole cycles to close on: it is made longer than the loop and its tail is faded into its head |

The horde (mono, 14 s): the patter, and three murmur streams with their own pitch, mouth and tempo that come forward
and step back by themselves. The battle (stereo, 12 s): per side the clatter, its low weight, and one fast, wide
murmur stream, all in surges; dull and not loud (the fight further away - the near events are the one-shots).

Tried and dropped: recorded-style events mixed into a loop (60 growls; then 130 hits, cries and growls; then steps
with single growls). Each event keeps its own start and shape, so the sum is a clutter of starts or - dense enough
to hide them - a steady drone. A continuous low noise ("roar") under the battle loop was a drone by itself.

### The day loop and the gust's leaves

**The day loop is LEAVES** (far off; no bird): smooth noise through two bands that wander between 2 and 6 kHz,
nothing above 9 kHz, the level never under half. The gust's leaf layer is the same.
Tried and dropped: high-passed noise x a gust curve from 0.1 to 1 (most of its energy above 5 kHz, and it came and
went by 20 dB: a detuned radio that fades in and out); a gust's hiss cut 9 - 16 times a second at 70 % (a chop);
thousands of tiny ticks a second (`dust`) through the bands, for "a rustle with a grain" (heard as grainy).

## Looking at a sound

Claude cannot hear. It can LOOK, and that found the two worst faults of the synthesis (the rules above). The loop:

```
Tools/sndsynth.ps1 -Items "16:0","19:0" -View                     synthesize NOW's code, draw, print the numbers
Tools/sndsynth.ps1 -Items "16:0" -View -Zoom "16:0:0:1.5"        also a zoom: sound:variant:start:length (s)
Tools/sndview.ps1 -Items "16:0"                                   the same for the game's cache: what the last run played
```

* An item is `sound:variant`: the index in `EGameSound` (`Sound.ixx`) and the variant's index.
* `sndsynth.ps1` compiles `SoundSynth.cpp` alone (a few seconds, no engine, no window), with a few lines in place of
  `oc::`, `glm::` and `Log`. **So `SoundSynth.cpp` keeps to what it uses now** (`oc::vector` / `span` / `size`, the
  glm functions the tool defines, std math, `Log::warning`) and holds ALL of the synthesis.
* Per sound: a PNG (waveform, spectrogram 30 Hz - 20 kHz, level over time) and a `.wav` in `%TEMP%/OctEngineSound`,
  and two lines of numbers. Read the PNG with the Read tool.

| Look at | A fault is |
|---|---|
| `band dB` (the energy per band, as a share of the whole) | anything under 40 Hz above about -25 dB; an air or water sound that peaks under 160 Hz |
| The waveform and the level curve | a row of separate spikes, or a comb in the level: a chop (30 - 150 a second is a jitter). A sound that is mostly under 100 Hz shows its own cycles in the level curve: that is no chop |
| The spectrogram | one flat block with no shape (a wall of noise); a hard vertical edge (a cut) |
| `flutter above 1 kHz` | steady noise is 0.15 - 0.25; much more on a LOOP is a chop (a short one-shot is all attack and decay: the number says nothing) |
| `crest` (peak over RMS) | above about 15: one spike sets the peak, and the rest of the sound is quiet under it |

A picture shows structure. It does not say if a sound is pleasant: that is the user's ear.
