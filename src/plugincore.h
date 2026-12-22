#pragma once

// What the CLAP and the VST3 plugin share: the engine and its param values, the editor's Controller (its undo
// history, presets and settings), the state's bytes and the editor window's life. Each format's plugin derives from
// it, feeds it its host's notes and values, and tells its host what the core did through the host...() hooks.

#include "gui/controller.h"
#include "gui/editor.h"
#include "mtstuning.h"
#include "presets.h"
#include "sharedtelemetry.h"
#include "state.h"
#include "synth.h"
#include "usersettings.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace fmvibe {

// Single-producer single-consumer ring buffer: editor (main thread) to audio thread.
template <class T, size_t N>
class SpscQueue {
public:
    bool push(const T &item) {
        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t next = (head + 1) % N;
        if (next == tail_.load(std::memory_order_acquire))
            return false;
        items_[head] = item;
        head_.store(next, std::memory_order_release);
        return true;
    }

    // Producer only: how many more items fit for certain (the consumer may make more room meanwhile).
    size_t room() const {
        const size_t head = head_.load(std::memory_order_relaxed);
        return (tail_.load(std::memory_order_acquire) + N - head - 1) % N;
    }

    bool pop(T &item) {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire))
            return false;
        item = items_[tail];
        tail_.store((tail + 1) % N, std::memory_order_release);
        return true;
    }

private:
    std::array<T, N> items_{};
    std::atomic<size_t> head_{0};
    std::atomic<size_t> tail_{0};
};

// The plugin's name, maker and description, as both formats report them.
inline constexpr char kPluginName[] = "FMVibe";
inline constexpr char kPluginVendor[] = "pcdlin";
inline constexpr char kPluginDescription[] = "Six-operator FM synthesizer";

// Milliseconds on the steady clock.
int64_t steadyMs();

// The user's settings file holds the editor's look as the editor sets it.
static_assert(kMaxHandleSize == gui::EditorSettings::kMaxHandleSize);

class PluginCore : public gui::Controller, public gui::PresetStore {
public:
    PluginCore();
    ~PluginCore() override;
    PluginCore(const PluginCore &) = delete;
    PluginCore &operator=(const PluginCore &) = delete;

    // gui::Controller, main thread.
    double value(int index) const override { return values_[index].load(); }
    uint64_t valuesStamp() const override { return valuesStamp_.load(std::memory_order_acquire); }
    void telemetry(Telemetry &out) const override { telemetry_.load(out); }
    gui::UiLayout &layout() override { return layout_; }
    void layoutChanged() override;
    void playNote(int note, bool on, int velocity) override;
    void auditionNote(int note, bool on) override;
    void auditionBend(double semitones) override;
    void playSeqPreview(bool on, double from = -1.0) override;
    void setScope(int op, int cycles) override {
        scopeOp_.store(op, std::memory_order_relaxed);
        scopeCycles_.store(cycles, std::memory_order_relaxed);
    }
    void setIdleLfosShown(bool shown) override;
    gui::PresetStore &presetStore() override { return *this; }

    // gui::PresetStore, main thread: the preset library (presets_) and the patch as a file.
    void resetPreset() override;
    bool loadPreset(const std::wstring &path) override;
    bool savePreset(const std::wstring &path) override;
    bool presetWritable() const override {
        return presetHasFile() && !presetFile().starts_with(PresetLibrary::kFactoryPrefix);
    }
    void choosePreset(gui::PresetDialog dialog) override;
    // Imports DX7 sysex files (see gui/dx7.h), in their names' order: each of a file's voices saved as a preset into
    // the Import folder beside the preset folder, in a folder named as the file (over the presets an earlier import of it saved),
    // and the first voice saved loaded, so the preset bar's arrows step through the rest. How many of the files had
    // voices saved: 0 where none held voices or none could be saved.
    int importDx7(const std::vector<std::wstring> &paths) override;
    std::string existingDx7Folder(const std::wstring &path) const override;
    void rescanPresets() override { // the favorites and categories other instances changed show along with their files
        presets_.rescan();
        readUserSettings();
    }
    const std::vector<gui::PresetEntry> &presets() const override { return presets_.entries(); }
    int presetIndex() const override;
    std::string presetName() const override;
    bool loadPresetAt(int index) override;
    std::wstring presetFolder() const override;
    void showPresetFile(int index) override { presets_.showFile(index); }
    std::vector<std::string> presetFolders() const override { return presets_.folders(); }
    bool makePresetFolder(const std::string &folder) override { return presets_.makeFolder(folder); }
    bool renamePresetFolder(const std::string &from, const std::string &to) override;
    bool deletePresetFolder(const std::string &folder) override;
    bool savePresetIn(const std::string &folder, const std::string &name, const gui::PresetInfo &info) override;
    bool presetExists(const std::string &folder, const std::string &name) const override;
    bool setPresetInfo(int index, const gui::PresetInfo &info) override;
    bool movePreset(int index, const std::string &folder) override;
    bool presetFavorite(int index) const override;
    void setPresetFavorite(int index, bool on) override;
    std::vector<int> recentPresets() const override;
    // Both rise only, so their sum changes whenever either does.
    uint64_t presetsRevision() const override { return presets_.scans() + userSettingsRevision(); }
    std::vector<gui::PresetCategory> userCategories() const override;
    void addUserCategory(const gui::PresetCategory &category) override;
    void removeUserCategory(const std::string &name) override;
    std::string presetAuthor() const override;
    void setPresetAuthor(const std::string &author) override;

    // gui::Controller's settings, main thread.
    int oversampling() const override { return oversampling_.load(); }
    void setOversampling(int factor) override;
    bool mpe() const override { return mpe_.load(); }
    void setMpe(bool on) override;
    int mpeBendRange() const override { return mpeBendRange_.load(); }
    void setMpeBendRange(int semitones) override;
    bool offersTuning() const override { return true; }
    bool mtsOn() const override { return mtsOn_.load(); }
    void setMtsOn(bool on) override;
    bool mtsContinuous() const override { return mtsContinuous_.load(); }
    void setMtsContinuous(bool on) override;
    gui::TuningStatus tuningStatus() const override;
    void chooseTuning(bool mapping) override;
    std::optional<std::string> loadTuningFile(const std::wstring &path) override;
    // A host that lets the editor set its tempo stands in for a transport of the plugin's own: the synth always plays
    // its own tempo there, and the title bar shows no H.
    bool tempoSync() const override { return !hasTempo() && tempoSync_.load(std::memory_order_relaxed); }
    void setTempoSync(bool on) override;
    double ownTempo() const override { return ownTempo_.load(); }
    void setOwnTempo(double bpm) override;
    // The editor's look is the user's settings file's (see usersettings.h).
    gui::EditorSettings editorSettings() const override {
        gui::EditorSettings settings;
        settings.theme = userSettings.theme;
        settings.accentHue = userSettings.hue;
        settings.contrast = userSettings.contrast;
        settings.glow = userSettings.glow;
        settings.handleSize = userSettings.handleSize;
        settings.linkIntensity = userSettings.links;
        settings.gridIntensity = userSettings.grid;
        settings.seqFull = userSettings.seqFull;
        settings.tintedCards = userSettings.tintedCards;
        return settings;
    }
    // In the user's web browser.
    void openManual() override;

    // Every param's value now. Any thread. ParamValues is large (about 150 KB): valuesInto() fills one in place, kept
    // off the stack.
    ParamValues valuesNow() const;
    void valuesInto(ParamValues &values) const;
    const gui::UiLayout &uiLayout() const { return layout_; }
    const Synth &synth() const { return synth_; }
    // How many voices may sound at once, from the Voices param.
    int voiceLimit() const;

    // Main thread, while inactive: allocates the voices, for the current voice limit and oversampling, and takes the
    // latency the host is told. False where there isn't the memory for them: the host is told so, and the plugin plays
    // silence (see outOfMemory()) until an activate goes through. The activate of a restart the plugin asked for
    // (restartPending()), coming soon after the deactivate, with no key or pedal holding a note (a key let go meanwhile
    // would reach no voice) and finding the voices fit to run as they are (Synth::fits()), keeps them: the notes in
    // their release and the sequencer's play on through it, their envelopes, the sequencer and the effects where they
    // were, and only the latency is new. Any other ends the notes, which the next block reports.
    bool activate(double sampleRate);
    // Whether the last activate() found no memory, which leaves the voices unfit to run. Any thread.
    bool outOfMemory() const { return outOfMemory_.load(std::memory_order_relaxed); }
    // How many samples late the output is, as activate() worked it out: the voices' decimator's delay and the
    // effects' latest path's (see fxlag.h), rounded. An edit that moves it asks the host for a restart, which takes the
    // new one. Any thread.
    int latency() const { return latency_.load(); }
    // How late the output would be from an activate() at `sampleRate` with the params as they are now, for a host that
    // asks while the plugin is inactive. Main thread.
    int latencyAt(double sampleRate) const;
    // Main thread, as the host deactivates the plugin: the editor's telemetry stops, and the next activate() knows
    // how long it has been inactive.
    void deactivate() {
        stopProcessing();
        deactivatedAt_ = steadyMs();
    }
    // The host stops processing: the editor's telemetry stops. Audio thread, or main thread while not processing.
    void stopProcessing() { telemetry_.store(*noTelemetry_); } // from one made ahead, not a 45 KB one on the stack
    // Whether a restart the plugin asked for (see hostRequestRestart()) has yet to come. Any thread.
    bool restartPending() const { return restartAskedFor_.load() != 0; }
    // Main thread, while not processing (or the audio thread, between blocks).
    void resetVoices() {
        if (!outOfMemory())
            synth_.reset();
    }

    // Audio thread. A block starts with beginBlock(), which takes what the editor did since the last one (its keys
    // and scope) and a copy of the params; renders in spans, between which the host's notes and values
    // go to synth() and setHostValue(); and ends with endBlock(), which hands the editor its telemetry. Denormals are
    // flushed to zero in between.
    void beginBlock();
    void render(float *left, float *right, uint32_t frames);
    void endBlock();
    Synth &synth() { return synth_; }
    // Audio thread: whether the open editor shows an LFO running with no note playing (see setIdleLfosShown()), so a
    // host is to keep processing though nothing sounds.
    bool editorWantsProcessing() const {
        return editorOpen_.load(std::memory_order_relaxed) && idleLfosShown_.load(std::memory_order_relaxed);
    }

    // A param's value from the host, which a block being processed hears from here on (`inBlock`: the audio thread,
    // or the main thread while no block is processed). For a moment after the plugin told the host a value, the
    // host's for that param is not taken: hosts hand values back a little later (Bitwig does), and taking them
    // would flip a preset loaded meanwhile back to the one before.
    void setHostValue(int index, double value, bool inBlock);
    // Audio thread: a hardware mod wheel (MIDI CC 1, on any channel) moved, to `value` (0..1). It moves the Mod Wheel
    // param, which the rest of the block hears and the editor's wheel shows, as the wheel's own knob would; it is
    // played rather than part of the patch, so nothing is undone or marked changed. True when the param changed: the
    // caller then tells the host its new value, in its place in the block, as a param edit from the plugin.
    bool playModWheel(double value);
    // Audio thread: a MIDI SysEx message from the host, F0 to F7. MTS SysEx (MIDI Tuning Standard) retunes the synth
    // while no MTS-ESP master is connected (see MtsTuning); anything else is passed by.
    void playSysEx(const uint8_t *data, size_t size) { mts_.sysEx(data, size); }

    // The state, the same bytes in either format: the patch, then (`settings`) the settings and the preset chunks.
    // Preset files leave out the settings, and loading one keeps them as they are. Main thread.
    bool saveState(const clap_ostream_t *stream, bool settings = true) const;
    bool loadState(const clap_istream_t *stream, bool settings = true);

    // Main thread: what hostRequestCallback() asks for.
    void onMainThread();
    // Main thread: what hostTimer() starts, every kTimerMs.
    void onTimer();
    static constexpr uint32_t kTimerMs = 100;
    // How long a voice limit raised past the voices allocated is left to settle before the host is asked for a
    // restart: a knob dragged or stepped, or a host stepping the param, asks once, for where it stops.
    static constexpr int64_t kVoicesSettleMs = 500;

    // The editor window, while the host shows it. Main thread.
    gui::Editor *editor() const { return editor_.get(); }
    bool openEditor();
    void closeEditor();

    // Which source each place holds and which operators are fixed: what the remote pages follow (a page per source,
    // and a fixed operator's has Freq and Mult in Ratio's and Pitch's places), with the sources' order.
    static bool shapesSections(int index) {
        return sourceFieldOf(index) == SourceParam::Type || fixedSwitchOp(index) >= 0;
    }

protected:
    void performBeginEdit(int index) override;
    void performSetValue(int index, double value) override;
    void performEndEdit(int index) override;
    void performStepBegin() override;
    void performStepEnd() override;
    // Each setting written into the file as it is set, as the settings dialog's buttons and sliders set it.
    void storeEditorSettings(const gui::EditorSettings &settings) override {
        userSettings.theme = settings.theme;
        userSettings.hue = settings.accentHue;
        userSettings.contrast = settings.contrast;
        userSettings.glow = settings.glow;
        userSettings.handleSize = settings.handleSize;
        userSettings.links = settings.linkIntensity;
        userSettings.grid = settings.gridIntensity;
        userSettings.seqFull = settings.seqFull;
        userSettings.tintedCards = settings.tintedCards;
        writeUserSettings();
    }
    void requestEditorSize(uint32_t width, uint32_t height) override { hostResizeEditor(width, height); }
    bool offersZoom() const override { return true; }
    void setZoom(float zoom) override;
    void keysCollapsedSet(bool collapsed) override {
        userSettings.keysCollapsed = collapsed;
        writeUserSettings();
    }

    // How each format tells its host. Main thread, unless they say otherwise.
    // An edit in the editor (or a preset load) of param `index`, one hosts are given (see hostListed()): a gesture's
    // begin, its values and its end. An edit of another one marks the project changed instead.
    virtual void hostBeginEdit(int index) = 0;
    virtual void hostEdit(int index, double value) = 0;
    virtual void hostEndEdit(int index) = 0;
    // Every param's value may have changed: a state was loaded.
    virtual void hostValuesChanged() = 0;
    // The sections changed (see shapesSections()): the remote pages follow.
    virtual void hostSectionsChanged() {}
    // Params' names changed (a macro's, see hostParamName()): hosts read them again.
    virtual void hostNamesChanged() {}
    // The project has changes to save.
    virtual void hostMarkDirty() = 0;
    // The voice limit changed.
    virtual void hostVoicesChanged() {}
    // The editor would be this big now (in physical pixels): its height follows the modulation panel.
    virtual void hostResizeEditor(uint32_t width, uint32_t height) = 0;
    // Any thread: a deactivate and activate, for more voices than are allocated, another oversampling factor or
    // another latency (which the activate tells the host).
    virtual void hostRequestRestart() = 0;
    // Any thread: onMainThread(), soon.
    virtual void hostRequestCallback() = 0;
    // Main thread: onTimer() every kTimerMs from now on (`on`), or no more. False when the format can't start one.
    virtual bool hostTimer(bool on) = 0;
    // The virtual keyboard played a note, while the host may have stopped processing.
    virtual void hostRequestProcess() {}

    // The host was told param `index`'s value just now (see setHostValue()).
    void told(int index, int64_t now) { toldAt_[index].store(now, std::memory_order_relaxed); }

    // Main thread: tells the host when the remote pages or the params' names differ.
    void sectionsChanged();
    // Main thread: param `index`'s name as hosts are told it, a macro's by the name it was given (see hostParamName()).
    std::string hostName(int index) const { return hostParamName(index, shownMacroNames_); }

    // Main thread, once the plugin knows its host: in a host that lets the editor set its tempo, the synth's own tempo
    // starts at the host's (fmvibe-uihost's --tempo).
    void startAtHostTempo();

private:
    // The Import folder's folder a sysex file's presets go into (see importDx7()).
    static std::string dx7Folder(const std::wstring &path);
    std::wstring saveDx7Presets(const std::wstring &path);
    void applyPlayMode();
    // Flush the audio thread's denormals to zero while a block is processed, and put its floating point back.
    void beginDenormals();
    void endDenormals();
    void playKeys();
    // The voice limit changed. More voices than are allocated ask for a restart once the limit has settled (see
    // kVoicesSettleMs), or at once when it is `settled` already (a state or a preset loaded). Thread-safe.
    void voiceLimitChanged(bool settled = false);
    // A new oversampling factor takes a deactivate/activate, like more voices.
    void restartIfNeeded();
    // Asks the host for a restart when the voices, the oversampling or the latency need one, unless it was asked for
    // this already; nothing while a voice limit is still settling (see voiceLimitChanged()), and the latency alone
    // nothing while keys are held (see keysHeld_). Thread-safe.
    void askRestart();
    // The latency the params make now, at the rate and oversampling activate() took (see latency()).
    int latencyNow() const;
    // The editor's height follows the modulation panel; asks the host to resize the window.
    void editorFitChanged();
    // Tells the host of every param that changed since `before`, as edits.
    void notifyParams(const ParamValues &before);
    // What a preset leaves as it is (gui::keepEditorLayout()): how big the editor is, whether the modulation panel
    // is collapsed, the shape editor's grid, the view shown.
    void keepEditorLayout(const gui::UiLayout &from);
    // Loads a preset's bytes, which came from `path` (a file, or a factory preset's), as the patch's preset.
    bool loadPresetFrom(const clap_istream_t *stream, const std::wstring &path);
    // What follows a preset folder renamed to `to`, or deleted (an empty `to`).
    void presetFolderMoved(const std::wstring &from, const std::wstring &to);
    // Puts the preset loaded from `path` first among the recent ones, in the user's settings.
    void rememberRecent(const std::wstring &path);
    void openPresetFolder(const std::string &folder) override { presets_.openFolder(folder); }

    // A key of the editor's virtual keyboard, on its way to the audio thread.
    struct KeyEvent {
        int note;
        bool on;
        bool audition = false; // heard on its own (see Controller::auditionNote())
        int velocity = 100;    // MIDI's, 0-127
        bool bend = false;     // the notes heard on their own bent `semitones` (see Controller::auditionBend())
        double semitones = 0.0;
        bool preview = false; // the Play button, `on` or off, from the pattern's step `from` (Controller::playSeqPreview())
        double from = -1.0;
    };

    Synth synth_;
    // Raising the voice limit past the allocated voices, a new oversampling factor or a new latency needs a
    // deactivate/activate: what the restart was last asked for (the voices times 16 plus the factor, times 4096, plus
    // the latency), or 0. A host that doesn't restart is asked again once something else needs one.
    std::atomic<int> restartAskedFor_{0};
    // Audio thread, each block: whether a key or a sustain pedal holds a note (see Synth::holdsKeys()). A restart for
    // the latency alone waits while one does (latencyWaiting_), since a key let go while the plugin is inactive would
    // reach no voice, and the activate keeps the voices only while none does; once they are all up, the audio thread
    // has the main-thread callback ask for it (latencyDue_).
    std::atomic<bool> keysHeld_{false};
    std::atomic<bool> latencyWaiting_{false};
    std::atomic<bool> latencyDue_{false};
    // When a voice limit raised past the voices allocated will have settled, in steadyMs(), or 0: until then
    // askRestart() asks for nothing, and onTimer() asks once it is past. Written by either thread.
    std::atomic<int64_t> voicesSettleAt_{0};
    // Main thread: how many of the editor's gestures on Voices are open (they hold the restart off), and whether
    // hostTimer() is on.
    int voicesGestures_ = 0;
    bool timerOn_ = false;
    // Main thread: when the host last deactivated the plugin (steadyMs()), -1 before it first did.
    int64_t deactivatedAt_ = -1;
    // The latency the host was told at activate() (see latency()), and how late each part of it is at that rate: one
    // path up and down at 2, 4 and 8 times it, and the voices' decimator. Set on the main thread while inactive.
    std::atomic<int> latency_{0};
    std::array<double, FxLag::kKinds> pathDelays_{};
    double voicesDelay_ = 0.0;
    // Main thread: an undo or redo step being applied, and whether an edit in it marks the project changed.
    bool applyingStep_ = false;
    // Main thread: an effect or wire was edited, and onMainThread() has yet to see whether the latency moved.
    bool latencyEdited_ = false;
    bool dirtyAfterStep_ = false;
    std::atomic<int> oversampling_{kDefaultOversampling};
    // MPE over MIDI and its member channels' bend range: settings, set on the main thread, read by the audio thread.
    std::atomic<bool> outOfMemory_{false}; // see outOfMemory()
    std::atomic<bool> mpe_{false};
    std::atomic<int> mpeBendRange_{kDefaultMpeBendRange};
    // MTS-ESP's tuning, this instance's client of it, and whether the synth plays it and retunes held notes as it
    // changes (see Settings): likewise.
    MtsTuning mts_;
    std::atomic<bool> mtsOn_{false};
    std::atomic<bool> mtsContinuous_{true};
    // Whether the synth plays at the host's tempo, and its own while it doesn't (see Settings): likewise.
    std::atomic<bool> tempoSync_{true};
    std::atomic<double> ownTempo_{gui::kDefaultTempo};
    // Written by the audio thread (param events) and the main thread (editor,
    // state load), read by both, hence atomics. The audio thread works from a
    // copy taken at the start of each block, which the block's param events update.
    std::array<std::atomic<double>, kParamCount> values_;
    ParamValues snapshot_{};
    // How many times values_ was written outside a block (see storeValue()), and what of it the snapshot holds: a
    // block copies values_ only when they differ. Whether the snapshot changed since the synth last rendered, which
    // has it work out again what follows from the params (see Synth::render()).
    std::atomic<uint64_t> valuesVersion_{1};
    // Main thread, as a preset or Init replaces the patch, before its values are stored: the notes playing and the
    // effects' tails stop at the next block (see Synth::silence()), rather than playing on into the new patch.
    std::atomic<bool> silenceAsked_{false};
    uint64_t snapshotVersion_ = 0;
    bool snapshotChanged_ = true;
    // Stores a value outside a block, so the next block's snapshot takes it; storing many at once, valuesChanged()
    // once after them does the same.
    void storeValue(int index, double value) {
        values_[index].store(value);
        valuesChanged();
    }
    void valuesChanged() {
        valuesVersion_.fetch_add(1, std::memory_order_release);
        stamp();
    }
    // Any thread, after a value is stored, whether or not the snapshot takes it there: what valuesStamp() moves on.
    void stamp() { valuesStamp_.fetch_add(1, std::memory_order_release); }
    std::atomic<uint64_t> valuesStamp_{1};
    // When each param's value last went out to the host (steady clock, ms); see setHostValue().
    std::array<std::atomic<int64_t>, kParamCount> toldAt_{};
    SpscQueue<KeyEvent, 256> keys_;
    SharedTelemetry telemetry_;
    // Audio thread: the telemetry's snapshots (see endBlock()), how often, the audio since the last one, whether the
    // editor was open at the last block, and where a snapshot is put together (on the heap: it is large).
    static constexpr double kTelemetrySeconds = 0.008;
    double sampleRate_ = 48000.0;
    double telemetryFrames_ = 0.0;
    bool telemetryOpen_ = false;
    bool telemetryCurves_ = false; // whether the sequencer's curves took the wheels anywhere as the last block ended
    std::unique_ptr<Telemetry> telemetryScratch_ = std::make_unique<Telemetry>();
    const std::unique_ptr<const Telemetry> noTelemetry_ = std::make_unique<const Telemetry>(); // what nothing playing shows
    std::atomic<bool> editorOpen_{false};
    std::atomic<bool> idleLfosShown_{false}; // see setIdleLfosShown()
    // The tempo the synth played the last block at (the host's, or its own), 0 before the first: what a preset saved
    // records.
    std::atomic<double> playedTempo_{0.0};
    std::atomic<int> scopeOp_{-1}; // what the editor's scope shows (see Controller::setScope())
    std::atomic<int> scopeCycles_{2};
    unsigned int csr_ = 0; // the audio thread's floating-point control word, while a block is processed
    // Main thread: what the sections were when hosts were last told: whether each operator is fixed, then which
    // source each place holds and the sources' order.
    std::array<int64_t, kOps + 2 * kMaxSources> shownSections_{};
    // Main thread: the macros' names as hosts were last told them (see hostParamName()).
    std::array<std::string, kMacros> shownMacroNames_{};
    gui::UiLayout layout_;
    std::unique_ptr<gui::Editor> editor_;
    // The preset library as last scanned, with each entry's file (the patch's own is the Controller's).
    // Main thread.
    PresetLibrary presets_;
};

} // namespace fmvibe
