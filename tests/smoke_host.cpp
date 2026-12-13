// Minimal headless CLAP host: loads the built plugin like a DAW would, checks
// its params and state, plays notes through it and checks what comes out.
// Usage: fmvibe-smoke <path\to\FMVibe.clap>

#include <clap/clap.h>

#include "gui/controller.h" // UiLayout, to write a state with a macro named
#include "params.h"    // param ids only; everything else goes through CLAP
#include "state.h"     // to write a state of its own
#include "uistrings.h" // the wordings the plugin names its pages with
#include "usersettings.h" // built in here too, to share the settings file between processes of this test

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace fmvibe;

namespace {

int failures = 0;
int restartRequests = 0;
int processRequests = 0;
int valueRescans = 0; // the params extension's rescan with CLAP_PARAM_RESCAN_VALUES
int infoRescans = 0;  // and with CLAP_PARAM_RESCAN_INFO
int dirtyMarks = 0;   // the state extension's mark_dirty

void check(bool ok, const char *what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok)
        ++failures;
}

// The sizes the editor asked the host for (gui's request_resize).
std::vector<std::pair<uint32_t, uint32_t>> resizeRequests;

const clap_host_gui_t kHostGui = {
    [](const clap_host_t *) {}, // resize_hints_changed
    [](const clap_host_t *, uint32_t width, uint32_t height) {
        resizeRequests.push_back({width, height});
        return true;
    },
    [](const clap_host_t *) { return false; }, // request_show
    [](const clap_host_t *) { return false; }, // request_hide
    [](const clap_host_t *, bool) {},          // closed
};

const clap_host_params_t kHostParams = {
    [](const clap_host_t *, clap_param_rescan_flags flags) {
        if (flags & CLAP_PARAM_RESCAN_VALUES)
            ++valueRescans;
        if (flags & CLAP_PARAM_RESCAN_INFO)
            ++infoRescans;
    },
    [](const clap_host_t *, clap_id, clap_param_clear_flags) {}, // clear
    [](const clap_host_t *) {},                                   // request_flush
};

const clap_host_state_t kHostState = {
    [](const clap_host_t *) { ++dirtyMarks; },
};

// Timers (timer-support), for the instances made while offerTimers is on: the timer the plugin has registered, which
// the tests tick by hand (on_timer), and how many it has on.
bool offerTimers = true;
clap_id registeredTimer = CLAP_INVALID_ID;
int timersOn = 0;
const clap_host_timer_support_t kHostTimers = {
    [](const clap_host_t *, uint32_t, clap_id *id) {
        static clap_id next = 1;
        *id = registeredTimer = next++;
        ++timersOn;
        return true;
    },
    [](const clap_host_t *, clap_id id) {
        if (id == registeredTimer)
            registeredTimer = CLAP_INVALID_ID;
        --timersOn;
        return true;
    },
};

// How often an activate told the host its latency changed.
int latencyChanges = 0;
const clap_host_latency_t kHostLatency = {[](const clap_host_t *) { ++latencyChanges; }};

const clap_host_t kHost = {
    CLAP_VERSION_INIT,
    nullptr,
    "fmvibe-smoke",
    "",
    "",
    "0",
    [](const clap_host_t *, const char *id) -> const void * {
        if (std::strcmp(id, CLAP_EXT_PARAMS) == 0)
            return &kHostParams;
        if (std::strcmp(id, CLAP_EXT_STATE) == 0)
            return &kHostState;
        if (std::strcmp(id, CLAP_EXT_LATENCY) == 0)
            return &kHostLatency;
        if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0)
            return offerTimers ? &kHostTimers : nullptr;
        return std::strcmp(id, CLAP_EXT_GUI) == 0 ? &kHostGui : nullptr;
    },
    [](const clap_host_t *) { ++restartRequests; },
    [](const clap_host_t *) { ++processRequests; },
    [](const clap_host_t *) {}, // request_callback
};

struct InputEvents {
    std::vector<const clap_event_header_t *> events;
    clap_input_events_t list{this, &size, &get};

    static uint32_t CLAP_ABI size(const clap_input_events_t *l) {
        return static_cast<uint32_t>(static_cast<const InputEvents *>(l->ctx)->events.size());
    }
    static const clap_event_header_t *CLAP_ABI get(const clap_input_events_t *l, uint32_t index) {
        return static_cast<const InputEvents *>(l->ctx)->events[index];
    }
};

struct OutputEvents {
    std::vector<clap_event_note_t> noteEnds;
    std::vector<uint16_t> paramEventTypes; // gesture begin/end and values coming from the editor
    std::vector<std::pair<clap_id, double>> paramValues; // the values among them, by param id
    clap_output_events_t list{this, &tryPush};

    static bool CLAP_ABI tryPush(const clap_output_events_t *l, const clap_event_header_t *ev) {
        auto *self = static_cast<OutputEvents *>(l->ctx);
        if (ev->space_id != CLAP_CORE_EVENT_SPACE_ID)
            return true;
        if (ev->type == CLAP_EVENT_NOTE_END)
            self->noteEnds.push_back(*reinterpret_cast<const clap_event_note_t *>(ev));
        else if (ev->type == CLAP_EVENT_PARAM_VALUE || ev->type == CLAP_EVENT_PARAM_GESTURE_BEGIN ||
                 ev->type == CLAP_EVENT_PARAM_GESTURE_END) {
            self->paramEventTypes.push_back(ev->type);
            if (ev->type == CLAP_EVENT_PARAM_VALUE) {
                const auto &value = *reinterpret_cast<const clap_event_param_value_t *>(ev);
                self->paramValues.push_back({value.param_id, value.value});
            }
        }
        return true;
    }
};

void pumpMessages(DWORD milliseconds) {
    const ULONGLONG end = GetTickCount64() + milliseconds;
    MSG msg;
    while (GetTickCount64() < end) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(5);
    }
}

// Hands out at most 5 bytes per call, so the plugin's partial read/write handling gets exercised.
struct MemoryStream {
    std::vector<uint8_t> data;
    size_t readPos = 0;
    clap_ostream_t out{this, &write};
    clap_istream_t in{this, &read};

    static int64_t CLAP_ABI write(const clap_ostream_t *s, const void *buffer, uint64_t size) {
        auto *self = static_cast<MemoryStream *>(s->ctx);
        const auto *bytes = static_cast<const uint8_t *>(buffer);
        const size_t n = static_cast<size_t>(std::min<uint64_t>(size, 5));
        self->data.insert(self->data.end(), bytes, bytes + n);
        return static_cast<int64_t>(n);
    }
    static int64_t CLAP_ABI read(const clap_istream_t *s, void *buffer, uint64_t size) {
        auto *self = static_cast<MemoryStream *>(s->ctx);
        const size_t n = static_cast<size_t>(std::min<uint64_t>({size, 5, self->data.size() - self->readPos}));
        std::memcpy(buffer, self->data.data() + self->readPos, n);
        self->readPos += n;
        return static_cast<int64_t>(n);
    }
};

clap_event_note_t noteEvent(uint16_t type, int32_t noteId, int16_t key) {
    clap_event_note_t ev{};
    ev.header = {sizeof(ev), 0, CLAP_CORE_EVENT_SPACE_ID, type, 0};
    ev.note_id = noteId;
    ev.port_index = 0;
    ev.channel = 0;
    ev.key = key;
    ev.velocity = 1.0;
    return ev;
}

// MIDI pitch bend, -1..1.
clap_event_midi_t bendEvent(double amount) {
    clap_event_midi_t ev{};
    ev.header = {sizeof(ev), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
    const int value = std::clamp(static_cast<int>(std::lround(8192.0 + amount * 8192.0)), 0, 16383);
    ev.data[0] = 0xE0;
    ev.data[1] = static_cast<uint8_t>(value & 0x7F);
    ev.data[2] = static_cast<uint8_t>(value >> 7);
    return ev;
}

// A MIDI message of three bytes, on channel 1.
clap_event_midi_t midiEvent(uint8_t status, uint8_t first, uint8_t second) {
    clap_event_midi_t ev{};
    ev.header = {sizeof(ev), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
    ev.data[0] = status;
    ev.data[1] = first;
    ev.data[2] = second;
    return ev;
}

clap_event_param_value_t paramEvent(int index, double value) {
    clap_event_param_value_t ev{};
    ev.header = {sizeof(ev), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
    ev.param_id = idOfIndex(index);
    ev.note_id = -1;
    ev.port_index = -1;
    ev.channel = -1;
    ev.key = -1;
    ev.value = value;
    return ev;
}

clap_event_param_mod_t paramModEvent(int index, int32_t noteId, double amount) {
    clap_event_param_mod_t ev{};
    ev.header = {sizeof(ev), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_MOD, 0};
    ev.param_id = idOfIndex(index);
    ev.note_id = noteId;
    ev.port_index = -1;
    ev.channel = -1;
    ev.key = -1;
    ev.amount = amount;
    return ev;
}

// The info hosts get for param `index`, looked up by its id in the list they are given; false for one they aren't
// given.
bool paramInfo(const clap_plugin_t *plugin, const clap_plugin_params_t *params, int index, clap_param_info_t *info) {
    for (uint32_t i = 0; i < params->count(plugin); ++i)
        if (params->get_info(plugin, i, info) && info->id == idOfIndex(index))
            return true;
    return false;
}

bool paramInfosAreSane(const clap_plugin_t *plugin, const clap_plugin_params_t *params) {
    std::set<clap_id> seen;
    for (uint32_t i = 0; i < params->count(plugin); ++i) {
        clap_param_info_t info;
        if (!params->get_info(plugin, i, &info) || info.name[0] == '\0' || !seen.insert(info.id).second ||
            !(info.min_value <= info.default_value && info.default_value <= info.max_value)) {
            std::printf("      bad param #%u (id %u)\n", i, info.id);
            return false;
        }
    }
    return true;
}

// True if `text` is null-terminated within `capacity` bytes and is whole UTF-8:
// hosts such as Bitwig reject a string that ends inside a multi-byte character.
bool isWholeUtf8(const char *text, size_t capacity) {
    const size_t length = strnlen(text, capacity);
    if (length == capacity)
        return false;
    for (size_t i = 0; i < length;) {
        const auto lead = static_cast<unsigned char>(text[i]);
        const size_t size = lead < 0x80              ? 1
                            : (lead >> 5) == 0x6  ? 2
                            : (lead >> 4) == 0xE  ? 3
                            : (lead >> 3) == 0x1E ? 4
                                                  : 0;
        if (size == 0 || i + size > length)
            return false;
        for (size_t k = 1; k < size; ++k)
            if ((static_cast<unsigned char>(text[i + k]) & 0xC0) != 0x80)
                return false;
        i += size;
    }
    return true;
}

// Names and value texts are whole UTF-8 strings, even when the host's buffer is small.
bool paramTextsAreWholeUtf8(const clap_plugin_t *plugin, const clap_plugin_params_t *params) {
    bool ok = true;
    for (uint32_t i = 0; i < params->count(plugin); ++i) {
        clap_param_info_t info;
        if (!params->get_info(plugin, i, &info))
            return false;
        if (!isWholeUtf8(info.name, sizeof(info.name)) || !isWholeUtf8(info.module, sizeof(info.module))) {
            std::printf("      param #%u: name or module is not whole UTF-8\n", i);
            ok = false;
        }
        // Hosts list every entry of a stepped param (Bitwig does, for its menus).
        std::vector<double> values = {info.min_value, info.default_value, info.max_value};
        if ((info.flags & CLAP_PARAM_IS_STEPPED) && info.max_value - info.min_value <= 64.0)
            for (double v = info.min_value + 1.0; v < info.max_value; v += 1.0)
                values.push_back(v);
        for (size_t capacity = 1; capacity <= 256; capacity = capacity < 48 ? capacity + 1 : capacity * 2) {
            for (double value : values) {
                char text[256];
                std::memset(text, 'x', sizeof(text));
                if (params->value_to_text(plugin, info.id, value, text, static_cast<uint32_t>(capacity)) &&
                    !isWholeUtf8(text, capacity)) {
                    std::printf("      %s at %g, %zu-byte buffer: \"%.*s\" is cut inside a character\n", info.name,
                                value, capacity, static_cast<int>(strnlen(text, capacity)), text);
                    ok = false;
                }
            }
        }
    }
    return ok;
}

bool paramTextRoundTrips(const clap_plugin_t *plugin, const clap_plugin_params_t *params) {
    bool ok = true;
    for (uint32_t i = 0; i < params->count(plugin); ++i) {
        clap_param_info_t info;
        if (!params->get_info(plugin, i, &info))
            return false;
        const double mid = (info.min_value + info.max_value) / 2.0;
        // Just inside each end too: the shortest time that isn't Off, the slowest sweep that isn't still.
        const double nearEnd = (info.max_value - info.min_value) * 1e-4;
        for (double value : {info.min_value, info.min_value + nearEnd, info.default_value, mid,
                             info.max_value - nearEnd, info.max_value}) {
            char text[64] = {}, again[64] = {};
            double parsed = 0.0;
            const bool roundTrip = params->value_to_text(plugin, info.id, value, text, sizeof(text)) &&
                                   params->text_to_value(plugin, info.id, text, &parsed) &&
                                   params->value_to_text(plugin, info.id, parsed, again, sizeof(again)) &&
                                   std::strcmp(text, again) == 0;
            if (!roundTrip) {
                std::printf("      %s: %g -> \"%s\" -> %g -> \"%s\"\n", info.name, value, text, parsed, again);
                ok = false;
            }
        }
    }
    return ok;
}

// This test run again as another process sharing the settings file, as an instance in another process does.
int settingsProcess(int argc, char **argv) {
    const std::string what = argv[2], a = argc > 3 ? argv[3] : "", b = argc > 4 ? argv[4] : "";
    if (what == "many") { // categories named from a, one edit after another
        for (int i = 0; i < std::atoi(b.c_str()); ++i) {
            readUserSettings();
            userSettings.categories.push_back({a + std::to_string(i), 8});
            writeUserSettings();
        }
        return 0;
    }
    readUserSettings();
    if (what == "category")
        userSettings.categories.push_back({a, 11});
    else if (what == "uncategory")
        std::erase_if(userSettings.categories, [&](const auto &category) { return category.first == a; });
    else if (what == "favorite")
        userSettings.favorites.push_back(a);
    else if (what == "move")
        std::replace(userSettings.favorites.begin(), userSettings.favorites.end(), a, b);
    else if (what == "recent")
        userSettings.recent.insert(userSettings.recent.begin(), a);
    else if (what == "author")
        userSettings.author = a;
    writeUserSettings();
    return 0;
}

HANDLE startSelf(const std::string &arguments) {
    char self[MAX_PATH];
    GetModuleFileNameA(nullptr, self, MAX_PATH);
    std::string line = "\"" + std::string(self) + "\" " + arguments;
    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessA(nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process))
        return nullptr;
    CloseHandle(process.hThread);
    return process.hProcess;
}

HANDLE startSettingsProcess(const std::string &arguments) {
    return startSelf("--settings " + arguments);
}

void runSettingsProcess(const std::string &arguments) {
    if (const HANDLE process = startSettingsProcess(arguments)) {
        WaitForSingleObject(process, 30000);
        CloseHandle(process);
    }
}

// What instances in several processes do to the settings file they share.
void checkSharedSettings(const std::wstring &dir) {
    const std::wstring file = dir + L"\\settings.txt";
    auto fileText = [&] {
        std::ifstream in(file);
        std::stringstream text;
        text << in.rdbuf();
        return text.str();
    };
    auto start = [&] { // a file of the user's, this process having read it
        DeleteFileW(file.c_str());
        readUserSettings();
        userSettings.theme = "Midnight";
        userSettings.categories = {{"Keep", 8}, {"Gone", 9}};
        userSettings.favorites = {"a", "b"};
        userSettings.recent = {"r1", "r2"};
        writeUserSettings();
    };
    using Names = std::vector<std::string>;
    auto categoryNames = [] {
        Names names;
        for (const auto &category : userSettings.categories)
            names.push_back(category.first);
        return names;
    };

    // Each process edits while the other, its editor open, knows nothing of it.
    start();
    runSettingsProcess("category Theirs");
    runSettingsProcess("uncategory Gone");
    runSettingsProcess("favorite theirs");
    runSettingsProcess("move a moved");
    runSettingsProcess("recent theirs");
    userSettings.categories.push_back({"Mine", 12});
    userSettings.favorites.push_back("mine");
    userSettings.recent.insert(userSettings.recent.begin(), "mine");
    writeUserSettings();
    readUserSettings();
    check(categoryNames() == Names{"Keep", "Theirs", "Mine"},
          "settings: categories added and removed in two processes all count");
    check(userSettings.favorites == Names{"b", "theirs", "moved", "mine"}, // a moved one is added anew, at the end
          "settings: favorites added and moved in two processes all count");
    check(userSettings.recent == Names{"mine", "theirs", "r1", "r2"},
          "settings: presets loaded in two processes are recent, the last first");

    start();
    runSettingsProcess("category Same");
    userSettings.categories.push_back({"Same", 12});
    writeUserSettings();
    readUserSettings();
    check(categoryNames() == Names{"Keep", "Gone", "Same"} && userSettings.categories[2].second == 12,
          "settings: a category two processes add under one name is one category");

    // The author typed last into the Save sheet: another process's kept through this one's edit, and read back.
    start();
    runSettingsProcess("author Kim");
    userSettings.favorites.push_back("mine");
    writeUserSettings();
    readUserSettings();
    check(userSettings.author == "Kim" && userSettings.favorites == Names{"a", "b", "mine"},
          "settings: the author another process typed last is kept through this one's edits");

    start();
    runSettingsProcess("favorite theirs");
    readUserSettings();
    check(userSettings.favorites == Names{"a", "b", "theirs"}, "settings: reading takes up another process's edits");

    // Something else holds the file, without sharing it, for a moment and then for longer than is waited.
    start();
    {
        const HANDLE held = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        std::thread letGo([held] {
            Sleep(30);
            CloseHandle(held);
        });
        userSettings.author = "Held";
        writeUserSettings();
        letGo.join();
    }
    readUserSettings();
    check(userSettings.theme == "Midnight" && userSettings.favorites.size() == 2 &&
              userSettings.categories.size() == 2 && userSettings.author == "Held",
          "settings: a file held for a moment is waited for, and nothing lost");

    start();
    {
        const std::string before = fileText();
        const HANDLE held = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        userSettings.favorites.push_back("late");
        writeUserSettings();
        readUserSettings();
        CloseHandle(held);
        check(fileText() == before && userSettings.favorites == Names{"a", "b", "late"} &&
                  userSettings.theme == "Midnight",
              "settings: a file that can't be read is left as it is, the edit kept");
        writeUserSettings();
        check(fileText().find("favorite=late") != std::string::npos && fileText().find("favorite=a") != std::string::npos,
              "settings: the edit is written once the file can be read");
    }

    // Processes editing all at once take turns.
    start();
    {
        std::vector<HANDLE> processes;
        for (int i = 0; i < 4; ++i)
            processes.push_back(startSettingsProcess("many p" + std::to_string(i) + "_ 40"));
        WaitForMultipleObjects(static_cast<DWORD>(processes.size()), processes.data(), TRUE, 60000);
        for (HANDLE process : processes)
            CloseHandle(process);
    }
    readUserSettings();
    check(userSettings.categories.size() == 2 + 4 * 40, "settings: four processes editing at once lose no edit");

    userSettings.zoom = 1.5;
    userSettings.keysCollapsed = true;
    writeUserSettings();
    const UserSettings saved = savedUserSettings();
    check(saved.zoom == 1.5 && saved.keysCollapsed && fileText().find("keysCollapsed=1") != std::string::npos,
          "settings: a new instance reads the editor's size and the keyboard's fold without taking up the rest");
    userSettings.keysCollapsed = false;
    writeUserSettings();
    check(!savedUserSettings().keysCollapsed && fileText().find("keysCollapsed") == std::string::npos,
          "settings: the keyboard opened again is written as open");
}

// A noise operator's first note on an instance of its own: the left channel.
std::vector<float> noiseNote(const clap_plugin_factory_t *factory, const char *id, int key) {
    const clap_plugin_t *instance = factory->create_plugin(factory, &kHost, id);
    instance->init(instance);
    instance->activate(instance, 48000.0, 256, 256);
    instance->start_processing(instance);
    InputEvents in;
    OutputEvents out;
    std::vector<float> left(256), right(256), played;
    float *channels[] = {left.data(), right.data()};
    clap_audio_buffer_t buffer{};
    buffer.data32 = channels;
    buffer.channel_count = 2;
    clap_process_t process{};
    process.steady_time = -1;
    process.frames_count = 256;
    process.audio_outputs = &buffer;
    process.audio_outputs_count = 1;
    process.in_events = &in.list;
    process.out_events = &out.list;
    const clap_event_param_value_t wave = paramEvent(paramIndex(0, OpParam::Wave), static_cast<double>(OpWave::Noise));
    in.events = {&wave.header};
    instance->process(instance, &process);
    clap_event_note_t note{};
    note.header = {sizeof(note), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_ON, 0};
    note.note_id = -1;
    note.key = static_cast<int16_t>(key);
    note.velocity = 1.0;
    in.events = {&note.header};
    for (int block = 0; block < 100; ++block) {
        instance->process(instance, &process);
        in.events.clear();
        played.insert(played.end(), left.begin(), left.end());
    }
    instance->stop_processing(instance);
    instance->deactivate(instance);
    instance->destroy(instance);
    return played;
}

double correlation(const std::vector<float> &a, const std::vector<float> &b) {
    double aa = 0.0, bb = 0.0, ab = 0.0;
    for (size_t i = 4800; i < std::min(a.size(), b.size()); ++i) { // past the attack
        aa += a[i] * a[i];
        bb += b[i] * b[i];
        ab += a[i] * b[i];
    }
    return ab / std::sqrt(aa * bb + 1e-30);
}

// This test run again as a process with little memory: instances made until one finds no room for its voices.
int outOfMemoryProcess(const char *path) {
    const HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    limit.ProcessMemoryLimit = 320u * 1024u * 1024u;
    if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof(limit)) ||
        !AssignProcessToJobObject(job, GetCurrentProcess()))
        return 10;
    const HMODULE lib = LoadLibraryA(path);
    const auto *entry = lib ? reinterpret_cast<const clap_plugin_entry_t *>(GetProcAddress(lib, "clap_entry")) : nullptr;
    if (!entry || !entry->init(path))
        return 11;
    const auto *factory = static_cast<const clap_plugin_factory_t *>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    const char *id = factory->get_plugin_descriptor(factory, 0)->id;
    std::array<const clap_plugin_t *, 64> made{};
    size_t count = 0;
    const clap_plugin_t *refused = nullptr;
    while (count < made.size() && !refused) {
        const clap_plugin_t *instance = factory->create_plugin(factory, &kHost, id);
        if (!instance)
            return 0; // told the host, too, a step earlier
        instance->init(instance);
        if (instance->activate(instance, 48000.0, 256, 256))
            made[count++] = instance;
        else
            refused = instance;
    }
    if (!refused)
        return 12;

    // A host running it all the same hears silence.
    InputEvents in;
    OutputEvents out;
    float left[64], right[64];
    std::fill(std::begin(left), std::end(left), 1.0f);
    std::fill(std::begin(right), std::end(right), 1.0f);
    float *channels[] = {left, right};
    clap_audio_buffer_t buffer{};
    buffer.data32 = channels;
    buffer.channel_count = 2;
    clap_process_t process{};
    process.steady_time = -1;
    process.frames_count = 64;
    process.audio_outputs = &buffer;
    process.audio_outputs_count = 1;
    process.in_events = &in.list;
    process.out_events = &out.list;
    refused->reset(refused);
    refused->process(refused, &process);
    if (left[0] != 0.0f || left[63] != 0.0f || right[63] != 0.0f)
        return 13;

    // With room again, it activates and plays.
    for (size_t i = 0; i < count; ++i) {
        made[i]->deactivate(made[i]);
        made[i]->destroy(made[i]);
    }
    if (!refused->activate(refused, 48000.0, 256, 256))
        return 14;
    refused->start_processing(refused);
    refused->process(refused, &process);
    refused->stop_processing(refused);
    refused->deactivate(refused);
    refused->destroy(refused);
    return 0;
}

} // namespace

int main(int argc, char **argv) {
    // The checks compare what plays sample for sample: every instance's notes draw the same randomness, but where a
    // check says otherwise.
    SetEnvironmentVariableW(L"FMVIBE_FIXED_SEED", L"1");
    if (argc >= 3 && std::strcmp(argv[1], "--settings") == 0)
        return settingsProcess(argc, argv);
    if (argc == 3 && std::strcmp(argv[1], "--out-of-memory") == 0)
        return outOfMemoryProcess(argv[2]);
    if (argc != 2) {
        std::fprintf(stderr, "usage: fmvibe-smoke <plugin.clap>\n");
        return 2;
    }
    {
        wchar_t temp[MAX_PATH];
        GetTempPathW(MAX_PATH, temp);
        const std::wstring shared = std::wstring(temp) + L"fmvibe-smoke-shared-settings";
        CreateDirectoryW(shared.c_str(), nullptr);
        SetEnvironmentVariableW(L"FMVIBE_SETTINGS_DIR", shared.c_str());
        checkSharedSettings(shared);
        // The editor saves its size into the user's settings: keep the test's resizes out of them.
        const std::wstring dir = std::wstring(temp) + L"fmvibe-smoke-settings";
        CreateDirectoryW(dir.c_str(), nullptr);
        SetEnvironmentVariableW(L"FMVIBE_SETTINGS_DIR", dir.c_str());
    }

    HMODULE lib = LoadLibraryA(argv[1]);
    if (!lib) {
        std::fprintf(stderr, "cannot load %s (error %lu)\n", argv[1], GetLastError());
        return 1;
    }
    const auto *entry = reinterpret_cast<const clap_plugin_entry_t *>(GetProcAddress(lib, "clap_entry"));
    if (!entry) {
        std::fprintf(stderr, "%s does not export clap_entry\n", argv[1]);
        return 1;
    }
    check(clap_version_is_compatible(entry->clap_version), "entry CLAP version is compatible");
    check(entry->init(argv[1]), "entry init");

    const auto *factory = static_cast<const clap_plugin_factory_t *>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (!factory || factory->get_plugin_count(factory) != 1) {
        check(false, "factory exposes one plugin");
        return 1;
    }
    const clap_plugin_descriptor_t *desc = factory->get_plugin_descriptor(factory, 0);
    std::printf("      %s %s (%s)\n", desc->name, desc->version, desc->id);

    {
        std::atomic<int> created{0};
        auto create = [&] { // CLAP lets a host create instances on any thread
            for (int i = 0; i < 20; ++i)
                if (const clap_plugin_t *instance = factory->create_plugin(factory, &kHost, desc->id)) {
                    instance->destroy(instance);
                    ++created;
                }
        };
        std::thread first(create), second(create);
        first.join();
        second.join();
        check(created == 40, "instances created on two threads at once");
    }

    {
        SetEnvironmentVariableW(L"FMVIBE_FIXED_SEED", nullptr);
        const std::vector<float> first = noiseNote(factory, desc->id, 60), second = noiseNote(factory, desc->id, 67);
        SetEnvironmentVariableW(L"FMVIBE_FIXED_SEED", L"1");
        const std::vector<float> pinned = noiseNote(factory, desc->id, 60), again = noiseNote(factory, desc->id, 67);
        std::printf("      noise of two instances: correlation %.3f, with the seed fixed %.3f\n",
                    correlation(first, second), correlation(pinned, again));
        check(std::abs(correlation(first, second)) < 0.1, "two instances' noise operators play noise of their own");
        check(correlation(pinned, again) > 0.999, "with the seed fixed, they play the same");
    }

    {
        DWORD code = 99;
        if (const HANDLE process = startSelf("--out-of-memory \"" + std::string(argv[1]) + "\"")) {
            WaitForSingleObject(process, 60000);
            GetExitCodeProcess(process, &code);
            CloseHandle(process);
        }
        std::printf("      out of memory: exit code %lu\n", code);
        check(code == 0, "an instance out of memory tells the host, plays silence, and activates once there is room");
    }

    const clap_plugin_t *plugin = factory->create_plugin(factory, &kHost, desc->id);
    if (!plugin || !plugin->init(plugin)) {
        check(false, "create and init plugin");
        return 1;
    }
    const auto *params = static_cast<const clap_plugin_params_t *>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
    const auto *state = static_cast<const clap_plugin_state_t *>(plugin->get_extension(plugin, CLAP_EXT_STATE));
    const auto *remote =
        static_cast<const clap_plugin_remote_controls_t *>(plugin->get_extension(plugin, CLAP_EXT_REMOTE_CONTROLS));
    check(params && state && remote && plugin->get_extension(plugin, CLAP_EXT_AUDIO_PORTS) &&
              plugin->get_extension(plugin, CLAP_EXT_NOTE_PORTS) && plugin->get_extension(plugin, CLAP_EXT_VOICE_INFO),
          "audio-ports, note-ports, params, state, remote-controls and voice-info extensions");
    if (!params || !state || !remote)
        return 1;

    std::printf("      %u of the %d params given to hosts\n", params->count(plugin), kParamCount);
    check(params->count(plugin) < static_cast<uint32_t>(kParamCount) && paramInfosAreSane(plugin, params),
          "param infos: unique ids, names, defaults within range");
    {
        // Hosts are given the params they can automate and see, and not those drawn and wired in the editor alone,
        // whose values still read back by their ids.
        auto listed = [&](int index) {
            clap_param_info_t info{};
            return paramInfo(plugin, params, index, &info);
        };
        double point = -1.0;
        check(listed(paramIndex(GlobalParam::Volume)) && !listed(paramIndex(0, FxParam::DelayMix)) &&
                  !listed(paramIndex(0, SourceParam::Rate)) && !listed(slotTargetIndex(0, 0)) &&
                  !listed(slotTargetIndex(kMaxSources, 0)) && listed(slotAmountIndex(0, 0)) &&
                  listed(slotAmountIndex(kMaxSources, 0)) && listed(slotScaleIndex(0, 0)) &&
                  listed(slotScaleIndex(kVelocitySource, kSlots - 1)) &&
                  listed(slotAmountIndex(kAllSources - 1, kSlots - 1)) && !listed(slotTargetIndex(kOpSource, 0)) &&
                  listed(slotAmountIndex(kMaxSources - 1, kSlots - 1)) &&
                  listed(slotScaleIndex(kMaxSources - 1, kSlots - 1)) &&
                  !listed(slotTargetIndex(kMaxSources - 1, 0)) && !listed(paramIndex(kMaxSources - 1, SourceParam::Rate)) &&
                  listed(paramIndex(0, MacroParam::Value)) &&
                  !listed(paramIndex(GlobalParam::RetiredFxOrder)) && !listed(fxPositionIndex(0)) &&
                  !listed(fxPositionIndex(kFxSlots - 1)) && !listed(paramIndex(kFxSlots - 1, FxParam::Type)) &&
                  !listed(paramIndex(0, SplitParam::Low)) &&
                  !listed(fxInputIndex(0, 0, FxInputField::Level)) &&
                  !listed(fxInputIndex(kFxOutNode, kFxOutInputs - 1, FxInputField::From)) &&
                  !listed(paramIndex(0, SumParam::Used)) &&
                  !listed(fxInputIndex(fxSumNode(kFxSums - 1), kFxSumInputs - 1, FxInputField::Level)) &&
                  !listed(shapeCountIndex(0)) &&
                  !listed(partialCountIndex(0)) && !listed(slotAuxIndex(0, 0)) && !listed(slotCurveIndex(0, 0)) &&
                  !listed(slotBypassIndex(0, 0)) && !listed(routeModeIndex(0, 0)) && listed(routeModeIndex(0, 1)) &&
                  params->get_value(plugin, idOfIndex(shapeCountIndex(0)), &point) && point >= 0.0,
              "hosts are given the params they automate and see and the slots' depths and Amounts, not the effects, "
              "the sources' own fields or the editor's drawn shapes and wiring");
    }
    check(paramTextRoundTrips(plugin, params), "param text conversions read back what they write");
    check(paramTextsAreWholeUtf8(plugin, params), "param names and texts are whole UTF-8, even in small buffers");
    {
        // The slowest sweep and the shortest time typed are those, not still or Off; 0 is.
        auto parsed = [&](int index, const char *text) {
            double value = -1.0;
            return params->text_to_value(plugin, idOfIndex(index), text, &value) ? value : -1.0;
        };
        const int rate = paramIndex(0, FxParam::PhaserRate), glide = paramIndex(GlobalParam::Glide);
        check(parsed(rate, "0.02 Hz") > 0.0 && parsed(rate, "0 Hz") == 0.0 && parsed(rate, "0") == 0.0 &&
                  parsed(glide, "1 ms") > 0.0 && parsed(glide, "1.0 ms") > 0.0 && parsed(glide, "Off") == 0.0 &&
                  parsed(glide, "0") == 0.0,
              "a sweep typed at its slowest rate moves and a time at its shortest isn't Off; 0 is still and Off");
    }
    {
        bool rangeOk = true;
        for (int index : {paramIndex(NoteParam::Low), paramIndex(NoteParam::High)}) {
            clap_param_info_t info;
            char low[32] = {}, high[32] = {};
            rangeOk = rangeOk && paramInfo(plugin, params, index, &info) &&
                      params->value_to_text(plugin, info.id, info.min_value, low, sizeof(low)) &&
                      params->value_to_text(plugin, info.id, info.max_value, high, sizeof(high)) &&
                      std::strcmp(low, "C-1") == 0 && std::strcmp(high, "D#10 +8") == 0 &&
                      std::abs(hzOfPitch(info.max_value) - kMaxCutoff) < 1e-6 &&
                      info.default_value == (index == paramIndex(NoteParam::Low) ? info.min_value : info.max_value);
        }
        check(rangeOk, "the note source's Low and High run over every MIDI note, C-1 to G9, on to the pitch at 20 kHz, "
                       "and start at its ends");
    }
    // What a new instance starts with: no filter follows the note, a shaper's output is linked to its drive, a
    // frequency shifter's Shift takes a share of 100 Hz, a flanger is stereo and a Custom wave has 32 partials.
    {
        auto infoOf = [&](int index) {
            clap_param_info_t info{};
            paramInfo(plugin, params, index, &info);
            return info;
        };
        // The params hosts aren't given: their values as a new instance has them.
        auto startsAt = [&](int index) {
            double value = -1.0;
            params->get_value(plugin, idOfIndex(index), &value);
            return value;
        };
        bool defaults = startsAt(paramIndex(0, FxParam::ShaperLink)) == 1.0 &&
                        startsAt(paramIndex(0, FxParam::FilterKeyTrack)) == 0.0 &&
                        startsAt(paramIndex(0, FxParam::FlangerStereo)) == 1.0;
        for (int op = 0; op < kOps; ++op)
            defaults = defaults && startsAt(partialCountIndex(op)) == 32.0;
        for (int f = 0; f < kFilters; ++f)
            defaults = defaults && infoOf(paramIndex(f, FilterParam::KeyTrack)).default_value == 0.0 &&
                       infoOf(paramIndex(f, FilterParam::Out)).default_value == 0.0;
        const int range = paramIndex(0, FxParam::ShiftRange);
        char text[32] = {};
        defaults = defaults && params->value_to_text(plugin, idOfIndex(range), startsAt(range), text, sizeof(text)) &&
                   std::strcmp(text, "100 Hz") == 0;
        check(defaults, "filters start without key tracking or going out, a shaper linked, a shifter's range at 100 Hz, "
                        "a flanger stereo and a Custom wave with 32 partials");
    }
    {
        bool opsOk = true;
        for (int op = 0; op < kOps; ++op) {
            double on = 0.0, out = 0.0;
            params->get_value(plugin, idOfIndex(paramIndex(op, OpParam::Enabled)), &on);
            params->get_value(plugin, idOfIndex(paramIndex(op, OpParam::Out)), &out);
            opsOk = opsOk && on == (op == 0 ? 1.0 : 0.0) && out == (op == 0 ? 1.0 : 0.0);
            for (int to = 0; to < kOps; ++to) {
                double amount = 1.0;
                params->get_value(plugin, idOfIndex(matrixIndex(op, to)), &amount);
                opsOk = opsOk && amount == 0.0;
            }
        }
        double f1On = 1.0;
        params->get_value(plugin, idOfIndex(paramIndex(0, FilterParam::Enabled)), &f1On);
        check(opsOk && f1On == 0.0,
              "a new instance has only operator A switched on and heard, with no modulation");
    }

    std::set<clap_id> listedIds;
    for (uint32_t i = 0; i < params->count(plugin); ++i) {
        clap_param_info_t info{};
        if (params->get_info(plugin, i, &info))
            listedIds.insert(info.id);
    }
    bool pagesOk = remote->count(plugin) > 0;
    for (uint32_t i = 0; i < remote->count(plugin); ++i) {
        clap_remote_controls_page_t page;
        pagesOk = pagesOk && remote->get(plugin, i, &page);
        for (clap_id id : page.param_ids)
            pagesOk = pagesOk && (id == CLAP_INVALID_ID || listedIds.count(id) > 0);
    }
    check(pagesOk, "remote control pages point at params hosts are given");

    // --- Audio.
    constexpr double kSampleRate = 48000.0;
    constexpr uint32_t kBlock = 256;
    check(plugin->activate(plugin, kSampleRate, 1, kBlock) && plugin->start_processing(plugin),
          "activate and start processing");

    std::vector<float> left(kBlock), right(kBlock);
    float *channels[] = {left.data(), right.data()};
    clap_audio_buffer_t output{};
    output.data32 = channels;
    output.channel_count = 2;
    InputEvents in;
    OutputEvents out;
    clap_process_t proc{};
    proc.steady_time = -1;
    proc.frames_count = kBlock;
    proc.audio_outputs = &output;
    proc.audio_outputs_count = 1;
    proc.in_events = &in.list;
    proc.out_events = &out.list;

    // Runs one block with the given events (all at time 0); returns its peak level, NaN on garbage output.
    clap_process_status status = CLAP_PROCESS_CONTINUE; // of the latest block
    auto runBlock = [&](std::vector<const clap_event_header_t *> events = {}) {
        in.events = std::move(events);
        status = plugin->process(plugin, &proc);
        if (status == CLAP_PROCESS_ERROR)
            return NAN;
        float peak = 0.0f;
        for (uint32_t i = 0; i < kBlock; ++i) {
            if (!std::isfinite(left[i]) || !std::isfinite(right[i]))
                return NAN;
            peak = std::max({peak, std::fabs(left[i]), std::fabs(right[i])});
        }
        return peak;
    };
    auto runBlocks = [&](uint32_t count) {
        float peak = 0.0f;
        for (uint32_t b = 0; b < count; ++b)
            peak = std::max(peak, runBlock());
        return peak;
    };
    const uint32_t blocksPerSecond = static_cast<uint32_t>(kSampleRate / kBlock);
    // How long a note taken down by modulation takes to fall silent: the DC blocker before the effects lets a
    // note cut short ring on, far below hearing at 5 Hz, for a fifth of a second (see Synth::DcBlocker).
    const uint32_t blockerSettle = blocksPerSecond / 4;
    const auto chokeAll = [] {
        clap_event_note_t ev = noteEvent(CLAP_EVENT_NOTE_CHOKE, -1, -1);
        ev.port_index = -1;
        ev.channel = -1;
        return ev;
    }();

    // Default patch: one held note.
    const clap_event_note_t on1 = noteEvent(CLAP_EVENT_NOTE_ON, 1, 60);
    const clap_event_note_t off1 = noteEvent(CLAP_EVENT_NOTE_OFF, 1, 60);
    float heldPeak = runBlock({&on1.header});
    heldPeak = std::max(heldPeak, runBlocks(blocksPerSecond / 2));
    check(heldPeak > 0.05f && heldPeak < 1.0f, "held note produces sound at a sane level");
    check(out.noteEnds.empty(), "no NOTE_END while the note is held");

    runBlock({&off1.header});
    for (uint32_t b = 0; b < blocksPerSecond && out.noteEnds.empty(); ++b)
        runBlock();
    check(out.noteEnds.size() == 1 && out.noteEnds[0].note_id == 1 && out.noteEnds[0].key == 60,
          "NOTE_END reported after the release");
    check(runBlock() == 0.0f, "silence after the note ended");

    // Voice stealing and choke.
    out.noteEnds.clear();
    std::vector<clap_event_note_t> burst;
    for (int16_t i = 0; i < 20; ++i)
        burst.push_back(noteEvent(CLAP_EVENT_NOTE_ON, 100 + i, static_cast<int16_t>(48 + i)));
    std::vector<const clap_event_header_t *> burstEvents;
    for (const clap_event_note_t &n : burst)
        burstEvents.push_back(&n.header);
    runBlock(burstEvents);
    check(out.noteEnds.size() == 4 && out.noteEnds[0].note_id == 100 && out.noteEnds[3].note_id == 103,
          "20 notes on 16 voices steal the 4 oldest");

    out.noteEnds.clear();
    check(runBlock({&chokeAll.header}) == 0.0f && out.noteEnds.size() == 16,
          "choke with wildcards silences every voice");

    // A reset ends the notes playing, and the next block reports their ends.
    {
        const clap_event_note_t onA = noteEvent(CLAP_EVENT_NOTE_ON, 50, 60);
        const clap_event_note_t onB = noteEvent(CLAP_EVENT_NOTE_ON, 51, 64);
        runBlock({&onA.header, &onB.header});
        out.noteEnds.clear();
        plugin->reset(plugin);
        runBlock();
        auto ended = [&](int32_t id) {
            return std::count_if(out.noteEnds.begin(), out.noteEnds.end(),
                                 [&](const clap_event_note_t &n) { return n.note_id == id; }) == 1;
        };
        check(out.noteEnds.size() == 2 && ended(50) && ended(51),
              "a reset ends the notes playing, and the next block reports them");
        out.noteEnds.clear();
    }

    // Per-voice host modulation (what Bitwig's modulators send): pull one note's carrier all the way down.
    const int carrierOut = paramIndex(0, OpParam::Out);
    const clap_event_note_t on7 = noteEvent(CLAP_EVENT_NOTE_ON, 7, 64);
    const clap_event_note_t on8 = noteEvent(CLAP_EVENT_NOTE_ON, 8, 67);
    float note7Peak = runBlock({&on7.header});
    note7Peak = std::max(note7Peak, runBlocks(8));
    const clap_event_param_mod_t duck7 = paramModEvent(carrierOut, 7, -1.0);
    runBlock({&duck7.header});
    runBlocks(blockerSettle);
    check(runBlocks(4) < note7Peak / 100.0f, "per-voice param modulation reaches its voice");
    runBlock({&on8.header});
    check(runBlocks(4) > note7Peak / 2.0f, "a new voice starts without the other voice's modulation");
    runBlock({&chokeAll.header});

    // Mod slots can target any continuous param: an envelope -> Op A Out at -100 %
    // with full sustain silences the only carrier after the attack. Places start
    // empty; a new source starts switched on.
    const int env1 = 4;
    const clap_event_param_value_t envType =
        paramEvent(paramIndex(env1, SourceParam::Type), static_cast<double>(SourceType::Env));
    const clap_event_param_value_t envTarget =
        paramEvent(slotTargetIndex(env1, 0), slotTargetValue(paramIndex(0, OpParam::Out)));
    const clap_event_param_value_t envAmount = paramEvent(slotAmountIndex(env1, 0), -1.0);
    const clap_event_param_value_t envSustain = paramEvent(paramIndex(env1, SourceParam::Sustain), 1.0);
    const clap_event_note_t on9 = noteEvent(CLAP_EVENT_NOTE_ON, 9, 60);
    runBlock({&envType.header, &envTarget.header, &envAmount.header, &envSustain.header, &on9.header});
    runBlocks(blockerSettle);
    check(runBlocks(8) < 1e-4f, "mod envelope slot drives its target param");
    const clap_event_param_value_t envBypass = paramEvent(slotBypassIndex(env1, 0), 1.0);
    runBlock({&envBypass.header});
    const bool bypassed = runBlocks(4) > 0.05f;
    const clap_event_param_value_t envActive = paramEvent(slotBypassIndex(env1, 0), 0.0);
    runBlock({&envActive.header});
    runBlocks(blockerSettle);
    check(bypassed && runBlocks(4) < 1e-4f, "a bypassed slot stops modulating, and modulates again once let go");
    // Bipolar, the envelope swings its target about its middle level: at full sustain, -100 % takes A's output
    // down by half rather than all the way.
    const clap_event_param_value_t envBipolar = paramEvent(paramIndex(env1, SourceParam::EnvBipolar), 1.0);
    runBlock({&envBipolar.header});
    runBlocks(2);
    const float bipolarLevel = runBlocks(4);
    const clap_event_param_value_t envUnipolar = paramEvent(paramIndex(env1, SourceParam::EnvBipolar), 0.0);
    const clap_event_param_value_t envAmountOff = paramEvent(slotAmountIndex(env1, 0), 0.0);
    runBlock({&envUnipolar.header, &envAmountOff.header});
    runBlocks(2);
    const float full = runBlocks(4);
    std::printf("      envelope on A's output at -100 %%, full sustain: peak %.3f bipolar, %.3f without it\n",
                bipolarLevel, full);
    check(full > 0.05f, "clearing the slot amount brings the note back");
    check(bipolarLevel > 0.4f * full && bipolarLevel < 0.6f * full,
          "a bipolar envelope swings its target about its middle");
    const clap_event_param_value_t envEmpty = paramEvent(paramIndex(env1, SourceParam::Type), 0.0);
    runBlock({&envEmpty.header, &chokeAll.header});

    // Let go of, a voice runs on while a mod envelope that modulates something releases, after its operators have
    // faded (in 15 ms), so what the envelope moves follows it down: it reports NOTE_END half a second on, once the
    // envelope's release is over, and at once while the envelope modulates nothing.
    {
        auto endsAfter = [&](double amount) { // seconds from the note-off to NOTE_END
            const clap_event_param_value_t settings[] = {
                paramEvent(paramIndex(env1, SourceParam::Type), static_cast<double>(SourceType::Env)),
                paramEvent(slotTargetIndex(env1, 0), slotTargetValue(paramIndex(GlobalParam::FmAmount))),
                paramEvent(slotAmountIndex(env1, 0), amount),
                paramEvent(paramIndex(env1, SourceParam::Release), normFromTime(0.5))};
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 11, 62);
            const clap_event_note_t off = noteEvent(CLAP_EVENT_NOTE_OFF, 11, 62);
            runBlock({&settings[0].header, &settings[1].header, &settings[2].header, &settings[3].header, &on.header});
            runBlocks(4);
            out.noteEnds.clear();
            runBlock({&off.header});
            uint32_t blocks = 1;
            for (; out.noteEnds.empty() && blocks < 2 * blocksPerSecond; ++blocks)
                runBlock();
            return blocks * static_cast<double>(kBlock) / kSampleRate;
        };
        const double held = endsAfter(0.3), unheld = endsAfter(0.0);
        const clap_event_param_value_t clear = paramEvent(slotTargetIndex(env1, 0), 0.0);
        runBlock({&clear.header, &envEmpty.header});
        std::printf("      NOTE_END %.3f s after the note-off with a mod envelope releasing over 0.5 s, %.3f s without "
                    "a target\n",
                    held, unheld);
        check(held > 0.4 && held < 0.7 && unheld < 0.1,
              "a released voice runs on while a mod envelope that modulates something releases");
    }

    // Likewise while a Curve in Sustain, let go, plays on to its curve's end: at 1 Hz, looping from a quarter of its
    // curve to its half, the key going up 0.6 s in (in its loop), it goes on from the half and reports NOTE_END half a
    // second on, once; with nothing to modulate, at once. Under the sustain pedal it loops on, and its note ends half a
    // second after the pedal comes up.
    {
        const int curve1 = 6;
        std::vector<clap_event_param_value_t> settings{
            paramEvent(paramIndex(curve1, SourceParam::Type), static_cast<double>(SourceType::Curve)),
            paramEvent(paramIndex(curve1, SourceParam::Sync), 0.0),
            paramEvent(paramIndex(curve1, SourceParam::Rate), normFromRate(1.0)),
            paramEvent(paramIndex(curve1, SourceParam::CurveSustain), 1.0),
            paramEvent(paramIndex(curve1, SourceParam::LoopStart), 0.25),
            paramEvent(paramIndex(curve1, SourceParam::LoopEnd), 0.5),
            paramEvent(slotTargetIndex(curve1, 0), slotTargetValue(paramIndex(GlobalParam::FmAmount))),
            paramEvent(shapeCountIndex(curve1), 4.0)};
        const double points[4][2] = {{0.0, -1.0}, {0.25, 1.0}, {0.5, 0.0}, {0.75, 0.5}};
        for (int point = 0; point < 4; ++point) {
            settings.push_back(paramEvent(shapePointIndex(curve1, point, PointField::X), points[point][0]));
            settings.push_back(paramEvent(shapePointIndex(curve1, point, PointField::Y), points[point][1]));
        }
        std::vector<const clap_event_header_t *> setup;
        for (const clap_event_param_value_t &ev : settings)
            setup.push_back(&ev.header);
        runBlock(setup);
        const clap_event_midi_t pedalDown = midiEvent(0xB0, 64, 127), pedalUp = midiEvent(0xB0, 64, 0);
        // Seconds from the key (or the pedal) going up to the note's NOTE_END, and how many it reported; -1 if it
        // ended while the pedal held it.
        auto endsAfter = [&](double amount, bool pedal, std::ptrdiff_t &ends) {
            const clap_event_param_value_t depth = paramEvent(slotAmountIndex(curve1, 0), amount);
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 12, 62);
            const clap_event_note_t off = noteEvent(CLAP_EVENT_NOTE_OFF, 12, 62);
            runBlock({&depth.header, &on.header});
            runBlocks(blocksPerSecond * 3 / 5 - 1); // 0.6 s in: 0.35 along its curve, in its loop
            out.noteEnds.clear();
            if (pedal) {
                runBlock({&pedalDown.header, &off.header});
                runBlocks(blocksPerSecond - 1);
                if (!out.noteEnds.empty())
                    return -1.0;
                runBlock({&pedalUp.header});
            } else {
                runBlock({&off.header});
            }
            uint32_t blocks = 1;
            for (; out.noteEnds.empty() && blocks < 2 * blocksPerSecond; ++blocks)
                runBlock();
            runBlocks(blocksPerSecond / 2); // any more after it
            ends = std::count_if(out.noteEnds.begin(), out.noteEnds.end(),
                                 [](const clap_event_note_t &n) { return n.note_id == 12; });
            out.noteEnds.clear();
            return blocks * static_cast<double>(kBlock) / kSampleRate;
        };
        std::ptrdiff_t heldEnds = 0, unheldEnds = 0, pedalEnds = 0;
        const double held = endsAfter(0.3, false, heldEnds), unheld = endsAfter(0.0, false, unheldEnds),
                     pedaled = endsAfter(0.3, true, pedalEnds);
        const clap_event_param_value_t clear[] = {paramEvent(slotTargetIndex(curve1, 0), 0.0),
                                                  paramEvent(slotAmountIndex(curve1, 0), 0.0),
                                                  paramEvent(paramIndex(curve1, SourceParam::Type), 0.0)};
        runBlock({&clear[0].header, &clear[1].header, &clear[2].header});
        std::printf("      NOTE_END %.3f s after the key with a Curve in Sustain going on to its end, %.3f s without a "
                    "target, %.3f s after the pedal\n",
                    held, unheld, pedaled);
        check(held > 0.45 && held < 0.6 && heldEnds == 1 && unheld < 0.1 && unheldEnds == 1,
              "a released voice runs on while a Curve in Sustain that modulates something plays on to its end");
        check(pedaled > 0.45 && pedaled < 0.6 && pedalEnds == 1,
              "the sustain pedal holds a Curve in Sustain in its loop, and it plays on to its end once let up");
    }

    // An operator's drawn envelope, One-Shot, a second long, up to full in its first quarter and down to half by its
    // end: let go 0.3 s in, its voice plays on to the shape's end and fades out there, reporting NOTE_END once, about
    // 0.7 s after the key; as an AHDSR again, at once.
    {
        const int base = opEnvShapeIndex(0);
        const clap_event_param_value_t settings[] = {
            paramEvent(paramIndex(0, OpParam::EnvMode), 1.0),
            paramEvent(paramIndex(0, OpParam::EnvSustain), 0.0),
            paramEvent(paramIndex(0, OpParam::EnvLength), normFromTime(1.0)),
            paramEvent(base, 3.0),
            paramEvent(shapeFieldIndex(base, 1, PointField::X), 0.25),
            paramEvent(shapeFieldIndex(base, 1, PointField::Y), 1.0),
            paramEvent(shapeFieldIndex(base, 2, PointField::Y), 0.0)};
        std::vector<const clap_event_header_t *> setup;
        for (const clap_event_param_value_t &ev : settings)
            setup.push_back(&ev.header);
        runBlock(setup);
        auto endsAfter = [&](std::ptrdiff_t &ends) { // seconds from the key going up to its NOTE_END
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 14, 64);
            const clap_event_note_t off = noteEvent(CLAP_EVENT_NOTE_OFF, 14, 64);
            runBlock({&on.header});
            runBlocks(blocksPerSecond * 3 / 10 - 1);
            out.noteEnds.clear();
            runBlock({&off.header});
            uint32_t blocks = 1;
            for (; out.noteEnds.empty() && blocks < 3 * blocksPerSecond; ++blocks)
                runBlock();
            runBlocks(blocksPerSecond / 2); // any more after it
            ends = std::count_if(out.noteEnds.begin(), out.noteEnds.end(),
                                 [](const clap_event_note_t &n) { return n.note_id == 14; });
            out.noteEnds.clear();
            return blocks * static_cast<double>(kBlock) / kSampleRate;
        };
        std::ptrdiff_t drawnEnds = 0, adsrEnds = 0;
        const double drawnEnded = endsAfter(drawnEnds);
        const clap_event_param_value_t adsr = paramEvent(paramIndex(0, OpParam::EnvMode), 0.0);
        runBlock({&adsr.header});
        const double adsrEnded = endsAfter(adsrEnds);
        std::printf("      NOTE_END %.3f s after the key with a drawn envelope playing on to its end, %.3f s as an "
                    "AHDSR\n",
                    drawnEnded, adsrEnded);
        check(drawnEnded > 0.68 && drawnEnded < 0.76 && drawnEnds == 1 && adsrEnded < 0.1 && adsrEnds == 1,
              "an operator's drawn envelope, let go, plays on to its shape's end, and its voice reports NOTE_END once");
    }

    // An empty place modulates nothing, even with its slots set; once it holds an
    // envelope it does, and switched off it stops again.
    {
        const int place = 7;
        const clap_event_param_value_t target =
            paramEvent(slotTargetIndex(place, 0), slotTargetValue(paramIndex(0, OpParam::Out)));
        const clap_event_param_value_t amount = paramEvent(slotAmountIndex(place, 0), -1.0);
        const clap_event_param_value_t sustain = paramEvent(paramIndex(place, SourceParam::Sustain), 1.0);
        const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 10, 60);
        runBlock({&target.header, &amount.header, &sustain.header, &on.header});
        runBlocks(2);
        const bool ignoredWhileEmpty = runBlocks(4) > 0.05f;
        const clap_event_param_value_t type =
            paramEvent(paramIndex(place, SourceParam::Type), static_cast<double>(SourceType::Env));
        runBlock({&type.header});
        runBlocks(blockerSettle);
        const bool heardOnceFilled = runBlocks(8) < 1e-4f;
        const clap_event_param_value_t switchOff = paramEvent(sourceEnabledIndex(place), 0.0);
        runBlock({&switchOff.header});
        runBlocks(2);
        check(ignoredWhileEmpty && heardOnceFilled && runBlocks(4) > 0.05f,
              "only a source that holds a type and is switched on modulates");
        const clap_event_param_value_t clear = paramEvent(slotAmountIndex(place, 0), 0.0);
        const clap_event_param_value_t switchOn = paramEvent(sourceEnabledIndex(place), 1.0);
        const clap_event_param_value_t empty = paramEvent(paramIndex(place, SourceParam::Type), 0.0);
        runBlock({&clear.header, &switchOn.header, &empty.header, &chokeAll.header});
    }

    // Spectrum checks on an A4 (440 Hz). A patch is described by the params that
    // matter here; everything is set before the note so earlier checks don't leak in.
    struct Patch {
        double bToA = 0.0;
        OpWave wave = OpWave::Sine;
        bool throughFilter = false;
        FilterType type = FilterType::LowPass;
        int slope = kDefaultSlope; // 6, 12, 18 or 24 dB per octave
        double cutoffHz = 1000.0;
        double resonance = 0.0;
        double f1ToA = 0.0; // B goes into filter 1 (which isn't heard), and filter 1 modulates A
        int filter = 0;     // the filter A goes through
        bool intoLast = false; // that filter is heard only through the last one, filter 2, a 300 Hz low-pass
        double mix = 1.0;      // that filter's Mix
        bool sync = false;     // A's hard sync to the note
        double ratio = 1.0;    // A's ratio
        OpWarp warp = OpWarp::Off; // A's warp, and its amount
        double warpAmount = 0.0;
        double drive = 0.0; // that filter's Drive
        double vowel = 0.0; // and its Vowel, Morph and Morph Mode
        double morph = 0.0;
        MorphMode morphMode = MorphMode::Band;
        double send = 1.0; // A's send into that filter
    };
    // Plays the patch for ~0.1 s; returns the left channel after a short settle.
    auto play = [&](const Patch &patch) {
        const bool f1Mods = patch.f1ToA > 0.0;
        const int last = kFilters - 1;
        std::vector<clap_event_param_value_t> settings = {
            paramEvent(paramIndex(1, OpParam::Enabled), 1.0),
            paramEvent(sendIndex(1, 0), f1Mods ? 1.0 : 0.0),
            paramEvent(filterModIndex(0, 0), patch.f1ToA),
            paramEvent(matrixIndex(1, 0), patch.bToA),
            paramEvent(paramIndex(0, OpParam::Wave), static_cast<double>(patch.wave)),
            paramEvent(paramIndex(0, OpParam::Sync), patch.sync ? 1.0 : 0.0),
            paramEvent(paramIndex(0, OpParam::Ratio), normFromRatio(patch.ratio)),
            paramEvent(paramIndex(0, OpParam::Warp), static_cast<double>(patch.warp)),
            paramEvent(paramIndex(0, OpParam::WarpAmount), patch.warpAmount),
            paramEvent(paramIndex(0, OpParam::Out), patch.throughFilter ? 0.0 : 1.0),
            paramEvent(paramIndex(patch.filter, FilterParam::Type), static_cast<double>(patch.type)),
            paramEvent(paramIndex(patch.filter, FilterParam::Slope), patch.slope),
            paramEvent(paramIndex(patch.filter, FilterParam::Cutoff), normFromCutoff(patch.cutoffHz)),
            paramEvent(paramIndex(patch.filter, FilterParam::Resonance), patch.resonance),
            paramEvent(paramIndex(patch.filter, FilterParam::KeyTrack), 0.0),
            paramEvent(paramIndex(patch.filter, FilterParam::Drive), patch.drive),
            paramEvent(paramIndex(patch.filter, FilterParam::Vowel), patch.vowel),
            paramEvent(paramIndex(patch.filter, FilterParam::Morph), patch.morph),
            paramEvent(paramIndex(patch.filter, FilterParam::MorphMode), static_cast<double>(patch.morphMode)),
            paramEvent(filterLinkIndex(std::min(patch.filter, last - 1), last), patch.intoLast ? 1.0 : 0.0),
        };
        for (int f = 0; f < kFilters; ++f)
            settings.push_back(paramEvent(paramIndex(f, FilterParam::Mix), f == patch.filter ? patch.mix : 1.0));
        if (patch.intoLast)
            settings.insert(settings.end(),
                            {paramEvent(paramIndex(last, FilterParam::Type), static_cast<double>(FilterType::LowPass)),
                             paramEvent(paramIndex(last, FilterParam::Slope), kDefaultSlope),
                             paramEvent(paramIndex(last, FilterParam::Cutoff), normFromCutoff(300.0)),
                             paramEvent(paramIndex(last, FilterParam::Resonance), 0.0),
                             paramEvent(paramIndex(last, FilterParam::KeyTrack), 0.0)});
        for (int f = 0; f < kFilters; ++f) {
            const bool used = patch.throughFilter && f == patch.filter;
            settings.push_back(paramEvent(paramIndex(f, FilterParam::Enabled),
                                          used || (f == 0 && f1Mods) || (f == last && patch.intoLast) ? 1.0 : 0.0));
            settings.push_back(paramEvent(sendIndex(0, f), used ? patch.send : 0.0));
            settings.push_back(paramEvent(paramIndex(f, FilterParam::Out),
                                          (f == 0 && f1Mods) || (used && patch.intoLast) ? 0.0 : 1.0));
        }
        const clap_event_note_t a4 = noteEvent(CLAP_EVENT_NOTE_ON, 20, 69);
        std::vector<const clap_event_header_t *> events;
        for (const auto &s : settings)
            events.push_back(&s.header);
        events.push_back(&a4.header);
        runBlock(events);
        runBlocks(4);
        std::vector<float> signal;
        for (int b = 0; b < 16; ++b) {
            if (!std::isfinite(runBlock()))
                return std::vector<float>{};
            signal.insert(signal.end(), left.begin(), left.end());
        }
        runBlock({&chokeAll.header});
        return signal;
    };
    auto magnitude = [&](const std::vector<float> &signal, double hz) { // Hann-windowed DFT at one frequency
        double re = 0.0, im = 0.0;
        const double n = static_cast<double>(signal.size());
        for (size_t i = 0; i < signal.size(); ++i) {
            const double w = 0.5 - 0.5 * std::cos(2.0 * 3.141592653589793 * i / n);
            const double phase = 2.0 * 3.141592653589793 * hz * i / kSampleRate;
            re += signal[i] * w * std::cos(phase);
            im -= signal[i] * w * std::sin(phase);
        }
        return std::hypot(re, im);
    };
    auto secondHarmonicRatio = [&](const Patch &patch) {
        const std::vector<float> signal = play(patch);
        return signal.empty() ? NAN : magnitude(signal, 880.0) / magnitude(signal, 440.0);
    };
    auto peakOf = [](const std::vector<float> &signal) {
        float peak = signal.empty() ? NAN : 0.0f;
        for (float s : signal)
            peak = std::max(peak, std::fabs(s));
        return peak;
    };
    // The RMS level: a square's is its peak, also band-limited, where its peaks overshoot.
    auto rmsOf = [](const std::vector<float> &signal) {
        double sum = 0.0;
        for (float s : signal)
            sum += static_cast<double>(s) * s;
        return signal.empty() ? NAN : static_cast<float>(std::sqrt(sum / signal.size()));
    };

    // A fixed operator plays at its Freq x Mult whatever the note: A at 300 Hz x1 for a C3 and an A4, under a full
    // bend; its Pitch and Detune, turned and modulated, moving it from there (7 semitones and 12 more modulated, and
    // 40 cents, 19.4 semitones up); at 1 kHz x0.1 it plays 100 Hz, at 50 Hz x10 500 Hz.
    {
        auto playFixed = [&](int key, double freq, int mult, bool moved) {
            const clap_event_param_value_t settings[] = {
                paramEvent(paramIndex(1, OpParam::Enabled), 0.0),
                paramEvent(paramIndex(0, OpParam::Fixed), 1.0),
                paramEvent(paramIndex(0, OpParam::FixedFreq), normFromFixedFreq(freq)),
                paramEvent(paramIndex(0, OpParam::FixedMult), mult),
                paramEvent(paramIndex(0, OpParam::Transpose), moved ? 7.0 : 0.0),
                paramEvent(paramIndex(0, OpParam::Detune), moved ? 40.0 : 0.0),
            };
            const clap_event_param_mod_t pitchMod = paramModEvent(paramIndex(0, OpParam::Transpose), -1, moved ? 12.0 : 0.0);
            const clap_event_midi_t bend = bendEvent(moved ? 1.0 : 0.0);
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 21, static_cast<int16_t>(key));
            std::vector<const clap_event_header_t *> events;
            for (const auto &s : settings)
                events.push_back(&s.header);
            events.insert(events.end(), {&pitchMod.header, &bend.header, &on.header});
            runBlock(events);
            runBlocks(4);
            std::vector<float> signal;
            for (int b = 0; b < 16; ++b) {
                runBlock();
                signal.insert(signal.end(), left.begin(), left.end());
            }
            runBlock({&chokeAll.header});
            return signal;
        };
        // How much louder the expected frequency is than the one the note would have played.
        auto lead = [&](const std::vector<float> &signal, double want, double tracked) {
            return magnitude(signal, want) / std::max(magnitude(signal, tracked), 1e-9);
        };
        const double c3 = lead(playFixed(48, 300.0, 3, false), 300.0, 130.81);
        const double a4 = lead(playFixed(69, 300.0, 3, false), 300.0, 440.0);
        const double moved = lead(playFixed(69, 300.0, 3, true), 300.0 * std::exp2(19.4 / 12.0), 300.0);
        const double tenth = lead(playFixed(69, 1000.0, 2, false), 100.0, 1000.0);
        const double tenfold = lead(playFixed(69, 50.0, 4, false), 500.0, 50.0);
        std::printf("      fixed A, at its frequency against elsewhere: C3 %.0fx, A4 %.0fx, bent and pitched %.0fx, "
                    "x0.1 %.0fx, x10 %.0fx\n",
                    c3, a4, moved, tenth, tenfold);
        const clap_event_param_value_t unfix[] = {
            paramEvent(paramIndex(0, OpParam::Fixed), 0.0),
            paramEvent(paramIndex(0, OpParam::FixedFreq), normFromFixedFreq(440.0)),
            paramEvent(paramIndex(0, OpParam::FixedMult), 3.0),
            paramEvent(paramIndex(0, OpParam::Transpose), 0.0),
            paramEvent(paramIndex(0, OpParam::Detune), 0.0),
        };
        const clap_event_param_mod_t unmod = paramModEvent(paramIndex(0, OpParam::Transpose), -1, 0.0);
        const clap_event_midi_t unbend = bendEvent(0.0);
        runBlock({&unfix[0].header, &unfix[1].header, &unfix[2].header, &unfix[3].header, &unfix[4].header,
                  &unmod.header, &unbend.header});
        check(c3 > 30.0 && a4 > 30.0 && moved > 30.0 && tenth > 30.0 && tenfold > 30.0,
              "a fixed operator plays its Freq x Mult whatever the note and bend, its Pitch and Detune moving it");
    }

    // A saved state's settings chunk: its floats, past the params and layout (oversampling, MPE, its bend range, the
    // title bar's H, the synth's own tempo, MTS-ESP and its retuning), or none.
    const auto settingsOf = [&](MemoryStream &saved) -> float * {
        size_t at = 12 + static_cast<size_t>(kParamCount) * 12;
        uint32_t chunk[2] = {};
        if (at + 8 > saved.data.size())
            return nullptr;
        std::memcpy(chunk, saved.data.data() + at, sizeof(chunk));
        at += 8 + chunk[1] * sizeof(float);
        if (at + 8 + 7 * sizeof(float) > saved.data.size())
            return nullptr;
        std::memcpy(chunk, saved.data.data() + at, sizeof(chunk));
        return chunk[0] == 0x47544553 && chunk[1] >= 7 ? reinterpret_cast<float *>(saved.data.data() + at + 8)
                                                       : nullptr;
    };
    // MTS-ESP switched on or off through the state's settings chunk, as a project holds it.
    const auto setMts = [&](bool on) {
        MemoryStream saved;
        state->save(plugin, &saved.out);
        float *settings = settingsOf(saved);
        if (!settings)
            return false;
        settings[5] = on ? 1.0f : 0.0f;
        return state->load(plugin, &saved.in);
    };

    // MTS SysEx (MIDI Tuning Standard, a single note tuning change in real time to every device) retunes the synth
    // while no MTS-ESP master is connected, once MTS-ESP is switched on (off to begin with): A4 a quarter tone up (69
    // and 0x2000 of 0x4000 of a semitone), then put back, and with MTS-ESP off as a new instance has it, not at all.
    // The pitch from a sine's rising zero crossings, between samples.
    {
        MemoryStream fresh;
        const float *freshSettings = state->save(plugin, &fresh.out) ? settingsOf(fresh) : nullptr;
        check(freshSettings && freshSettings[5] == 0.0f, "MTS-ESP is off in a new instance");
        auto tuneA4 = [](uint8_t fraction) {
            return std::vector<uint8_t>{0xF0, 0x7F, 0x7F, 0x08, 0x02, 0x00, 0x01, 0x45, 0x45, fraction, 0x00, 0xF7};
        };
        auto playTuned = [&](const std::vector<uint8_t> &message) {
            clap_event_midi_sysex_t sysex{};
            sysex.header = {sizeof(sysex), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI_SYSEX, 0};
            sysex.buffer = message.data();
            sysex.size = static_cast<uint32_t>(message.size());
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 23, 69);
            runBlock({&sysex.header, &on.header});
            runBlocks(8);
            std::vector<float> signal;
            for (int b = 0; b < 64; ++b) {
                runBlock();
                signal.insert(signal.end(), left.begin(), left.end());
            }
            runBlock({&chokeAll.header});
            runBlocks(blockerSettle);
            std::vector<double> at;
            for (size_t i = 1; i < signal.size(); ++i)
                if (signal[i - 1] < 0.0f && signal[i] >= 0.0f)
                    at.push_back(static_cast<double>(i - 1) + signal[i - 1] / (signal[i - 1] - signal[i]));
            return at.size() < 2 ? NAN : (at.size() - 1) * kSampleRate / (at.back() - at.front());
        };
        const double ignored = playTuned(tuneA4(0x40));
        const bool switchedOn = setMts(true);
        const double tuned = playTuned(tuneA4(0x40)), back = playTuned(tuneA4(0x00));
        const bool switchedOff = setMts(false);
        std::printf("      A4 after MTS SysEx a quarter tone up: %.2f Hz with MTS-ESP off, %.2f Hz on, then put back: "
                    "%.2f Hz\n",
                    ignored, tuned, back);
        check(std::abs(ignored - 440.0) < 0.5, "with MTS-ESP off, as to begin with, MTS SysEx tunes nothing");
        check(switchedOn && switchedOff && std::abs(tuned - 440.0 * std::exp2(0.5 / 12.0)) < 0.5 &&
                  std::abs(back - 440.0) < 0.5,
              "with MTS-ESP on, MTS SysEx retunes the synth, and back");
    }

    // Operator A's Ratio takes modulation on its log curve, continuously: a seventh of its range (0.5 to 64 is seven
    // octaves) plays an octave up, and half that a tritone up (622 Hz), between the two.
    {
        auto playRatio = [&](double mod, int16_t key = 69) {
            const clap_event_param_mod_t ratioMod = paramModEvent(paramIndex(0, OpParam::Ratio), -1, mod);
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 22, key);
            runBlock({&ratioMod.header, &on.header});
            runBlocks(8);
            std::vector<float> signal;
            for (int b = 0; b < 16; ++b) {
                runBlock();
                signal.insert(signal.end(), left.begin(), left.end());
            }
            runBlock({&chokeAll.header});
            return signal;
        };
        const auto up = playRatio(1.0 / 7.0);
        const auto between = playRatio(0.5 / 7.0);
        const double tritone = 440.0 * std::sqrt(2.0);
        const double octave = magnitude(up, 880.0) / std::max(magnitude(up, 440.0), 1e-9);
        const double same = magnitude(between, tritone) /
                            std::max(std::max(magnitude(between, 440.0), magnitude(between, 880.0)), 1e-9);
        std::printf("      A's Ratio modulated: +1/7 puts 880 Hz %.0fx over 440 Hz, +1/14 puts 622 Hz %.0fx over both\n",
                    octave, same);
        const clap_event_param_mod_t unmod = paramModEvent(paramIndex(0, OpParam::Ratio), -1, 0.0);
        runBlock({&unmod.header});
        check(octave > 30.0 && same > 30.0, "a modulated Ratio moves along its log curve, continuously");

        // Modulation takes it on past 64, to 128: set to 64, an A1 (55 Hz) plays 3520 Hz, an octave of modulation up
        // 7040 Hz, and two octaves up still 7040 Hz, held at 128.
        const clap_event_param_value_t top = paramEvent(paramIndex(0, OpParam::Ratio), 1.0);
        runBlock({&top.header});
        const auto still = playRatio(0.0, 33), past = playRatio(1.0 / 7.0, 33), held = playRatio(2.0 / 7.0, 33);
        auto over = [&](const std::vector<float> &signal, double hz, double other) {
            return magnitude(signal, hz) / std::max(magnitude(signal, other), 1e-9);
        };
        const double at64 = over(still, 3520.0, 7040.0), at128 = over(past, 7040.0, 3520.0),
                     heldAt128 = over(held, 7040.0, 3520.0);
        std::printf("      A's Ratio at 64 on an A1: 3520 Hz %.0fx over 7040 Hz; +1/7 puts 7040 Hz %.0fx over 3520 Hz, "
                    "+2/7 %.0fx\n",
                    at64, at128, heldAt128);
        const clap_event_param_value_t back = paramEvent(paramIndex(0, OpParam::Ratio), normFromRatio(1.0));
        runBlock({&unmod.header, &back.header});
        check(at64 > 30.0 && at128 > 30.0 && heldAt128 > 30.0,
              "modulation takes a Ratio set to 64 on to 128, and no further");
    }

    // The matrix does FM: B -> A puts the 2nd harmonic onto a pure-sine carrier.
    const double pure = secondHarmonicRatio({});
    const double fm = secondHarmonicRatio({.bToA = 0.4});
    std::printf("      880/440 Hz magnitude: %.4f without B -> A, %.3f with B -> A at 40 %%\n", pure, fm);
    check(pure < 0.01 && fm > 0.1, "matrix routing adds FM sidebands");

    // How a route acts on the operator it goes into (see RouteMode): B at 220 Hz into A at 440 Hz.
    {
        auto playMode = [&](RouteMode mode, double amount, int blocks, double feedback = 0.0,
                            FeedbackMode fbMode = FeedbackMode::Smooth) {
            const clap_event_param_value_t settings[] = {
                paramEvent(paramIndex(1, OpParam::Enabled), 1.0),
                paramEvent(paramIndex(1, OpParam::Ratio), normFromRatio(0.5)),
                paramEvent(matrixIndex(1, 0), amount),
                paramEvent(routeModeIndex(1, 0), static_cast<double>(mode)),
                paramEvent(matrixIndex(0, 0), feedback),
                paramEvent(feedbackModeIndex(0), static_cast<double>(fbMode)), // how its feedback hears it
                paramEvent(paramIndex(0, OpParam::Out), 1.0),
            };
            const clap_event_note_t a4 = noteEvent(CLAP_EVENT_NOTE_ON, 23, 69);
            std::vector<const clap_event_header_t *> events;
            for (const auto &s : settings)
                events.push_back(&s.header);
            events.push_back(&a4.header);
            runBlock(events);
            runBlocks(4);
            std::vector<float> signal;
            for (int b = 0; b < blocks; ++b) {
                if (!std::isfinite(runBlock()))
                    return std::vector<float>{};
                signal.insert(signal.end(), left.begin(), left.end());
            }
            runBlock({&chokeAll.header});
            return signal;
        };
        // The mean frequency, from how often the signal crosses zero.
        auto meanHz = [&](const std::vector<float> &signal) {
            int crossings = 0;
            for (size_t i = 1; i < signal.size(); ++i)
                crossings += (signal[i - 1] < 0.0f) != (signal[i] < 0.0f);
            return signal.empty() ? NAN : crossings * 0.5 * kSampleRate / static_cast<double>(signal.size());
        };
        // Ring at 100 % leaves only the sum and the difference, 660 and 220 Hz; at 50 % the carrier stays at half its
        // level, twice each of them, as AM.
        const auto ring = playMode(RouteMode::Ring, 1.0, 16), am = playMode(RouteMode::Ring, 0.5, 16);
        const double ringCarrier = magnitude(ring, 440.0) / std::max(magnitude(ring, 660.0), 1e-9);
        const double ringSides = magnitude(ring, 220.0) / std::max(magnitude(ring, 660.0), 1e-9);
        const double amCarrier = magnitude(am, 440.0) / std::max(magnitude(am, 660.0), 1e-9);
        // Phase and Linear FM leave the mean frequency where it was; Exp FM, a 50 % amount swinging an octave either
        // way, lifts it to 440 x I0(ln 2), 494.5 Hz. Through zero (75 %), Linear FM stays finite and sounds.
        const auto phase = playMode(RouteMode::Phase, 0.4, 64), linear = playMode(RouteMode::LinearFm, 0.4, 64),
                   expo = playMode(RouteMode::ExpFm, 0.5, 64), zero = playMode(RouteMode::LinearFm, 0.75, 16);
        const double linearSides = magnitude(linear, 660.0) / std::max(magnitude(linear, 440.0), 1e-9);
        // Feedback is always Phase, its mode only how it hears itself: the route's mode leaves it alone, and DX7, at the
        // DX7's rate, keeps its pitch as Smooth does, sounding otherwise.
        const auto fbPhase = playMode(RouteMode::Phase, 0.0, 8, 0.4), fbRing = playMode(RouteMode::Ring, 0.0, 8, 0.4);
        const auto fbDx7 = playMode(RouteMode::Phase, 0.0, 64, 0.4, FeedbackMode::Dx7),
                   fbSmooth = playMode(RouteMode::Phase, 0.0, 64, 0.4);
        const bool feedbackPhase = !fbPhase.empty() && fbPhase == fbRing && !fbDx7.empty() && fbDx7 != fbSmooth &&
                                   std::abs(meanHz(fbDx7) - meanHz(fbSmooth)) < 3.0;
        std::printf("      route modes: ring carrier %.4f of 660 Hz (220 Hz %.2f), AM carrier %.2fx 660 Hz; mean Hz phase "
                    "%.1f, linear %.1f (660 Hz %.2f of 440), exp %.1f; through zero peak %.2f\n",
                    ringCarrier, ringSides, amCarrier, meanHz(phase), meanHz(linear), linearSides, meanHz(expo),
                    peakOf(zero));
        const clap_event_param_value_t reset[] = {
            paramEvent(paramIndex(1, OpParam::Ratio), normFromRatio(1.0)), paramEvent(matrixIndex(1, 0), 0.0),
            paramEvent(routeModeIndex(1, 0), 0.0),       paramEvent(matrixIndex(0, 0), 0.0),
            paramEvent(routeModeIndex(0, 0), 0.0)};
        runBlock({&reset[0].header, &reset[1].header, &reset[2].header, &reset[3].header, &reset[4].header});
        check(ringCarrier < 0.02 && ringSides > 0.8 && ringSides < 1.25 && amCarrier > 1.6 && amCarrier < 2.5,
              "a Ring route multiplies its operator: at 100 % only the sum and difference sound, at 50 % it is AM");
        check(std::abs(meanHz(phase) - 440.0) < 3.0 && std::abs(meanHz(linear) - 440.0) < 3.0 && linearSides > 0.1 &&
                  std::abs(meanHz(expo) - 494.5) < 6.0 && peakOf(zero) > 0.05,
              "Linear FM keeps an operator's mean pitch, through zero too, and Exp FM lifts it by its octaves");
        check(feedbackPhase, "feedback is always phase modulation, whatever the route's mode, its own mode DX7 or Smooth");
    }

    // A filter's output modulates an operator the same way: B through an open
    // low-pass FMs A about as much as B directly; a low cutoff takes most of it away.
    const double filteredFm = secondHarmonicRatio({.cutoffHz = 8000.0, .f1ToA = 0.4});
    const double darkFm = secondHarmonicRatio({.cutoffHz = 60.0, .f1ToA = 0.4});
    std::printf("      880/440 Hz magnitude with F1 -> A at 40 %%: %.3f through an 8 kHz low-pass, %.3f through 60 Hz\n",
                filteredFm, darkFm);
    check(filteredFm > 0.5 * fm && darkFm < 0.3 * filteredFm, "a filter's output modulates an operator");

    // Filter 2: a saw through filter 2 alone, then through filter 1 on into filter 2 (a 300 Hz low-pass).
    check(kFilters == 2 && kShapers == 2, "there are two filters and two shapers");
    const double throughF2 = secondHarmonicRatio({.wave = OpWave::Saw, .throughFilter = true, .cutoffHz = 8000.0,
                                                  .filter = 1});
    const double intoF2 = secondHarmonicRatio({.wave = OpWave::Saw, .throughFilter = true, .cutoffHz = 8000.0,
                                               .filter = 0, .intoLast = true});
    std::printf("      saw 880/440 Hz: %.2f through F2 at 8 kHz, %.2f with F1 into F2 at 300 Hz\n", throughF2, intoF2);
    check(throughF2 > 0.4 && intoF2 < throughF2 / 3.0, "filter 2 works, and filter 1 feeds it");

    // Operator waves.
    bool wavesSound = true;
    for (int w = 0; w < static_cast<int>(OpWave::Count); ++w) {
        const float peak = peakOf(play({.wave = static_cast<OpWave>(w)}));
        if (!(peak > 0.05f && peak < 1.0f)) {
            std::printf("      wave %d: peak %g\n", w, peak);
            wavesSound = false;
        }
    }
    check(wavesSound, "every operator wave sounds at a sane level");
    const double saw = secondHarmonicRatio({.wave = OpWave::Saw});
    check(saw > 0.4 && saw < 0.6, "a saw has its 2nd harmonic at about half the fundamental");
    // The newer waves: Alt Sine's 2nd harmonic is 3 pi / 8 of its fundamental, Organ's 4' drawbar as loud as its
    // 8', and Vowel's 2nd harmonic well below its fundamental, its formants further up.
    const double altSine = secondHarmonicRatio({.wave = OpWave::AltSine});
    const double organ = secondHarmonicRatio({.wave = OpWave::Organ});
    const double vowel = secondHarmonicRatio({.wave = OpWave::Vowel});
    std::printf("      880/440 Hz: %.3f Alt Sine, %.3f Organ, %.3f Vowel\n", altSine, organ, vowel);
    check(std::abs(altSine / (3.0 * 3.141592653589793 / 8.0) - 1.0) < 0.05 && std::abs(organ - 1.0) < 0.05 &&
              vowel < 0.7,
          "Alt Sine, Organ and Vowel have the harmonics they are made of");
    // Hard sync: a sine at 2.5 times an A4 plays 1100 Hz on its own; synced to the note, its cycles restart with the
    // A4's, so what sounds is the A4's harmonic series (440, 880, 1320 Hz) and 1100 Hz is gone.
    {
        const std::vector<float> free = play({.ratio = 2.5});
        const std::vector<float> synced = play({.sync = true, .ratio = 2.5});
        const double freeOff = magnitude(free, 1100.0) / std::max(magnitude(free, 440.0), 1e-9);
        const double syncedOff = magnitude(synced, 1100.0) / std::max(magnitude(synced, 880.0), 1e-9);
        const double syncedFundamental = magnitude(synced, 440.0) / std::max(magnitude(synced, 880.0), 1e-9);
        std::printf("      a sine at x2.5: 1100/440 Hz %.1f free; synced 1100/880 Hz %.4f, 440/880 Hz %.3f\n", freeOff,
                    syncedOff, syncedFundamental);
        check(!free.empty() && !synced.empty() && freeOff > 100.0 && syncedOff < 0.01 && syncedFundamental > 0.2,
              "a synced operator plays the note's harmonic series, not its own pitch");
    }
    // The Sync warp plays the wave 1 + 15 x |amount| times through each cycle: at 2/15 three times, so an A4 sine
    // comes out as 1320 Hz alone; at 2.5/15, 3.5 times, cut off where the cycle ends, so what sounds stays on the A4's
    // harmonics and nothing sounds at 1540 Hz. At full, 16 times: 7040 Hz alone.
    {
        const std::vector<float> three = play({.warp = OpWarp::Sync, .warpAmount = 2.0 / 15.0});
        const std::vector<float> cut = play({.warp = OpWarp::Sync, .warpAmount = 2.5 / 15.0});
        const std::vector<float> sixteen = play({.warp = OpWarp::Sync, .warpAmount = 1.0});
        const double threeOff = magnitude(three, 440.0) / std::max(magnitude(three, 1320.0), 1e-9);
        const double cutOff = magnitude(cut, 1540.0) / std::max(magnitude(cut, 1320.0), 1e-9);
        const double fullOff = magnitude(sixteen, 3520.0) / std::max(magnitude(sixteen, 7040.0), 1e-9);
        std::printf("      Sync warp on a sine: 440/1320 Hz %.4f at x3; 1540/1320 Hz %.4f at x3.5; 3520/7040 Hz %.4f "
                    "at x16\n",
                    threeOff, cutOff, fullOff);
        check(!three.empty() && !cut.empty() && !sixteen.empty() && threeOff < 0.01 && cutOff < 0.01 && fullOff < 0.01,
              "the Sync warp plays the wave several times through each cycle, on the note's harmonics");
    }
    // Squeeze on a square is its pulse width: at 0 a square has no 2nd harmonic; at +50 % (a pulse 72 % wide) and
    // -50 % (28 %) its 2nd harmonic is |sin(2 pi d)| / 2 / sin(pi d) of its fundamental, about 0.64.
    {
        const double square = secondHarmonicRatio({.wave = OpWave::Square, .warp = OpWarp::Squeeze});
        const double wide = secondHarmonicRatio({.wave = OpWave::Square, .warp = OpWarp::Squeeze, .warpAmount = 0.5});
        const double narrow =
            secondHarmonicRatio({.wave = OpWave::Square, .warp = OpWarp::Squeeze, .warpAmount = -0.5});
        std::printf("      a square's 880/440 Hz: %.3f at 50 %%, %.3f squeezed wide, %.3f narrow\n", square, wide,
                    narrow);
        check(square < 0.01 && std::abs(wide - 0.63) < 0.05 && std::abs(narrow - 0.63) < 0.05,
              "Squeeze moves a square's pulse width, and its harmonics with it");
    }

    // Filters, with A's saw routed through filter 1.
    const double lowPassed = secondHarmonicRatio(
        {.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::LowPass, .cutoffHz = 300.0});
    const double highPassed = secondHarmonicRatio(
        {.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::HighPass, .cutoffHz = 2000.0});
    std::printf("      saw 880/440 Hz: %.2f dry, %.2f low-passed at 300 Hz, %.2f high-passed at 2 kHz\n", saw,
                lowPassed, highPassed);
    check(lowPassed < saw / 2.0 && highPassed > saw * 2.0, "low-pass and high-pass reshape the spectrum");
    // A filter's Mix blends what goes in with what it makes of it: at 0 the saw comes through as it was; at 50 % its
    // 880 Hz is about half the dry saw's, as the low-pass at 300 Hz puts out little there (an eighth, out of phase,
    // taking a little more away).
    const double mixedNone = secondHarmonicRatio(
        {.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::LowPass, .cutoffHz = 300.0, .mix = 0.0});
    const std::vector<float> dry = play({.wave = OpWave::Saw}),
                             half = play({.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::LowPass,
                                          .cutoffHz = 300.0, .mix = 0.5});
    const double halfShare = magnitude(half, 880.0) / std::max(magnitude(dry, 880.0), 1e-9);
    std::printf("      saw low-passed at 300 Hz: 880/440 Hz %.2f at 0 %% mix; at 50 %% its 880 Hz %.2f of the dry saw's\n",
                mixedNone, halfShare);
    check(std::abs(mixedNone / saw - 1.0) < 0.02 && halfShare > 0.35 && halfShare < 0.6,
          "a filter's Mix blends what goes in with what it makes of it");
    // Each slope from 6 to 24 dB per octave cuts the same filters harder than the one before: both harmonics lie past
    // the low-pass's cutoff and before the high-pass's, so the 2nd falls (or rises) against the 1st by another
    // pole's worth each time.
    std::array<double, kFilterSlopes> lowBySlope{}, highBySlope{};
    for (int slope = 0; slope < kFilterSlopes; ++slope) {
        lowBySlope[slope] = secondHarmonicRatio(
            {.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::LowPass, .slope = slope, .cutoffHz = 300.0});
        highBySlope[slope] = secondHarmonicRatio(
            {.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::HighPass, .slope = slope, .cutoffHz = 2000.0});
    }
    std::printf("      6 to 24 dB: low-passed %.3f %.3f %.3f %.3f, high-passed %.2f %.2f %.2f %.2f\n", lowBySlope[0],
                lowBySlope[1], lowBySlope[2], lowBySlope[3], highBySlope[0], highBySlope[1], highBySlope[2], highBySlope[3]);
    bool steeper = true;
    for (int slope = 1; slope < kFilterSlopes; ++slope)
        steeper = steeper && lowBySlope[slope] < lowBySlope[slope - 1] / 1.4 && highBySlope[slope] > highBySlope[slope - 1] * 1.4;
    check(steeper, "each slope from 6 to 24 dB per octave cuts harder than the one before");
    // A 6 dB low-pass is a plain one-pole without resonance: an octave and a half past its cutoff, its 2nd harmonic
    // comes out at the one-pole's level against the 1st.
    const double onePole = 0.5 * std::sqrt((1.0 + std::pow(440.0 / 300.0, 2.0)) / (1.0 + std::pow(880.0 / 300.0, 2.0)));
    check(std::abs(lowBySlope[0] / onePole - 1.0) < 0.1, "the 6 dB low-pass is a one-pole");
    // A band-pass or notch comes in 12 and 24 dB only: set to 6 or 18, it plays the slope above.
    const double band6 = secondHarmonicRatio(
        {.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::BandPass, .slope = 0, .cutoffHz = 600.0});
    const double band12 = secondHarmonicRatio(
        {.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::BandPass, .slope = 1, .cutoffHz = 600.0});
    const double band18 = secondHarmonicRatio(
        {.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::BandPass, .slope = 2, .cutoffHz = 600.0});
    const double band24 = secondHarmonicRatio(
        {.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::BandPass, .slope = 3, .cutoffHz = 600.0});
    check(std::abs(band6 - band12) < 1e-6 * band12 && std::abs(band18 - band24) < 1e-6 * band24 &&
              std::abs(band12 - band24) > 0.01 * band12,
          "a band-pass set to 6 or 18 dB plays 12 or 24");
    // The ladder: without resonance each slope taps one more of its four one-pole stages, so the saw's 2nd harmonic
    // against its 1st comes out at that many one-poles' worth, an octave and a half past the cutoff.
    {
        std::array<double, kFilterSlopes> ladderBySlope{};
        bool poles = true;
        for (int slope = 0; slope < kFilterSlopes; ++slope) {
            ladderBySlope[slope] = secondHarmonicRatio(
                {.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::Ladder, .slope = slope, .cutoffHz = 300.0});
            const double expected =
                0.5 * std::pow((1.0 + std::pow(440.0 / 300.0, 2.0)) / (1.0 + std::pow(880.0 / 300.0, 2.0)), 0.5 * (slope + 1));
            poles = poles && std::abs(ladderBySlope[slope] / expected - 1.0) < 0.12;
        }
        std::printf("      ladder at 300 Hz, 6 to 24 dB: 880/440 Hz %.3f %.3f %.3f %.3f\n", ladderBySlope[0],
                    ladderBySlope[1], ladderBySlope[2], ladderBySlope[3]);
        check(poles, "the ladder's slopes tap one to four of its one-pole stages");
    }
    // At full resonance the ladder's, the diode and the Sallen-Key's self-oscillate: plucked by a saw that dies away
    // in 20 ms while its key stays down, each rings on at a tone of its own near its cutoff, steady and finite, where
    // at 80 % (below where it oscillates) it has fallen silent. How loud each rings is its own (the ladder high-pass's
    // stages pass the harmonics its saturation makes, which hold it about 5 dB under the low-pass's).
    for (FilterType oscillator : {FilterType::Ladder, FilterType::Diode, FilterType::SallenKeyLow,
                                  FilterType::SallenKeyHigh, FilterType::LadderHigh, FilterType::LadderBand}) {
        auto ringing = [&](double resonance) {
            play({.wave = OpWave::Saw, .throughFilter = true, .type = oscillator, .slope = 3, .cutoffHz = 1500.0,
                  .resonance = resonance}); // the routing; the note it plays is over
            const clap_event_param_value_t pluck[] = {paramEvent(paramIndex(0, OpParam::Sustain), 0.0),
                                                      paramEvent(paramIndex(0, OpParam::Decay), normFromTime(0.02))};
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 32, 69);
            runBlock({&pluck[0].header, &pluck[1].header, &on.header});
            runBlocks(blocksPerSecond / 2);
            std::vector<float> signal;
            for (int b = 0; b < 16; ++b) {
                if (!std::isfinite(runBlock()))
                    return std::vector<float>{};
                signal.insert(signal.end(), left.begin(), left.end());
            }
            runBlock({&chokeAll.header});
            return signal;
        };
        const std::vector<float> oscillating = ringing(1.0), resonant = ringing(0.8);
        double tone = 0.0, toneHz = 0.0;
        for (double f = 1000.0; f <= 1800.0; f += 5.0)
            if (const double m = magnitude(oscillating, f); m > tone) {
                tone = m;
                toneHz = f;
            }
        std::printf("      %s at 1.5 kHz, plucked: rings at %.0f Hz, peak %.3f at full resonance, %.5f at 80 %%\n",
                    filterTypeName(oscillator), toneHz, peakOf(oscillating), peakOf(resonant));
        const clap_event_param_value_t restore[] = {paramEvent(paramIndex(0, OpParam::Sustain), 1.0),
                                                    paramEvent(paramIndex(0, OpParam::Decay), normFromTime(1.5))};
        runBlock({&restore[0].header, &restore[1].header});
        char what[96];
        std::snprintf(what, sizeof what, "the %s self-oscillates at full resonance near its cutoff, and stays finite",
                      filterTypeName(oscillator));
        check(!oscillating.empty() && peakOf(oscillating) > 0.02f && peakOf(oscillating) < 4.0f &&
                  std::abs(toneHz / 1500.0 - 1.0) < 0.1 && peakOf(resonant) < 0.001f,
              what);
    }
    // The diode comes in 24 dB alone: set to any slope, it plays the same. The Sallen-Key's are 12 dB: without
    // resonance two real poles at the cutoff, so a saw's 2nd harmonic against its 1st comes out at two one-poles'
    // worth past a 300 Hz cutoff, and its high-pass at 2 kHz lifts it as a high-pass does.
    {
        std::array<double, kFilterSlopes> diode{};
        for (int slope = 0; slope < kFilterSlopes; ++slope)
            diode[slope] = secondHarmonicRatio(
                {.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::Diode, .slope = slope, .cutoffHz = 600.0});
        const double skLow = secondHarmonicRatio(
            {.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::SallenKeyLow, .cutoffHz = 300.0});
        const double skHigh = secondHarmonicRatio(
            {.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::SallenKeyHigh, .cutoffHz = 2000.0});
        const double twoPoles = 0.5 * (1.0 + std::pow(440.0 / 300.0, 2.0)) / (1.0 + std::pow(880.0 / 300.0, 2.0));
        std::printf("      saw 880/440 Hz: diode at 600 Hz %.4f %.4f %.4f %.4f; Sallen-Key LP at 300 Hz %.3f (two poles "
                    "%.3f), HP at 2 kHz %.2f\n",
                    diode[0], diode[1], diode[2], diode[3], skLow, twoPoles, skHigh);
        check(diode[0] == diode[3] && diode[1] == diode[3] && diode[2] == diode[3] && diode[3] < 0.5,
              "the diode plays 24 dB whatever its slope says");
        check(std::abs(skLow / twoPoles - 1.0) < 0.12 && skHigh > 1.0,
              "the Sallen-Key low-pass is two poles at its cutoff, and its high-pass lifts the 2nd harmonic");
    }
    // The ladder's high-pass and band-pass (its loop around four high-pass stages, and around low- and high-pass
    // stages in turn): without resonance each of the high-pass's slopes taps one more one-pole high-pass, lifting a
    // saw's 2nd harmonic against its 1st by that many past a 2 kHz cutoff; the band-pass at 880 Hz, at unity at its
    // center, takes the 1st harmonic an octave under it down as a two-pole band-pass does at 12 dB and as two of them
    // do at 24, set to 6 or 18 dB playing 12 or 24. The saw goes in at a quarter of an operator's level, where the
    // stages' saturation leaves it alone: at full level the high-pass stages pass the saw's jumps as spikes, which each
    // stage's saturation clips further, taking the 24 dB tap's 2nd harmonic some 19 % down.
    {
        std::array<double, kFilterSlopes> high{}, band{};
        bool poles = true;
        const double w1 = 440.0 / 2000.0, w2 = 880.0 / 2000.0;
        for (int slope = 0; slope < kFilterSlopes; ++slope) {
            high[slope] = secondHarmonicRatio({.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::LadderHigh,
                                               .slope = slope, .cutoffHz = 2000.0, .send = 0.25});
            band[slope] = secondHarmonicRatio({.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::LadderBand,
                                               .slope = slope, .cutoffHz = 880.0, .send = 0.25});
            const double expected = 0.5 * std::pow(4.0 * (1.0 + w1 * w1) / (1.0 + w2 * w2), 0.5 * (slope + 1));
            poles = poles && std::abs(high[slope] / expected - 1.0) < 0.12;
        }
        // |2s / (1 + s)^2| at half the center is 0.8, and its square for 24 dB: the 2nd harmonic at the center at 1.
        const double ladderBand12 = 0.5 / 0.8, ladderBand24 = 0.5 / (0.8 * 0.8);
        std::printf("      saw 880/440 Hz: ladder HP at 2 kHz, 6 to 24 dB, %.3f %.3f %.3f %.3f; ladder BP at 880 Hz, "
                    "6 to 24 dB, %.3f %.3f %.3f %.3f (12 dB %.3f, 24 dB %.3f)\n",
                    high[0], high[1], high[2], high[3], band[0], band[1], band[2], band[3], ladderBand12, ladderBand24);
        check(poles, "the ladder high-pass's slopes tap one to four one-pole high-passes");
        check(band[0] == band[1] && band[2] == band[3] && std::abs(band[1] / ladderBand12 - 1.0) < 0.12 &&
                  std::abs(band[3] / ladderBand24 - 1.0) < 0.12,
              "the ladder band-pass is a two-pole band-pass at 12 dB and two of them at 24, 6 and 18 playing 12 and 24");
    }
    // The Formant type puts noise through a vowel's formants: A's first at 600 Hz, I's at 250 Hz, each louder there
    // than at the other's (with the cutoff at its middle, where the formants aren't moved).
    {
        auto band = [&](const std::vector<float> &signal, double hz) { // the mean magnitude 30 Hz either side
            double sum = 0.0;
            int n = 0;
            for (double f = hz - 30.0; f <= hz + 30.0; f += 5.0, ++n)
                sum += magnitude(signal, f);
            return sum / n;
        };
        const Patch noise{.wave = OpWave::Noise,
                          .throughFilter = true,
                          .type = FilterType::Formant,
                          .cutoffHz = cutoffFromNorm(kDefaultCutoff),
                          .resonance = 0.3};
        Patch a = noise, i = noise;
        i.vowel = 0.5;
        const std::vector<float> atA = play(a), atI = play(i);
        const double aRatio = band(atA, 600.0) / band(atA, 250.0), iRatio = band(atI, 250.0) / band(atI, 600.0);
        std::printf("      formant on noise: A 600 Hz over 250 Hz %.1f, I 250 Hz over 600 Hz %.1f\n", aRatio, iRatio);
        check(aRatio > 3.0 && iRatio > 3.0, "the Formant type puts noise through a vowel's formants, as Vowel picks it");
    }
    // The Morph type plays the state-variable filter's responses at its ends and middle, at 12 and at 24 dB: the
    // low-pass at 0, the high-pass at 1, and at 0.5 the band-pass or the notch, as its mode says; and between, between
    // them (a saw's 2nd harmonic against its 1st, through a resonant 1 kHz cutoff). Set to 6 or 18 dB, it plays 12 or
    // 24, as the band-pass and notch do.
    {
        auto ratio = [&](FilterType type, int slope, double morph, MorphMode mode) {
            return secondHarmonicRatio({.wave = OpWave::Saw, .throughFilter = true, .type = type, .slope = slope,
                                        .cutoffHz = 1000.0, .resonance = 0.3, .morph = morph, .morphMode = mode});
        };
        auto same = [](double a, double b) { return std::abs(a - b) <= 1e-4 * std::max(std::abs(b), 1e-6); };
        bool plays = true, along = true;
        for (int slope : {1, 3}) {
            const double low = ratio(FilterType::LowPass, slope, 0.0, MorphMode::Band),
                         band = ratio(FilterType::BandPass, slope, 0.0, MorphMode::Band),
                         notch = ratio(FilterType::Notch, slope, 0.0, MorphMode::Band),
                         high = ratio(FilterType::HighPass, slope, 0.0, MorphMode::Band);
            const double atLow = ratio(FilterType::Morph, slope, 0.0, MorphMode::Band),
                         atBand = ratio(FilterType::Morph, slope, 0.5, MorphMode::Band),
                         atNotch = ratio(FilterType::Morph, slope, 0.5, MorphMode::Notch),
                         atHigh = ratio(FilterType::Morph, slope, 1.0, MorphMode::Notch),
                         between = ratio(FilterType::Morph, slope, 0.75, MorphMode::Band);
            std::printf("      saw 880/440 Hz through 1 kHz at %d dB: morph at 0 %.4f (low-pass %.4f), 0.5 %.4f (band-pass "
                        "%.4f), 0.5 notch %.4f (notch %.4f), 1 %.4f (high-pass %.4f), 0.75 %.4f\n",
                        slopeDb(slope), atLow, low, atBand, band, atNotch, notch, atHigh, high, between);
            plays = plays && same(atLow, low) && same(atBand, band) && same(atNotch, notch) && same(atHigh, high);
            along = along && between > std::min(band, high) && between < std::max(band, high);
        }
        const bool stepped = ratio(FilterType::Morph, 0, 0.3, MorphMode::Band) ==
                                 ratio(FilterType::Morph, 1, 0.3, MorphMode::Band) &&
                             ratio(FilterType::Morph, 2, 0.3, MorphMode::Band) ==
                                 ratio(FilterType::Morph, 3, 0.3, MorphMode::Band);
        check(plays, "the Morph type plays the low-pass, the band-pass or notch and the high-pass at its ends and "
                     "middle, at 12 and 24 dB");
        check(along && stepped, "the Morph type goes between them along the way, and set to 6 or 18 dB plays 12 or 24");
    }
    // The regular low-pass (at 12 and 24 dB), the ladder (at 24), the diode and the Sallen-Key low-pass sound unlike one
    // another, at the same cutoff and resonance: a saw's harmonics through each (its response's shape), the 3rd
    // harmonic a sine under each one's cutoff comes out with (its saturation), and how far the note falls as the
    // resonance rises (its loss of bass). Each pair differs by at least 3 dB in one of them.
    {
        struct Measured {
            const char *name;
            FilterType type;
            int slope;
            std::array<double, 6> harmonics{}; // the saw's 2nd to 7th against its 1st, in dB
            double third = 0.0, thinning = 0.0;
        };
        std::array<Measured, 5> lows{{{"low-pass 12", FilterType::LowPass, 1},
                                      {"low-pass 24", FilterType::LowPass, 3},
                                      {"ladder 24", FilterType::Ladder, 3},
                                      {"diode", FilterType::Diode, 3},
                                      {"Sallen-Key LP", FilterType::SallenKeyLow, 1}}};
        auto db = [](double ratio) { return 20.0 * std::log10(std::max(ratio, 1e-9)); };
        for (Measured &m : lows) {
            const std::vector<float> sawn = play({.wave = OpWave::Saw, .throughFilter = true, .type = m.type,
                                                 .slope = m.slope, .cutoffHz = 1000.0, .resonance = 0.6});
            for (int h = 2; h <= 7; ++h)
                m.harmonics[h - 2] = db(magnitude(sawn, 440.0 * h) / magnitude(sawn, 440.0));
            const std::vector<float> sine =
                play({.throughFilter = true, .type = m.type, .slope = m.slope, .cutoffHz = 3000.0, .resonance = 0.3});
            m.third = db(magnitude(sine, 1320.0) / magnitude(sine, 440.0));
            m.thinning = db(magnitude(play({.throughFilter = true, .type = m.type, .slope = m.slope,
                                            .cutoffHz = 3000.0, .resonance = 0.9}),
                                      440.0) /
                            magnitude(play({.throughFilter = true, .type = m.type, .slope = m.slope,
                                            .cutoffHz = 3000.0, .resonance = 0.0}),
                                      440.0));
            std::printf("      %-14s saw through 1 kHz at 60 %%, 2nd-7th: %6.1f %6.1f %6.1f %6.1f %6.1f %6.1f dB; sine's 3rd "
                        "%6.1f dB; note at 90 %% %+5.1f dB\n",
                        m.name, m.harmonics[0], m.harmonics[1], m.harmonics[2], m.harmonics[3], m.harmonics[4],
                        m.harmonics[5], m.third, m.thinning);
        }
        bool apart = true;
        for (size_t i = 0; i < lows.size(); ++i)
            for (size_t j = i + 1; j < lows.size(); ++j) {
                double most = std::max(std::abs(lows[i].third - lows[j].third),
                                       std::abs(lows[i].thinning - lows[j].thinning));
                for (size_t h = 0; h < lows[i].harmonics.size(); ++h)
                    most = std::max(most, std::abs(lows[i].harmonics[h] - lows[j].harmonics[h]));
                if (most < 3.0) {
                    std::printf("      %s and %s differ by only %.1f dB\n", lows[i].name, lows[j].name, most);
                    apart = false;
                }
            }
        check(apart, "the low-pass, the ladder, the diode and the Sallen-Key low-pass each sound unlike the others");
    }
    // The ladder colours what goes through it where the low-pass doesn't: an A4 sine well under both cutoffs comes
    // out of the low-pass clean and out of the ladder with a 3rd harmonic from its saturation, more with Drive; and as
    // its resonance rises the ladder thins the note, which the low-pass leaves as it was.
    {
        auto at = [&](FilterType type, double resonance, double drive) {
            return play({.throughFilter = true, .type = type, .slope = 3, .cutoffHz = 3000.0, .resonance = resonance,
                         .drive = drive});
        };
        auto db = [](double ratio) { return 20.0 * std::log10(std::max(ratio, 1e-9)); };
        auto third = [&](const std::vector<float> &signal) { return db(magnitude(signal, 1320.0) / magnitude(signal, 440.0)); };
        const std::vector<float> low = at(FilterType::LowPass, 0.3, 0.0), ladder = at(FilterType::Ladder, 0.3, 0.0),
                                 driven = at(FilterType::Ladder, 0.3, 0.5);
        const double lowThird = third(low), ladderThird = third(ladder), drivenThird = third(driven);
        const double lowThin = db(magnitude(at(FilterType::LowPass, 0.9, 0.0), 440.0) /
                                  magnitude(at(FilterType::LowPass, 0.0, 0.0), 440.0));
        const double ladderThin = db(magnitude(at(FilterType::Ladder, 0.9, 0.0), 440.0) /
                                     magnitude(at(FilterType::Ladder, 0.0, 0.0), 440.0));
        std::printf("      A4 sine under a 3 kHz cutoff, 3rd harmonic: low-pass %.0f dB, ladder %.0f dB, driven ladder "
                    "%.0f dB; the note at 90 %% resonance: low-pass %+.1f dB, ladder %+.1f dB\n",
                    lowThird, ladderThird, drivenThird, lowThin, ladderThin);
        check(lowThird < -80.0 && ladderThird > -45.0 && drivenThird > ladderThird + 6.0,
              "the ladder saturates what goes through it, more with Drive, where the low-pass stays clean");
        check(std::abs(lowThin) < 0.5 && ladderThin < -2.0,
              "the ladder thins the note as its resonance rises, where the low-pass doesn't");
    }
    bool filtersSound = true;
    for (int t = 0; t < static_cast<int>(FilterType::Count); ++t) {
        for (int slope = 0; slope < kFilterSlopes; ++slope) {
            const float peak = peakOf(play({.wave = OpWave::Saw,
                                            .throughFilter = true,
                                            .type = static_cast<FilterType>(t),
                                            .slope = slope,
                                            .cutoffHz = 1200.0,
                                            .resonance = 0.9}));
            if (!(peak > 0.005f && peak < 4.0f)) {
                std::printf("      filter type %d at %d dB: peak %g\n", t, slopeDb(slope), peak);
                filtersSound = false;
            }
        }
    }
    check(filtersSound, "every filter type passes sound and stays finite at high resonance, at every slope");

    // Switched off, an operator is silent, and a filter passes nothing sent into it.
    {
        const clap_event_param_value_t aOff = paramEvent(paramIndex(0, OpParam::Enabled), 0.0);
        const clap_event_param_value_t aOn = paramEvent(paramIndex(0, OpParam::Enabled), 1.0);
        const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 45, 60);
        runBlock({&aOff.header, &on.header});
        const float operatorOff = runBlocks(4);
        runBlock({&chokeAll.header, &aOn.header});
        check(operatorOff == 0.0f, "a switched-off operator is silent");

        // A only through filter 1, which goes out, with the filter switched off.
        const clap_event_param_value_t route[] = {
            paramEvent(paramIndex(0, OpParam::Out), 0.0),
            paramEvent(sendIndex(0, 0), 1.0),
            paramEvent(paramIndex(0, FilterParam::Enabled), 0.0),
            paramEvent(paramIndex(0, FilterParam::Out), 1.0),
        };
        const clap_event_note_t on2 = noteEvent(CLAP_EVENT_NOTE_ON, 46, 60);
        runBlock({&route[0].header, &route[1].header, &route[2].header, &route[3].header, &on2.header});
        const float filterOff = runBlocks(4);
        runBlock({&chokeAll.header});
        check(filterOff == 0.0f, "a switched-off filter passes nothing");
        // Switched on, like a shaper or an operator it isn't heard until it goes out: routed nowhere it is silent,
        // and by its Out it sounds.
        auto throughFilter = [&](double out) {
            const clap_event_param_value_t settings[] = {paramEvent(paramIndex(0, FilterParam::Enabled), 1.0),
                                                         paramEvent(paramIndex(0, FilterParam::Out), out)};
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 47, 60);
            runBlock({&settings[0].header, &settings[1].header, &on.header});
            const float peak = runBlocks(4);
            runBlock({&chokeAll.header});
            return peak;
        };
        const float filterNowhere = throughFilter(0.0), filterOut = throughFilter(1.0);
        std::printf("      A through filter 1: peak %.4f routed nowhere, %.3f going out\n", filterNowhere, filterOut);
        check(filterNowhere == 0.0f && filterOut > 0.05f, "a filter routed nowhere isn't heard, and goes out by its Out");
        const clap_event_param_value_t restore[] = {paramEvent(paramIndex(0, OpParam::Out), 1.0),
                                                    paramEvent(sendIndex(0, 0), 0.0),
                                                    paramEvent(paramIndex(0, FilterParam::Enabled), 0.0),
                                                    paramEvent(paramIndex(0, FilterParam::Out), 0.0)};
        runBlock({&restore[0].header, &restore[1].header, &restore[2].header, &restore[3].header});
    }

    // Shapers. B's sine through shaper 1 onto A modulates A, as B itself would; switched off, the shaper passes
    // nothing on. A's sine through shaper 1, a hard clip, into filter 1 (open) comes out squared off, with odd
    // harmonics, where a soft curve without drive leaves a quieter one a sine. A shaper routed nowhere isn't heard;
    // with its To Out up, it goes straight out, as an operator does.
    {
        auto playShaped = [&](const std::vector<std::pair<int, double>> &changes) {
            std::vector<clap_event_param_value_t> evs;
            for (const auto &[index, value] : changes)
                evs.push_back(paramEvent(index, value));
            const clap_event_note_t a4 = noteEvent(CLAP_EVENT_NOTE_ON, 21, 69);
            std::vector<const clap_event_header_t *> events;
            for (const clap_event_param_value_t &ev : evs)
                events.push_back(&ev.header);
            events.push_back(&a4.header);
            runBlock(events);
            runBlocks(4);
            std::vector<float> signal;
            for (int b = 0; b < 16; ++b) {
                runBlock();
                signal.insert(signal.end(), left.begin(), left.end());
            }
            runBlock({&chokeAll.header});
            return signal;
        };
        const int shaperOn = paramIndex(0, ShaperParam::Enabled);
        const std::vector<float> modulated = playShaped({{paramIndex(0, OpParam::Wave), 0.0}, // A a sine again
                                                         {paramIndex(1, OpParam::Enabled), 1.0},
                                                         {paramIndex(1, OpParam::Out), 0.0},
                                                         {matrixIndex(1, 0), 0.0},
                                                         {shaperOn, 1.0},
                                                         {shaperSendIndex(1, 0), 1.0},
                                                         {shaperModIndex(0, 0), 0.4}});
        const std::vector<float> unmodulated = playShaped({{shaperOn, 0.0}});
        const double shapedFm = magnitude(modulated, 880.0) / magnitude(modulated, 440.0);
        const double offFm = magnitude(unmodulated, 880.0) / magnitude(unmodulated, 440.0);
        const auto mode = static_cast<double>(ClipMode::Hard);
        const std::vector<float> clipped = playShaped({{shaperOn, 1.0},
                                                       {shaperSendIndex(1, 0), 0.0},
                                                       {shaperModIndex(0, 0), 0.0},
                                                       {paramIndex(0, OpParam::Out), 0.0},
                                                       {shaperSendIndex(0, 0), 1.0},
                                                       {shaperFilterIndex(0, 0), 1.0},
                                                       {paramIndex(0, FilterParam::Enabled), 1.0},
                                                       {paramIndex(0, FilterParam::Out), 1.0},
                                                       {paramIndex(0, FilterParam::Type), 0.0},
                                                       {paramIndex(0, FilterParam::Cutoff), 1.0},
                                                       {paramIndex(0, FilterParam::Resonance), 0.0},
                                                       {paramIndex(0, ShaperParam::Mode), mode},
                                                       {paramIndex(0, ShaperParam::Drive), 24.0},
                                                       {paramIndex(0, ShaperParam::Link), 0.0},
                                                       {paramIndex(0, ShaperParam::Output), -6.0}});
        const std::vector<float> clean = playShaped({{shaperSendIndex(0, 0), 0.25}, // where tanh is still nearly straight
                                                     {paramIndex(0, ShaperParam::Mode), static_cast<double>(ClipMode::Soft)},
                                                     {paramIndex(0, ShaperParam::Drive), 0.0},
                                                     {paramIndex(0, ShaperParam::Output), 0.0}});
        const float alone = peakOf(playShaped({{shaperFilterIndex(0, 0), 0.0}}));
        const float direct = peakOf(playShaped({{paramIndex(0, ShaperParam::Out), 1.0}}));
        const double clippedThird = magnitude(clipped, 1320.0) / magnitude(clipped, 440.0);
        const double cleanThird = magnitude(clean, 1320.0) / magnitude(clean, 440.0);
        std::printf("      A by B through shaper 1, 880/440 Hz: %.3f (%.4f off); A through a hard shaper into F1, "
                    "1320/440 Hz: %.3f (%.4f soft, undriven); a shaper alone: peak %.4f, straight out %.4f\n",
                    shapedFm, offFm, clippedThird, cleanThird, alone, direct);
        check(shapedFm > 0.1 && offFm < 0.01, "a shaper's output modulates an operator, and one that is off doesn't");
        check(clippedThird > 0.15 && cleanThird < 0.05, "a shaper clips what goes through it into a filter");
        check(alone == 0.0f && direct > 0.05f,
              "a shaper routed nowhere isn't heard, and goes straight out by its To Out");
        // A filter feeds a shaper too: A only into F1, wide open, and F1 into the hard, driven S1, which goes out,
        // squares the sine off; with F1 sending it nothing, nothing is heard.
        const std::vector<float> filterClipped = playShaped({{shaperSendIndex(0, 0), 0.0},
                                                             {sendIndex(0, 0), 1.0},
                                                             {paramIndex(0, FilterParam::Out), 0.0},
                                                             {filterShaperIndex(0, 0), 1.0},
                                                             {paramIndex(0, ShaperParam::Mode), mode},
                                                             {paramIndex(0, ShaperParam::Drive), 24.0},
                                                             {paramIndex(0, ShaperParam::Output), -6.0}});
        const float filterAlone = peakOf(playShaped({{filterShaperIndex(0, 0), 0.0}}));
        const double filterThird = magnitude(filterClipped, 1320.0) / magnitude(filterClipped, 440.0);
        std::printf("      A through F1 into a hard shaper, 1320/440 Hz: %.3f; F1 sending it nothing: peak %.4f\n",
                    filterThird, filterAlone);
        check(filterThird > 0.15 && filterAlone == 0.0f, "a filter's output goes through a shaper it feeds");
        // Round in a loop, F1 into S1 and S1 back into F1, the shaper driven hard and the filter resonant: what the
        // shaper gets from the filter fades away once the note's operators have, so the note still ends.
        {
            playShaped({{filterShaperIndex(0, 0), 1.0},
                        {shaperFilterIndex(0, 0), 1.0},
                        {paramIndex(0, FilterParam::Resonance), 0.9}});
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 31, 57);
            const clap_event_note_t off = noteEvent(CLAP_EVENT_NOTE_OFF, 31, 57);
            out.noteEnds.clear();
            runBlock({&on.header});
            runBlocks(8);
            runBlock({&off.header});
            for (uint32_t b = 0; b < 2 * blocksPerSecond && out.noteEnds.empty(); ++b)
                runBlock();
            check(out.noteEnds.size() == 1 && runBlock() == 0.0f,
                  "a filter and a shaper feeding each other in a loop end with their note");
        }
        // The same loop with the shaper's input going through it unshaped (Mix 0) and F1 a comb tuned as high as it
        // goes, whose peaks lift it past unity: it grows, but stays finite, so S1 modulating A can't take A's phase
        // anywhere it has no table; and the note still ends.
        double type = 0.0, cutoff = 0.0;
        params->get_value(plugin, idOfIndex(paramIndex(0, FilterParam::Type)), &type);
        params->get_value(plugin, idOfIndex(paramIndex(0, FilterParam::Cutoff)), &cutoff);
        {
            playShaped({{paramIndex(0, ShaperParam::Mix), 0.0},
                        {paramIndex(0, FilterParam::Type), static_cast<double>(FilterType::Comb)},
                        {paramIndex(0, FilterParam::Cutoff), 1.0},
                        {shaperModIndex(0, 0), 1.0}});
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 32, 57);
            const clap_event_note_t off = noteEvent(CLAP_EVENT_NOTE_OFF, 32, 57);
            out.noteEnds.clear();
            bool finite = std::isfinite(runBlock({&on.header}));
            for (uint32_t b = 0; b < blocksPerSecond; ++b)
                finite = std::isfinite(runBlock()) && finite;
            finite = std::isfinite(runBlock({&off.header})) && finite;
            for (uint32_t b = 0; b < 2 * blocksPerSecond && out.noteEnds.empty(); ++b)
                finite = std::isfinite(runBlock()) && finite;
            check(finite && out.noteEnds.size() == 1,
                  "a filter and a shaper feeding each other past unity stay finite and end with their note");
        }
        const clap_event_param_value_t restore[] = {
            paramEvent(paramIndex(0, ShaperParam::Mix), 1.0),    paramEvent(shaperModIndex(0, 0), 0.0),
            paramEvent(paramIndex(0, FilterParam::Type), type),  paramEvent(paramIndex(0, FilterParam::Cutoff), cutoff),
            paramEvent(paramIndex(0, OpParam::Out), 1.0),        paramEvent(shaperSendIndex(0, 0), 0.0),
            paramEvent(shaperOn, 0.0),                           paramEvent(paramIndex(0, FilterParam::Enabled), 0.0),
            paramEvent(paramIndex(0, ShaperParam::Link), 1.0),   paramEvent(paramIndex(0, ShaperParam::Drive), 6.0),
            paramEvent(paramIndex(0, ShaperParam::Out), 0.0),   paramEvent(paramIndex(0, FilterParam::Out), 0.0),
            paramEvent(sendIndex(0, 0), 0.0),                    paramEvent(filterShaperIndex(0, 0), 0.0),
            paramEvent(shaperFilterIndex(0, 0), 0.0),            paramEvent(paramIndex(0, FilterParam::Resonance), 0.3)};
        std::vector<const clap_event_header_t *> events;
        for (const clap_event_param_value_t &ev : restore)
            events.push_back(&ev.header);
        runBlock(events);

        // Shapers feed shapers: A into S1, hard and driven, which only feeds S2, soft and undriven, which goes out:
        // the sine comes out squared off, so S1 runs though nothing but S2 hears it; with S1 feeding S2 nothing,
        // nothing is heard.
        const int s2On = paramIndex(1, ShaperParam::Enabled);
        const std::vector<float> chained = playShaped({{paramIndex(0, OpParam::Out), 0.0},
                                                       {shaperOn, 1.0},
                                                       {s2On, 1.0},
                                                       {shaperSendIndex(0, 0), 1.0},
                                                       {paramIndex(0, ShaperParam::Mode), mode},
                                                       {paramIndex(0, ShaperParam::Drive), 24.0},
                                                       {paramIndex(0, ShaperParam::Link), 0.0},
                                                       {paramIndex(0, ShaperParam::Output), -6.0},
                                                       {shaperShaperIndex(0, 1), 1.0},
                                                       {paramIndex(1, ShaperParam::Drive), 0.0},
                                                       {paramIndex(1, ShaperParam::Link), 0.0},
                                                       {paramIndex(1, ShaperParam::Out), 1.0}});
        const float chainAlone = peakOf(playShaped({{shaperShaperIndex(0, 1), 0.0}}));
        const double chainedThird = magnitude(chained, 1320.0) / magnitude(chained, 440.0);
        // A shaper feeding itself back: A a little into S1, soft and undriven, nearly a sine; fed back at 90 %, its
        // own output drives it into its curve.
        const std::vector<float> plain = playShaped({{s2On, 0.0},
                                                     {shaperSendIndex(0, 0), 0.25},
                                                     {paramIndex(0, ShaperParam::Mode), static_cast<double>(ClipMode::Soft)},
                                                     {paramIndex(0, ShaperParam::Drive), 0.0},
                                                     {paramIndex(0, ShaperParam::Output), 0.0},
                                                     {paramIndex(0, ShaperParam::Out), 1.0}});
        const std::vector<float> fedBack = playShaped({{shaperShaperIndex(0, 0), 0.9}});
        const double plainThird = magnitude(plain, 1320.0) / magnitude(plain, 440.0);
        const double fedBackThird = magnitude(fedBack, 1320.0) / magnitude(fedBack, 440.0);
        std::printf("      A through a hard S1 into S2, 1320/440 Hz: %.3f; S1 feeding S2 nothing: peak %.4f; S1 fed "
                    "back at 90 %%, 1320/440 Hz: %.3f (%.4f without)\n",
                    chainedThird, chainAlone, fedBackThird, plainThird);
        check(chainedThird > 0.15 && chainAlone == 0.0f, "a shaper feeds another shaper, which goes out");
        check(fedBackThird > 0.1 && plainThird < 0.05, "a shaper fed back into itself drives itself into its curve");
        // S1 and S2 feeding themselves and each other at 100 %, their input going through unshaped (Mix 0), so the
        // loop lifts itself past unity, and both modulating A: they stay finite, and the note still ends.
        {
            playShaped({{s2On, 1.0},
                        {shaperShaperIndex(0, 0), 1.0},
                        {shaperShaperIndex(0, 1), 1.0},
                        {shaperShaperIndex(1, 0), 1.0},
                        {shaperShaperIndex(1, 1), 1.0},
                        {paramIndex(0, ShaperParam::Mix), 0.0},
                        {paramIndex(1, ShaperParam::Mix), 0.0},
                        {shaperModIndex(0, 0), 1.0},
                        {shaperModIndex(1, 0), 1.0},
                        {paramIndex(0, OpParam::Out), 1.0}});
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 33, 57);
            const clap_event_note_t off = noteEvent(CLAP_EVENT_NOTE_OFF, 33, 57);
            out.noteEnds.clear();
            bool finite = std::isfinite(runBlock({&on.header}));
            for (uint32_t b = 0; b < blocksPerSecond; ++b)
                finite = std::isfinite(runBlock()) && finite;
            finite = std::isfinite(runBlock({&off.header})) && finite;
            for (uint32_t b = 0; b < 2 * blocksPerSecond && out.noteEnds.empty(); ++b)
                finite = std::isfinite(runBlock()) && finite;
            check(finite && out.noteEnds.size() == 1 && runBlock() == 0.0f,
                  "shapers feeding themselves and each other past unity stay finite and end with their note");
        }
        std::vector<std::pair<int, double>> defaults{{paramIndex(0, OpParam::Out), 1.0},
                                                     {shaperSendIndex(0, 0), 0.0}};
        const std::pair<ShaperParam, double> shaperDefaults[] = {
            {ShaperParam::Enabled, 0.0}, {ShaperParam::Mode, static_cast<double>(ClipMode::Soft)},
            {ShaperParam::Drive, 6.0},   {ShaperParam::Output, 0.0},
            {ShaperParam::Mix, 1.0},     {ShaperParam::Link, 1.0},
            {ShaperParam::Out, 0.0}};
        for (int sh = 0; sh < kShapers; ++sh) {
            for (const auto &[field, value] : shaperDefaults)
                defaults.push_back({paramIndex(sh, field), value});
            defaults.push_back({shaperModIndex(sh, 0), 0.0});
            for (int to = 0; to < kShapers; ++to)
                defaults.push_back({shaperShaperIndex(sh, to), 0.0});
        }
        std::vector<clap_event_param_value_t> back;
        for (const auto &[index, value] : defaults)
            back.push_back(paramEvent(index, value));
        events.clear();
        for (const clap_event_param_value_t &ev : back)
            events.push_back(&ev.header);
        runBlock(events);

        // Filters feed earlier filters and themselves. A only into F2, both low-passes wide open, F2 feeding F1 back,
        // which goes out: A is heard, and with F2 feeding F1 nothing, nothing is. F1 fed back into itself at 90 %
        // grows louder.
        std::vector<std::pair<int, double>> filterWas;
        for (int f = 0; f < kFilters; ++f)
            for (FilterParam field : {FilterParam::Type, FilterParam::Cutoff, FilterParam::Resonance}) {
                double value = 0.0;
                params->get_value(plugin, idOfIndex(paramIndex(f, field)), &value);
                filterWas.push_back({paramIndex(f, field), value});
            }
        std::vector<std::pair<int, double>> open{{paramIndex(0, OpParam::Out), 0.0},     {sendIndex(0, 0), 0.0},
                                                 {sendIndex(0, 1), 1.0},                 {filterLinkIndex(1, 0), 1.0},
                                                 {paramIndex(0, FilterParam::Out), 1.0}, {paramIndex(1, FilterParam::Out), 0.0}};
        for (int f = 0; f < kFilters; ++f)
            open.insert(open.end(), {{paramIndex(f, FilterParam::Enabled), 1.0},
                                     {paramIndex(f, FilterParam::Type), 0.0},
                                     {paramIndex(f, FilterParam::Cutoff), 1.0},
                                     {paramIndex(f, FilterParam::Resonance), 0.0}});
        const float backward = peakOf(playShaped(open));
        const float backAlone = peakOf(playShaped({{filterLinkIndex(1, 0), 0.0}}));
        const float plainFilter = peakOf(playShaped({{sendIndex(0, 1), 0.0}, {sendIndex(0, 0), 1.0}}));
        const float fedBackFilter = peakOf(playShaped({{filterLinkIndex(0, 0), 0.9}}));
        std::printf("      A through F2 into F1: peak %.4f (%.4f with F2 feeding F1 nothing); F1 fed back at 90 %%: "
                    "peak %.4f (%.4f without)\n",
                    backward, backAlone, fedBackFilter, plainFilter);
        check(backward > 0.05f && backAlone == 0.0f, "a filter feeds an earlier filter, which goes out");
        check(fedBackFilter > 2.0f * plainFilter, "a filter fed back into itself grows louder");
        // Both filters feeding themselves and each other at 100 %, F1 a resonant comb tuned as high as it goes and
        // modulating A: they stay finite, and the note still ends.
        {
            playShaped({{filterLinkIndex(0, 0), 1.0},
                        {filterLinkIndex(0, 1), 1.0},
                        {filterLinkIndex(1, 0), 1.0},
                        {filterLinkIndex(1, 1), 1.0},
                        {paramIndex(0, FilterParam::Type), static_cast<double>(FilterType::Comb)},
                        {paramIndex(0, FilterParam::Resonance), 0.9},
                        {filterModIndex(0, 0), 1.0},
                        {paramIndex(0, OpParam::Out), 1.0}});
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 34, 57);
            const clap_event_note_t off = noteEvent(CLAP_EVENT_NOTE_OFF, 34, 57);
            out.noteEnds.clear();
            bool finite = std::isfinite(runBlock({&on.header}));
            for (uint32_t b = 0; b < blocksPerSecond; ++b)
                finite = std::isfinite(runBlock()) && finite;
            finite = std::isfinite(runBlock({&off.header})) && finite;
            for (uint32_t b = 0; b < 2 * blocksPerSecond && out.noteEnds.empty(); ++b)
                finite = std::isfinite(runBlock()) && finite;
            check(finite && out.noteEnds.size() == 1 && runBlock() == 0.0f,
                  "filters feeding themselves and each other past unity stay finite and end with their note");
        }
        std::vector<std::pair<int, double>> filtersBack = filterWas;
        filtersBack.insert(filtersBack.end(), {{paramIndex(0, OpParam::Out), 1.0}, {sendIndex(0, 0), 0.0},
                                               {sendIndex(0, 1), 0.0}, {filterModIndex(0, 0), 0.0}});
        for (int f = 0; f < kFilters; ++f) {
            filtersBack.insert(filtersBack.end(), {{paramIndex(f, FilterParam::Enabled), 0.0},
                                                   {paramIndex(f, FilterParam::Out), 0.0}});
            for (int to = 0; to < kFilters; ++to)
                filtersBack.push_back({filterLinkIndex(f, to), 0.0});
        }
        back.clear();
        for (const auto &[index, value] : filtersBack)
            back.push_back(paramEvent(index, value));
        events.clear();
        for (const clap_event_param_value_t &ev : back)
            events.push_back(&ev.header);
        runBlock(events);
    }

    // A voice through a self-oscillating ladder, diode or Sallen-Key still ends after its release: once its operators
    // have faded, the filter is held below where it oscillates, and rings out.
    for (FilterType oscillator : {FilterType::Ladder, FilterType::Diode, FilterType::SallenKeyLow,
                                  FilterType::SallenKeyHigh}) {
        play({.wave = OpWave::Saw, .throughFilter = true, .type = oscillator, .slope = 3, .cutoffHz = 800.0,
              .resonance = 1.0});
        const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 31, 57);
        const clap_event_note_t off = noteEvent(CLAP_EVENT_NOTE_OFF, 31, 57);
        out.noteEnds.clear();
        bool finite = std::isfinite(runBlock({&on.header}));
        for (int b = 0; b < 8; ++b)
            finite = std::isfinite(runBlock()) && finite;
        finite = std::isfinite(runBlock({&off.header})) && finite;
        for (uint32_t b = 0; b < 2 * blocksPerSecond && out.noteEnds.empty(); ++b)
            finite = std::isfinite(runBlock()) && finite;
        char what[96];
        std::snprintf(what, sizeof what, "a voice through a self-oscillating %s ends after its release",
                      filterTypeName(oscillator));
        check(finite && out.noteEnds.size() == 1 && runBlock() == 0.0f, what);
    }

    // A voice ringing through a resonant comb still ends after its release.
    {
        play({.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::Comb, .resonance = 1.0});
        const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 30, 57);
        const clap_event_note_t off = noteEvent(CLAP_EVENT_NOTE_OFF, 30, 57);
        out.noteEnds.clear();
        runBlock({&on.header});
        runBlocks(8);
        runBlock({&off.header});
        for (uint32_t b = 0; b < 2 * blocksPerSecond && out.noteEnds.empty(); ++b)
            runBlock();
        check(out.noteEnds.size() == 1 && runBlock() == 0.0f, "filter tails end and report NOTE_END");
        // Back to the default routing for the CPU check.
        const clap_event_param_value_t outOn = paramEvent(paramIndex(0, OpParam::Out), 1.0);
        const clap_event_param_value_t sendOff = paramEvent(sendIndex(0, 0), 0.0);
        const clap_event_param_value_t sine = paramEvent(paramIndex(0, OpParam::Wave), 0.0);
        runBlock({&outOn.header, &sendOff.header, &sine.header});
    }

    // Unison: four copies spread across the stereo field; without spread both sides match.
    auto unisonStereo = [&](double spread) {
        const clap_event_param_value_t settings[] = {
            paramEvent(paramIndex(0, OpParam::Unison), 4.0),
            paramEvent(paramIndex(0, OpParam::UnisonDetune), normFromUnisonDetune(30.0)),
            paramEvent(paramIndex(0, OpParam::UnisonSpread), spread),
        };
        const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 40, 60);
        runBlock({&settings[0].header, &settings[1].header, &settings[2].header, &on.header});
        float peak = 0.0f, difference = 0.0f;
        for (int b = 0; b < 8; ++b) {
            peak = std::max(peak, runBlock());
            for (uint32_t i = 0; i < kBlock; ++i)
                difference = std::max(difference, std::fabs(left[i] - right[i]));
        }
        runBlock({&chokeAll.header});
        return std::pair(peak, difference);
    };
    const auto [widePeak, wide] = unisonStereo(1.0);
    const auto [centeredPeak, centered] = unisonStereo(0.0);
    std::printf("      unison x4: peak %.3f, L/R difference %.3f spread, %.1g centered\n", widePeak, wide, centered);
    check(widePeak > 0.05f && widePeak < 1.0f && centeredPeak > 0.05f && wide > 0.01f && centered < 1e-6f,
          "unison copies spread across the stereo field");
    const clap_event_param_value_t unisonOff = paramEvent(paramIndex(0, OpParam::Unison), 1.0);
    runBlock({&unisonOff.header});

    // An operator's Pan: A hard left puts out nothing on the right and the left at the equal-power gain, through a
    // filter too; a modulator panned changes nothing it modulates, since what operators hear stays mono.
    {
        struct Take {
            float left = 0.0f, right = 0.0f;
            std::vector<float> samples;
        };
        auto run = [&](const std::vector<std::pair<int, double>> &values) {
            std::vector<clap_event_param_value_t> evs;
            for (const auto &[index, value] : values)
                evs.push_back(paramEvent(index, value));
            std::vector<const clap_event_header_t *> events;
            for (const clap_event_param_value_t &ev : evs)
                events.push_back(&ev.header);
            runBlock(events);
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 46, 69);
            runBlock({&on.header});
            Take take;
            for (int b = 0; b < 8; ++b) {
                runBlock();
                for (uint32_t i = 0; i < kBlock; ++i) {
                    take.left = std::max(take.left, std::fabs(left[i]));
                    take.right = std::max(take.right, std::fabs(right[i]));
                    take.samples.push_back(left[i]);
                }
            }
            runBlock({&chokeAll.header});
            return take;
        };
        const int aPan = paramIndex(0, OpParam::Pan), bPan = paramIndex(1, OpParam::Pan);
        const Take middle = run({{aPan, 0.0}});
        const Take hardLeft = run({{aPan, -1.0}});
        const Take hardRight = run({{aPan, 1.0}});
        const Take filtered = run({{aPan, -1.0},
                                    {paramIndex(0, OpParam::Out), 0.0},
                                    {sendIndex(0, 0), 1.0},
                                    {paramIndex(0, FilterParam::Enabled), 1.0},
                                    {paramIndex(0, FilterParam::Out), 1.0}});
        std::printf("      pan: centered %.3f/%.3f, left %.3f/%.4f, right %.4f/%.3f, filtered left %.3f/%.4f\n",
                    middle.left, middle.right, hardLeft.left, hardLeft.right, hardRight.left, hardRight.right,
                    filtered.left, filtered.right);
        check(middle.left > 0.05f && std::abs(middle.left - middle.right) < 1e-6f &&
                  std::abs(hardLeft.left / middle.left - std::sqrt(2.0f)) < 0.01f && hardLeft.right < 1e-6f &&
                  std::abs(hardRight.right / middle.left - std::sqrt(2.0f)) < 0.01f && hardRight.left < 1e-6f,
              "an operator's Pan places it, equal-power");
        check(filtered.left > 0.01f && filtered.right < 1e-6f, "an operator panned through a filter stays panned");
        const Take modulated = run({{aPan, 0.0},
                                     {paramIndex(0, OpParam::Out), 1.0},
                                     {sendIndex(0, 0), 0.0},
                                     {paramIndex(0, FilterParam::Enabled), 0.0},
                                     {paramIndex(0, FilterParam::Out), 0.0},
                                     {paramIndex(1, OpParam::Enabled), 1.0},
                                     {matrixIndex(1, 0), 0.5}});
        const Take modulatorPanned = run({{bPan, 1.0}});
        check(modulated.samples == modulatorPanned.samples && modulated.left > 0.05f,
              "a modulator's Pan leaves what it modulates alone");
        // Keyboard scaling, set by the host: an A4 with A's breakpoint an octave under it (A3) and its right side at
        // -6 dB an octave comes out at half the level, an exponential side the same an octave out; the breakpoint moved
        // with no depth leaves it as it was, sample for sample.
        {
            const int brk = paramIndex(0, OpParam::KeyBreak), rightDepth = paramIndex(0, OpParam::KeyRightDepth),
                      rightCurve = paramIndex(0, OpParam::KeyRightCurve);
            const Take plain = run({{paramIndex(1, OpParam::Enabled), 0.0}, {matrixIndex(1, 0), 0.0}, {bPan, 0.0}});
            const Take moved = run({{brk, 57.0}});
            const Take scaled = run({{rightDepth, -6.0}});
            const Take scaledExp = run({{rightCurve, 1.0}});
            run({{rightDepth, 0.0}, {rightCurve, 0.0}, {brk, 60.0}});
            const float halfLevel = std::pow(10.0f, -6.0f / 20.0f);
            std::printf("      keyboard scaling: an A4 at %.3f, x%.3f an octave over its breakpoint (%.3f exponential)\n",
                        plain.left, scaled.left / plain.left, scaledExp.left / plain.left);
            check(plain.left > 0.05f && moved.samples == plain.samples &&
                      std::abs(scaled.left / plain.left - halfLevel) < 0.01f &&
                      std::abs(scaledExp.left / plain.left - halfLevel) < 0.01f,
                  "keyboard scaling set by the host takes an operator's level down above its breakpoint");
        }
        const clap_event_param_value_t back[] = {paramEvent(bPan, 0.0), paramEvent(matrixIndex(1, 0), 0.0),
                                                 paramEvent(paramIndex(1, OpParam::Enabled), 0.0)};
        runBlock({&back[0].header, &back[1].header, &back[2].header});
    }

    // Phase randomization: at 0 % every note starts the waveform at the same
    // point, so two notes begin identically; at 100 % they don't.
    auto firstBlocksMatch = [&](double amount) {
        const clap_event_param_value_t phase = paramEvent(paramIndex(0, OpParam::PhaseRandom), amount);
        runBlock({&phase.header});
        std::vector<float> takes[2];
        for (std::vector<float> &take : takes) {
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 45, 69);
            runBlock({&on.header});
            take = left;
            runBlock({&chokeAll.header});
        }
        return takes[0] == takes[1];
    };
    const bool samePhase = firstBlocksMatch(0.0);
    const bool randomPhase = !firstBlocksMatch(1.0);
    check(samePhase && randomPhase, "phase randomization: notes start alike at 0 %, differently at 100 %");
    const clap_event_param_value_t phaseOff = paramEvent(paramIndex(0, OpParam::PhaseRandom), 0.0);
    runBlock({&phaseOff.header});

    // Sets params in one block, before the next check.
    // The effects as the editor wires them: the slots that hold one, one after another in `fxOrderNow` (by number to
    // begin with), from the effects graph's input to its output. Setting an effect's type rewires them, as adding or
    // removing one in the editor does (unless a check wires the graph itself, `fxWired` off); setChainOrder() puts
    // them in another order.
    std::array<double, kFxSlots> fxTypes{};
    FxOrder fxOrderNow = fxOrderStarting({});
    bool fxWired = true;
    auto chainWires = [&]() {
        std::vector<int> chain;
        for (int slot : fxOrderNow)
            if (fxTypes[slot] != static_cast<double>(FxType::None))
                chain.push_back(slot);
        return fxChainWires(chain);
    };
    auto setParams = [&](const std::vector<std::pair<int, double>> &given) {
        std::vector<std::pair<int, double>> values = given;
        bool typed = false;
        for (const auto &[index, value] : given)
            if (const int slot = fxSlotOf(index); slot >= 0 && index == paramIndex(slot, FxParam::Type)) {
                fxTypes[slot] = value;
                typed = true;
            }
        if (typed && fxWired)
            for (const auto &wire : chainWires())
                values.push_back(wire);
        std::vector<clap_event_param_value_t> evs;
        for (const auto &[index, value] : values)
            evs.push_back(paramEvent(index, value));
        std::vector<const clap_event_header_t *> events;
        for (const clap_event_param_value_t &ev : evs)
            events.push_back(&ev.header);
        runBlock(events);
    };
    auto setChainOrder = [&](std::initializer_list<int> first) {
        fxOrderNow = fxOrderStarting(first);
        setParams(chainWires());
    };

    // Noise slope on A: white noise jumps from sample to sample, pink much less and
    // brown hardly at all, all about as loud. Spread decorrelates left and right.
    {
        struct Measure {
            double rms, roughness, correlation;
        };
        auto measure = [&](double slope, double spread) {
            setParams({{paramIndex(0, OpParam::Wave), static_cast<double>(OpWave::Noise)},
                       {paramIndex(0, OpParam::NoiseSlope), slope},
                       {paramIndex(0, OpParam::UnisonSpread), spread}});
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 70, 60);
            runBlock({&on.header});
            runBlocks(blocksPerSecond / 10); // the color filters settle
            double ll = 0.0, rr = 0.0, lr = 0.0, steps = 0.0;
            float previous = left[kBlock - 1];
            for (uint32_t b = 0; b < blocksPerSecond; ++b) {
                runBlock();
                for (uint32_t i = 0; i < kBlock; ++i) {
                    ll += left[i] * left[i];
                    rr += right[i] * right[i];
                    lr += left[i] * right[i];
                    steps += (left[i] - previous) * (left[i] - previous);
                    previous = left[i];
                }
            }
            runBlock({&chokeAll.header});
            return Measure{std::sqrt(ll / (blocksPerSecond * kBlock)), steps / ll, lr / std::sqrt(ll * rr)};
        };
        const Measure white = measure(0.0, 0.0), pink = measure(0.5, 0.0), brown = measure(1.0, 0.0);
        const Measure spread = measure(0.5, 1.0);
        std::printf("      noise roughness white %.3f, pink %.3f, brown %.4f; rms %.3f / %.3f / %.3f\n",
                    white.roughness, pink.roughness, brown.roughness, white.rms, pink.rms, brown.rms);
        std::printf("      left/right correlation %.3f narrow, %.3f at full spread\n", pink.correlation,
                    spread.correlation);
        auto similar = [&](double rms) { return rms > white.rms * 0.7 && rms < white.rms * 1.41; };
        check(white.roughness > 1.5 && pink.roughness > 0.2 && pink.roughness < 1.2 && brown.roughness < 0.05,
              "the noise slope moves from white through pink to brown");
        check(similar(pink.rms) && similar(brown.rms), "noise keeps its loudness across slopes");
        check(pink.correlation > 0.999 && std::abs(spread.correlation) < 0.1,
              "noise spread decorrelates left and right");
        setParams({{paramIndex(0, OpParam::Wave), 0.0},
                   {paramIndex(0, OpParam::NoiseSlope), 0.0},
                   {paramIndex(0, OpParam::UnisonSpread), 0.5}});
    }

    // LFO sync: a square LFO 1 at -100 % on A's output, set to 0.5, swings it half the depth either way: muted
    // in the first half of each cycle, full in the second. At 1/4 a cycle takes 0.5 s at 120 bpm and 1 s at
    // 60 bpm, so 0.35 s into the note it is sounding at 120 bpm and still muted at 60.
    {
        clap_event_transport_t transport{};
        transport.header = {sizeof(transport), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
        transport.flags = CLAP_TRANSPORT_HAS_TEMPO;
        proc.transport = &transport;
        setParams({{paramIndex(0, SourceParam::Type), static_cast<double>(SourceType::Lfo)},
                   {paramIndex(0, SourceParam::Shape), static_cast<double>(LfoShape::Square)},
                   {paramIndex(0, SourceParam::Sync), 1.0},
                   {paramIndex(0, SourceParam::Division), 13.0}, // 1/4
                   {paramIndex(0, OpParam::Out), 0.5},
                   {slotTargetIndex(0, 0), slotTargetValue(paramIndex(0, OpParam::Out))},
                   {slotAmountIndex(0, 0), -1.0}});
        auto levelAt = [&](double bpm, double seconds) {
            transport.tempo = bpm;
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 60, 69);
            runBlock({&on.header});
            runBlocks(static_cast<uint32_t>(seconds * kSampleRate / kBlock) - 1);
            const float peak = runBlock();
            runBlock({&chokeAll.header});
            return peak;
        };
        const float early = levelAt(120.0, 0.1), fast = levelAt(120.0, 0.35), slow = levelAt(60.0, 0.35);
        std::printf("      synced square LFO at 0.35 s: %.3f at 120 bpm, %.3f at 60 bpm\n", fast, slow);
        check(early == 0.0f && fast > 0.1f && slow == 0.0f, "a synced LFO follows the host tempo");

        // The synth's own tempo, a setting that goes in through the state's settings chunk: with the title bar's H off
        // and the tempo at 60 BPM, the LFO plays at 60 whatever the host's, muted at 0.35 s with the host at 120; the H
        // on again, it follows the host's again. A project from before them follows the host.
        auto setOwnTempo = [&](bool sync, float bpm) {
            MemoryStream saved;
            state->save(plugin, &saved.out);
            float *settings = settingsOf(saved);
            if (!settings)
                return false;
            settings[3] = sync ? 1.0f : 0.0f;
            settings[4] = bpm;
            return state->load(plugin, &saved.in);
        };
        MemoryStream fresh;
        state->save(plugin, &fresh.out);
        const float *freshSettings = settingsOf(fresh);
        const bool syncedFirst = freshSettings && freshSettings[3] == 1.0f && freshSettings[4] == 140.0f;
        const bool ownSet = setOwnTempo(false, 60.0f);
        const float own = levelAt(120.0, 0.35);
        MemoryStream ownKept;
        state->save(plugin, &ownKept.out);
        const float *ownSettings = settingsOf(ownKept);
        const bool ownSaved = ownSettings && ownSettings[3] == 0.0f && ownSettings[4] == 60.0f;
        setOwnTempo(true, 60.0f);
        const float followed = levelAt(120.0, 0.35);
        std::printf("      synced square LFO at 0.35 s, the host at 120 bpm: %.3f at its own 60, %.3f following the "
                    "host again\n",
                    own, followed);
        check(syncedFirst && ownSet && ownSaved && own == 0.0f && followed > 0.1f,
              "with host sync off, a synced LFO plays at the synth's own tempo, saved in the state's settings chunk");

        // Modulated, its note value moves in steps: a macro at 10 % of the 29 values (8/1 to 1/64T) takes 1/4 to 1/8
        // turned up (2.8 steps, rounded to 3), where 0.35 s in falls in the muted half of its third cycle, and turned a
        // little (0.4 of a step) leaves it at 1/4, still sounding. Host modulation does the same.
        const int division = paramIndex(0, SourceParam::Division);
        setParams({{slotTargetIndex(kMaxSources, 0), slotTargetValue(division)},
                   {slotAmountIndex(kMaxSources, 0), 0.1},
                   {paramIndex(0, MacroParam::Value), 1.0}});
        const float eighth = levelAt(120.0, 0.35);
        setParams({{paramIndex(0, MacroParam::Value), 0.4 / 2.8}});
        const float withinStep = levelAt(120.0, 0.35);
        setParams({{slotTargetIndex(kMaxSources, 0), 0.0},
                   {slotAmountIndex(kMaxSources, 0), 0.0},
                   {paramIndex(0, MacroParam::Value), 0.0}});
        auto hostModded = [&](double amount) {
            const clap_event_param_mod_t mod = paramModEvent(division, -1, amount);
            runBlock({&mod.header});
            const float peak = levelAt(120.0, 0.35);
            const clap_event_param_mod_t unmod = paramModEvent(division, -1, 0.0);
            runBlock({&unmod.header});
            return peak;
        };
        const float hostEighth = hostModded(2.6), hostWithin = hostModded(0.4);
        std::printf("      synced square LFO at 0.35 s, its note value modulated: %.3f by 2.6 steps, %.3f by 0.4; by "
                    "the host %.3f and %.3f\n",
                    eighth, withinStep, hostEighth, hostWithin);
        // Hosts aren't given it, but its slots' and the host's modulation reach it the same way.
        const clap_param_info_flags divisionFlags = paramTable()[division].flags;
        const bool flagged = (divisionFlags & CLAP_PARAM_IS_MODULATABLE) && (divisionFlags & CLAP_PARAM_IS_STEPPED);
        check(flagged && eighth == 0.0f && withinStep > 0.1f && hostEighth == 0.0f && hostWithin > 0.1f,
              "a synced LFO's note value takes modulation in steps");

        // Anchored, it stands where the playing transport puts it rather than starting with the note: a note at beat
        // 2.6 is in the second half of a cycle (sounding) from its start, one at beat 3.1 in the first (muted). The
        // host sends the same position each block, so it stays there. Retriggered, a note at 2.6 starts muted.
        auto anchoredAt = [&](double beats, bool anchor) {
            setParams({{paramIndex(0, SourceParam::Anchor), anchor ? 1.0 : 0.0}});
            transport.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_IS_PLAYING | CLAP_TRANSPORT_HAS_BEATS_TIMELINE;
            transport.tempo = 120.0;
            transport.song_pos_beats = static_cast<clap_beattime>(std::llround(beats * CLAP_BEATTIME_FACTOR));
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 60, 69);
            runBlock({&on.header});
            runBlocks(2);
            const float peak = runBlock();
            runBlock({&chokeAll.header});
            transport.flags = CLAP_TRANSPORT_HAS_TEMPO;
            return peak;
        };
        const float secondHalf = anchoredAt(2.6, true), firstHalf = anchoredAt(3.1, true),
                    retriggered = anchoredAt(2.6, false);
        std::printf("      anchored square LFO: %.3f at beat 2.6, %.3f at 3.1; retriggered at 2.6: %.3f\n", secondHalf,
                    firstHalf, retriggered);
        check(secondHalf > 0.1f && firstHalf == 0.0f && retriggered == 0.0f,
              "an anchored LFO stands where the host's transport puts it");
        // At a tempo of its own, 240 BPM with the host at 120, it counts the beats from the host's time at its own
        // tempo: twice as many, beat 2.6 standing at 5.2, in the first half of a cycle (muted), and 3.3 at 6.6 (sounding).
        setOwnTempo(false, 240.0f);
        const float ownAt26 = anchoredAt(2.6, true), ownAt33 = anchoredAt(3.3, true);
        setOwnTempo(true, 240.0f);
        setParams({{paramIndex(0, SourceParam::Anchor), 0.0}});
        std::printf("      anchored square LFO at its own 240 bpm, the host at 120: %.3f at beat 2.6, %.3f at 3.3\n",
                    ownAt26, ownAt33);
        check(ownAt26 == 0.0f && ownAt33 > 0.1f,
              "an anchored LFO at the synth's own tempo counts the host's time in its own beats");
        proc.transport = nullptr;
        setParams({{paramIndex(0, SourceParam::Sync), 0.0}});

        // A Curve source in its place, its shape drawn as the same square, at the free 2 Hz rate: up for the first half
        // of the cycle (muted), down for the second. Set by the host, it keeps the LFO's polarity, bipolar.
        setParams({{paramIndex(0, SourceParam::Type), static_cast<double>(SourceType::Curve)},
                   {paramIndex(0, SourceParam::Rate), normFromRate(2.0)},
                   {shapeCountIndex(0), 4.0},
                   {shapePointIndex(0, 0, PointField::Y), 1.0},
                   {shapePointIndex(0, 1, PointField::X), 0.499},
                   {shapePointIndex(0, 1, PointField::Y), 1.0},
                   {shapePointIndex(0, 2, PointField::X), 0.5},
                   {shapePointIndex(0, 2, PointField::Y), -1.0},
                   {shapePointIndex(0, 3, PointField::X), 0.999},
                   {shapePointIndex(0, 3, PointField::Y), -1.0}});
        const float drawnEarly = levelAt(120.0, 0.1), drawnLate = levelAt(120.0, 0.35);
        std::printf("      drawn square LFO: %.3f at 0.1 s, %.3f at 0.35 s\n", drawnEarly, drawnLate);
        check(drawnEarly == 0.0f && drawnLate > 0.1f, "a Curve source follows its points");

        // Free: notes don't restart the LFO. After a reset, a note's 0.1 s falls in
        // the muted first half of the shared clock; a later note started so that its
        // 0.1 s lands at 0.35 s on the clock hears the second half. Retriggered, both
        // are muted.
        auto twoNotes = [&](double free) {
            setParams({{paramIndex(0, SourceParam::Free), free}});
            plugin->reset(plugin); // the clock starts over
            const float first = levelAt(120.0, 0.1); // 20 blocks, measured in the 19th
            runBlocks(static_cast<uint32_t>(0.35 * kSampleRate / kBlock) - 20 - 18);
            return std::pair(first, levelAt(120.0, 0.1));
        };
        const auto [freeFirst, freeLater] = twoNotes(1.0);
        const auto [retrigFirst, retrigLater] = twoNotes(0.0);
        std::printf("      free square LFO 0.1 s into each note: %.3f then %.3f (retriggered %.3f then %.3f)\n",
                    freeFirst, freeLater, retrigFirst, retrigLater);
        check(freeFirst == 0.0f && freeLater > 0.1f && retrigFirst == 0.0f && retrigLater == 0.0f,
              "a free LFO keeps running across notes; a retriggered one restarts");

        // Phase: started half way through its cycle, the drawn square sounds 0.1 s into a note; free, it keeps the
        // shared clock, muted 0.1 s after a reset. A one-shot runs from there to the cycle's end: 0.35 s in, it has
        // ended, muted, where from the cycle's start it still sounds (checked below).
        setParams({{paramIndex(0, SourceParam::Phase), 0.5}});
        const float phased = levelAt(120.0, 0.1);
        const float phasedFree = twoNotes(1.0).first;
        setParams({{paramIndex(0, SourceParam::Free), 0.0}, {paramIndex(0, SourceParam::OneShot), 1.0}});
        const float phasedOneShot = levelAt(120.0, 0.35);
        setParams({{paramIndex(0, SourceParam::OneShot), 0.0}, {paramIndex(0, SourceParam::Phase), 0.0}});
        std::printf("      drawn square at 50 %% phase: %.3f at 0.1 s, %.3f free, one-shot %.3f at 0.35 s\n", phased,
                    phasedFree, phasedOneShot);
        check(phased > 0.1f && phasedFree == 0.0f && phasedOneShot == 0.0f,
              "an LFO's Phase sets where notes start it, and a free one keeps its clock");

        // One-shot: the drawn square runs once and then stays at its end, where the
        // cycle started (muted); looping, 0.85 s in is back in the sounding half.
        const float looping = levelAt(120.0, 0.85);
        setParams({{paramIndex(0, SourceParam::OneShot), 1.0}});
        const float oneShot = levelAt(120.0, 0.85), oneShotEarly = levelAt(120.0, 0.35);
        std::printf("      drawn square at 0.85 s: %.3f looping, %.3f one-shot (%.3f at 0.35 s)\n", looping, oneShot,
                    oneShotEarly);
        check(looping > 0.1f && oneShot == 0.0f && oneShotEarly > 0.1f, "a one-shot LFO runs one cycle, then stays");
        setParams({{paramIndex(0, SourceParam::OneShot), 0.0}});

        // Unipolar: in the low half the square is 0 instead of -1, so it leaves A at 0.5 where the bipolar one
        // pushes it up half the depth, to 1; in the high half it takes the whole depth off.
        const float bipolarLow = levelAt(120.0, 0.35);
        setParams({{paramIndex(0, SourceParam::Unipolar), 1.0}});
        const float unipolarLow = levelAt(120.0, 0.35), unipolarHigh = levelAt(120.0, 0.1);
        std::printf("      square on A's output in its low half: %.3f bipolar, %.3f unipolar\n", bipolarLow,
                    unipolarLow);
        check(std::abs(unipolarLow / bipolarLow - 0.5f) < 0.02f && unipolarHigh == 0.0f,
              "a unipolar LFO swings from 0 instead of both ways");
        setParams({{paramIndex(0, SourceParam::Shape), 0.0}, {paramIndex(0, SourceParam::Type), 0.0},
                   {paramIndex(0, SourceParam::Unipolar), 0.0}, {paramIndex(0, OpParam::Out), 1.0},
                   {slotTargetIndex(0, 0), 0.0}, {slotAmountIndex(0, 0), 0.0}});
    }

    // The sequencer. In Host, it plays with the host's transport: with no key held, its note on the first step sounds,
    // processing doesn't sleep while it may start notes, and no NOTE_END comes for a note of its own. In Key, a key held
    // plays the pattern, and its NOTE_END comes once it is let go.
    {
        clap_event_transport_t transport{};
        transport.header = {sizeof(transport), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
        transport.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_IS_PLAYING | CLAP_TRANSPORT_HAS_BEATS_TIMELINE;
        transport.tempo = 120.0;
        double beats = 0.0;
        proc.transport = &transport;
        auto playFor = [&](double seconds, std::vector<const clap_event_header_t *> events = {}) {
            float peak = 0.0f;
            for (uint32_t b = 0; b < static_cast<uint32_t>(seconds * kSampleRate / kBlock); ++b) {
                transport.song_pos_beats = static_cast<clap_beattime>(std::llround(beats * CLAP_BEATTIME_FACTOR));
                peak = std::max(peak, runBlock(b == 0 ? events : std::vector<const clap_event_header_t *>{}));
                beats += kBlock / kSampleRate * transport.tempo / 60.0;
            }
            return peak;
        };
        out.noteEnds.clear();
        setParams({{paramIndex(SeqParam::Enabled), 1.0},
                   {paramIndex(SeqParam::Play), static_cast<double>(SeqPlay::Host)},
                   {seqNoteIndex(0, 0, SeqNoteParam::Start), 0.0},
                   {seqNoteIndex(0, 0, SeqNoteParam::Length), 2.0},
                   {seqNoteIndex(0, 0, SeqNoteParam::Pitch), 69.0}});
        beats = 0.0;
        const float hostPlayed = playFor(0.2);
        const float hostAfter = playFor(1.0); // the note ended at 0.25 s, the next comes at 2 s
        const bool awake = status == CLAP_PROCESS_CONTINUE;
        const bool noOwnEnds = out.noteEnds.empty();
        std::printf("      sequencer with the transport: %.3f, then %.4f, %s\n", hostPlayed, hostAfter,
                    awake ? "still processing" : "asleep");
        check(hostPlayed > 0.05f && awake && noOwnEnds,
              "the sequencer plays with the host's transport, keeps processing and reports no ends of its own");

        transport.flags = CLAP_TRANSPORT_HAS_TEMPO; // stopped
        setParams({{paramIndex(SeqParam::Play), static_cast<double>(SeqPlay::Key)}});
        const float idle = playFor(0.5);
        const clap_event_note_t keyOn = noteEvent(CLAP_EVENT_NOTE_ON, 7, 64);
        const clap_event_note_t keyOff = noteEvent(CLAP_EVENT_NOTE_OFF, 7, 64);
        const float keyed = playFor(0.2, {&keyOn.header});
        const bool heldNoEnd = out.noteEnds.empty();
        playFor(0.1, {&keyOff.header});
        const bool keyEnded = out.noteEnds.size() == 1 && out.noteEnds[0].note_id == 7;
        const float after = (playFor(1.0), playFor(0.1));
        check(idle == 0.0f && keyed > 0.05f && heldNoEnd && keyEnded && after == 0.0f,
              "in Key, a key held plays the pattern, and its end is reported as it is let go");
        setParams({{paramIndex(SeqParam::Enabled), 0.0},
                   {paramIndex(SeqParam::Play), static_cast<double>(SeqPlay::Key)},
                   {seqNoteIndex(0, 0, SeqNoteParam::Length), 0.0},
                   {seqNoteIndex(0, 0, SeqNoteParam::Pitch), 60.0}});
        out.noteEnds.clear();
        proc.transport = nullptr;
    }

    // Hold: with a short decay to silence, A still sounds 0.2 s in while a 0.3 s hold lasts.
    {
        auto levelAt = [&](double hold, double seconds) {
            setParams({{paramIndex(0, OpParam::Hold), hold}});
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 71, 69);
            runBlock({&on.header});
            runBlocks(static_cast<uint32_t>(seconds * kSampleRate / kBlock) - 1);
            const float peak = runBlock();
            runBlock({&chokeAll.header});
            return peak;
        };
        setParams({{paramIndex(0, OpParam::Decay), normFromTime(0.01)}, {paramIndex(0, OpParam::Sustain), 0.0}});
        const float held = levelAt(normFromTime(0.3), 0.2), after = levelAt(normFromTime(0.3), 0.4),
                    none = levelAt(0.0, 0.2);
        std::printf("      0.2 s into a 0.3 s hold: %.3f (%.4f at 0.4 s, %.4f without the hold)\n", held, after, none);
        check(held > 0.2f && after < 1e-3f && none < 1e-3f, "the hold keeps the envelope at full level");
        setParams({{paramIndex(0, OpParam::Hold), 0.0},
                   {paramIndex(0, OpParam::Decay), normFromTime(1.5)},
                   {paramIndex(0, OpParam::Sustain), 1.0}});
    }

    // Pitch: an envelope at full sustain, at +12.5 % of A's ±48 st Pitch range, moves the A4 up an octave.
    {
        const int place = 5;
        setParams({{paramIndex(place, SourceParam::Type), static_cast<double>(SourceType::Env)},
                   {paramIndex(place, SourceParam::Sustain), 1.0},
                   {slotTargetIndex(place, 0), slotTargetValue(paramIndex(0, OpParam::Transpose))},
                   {slotAmountIndex(place, 0), 0.125}});
        const std::vector<float> lifted = play({});
        setParams({{paramIndex(place, SourceParam::Type), 0.0}, {slotTargetIndex(place, 0), 0.0},
                   {slotAmountIndex(place, 0), 0.0}});
        const std::vector<float> plain = play({});
        std::printf("      enveloped pitch: 880/440 Hz %.2f, plain %.3f\n", magnitude(lifted, 880.0) / magnitude(lifted, 440.0),
                    magnitude(plain, 880.0) / magnitude(plain, 440.0));
        check(magnitude(lifted, 880.0) > 10.0 * magnitude(lifted, 440.0) &&
                  magnitude(plain, 440.0) > 10.0 * magnitude(plain, 880.0),
              "an envelope on an operator's pitch transposes it");
    }

    // Envelope curves on A: halfway through a 0.4 s segment, a curve of 1 has nearly
    // arrived, -1 has hardly left, and a straight segment is about halfway there.
    {
        const double segment = normFromTime(0.4);
        auto halfway = [&](int curveParam, double curve, bool release) {
            setParams({{curveParam, curve}});
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 70, 69);
            const clap_event_note_t off = noteEvent(CLAP_EVENT_NOTE_OFF, 70, 69);
            runBlock({&on.header});
            if (release) {
                runBlocks(blocksPerSecond / 10);
                runBlock({&off.header});
            }
            runBlocks(static_cast<uint32_t>(0.2 * kSampleRate / kBlock) - 1);
            const float peak = runBlock();
            runBlock({&chokeAll.header});
            return peak;
        };
        auto shapes = [&](int curveParam, bool release) {
            return std::array<float, 3>{halfway(curveParam, -1.0, release), halfway(curveParam, 0.0, release),
                                        halfway(curveParam, 1.0, release)};
        };
        setParams({{paramIndex(0, OpParam::Attack), segment}, {paramIndex(0, OpParam::Sustain), 1.0}});
        const auto attack = shapes(paramIndex(0, OpParam::AttackCurve), false);
        setParams({{paramIndex(0, OpParam::Attack), 0.0},
                   {paramIndex(0, OpParam::AttackCurve), 0.0},
                   {paramIndex(0, OpParam::Decay), segment},
                   {paramIndex(0, OpParam::Sustain), 0.0}});
        const auto decay = shapes(paramIndex(0, OpParam::DecayCurve), false);
        setParams({{paramIndex(0, OpParam::DecayCurve), kExponentialCurve},
                   {paramIndex(0, OpParam::Sustain), 1.0},
                   {paramIndex(0, OpParam::Release), segment}});
        const auto release = shapes(paramIndex(0, OpParam::ReleaseCurve), true);
        std::printf("      halfway at curve -1 / 0 / 1: attack %.3f %.3f %.3f, decay %.3f %.3f %.3f, release %.3f %.3f "
                    "%.3f\n",
                    attack[0], attack[1], attack[2], decay[0], decay[1], decay[2], release[0], release[1], release[2]);
        check(attack[2] > 1.6f * attack[1] && attack[0] < 0.1f * attack[1], "an attack curve bends the rise");
        check(decay[0] > 1.6f * decay[1] && decay[2] < 0.1f * decay[1], "a decay curve bends the fall");
        check(release[0] > 1.6f * release[1] && release[2] < 0.1f * release[1], "a release curve bends the release");
        setParams({{paramIndex(0, OpParam::Decay), normFromTime(1.5)},
                   {paramIndex(0, OpParam::Release), normFromTime(0.015)},
                   {paramIndex(0, OpParam::ReleaseCurve), kExponentialCurve}});
    }

    // A Custom wave plays the partials it is drawn from: the second alone sounds an octave up.
    setParams({{partialLevelIndex(0, 0), 0.0}, {partialLevelIndex(0, 1), 1.0}});
    const double octave = secondHarmonicRatio({.wave = OpWave::Custom});
    setParams({{partialLevelIndex(0, 0), 1.0}, {partialLevelIndex(0, 1), 0.0}});
    const double fundamental = secondHarmonicRatio({.wave = OpWave::Custom});
    std::printf("      Custom wave 880/440 Hz: %.1f with the second partial alone, %.4f with the first\n", octave,
                fundamental);
    check(octave > 20.0 && fundamental < 0.01, "a Custom wave plays the partials it is drawn from");
    // It plays as many partials as its count says, 32 to begin with: the 40th alone is silent, until there are 64.
    // Turned back down, the 40th keeps its level, unheard.
    setParams({{partialLevelIndex(0, 0), 0.0}, {partialLevelIndex(0, 39), 1.0}});
    const float at32 = peakOf(play({.wave = OpWave::Custom}));
    setParams({{partialCountIndex(0), 64.0}});
    const float at64 = peakOf(play({.wave = OpWave::Custom}));
    setParams({{partialCountIndex(0), 32.0}, {partialLevelIndex(0, 0), 1.0}});
    std::printf("      Custom wave with the 40th partial alone: peak %.3f of 32, %.3f of 64\n", at32, at64);
    check(at32 < 1e-4 && at64 > 0.05, "a Custom wave plays only as many partials as its count");
    setParams({{partialLevelIndex(0, 39), 0.0}});

    // A macro moves what it is mapped to, for every voice: mapped to A's output at -100 % and turned up, it
    // silences A; turned down, A sounds again.
    {
        setParams({{slotTargetIndex(kMaxSources, 0), slotTargetValue(paramIndex(0, OpParam::Out))},
                   {slotAmountIndex(kMaxSources, 0), -1.0},
                   {paramIndex(0, MacroParam::Value), 1.0}});
        const float muted = peakOf(play({}));
        setParams({{paramIndex(0, MacroParam::Value), 0.0}});
        const float sounding = peakOf(play({}));
        setParams({{slotTargetIndex(kMaxSources, 0), 0.0}, {slotAmountIndex(kMaxSources, 0), 0.0}});
        std::printf("      macro on A's output: peak %.3f turned up, %.3f turned down\n", muted, sounding);
        check(muted < 0.01f && sounding > 0.1f, "a macro moves its target for every voice, as far as it is turned");
        // Bipolar, it moves nothing at the knob's middle and half its depth at the ends: A's output stays full at the
        // middle, comes down by half turned up, and turned down would go past full, where it stays.
        setParams({{slotTargetIndex(kMaxSources, 0), slotTargetValue(paramIndex(0, OpParam::Out))},
                   {slotAmountIndex(kMaxSources, 0), -1.0},
                   {paramIndex(0, MacroParam::Bipolar), 1.0},
                   {paramIndex(0, MacroParam::Value), 0.5}});
        const float middle = peakOf(play({}));
        setParams({{paramIndex(0, MacroParam::Value), 1.0}});
        const float up = peakOf(play({}));
        setParams({{paramIndex(0, MacroParam::Value), 0.0}});
        const float down = peakOf(play({}));
        setParams({{slotTargetIndex(kMaxSources, 0), 0.0},
                   {slotAmountIndex(kMaxSources, 0), 0.0},
                   {paramIndex(0, MacroParam::Bipolar), 0.0}});
        std::printf("      bipolar macro on A's output at -100 %%: peak %.3f at the middle, %.3f up, %.3f down (%.3f "
                    "without it)\n",
                    middle, up, down, sounding);
        check(std::abs(middle - sounding) < 1e-3f && up > 0.4f * sounding && up < 0.6f * sounding &&
                  std::abs(down - sounding) < 1e-3f,
              "a bipolar macro moves nothing at its middle and half its depth either way");
    }

    // The mod wheel moves nothing until it is assigned; then it is a macro of its own: mapped to A's output at
    // -100 % and turned up, it silences A.
    {
        const int wheel = paramIndex(GlobalParam::ModWheel);
        const float resting = peakOf(play({}));
        setParams({{wheel, 1.0}});
        const float unassigned = peakOf(play({}));
        setParams({{slotTargetIndex(kWheelSource, 0), slotTargetValue(paramIndex(0, OpParam::Out))},
                   {slotAmountIndex(kWheelSource, 0), -1.0}});
        const float muted = peakOf(play({}));
        setParams({{wheel, 0.0}, {slotTargetIndex(kWheelSource, 0), 0.0}, {slotAmountIndex(kWheelSource, 0), 0.0}});
        std::printf("      mod wheel up: peak %.3f unassigned (%.3f down), %.3f on A's output at -100 %%\n", unassigned,
                    resting, muted);
        check(std::abs(unassigned - resting) < 1e-4f && muted < 0.01f,
              "the mod wheel moves only what it is assigned to, like a macro");
        // Bipolar, like a macro: down, it takes A's output up from where it is (already full), and all the way up
        // half of the depth down.
        setParams({{slotTargetIndex(kWheelSource, 0), slotTargetValue(paramIndex(0, OpParam::Out))},
                   {slotAmountIndex(kWheelSource, 0), -1.0},
                   {paramIndex(WheelParam::Bipolar), 1.0}});
        const float bipolarDown = peakOf(play({}));
        setParams({{wheel, 1.0}});
        const float bipolarUp = peakOf(play({}));
        setParams({{wheel, 0.0},
                   {slotTargetIndex(kWheelSource, 0), 0.0},
                   {slotAmountIndex(kWheelSource, 0), 0.0},
                   {paramIndex(WheelParam::Bipolar), 0.0}});
        std::printf("      bipolar mod wheel on A's output at -100 %%: peak %.3f down, %.3f up\n", bipolarDown, bipolarUp);
        check(std::abs(bipolarDown - resting) < 1e-3f && bipolarUp > 0.4f * resting && bipolarUp < 0.6f * resting,
              "a bipolar mod wheel swings its target both ways");

        // A hardware mod wheel (MIDI CC 1) moves the Mod Wheel param, which the host is told of, and its targets with
        // it. Back down by CC 1 too: for a moment after the plugin tells the host a value, it takes none for it.
        setParams({{slotTargetIndex(kWheelSource, 0), slotTargetValue(paramIndex(0, OpParam::Out))},
                   {slotAmountIndex(kWheelSource, 0), -1.0}});
        out.paramValues.clear();
        const clap_event_midi_t wheelUp = midiEvent(0xB0, 1, 127), wheelDown = midiEvent(0xB0, 1, 0);
        runBlock({&wheelUp.header});
        const float played = peakOf(play({}));
        double shown = 0.0;
        params->get_value(plugin, idOfIndex(wheel), &shown);
        const bool told = std::any_of(out.paramValues.begin(), out.paramValues.end(), [&](const auto &value) {
            return value.first == idOfIndex(wheel) && value.second == 1.0;
        });
        runBlock({&wheelDown.header});
        const float back = peakOf(play({}));
        double shownBack = 1.0;
        params->get_value(plugin, idOfIndex(wheel), &shownBack);
        setParams({{slotTargetIndex(kWheelSource, 0), 0.0}, {slotAmountIndex(kWheelSource, 0), 0.0}});
        std::printf("      MIDI CC 1 up with the mod wheel on A's output at -100 %%: peak %.3f, Mod Wheel %.2f (%s); "
                    "down: peak %.3f, Mod Wheel %.2f\n",
                    played, shown, told ? "told" : "not told", back, shownBack);
        check(played < 0.01f && shown == 1.0 && told && std::abs(back - resting) < 1e-3f && shownBack == 0.0,
              "a hardware mod wheel (MIDI CC 1) moves the Mod Wheel, telling the host");
    }

    // The pitch bend is a source too, bipolar as it starts: on A's output at -100 %, at rest it moves nothing, bent
    // down it takes A up from where it is (already full) and bent all the way up half of the depth down. Unipolar, its
    // rest is its middle, which halves A, and all the way up silences it.
    {
        auto bent = [&](double amount) {
            const clap_event_midi_t bend = bendEvent(amount);
            runBlock({&bend.header});
            return peakOf(play({}));
        };
        const float resting = bent(0.0);
        setParams({{slotTargetIndex(kBendSource, 0), slotTargetValue(paramIndex(0, OpParam::Out))},
                   {slotAmountIndex(kBendSource, 0), -1.0}});
        const float atRest = bent(0.0), down = bent(-1.0), up = bent(1.0);
        setParams({{paramIndex(BendParam::Bipolar), 0.0}});
        const float unipolarRest = bent(0.0), unipolarUp = bent(1.0);
        bent(0.0);
        setParams({{slotTargetIndex(kBendSource, 0), 0.0},
                   {slotAmountIndex(kBendSource, 0), 0.0},
                   {paramIndex(BendParam::Bipolar), 1.0}});
        std::printf("      pitch bend on A's output at -100 %%: peak %.3f at rest, %.3f down, %.3f up (%.3f without it); "
                    "unipolar %.3f at rest, %.3f up\n",
                    atRest, down, up, resting, unipolarRest, unipolarUp);
        check(std::abs(atRest - resting) < 1e-3f && std::abs(down - resting) < 1e-3f && up > 0.4f * resting &&
                  up < 0.6f * resting && unipolarRest > 0.4f * resting && unipolarRest < 0.6f * resting &&
                  unipolarUp < 0.01f,
              "the pitch bend modulates what it is assigned to, about its rest while bipolar, from its bottom while not");
    }

    // The Pitch Bend param bends as the MIDI pitch bend does: at its top an A4 two semitones up (the default Bend
    // Range). The pitch bend source follows it, set and modulated by the host: on A's output at -100 %, bipolar, it
    // halves A at the top as the MIDI bend does. A host modulates it per note too: with an A3 and an A4 held, the A3's
    // own bend moves it alone.
    {
        const int bendParam = paramIndex(GlobalParam::PitchBend);
        setParams({{bendParam, 1.0}});
        const std::vector<float> raised = play({});
        setParams({{bendParam, 0.0}});
        const double raisedRatio = magnitude(raised, 493.88) / std::max(magnitude(raised, 440.0), 1e-9);

        setParams({{slotTargetIndex(kBendSource, 0), slotTargetValue(paramIndex(0, OpParam::Out))},
                   {slotAmountIndex(kBendSource, 0), -1.0}});
        const float resting = peakOf(play({}));
        setParams({{bendParam, 1.0}});
        const float bySetting = peakOf(play({}));
        setParams({{bendParam, 0.0}});
        const clap_event_param_mod_t modUp = paramModEvent(bendParam, -1, 1.0), modRest = paramModEvent(bendParam, -1, 0.0);
        runBlock({&modUp.header});
        const float byModulation = peakOf(play({}));
        runBlock({&modRest.header});
        setParams({{slotTargetIndex(kBendSource, 0), 0.0}, {slotAmountIndex(kBendSource, 0), 0.0}});

        const clap_event_note_t a3 = noteEvent(CLAP_EVENT_NOTE_ON, 31, 57), a4 = noteEvent(CLAP_EVENT_NOTE_ON, 30, 69);
        runBlock({&a3.header, &a4.header});
        const clap_event_param_mod_t own = paramModEvent(bendParam, 31, 1.0);
        runBlock({&own.header});
        runBlocks(4);
        std::vector<float> pair;
        for (int b = 0; b < 16; ++b) {
            runBlock();
            pair.insert(pair.end(), left.begin(), left.end());
        }
        runBlock({&chokeAll.header});
        const double a3Bent = magnitude(pair, 246.94) / std::max(magnitude(pair, 220.0), 1e-9);
        const double a4Kept = magnitude(pair, 440.0) / std::max(magnitude(pair, 493.88), 1e-9);
        std::printf("      Pitch Bend param up: B4 / A4 %.1f; the bend source on A's output at -100 %%: peak %.3f at rest, "
                    "%.3f set up, %.3f modulated up; one note's bend: B3 / A3 %.1f, A4 / B4 %.1f\n",
                    raisedRatio, resting, bySetting, byModulation, a3Bent, a4Kept);
        check(raisedRatio > 10.0 && bySetting > 0.4f * resting && bySetting < 0.6f * resting &&
                  byModulation > 0.4f * resting && byModulation < 0.6f * resting && a3Bent > 10.0 && a4Kept > 10.0,
              "the Pitch Bend param bends as the MIDI bend does, set or modulated by the host, per note too, and the "
              "pitch bend source follows it");
    }

    // The sources that follow what comes in, in place 1 on A's output at -100 %: a MIDI source on a controller
    // silences A with it all the way up and halves it at the middle, and leaves it alone with another controller up;
    // on aftertouch, it follows the channel's, and a note's own (MIDI polyphonic aftertouch or CLAP's pressure
    // expression) over it; with a Slew of a second, a controller turned up mid-note takes A down slowly; Random gives
    // each note a level of its own.
    {
        const int type = paramIndex(0, SourceParam::Type);
        const float resting = peakOf(play({}));
        setParams({{slotTargetIndex(0, 0), slotTargetValue(paramIndex(0, OpParam::Out))}, {slotAmountIndex(0, 0), -1.0},
                   {type, static_cast<double>(SourceType::Midi)}, {paramIndex(0, SourceParam::CcNumber), 74.0}});
        auto send = [&](const clap_event_midi_t &ev) { runBlock({&ev.header}); };
        send(midiEvent(0xB0, 1, 127)); // another controller
        const float otherCc = peakOf(play({}));
        send(midiEvent(0xB0, 74, 127));
        const float ccUp = peakOf(play({}));
        send(midiEvent(0xB0, 74, 64));
        const float ccHalf = peakOf(play({}));
        send(midiEvent(0xB0, 74, 0));
        send(midiEvent(0xB0, 1, 0));
        std::printf("      MIDI CC 74 on A's output at -100 %%: peak %.3f resting, %.3f with CC 1 up, %.3f up, %.3f at "
                    "64\n",
                    resting, otherCc, ccUp, ccHalf);
        check(std::abs(otherCc - resting) < 1e-3f && ccUp < 0.01f && ccHalf > 0.4f * resting && ccHalf < 0.6f * resting,
              "a MIDI source follows its controller");

        // Aftertouch: the channel's, then a note's own over it (polyphonic aftertouch or CLAP's pressure expression,
        // not another key's).
        const int input = paramIndex(0, SourceParam::MidiInput);
        setParams({{input, static_cast<double>(MidiInput::Pressure)}});
        send(midiEvent(0xD0, 127, 0));
        const float channelUp = peakOf(play({}));
        send(midiEvent(0xD0, 0, 0));
        auto pressed = [&](const clap_event_header_t &press) { // A4 held, then pressed: its peak after
            const clap_event_note_t a4 = noteEvent(CLAP_EVENT_NOTE_ON, 21, 69);
            runBlock({&a4.header});
            runBlocks(4);
            runBlock({&press});
            runBlocks(2);
            const float peak = runBlocks(8);
            runBlock({&chokeAll.header});
            return peak;
        };
        const clap_event_midi_t polyPress = midiEvent(0xA0, 69, 127), otherKey = midiEvent(0xA0, 70, 127);
        clap_event_note_expression_t expression{};
        expression.header = {sizeof(expression), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_EXPRESSION, 0};
        expression.expression_id = CLAP_NOTE_EXPRESSION_PRESSURE;
        expression.note_id = 21;
        expression.port_index = 0;
        expression.channel = 0;
        expression.key = 69;
        expression.value = 1.0;
        const float polyUp = pressed(polyPress.header), otherUp = pressed(otherKey.header),
                    expressionUp = pressed(expression.header);
        std::printf("      MIDI on pressure on A's output at -100 %%: peak %.3f with the channel's up, %.3f with the "
                    "note's, %.3f with another key's, %.3f with its pressure expression\n",
                    channelUp, polyUp, otherUp, expressionUp);
        check(channelUp < 0.01f && polyUp < 0.01f && otherUp > 0.9f * resting && expressionUp < 0.01f,
              "a MIDI source on pressure follows a note's own, else the channel's");

        // Slide, bipolar: at rest A is as it was; the note's brightness expression all the way up takes half of A away.
        setParams({{input, static_cast<double>(MidiInput::Slide)}, {paramIndex(0, SourceParam::Bipolar), 1.0}});
        const float slideResting = peakOf(play({}));
        expression.expression_id = CLAP_NOTE_EXPRESSION_BRIGHTNESS;
        const float slideUp = pressed(expression.header);
        setParams({{input, static_cast<double>(MidiInput::Pressure)}, {paramIndex(0, SourceParam::Bipolar), 0.0}});
        std::printf("      MIDI on slide on A's output at -100 %%: peak %.3f at rest, %.3f with its brightness up\n",
                    slideResting, slideUp);
        check(std::abs(slideResting - resting) < 1e-3f && slideUp > 0.4f * resting && slideUp < 0.6f * resting,
              "a MIDI source on slide rests in the middle and follows a note's brightness");

        // MPE over MIDI: two A3s, on member channels 2 and 3 (1 and 2 counting from 0), the bend range at 12. With
        // MPE on, channel 3's bend takes its note an octave up and leaves the other; the master channel's takes both
        // (by Bend Range, set to 12 too). Channel 2's pressure silences its note alone through the MIDI source on
        // pressure, in place 1 on A's output.
        // With MPE off, a bend on any channel takes both.
        // MPE and its bend range are settings, not params: they go in through the state's settings chunk.
        {
            auto setMpe = [&](bool on, float range = 12.0f) {
                MemoryStream saved;
                state->save(plugin, &saved.out);
                float *settings = settingsOf(saved);
                if (!settings)
                    return false;
                const float stored[] = {on ? 1.0f : 0.0f, range};
                std::memcpy(settings + 1, stored, sizeof(stored));
                return state->load(plugin, &saved.in);
            };
            check(setMpe(true), "a state's settings chunk switches MPE on and sets its bend range");
            MemoryStream kept;
            state->save(plugin, &kept.out);
            const float *settings = settingsOf(kept);
            check(settings && settings[1] == 1.0f && settings[2] == 12.0f,
                  "the state saves MPE and its bend range in its settings chunk");
            const double a3 = 220.0, a4 = 440.0;
            auto onChannel = [](int16_t id, int16_t channel) {
                clap_event_note_t ev = noteEvent(CLAP_EVENT_NOTE_ON, id, 57);
                ev.channel = channel;
                return ev;
            };
            auto listen = [&](uint8_t status, uint8_t first, uint8_t second) { // both notes, then the message
                const clap_event_note_t one = onChannel(31, 1), two = onChannel(32, 2);
                runBlock({&one.header, &two.header});
                runBlocks(2);
                const clap_event_midi_t message = midiEvent(status, first, second);
                runBlock({&message.header});
                runBlocks(4);
                std::vector<float> signal;
                for (int b = 0; b < 16; ++b) {
                    runBlock();
                    signal.insert(signal.end(), left.begin(), left.end());
                }
                runBlock({&chokeAll.header});
                for (uint8_t channel = 0; channel < 3; ++channel) { // every bend back to the middle
                    const clap_event_midi_t center = midiEvent(static_cast<uint8_t>(0xE0 | channel), 0, 0x40);
                    runBlock({&center.header});
                }
                return std::pair{magnitude(signal, a3), magnitude(signal, a4)};
            };
            setParams({{paramIndex(GlobalParam::BendRange), 12.0}});
            const auto memberBend = listen(0xE2, 0x7F, 0x7F); // channel 3 all the way up
            const auto masterBend = listen(0xE0, 0x7F, 0x7F);
            const auto memberPressure = listen(0xD1, 0x7F, 0); // channel 2's note pressed all the way
            const clap_event_midi_t released = midiEvent(0xD1, 0, 0);
            runBlock({&released.header});
            setMpe(false);
            const auto mpeOff = listen(0xE2, 0x7F, 0x7F);
            setParams({{paramIndex(GlobalParam::BendRange), 2.0}});
            std::printf("      MPE, A3 against A4: %.0f / %.0f with a member channel's bend, %.0f / %.0f with the "
                        "master's, %.0f / %.0f with a member channel's pressure, %.0f / %.0f with MPE off\n",
                        memberBend.first, memberBend.second, masterBend.first, masterBend.second, memberPressure.first,
                        memberPressure.second, mpeOff.first, mpeOff.second);
            check(memberBend.first > 0.3 * memberBend.second && memberBend.second > 0.3 * memberBend.first &&
                      masterBend.second > 10.0 * masterBend.first && mpeOff.second > 10.0 * mpeOff.first,
                  "with MPE on, a member channel's bend bends its note alone, the master channel's every note");
            setMpe(true);
            const double bothA3 = listen(0xD0, 0, 0).first; // neither pressed
            setMpe(false);
            check(memberPressure.first > 0.3 * bothA3 && memberPressure.first < 0.7 * bothA3,
                  "with MPE on, a member channel's pressure is its note's alone");

            // Until a member channel sends pressure of its own, its note follows the master channel's: pressed all the
            // way there, both notes go.
            setMpe(true);
            const double masterPressed = listen(0xD0, 0x7F, 0).first;
            const clap_event_midi_t masterReleased = midiEvent(0xD0, 0, 0);
            runBlock({&masterReleased.header});
            std::printf("      MPE, A3 with the master channel's pressure all the way: %.0f (both notes: %.0f)\n",
                        masterPressed, bothA3);
            check(masterPressed < 0.1 * bothA3,
                  "with MPE on, a member channel's note follows the master channel's pressure until it has its own");
            // In mono, a note on another member channel taking the voice over starts from the slide its channel sent
            // before it: all the way up, a MIDI source on slide (bipolar) takes half of A away.
            setParams({{paramIndex(GlobalParam::Mono), 1.0}, {input, static_cast<double>(MidiInput::Slide)},
                       {paramIndex(0, SourceParam::Bipolar), 1.0}});
            const clap_event_note_t first = onChannel(41, 1), second = onChannel(42, 2);
            const clap_event_midi_t slideAllUp = midiEvent(0xB2, 74, 127), slideBack = midiEvent(0xB2, 74, 64);
            runBlock({&first.header});
            runBlocks(4);
            runBlock({&slideAllUp.header, &second.header});
            runBlocks(4);
            const float takenOver = runBlocks(8);
            runBlock({&chokeAll.header, &slideBack.header});
            setParams({{paramIndex(GlobalParam::Mono), 0.0}, {input, static_cast<double>(MidiInput::Pressure)},
                       {paramIndex(0, SourceParam::Bipolar), 0.0}});
            setMpe(false, 48.0f);
            std::printf("      MPE in mono, a note taking over with its channel's slide up: peak %.3f (%.3f resting)\n",
                        takenOver, resting);
            check(takenOver > 0.4f * resting && takenOver < 0.6f * resting,
                  "with MPE on in mono, a note taking the voice over starts from its channel's slide");
        }

        // Slew: a second, so a controller turned up mid-note has A still near where it was 50 ms on.
        setParams({{input, static_cast<double>(MidiInput::Cc)}, {paramIndex(0, SourceParam::Slew), normFromTime(1.0)}});
        const clap_event_midi_t ccOn = midiEvent(0xB0, 74, 127), ccOff = midiEvent(0xB0, 74, 0);
        const float slewed = pressed(ccOn.header);
        runBlock({&ccOff.header});
        setParams({{paramIndex(0, SourceParam::Slew), 0.0}});
        const float unslewed = pressed(ccOn.header);
        runBlock({&ccOff.header});
        std::printf("      MIDI CC 74 turned up mid-note: peak %.3f with a 1 s slew, %.3f without\n", slewed, unslewed);
        check(slewed > 0.8f * resting && unslewed < 0.01f, "a source's Slew follows its controller slowly");

        // Random standing still (unsynced, at 0 Hz): a level of its own for each note, from none of A to all of it.
        // Each note's level comes from the voice's generator, seeded by how many notes came before, so the notes this
        // test plays are a different sample whenever a check before it plays more or fewer: sixteen of them span less
        // than 30 % of the range about once in ten million samples, where eight did about once in a thousand.
        setParams({{type, static_cast<double>(SourceType::Random)}, {paramIndex(0, SourceParam::Sync), 0.0},
                   {paramIndex(0, SourceParam::Rate), 0.0}});
        float lowest = resting, highest = 0.0f;
        for (int n = 0; n < 16; ++n) {
            const float peak = peakOf(play({}));
            lowest = std::min(lowest, peak);
            highest = std::max(highest, peak);
        }
        setParams({{type, static_cast<double>(SourceType::None)}, {slotTargetIndex(0, 0), 0.0},
                   {slotAmountIndex(0, 0), 0.0}, {paramIndex(0, SourceParam::Sync), 1.0},
                   {paramIndex(0, SourceParam::Rate), paramTable()[paramIndex(0, SourceParam::Rate)].def}});
        std::printf("      Random on A's output at -100 %%: peaks of sixteen notes from %.3f to %.3f\n", lowest, highest);
        check(highest - lowest > 0.3f * resting && highest <= resting * 1.001f,
              "a Random source gives each note a value of its own");
    }

    // As it starts, its curve drawn along the cutoff knobs' (nothing up to the pitch at 20 Hz, then straight up to
    // the top at the pitch at 20 kHz), the note source puts a cutoff right on the note: a narrow notch at 0,
    // modulated 100 % by it, takes an A4 saw's fundamental away. Bent two semitones up (the default range), the
    // notch goes along to 494 Hz. Bipolar, it does the same to a notch at the cutoff a filter starts with, the
    // knob's middle.
    {
        const Patch notch{.wave = OpWave::Saw, .throughFilter = true, .type = FilterType::Notch, .cutoffHz = 20.0,
                          .resonance = 0.9};
        const double open = magnitude(play({.wave = OpWave::Saw}), 440.0);
        setParams({{slotTargetIndex(kNoteSource, 0), slotTargetValue(paramIndex(0, FilterParam::Cutoff))},
                   {slotAmountIndex(kNoteSource, 0), 1.0}});
        const double onNote = magnitude(play(notch), 440.0) / open;
        clap_param_info_t cutoffInfo;
        paramInfo(plugin, params, paramIndex(0, FilterParam::Cutoff), &cutoffInfo);
        Patch fromMiddle = notch;
        fromMiddle.cutoffHz = cutoffFromNorm(cutoffInfo.default_value);
        setParams({{paramIndex(NoteParam::Bipolar), 1.0}});
        const double bipolarOnNote = magnitude(play(fromMiddle), 440.0) / open;
        setParams({{paramIndex(NoteParam::Bipolar), 0.0}});
        const clap_event_midi_t bendUp = bendEvent(1.0), center = bendEvent(0.0);
        runBlock({&bendUp.header});
        const std::vector<float> bent = play(notch);
        runBlock({&center.header});
        const double bentOpen = magnitude(play({.wave = OpWave::Saw}), 440.0 * std::exp2(2.0 / 12.0));
        runBlock({&bendUp.header});
        const double onBent = magnitude(bent, 440.0 * std::exp2(2.0 / 12.0)) / bentOpen;
        runBlock({&center.header});
        // Without it, the notch sits at 20 Hz and the fundamental comes through.
        setParams({{slotTargetIndex(kNoteSource, 0), 0.0}, {slotAmountIndex(kNoteSource, 0), 0.0}});
        const double offNote = magnitude(play(notch), 440.0) / open;
        std::printf("      A4 saw through a notch the note source tunes: fundamental x%.4f, bent x%.4f, untuned x%.3f; "
                    "bipolar from %.0f Hz x%.4f\n", onNote, onBent, offNote, fromMiddle.cutoffHz, bipolarOnNote);
        check(onNote < 0.03 && onBent < 0.03 && offNote > 0.8,
              "the note source puts a cutoff on the note's pitch, pitch bend included");
        check(bipolarOnNote < 0.03,
              "a bipolar note source puts a cutoff at the one a filter starts with on the note's pitch");
    }

    // Its range and curve: across A3 to A5 in a straight line, it takes A's output (at 0, modulated by 100 %)
    // to half at A4 and all of it at A5, none at A3; with the curve drawn the other way round, an A3 brings A
    // out in full and an A5 not at all. As it starts, it follows the cutoff knobs' curve over every MIDI note.
    {
        const int curve = paramIndex(NoteParam::Curve);
        play({}); // A straight out again, through no filter
        setParams({{paramIndex(0, OpParam::Out), 0.0},
                   {slotTargetIndex(kNoteSource, 0), slotTargetValue(paramIndex(0, OpParam::Out))},
                   {slotAmountIndex(kNoteSource, 0), 1.0},
                   {paramIndex(NoteParam::Low), 57.0},
                   {paramIndex(NoteParam::High), 81.0},
                   {curve, 2.0},
                   {shapeFieldIndex(curve, 1, PointField::X), 1.0},
                   {shapeFieldIndex(curve, 1, PointField::Y), 1.0}});
        auto peakAt = [&](int16_t key) {
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 90, key);
            runBlock({&on.header});
            runBlocks(4);
            const float peak = runBlocks(8);
            runBlock({&chokeAll.header});
            return peak;
        };
        const float a3 = peakAt(57), a4 = peakAt(69), a5 = peakAt(81);
        // Bipolar, it swings about the middle of what it puts out: nothing at A4, half at A5.
        setParams({{paramIndex(NoteParam::Bipolar), 1.0}});
        const float bipolarA4 = peakAt(69), bipolarA5 = peakAt(81);
        setParams({{paramIndex(NoteParam::Bipolar), 0.0}});
        std::printf("      bipolar: peak %.3f at A4, %.3f at A5\n", bipolarA4, bipolarA5);
        check(bipolarA4 < 0.005f && std::abs(bipolarA5 / a5 - 0.5f) < 0.05f,
              "a bipolar note source swings about the middle of what it puts out");
        setParams({{shapeFieldIndex(curve, 0, PointField::Y), 1.0}, {shapeFieldIndex(curve, 1, PointField::Y), -1.0}});
        const float flippedA3 = peakAt(57), flippedA5 = peakAt(81);
        // Back to the range and curve it starts with: the range as the plugin lists it, the curve (which hosts
        // aren't given) as the param table has it.
        std::vector<clap_event_param_value_t> back;
        for (int i = paramIndex(NoteParam::Low); i < paramIndex(NoteParam::Count); ++i) {
            clap_param_info_t info;
            back.push_back(paramEvent(i, paramInfo(plugin, params, i, &info) ? info.default_value : paramTable()[i].def));
        }
        std::vector<const clap_event_header_t *> events;
        for (const clap_event_param_value_t &ev : back)
            events.push_back(&ev.header);
        runBlock(events);
        const float lowKey = peakAt(32), highKey = peakAt(95);
        setParams({{paramIndex(0, OpParam::Out), 1.0},
                   {slotTargetIndex(kNoteSource, 0), 0.0},
                   {slotAmountIndex(kNoteSource, 0), 0.0}});
        std::printf("      A's output by the note over A3..A5: peak %.3f / %.3f / %.3f, curve flipped %.3f at A3, %.3f at A5\n",
                    a3, a4, a5, flippedA3, flippedA5);
        const float lowAim = static_cast<float>(cutoffNormOfPitch(32.0)),
                    highAim = static_cast<float>(cutoffNormOfPitch(95.0));
        std::printf("      as it starts: peak %.3f at G#1, %.3f at B6 (x%.3f and x%.3f of A5's, aiming at x%.3f and "
                    "x%.3f)\n", lowKey, highKey, lowKey / a5, highKey / a5, lowAim, highAim);
        check(a3 < 0.005f && a5 > 0.2f && std::abs(a4 / a5 - 0.5f) < 0.05f && flippedA3 > 0.2f && flippedA5 < 0.005f,
              "the note source spans its range through its curve");
        check(std::abs(lowKey / a5 - lowAim) < 0.03f && std::abs(highKey / a5 - highAim) < 0.04f,
              "as it starts, the note source follows the cutoff knobs' curve over every MIDI note");
    }

    // Velocity, through its curve: as it starts, a straight line, it takes A's output (at 0, modulated by 100 %) as far
    // as the note's velocity: a quarter of it at 0.25, half at 0.5, all of it at 1. Bipolar, it swings about the middle
    // of what it puts out: nothing at 0.5, half at 1. With its curve drawn the other way round, a soft note brings A
    // out and a hard one doesn't.
    {
        const int curve = paramIndex(VelocityParam::Curve);
        setParams({{paramIndex(0, OpParam::Out), 0.0},
                   {slotTargetIndex(kVelocitySource, 0), slotTargetValue(paramIndex(0, OpParam::Out))},
                   {slotAmountIndex(kVelocitySource, 0), 1.0}});
        auto peakAt = [&](double velocity) {
            clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 91, 69);
            on.velocity = velocity;
            runBlock({&on.header});
            runBlocks(4);
            const float peak = runBlocks(8);
            runBlock({&chokeAll.header});
            return peak;
        };
        const float quarter = peakAt(0.25), mid = peakAt(0.5), whole = peakAt(1.0);
        setParams({{paramIndex(VelocityParam::Bipolar), 1.0}});
        const float bipolarHalf = peakAt(0.5), bipolarWhole = peakAt(1.0);
        setParams({{paramIndex(VelocityParam::Bipolar), 0.0},
                   {shapeFieldIndex(curve, 0, PointField::Y), 1.0},
                   {shapeFieldIndex(curve, 1, PointField::Y), -1.0}});
        const float flippedSoft = peakAt(0.25), flippedHard = peakAt(1.0);
        setParams({{shapeFieldIndex(curve, 0, PointField::Y), -1.0},
                   {shapeFieldIndex(curve, 1, PointField::Y), 1.0},
                   {paramIndex(0, OpParam::Out), 1.0},
                   {slotTargetIndex(kVelocitySource, 0), 0.0},
                   {slotAmountIndex(kVelocitySource, 0), 0.0}});
        std::printf("      A's output by velocity: peak %.3f / %.3f / %.3f at 0.25 / 0.5 / 1; bipolar %.3f / %.3f at "
                    "0.5 / 1; curve flipped %.3f at 0.25, %.3f at 1\n",
                    quarter, mid, whole, bipolarHalf, bipolarWhole, flippedSoft, flippedHard);
        check(whole > 0.2f && std::abs(quarter / whole - 0.25f) < 0.03f && std::abs(mid / whole - 0.5f) < 0.03f,
              "velocity takes its target as far as the note's velocity, in a straight line as it starts");
        check(bipolarHalf < 0.005f && std::abs(bipolarWhole / whole - 0.5f) < 0.03f,
              "bipolar velocity swings about the middle of what it puts out");
        check(std::abs(flippedSoft / whole - 0.75f) < 0.03f && flippedHard < 0.005f,
              "velocity's curve shapes what it puts out");
    }

    // A slot's depth is scaled by its Amount and its aux: a macro turned up, at -100 % on A's output, silences A; at 50 %
    // Amount it takes A down by half. With velocity for its aux, which runs per voice, a note at full velocity is
    // silenced and one at half velocity halved, each in its own voice; with the mod wheel for its aux, the wheel down
    // leaves A alone. At 70 % aux depth, the wheel down still takes A down by 30 %, and half velocity by 65 %. Reversed,
    // the wheel down silences A, full velocity leaves it alone and half velocity halves it; at 70 % aux depth, full
    // velocity still takes it down by 30 % and half velocity by 65 %. Bypassed,
    // the macro's slot leaves A alone, with an aux running per voice or not, and so does velocity's, which at -100 %
    // silences A at full velocity until it is bypassed.
    {
        setParams({{slotTargetIndex(kMaxSources, 0), slotTargetValue(paramIndex(0, OpParam::Out))},
                   {slotAmountIndex(kMaxSources, 0), -1.0},
                   {paramIndex(0, MacroParam::Value), 1.0}});
        auto peakAt = [&](double velocity) {
            clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 92, 69);
            on.velocity = velocity;
            runBlock({&on.header});
            runBlocks(4);
            const float peak = runBlocks(8);
            runBlock({&chokeAll.header});
            return peak;
        };
        const float muted = peakAt(1.0);
        setParams({{slotScaleIndex(kMaxSources, 0), 0.5}});
        const float halved = peakAt(1.0);
        setParams({{slotScaleIndex(kMaxSources, 0), 1.0}, {slotAuxIndex(kMaxSources, 0), slotAuxValue(kVelocitySource)}});
        const float hard = peakAt(1.0), soft = peakAt(0.5);
        setParams({{slotAuxDepthIndex(kMaxSources, 0), 0.7}});
        const float hardShallow = peakAt(1.0), softShallow = peakAt(0.5);
        setParams({{slotAuxIndex(kMaxSources, 0), slotAuxValue(kWheelSource)}});
        const float wheelDownShallow = peakAt(1.0);
        setParams({{slotAuxDepthIndex(kMaxSources, 0), 1.0}});
        const float wheelDown = peakAt(1.0);
        setParams({{slotAuxReverseIndex(kMaxSources, 0), 1.0}});
        const float wheelDownReversed = peakAt(1.0);
        setParams({{slotAuxIndex(kMaxSources, 0), slotAuxValue(kVelocitySource)}});
        const float hardReversed = peakAt(1.0), softReversed = peakAt(0.5);
        setParams({{slotAuxDepthIndex(kMaxSources, 0), 0.7}});
        const float hardReversedShallow = peakAt(1.0), softReversedShallow = peakAt(0.5);
        setParams({{slotAuxDepthIndex(kMaxSources, 0), 1.0}, {slotAuxReverseIndex(kMaxSources, 0), 0.0}});
        setParams({{slotAuxIndex(kMaxSources, 0), 0.0}, {slotBypassIndex(kMaxSources, 0), 1.0}});
        const float macroBypassed = peakAt(1.0);
        setParams({{slotAuxIndex(kMaxSources, 0), slotAuxValue(kVelocitySource)}});
        const float macroBypassedPerVoice = peakAt(1.0);
        setParams({{slotBypassIndex(kMaxSources, 0), 0.0},
                   {slotAuxIndex(kMaxSources, 0), 0.0},
                   {slotTargetIndex(kMaxSources, 0), 0.0},
                   {slotAmountIndex(kMaxSources, 0), 0.0},
                   {paramIndex(0, MacroParam::Value), 0.0}});
        const float unscaled = peakAt(1.0);
        setParams({{slotTargetIndex(kVelocitySource, 0), slotTargetValue(paramIndex(0, OpParam::Out))},
                   {slotAmountIndex(kVelocitySource, 0), -1.0}});
        const float velocityMuted = peakAt(1.0);
        setParams({{slotBypassIndex(kVelocitySource, 0), 1.0}});
        const float velocityBypassed = peakAt(1.0);
        setParams({{slotTargetIndex(kVelocitySource, 0), 0.0},
                   {slotAmountIndex(kVelocitySource, 0), 0.0},
                   {slotBypassIndex(kVelocitySource, 0), 0.0}});
        std::printf("      macro at -100 %% on A's output: peak %.3f, at 50 %% Amount %.3f; velocity as aux %.3f at full, "
                    "%.3f at half; mod wheel (down) as aux %.3f; %.3f without it\n",
                    muted, halved, hard, soft, wheelDown, unscaled);
        check(muted < 0.005f && std::abs(halved / unscaled - 0.5f) < 0.03f, "a slot's Amount scales its depth");
        check(hard < 0.005f && std::abs(soft / unscaled - 0.5f) < 0.03f,
              "an aux that runs per voice scales a macro's slot in each voice");
        check(std::abs(wheelDown - unscaled) < 1e-3f, "an aux at 0 leaves its slot's target alone");
        std::printf("      aux depth 70 %%: velocity as aux %.3f at full, %.3f at half; mod wheel (down) as aux %.3f\n",
                    hardShallow, softShallow, wheelDownShallow);
        check(hardShallow < 0.005f && std::abs(softShallow / unscaled - 0.35f) < 0.03f &&
                  std::abs(wheelDownShallow / unscaled - 0.7f) < 0.03f,
              "an aux at 70 % depth takes its slot down by 70 % at most, per voice or not");
        std::printf("      aux reversed: mod wheel (down) as aux %.3f; velocity as aux %.3f at full, %.3f at half; at 70 %% "
                    "depth %.3f at full, %.3f at half\n",
                    wheelDownReversed, hardReversed, softReversed, hardReversedShallow, softReversedShallow);
        check(wheelDownReversed < 0.005f && std::abs(hardReversed - unscaled) < 1e-3f &&
                  std::abs(softReversed / unscaled - 0.5f) < 0.03f,
              "a reversed aux scales its slot by what it doesn't put out, per voice or not");
        check(std::abs(hardReversedShallow / unscaled - 0.7f) < 0.03f &&
                  std::abs(softReversedShallow / unscaled - 0.35f) < 0.03f,
              "a reversed aux at 70 % depth takes its slot down by 70 % at most");
        std::printf("      bypassed: macro %.3f, with velocity as aux %.3f; velocity at -100 %% %.3f, bypassed %.3f\n",
                    macroBypassed, macroBypassedPerVoice, velocityMuted, velocityBypassed);
        check(std::abs(macroBypassed - unscaled) < 1e-3f && std::abs(macroBypassedPerVoice - unscaled) < 1e-3f &&
                  velocityMuted < 0.005f && std::abs(velocityBypassed - unscaled) < 1e-3f,
              "a macro's and velocity's bypassed slots leave their targets alone");
    }

    // A slot's curve bends what its source puts out as an envelope segment's curve does: a macro half way at -100 %
    // on A's output takes it down by half straight, by envCurve(0.5, curve) bent, either way; so does velocity at half
    // (which runs per voice), and the macro with velocity at full for its aux (which the voices add); and a bipolar
    // macro at its middle still leaves A alone.
    {
        const int aOut = paramIndex(0, OpParam::Out);
        auto peakAt = [&](double velocity) {
            clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 94, 69);
            on.velocity = velocity;
            runBlock({&on.header});
            runBlocks(4);
            const float peak = runBlocks(8);
            runBlock({&chokeAll.header});
            return peak;
        };
        const float unbent = peakAt(1.0);
        setParams({{slotTargetIndex(kMaxSources, 0), slotTargetValue(aOut)},
                   {slotAmountIndex(kMaxSources, 0), -1.0},
                   {paramIndex(0, MacroParam::Value), 0.5}});
        const float straight = peakAt(1.0);
        setParams({{slotCurveIndex(kMaxSources, 0), 0.25}});
        const float fast = peakAt(1.0);
        setParams({{slotCurveIndex(kMaxSources, 0), -0.25}});
        const float slow = peakAt(1.0);
        setParams({{slotAuxIndex(kMaxSources, 0), slotAuxValue(kVelocitySource)}});
        const float slowPerVoice = peakAt(1.0);
        setParams({{slotAuxIndex(kMaxSources, 0), 0.0},
                   {paramIndex(0, MacroParam::Bipolar), 1.0},
                   {slotCurveIndex(kMaxSources, 0), 0.6}});
        const float bipolarMiddle = peakAt(1.0);
        setParams({{slotTargetIndex(kMaxSources, 0), 0.0},
                   {slotAmountIndex(kMaxSources, 0), 0.0},
                   {slotCurveIndex(kMaxSources, 0), 0.0},
                   {paramIndex(0, MacroParam::Bipolar), 0.0},
                   {paramIndex(0, MacroParam::Value), 0.0},
                   {slotTargetIndex(kVelocitySource, 0), slotTargetValue(aOut)},
                   {slotAmountIndex(kVelocitySource, 0), -1.0},
                   {slotCurveIndex(kVelocitySource, 0), 0.25}});
        const float velocityFast = peakAt(0.5);
        setParams({{slotTargetIndex(kVelocitySource, 0), 0.0},
                   {slotAmountIndex(kVelocitySource, 0), 0.0},
                   {slotCurveIndex(kVelocitySource, 0), 0.0}});
        const double up = 1.0 - envCurve(0.5, 0.25), down = 1.0 - envCurve(0.5, -0.25);
        std::printf("      a macro half way at -100 %% on A's output: %.3f of A straight, %.3f at a +25 %% curve "
                    "(%.3f expected), %.3f at -25 %% (%.3f), %.3f with velocity as aux; bipolar at its middle %.3f; "
                    "velocity at half, +25 %% %.3f\n",
                    straight / unbent, fast / unbent, up, slow / unbent, down, slowPerVoice / unbent,
                    bipolarMiddle / unbent, velocityFast / unbent);
        check(unbent > 0.1f && std::abs(straight / unbent - 0.5f) < 0.03f && std::abs(fast / unbent - up) < 0.03f &&
                  std::abs(slow / unbent - down) < 0.03f && std::abs(slowPerVoice / unbent - down) < 0.03f,
              "a slot's curve bends what its source puts out, both ways");
        check(std::abs(velocityFast / unbent - up) < 0.03f, "a per-voice source's slot takes its curve too");
        check(std::abs(bipolarMiddle / unbent - 1.0f) < 0.01f, "a bipolar source's curve keeps its middle still");
    }

    // An LFO's slot scaled by velocity or the note source modulates from a note's first block, as one with no aux
    // does: a slow unipolar square, up at the start, at -100 % on A's output silences A from the start, scaled by a
    // note at full velocity, or by the note source with its range below the note (where it puts out all of it). The
    // first block's peak (A's attack and the level's ramp in it) matches the one without an aux, and is well below
    // the unmodulated one.
    {
        const int lfo = 5;
        setParams({{paramIndex(lfo, SourceParam::Type), static_cast<double>(SourceType::Lfo)},
                   {paramIndex(lfo, SourceParam::Shape), static_cast<double>(LfoShape::Square)},
                   {paramIndex(lfo, SourceParam::Rate), normFromRate(0.5)},
                   {paramIndex(lfo, SourceParam::Unipolar), 1.0},
                   {paramIndex(NoteParam::High), 1.0},
                   {slotTargetIndex(lfo, 0), slotTargetValue(paramIndex(0, OpParam::Out))},
                   {slotAmountIndex(lfo, 0), -1.0}});
        auto firstBlock = [&] {
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 93, 69);
            const float peak = runBlock({&on.header});
            runBlock({&chokeAll.header});
            return peak;
        };
        const float plain = firstBlock();
        setParams({{slotAuxIndex(lfo, 0), slotAuxValue(kVelocitySource)}});
        const float byVelocity = firstBlock();
        setParams({{slotAuxIndex(lfo, 0), slotAuxValue(kNoteSource)}});
        const float byNote = firstBlock();
        setParams({{slotAuxIndex(lfo, 0), 0.0}, {slotAmountIndex(lfo, 0), 0.0}});
        const float open = firstBlock();
        setParams({{slotTargetIndex(lfo, 0), 0.0},
                   {paramIndex(lfo, SourceParam::Type), static_cast<double>(SourceType::None)},
                   {paramIndex(NoteParam::High), kMaxNotePitch}});
        std::printf("      first block under an LFO at -100 %%: peak %.3f, scaled by velocity %.3f, by the note %.3f; "
                    "%.3f unmodulated\n",
                    plain, byVelocity, byNote, open);
        check(open > 0.1f && plain < 0.5f * open && std::abs(byVelocity - plain) < 0.01f &&
                  std::abs(byNote - plain) < 0.01f,
              "velocity and the note source scale a slot as their aux from a note's first block");
    }

    // The effects graph, on the plain A4. Wires go into the slots, the splits and the output; a split's bands sum back
    // flat, a band takes only its part of the sound through what it feeds, and the chain's retired places do nothing.
    {
        auto from = [](int node, int input) { return fxInputIndex(node, input, FxInputField::From); };
        auto level = [](int node, int input) { return fxInputIndex(node, input, FxInputField::Level); };
        auto port = [](int p) { return fxPortValue(p); };
        // Clears every wire and split: the checks here wire the graph themselves.
        auto clearGraph = [&]() {
            fxWired = false;
            std::vector<std::pair<int, double>> values;
            for (int node = 0; node < kFxNodes; ++node)
                for (int input = 0; input < fxInputCount(node); ++input)
                    values.insert(values.end(), {{from(node, input), 0.0}, {level(node, input), 1.0}});
            for (int split = 0; split < kFxSplits; ++split)
                values.push_back({paramIndex(split, SplitParam::Used), 0.0});
            for (int sum = 0; sum < kFxSums; ++sum)
                values.push_back({paramIndex(sum, SumParam::Used), 0.0});
            setParams(values);
        };
        auto db = [](double ratio) { return 20.0 * std::log10(ratio); };
        const double plain = magnitude(play({}), 440.0);

        // In straight to the output: as loud as the chain with nothing in it.
        clearGraph();
        setParams({{from(kFxOutNode, 0), port(kFxPortIn)}});
        const double direct = magnitude(play({}), 440.0);
        // Two wires at half each: as loud as one at full.
        setParams({{from(kFxOutNode, 1), port(kFxPortIn)}, {level(kFxOutNode, 0), 0.5}, {level(kFxOutNode, 1), 0.5}});
        const double halves = magnitude(play({}), 440.0);
        // Through a split of two bands at 1 kHz and one of three at 200 Hz and 2 kHz, every band to the output.
        clearGraph();
        setParams({{paramIndex(0, SplitParam::Used), 1.0},
                   {paramIndex(0, SplitParam::Bands), 2.0},
                   {paramIndex(0, SplitParam::Low), normFromCutoff(1000.0)},
                   {paramIndex(0, SplitParam::Slope), static_cast<double>(kFilterSlopes - 1)}, // 24 dB
                   {from(fxSplitNode(0), 0), port(kFxPortIn)},
                   {from(kFxOutNode, 0), port(fxBandPort(0, 0))},
                   {from(kFxOutNode, 1), port(fxBandPort(0, 2))}});
        const double twoBands = magnitude(play({}), 440.0);
        // At 6 and 12 dB the two bands sum back flat too.
        setParams({{paramIndex(0, SplitParam::Slope), 0.0}});
        const double twoBands6 = magnitude(play({}), 440.0);
        setParams({{paramIndex(0, SplitParam::Slope), 1.0}});
        const double twoBands12 = magnitude(play({}), 440.0);
        setParams({{paramIndex(0, SplitParam::Slope), static_cast<double>(kFilterSlopes - 1)}});
        setParams({{paramIndex(0, SplitParam::Bands), 3.0},
                   {paramIndex(0, SplitParam::Low), normFromCutoff(200.0)},
                   {paramIndex(0, SplitParam::High), normFromCutoff(2000.0)},
                   {from(kFxOutNode, 2), port(fxBandPort(0, 1))}});
        const double threeBands = magnitude(play({}), 440.0);
        // And at 12 dB.
        setParams({{paramIndex(0, SplitParam::Slope), 1.0}});
        const double threeBands12 = magnitude(play({}), 440.0);
        setParams({{paramIndex(0, SplitParam::Slope), static_cast<double>(kFilterSlopes - 1)}});
        // The three bands meeting in a sum, and the sum out at half: as loud as the A4 at half.
        setParams({{paramIndex(0, SumParam::Used), 1.0},
                   {from(fxSumNode(0), 0), port(fxBandPort(0, 0))},
                   {from(fxSumNode(0), 1), port(fxBandPort(0, 1))},
                   {from(fxSumNode(0), 2), port(fxBandPort(0, 2))},
                   {from(kFxOutNode, 0), port(fxSumPort(0))},
                   {from(kFxOutNode, 1), 0.0},
                   {from(kFxOutNode, 2), 0.0},
                   {level(kFxOutNode, 0), 0.5}});
        const double summed = magnitude(play({}), 440.0);
        std::printf("      graph: in to out %+.3f dB, two halves %+.3f dB, two bands %+.3f dB (at 6 dB %+.3f, at 12 "
                    "%+.3f), three %+.3f dB (at 12 dB %+.3f), summed and out at half %+.3f dB\n",
                    db(direct / plain), db(halves / plain), db(twoBands / plain), db(twoBands6 / plain),
                    db(twoBands12 / plain), db(threeBands / plain), db(threeBands12 / plain), db(summed / plain));
        check(std::abs(db(direct / plain)) < 0.1 && std::abs(db(halves / plain)) < 0.1 &&
                  std::abs(db(twoBands / plain)) < 0.1 && std::abs(db(twoBands6 / plain)) < 0.1 &&
                  std::abs(db(twoBands12 / plain)) < 0.1 && std::abs(db(threeBands / plain)) < 0.1 &&
                  std::abs(db(threeBands12 / plain)) < 0.1 &&
                  std::abs(db(summed / plain) + 6.02) < 0.1,
              "the effects graph passes its input on, a split's bands sum back flat at every slope, and a sum adds up "
              "its wires");

        // The low band alone, its crossover two octaves under the A4: at 6 dB about 12 dB down, at 12 about 25, at
        // 24 about 48.
        clearGraph();
        setParams({{paramIndex(0, SplitParam::Used), 1.0},
                   {paramIndex(0, SplitParam::Bands), 2.0},
                   {paramIndex(0, SplitParam::Low), normFromCutoff(110.0)},
                   {from(fxSplitNode(0), 0), port(kFxPortIn)},
                   {from(kFxOutNode, 0), port(fxBandPort(0, 0))}});
        double lows[3] = {};
        const int slopes[] = {0, 1, kFilterSlopes - 1};
        for (int k = 0; k < 3; ++k) {
            setParams({{paramIndex(0, SplitParam::Slope), static_cast<double>(slopes[k])}});
            lows[k] = db(magnitude(play({}), 440.0) / plain);
        }
        std::printf("      a split's low band two octaves under the A4: %.1f dB at 6 dB, %.1f at 12, %.1f at 24\n",
                    lows[0], lows[1], lows[2]);
        check(std::abs(lows[0] + 12.3) < 2.0 && std::abs(lows[1] + 24.6) < 2.5 && lows[2] < -40.0,
              "a split's slope sets how steeply its bands part");
        // Split in three, the low crossover two octaves under the A4 (the high one at 2 kHz): the low band at 12 dB
        // about 25 dB down, at 24 more than 40; set to 6 dB, it plays at 12.
        setParams({{paramIndex(0, SplitParam::Bands), 3.0}, {paramIndex(0, SplitParam::High), normFromCutoff(2000.0)}});
        double lows3[3] = {};
        for (int k = 0; k < 3; ++k) {
            setParams({{paramIndex(0, SplitParam::Slope), static_cast<double>(slopes[k])}});
            lows3[k] = db(magnitude(play({}), 440.0) / plain);
        }
        std::printf("      split in three, its low band two octaves under the A4: %.1f dB at 6 dB, %.1f at 12, %.1f at "
                    "24\n",
                    lows3[0], lows3[1], lows3[2]);
        check(std::abs(lows3[1] + 24.6) < 2.5 && lows3[2] < -40.0 && std::abs(lows3[0] - lows3[1]) < 0.1,
              "three bands part at 12 or 24 dB as their slope says, 6 dB playing as 12");

        // A join's solos: the A4 split at 1 kHz (24 dB) into a join, its high band on its first input and its low
        // band on its second. Neither soloed, both play; the low band soloed keeps the A4, the high band soloed takes
        // it away; both soloed, both play.
        clearGraph();
        setParams({{paramIndex(0, SplitParam::Used), 1.0},
                   {paramIndex(0, SplitParam::Bands), 2.0},
                   {paramIndex(0, SplitParam::Low), normFromCutoff(1000.0)},
                   {paramIndex(0, SplitParam::Slope), static_cast<double>(kFilterSlopes - 1)},
                   {paramIndex(0, SumParam::Used), 1.0},
                   {from(fxSplitNode(0), 0), port(kFxPortIn)},
                   {from(fxSumNode(0), 0), port(fxBandPort(0, 2))},
                   {from(fxSumNode(0), 1), port(fxBandPort(0, 0))},
                   {from(kFxOutNode, 0), port(fxSumPort(0))}});
        auto soloed = [&](bool high, bool low) {
            setParams({{paramIndex(0, SumParam::SoloHigh), high ? 1.0 : 0.0},
                       {paramIndex(0, SumParam::SoloLow), low ? 1.0 : 0.0}});
            return db(magnitude(play({}), 440.0) / plain);
        };
        const double neither = soloed(false, false), lowOnly = soloed(false, true), highOnly = soloed(true, false),
                     both = soloed(true, true);
        soloed(false, false);
        std::printf("      a join's solos on the A4 split at 1 kHz: neither %+.1f dB, low %+.1f, high %+.1f, both %+.1f\n",
                    neither, lowOnly, highOnly, both);
        check(std::abs(neither) < 0.1 && std::abs(lowOnly) < 1.0 && highOnly < -20.0 && std::abs(both) < 0.1,
              "a join's solo lets only the band soloed through");

        // Split in three at 200 Hz and 2 kHz, the A4 in the middle band, which takes the join's third input: soloed,
        // the A4 plays on; the low band soloed takes it away.
        clearGraph();
        setParams({{paramIndex(0, SplitParam::Used), 1.0},
                   {paramIndex(0, SplitParam::Bands), 3.0},
                   {paramIndex(0, SplitParam::Low), normFromCutoff(200.0)},
                   {paramIndex(0, SplitParam::High), normFromCutoff(2000.0)},
                   {paramIndex(0, SumParam::Used), 1.0},
                   {from(fxSplitNode(0), 0), port(kFxPortIn)},
                   {from(fxSumNode(0), 0), port(fxBandPort(0, 2))},
                   {from(fxSumNode(0), 1), port(fxBandPort(0, 0))},
                   {from(fxSumNode(0), 2), port(fxBandPort(0, 1))},
                   {from(kFxOutNode, 0), port(fxSumPort(0))}});
        auto soloedOf3 = [&](SumParam solo) {
            setParams({{paramIndex(0, SumParam::SoloHigh), solo == SumParam::SoloHigh ? 1.0 : 0.0},
                       {paramIndex(0, SumParam::SoloLow), solo == SumParam::SoloLow ? 1.0 : 0.0},
                       {paramIndex(0, SumParam::SoloMid), solo == SumParam::SoloMid ? 1.0 : 0.0}});
            return db(magnitude(play({}), 440.0) / plain);
        };
        const double midOnly = soloedOf3(SumParam::SoloMid), lowOf3 = soloedOf3(SumParam::SoloLow);
        soloedOf3(SumParam::Used); // none soloed
        std::printf("      a join's solos on the A4 split in three at 200 Hz and 2 kHz: middle %+.1f dB, low %+.1f\n",
                    midOnly, lowOf3);
        check(std::abs(midOnly) < 1.0 && lowOf3 < -20.0, "a join's solo of a three-band split's middle band lets it alone through");

        // A hard shaper on the low band of a split: at 2 kHz the A4 goes through it and comes out squared (its 3rd
        // harmonic), at 200 Hz it is in the high band, which goes straight out, and stays a sine.
        clearGraph();
        setParams({{paramIndex(0, FxParam::Type), static_cast<double>(FxType::Shaper)},
                   {paramIndex(0, FxParam::ShaperMode), static_cast<double>(ClipMode::Hard)},
                   {paramIndex(0, FxParam::ShaperLink), 0.0},
                   {paramIndex(0, FxParam::ShaperDrive), 24.0},
                   {paramIndex(0, FxParam::ShaperOutput), -6.0},
                   {paramIndex(0, SplitParam::Used), 1.0},
                   {paramIndex(0, SplitParam::Bands), 2.0},
                   {paramIndex(0, SplitParam::Low), normFromCutoff(2000.0)},
                   {from(fxSplitNode(0), 0), port(kFxPortIn)},
                   {from(0, 0), port(fxBandPort(0, 0))},
                   {from(kFxOutNode, 0), port(fxSlotPort(0))},
                   {from(kFxOutNode, 1), port(fxBandPort(0, 2))}});
        auto thirdRatio = [&]() {
            const std::vector<float> signal = play({});
            return signal.empty() ? NAN : magnitude(signal, 1320.0) / magnitude(signal, 440.0);
        };
        const double throughShaper = thirdRatio();
        setParams({{paramIndex(0, SplitParam::Low), normFromCutoff(200.0)}});
        const double pastShaper = thirdRatio();
        std::printf("      hard shaper on a split's low band, 1320/440 Hz: %.4f split at 2 kHz, %.4f at 200 Hz\n",
                    throughShaper, pastShaper);
        check(throughShaper > 0.1 && pastShaper < 0.01, "an effect on a split's band takes only that band's sound");

        // The chain's places, retired since the wires put the effects in order, do nothing: the shaper still takes only
        // the low band, and the A4 above it stays a sine.
        setParams(fxOrderChanges(fxOrderStarting({1, 2, 0})));
        const double placed = thirdRatio();
        setParams(fxOrderChanges(fxOrderStarting({})));
        check(placed < 0.01, "the chain's retired places do nothing: the wires alone put the effects in order");

        // A loop, which only params can make (the editor refuses it): the shaper fed back into itself stays finite.
        clearGraph();
        setParams({{from(0, 0), port(kFxPortIn)},
                   {from(0, 1), port(fxSlotPort(0))},
                   {level(0, 1), 1.0},
                   {from(kFxOutNode, 0), port(fxSlotPort(0))}});
        const float looped = peakOf(play({}));
        std::printf("      a shaper fed back into itself: peak %.3f\n", looped);
        check(std::isfinite(looped) && looped < 2.0f, "a loop in the effects graph stays finite");

        // A macro takes a wire's level down.
        clearGraph();
        setParams({{from(kFxOutNode, 0), port(kFxPortIn)},
                   {slotTargetIndex(kMaxSources, 0), slotTargetValue(level(kFxOutNode, 0))},
                   {slotAmountIndex(kMaxSources, 0), -1.0},
                   {paramIndex(0, MacroParam::Value), 1.0}});
        const float macroed = peakOf(play({}));
        setParams({{slotTargetIndex(kMaxSources, 0), 0.0},
                   {slotAmountIndex(kMaxSources, 0), 0.0},
                   {paramIndex(0, MacroParam::Value), 0.0}});
        std::printf("      a wire taken down by a macro: peak %.4f\n", macroed);
        check(macroed < 0.01f, "a wire's level takes modulation");

        // The editor's wiring again: no effects, the input straight out.
        clearGraph();
        fxWired = true;
        setParams({{paramIndex(0, FxParam::Type), static_cast<double>(FxType::None)}});
    }

    // Effects, on the plain sine. Slot 0 holds a shaper, slot 1 a DJ EQ, slot 2
    // a delay, slot 3 a filter, slots 4 and 5 parametric EQs; each starts on.
    {
        auto type = [](int slot) { return paramIndex(slot, FxParam::Type); };
        auto fx = [](int slot, FxParam field) { return paramIndex(slot, field); };
        // A hard shaper at full drive, unlinked, turns the sine into a square at its output level: its RMS level, as
        // its peaks overshoot a little band-limited (the shaper runs at twice the rate, and comes back down through a
        // low-pass).
        setParams({{type(0), static_cast<double>(FxType::Shaper)},
                   {fx(0, FxParam::ShaperLink), 0.0},
                   {fx(0, FxParam::ShaperMode), static_cast<double>(ClipMode::Hard)},
                   {fx(0, FxParam::ShaperDrive), 36.0},
                   {fx(0, FxParam::ShaperOutput), -6.0}});
        const float clipped = rmsOf(play({}));
        std::printf("      hard shaper at -6 dB output: RMS %.3f\n", clipped);
        check(clipped > 0.45f && clipped < 0.52f, "the hard shaper holds the level at its ceiling");
        bool modesSound = true;
        for (int m = 0; m < static_cast<int>(ClipMode::Count); ++m) {
            setParams({{fx(0, FxParam::ShaperMode), static_cast<double>(m)}});
            const float peak = peakOf(play({}));
            std::printf("      shaper mode %d: peak %.3f\n", m, peak);
            modesSound = modesSound && peak > 0.2f && peak < 1.0f;
        }
        check(modesSound, "every shaper mode sounds at a sane level");
        // Linked, the output comes down by as much as keeps a -6 dBFS sine as loud as it went in: at 36 dB of drive,
        // where the hard shaper puts out a full-scale square, about 9 dB rather than all 36.
        setParams({{fx(0, FxParam::ShaperMode), static_cast<double>(ClipMode::Hard)},
                   {fx(0, FxParam::ShaperOutput), 0.0},
                   {fx(0, FxParam::ShaperLink), 1.0}});
        const float linkedLevel = rmsOf(play({})); // a square's RMS level, as above
        setParams({{fx(0, FxParam::ShaperLink), 0.0}});
        const double linkedDb = clipOutputDb(0.0, 36.0, true);
        std::printf("      hard shaper at 36 dB of drive, linked: RMS %.4f (%.1f dB)\n", linkedLevel, linkedDb);
        check(std::abs(linkedLevel - std::pow(10.0, linkedDb / 20.0)) < 0.01 && linkedDb < -8.0 && linkedDb > -10.0,
              "linked, the shaper's output comes down as its drive goes up, keeping the level about even");
        // Symmetric, a Custom curve's upper half is turned over onto its lower one: one whose lower half only reaches
        // -0.3 loses its even harmonics. The formula curves are left alone: Asymmetric keeps its 2nd harmonic.
        const int lowestY = shapeFieldIndex(clipCurveCountIndex(0), 0, PointField::Y);
        setParams({{fx(0, FxParam::ShaperMode), static_cast<double>(ClipMode::Custom)},
                   {fx(0, FxParam::ShaperDrive), 6.0},
                   {lowestY, -0.3}});
        const double uneven = secondHarmonicRatio({});
        setParams({{fx(0, FxParam::ShaperSymmetric), 1.0}});
        const double mirrored = secondHarmonicRatio({});
        setParams({{fx(0, FxParam::ShaperMode), static_cast<double>(ClipMode::Asymmetric)}});
        const double asymmetricOn = secondHarmonicRatio({});
        setParams({{fx(0, FxParam::ShaperSymmetric), 0.0}});
        const double asymmetricOff = secondHarmonicRatio({});
        setParams({{lowestY, -1.0}});
        std::printf("      uneven drawn shaper 880/440 Hz: %.4f, symmetric %.4f; Asymmetric %.4f, symmetric %.4f\n",
                    uneven, mirrored, asymmetricOff, asymmetricOn);
        check(uneven > 0.05 && mirrored < 0.005 && asymmetricOff > 0.02 &&
                  std::abs(asymmetricOn - asymmetricOff) < 1e-4,
              "a symmetric shaper turns its drawn curve's upper half over onto the lower one, and only a drawn one");

        // EQ mid +6 dB around a shaper with 18 dB of drive: boosting after the
        // shaper gets louder than clipping the boost.
        setParams({{fx(0, FxParam::ShaperMode), static_cast<double>(ClipMode::Hard)},
                   {fx(0, FxParam::ShaperDrive), 18.0},
                   {fx(0, FxParam::ShaperOutput), 0.0},
                   {type(1), static_cast<double>(FxType::Eq)},
                   {fx(1, FxParam::EqMid), 1.0}});
        setChainOrder({0, 1, 2, 3, 4, 5});
        const float clipThenEq = peakOf(play({}));
        setChainOrder({1, 0, 2, 3, 4, 5});
        const float eqThenClip = peakOf(play({}));
        std::printf("      peak %.2f shaper then EQ, %.2f EQ then shaper\n", clipThenEq, eqThenClip);
        check(clipThenEq > 1.5f * eqThenClip, "the FX order changes the result");

        // DJ EQ: unity is transparent, killing the mid band removes the 440 Hz sine.
        // An empty slot passes the sound untouched.
        setParams({{type(0), static_cast<double>(FxType::None)}, {fx(1, FxParam::EqMid), 0.0}});
        setChainOrder({});
        const std::vector<float> flat = play({});
        setParams({{fx(1, FxParam::EqMid), -1.0}});
        const std::vector<float> killed = play({});
        setParams({{fx(1, FxParam::Enabled), 0.0}});
        const std::vector<float> plain = play({});
        const double flatRatio = magnitude(flat, 440.0) / magnitude(plain, 440.0);
        const double killRatio = magnitude(killed, 440.0) / magnitude(plain, 440.0);
        std::printf("      EQ at 440 Hz: %.3f flat, %.3f with the mid killed\n", flatRatio, killRatio);
        check(std::abs(flatRatio - 1.0) < 0.02 && killRatio < 0.15, "the EQ is flat at unity and kills its bands");
        setParams({{type(1), static_cast<double>(FxType::None)}});

        // The slots past the 16 the chain had at first play too, at their places in it: the last one's DJ EQ kills
        // the mid band, and boosting it before a hard shaper in slot 0 comes out quieter than after it.
        const int last = kFxSlots - 1;
        setParams({{type(last), static_cast<double>(FxType::Eq)}, {fx(last, FxParam::EqMid), -1.0}});
        const double lastKill = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        setParams({{fx(last, FxParam::EqMid), 1.0},
                   {type(0), static_cast<double>(FxType::Shaper)},
                   {fx(0, FxParam::ShaperMode), static_cast<double>(ClipMode::Hard)},
                   {fx(0, FxParam::ShaperDrive), 18.0},
                   {fx(0, FxParam::ShaperOutput), 0.0}});
        setChainOrder({0, last});
        const float shapedThenEq = peakOf(play({}));
        setChainOrder({last, 0});
        const float eqThenShaped = peakOf(play({}));
        std::printf("      slot %d's EQ at 440 Hz with the mid killed: %.3f; peak %.2f after the shaper, %.2f before\n",
                    last + 1, lastKill, shapedThenEq, eqThenShaped);
        check(lastKill < 0.15 && shapedThenEq > 1.5f * eqThenShaped,
              "a slot past the 16th plays, at its place in the chain");
        setParams({{type(last), static_cast<double>(FxType::None)},
                   {fx(last, FxParam::EqMid), 0.0},
                   {type(0), static_cast<double>(FxType::None)}});
        setChainOrder({});

        // Compressor: the sine peaks 18 dB over a -30 dB threshold; at 4:1 it comes out
        // 13.5 dB down (x0.21). Makeup brings it back up; at 0 % mix it is untouched.
        setParams({{type(6), static_cast<double>(FxType::Compressor)},
                   {fx(6, FxParam::CompThreshold), -30.0},
                   {fx(6, FxParam::CompRatio), 4.0},
                   {fx(6, FxParam::CompKnee), 0.0},
                   {fx(6, FxParam::CompAttack), 0.0},
                   {fx(6, FxParam::CompRelease), normFromTime(0.1)}});
        const double squeezed = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        setParams({{fx(6, FxParam::CompMakeup), 12.0}});
        const double madeUp = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        setParams({{fx(6, FxParam::CompMakeup), 0.0}, {fx(6, FxParam::CompMix), 0.0}});
        const double parallel = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        std::printf("      compressor at 440 Hz: x%.3f at 4:1, x%.3f with +12 dB makeup, x%.3f at 0 %% mix\n", squeezed,
                    madeUp, parallel);
        check(squeezed > 0.17 && squeezed < 0.27 && std::abs(madeUp / squeezed - 3.98) < 0.15 &&
                  std::abs(parallel - 1.0) < 0.02,
              "the compressor turns the sine down by its ratio");

        // Three-band dynamics, downward only (Up at 1:1, peaks, as a state's three-band compressor loads): 440 Hz sits
        // in the mid band. Only the mid band's settings reach it.
        setParams({{type(6), static_cast<double>(FxType::MultiDyn)},
                   {mdAboveIndex(6, 0), -60.0},
                   {mdAboveIndex(6, 1), 0.0},
                   {mdAboveIndex(6, 2), -60.0},
                   {mdUpIndex(6, 0), normFromDynRatio(1.0)},
                   {mdUpIndex(6, 1), normFromDynRatio(1.0)},
                   {mdUpIndex(6, 2), normFromDynRatio(1.0)},
                   {fx(6, FxParam::MdRms), 0.0},
                   {fx(6, FxParam::MdAttack), 0.0}});
        const double untouched = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        setParams({{mdAboveIndex(6, 1), -30.0}, {mdDownIndex(6, 1), normFromDynRatio(4.0)}});
        const double midSqueezed = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        setParams({{mdGainIndex(6, 1), 6.0}});
        const double midLifted = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        std::printf("      3-band dynamics at 440 Hz: x%.3f with the mid band idle, x%.3f at 4:1, x%.3f with +6 dB\n",
                    untouched, midSqueezed, midLifted);
        check(std::abs(untouched - 1.0) < 0.05 && midSqueezed > 0.15 && midSqueezed < 0.3 &&
                  std::abs(midLifted / midSqueezed - 2.0) < 0.1,
              "the three-band dynamics works on each band on its own");
        setParams({{type(6), static_cast<double>(FxType::None)}});

        // Parametric EQ: a +12 dB bell on 440 Hz, then a second instance of the same on top.
        setParams({{type(4), static_cast<double>(FxType::ParamEq)},
                   {peqFreqIndex(4, 0), normFromCutoff(440.0)},
                   {peqGainIndex(4, 0), 12.0},
                   {peqGainIndex(4, 1), 0.0}});
        const double oneBell = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        setParams({{type(5), static_cast<double>(FxType::ParamEq)},
                   {peqFreqIndex(5, 0), normFromCutoff(440.0)},
                   {peqGainIndex(5, 0), 12.0}});
        const double twoBells = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        std::printf("      +12 dB bell at 440 Hz: x%.2f, two of them x%.2f\n", oneBell, twoBells);
        check(std::abs(oneBell - 3.98) < 0.3, "a parametric EQ band boosts at its frequency");
        check(std::abs(twoBells - oneBell * oneBell) < 1.0, "two instances of an effect both work");
        // A low cut at 2 kHz takes most of the 440 Hz sine away; a +12 dB low shelf at 4 kHz lifts it whole.
        setParams({{type(5), static_cast<double>(FxType::None)},
                   {peqTypeIndex(4, 0), static_cast<double>(PeqType::LowCut)},
                   {peqFreqIndex(4, 0), normFromCutoff(2000.0)},
                   {peqQIndex(4, 0), normFromQ(0.7071)}});
        const double lowCut = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        setParams({{peqTypeIndex(4, 0), static_cast<double>(PeqType::LowShelf)}, {peqFreqIndex(4, 0), normFromCutoff(4000.0)}});
        const double lowShelf = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        std::printf("      440 Hz through a low cut at 2 kHz: x%.3f, a +12 dB low shelf at 4 kHz: x%.2f\n", lowCut, lowShelf);
        check(lowCut < 0.1 && std::abs(lowShelf - 3.98) < 0.4, "the EQ's bands also cut and shelve");
        setParams({{peqTypeIndex(4, 0), static_cast<double>(PeqType::Peak)}});
        // The third band, switched off: set to a -12 dB bell on 440 Hz under the first band's +12 dB one, it does
        // nothing until it is switched on; the first band switched off then leaves only the cut.
        {
            setParams({{peqOnIndex(4, 2), 0.0},
                       {peqFreqIndex(4, 0), normFromCutoff(440.0)},
                       {peqFreqIndex(4, 2), normFromCutoff(440.0)},
                       {peqGainIndex(4, 2), -12.0}});
            const double thirdOff = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
            setParams({{peqOnIndex(4, 2), 1.0}});
            const double thirdOn = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
            setParams({{peqOnIndex(4, 0), 0.0}});
            const double firstOff = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
            std::printf("      440 Hz under a +12 dB bell: x%.2f, a -12 dB third band on too x%.2f, the first band "
                        "off x%.3f\n", thirdOff, thirdOn, firstOff);
            check(std::abs(thirdOff - 3.98) < 0.4 && std::abs(thirdOn - 1.0) < 0.15 &&
                      std::abs(firstOff - 0.251) < 0.03,
                  "the EQ's third band does nothing off and plays once on, and a band switched off is left out");
            setParams({{peqOnIndex(4, 0), 1.0}, {peqOnIndex(4, 2), 0.0}, {peqGainIndex(4, 2), 0.0}});
        }
        // A notch on 440 Hz takes the sine away whatever its gain says, and one an octave up leaves most of it.
        {
            setParams({{peqGainIndex(4, 0), 12.0},
                       {peqTypeIndex(4, 0), static_cast<double>(PeqType::Notch)},
                       {peqQIndex(4, 0), normFromQ(1.0)}});
            const double notched = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
            setParams({{peqFreqIndex(4, 0), normFromCutoff(880.0)}});
            const double octaveUp = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
            std::printf("      440 Hz through a notch on it: x%.3f, through one an octave up x%.2f\n", notched,
                        octaveUp);
            check(notched < 0.05 && std::abs(octaveUp - 0.83) < 0.06,
                  "the EQ's notch takes its frequency away, and leaves an octave off it mostly alone");
            setParams({{peqTypeIndex(4, 0), static_cast<double>(PeqType::Peak)}});
        }
        // Amount mixes the EQ with what goes in: a +12 dB bell on 440 Hz (x3.98 above, at the Amount it starts with)
        // at half is x2.49, and at 0 nothing.
        {
            setParams({{peqFreqIndex(4, 0), normFromCutoff(440.0)}, {fx(4, FxParam::PeqAmount), 0.5}});
            const double partway = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
            setParams({{fx(4, FxParam::PeqAmount), 0.0}});
            const double none = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
            std::printf("      a +12 dB bell on 440 Hz at half its Amount: x%.2f, at none x%.3f\n", partway, none);
            check(std::abs(partway - 2.49) < 0.15 && std::abs(none - 1.0) < 0.02,
                  "the EQ's Amount mixes it with what goes in");
            setParams({{fx(4, FxParam::PeqAmount), 1.0}});
        }
        setParams({{type(4), static_cast<double>(FxType::None)}, {type(5), static_cast<double>(FxType::None)}});

        // Delay: a short note's echoes, recorded from the note on, once the note
        // itself has faded (its release is 15 ms). Returns when each side's first
        // echo came (seconds after the note), how loud it got and its energy.
        struct Echo {
            double seconds[2] = {-1.0, -1.0};
            float peak[2] = {0.0f, 0.0f};
            double energy[2] = {0.0, 0.0};
            bool ringing = false;
        };
        auto echo = [&]() {
            Echo e;
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 70, 69);
            const clap_event_note_t off = noteEvent(CLAP_EVENT_NOTE_OFF, 70, 69);
            runBlock({&on.header});
            runBlock();
            runBlock({&off.header});
            for (uint32_t b = 3; b < blocksPerSecond * 3 / 10; ++b) {
                runBlock();
                if (b == 6)
                    e.ringing = status == CLAP_PROCESS_CONTINUE; // the voice is done by now
                if (b < 7)
                    continue;
                const float *sides[2] = {left.data(), right.data()};
                for (int c = 0; c < 2; ++c) {
                    for (uint32_t i = 0; i < kBlock; ++i) {
                        const float level = std::fabs(sides[c][i]);
                        if (e.seconds[c] < 0.0 && level > 0.02f)
                            e.seconds[c] = (b * kBlock + i) / kSampleRate;
                        e.peak[c] = std::max(e.peak[c], level);
                        e.energy[c] += static_cast<double>(level) * level;
                    }
                }
            }
            runBlocks(blocksPerSecond);
            return e;
        };
        // Ping-pong: the first echo comes on the left only. Processing goes on
        // after the voice ended, until the echoes are gone.
        setParams({{type(2), static_cast<double>(FxType::Delay)},
                   {fx(2, FxParam::DelaySync), 0.0},
                   {fx(2, FxParam::DelayTimeL), normFromTime(0.1)},
                   {fx(2, FxParam::DelayTimeR), normFromTime(0.1)},
                   {fx(2, FxParam::DelayFeedback), 0.0},
                   {fx(2, FxParam::DelayPingPong), 1.0},
                   {fx(2, FxParam::DelayMix), 0.5}});
        const Echo pingPong = echo();
        std::printf("      ping-pong echo: left %.3f, right %.3g (ringing %d)\n", pingPong.peak[0], pingPong.peak[1],
                    pingPong.ringing ? 1 : 0);
        // (The right side holds only the DC blocker's tail, about 1e-4 at 5 Hz, ringing out through the dry sound: with
        // an effect in the line, the blocker isn't cleared as the voice ends, see Synth::DcBlocker.)
        check(pingPong.ringing && pingPong.peak[0] > 0.05f && pingPong.peak[1] < 1e-3f,
              "the delay echoes after the note, ping-pong starts left");
        check(status == CLAP_PROCESS_SLEEP && runBlock() == 0.0f, "processing sleeps once the echoes died away");
        // At zero width the same echo comes out on both sides.
        setParams({{fx(2, FxParam::DelayWidth), 0.0}});
        const Echo mono = echo();
        check(mono.peak[1] > 0.02f && std::abs(mono.peak[0] - mono.peak[1]) < 1e-4f,
              "the delay's width narrows the echoes to mono");
        // Separate sides: 100 ms on the left, 200 ms on the right.
        setParams({{fx(2, FxParam::DelayWidth), 1.0},
                   {fx(2, FxParam::DelayPingPong), 0.0},
                   {fx(2, FxParam::DelayTimeR), normFromTime(0.2)}});
        const Echo sides = echo();
        std::printf("      first echoes: left after %.0f ms, right after %.0f ms\n", sides.seconds[0] * 1000.0,
                    sides.seconds[1] * 1000.0);
        check(std::abs(sides.seconds[0] - 0.1) < 0.006 && std::abs(sides.seconds[1] - 0.2) < 0.006,
              "the delay's left and right times are separate");
        // Linked, the right side waits the left side's 100 ms too.
        setParams({{fx(2, FxParam::DelayLink), 1.0}});
        const Echo linked = echo();
        setParams({{fx(2, FxParam::DelayLink), 0.0}});
        check(std::abs(linked.seconds[0] - 0.1) < 0.006 && std::abs(linked.seconds[1] - 0.1) < 0.006,
              "linked, the delay's right side takes the left side's time");
        // The tone's high-pass end thins a 440 Hz echo out; its low-pass end darkens it less.
        setParams({{fx(2, FxParam::DelayTone), 1.0}});
        const Echo thin = echo();
        setParams({{fx(2, FxParam::DelayTone), 0.0}});
        const double thinRatio = std::sqrt(thin.energy[0] / sides.energy[0]);
        std::printf("      echo through the tone at HP 4 kHz: %.3f of open\n", thinRatio);
        check(thinRatio < 0.3, "the delay's tone knob high-passes above the middle");
        setParams({{type(2), static_cast<double>(FxType::None)}});

        // The filter effect low-passes the mix like a voice filter does; at 0 % mix it does nothing.
        setParams({{type(3), static_cast<double>(FxType::Filter)},
                   {fx(3, FxParam::FilterType), static_cast<double>(FilterType::LowPass)},
                   {fx(3, FxParam::FilterSlope), 3.0},
                   {fx(3, FxParam::FilterCutoff), normFromCutoff(300.0)},
                   {fx(3, FxParam::FilterResonance), 0.0}});
        const double fxLowPassed = secondHarmonicRatio({.wave = OpWave::Saw});
        setParams({{fx(3, FxParam::FilterMix), 0.0}});
        const double fxDry = secondHarmonicRatio({.wave = OpWave::Saw});
        std::printf("      saw 880/440 Hz: %.2f through the filter effect at 300 Hz, %.2f at 0 %% mix\n", fxLowPassed,
                    fxDry);
        check(fxLowPassed < saw / 4.0 && std::abs(fxDry - saw) < 0.01, "the filter effect filters the mix");
        // Key tracking moves the cutoff with the newest voice's pitch from C4 on: at 100 %, a cutoff at C4 sits on
        // an A4's 440 Hz, as one set there does.
        setParams({{fx(3, FxParam::FilterMix), 1.0},
                   {fx(3, FxParam::FilterCutoff), normFromCutoff(hzOfPitch(60.0))},
                   {fx(3, FxParam::FilterKeyTrack), 1.0}});
        const double fxTracked = secondHarmonicRatio({.wave = OpWave::Saw});
        setParams({{fx(3, FxParam::FilterKeyTrack), 0.0}});
        const double fxAtC4 = secondHarmonicRatio({.wave = OpWave::Saw});
        setParams({{fx(3, FxParam::FilterCutoff), normFromCutoff(440.0)}});
        const double fxAtA4 = secondHarmonicRatio({.wave = OpWave::Saw});
        std::printf("      saw 880/440 Hz, filter effect at C4: %.3f, key tracked on an A4 %.3f, at 440 Hz %.3f\n",
                    fxAtC4, fxTracked, fxAtA4);
        check(std::abs(fxTracked / fxAtA4 - 1.0) < 0.02 && fxAtC4 < 0.8 * fxTracked,
              "the filter effect's key tracking follows the note");
        bool fxFiltersSound = true;
        setParams({{fx(3, FxParam::FilterResonance), 0.9}});
        for (int t = 0; t < static_cast<int>(FilterType::Count); ++t) {
            setParams({{fx(3, FxParam::FilterType), static_cast<double>(t)},
                       {fx(3, FxParam::FilterCutoff), normFromCutoff(1200.0)}});
            const float peak = peakOf(play({.wave = OpWave::Saw}));
            fxFiltersSound = fxFiltersSound && peak > 0.005f && peak < 4.0f;
        }
        check(fxFiltersSound, "every filter effect type passes sound and stays finite");
        setParams({{type(3), static_cast<double>(FxType::None)}});
        runBlocks(blocksPerSecond); // let any comb ring out

        // The phaser and flanger at 100 % (half wet), with their sweeps held still, cancel 440 Hz where their
        // notch sits: two all-passes cornered there, or a delay of half its period. At 50 % (a quarter wet) the
        // flanger takes half of it away, like the phaser would. At 0 % mix
        // they leave it alone.
        setParams({{type(7), static_cast<double>(FxType::Phaser)},
                   {fx(7, FxParam::PhaserDepth), 0.0},
                   {fx(7, FxParam::PhaserCenter), normFromCutoff(440.0)},
                   {fx(7, FxParam::PhaserStages), 2.0},
                   {fx(7, FxParam::PhaserFeedback), 0.0},
                   {fx(7, FxParam::PhaserMix), 1.0}});
        const double phased = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        setParams({{fx(7, FxParam::PhaserMix), 0.0}});
        const double unphased = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        setParams({{type(7), static_cast<double>(FxType::Flanger)},
                   {fx(7, FxParam::FlangerDepth), 0.0},
                   {fx(7, FxParam::FlangerDelay), normFromTime(1.0 / 880.0)},
                   {fx(7, FxParam::FlangerFeedback), 0.0},
                   {fx(7, FxParam::FlangerMix), 1.0}});
        const double flanged = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        setParams({{fx(7, FxParam::FlangerMix), 0.5}});
        const double halfFlanged = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        std::printf("      440 Hz through a notch on it: x%.3f phaser (x%.3f at 0 %% mix), x%.3f flanger (x%.3f at "
                    "50 %% mix)\n",
                    phased, unphased, flanged, halfFlanged);
        check(phased < 0.1 && std::abs(unphased - 1.0) < 0.02 && flanged < 0.1 && std::abs(halfFlanged - 0.5) < 0.05,
              "the phaser and flanger notch where their settings put it, deepest at 100 % mix");

        // The frequency shifter moves the sine by its Shift's share of its Range: +50 % of 200 Hz takes it to 540 Hz,
        // -50 % to 340 Hz.
        // The widener leaves the mono sum alone at full width: what it adds goes to the sides, one against the other.
        // At 0 % width it adds a chorus in the middle instead, and its high-pass keeps the lows out of it.
        setParams({{type(7), static_cast<double>(FxType::Widener)},
                   {fx(7, FxParam::WidenerWidth), 1.0},
                   {fx(7, FxParam::WidenerMix), 1.0},
                   {fx(7, FxParam::WidenerHighPass), normFromCutoff(100.0)}});
        const auto sumAndSides = [&](int blocks) {
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 80, 69);
            runBlock({&on.header});
            runBlocks(8);
            double sum = 0.0, sides = 0.0;
            for (int b = 0; b < blocks; ++b) {
                runBlock();
                for (uint32_t i = 0; i < kBlock; ++i) {
                    sum += std::pow(0.5 * (left[i] + right[i]), 2.0);
                    sides += std::pow(0.5 * (left[i] - right[i]), 2.0);
                }
            }
            runBlock({&chokeAll.header});
            runBlocks(4);
            return std::pair{std::sqrt(sum), std::sqrt(sides)};
        };
        const auto [wideSum, wideSides] = sumAndSides(16);
        setParams({{fx(7, FxParam::WidenerMix), 0.0}});
        const auto [drySum, drySides] = sumAndSides(16);
        setParams({{fx(7, FxParam::WidenerMix), 1.0}, {fx(7, FxParam::WidenerWidth), 0.0}});
        const auto [chorusSum, chorusSides] = sumAndSides(16);
        setParams({{fx(7, FxParam::WidenerWidth), 1.0}, {fx(7, FxParam::WidenerHighPass), normFromCutoff(2000.0)}});
        const auto [highSum, highSides] = sumAndSides(16);
        std::printf("      widener on a 440 Hz sine: sides %.3f of the sum at full width (mono sum x%.3f), %.3f at 0 %% width "
                    "(sum x%.2f), %.3f with its high-pass at 2 kHz\n",
                    wideSides / wideSum, wideSum / drySum, chorusSides / chorusSum, chorusSum / drySum, highSides / highSum);
        check(drySides / drySum < 1e-4 && wideSides / wideSum > 0.15 && std::abs(wideSum / drySum - 1.0) < 0.01 &&
                  chorusSides / chorusSum < 1e-4 && std::abs(chorusSum / drySum - 1.0) > 0.05 &&
                  highSides / highSum < 0.3 * wideSides / wideSum,
              "the widener widens above its high-pass and keeps the mono sum dry at full width");

        // The utility on a sine panned left: Gain from silence up to +12 dB, 0 dB to begin with and -6 dB at its middle
        // (its cube, scaled to the top); Pan a balance, which
        // turns the other side down; Width the sides against the middle, which stays; and Mono Bass high-passing the
        // sides, so a low note comes out in the middle while a high one stays where it was.
        {
            const int aPan = paramIndex(0, OpParam::Pan);
            setParams({{type(7), static_cast<double>(FxType::Utility)}, {aPan, -0.5}});
            const auto levels = [&](int16_t key) { // the RMS of the left, the right, the middle and the sides
                const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 81, key);
                runBlock({&on.header});
                runBlocks(8);
                std::array<double, 4> sums{};
                for (int b = 0; b < 16; ++b) {
                    runBlock();
                    for (uint32_t i = 0; i < kBlock; ++i) {
                        sums[0] += std::pow(left[i], 2.0);
                        sums[1] += std::pow(right[i], 2.0);
                        sums[2] += std::pow(0.5 * (left[i] + right[i]), 2.0);
                        sums[3] += std::pow(0.5 * (left[i] - right[i]), 2.0);
                    }
                }
                runBlock({&chokeAll.header});
                runBlocks(4);
                for (double &sum : sums)
                    sum = std::sqrt(sum);
                return sums;
            };
            const auto asIs = levels(69);
            setParams({{fx(7, FxParam::UtilityGain), 0.5}});
            const auto quieter = levels(69);
            setParams({{fx(7, FxParam::UtilityGain), 1.0}});
            const auto louder = levels(69);
            setParams({{fx(7, FxParam::UtilityGain), 0.0}});
            const auto silent = levels(69);
            setParams({{fx(7, FxParam::UtilityGain), utilityGainNorm(1.0)}, {fx(7, FxParam::UtilityPan), 1.0}});
            const auto toRight = levels(69);
            setParams({{fx(7, FxParam::UtilityPan), -0.5}});
            const auto halfLeft = levels(69);
            setParams({{fx(7, FxParam::UtilityPan), 0.0}, {fx(7, FxParam::UtilityWidth), 0.0}});
            const auto narrow = levels(69);
            setParams({{fx(7, FxParam::UtilityWidth), 2.0}});
            const auto widened = levels(69);
            setParams({{fx(7, FxParam::UtilityWidth), 1.0}, {fx(7, FxParam::UtilityMonoBass), normFromCutoff(500.0)}});
            const auto lowMono = levels(45), highMono = levels(93); // A2 and A6 around a high-pass at 500 Hz
            setParams({{fx(7, FxParam::UtilityMonoBass), 0.0}});
            const auto lowAsIs = levels(45), highAsIs = levels(93);
            setParams({{type(7), static_cast<double>(FxType::None)}, {aPan, 0.0}});
            std::printf("      utility on a sine panned left: gain at its middle x%.4f, at its top x%.3f, at 0 %.2g; panned right "
                        "L %.2g R x%.3f, "
                        "half left R x%.3f; sides x%.2g at 0 %% width, x%.3f at 200 %%; mono bass at 500 Hz: A2's "
                        "sides x%.3f, A6's x%.3f\n",
                        quieter[0] / asIs[0], louder[0] / asIs[0], silent[0] + silent[1], toRight[0], toRight[1] / asIs[1],
                        halfLeft[1] / asIs[1], narrow[3] / asIs[3], widened[3] / asIs[3], lowMono[3] / lowAsIs[3],
                        highMono[3] / highAsIs[3]);
            const double middle = 0.125 * kMaxUtilityGain; // -6 dB
            check(std::abs(quieter[0] / asIs[0] / middle - 1.0) < 0.01 &&
                      std::abs(quieter[1] / asIs[1] / middle - 1.0) < 0.01 &&
                      std::abs(louder[0] / asIs[0] / kMaxUtilityGain - 1.0) < 0.01 && silent[0] < 1e-6 &&
                      silent[1] < 1e-6,
                  "the utility's Gain goes from silence up to +12 dB, 0 dB to begin with and -6 dB at its middle");
            check(toRight[0] < 1e-6 && std::abs(toRight[1] / asIs[1] - 1.0) < 0.01 &&
                      std::abs(halfLeft[0] / asIs[0] - 1.0) < 0.01 && std::abs(halfLeft[1] / asIs[1] - 0.5) < 0.01,
                  "the utility's Pan turns the other side down");
            check(narrow[3] < 1e-4 * narrow[2] && std::abs(narrow[2] / asIs[2] - 1.0) < 0.01 &&
                      std::abs(widened[3] / asIs[3] - 2.0) < 0.02 && std::abs(widened[2] / asIs[2] - 1.0) < 0.01,
                  "the utility's Width scales the sides and keeps the middle");
            check(lowMono[3] / lowAsIs[3] < 0.1 && std::abs(lowMono[2] / lowAsIs[2] - 1.0) < 0.01 &&
                      std::abs(highMono[3] / highAsIs[3] - 1.0) < 0.05,
                  "the utility's Mono Bass makes the bass mono and leaves the highs as they were");
        }

        // The flanger's sides sweep apart while it is stereo, as it starts, and together, the same on both sides,
        // when it isn't.
        setParams({{type(7), static_cast<double>(FxType::Flanger)},
                   {fx(7, FxParam::FlangerRate), normFromRate(2.0)},
                   {fx(7, FxParam::FlangerDepth), 0.7}});
        const auto [stereoSum, stereoSides] = sumAndSides(16);
        setParams({{fx(7, FxParam::FlangerStereo), 0.0}});
        const auto [monoSum, monoSides] = sumAndSides(16);
        setParams({{fx(7, FxParam::FlangerStereo), 1.0}});
        std::printf("      flanger on a 440 Hz sine: sides %.3f of the sum in stereo, %.5f in mono\n",
                    stereoSides / stereoSum, monoSides / monoSum);
        check(stereoSides / stereoSum > 0.05 && monoSides / monoSum < 1e-4,
              "a stereo flanger sweeps its sides apart, a mono one together");

        // The chorus at 0 % Mix leaves the sound as it was. Swept, its Spread pans its voices apart, and with none they
        // stay together in the middle. Its bass goes past the voices: with them alone and spread full, an A1's sides
        // are far narrower against it than an A4's.
        setParams({{type(7), static_cast<double>(FxType::Chorus)}, {fx(7, FxParam::ChorusMix), 0.0}});
        const double chorusDry = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        const auto chorusLevels = [&](int16_t key) { // the RMS of the middle and the sides
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 82, key);
            runBlock({&on.header});
            runBlocks(8);
            double sum = 0.0, sides = 0.0;
            for (int b = 0; b < 32; ++b) {
                runBlock();
                for (uint32_t i = 0; i < kBlock; ++i) {
                    sum += std::pow(0.5 * (left[i] + right[i]), 2.0);
                    sides += std::pow(0.5 * (left[i] - right[i]), 2.0);
                }
            }
            runBlock({&chokeAll.header});
            runBlocks(4);
            return std::pair{std::sqrt(sum), std::sqrt(sides)};
        };
        setParams({{fx(7, FxParam::ChorusDepth), 0.7},
                   {fx(7, FxParam::ChorusRate), normFromRate(2.0)},
                   {fx(7, FxParam::ChorusMix), 0.5},
                   {fx(7, FxParam::ChorusSpread), 0.0}});
        chorusLevels(69); // its voices settled where Spread puts them
        const auto [narrowSum, narrowSides] = chorusLevels(69);
        setParams({{fx(7, FxParam::ChorusSpread), 1.0}});
        const auto [spreadSum, spreadSides] = chorusLevels(69);
        setParams({{fx(7, FxParam::ChorusMix), 1.0}});
        const auto [trebleSum, trebleSides] = chorusLevels(69);
        const auto [bassSum, bassSides] = chorusLevels(33);
        std::printf("      chorus: A4 x%.3f at 0 %% mix; sides %.5f of the sum with no Spread, %.3f spread full; all "
                    "wet, A4's sides %.3f, A1's %.3f\n",
                    chorusDry, narrowSides / narrowSum, spreadSides / spreadSum, trebleSides / trebleSum,
                    bassSides / bassSum);
        check(std::abs(chorusDry - 1.0) < 0.02, "the chorus at 0 % Mix leaves the sound alone");
        check(narrowSides / narrowSum < 1e-4 && spreadSides / spreadSum > 0.05,
              "the chorus's Spread pans its voices apart, and with none keeps them in the middle");
        check(bassSides / bassSum < 0.5 * trebleSides / trebleSum, "the chorus's bass goes past its voices, in the middle");

        setParams({{type(7), static_cast<double>(FxType::FreqShifter)},
                   {fx(7, FxParam::ShiftRange), normFromShiftRange(200.0)},
                   {fx(7, FxParam::ShiftAmount), 0.5},
                   {fx(7, FxParam::ShiftSpread), 0.0},
                   {fx(7, FxParam::ShiftFeedback), 0.0},
                   {fx(7, FxParam::ShiftMix), 1.0}});
        const std::vector<float> up = play({});
        setParams({{fx(7, FxParam::ShiftAmount), -0.5}});
        const std::vector<float> down = play({});
        const double upRatio = magnitude(up, 540.0) / std::max(magnitude(up, 340.0), magnitude(up, 440.0));
        const double downRatio = magnitude(down, 340.0) / std::max(magnitude(down, 540.0), magnitude(down, 440.0));
        std::printf("      shifted sine against what is left elsewhere: x%.0f up, x%.0f down\n", upRatio, downRatio);
        check(upRatio > 20.0 && downRatio > 20.0, "the frequency shifter moves a sine by its shift, either way");

        // A reverb keeps sounding after the note, and the plugin keeps processing for its tail.
        setParams({{type(7), static_cast<double>(FxType::Reverb)}, {fx(7, FxParam::ReverbMix), 0.5}});
        const Echo tail = echo();
        std::printf("      reverb tail after the note: peak %.3f left, %.3f right\n", tail.peak[0], tail.peak[1]);
        check(tail.ringing && tail.peak[0] > 0.01f && tail.peak[0] < 2.0f && tail.peak[1] > 0.01f &&
                  tail.energy[0] != tail.energy[1],
              "the reverb rings on after the note, in stereo");
        // So does each of its algorithms, at a sane level.
        bool algorithmsRing = true;
        for (int t = 0; t < static_cast<int>(ReverbType::Count); ++t) {
            setParams({{fx(7, FxParam::ReverbType), static_cast<double>(t)}});
            const Echo ring = echo();
            std::printf("      reverb algorithm %d: tail peak %.3f\n", t, ring.peak[0]);
            algorithmsRing = algorithmsRing && ring.ringing && ring.peak[0] > 0.01f && ring.peak[0] < 2.0f;
        }
        check(algorithmsRing, "every reverb algorithm rings on after the note, at a sane level");
        // The shimmer is a hall with octaves in its tail: after an A4 sine, a hall's tail has nothing around 880 Hz,
        // a shimmer's has the octave, and the one above it too. Its pitch shifter's grains don't line up in phase,
        // so an octave's energy lies a few Hz either side of it: each is measured over 60 Hz around it.
        auto band = [&](const std::vector<float> &signal, double hz) {
            double energy = 0.0;
            for (double f = hz - 30.0; f <= hz + 30.0; f += 1.0)
                energy += std::pow(magnitude(signal, f), 2.0);
            return std::sqrt(energy);
        };
        std::vector<float> lastTail;
        auto tailOctaves = [&](ReverbType t) {
            setParams({{fx(7, FxParam::ReverbType), static_cast<double>(t)}});
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 71, 69);
            const clap_event_note_t off = noteEvent(CLAP_EVENT_NOTE_OFF, 71, 69);
            runBlock({&on.header});
            runBlocks(blocksPerSecond / 4);
            runBlock({&off.header});
            runBlocks(blocksPerSecond / 10);
            std::vector<float> tail;
            for (uint32_t b = 0; b < blocksPerSecond; ++b) {
                runBlock();
                tail.insert(tail.end(), left.begin(), left.end());
            }
            runBlocks(blocksPerSecond * 3); // the rest of it dies away
            const double fundamental = band(tail, 440.0);
            lastTail = tail;
            return std::pair{band(tail, 880.0) / fundamental, band(tail, 1760.0) / fundamental};
        };
        // Any other band of the last tail, against its 440 Hz.
        auto shimmerBand = [&](double hz) { return band(lastTail, hz) / band(lastTail, 440.0); };
        const auto [hallOctave, hallTwo] = tailOctaves(ReverbType::Hall);
        const auto [shimmerOctave, shimmerTwo] = tailOctaves(ReverbType::Shimmer);
        std::printf("      reverb tail after an A4 sine, 880 and 1760 Hz against 440: hall x%.4f x%.4f, shimmer x%.3f x%.3f\n",
                    hallOctave, hallTwo, shimmerOctave, shimmerTwo);
        check(hallOctave < 0.02 && shimmerOctave > 0.2 && shimmerTwo > 0.05,
              "the shimmer's tail rises in octaves, where a hall's keeps to the note");
        // Its Pitch sets the interval: a fifth up brings in 659 Hz and then 988, not the octave; an octave down,
        // 220 Hz. With the Shimmer knob at 0 it shifts nothing, like a hall.
        const int shimmerPitch = fx(7, FxParam::ReverbShimmerPitch);
        setParams({{shimmerPitch, 7.0}});
        const auto [fifthOctave, fifthTwo] = tailOctaves(ReverbType::Shimmer);
        const double fifth = shimmerBand(659.26), fifthNinth = shimmerBand(987.77);
        setParams({{shimmerPitch, -12.0}});
        tailOctaves(ReverbType::Shimmer);
        const double below = shimmerBand(220.0);
        setParams({{shimmerPitch, 12.0}, {fx(7, FxParam::ReverbShimmer), 0.0}});
        const auto [unshiftedOctave, unshiftedTwo] = tailOctaves(ReverbType::Shimmer);
        setParams({{fx(7, FxParam::ReverbShimmer), 0.5}});
        std::printf("      shimmer a fifth up: 659 Hz x%.3f, 988 Hz x%.3f, 880 Hz x%.3f; an octave down: 220 Hz x%.3f; "
                    "unshifted: 880 Hz x%.4f\n",
                    fifth, fifthNinth, fifthOctave, below, unshiftedOctave);
        check(fifth > 0.2 && fifthNinth > 0.05 && fifthOctave < 0.5 * fifth && below > 0.2 && unshiftedOctave < 0.02,
              "the shimmer's Pitch sets the interval its tail climbs or falls by, and its Shimmer how much shifts");
        (void)fifthTwo;
        (void)unshiftedTwo;
        setParams({{fx(7, FxParam::ReverbType), static_cast<double>(ReverbType::Hall)}});

        // The disperser's all-passes leave a steady tone's level alone at full mix: only its phase turns.
        // (Centered on the tone itself it would hold it back past the note's end.)
        setParams({{type(7), static_cast<double>(FxType::Disperser)},
                   {fx(7, FxParam::DisperserFreq), normFromCutoff(3000.0)},
                   {fx(7, FxParam::DisperserStages), 16.0},
                   {fx(7, FxParam::DisperserPinch), 0.8},
                   {fx(7, FxParam::DisperserMix), 1.0}});
        const double dispersed = magnitude(play({}), 440.0) / magnitude(plain, 440.0);
        std::printf("      disperser on a 440 Hz sine: level x%.3f\n", dispersed);
        check(dispersed > 0.93 && dispersed < 1.07, "the disperser keeps a steady tone at its level");

        // Pushed to their limits, every new effect stays finite and sane.
        bool sane = true;
        const std::pair<FxType, std::vector<std::pair<int, double>>> extremes[] = {
            {FxType::Reverb,
             {{fx(7, FxParam::ReverbSize), 1.0}, {fx(7, FxParam::ReverbDecay), 1.0}, {fx(7, FxParam::ReverbMix), 1.0}}},
            {FxType::Reverb, // its tail pitched up and fed back for the longest decay
             {{fx(7, FxParam::ReverbType), static_cast<double>(ReverbType::Shimmer)},
              {fx(7, FxParam::ReverbSize), 1.0},
              {fx(7, FxParam::ReverbDecay), 1.0},
              {fx(7, FxParam::ReverbDamping), 0.0},
              {fx(7, FxParam::ReverbMix), 1.0}}},
            {FxType::Phaser,
             {{fx(7, FxParam::PhaserFeedback), 1.0}, {fx(7, FxParam::PhaserStages), 12.0}, {fx(7, FxParam::PhaserDepth), 1.0},
              {fx(7, FxParam::PhaserRate), normFromRate(20.0)}}},
            {FxType::Flanger,
             {{fx(7, FxParam::FlangerFeedback), -1.0}, {fx(7, FxParam::FlangerDepth), 1.0},
              {fx(7, FxParam::FlangerRate), normFromRate(20.0)}}},
            {FxType::Chorus,
             {{fx(7, FxParam::ChorusFeedback), -1.0}, {fx(7, FxParam::ChorusDepth), 1.0},
              {fx(7, FxParam::ChorusRate), normFromRate(20.0)}, {fx(7, FxParam::ChorusVoices), 6.0},
              {fx(7, FxParam::ChorusDelay), normFromTime(kMaxChorusDelay)}, {fx(7, FxParam::ChorusMix), 1.0}}},
            {FxType::Chorus,
             {{fx(7, FxParam::ChorusFeedback), 1.0}, {fx(7, FxParam::ChorusDepth), 1.0},
              {fx(7, FxParam::ChorusDelay), 0.0}, {fx(7, FxParam::ChorusSpread), 0.0}}},
            {FxType::Disperser, {{fx(7, FxParam::DisperserStages), 64.0}, {fx(7, FxParam::DisperserPinch), 1.0},
                                 {fx(7, FxParam::DisperserFreq), 1.0}}},
            {FxType::FreqShifter, {{fx(7, FxParam::ShiftRange), 1.0}, {fx(7, FxParam::ShiftAmount), 1.0},
                                   {fx(7, FxParam::ShiftFeedback), 0.9},
                                   {fx(7, FxParam::ShiftSpread), 1.0}}},
            {FxType::Widener, {{fx(7, FxParam::WidenerSize), 1.0}, {fx(7, FxParam::WidenerWidth), 0.0},
                                {fx(7, FxParam::WidenerMix), 1.0}, {fx(7, FxParam::WidenerHighPass), 0.0}}},
        };
        for (const auto &[effect, settings] : extremes) {
            std::vector<clap_event_param_value_t> evs{paramEvent(type(7), static_cast<double>(effect))};
            for (const auto &[index, value] : settings)
                evs.push_back(paramEvent(index, value));
            std::vector<const clap_event_header_t *> events;
            for (const clap_event_param_value_t &ev : evs)
                events.push_back(&ev.header);
            runBlock(events);
            const float peak = peakOf(play({.wave = OpWave::Saw}));
            std::printf("      effect type %d at its limits: peak %.3f\n", static_cast<int>(effect), peak);
            sane = sane && peak > 0.005f && peak < 4.0f;
        }
        check(sane, "the reverb (a shimmer too), phaser, flanger, chorus, disperser, shifter and widener stay finite at "
                    "their limits");
        setParams({{type(7), static_cast<double>(FxType::None)}, {fx(7, FxParam::ReverbType), 0.0}});
        runBlocks(blocksPerSecond * 3); // let the tail die away
    }

    // Mono, legato and glide, on a pure sine (B -> A off) so pitches are easy to tell apart.
    {
        constexpr double c4 = 261.63, e4 = 329.63;
        auto note = [&](uint16_t type, int32_t id, int16_t key) {
            const clap_event_note_t ev = noteEvent(type, id, key);
            return runBlock({&ev.header});
        };
        auto capture = [&](int blocks) {
            std::vector<float> signal;
            for (int b = 0; b < blocks; ++b) {
                runBlock();
                signal.insert(signal.end(), left.begin(), left.end());
            }
            return signal;
        };
        auto pitchOf = [&](const std::vector<float> &s) { // zero crossings of a sine
            int crossings = 0;
            for (size_t i = 1; i < s.size(); ++i)
                crossings += (s[i - 1] < 0.0f) != (s[i] < 0.0f);
            return crossings * kSampleRate / (2.0 * s.size());
        };
        const int mono = paramIndex(GlobalParam::Mono), legato = paramIndex(GlobalParam::Legato);
        const int glide = paramIndex(GlobalParam::Glide), always = paramIndex(GlobalParam::GlideAlways);
        const int decay = paramIndex(0, OpParam::Decay), sustain = paramIndex(0, OpParam::Sustain);
        setParams({{matrixIndex(1, 0), 0.0}, {mono, 1.0}, {legato, 1.0}, {glide, 0.0}, {always, 0.0}});

        // A new key takes the voice over; letting it go returns to the key still held.
        out.noteEnds.clear();
        note(CLAP_EVENT_NOTE_ON, 50, 60);
        runBlocks(4);
        note(CLAP_EVENT_NOTE_ON, 51, 64);
        runBlocks(2);
        const std::vector<float> both = capture(8);
        check(magnitude(both, e4) > 10.0 * magnitude(both, c4) && out.noteEnds.empty(),
              "mono: the newer key takes the voice over");
        note(CLAP_EVENT_NOTE_OFF, 51, 64);
        const bool e4Ended = out.noteEnds.size() == 1 && out.noteEnds[0].note_id == 51;
        runBlocks(2);
        const std::vector<float> back = capture(8);
        check(e4Ended && magnitude(back, c4) > 10.0 * magnitude(back, e4),
              "mono: letting go returns to the held key and ends the released note");
        note(CLAP_EVENT_NOTE_OFF, 50, 60);
        for (uint32_t b = 0; b < blocksPerSecond && out.noteEnds.size() < 2; ++b)
            runBlock();
        check(out.noteEnds.size() == 2 && out.noteEnds[1].note_id == 50, "mono: each note ends exactly once");

        // Legato keeps the envelope at its sustain level; without it a new note restarts the attack.
        auto overlapPeak = [&](double legatoOn) {
            setParams({{legato, legatoOn}, {decay, normFromTime(0.05)}, {sustain, 0.2}});
            note(CLAP_EVENT_NOTE_ON, 60, 60);
            runBlocks(blocksPerSecond / 4);
            const float onset = note(CLAP_EVENT_NOTE_ON, 61, 64); // a retriggered attack peaks right away
            const float peak = std::max(onset, runBlocks(4));
            runBlock({&chokeAll.header});
            return peak;
        };
        const float legatoPeak = overlapPeak(1.0);
        const float retriggerPeak = overlapPeak(0.0);
        std::printf("      overlapping note peak: %.3f legato, %.3f retriggered\n", legatoPeak, retriggerPeak);
        check(retriggerPeak > 3.0f * legatoPeak, "legato keeps envelopes running, retrigger restarts them");

        // Glide (200 ms) slides between overlapping notes, and only between those unless Always is on.
        setParams({{legato, 1.0}, {decay, normFromTime(1.5)}, {sustain, 1.0}, {glide, normFromTime(0.2)}});
        note(CLAP_EVENT_NOTE_ON, 70, 60);
        runBlocks(blocksPerSecond / 10);
        note(CLAP_EVENT_NOTE_ON, 71, 64);
        const double gliding = pitchOf(capture(8));
        runBlocks(blocksPerSecond / 2);
        const double arrived = pitchOf(capture(8));
        runBlock({&chokeAll.header});
        note(CLAP_EVENT_NOTE_ON, 72, 60);
        runBlocks(4);
        note(CLAP_EVENT_NOTE_OFF, 72, 60);
        note(CLAP_EVENT_NOTE_ON, 73, 64); // not overlapping: no glide
        const double jumped = pitchOf(capture(8));
        runBlock({&chokeAll.header});
        setParams({{always, 1.0}});
        note(CLAP_EVENT_NOTE_ON, 74, 60); // glides down from the last E4 first: let it arrive
        runBlocks(blocksPerSecond / 2);
        note(CLAP_EVENT_NOTE_OFF, 74, 60);
        note(CLAP_EVENT_NOTE_ON, 75, 64);
        const double alwaysGliding = pitchOf(capture(8));
        runBlock({&chokeAll.header});
        std::printf("      glide C4 -> E4: %.0f Hz after 40 ms, %.0f Hz later; detached %.0f Hz, with Always %.0f Hz\n",
                    gliding, arrived, jumped, alwaysGliding);
        check(gliding < 310.0 && std::abs(arrived - e4) < 0.02 * e4, "glide slides to the new note");
        check(std::abs(jumped - e4) < 0.03 * e4 && alwaysGliding < 310.0,
              "glide skips detached notes unless Always is on");

        // Poly legato: a note played while another key is down joins its voice. At its sustain, the new note starts
        // there rather than attacking (the overlap's peak about twice the held note's, not six times); while the held
        // note still swells (a 1 s attack, half way), the new one swells along at its level rather than from nothing.
        setParams({{mono, 0.0}, {glide, 0.0}, {always, 0.0}});
        const float polyLegatoPeak = overlapPeak(1.0);
        const float polyRetriggerPeak = overlapPeak(0.0);
        const int attack = paramIndex(0, OpParam::Attack);
        double attackWas = 0.0;
        params->get_value(plugin, idOfIndex(attack), &attackWas);
        auto swellRatio = [&](double legatoOn) { // E4's level against C4's, just after E4 starts
            setParams({{legato, legatoOn}, {attack, normFromTime(1.0)}, {sustain, 1.0}});
            note(CLAP_EVENT_NOTE_ON, 76, 60);
            runBlocks(blocksPerSecond / 2);
            note(CLAP_EVENT_NOTE_ON, 77, 64);
            runBlocks(2);
            const std::vector<float> both = capture(8);
            runBlock({&chokeAll.header});
            return magnitude(both, e4) / magnitude(both, c4);
        };
        const double joinedSwell = swellRatio(1.0), freshSwell = swellRatio(0.0);
        std::printf("      poly overlapping note peak: %.3f legato, %.3f retriggered; mid-swell E4/C4: %.2f legato, "
                    "%.2f retriggered\n",
                    polyLegatoPeak, polyRetriggerPeak, joinedSwell, freshSwell);
        check(polyRetriggerPeak > 2.0f * polyLegatoPeak && joinedSwell > 0.75 && joinedSwell < 1.33 &&
                  freshSwell < 0.5,
              "poly legato starts a note played over a held one where that one's envelopes are");

        // Back to the defaults for the rest of the tests.
        setParams({{mono, 0.0}, {legato, 0.0}, {glide, 0.0}, {always, 0.0}, {sustain, 0.6},
                   {attack, attackWas}});
    }

    // The sustain pedal (CC 64), and MIDI's panic messages: CC 123, All Notes Off, and CC 120, All Sound Off.
    {
        constexpr double c4 = 261.63, e4 = 329.63;
        const clap_event_midi_t pedalDown = midiEvent(0xB0, 64, 127), pedalUp = midiEvent(0xB0, 64, 0);
        const clap_event_midi_t notesOff = midiEvent(0xB0, 123, 0), soundOff = midiEvent(0xB0, 120, 0);
        auto note = [&](uint16_t type, int32_t id, int16_t key) {
            const clap_event_note_t ev = noteEvent(type, id, key);
            return runBlock({&ev.header});
        };
        auto ends = [&](int32_t id) {
            return std::count_if(out.noteEnds.begin(), out.noteEnds.end(),
                                 [&](const clap_event_note_t &n) { return n.note_id == id; });
        };
        auto waitEnds = [&](size_t count) { // a second at most
            for (uint32_t b = 0; b < blocksPerSecond && out.noteEnds.size() < count; ++b)
                runBlock();
        };
        auto capture = [&](int blocks) {
            std::vector<float> signal;
            for (int b = 0; b < blocks; ++b) {
                runBlock();
                signal.insert(signal.end(), left.begin(), left.end());
            }
            return signal;
        };
        const int mono = paramIndex(GlobalParam::Mono), legato = paramIndex(GlobalParam::Legato);
        const int decay = paramIndex(0, OpParam::Decay), sustain = paramIndex(0, OpParam::Sustain);
        double decayWas = 0.0;
        params->get_value(plugin, idOfIndex(decay), &decayWas);

        // Poly: a key let go with the pedal down sounds on, and releases once the pedal comes up.
        out.noteEnds.clear();
        runBlock({&pedalDown.header});
        note(CLAP_EVENT_NOTE_ON, 400, 60);
        runBlocks(4);
        note(CLAP_EVENT_NOTE_OFF, 400, 60);
        const float pedalled = runBlocks(blocksPerSecond / 2);
        const bool heldOn = pedalled > 0.05f && out.noteEnds.empty();
        runBlock({&pedalUp.header});
        waitEnds(1);
        check(heldOn && out.noteEnds.size() == 1 && ends(400) == 1 && runBlock() == 0.0f,
              "the sustain pedal holds a note let go until it comes up, and the note then ends");

        // A key struck again while the pedal holds its note lets that note go; lifting the pedal leaves a key still
        // down sounding.
        out.noteEnds.clear();
        runBlock({&pedalDown.header});
        note(CLAP_EVENT_NOTE_ON, 401, 62);
        runBlocks(2);
        note(CLAP_EVENT_NOTE_OFF, 401, 62);
        runBlocks(2);
        note(CLAP_EVENT_NOTE_ON, 402, 62);
        waitEnds(1);
        const bool restruck = ends(401) == 1 && ends(402) == 0;
        runBlock({&pedalUp.header});
        const float stillDown = runBlocks(4);
        check(restruck && stillDown > 0.05f && ends(402) == 0,
              "a key struck again under the pedal lets its held note go, and lifting the pedal leaves a key down "
              "sounding");
        note(CLAP_EVENT_NOTE_OFF, 402, 62);
        waitEnds(2);
        check(out.noteEnds.size() == 2 && ends(402) == 1, "a note whose key comes up after the pedal ends");

        // Mono: letting the newer key go goes back to the earlier key still down, pedal or not; letting that one go
        // too, the pedal holds it; a new key takes the voice over, and lifting the pedal ends what it holds. Each
        // note ends once.
        setParams({{matrixIndex(1, 0), 0.0}, {mono, 1.0}, {legato, 1.0}});
        out.noteEnds.clear();
        runBlock({&pedalDown.header});
        note(CLAP_EVENT_NOTE_ON, 410, 60);
        runBlocks(4);
        note(CLAP_EVENT_NOTE_ON, 411, 64);
        runBlocks(4);
        note(CLAP_EVENT_NOTE_OFF, 411, 64);
        runBlocks(2);
        const std::vector<float> back = capture(8);
        const bool wentBack = magnitude(back, c4) > 10.0 * magnitude(back, e4) && ends(411) == 1;
        note(CLAP_EVENT_NOTE_OFF, 410, 60);
        runBlocks(2);
        const std::vector<float> kept = capture(8);
        const bool monoHeld = magnitude(kept, c4) > 10.0 * magnitude(kept, e4) && ends(410) == 0;
        note(CLAP_EVENT_NOTE_ON, 412, 64);
        runBlocks(2);
        const std::vector<float> over = capture(8);
        const bool tookOver = magnitude(over, e4) > 10.0 * magnitude(over, c4) && ends(410) == 1;
        note(CLAP_EVENT_NOTE_OFF, 412, 64);
        const float monoPedalled = runBlocks(4);
        runBlock({&pedalUp.header});
        waitEnds(3);
        std::printf("      mono under the pedal: back to the key down %d, held %d, taken over %d, %.3f held after "
                    "its key\n",
                    wentBack, monoHeld, tookOver, monoPedalled);
        check(wentBack && monoHeld && tookOver && monoPedalled > 0.05f && out.noteEnds.size() == 3 &&
                  ends(410) == 1 && ends(411) == 1 && ends(412) == 1,
              "mono under the pedal: a key let go returns to the key still down, else the pedal holds the note; each "
              "note ends once");

        // Poly legato: a note played while the pedal holds another (no key down) joins it, starting at its sustain.
        setParams({{mono, 0.0}});
        auto pedalOverlapPeak = [&](double legatoOn) {
            setParams({{legato, legatoOn}, {decay, normFromTime(0.05)}, {sustain, 0.2}});
            runBlock({&pedalDown.header});
            note(CLAP_EVENT_NOTE_ON, 420, 60);
            runBlocks(blocksPerSecond / 4);
            note(CLAP_EVENT_NOTE_OFF, 420, 60);
            runBlocks(2);
            const float onset = note(CLAP_EVENT_NOTE_ON, 421, 64);
            const float peak = std::max(onset, runBlocks(4));
            runBlock({&pedalUp.header});
            runBlock({&chokeAll.header});
            return peak;
        };
        const float joinedPeak = pedalOverlapPeak(1.0), freshPeak = pedalOverlapPeak(0.0);
        std::printf("      a note over one the pedal holds: peak %.3f legato, %.3f retriggered\n", joinedPeak,
                    freshPeak);
        check(freshPeak > 2.0f * joinedPeak, "poly legato joins a note the pedal holds");
        setParams({{legato, 0.0}, {decay, decayWas}, {sustain, 0.6}});

        // All Notes Off lets every note go into its release, unless the pedal holds them, until it comes up.
        out.noteEnds.clear();
        note(CLAP_EVENT_NOTE_ON, 430, 60);
        note(CLAP_EVENT_NOTE_ON, 431, 64);
        runBlocks(2);
        runBlock({&notesOff.header});
        waitEnds(2);
        const bool released = out.noteEnds.size() == 2 && runBlock() == 0.0f;
        out.noteEnds.clear();
        runBlock({&pedalDown.header});
        note(CLAP_EVENT_NOTE_ON, 432, 60);
        runBlocks(2);
        runBlock({&notesOff.header});
        const float heldThrough = runBlocks(blocksPerSecond / 4);
        const bool pedalKept = heldThrough > 0.05f && out.noteEnds.empty();
        runBlock({&pedalUp.header});
        waitEnds(1);
        check(released && pedalKept && ends(432) == 1, "All Notes Off releases every note, the pedal holding them");

        // All Sound Off ends every note at once, and a reverb's tail with them.
        const int fxType = paramIndex(0, FxParam::Type);
        setParams({{fxType, static_cast<double>(FxType::Reverb)},
                    {paramIndex(0, FxParam::Enabled), 1.0},
                    {paramIndex(0, FxParam::ReverbMix), 0.5},
                    {paramIndex(0, FxParam::ReverbDecay), normFromTime(8.0)}});
        out.noteEnds.clear();
        note(CLAP_EVENT_NOTE_ON, 440, 60);
        note(CLAP_EVENT_NOTE_ON, 441, 64);
        runBlocks(blocksPerSecond / 4);
        note(CLAP_EVENT_NOTE_OFF, 441, 64);
        const float ringing = runBlocks(4); // 441's tail rings in the reverb
        runBlock({&soundOff.header});
        const bool endedAtOnce = out.noteEnds.size() == 2 && ends(440) == 1 && ends(441) == 1;
        runBlocks(2);
        const float after = runBlocks(4);
        std::printf("      All Sound Off: %.3f before, %.6f after\n", ringing, after);
        check(endedAtOnce && ringing > 0.05f && after == 0.0f,
              "All Sound Off ends every note at once, and the effects' tails");
        setParams({{fxType, static_cast<double>(FxType::None)}});
        runBlocks(2);
    }

    // Voice limit: lowering it applies at once.
    {
        out.noteEnds.clear();
        const clap_event_param_value_t four = paramEvent(paramIndex(GlobalParam::Voices), 4.0);
        std::vector<clap_event_note_t> notes;
        for (int16_t i = 0; i < 6; ++i)
            notes.push_back(noteEvent(CLAP_EVENT_NOTE_ON, 200 + i, static_cast<int16_t>(50 + i)));
        std::vector<const clap_event_header_t *> events{&four.header};
        for (const clap_event_note_t &n : notes)
            events.push_back(&n.header);
        runBlock(events);
        check(out.noteEnds.size() == 2 && out.noteEnds[0].note_id == 200,
              "a lower voice limit applies immediately (6 notes on 4 voices steal 2)");
        runBlock({&chokeAll.header});
    }

    // What a host does while a voice limit settles: the main-thread callback the plugin asks for, and its timer's
    // ticks; and those until the timer is off again, after the restart asked for (about half a second).
    const auto *timers =
        static_cast<const clap_plugin_timer_support_t *>(plugin->get_extension(plugin, CLAP_EXT_TIMER_SUPPORT));
    auto tick = [&] {
        plugin->on_main_thread(plugin);
        if (timers && registeredTimer != CLAP_INVALID_ID)
            timers->on_timer(plugin, registeredTimer);
    };
    auto settle = [&] {
        tick();
        for (int i = 0; i < 40 && registeredTimer != CLAP_INVALID_ID; ++i) {
            Sleep(100); // the plugin's timer's period
            tick();
        }
    };

    // Raising it past the allocated voices asks the host for a restart, once it has settled; after
    // reactivating, the voices are there.
    {
        restartRequests = 0;
        // Stepped up past them a block at a time, as a host's automation or a knob dragged steps it: nothing yet.
        const auto voicesTo = [](double voices) { return paramEvent(paramIndex(GlobalParam::Voices), voices); };
        for (double voices : {18.0, 20.0, 24.0, 32.0, 40.0}) {
            const clap_event_param_value_t step = voicesTo(voices);
            runBlock({&step.header});
            tick();
        }
        const int whileStepping = restartRequests;
        const bool timing = timersOn == 1;
        settle();
        std::printf("      restarts asked for: stepping the voices up %d, once they settled %d\n", whileStepping,
                    restartRequests);
        check(timers && whileStepping == 0 && timing && restartRequests == 1 && timersOn == 0,
              "a voice limit stepped up past the voices allocated asks for one restart once it settles");
        // Lowered within the voices allocated and raised again before the host restarts, it asks again; raised and
        // lowered again before it settles, it asks for nothing.
        const clap_event_param_value_t four = voicesTo(4.0), forty = voicesTo(40.0);
        runBlock({&four.header});
        runBlock({&forty.header});
        settle();
        check(restartRequests == 2, "a voice limit lowered and raised again requests a restart again");
        runBlock({&four.header});
        runBlock({&forty.header});
        tick();
        runBlock({&four.header});
        settle();
        check(restartRequests == 2 && timersOn == 0, "a voice limit lowered again before it settles asks for nothing");
        runBlock({&forty.header});
        settle();
        check(restartRequests == 3, "and raised again it asks again");
        // A host without timers is asked at its next main-thread callback.
        {
            offerTimers = false;
            const clap_plugin_t *bare = factory->create_plugin(factory, &kHost, desc->id);
            const bool started = bare && bare->init(bare) && bare->activate(bare, kSampleRate, 1, kBlock) &&
                                 bare->start_processing(bare);
            offerTimers = true; // init() has looked for them
            const int before = restartRequests;
            in.events = {&forty.header};
            if (started)
                bare->process(bare, &proc);
            const int inBlock = restartRequests - before;
            if (started)
                bare->on_main_thread(bare);
            check(started && inBlock == 0 && restartRequests - before == 1 && timersOn == 0,
                  "a host without timers is asked for the restart at its next main-thread callback");
            if (bare) {
                bare->stop_processing(bare);
                bare->deactivate(bare);
                bare->destroy(bare);
            }
            restartRequests = before; // the bare one's left out
        }
        plugin->stop_processing(plugin);
        plugin->deactivate(plugin);
        plugin->activate(plugin, kSampleRate, 1, kBlock);
        plugin->start_processing(plugin);
        const auto *voiceInfo =
            static_cast<const clap_plugin_voice_info_t *>(plugin->get_extension(plugin, CLAP_EXT_VOICE_INFO));
        clap_voice_info_t info{};
        check(voiceInfo && voiceInfo->get(plugin, &info) && info.voice_count == 40 && info.voice_capacity == 40,
              "voice-info reports the new limit after reactivation");
        out.noteEnds.clear();
        std::vector<clap_event_note_t> notes;
        for (int16_t i = 0; i < 50; ++i)
            notes.push_back(noteEvent(CLAP_EVENT_NOTE_ON, 300 + i, static_cast<int16_t>(30 + i)));
        std::vector<const clap_event_header_t *> events;
        for (const clap_event_note_t &n : notes)
            events.push_back(&n.header);
        runBlock(events);
        check(out.noteEnds.size() == 10 && out.noteEnds[0].note_id == 300,
              "50 notes on 40 voices steal the 10 oldest");
        out.noteEnds.clear();
        check(runBlock({&chokeAll.header}) == 0.0f && out.noteEnds.size() == 40, "choke ends all 40 voices");
    }

    // So does loading a state with more voices than are allocated, while active.
    {
        const clap_event_param_value_t sixty = paramEvent(paramIndex(GlobalParam::Voices), 60.0);
        const clap_event_param_value_t forty = paramEvent(paramIndex(GlobalParam::Voices), 40.0);
        auto reactivate = [&] {
            plugin->stop_processing(plugin);
            plugin->deactivate(plugin);
            plugin->activate(plugin, kSampleRate, 1, kBlock);
            plugin->start_processing(plugin);
        };
        runBlock({&sixty.header});
        MemoryStream more;
        const bool saved = state->save(plugin, &more.out);
        runBlock({&forty.header});
        reactivate(); // 40 voices, and no restart asked for
        restartRequests = 0;
        const bool loaded = state->load(plugin, &more.in);
        double voices = 0.0;
        params->get_value(plugin, idOfIndex(paramIndex(GlobalParam::Voices)), &voices);
        check(saved && loaded && voices == 60.0 && restartRequests == 1,
              "loading a state with a voice limit past the allocated voices requests a restart");
        runBlock({&forty.header}); // back to 40 for the rest of the tests
        reactivate();

        // Latency: the voices' decimator's at 2x, a couple of samples, and with a shaper effect (which runs at twice
        // the rate) in the line about 5 more. A state that moves it, loaded while active, asks for a restart, whose
        // activate tells the host (its latency extension's changed()) and reports the new one.
        const auto *latency = static_cast<const clap_plugin_latency_t *>(plugin->get_extension(plugin, CLAP_EXT_LATENCY));
        MemoryStream kept;
        const bool keptSaved = state->save(plugin, &kept.out);
        const auto typesKept = fxTypes;
        std::vector<std::pair<int, double>> none;
        for (int slot = 0; slot < kFxSlots; ++slot)
            none.push_back({paramIndex(slot, FxParam::Type), static_cast<double>(FxType::None)});
        setParams(none);
        reactivate();
        const uint32_t plain = latency ? latency->get(plugin) : 0;
        setParams({{paramIndex(0, FxParam::Type), static_cast<double>(FxType::Shaper)}});
        MemoryStream shaped;
        const bool shapedSaved = state->save(plugin, &shaped.out);
        setParams(none);
        reactivate();
        restartRequests = 0;
        latencyChanges = 0;
        const bool shapedLoaded = state->load(plugin, &shaped.in);
        const int asked = restartRequests;
        reactivate();
        const uint32_t withShaper = latency ? latency->get(plugin) : 0;
        std::printf("      latency: %u samples, with a shaper effect %u; restarts asked for %d, host told %d times\n",
                    plain, withShaper, asked, latencyChanges);
        check(latency && keptSaved && shapedSaved && shapedLoaded && plain >= 1 && plain <= 4 &&
                  withShaper >= plain + 4 && withShaper <= plain + 6 && asked == 1 && latencyChanges == 1,
              "the latency is the voices' and an oversampled effect's, and a state that moves it restarts the plugin, "
              "telling the host");

        // A note held as a shaper effect goes into the line (a state holding one loaded) holds the restart its latency
        // takes off until its key is let go: a key let go while the plugin is inactive would reach no voice. Asked for
        // then, from the main-thread callback, the restart keeps the voices: the note plays on through it in its
        // release, with no new attack (a slow one, which would start it from silence again), and its NOTE_END comes
        // once. A key held as the restart comes ends its note, reported; as does an activate the plugin didn't ask for.
        {
            setParams(none);
            setParams({{paramIndex(0, OpParam::Attack), normFromEnvTime(0.3)}, {paramIndex(0, OpParam::Sustain), 0.5},
                       {paramIndex(0, OpParam::Release), normFromEnvTime(1.0)}});
            reactivate(); // at the latency without a shaper
            const uint32_t unshaped = latency ? latency->get(plugin) : 0;
            MemoryStream unshapedState;
            const bool unshapedSaved = state->save(plugin, &unshapedState.out);
            setParams({{paramIndex(0, FxParam::Type), static_cast<double>(FxType::Shaper)}});
            MemoryStream shaperState;
            const bool shaperSaved = state->save(plugin, &shaperState.out);
            setParams(none);
            out.noteEnds.clear();
            const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 900, 57);
            const clap_event_note_t off = noteEvent(CLAP_EVENT_NOTE_OFF, 900, 57);
            const float attackStart = runBlock({&on.header});
            runBlocks(blocksPerSecond * 3 / 2); // past the attack and the decay, at the sustain
            restartRequests = 0;
            const bool shaperLoaded = state->load(plugin, &shaperState.in);
            runBlocks(blocksPerSecond / 4); // the shaper fades in
            plugin->on_main_thread(plugin);
            const int whileHeld = restartRequests;
            const float sustained = runBlocks(blocksPerSecond / 10);
            runBlock({&off.header});
            plugin->on_main_thread(plugin); // the callback the audio thread asked for as the key came up
            const int letGo = restartRequests;
            runBlocks(blocksPerSecond / 10);
            const float before = runBlock();
            reactivate(); // as the host restarts it
            const float firstAfter = runBlock();
            const uint32_t shapedLatency = latency ? latency->get(plugin) : 0;
            const bool playedOn = out.noteEnds.empty();
            for (uint32_t b = 0; b < 3 * blocksPerSecond && out.noteEnds.empty(); ++b)
                runBlock();
            runBlocks(blocksPerSecond); // the shaper's DC blocker settling (see Effects)
            const float released = runBlock();
            const bool endedOnce = out.noteEnds.size() == 1 && out.noteEnds[0].note_id == 900;
            std::printf("      a note let go of before the restart a shaper effect asks for: restarts asked for while "
                        "held %d, let go %d; %.4f at its sustain, %.4f before the restart, %.4f in its first block "
                        "after (the attack's first block %.4f); latency %u, then %u\n",
                        whileHeld, letGo, sustained, before, firstAfter, attackStart, unshaped, shapedLatency);
            check(shaperSaved && shaperLoaded && whileHeld == 0 && letGo == 1 && shapedLatency > unshaped && playedOn &&
                      sustained > 0.01f && attackStart < 0.2f * sustained && before > 0.01f &&
                      firstAfter > 0.8f * before && firstAfter < 1.1f * before && endedOnce && released < 1e-4f,
                  "a restart for the latency waits for the keys held to come up, and the note then plays on through "
                  "it in its release, with no new attack, and ends once");

            // The latency back without the shaper, asked for with no key down; a key struck before the host restarts
            // ends its note at the restart, reported.
            out.noteEnds.clear();
            restartRequests = 0;
            const bool unshapedLoaded = state->load(plugin, &unshapedState.in);
            const int askedUp = restartRequests;
            const clap_event_note_t struck = noteEvent(CLAP_EVENT_NOTE_ON, 902, 57);
            runBlock({&struck.header});
            runBlocks(blocksPerSecond / 2);
            reactivate();
            const float cutStruck = runBlock();
            const bool struckReported = out.noteEnds.size() == 1 && out.noteEnds[0].note_id == 902;
            runBlocks(blocksPerSecond / 4);
            check(unshapedSaved && unshapedLoaded && askedUp == 1 && cutStruck == 0.0f && struckReported &&
                      out.noteEnds.size() == 1 && latency && latency->get(plugin) == unshaped,
                  "a key held as the restart asked for comes ends its note, reporting its end once");

            out.noteEnds.clear();
            const clap_event_note_t again = noteEvent(CLAP_EVENT_NOTE_ON, 901, 57);
            runBlock({&again.header});
            runBlocks(blocksPerSecond / 2);
            reactivate(); // which the plugin didn't ask for
            const float cut = runBlock();
            const bool reported = out.noteEnds.size() == 1 && out.noteEnds[0].note_id == 901;
            runBlocks(blocksPerSecond / 4);
            check(cut == 0.0f && reported && out.noteEnds.size() == 1,
                  "an activate the plugin didn't ask for ends the notes, reporting each one's end once");
        }

        state->load(plugin, &kept.in); // as the tests before left it
        fxTypes = typesKept;
        reactivate();
    }

    // CPU: 16 voices with all six operators routed into one another.
    std::vector<clap_event_param_value_t> routing;
    for (int from = 0; from < kOps; ++from) {
        routing.push_back(paramEvent(paramIndex(from, OpParam::Enabled), 1.0));
        routing.push_back(paramEvent(paramIndex(from, OpParam::Out), 0.3));
        if (from + 1 < kOps)
            routing.push_back(paramEvent(matrixIndex(from + 1, from), 0.3));
    }
    std::vector<const clap_event_header_t *> loadEvents;
    for (const clap_event_param_value_t &ev : routing)
        loadEvents.push_back(&ev.header);
    for (int i = 0; i < 16; ++i)
        loadEvents.push_back(&burst[i].header);
    runBlock(loadEvents);
    const auto start = std::chrono::steady_clock::now();
    const float loadPeak = runBlocks(blocksPerSecond);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::printf("      16 voices x 6 operators: 1 s of audio in %.1f ms (%.1f %% of one core)\n", ms, ms / 10.0);
    check(std::isfinite(loadPeak), "full polyphony stays finite");
    runBlock({&chokeAll.header});

    // The same 16 voices with every operator at 8 unison copies.
    std::vector<clap_event_param_value_t> unison8;
    for (int op = 0; op < kOps; ++op) {
        unison8.push_back(paramEvent(paramIndex(op, OpParam::Unison), 8.0));
        unison8.push_back(paramEvent(paramIndex(op, OpParam::UnisonSpread), 1.0));
    }
    std::vector<const clap_event_header_t *> unisonEvents;
    for (const clap_event_param_value_t &ev : unison8)
        unisonEvents.push_back(&ev.header);
    for (int i = 0; i < 16; ++i)
        unisonEvents.push_back(&burst[i].header);
    runBlock(unisonEvents);
    const auto unisonStart = std::chrono::steady_clock::now();
    const float unisonPeak = runBlocks(blocksPerSecond);
    const double unisonMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - unisonStart).count();
    std::printf("      16 voices x 6 operators x 8 unison: 1 s of audio in %.1f ms (%.1f %% of one core)\n", unisonMs,
                unisonMs / 10.0);
    check(std::isfinite(unisonPeak), "full unison stays finite");

    // The same, with every operator's Ratio moved on every block (what a fast LFO on it asks of the voices).
    auto timeModulated = [&](const char *what) {
        double ms = 0.0;
        float peak = 0.0f;
        const auto began = std::chrono::steady_clock::now();
        for (int b = 0; b < blocksPerSecond; ++b) {
            std::vector<clap_event_param_mod_t> mods;
            for (int op = 0; op < kOps; ++op)
                mods.push_back(paramModEvent(paramIndex(op, OpParam::Ratio), -1, 0.2 + 0.2 * std::sin(b * 0.37 + op)));
            std::vector<const clap_event_header_t *> evs;
            for (const auto &m : mods)
                evs.push_back(&m.header);
            peak = std::max(peak, runBlock(evs));
        }
        ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
        std::printf("      %s, Ratio modulated every block: 1 s of audio in %.1f ms (%.1f %% of one core)\n", what, ms,
                    ms / 10.0);
        check(std::isfinite(peak), "modulated Ratio stays finite");
    };
    timeModulated("16 voices x 6 operators x 8 unison");
    runBlock({&chokeAll.header});
    {
        std::vector<clap_event_param_value_t> one;
        for (int op = 0; op < kOps; ++op)
            one.push_back(paramEvent(paramIndex(op, OpParam::Unison), 1.0));
        std::vector<const clap_event_header_t *> oneEvents;
        for (const auto &ev : one)
            oneEvents.push_back(&ev.header);
        for (int i = 0; i < 16; ++i)
            oneEvents.push_back(&burst[i].header);
        runBlock(oneEvents);
        timeModulated("16 voices x 6 operators");
    }
    runBlock({&chokeAll.header});

    plugin->stop_processing(plugin);
    plugin->deactivate(plugin);

    // --- Editor: embed it in a (hidden) host window, paint, drag the Volume knob, close.
    const int volume = paramIndex(GlobalParam::Volume);
    const auto *gui = static_cast<const clap_plugin_gui_t *>(plugin->get_extension(plugin, CLAP_EXT_GUI));
    check(gui && gui->is_api_supported(plugin, CLAP_WINDOW_API_WIN32, false) &&
              !gui->is_api_supported(plugin, CLAP_WINDOW_API_WIN32, true),
          "gui extension offers an embedded Win32 editor");
    if (gui) {
        HWND parent = CreateWindowExW(0, L"STATIC", L"host", WS_OVERLAPPEDWINDOW, 0, 0, 1000, 700, nullptr, nullptr,
                                      nullptr, nullptr);
        uint32_t width = 0, height = 0;
        bool opened = gui->create(plugin, CLAP_WINDOW_API_WIN32, false) && gui->get_size(plugin, &width, &height) &&
                      width > 0 && height > 0;
        clap_window_t window{};
        window.api = CLAP_WINDOW_API_WIN32;
        window.win32 = parent;
        opened = opened && gui->set_parent(plugin, &window) && gui->show(plugin);
        check(opened, "editor opens inside a host window");
        RECT workArea{};
        const bool haveWorkArea = SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0) != FALSE;
        const uint32_t workWidth = static_cast<uint32_t>(workArea.right - workArea.left);
        const uint32_t workHeight = static_cast<uint32_t>(workArea.bottom - workArea.top);
        std::printf("      editor opens %u x %u in a %u x %u work area\n", width, height, workWidth, workHeight);
        check(haveWorkArea && width <= workWidth && height <= workHeight,
              "a new editor opens within the screen's work area");

        // A window dragged by its side, its height as it was: the view is 1200 x 1002, so three quarters of that, rounded.
        uint32_t adjustedWidth = 900, adjustedHeight = height;
        gui->adjust_size(plugin, &adjustedWidth, &adjustedHeight);
        check(adjustedWidth == 900 && adjustedHeight == 752 && gui->set_size(plugin, adjustedWidth, adjustedHeight),
              "resizing keeps the aspect ratio");
        // Dragged by its top or bottom edge, its width as it was: the width follows the height, up and down.
        uint32_t tallerWidth = 900, tallerHeight = 1002;
        gui->adjust_size(plugin, &tallerWidth, &tallerHeight);
        uint32_t shorterWidth = 900, shorterHeight = 501;
        gui->adjust_size(plugin, &shorterWidth, &shorterHeight);
        // Dragged slowly, a pixel at a time.
        uint32_t pixelUpWidth = 900, pixelUpHeight = 753, pixelDownWidth = 900, pixelDownHeight = 751;
        gui->adjust_size(plugin, &pixelUpWidth, &pixelUpHeight);
        gui->adjust_size(plugin, &pixelDownWidth, &pixelDownHeight);
        std::printf("      height dragged: 900 x 1002 adjusted to %u x %u, 900 x 501 to %u x %u, 900 x 753 to %u x %u, "
                    "900 x 751 to %u x %u\n",
                    tallerWidth, tallerHeight, shorterWidth, shorterHeight, pixelUpWidth, pixelUpHeight,
                    pixelDownWidth, pixelDownHeight);
        check(tallerWidth == 1200 && tallerHeight == 1002 && shorterWidth == 600 && shorterHeight == 501,
              "a window dragged by its top or bottom edge resizes, the width following the height");
        check(pixelUpWidth > 900 && pixelUpHeight == 753 && pixelDownWidth < 900 && pixelDownHeight == 751,
              "a window's top or bottom edge dragged a pixel resizes it a pixel");

        // At 900 px wide the view is drawn at 0.75 scale; the Volume knob sits at (201, 64) in view units.
        HWND editor = GetWindow(parent, GW_CHILD);

        // A preset loaded from the editor (the preset bar's next arrow, at (807, 18) in view units): the host reads
        // the values again and marks the project changed, hearing no edit of any param, which it would record as
        // automation and in its undo.
        MemoryStream beforePreset; // the patch put back after, for the checks that follow
        state->save(plugin, &beforePreset.out);
        valueRescans = 0;
        dirtyMarks = 0;
        out.paramEventTypes.clear();
        if (editor) {
            SendMessageW(editor, WM_PAINT, 0, 0);
            pumpMessages(100);
            SendMessageW(editor, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(605, 14));
            SendMessageW(editor, WM_LBUTTONUP, 0, MAKELPARAM(605, 14));
            pumpMessages(100);
        }
        in.events.clear();
        params->flush(plugin, &in.list, &out.list);
        std::printf("      preset load: %d values rescans, %d dirty marks, %zu param events\n", valueRescans, dirtyMarks,
                    out.paramEventTypes.size());
        check(editor && valueRescans > 0 && dirtyMarks > 0 && out.paramEventTypes.empty(),
              "a preset loaded in the editor has the host read the values again and marks the project changed, with "
              "no param edits");
        check(state->load(plugin, &beforePreset.in), "the patch before the preset loads back");
        if (editor) {
            SendMessageW(editor, WM_PAINT, 0, 0);
            pumpMessages(100);
        }

        // A preset loaded while a note is held ends the note and the effects' tails at once, its end reported in the
        // next block, rather than playing on into the new patch, nor into its effects as they start again (the next
        // preset's drive, delay and reverb); a host's state loaded leaves it playing.
        if (editor && plugin->activate(plugin, kSampleRate, 1, kBlock) && plugin->start_processing(plugin)) {
            const clap_event_note_t heldOn = noteEvent(CLAP_EVENT_NOTE_ON, 70, 60);
            const clap_event_note_t heldOff = noteEvent(CLAP_EVENT_NOTE_OFF, 70, 60);
            out.noteEnds.clear();
            const float playing = std::max(runBlock({&heldOn.header}), runBlocks(blocksPerSecond / 4));
            beforePreset.readPos = 0;
            const bool stateLoaded = state->load(plugin, &beforePreset.in);
            const float onAfterState = runBlocks(4);
            const bool stateKept = out.noteEnds.empty();
            SendMessageW(editor, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(605, 14));
            SendMessageW(editor, WM_LBUTTONUP, 0, MAKELPARAM(605, 14));
            pumpMessages(100);
            runBlock();
            const bool endedAtOnce = out.noteEnds.size() == 1 && out.noteEnds[0].note_id == 70;
            // The voice fades over 3 ms and the effects over 5; what the DC blocker before them still lets through
            // falls far below hearing within a fifth of a second (see blockerSettle).
            const float fading = runBlocks(4);
            runBlocks(blockerSettle);
            const float after = runBlocks(blocksPerSecond);
            runBlock({&heldOff.header});
            std::printf("      preset loaded under a held note: %.3f before, %.4f in the next 21 ms, %.6f in the "
                        "second after, %zu notes ended (%.3f on after a host's state)\n",
                        playing, fading, after, out.noteEnds.size(), onAfterState);
            check(playing > 0.05f && stateLoaded && stateKept && onAfterState > 0.05f,
                  "a host's state loaded under a held note leaves it playing");
            check(endedAtOnce && fading < 0.5f * playing && after < 1e-4f,
                  "a preset loaded under a held note ends it and the effects' tails");
            out.noteEnds.clear();
            plugin->stop_processing(plugin);
            plugin->deactivate(plugin);
            beforePreset.readPos = 0;
            check(state->load(plugin, &beforePreset.in), "the patch before the preset loads back");
            SendMessageW(editor, WM_PAINT, 0, 0);
            pumpMessages(100);
        }

        double volumeBefore = 0.0, volumeAfter = 0.0;
        params->get_value(plugin, idOfIndex(volume), &volumeBefore);
        out.paramEventTypes.clear();
        if (editor) {
            SendMessageW(editor, WM_PAINT, 0, 0);
            pumpMessages(100);
            SendMessageW(editor, WM_MOUSEMOVE, 0, MAKELPARAM(151, 48));
            SendMessageW(editor, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(151, 48));
            SendMessageW(editor, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(151, 28));
            SendMessageW(editor, WM_LBUTTONUP, 0, MAKELPARAM(151, 28));
            SendMessageW(editor, WM_PAINT, 0, 0);
            pumpMessages(100);
        }
        params->get_value(plugin, idOfIndex(volume), &volumeAfter);
        in.events.clear();
        params->flush(plugin, &in.list, &out.list); // the host collects the editor's edits
        const std::vector<uint16_t> expected = {CLAP_EVENT_PARAM_GESTURE_BEGIN, CLAP_EVENT_PARAM_VALUE,
                                                CLAP_EVENT_PARAM_GESTURE_END};
        check(editor && volumeAfter > volumeBefore + 5.0 && out.paramEventTypes == expected,
              "dragging a knob changes the param and tells the host (begin, value, end)");

        // A host handing back an older value just after (Bitwig, behind a preset loaded meanwhile) is not taken.
        const clap_event_param_value_t stale = paramEvent(volume, volumeBefore);
        in.events = {&stale.header};
        params->flush(plugin, &in.list, &out.list);
        double volumeKept = 0.0;
        params->get_value(plugin, idOfIndex(volume), &volumeKept);
        check(volumeKept == volumeAfter, "a value from the host just after the plugin told it one is not taken");
        in.events.clear();

        // Once that moment has passed, the host's values are taken again: those of the params the patch loaded back
        // above changed too, which the SEQ tab's check switches the sequencer on by (and the checks below).
        Sleep(600);

        // The SEQ tab: the wheel with Ctrl in its message's keys (and this thread's own idea of Ctrl up, as while the
        // host has the keyboard) zooms the roll in about its middle, so a double-click at its left edge puts a note
        // further on than step 0, where it put one before. (Coordinates in view units, scaled by 0.75.)
        if (editor) {
            auto at = [](float x, float y) { return MAKELPARAM(std::lround(x * 0.75f), std::lround(y * 0.75f)); };
            auto doubleClick = [&](LPARAM p) {
                SendMessageW(editor, WM_LBUTTONDOWN, MK_LBUTTON, p);
                SendMessageW(editor, WM_LBUTTONUP, 0, p);
                SendMessageW(editor, WM_LBUTTONDBLCLK, MK_LBUTTON, p);
                SendMessageW(editor, WM_LBUTTONUP, 0, p);
            };
            const int onset = seqNoteIndex(0, 0, SeqNoteParam::Start), length = seqNoteIndex(0, 0, SeqNoteParam::Length);
            auto read = [&](int index) {
                double v = 0.0;
                params->get_value(plugin, idOfIndex(index), &v);
                return v;
            };
            // The view takes no input while the sequencer is off, as it is in a new instance: the host switches it on.
            const int seqEnabled = paramIndex(SeqParam::Enabled);
            const clap_event_param_value_t seqOn = paramEvent(seqEnabled, 1.0);
            in.events = {&seqOn.header};
            params->flush(plugin, &in.list, &out.list);
            in.events.clear();
            SendMessageW(editor, WM_LBUTTONDOWN, MK_LBUTTON, at(308.0f, 116.0f)); // the SEQ tab
            SendMessageW(editor, WM_LBUTTONUP, 0, at(308.0f, 116.0f));
            const LPARAM edge = at(382.0f, 290.0f); // the grid's left edge, on C4's row
            doubleClick(edge);
            const double unzoomed = read(onset);
            const bool put = read(length) > 0.0;
            doubleClick(edge); // taken away again
            POINT middle{std::lround(770.0f * 0.75f), std::lround(300.0f * 0.75f)};
            ClientToScreen(editor, &middle); // the wheel's position comes on the screen
            const bool ctrlUp = GetKeyState(VK_CONTROL) >= 0;
            SendMessageW(editor, WM_MOUSEWHEEL, MAKEWPARAM(MK_CONTROL, 3 * WHEEL_DELTA), MAKELPARAM(middle.x, middle.y));
            doubleClick(edge);
            const double zoomed = read(onset);
            doubleClick(edge);
            SendMessageW(editor, WM_LBUTTONDOWN, MK_LBUTTON, at(64.0f, 116.0f)); // back to ROUTING
            SendMessageW(editor, WM_LBUTTONUP, 0, at(64.0f, 116.0f));
            const clap_event_param_value_t seqOff = paramEvent(seqEnabled, 0.0);
            in.events = {&seqOff.header};
            params->flush(plugin, &in.list, &out.list);
            in.events.clear();
            std::printf("      a note at the roll's left edge: step %.2f, zoomed in by Ctrl+wheel step %.2f\n", unzoomed,
                        zoomed);
            check(put && ctrlUp && unzoomed == 0.0 && zoomed >= 2.0 && read(length) == 0.0,
                  "Ctrl in a wheel message's keys zooms the SEQ view's roll, whatever this thread thinks of Ctrl");
        }

        // A shaper effect dragged along the line leaves it for a moment as its wires change one by one: no restart is
        // asked for, since the latency ends as it was. One taken out of the line does ask for one, once the edit is
        // whole, from the main-thread callback. (Coordinates in view units, scaled by 0.75.)
        if (editor) {
            auto at = [](float x, float y) { return MAKELPARAM(std::lround(x * 0.75f), std::lround(y * 0.75f)); };
            auto click = [&](float x, float y) {
                SendMessageW(editor, WM_MOUSEMOVE, 0, at(x, y));
                SendMessageW(editor, WM_LBUTTONDOWN, MK_LBUTTON, at(x, y));
                SendMessageW(editor, WM_LBUTTONUP, 0, at(x, y));
            };
            auto from = [&](int node) {
                double v = 0.0;
                params->get_value(plugin, idOfIndex(fxInputIndex(node, 0, FxInputField::From)), &v);
                return v;
            };
            MemoryStream fxKept;
            const bool fxSaved = state->save(plugin, &fxKept.out);
            const auto typesKept = fxTypes;
            std::vector<std::pair<int, double>> line;
            for (int slot = 0; slot < kFxSlots; ++slot)
                line.push_back({paramIndex(slot, FxParam::Type),
                                static_cast<double>(slot == 0 ? FxType::Shaper : slot == 1 ? FxType::Delay : FxType::None)});
            setParams(line);
            setParams({{fxInputIndex(0, 0, FxInputField::From), fxPortValue(kFxPortIn)},
                       {fxInputIndex(1, 0, FxInputField::From), fxPortValue(fxSlotPort(0))},
                       {fxInputIndex(kFxOutNode, 0, FxInputField::From), fxPortValue(fxSlotPort(1))}});
            plugin->stop_processing(plugin);
            plugin->deactivate(plugin);
            plugin->activate(plugin, kSampleRate, 1, kBlock);
            plugin->start_processing(plugin);
            plugin->on_main_thread(plugin);
            restartRequests = 0;

            click(240.0f, 116.0f); // the FX tab
            SendMessageW(editor, WM_LBUTTONDOWN, MK_LBUTTON, at(86.0f, 197.0f)); // the shaper's title, past the delay
            SendMessageW(editor, WM_MOUSEMOVE, MK_LBUTTON, at(400.0f, 197.0f));
            SendMessageW(editor, WM_MOUSEMOVE, MK_LBUTTON, at(900.0f, 197.0f));
            SendMessageW(editor, WM_LBUTTONUP, 0, at(900.0f, 197.0f));
            plugin->on_main_thread(plugin);
            const bool moved = from(1) == fxPortValue(kFxPortIn) && from(0) == fxPortValue(fxSlotPort(1)) &&
                               from(kFxOutNode) == fxPortValue(fxSlotPort(0));
            const int askedMoving = restartRequests;

            click(1020.0f, 18.0f); // undo: the shaper first again
            plugin->on_main_thread(plugin);
            const bool undone = from(0) == fxPortValue(kFxPortIn) && from(kFxOutNode) == fxPortValue(fxSlotPort(1));
            const int askedUndoing = restartRequests;

            const float cardWidth = (1168.0f - 30.0f - 16.0f - 5.0f * 22.0f) / 6.0f;
            click(46.0f + cardWidth - 15.0f, 198.0f); // the shaper's x
            const int askedAtOnce = restartRequests;
            plugin->on_main_thread(plugin);
            double typeLeft = -1.0;
            params->get_value(plugin, idOfIndex(paramIndex(0, FxParam::Type)), &typeLeft);
            const int askedRemoving = restartRequests;

            click(64.0f, 116.0f); // back to ROUTING
            std::printf("      restarts asked for: moving a shaper %d, undoing it %d, taking it out %d (at once %d)\n",
                        askedMoving, askedUndoing, askedRemoving, askedAtOnce);
            check(fxSaved && moved && undone && askedMoving == 0 && askedUndoing == 0,
                  "an effect moved along the line asks for no restart while its wires change");
            check(typeLeft == static_cast<double>(FxType::None) && askedAtOnce == 0 && askedRemoving == 1,
                  "an effect taken out of the line asks for a restart once the edit is whole");
            state->load(plugin, &fxKept.in);
            fxTypes = typesKept;
            plugin->stop_processing(plugin);
            plugin->deactivate(plugin);
            plugin->activate(plugin, kSampleRate, 1, kBlock);
            plugin->start_processing(plugin);
            Sleep(600); // the edits' values, told to the host, are taken from it again

            // The Voices knob (at (1058, 64) in view units) dragged up past the voices allocated: no restart while the
            // mouse holds it, however long; let go, one, once it has settled.
            const int voicesIndex = paramIndex(GlobalParam::Voices);
            double voicesBefore = 0.0, voicesAfter = 0.0;
            params->get_value(plugin, idOfIndex(voicesIndex), &voicesBefore);
            restartRequests = 0;
            SendMessageW(editor, WM_MOUSEMOVE, 0, at(1058.0f, 64.0f));
            SendMessageW(editor, WM_LBUTTONDOWN, MK_LBUTTON, at(1058.0f, 64.0f));
            for (float y = 54.0f; y >= 14.0f; y -= 10.0f) {
                SendMessageW(editor, WM_MOUSEMOVE, MK_LBUTTON, at(1058.0f, y));
                tick();
            }
            for (int i = 0; i < 8; ++i) { // held there
                Sleep(100);
                tick();
            }
            const int whileHeld = restartRequests;
            SendMessageW(editor, WM_LBUTTONUP, 0, at(1058.0f, 14.0f));
            tick();
            const int atLetGo = restartRequests;
            settle();
            params->get_value(plugin, idOfIndex(voicesIndex), &voicesAfter);
            std::printf("      voices dragged from %.0f to %.0f: restarts asked for held %d, let go %d, settled %d\n",
                        voicesBefore, voicesAfter, whileHeld, atLetGo, restartRequests);
            check(voicesAfter > voicesBefore && whileHeld == 0 && atLetGo == 0 && restartRequests == 1,
                  "the Voices knob dragged past the voices allocated asks for one restart, once let go and settled");
            const clap_event_param_value_t voicesBack = paramEvent(voicesIndex, voicesBefore);
            runBlock({&voicesBack.header}); // within the voices allocated again: no restart needed
            restartRequests = 0;
        }

        // With nothing sounding, processing sleeps; but not while the editor shows a free LFO running on its own,
        // whose clock and card move on: switched on, the plugin asks the host to process again and keeps it going,
        // and switched back to retrigger, it sleeps. The sources' clocks are put back as they were after.
        {
            std::vector<std::pair<int, double>> clocksWere;
            for (int s = 0; s < kMaxSources; ++s)
                for (const int index : {paramIndex(s, SourceParam::Type), sourceEnabledIndex(s),
                                        paramIndex(s, SourceParam::Free), paramIndex(s, SourceParam::Anchor),
                                        paramIndex(s, SourceParam::OneShot), paramIndex(s, SourceParam::FollowInput),
                                        paramIndex(s, SourceParam::Release)}) {
                    double was = 0.0;
                    params->get_value(plugin, idOfIndex(index), &was);
                    clocksWere.push_back({index, was});
                }
            auto send = [&](const std::vector<std::pair<int, double>> &values) {
                std::vector<clap_event_param_value_t> evs;
                for (const auto &[index, value] : values)
                    evs.push_back(paramEvent(index, value));
                std::vector<const clap_event_header_t *> events;
                for (const clap_event_param_value_t &ev : evs)
                    events.push_back(&ev.header);
                runBlock(events);
            };
            plugin->activate(plugin, kSampleRate, 1, kBlock);
            plugin->start_processing(plugin);
            std::vector<std::pair<int, double>> retrigger;
            for (int s = 0; s < kMaxSources; ++s)
                for (const SourceParam f : {SourceParam::Free, SourceParam::Anchor, SourceParam::OneShot})
                    retrigger.push_back({paramIndex(s, f), 0.0});
            send(retrigger);
            pumpMessages(100); // the editor polls
            runBlocks(4);
            const bool sleptFirst = status == CLAP_PROCESS_SLEEP;
            const int asked = processRequests;
            send({{paramIndex(0, SourceParam::Type), static_cast<double>(SourceType::Lfo)},
                  {sourceEnabledIndex(0), 1.0},
                  {paramIndex(0, SourceParam::Free), 1.0}});
            pumpMessages(100);
            runBlocks(4);
            const bool kept = status == CLAP_PROCESS_CONTINUE && processRequests > asked;
            send({{paramIndex(0, SourceParam::Free), 0.0}});
            pumpMessages(100);
            runBlocks(4);
            const bool sleptAgain = status == CLAP_PROCESS_SLEEP;
            // Nor while a Follower on the Master input still falls after the last sound: asleep, it would stand where
            // it was, and the next note start from there. Three seconds after the same note, without one and with one.
            auto afterNote = [&](SourceType type) {
                send({{paramIndex(0, SourceParam::Type), static_cast<double>(type)},
                      {paramIndex(0, SourceParam::FollowInput), static_cast<double>(FollowInput::Master)},
                      {paramIndex(0, SourceParam::Release), normFromEnvTime(2.0)}});
                const clap_event_note_t on = noteEvent(CLAP_EVENT_NOTE_ON, 71, 60);
                const clap_event_note_t off = noteEvent(CLAP_EVENT_NOTE_OFF, 71, 60);
                runBlock({&on.header});
                runBlocks(blocksPerSecond / 4);
                runBlock({&off.header});
                runBlocks(blocksPerSecond * 3);
                return status == CLAP_PROCESS_SLEEP;
            };
            const bool sleptPlain = afterNote(SourceType::None);
            const bool sleptFalling = afterNote(SourceType::Follower);
            runBlocks(blocksPerSecond * 25);
            const bool sleptFallen = status == CLAP_PROCESS_SLEEP;
            send(clocksWere);
            in.events.clear(); // send()'s events are gone
            plugin->stop_processing(plugin);
            plugin->deactivate(plugin);
            check(sleptFirst && kept && sleptAgain,
                  "a free LFO the editor shows with nothing sounding keeps the host processing, and a retrigger one "
                  "lets it sleep");
            check(sleptPlain && !sleptFalling && sleptFallen,
                  "a Follower on the output keeps the host processing until it has fallen");
        }

        // The keyboard strip's toggle asks for a shorter or taller window. The host here applies what it asks for,
        // so the fold can be clicked again, and neither size may run past the screen's work area.
        if (editor) {
            auto toggleKeys = [&] {
                uint32_t width = 0, height = 0;
                gui->get_size(plugin, &width, &height);
                const float scale = static_cast<float>(width) / 1200.0f;
                const LPARAM at = MAKELPARAM(std::lround(74.0f * scale), std::lround(815.0f * scale));
                SendMessageW(editor, WM_MOUSEMOVE, 0, at);
                SendMessageW(editor, WM_LBUTTONDOWN, MK_LBUTTON, at);
                SendMessageW(editor, WM_LBUTTONUP, 0, at);
            };
            resizeRequests.clear();
            toggleKeys();
            if (!resizeRequests.empty())
                gui->set_size(plugin, resizeRequests.back().first, resizeRequests.back().second);
            toggleKeys();
            if (!resizeRequests.empty())
                gui->set_size(plugin, resizeRequests.back().first, resizeRequests.back().second);
            const bool within = std::all_of(resizeRequests.begin(), resizeRequests.end(), [&](const auto &size) {
                return size.first <= workWidth && size.second <= workHeight;
            });
            for (const auto &[w, h] : resizeRequests)
                std::printf("      keyboard fold resize: %u x %u\n", w, h);
            check(haveWorkArea && resizeRequests.size() == 2 && within,
                  "folding the keyboard asks for sizes within the screen's work area");

            // A host that keeps its window at other proportions than the editor's (maximized, the editor drawn in its
            // middle) keeps it so through layout edits: a state loaded with the keyboard as it was asks for no size,
            // and the fold asks for the size at the width the editor is drawn at, not one from the window's width,
            // which would be far taller (held to the screen, a window as large as it).
            uint32_t shownWidth = 0, shownHeight = 0;
            gui->get_size(plugin, &shownWidth, &shownHeight);
            const uint32_t widened = shownWidth * 3 / 2;
            SetWindowPos(editor, nullptr, 0, 0, static_cast<int>(widened), static_cast<int>(shownHeight),
                         SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
            resizeRequests.clear();
            MemoryStream layoutKept;
            const bool layoutLoaded = state->save(plugin, &layoutKept.out) && state->load(plugin, &layoutKept.in);
            const bool stateAskedNothing = resizeRequests.empty();
            const float scale = static_cast<float>(shownWidth) / 1200.0f;
            const LPARAM at =
                MAKELPARAM(std::lround((widened - shownWidth) * 0.5f + 74.0f * scale), std::lround(815.0f * scale));
            SendMessageW(editor, WM_MOUSEMOVE, 0, at);
            SendMessageW(editor, WM_LBUTTONDOWN, MK_LBUTTON, at);
            SendMessageW(editor, WM_LBUTTONUP, 0, at);
            const auto foldAsked = resizeRequests;
            for (const auto &[w, h] : foldAsked)
                std::printf("      keyboard fold in a %u x %u window: %u x %u\n", widened, shownHeight, w, h);
            if (!foldAsked.empty())
                gui->set_size(plugin, foldAsked.back().first, foldAsked.back().second);
            toggleKeys(); // unfolded again, as the tests after want it
            if (resizeRequests.size() > foldAsked.size())
                gui->set_size(plugin, resizeRequests.back().first, resizeRequests.back().second);
            check(layoutLoaded && stateAskedNothing && foldAsked.size() == 1 &&
                      std::abs(static_cast<int>(foldAsked[0].first) - static_cast<int>(shownWidth)) <= 1 &&
                      foldAsked[0].second < shownHeight,
                  "a window kept wider than the editor stays as it is through a state with the same layout, and the "
                  "keyboard's fold asks for the size at the width the editor is drawn at");
        }

        gui->hide(plugin);
        gui->destroy(plugin);
        DestroyWindow(parent);
        check(!IsWindow(editor), "closing the editor destroys its window");

        // A size chosen with the panels folded can be much larger than the full editor: a new plugin must open it
        // within the screen's work area, not ask the host for a window taller than the screen.
        {
            const double zoomWas = userSettings.zoom;
            userSettings.zoom = 3.0;
            writeUserSettings();
            const clap_plugin_t *zoomed = factory->create_plugin(factory, &kHost, desc->id);
            uint32_t zoomedWidth = 0, zoomedHeight = 0;
            bool got = false;
            if (zoomed) {
                zoomed->init(zoomed);
                const auto *zoomGui =
                    static_cast<const clap_plugin_gui_t *>(zoomed->get_extension(zoomed, CLAP_EXT_GUI));
                const bool created = zoomGui && zoomGui->create(zoomed, CLAP_WINDOW_API_WIN32, false);
                got = created && zoomGui->get_size(zoomed, &zoomedWidth, &zoomedHeight);
                if (created)
                    zoomGui->destroy(zoomed);
                zoomed->destroy(zoomed);
            }
            std::printf("      a new plugin saved at zoom 3 opens %u x %u in a %u x %u work area\n", zoomedWidth,
                        zoomedHeight, workWidth, workHeight);
            check(got && haveWorkArea && zoomedWidth <= workWidth && zoomedHeight <= workHeight,
                  "a new plugin's saved size opens within the screen's work area");
            userSettings.zoom = zoomWas;
            writeUserSettings();
        }

        // An editor sized at the system's DPI, then given a window at another (here one that isn't DPI aware, at
        // 96, as a window on a monitor scaled otherwise is at its own), asks the host for the size at the window's,
        // its zoom kept; at the same DPI, it asks for nothing.
        const DPI_AWARENESS_CONTEXT before = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
        const UINT systemDpi = GetDpiForSystem();
        uint32_t systemWidth = 0, systemHeight = 0;
        bool sized = gui->create(plugin, CLAP_WINDOW_API_WIN32, false) &&
                     gui->get_size(plugin, &systemWidth, &systemHeight);
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE);
        HWND unaware = CreateWindowExW(0, L"STATIC", L"host", WS_OVERLAPPEDWINDOW, 0, 0, 1000, 700, nullptr, nullptr,
                                       nullptr, nullptr);
        resizeRequests.clear();
        clap_window_t other{};
        other.api = CLAP_WINDOW_API_WIN32;
        other.win32 = unaware;
        sized = sized && gui->set_parent(plugin, &other);
        const UINT windowDpi = GetDpiForWindow(GetWindow(unaware, GW_CHILD));
        const uint32_t atWindowDpi = static_cast<uint32_t>(std::lround(systemWidth * 96.0 / systemDpi));
        std::printf("      editor at %u DPI: %u px wide; its window at %u DPI: asked for %s\n", systemDpi, systemWidth,
                    windowDpi,
                    resizeRequests.empty() ? "nothing"
                                           : (std::to_string(resizeRequests.back().first) + " x " +
                                              std::to_string(resizeRequests.back().second) + " px")
                                                 .c_str());
        check(sized && (systemDpi == windowDpi ? resizeRequests.empty()
                                                : !resizeRequests.empty() &&
                                                      std::abs(static_cast<int>(resizeRequests.back().first) -
                                                               static_cast<int>(atWindowDpi)) <= 1),
              "an editor given a window at another DPI asks the host for the size at it, its zoom kept");
        gui->destroy(plugin);
        DestroyWindow(unaware);
        SetThreadDpiAwarenessContext(before);
    }

    // --- Two editors in one host window, as a host showing several plugins in one has them: the first asks whether to
    // load a preset over its edits, and Enter pressed anywhere else leaves the question open.
    {
        const HWND window = CreateWindowExW(0, L"STATIC", L"host", WS_OVERLAPPEDWINDOW, 0, 0, 1900, 800, nullptr, nullptr,
                                            nullptr, nullptr);
        struct Shown {
            const clap_plugin_t *instance;
            const clap_plugin_gui_t *view;
            HWND hwnd;
        };
        auto open = [&](int x) {
            const HWND holder = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, x, 0, 900, 760, window, nullptr,
                                                nullptr, nullptr);
            const clap_plugin_t *instance = factory->create_plugin(factory, &kHost, desc->id);
            instance->init(instance);
            const auto *view = static_cast<const clap_plugin_gui_t *>(instance->get_extension(instance, CLAP_EXT_GUI));
            clap_window_t parent{};
            parent.api = CLAP_WINDOW_API_WIN32;
            parent.win32 = holder;
            view->create(instance, CLAP_WINDOW_API_WIN32, false);
            view->set_parent(instance, &parent);
            view->set_size(instance, 900, 752);
            view->show(instance);
            const HWND hwnd = GetWindow(holder, GW_CHILD);
            SendMessageW(hwnd, WM_PAINT, 0, 0);
            pumpMessages(100);
            return Shown{instance, view, hwnd};
        };
        auto enter = [](HWND to) {
            PostMessageW(to, WM_KEYDOWN, VK_RETURN, 1);
            PostMessageW(to, WM_KEYUP, VK_RETURN, static_cast<LPARAM>(0xC0000001));
            pumpMessages(150);
        };
        const Shown a = open(0), b = open(950);
        SendMessageW(a.hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(151, 48)); // the Volume knob dragged: the patch has changed
        SendMessageW(a.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(151, 48));
        SendMessageW(a.hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(151, 28));
        SendMessageW(a.hwnd, WM_LBUTTONUP, 0, MAKELPARAM(151, 28));
        SendMessageW(a.hwnd, WM_PAINT, 0, 0);
        pumpMessages(100);
        SendMessageW(a.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(605, 14)); // the preset bar's next arrow
        SendMessageW(a.hwnd, WM_LBUTTONUP, 0, MAKELPARAM(605, 14));
        SendMessageW(a.hwnd, WM_PAINT, 0, 0);
        pumpMessages(100);
        valueRescans = 0;
        enter(b.hwnd);
        check(valueRescans == 0, "Enter in one editor doesn't answer a question open in another in the same window");
        enter(window);
        check(valueRescans == 0, "nor does Enter in the host's window, the mouse elsewhere");
        enter(a.hwnd);
        check(valueRescans > 0, "Enter in the editor asking answers it");
        for (const Shown &shown : {a, b}) {
            shown.view->destroy(shown.instance);
            shown.instance->destroy(shown.instance);
        }
        DestroyWindow(window);
    }

    // --- State: save, change a param through flush(), load, expect the saved value back.
    MemoryStream saved;
    check(state->save(plugin, &saved.out), "save state");

    const clap_id volumeId = idOfIndex(volume);
    double before = 0.0, changed = 0.0, restored = 0.0;
    params->get_value(plugin, volumeId, &before);
    const clap_event_param_value_t loud = paramEvent(volume, 6.0);
    in.events = {&loud.header};
    params->flush(plugin, &in.list, &out.list);
    params->get_value(plugin, volumeId, &changed);
    check(changed == 6.0 && changed != before, "flush() applies a param change");

    check(state->load(plugin, &saved.in), "load state");
    params->get_value(plugin, volumeId, &restored);
    check(restored == before, "load restores the saved value");

    MemoryStream garbage;
    garbage.data = {1, 2, 3, 4, 5, 6, 7};
    check(!state->load(plugin, &garbage.in), "load rejects a foreign blob");

    // A macro given a name in the editor names its params hosts are given by it in place of its number, the host told
    // to read their info again (once it is done loading); a state without it names them by their number again.
    {
        // The info rescans the state's load asks for, once the host has run its main-thread callback (-1 for a state
        // refused or a rescan while it loads).
        auto loadNaming = [&](const std::string &name) {
            auto values = std::make_unique<ParamValues>();
            for (int i = 0; i < kParamCount; ++i)
                (*values)[i] = paramTable()[i].def;
            gui::UiLayout layout;
            layout.macroNames[0] = name;
            MemoryStream named;
            writePatch(&named.out, *values, layout);
            infoRescans = 0;
            const bool loaded = state->load(plugin, &named.in);
            const bool early = infoRescans == 0;
            plugin->on_main_thread(plugin); // the host would, after the plugin asked for it
            return loaded && early ? infoRescans : -1;
        };
        auto nameOf = [&](int index) {
            for (uint32_t i = 0; i < params->count(plugin); ++i) {
                clap_param_info_t info{};
                if (params->get_info(plugin, i, &info) && info.id == idOfIndex(index))
                    return std::string(info.name);
            }
            return std::string();
        };
        const int knob = paramIndex(0, MacroParam::Value), depth = slotAmountIndex(kMaxSources, 2);
        const std::string number = trf(Str::ParamMacro, {"1"}), slot = " " + trf(Str::ParamAmount, {"3"});
        const bool named = loadNaming("Bite") == 1;
        const std::string knobNamed = nameOf(knob), depthNamed = nameOf(depth);
        const std::string otherNamed = nameOf(paramIndex(1, MacroParam::Value));
        const bool same = loadNaming("Bite") == 0; // nothing to tell
        const bool unnamed = loadNaming("") == 1;
        std::printf("      named: \"%s\", \"%s\"; then \"%s\", \"%s\"\n", knobNamed.c_str(), depthNamed.c_str(),
                    nameOf(knob).c_str(), nameOf(depth).c_str());
        check(named && knobNamed == "Bite" && depthNamed == "Bite" + slot &&
                  otherNamed == trf(Str::ParamMacro, {"2"}) && same && unnamed && nameOf(knob) == number &&
                  nameOf(depth) == number + slot,
              "a named macro names its params by its name (an info rescan, once a name changes), and by its number "
              "once unnamed");
        saved.readPos = 0;
        state->load(plugin, &saved.in); // as the tests before left it
        plugin->on_main_thread(plugin);
    }

    // A patch with a delay and a shaper in the first two slots, as a host hands it
    // back: (id, value) pairs, in any order and not necessarily all of them.
    {
        MemoryStream patch;
        auto put = [&](const void *data, size_t size) {
            const auto *bytes = static_cast<const uint8_t *>(data);
            patch.data.insert(patch.data.end(), bytes, bytes + size);
        };
        const std::pair<int, double> fields[] = {
            {paramIndex(1, FxParam::ShaperDrive), 24.0},
            {paramIndex(1, FxParam::Type), static_cast<double>(FxType::Shaper)},
            {paramIndex(0, FxParam::Type), static_cast<double>(FxType::Delay)},
            {paramIndex(0, FxParam::DelayTimeR), normFromTime(0.25)},
            {paramIndex(9, SourceParam::Type), static_cast<double>(SourceType::Env)},
            {paramIndex(2, SourceParam::Type), static_cast<double>(SourceType::Lfo)},
            {paramIndex(2, SourceParam::Rate), normFromRate(5.0)},
        };
        const uint32_t header[] = {0x38454C43, 1, static_cast<uint32_t>(std::size(fields))};
        put(header, sizeof(header));
        for (const auto &[index, value] : fields) {
            const uint32_t id = idOfIndex(index);
            put(&id, sizeof(id));
            put(&value, sizeof(value));
        }
        auto get = [&](int index) {
            double value = 0.0;
            params->get_value(plugin, idOfIndex(index), &value);
            return value;
        };
        const bool loaded = state->load(plugin, &patch.in);
        plugin->on_main_thread(plugin); // the host would, after the plugin asked for it
        check(loaded && get(paramIndex(0, FxParam::Type)) == static_cast<double>(FxType::Delay) &&
                  std::abs(get(paramIndex(0, FxParam::DelayTimeR)) - normFromTime(0.25)) < 1e-9 &&
                  get(paramIndex(1, FxParam::Type)) == static_cast<double>(FxType::Shaper) &&
                  get(paramIndex(1, FxParam::ShaperDrive)) == 24.0 &&
                  get(paramIndex(2, FxParam::Type)) == static_cast<double>(FxType::None) &&
                  get(paramIndex(2, SourceParam::Type)) == static_cast<double>(SourceType::Lfo) &&
                  std::abs(get(paramIndex(2, SourceParam::Rate)) - normFromRate(5.0)) < 1e-9 &&
                  get(paramIndex(9, SourceParam::Type)) == static_cast<double>(SourceType::Env) &&
                  get(paramIndex(0, SourceParam::Type)) == static_cast<double>(SourceType::None),
              "a patch loads its effect slots and sources; params it leaves out keep their defaults");

        MemoryStream newer;
        newer.data = patch.data;
        newer.data[4] = static_cast<uint8_t>(saved.data[4] + 1); // a state version from the future: one past the plugin's
        check(!state->load(plugin, &newer.in), "load rejects a newer state version");

        // Hosts aren't given the effects' fields, whatever a slot holds, nor the sources' own, and so no effect has
        // a remote control page.
        auto listed = [&](int index) {
            clap_param_info_t info{};
            return paramInfo(plugin, params, index, &info);
        };
        auto hidden = [&](int index) {
            clap_param_info_t info{};
            return !paramInfo(plugin, params, index, &info) || (info.flags & CLAP_PARAM_IS_HIDDEN) != 0;
        };
        check(!listed(paramIndex(0, FxParam::DelayFeedback)) && !listed(paramIndex(0, FxParam::Type)) &&
                  !listed(paramIndex(1, FxParam::ShaperDrive)) && !listed(paramIndex(2, SourceParam::Rate)) &&
                  !listed(paramIndex(9, SourceParam::Attack)) && !listed(paramIndex(0, SourceParam::Type)),
              "hosts aren't given the effects' fields or the sources' own");
        uint32_t fxPages = 0;
        for (uint32_t i = 0; i < remote->count(plugin); ++i) {
            clap_remote_controls_page_t page;
            remote->get(plugin, i, &page);
            fxPages += std::strcmp(page.section_name, tr(Str::ModuleFx)) == 0;
        }
        check(fxPages == 0, "no effect gets a remote control page");

        // A source's slot depths are, and each source gets a page of them, named by type in the order they show.
        std::vector<std::string> sourcePages;
        for (uint32_t i = 0; i < remote->count(plugin); ++i) {
            clap_remote_controls_page_t page;
            remote->get(plugin, i, &page);
            if (std::strcmp(page.section_name, tr(Str::ModuleModulation)) == 0)
                sourcePages.push_back(page.page_name);
        }
        check(!hidden(slotAmountIndex(9, 0)) && !hidden(slotAmountIndex(2, kSlots - 1)) &&
                  sourcePages == std::vector<std::string>{trf(Str::SourceNameLfo, {"1"}), trf(Str::SourceNameEnv, {"1"})},
              "a source's slot depths are given to hosts, and each source gets a remote control page");
    }

    // Volume gives back the 12 dB the voices go into the effects with since version 2: a version 1 state's Volume
    // loads 12 dB lower, so it sounds as loud as it did, and a version 2 state's as it is.
    {
        auto volumeFrom = [&](uint32_t version, double stored) {
            MemoryStream old;
            const uint32_t header[] = {0x38454C43, version, 1};
            const uint32_t id = idOfIndex(volume);
            const auto *parts = reinterpret_cast<const uint8_t *>(header);
            old.data.assign(parts, parts + sizeof(header));
            old.data.insert(old.data.end(), reinterpret_cast<const uint8_t *>(&id),
                            reinterpret_cast<const uint8_t *>(&id) + sizeof(id));
            old.data.insert(old.data.end(), reinterpret_cast<const uint8_t *>(&stored),
                            reinterpret_cast<const uint8_t *>(&stored) + sizeof(stored));
            const bool loaded = state->load(plugin, &old.in);
            plugin->on_main_thread(plugin);
            double value = 99.0;
            if (loaded)
                params->get_value(plugin, idOfIndex(volume), &value);
            return value;
        };
        const double fromOne = volumeFrom(1, 0.0), fromOneLow = volumeFrom(1, -55.0), fromTwo = volumeFrom(2, 0.0);
        std::printf("      Volume 0 dB from a version 1 state: %+.1f dB, -55 dB: %+.1f dB; 0 dB from version 2: %+.1f dB\n",
                    fromOne, fromOneLow, fromTwo);
        check(fromOne == -12.0 && fromOneLow == -60.0 && fromTwo == 0.0,
              "a version 1 state's Volume loads 12 dB lower, held at the bottom of its range");
    }

    // Legato acts in poly too since version 3: an earlier state with Legato on (as it was to begin with) loads it
    // off in poly, where it did nothing, and keeps it in mono.
    {
        auto legatoFrom = [&](uint32_t version, double mono) {
            MemoryStream old;
            const uint32_t header[] = {0x38454C43, version, 2};
            old.data.assign(reinterpret_cast<const uint8_t *>(header),
                            reinterpret_cast<const uint8_t *>(header) + sizeof(header));
            for (auto [index, stored] : {std::pair{paramIndex(GlobalParam::Mono), mono},
                                         std::pair{paramIndex(GlobalParam::Legato), 1.0}}) {
                const uint32_t id = idOfIndex(index);
                old.data.insert(old.data.end(), reinterpret_cast<const uint8_t *>(&id),
                                reinterpret_cast<const uint8_t *>(&id) + sizeof(id));
                old.data.insert(old.data.end(), reinterpret_cast<const uint8_t *>(&stored),
                                reinterpret_cast<const uint8_t *>(&stored) + sizeof(stored));
            }
            const bool loaded = state->load(plugin, &old.in);
            plugin->on_main_thread(plugin);
            double value = 99.0;
            if (loaded)
                params->get_value(plugin, idOfIndex(paramIndex(GlobalParam::Legato)), &value);
            return value;
        };
        check(legatoFrom(2, 0.0) == 0.0 && legatoFrom(2, 1.0) == 1.0 && legatoFrom(3, 0.0) == 1.0,
              "an earlier state's Legato loads off in poly and as it was in mono");
    }

    // An envelope's attack, decay and release go on below 1 ms to 0 ms since version 4, below norm 0, which stays
    // 1 ms: typed, 0 is 0 ms and 0.1 ms, 0.5 ms and 1 ms are as typed. A stored 0 loads as 1 ms whatever the version,
    // operators' and mod envelopes' alike, while a depth on an operator's attack from an earlier state loads smaller
    // by as much as the range grew, swinging it as far as before; a version 4 state's as it is.
    {
        const int times[] = {paramIndex(0, OpParam::Attack), paramIndex(0, OpParam::Decay),
                             paramIndex(0, OpParam::Release), paramIndex(0, SourceParam::Attack),
                             paramIndex(0, SourceParam::Decay), paramIndex(0, SourceParam::Release)};
        const int attack = times[0], depth = slotAmountIndex(1, 0);
        std::string typed;
        for (const char *text : {"0", "0.1", "0.5", "1", "300"}) {
            double value = -1.0;
            char shown[64] = {};
            if (params->text_to_value(plugin, idOfIndex(attack), text, &value))
                params->value_to_text(plugin, idOfIndex(attack), value, shown, sizeof(shown));
            typed += typed.empty() ? shown : std::string(", ") + shown;
        }
        auto loadFrom = [&](uint32_t version, double &depthLoaded) {
            std::vector<std::pair<int, double>> stored;
            for (const int index : times)
                stored.push_back({index, 0.0});
            stored.push_back({slotTargetIndex(1, 0), slotTargetValue(attack)});
            stored.push_back({depth, 0.5});
            MemoryStream old;
            const uint32_t header[] = {0x38454C43, version, static_cast<uint32_t>(stored.size())};
            old.data.assign(reinterpret_cast<const uint8_t *>(header),
                            reinterpret_cast<const uint8_t *>(header) + sizeof(header));
            for (const auto &[index, value] : stored) {
                const uint32_t id = idOfIndex(index);
                old.data.insert(old.data.end(), reinterpret_cast<const uint8_t *>(&id),
                                reinterpret_cast<const uint8_t *>(&id) + sizeof(id));
                old.data.insert(old.data.end(), reinterpret_cast<const uint8_t *>(&value),
                                reinterpret_cast<const uint8_t *>(&value) + sizeof(value));
            }
            const bool loaded = state->load(plugin, &old.in);
            plugin->on_main_thread(plugin);
            std::string shown;
            for (const int index : times) {
                double value = -1.0;
                char text[64] = {};
                if (loaded && params->get_value(plugin, idOfIndex(index), &value))
                    params->value_to_text(plugin, idOfIndex(index), value, text, sizeof(text));
                shown += shown.empty() ? text : std::string(", ") + text;
            }
            depthLoaded = -1.0;
            if (loaded)
                params->get_value(plugin, idOfIndex(depth), &depthLoaded);
            return shown;
        };
        double depthThree = -1.0, depthFour = -1.0;
        const std::string fromThree = loadFrom(3, depthThree), fromFour = loadFrom(4, depthFour);
        const double expected = 0.5 * kMaxEnvNorm / (kMaxEnvNorm - kMinEnvNorm);
        std::printf("      envelope times typed: %s; stored at 0 from a version 3 state: %s; from version 4: %s; a "
                    "depth of 0.5 on an attack from version 3: %.4f, from version 4: %.4f\n",
                    typed.c_str(), fromThree.c_str(), fromFour.c_str(), depthThree, depthFour);
        const std::string ones = "1.0 ms, 1.0 ms, 1.0 ms, 1.0 ms, 1.0 ms, 1.0 ms";
        check(typed == "0.0 ms, 0.1 ms, 0.5 ms, 1.0 ms, 300.0 ms" && fromThree == ones && fromFour == ones &&
                  std::abs(depthThree - expected) < 1e-9 && depthFour == 0.5,
              "envelope times go down to 0 ms through fractions of a millisecond, a stored 0 stays 1 ms, and an "
              "earlier state's depths on them swing them as far as before");
    }

    // Glide stops at 6 s since version 7: an earlier state's 20 s loads as 6 s, and a depth on Glide loads larger by
    // as much as the range shrank, swinging it as far as before; a version 7 state's as it is.
    {
        const int glide = paramIndex(GlobalParam::Glide), depth = slotAmountIndex(1, 0);
        auto loadFrom = [&](uint32_t version, double &glideLoaded, double &depthLoaded) {
            const std::pair<int, double> stored[] = {
                {glide, 1.0}, {slotTargetIndex(1, 0), slotTargetValue(glide)}, {depth, 0.5}};
            MemoryStream old;
            const uint32_t header[] = {0x38454C43, version, static_cast<uint32_t>(std::size(stored))};
            old.data.assign(reinterpret_cast<const uint8_t *>(header),
                            reinterpret_cast<const uint8_t *>(header) + sizeof(header));
            for (const auto &[index, value] : stored) {
                const uint32_t id = idOfIndex(index);
                old.data.insert(old.data.end(), reinterpret_cast<const uint8_t *>(&id),
                                reinterpret_cast<const uint8_t *>(&id) + sizeof(id));
                old.data.insert(old.data.end(), reinterpret_cast<const uint8_t *>(&value),
                                reinterpret_cast<const uint8_t *>(&value) + sizeof(value));
            }
            glideLoaded = depthLoaded = -1.0;
            const bool loaded = state->load(plugin, &old.in);
            plugin->on_main_thread(plugin);
            if (loaded) {
                params->get_value(plugin, idOfIndex(glide), &glideLoaded);
                params->get_value(plugin, idOfIndex(depth), &depthLoaded);
            }
        };
        double glideSix = -1.0, depthSix = -1.0, glideSeven = -1.0, depthSeven = -1.0;
        loadFrom(6, glideSix, depthSix);
        loadFrom(7, glideSeven, depthSeven);
        std::printf("      glide stored at 20 s loads as %.2f s; a depth of 0.5 on it from version 6: %.4f, from "
                    "version 7: %.4f\n",
                    timeFromNorm(glideSix), depthSix, depthSeven);
        check(std::abs(timeFromNorm(glideSix) - 6.0) < 1e-6 && glideSeven == glideSix &&
                  std::abs(depthSix - 0.5 / kMaxGlideNorm) < 1e-9 && depthSeven == 0.5,
              "glide stops at 6 s, and an earlier state's depth on it swings it as far as before");
    }

    // The chain's order: a param a place since version 8, the effects graph's wires since version 9. A version 7
    // state's order, the rank of the first 16 slots' order, loads as the graph's line from the input to the output,
    // the later slots after them; a version 8 state's retired order does nothing, its places (here as they start)
    // putting the effects in order.
    {
        RetiredFxOrder swapped{};
        for (int i = 0; i < kFirstFxSlots; ++i)
            swapped[i] = i;
        std::swap(swapped[0], swapped[1]);
        std::swap(swapped[2], swapped[kFirstFxSlots - 1]);
        const int retired = paramIndex(GlobalParam::RetiredFxOrder);
        const int filled[] = {0, 1, 2, kFirstFxSlots - 1, kFxSlots - 1}; // the slots that hold an effect
        auto loadFrom = [&](uint32_t version) {
            std::vector<std::pair<int, double>> stored = {
                {retired, static_cast<double>(permutationRank<kFirstFxSlots>(swapped))}};
            for (int slot : filled)
                stored.push_back({paramIndex(slot, FxParam::Type), static_cast<double>(FxType::Eq)});
            MemoryStream old;
            const uint32_t header[] = {0x38454C43, version, static_cast<uint32_t>(stored.size())};
            old.data.assign(reinterpret_cast<const uint8_t *>(header),
                            reinterpret_cast<const uint8_t *>(header) + sizeof(header));
            for (const auto &[index, value] : stored) {
                const uint32_t id = idOfIndex(index);
                old.data.insert(old.data.end(), reinterpret_cast<const uint8_t *>(&id),
                                reinterpret_cast<const uint8_t *>(&id) + sizeof(id));
                old.data.insert(old.data.end(), reinterpret_cast<const uint8_t *>(&value),
                                reinterpret_cast<const uint8_t *>(&value) + sizeof(value));
            }
            std::vector<int> line; // the slots from the input to the output, back along the wires
            if (state->load(plugin, &old.in)) {
                plugin->on_main_thread(plugin);
                auto from = [&](int node) {
                    double value = 0.0;
                    params->get_value(plugin, idOfIndex(fxInputIndex(node, 0, FxInputField::From)), &value);
                    return fxPortOf(value);
                };
                for (int port = from(kFxOutNode); fxPortSlot(port) >= 0 && line.size() < kFxSlots;
                     port = from(fxPortSlot(port)))
                    line.insert(line.begin(), fxPortSlot(port));
            }
            return line;
        };
        const std::vector<int> seven = loadFrom(7), eight = loadFrom(8);
        const std::vector<int> wantSeven = {1, 0, kFirstFxSlots - 1, 2, kFxSlots - 1};
        const std::vector<int> wantEight = {0, 1, 2, kFirstFxSlots - 1, kFxSlots - 1};
        std::printf("      a version 7 state's chain loads as the line");
        for (int slot : seven)
            std::printf(" %d", slot + 1);
        std::printf(", version 8's as");
        for (int slot : eight)
            std::printf(" %d", slot + 1);
        std::printf("\n");
        check(seven == wantSeven && eight == wantEight,
              "an earlier state's chain order loads as the effects graph's line, the later slots after it");
    }

    // An operator's ratio is one param, Ratio, since version 5: an earlier state's loads from its Coarse and Fine as
    // they played (3 and 50 % are 4.5, 0 is 0.5), and a modulation on either moves onto Ratio with the depth that
    // reaches where it reached (a step of Coarse from 4.5 to 6, half of Fine from 0.5 to 0.75). A version 5 state's
    // Coarse and Fine do nothing.
    {
        const int aCoarse = paramIndex(0, OpParam::RetiredCoarse), aFine = paramIndex(0, OpParam::RetiredFine);
        const int bCoarse = paramIndex(1, OpParam::RetiredCoarse), bFine = paramIndex(1, OpParam::RetiredFine);
        const std::pair<int, double> stored[] = {
            {aCoarse, 3.0},
            {aFine, 0.5},
            {bCoarse, 0.0},
            {slotTargetIndex(0, 0), idOfIndex(aCoarse) + 1.0},
            {slotAmountIndex(0, 0), 1.0 / 32.0},
            {slotTargetIndex(0, 1), idOfIndex(bFine) + 1.0},
            {slotAmountIndex(0, 1), 0.5}};
        auto ratioFrom = [&](uint32_t version, std::vector<double> &got) {
            MemoryStream old;
            const uint32_t header[] = {0x38454C43, version, static_cast<uint32_t>(std::size(stored))};
            old.data.assign(reinterpret_cast<const uint8_t *>(header),
                            reinterpret_cast<const uint8_t *>(header) + sizeof(header));
            for (const auto &[index, v] : stored) {
                const uint32_t id = idOfIndex(index);
                old.data.insert(old.data.end(), reinterpret_cast<const uint8_t *>(&id),
                                reinterpret_cast<const uint8_t *>(&id) + sizeof(id));
                old.data.insert(old.data.end(), reinterpret_cast<const uint8_t *>(&v),
                                reinterpret_cast<const uint8_t *>(&v) + sizeof(v));
            }
            const bool loaded = state->load(plugin, &old.in);
            plugin->on_main_thread(plugin);
            got.clear();
            for (const int index : {paramIndex(0, OpParam::Ratio), paramIndex(1, OpParam::Ratio), slotTargetIndex(0, 0),
                                    slotAmountIndex(0, 0), slotTargetIndex(0, 1), slotAmountIndex(0, 1)}) {
                double value = -1.0;
                if (loaded)
                    params->get_value(plugin, idOfIndex(index), &value);
                got.push_back(value);
            }
            char text[2][64] = {};
            params->value_to_text(plugin, idOfIndex(paramIndex(0, OpParam::Ratio)), got[0], text[0], sizeof(text[0]));
            params->value_to_text(plugin, idOfIndex(paramIndex(1, OpParam::Ratio)), got[1], text[1], sizeof(text[1]));
            return std::string(text[0]) + ", " + text[1];
        };
        std::vector<double> four, five;
        const std::string fromFour = ratioFrom(4, four), fromFive = ratioFrom(5, five);
        std::printf("      A's and B's Ratio from a version 4 state: %s; from version 5: %s; depths %.4f and %.4f\n",
                    fromFour.c_str(), fromFive.c_str(), four[3], four[5]);
        const bool moved = four[2] == idOfIndex(paramIndex(0, OpParam::Ratio)) + 1.0 &&
                           four[4] == idOfIndex(paramIndex(1, OpParam::Ratio)) + 1.0 &&
                           std::abs(four[3] - std::log2(6.0 / 4.5) / 7.0) < 1e-9 &&
                           std::abs(four[5] - std::log2(0.75 / 0.5) / 7.0) < 1e-9;
        check(fromFour == "4.50, 0.50" && moved && fromFive == "1.00, 1.00",
              "an earlier state's ratio loads from Coarse and Fine, their modulations moved onto Ratio");
        const uint32_t initHeader[] = {0x38454C43, 5, 0};
        MemoryStream init;
        init.data.assign(reinterpret_cast<const uint8_t *>(initHeader),
                         reinterpret_cast<const uint8_t *>(initHeader) + sizeof(initHeader));
        state->load(plugin, &init.in);
        plugin->on_main_thread(plugin);
    }

    // Envelopes' attacks, holds, decays and releases go up to 10 s: one stored longer (up to 20 s, which they once
    // went to) loads as 10 s, and a shorter one as it is, operators' and mod envelopes' alike. Hosts are told the
    // 10 s top.
    {
        const int opAttack = paramIndex(0, OpParam::Attack), opHold = paramIndex(0, OpParam::Hold),
                  opDecay = paramIndex(0, OpParam::Decay), opRelease = paramIndex(0, OpParam::Release),
                  envAttack = paramIndex(0, SourceParam::Attack), envHold = paramIndex(0, SourceParam::Hold),
                  envRelease = paramIndex(0, SourceParam::Release);
        const std::pair<int, double> stored[] = {{opAttack, 1.0},
                                                 {opHold, 1.0},
                                                 {opDecay, normFromTime(15.0)},
                                                 {opRelease, normFromTime(4.0)},
                                                 {envAttack, normFromTime(12.0)},
                                                 {envHold, normFromTime(3.0)},
                                                 {envRelease, 1.0}};
        MemoryStream old;
        const uint32_t header[] = {0x38454C43, 2, static_cast<uint32_t>(std::size(stored))};
        const auto *parts = reinterpret_cast<const uint8_t *>(header);
        old.data.assign(parts, parts + sizeof(header));
        for (const auto &[index, value] : stored) {
            const uint32_t id = idOfIndex(index);
            old.data.insert(old.data.end(), reinterpret_cast<const uint8_t *>(&id),
                            reinterpret_cast<const uint8_t *>(&id) + sizeof(id));
            old.data.insert(old.data.end(), reinterpret_cast<const uint8_t *>(&value),
                            reinterpret_cast<const uint8_t *>(&value) + sizeof(value));
        }
        const bool loaded = state->load(plugin, &old.in);
        plugin->on_main_thread(plugin);
        auto seconds = [&](int index) {
            double value = -1.0;
            params->get_value(plugin, idOfIndex(index), &value);
            return timeFromNorm(value);
        };
        auto about = [](double a, double b) { return std::abs(a - b) < 1e-6 * b; };
        bool tops = true;
        for (const int index : {opAttack, opHold, opDecay, opRelease, envAttack, envHold, envRelease,
                                paramIndex(0, SourceParam::Decay), paramIndex(5, OpParam::Release)}) {
            // Hosts are told the operators' tops; a mod envelope's (not given to hosts) is the table's.
            clap_param_info_t info{};
            const double top = paramInfo(plugin, params, index, &info) ? info.max_value : paramTable()[index].max;
            tops = tops && about(timeFromNorm(top), 10.0);
        }
        std::printf("      envelope times from a 20 s top: attack %.2f s, hold %.2f s, decay %.2f s, release %.2f s; "
                    "mod envelope attack %.2f s, hold %.2f s, release %.2f s\n",
                    seconds(opAttack), seconds(opHold), seconds(opDecay), seconds(opRelease), seconds(envAttack),
                    seconds(envHold), seconds(envRelease));
        check(loaded && tops && about(seconds(opAttack), 10.0) && about(seconds(opHold), 10.0) &&
                  about(seconds(opDecay), 10.0) && about(seconds(opRelease), 4.0) && about(seconds(envAttack), 10.0) &&
                  about(seconds(envHold), 3.0) && about(seconds(envRelease), 10.0),
              "envelope times stored past 10 s load as 10 s, and hosts are told the 10 s top");
    }

    // Every remote control page has an id of its own, the macros' too, also with sources in the first place and the
    // last, whose pages go by their places, the last's depths on its page.
    {
        MemoryStream first;
        const uint32_t header[] = {0x38454C43, 1, 2};
        const double lfo = static_cast<double>(SourceType::Lfo);
        const auto *parts = reinterpret_cast<const uint8_t *>(header);
        first.data.assign(parts, parts + sizeof(header));
        for (const int place : {0, kMaxSources - 1}) {
            const uint32_t id = idOfIndex(paramIndex(place, SourceParam::Type));
            first.data.insert(first.data.end(), reinterpret_cast<const uint8_t *>(&id),
                              reinterpret_cast<const uint8_t *>(&id) + sizeof(id));
            first.data.insert(first.data.end(), reinterpret_cast<const uint8_t *>(&lfo),
                              reinterpret_cast<const uint8_t *>(&lfo) + sizeof(lfo));
        }
        const bool loaded = state->load(plugin, &first.in);
        plugin->on_main_thread(plugin);
        std::set<clap_id> pageIds;
        bool unique = true, sourcePage = false, lastPage = false;
        for (uint32_t i = 0; i < remote->count(plugin); ++i) {
            clap_remote_controls_page_t page;
            remote->get(plugin, i, &page);
            unique = unique && pageIds.insert(page.page_id).second;
            sourcePage = sourcePage || std::strcmp(page.section_name, tr(Str::ModuleModulation)) == 0;
            lastPage = lastPage || (page.page_id == 2000 + kMaxSources - 1 &&
                                    page.param_ids[0] == idOfIndex(slotAmountIndex(kMaxSources - 1, 0)));
        }
        check(loaded && sourcePage && lastPage && unique,
              "every remote control page has an id of its own, the last place's source with a page of its own");
    }

    // A slot's aux names its source by the number it is stored by: a version 15 state's auxes (from before the places
    // past the 16th) naming Macro 1 and operator A load naming them still, and one naming the 17th place (stored after
    // the operators) loads naming it; saved again, each is stored as it was.
    {
        // As stored: a source's number + 1, the places 0 to 15, the macros 16 to 23, the note source, the mod wheel,
        // velocity, the pitch bend, the operators 28 to 33, then the places past the 16th.
        const std::pair<int, double> stored[] = {{slotAuxIndex(0, 0), 17.0},           // Macro 1
                                                 {slotAuxIndex(0, 1), 29.0},           // operator A
                                                 {slotAuxIndex(kMaxSources, 0), 1.0},  // Macro 1's, the first place
                                                 {slotAuxIndex(0, 2), 35.0}};          // the 17th place
        MemoryStream old;
        const uint32_t header[] = {0x38454C43, 15, static_cast<uint32_t>(std::size(stored))};
        old.data.assign(reinterpret_cast<const uint8_t *>(header),
                        reinterpret_cast<const uint8_t *>(header) + sizeof(header));
        for (const auto &[index, v] : stored) {
            const uint32_t id = idOfIndex(index);
            old.data.insert(old.data.end(), reinterpret_cast<const uint8_t *>(&id),
                            reinterpret_cast<const uint8_t *>(&id) + sizeof(id));
            old.data.insert(old.data.end(), reinterpret_cast<const uint8_t *>(&v),
                            reinterpret_cast<const uint8_t *>(&v) + sizeof(v));
        }
        const bool loaded = state->load(plugin, &old.in);
        plugin->on_main_thread(plugin);
        auto value = [&](int index) {
            double v = -1.0;
            params->get_value(plugin, idOfIndex(index), &v);
            return v;
        };
        const bool named = value(slotAuxIndex(0, 0)) == slotAuxValue(kMaxSources) &&
                           value(slotAuxIndex(0, 1)) == slotAuxValue(kOpSource) &&
                           value(slotAuxIndex(kMaxSources, 0)) == slotAuxValue(0) &&
                           value(slotAuxIndex(0, 2)) == slotAuxValue(kFirstSources);
        MemoryStream again;
        const bool savedAgain = state->save(plugin, &again.out);
        auto savedValue = [&](int index) { // the full state's pair for the param
            const uint32_t id = idOfIndex(index);
            for (size_t at = 12; at + 12 <= 12 + static_cast<size_t>(kParamCount) * 12 && at + 12 <= again.data.size();
                 at += 12) {
                uint32_t got;
                std::memcpy(&got, again.data.data() + at, sizeof(got));
                if (got == id) {
                    double v;
                    std::memcpy(&v, again.data.data() + at + sizeof(got), sizeof(v));
                    return v;
                }
            }
            return -1.0;
        };
        const bool kept = savedValue(slotAuxIndex(0, 0)) == stored[0].second &&
                          savedValue(slotAuxIndex(0, 1)) == stored[1].second &&
                          savedValue(slotAuxIndex(kMaxSources, 0)) == stored[2].second &&
                          savedValue(slotAuxIndex(0, 2)) == stored[3].second;
        std::printf("      auxes stored as %.0f, %.0f, %.0f and %.0f load as %.0f, %.0f, %.0f and %.0f\n", stored[0].second,
                    stored[1].second, stored[2].second, stored[3].second, value(slotAuxIndex(0, 0)),
                    value(slotAuxIndex(0, 1)), value(slotAuxIndex(kMaxSources, 0)), value(slotAuxIndex(0, 2)));
        check(loaded && named && savedAgain && kept,
              "a slot's aux keeps its source by the number it is stored by, a version 15 state's and a later place's");
        const uint32_t initHeader[] = {0x38454C43, 15, 0};
        MemoryStream init;
        init.data.assign(reinterpret_cast<const uint8_t *>(initHeader),
                         reinterpret_cast<const uint8_t *>(initHeader) + sizeof(initHeader));
        state->load(plugin, &init.in);
        plugin->on_main_thread(plugin);
    }

    // A layout as large as one gets (every route kept at 0 % and its wire bent, every macro's name at full length, as
    // many empty modulations as the editor keeps: past 256 floats) loads whole, and what follows it too: saved again,
    // it comes back as it was, with the settings chunk's oversampling after it.
    {
        std::vector<float> layout;
        for (int node = 0; node < 2 * kOps + 2 * (kFilters + kShapers); ++node) // the node places
            layout.push_back(0.05f * static_cast<float>(node + 1));
        layout.insert(layout.end(), {2.0f, 1.0f, 1.0f, 0.0f}); // selected node, zoom, the matrix, panel open
        // The sources the other way round: the first kFirstSources places' places here, the rest at the end.
        for (int source = kMaxSources; source-- > kMaxSources - kFirstSources;)
            layout.push_back(static_cast<float>(source));
        std::vector<int> routes;
        for (int node = 0; node < kOps; ++node)
            routes.push_back(paramIndex(node, OpParam::Out));
        for (int filter = 0; filter < kFilters; ++filter)
            routes.push_back(paramIndex(filter, FilterParam::Out));
        for (int from = 0; from < kOps; ++from) {
            for (int to = 0; to < kOps; ++to)
                routes.push_back(matrixIndex(from, to));
            for (int filter = 0; filter < kFilters; ++filter)
                routes.push_back(sendIndex(from, filter));
        }
        for (int filter = 0; filter < kFilters; ++filter) {
            for (int to = 0; to < kOps; ++to)
                routes.push_back(filterModIndex(filter, to));
            for (int to = 0; to < kFilters; ++to)
                routes.push_back(filterLinkIndex(filter, to));
        }
        for (int shaper = 0; shaper < kShapers; ++shaper) {
            for (int op = 0; op < kOps; ++op)
                routes.push_back(shaperSendIndex(op, shaper));
            for (int to = 0; to < kOps; ++to)
                routes.push_back(shaperModIndex(shaper, to));
            for (int filter = 0; filter < kFilters; ++filter)
                routes.push_back(shaperFilterIndex(shaper, filter));
            for (int to = 0; to < kShapers; ++to)
                routes.push_back(shaperShaperIndex(shaper, to));
        }
        layout.push_back(static_cast<float>(routes.size()));
        for (int route : routes)
            layout.push_back(static_cast<float>(idOfIndex(route)));
        layout.insert(layout.end(), {24.0f, 6.0f}); // the shape editor's grid
        for (int macro = 0; macro < kMacros; ++macro) {
            layout.push_back(24.0f);
            for (int i = 0; i < 24; ++i)
                layout.push_back(static_cast<float>('a' + (macro + i) % 26));
        }
        layout.insert(layout.end(), {5.0f, 2.0f}); // folded cards
        layout.push_back(1.0f);                    // the keyboard collapsed
        layout.insert(layout.end(), {2.0f, 4.0f}); // the operator page's scope, over 4 cycles
        layout.push_back(static_cast<float>(routes.size())); // every wire bent, some each way
        for (size_t k = 0; k < routes.size(); ++k) {
            layout.push_back(static_cast<float>(idOfIndex(routes[k])));
            layout.push_back(k % 2 == 0 ? 0.5f : -0.25f);
        }
        const int emptyMods = 32; // as many empty modulations as the editor keeps (gui::kMaxEmptyMods)
        layout.push_back(static_cast<float>(emptyMods));
        for (int k = 0; k < emptyMods; ++k) {
            layout.push_back(k % 3 == 0 ? 0.0f : static_cast<float>(k % kAllSources + 1)); // a source, or none
            layout.push_back(k % 3 == 1 ? 0.0f : static_cast<float>(idOfIndex(paramIndex(k % kOps, OpParam::Ratio))) + 1.0f);
        }
        layout.insert(layout.end(), {1.0f, 1.0f}); // an LFO's shape drawn in steps, snapping to the grid
        layout.push_back(3.0f);                    // folded cards past the 16th slot
        layout.push_back(static_cast<float>(kFxSlots)); // the graph's inspector showing the first split
        layout.push_back(1.0f);                         // the FX view showing the graph
        for (int split = 0; split < kFxSplits; ++split)
            layout.push_back(static_cast<float>(split % 2 == 0)); // the band each split shows, some the high one
        layout.push_back(5.0f);                                   // splits' containers folded
        // The SEQ view's roll: drawing, at 1/8, on the chance lane, from C2 up, folded to the scale.
        layout.insert(layout.end(), {1.0f, 2.0f, 1.0f, 36.0f, 1.0f});
        layout.push_back(128.5f); // the tempo it was saved at as a preset
        // The preset's author, category and line, each as long as is saved (three bytes for each character one can
        // type, for UTF-8): its length, then its bytes, any from a space up.
        for (const int most : {3 * 32, 3 * 20, 3 * 80}) {
            layout.push_back(static_cast<float>(most));
            for (int k = 0; k < most; ++k)
                layout.push_back(static_cast<float>(32 + (k * 7 + most) % 224));
        }
        for (int source = kMaxSources - kFirstSources; source-- > 0;) // the rest of the sources' places
            layout.push_back(static_cast<float>(source));
        layout.push_back(9.0f); // the places past the first kFirstSources folded
        layout.push_back(1.0f); // the SEQ view's roll bending notes (its Bend tool)
        // The names of the files the patch's own tuning came from, as long as is saved: its length, then its bytes.
        for (int file = 0; file < 2; ++file) {
            layout.push_back(64.0f);
            for (int k = 0; k < 64; ++k)
                layout.push_back(static_cast<float>(32 + (k * 5 + file) % 95));
        }
        // Every node hidden from the routing graph while off.
        layout.push_back(static_cast<float>((1 << (kOps + kFilters + kShapers)) - 1));

        MemoryStream big;
        auto put = [&](const void *data, size_t size) {
            const auto *bytes = static_cast<const uint8_t *>(data);
            big.data.insert(big.data.end(), bytes, bytes + size);
        };
        const uint32_t header[] = {0x38454C43, 1, 0};
        const uint32_t layoutChunk[] = {0x5459414C, static_cast<uint32_t>(layout.size())};
        const uint32_t settingsChunk[] = {0x47544553, 1};
        const float oversampling = 4.0f;
        put(header, sizeof(header));
        put(layoutChunk, sizeof(layoutChunk));
        put(layout.data(), layout.size() * sizeof(float));
        put(settingsChunk, sizeof(settingsChunk));
        put(&oversampling, sizeof(oversampling));
        const bool loaded = state->load(plugin, &big.in);
        plugin->on_main_thread(plugin);
        MemoryStream again;
        const bool savedAgain = state->save(plugin, &again.out);
        // Past the params: the layout chunk, then the settings chunk.
        size_t at = 12 + static_cast<size_t>(kParamCount) * 12;
        auto take = [&](void *out, size_t size) {
            const bool ok = at + size <= again.data.size();
            if (ok)
                std::memcpy(out, again.data.data() + at, size);
            at += size;
            return ok;
        };
        uint32_t chunk[2] = {};
        std::vector<float> back;
        bool whole = take(chunk, sizeof(chunk)) && chunk[0] == layoutChunk[0];
        if (whole) {
            back.resize(chunk[1]);
            whole = take(back.data(), back.size() * sizeof(float));
        }
        float factor = 0.0f;
        const bool settings = take(chunk, sizeof(chunk)) && chunk[0] == settingsChunk[0] && chunk[1] >= 1 &&
                              take(&factor, sizeof(factor));
        std::printf("      a layout chunk of %zu floats: %zu back, oversampling %.0f after it\n", layout.size(),
                    back.size(), factor);
        check(layout.size() > 256 && loaded && savedAgain && whole && back == layout && settings && factor == 4.0f,
              "a layout past 256 floats loads whole, and the settings after it too");

        // A chunk with more than this version knows (as a later one could write) keeps what it knows and skips
        // the rest, so the settings after it still load.
        MemoryStream longer;
        longer.data = big.data;
        const size_t end = 12 + 8 + layout.size() * sizeof(float); // where the settings chunk starts
        const uint32_t grown = static_cast<uint32_t>(layout.size()) + 5000;
        std::memcpy(longer.data.data() + 16, &grown, sizeof(grown));
        longer.data.insert(longer.data.begin() + static_cast<std::ptrdiff_t>(end), 5000 * sizeof(float), 0);
        const float twice = 2.0f; // a different oversampling, to tell it was read
        std::memcpy(longer.data.data() + end + 5000 * sizeof(float) + 8, &twice, sizeof(twice));
        const bool loadedLonger = state->load(plugin, &longer.in);
        MemoryStream third;
        state->save(plugin, &third.out);
        float thirdFactor = 0.0f;
        const size_t settingsAt = 12 + static_cast<size_t>(kParamCount) * 12 + 8 + layout.size() * sizeof(float) + 8;
        if (settingsAt + sizeof(float) <= third.data.size())
            std::memcpy(&thirdFactor, third.data.data() + settingsAt, sizeof(thirdFactor));
        check(loadedLonger && thirdFactor == 2.0f, "a layout chunk longer than this version knows is skipped past");

        // A damaged layout, NaN in every place, loads as no layout at all, every field at its default, rather than
        // turning the selected node and the sources' order into indices far outside the editor's arrays.
        auto layoutAfterLoading = [&](const std::vector<float> &stored) {
            MemoryStream source;
            auto add = [&source](const void *data, size_t size) {
                const auto *bytes = static_cast<const uint8_t *>(data);
                source.data.insert(source.data.end(), bytes, bytes + size);
            };
            const uint32_t chunk[] = {layoutChunk[0], static_cast<uint32_t>(stored.size())};
            add(header, sizeof(header));
            add(chunk, sizeof(chunk));
            add(stored.data(), stored.size() * sizeof(float));
            std::vector<float> saved;
            if (!state->load(plugin, &source.in))
                return saved;
            plugin->on_main_thread(plugin);
            MemoryStream back;
            const size_t start = 12 + static_cast<size_t>(kParamCount) * 12;
            uint32_t savedChunk[2] = {};
            if (!state->save(plugin, &back.out) || start + sizeof(savedChunk) > back.data.size())
                return saved;
            std::memcpy(savedChunk, back.data.data() + start, sizeof(savedChunk));
            if (start + sizeof(savedChunk) + savedChunk[1] * sizeof(float) <= back.data.size()) {
                saved.resize(savedChunk[1]);
                std::memcpy(saved.data(), back.data.data() + start + sizeof(savedChunk), saved.size() * sizeof(float));
            }
            return saved;
        };
        const std::vector<float> plain = layoutAfterLoading({});
        const std::vector<float> damaged = layoutAfterLoading(std::vector<float>(layout.size(), std::nanf("")));
        check(!plain.empty() && damaged == plain, "a layout of NaNs loads as the defaults");
    }

    plugin->destroy(plugin);
    entry->deinit();
    FreeLibrary(lib);

    std::printf("%s\n", failures ? "SMOKE TEST FAILED" : "all checks passed");
    return failures ? 1 : 0;
}
