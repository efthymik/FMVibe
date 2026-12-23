#include "theme.h"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <iterator>
#include <string_view>
#include <utility>

namespace fmvibe::gui::detail {

int themeIndex(const std::string &name) {
    // A theme no longer offered, kept in a user's settings, shows as the one nearest it.
    static constexpr struct {
        const char *retired, *now;
    } kRetired[] = {{"Graphite", "Midnight"}, {"Paper", "Light"}, {"Machined", "Midnight"}};
    std::string shown = name;
    for (const auto &r : kRetired)
        if (name == r.retired)
            shown = r.now;
    for (int i = 0; i < kThemeCount; ++i)
        if (shown == kThemes[i].name)
            return i;
    return 0;
}

Palette look = kThemes[0];

namespace {
// Its hue, its saturation and its lightness, 0 to 1 each.
struct Hsl {
    float h, s, l;
};
Hsl toHsl(Color c) {
    const float most = std::max({c.r, c.g, c.b}), least = std::min({c.r, c.g, c.b});
    const float l = 0.5f * (most + least), d = most - least;
    if (d <= 1e-6f)
        return {0.0f, 0.0f, l};
    const float s = l > 0.5f ? d / (2.0f - most - least) : d / (most + least);
    float h = most == c.r ? (c.g - c.b) / d + (c.g < c.b ? 6.0f : 0.0f) : most == c.g ? (c.b - c.r) / d + 2.0f
                                                                                      : (c.r - c.g) / d + 4.0f;
    return {h / 6.0f, s, l};
}
Color fromHsl(Hsl hsl, float alpha) {
    if (hsl.s <= 0.0f)
        return {hsl.l, hsl.l, hsl.l, alpha};
    const float q = hsl.l < 0.5f ? hsl.l * (1.0f + hsl.s) : hsl.l + hsl.s - hsl.l * hsl.s, p = 2.0f * hsl.l - q;
    auto channel = [&](float t) {
        t -= std::floor(t);
        if (t < 1.0f / 6.0f)
            return p + (q - p) * 6.0f * t;
        if (t < 0.5f)
            return q;
        if (t < 2.0f / 3.0f)
            return p + (q - p) * (2.0f / 3.0f - t) * 6.0f;
        return p;
    };
    return {channel(hsl.h + 1.0f / 3.0f), channel(hsl.h), channel(hsl.h - 1.0f / 3.0f), alpha};
}

// Björn Ottosson's Oklab, in polar form: how light a color looks, how colorful (its chroma) and its hue, 0 to 1 round
// the wheel. Turned there, a color keeps how light and how colorful it looks, where HSL's hue swings it from glaring
// (a yellow, a cyan) to dull (a blue).
struct Lch {
    float l, c, h;
};
float linear(float v) {
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}
float encoded(float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    return v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}
Lch toLch(Color c) {
    const float r = linear(c.r), g = linear(c.g), b = linear(c.b);
    const float l = std::cbrt(0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b);
    const float m = std::cbrt(0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b);
    const float s = std::cbrt(0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b);
    const float a = 1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s;
    const float bb = 0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s;
    const float h = std::atan2(bb, a) / 6.2831853f;
    return {0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s, std::hypot(a, bb), h - std::floor(h)};
}
// Linear sRGB, which may fall outside 0 to 1.
void fromLab(float L, float a, float b, float rgb[3]) {
    const float l = L + 0.3963377774f * a + 0.2158037573f * b, m = L - 0.1055613458f * a - 0.0638541728f * b,
                s = L - 0.0894841775f * a - 1.2914855480f * b;
    const float l3 = l * l * l, m3 = m * m * m, s3 = s * s * s;
    rgb[0] = 4.0767416621f * l3 - 3.3077115913f * m3 + 0.2309699292f * s3;
    rgb[1] = -1.2684380046f * l3 + 2.6097574011f * m3 - 0.3413193965f * s3;
    rgb[2] = -0.0041960863f * l3 - 0.7034186147f * m3 + 1.7076147010f * s3;
}
// The color at `lch`, its chroma taken down as far as it must be for the screen to show it.
Color fromLch(Lch lch, float alpha) {
    const float a = std::cos(6.2831853f * lch.h), b = std::sin(6.2831853f * lch.h);
    float rgb[3];
    auto shows = [&](float chroma) {
        fromLab(lch.l, chroma * a, chroma * b, rgb);
        return std::all_of(rgb, rgb + 3, [](float v) { return v >= -1e-4f && v <= 1.0f + 1e-4f; });
    };
    float chroma = lch.c;
    if (!shows(chroma)) {
        float low = 0.0f, high = chroma;
        for (int i = 0; i < 20; ++i) {
            const float mid = 0.5f * (low + high);
            (shows(mid) ? low : high) = mid;
        }
        chroma = low;
        shows(chroma);
    }
    return {encoded(rgb[0]), encoded(rgb[1]), encoded(rgb[2]), alpha};
}
// `color` turned round Oklab's wheel by `turn`, as light and as colorful as it looks.
Color turned(Color color, float turn) {
    Lch lch = toLch(color);
    lch.h += turn;
    return fromLch(lch, color.a);
}
} // namespace

float hueOf(Color color) {
    return toHsl(color).h;
}

Color withHue(Color color, float hue) {
    Hsl hsl = toHsl(color);
    hsl.h = hue - std::floor(hue);
    return fromHsl(hsl, color.a);
}

Palette withAccentHue(const Palette &palette, double hue) {
    Palette turn = palette;
    if (hue < 0.0)
        return turn;
    const Color accent = withHue(palette.accent, static_cast<float>(hue));
    const Color &first = palette.ops[0];
    if (first.r == palette.accent.r && first.g == palette.accent.g && first.b == palette.accent.b) {
        // Operator A is the accent; the others turn round Oklab's wheel as far as the accent's hue moved there, so they
        // keep their hues apart from it and look as light and as colorful as they did.
        turn.ops[0] = accent;
        const float by = toLch(accent).h - toLch(palette.accent).h;
        for (int op = 1; op < kOps; ++op)
            turn.ops[op] = turned(palette.ops[op], by);
    }
    turn.accent = accent;
    return turn;
}

namespace {
// How bright a color is to the eye (WCAG's relative luminance), and how far two stand apart by it, 1 to 21.
float luminance(Color c) {
    return 0.2126f * linear(c.r) + 0.7152f * linear(c.g) + 0.0722f * linear(c.b);
}
float contrastRatio(Color a, Color b) {
    const float x = luminance(a), y = luminance(b);
    return (std::max(x, y) + 0.05f) / (std::min(x, y) + 0.05f);
}
} // namespace

Palette withContrast(const Palette &palette, double contrast) {
    Palette soft = palette;
    // How far from the theme as drawn the slider stands: below it less contrast, above it more, alike a step either way.
    const float by = static_cast<float>(std::clamp(contrast, 0.0, 1.0)) - palette.contrastAsIs;
    if (by == 0.0f)
        return soft;
    // Every color's lightness drawn toward kContrastPivot, so a dark theme's grounds lift and its text dims a little,
    // and a light one's white greys and its text lightens, and the colors (not the greys, whose tint stays) less
    // colorful; or, above it, pushed away from it and more colorful.
    const float scale = 1.0f + kContrastLightness * by;
    const float chroma = kContrastChroma * by;
    auto soften = [&](Color &color) {
        Lch lch = toLch(color);
        lch.l = std::clamp(kContrastPivot + (lch.l - kContrastPivot) * scale, 0.0f, 1.0f);
        const float colorful = std::clamp((lch.c - 0.03f) / 0.05f, 0.0f, 1.0f);
        lch.c *= 1.0f + chroma * colorful * colorful * (3.0f - 2.0f * colorful);
        color = fromLch(lch, color.a);
    };
    for (Color *color : {&soft.background, &soft.panel, &soft.raised, &soft.border, &soft.track, &soft.knobBody,
                         &soft.text, &soft.dim, &soft.faint, &soft.accent, &soft.filter, &soft.fx, &soft.card,
                         &soft.display, &soft.headerTop, &soft.headerBottom, &soft.whiteKey, &soft.whiteKeyHover,
                         &soft.blackKey, &soft.blackKeyHover, &soft.keyLabel, &soft.nodeTop, &soft.nodeBottom})
        soften(*color);
    for (Color &color : soft.sources)
        soften(color);
    for (Color &color : soft.fxTypes)
        soften(color);
    for (Color &color : soft.bands)
        soften(color);
    for (Color &color : soft.ops)
        soften(color);
    // The text's three greys stand as far from the ground they stand nearest as they did, up to 4.5 : 1: drawn away
    // from the grounds (lighter on a dark theme, darker on a light one) where they came nearer.
    const Color grounds[] = {soft.background, soft.panel, soft.raised, soft.card, soft.display};
    const Color was[] = {palette.background, palette.panel, palette.raised, palette.card, palette.display};
    const float away = palette.background.r + palette.background.g + palette.background.b > 1.5f ? -0.005f : 0.005f;
    for (auto [grey, before] : {std::pair{&soft.text, palette.text}, std::pair{&soft.dim, palette.dim},
                                std::pair{&soft.faint, palette.faint}}) {
        float target = 4.5f;
        for (const Color &ground : was)
            target = std::min(target, contrastRatio(before, ground));
        auto least = [&](Color color) {
            float ratio = 21.0f;
            for (const Color &ground : grounds)
                ratio = std::min(ratio, contrastRatio(color, ground));
            return ratio;
        };
        Lch lch = toLch(*grey);
        for (int step = 0; step < 80 && least(*grey) < target && lch.l > 0.0f && lch.l < 1.0f; ++step) {
            lch.l += away;
            *grey = fromLch(lch, grey->a);
        }
    }
    return soft;
}

void setLook(int theme, double hue, double contrast) {
    static int lastTheme = -1;
    static double lastHue = -1.0, lastContrast = -1.0;
    if (theme == lastTheme && hue == lastHue && contrast == lastContrast)
        return;
    look = withContrast(withAccentHue(kThemes[std::clamp(theme, 0, kThemeCount - 1)], hue), contrast);
    lastTheme = theme, lastHue = hue, lastContrast = contrast;
}

Color fxTypeColor(FxType type) {
    return look.fxTypes[std::clamp(static_cast<int>(type), 0, static_cast<int>(FxType::Count) - 1)];
}
float glowing = 0.0f;
bool tintedCards = false;

// A graph's curve. Glowing, it is drawn thinner, over a soft halo of its own color that fades outward; the
// halo grows stronger and wider with the glow (at half, three strokes 6, 3.5 and 2 times the curve's width). The
// halo and the curve are strokes of one path.
namespace {
// Rings a glow is drawn in, from the outermost in, about one a pixel of its spread, so their edges, each a soft pixel
// wide, blend together. Where they overlap it builds up toward the middle: the outer ones fainter and the inner ones
// stronger, so it rises as a smoothstep from nothing at its outer edge (no edge to see there, nor a kink where a
// straight ramp would start) to its full strength by what it glows round.
constexpr int kMaxFeatherSteps = 32;
int featherSteps(float spread) {
    return std::clamp(static_cast<int>(std::ceil(spread)), 6, kMaxFeatherSteps);
}
// Ring k's alpha (k = 0 the outermost) of `steps`, its share of `total`.
float featherRing(int k, int steps, float total) {
    auto rise = [](float x) { return x * x * (3.0f - 2.0f * x); };
    const float share = rise(static_cast<float>(k + 1) / steps) - rise(static_cast<float>(k) / steps);
    return std::min(total * share, 1.0f);
}
// The glow setting makes them stronger and wider: as drawn at 75 %, none when it is off.
float featherStrength() {
    return glowing / 0.75f;
}
float featherSpread(float spread) {
    return spread * (0.25f + glowing);
}
} // namespace

void featherCircle(Canvas &c, Point center, float inner, float spread, Color color) {
    if (glowing <= 0.0f)
        return;
    spread = featherSpread(spread);
    const int steps = featherSteps(spread);
    for (int k = 0; k < steps; ++k)
        c.fillCircle(center, inner + spread * (1.0f - static_cast<float>(k) / steps),
                     color.alpha(featherRing(k, steps, 1.6f * featherStrength())));
}

void featherRect(Canvas &c, Rect r, float radius, float spread, Color color) {
    if (glowing <= 0.0f)
        return;
    spread = featherSpread(spread);
    const int steps = featherSteps(spread);
    for (int k = 0; k < steps; ++k) {
        const float out = spread * (1.0f - static_cast<float>(k) / steps);
        c.fillRect(r.inset(-out), color.alpha(featherRing(k, steps, 1.6f * featherStrength())), radius + out);
    }
}

void featherLine(Canvas &c, const Point *points, size_t count, float width, float spread, Color color) {
    if (glowing <= 0.0f)
        return;
    spread = featherSpread(spread);
    const int steps = featherSteps(spread);
    Color colors[kMaxFeatherSteps];
    float widths[kMaxFeatherSteps];
    for (int k = 0; k < steps; ++k) {
        colors[k] = color.alpha(featherRing(k, steps, 1.6f * featherStrength()));
        widths[k] = width + 2.0f * spread * (1.0f - static_cast<float>(k) / steps);
    }
    c.polylineStrokes(points, count, colors, widths, static_cast<size_t>(steps));
}

void softShadow(Canvas &c, Rect r, float radius, int steps, float spread, float drop, float alpha) {
    for (int k = steps; k > 0; --k) {
        const float out = spread * k;
        c.fillRect({r.x - out, r.y - out + drop, r.w + 2.0f * out, r.h + 2.0f * out},
                   Color{0.0f, 0.0f, 0.0f, alpha / steps}, radius + out);
    }
}

namespace {
// How dark a node's shadow is: fainter on a light theme's background.
Color nodeShadow() {
    return Color{0.0f, 0.0f, 0.0f, lightTheme() ? 0.12f : 0.3f};
}
} // namespace

void paintNodeShadow(Canvas &c, Rect r, float radius) {
    if (look.flat)
        c.fillRect({r.x - 1.0f, r.y + 1.0f, r.w + 2.0f, r.h + 2.0f}, nodeShadow(), radius + 1.0f);
}

void paintNodeShadow(Canvas &c, Point center, float radius) {
    if (look.flat)
        c.fillCircle({center.x, center.y + 2.0f}, radius + 1.0f, nodeShadow());
}

void paintCardShadow(Canvas &c, Rect r, float radius) {
    if (look.cardShadow > 0.0f) // close and faint, a little lower than the card
        softShadow(c, r, radius, 3, 1.0f, 1.5f, look.cardShadow);
}

Color popupFill() {
    if (!look.flat)
        return kRaised;
    // A light theme's white, as its panels, lifted off them by the shadow; a dark one's a step lighter than the raised
    // rows it may sit on, which a shadow on a dark ground alone wouldn't part it from.
    return lightTheme() ? kPanel : mix(kRaised, kText, 0.05f);
}

void paintMenuPanel(Canvas &c, Rect r, float radius) {
    if (look.flat) {
        // Dropped a little below it and tight at the sides, so it reads as lifted rather than as a halo; darker on a
        // dark theme's ground, where a faint one wouldn't show.
        if (lightTheme())
            softShadow(c, r, radius, 4, 1.0f, 3.0f, 0.16f);
        else
            softShadow(c, r, radius, 4, 1.25f, 3.0f, 0.5f);
    }
    c.fillRect(r, popupFill(), radius);
    if (!look.flat)
        c.strokeRect(r, kBorder, 1.0f, radius);
}

void paintMenuRow(Canvas &c, Rect r, bool hovered, bool selected) {
    if (!hovered && !selected)
        return;
    if (look.flat) // a shade of the text over the popup's fill, which shows on its white or its lighter dark alike
        c.fillRect(r, kText.alpha(hovered ? 0.09f : 0.05f), kRadiusControl);
    else
        c.fillRect(r, hovered ? kTrack : kTrack.alpha(0.5f), kRadiusControl);
}

void paintScrollbar(Canvas &c, Rect track, Rect thumb, bool lit) {
    const float thin = lit ? 0.0f : 1.0f;
    const bool across = track.w > track.h;
    auto thinned = [&](Rect r) {
        return across ? Rect{r.x, r.y + thin, r.w, r.h - 2.0f * thin} : Rect{r.x + thin, r.y, r.w - 2.0f * thin, r.h};
    };
    c.fillRect(thinned(track), kTrack.alpha(0.5f), kRadiusMark - thin);
    c.fillRect(thinned(thumb), lit ? kDim : kFaint, kRadiusMark - thin);
}

void paintListFace(Canvas &c, Rect r, bool lit, Color color, bool relevant) {
    if (look.flat) { // filled dark, without an outline, tinted with its color under the mouse
        c.fillRect(r, wellColor(), kRadiusControl);
        if (lit)
            c.fillRect(r, color.alpha(0.24f), kRadiusControl);
        return;
    }
    c.fillRect(r, lit ? color.alpha(0.18f) : kRaised, kRadiusControl);
    c.strokeRect(r, color.alpha(lit ? 0.9f : relevant ? 0.45f : 0.2f), 1.0f, kRadiusControl);
}

void paintTab(Canvas &c, Rect r, std::string_view name, bool shown, bool hot, Color mark, float size) {
    c.text(r, name, size, shown || hot ? kText : kDim, Align::Center, true);
    if (shown)
        c.line({r.x + 4.0f, r.bottom() - 1.0f}, {r.right() - 4.0f, r.bottom() - 1.0f}, mark, 2.0f);
}

void paintCross(Canvas &c, Point m, Color ink, float arm) {
    c.line({m.x - arm, m.y - arm}, {m.x + arm, m.y + arm}, ink, 1.5f);
    c.line({m.x - arm, m.y + arm}, {m.x + arm, m.y - arm}, ink, 1.5f);
}

void paintPlusMinus(Canvas &c, Point m, bool plus, Color ink, float arm) {
    c.line({m.x - arm, m.y}, {m.x + arm, m.y}, ink, 1.5f);
    if (plus)
        c.line({m.x, m.y - arm}, {m.x, m.y + arm}, ink, 1.5f);
}

void paintStepperButton(Canvas &c, Point m, bool plus, bool under, bool end, bool focused, Color color) {
    if (under && !end)
        c.fillRect({m.x - 6.0f, m.y - 6.0f, 12.0f, 12.0f}, color.alpha(0.18f), kRadiusMark);
    const Color ink = end ? kFaint.alpha(focused ? 0.7f : 0.35f) : under ? kText : focused ? kDim : kDim.alpha(0.45f);
    paintPlusMinus(c, m, plus, ink, 3.0f);
}

Color paintStepFace(Canvas &c, Rect r, bool hot) {
    if (!look.flat)
        return paintActionFace(c, r, hot);
    c.fillRect(r, hot ? wellHover() : wellColor(), kRadiusControl);
    return hot ? kText : kDim;
}

void paintTooltip(Canvas &c, float centerX, float top, std::string_view text) {
    const float width = std::min(std::ceil(c.textWidth(text, kTextBody)) + 24.0f, View::kWidth - 16.0f);
    const float x = std::clamp(centerX - width * 0.5f, 8.0f, View::kWidth - 8.0f - width);
    const Rect tip{x, top, width, 22.0f};
    paintMenuPanel(c, tip);
    c.text(tip, text, kTextBody, kText);
}

void paintCurvePoint(Canvas &c, Point p, Color color, bool focused, bool picked, float radius,
                     bool numbered) {
    const float r = focused ? radius + kPointGrow : radius;
    if (picked)
        c.strokeCircle(p, r + 3.0f, color.alpha(0.6f), 1.2f);
    if (!numbered || focused || picked) {
        c.fillCircle(p, r, color);
        return;
    }
    c.fillCircle(p, r, kDisplayColor);
    c.strokeCircle(p, r, color, 1.8f);
}

void paintCurveBend(Canvas &c, Point p, Color color, bool focused, float radius) {
    const float r = focused ? radius + kPointGrow : radius;
    c.fillCircle(p, r, focused ? color : kDisplayColor);
    c.strokeCircle(p, r, color, 1.4f);
}

void paintMeter(Canvas &c, Rect r, float fill, Color color, bool fromTop) {
    c.fillRect(r, meterWell(), kRadiusMark);
    const float h = r.h * std::clamp(fill, 0.0f, 1.0f);
    if (h > 0.0f)
        c.fillRect({r.x, fromTop ? r.y : r.bottom() - h, r.w, h}, color, kRadiusMark);
}

void paintPill(Canvas &c, Rect r, bool lit) {
    c.fillRect(r, lit ? kAccent.alpha(0.24f) : kTrack, std::min(kRadiusPanel, r.h * 0.5f));
}

Color paintActionFace(Canvas &c, Rect r, bool hot, bool can, float radius) {
    c.fillRect(r, hot && can ? kTrack : kRaised, radius);
    if (outlined())
        c.strokeRect(r, kBorder, 1.0f, radius);
    return !can ? kFaint : hot ? kText : kDim;
}

Color paintMainActionFace(Canvas &c, Rect r, bool hot, bool lit, float radius) {
    if (lit && look.flat) {
        c.fillRect(r, kAccent, radius);
        return litInk(kAccent);
    }
    c.fillRect(r, kAccent.alpha(lit ? 0.3f : hot ? 0.24f : 0.14f), radius);
    if (!look.flat)
        c.strokeRect(r.inset(0.5f), kAccent.alpha(lit || hot ? 1.0f : 0.7f), 1.0f, radius);
    return hot && !lit ? kText : kAccent;
}

// As tall as the power switch beside it (cardPower() in layout.h), about the same middle.
void paintTitleActionFace(Canvas &c, Rect r, bool hovered) {
    if (hovered)
        c.fillRect({r.x, r.center().y - 9.5f, r.w, 19.0f}, look.flat ? wellHover() : kTrack, kRadiusControl);
}

void paintChevron(Canvas &c, Point m, Color ink, ChevronWay way, bool inRow) {
    // Pointing down: its arms `half` either side, from `back` above the middle to its tip `tip` below.
    const float half = inRow ? 3.5f : 4.0f, back = inRow ? 1.5f : 2.0f, tip = inRow ? 2.0f : 2.5f;
    const float width = inRow ? 1.3f : 1.5f;
    Point points[3];
    switch (way) {
    case ChevronWay::Down:
        points[0] = {m.x - half, m.y - back}, points[1] = {m.x, m.y + tip}, points[2] = {m.x + half, m.y - back};
        break;
    case ChevronWay::Up:
        points[0] = {m.x - half, m.y + back}, points[1] = {m.x, m.y - tip}, points[2] = {m.x + half, m.y + back};
        break;
    case ChevronWay::Right:
        points[0] = {m.x - back, m.y - half}, points[1] = {m.x + tip, m.y}, points[2] = {m.x - back, m.y + half};
        break;
    case ChevronWay::Left:
        points[0] = {m.x + back, m.y - half}, points[1] = {m.x - tip, m.y}, points[2] = {m.x + back, m.y + half};
        break;
    }
    c.polyline(points, 3, ink, width);
}

// Along the chip's foot, inside its rounded ends: a faint track, filled in the aux's color as far as the aux depth.
void paintAuxDepthBar(Canvas &c, Rect chip, int aux, double depth) {
    const float inset = chip.h * 0.5f;
    const Rect track{chip.x + inset, chip.bottom() - 3.0f, chip.w - 2.0f * inset, 2.0f};
    c.fillRect(track, kSourceColors[aux].alpha(0.25f), kRadiusMark);
    c.fillRect({track.x, track.y, track.w * static_cast<float>(std::clamp(depth, 0.0, 1.0)), track.h},
               kSourceColors[aux], kRadiusMark);
}

void plotLine(Canvas &c, const Point *points, size_t count, Color color, float width) {
    if (glowing > 0.0f) {
        const float strength = 2.0f * glowing, radius = 0.5f + glowing;
        const Color colors[] = {color.alpha(0.05f * strength), color.alpha(0.08f * strength),
                                color.alpha(0.16f * strength), color};
        const float widths[] = {width * (1.0f + 5.0f * radius), width * (1.0f + 2.5f * radius),
                                width * (1.0f + radius), width * (1.0f - 0.3f * std::min(strength, 1.0f))};
        c.polylineStrokes(points, count, colors, widths, std::size(colors));
        return;
    }
    c.polyline(points, count, color, width);
}

// What the graphs show of a level that moves with the sound (the glows behind OUT and around the nodes, the effects
// graph's nodes and wires, the routing graph's wires swelling with their modulation) follows it rather than jumping
// from one snapshot to the next: rising to it with a time constant of 70 ms and falling back with one of 100 ms, at
// the sixty polls a second the editor makes.
float follow(float shown, float target) {
    constexpr float kPollSeconds = 1.0f / 60.0f, kAttackSeconds = 0.07f, kReleaseSeconds = 0.1f;
    static const float attack = 1.0f - std::exp(-kPollSeconds / kAttackSeconds);
    static const float release = 1.0f - std::exp(-kPollSeconds / kReleaseSeconds);
    shown += (target - shown) * (target > shown ? attack : release);
    return std::abs(target - shown) < 1e-3f ? target : shown;
}

// A name in capitals, as a folded card's strip has it.
std::string upperCase(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
    return text;
}

// --- The plus before the name on + EFFECT and + SOURCE.

// The plus, its left end at `left`.
static void paintAddPlus(Canvas &c, Point left, Color color) {
    const Point m{left.x + kAddPlusArm, left.y};
    c.line({m.x - kAddPlusArm, m.y}, {m.x + kAddPlusArm, m.y}, color, 1.5f);
    c.line({m.x, m.y - kAddPlusArm}, {m.x, m.y + kAddPlusArm}, color, 1.5f);
}

// + EFFECT and + SOURCE: a plus and the name, then a chevron for the list it opens. Neutral at rest, in the theme's
// accent under the mouse and while its list is open; dimmed while every place is taken (`full`). In a theme with pill
// buttons, a filled pill without an outline, its plus and name in full text at rest and its chevron dim.
void paintMenuButtonFace(Canvas &c, Rect r, bool lit) {
    if (look.flat) {
        paintPill(c, r, lit);
        return;
    }
    c.fillRect(r, lit ? kAccent.alpha(0.18f) : kRaised, kRadiusControl);
    c.strokeRect(r, lit ? kAccent.alpha(0.9f) : kBorder, 1.0f, kRadiusControl);
}

void paintMenuButton(Canvas &c, Rect r, const char *name, bool hovered, bool open, bool full) {
    const bool lit = (hovered || open) && !full;
    const bool pill = look.flat;
    const Color ink = full ? kFaint : (lit || pill ? kText : kDim);
    paintMenuButtonFace(c, r, lit);
    paintAddPlus(c, {r.x + 10.0f, r.center().y}, ink);
    c.text({r.x + 10.0f + kAddPlusW, r.y - kAddNameLift, r.w - 30.0f - kAddPlusW, r.h}, name, kTextLabel, ink,
           Align::Left, true);
    paintChevron(c, {r.right() - 13.0f, r.center().y}, pill && !lit && !full ? kDim : ink,
                 open && !full ? ChevronWay::Up : ChevronWay::Down);
}

// A card that adds one, its plus `arm` long each way about `m`: dashed and faint at rest, lit in the accent under the
// mouse; or in a flat theme filled faintly without an outline (a tint of the accent under the mouse), its plus on a
// disc as + SOURCE's pill is filled. Gives the ink for what it says under the plus.
Color paintAddCard(Canvas &c, Rect r, Point m, float arm, bool hovered) {
    if (look.flat) {
        c.fillRect(r, hovered ? kAccent.alpha(0.1f) : kTrack.alpha(0.3f), kRadiusCard);
        c.fillCircle(m, arm + 7.0f, hovered ? kAccent.alpha(0.3f) : kTrack);
        arm *= 0.6f;
    } else {
        if (hovered)
            c.fillRect(r, kAccent.alpha(0.07f), kRadiusCard);
        c.strokeRect(r, hovered ? kAccent.alpha(0.8f) : kFaint.alpha(0.5f), 1.2f, kRadiusCard, true);
    }
    const Color ink = hovered ? kText : look.flat ? kDim : kFaint.alpha(0.8f);
    c.line({m.x - arm, m.y}, {m.x + arm, m.y}, ink, 2.0f);
    c.line({m.x, m.y - arm}, {m.x, m.y + arm}, ink, 2.0f);
    return ink;
}

// A name down a folded card's strip, a character a line, a number after a space on one line of its own.
void paintDownward(Canvas &c, Rect r, std::string_view name, Color color) {
    size_t number = name.size();
    while (number > 0 && std::isdigit(static_cast<unsigned char>(name[number - 1])))
        --number;
    if (number == 0 || name[number - 1] != ' ')
        number = name.size(); // no number after a space: every character down
    size_t line = 0;
    for (size_t i = 0; i < name.size() && (line + 1) * 13.0f <= r.h; ++i, ++line) {
        const size_t length = i == number ? name.size() - i : 1;
        if (name[i] != ' ')
            c.text({r.x, r.y + line * 13.0f, r.w, 13.0f}, std::string(name.substr(i, length)), kTextLabel, color,
                   Align::Center, true);
        i += length - 1;
    }
}

} // namespace fmvibe::gui::detail
