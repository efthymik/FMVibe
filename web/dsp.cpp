// The browser demo's audio side: the synth behind a few C functions, which web/site/worklet.js calls from the
// AudioWorklet. It does what Plugin::process() and Plugin::activate() do for a host, with the editor's
// edits and notes arriving as messages instead of CLAP events. Built as a standalone wasm module, with no
// Emscripten JS around it, since that doesn't run in a worklet.

#include "params.h"
#include "synth.h"

#include <emscripten/emscripten.h>

#include <algorithm>
#include <cmath>

using namespace fmvibe;

namespace {

constexpr int kMaxFrames = 4096; // a render quantum is 128 frames, but browsers may pick others

Synth synth;
ParamValues values{};
float left[kMaxFrames];
float right[kMaxFrames];
Telemetry telemetry{};
double sampleRate = 48000.0;
int oversampling = 2;
bool previewOnLoad = false; // the Play button to be pressed after the next block (see dsp_restart())

int voiceLimit() {
    return std::clamp(static_cast<int>(std::lround(values[paramIndex(GlobalParam::Voices)])), 1, kMaxVoices);
}

void applyPlayMode() {
    auto on = [](GlobalParam p) { return values[paramIndex(p)] >= 0.5; };
    synth.setPlayMode(on(GlobalParam::Mono), on(GlobalParam::Legato), on(GlobalParam::GlideAlways));
}

} // namespace

extern "C" {

// The param values, for the page to fill before dsp_init().
EMSCRIPTEN_KEEPALIVE double *dsp_values() {
    return values.data();
}

EMSCRIPTEN_KEEPALIVE int dsp_param_count() {
    return kParamCount;
}

// A patch loaded (as the sound starts, and whenever the page loads an example or Init): what played stops. The page's
// transport, standing in for a host's, is stopped, so a sequencer set to Host plays only by its Play button, and anchored LFOs run
// free. So a patch whose sequencer is on and set to Host has its Play button pressed, its pattern playing from its
// loop's start; any other stops what the button played. The button is pressed once the patch's first block has been
// rendered (see dsp_render()), since the sequencer takes it only once it has read that the patch switches it on.
EMSCRIPTEN_KEEPALIVE void dsp_restart() {
    synth.silence(); // what played stops, as in the plugin, rather than playing on into the new patch
    synth.setTransport(false, 0.0, 0.0);
    synth.setSeqPreview(false);
    previewOnLoad = values[paramIndex(SeqParam::Enabled)] >= 0.5 &&
                    std::lround(values[paramIndex(SeqParam::Play)]) == static_cast<long>(SeqPlay::Host);
}

EMSCRIPTEN_KEEPALIVE void dsp_init(double rate, int factor) {
    sampleRate = rate;
    oversampling = factor;
    synth.prepare(sampleRate, voiceLimit(), oversampling);
    dsp_restart();
}

EMSCRIPTEN_KEEPALIVE void dsp_set(int index, double value) {
    if (index >= 0 && index < kParamCount && std::isfinite(value))
        values[index] = value;
}

// Notes from the editor's keyboard and the computer's, like MIDI notes without a note id, at a MIDI velocity; with
// `audition`, one the SEQ view plays to be heard alone, which the sequencer leaves be (see kAuditionPort).
EMSCRIPTEN_KEEPALIVE void dsp_note(int key, int on, int velocity, int audition) {
    const NoteRef note{-1, audition ? kAuditionPort : int16_t{0}, 0, static_cast<int16_t>(std::clamp(key, 0, 127))};
    if (on)
        synth.noteOn(note, std::clamp(velocity, 0, 127) / 127.0);
    else
        synth.noteOff(note);
}

// The notes the SEQ view plays to be heard alone, bent `semitones` (a note bend's point dragged in its roll).
EMSCRIPTEN_KEEPALIVE void dsp_audition_bend(double semitones) {
    if (std::isfinite(semitones))
        synth.noteExpression({-1, kAuditionPort, -1, -1}, CLAP_NOTE_EXPRESSION_TUNING, semitones);
}

// The SEQ view's Play button, from the pattern's step `from` (-1 for the loop's start; see Synth::setSeqPreview()).
EMSCRIPTEN_KEEPALIVE void dsp_seq_preview(int on, double from) {
    synth.setSeqPreview(on != 0, from);
}

// The page's tempo (BPM), standing in for a host's transport: synced LFOs, delays and sweeps follow it.
EMSCRIPTEN_KEEPALIVE void dsp_tempo(double bpm) {
    synth.setTempo(bpm);
}

EMSCRIPTEN_KEEPALIVE void dsp_scope(int op, int cycles) {
    synth.setScope(op, cycles);
}

EMSCRIPTEN_KEEPALIVE void dsp_set_oversampling(int factor) {
    oversampling = factor;
}

EMSCRIPTEN_KEEPALIVE float *dsp_left() {
    return left;
}

EMSCRIPTEN_KEEPALIVE float *dsp_right() {
    return right;
}

EMSCRIPTEN_KEEPALIVE void dsp_render(int frames) {
    frames = std::clamp(frames, 0, kMaxFrames);
    // More voices than are allocated, or a new oversampling factor, take a fresh prepare(): what a host's
    // restart does for the plugin. It allocates, so the sound stops for a moment.
    if (voiceLimit() > synth.capacity() || oversampling != synth.oversampling())
        synth.prepare(sampleRate, voiceLimit(), oversampling);
    synth.setAnalyzing(true); // the editor is always open
    synth.setVoiceLimit(voiceLimit());
    applyPlayMode();
    synth.render(left, right, static_cast<uint32_t>(frames), values);
    synth.clearEndedNotes(); // nobody to report them to
    if (previewOnLoad && frames > 0) {
        previewOnLoad = false;
        synth.setSeqPreview(true);
    }
}

// The editor's view of the newest voice, taken now; the page sends these bytes over as they are.
EMSCRIPTEN_KEEPALIVE const Telemetry *dsp_telemetry() {
    synth.telemetry(telemetry);
    return &telemetry;
}

EMSCRIPTEN_KEEPALIVE int dsp_telemetry_size() {
    return static_cast<int>(sizeof(Telemetry));
}

} // extern "C"
