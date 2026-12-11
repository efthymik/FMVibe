#include "dx7.h"

#include "algorithms.h"
#include "modulationmodel.h"
#include "routing.h"
#include "routingmodel.h"

#include "../rateenvelope.h"
#include "../state.h"
#include "../uistrings.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <numbers>
#include <utility>

namespace fmvibe::gui::dx7 {

using namespace detail;

namespace {

// Each field's highest value, an operator's then the voice's (its name's characters are 7-bit).
constexpr uint8_t kOpMax[kOpBytes] = {99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 3, 3, 7, 3, 7, 99, 1, 31, 99, 14};
constexpr uint8_t kVoiceMax[kVoiceBytes - kVoiceFields] = {99, 99, 99, 99, 99, 99, 99, 99, 31, 7, 1, 99, 99, 99, 99,
                                                           1,  5,  7,  48, 127, 127, 127, 127, 127, 127, 127, 127,
                                                           127, 127};
static_assert(kVoiceFields + Name + kNameBytes == kVoiceBytes);

// --- The DX7's curves, as the DX7 behaves: its level scale, its envelope's speeds and attack, its rate scaling, its
// LFO's delay, fixed frequencies and keyboard scaling follow what Raph Levien's reverse engineering of the chip found
// (published with msfa, Apache 2.0); the rest (the velocity curve, the LFO's speeds, the pitch envelope's levels and
// rates, the waits of segments that stay put, the pitch and amp modulation sensitivities) are fits of our own to its
// measured behaviour. No code is taken from msfa or from Dexed. Its levels and its envelope run in steps of 1/256 of a
// doubling of the operator's gain (about 0.0235 dB), "units" below; an operator at full output and full envelope
// stands at 3840 of them.

// An output or envelope level (0-99) on the DX7's level scale (0-127): 28 + the level from 20 up; below, steeper, a
// curve of ours from 0 up to 46 at 19, near the DX7's (whose levels there are 60 dB and more down).
int scaledLevel(int level) {
    level = std::clamp(level, 0, 99);
    return level >= 20 ? 28 + level : static_cast<int>(std::lround(46.0 * std::pow(level / 19.0, 0.7)));
}
// The LFO's rate, 0-99, in Hz: 0.06 Hz at 0, near enough linear to 10 Hz at 63, then faster to 49 Hz at 99.
double lfoHz(int speed) {
    if (speed <= 0)
        return 0.0625;
    if (speed <= 63)
        return 0.1605 * speed - 0.03;
    const double d = speed - 64.0;
    return 11.25 + 0.755 * d + 0.00944 * d * d;
}
// The LFO's delay, 0-99: how long it waits silent after a note starts, then how long it takes to fade in (0, 0 for
// none).
std::pair<double, double> lfoDelay(int delay) {
    const int a = 99 - std::clamp(delay, 0, 99);
    if (a == 99)
        return {0.0, 0.0};
    const int wait = (16 + (a & 15)) << (1 + (a >> 4));
    const int fade = std::max(0x80, wait & 0xff80);
    constexpr double kUnit = 85.25; // seconds, for a step of 1
    return {kUnit / wait, kUnit / fade};
}
// How far the LFO bends the pitch at its peak, in semitones, at pitch mod depth 0-99 and sensitivity 0-7: an octave
// at full depth and sensitivity 7, each sensitivity below it about 0.6 as far (a curve of ours), 1 half of 2.
double lfoPitchSemitones(int depth, int sensitivity) {
    sensitivity = std::clamp(sensitivity, 0, 7);
    const double sens = sensitivity == 0 ? 0.0 : std::pow(0.6, 7 - sensitivity) * (sensitivity == 1 ? 0.84 : 1.0);
    return 12.0 * std::clamp(depth, 0, 99) / 99.0 * sens;
}
// How far the LFO turns an operator down at its trough, in dB, at amp mod depth (AMD) 0-99 and sensitivity (AMS) 0-3:
// the DX7's own, applied in the envelope's units (see OpParam::EnvAtten).
double ampDb(int depth, int sensitivity) {
    depth = std::clamp(depth, 0, 99);
    sensitivity = std::clamp(sensitivity, 0, 3);
    if (depth == 0 || sensitivity == 0)
        return 0.0;
    if (sensitivity <= 2) // about 2.3 dB at full depth at 1, 6 dB at 2
        return (sensitivity == 1 ? 2.3 : 6.0) * depth / 99.0;
    // At 3 it steepens (2, 9, 30 dB at depths 25, 50 and 75, and silence at full): the chip's measured trough, between
    // those points; the least certain of its laws, so tune it against recordings.
    static constexpr double kAt[5] = {0.0, 25.0, 50.0, 75.0, 99.0};
    static constexpr double kDb[5] = {0.0, 2.0, 9.0, 30.0, 96.0};
    for (int i = 1; i < 5; ++i)
        if (depth <= kAt[i])
            return kDb[i - 1] + (kDb[i] - kDb[i - 1]) * (depth - kAt[i - 1]) / (kAt[i] - kAt[i - 1]);
    return kDb[4];
}

// The pitch envelope's levels, 0-99, in semitones: 50 in tune, 0.375 a level from 17 to 85, steeper out to four
// octaves down at 0 and up at 99.
double pitchEnvSemitones(int level) {
    double steps;
    if (level < 17) {
        const double d = 17.0 - level;
        steps = -33.0 - (0.3 * d * d + 0.5 * d);
    } else if (level > 85) {
        const double d = level - 85.0;
        steps = 35.0 + 0.4 * d * d + 0.9 * d;
    } else {
        steps = level - 50.0;
    }
    return steps * 12.0 / 32.0;
}
// How fast the pitch envelope moves at rate 0-99, in octaves a second.
double pitchEnvSpeed(int rate) {
    const double steps = rate <= 30 ? 1.0 + 0.55 * rate : 17.0 * std::exp2((rate - 30) / 18.5);
    return steps / 21.3;
}

// How far the DX7 detunes an operator at a note's frequency, in cents a step of its Detune (7 in tune): about 2.6
// cents at A0, 1.2 at C4 and 0.37 at C8, its steps narrowing as notes rise. toPatch() puts the law across the keys
// with the note source, which each detuned operator's Detune takes at its own step's sign and size.
double detuneCentsAt(double hz) {
    const double l = std::log2(std::max(hz, 1.0));
    return 1200.0 * (0.0209 / 7.0) * l * std::exp(-0.396 * l);
}
// How many points the note source's curve gets for it (no more than kMaxNotePoints).
constexpr int kDetunePoints = 16;

// FM Amount, at its top: so a modulator at the DX7's full level, 4 pi, fits a route's 8 radians.
constexpr double kFmAmount = 2.0;

// --- Values to tune by ear against a DX7.

// Feedback round a loop of operators (algorithms 4 and 6, D into F and E into F): a quarter of a lone operator's at the
// same setting. Provisional: not yet compared by ear.
constexpr double kLoopFeedback = 0.25;
// How far under its gain a carrier's Out is set, Volume making it up: the headroom its level has, where Out stops at
// 100 %.
constexpr double kCarrierHeadroom = 2.0;
// The gain of an operator at the DX7's full output level (its scaled level 127, EnvOut's top): 2 in the engine's units
// (see RateEnvelope::outputGain()). Routes and feedback take their amounts from it, the operator's EnvOut scaling what
// reaches them.
constexpr double kFullGain = 2.0;
// Amp modulation's range, in dB: the depth the LFO's slot takes down from (the operator's EnvAtten, 0-96 dB).
constexpr double kMaxDxAmpDb = 96.0;
// The velocity source's curve: how many points it gets, and the span (in the DX7's velocity units) its top covers. At
// sensitivity 7 a velocity 100 to 127 lifts an operator's EnvOut by the chip's units, and the curve is that lift's
// share of the level, 127 * 8 / 7 units; below velocity 100 it falls toward the floor, its bottom at -1.
constexpr int kVelocityPoints = kMaxNotePoints;
constexpr double kVelocityHalfSpan = 127.0 * 8.0 / 7.0;
// Where each wave (triangle, saw down, saw up, square, sine) starts, its Phase, so that with key sync on it starts as
// the DX7's LFO does: the triangle at its top, the saws at their ends, the square low and the sine at its middle going
// down. On the pitch, as the LFO swings; on the levels, turned over, as the DX7 turns them down (a saw up there a Curve
// falling from its top, which no LFO shape does).
constexpr double kPitchLfoPhase[5] = {0.25, 0.0, 0.0, 0.5, 0.5};
constexpr double kLevelLfoPhase[5] = {0.75, 0.0, 0.0, 0.0, 0.0};

// --- The patch, edited through the editor's models as the editor edits one.

class PatchController final : public Controller {
public:
    PatchController(ParamValues &values, UiLayout &layout) : values_(values), layout_(layout) {}
    double value(int index) const override { return values_[index]; }
    void telemetry(Telemetry &) const override {}
    UiLayout &layout() override { return layout_; }
    void layoutChanged() override {}
    void playNote(int, bool, int) override {}
    void setScope(int, int) override {}
    int oversampling() const override { return kDefaultOversampling; }
    void setOversampling(int) override {}
    bool mpe() const override { return false; }
    void setMpe(bool) override {}
    int mpeBendRange() const override { return kDefaultMpeBendRange; }
    void setMpeBendRange(int) override {}
    EditorSettings editorSettings() const override { return {}; }

protected:
    void performBeginEdit(int) override {}
    void performSetValue(int index, double value) override { values_[index] = value; }
    void performEndEdit(int) override {}
    void storeEditorSettings(const EditorSettings &) override {}

private:
    ParamValues &values_;
    UiLayout &layout_;
};

// The next free slot of `source`, or -1.
int freeSlot(const ParamValues &p, int source) {
    for (int slot = 0; slot < kSlots; ++slot)
        if (p[slotTargetIndex(source, slot)] <= 0.0)
            return slot;
    return -1;
}
// A modulation of `target` from `source`, if it has a slot free.
void modulate(ParamValues &p, int source, int target, double depth, double curve = 0.0, int aux = -1) {
    const int slot = freeSlot(p, source);
    if (slot < 0 || target < 0)
        return;
    p[slotTargetIndex(source, slot)] = slotTargetValue(target);
    p[slotAmountIndex(source, slot)] = std::clamp(depth, -1.0, 1.0);
    p[slotCurveIndex(source, slot)] = std::clamp(curve, -1.0, 1.0);
    if (aux >= 0)
        p[slotAuxIndex(source, slot)] = aux + 1.0;
}

void setPoint(ParamValues &p, int base, int point, double x, double y, double curve) {
    p[shapeFieldIndex(base, point, PointField::X)] = std::clamp(x, 0.0, 1.0);
    p[shapeFieldIndex(base, point, PointField::Y)] = std::clamp(y, -1.0, 1.0);
    p[shapeFieldIndex(base, point, PointField::Curve)] = std::clamp(curve, -1.0, 1.0);
}

} // namespace

std::string Voice::name() const {
    std::string name;
    for (int i = 0; i < kNameBytes; ++i) {
        const uint8_t c = data[kVoiceFields + Name + i];
        name += c >= 0x20 && c < 0x7f ? static_cast<char>(c) : ' ';
    }
    while (!name.empty() && name.back() == ' ')
        name.pop_back();
    while (!name.empty() && name.front() == ' ')
        name.erase(name.begin());
    return name;
}

Voice clamped(const Voice &voice) {
    Voice v = voice;
    for (int i = 0; i < kVoiceFields; ++i)
        v.data[i] = std::min(v.data[i], kOpMax[i % kOpBytes]);
    for (int i = kVoiceFields; i < kVoiceBytes; ++i)
        v.data[i] = std::min(v.data[i], kVoiceMax[i - kVoiceFields]);
    return v;
}

Voice initVoice() {
    Voice v;
    for (int op = 1; op <= 6; ++op) {
        uint8_t *o = v.data.data() + (6 - op) * kOpBytes;
        for (int i = 0; i < 4; ++i)
            o[Rate1 + i] = 99, o[Level1 + i] = i < 3 ? 99 : 0;
        o[BreakPoint] = 39; // C3
        o[OutputLevel] = op == 1 ? 99 : 0;
        o[Coarse] = 1;
        o[Detune] = 7;
    }
    uint8_t *f = v.data.data() + kVoiceFields;
    for (int i = 0; i < 4; ++i)
        f[PitchRate1 + i] = 99, f[PitchLevel1 + i] = 50;
    f[OscKeySync] = 1;
    f[LfoSpeed] = 35;
    f[LfoKeySync] = 1;
    f[PitchModSens] = 3;
    f[Transpose] = 24;
    const char *name = "INIT VOICE";
    for (int i = 0; i < kNameBytes; ++i)
        f[Name + i] = static_cast<uint8_t>(name[i]);
    return v;
}

Voice unpackVoice(const uint8_t *packed) {
    Voice v;
    for (int op = 0; op < 6; ++op) {
        const uint8_t *p = packed + 17 * op;
        uint8_t *o = v.data.data() + kOpBytes * op;
        std::copy(p, p + 11, o); // the rates, levels, break point and depths
        o[LeftCurve] = p[11] & 3;
        o[RightCurve] = (p[11] >> 2) & 3;
        o[RateScaling] = p[12] & 7;
        o[Detune] = (p[12] >> 3) & 15;
        o[AmpModSens] = p[13] & 3;
        o[VelocitySens] = (p[13] >> 2) & 7;
        o[OutputLevel] = p[14];
        o[OscMode] = p[15] & 1;
        o[Coarse] = (p[15] >> 1) & 31;
        o[Fine] = p[16];
    }
    uint8_t *f = v.data.data() + kVoiceFields;
    std::copy(packed + 102, packed + 110, f); // the pitch envelope
    f[AlgorithmNumber] = packed[110] & 31;
    f[Feedback] = packed[111] & 7;
    f[OscKeySync] = (packed[111] >> 3) & 1;
    f[LfoSpeed] = packed[112];
    f[LfoDelay] = packed[113];
    f[LfoPitchDepth] = packed[114];
    f[LfoAmpDepth] = packed[115];
    f[LfoKeySync] = packed[116] & 1;
    f[LfoWave] = (packed[116] >> 1) & 7;
    f[PitchModSens] = (packed[116] >> 4) & 7;
    f[Transpose] = packed[117];
    std::copy(packed + 118, packed + 128, f + Name);
    return clamped(v);
}

std::array<uint8_t, kPackedBytes> packVoice(const Voice &voice) {
    const Voice v = clamped(voice);
    std::array<uint8_t, kPackedBytes> packed{};
    for (int op = 0; op < 6; ++op) {
        uint8_t *p = packed.data() + 17 * op;
        const uint8_t *o = v.data.data() + kOpBytes * op;
        std::copy(o, o + 11, p);
        p[11] = static_cast<uint8_t>(o[LeftCurve] | o[RightCurve] << 2);
        p[12] = static_cast<uint8_t>(o[RateScaling] | o[Detune] << 3);
        p[13] = static_cast<uint8_t>(o[AmpModSens] | o[VelocitySens] << 2);
        p[14] = o[OutputLevel];
        p[15] = static_cast<uint8_t>(o[OscMode] | o[Coarse] << 1);
        p[16] = o[Fine];
    }
    const uint8_t *f = v.data.data() + kVoiceFields;
    std::copy(f, f + 8, packed.data() + 102);
    packed[110] = f[AlgorithmNumber];
    packed[111] = static_cast<uint8_t>(f[Feedback] | f[OscKeySync] << 3);
    packed[112] = f[LfoSpeed];
    packed[113] = f[LfoDelay];
    packed[114] = f[LfoPitchDepth];
    packed[115] = f[LfoAmpDepth];
    packed[116] = static_cast<uint8_t>(f[LfoKeySync] | f[LfoWave] << 1 | f[PitchModSens] << 4);
    packed[117] = f[Transpose];
    std::copy(f + Name, f + Name + kNameBytes, packed.data() + 118);
    return packed;
}

namespace {

// A dump's message: its header (format and byte count), the data, its checksum and the end.
std::vector<uint8_t> dumpMessage(uint8_t format, const std::vector<uint8_t> &data) {
    std::vector<uint8_t> m{0xf0, 0x43, 0x00, format, static_cast<uint8_t>(data.size() >> 7 & 0x7f),
                           static_cast<uint8_t>(data.size() & 0x7f)};
    m.insert(m.end(), data.begin(), data.end());
    unsigned sum = 0;
    for (uint8_t b : data)
        sum += b;
    m.push_back(static_cast<uint8_t>((128 - (sum & 0x7f)) & 0x7f));
    m.push_back(0xf7);
    return m;
}

} // namespace

std::vector<uint8_t> bankSysex(const std::vector<Voice> &voices) {
    std::vector<uint8_t> data;
    for (int i = 0; i < kBankVoices; ++i) {
        const auto packed = packVoice(i < static_cast<int>(voices.size()) ? voices[i] : initVoice());
        data.insert(data.end(), packed.begin(), packed.end());
    }
    return dumpMessage(9, data);
}

std::vector<uint8_t> voiceSysex(const Voice &voice) {
    const Voice v = clamped(voice);
    return dumpMessage(0, std::vector<uint8_t>(v.data.begin(), v.data.end()));
}

std::vector<Voice> parseSysex(const uint8_t *bytes, size_t size) {
    std::vector<Voice> voices;
    auto bank = [&](const uint8_t *data) {
        for (int i = 0; i < kBankVoices; ++i)
            voices.push_back(unpackVoice(data + kPackedBytes * i));
    };
    bool messages = false;
    for (size_t at = 0; at < size;) {
        if (bytes[at] != 0xf0) {
            ++at;
            continue;
        }
        messages = true;
        size_t end = at + 1;
        while (end < size && bytes[end] != 0xf7)
            ++end;
        const uint8_t *m = bytes + at;
        const size_t length = end - at; // without its end
        // Yamaha's, a bulk dump (sub-status 0, any channel): a 32-voice bank (format 9) or a single voice (format 0).
        if (length >= 6 && m[1] == 0x43 && (m[2] & 0xf0) == 0) {
            const size_t data = length - 6;
            if (m[3] == 9 && data >= kBankVoices * kPackedBytes) {
                bank(m + 6);
            } else if (m[3] == 0 && data >= kVoiceBytes) {
                Voice v;
                std::copy(m + 6, m + 6 + kVoiceBytes, v.data.begin());
                voices.push_back(clamped(v));
            }
        }
        at = end + 1;
    }
    if (!messages && size == kBankVoices * kPackedBytes)
        bank(bytes);
    return voices;
}

void toPatch(const Voice &dxVoice, ParamValues &p, UiLayout &layout) {
    const Voice voice = clamped(dxVoice);
    const ParamTable &table = paramTable();
    for (int i = 0; i < kParamCount; ++i)
        p[i] = table[i].def;
    layout = UiLayout{};
    PatchController controller(p, layout);
    RoutingModel routing(controller);
    ModulationModel modulation(controller);

    const Algorithm &algorithm = kAlgorithms[voice.voice(AlgorithmNumber)];
    routing.applyAlgorithm(voice.voice(AlgorithmNumber)); // the six operators' 32 come first
    p[paramIndex(GlobalParam::FmAmount)] = kFmAmount;
    p[paramIndex(GlobalParam::Pitch)] = voice.voice(Transpose) - 24.0;

    // The DX7's detune law, across the keys from A0 (where its steps are widest) to F#8: the note source's curve, one
    // for every detuned operator, each taking it at its own step (see detuneCentsAt()). It goes by the key played, as
    // the note source does, not the pitch the voice's Transpose (the global Pitch) moves it to.
    const double a0Hz = hzOfPitch(21.0);
    bool detuned = false;
    for (int op = 0; op < kOps; ++op)
        detuned = detuned || (voice.op(op + 1, OscMode) == 0 && voice.op(op + 1, Detune) != 7);
    if (detuned) {
        p[paramIndex(NoteParam::Low)] = 21.0;
        p[paramIndex(NoteParam::High)] = 114.0;
        const int curve = paramIndex(NoteParam::Curve);
        p[curve] = kDetunePoints;
        for (int i = 0; i < kDetunePoints; ++i) {
            const double x = static_cast<double>(i) / (kDetunePoints - 1);
            const double hz = hzOfPitch(21.0 + x * (114.0 - 21.0));
            setPoint(p, curve, i, x, 2.0 * detuneCentsAt(hz) / detuneCentsAt(a0Hz) - 1.0, 0.0);
        }
    }

    // Each operator's gain at its full output level (2 at 127, see RateEnvelope::outputGain()), and what it modulates
    // and puts out. The output level itself is its EnvOut, which scales all of this and sets its envelope's timing.
    std::array<double, kOps> full{};
    std::array<std::vector<std::pair<int, double>>, kOps> levels; // (param, value at velocity 100)
    double heard = 0.0;
    for (int op = 0; op < kOps; ++op) {
        const int dxOp = op + 1;
        full[op] = voice.op(dxOp, OutputLevel) > 0
                       ? kFullGain * RateEnvelope::outputGain(scaledLevel(voice.op(dxOp, OutputLevel)))
                       : 0.0;
        if (algorithm.carriers >> op & 1) {
            levels[op].push_back({outParam(op), kFullGain / 2.0 / kCarrierHeadroom});
            heard += (full[op] / 2.0) * (full[op] / 2.0);
        }
        for (int to = 0; to < kOps; ++to) {
            const int fb = voice.voice(Feedback);
            const bool feedback = op == algorithm.feedbackFrom && to == algorithm.feedbackTo;
            double amount = 0.0;
            if (feedback && to == op) { // phase from the average of its last two samples, 2^(fb - 8) of it
                amount = fb > 0 ? std::sqrt(std::exp2(fb - 7.0) * kFullGain / kFmAmount) : 0.0;
                p[feedbackModeIndex(op)] = static_cast<double>(FeedbackMode::Dx7); // at the DX7's rate, as it runs
            }
            else if (feedback) // round a loop, into an operator up its stack: kLoopFeedback of the same
                amount = fb > 0 ? std::sqrt(2.0 * std::numbers::pi * kLoopFeedback * std::exp2(fb - 8.0) * kFullGain /
                                            (8.0 * kFmAmount))
                                : 0.0;
            else if (algorithm.mods[to] >> op & 1) // its gain, in cycles of phase, into a route's 8 radians
                amount = std::sqrt(2.0 * std::numbers::pi * kFullGain / (8.0 * kFmAmount));
            else
                continue;
            levels[op].push_back({routeParam(op, to), std::min(amount, 1.0)});
        }
        for (const auto &[param, value] : levels[op])
            p[param] = value;

        // Its pitch.
        const int coarse = voice.op(dxOp, Coarse), fine = voice.op(dxOp, Fine), detune = voice.op(dxOp, Detune);
        if (voice.op(dxOp, OscMode) == 1) {
            double hz = std::pow(10.0, (coarse & 3) + fine / 100.0);
            if (detune > 7)
                hz *= std::exp2((detune - 7) * 13457.0 / (1 << 24));
            const bool high = hz > kMaxFixedFreq;
            p[paramIndex(op, OpParam::Fixed)] = 1.0;
            p[paramIndex(op, OpParam::FixedMult)] = high ? 4.0 : 3.0; // x10, x1
            p[paramIndex(op, OpParam::FixedFreq)] = normFromFixedFreq(high ? hz / 10.0 : hz);
        } else {
            const double ratio = (coarse == 0 ? 0.5 : coarse) * (1.0 + fine / 100.0);
            p[paramIndex(op, OpParam::Ratio)] = normFromRatio(ratio);
            // Its detune, by the law at this note: the note source's curve (see above), at this operator's step.
            if (detune != 7)
                modulate(p, kNoteSource, paramIndex(op, OpParam::Detune),
                         (detune - 7) * detuneCentsAt(a0Hz) / 100.0); // 100 cents is Detune's whole range
        }
        if (voice.voice(OscKeySync) == 0) // free-running oscillators: each note starts them anywhere
            p[paramIndex(op, OpParam::PhaseRandom)] = 1.0;

        // Its keyboard level scaling: the DX7 moves an operator's level from 17 notes over its break point in steps of
        // three keys, a linear side 0.0803 levels (0.75 dB) a step per unit of depth, an exponential one from 1/8 of
        // that, doubling all it moved every octave past the first, as keyScaleDb()'s Exp does. A side that lifts keeps
        // its slope: the engine puts the scaling in the operator's levels and stops them at the DX7's top level (127 on
        // its scale), as the chip does, so it reaches no higher there, and the break is the key as played (the engine
        // scales the note transposed by Pitch, as the chip scales its key).
        const double breakAt = voice.op(dxOp, BreakPoint) + 17.0;
        auto side = [&](int depth, int curve) {
            const bool exp = curve == 1 || curve == 2; // -LIN, -EXP, +EXP, +LIN
            double db = 0.75 * depth * (exp ? 4.0 * 329.0 / 32768.0 : 4.0 * 329.0 / 4096.0); // an octave out
            if (curve < 2)
                db = -db;
            return std::pair{std::clamp(db, -kMaxKeyDepthDb, kMaxKeyDepthDb),
                             static_cast<double>(exp ? KeyCurve::Exp : KeyCurve::Linear)};
        };
        const auto [leftDb, leftCurve] = side(voice.op(dxOp, LeftDepth), voice.op(dxOp, LeftCurve));
        const auto [rightDb, rightCurve] = side(voice.op(dxOp, RightDepth), voice.op(dxOp, RightCurve));
        p[paramIndex(op, OpParam::KeyBreak)] = std::clamp(breakAt, 0.0, 127.0);
        p[paramIndex(op, OpParam::KeyLeftDepth)] = leftDb;
        p[paramIndex(op, OpParam::KeyRightDepth)] = rightDb;
        p[paramIndex(op, OpParam::KeyLeftCurve)] = leftCurve;
        p[paramIndex(op, OpParam::KeyRightCurve)] = rightCurve;

        // Its envelope, as the DX7's: its rates and levels, and its rate scaling (see RateEnvelope).
        p[paramIndex(op, OpParam::EnvMode)] = static_cast<double>(OpEnvMode::Rates);
        for (int k = 0; k < 4; ++k) {
            p[paramIndex(op, static_cast<OpParam>(static_cast<int>(OpParam::EnvRate1) + k))] =
                voice.op(dxOp, static_cast<OpField>(Rate1 + k));
            p[paramIndex(op, static_cast<OpParam>(static_cast<int>(OpParam::EnvLevel1) + k))] =
                voice.op(dxOp, static_cast<OpField>(Level1 + k));
        }
        p[paramIndex(op, OpParam::EnvRateScale)] = voice.op(dxOp, RateScaling);
        // Its output level, on the chip's scaled scale (0-127, shown as its 0-99): the operator's gain, and the level
        // its envelope's levels sit on, so a level's segment takes as long as the chip's does from this operator's own
        // top (a quiet operator's attack shorter than a full output level's).
        p[paramIndex(op, OpParam::EnvOut)] = scaledLevel(voice.op(dxOp, OutputLevel));
    }
    // The DX7's velocity curve, in the velocity source's curve, and each operator's sensitivity a slot of it on its
    // output level: at sensitivity 7 the curve moves EnvOut by the chip's units, 127 * 8 / 7 of them at its ends, and
    // a less sensitive operator's slot is that much shallower. An operator at output level 0 takes no slot: its Out is
    // nothing, as it was before (the chip's velocity can lift one, which FMVibe's level domain doesn't).
    bool sensitive = false;
    for (int op = 0; op < kOps; ++op)
        sensitive = sensitive || (voice.op(op + 1, VelocitySens) > 0 && voice.op(op + 1, OutputLevel) > 0);
    if (sensitive) {
        p[paramIndex(VelocityParam::Bipolar)] = 1.0;
        const int curve = paramIndex(VelocityParam::Curve);
        p[curve] = kVelocityPoints;
        for (int i = 0; i < kVelocityPoints; ++i) {
            const double x = static_cast<double>(i) / (kVelocityPoints - 1);
            const double units = RateEnvelope::velocityValue(x * 127.0) - RateEnvelope::velocityValue(100.0);
            setPoint(p, curve, i, x, std::clamp(units / kVelocityHalfSpan, -1.0, 1.0), 0.0);
        }
        for (int op = 0; op < kOps; ++op) {
            const int sens = voice.op(op + 1, VelocitySens);
            if (sens > 0 && voice.op(op + 1, OutputLevel) > 0)
                modulate(p, kVelocitySource, paramIndex(op, OpParam::EnvOut), sens / 7.0);
        }
    }
    // The carriers together about as loud as one at full level, and their headroom made up.
    const ParamDef &volume = table[paramIndex(GlobalParam::Volume)];
    p[paramIndex(GlobalParam::Volume)] =
        std::clamp(volume.def + 20.0 * std::log10(kCarrierHeadroom) - 10.0 * std::log10(std::max(heard, 1.0)),
                   volume.min, volume.max);

    // The LFO: one for the pitch, one for the level (each source swinging its targets one way or both), faded in
    // after the delay by a one-shot curve as their aux.
    const int wave = voice.voice(LfoWave);
    const double hz = lfoHz(voice.voice(LfoSpeed));
    const bool free = voice.voice(LfoKeySync) == 0;
    const double pitch = lfoPitchSemitones(voice.voice(LfoPitchDepth), voice.voice(PitchModSens));
    bool amp = false;
    for (int op = 0; op < kOps; ++op)
        amp = amp || (voice.op(op + 1, AmpModSens) > 0 && voice.voice(LfoAmpDepth) > 0 && full[op] > 0.0);
    int delay = -1;
    if (const auto [wait, fade] = lfoDelay(voice.voice(LfoDelay)); (pitch > 0.0 || amp) && wait + fade > 0.0) {
        delay = modulation.addSource(SourceType::Curve);
        if (delay >= 0) {
            // Silent, fading in and then holding in a loop at its end (the last tenth): one for every voice, every key
            // starting it again, as the DX7's delay is.
            p[paramIndex(delay, SourceParam::Sync)] = 0.0;
            p[paramIndex(delay, SourceParam::Global)] = 1.0;
            const double cycle = (wait + fade) / 0.9;
            p[paramIndex(delay, SourceParam::Rate)] = std::clamp(normFromRate(1.0 / cycle), 0.0, 1.0);
            p[paramIndex(delay, SourceParam::LoopStart)] = 0.9;
            p[paramIndex(delay, SourceParam::LoopEnd)] = 1.0;
            const int shape = shapeCountIndex(delay);
            p[shape] = 4.0;
            setPoint(p, shape, 0, 0.0, -1.0, 0.0);
            setPoint(p, shape, 1, 0.9 * wait / (wait + fade), -1.0, 0.0);
            setPoint(p, shape, 2, 0.9, 1.0, 0.0);
            setPoint(p, shape, 3, 1.0, 1.0, 0.0);
        }
    }
    // The DX7's LFO as two sources: one on the pitch, swinging it both ways, and one, unipolar, turning the levels
    // down as the DX7's turns them down, at its trough. Each wave starts where the DX7 starts it (see kPitchLfoPhase).
    auto lfo = [&](bool bipolar) {
        const bool random = wave == 5;
        // The DX7 turns an operator down the most where its LFO is lowest, so the level's LFO is the pitch's upside
        // down, which the slot's depth, turning one way only, can't do: half a cycle on for the waves that are
        // symmetric (below), an LFO's Saw, rising, for a saw down, and for a saw up a Curve source falling from its top
        // to its foot across the cycle, unipolar.
        const bool fall = !bipolar && wave == 2;
        const int s = modulation.addSource(random ? SourceType::Random : fall ? SourceType::Curve : SourceType::Lfo);
        if (s < 0)
            return s;
        static constexpr LfoShape kShapes[5] = {LfoShape::Triangle, LfoShape::Saw, LfoShape::Saw, LfoShape::Square,
                                                LfoShape::Sine};
        p[paramIndex(s, SourceParam::Sync)] = 0.0;
        p[paramIndex(s, SourceParam::Rate)] = std::clamp(normFromRate(hz), 0.0, 1.0);
        // Key sync on, every note starts it again for every voice, as the DX7's one LFO is; off, it runs free.
        p[paramIndex(s, free ? SourceParam::Free : SourceParam::Global)] = 1.0;
        if (fall) {
            const int shape = shapeCountIndex(s);
            p[shape] = 2.0;
            setPoint(p, shape, 0, 0.0, 1.0, 0.0);
            setPoint(p, shape, 1, 1.0, -1.0, 0.0);
            // Unipolar, as the DX7's level LFO is: from its top down to its foot across the cycle, so it turns the
            // operator down by as much as its trough says and back to its level, never above it.
            p[paramIndex(s, SourceParam::Unipolar)] = 1.0;
        } else if (random) {
            p[paramIndex(s, SourceParam::RandomChaos)] = 1.0;
            p[paramIndex(s, SourceParam::RandomSmooth)] = 0.0;
            p[paramIndex(s, SourceParam::Bipolar)] = bipolar ? 1.0 : 0.0;
        } else {
            p[paramIndex(s, SourceParam::Shape)] = static_cast<double>(kShapes[wave]);
            p[paramIndex(s, SourceParam::Unipolar)] = bipolar ? 0.0 : 1.0;
            // Where each wave starts under key sync, as the DX7 starts it (see kPitchLfoPhase): on the levels it is
            // turned over, so the pitch's top is the levels' foot.
            p[paramIndex(s, SourceParam::Phase)] = bipolar ? kPitchLfoPhase[wave] : kLevelLfoPhase[wave];
        }
        return s;
    };
    // The pitch bend bends the fixed operators too, as on the DX7, through their own Pitch, which the global one leaves
    // alone (as wide, 96 semitones, so the same depth); the LFO's vibrato and the pitch envelope don't, as on the DX7,
    // where a fixed operator answers to the bend alone.
    std::vector<int> fixedPitch;
    for (int op = 0; op < kOps; ++op)
        if (voice.op(op + 1, OscMode) == 1)
            fixedPitch.push_back(paramIndex(op, OpParam::Transpose));
    if (pitch > 0.0) {
        const int s = lfo(true); // the whole swing, half each way, on Pitch's 96 semitones
        if (s >= 0)
            modulate(p, s, paramIndex(GlobalParam::Pitch), (wave == 1 ? -2.0 : 2.0) * pitch / 96.0, 0.0, delay);
    }
    for (int target : fixedPitch)
        modulate(p, kBendSource, target, 2.0 * p[paramIndex(GlobalParam::BendRange)] / 96.0);
    // The level's LFO turns each operator down by the DX7's depth at its trough, in dB, through the operator's amp
    // modulation: the base is nothing and the LFO adds the depth where it is lowest (see OpParam::EnvAtten).
    if (amp)
        if (const int s = lfo(false); s >= 0)
            for (int op = 0; op < kOps; ++op) {
                const double db = ampDb(voice.voice(LfoAmpDepth), voice.op(op + 1, AmpModSens));
                if (db <= 0.0 || full[op] <= 0.0)
                    continue;
                const int at = paramIndex(op, OpParam::EnvAtten);
                p[at] = 0.0;
                modulate(p, s, at, db / kMaxDxAmpDb, 0.0, delay);
            }

    // The pitch envelope: a curve held at L3 while the key is down, on Pitch, whose 96 semitones it swings half each
    // way, bipolar.
    bool bends = false;
    for (int i = 0; i < 4; ++i)
        bends = bends || voice.voice(static_cast<VoiceField>(PitchLevel1 + i)) != 50;
    if (bends) {
        const int s = modulation.addSource(SourceType::Curve);
        if (s >= 0) {
            std::array<double, 5> semis{}, at{};
            semis[0] = pitchEnvSemitones(voice.voice(static_cast<VoiceField>(PitchLevel1 + 3)));
            for (int i = 0; i < 4; ++i) {
                semis[i + 1] = pitchEnvSemitones(voice.voice(static_cast<VoiceField>(PitchLevel1 + i)));
                const double octaves = std::abs(semis[i + 1] - semis[i]) / 12.0;
                at[i + 1] = at[i] + octaves / pitchEnvSpeed(voice.voice(static_cast<VoiceField>(PitchRate1 + i)));
            }
            const double length = std::clamp(at[4], 1.0 / kMaxRate, 1.0 / kMinRate);
            const double span = std::max(at[4], 1e-9);
            const int shape = shapeCountIndex(s);
            p[shape] = 4.0; // the last segment wraps round to the first point, L4
            for (int i = 0; i < 4; ++i)
                setPoint(p, shape, i, at[4] > 0.0 ? at[i] / span : i / 4.0, semis[i] / 48.0, 0.0);
            const double hold = at[4] > 0.0 ? at[3] / span : 0.75;
            p[paramIndex(s, SourceParam::Unipolar)] = 0.0;
            p[paramIndex(s, SourceParam::Sync)] = 0.0;
            p[paramIndex(s, SourceParam::Rate)] = std::clamp(normFromRate(1.0 / length), 0.0, 1.0);
            p[paramIndex(s, SourceParam::CurveSustain)] = 1.0;
            p[paramIndex(s, SourceParam::LoopStart)] = hold;
            p[paramIndex(s, SourceParam::LoopEnd)] = hold;
            modulate(p, s, paramIndex(GlobalParam::Pitch), 1.0); // ratio operators alone: a fixed one ignores it
        }
    }
    controller.clearHistory();
}

std::vector<Preset> presetsOf(const uint8_t *bytes, size_t size, const std::string &bank) {
    const std::vector<Voice> voices = parseSysex(bytes, size);
    std::vector<Preset> presets;
    auto values = std::make_unique<ParamValues>();
    for (size_t i = 0; i < voices.size(); ++i) {
        UiLayout layout;
        toPatch(voices[i], *values, layout);
        const std::string number = (i + 1 < 10 ? "0" : "") + std::to_string(i + 1);
        // The bank's name (a file's, in UTF-8) cut between whole characters.
        size_t cut = std::min(bank.size(), static_cast<size_t>(kMaxPresetDescription / 2));
        while (cut > 0 && cut < bank.size() && (static_cast<unsigned char>(bank[cut]) & 0xC0) == 0x80)
            --cut;
        const std::string source = bank.substr(0, cut);
        layout.presetInfo.description = trf(Str::PresetDx7Voice, {number, source});
        // Its name in a file's: what a file's name can't hold replaced, and its number first, so two voices of a name
        // stay apart and the bank's order holds.
        std::string name = voices[i].name();
        for (char &c : name)
            if (std::strchr("\\/:*?\"<>|", c))
                c = '-';
        while (!name.empty() && (name.back() == '.' || name.back() == ' '))
            name.pop_back();
        Preset preset{name.empty() ? number : number + " " + name, {}};
        clap_ostream_t out = memoryOut(preset.bytes);
        if (writePatch(&out, *values, layout, true))
            presets.push_back(std::move(preset));
    }
    return presets;
}

} // namespace fmvibe::gui::dx7
