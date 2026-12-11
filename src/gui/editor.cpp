#include "editor.h"

#include "../uistrings.h"
#include "../usersettings.h"

#include <windowsx.h>
#ifndef WM_DPICHANGED_AFTERPARENT
#define WM_DPICHANGED_AFTERPARENT 0x02E3 // Windows 10 1703 on; older headers don't name it
#endif

#include <commdlg.h>
#include <shobjidl.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace fmvibe::gui {

namespace {

constexpr wchar_t kClassName[] = L"FMVibeEditor";
constexpr UINT_PTR kPollTimer = 1;
constexpr UINT kPollMs = 15; // about 60 frames a second: Windows timers tick every 15.6 ms
constexpr int kScreenMargin = 16; // room around the editor for the host's window frame
constexpr UINT kPresetMessage = WM_APP + 1; // posted, so the dialog opens after the mouse gesture ends
constexpr UINT kTuningMessage = WM_APP + 2; // likewise the tuning file dialog

int liveEditors = 0;

// The monitor's work area, less room for the host's window frame. Without a window, the main monitor's.
RECT workArea(HWND window) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    const HMONITOR monitor = window ? MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)
                                    : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    if (GetMonitorInfoW(monitor, &info))
        return info.rcWork;
    return RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
}

// A size scaled down, as far as it takes, to sit within the monitor's work area, its proportions kept.
void keepOnScreen(uint32_t &width, uint32_t &height, HWND window) {
    const RECT area = workArea(window);
    const int availableWidth = static_cast<int>(area.right - area.left) - 2 * kScreenMargin;
    const int availableHeight = static_cast<int>(area.bottom - area.top) - 2 * kScreenMargin;
    if (width == 0 || height == 0 || availableWidth <= 0 || availableHeight <= 0)
        return;
    const float scale = std::min({1.0f, static_cast<float>(availableWidth) / static_cast<float>(width),
                                  static_cast<float>(availableHeight) / static_cast<float>(height)});
    if (scale >= 1.0f)
        return;
    width = static_cast<uint32_t>(std::max(1.0f, std::floor(static_cast<float>(width) * scale)));
    height = static_cast<uint32_t>(std::max(1.0f, std::floor(static_cast<float>(height) * scale)));
}

// Hosts keep the keyboard, so a hook on the editors' thread watches the keys it takes in, and hands
// the undo and redo shortcuts to an editor under the mouse; see Editor::shortcut().
std::vector<Editor *> hookedEditors;
HHOOK keyboardHook = nullptr;
// Some hosts' message loops (Bitwig's) send the keys on to the host rather than to the window that has the
// keyboard, so while a value is typed (or the preset browser, with its search, is open) a second hook takes them
// off the queue first; see Editor::typedKey().
HHOOK messageHook = nullptr;

// Alt let go of on its own puts the window it went to (the host's, or the editor's top-level window) into Windows'
// keyboard menu mode, which holds the mouse until a left or right click ends it: the middle button does nothing
// meanwhile, so the SEQ roll's middle-button pan went dead after an Alt+wheel zoom. Alt held for the mouse here
// (Alt+wheel zooms the roll's rows, Alt+drag sets a band's Q or moves a note off the grid) isn't for a menu, so a
// press of a key no keyboard has (0xE8, unassigned) goes with it, which makes Alt part of a combination, as AutoHotkey's
// menu mask key does: let go of, it opens no menu. Once a time Alt goes down: the keyboard hook clears it as Alt goes up.
// Only while the editor's top-level window is in front, where the menu would open: the key goes to the window in front,
// and the wheel reaches an editor behind another window too, whose Alt (for its own use, or Alt+Tab's) isn't ours.
bool altMasked = false;
void maskAltMenu(HWND hwnd) {
    if (GetAsyncKeyState(VK_MENU) >= 0) {
        altMasked = false;
        return;
    }
    if (altMasked || GetForegroundWindow() != GetAncestor(hwnd, GA_ROOT))
        return;
    altMasked = true;
    INPUT press[2]{};
    press[0].type = press[1].type = INPUT_KEYBOARD;
    press[0].ki.wVk = press[1].ki.wVk = 0xE8;
    press[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, press, sizeof(INPUT));
}

LRESULT CALLBACK watchKeys(int code, WPARAM key, LPARAM flags) {
    if (code == HC_ACTION) { // not HC_NOREMOVE: a key peeked at comes again when it is taken
        const bool up = (static_cast<uint32_t>(flags) & 0x80000000u) != 0;
        if (up && (key == VK_MENU || key == VK_LMENU || key == VK_RMENU)) // the next Alt is masked afresh
            altMasked = false;
        for (Editor *editor : hookedEditors)
            if (editor->shortcut(key, up))
                return 1; // the host doesn't see it
    }
    return CallNextHookEx(keyboardHook, code, key, flags);
}

LRESULT CALLBACK takeTypedKeys(int code, WPARAM removal, LPARAM message) {
    if (code == HC_ACTION && removal == PM_REMOVE) { // a message peeked at comes again when it is taken
        MSG &msg = *reinterpret_cast<MSG *>(message);
        for (Editor *editor : hookedEditors)
            if (editor->typedKey(msg)) {
                msg.message = WM_NULL; // what the host's loop gets instead: nothing to pass on
                break;
            }
    }
    return CallNextHookEx(messageHook, code, removal, message);
}

// Shift, Ctrl, Alt and the like go on to the host even while typing, so its idea of them stays right.
bool isModifier(WPARAM key) {
    switch (key) {
    case VK_SHIFT:
    case VK_LSHIFT:
    case VK_RSHIFT:
    case VK_CONTROL:
    case VK_LCONTROL:
    case VK_RCONTROL:
    case VK_MENU:
    case VK_LMENU:
    case VK_RMENU:
    case VK_LWIN:
    case VK_RWIN:
    case VK_CAPITAL:
        return true;
    default:
        return false;
    }
}

HINSTANCE moduleHandle() {
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&moduleHandle), &module);
    return module;
}

std::wstring widen(const std::string &utf8) {
    std::wstring wide(utf8.size(), L'\0');
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(),
                                           static_cast<int>(wide.size()));
    wide.resize(std::max(length, 0));
    return wide;
}

// Text onto the clipboard, and what it holds, as UTF-8.
void putOnClipboard(HWND owner, const std::string &utf8) {
    if (utf8.empty() || !OpenClipboard(owner))
        return;
    EmptyClipboard();
    const std::wstring wide = widen(utf8);
    if (HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (wide.size() + 1) * sizeof(wchar_t))) {
        if (void *to = GlobalLock(memory)) {
            std::memcpy(to, wide.c_str(), (wide.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(memory);
            if (!SetClipboardData(CF_UNICODETEXT, memory))
                GlobalFree(memory);
        } else {
            GlobalFree(memory);
        }
    }
    CloseClipboard();
}

std::string clipboardText(HWND owner) {
    std::string utf8;
    if (!OpenClipboard(owner))
        return utf8;
    if (HANDLE memory = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto *wide = static_cast<const wchar_t *>(GlobalLock(memory))) {
            const int length = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
            if (length > 1) {
                utf8.resize(length);
                WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8.data(), length, nullptr, nullptr);
                utf8.resize(length - 1); // without the NUL
            }
            GlobalUnlock(memory);
        }
    }
    CloseClipboard();
    return utf8;
}

// The modifiers held with a mouse message, from the key flags it carries (`keys`, its MK_ bits): GetKeyState() would
// read this thread's idea of the keys, which no key message updates while the host has the keyboard (in another
// thread or process), so Ctrl+wheel and Shift+click went unseen until the editor was clicked. Alt has no flag: its
// state as the keyboard has it now.
Modifiers modifiers(WPARAM keys) {
    return {(keys & MK_SHIFT) != 0, (keys & MK_CONTROL) != 0, GetAsyncKeyState(VK_MENU) < 0};
}

// A modal loop (a file dialog, a message box, a menu) lets the host go on meanwhile, and it may close the editor, or
// remove the plugin and unload this DLL, before the loop returns. While one runs, the DLL is held loaded; after it,
// the code that ran it goes on only while the editor is still there. If the editor is gone, the DLL stays loaded for
// good: letting it go there would unload the code still running.
class ModalGuard {
public:
    explicit ModalGuard(std::shared_ptr<bool> alive) : alive_(std::move(alive)) {
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&moduleHandle), &module_);
    }
    ~ModalGuard() {
        if (*alive_ && module_) // the plugin is still there, so the host still holds the DLL too
            FreeLibrary(module_);
    }
    ModalGuard(const ModalGuard &) = delete;
    ModalGuard &operator=(const ModalGuard &) = delete;
    bool alive() const { return *alive_; }

private:
    std::shared_ptr<bool> alive_;
    HMODULE module_ = nullptr;
};

} // namespace

Editor::Editor(Controller &controller) : controller_(controller), view_(controller) {
    // The class lives in this DLL, so register it while editors exist and
    // unregister with the last one; the DLL may be unloaded afterwards.
    if (liveEditors++ == 0) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = &Editor::windowProc;
        wc.hInstance = moduleHandle();
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClassName;
        RegisterClassExW(&wc);
    }
    if (hookedEditors.empty()) {
        keyboardHook = SetWindowsHookExW(WH_KEYBOARD, &watchKeys, nullptr, GetCurrentThreadId());
        messageHook = SetWindowsHookExW(WH_GETMESSAGE, &takeTypedKeys, nullptr, GetCurrentThreadId());
    }
    hookedEditors.push_back(this);

    // Hosts ask for the size before giving the editor a parent: at the system's DPI until it has one (see followDpi()).
    dpiScale_ = GetDpiForSystem() / 96.0f;
    width_ = static_cast<uint32_t>(std::lround(View::kWidth * controller_.layout().zoom * dpiScale_));
    height_ = 0;
    fit(width_, height_);
    keepOnScreen(width_, height_, nullptr); // a saved size that no longer fits opens within the screen
    askedWidth_ = width_;
    fittedHeight_ = view_.height();
}

Editor::~Editor() {
    *alive_ = false;
    std::erase(hookedEditors, this);
    if (hookedEditors.empty() && keyboardHook) {
        UnhookWindowsHookEx(keyboardHook);
        keyboardHook = nullptr;
    }
    if (hookedEditors.empty() && messageHook) {
        UnhookWindowsHookEx(messageHook);
        messageHook = nullptr;
    }
    view_.endTyping(false);
    syncFocus();
    if (resized_) { // the size is the user's, so the next instance opens at it
        userSettings.zoom = controller_.layout().zoom;
        writeUserSettings();
    }
    if (hwnd_) {
        KillTimer(hwnd_, kPollTimer);
        DestroyWindow(hwnd_);
    }
    if (--liveEditors == 0)
        UnregisterClassW(kClassName, moduleHandle());
}

void Editor::size(uint32_t &width, uint32_t &height) const {
    width = width_;
    height = height_;
}

float Editor::systemScale() { return GetDpiForSystem() / 96.0f; }

void Editor::setScale(double scale) {
    if (scale <= 0.0)
        return;
    const float dpiScale = static_cast<float>(scale);
    if (std::fabs(dpiScale - dpiScale_) < 1e-3f)
        return;
    const float previous = dpiScale_;
    dpiScale_ = dpiScale;
    uint32_t width = static_cast<uint32_t>(std::lround(width_ * dpiScale_ / previous));
    uint32_t height = 0;
    fit(width, height);
    keepOnScreen(width, height, hwnd_);
    askedWidth_ = width; // the host then sets it (setSize()), the zoom kept
    if (width != width_ || height != height_)
        controller_.requestEditorSize(width, height);
}

void Editor::fit(uint32_t &width, uint32_t &height) const {
    constrain(width, height, view_.height(), width_, height_);
}

void Editor::fitLayout() {
    // A window the host keeps at other proportions than the view's (maximized, say) would ask, from its width, for a
    // window far taller, held to the screen: the width the view is drawn at is its zoom, and only a change to its
    // proportions asks for another size.
    const float viewHeight = view_.height();
    if (viewHeight == fittedHeight_)
        return;
    uint32_t width = drawnWidth(width_, height_, fittedHeight_);
    uint32_t height = 0;
    fittedHeight_ = viewHeight;
    fit(width, height);
    keepOnScreen(width, height, hwnd_);
    askedWidth_ = width; // a size the screen held down is no new zoom when the host sets it
    if (width != width_ || height != height_)
        controller_.requestEditorSize(width, height);
}

void Editor::setZoom(float zoom) {
    const float wanted = View::kWidth * std::clamp(zoom, kMinZoom, kMaxZoom) * dpiScale_;
    uint32_t width = static_cast<uint32_t>(std::lround(wanted));
    uint32_t height = 0;
    fit(width, height);
    keepOnScreen(width, height, hwnd_);
    // Held down by the screen or the editor's widths, the zoom is what the size gives; else as asked.
    controller_.layout().zoom = width == static_cast<uint32_t>(std::lround(wanted))
                                    ? std::clamp(zoom, kMinZoom, kMaxZoom)
                                    : width / (View::kWidth * dpiScale_);
    resized_ = true;
    askedWidth_ = width; // the host then sets it (setSize()), the zoom kept
    fittedHeight_ = view_.height();
    if (width != width_ || height != height_)
        controller_.requestEditorSize(width, height);
}

bool Editor::setSize(uint32_t width, uint32_t height) {
    fit(width, height);
    width_ = width;
    height_ = height;
    fittedHeight_ = view_.height();
    // A size the editor asked for, held down to the screen or changed with the DPI, keeps the zoom as it was; a size
    // the host chose, as a window dragged, is the zoom now.
    if (width != askedWidth_) {
        const float zoom = width / (View::kWidth * dpiScale_);
        resized_ = resized_ || std::fabs(zoom - controller_.layout().zoom) > 1e-4f;
        controller_.layout().zoom = zoom;
        askedWidth_ = width;
    }
    if (hwnd_)
        SetWindowPos(hwnd_, nullptr, 0, 0, static_cast<int>(width), static_cast<int>(height),
                     SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
    return true;
}

bool Editor::attach(HWND parent) {
    if (hwnd_ || !parent)
        return false;
    CreateWindowExW(0, kClassName, L"FMVibe", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, 0, 0,
                    static_cast<int>(width_), static_cast<int>(height_), parent, nullptr, moduleHandle(), this);
    if (!hwnd_)
        return false;
    SetTimer(hwnd_, kPollTimer, kPollMs, nullptr);
    // Two fingers on a touchscreen pan what scrolls under them (WM_GESTURE); one finger stays the mouse, and pinching
    // and turning are left to the host.
    GESTURECONFIG gestures[] = {
        {GID_PAN, GC_PAN | GC_PAN_WITH_INERTIA,
         GC_PAN_WITH_SINGLE_FINGER_VERTICALLY | GC_PAN_WITH_SINGLE_FINGER_HORIZONTALLY | GC_PAN_WITH_GUTTER},
        {GID_ZOOM, 0, GC_ZOOM},
        {GID_ROTATE, 0, GC_ROTATE},
    };
    SetGestureConfig(hwnd_, 0, static_cast<UINT>(std::size(gestures)), gestures, sizeof(GESTURECONFIG));
    followDpi(); // on a monitor scaled unlike the primary one, in a host aware of it
    return true;
}

void Editor::followDpi() {
    const UINT dpi = hwnd_ ? GetDpiForWindow(hwnd_) : 0;
    if (dpi == 0)
        return;
    const float dpiScale = dpi / 96.0f;
    if (std::fabs(dpiScale - dpiScale_) < 1e-3f)
        return;
    const float previous = dpiScale_;
    dpiScale_ = dpiScale;
    uint32_t width = static_cast<uint32_t>(std::lround(width_ * dpiScale_ / previous));
    uint32_t height = 0;
    fit(width, height);
    keepOnScreen(width, height, hwnd_);
    askedWidth_ = width; // the host then sets it (setSize()), the zoom kept
    if (width != width_ || height != height_)
        controller_.requestEditorSize(width, height);
}

bool Editor::show(bool visible) {
    if (!hwnd_)
        return false;
    ShowWindow(hwnd_, visible ? SW_SHOWNA : SW_HIDE);
    return true;
}

LRESULT CALLBACK Editor::windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        auto *editor = static_cast<Editor *>(reinterpret_cast<CREATESTRUCTW *>(lParam)->lpCreateParams);
        editor->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(editor));
    }
    auto *editor = reinterpret_cast<Editor *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    return editor ? editor->handle(message, wParam, lParam) : DefWindowProcW(hwnd, message, wParam, lParam);
}

void Editor::tick() {
    lastPoll_ = GetTickCount64();
    // Ctrl let go, or pressed with the mouse over the editor: while the host has the keyboard no key message comes
    // here, and only the next mouse move would tell the view (whose grid shows while Ctrl is held). A press counts
    // only while a window of this process is in front, not Ctrl held in another application.
    const bool ctrl = GetAsyncKeyState(VK_CONTROL) < 0;
    DWORD front = 0;
    if (const HWND foreground = GetForegroundWindow())
        GetWindowThreadProcessId(foreground, &front);
    const bool ours = front == GetCurrentProcessId();
    const bool ctrlChanged = (!ctrl || (trackingLeave_ && ours)) && view_.setCtrl(ctrl);
    const bool polled = view_.poll(); // whatever Ctrl did, so params, the scope and the glides move on this tick
    if (ctrlChanged)
        invalidate();
    else if (polled)
        invalidate(view_.changedAreas());
}

LRESULT Editor::handle(UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_PAINT:
        paint();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
        width_ = LOWORD(lParam);
        height_ = HIWORD(lParam);
        if (target_)
            target_->Resize(D2D1::SizeU(width_, height_));
        invalidate();
        return 0;
    case WM_TIMER:
        if (wParam == kPollTimer)
            tick();
        return 0;
    case WM_DPICHANGED_AFTERPARENT: // the host's window went to a monitor scaled otherwise
        followDpi();
        return 0;
    case kPresetMessage:
        browsePreset(static_cast<PresetDialog>(wParam));
        return 0;
    case kTuningMessage:
        browseTuning(wParam != 0);
        return 0;
    case WM_MOUSEMOVE: {
        if (!trackingLeave_) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd_, 0};
            trackingLeave_ = TrackMouseEvent(&track) != FALSE;
        }
        const bool changed = view_.mouseMove(toView(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)), modifiers(wParam));
        updateCursor();
        if (changed) // else nothing to paint again: the poll timer paints what animates meanwhile
            invalidate();
        // Windows sends WM_TIMER only while no other message waits, so a mouse kept moving (cards dragged along the
        // row, nodes in the graph) holds the poll timer off: the moves poll in its place, as often as it would.
        if (GetTickCount64() - lastPoll_ >= kPollMs)
            tick();
        return 0;
    }
    case WM_MOUSELEAVE:
        trackingLeave_ = false;
        view_.mouseLeave();
        invalidate();
        return 0;
    case WM_LBUTTONDOWN:
        maskAltMenu(hwnd_); // Alt held for the drag: no menu once it is let go of
        SetCapture(hwnd_);
        view_.mouseDown(toView(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)), modifiers(wParam));
        syncFocus();
        updateCursor();
        invalidate();
        return 0;
    case WM_LBUTTONUP:
        view_.mouseUp(toView(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)), modifiers(wParam));
        if (GetCapture() == hwnd_)
            ReleaseCapture();
        updateCursor();
        invalidate();
        return 0;
    case WM_CAPTURECHANGED:
        // Capture taken away mid-drag (alt-tab, host dialog): the gesture ends where it is, but nothing is dropped
        // where the mouse happens to be. After a button-up, which let the capture go, there is no drag left.
        view_.cancelDrag();
        invalidate();
        return 0;
    case WM_LBUTTONDBLCLK:
        // Stands in for the second WM_LBUTTONDOWN, so capture like one: a key it presses
        // must still see its button-up.
        maskAltMenu(hwnd_);
        SetCapture(hwnd_);
        view_.doubleClick(toView(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)), modifiers(wParam));
        syncFocus();
        updateCursor();
        invalidate();
        return 0;
    case WM_MBUTTONDOWN:
    case WM_MBUTTONDBLCLK: // a quick second press is a press too
        maskAltMenu(hwnd_);
        SetCapture(hwnd_); // the drag goes on outside the window
        view_.middleDown(toView(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)));
        syncFocus();
        updateCursor();
        invalidate();
        return 0;
    case WM_MBUTTONUP:
        view_.middleUp(toView(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)));
        if (GetCapture() == hwnd_ && !(wParam & MK_LBUTTON)) // not from under a drag of the left button
            ReleaseCapture();
        updateCursor();
        invalidate();
        return 0;
    case WM_RBUTTONUP: {
        const std::shared_ptr<bool> alive = alive_; // the menu's modal loop may outlast the editor
        contextMenu(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        if (*alive)
            syncFocus();
        return 0;
    }
    case WM_MOUSEWHEEL: {
        maskAltMenu(hwnd_); // Alt+wheel zooms the SEQ roll's rows: no menu once Alt is let go of
        POINT p{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(hwnd_, &p);
        view_.wheel(toView(p.x, p.y), GET_WHEEL_DELTA_WPARAM(wParam) / static_cast<float>(WHEEL_DELTA),
                    modifiers(GET_KEYSTATE_WPARAM(wParam)));
        syncFocus();
        invalidate();
        return 0;
    }
    case WM_MOUSEHWHEEL: { // a tilted wheel, or a touchpad swiped across: to the right for more than 0
        maskAltMenu(hwnd_);
        POINT p{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(hwnd_, &p);
        view_.wheelAcross(toView(p.x, p.y), GET_WHEEL_DELTA_WPARAM(wParam) / static_cast<float>(WHEEL_DELTA));
        syncFocus();
        invalidate();
        return 0;
    }
    case WM_GESTURE: { // a touchscreen's two-finger pan (a precision touchpad's comes as the wheel instead)
        GESTUREINFO info{};
        info.cbSize = sizeof(info);
        const auto handle = reinterpret_cast<HGESTUREINFO>(lParam);
        if (!GetGestureInfo(handle, &info) || info.dwID != GID_PAN)
            break;
        POINT p{info.ptsLocation.x, info.ptsLocation.y}; // between the fingers, on the screen
        ScreenToClient(hwnd_, &p);
        const Point at = toView(p.x, p.y);
        if (info.dwFlags & GF_BEGIN) {
            if (GetCapture() == hwnd_) // what the first finger pressed ends (WM_CAPTURECHANGED), dropping nothing
                ReleaseCapture();
            touchPan_ = view_.touchPanBegin(at);
        } else if (touchPan_) {
            view_.touchPanMove(at);
        }
        if ((info.dwFlags & GF_END) && touchPan_) {
            view_.touchPanEnd(at);
            touchPan_ = false;
        }
        CloseGestureInfoHandle(handle);
        updateCursor();
        invalidate();
        return 0;
    }
    case WM_GETDLGCODE: // in a host's dialog, Enter, Escape and the arrows still come here
        return DLGC_WANTALLKEYS | DLGC_WANTCHARS;
    case WM_KEYDOWN:
        if (wParam == VK_CONTROL && view_.setCtrl(true)) // a graph's grid shows while Ctrl is held
            invalidate();
        if (key(wParam, lParam)) {
            syncFocus();
            invalidate();
            return 0;
        }
        break;
    case WM_KEYUP:
        if (wParam == VK_CONTROL && view_.setCtrl(false))
            invalidate();
        break;
    case WM_CHAR:
        if (view_.typing())
            return 0; // key() took the character already: not every host translates keys into WM_CHAR
        break;
    case WM_KILLFOCUS:
        if (view_.setCtrl(false)) // no key-up comes once the keyboard is gone
            invalidate();
        // Clicked away into the host: the value typed so far counts. (A dialog stays open, its keys taken off the
        // queue by the message hook.)
        hasKeyboard_ = false;
        keyboardFrom_ = nullptr;
        if (view_.typing()) {
            view_.endTyping(true);
            invalidate();
        }
        break;
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            updateCursor();
            return TRUE;
        }
        break;
    case WM_DESTROY:
        KillTimer(hwnd_, kPollTimer);
        target_.Reset();
        return 0;
    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
        hwnd_ = nullptr;
        return 0;
    }
    return DefWindowProcW(hwnd_, message, wParam, lParam);
}

float Editor::scale() const {
    return std::min(width_ / View::kWidth, height_ / view_.height());
}

Point Editor::toView(int x, int y) const {
    const float s = scale();
    const float offsetX = (width_ - View::kWidth * s) * 0.5f;
    const float offsetY = (height_ - view_.height() * s) * 0.5f;
    return {(x - offsetX) / s, (y - offsetY) / s};
}

void Editor::invalidate() {
    if (hwnd_)
        InvalidateRect(hwnd_, nullptr, FALSE);
}

void Editor::invalidate(const std::vector<Rect> &areas) {
    if (!hwnd_)
        return;
    const float s = scale();
    const float offsetX = (width_ - View::kWidth * s) * 0.5f;
    const float offsetY = (height_ - view_.height() * s) * 0.5f;
    for (const Rect &a : areas) { // in whole pixels, out from the area's edges
        const RECT r{static_cast<LONG>(std::floor(a.x * s + offsetX)), static_cast<LONG>(std::floor(a.y * s + offsetY)),
                     static_cast<LONG>(std::ceil(a.right() * s + offsetX)),
                     static_cast<LONG>(std::ceil(a.bottom() * s + offsetY))};
        InvalidateRect(hwnd_, &r, FALSE);
    }
}

void Editor::paint() {
    // What is to be painted: a few rects of the window (what View::changedAreas() moved), or the whole of it.
    std::vector<RECT> parts;
    if (const HRGN region = CreateRectRgn(0, 0, 0, 0)) {
        if (const int kind = GetUpdateRgn(hwnd_, region, FALSE); kind == SIMPLEREGION || kind == COMPLEXREGION) {
            const DWORD bytes = GetRegionData(region, 0, nullptr);
            std::vector<char> buffer(bytes);
            auto *data = reinterpret_cast<RGNDATA *>(buffer.data());
            if (bytes >= sizeof(RGNDATAHEADER) && GetRegionData(region, bytes, data) == bytes) {
                const auto *rects = reinterpret_cast<const RECT *>(data->Buffer);
                parts.assign(rects, rects + data->rdh.nCount);
            }
        }
        DeleteObject(region);
    }
    PAINTSTRUCT ps;
    BeginPaint(hwnd_, &ps);
    bool lost = false;
    bool fresh = false; // a new target holds nothing of the frame before
    if (!target_) {
        const D2D1_RENDER_TARGET_PROPERTIES props =
            D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), 96.0f, 96.0f);
        // It keeps each frame once shown, so a frame can repaint only part of it.
        resources_.factory()->CreateHwndRenderTarget(
            props,
            D2D1::HwndRenderTargetProperties(hwnd_, D2D1::SizeU(width_, height_), D2D1_PRESENT_OPTIONS_RETAIN_CONTENTS),
            target_.GetAddressOf());
        fresh = true;
    }
    if (target_) {
        const float s = scale();
        const float offsetX = (width_ - View::kWidth * s) * 0.5f, offsetY = (height_ - view_.height() * s) * 0.5f;
        // In the view's coordinates; the whole window when there are many parts, or one covers most of it.
        std::vector<Rect> areas;
        float covered = 0.0f;
        for (const RECT &r : parts) {
            areas.push_back({(r.left - offsetX) / s, (r.top - offsetY) / s, (r.right - r.left) / s,
                             (r.bottom - r.top) / s});
            covered += static_cast<float>((r.right - r.left) * (r.bottom - r.top));
        }
        const bool whole = fresh || parts.empty() || parts.size() > 8 ||
                           covered > 0.75f * static_cast<float>(width_) * static_cast<float>(height_);
        // The poll timer only fires once no input is waiting, so while the mouse moves, frames come from mouse moves
        // alone: give them fresh telemetry. A part takes the telemetry the poll found it changed by, so what lies
        // outside it, painted with the telemetry before, is still what the next poll compares with.
        if (whole)
            view_.refreshTelemetry();
        target_->BeginDraw();
        target_->SetTransform(D2D1::Matrix3x2F::Scale(s, s) * D2D1::Matrix3x2F::Translation(offsetX, offsetY));
        {
            Canvas canvas(target_.Get(), resources_);
            if (whole)
                view_.paint(canvas);
            else
                for (const Rect &area : areas)
                    view_.paint(canvas, area);
        }
        if (target_->EndDraw() == D2DERR_RECREATE_TARGET) {
            target_.Reset(); // device lost; recreated on the next paint, asked for below
            lost = true;
        }
    }
    EndPaint(hwnd_, &ps);
    // EndPaint takes the window as painted, though nothing showed: without another paint, a patch that stands
    // still would leave the editor blank.
    if (lost)
        invalidate();
}

namespace {

// A pencil from its tip at the lower left (the hot spot) up to the right, black outlined in white: Windows has no pen
// among its cursors. Made once, as a 32 x 32 monochrome cursor from its AND and XOR masks.
HCURSOR penCursor() {
    static const HCURSOR cursor = [] {
        constexpr int kSize = 32;
        BYTE andMask[kSize * kSize / 8], xorMask[kSize * kSize / 8];
        std::fill(std::begin(andMask), std::end(andMask), BYTE{0xFF}); // all transparent
        std::fill(std::begin(xorMask), std::end(xorMask), BYTE{0x00});
        const float tipX = 1.5f, tipY = 29.5f, endX = 25.5f, endY = 5.5f;
        const float dx = endX - tipX, dy = endY - tipY, length = std::sqrt(dx * dx + dy * dy);
        for (int y = 0; y < kSize; ++y)
            for (int x = 0; x < kSize; ++x) {
                const float px = x + 0.5f - tipX, py = y + 0.5f - tipY;
                const float along = (px * dx + py * dy) / length;      // from the tip toward the end
                const float across = std::abs(px * dy - py * dx) / length;
                if (along < -1.0f || along > length + 1.0f)
                    continue;
                const float radius = along < 7.0f ? std::max(along, 0.0f) / 7.0f * 3.0f : 3.0f; // its point, then its body
                const bool black = across <= radius && along >= 0.0f && along <= length &&
                                   !(along > 6.5f && along < 7.5f) && !(along > length - 4.0f && along < length - 3.0f);
                const bool white = !black && across <= radius + 1.3f;
                if (!black && !white)
                    continue;
                const int byte = (y * kSize + x) / 8;
                const BYTE bit = static_cast<BYTE>(0x80 >> (x % 8));
                andMask[byte] &= static_cast<BYTE>(~bit); // drawn
                if (white)
                    xorMask[byte] |= bit;
            }
        return CreateCursor(GetModuleHandleW(nullptr), 1, 30, kSize, kSize, andMask, xorMask);
    }();
    return cursor;
}

} // namespace

void Editor::updateCursor() {
    LPCWSTR id = IDC_ARROW;
    switch (view_.cursor()) {
    case CursorKind::Pen:
        if (const HCURSOR pen = penCursor()) {
            SetCursor(pen);
            return;
        }
        id = IDC_CROSS;
        break;
    case CursorKind::Arrow:
        id = IDC_ARROW;
        break;
    case CursorKind::Hand:
        id = IDC_HAND;
        break;
    case CursorKind::Vertical:
        id = IDC_SIZENS;
        break;
    case CursorKind::Horizontal:
        id = IDC_SIZEWE;
        break;
    case CursorKind::Move:
        id = IDC_SIZEALL;
        break;
    case CursorKind::Text:
        id = IDC_IBEAM;
        break;
    }
    SetCursor(LoadCursorW(nullptr, id));
}

// Keys come here while a value is typed or the preset browser is open (from the message hook), or when a host
// passes them on.
bool Editor::key(WPARAM key, LPARAM flags) {
    const bool ctrl = GetKeyState(VK_CONTROL) < 0;
    const bool shift = GetKeyState(VK_SHIFT) < 0;
    if (view_.typing()) {
        if (ctrl && key == 'A') {
            view_.typeKey(View::Key::SelectAll);
            return true;
        }
        if (ctrl && (key == 'C' || key == 'X')) {
            putOnClipboard(hwnd_, view_.copyText(key == 'X'));
            return true;
        }
        if (ctrl && key == 'V') {
            view_.pasteText(clipboardText(hwnd_));
            return true;
        }
        switch (key) {
        case VK_RETURN:
            view_.typeKey(View::Key::Enter);
            return true;
        case VK_ESCAPE:
            view_.typeKey(View::Key::Escape);
            return true;
        case VK_BACK:
            view_.typeKey(View::Key::Backspace);
            return true;
        case VK_DELETE:
            view_.typeKey(View::Key::Delete);
            return true;
        case VK_LEFT: // with Ctrl, a word at a time
            view_.typeKey(ctrl ? View::Key::WordLeft : View::Key::Left, shift);
            return true;
        case VK_RIGHT:
            view_.typeKey(ctrl ? View::Key::WordRight : View::Key::Right, shift);
            return true;
        case VK_HOME:
            view_.typeKey(View::Key::Home, shift);
            return true;
        case VK_END:
            view_.typeKey(View::Key::End, shift);
            return true;
        case VK_UP:
            view_.typeKey(View::Key::Up);
            return true;
        case VK_DOWN:
            view_.typeKey(View::Key::Down);
            return true;
        case VK_TAB:
            view_.typeKey(shift ? View::Key::BackTab : View::Key::Tab);
            return true;
        default: {
            // The character the key makes with the current layout and modifiers, if any. Flag 4
            // leaves the keyboard state alone, so dead keys still work for the host afterwards.
            BYTE state[256];
            wchar_t text[4];
            if (GetKeyboardState(state) &&
                ToUnicode(static_cast<UINT>(key), (static_cast<UINT>(flags) >> 16) & 0xFF, state, text, 4, 4) == 1)
                view_.typeChar(static_cast<char32_t>(text[0]));
            return true; // nothing else reaches the host while typing
        }
        }
    }
    // A dialog open over the editor: Enter confirms it, Escape cancels it. An open list or menu: Escape closes it.
    // Other keys go on to the host.
    if (dialogKeyFor(key))
        return view_.dialogKey(key == VK_RETURN ? View::Key::Enter : View::Key::Escape);
    if (ctrl && (key == 'Y' || (key == 'Z' && GetKeyState(VK_SHIFT) < 0))) {
        view_.redo();
        return true;
    }
    if (ctrl && key == 'Z') {
        view_.undo();
        return true;
    }
    // The SEQ view's: Ctrl+A picks every note, the arrows move those picked, Ctrl+C, Ctrl+X and Ctrl+V copy, cut and
    // paste them, and Ctrl+D duplicates them.
    if (const std::optional<View::Key> seq = seqKeyOf(key, ctrl))
        return view_.seqKey(*seq, shift);
    return false;
}

std::optional<View::Key> Editor::seqKeyOf(WPARAM key, bool ctrl) {
    if (ctrl)
        return key == 'A'   ? std::optional(View::Key::SelectAll)
               : key == 'C' ? std::optional(View::Key::Copy)
               : key == 'X' ? std::optional(View::Key::Cut)
               : key == 'V' ? std::optional(View::Key::Paste)
               : key == 'D' ? std::optional(View::Key::Duplicate)
                            : std::nullopt;
    switch (key) {
    case VK_LEFT:
        return View::Key::Left;
    case VK_RIGHT:
        return View::Key::Right;
    case VK_UP:
        return View::Key::Up;
    case VK_DOWN:
        return View::Key::Down;
    case VK_DELETE:
        return View::Key::Delete;
    default:
        return std::nullopt;
    }
}

// Ctrl+Z undoes, Ctrl+Y or Ctrl+Shift+Z redoes, while the mouse is over the editor in the active
// window, so the host's own shortcuts work everywhere else; so do the SEQ view's keys (see View::seqKey()), Ctrl+A,
// Ctrl+C, Ctrl+X, Ctrl+V, Ctrl+D, the arrows and Delete, when it takes them. A shortcut's key going up is taken too.
bool Editor::shortcut(WPARAM key, bool up) {
    const bool undoKey = key == 'Z' || key == 'Y';
    if (!undoKey && key != 'A' && key != 'C' && key != 'X' && key != 'V' && key != 'D' && key != VK_LEFT && key != VK_RIGHT && key != VK_UP &&
        key != VK_DOWN && key != VK_DELETE)
        return false;
    if (up) {
        const bool taken = shortcutKey_ == key;
        if (taken)
            shortcutKey_ = 0;
        return taken;
    }
    const bool ctrl = GetKeyState(VK_CONTROL) < 0;
    if (!hwnd_ || view_.typing() || (undoKey && !ctrl) || GetKeyState(VK_MENU) < 0 || !IsWindowVisible(hwnd_) ||
        GetForegroundWindow() != GetAncestor(hwnd_, GA_ROOT))
        return false;
    POINT p;
    GetCursorPos(&p);
    const HWND under = WindowFromPoint(p);
    if (under != hwnd_ && !IsChild(hwnd_, under))
        return false;
    if (!undoKey) { // the SEQ view's, if it takes it
        const std::optional<View::Key> seq = seqKeyOf(key, ctrl);
        if (!seq || !view_.seqKey(*seq, GetKeyState(VK_SHIFT) < 0))
            return false;
    } else if (key == 'Y' || GetKeyState(VK_SHIFT) < 0) {
        view_.redo();
    } else {
        view_.undo();
    }
    shortcutKey_ = key;
    invalidate();
    return true;
}

// While a value is typed, a key for the window around the editor comes here straight off the queue, as
// WM_KEYDOWN would bring it, and the host's loop never sees it; nor the key going up.
bool Editor::typedKey(const MSG &msg) {
    if (!hwnd_ || !msg.hwnd)
        return false;
    const auto code = static_cast<uint8_t>(msg.wParam);
    if (msg.message != WM_KEYUP && !keysFor(msg.hwnd)) // a key taken here goes up here, wherever the mouse went since
        return false;
    switch (msg.message) {
    case WM_KEYDOWN:
        if (!(view_.typing() || dialogKeyFor(msg.wParam)) || isModifier(msg.wParam))
            return false;
        typedKeys_.set(code);
        key(msg.wParam, msg.lParam);
        syncFocus();
        invalidate();
        return true;
    case WM_KEYUP:
        if (!typedKeys_.test(code))
            return false;
        typedKeys_.reset(code);
        return true;
    case WM_CHAR:
        return view_.typing(); // key() took the character already
    default:
        return false;
    }
}

// Whether a dialog or an open list or menu takes the key (see View::dialogKey()): Enter and Escape for a dialog,
// Escape for a list or menu while nothing is dragged (else the key goes on to the host).
bool Editor::dialogKeyFor(WPARAM key) const {
    return (view_.dialogOpen() && (key == VK_RETURN || key == VK_ESCAPE)) ||
           (key == VK_ESCAPE && view_.popupTakesEscape());
}

// A key sent to this editor, or to the host's window around it. Where that window shows other editors too (a host may
// show several plugins in one), a key sent to one of them is that one's, and one sent to the window itself is for the
// editor being typed in or else the one under the mouse: Enter pressed elsewhere doesn't answer a question open here.
bool Editor::keysFor(HWND to) const {
    if (to == hwnd_ || IsChild(hwnd_, to))
        return true;
    const HWND root = GetAncestor(hwnd_, GA_ROOT);
    if (GetAncestor(to, GA_ROOT) != root)
        return false;
    bool alone = true;
    for (const Editor *other : hookedEditors) {
        if (other == this || !other->hwnd_)
            continue;
        if (to == other->hwnd_ || IsChild(other->hwnd_, to))
            return false;
        alone = alone && GetAncestor(other->hwnd_, GA_ROOT) != root;
    }
    if (alone || view_.typing())
        return true;
    POINT p;
    GetCursorPos(&p);
    const HWND under = WindowFromPoint(p);
    return under == hwnd_ || IsChild(hwnd_, under);
}

void Editor::syncFocus() {
    if (!hwnd_)
        return;
    if (wantsKeyboard() && !hasKeyboard_) {
        keyboardFrom_ = SetFocus(hwnd_);
        hasKeyboard_ = GetFocus() == hwnd_;
    } else if (!wantsKeyboard() && hasKeyboard_) {
        hasKeyboard_ = false;
        // Back to whoever had it, or else to the host's window around the editor.
        HWND to = keyboardFrom_ && IsWindow(keyboardFrom_) ? keyboardFrom_ : GetAncestor(hwnd_, GA_ROOT);
        keyboardFrom_ = nullptr;
        if (to && to != hwnd_)
            SetFocus(to);
    }
}

void Editor::choosePreset(PresetDialog dialog) {
    if (hwnd_)
        PostMessageW(hwnd_, kPresetMessage, static_cast<WPARAM>(dialog), 0);
}

void Editor::chooseTuning(bool mapping) {
    if (hwnd_)
        PostMessageW(hwnd_, kTuningMessage, mapping ? 1 : 0, 0);
}

namespace {

// The shell's file dialog, opened in `folder` every time (or where it was left, with none). (An OPENFILENAME's initial
// folder gives way to the folder the host's last file dialog was left in, whatever plugin opened it.) It lists the files
// `pattern` matches (`*.fmv`, or several apart by semicolons), as `kinds` names them, or all. The path picked, empty if the
// user cancels; nullopt where the dialog can't run on this thread (COM set up for another apartment, say), for the older
// one instead. With `multiple`, an open dialog takes several files, every one picked coming back.
std::optional<std::vector<std::wstring>> shellFileDialog(HWND owner, bool save, const std::wstring &folder,
                                                         const std::wstring &name, const std::wstring &title,
                                                         const std::wstring &kinds, const std::wstring &pattern,
                                                         const std::wstring &all, bool multiple = false) {
    multiple = multiple && !save;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(com))
        return std::nullopt;
    struct Uninit {
        ~Uninit() { CoUninitialize(); }
    } uninit;
    IFileDialog *dialog = nullptr;
    if (FAILED(CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dialog))))
        return std::nullopt;
    const COMDLG_FILTERSPEC types[] = {{kinds.c_str(), pattern.c_str()}, {all.c_str(), L"*.*"}};
    dialog->SetFileTypes(2, types);
    if (pattern == L"*.fmv") // a preset's: a name typed without it takes it
        dialog->SetDefaultExtension(L"fmv");
    dialog->SetTitle(title.c_str());
    FILEOPENDIALOGOPTIONS options = 0;
    dialog->GetOptions(&options);
    options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR |
               (save ? FOS_OVERWRITEPROMPT : FOS_FILEMUSTEXIST) | (multiple ? FOS_ALLOWMULTISELECT : 0);
    dialog->SetOptions(options);
    if (!folder.empty()) {
        IShellItem *start = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&start)))) {
            dialog->SetFolder(start);
            start->Release();
        }
    }
    if (!name.empty())
        dialog->SetFileName(name.c_str());
    std::vector<std::wstring> paths;
    auto take = [&](IShellItem *item) {
        PWSTR picked = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &picked))) {
            paths.emplace_back(picked);
            CoTaskMemFree(picked);
        }
    };
    if (SUCCEEDED(dialog->Show(owner))) {
        IFileOpenDialog *open = nullptr;
        IShellItemArray *results = nullptr;
        if (multiple && SUCCEEDED(dialog->QueryInterface(IID_PPV_ARGS(&open))) &&
            SUCCEEDED(open->GetResults(&results))) {
            DWORD count = 0;
            results->GetCount(&count);
            for (DWORD n = 0; n < count; ++n) {
                IShellItem *item = nullptr;
                if (SUCCEEDED(results->GetItemAt(n, &item))) {
                    take(item);
                    item->Release();
                }
            }
            results->Release();
        } else {
            IShellItem *result = nullptr;
            if (SUCCEEDED(dialog->GetResult(&result))) {
                take(result);
                result->Release();
            }
        }
        if (open)
            open->Release();
    }
    dialog->Release();
    return paths;
}

} // namespace

void Editor::browsePreset(PresetDialog what) {
    const bool save = what == PresetDialog::Save, sysex = what == PresetDialog::ImportDx7;
    const ModalGuard guard(alive_); // the dialogs below run modal loops
    // Both start in the preset folder (the scan makes it if need be); saving suggests the preset's name.
    PresetStore &store = controller_.presetStore();
    store.rescanPresets();
    const std::wstring folder = store.presetFolder();
    const std::wstring name = save && store.presetIndex() >= 0 ? widen(store.presetName()) : std::wstring();
    const std::wstring title =
        widen(tr(save ? Str::DialogSavePreset : sysex ? Str::DialogImportDx7 : Str::DialogLoadPreset));
    // A preset's file, or a DX7 sysex file to import (see PluginCore::importDx7()); then any file.
    const std::wstring kinds = widen(tr(sysex ? Str::DialogDx7Files : Str::DialogPresetFiles));
    const std::wstring all = widen(tr(Str::DialogAllFiles));
    // Sysex files are imported several at a time.
    std::optional<std::vector<std::wstring>> picked =
        shellFileDialog(hwnd_, save, folder, name, title, kinds, sysex ? L"*.syx" : L"*.fmv", all, sysex);
    if (!guard.alive())
        return;
    if (!picked) { // the older dialog, which starts there unless the host's last dialog was left elsewhere
        // Filter pairs are NUL-separated, and the list ends with a double NUL (the last one the string's own).
        const std::wstring filter =
            kinds + L'\0' + (sysex ? L"*.syx" : L"*.fmv") + L'\0' + all + L'\0' + L"*.*" + L'\0';
        // Room for many files' names: several come back as their folder and then each name, NUL after each and a
        // second NUL at the end; one as its path.
        std::vector<wchar_t> path(sysex ? 32768 : MAX_PATH, L'\0');
        wcsncpy_s(path.data(), path.size(), name.c_str(), _TRUNCATE);
        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = hwnd_;
        dialog.lpstrFilter = filter.c_str();
        dialog.lpstrFile = path.data();
        dialog.nMaxFile = static_cast<DWORD>(path.size());
        dialog.lpstrInitialDir = folder.empty() ? nullptr : folder.c_str();
        dialog.lpstrDefExt = sysex ? L"syx" : L"fmv";
        dialog.lpstrTitle = title.c_str();
        dialog.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST) |
                       (sysex ? OFN_ALLOWMULTISELECT | OFN_EXPLORER : 0);
        const bool ok = save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog);
        if (!guard.alive())
            return;
        picked.emplace();
        if (ok) {
            const std::wstring first(path.data());
            std::vector<std::wstring> names;
            for (const wchar_t *at = path.data() + first.size() + 1; sysex && *at; at += wcslen(at) + 1)
                names.emplace_back(at);
            if (names.empty())
                picked->push_back(first);
            for (const std::wstring &file : names)
                picked->push_back(first + (first.ends_with(L'\\') ? L"" : L"\\") + file); // a drive's root ends in one
        }
    }
    if (picked->empty() || picked->front().empty())
        return;
    if (sysex) {
        // Into a folder an earlier import made: the editor's confirm dialog asks first, and imports them.
        if (!view_.askImportOverwrite(*picked)) {
            const std::string said = View::importDx7Said(store.importDx7(*picked), picked->size());
            if (!said.empty() && guard.alive())
                MessageBoxW(hwnd_, widen(said).c_str(), L"FMVibe", MB_ICONWARNING);
        }
    } else if (save) {
        if (!store.savePreset(picked->front()))
            MessageBoxW(hwnd_, widen(tr(Str::DialogWriteFailed)).c_str(), L"FMVibe", MB_ICONWARNING);
    } else if (!store.loadPreset(picked->front())) {
        MessageBoxW(hwnd_, widen(tr(Str::DialogNotPreset)).c_str(), L"FMVibe", MB_ICONWARNING);
    }
    if (guard.alive())
        invalidate();
}

// A scale or tuning, or a keyboard mapping, into the patch: the dialog starts where it was left last.
void Editor::browseTuning(bool mapping) {
    const ModalGuard guard(alive_);
    const std::wstring title = widen(tr(mapping ? Str::DialogLoadMapping : Str::DialogLoadTuning));
    const std::wstring kinds = widen(tr(mapping ? Str::DialogMappingFiles : Str::DialogTuningFiles));
    const std::wstring pattern = mapping ? L"*.kbm" : L"*.scl;*.ascl;*.tun";
    const std::wstring all = widen(tr(Str::DialogAllFiles));
    std::optional<std::wstring> picked;
    if (std::optional<std::vector<std::wstring>> shell = shellFileDialog(hwnd_, false, {}, {}, title, kinds, pattern, all))
        picked = shell->empty() ? std::wstring() : shell->front();
    if (!guard.alive())
        return;
    if (!picked) { // the older dialog
        const std::wstring filter = kinds + L'\0' + pattern + L'\0' + all + L'\0' + L"*.*" + L'\0';
        wchar_t path[MAX_PATH] = L"";
        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = hwnd_;
        dialog.lpstrFilter = filter.c_str();
        dialog.lpstrFile = path;
        dialog.nMaxFile = MAX_PATH;
        dialog.lpstrTitle = title.c_str();
        dialog.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_FILEMUSTEXIST;
        const bool ok = GetOpenFileNameW(&dialog);
        if (!guard.alive())
            return;
        picked = ok ? std::wstring(path) : std::wstring();
    }
    if (picked->empty())
        return;
    if (const std::optional<std::string> why = controller_.loadTuningFile(*picked))
        MessageBoxW(hwnd_, widen(*why).c_str(), L"FMVibe", MB_ICONWARNING);
    if (guard.alive())
        invalidate();
}

void Editor::contextMenu(int x, int y) {
    const std::vector<MenuItem> items = view_.contextMenu(toView(x, y));
    if (items.empty())
        return;
    HMENU menu = CreatePopupMenu();
    for (const MenuItem &item : items) {
        if (item.command == 0)
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        else
            AppendMenuW(menu, MF_STRING | (item.checked ? MF_CHECKED : MF_UNCHECKED),
                        static_cast<UINT_PTR>(item.command), widen(item.label).c_str());
    }
    POINT screen{x, y};
    ClientToScreen(hwnd_, &screen);
    const ModalGuard guard(alive_); // the menu runs a modal loop
    const int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, screen.x, screen.y, 0,
                                       hwnd_, nullptr);
    DestroyMenu(menu);
    if (!guard.alive())
        return;
    if (command > 0)
        view_.menuCommand(command);
    invalidate();
}

} // namespace fmvibe::gui
