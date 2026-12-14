#pragma once

#include "effects.h"
#include "envelope.h"
#include "filter.h"
#include "noise.h"
#include "oversampler.h"
#include "params.h"
#include "sequencer.h"
#include "tuning.h"
#include "tuningfile.h"
#include "wavetable.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <span>
#include <vector>

namespace fmvibe {

// What `make()` gave for the inputs it was last called with, made again only when they change, bit for bit: for
// settings a voice works out from its params each block, whose exp, pow and tan calls cost more than looking.
template <class T, size_t N>
class Memo {
public:
    template <class Make>
    const T &get(const std::array<double, N> &inputs, const Make &make) {
        if (std::memcmp(inputs.data(), inputs_.data(), sizeof inputs) != 0) {
            inputs_ = inputs;
            value_ = make();
        }
        return value_;
    }
    const T &last() const { return value_; } // what the last get() gave

private:
    std::array<double, N> inputs_ = [] { // none yet: params hold numbers, so the first get() makes it
        std::array<double, N> none;
        none.fill(std::numeric_limits<double>::quiet_NaN());
        return none;
    }();
    T value_{};
};

// Identifies a note the way the host sent it, so the plugin can report its end.
struct NoteRef {
    int32_t noteId;
    int16_t port;
    int16_t channel;
    int16_t key;

    bool operator==(const NoteRef &) const = default;
};

// An LFO's output (-1..1) at `phase` (0..1), before any unipolar shift. Random holds `held`
// (see randomGlide() for its smoothing); Custom needs its points, see shapeValue().
double lfoValue(LfoShape shape, double phase, double held);
// The Random shape at `phase` of a cycle that goes from `from` (the last cycle's value) to `to`:
// it glides for `smooth` (0..1) of the cycle, easing in and out, then holds.
double randomGlide(double from, double to, double phase, double smooth);
// The Random shape's next value after `last`: a step of up to 0.1 x 20^chaos either way,
// folded back into -1..1, so at full chaos (a step of up to 2) it lands anywhere.
double randomStep(double last, double chaos, uint32_t &rng);

// What the editor animates: the most recently started voice that is still sounding.
// The output meter: how fast its peaks fall, in dB a second, and how long its clip light stays on after the output
// went past full scale, in seconds.
constexpr double kMeterFallDb = 24.0;
constexpr double kClipHold = 1.5;
// The scope: an operator's output over up to kScopeMaxCycles of its cycles, kScopeBinsPerCycle points each.
constexpr int kScopeBinsPerCycle = 256;
constexpr int kScopeMaxCycles = 4;
constexpr int kScopeBins = kScopeBinsPerCycle * kScopeMaxCycles;
// A span of cycles that lasts longer than this, in seconds, shows as it fills, up to a cursor.
constexpr double kScopeSlowSpan = 0.2;
// The header's output scope: the output (the mean of its two sides, after Volume) over kOutScopePeriods periods of
// the newest note's pitch (what the effects' key tracking follows), kOutScopeBins points across. Its spans follow one
// another at that pitch, so whatever the wave, a sound that repeats with the note stands still; a new note starts
// them over. A high note's span holds a whole multiple of kOutScopePeriods, lasting at least kOutScopeMinSpan seconds.
constexpr int kOutScopeBins = 128;
constexpr int kOutScopePeriods = 2;
constexpr double kOutScopeMinSpan = 0.0005;
constexpr int kOutScopeTaps = 16; // the samples each point is interpolated from (see Synth::OutScopeCapture)
// A scope whose whole spans come further apart than this, in seconds (a low note's), shows each span blending into
// the next over the time between them, rather than one span at a time: it moves at every snapshot the editor takes,
// a span behind. Spans that come quicker show as they are.
constexpr double kScopeBlendSpan = 0.015;

struct Telemetry {
    std::array<float, kModulatedCount> modOffset{}; // LFO/envelope modulation, in plain units
    // What each slot (source * kSlots + slot) adds to its target in the newest voice, as a share of the target's
    // range (what its depth bar shows); 0 for the slots no voice runs: the macros' and the mod wheel's, which the
    // editor works out itself.
    std::array<float, kAllSources * kSlots> slotOffset{};
    std::array<float, kMaxSources> sources{};      // LFO outputs (-1..1), envelope, MIDI and Follower levels (0..1)
    // Where modulation takes each macro's knob, against its set value (with the host's modulation for every voice):
    // the newest voice's, or with none what every voice shares (the macros' and the mod wheel's slots on it).
    std::array<float, kMacros> macroOffset{};
    std::array<float, kMaxSources> lfoPhases{};    // 0..1
    std::array<float, kMaxSources> lfoRates{};     // cycles per second, to move the phases on between snapshots
    std::array<float, kMaxSources> lfoFrom{};      // a Random LFO's glide this cycle: the value it leaves,
    std::array<float, kMaxSources> lfoTo{};        // and the one it heads for (-1..1, before Unipolar)
    // A Curve in Sustain let go: whether it has left its loop (a bit a place), going on to its curve's end and staying
    // there, and what it adds to its curve meanwhile (-2..2, before Unipolar), fading out as it goes (see Synth::Lfo).
    uint32_t lfoLeft = 0;
    std::array<float, kMaxSources> lfoOffsets{};
    float notePitch = 0.0f;                     // its pitch, what the note source follows: semitones, 69 is A4
    float noteVelocity = 0.0f;                  // its velocity, what the velocity source follows: 0..1
    // Where the pitch bend stands, -1..1: what the pitch bend source puts out (the MIDI bend, the Pitch Bend param
    // with the host's modulation, and in the newest voice its own and its MPE channel's; with no voice, the MIDI bend
    // and the param with the host's modulation for every voice). And the Pitch Bend param as set, which that includes:
    // the bend wheel shows the param as the editor has it, with the rest on top.
    float bend = 0.0f;
    float bendSet = 0.0f;
    float fxPitch = 60.0f; // what the effects' key tracking follows: that pitch, kept once the voice has ended
    float age = 0.0f;                           // seconds since the audio thread took this snapshot
    std::array<float, kOps> opLevels{};         // operator envelope (the editor scales it by the Out)
    std::array<float, kOps> opEnvLevels{};      // operator envelope alone (0..1)
    // Where each operator's and mod envelope is, see Envelope::position(); -1 idle (or not an envelope).
    std::array<float, kOps> opEnvPos{};
    // Where an operator's drawn envelope is along its shape, 0..1 (see DrawnEnvelope::phase()); -1 while it plays its
    // AHDSR or none.
    std::array<float, kOps> opEnvPhase{};
    std::array<float, kMaxSources> envPos{};
    std::array<std::array<float, kMcBands>, kFxSlots> fxReduction{}; // compressor gain reduction, dB
    // Three-band dynamics' bands: their detectors' levels (1 is full scale) and their gains (dB), see
    // Effects::bandLevel().
    std::array<std::array<float, kMcBands>, kFxSlots> fxBandLevel{};
    std::array<std::array<float, kMcBands>, kFxSlots> fxBandGain{};
    // Parametric EQs', filters' and phase dispersers' output, see Effects::spectrum().
    std::array<Spectrum, kFxSlots> fxSpectrum{};
    std::array<Spectrum, kFilters> filterSpectrum{}; // each voice filter's output, all voices together
    std::array<float, kFxSlots> fxPhases{}; // phasers' and flangers' sweeps, see Effects::sweepPhase()
    std::array<float, kFxPorts> fxPortLevels{}; // how loud each port of the effects graph is, see Effects::portLevel()
    std::array<float, 2> outPeak{}; // the output's peak level per side (1 is full scale), falling kMeterFallDb a second
    float clipHold = 0.0f;          // seconds the clip light stays on, since the output last went past full scale
    int voices = 0;
    // With no voice left, whether the last one's modulation of the effects runs on through their tail (see
    // Synth::render()): modOffset and slotOffset then hold what it adds to the effects' params and Volume.
    bool fxTail = false;
    uint32_t fxTailLfos = 0; // and the LFOs it runs (a bit a place), whose lfoPhases, lfoRates, lfoFrom and lfoTo are its
    float tempo = 120.0f; // host tempo, for showing synced times
    std::array<uint32_t, 4> keys{}; // keys held down, one bit per MIDI key (key 0 is bit 0 of keys[0])
    // The scope's operator in that voice (see Synth::setScope()): its output (unison copies together, as other
    // operators hear it) at evenly spaced points of its phase, the first scopeBins of them; 0 while nothing is
    // captured. A slow operator's span shows while it fills: scopeCursor is how far (0..1), -1 for a whole span.
    std::array<float, kScopeBins> scope{};
    int scopeBins = 0;
    float scopeCursor = -1.0f;
    // The output scope's last whole span (see kOutScopeBins), as the output's level: all 0 while the synth doesn't
    // analyze (see Synth::setAnalyzing()).
    std::array<float, kOutScopeBins> outScope{};
    // Where the sequencer plays, in its pattern's steps, and which pattern; -1 while it doesn't (see Sequencer).
    float seqPosition = -1.0f;
    int seqPattern = 0;
    bool seqPreview = false; // the Play button plays the pattern (see Synth::setSeqPreview())
    std::array<uint32_t, 4> seqKeys{}; // the pitches the notes the sequencer holds on are written at, as `keys` has keys
    // What the sequencer's mod wheel curve adds to the Mod Wheel param as it plays, 0 while it doesn't: the mod wheel
    // shows the param as the editor has it with this on top. (What its bend curve adds is in `bend`.)
    float seqWheel = 0.0f;
    // How far the sequencer's macro curves, which take the place of the knobs as they play, move each macro's knob from
    // where it is set, either way; 0 while they don't. `macroOffset` goes on from there.
    std::array<float, kMacros> seqMacro{};
    // Where modulation takes the sequencer's Swing, Gate, Velocity and Humanize and the pattern picked (see
    // isSeqFeel()) from where they are set, in plain units: what the sequencer plays them at.
    std::array<float, kSeqFeelCount> seqFeel{};

    bool keyDown(int key) const { return key >= 0 && key < 128 && (keys[key / 32] >> (key % 32) & 1u) != 0; }
};

// Six-operator FM voices with a full modulation matrix and per-operator
// unison, three per-voice stereo filters the operators can be routed through, and
// up to kMaxSources per-voice LFOs and mod envelopes, and the note source, whose slots can target any
// continuous param.
// The voices' sum runs through the effects. Knows nothing about CLAP: the plugin feeds it notes and param values and
// renders between events. Audio thread only, apart from construction and prepare().
class Synth {
public:
    Synth();

    // Allocates `capacity` voices that run at `oversampling` (1, 2, 4 or 8)
    // times the host rate, the notes playing ending (reported in the next block, as reset() reports them). Main
    // thread, while the plugin is inactive.
    void prepare(double sampleRate, int capacity, int oversampling = 1);
    // The oversampling factor the voices run at for `oversampling`: 1, 2, 4 or 8.
    static int voiceFactor(int oversampling) {
        return oversampling >= 8 ? 8 : oversampling >= 4 ? 4 : oversampling >= 2 ? 2 : 1;
    }
    // Whether the voices allocated are fit to play on as they are after prepare() with these: at the same rate and
    // oversampling, and as many of them or more. A restart that finds them so (one for a new latency, say) leaves
    // them, the notes, the sequencer and the effects as they are, rather than prepare() again.
    bool fits(double sampleRate, int capacity, int oversampling) const {
        return !voices_.empty() && sampleRate == sampleRate_ && voiceFactor(oversampling) == oversampling_ &&
               std::clamp(capacity, 1, kMaxVoices) <= capacity_;
    }
    // The number the notes count on from, which each note draws its randomness from (its noise, its random phases,
    // Random LFOs and unison): synths given different ones don't play the same noise. Before the first note.
    void seedNotes(uint32_t seed) { noteCounter_ = seed; }
    void reset();
    int capacity() const { return capacity_; }
    int oversampling() const { return oversampling_; }
    // How many of the allocated voices may sound at once. Lowered, it takes effect at once: the voices past it fade
    // out as stolen ones do.
    void setVoiceLimit(int limit);
    // Mono plays one voice that moves from note to note; legato keeps its envelopes
    // running between overlapping notes (in poly, a new note joins the envelopes of the
    // newest key held; see noteOn()). Glide happens on every note with glideAlways,
    // otherwise only between overlapping ones; its time is a param.
    void setPlayMode(bool mono, bool legato, bool glideAlways) {
        mono_ = mono;
        legato_ = legato;
        glideAlways_ = glideAlways;
    }

    void noteOn(const NoteRef &note, double velocity);
    // -1 in any field of `match` is a wildcard, as in CLAP note events.
    void noteOff(const NoteRef &match);
    void choke(const NoteRef &match);
    void noteExpression(const NoteRef &match, int32_t expression, double value);
    // Host modulation: an offset in plain units on param `index`, for every voice
    // when `match` is all wildcards, otherwise for the matching voices only. Only params flagged modulatable take
    // it, and those after the voices' (the effects, the macros, the note source's and the mod wheel's) only for
    // every voice.
    void paramMod(int index, const NoteRef &match, double amount);
    // MIDI that isn't notes, on `channel` (0..15). With MPE on (see setMpe()), what comes on a member channel (1..15)
    // is the note's there alone: its pitch bend (-1..1 of the MPE bend range), its channel pressure and its CC 74
    // (slide), each kept for the channel, so a note that starts there later starts from them. Otherwise, a pitch bend
    // (-1..1, scaled by the Bend Range param) bends every voice, a controller's value is what the Midi sources follow
    // and the channel's pressure what they fall back on while a note has none of its own (see SourceType).
    // Polyphonic aftertouch is the pressure of the voices playing `match`, as CLAP's pressure expression is.
    // Three controllers act on notes too (and are still followed like the others): CC 64, the sustain pedal (see
    // setPedal()), CC 120, All Sound Off (see allSoundOff()) and CC 123, All Notes Off (see allNotesOff()).
    void pitchBend(int channel, double amount);
    void controlChange(int channel, int controller, double value);
    void channelPressure(int channel, double value);
    void polyPressure(const NoteRef &match, double value) {
        noteExpression(match, CLAP_NOTE_EXPRESSION_PRESSURE, value);
    }
    // MPE over MIDI (MIDI Polyphonic Expression), a setting of the instance rather than of the patch (see Settings in
    // state.h): while on, channel 1 is the master channel, whose bend, controllers and pressure apply to every voice,
    // and channels 2 to 16 each carry a note of their own, whose pitch bend (across `bendRange` semitones), channel
    // pressure and CC 74 are that note's alone (see pitchBend()). Off, every channel's apply to every voice, and the
    // member channels' bends are forgotten. CLAP's note expressions are per note either way.
    void setMpe(bool on, double bendRange);
    // A tuning other than 12-TET (MTS-ESP's, through the plugins; see tuning.h), or none. A voice plays its key as far
    // off 12-TET as the tuning says (Tuning::retune()), asked again every block while `continuous` (a held note
    // following the tuning as it changes) and else once as its note starts; its glide, bend and Pitch go on top. A note
    // on a key the tuning leaves unmapped plays nothing, its end reported at once, though in Key and Latch the
    // sequencer still takes the key. The tuning is asked with the note's channel (the first for the sequencer's and the
    // editor's own notes, and a host's on none), but every note for none with MPE on (its channels carry notes, not
    // tunings): never with and without one at once, which MTS-ESP's client takes amiss. Set while not rendering.
    // The patch's own tuning (see TuningParam) plays under the same rules, between them: a tuning that overrides
    // (an MTS-ESP master, Tuning::overrides()) plays over it, and it over one that doesn't (MTS SysEx); with neither
    // tuning set nor one in the patch, 12-TET.
    void setTuning(Tuning *tuning, bool continuous) {
        tuning_ = tuning;
        tuneContinuous_ = continuous;
    }
    // The patch's own tuning worked out from `params` at once, for the notes that start before the next render(): the
    // plugins call it as they take a block's params and as a host's event in the block moves a tuning param, so a note
    // in the same block as the change plays in the tuning it brings. render() works it out as its params change too,
    // unless this did since the last render().
    void retunePatch(const ParamValues &params) {
        tuningTable(params, patchTuning_);
        patchTuningRead_ = patchTuningFresh_ = true;
    }
    // The sustain pedal on `channel`: while it is down, a key let go leaves its note sounding as if still held, until
    // the pedal comes up. In mono, a key let go still hands the voice back to an earlier key held down, as without the
    // pedal; with none down, the pedal holds the note. A note the pedal holds counts as held for legato and glide:
    // a new note glides from it, a mono one carries on its envelopes, and in poly legato one joins it. A key struck
    // again while the pedal holds its note lets that note go into its release. Which notes a channel's pedal reaches
    // is as for All Notes Off below.
    void setPedal(int channel, bool down);
    // MIDI's panic messages, from `channel`: every note, or with MPE on, a member channel's own. All Notes Off lets
    // them go as their keys coming up would (the pedal, if down, holding them still, as MIDI has it); All Sound Off
    // ends them at once, fading out as a stolen voice does, and, for every note, has the effects' tails go too.
    void allNotesOff(int channel);
    void allSoundOff(int channel);
    // A patch replaced under what plays (a preset loaded, Init): All Sound Off for every note, unless nothing sounds or
    // holds a note, so a note played right after doesn't wait on the effects' flush.
    void silence();
    // Host tempo in BPM, for synced LFOs and delay times.
    void setTempo(double bpm) {
        if (std::isfinite(bpm) && bpm > 0.0)
            hostTempo_ = std::clamp(bpm, 10.0, 999.0);
        tempo_ = ownTempo_ > 0.0 ? ownTempo_ : hostTempo_;
    }
    // A tempo of the synth's own, in BPM, played in place of the host's (the title bar's tempo with its H off); 0
    // follows the host's again. The host's transport then counts beats from its seconds at this tempo.
    void setOwnTempo(double bpm) {
        const double own = std::isfinite(bpm) && bpm > 0.0 ? std::clamp(bpm, 10.0, 999.0) : 0.0;
        if (own == ownTempo_)
            return;
        ownTempo_ = own;
        tempo_ = ownTempo_ > 0.0 ? ownTempo_ : hostTempo_;
        if (ownTempo_ > 0.0)
            songBeats_ = songSeconds_ * ownTempo_ / 60.0;
    }
    // The tempo played, the synth's own or else the host's, and the host's alone.
    double tempo() const { return tempo_; }
    double hostTempo() const { return hostTempo_; }
    // The host's transport as the next render() starts: whether it plays, and where, in beats (quarter notes) and in
    // seconds from the song's start. Anchored LFOs stand where that puts them (see SourceParam); render() moves the
    // position on through its frames while the transport plays, so a block split by events keeps it. Without a call,
    // or while stopped, they run on as free ones. A position that isn't a number counts as stopped. At a tempo of its
    // own (see setOwnTempo()), the synth counts the beats from the seconds.
    void setTransport(bool playing, double beats, double seconds) {
        playing_ = playing && std::isfinite(beats) && std::isfinite(seconds);
        if (playing_) {
            songBeats_ = ownTempo_ > 0.0 ? seconds * ownTempo_ / 60.0 : beats;
            songSeconds_ = seconds;
        }
    }

    // `sameParams`: the caller vouches that `params` are what the last render() had, but for those it named to
    // paramChanged() since, so what follows from them alone (see sharedStale_) isn't worked out again, or only for
    // those; the host's modulation since is taken in any case.
    void render(float *left, float *right, uint32_t frames, const ParamValues &params, bool sameParams = false);
    // Param `index` changed since the last render(), which is told sameParams: what render() works out from the
    // params is worked out again for that param alone, where that is all it touches (see changesShared()).
    void paramChanged(int index) {
        if (isSeqParam(index) && !isSeqFeel(index)) // those feedSeqFeel() reads every stretch
            seqStale_ = true;
        if (sharedStale_ || index < 0 || index >= kParamCount)
            return;
        if (changedCount_ < kMaxChanged)
            changed_[changedCount_++] = index;
        else
            sharedStale_ = true; // past what a few events ask: all of it, once
    }

    // Whether a voice still plays `note`'s key. A host without note ids keeps one voice per key, so a key struck again
    // keeps it alive; with note ids, an overlapping note on the same key is a voice of its own.
    bool isActive(const NoteRef &note) const;
    int activeVoiceCount() const;
    // Whether the sequencer may start notes of its own (see Sequencer::wantsProcessing()), or holds some on.
    bool sequencerAwake() const { return seq_.wantsProcessing() || seq_.sounding(); }
    // The editor's Play button (see Sequencer::preview()): the sequencer plays its pattern whatever Play says, from its
    // loop's start or the pattern's step `from`, the keys playing notes meanwhile. The telemetry's seqPreview says
    // whether it does.
    void setSeqPreview(bool on, double from = -1.0) { seq_.preview(on, from); }
    // Whether the sequencer's curves take the pitch bend, the mod wheel or a macro's knob anywhere now.
    bool seqCurvesApplied() const { return seqBend_ != 0.0 || seqWheel_ != 0.0 || seqMacroHeld_ != 0; }
    // Whether a key or a sustain pedal holds a note whose end only a later event can bring: a key down (the sequencer's
    // taken keys too) or a note the pedal holds. Not the sequencer's own notes, nor those the editor plays to be heard,
    // nor notes in their release. Audio thread.
    bool holdsKeys() const;
    // The DC blocker on the voices' sum going into the effects, a channel each: pulses off 50 %, a Ring route at
    // unison, feedback and Exp FM all put out DC, which would bias the effects' detectors and drive, build up in
    // their feedback and take headroom at the output. (The effects that make DC of their own, the shapers and the
    // amp, block it themselves.) A Butterworth high-pass of two poles at 5 Hz (-0.02 dB at 20 Hz): what it holds
    // of a note is about (5 Hz / its pitch) squared of its level, so a note cut short (a choke, modulation taking it
    // away) leaves next to nothing ringing on, where one pole would leave 5 Hz / its pitch; a note with DC leaves its
    // DC, falling away about 190 dB a second. A block of silence clears it (see renderSpan()), so silence stays
    // silence: a choke or the last note's end is silence at once. But not while an effect hears it (see
    // Effects::hearsEffect()), however far below hearing what it holds. Cut off where it stood, its tail stepped, and
    // an upward compressor, which lifts what is quiet (a three-band dynamics by up to its Range, its band's Gain and
    // its Output, 72 dB, and Volume 12 more), brought the step up as a click. Left to ring out, its slow swing came up
    // through a Stack shaper behind such a compressor as thumps, the Stack's eight stages bringing up more of it as
    // their compressors let go of the note. So its tail drains: it fades out along a Gaussian kDcDrain wide, about as
    // long as it takes to fall by itself (by e in 45 ms), which keeps its sound as low and ends it before a Stack lets
    // go, as long as it starts as the note's sound ends (an envelope's decay ending exactly at a sustain of 0, so a
    // held voice falls silent too); then it is cleared once under kDcFloor, the effects running and the host
    // processing until then (see effectsRinging()).
    static constexpr double kDcDrain = 0.025; // s: 240 dB down in 131 ms (much wider, a Stack brings its end up)
    static constexpr double kDcFloor = 1e-30; // -600 dB: under what any chain of effects brings up
    struct DcBlocker {
        double z1 = 0.0, z2 = 0.0;
        double drain = 0.0; // what its state is taken down by in the next sample of a drain, 0 before its first
        float run(float x, const std::array<double, 5> &k) { // b0, b1, b2, a1, a2
            const double y = k[0] * x + z1;
            z1 = k[1] * x - k[3] * y + z2;
            z2 = k[2] * x - k[4] * y;
            return static_cast<float>(y);
        }
        // A sample of silence, draining: its tail, its state taken down along the Gaussian, by `drains[0]` in the
        // first sample and by `drains[1]` times as much in each one after.
        float drainRun(const std::array<double, 5> &k, const std::array<double, 2> &drains) {
            const float y = run(0.0f, k);
            drain = drain > 0.0 ? drain * drains[1] : drains[0];
            z1 *= drain;
            z2 *= drain;
            return y;
        }
        // Whether what it holds, and so what it would put out of silence, is down at kDcFloor; or isn't a number or is
        // infinite, which no drain takes away, so that a block of silence clears it.
        bool rungOut() const {
            return !std::isfinite(z1) || !std::isfinite(z2) || (std::abs(z1) < kDcFloor && std::abs(z2) < kDcFloor);
        }
    };
    // Effects still sounding after the voices ended (delay echoes), or the DC blocker's tail still going into them.
    bool effectsRinging() const {
        return effects_->ringing() ||
               (effects_->hearsEffect() && (!dcBlockers_[0].rungOut() || !dcBlockers_[1].rungOut()));
    }
    // Where a Follower has as good as fallen to nothing: -80 dB (see followersFalling(); the editor's traces stop there).
    static constexpr double kFollowFloor = 1e-4;
    // Whether a Follower on the Master input is still falling after the last sound: asleep, it would stand where it was
    // and the next note would start from there.
    bool followersFalling() const {
        return std::any_of(masterFollowers_.begin(), masterFollowers_.end(),
                           [](const Follower &f) { return f.out > kFollowFloor; });
    }
    // Whether the voice filters, parametric EQs and filter effects measure their output for the editor, as do the effects
    // graph's ports, and the output scope captures the output (see kOutScopeBins). Switched off, the scope forgets what it took.
    void setAnalyzing(bool on) {
        if (analyzing_ && !on)
            outScope_ = {};
        analyzing_ = on;
        effects_->setAnalyzing(on);
    }
    void telemetry(Telemetry &out) const;
    // Which operator's output the telemetry's scope captures from the newest voice (-1: none, and nothing is
    // done), over how many of its cycles (1 to kScopeMaxCycles).
    void setScope(int op, int cycles);

    // Notes whose voice went silent since the last clearEndedNotes().
    std::span<const NoteRef> endedNotes() const { return ended_; }
    void clearEndedNotes() { ended_.clear(); }

private:
    // What render() does for each stretch between the sequencer's notes.
    void renderSpan(float *left, float *right, uint32_t frames, const ParamValues &params, bool sameParams);
    void applySeqEvent(const SeqEvent &e);
    void applySeqEvents(int count);
    // The bent notes' bends over the stretch the sequencer planned last (see Sequencer::bends()), `covered` frames: those
    // of the voices playing them now, and those of the notes it starts as they start (see applySeqEvent()).
    void applySeqBends(uint32_t covered);
    uint32_t seqCovered_ = 0;  // the frames the stretch planned last covers
    uint32_t seqPlanFrame_ = 0; // and where an event applied now starts in it
    // The host's notes the sequencer took as keys (in Key and Latch), which no voice plays: they end as their keys come
    // up, or a reset, choke or All Sound Off ends them. Whether any matched `match`; `report` reports their ends.
    bool releaseKeys(const NoteRef &match);
    void stopLatch();
    Sequencer seq_;
    // Hands the sequencer Swing, Gate, Velocity and Humanize as modulation takes them now, keeping how far it took
    // them for the editor (seqFeel_).
    void feedSeqFeel(const ParamValues &params);
    std::array<double, kSeqFeelCount> seqFeel_{};
    // Whether a sequencer param changed since the last render() (see paramChanged()), so it reads its pattern again.
    bool seqStale_ = true;
    std::array<SeqEvent, Sequencer::kMaxEvents> seqEvents_{};
    std::array<NoteRef, 64> keysTaken_{};
    int keysTakenCount_ = 0;

    // An operator's unison copies: each one's phase increment, and apart from those, which follow its pitch, their
    // stereo gains, which follow only the spread, the number of copies and how they spread (see unison.h and
    // renderBlock()). Each copy's weight in the mono sum other operators hear goes beside them, in the voice.
    struct UnisonIncs {
        std::array<double, kMaxUnison> inc;
    };
    struct UnisonGains {
        std::array<double, kMaxUnison> gainL, gainR;
    };
    // The copies' gains: each at its place (-1..1) across `spread`, equal-power, and its weight.
    static UnisonGains copyGains(int copies, const std::array<double, kMaxUnison> &pan,
                                 const std::array<double, kMaxUnison> &weight, double spread, double monoGain);

    struct Operator {
        std::array<double, kMaxUnison> phases{}; // in cycles, one per unison copy
        double out = 0.0;     // latest mono output sample (what other operators hear)
        double prevOut = 0.0; // the one before, for feedback smoothing
        std::array<double, kMaxUnison> incNow{}; // the copies' phase increments, moving to each block's
        int incCopies = 0;     // how many copies incNow holds
        bool incKnown = false; // incNow holds the last block's, not stale: false for a new note and after being off
        Envelope env;
        Memo<EnvRates, 8> rates; // its envelope's, from its params
        Memo<UnisonIncs, 4> unisonIncs;   // its copies' increments, from its pitch, detune, copies and modes
        Memo<UnisonGains, 4> unisonGains; // and their gains, from its spread, copies, modes and blend
        std::array<NoiseColor::State, 2> noise{}; // the Noise wave's color filters: middle and sides
        // Hard sync: each copy's master, a cycle of the note (as detuned as the copy), restarts the copy at the phase
        // the note started it at. A restart's step, and the bend in its slope, are smoothed over the samples either
        // side of it (polyBLEP and polyBLAMP): the one after's share waits in `syncCarry`.
        std::array<double, kMaxUnison> startPhases{}; // where the note started each copy
        std::array<double, kMaxUnison> syncPhases{};  // the masters', in cycles
        std::array<double, kMaxUnison> syncIncNow{};  // and their increments, moving to each block's
        std::array<double, kMaxUnison> syncCarry{};   // what the next sample adds, per copy
        bool syncOn = false;  // syncing: the masters run
        bool syncKnown = false; // syncIncNow holds the last block's
        int syncCopies = 0;     // for how many copies
        bool carrying = false;  // some copy's syncCarry isn't 0 yet
        // The warp it plays (see warp.h) and its amount, which goes to 0 before the warp changes to another one.
        OpWarp warp = OpWarp::Off;
        double warpNow = 0.0;
        // Its Custom wave's overtones' share as it plays (see OpParam::Overtones), moving to each block's: 1, the wave
        // as drawn, for every other wave.
        double overtonesNow = 1.0;
    };

    struct Lfo {
        double phase = 0.0;
        double hz = 0.0;   // the rate it last ran at
        double held = 0.0; // the Random shape's value for this cycle
        double from = 0.0; // and for the last one, which it glides from
        bool restart = false; // a note (re)started it: its next block moves it to its Phase
        // A Curve in Sustain (see lfoSustain()): its key has gone up (or the pedal), so it leaves its loop; and it has,
        // its phase going on to the curve's end (left implies Sustain, as of its last block), as its CurveRelease says.
        bool letGo = false;
        bool left = false;
    };
    // How a Curve in Sustain that has left its loop goes on (see Lfo::left): what it put out as it left, less the curve
    // where it went on from, carried on top of the curve so it goes on from the level it was at, fading out along the
    // curve from `fadeFrom` to `fadeTo`, or, where the loop ends at the curve's end (the two the same), over
    // kCurveGlide, `glide` the share of it left then. Kept apart from the Lfo, at a voice's end, so the fields its
    // samples read stay as close together as they were.
    struct CurveRelease {
        double offset = 0.0;
        double fadeFrom = 0.0;
        double fadeTo = 0.0;
        double glide = 0.0;
    };

    // A Follower source in a voice (see SourceType::Follower): what it puts out, 0..1, and what the voice's samples at
    // its input came to since the sources last ran, at the voice's own rate; and its Low Cut's high-pass, a channel each.
    // (One on the Master input is the synth's, at the host's rate: see masterFollowers_.)
    struct Follower {
        double out = 0.0;
        double peak = 0.0;  // the loudest sample
        double sumSq = 0.0; // and their squares summed (a stereo one's channels averaged)
        uint32_t frames = 0;
        std::array<std::array<double, 2>, 2> cut{}; // [channel][the SVF's two states]
    };

    // One LFO/envelope slot's contribution to a param, in plain units.
    struct SlotMod {
        int index;
        double offset;
        int slot = -1; // whose: source * kSlots + slot
        // Only for what the editor shows: an operator's slot that moves its target every sample (see AudioKind), as of
        // the last control block on average. The params leave it out.
        bool shown = false;
    };

    // An operator's pitch apart from the note's: its ratio and its Pitch and Detune as a factor, or, fixed, its
    // frequency with them (see renderBlock()). From its Fixed, Ratio, Freq, Mult, Pitch and Detune.
    struct OpTune {
        bool fixed = false;
        double ratio = 1.0, transpose = 1.0;
        double hz = 0.0;
    };
    static OpTune opTuneOf(const std::array<double, 6> &in);
    // An equal-power pan's cosine and sine, from where it stands.
    struct PanTurn {
        double cos = 1.0, sin = 0.0;
    };
    static PanTurn panTurnOf(double pan);

    // What renderBlock() ramps sample by sample toward each block's values.
    struct Levels {
        std::array<double, kOps> out{};
        std::array<double, kOps> panL{}; // an operator's Pan as left and right gains, on all it puts out but its FM
        std::array<double, kOps> panR{};
        std::array<std::array<double, kFilters>, kOps> send{};
        std::array<std::array<double, kOps>, kOps> index{};        // [from][to], phase offset in cycles per unit of output
        std::array<std::array<double, kOps>, kFilters> filterIndex{}; // [filter][to]
        std::array<std::array<double, kFilters>, kFilters> link{};  // [from][to]
        std::array<double, kFilters> filterOut{};
        std::array<double, kFilters> filterMix{}; // how much of what a filter puts out is the filter, the rest its input
        std::array<std::array<double, kShapers>, kOps> shaperSend{};      // [op][shaper]
        std::array<std::array<double, kOps>, kShapers> shaperIndex{};     // [shaper][to], like index
        std::array<std::array<double, kFilters>, kShapers> shaperLink{};  // [shaper][filter]
        std::array<std::array<double, kShapers>, kFilters> filterShaper{}; // [filter][shaper]
        std::array<std::array<double, kShapers>, kShapers> shaperShaper{}; // [from][to], from == to into itself
        std::array<double, kShapers> shaperDirect{}; // straight to the output
        std::array<double, kShapers> shaperDrive{};  // gains
        std::array<double, kShapers> shaperOutput{};
        std::array<double, kShapers> shaperMix{};
        std::array<double, kOps> phase{}; // how far its Phase has moved its wave this block, in cycles
    };

    struct Voice {
        bool active = false;
        bool released = false;
        bool sustained = false; // its key is up, but a sustain pedal holds it (see setPedal()); not released
        bool fading = false;    // stolen: fades out over a few milliseconds, then ends; its note has ended
        // Released, and its sound is over, but a mod envelope still releases: it runs its modulation only.
        bool silent = false;
        // Released, and its operators have faded: what the shapers get from the filters and the shapers, and the
        // filters from themselves and later filters, ramps away, so no loop of filters and shapers feeding each other
        // (or one feeding itself) can ring on for ever.
        bool tail = false;
        double fade = 1.0;
        bool fresh = false;     // just started: operator phases are set in its first block
        bool keepLfos = false;  // joined a held note in poly legato: its LFOs carry on as copied, taking no first step
        bool keepFollow = false; // and its Curves' Slew from where the held one's stood (see Synth::curveSlew())
        NoteRef note{};
        double velocity = 0.0;
        uint64_t order = 0;     // note-on sequence number, for stealing the oldest
        double peak = 0.0;      // loudest audible envelope, for stealing the quietest
        double tuning = 0.0;    // note expressions
        // The sequencer's bend of its note, in semitones, going to seqTuneTo by seqTuneStep a frame for seqTuneLeft more
        // frames (see Sequencer::bends()).
        double seqTune = 0.0;
        double seqTuneTo = 0.0;
        double seqTuneStep = 0.0;
        uint32_t seqTuneLeft = 0;
        double exprGain = 1.0;
        double exprPan = 0.0;
        double pressure = -1.0; // its note's aftertouch, 0..1, or -1 while none came: the channel's stands in
        double slide = 0.5;     // its note's slide, 0..1, resting in the middle
        bool newRandom = false; // (re)started: its random LFOs take a new value in its next block
        std::array<double, kMaxSources> follow{}; // what Midi sources put out, 0..1, and Curves through their Slew
        double fmScale = 0.0;   // ramped, like the output gains and levels
        Levels levels{};
        double gainL = 0.0;
        double gainR = 0.0;
        uint32_t rng = 1;
        double glide = 0.0;     // current pitch in semitones, sliding toward note.key + retune
        double retune = 0.0;    // how far the tuning puts its key off 12-TET, in semitones (see setTuning())
        double pitch = 0.0;     // what it played at in its last block, bend and tuning included: the note source's
        std::array<Operator, kOps> ops{};
        // Each source place has both, for whichever type it holds.
        std::array<Lfo, kMaxSources> lfos{};
        std::array<Envelope, kMaxSources> modEnvs{};
        std::array<Memo<EnvRates, 8>, kMaxSources> modEnvRates{};
        std::array<Memo<FilterSettings, FilterIn::Count>, kFilters> filterSettings{};
        // Each filter's inputs (see renderBlock()) as they ramp to the block's, the continuous ones over a control
        // block, as the levels do: NaN until its first block, which takes them as they are.
        std::array<FilterInputs, kFilters> filterInputsNow = [] {
            std::array<FilterInputs, kFilters> none;
            for (auto &inputs : none)
                inputs.fill(std::numeric_limits<double>::quiet_NaN());
            return none;
        }();
        // Whether its inputs ramped through the last block, and what it scaled its outputs by where they ended.
        std::array<bool, kFilters> filterRamped{};
        std::array<FilterGains, kFilters> filterGainsLeft{};
        std::array<Memo<ShaperSettings, 7>, kShapers> shaperSettings{};
        std::array<std::array<Filter, 2>, kFilters> filters{}; // [filter][channel]
        // Samples (at the oversampled rate) a filter whose inputs have stopped runs on for, ringing out: a comb's
        // line's length past the last time it put out more than kFilterRingFloor (see renderBlock()).
        std::array<int, kFilters> filterRing{};
        // Samples (at the oversampled rate) a released voice is kept for after a filter last put out more than the
        // voice's quiet floor: a comb's line's length, so the gaps between a plucked comb's pulses don't end it.
        std::array<int, kFilters> filterHeard{};
        std::array<double, kFilters> filterOut{};               // latest mono filter output (what operators hear)
        std::array<std::array<double, 2>, kFilters> filterLast{}; // latest filter output per channel (what shapers and loops hear)
        std::array<std::array<ClipState, 2>, kShapers> shapers{}; // [shaper][channel]
        std::array<double, kShapers> shaperOut{};               // latest mono shaper output (what operators hear)
        std::array<std::array<double, 2>, kShapers> shaperLast{}; // latest shaper output per channel (what shapers hear)
        // Whether a filter's or shaper's state above may hold anything since it last ran: one that stops is cleared
        // once, as it stops, rather than every block it stays off (a Filter and a ClipState are large, see
        // renderBlock()).
        std::array<bool, kFilters> filterHeld{};
        std::array<bool, kShapers> shaperHeld{};
        // Channel 1 of the filters and shapers stood still through a block without stereo spread: it takes channel 0's
        // state before it runs again, rather than carrying on from where it stopped (a comb would ring again).
        bool rightStale = false;
        // The comb lines (see combLine()) that still hold an earlier note's sound: a comb clears them before it first
        // reads them, rather than every note clearing them, comb or not.
        std::array<std::array<bool, 2>, kFilters> combDirty{};
        std::array<double, kMaxSources> sourceValues{};
        // Slot modulation of the latest block. Sources read their own params (rates,
        // times, amounts) with these applied, so LFO 1 can modulate LFO 2's rate
        // one block later. Velocity's and the pitch bend's come after the places', then the note source's on the
        // macros' knobs and what the voice's own knobs make of the macros' and the mod wheel's slots, then those an aux
        // scales per voice, and the note source's others last.
        std::array<SlotMod, kAllSources * kSlots> slotMods{};
        // What each source that runs per voice puts out, 0..1 as a unipolar one would, for the slots it scales as an
        // aux: as of this block for the sources before them and velocity (and on a note's first block, the note
        // source), else the last block's. And each macro's knob as the voice has it: as every voice shares it, or for
        // a macro its sources move (see MacroGraph::voiceMoved), as they took it this block, after the places,
        // velocity and the pitch bend (the slots before that taking the last block's).
        std::array<double, kAllSources> auxOut{};
        int slotModCount = 0;
        std::array<double, kVoiceParamCount> mod{}; // per-voice host modulation
        // The params whose host modulation was set since the note started (to 0 too), each once: the others' is 0.
        std::array<uint16_t, kVoiceParamCount> modded{};
        int moddedCount = 0;
        std::bitset<kVoiceParamCount> modSet;
        // Each operator's copies' weights in the mono sum other operators hear, as its unison gains last worked them
        // out (1 until Blend moves them): beside the operators, which grew slower in renderBlock() as they grew.
        std::array<std::array<double, kMaxUnison>, kOps> copyWeights{};
        // The operators as sources (see OpSourceParam), for those that modulate something: what each has put out so far
        // this block, and over the last block: on average (-1..1), and as a unipolar source puts it out (0..1).
        std::array<double, kOps> opSum{};
        std::array<double, kOps> opMean{};
        std::array<double, kOps> opLevel{};
        std::array<double, kOps> phaseSet{}; // where each operator's Phase has moved its wave to (see turnPhase())
        std::array<CurveRelease, kMaxSources> curveReleases{}; // its LFOs' (see Lfo::left)
        // Its operators' drawn envelopes (see OpParam::EnvMode), which their Envelopes follow while they play one:
        // started and released with them, kept apart from them so the fields the voice's samples read stay together.
        std::array<DrawnEnvelope, kOps> drawn{};
        std::array<RateEnvelope, kOps> rateEnvs{}; // and their Rate/Level envelopes (see RateEnvelope), likewise
        // Its operators' DX7 feedback (see FeedbackMode): how far it is to the next of the DX7's samples, the output at
        // the last of them, and what the feedback hears until the next, the average of the last two. Kept here, past
        // the fields the voices' loop reads for every patch, as only some patches play it.
        struct Dx7Feed {
            double tick = 0.0, last = 0.0, held = 0.0;
        };
        std::array<Dx7Feed, kOps> dx7{};
        // Keyboard level scaling (see keyScaleDb()) and a DX7 operator's output level (see OpParam::EnvOut): each
        // operator's gain as it ramps sample by sample to the block's, and its step; likewise kept apart, and
        // multiplied in only for the operators it scales (renderBlock()).
        std::array<double, kOps> keyNow{}, keyTo{}, keyStep{};
        // Each operator's tune and Pan, and the voice's pan, worked out again only as their params change: their pow,
        // exp2, cos and sin cost every operator every block otherwise. Kept here too, past what the loop reads.
        std::array<Memo<OpTune, 6>, kOps> opTune{};
        std::array<Memo<PanTurn, 1>, kOps> opPan{};
        Memo<PanTurn, 1> pan{};
        // What its Follower sources hear and put out: 2 KB that only some patches use, so past what the loop reads too.
        std::array<Follower, kMaxSources> followers{};
    };

    struct HeldNote {
        NoteRef note;
        double velocity;
    };

    // Sets a voice's host modulation of param `index`, and forgets all of it.
    static void setVoiceMod(Voice &v, int index, double amount);
    static void clearVoiceMods(Voice &v);
    Voice &allocateVoice();
    // The voice to steal at the limit: one already released if possible, then the quietest, then the oldest.
    Voice *stealable();
    // Sounding and still playing its note: not ended, not fading out.
    static bool live(const Voice &v) { return v.active && !v.fading; }
    // A voice playing a bent note of the sequencer's taking up its bend `frame` frames into the stretch planned last.
    void bendVoice(Voice &v, const SeqBend &b, uint32_t frame);
    Voice *newestVoice();
    Voice *voicePlaying(const NoteRef &note);
    bool voiceHas(const NoteRef &note) const;
    void moveVoice(Voice &v, const HeldNote &to, bool retrigger, bool glide);
    void releaseVoice(Voice &v);
    // A voice whose key is let go: the pedal holds it, or it releases.
    void letGo(Voice &v);
    // Whether a sustain pedal holding `v`'s note is down (see setPedal()).
    bool pedalHolds(const Voice &v) const;
    // Releases the voices the pedal held that no pedal down holds any more.
    void releaseUnpedaled();
    // The notes a message on `channel` reaches (see allNotesOff()), as a match: a member channel's with MPE on, else
    // every note.
    NoteRef channelMatch(int channel) const;
    void endVoice(Voice &v);
    void reportEnded(const NoteRef &note);
    // Adds the voice to `left` and `right`, which run at the voices' rate: hostFrames * oversampling_ samples, and
    // while analyzing, what its filters put out to filterTaps_.
    void renderBlock(Voice &v, double *left, double *right, uint32_t hostFrames, const ParamValues &params);
    static double turnPhase(Voice &v, int i, double phase);
    // A synced or warped operator's sample (see renderBlock()): its copies' sum and, with `sides`, their left and
    // right; with `fundamental`, its Custom wave's overtones at op.overtonesNow of their level, which moves on by
    // `overtonesStep`. Kept out of the voices' loop: inside it, MSVC's code made the voices a twenty-fifth slower with one copy
    // when no operator was synced or warped.
    struct OpSample {
        double mono = 0.0, l = 0.0, r = 0.0;
    };
    static OpSample warpedSample(Operator &op, const float *table, double offset, double factor, int copies,
                                 const UnisonGains *gains, const double *weights, bool sides,
                                 const std::array<double, kMaxUnison> &syncIncStep, double warpStep,
                                 const float *fundamental, double overtonesStep);
    // An operator's copies' increments and gains for a block, from its memos, as its Unison Curve, Pan and Blend
    // spread them (see unison.h); and each copy's share of the detune alone, for the sync's masters. Out of
    // renderBlock()'s way, which MSVC compiles the slower the more it holds.
    struct UnisonModes {
        UniCurve curve;
        UniPan pan;
        double blend;
        uint32_t seed; // the note's, which the Random modes draw from
    };
    // Operator `op`'s, from the params `p`, for a voice whose note is the `order`th.
    static UnisonModes unisonModesOf(const double *p, int op, uint64_t order);
    static void unisonCopies(Operator &op, int index, int copies, double inc, double detune, double spread,
                             double monoGain, const UnisonModes &modes, const UnisonIncs *&incs,
                             const UnisonGains *&gains, std::array<double, kMaxUnison> &weights);
    static std::array<double, kMaxUnison> unisonDetunes(int index, int copies, const UnisonModes &modes);
    // Brings the filters' block down to the host rate and measures it.
    void analyzeFilters(uint32_t hostFrames, bool sounding, const ParamValues &params);
    // One-shot, it stops at the end of the cycle instead of starting the next; else it loops `loop`. A Curve that has
    // left its loop (see Lfo) goes on to the curve's end and stays there, its offset gliding out in `release` (see
    // CurveRelease). Chaos is the Random shape's.
    void advanceLfo(Lfo &lfo, double hz, uint32_t frames, uint32_t &rng, bool oneShot, double chaos,
                    LfoLoop loop = {}, CurveRelease *release = nullptr) const;
    double voiceLfo(Voice &v, int s, const double *p, const ParamValues &params, uint32_t hostFrames) const;
    double curveSlew(double &out, double in, double slew, bool restart, uint32_t hostFrames) const;
    // An operator's drawn envelope for this block, its Envelope following it, or its AHDSR again once it is switched
    // back (see OpParam::EnvMode); `p` are the voice's params.
    void followDrawn(Voice &v, int op, const double *p, const ParamValues &params);
    // Its Rate/Level envelope likewise (see RateEnvelope), at the key the voice plays for its Rate Scaling.
    void followRates(Voice &v, int op, const double *p, const ParamValues &params, double klsDb);
    // A DX7 operator's output level (OpParam::EnvOut, at `index`) as set and modulated by the host for voice `v`, held
    // in its range: what the chip's ceiling applies to, the slots' lift (velocity's) going on past it (see renderBlock()).
    double dx7OutBase(const Voice &v, int index) const {
        return std::clamp(voiceBase_[index] + v.mod[index], paramMin_[index], paramMax_[index]);
    }
    // How far the slots' lift may take a DX7 operator's output level past its top: velocity's, at most about 7.6 levels.
    // Past it, a Rate/Level envelope's L99 would stand where its attack no longer rises (see RateEnvelope::tick()).
    static constexpr double kDx7OutLift = 8.0;
    // Its scaled level as the chip plays it: as set (`p`, the voice's value with its slots) with the keyboard scaling's
    // `klsDb` added before the chip's ceiling and the slots' lift after it, no further than kDx7OutLift past the top.
    double dx7OutLevel(const Voice &v, int index, double p, double klsDb) const {
        const double base = dx7OutBase(v, index);
        const double level = std::min(paramMax_[index], base + klsDb / 0.75) + (p - base);
        return std::clamp(level, 0.0, paramMax_[index] + kDx7OutLift);
    }
    // Moves the free and anchored LFOs' shared clocks on by `frames`, which end `end` frames into this render(); with
    // no frames, only the anchored ones go to where the transport stands `end` frames in. Their params are what is
    // set with the host's, the macros' and the newest voice's modulation.
    void runSharedLfos(const ParamValues &params, const Voice *newest, uint32_t frames, uint32_t end);
    void startFade(Voice &v);
    float *combLine(const Voice &v, int filter, int channel);

    const ParamTable &table_;
    const WaveTables &waves_;
    std::array<CustomWave, kOps> customWaves_; // each operator's Custom wave, built from its partials as they change
    // How each route into an operator acts on it (see RouteMode), [from node][to operator], read once a render: these
    // params are stepped, past the ones voices read, and feedback is always Phase.
    std::array<std::array<RouteMode, kOps>, kRouteSources> routeModes_{};
    std::array<bool, kOps> dx7Feedback_{}; // the operators whose feedback runs as the DX7's (see FeedbackMode)
    // Each shaper's drawn curve as a table, built again when its points change (see render()).
    std::array<ClipTable, kShapers> shaperTables_;
    NoiseColor noiseColor_;
    double sampleRate_ = 48000.0;
    int oversampling_ = 1;
    double rate_ = 48000.0; // the voices' rate: sampleRate_ * oversampling_
    clip::StackFilters stackFilters_ = clip::stackFilters(48000.0); // what the shapers' Stack stages run by at rate_
    int capacity_ = 0;      // voices that may play; voices_ has as many more (4 to 32) for stolen ones to fade out in
    double bend_ = 0.0;
    double bendSet_ = 0.0; // the Pitch Bend param as the last render() had it (see Telemetry::bendSet)
    // What the sequencer's curves do as its pattern plays (see Sequencer::curve()): what they add to the pitch bend and to
    // the Mod Wheel param, as the host's modulation of it would, 0 while they don't; the macros whose curves hold their
    // knobs now (a bit each), where they hold them, in place of the knobs as set, and how far that is from where each is
    // set (see Telemetry::seqMacro).
    double seqBend_ = 0.0;
    double seqWheel_ = 0.0;
    uint32_t seqMacroHeld_ = 0;
    std::array<double, kMacros> seqMacro_{};
    std::array<double, kMacros> seqMacroAdded_{};
    // Where a curve stands as the last plan()'s stretch starts, 0 where it does nothing; whether either stands elsewhere
    // than the voices hear it; and the voices taking them up.
    double seqCurveValue(SeqCurve c) const;
    bool seqCurvesMoved() const;
    void followSeqCurves();
    std::array<double, 128> cc_{}; // the MIDI controllers' values, 0..1
    double channelPressure_ = 0.0;
    // MPE (see setMpe()): whether it is on, its bend range, and each member channel's bend (-1..1), pressure (0..1, or
    // -1 while none came, the master channel's standing in) and slide (0..1), by channel; channel 0, the master, is
    // unused.
    void startFromChannel(Voice &v) const; // with MPE on, a note on a member channel takes its channel's
    bool mpe_ = false;
    double mpeBendRange_ = 48.0;
    std::array<double, 16> channelBend_{};
    std::array<double, 16> channelPressures_{}; // filled with -1 by reset()
    std::array<double, 16> channelSlides_{};
    // The sustain pedals (see setPedal()): every note's, and with MPE on, each member channel's for its own notes.
    bool pedal_ = false;
    std::array<bool, 16> channelPedals_{};
    double tempo_ = 120.0;     // what plays: ownTempo_, or while that is 0, hostTempo_
    double hostTempo_ = 120.0;
    double ownTempo_ = 0.0;    // see setOwnTempo()
    bool globalRestart_ = false; // a note started since the shared LFOs last moved: the global ones start again
    bool playing_ = false;     // the host's transport, as of the start of the next render() (see setTransport())
    double songBeats_ = 0.0;   // where, in beats
    double songSeconds_ = 0.0; // and in seconds
    uint64_t noteCounter_ = 0;
    int limit_ = 1;
    bool mono_ = false;
    bool legato_ = true;
    bool glideAlways_ = false;
    std::vector<HeldNote> held_; // keys down, oldest first; reserved in prepare()
    // Where the next glide starts when no voice is sounding (a key, as tuned, which may be below 0); NaN for none yet.
    double lastKey_ = std::numeric_limits<double>::quiet_NaN();
    // The tuning the notes play in (see setTuning()), and how far it puts a note's key off 12-TET, and whether it
    // leaves the key unmapped, asked with the channel the tuning takes for it.
    Tuning *tuning_ = nullptr;
    bool tuneContinuous_ = true;
    // The patch's own tuning: see patchTuning_, at the end.
    bool patchTuningRead_ = false;
    bool patchTuningFresh_ = false; // retunePatch() worked it out since the last render()
    // Whether a tuning tunes the notes: the one set or the patch's.
    bool tuned() const { return tuning_ || patchTuning_.on; }
    int tuningChannel(const NoteRef &note) const;
    double retuneOf(const NoteRef &note) const;
    bool unmapped(const NoteRef &note) const;
    // A voice's note retuned as its tuning is now, what is left of its glide staying where it was from the note.
    void retuneVoice(Voice &v) const;
    ParamValues globalMod_{};
    // What the macros and the mod wheel add to their targets, for every voice and the effects alike, worked out at
    // the start of each render; the targets touched last time, so they can be cleared again.
    // On the heap: the synth is big enough. Every param's, for the sequencer's past kModulatedCount (see isSeqFeel()).
    std::vector<double> macroMod_ = std::vector<double>(kParamCount, 0.0);
    std::array<int, (kMacros + 1) * kSlots> macroTargets_{}; // the macros' and the mod wheel's
    int macroTargetCount_ = 0;
    // The macros' and the mod wheel's slots that an aux running per voice scales, which the voices add (source, slot).
    std::array<std::pair<int, int>, (kMacros + 1) * kSlots> voiceMacroSlots_{};
    int voiceMacroSlotCount_ = 0;
    // How the macros' knobs modulate one another (see MacroGraph), and the knobs as set (with the host's modulation for
    // every voice) and as the macros' and the mod wheel's slots on them take them, which every voice shares.
    MacroGraph macroGraph_;
    MacroKnobs macroSet_{};
    MacroKnobs macroKnobs_{};
    // The macros' and the mod wheel's slots that every voice shares but whose source's knob, or aux's, a source of the
    // voice moves (see MacroGraph::voiceMoved): what is the same for every voice, and what they add there
    // (`shared`, in macroMod_ already), which each voice takes back for what its own knobs make of it.
    struct VoiceMovedSlot {
        int source;
        int slot;
        int target;
        int aux = -1; // a macro or the mod wheel, or none
        double curve = 0.0;
        double depth = 0.0; // the slot's depth times its Amount, in the target's units
        double auxDepth = 1.0; // below 0 while reversed (see auxScale())
        bool bipolar = false;
        double shared = 0.0;
    };
    std::array<VoiceMovedSlot, (kMacros + 1) * kSlots> voiceMovedSlots_{};
    int voiceMovedSlotCount_ = 0;
    bool voiceMovedMacro(int source) const {
        return isMacro(source) && (macroGraph_.voiceMoved >> knobOf(source) & 1u) != 0;
    }
    void applyMacros(const ParamValues &params);
    // A param as set with the host's modulation for every voice, in its range: how the macros, the mod wheel and the
    // note source read their knobs, depths and range. (The sequencer's curves take the macros' knobs' places in
    // applyMacros(), the one place those are read.)
    double hostValue(const ParamValues &params, int index) const {
        const double wheel = index == paramIndex(GlobalParam::ModWheel) ? seqWheel_ : 0.0;
        return std::clamp(params[index] + globalMod_[index] + wheel, table_[index].min, table_[index].max);
    }
    // The params the voices read, with the host's modulation for every voice and the macros' added: as summed
    // (voiceBase_), and in their ranges (voiceClamped_). None of it changes during a render(), so it is worked out
    // once there, when the first voice needs it, and each voice works out again only the params its own modulation
    // moves (see renderBlock()). On the heap, like macroMod_.
    // Whether what render() works out from the params and the host's modulation for every voice may be out of date,
    // for want of a render() told its params changed (see render()), or with that modulation since.
    bool sharedStale_ = true;
    // The params named to paramChanged() since the last render(), a param that changed twice listed twice: a host's
    // automation or modulation of a knob or two, between two pieces of a block its events split.
    static constexpr int kMaxChanged = 64;
    std::array<int, kMaxChanged> changed_{};
    int changedCount_ = 0;
    // What render() works out from the params and the host's modulation for every voice alone: all of it, or (from
    // changed_) only the summed values of the params that changed, when none of them is one the rest is worked out
    // from (see changesShared()).
    void shareAll(const ParamValues &params);
    void shareChanged(const ParamValues &params);
    // Each source's slots in use, in order: those with a target that aren't bypassed, and their targets, which no
    // modulation moves. Worked out once a render() whose params changed, when the first voice needs them; the voices
    // look over these rather than every slot (an Amount of 0 they still leave out, as it takes modulation).
    // What else of a slot is the same for every voice, worked out there too: the curve, the depth's scale (its
    // Amount, times an aux that is a macro's or the mod wheel's knob), the aux a voice's own source puts out (or -1),
    // the target's range, and the slot's depth with the host's modulation for every voice (which velocity's and the
    // note source's slots take, having no voice modulation of their own).
    struct SharedSlot {
        int slot;
        int target;
        double curve = 0.0;
        double scale = 1.0;
        int voiceAux = -1;
        double auxDepth = 1.0; // voiceAux's, below 0 while reversed (see auxScale())
        double range = 0.0;
        double depth = 0.0;
        // An operator's slot on a voice filter's or a filter effect's Cutoff (the filter, the effect's slot), or -1: filter
        // FM, sample by sample (see CutoffFm).
        int fmFilter = -1;
        int fmFx = -1;
    };
    std::array<std::array<SharedSlot, kSlots>, kAllSources> sharedSlots_{};
    std::array<int, kAllSources> sharedSlotCount_{};
    bool sharedSlotsReady_ = false;
    void shareSlots(const ParamValues &params);
    // The operators whose output modulates something or scales a modulation as its aux, a bit each: the voices keep
    // what those put out (see Voice::opSum), and add their slots' modulation (see runOpSources()).
    uint32_t opSourceMask_ = 0;
    void runOpSources(Voice &v, const ParamValues &params);
    void finishOpSources(Voice &v, const std::array<bool, kOps> &opOn, uint32_t frames);
    // The Followers of the voice being rendered, for this block: what each hears, `in` an operator's, a filter's or a
    // shaper's output (mono), or null for the voice's OUT (both channels), and its Low Cut's high-pass (a 12 dB TPT
    // state-variable filter, as Cytomic's) where it has one.
    struct FollowTap {
        Follower *f = nullptr;
        const double *in = nullptr;
        bool cut = false;
        double k = 0.0, a1 = 0.0, a2 = 0.0, a3 = 0.0;
        void setLowCut(double hz, double rate); // 0 for none
        void hear(const double *x, int channels) const; // a sample, a channel each
        void endBlock(uint32_t frames) const;
    };
    std::array<FollowTap, kMaxSources> followTaps_{};
    int followCount_ = 0;
    // Moves a Follower on from what it heard over the last block, `perHostFrame` samples a host frame, its fields in
    // place `s` read through `get`; what it puts out then.
    template <class Get>
    double moveFollower(Follower &f, int s, const Get &get, int perHostFrame, uint32_t hostFrames) const;
    // What the Follower in place `s` puts out this block, from what it heard over the last one; one that hears the
    // voice sets its bit in `following`, one on the Master input puts out what every voice's does.
    double runFollower(Voice &v, int s, const double *p, uint32_t hostFrames, uint32_t &following) const;
    // Sets up the taps of the places in `following`, a bit each; then takes each sample the voice plays (its OUT's two
    // channels); then ends the block.
    void startFollowers(Voice &v, const double *p, uint32_t following);
    void hearFollowers(double left, double right);
    void finishFollowers(uint32_t frames);
    // Filter FM: an operator on a filter's Cutoff moves it every sample, rather than as of the last control block. A
    // modulation as the block has it: the filter (a voice's, or the effect's slot), the operator, how many octaves its
    // full swing takes the cutoff, the slot's curve and the operator's polarity.
    struct CutoffFm {
        int place = 0;
        int op = 0;
        double octaves = 0.0;
        double curve = 0.0;
        bool bipolar = true;
    };
    // How many octaves a modulation moves the cutoff, for what its operator puts out now and its envelope's level.
    static double cutoffFmOctaves(const CutoffFm &fm, double out, double env);
    // The voice being rendered: its modulations, and each filter it moves as the block set it and as it plays now.
    std::array<CutoffFm, kOps * kSlots> voiceFm_{};
    int voiceFmCount_ = 0;
    std::array<const FilterSettings *, kFilters> voiceFmBase_{};
    std::array<FilterSettings, kFilters> voiceFmNow_{};
    CutoffFmRange voiceFmRange_;
    // Points the filters the voice's modulations move at settings of their own; whether there are any.
    bool startCutoffFm(std::array<const FilterSettings *, kFilters> &filter);
    void moveCutoffs(const Voice &v, uint32_t sample);
    // The filter effects', which follow the newest voice, as all the effects' modulation does: its modulations, the
    // operators they listen to, a bit each, and what those put out this block at the host's rate. Whether any slot asks
    // for it, and whether any effect is still being moved.
    static constexpr uint32_t kFxFmBlock = 32; // a control block
    static constexpr int kFxFmDelay = 32;      // samples of the voices' decimator's delay held, at most
    const Voice *fxFmVoice_ = nullptr;
    std::array<CutoffFm, kOps * kSlots> fxFm_{};
    int fxFmCount_ = 0;
    uint32_t fxFmOps_ = 0;
    std::array<std::array<float, kFxFmBlock>, kOps> fxOpOut_{};
    std::array<double, kOps> fxOpEnv_{};
    // The effect slots an operator's slot aims at the Filter Cutoff of, a bit each (see shareSlots()), and whether one of
    // them holds a filter effect that follows filter FM this block (see fxFmWantedNow()).
    static_assert(kFxSlots <= 32, "the slots filter FM aims at fit a bit each");
    uint32_t fxFmTargets_ = 0;
    bool fxFmWanted_ = false;
    bool fxFmWantedNow(const ParamValues &params) const;
    bool fxFmLive_ = false;
    uint64_t fxFmOrder_ = 0; // the voice followed, its order + 1, 0 for none
    int fxFmDelay_ = 0;      // the voices' decimator's delay, in samples
    double fxFmDecay_ = 0.0; // of a jump as the voice followed changes, each sample
    // What moves each filter effect: its octaves this block, and what takes them there: the jump left of a change of
    // voice, where the last block ended, and the line that keeps them in step with the voices' sound.
    struct FxCutoffFm {
        std::array<float, kFxFmBlock> octaves{};
        std::array<float, kFxFmDelay> line{};
        int linePos = 0;
        double jump = 0.0;
        double last = 0.0;
        bool listed = false;
        bool on = false;
    };
    std::vector<FxCutoffFm> fxCutoffFm_ = std::vector<FxCutoffFm>(kFxSlots);
    void runFxCutoffFm(uint32_t frames);

    // Audio-rate modulation: an operator's slot on a param the voice plays by moves it every sample, as the operator
    // plays, rather than as of the last control block: the operators' pitch (Ratio, Pitch, Detune, Freq), Out, Pan,
    // Phase, sends, routes, unison, warp, envelope and noise color, the voice filters' and shapers' settings and
    // levels, and the voice's Pitch, FM Amount and Pan. A voice filter's Cutoff is filter FM (see CutoffFm) unless
    // the filter has another of its settings moved so too. The effects, which hear every voice together, the sources'
    // own params, the macros' knobs and stepped params stay with the control blocks. What kind of param each is:
    enum class AudioKind : uint8_t {
        None,
        Level,  // a field of Levels the param sets as it is, where `gate` lets it through
        Route,  // a route into an operator, a field of Levels as routeLevel() takes it: from node `a` to operator `b`
        OpPan,  // operator `a`'s, its panL and panR
        OpPhase, // operator `a`'s Phase, its Levels::phase
        OpRatio,
        OpTranspose,
        OpDetune,
        OpFixedFreq,
        UnisonDetune,
        UnisonSpread,
        UnisonBlend,
        WarpAmount,
        Overtones, // operator `a`'s Custom wave's, its overtonesNow
        OpEnv,    // operator `a`'s envelope's field `b` (attack, hold, decay, sustain, release, then the three curves)
        NoiseSlope,
        Filter,   // filter `a`'s setting `b`, numbered as renderBlock()'s inputs to filterSettings()
        Shaper,   // shaper `a`'s Drive, Output or Mix (`b` 0, 1, 2)
        GlobalPitch,
        FmAmount,
        GlobalPan,
    };
    // What lets a Level through, as renderBlock() sets its field: the operator, filter or shaper `a` switched on, or
    // both of `a` and `b` (and, for a route into a shaper or into the same or an earlier filter, not in the voice's
    // tail).
    enum class AudioGate : uint8_t {
        None, Op, OpFilter, OpShaper, Shaper, FilterFilter, FilterShaper, ShaperShaper, ShaperFilter
    };
    struct AudioTarget {
        AudioKind kind = AudioKind::None;
        AudioGate gate = AudioGate::None;
        int8_t a = -1, b = -1;
        int16_t field = -1; // in Levels, as values() runs through it
    };
    // The voice being rendered: each operator slot so, and each param they move (a lane): its value before them,
    // unclamped, as the block sets it, its range, and how far they may take it either way.
    struct AudioMod {
        int op = 0;
        int lane = 0;
        double scale = 0.0; // what a swing of 1 adds, in the param's units
        double curve = 0.0;
        bool bipolar = true;
    };
    struct AudioLane {
        int target = 0;
        AudioTarget at;
        double base = 0.0, set = 0.0, lo = 0.0, hi = 0.0;
        double down = 0.0, up = 0.0; // the most the operators take it below and above base
        double acc = 0.0; // what the operators add, this sample
        bool live = true; // what it moves runs (see startAudioMods())
        double from = 0.0, fromR = 0.0; // what the block's value makes of it (a pitch, a pan's gains)
    };
    // What audioSample() moves of renderBlock()'s block, and the values it puts back after each sample.
    struct AudioRun {
        const double *p = nullptr;
        double pitch = 0.0, gain = 0.0, exprPan = 0.0;
        EnvRates *rates = nullptr;
        NoiseColor::Coefs *noiseCoefs = nullptr;
        double *noiseMid = nullptr, *noiseSide = nullptr;
        const UnisonGains **copyGains = nullptr;
        const FilterSettings **filter = nullptr;
        // The voice filters' inputs as the block ramps them (from, to, its share of a control block, over its frames):
        // copies, so renderBlock()'s own stay its alone.
        std::array<FilterInputs, kFilters> filterFrom{}, filterTo{};
        double filterShare = 1.0;
        uint32_t frames = 1;
        // The filters that follow the voice's Pitch as the operators move it (key-tracked), and those whose cutoff
        // filter FM moves from the settings worked out here (see moveCutoffs()).
        uint32_t pitchFilters = 0, fmFilters = 0;
        const int *copies = nullptr;
        const bool *opOn = nullptr;
        const bool *noise = nullptr;
        std::array<bool, kOps> fixed{};
        std::array<EnvRates, kOps> baseRates{};
        std::array<std::array<double, kMaxUnison>, kOps> shares{}; // each copy's share of the detune
        std::array<std::array<double, kMaxUnison>, kOps> copyPan{};    // its place, -1..1
        std::array<std::array<double, kMaxUnison>, kOps> copyWeight{}; // its weight, as Blend sets it for the block
        std::array<UnisonModes, kOps> modes{};
        std::array<double, kOps> monoGain{};
        std::array<UnisonGains, kOps> gains{};
        std::array<FilterSettings, kFilters> filterNow{};
        struct Saved {
            double *at;
            double was, set;
        };
        std::array<Saved, 512> saved{};
        int savedCount = 0;
    };
    // Fills audioTargets_ (the constructor), and the lane of `target` for the voice being rendered.
    void findAudioTargets();
    int audioLane(int target);
    // Before the block's samples: the lanes' values, how far they reach (the routes they open, the operators' tables),
    // and what audioSample() moves. Whether there are any.
    struct AudioBlock {
        std::array<EnvRates, kOps> &rates;
        std::array<const float *, kOps> &wave;
        std::array<const float *, kOps> &fundamental; // a Custom wave's first partial, while its overtones are thinned
        const std::array<OpWave, kOps> &shapes;
        std::array<double, kOps> &highestInc;
        const std::array<bool, kOps> &noise;
        std::array<bool, kOps> &colored;
        std::array<NoiseColor::Coefs, kOps> &noiseCoefs;
        std::array<double, kOps> &noiseMid;
        std::array<double, kOps> &noiseSide;
        const std::array<int, kOps> &copies;
        const std::array<double, kOps> &monoGain;
        std::array<const UnisonGains *, kOps> &copyGains;
        std::array<bool, kOps> &warped;
        const std::array<bool, kOps> &opOn;
        const std::array<bool, kFilters> &filterEnabled;
        const std::array<bool, kShapers> &shaperEnabled;
        bool &stereo;
    };
    bool startAudioMods(Voice &v, const double *p, double pitch, const Levels &target, const AudioBlock &block);
    const Levels &audioSteps(const Levels &step);
    void audioSample(Voice &v, uint32_t sample);
    void audioRestore();
    std::vector<double> voiceBase_ = std::vector<double>(kVoiceParamCount, 0.0);
    std::vector<double> voiceClamped_ = std::vector<double>(kVoiceParamCount, 0.0);
    bool voiceBaseReady_ = false;
    void shareVoiceParams(const ParamValues &params);
    // renderBlock()'s params for the voice it renders, voiceClamped_ but for those listed as changed: the voice's own
    // host and slot modulation, which the next voice puts back. Each param is listed once for each time it was set: a
    // voice sets those its host modulates once, and in each of two passes over its slots at most the params they
    // moved the pass before and those they move now, then those the note source moves.
    std::vector<double> voiceParams_ = std::vector<double>(kVoiceParamCount, 0.0);
    std::vector<int> voiceParamsChanged_ = std::vector<int>(kVoiceParamCount + 4 * kAllSources * kSlots + kSlots, 0);
    int voiceParamsChangedCount_ = 0;
    // The modulated params' ranges, apart from the rest of their table entries, so loops over them read only these.
    std::vector<double> paramMin_ = std::vector<double>(kModulatedCount, 0.0);
    std::vector<double> paramMax_ = std::vector<double>(kModulatedCount, 0.0);
    // renderBlock()'s scratch for adding up the slots that modulate a param: each pass of it has a number, and a
    // param's sum is valid in the pass whose number it has.
    std::vector<double> slotSum_ = std::vector<double>(kVoiceParamCount, 0.0);
    std::vector<uint32_t> slotPassOf_ = std::vector<uint32_t>(kVoiceParamCount, 0u);
    uint32_t slotPass_ = 0;
    // Whether one of a voice's mod envelopes, or a Curve in Sustain let go, that modulates something (switched on, with
    // a target) is still going: its release, or the curve on to its end.
    bool modulationReleasing(const Voice &v, const ParamValues &params) const;
    // The clocks free LFOs follow instead of their own: they run at the newest
    // voice's rate, like the effects, and keep going between notes.
    std::array<Lfo, kMaxSources> freeLfos_{};
    // The newest voice's slots that modulate the sources' own params, gathered for runSharedLfos() once a call.
    std::array<SlotMod, kAllSources * kSlots> sourceMods_{};
    uint32_t freeRng_ = 1;
    std::vector<Voice> voices_;
    // The active voices (Voice::active), in their places' order, so going over them adds them up as going over every
    // place did; a voice is large, and the places resting needn't be read. setActive() keeps it; reserved in prepare().
    std::vector<Voice *> active_;
    void setActive(Voice &v, bool on);
    int liveVoiceCount() const;
    // The active voices, as Voice&, for loops that leave the list as it is.
    template <class V>
    struct ActiveVoices {
        const std::vector<Voice *> &list;
        struct It {
            Voice *const *at;
            V &operator*() const { return **at; }
            It &operator++() {
                ++at;
                return *this;
            }
            bool operator!=(const It &other) const { return at != other.at; }
        };
        It begin() const { return {list.data()}; }
        It end() const { return {list.data() + list.size()}; }
    };
    ActiveVoices<Voice> active() { return {active_}; }
    ActiveVoices<const Voice> active() const { return {active_}; }
    // Calls `f` on each active voice in order, which may end it (or start it fading, which keeps it listed).
    template <class F>
    void forEachActive(const F &f) {
        for (size_t i = 0; i < active_.size();) {
            Voice *v = active_[i];
            f(*v);
            if (i < active_.size() && active_[i] == v)
                ++i;
        }
    }
    // The voices' sum at their rate, one control block long, and what brings it down to the host rate.
    std::array<std::vector<double>, 2> mix_;
    std::array<Decimator, 2> decimators_;
    // Comb delay lines per voice, filter and channel, kept out of Voice so voices stay small.
    ZeroBuffer combs_; // a voice's line is cleared before a comb first reads it, so most are never written
    int combSize_ = 0;
    // While the editor is open, what each filter puts out, mono and summed over the voices: a control block of it at
    // the voices' rate, the way down to the host rate, and the analyzer that measures it there.
    bool analyzing_ = false;
    std::array<std::vector<double>, kFilters> filterTaps_;
    std::array<Decimator, kFilters> filterDecimators_;
    std::array<Analyzed, kFilters> filterAnalyzed_;
    Analyzer analyzer_;
    // On the heap: about a megabyte, which would otherwise sit among the members the voices read, moving them with
    // every change to the effects' size (MSVC's voice loop shifting with them).
    std::unique_ptr<Effects> effects_ = std::make_unique<Effects>();
    ParamValues fxParams_{}; // effect params with the newest voice's modulation, per control block
    // The effect params as summed for this render() (see render()), from kFxBase on, and those the newest voice's
    // slots moved in the last control block.
    std::vector<double> fxBase_ = std::vector<double>(kShapeBase - kFxBase, 0.0);
    std::array<int, kAllSources * kSlots> fxMoved_{};
    int fxMovedCount_ = 0;
    double fxPitch_ = 60.0;  // the newest voice's pitch, for the effects' key tracking; kept once it has ended
    // The effects' modulation once the last voice has ended (see render()): the LFOs run on, the free and anchored
    // ones on their shared clocks and the others from where the last voice left them, and the other sources' slots
    // keep what they last gave; until the effects have been silent for a while.
    struct FxTail {
        bool on = false;
        std::array<Lfo, kMaxSources> lfos{};
        std::array<CurveRelease, kMaxSources> curveReleases{};
        std::array<double, kMaxSources> follow{}; // what its Curves put out through their Slew (see Voice::follow)
        std::array<double, kAllSources> auxOut{};
        std::array<SlotMod, kAllSources * kSlots> held{}; // the slots of sources other than the LFOs
        int heldCount = 0;
        double silent = 0.0; // seconds the effects have put out silence
        uint32_t lfoMask = 0; // the LFOs (a bit a place) whose slots modulate the effects in the last block
        uint32_t rng = 1;
    };
    static_assert(kMaxSources <= 32, "a bit a place: lfoMask, Telemetry::fxTailLfos and UiLayout::sourcesFolded");
    FxTail fxTail_;
    std::array<SlotMod, kAllSources * kSlots> fxTailMods_{};
    int fxTailModCount_ = 0; // fxTailMods_ in use, as of the last control block
    const Voice *fxLast_ = nullptr; // the newest voice in the last control block, and its note-on number
    uint64_t fxLastOrder_ = 0;
    // Starts the tail from the voice that was newest, which has just ended; and its modulation for this block.
    void startFxTail(const Voice &v, const ParamValues &params);
    int fxTailBlock(const ParamValues &params, uint32_t frames);
    double volumeGain_ = -1.0; // Volume's gain after the effects, gliding toward the knob (-1: not yet set)
    double volumeGlide_ = 0.0;
    std::array<DcBlocker, 2> dcBlockers_{};
    std::array<double, 5> dcCoefs_{};
    std::array<double, 2> dcDrains_{}; // the drain's first step and how each next one grows (see DcBlocker)
    // The output meter's peaks and clip light (see Telemetry), taken off what render() puts out.
    std::array<double, 2> outPeak_{};
    double clipHold_ = 0.0;
    void meterOutput(const float *left, const float *right, uint32_t frames);
    // A scope's spans blending one into the next (see kScopeBlendSpan): what the telemetry shows moves from `from`
    // to the span published last over as long as that span took to come, so it reaches it about as the next one
    // comes. Should one come sooner, the blend goes on from where it stood, so what shows never jumps.
    template <int Bins> struct ScopeBlend {
        std::array<float, Bins> from{};
        int64_t since = 0; // samples since the last span was published
        int64_t span = 0;  // samples the blend takes (0: none, the last span showing as it is)
        // How far the blend has gone, 0..1.
        double done() const { return span > 0 ? std::min(1.0, static_cast<double>(since) / span) : 1.0; }
        // A new span is about to replace `frame` (its first `bins`); `slow` samples apart, spans blend.
        void publish(const std::array<float, Bins> &frame, int bins, bool had, int64_t slow) {
            if (had && since >= slow) {
                const float t = static_cast<float>(done());
                for (int bin = 0; bin < bins; ++bin)
                    from[bin] += (frame[bin] - from[bin]) * t;
                span = since;
            } else {
                span = 0;
            }
            since = 0;
        }
        // What shows of `frame` now, into `out`.
        template <class Out> void show(const std::array<float, Bins> &frame, int bins, Out &out) const {
            const float t = static_cast<float>(done());
            if (t >= 1.0f)
                std::copy_n(frame.begin(), bins, out.begin());
            else
                for (int bin = 0; bin < bins; ++bin)
                    out[bin] = from[bin] + (frame[bin] - from[bin]) * t;
        }
    };
    // The scope (see Telemetry::scope): each sample of the operator goes in at its copy 0's phase, which FM doesn't
    // move, so a span starts where a cycle does and stands still under FM; the points between two samples are drawn
    // in between them. A span is published whole once it is full, and blends in from the one before (see
    // ScopeBlend).
    struct ScopeCapture {
        int op = -1;
        int cycles = 2;
        uint64_t order = 0;     // the voice it captures, by its note-on number
        bool started = false;   // has a first sample
        bool live = false;      // a voice was captured in the last control block
        bool whole = false;     // frame holds a full span
        double lastPos = 0.0;   // where the last sample went, in cycles since the first
        double lastPhase = 0.0;
        double lastValue = 0.0;
        double inc = 0.0;       // cycles a sample, for telling a slow span
        int64_t next = 0;       // the next point to fill in the span
        int64_t taken = 0;      // samples that went into the span being filled
        bool waiting = false;   // a short span was published: spans pass unfilled for a while (see scopeTake())
        int64_t rest = 0;       // samples still to let go by before the next span is filled
        std::array<float, kScopeBins> filling{};
        std::array<float, kScopeBins> frame{};
        ScopeBlend<kScopeBins> blend;
    };
    ScopeCapture scope_;
    const Voice *scopeVoice_ = nullptr; // the voice whose operator the scope takes, this control block
    void scopeTake(double phase, double value);
    void scopeRestart();
    // The output scope (see kOutScopeBins): a phase runs through each span at the note's pitch, and each point is
    // taken as it passes the point's place, between two samples: band-limited, from the kOutScopeTaps samples around
    // that place (kOutScopeTaps / 2 - 1 samples back, so the ones after it have come), so a wave dense with high
    // partials looks the same wherever the samples fall in it. A span is published whole once it is full, and the
    // next one starts at once, where it ended.
    struct OutScopeCapture {
        uint64_t order = 0;  // the newest voice, by its note-on number, when the spans last started over
        double phase = 0.0;  // through the span being filled, 0..1
        int next = 0;        // the next point to fill
        std::array<float, kOutScopeTaps> history{}; // the last samples, the newest at newest
        int newest = 0;
        std::array<float, kOutScopeBins> filling{};
        std::array<float, kOutScopeBins> frame{};
        ScopeBlend<kOutScopeBins> blend;
    };
    OutScopeCapture outScope_;
    void captureOutput(const float *left, const float *right, uint32_t frames);
    std::vector<NoteRef> ended_; // reserved in prepare(), never grows on the audio thread
    // Audio-rate modulation's state (see AudioKind), last: large, and only some patches use it.
    std::vector<AudioTarget> audioTargets_ = std::vector<AudioTarget>(kVoiceParamCount);
    std::array<AudioMod, kOps * kSlots> audioMods_{};
    int audioModCount_ = 0;
    std::array<AudioLane, kOps * kSlots> audioLanes_{};
    int audioLaneCount_ = 0;
    uint32_t audioFilterMask_ = 0; // the voice filters whose settings it works out every sample (filter FM's too)
    Levels audioReach_{};          // how far it takes each Level (0 for the others), so the routes it opens run
    Levels audioTo_{}, audioBy_{}; // the block's levels and steps with that reach, which renderBlock() checks
    double audioFmReach_ = 0.0;
    AudioRun audioRun_;
    // The patch's own tuning, key by key, worked out again as its params change (see render()). Last too, so as not to
    // move the fields the voices read.
    TuningTable patchTuning_;
    // The Followers on the Master input (FollowInput::Master), which hear what render() puts out, after the effects
    // and Volume: one a place for every voice, as the free LFOs' clocks are, their params as the newest voice has them.
    // They go on as the effects ring out, and what they modulate there with them (see fxTailBlock()). masterFollowing_
    // is the places holding one that is on, a bit each; the others' rest at 0. Last, as only some patches have one.
    uint32_t masterFollowing_ = 0;
    std::array<Follower, kMaxSources> masterFollowers_{};
    std::array<FollowTap, kMaxSources> masterTaps_{};
    int masterTapCount_ = 0;
    void findMasterFollowers(const ParamValues &params);
    // For the next control block: what each puts out, from what it heard over the last one, and its tap; then what that
    // block came out as.
    void runMasterFollowers(const ParamValues &params, const Voice *newest);
    void hearMaster(const float *left, const float *right, uint32_t frames);
};

} // namespace fmvibe
