#include "plugin.h"

#include "hosttempo.h"
#include "params.h"
#include "plugincore.h"
#include "remotepages.h"
#include "uistrings.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <chrono>
#include <memory>
#include <new>
#include <thread>
#include <vector>

namespace fmvibe {

namespace {

const char *const kFeatures[] = {
    CLAP_PLUGIN_FEATURE_INSTRUMENT,
    CLAP_PLUGIN_FEATURE_SYNTHESIZER,
    CLAP_PLUGIN_FEATURE_STEREO,
    nullptr,
};

#ifdef _WIN32
constexpr const char *kWindowApi = CLAP_WINDOW_API_WIN32;
inline HWND windowOf(const clap_window_t *window) { return static_cast<HWND>(window->win32); }
#else
constexpr const char *kWindowApi = CLAP_WINDOW_API_X11;
inline gui::Editor::WindowId windowOf(const clap_window_t *window) { return static_cast<gui::Editor::WindowId>(window->x11); }
#endif

// Note, param-mod and note-expression events all address voices the same way.
template <class Event>
NoteRef noteRef(const Event &ev) {
    return {ev.note_id, ev.port_index, ev.channel, ev.key};
}

// An edit made in the editor, on its way to the host as a param event.
struct EditEvent {
    enum class Type : uint8_t { Begin, Value, End };
    Type type;
    clap_id id;
    double value;
};

} // namespace

const clap_plugin_descriptor_t kDescriptor = {
    CLAP_VERSION_INIT,
    "io.github.pcdlin.fmvibe",
    kPluginName,
    kPluginVendor,
    "", // url
    "", // manual_url
    "", // support_url
    FMVIBE_VERSION,
    kPluginDescription,
    kFeatures,
};

// The CLAP plugin: the core, with CLAP's process loop, events and extensions.
class Plugin final : public PluginCore {
public:
    explicit Plugin(const clap_host_t *host);

    const clap_plugin_t *clapPlugin() const { return &plugin_; }

protected:
    void hostBeginEdit(int index) override { queueEdit(index, {EditEvent::Type::Begin, idOfIndex(index), 0.0}); }
    void hostEdit(int index, double value) override {
        queueEdit(index, {EditEvent::Type::Value, idOfIndex(index), value});
    }
    void hostEndEdit(int index) override { queueEdit(index, {EditEvent::Type::End, idOfIndex(index), 0.0}); }
    void hostValuesChanged() override {
        if (hostParams_)
            hostParams_->rescan(host_, CLAP_PARAM_RESCAN_VALUES);
    }
    void hostSectionsChanged() override {
        rebuildRemotePages();
        if (hostRemoteControls_)
            hostRemoteControls_->changed(host_);
    }
    void hostNamesChanged() override {
        if (hostParams_)
            hostParams_->rescan(host_, CLAP_PARAM_RESCAN_INFO); // takes effect at once, active or not
    }
    void hostMarkDirty() override {
        if (hostState_)
            hostState_->mark_dirty(host_);
    }
    void hostVoicesChanged() override {
        if (hostVoiceInfo_)
            hostVoiceInfo_->changed(host_);
    }
    void hostResizeEditor(uint32_t width, uint32_t height) override {
        if (!hostGui_)
            return;
        hostGui_->resize_hints_changed(host_);
        hostGui_->request_resize(host_, width, height);
    }
    void hostRequestRestart() override { host_->request_restart(host_); } // thread-safe
    void hostRequestCallback() override { host_->request_callback(host_); }
    // The host's timer-support, where it has one.
    bool hostTimer(bool on) override {
        if (!hostTimerSupport_)
            return false;
        if (on && timerId_ == CLAP_INVALID_ID && !hostTimerSupport_->register_timer(host_, kTimerMs, &timerId_))
            timerId_ = CLAP_INVALID_ID;
        else if (!on && timerId_ != CLAP_INVALID_ID) {
            hostTimerSupport_->unregister_timer(host_, timerId_);
            timerId_ = CLAP_INVALID_ID;
        }
        return !on || timerId_ != CLAP_INVALID_ID;
    }
    void hostRequestProcess() override { host_->request_process(host_); }

public:
    // The tempo control, for a host that offers FMVibe's own extension for it (fmvibe-uihost).
    bool hasTempo() const override { return hostTempo_ != nullptr; }
    double tempo() const override { return hostTempo_ ? hostTempo_->get(host_) : gui::kDefaultTempo; }
    void setTempo(double bpm) override {
        if (hostTempo_)
            hostTempo_->set(host_, gui::clampTempo(bpm));
    }

private:
    static Plugin &self(const clap_plugin_t *plugin) { return *static_cast<Plugin *>(plugin->plugin_data); }
    static const void *extension(const char *id);

    bool init();
    clap_process_status process(const clap_process_t *process);
    void handleEvent(const clap_event_header_t *ev);
    void applyTransport(const clap_event_transport_t &transport);
    void setParam(const clap_event_param_value_t &ev) { setHostValue(indexOfId(ev.param_id), ev.value, true); }
    void queueEdit(int index, const EditEvent &ev);
    // What the host's main-thread callback does: the values rescan queueEdit() put off, then onMainThread().
    void mainThread();
    void sendEdits(const clap_output_events_t *out);
    void reportEndedNotes(const clap_output_events_t *out, uint32_t frames);
    // The editor's clock, while it is shown: the host's timer, or the thread (see tickThread_).
    void startTicking();
    void stopTicking();
    void rebuildRemotePages() { // main thread; the values (about 150 KB) on the heap rather than its stack
        auto values = std::make_unique<ParamValues>();
        valuesInto(*values);
        remotePages_ = buildRemotePages(*values, uiLayout());
    }

    static const clap_plugin_audio_ports_t kAudioPorts;
    static const clap_plugin_note_ports_t kNotePorts;
    static const clap_plugin_params_t kParamsExt;
    static const clap_plugin_state_t kState;
    static const clap_plugin_remote_controls_t kRemoteControls;
    static const clap_plugin_voice_info_t kVoiceInfo;
    static const clap_plugin_latency_t kLatency;
    static const clap_plugin_gui_t kGui;
    static const clap_plugin_timer_support_t kTimerSupport;

    clap_plugin_t plugin_;
    const clap_host_t *host_;
    const clap_host_latency_t *hostLatency_ = nullptr;
    const clap_host_params_t *hostParams_ = nullptr;
    const clap_host_state_t *hostState_ = nullptr;
    const clap_host_voice_info_t *hostVoiceInfo_ = nullptr;
    const clap_host_remote_controls_t *hostRemoteControls_ = nullptr;
    const clap_host_gui_t *hostGui_ = nullptr;
    const clap_host_timer_support_t *hostTimerSupport_ = nullptr;
    const HostTempo *hostTempo_ = nullptr;
    clap_id timerId_ = CLAP_INVALID_ID; // main thread: the timer hostTimer() registered
    // The editor's clock: the host's timer where it offers one, else a thread asking for its callback, as a host
    // without timer support would leave the editor's animations standing.
    clap_id editorTimerId_ = CLAP_INVALID_ID;
    std::thread tickThread_;
    std::atomic<bool> tickRunning_{false};
    // Main thread: the remote pages, as the sections were when the host was last told (see sectionsChanged()).
    std::vector<clap_remote_controls_page_t> remotePages_;
    // Presets set every param at once, about three events each.
    SpscQueue<EditEvent, 3 * kParamCount + 1024> edits_;
    // Main thread: how many of each param's gestures went out begun, whose ends the queue keeps room for, and how
    // many in all (see queueEdit()).
    std::array<uint16_t, kParamCount> begun_{};
    size_t openGestures_ = 0;
    // Main thread: an edit didn't fit in the queue, and the host is to read every value again.
    bool rescanValues_ = false;
    std::atomic<bool> flushAsked_{false}; // the host asked to flush since the edits were last sent (see queueEdit())
    // Audio thread: the block's output events while process() runs, for what its events make the plugin tell the
    // host (a hardware mod wheel moving the Mod Wheel param).
    const clap_output_events_t *out_ = nullptr;
    uint32_t outFrames_ = 0; // and the block's length
};

Plugin::Plugin(const clap_host_t *host) : host_(host) {
    rebuildRemotePages();

    plugin_ = {
        &kDescriptor,
        this,
        [](const clap_plugin_t *p) { return self(p).init(); },
        [](const clap_plugin_t *p) {
            // The editor goes first, while this is still a Plugin: closing it may end a gesture (hostEndEdit()).
            self(p).stopTicking();
            self(p).closeEditor();
            self(p).hostTimer(false);
            delete &self(p);
        },
        [](const clap_plugin_t *p, double sampleRate, uint32_t, uint32_t) {
            Plugin &plugin = self(p);
            const int before = plugin.latency();
            if (!plugin.activate(sampleRate))
                return false;
            // The latency may only change here: the host reads it again once told.
            if (plugin.hostLatency_ && plugin.latency() != before)
                plugin.hostLatency_->changed(plugin.host_);
            return true;
        },
        [](const clap_plugin_t *p) { self(p).deactivate(); },
        [](const clap_plugin_t *) { return true; },              // start_processing
        [](const clap_plugin_t *p) { self(p).stopProcessing(); }, // stop_processing: the editor's telemetry stops
        [](const clap_plugin_t *p) { self(p).resetVoices(); },
        [](const clap_plugin_t *p, const clap_process_t *process) { return self(p).process(process); },
        [](const clap_plugin_t *, const char *id) { return extension(id); },
        [](const clap_plugin_t *p) { self(p).mainThread(); }, // see setHostValue(), loadState(), queueEdit()
    };
}

bool Plugin::init() {
    hostParams_ = static_cast<const clap_host_params_t *>(host_->get_extension(host_, CLAP_EXT_PARAMS));
    hostState_ = static_cast<const clap_host_state_t *>(host_->get_extension(host_, CLAP_EXT_STATE));
    hostVoiceInfo_ = static_cast<const clap_host_voice_info_t *>(host_->get_extension(host_, CLAP_EXT_VOICE_INFO));
    hostGui_ = static_cast<const clap_host_gui_t *>(host_->get_extension(host_, CLAP_EXT_GUI));
    hostLatency_ = static_cast<const clap_host_latency_t *>(host_->get_extension(host_, CLAP_EXT_LATENCY));
    if (hostLatency_ && !hostLatency_->changed)
        hostLatency_ = nullptr;
    hostTempo_ = static_cast<const HostTempo *>(host_->get_extension(host_, kExtHostTempo));
    if (hostTempo_ && (!hostTempo_->get || !hostTempo_->set))
        hostTempo_ = nullptr;
    startAtHostTempo();
    hostTimerSupport_ =
        static_cast<const clap_host_timer_support_t *>(host_->get_extension(host_, CLAP_EXT_TIMER_SUPPORT));
    if (hostTimerSupport_ && (!hostTimerSupport_->register_timer || !hostTimerSupport_->unregister_timer))
        hostTimerSupport_ = nullptr;
    hostRemoteControls_ =
        static_cast<const clap_host_remote_controls_t *>(host_->get_extension(host_, CLAP_EXT_REMOTE_CONTROLS));
    if (!hostRemoteControls_)
        hostRemoteControls_ = static_cast<const clap_host_remote_controls_t *>(
            host_->get_extension(host_, CLAP_EXT_REMOTE_CONTROLS_COMPAT));
    return true;
}

const void *Plugin::extension(const char *id) {
    if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0)
        return &kAudioPorts;
    if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0)
        return &kNotePorts;
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0)
        return &kParamsExt;
    if (std::strcmp(id, CLAP_EXT_STATE) == 0)
        return &kState;
    if (std::strcmp(id, CLAP_EXT_REMOTE_CONTROLS) == 0 || std::strcmp(id, CLAP_EXT_REMOTE_CONTROLS_COMPAT) == 0)
        return &kRemoteControls;
    if (std::strcmp(id, CLAP_EXT_VOICE_INFO) == 0)
        return &kVoiceInfo;
    if (std::strcmp(id, CLAP_EXT_LATENCY) == 0)
        return &kLatency;
    if (std::strcmp(id, CLAP_EXT_GUI) == 0)
        return &kGui;
    if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0)
        return &kTimerSupport;
    return nullptr;
}

clap_process_status Plugin::process(const clap_process_t *process) {
    if (process->audio_outputs_count < 1 || process->audio_outputs[0].channel_count < 2 ||
        !process->audio_outputs[0].data32)
        return CLAP_PROCESS_ERROR;
    if (outOfMemory()) { // a host running it though its activate failed
        std::fill_n(process->audio_outputs[0].data32[0], process->frames_count, 0.0f);
        std::fill_n(process->audio_outputs[0].data32[1], process->frames_count, 0.0f);
        process->audio_outputs[0].constant_mask = 3;
        return CLAP_PROCESS_SLEEP;
    }

    sendEdits(process->out_events);
    if (process->transport)
        applyTransport(*process->transport);
    else // a host without a transport: anchored LFOs run free
        synth().setTransport(false, 0.0, 0.0);
    beginBlock();

    clap_audio_buffer_t &output = process->audio_outputs[0];
    output.constant_mask = 0;
    float *left = output.data32[0];
    float *right = output.data32[1];

    // Render up to each event's timestamp, then apply it: sample-accurate notes and automation.
    const clap_input_events_t *in = process->in_events;
    const uint32_t frames = process->frames_count;
    const uint32_t eventCount = in->size(in);
    uint32_t cursor = 0;
    out_ = process->out_events;
    outFrames_ = frames;
    for (uint32_t i = 0; i <= eventCount; ++i) {
        const clap_event_header_t *ev = i < eventCount ? in->get(in, i) : nullptr;
        const uint32_t until = ev ? std::min(ev->time, frames) : frames;
        if (until > cursor) {
            render(left + cursor, right + cursor, until - cursor);
            cursor = until;
        }
        if (ev)
            handleEvent(ev);
    }
    out_ = nullptr;

    reportEndedNotes(process->out_events, frames);
    endBlock();
    // Asleep, the host stops calling until its next event: also not while the editor shows an LFO running on its own.
    // Nor while the sequencer may start notes of its own, from the host's transport or a key held, nor while a Follower
    // on the Master input still falls.
    return synth().activeVoiceCount() > 0 || synth().effectsRinging() || synth().sequencerAwake() ||
                   synth().followersFalling() || editorWantsProcessing()
               ? CLAP_PROCESS_CONTINUE
                                                                                                : CLAP_PROCESS_SLEEP;
}

void Plugin::applyTransport(const clap_event_transport_t &transport) {
    if (transport.flags & CLAP_TRANSPORT_HAS_TEMPO)
        synth().setTempo(transport.tempo);
    // Where it plays, for anchored LFOs: a timeline the host doesn't give is worked out from the other at its tempo.
    const bool beats = (transport.flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE) != 0;
    const bool seconds = (transport.flags & CLAP_TRANSPORT_HAS_SECONDS_TIMELINE) != 0;
    const double tempo = synth().hostTempo();
    const double inBeats = static_cast<double>(transport.song_pos_beats) / CLAP_BEATTIME_FACTOR;
    const double inSeconds = static_cast<double>(transport.song_pos_seconds) / CLAP_SECTIME_FACTOR;
    synth().setTransport((transport.flags & CLAP_TRANSPORT_IS_PLAYING) != 0 && (beats || seconds),
                         beats ? inBeats : inSeconds * tempo / 60.0, seconds ? inSeconds : inBeats * 60.0 / tempo);
}

void Plugin::handleEvent(const clap_event_header_t *ev) {
    if (ev->space_id != CLAP_CORE_EVENT_SPACE_ID)
        return;

    Synth &synth = this->synth();
    switch (ev->type) {
    case CLAP_EVENT_NOTE_ON: {
        const auto &note = *reinterpret_cast<const clap_event_note_t *>(ev);
        synth.noteOn(noteRef(note), note.velocity);
        break;
    }
    case CLAP_EVENT_NOTE_OFF:
        synth.noteOff(noteRef(*reinterpret_cast<const clap_event_note_t *>(ev)));
        break;
    case CLAP_EVENT_NOTE_CHOKE:
        synth.choke(noteRef(*reinterpret_cast<const clap_event_note_t *>(ev)));
        break;
    case CLAP_EVENT_NOTE_EXPRESSION: {
        const auto &expr = *reinterpret_cast<const clap_event_note_expression_t *>(ev);
        synth.noteExpression(noteRef(expr), expr.expression_id, expr.value);
        break;
    }
    case CLAP_EVENT_PARAM_VALUE:
        setParam(*reinterpret_cast<const clap_event_param_value_t *>(ev));
        break;
    case CLAP_EVENT_TRANSPORT:
        applyTransport(*reinterpret_cast<const clap_event_transport_t *>(ev));
        break;
    case CLAP_EVENT_PARAM_MOD: {
        const auto &mod = *reinterpret_cast<const clap_event_param_mod_t *>(ev);
        synth.paramMod(indexOfId(mod.param_id), noteRef(mod), mod.amount);
        break;
    }
    case CLAP_EVENT_MIDI_SYSEX: { // MTS SysEx retunes the synth (see PluginCore::playSysEx())
        const auto &sysex = *reinterpret_cast<const clap_event_midi_sysex_t *>(ev);
        playSysEx(sysex.buffer, sysex.size);
        break;
    }
    case CLAP_EVENT_MIDI: {
        const auto &midi = *reinterpret_cast<const clap_event_midi_t *>(ev);
        const uint8_t status = midi.data[0] & 0xF0;
        const NoteRef note{-1, static_cast<int16_t>(midi.port_index), static_cast<int16_t>(midi.data[0] & 0x0F),
                           static_cast<int16_t>(midi.data[1])};
        if (status == 0x90 && midi.data[2] > 0)
            synth.noteOn(note, midi.data[2] / 127.0);
        else if (status == 0x80 || status == 0x90)
            synth.noteOff(note);
        else if (status == 0xE0)
            synth.pitchBend(note.channel, ((midi.data[2] << 7 | midi.data[1]) - 8192) / 8192.0);
        else if (status == 0xB0) {
            const int controller = midi.data[1] & 0x7F;
            const double value = (midi.data[2] & 0x7F) / 127.0;
            synth.controlChange(note.channel, controller, value);
            if (controller == 1 && playModWheel(value) && out_) { // a hardware mod wheel: the Mod Wheel param follows
                clap_event_param_value_t moved{};
                moved.header = {sizeof(moved), ev->time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
                moved.header.time = std::min(ev->time, outFrames_ > 0 ? outFrames_ - 1 : 0);
                moved.param_id = idOfIndex(paramIndex(GlobalParam::ModWheel));
                moved.note_id = -1;
                moved.port_index = moved.channel = moved.key = -1;
                moved.value = value;
                out_->try_push(out_, &moved.header);
            }
        }
        else if (status == 0xD0)
            synth.channelPressure(note.channel, (midi.data[1] & 0x7F) / 127.0);
        else if (status == 0xA0)
            synth.polyPressure(note, (midi.data[2] & 0x7F) / 127.0);
        break;
    }
    }
}

// Main thread.
void Plugin::queueEdit(int index, const EditEvent &ev) {
    // The value itself is already stored; the event tells the host about it. The queue keeps room for the end of
    // each gesture begun, so the host is never left inside one, and a gesture whose begin didn't fit goes without
    // its end. An edit that doesn't fit has the host read every value again instead, once for all of them, when it
    // calls back (a large undo may not fit by thousands).
    bool queued = false;
    switch (ev.type) {
    case EditEvent::Type::Begin: // room for itself, and for its end with the others'
        queued = begun_[index] < UINT16_MAX && edits_.room() >= openGestures_ + 2 && edits_.push(ev);
        if (queued) {
            ++begun_[index];
            ++openGestures_;
        }
        break;
    case EditEvent::Type::Value:
        queued = edits_.room() >= openGestures_ + 1 && edits_.push(ev);
        break;
    case EditEvent::Type::End:
        if (begun_[index] == 0)
            return; // its begin didn't go out
        --begun_[index];
        --openGestures_;
        queued = edits_.push(ev); // the room kept for it
        break;
    }
    if (!queued) {
        if (!rescanValues_) {
            rescanValues_ = true;
            hostRequestCallback();
        }
        return;
    }
    // Once until the host takes the edits: thousands at once (a preset, a large undo) need only the one.
    if (hostParams_ && !flushAsked_.exchange(true))
        hostParams_->request_flush(host_);
}

void Plugin::mainThread() {
#ifndef _WIN32
    if (gui::Editor *window = editor())
        window->pump(); // the display's events, the poll, a dialog's answer, painted
#endif
    if (rescanValues_) {
        rescanValues_ = false;
        if (hostParams_)
            hostParams_->rescan(host_, CLAP_PARAM_RESCAN_VALUES);
    }
    onMainThread();
}

// Audio thread, or flush() which never runs alongside it.
void Plugin::sendEdits(const clap_output_events_t *out) {
    flushAsked_.store(false); // an edit queued from here on asks again; one queued before goes out below
    EditEvent ev;
    int64_t now = -1;
    while (edits_.pop(ev)) {
        if (ev.type == EditEvent::Type::Value) {
            if (now < 0)
                now = steadyMs();
            told(indexOfId(ev.id), now);
            clap_event_param_value_t value{};
            value.header = {sizeof(value), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
            value.param_id = ev.id;
            value.note_id = -1;
            value.port_index = -1;
            value.channel = -1;
            value.key = -1;
            value.value = ev.value;
            out->try_push(out, &value.header);
        } else {
            clap_event_param_gesture_t gesture{};
            gesture.header = {sizeof(gesture), 0, CLAP_CORE_EVENT_SPACE_ID,
                              static_cast<uint16_t>(ev.type == EditEvent::Type::Begin
                                                        ? CLAP_EVENT_PARAM_GESTURE_BEGIN
                                                        : CLAP_EVENT_PARAM_GESTURE_END),
                              0};
            gesture.param_id = ev.id;
            out->try_push(out, &gesture.header);
        }
    }
}

void Plugin::reportEndedNotes(const clap_output_events_t *out, uint32_t frames) {
    // A host without note ids keeps one voice per port/channel/key: if that key was struck again later in this
    // block, its voice is still alive (see Synth::isActive()).
    for (const NoteRef &note : synth().endedNotes()) {
        if (synth().isActive(note))
            continue;
        clap_event_note_t ev{};
        ev.header.size = sizeof(ev);
        ev.header.time = frames > 0 ? frames - 1 : 0;
        ev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        ev.header.type = CLAP_EVENT_NOTE_END;
        ev.note_id = note.noteId;
        ev.port_index = note.port;
        ev.channel = note.channel;
        ev.key = note.key;
        out->try_push(out, &ev.header);
    }
    // endBlock() clears them
}

const clap_plugin_audio_ports_t Plugin::kAudioPorts = {
    [](const clap_plugin_t *, bool isInput) -> uint32_t { return isInput ? 0 : 1; },
    [](const clap_plugin_t *, uint32_t index, bool isInput, clap_audio_port_info_t *info) {
        if (isInput || index != 0)
            return false;
        *info = {};
        info->id = 0;
        std::snprintf(info->name, sizeof(info->name), "%s", tr(Str::PortOutput));
        info->flags = CLAP_AUDIO_PORT_IS_MAIN;
        info->channel_count = 2;
        info->port_type = CLAP_PORT_STEREO;
        info->in_place_pair = CLAP_INVALID_ID;
        return true;
    },
};

const clap_plugin_note_ports_t Plugin::kNotePorts = {
    [](const clap_plugin_t *, bool isInput) -> uint32_t { return isInput ? 1 : 0; },
    [](const clap_plugin_t *, uint32_t index, bool isInput, clap_note_port_info_t *info) {
        if (!isInput || index != 0)
            return false;
        *info = {};
        info->id = 0;
        info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI | CLAP_NOTE_DIALECT_MIDI_MPE;
        info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
        std::snprintf(info->name, sizeof(info->name), "%s", tr(Str::PortNotes));
        return true;
    },
};

const clap_plugin_params_t Plugin::kParamsExt = {
    // Only the params hosts are given (see hostParamCount()): the others are the editor's alone.
    [](const clap_plugin_t *) { return static_cast<uint32_t>(hostParamCount()); },
    [](const clap_plugin_t *p, uint32_t hostIndex, clap_param_info_t *info) {
        const int index = hostIndex < static_cast<uint32_t>(hostParamCount()) ? hostParamIndex(static_cast<int>(hostIndex))
                                                                             : -1;
        if (index < 0)
            return false;
        const ParamDef &def = paramTable()[index];
        *info = {};
        info->id = def.id;
        info->flags = def.flags;
        std::snprintf(info->name, sizeof(info->name), "%s", self(p).hostName(index).c_str());
        std::snprintf(info->module, sizeof(info->module), "%s", def.module.c_str());
        info->min_value = def.min;
        info->max_value = def.max;
        info->default_value = def.def;
        return true;
    },
    [](const clap_plugin_t *p, clap_id id, double *value) {
        const int i = indexOfId(id);
        if (i < 0)
            return false;
        *value = self(p).value(i);
        return true;
    },
    [](const clap_plugin_t *, clap_id id, double value, char *out, uint32_t capacity) {
        return formatParam(indexOfId(id), value, out, capacity);
    },
    [](const clap_plugin_t *, clap_id id, const char *text, double *value) {
        return parseParam(indexOfId(id), text, value);
    },
    // Param changes while the plugin is not processing (or between blocks), and
    // the editor's edits on their way out to the host.
    [](const clap_plugin_t *p, const clap_input_events_t *in, const clap_output_events_t *out) {
        Plugin &plugin = self(p);
        // The editor's edits first, as in process(): the host's values that follow are then checked against them.
        plugin.sendEdits(out);
        const uint32_t count = in->size(in);
        for (uint32_t i = 0; i < count; ++i) {
            const clap_event_header_t *ev = in->get(in, i);
            if (ev->space_id == CLAP_CORE_EVENT_SPACE_ID && ev->type == CLAP_EVENT_PARAM_VALUE)
                plugin.setParam(*reinterpret_cast<const clap_event_param_value_t *>(ev));
        }
    },
};

const clap_plugin_state_t Plugin::kState = {
    [](const clap_plugin_t *p, const clap_ostream_t *stream) {
        try {
            return self(p).saveState(stream);
        } catch (const std::bad_alloc &) { // an exception must not reach the host, which would end with it
            return false;
        }
    },
    [](const clap_plugin_t *p, const clap_istream_t *stream) {
        try {
            const bool loaded = self(p).loadState(stream);
            if (loaded)
                self(p).clearHistory();
            return loaded;
        } catch (const std::bad_alloc &) {
            return false;
        }
    },
};

const clap_plugin_remote_controls_t Plugin::kRemoteControls = {
    [](const clap_plugin_t *p) { return static_cast<uint32_t>(self(p).remotePages_.size()); },
    [](const clap_plugin_t *p, uint32_t index, clap_remote_controls_page_t *page) {
        if (index >= self(p).remotePages_.size())
            return false;
        *page = self(p).remotePages_[index];
        return true;
    },
};

const clap_plugin_voice_info_t Plugin::kVoiceInfo = {
    [](const clap_plugin_t *p, clap_voice_info_t *info) {
        const Plugin &plugin = self(p);
        const int capacity = plugin.synth().capacity() > 0 ? plugin.synth().capacity() : plugin.voiceLimit();
        info->voice_count = static_cast<uint32_t>(std::min(plugin.voiceLimit(), capacity));
        info->voice_capacity = static_cast<uint32_t>(capacity);
        info->flags = CLAP_VOICE_INFO_SUPPORTS_OVERLAPPING_NOTES;
        return true;
    },
};

// How late the output is (see PluginCore::latency()): it changes only in activate, which the plugin asks the host for
// when an edit moves it.
const clap_plugin_latency_t Plugin::kLatency = {
    [](const clap_plugin_t *p) { return static_cast<uint32_t>(self(p).latency()); },
};

const clap_plugin_timer_support_t Plugin::kTimerSupport = {
    [](const clap_plugin_t *p, clap_id id) {
        if (id == self(p).timerId_)
            self(p).onTimer();
#ifndef _WIN32
        else if (id == self(p).editorTimerId_) {
            if (gui::Editor *editor = self(p).editor())
                editor->pump();
        }
#endif
    },
};

// The editor embedded in the host's window (Win32 on Windows, X11 on Linux); no floating windows.
const clap_plugin_gui_t Plugin::kGui = {
    [](const clap_plugin_t *, const char *api, bool isFloating) {
        return !isFloating && std::strcmp(api, kWindowApi) == 0;
    },
    [](const clap_plugin_t *, const char **api, bool *isFloating) {
        *api = kWindowApi;
        *isFloating = false;
        return true;
    },
    [](const clap_plugin_t *p, const char *api, bool isFloating) {
        return !isFloating && std::strcmp(api, kWindowApi) == 0 && self(p).openEditor();
    },
    [](const clap_plugin_t *p) {
        self(p).stopTicking();
        self(p).closeEditor();
    },
    [](const clap_plugin_t *p, double scale) {
#ifndef _WIN32
        if (gui::Editor *editor = self(p).editor())
            editor->setScale(scale);
        return true;
#else
        (void)p;
        (void)scale;
        return false; // the editor asks Windows for the DPI
#endif
    },
    [](const clap_plugin_t *p, uint32_t *width, uint32_t *height) {
        if (!self(p).editor())
            return false;
        self(p).editor()->size(*width, *height);
        return true;
    },
    [](const clap_plugin_t *) { return true; }, // can_resize
    [](const clap_plugin_t *p, clap_gui_resize_hints_t *hints) {
        hints->can_resize_horizontally = true;
        hints->can_resize_vertically = true;
        hints->preserve_aspect_ratio = true;
        hints->aspect_ratio_width = static_cast<uint32_t>(gui::View::kWidth);
        hints->aspect_ratio_height = static_cast<uint32_t>(gui::View::heightFor(self(p).uiLayout()));
        return true;
    },
    [](const clap_plugin_t *p, uint32_t *width, uint32_t *height) {
        if (self(p).editor())
            self(p).editor()->fit(*width, *height);
        else // no size to go from: the width's
            gui::Editor::constrain(*width, *height, gui::View::heightFor(self(p).uiLayout()));
        return true;
    },
    [](const clap_plugin_t *p, uint32_t width, uint32_t height) {
        return self(p).editor() && self(p).editor()->setSize(width, height);
    },
    [](const clap_plugin_t *p, const clap_window_t *window) {
        if (!self(p).editor() || std::strcmp(window->api, kWindowApi) != 0 ||
            !self(p).editor()->attach(windowOf(window)))
            return false;
        self(p).startTicking(); // the host's timer, while the editor shows
#ifndef _WIN32
        if (gui::Editor *editor = self(p).editor())
            editor->pump(); // the first frame now, not a frame later
#endif
        return true;
    },
    [](const clap_plugin_t *, const clap_window_t *) { return false; }, // set_transient: not floating
    [](const clap_plugin_t *, const char *) {},                         // suggest_title
    [](const clap_plugin_t *p) { return self(p).editor() && self(p).editor()->show(true); },
    [](const clap_plugin_t *p) { return self(p).editor() && self(p).editor()->show(false); },
};

void Plugin::startTicking() {
#ifndef _WIN32
    if (editorTimerId_ != CLAP_INVALID_ID || tickThread_.joinable())
        return;
    if (hostTimerSupport_) {
        if (hostTimerSupport_->register_timer(host_, 16, &editorTimerId_))
            return;
        editorTimerId_ = CLAP_INVALID_ID;
    }
    // No timer from the host: a thread asks for the main thread's callback, where the editor is pumped.
    tickRunning_.store(true);
    tickThread_ = std::thread([this] {
        while (tickRunning_.load(std::memory_order_relaxed)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            if (tickRunning_.load(std::memory_order_relaxed))
                host_->request_callback(host_);
        }
    });
#endif
}

void Plugin::stopTicking() {
#ifndef _WIN32
    if (hostTimerSupport_ && editorTimerId_ != CLAP_INVALID_ID) {
        hostTimerSupport_->unregister_timer(host_, editorTimerId_);
        editorTimerId_ = CLAP_INVALID_ID;
    }
    tickRunning_.store(false);
    if (tickThread_.joinable())
        tickThread_.join();
#endif
}

const clap_plugin_t *createPlugin(const clap_host_t *host) {
    return (new Plugin(host))->clapPlugin();
}

} // namespace fmvibe
