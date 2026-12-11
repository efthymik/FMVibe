# DX7 import: what still differs from the chip

FMVibe imports a DX7 voice as an editable patch (`src/gui/dx7.cpp`) and plays it as the chip does, as far as the
engine takes it. How the import works now is in [features.md](features.md), under "DX7 import"; this note keeps only
the **delta**: what still differs from a DX7 — and so from Dexed, which emulates one — with the figures needed to close
each item, and what is deliberately different.

It replaces the earlier study of the branch that brought the import and of the Rate/Level envelope that followed it;
what those settled is now in the code and in `features.md`, and is only listed as done below.

Terms: **OL** an operator's output level (0–99), **KLS** its keyboard level scaling, **R1–R4** and **L1–L4** an
envelope's four rates and levels (on the chip's scale, 0–99), **units** 1/256 of a doubling of an operator's gain.

The chip's level scale, envelope speeds and waits, rate scaling, velocity curve, feedback and fixed frequencies follow
Raph Levien's reverse engineering of it (published with msfa, Apache 2.0), worked out here rather than tabled. The
pitch envelope's, the LFO's and the amp modulation's curves are fits of our own to measured behaviour. No code is taken
from msfa or from Dexed.

## 1. Status

`✓` the import does what the chip does · `◐` mostly · `✗` still off

| # | What | | Where |
| --- | --- | --- | --- |
| H1 | envelopes of any length (a rate is a speed, not a time) | ✓ | `src/rateenvelope.h` |
| H2 | the release runs from the level the operator is at | ✓ | `rateenvelope.h` (`enter(3)`) |
| H3 | L4 is held once reached | ◐ | held for `kHoldSeconds` (2 s), then the voice ends — the chip holds it until the voice is stolen |
| H4 | velocity in the chip's units, after the 127 ceiling | ✓ | the velocity source's curve, its slots on `EnvOut`, `synth.cpp` (`followRates`, `keyTo`) |
| H5 | amp modulation in dB, at the chip's depths | ✓ | `EnvAtten`, `dx7.cpp` (`ampDb`) |
| M1 | +KLS keeps its slope, stopped at the chip's top level | ◐ | the lift in `synth.cpp`; an OL 0 operator still can't be lifted (§2.3) |
| M2 | rate scaling by the key, not the pitch | ✓ | `rateenvelope.h` (`scalingSpeeds`) |
| M3 | the key-dependent detune law | ✓ | `dx7.cpp` (`detuneCentsAt`), the note source |
| M4 | the pitch envelope's measured levels and rates | ✗ | §2.1 |
| M5 | one global LFO, and each wave's start under key sync | ✓ | `Global` clock, `kLevelLfoPhase` |
| M6 | feedback at the chip's rate | ◐ | `FeedbackMode::Dx7`; the algorithm 4/6 loop is at a quarter, still to check by ear (§2.4) |
| L1 | output levels below 20 | ✗ | §2.2 |
| L2 | the LFO's speed curve | ✗ | §2.2 |
| L3 | a fixed operator follows the pitch bend | ✓ | its own Pitch |
| L4 | the name charset | ✗ | §2.6 |
| L6 | loudness | — | deliberate: carriers are power-normalised (`features.md`) |
| L7 | the ±48-semitone clamp | ✗ | §2.6 |
| L9 | a retrigger starts from the current level | — | deliberate: no click, unlike the chip |

## 2. What is still off

### 2.1 The pitch envelope's levels and rates (M4)

The import's pitch envelope follows fits: `pitchEnvSemitones()` and `pitchEnvSpeed()` in `dx7.cpp`. Against the chip:

| Level | 4 | 5 | 6 | 7 | 8 | 86 | 91 | 92 | 93 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| error (semitones) | −1.95 | −2.30 | −2.55 | −2.60 | −2.20 | −0.64 | +0.20 | +1.09 | +1.05 |

and the rates read 4–12 % slow (rate 50: 36 against 41, rate 99: 225 against 255). The chip's own curves are measured
tables, so using them is the licensing question of §3 — with it settled, each is a ten-line change and a check.

### 2.2 The output level below 20, and the LFO's speed (L1, L2)

| Level | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 | 16 | 17 | 18 | 19 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| FMVibe | 6 | 10 | 13 | 15 | 18 | 21 | 23 | 25 | 27 | 29 | 31 | 33 | 35 | 37 | 39 | 41 | 43 | 44 | 46 |
| chip | 5 | 9 | 13 | 17 | 20 | 23 | 25 | 27 | 29 | 31 | 33 | 35 | 37 | 39 | 41 | 42 | 43 | 45 | 46 |

That is up to 2 steps (1.5 dB) at levels 4–15. The LFO's speed fit (`lfoHz()`) is within about 1 % over most of its
range and 5–7 % at speeds 1–2 and 65–68, where the measured curve is irregular. Both are the same licensing question.

### 2.3 The OL 0 operator a +KLS side lifts (M1's rest)

The chip adds keyboard scaling before its 127 ceiling, so a +curve can lift an operator at OL 0 into audibility — a
trick some patches use for brightness at the ends of the keyboard. FMVibe's imported operator takes no velocity slot
at OL 0, and its Output Level is 0, so its gain is the chip's floor (about -95 dB) and the scaling's lift is a
multiplier on that: it stays inaudible. The chip's own velocity lift at OL 0 is therefore not taken up either.

### 2.4 The algorithm 4 and 6 loop strength (M6)

The chip's loops (D→F, E→F) are feedback around several operators, whose strength the reverse engineering leaves
uncertain: a quarter of a lone operator's, averaged, under one reading, or full strength into OP6 under another.
`kLoopFeedback` in `dx7.cpp` is 0.25 and the route is not averaged; it needs an A/B against a recording or Dexed.

### 2.5 The L4 hold (H3)

`RateEnvelope::kHoldSeconds` is 2 s: the chip holds L4 until the voice is stolen, which a plugin can't. The length is
a taste decision, one constant.

### 2.6 Small ones

- The name charset: the chip shows 92 as `¥`, 126 as `→` and 127 as `←`; the import keeps printable ASCII and makes
  the rest spaces (and a preset's file name can't hold all of them anyway).
- The global Pitch is ±48 semitones: a Transpose at its end plus a pitch envelope of up to ±48 can clip. Rare.
- A retrigger starts from the level the operator is at, not from silence (L9): audible only in mono with legato.

## 3. The licensing question

Everything left in §2.1 and §2.2 is the chip's **measured** curves. The open decision is whether FMVibe takes them from
an outside source, with its attribution, or keeps its own fits (as it does now). The curves' *shape* is public; the
tables are somebody's measurement.

## 4. How the level domain works now

So the figures above can be followed:

- An imported operator sets its Rate/Level envelope's **Output Level** knob (EnvOut) to its DX7 output level, on the
  chip's scaled level 0-127 (the knob shows 0-99). Its **Amp Mod** knob (EnvAtten) is the dB the LFO turns it down at
  its trough: the import leaves the knob at 0 and puts the DX7's depth on the LFO's slot, which moves the knob, so
  either can be edited. Both are hosts' params.
- The envelope's levels sit on `out = min(127, OLs + KLS)·32 + velocity` (the chip's), so its segment times are the
  chip's. Its gain is the chip's too: `2^(((min(127, OLs+KLS) − 127)·32 + velocity) / 256) · 10^(−EnvAtten/20)`,
  ramped through the keyboard scaling's path. `Out` and route amounts are the operator's at full output level (127),
  so Output Level alone scales what it puts out.
- Velocity is the **velocity source's curve**, a bipolar curve of the DX7's own (`kVelocityHalfSpan` in `dx7.cpp`),
  with each operator's sensitivity a slot on its Output Level: at sensitivity 7 the curve moves the level by the
  chip's units above velocity 100 and down toward its floor below it, and a less sensitive operator's slot is
  shallower. An operator at output level 0 takes no slot, since its Out is nothing (the chip's velocity can lift one;
  §2.3).
- A patch made here has Output Level at its top and Amp Mod at 0, so it plays as before version 19; an earlier
  state's Rate/Level operators load that way too, but a positive keyboard scaling no longer lifts one past the top
  (the chip caps its level there).

## 5. Verification

The engine's own tests check the laws that are settled (a decay's time, the release from a level, velocity, the
tremolo's depths, the detune law, the keyboard scaling's ceiling); what §2.1–2.2 needs is the chip's numbers, not a
harness. A **test-only reference renderer** — the chip's voice at 44.1 kHz in 64-sample steps, magnitudes compared per
frame — would let the rest be measured rather than listened to, and is worth building when the curves are decided.

## 6. Importer experience left

- **Category**: guessed from the voice's name, else from the carriers' envelopes (no sustain: Pluck; slow attack: Pad;
  else Lead or Keys). Not done: every import lands in the Import folder unsorted.
- **File limits**: refuse files over 1 MB and read at most 1024 voices. Today up to 16 MB and no cap.
- **Names**: repeated spaces collapsed. Today they are kept.
- **Re-importing a bank**: the decision was a new folder each time; what shipped asks before overwriting the old one.
- **Bend range and the "experimental" label**: undecided.
