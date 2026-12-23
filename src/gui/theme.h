#pragma once

// The editor's look: the color themes the settings pick from, the colors of the one being painted, and the glow
// of the graphs' curves. Like layout.h, icons.h and routing.h, it is shared by the editor's own files only (see
// view.cpp), in namespace detail.

#include "view.h"

#include <cmath>
#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>

namespace fmvibe::gui::detail {

// --- Look.

// The scales every corner and every piece of text keep to. A corner is one of four radii, by what it rounds; the
// rings and outlines drawn around something take its radius plus how far out they are, so their corners stay concentric.
constexpr float kRadiusMark = 3.0f;    // small marks: tags, chips in a cell, meters, tracks and thin bars
constexpr float kRadiusControl = 5.0f; // buttons, switches, lists' buttons, fields, menu rows, graph nodes
constexpr float kRadiusCard = 8.0f;    // cards, displays, menus, tooltips and the view tabs
constexpr float kRadiusPanel = 12.0f;  // the panels and the dialogs
// Text comes in five sizes (the name in the title bar apart). A name fitted to its room may be drawn smaller.
// How a dimmed control, or a switched-off card's or page's contents, is drawn: at this opacity over what is under it,
// the same wherever something is dimmed.
constexpr float kDimOpacity = 0.4f;
// A control that works but does nothing for now (a macro's knob and name, and a source's handle, while it modulates
// nothing; an LFO's Phase while notes don't start the LFO there) is drawn fainter, but less so: still to be found and
// read in every theme.
constexpr float kIdleOpacity = 0.65f;
constexpr float kIdleHandleOpacity = 0.45f;
// A light flat theme's knobs (Porcelain's) are pale tints on white already: dimmed as far, they all but vanish, so an
// idle one there is dimmed less (see idleOpacity()).
constexpr float kIdleOpacityPale = 0.85f;
// The note source's and velocity's curves behind their readouts in the keyboard strip, once they modulate something
// (faint until then, as their handles are): lit, but still under the text drawn over them.
constexpr float kLiveCurveOpacity = 0.8f;
// A tab's two marks, in its upper right. A filled dot: what it shows is at work and heard (FX while an effect in the
// line is switched on, SEQ while the sequencer is, a node's tab while the node sounds out). A ring, as a modulated
// knob has: one of the tab's controls is modulated (an operator page's tabs, shown or hidden).
constexpr float kTabDotRadius = 2.0f;
constexpr float kTabRingRadius = 2.25f, kTabRingWidth = 1.0f;

constexpr float kTextSmall = 9.0f;     // axis ticks, units, readouts on displays, graph nodes' names
constexpr float kTextLabel = 10.5f;    // knob labels, switches, buttons, hints
constexpr float kTextBody = 11.0f;     // card titles (bold, title case), list and menu rows, fields
constexpr float kTextValue = 13.0f;    // the header's values, the matrix's and the routing graph's names, messages
constexpr float kTextHeading = 15.0f;  // dialog titles, an operator's letter, big numbers
constexpr float kTextLogo = 22.0f;     // "FMVibe" in the title bar

struct Palette {
    const char *name; // as the settings keep it
    Str label;        // as the settings dialog shows it
    Color background, panel, raised, border, track, knobBody;
    Color text, dim, faint;
    Color accent;    // operators and FM routing
    Color filter;    // filters and what feeds them
    Color fx;        // effects
    // One per source place, whichever type it holds, per macro, the note source's, the wheel's, velocity's, the
    // pitch bend's (much as the filters' color, in which its wheel was drawn before it was a source) and one per operator
    // (near its node's color in the flat themes).
    Color sources[kAllSources];
    Color card;      // effect and source cards
    Color display;   // the wells graphs are drawn in
    Color headerTop, headerBottom;
    Color whiteKey, whiteKeyHover, blackKey, blackKeyHover, keyLabel;
    // Each type of effect in a color of its own, by FxType (None: the effects' color): shaper red, delay
    // blue, DJ EQ amber, parametric EQ orange, filter purple, compressor green, three-band teal, reverb indigo,
    // phaser pink, flanger lime, frequency shifter cyan, phase disperser slate blue, widener fuchsia, amp tweed gold,
    // utility a neutral gray, chorus periwinkle, Lo-Fi a dusty rose.
    Color fxTypes[static_cast<int>(FxType::Count)];
    // A split's bands, low, middle and high: from cool and darker to warm and lighter, so they part by lightness too.
    Color bands[3];
    // How it draws beyond its colors. Left out, a theme draws as Midnight and Light do: outlined cards and controls,
    // the accent for every knob and operator, switches lit with a tint.
    // `flat` is Spectrum's and Porcelain's look: cards in the cards' plain color, outlined only under the mouse,
    // a knob's arc (and its track, faintly) in the color of the card it is on (a modulation ring of a like color told
    // apart from it, see ringColor()) and its pointer a dot; switches filled
    // solid with their color when lit, set in a well; list buttons, menus and the other controls without outlines;
    // + SOURCE and the other add buttons as filled pills, the cards that add one filled faintly; each operator in a
    // color of its own (ops); routing nodes on a soft shadow (nodeTop down to nodeBottom), the effects graph's
    // filled with a tint of their color.
    bool flat = false;
    Color ops[kOps]{};         // A to F: its node, its tab and the routes it sends
    float cardTint = 0.0f;     // how strongly a card shows its color while tinted
    Color nodeTop{}, nodeBottom{};
    float capShadow = 0.0f;    // a shadow under each knob cap, this dark
    float panelShadow = 0.0f;  // a soft shadow under the panels and the tab shown, this dark, which then go unoutlined
    float cardShadow = 0.0f;   // a soft shadow under the effect and source cards, this dark
    // Where the contrast slider (EditorSettings::contrast) shows the theme as it is drawn here: softer below, and more
    // contrasty above where it is under 1 (see withContrast()).
    float contrastAsIs = 1.0f;
};
static_assert(static_cast<int>(FxType::Count) == 19, "a color for each effect type in every theme");

// The themes the settings pick from, by name; the first is the default.
inline constexpr Palette kThemes[] = {
    // Its surfaces four steps of one blue-grey (the window, the panels, the cards and the displays' wells), its text in
    // three greys, each at 4.5 : 1 or more on all of them.
    {"Spectrum", Str::ThemeSpectrum, // flat on a deep blue indigo, each operator in a color of its own
     Color::hex(0x0B0C11), Color::hex(0x12131A), Color::hex(0x1C1D28), Color::hex(0x23252F), Color::hex(0x282C3E),
     Color::hex(0x21232E),
     Color::hex(0xE6E8F0), Color::hex(0x969BAD), Color::hex(0x858AA0),
     Color::hex(0x7C8CFF), Color::hex(0xC9A8FF), Color::hex(0xFFB86B),
     {Color::hex(0x4FC3F7), Color::hex(0xFF7A8A), Color::hex(0xC6E85A), Color::hex(0xB49CFF),
      Color::hex(0xFFC857), Color::hex(0x4FE0A8), Color::hex(0xFF6B6B), Color::hex(0xF08CE8),
      Color::hex(0x3ED6C1), Color::hex(0xF5E05A), Color::hex(0x9C8CFF), Color::hex(0xFFA3B5),
      Color::hex(0x6EE0F0), Color::hex(0x9EF0A0), Color::hex(0x6EA8FF), Color::hex(0xFFB070),
      Color::hex(0x71ADF9), Color::hex(0xFFAA9E), Color::hex(0xB4EC79), Color::hex(0xD8B2FF),
      Color::hex(0xFFF57B), Color::hex(0x6DE5D5), Color::hex(0xFFAB8F), Color::hex(0xF4ACDC),
      Color::hex(0x5BCEDC), Color::hex(0xE9F77C), Color::hex(0xCFB0FF), Color::hex(0xFFB7B2),
      Color::hex(0x8ECEF3), Color::hex(0xBDF5CC), Color::hex(0x92A2FF), Color::hex(0xFFDF94),
      Color::hex(0xFF6A55), Color::hex(0xE8A33A), Color::hex(0xA6E05A), Color::hex(0x2FBF9A),
      Color::hex(0x8FD3FF), Color::hex(0x7C8CFF), Color::hex(0xDDB0FF), Color::hex(0xFF5C9A),
      Color::hex(0xDEE1EE), Color::hex(0xB8C0FF), Color::hex(0xE2B59C), Color::hex(0xC9A8FF),
      Color::hex(0x8A98FF), Color::hex(0xFF9470), Color::hex(0x52DCC9), Color::hex(0xF7CB66),
      Color::hex(0xFF74AA), Color::hex(0xB2E670)},
     Color::hex(0x1E202D), Color::hex(0x0C0D13), Color::hex(0x12131A), Color::hex(0x0D0E14),
     Color::hex(0xD7D9E6), Color::hex(0xC1C4D6), Color::hex(0x1C1D28), Color::hex(0x323648), Color::hex(0x575C6E),
     {Color::hex(0xFFB86B), Color::hex(0xFF6B6B), Color::hex(0x4FC3F7), Color::hex(0xF5C04A), Color::hex(0xFF8A5C),
      Color::hex(0xC9A8FF), Color::hex(0x4FE0A8), Color::hex(0x3ED6C1), Color::hex(0x7C8CFF), Color::hex(0xFF5C9A),
      Color::hex(0xA6E05A), Color::hex(0x6EE0F0), Color::hex(0x8FB0D6), Color::hex(0xF08CE8),
      Color::hex(0x3ED6C1), Color::hex(0xE8C27A), Color::hex(0xA8ABB8), Color::hex(0x9DB4FF),
      Color::hex(0xE39A8F)},
     {Color::hex(0x6E9BFF), Color::hex(0x7FD87F), Color::hex(0xFFB86B)},
     true,
     {Color::hex(0x7C8CFF), Color::hex(0xFF8A5C), Color::hex(0x3ED6C1), Color::hex(0xF5C04A), Color::hex(0xFF5C9A),
      Color::hex(0xA6E05A)},
     0.10f, Color::hex(0x282B3B), Color::hex(0x20222E)},
    {"Porcelain", Str::ThemePorcelain, // Spectrum in light: white panels lifted off a cool gray by soft shadows
     Color::hex(0xECEEF2), Color::hex(0xFFFFFF), Color::hex(0xEEF1F5), Color::hex(0xE3E6EB), Color::hex(0xE7EAEF),
     Color::hex(0xFFFFFF),
     Color::hex(0x1A1D24), Color::hex(0x5D6472), Color::hex(0x8E95A2),
     Color::hex(0x2F5BFF), Color::hex(0x7A4DFF), Color::hex(0xD46E2C),
     {Color::hex(0x0E9BC4), Color::hex(0xE2546A), Color::hex(0x759612), Color::hex(0x7A4DFF),
      Color::hex(0xCF8400), Color::hex(0x0E8F6E), Color::hex(0xD64545), Color::hex(0xB03FC4),
      Color::hex(0x0F8F85), Color::hex(0xB08A0B), Color::hex(0x6A45E0), Color::hex(0xD6406A),
      Color::hex(0x0A8FAA), Color::hex(0x3E8E3E), Color::hex(0x2F5BFF), Color::hex(0xD46E2C),
      Color::hex(0x0C5BA3), Color::hex(0xDD4535), Color::hex(0x42760E), Color::hex(0x9529FF),
      Color::hex(0xAB9800), Color::hex(0x0B6E6E), Color::hex(0xCB542D), Color::hex(0xAB349F),
      Color::hex(0x0C5E6F), Color::hex(0x8C8E09), Color::hex(0x7F26DB), Color::hex(0xC72B30),
      Color::hex(0x085388), Color::hex(0x337544), Color::hex(0x150BFF), Color::hex(0xB78325),
      Color::hex(0xC2453F), Color::hex(0xB5822F), Color::hex(0x9A9420), Color::hex(0x5E9A4E),
      Color::hex(0x3E9A90), Color::hex(0x4F7FC2), Color::hex(0x6E68C2), Color::hex(0xA066C2),
      Color::hex(0x3A404C), Color::hex(0x6A85FF), Color::hex(0x8A6A4A), Color::hex(0x9A4DD6),
      Color::hex(0x2A52E6), Color::hex(0xD9541A), Color::hex(0x0A9488), Color::hex(0xB07A00),
      Color::hex(0xD0236E), Color::hex(0x4E8A0E)},
     Color::hex(0xFFFFFF), Color::hex(0xF0F2F6), Color::hex(0xFFFFFF), Color::hex(0xFAFBFC),
     Color::hex(0xFFFFFF), Color::hex(0xEDF0F5), Color::hex(0x1A1D24), Color::hex(0x3A3F4B), Color::hex(0x8A91A0),
     {Color::hex(0xD46E2C), Color::hex(0xD64545), Color::hex(0x2F5BFF), Color::hex(0xCF8400), Color::hex(0xD46E2C),
      Color::hex(0x7A4DFF), Color::hex(0x0E8F6E), Color::hex(0x0F8F85), Color::hex(0x4F52E8), Color::hex(0xD6406A),
      Color::hex(0x759612), Color::hex(0x0A8FAA), Color::hex(0x3F6E99), Color::hex(0xB03FC4),
      Color::hex(0x0F8F85), Color::hex(0xA07020), Color::hex(0x6A707C), Color::hex(0x4A6FD0),
      Color::hex(0xB0503F)},
     {Color::hex(0x2F67D0), Color::hex(0x3C9A4C), Color::hex(0xC27A1E)},
     true,
     {Color::hex(0x2F5BFF), Color::hex(0xD9541A), Color::hex(0x0A9488), Color::hex(0xB07A00), Color::hex(0xD0236E),
      Color::hex(0x4E8A0E)},
     0.07f, Color::hex(0xFFFFFF), Color::hex(0xF2F4F7), 0.22f, 0.06f, 0.07f},
    {"Midnight", Str::ThemeMidnight,
     Color::hex(0x0D0F13), Color::hex(0x161920), Color::hex(0x1F232C), Color::hex(0x272C36), Color::hex(0x2D323D),
     Color::hex(0x252A35),
     Color::hex(0xE8EBF2), Color::hex(0x8D94A5), Color::hex(0x4A5162),
     Color::hex(0x8EA2FF), Color::hex(0xC084FC), Color::hex(0xFB923C),
     {Color::hex(0x38BDF8), Color::hex(0xF472B6), Color::hex(0xA3E635), Color::hex(0x818CF8),
      Color::hex(0xFBBF24), Color::hex(0x34D399), Color::hex(0xF87171), Color::hex(0xE879F9),
      Color::hex(0x2DD4BF), Color::hex(0xFDE047), Color::hex(0xA78BFA), Color::hex(0xFDA4AF),
      Color::hex(0x67E8F9), Color::hex(0x86EFAC), Color::hex(0x60A5FA), Color::hex(0xFDBA74),
      Color::hex(0x5AA1F9), Color::hex(0xF793AE), Color::hex(0x8CEA55), Color::hex(0xB1A3FA),
      Color::hex(0xFCF647), Color::hex(0x51D9CA), Color::hex(0xFAAD93), Color::hex(0xFB9BEF),
      Color::hex(0x4BC8DA), Color::hex(0xF0FD6A), Color::hex(0xD5ADFB), Color::hex(0xFDBDB4),
      Color::hex(0x89D1FA), Color::hex(0xA6F3D5), Color::hex(0x839AFB), Color::hex(0xFEE597),
      Color::hex(0xFB7A70), Color::hex(0xFDBA74), Color::hex(0xFDE68A), Color::hex(0xBEF264),
      Color::hex(0x6EE7B7), Color::hex(0x67E8F9), Color::hex(0xA5B4FC), Color::hex(0xF0ABFC),
      Color::hex(0xE2E8F0), Color::hex(0xB8C4FF), Color::hex(0xFF9E7A), Color::hex(0xC084FC),
      Color::hex(0x8EA2FF), Color::hex(0xFB9A6B), Color::hex(0x4FD8C4), Color::hex(0xF5C65A),
      Color::hex(0xF9689F), Color::hex(0xB0E25F)},
     Color::hex(0x1A1D25), Color::hex(0x101217), Color::hex(0x1A1E26), Color::hex(0x12151B),
     Color::hex(0xE4E7EE), Color::hex(0xCDD3DF), Color::hex(0x07090D), Color::hex(0x262C38), Color::hex(0x4A5162),
     {Color::hex(0xFB923C), Color::hex(0xF87171), Color::hex(0x60A5FA), Color::hex(0xFBBF24), Color::hex(0xFB923C),
      Color::hex(0xC084FC), Color::hex(0x34D399), Color::hex(0x2DD4BF), Color::hex(0x818CF8), Color::hex(0xF472B6),
      Color::hex(0xA3E635), Color::hex(0x22D3EE), Color::hex(0xCBD5E1), Color::hex(0xE879F9),
      Color::hex(0x2DD4BF), Color::hex(0xE0B878), Color::hex(0xA8A8AD), Color::hex(0x93B4FD),
      Color::hex(0xF0A898)},
     {Color::hex(0x6AA3F0), Color::hex(0x4CC9B0), Color::hex(0xEFB46F)},
     false, {}, 0.0f, {}, {}, 0.0f, 0.0f, 0.0f, 0.9f}, // as drawn at 90 % contrast, more contrasty above
    {"Light", Str::ThemeLight, // crisp: white cards and knob caps on a cool gray, with deep, saturated colors
     Color::hex(0xD5DAE3), Color::hex(0xF3F5F8), Color::hex(0xE4E8EF), Color::hex(0xC3CAD6), Color::hex(0xCDD3DD),
     Color::hex(0xFFFFFF),
     Color::hex(0x0F131B), Color::hex(0x444C5D), Color::hex(0x878FA0),
     Color::hex(0x3346D3), Color::hex(0x8A2BE2), Color::hex(0xDD4F07),
     {Color::hex(0x0274B8), Color::hex(0xD0216D), Color::hex(0x4F8A0B), Color::hex(0x4338CA),
      Color::hex(0xC26505), Color::hex(0x04805C), Color::hex(0xD11F1F), Color::hex(0xB01ECA),
      Color::hex(0x0B857A), Color::hex(0xA87103), Color::hex(0x6D28D9), Color::hex(0xD0163F),
      Color::hex(0x0780A0), Color::hex(0x138A3F), Color::hex(0x1F5BE0), Color::hex(0xDD4F07),
      Color::hex(0x023995), Color::hex(0xB11C38), Color::hex(0x246908), Color::hex(0x592FB0),
      Color::hex(0x9F7A04), Color::hex(0x036D69), Color::hex(0xB2401A), Color::hex(0xAB199D),
      Color::hex(0x095868), Color::hex(0x857A02), Color::hex(0x8421BC), Color::hex(0xB01713),
      Color::hex(0x06477E), Color::hex(0x0F6B48), Color::hex(0x1B25C1), Color::hex(0xBA7006),
      Color::hex(0xB91C1C), Color::hex(0xDD4F07), Color::hex(0xA87103), Color::hex(0x4F8A0B),
      Color::hex(0x04805C), Color::hex(0x0780A0), Color::hex(0x4338CA), Color::hex(0xB01ECA),
      Color::hex(0x3F4A5C), Color::hex(0x4F52E8), Color::hex(0xC2410C), Color::hex(0x8A2BE2),
      Color::hex(0x3346D3), Color::hex(0xD9541A), Color::hex(0x0A9488), Color::hex(0xA87A00),
      Color::hex(0xC91E68), Color::hex(0x4A8410)},
     Color::hex(0xFFFFFF), Color::hex(0xE8ECF2), Color::hex(0xFFFFFF), Color::hex(0xEDF0F5),
     Color::hex(0xFFFFFF), Color::hex(0xDDE3EC), Color::hex(0x1A1F29), Color::hex(0x3A4252), Color::hex(0x878FA0),
     {Color::hex(0xDD4F07), Color::hex(0xD11F1F), Color::hex(0x1F5BE0), Color::hex(0xC26505), Color::hex(0xDD4F07),
      Color::hex(0x8A2BE2), Color::hex(0x04805C), Color::hex(0x0B857A), Color::hex(0x4338CA), Color::hex(0xD0216D),
      Color::hex(0x4F8A0B), Color::hex(0x0780A0), Color::hex(0x3B6A8C), Color::hex(0xB01ECA),
      Color::hex(0x0B857A), Color::hex(0x9A6A1C), Color::hex(0x5F6066), Color::hex(0x3A5FC0),
      Color::hex(0xA23E2E)},
     {Color::hex(0x2F67D0), Color::hex(0x0B8A75), Color::hex(0xB86E0E)},
     false, {}, 0.0f, {}, {}, 0.0f, 0.0f, 0.0f, 0.9f}, // as drawn at 90 % contrast, more contrasty above
};
constexpr int kThemeCount = static_cast<int>(std::size(kThemes));
// A source left out of a theme's list would be drawn black.
constexpr bool everySourceColored() {
    for (const Palette &theme : kThemes)
        for (const Color &color : theme.sources)
            if (color.r == 0.0f && color.g == 0.0f && color.b == 0.0f)
                return false;
    return true;
}
static_assert(everySourceColored(), "a color for each source in every theme");

int themeIndex(const std::string &name);

// A color's hue, 0 to 1 round the color wheel from red, and the color with another hue, as saturated and as light.
float hueOf(Color color);
Color withHue(Color color, float hue);
// The theme `palette` with its main color, the accent (and the first operator's, where it is the accent), turned to
// `hue`, 0 to 1, as withHue() turns it, and there the other operators' turned as far round Oklab's wheel, keeping
// how light and how colorful they look; one below 0 leaves it its own.
Palette withAccentHue(const Palette &palette, double hue);
// The theme `palette` at `contrast`, 0 to 1 (EditorSettings::contrast): at its contrastAsIs as it is; below it, every
// color's Oklab lightness drawn toward kContrastPivot and its chroma taken down (the greys' faint tint left alone), so
// a dark theme's grounds lift and its colors soften and a light one's white greys; above it (Midnight's and Light's),
// every color's lightness pushed away from the pivot and its chroma lifted, so a dark theme's grounds deepen and a
// light one's text darkens. Either way at one rate along the slider: kContrastLightness and kContrastChroma of their
// distance from the pivot and of their chroma for the whole slider's length. The text's greys then stand as far from
// the ground they stand nearest as they did, up to 4.5 : 1. One pivot serves every theme: it lies nearer the dark
// themes' text than their grounds, so they lift more than their text dims.
constexpr float kContrastPivot = 0.7f;
constexpr float kContrastLightness = 0.25f;
constexpr float kContrastChroma = 0.4f;
Palette withContrast(const Palette &palette, double contrast);
// Paints in theme `theme` (of kThemes), its main color turned to `hue` (withAccentHue()) and at `contrast`
// (withContrast()): sets `look`, worked out again only when they differ from the last call's.
void setLook(int theme, double hue, double contrast);

// The theme being painted: View::paint() sets it from the controller first, so the names below always
// stand for the colors of the editor painting.
extern Palette look;
inline const Color &kBackground = look.background;
inline const Color &kPanel = look.panel;
inline const Color &kRaised = look.raised;
inline const Color &kBorder = look.border;
inline const Color &kTrack = look.track;
inline const Color &kKnobBody = look.knobBody;
inline const Color &kText = look.text;
inline const Color &kDim = look.dim;
inline const Color &kFaint = look.faint;
inline const Color &kAccent = look.accent;
inline const Color &kFilterColor = look.filter;
inline const Color &kShaperColor = look.fxTypes[static_cast<int>(FxType::Shaper)]; // the voices' shapers, as the effect
inline const Color &kFxColor = look.fx;
inline const Color (&kSourceColors)[kAllSources] = look.sources;
inline const Color &kCardColor = look.card;
inline const Color &kDisplayColor = look.display;
Color fxTypeColor(FxType type);
// An operator's own color in a flat theme, else the accent.
inline Color opColor(int op) {
    return look.flat && op >= 0 && op < kOps ? look.ops[op] : look.accent;
}
// While it lives, the accent is `color`: what is painted meanwhile in the accent (a page's displays, knobs and switches)
// takes that color instead. An operator's page in the inspector is painted so in its operator's color (opColor()), as
// its node, its tab and its letter are.
struct AccentAs {
    Color saved = look.accent;
    explicit AccentAs(Color color) { look.accent = color; }
    ~AccentAs() { look.accent = saved; }
    AccentAs(const AccentAs &) = delete;
    AccentAs &operator=(const AccentAs &) = delete;
};
// What is drawn on a lit switch: in its color, or on a flat theme's, filled solid with it, in the panels' (dark in a
// dark theme, white in a light one).
inline Color litInk(Color color) {
    return look.flat ? look.panel : color;
}
// Whether the theme is a light one, by its background: shadows are drawn fainter on it.
inline bool lightTheme() {
    return look.background.r + look.background.g + look.background.b > 1.5f;
}
// The well a flat theme's switches and list buttons are set in, and one under the mouse: the displays' color in a dark theme, a
// faint shade of whatever is under it in a light one (where the displays' color would vanish on a card).
inline Color wellColor() {
    return lightTheme() ? Color{0.0f, 0.0f, 0.0f, 0.06f} : look.display;
}
inline Color wellHover() {
    return lightTheme() ? Color{0.0f, 0.0f, 0.0f, 0.11f} : look.track;
}
// How far an idle control is dimmed (see kIdleOpacity).
inline float idleOpacity() {
    return look.flat && lightTheme() ? kIdleOpacityPale : kIdleOpacity;
}
// The displays on the routing inspector's lens (a filter's response, a shaper's curve): the displays' color, unless it
// is so near the lens's raised face (its channels apart by less than kDisplayClash all told, as Porcelain's are) that
// they would melt into it, where they take a shade darker in a light theme and lighter in a dark one.
constexpr float kDisplayClash = 24.0f / 255.0f;
inline Color inspectorDisplay() {
    const Color d = look.display, face = look.raised;
    if (std::abs(d.r - face.r) + std::abs(d.g - face.g) + std::abs(d.b - face.b) >= kDisplayClash)
        return d;
    return lightTheme() ? mix(d, Color{0.0f, 0.0f, 0.0f, 1.0f}, 0.045f) : mix(d, Color{1.0f, 1.0f, 1.0f, 1.0f}, 0.045f);
}
// What a meter's or a bar's empty part is filled with: the cards' color, or in a flat theme a shade of whatever it sits
// on (a card, a display, a split's band), which keeps that one's tint.
inline Color meterWell() {
    if (!look.flat)
        return look.card;
    return lightTheme() ? Color{0.0f, 0.0f, 0.0f, 0.07f} : Color{1.0f, 1.0f, 1.0f, 0.07f};
}
// A knob's modulation ring in its source's color, beside the knob's arc in `arc`. In a flat theme, where the arc takes
// its card's color, a source of a like color (its channels apart by less than kRingClash all told) would melt into the
// arc: its ring is drawn lighter on a dark theme, darker on a light one, keeping its hue.
constexpr float kRingClash = 120.0f / 255.0f;
inline Color ringColor(Color source, Color arc) {
    const float apart = std::abs(source.r - arc.r) + std::abs(source.g - arc.g) + std::abs(source.b - arc.b);
    if (!look.flat || apart >= kRingClash)
        return source;
    return lightTheme() ? mix(source, Color{0.0f, 0.0f, 0.0f, 1.0f}, 0.45f) : mix(source, Color{1.0f, 1.0f, 1.0f, 1.0f}, 0.5f);
}
// Whether a flat theme's cards are tinted with their own color (EditorSettings::tintedCards), which View::paint() sets
// from the controller, as it does `glowing`.
extern bool tintedCards;
// A card's face, as the View's paintCardFace() fills it: the cards' color, tinted with `color` (faintly while off) in a
// flat theme while tinted cards are on.
inline Color cardFace(Color color, bool on) {
    return look.flat && tintedCards ? mix(kCardColor, color, look.cardTint * (on ? 1.0f : 0.4f)) : kCardColor;
}
// The disc behind a node's x or power symbol in the graphs: the cards' color, under the mouse the raised one's, or in a
// flat theme the track's (Spectrum's cards are lighter than its raised controls, its track lighter than both).
inline Color nodeDiscFill(bool hot) {
    return hot ? (look.flat ? look.track : look.raised) : look.card;
}
// Whether controls get their 1 px outline: not in a flat theme.
inline bool outlined() {
    return !look.flat;
}
// How large the switches' drawn icons are: a little smaller in a flat theme, whose lit switches are filled to the edges.
inline float switchIconScale() {
    return look.flat ? 0.8f : 1.0f;
}
extern float glowing; // how strongly graphs' curves glow, 0..1, which View::paint() sets from the controller too

// A graph's curve, glowing as `glowing` says (see theme.cpp).
void plotLine(Canvas &c, const Point *points, size_t count, Color color, float width);

// A soft shadow round `r` (its corners `radius`): `steps` rings, each `spread` further out and as faint, the whole
// `drop` lower than `r` and `alpha` dark where they all overlap.
void softShadow(Canvas &c, Rect r, float radius, int steps, float spread, float drop, float alpha);

// A node's shadow in a flat theme, a little lower than the node; none in the others. A box (`r`, its corners
// `radius`): the routing graph's filters and shapers and the effects graph's nodes; or a circle: the operators.
void paintNodeShadow(Canvas &c, Rect r, float radius);
void paintNodeShadow(Canvas &c, Point center, float radius);

// A card's shadow (its corners `radius`), in a theme that gives its cards one (see Palette::cardShadow); none in the
// others.
void paintCardShadow(Canvas &c, Rect r, float radius = kRadiusCard);

// What a popup is filled with: an open list or menu, a tooltip, a tag, a toast. Raised, or in a flat theme the panels'
// white in a light one and a step lighter than the raised rows in a dark one.
Color popupFill();

// A popup's panel (an open list or menu, a tooltip, a tag, a toast; its corners `radius`): outlined, or in a flat theme
// lifted by a soft shadow instead.
void paintMenuPanel(Canvas &c, Rect r, float radius = kRadiusCard);

// A menu's row under the mouse, and the one it has picked, as every list and menu marks them: in neutral tones, the
// row's icon alone taking a color.
void paintMenuRow(Canvas &c, Rect r, bool hovered, bool selected);

// A scrollbar, every one alike: its track (the bar at its widest, 6 px across), a faint shade of the track's color, and
// its thumb, faint, dim while the mouse is over it or drags it (lit), and drawn a pixel thinner each side but then.
void paintScrollbar(Canvas &c, Rect track, Rect thumb, bool lit);

// A flat theme's add button: a filled pill, round at its ends, tinted with the accent while `lit`.
void paintPill(Canvas &c, Rect r, bool lit);

// The editor's buttons look as what they do, wherever they are:
// - An action (undo, Save, the settings' cog, a bin, a shape's tools): an icon alone, named in its tooltip, on a raised
//   face, outlined where controls are (paintActionFace()). A small one in a card's title row (its fold and its x)
//   shows that face only under the mouse itself (paintTitleActionFace()), so the title stays light, and the fold shows
//   at all only while the card is under the mouse.
// - A switch or a choice of a param: set in a well and lit in its color (View::paintButtonFace()); a row of them all
//   icons or all words.
// - A button that opens a list or a menu (+ SOURCE, ALGORITHM, a list's button, the snap's): its name, after an icon
//   where it has one, then a chevron pointing down (paintChevron()).
// - A tab: its name, the one shown marked.
// - A card's one main action (the SEQ card's Play): its icon and word in the accent, on the accent's tint, lit as a
//   switch is while what it starts goes on (paintMainActionFace()).
// - A link to what another view shows (a source card's to its modulations in MODS): its words without a face, the
//   link's in the accent, then a chevron pointing right, lit under the mouse.
// An action's face: raised, the track's under the mouse (`hot`) while it can act, outlined where controls are. Gives its
// icon's ink: faint while it can't act, the text's while hot, else dim.
Color paintActionFace(Canvas &c, Rect r, bool hot, bool can = true, float radius = kRadiusControl);
// A card's main action's face: the accent's tint, more of it under the mouse (`hot`), outlined where controls are; `lit`
// while what it started goes on, as a switch is (filled with the accent in a flat theme). Gives its icon's and word's
// ink.
Color paintMainActionFace(Canvas &c, Rect r, bool hot, bool lit, float radius = kRadiusControl);
// A card title row's small action (its fold, its x): the face of the power switch beside it, under the mouse only.
void paintTitleActionFace(Canvas &c, Rect r, bool hovered);
// A chevron about `m`, pointing `way`: a button's that opens a list or a menu, or a fold's; `inRow`, a smaller one inside
// a row (a MODS row's, a menu's category, a tree's).
enum class ChevronWay { Down, Up, Left, Right };
void paintChevron(Canvas &c, Point m, Color ink, ChevronWay way = ChevronWay::Down, bool inRow = false);
// A list button's face: in a flat theme a well, tinted with `color` while lit (under the mouse, or its list open); else
// raised, outlined in `color` (faintly at rest), tinted while lit. One that does nothing for now (`relevant` false, a
// comb's slope) is outlined fainter still. Its chevron points up while its list is open.
void paintListFace(Canvas &c, Rect r, bool lit, Color color, bool relevant = true);
// A tab: its name, in the text's color while it is shown or under the mouse, the one shown marked by a line under it in
// `mark` (the accent, or a split's band's color).
void paintTab(Canvas &c, Rect r, std::string_view name, bool shown, bool hot, Color mark, float size = kTextLabel);
// A cross (×) about `m`, its arms `arm` long each way: every remove, close and clear button's, kCrossArm long in a row,
// a chip or a card's title, kCrossArmLarge in a dialog's corner.
constexpr float kCrossArm = 3.5f, kCrossArmLarge = 5.0f;
void paintCross(Canvas &c, Point m, Color ink, float arm = kCrossArm);
// A plus, or a minus, about `m`: a stepper's, the zoom's, the octave's and the shape grid's buttons'.
constexpr float kPlusArm = 4.0f;
void paintPlusMinus(Canvas &c, Point m, bool plus, Color ink, float arm = kPlusArm);
// A stepper's - or + about `m` (a param's, the settings' ZOOM): lit on a square tinted `color` under the mouse
// (`under`), faint at its end (`end`, where it steps no further), and dimmer at rest than while the stepper is
// `focused` (under the mouse or dragged).
void paintStepperButton(Canvas &c, Point m, bool plus, bool under, bool end, bool focused, Color color);
// A small button that steps something along (the octave, the roll's zoom, the shape grid's lines): set in a well in a
// flat theme, whose raised face beside its arrows would read as one of them, else an action's face. Gives its ink.
Color paintStepFace(Canvas &c, Rect r, bool hot);
// A tooltip: its words on a popup's panel (paintMenuPanel()), 22 px tall and as wide as they are, centered on `centerX`
// with its top at `top`, kept inside the editor.
void paintTooltip(Canvas &c, float centerX, float top, std::string_view text);
// A point to drag on a curve or a display (an envelope's, a shape's, a filter's response, the parametric EQ's bands, a
// split's crossover, the SEQ view's curves and bends): a disc in `color`, a little larger under the mouse or while
// dragged (`focused`); picked (with others, to move together, or the band whose knobs show), a fainter ring a little
// further out. An equalizer's band, which holds its number (`numbered`), is a ring round the display's face until it is
// focused or picked.
constexpr float kPointRadius = 4.5f, kPointGrow = 1.5f;
void paintCurvePoint(Canvas &c, Point p, Color color, bool focused, bool picked, float radius = kPointRadius,
                     bool numbered = false);
// The handle in a segment's middle that bends it: a small ring in `color` round the display's face, filled and a little
// larger under the mouse or while dragged. kBendSmall goes with the smaller points (a card's, the SEQ view's).
constexpr float kBendRadius = 3.1f, kBendSmall = 2.4f;
void paintCurveBend(Canvas &c, Point p, Color color, bool focused, float radius = kBendRadius);
// The dot where a voice or a source is along its curve (PanelHost::paintPlayDot()), in the text's color.
constexpr float kPlayDotRadius = 3.5f;
// A meter's bar, every one alike: its well (meterWell()), and `fill` of it (0..1) in `color`, up from its foot, or down
// from its top (`fromTop`, as a gain taken off).
void paintMeter(Canvas &c, Rect r, float fill, Color color, bool fromTop = false);

// The bar along the foot of an aux's chip (a MODS row's, a pill's list's row's): as far as the aux depth (0..1), in the
// aux's color.
void paintAuxDepthBar(Canvas &c, Rect chip, int aux, double depth);

// A glow feathering out, as strong as `color`'s alpha where it starts and fading to nothing `spread` further out: round a
// circle of radius `inner`, round a rounded box, and along a line `width` wide. As the glow setting (`glowing`) is at
// 75 %; stronger and wider above it, fainter and narrower below, and none when it is off.
void featherCircle(Canvas &c, Point center, float inner, float spread, Color color);
void featherRect(Canvas &c, Rect r, float radius, float spread, Color color);
void featherLine(Canvas &c, const Point *points, size_t count, float width, float spread, Color color);

// What the graphs show of a level that moves with the sound follows it rather than jumping (see theme.cpp).
float follow(float shown, float target);

// A name in capitals, as a folded card's strip has it. Capitals are otherwise for small section headings alone
// (MODULATION, KEYBOARD, a menu's groups): tabs, switches, buttons and card titles are in title case.
std::string upperCase(std::string text);

// The plus before the name on + EFFECT and + SOURCE (see theme.cpp).
constexpr float kAddPlusArm = 3.5f;                    // half its width
constexpr float kAddPlusW = 2.0f * kAddPlusArm + 5.0f; // with the gap before the name
// How far the name goes up: centering its line, descenders and all, leaves the capitals under the plus's middle.
constexpr float kAddNameLift = 0.6f;

// + EFFECT and + SOURCE, and a card that adds one (see theme.cpp); the latter gives the ink for what it says under
// the plus.
void paintMenuButton(Canvas &c, Rect r, const char *name, bool hovered, bool open, bool full);
// Its face alone, which ALGORITHM shares: lit under the mouse and while its menu is open, unless `full`.
void paintMenuButtonFace(Canvas &c, Rect r, bool lit);
Color paintAddCard(Canvas &c, Rect r, Point m, float arm, bool hovered);

// A name down a folded card's strip, `color`, as many characters as fit in `r`.
void paintDownward(Canvas &c, Rect r, std::string_view name, Color color);

} // namespace fmvibe::gui::detail
