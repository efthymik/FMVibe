#include "icons.h"

#include "layout.h"
#include "theme.h"
#include "../clipcurve.h"
#include "../unison.h"
#include "../warp.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <numbers>

namespace fmvibe::gui::detail {

namespace {

// The icons' points, which depend on nothing but which icon and where: one cache for every editor, which all paint
// on the main thread (as `look` in theme.h assumes).
PointCache icons;
PointCache curves; // and the graphs' curves (see curveCache())

} // namespace

PointCache &curveCache() {
    return curves;
}

// The power symbol: a ring open at the top, with a stroke down into the gap.
void powerIcon(Canvas &c, Point center, Color color) {
    constexpr float kRadius = 5.0f, kGap = 0.7f; // radians either side of 12 o'clock
    c.arc(center, kRadius, kGap, 2.0f * std::numbers::pi_v<float> - kGap, color, 1.6f);
    c.line({center.x, center.y - kRadius - 1.5f}, {center.x, center.y - 0.5f}, color, 1.6f);
}

void nodePowerIcon(Canvas &c, Point center, Color color) {
    constexpr float kRadius = 3.2f, kGap = 0.75f;
    c.arc(center, kRadius, kGap, 2.0f * std::numbers::pi_v<float> - kGap, color, 1.3f);
    c.line({center.x, center.y - kRadius - 1.0f}, {center.x, center.y - 0.3f}, color, 1.3f);
}

void transportIcon(Canvas &c, Point center, Color color, bool stop) {
    if (stop) {
        c.fillRect({center.x - 4.0f, center.y - 4.0f, 8.0f, 8.0f}, color, kRadiusMark);
        return;
    }
    // Its middle a little left of its tip, so it looks centered.
    const Point triangle[] = {{center.x - 3.5f, center.y - 4.5f}, {center.x + 5.0f, center.y}, {center.x - 3.5f, center.y + 4.5f}};
    c.fillPolygon(triangle, 3, color);
}

// A few piano keys, crossed out for an operator that doesn't follow them (its Fixed switch).
void keyboardIcon(Canvas &c, Point center, Color color, bool crossed) {
    const Rect keys{center.x - 8.0f, center.y - 5.0f, 16.0f, 10.0f};
    c.strokeRect(keys, color, 1.2f, 1.5f);
    for (float x : {-4.0f, 4.0f}) { // a black key over each of these white keys' edges, the edge on below it
        c.fillRect({center.x + x - 1.3f, keys.y, 2.6f, 5.5f}, color);
        c.line({center.x + x, keys.y + 5.5f}, {center.x + x, keys.bottom()}, color, 1.0f);
    }
    c.line({center.x, keys.y}, {center.x, keys.bottom()}, color, 1.0f);
    if (crossed)
        c.line({center.x - 9.0f, center.y + 7.0f}, {center.x + 9.0f, center.y - 7.0f}, color, 1.6f);
}

// A circular arrow, running clockwise from the upper right round to the top.
void resetIcon(Canvas &c, Point center, Color color) {
    constexpr float kFrom = 1.0f, kTo = 6.0f, kRadius = 6.0f;
    c.arc(center, kRadius, kFrom, kTo, color, 1.5f);
    const Point end = Canvas::onCircle(center, kRadius, kTo);
    const Point along{std::cos(kTo), std::sin(kTo)}, out{std::sin(kTo), -std::cos(kTo)};
    const Point head[] = {{end.x + along.x * 3.5f, end.y + along.y * 3.5f},
                          {end.x + out.x * 3.0f, end.y + out.y * 3.0f},
                          {end.x - out.x * 3.0f, end.y - out.y * 3.0f}};
    c.fillPolygon(head, std::size(head), color);
}

// An open folder: a tab on the back, the front tilted forward.
void folderIcon(Canvas &c, Point m, Color color) {
    const Point back[] = {{m.x - 7.0f, m.y + 5.0f}, {m.x - 7.0f, m.y - 5.0f}, {m.x - 2.5f, m.y - 5.0f},
                          {m.x - 1.0f, m.y - 3.5f}, {m.x + 5.0f, m.y - 3.5f}, {m.x + 5.0f, m.y - 1.0f}};
    const Point front[] = {{m.x - 7.0f, m.y + 5.0f}, {m.x - 4.5f, m.y - 1.0f}, {m.x + 7.5f, m.y - 1.0f},
                           {m.x + 5.0f, m.y + 5.0f}, {m.x - 7.0f, m.y + 5.0f}};
    c.polyline(back, std::size(back), color, 1.4f);
    c.polyline(front, std::size(front), color, 1.4f);
}

// A floppy disk: a clipped corner, the shutter at the top and the label below; or, for a new file, its bottom right
// corner left open for a plus.
void saveIcon(Canvas &c, Point m, Color color, bool plus) {
    if (!plus) {
        const Point body[] = {{m.x - 6.5f, m.y - 6.5f}, {m.x + 3.5f, m.y - 6.5f}, {m.x + 6.5f, m.y - 3.5f},
                              {m.x + 6.5f, m.y + 6.5f}, {m.x - 6.5f, m.y + 6.5f}, {m.x - 6.5f, m.y - 6.5f}};
        c.polyline(body, std::size(body), color, 1.4f);
        c.fillRect({m.x - 3.5f, m.y - 6.5f, 6.0f, 3.5f}, color);
        c.strokeRect({m.x - 3.5f, m.y + 1.0f, 7.0f, 5.5f}, color, 1.2f);
        return;
    }
    const Point body[] = {{m.x + 6.5f, m.y + 1.0f}, {m.x + 6.5f, m.y - 3.5f}, {m.x + 3.5f, m.y - 6.5f},
                          {m.x - 6.5f, m.y - 6.5f}, {m.x - 6.5f, m.y + 6.5f}, {m.x + 1.0f, m.y + 6.5f}};
    c.polyline(body, std::size(body), color, 1.4f);
    c.fillRect({m.x - 3.5f, m.y - 6.5f, 6.0f, 3.5f}, color);
    const Point cross{m.x + 5.0f, m.y + 5.0f};
    c.line({cross.x - 3.5f, cross.y}, {cross.x + 3.5f, cross.y}, color, 1.5f);
    c.line({cross.x, cross.y - 3.5f}, {cross.x, cross.y + 3.5f}, color, 1.5f);
}

// An open tray, and an arrow coming down into it.
void importIcon(Canvas &c, Point m, Color color) {
    const Point tray[] = {{m.x - 7.0f, m.y + 1.0f}, {m.x - 7.0f, m.y + 6.5f}, {m.x + 7.0f, m.y + 6.5f},
                          {m.x + 7.0f, m.y + 1.0f}};
    c.polyline(tray, std::size(tray), color, 1.4f);
    c.line({m.x, m.y - 7.0f}, {m.x, m.y + 3.0f}, color, 1.5f);
    const Point head[] = {{m.x - 3.5f, m.y - 0.5f}, {m.x, m.y + 3.0f}, {m.x + 3.5f, m.y - 0.5f}};
    c.polyline(head, std::size(head), color, 1.5f);
}

// A cog: eight teeth around a ring, its hole left open, so it sits on any face.
void cogIcon(Canvas &c, Point center, Color color) {
    constexpr float kTau = 6.2831853f;
    for (int tooth = 0; tooth < 8; ++tooth) {
        const float angle = tooth * kTau / 8.0f;
        const float half = 0.2f;
        const Point outline[] = {Canvas::onCircle(center, 5.5f, angle - half * 1.3f),
                                 Canvas::onCircle(center, 8.0f, angle - half), Canvas::onCircle(center, 8.0f, angle + half),
                                 Canvas::onCircle(center, 5.5f, angle + half * 1.3f)};
        c.fillPolygon(outline, std::size(outline), color);
    }
    c.strokeCircle(center, 4.3f, color, 3.4f); // from the hole, 2.6 across, out to 6
}

void moreIcon(Canvas &c, Point center, Color color) {
    for (const float dx : {-5.0f, 0.0f, 5.0f})
        c.fillCircle({center.x + dx, center.y}, 1.6f, color);
}

// A tuning fork: two prongs down to a round bottom (an arc from the right through the bottom to the left), its stem
// under it.
void tuningForkIcon(Canvas &c, Point m, Color color) {
    constexpr float kPi = 3.14159265f, kHalf = 3.0f, kTop = -7.0f, kBend = -0.5f, kFoot = 7.5f;
    for (const float side : {-1.0f, 1.0f})
        c.line({m.x + side * kHalf, m.y + kTop}, {m.x + side * kHalf, m.y + kBend}, color, 1.4f);
    c.arc({m.x, m.y + kBend}, kHalf, kPi * 0.5f, kPi * 1.5f, color, 1.4f);
    c.line({m.x, m.y + kBend + kHalf}, {m.x, m.y + kFoot}, color, 1.6f);
}

// A die showing five: a rounded square with a pip in each corner and one in the middle.
void diceIcon(Canvas &c, Point center, Color color) {
    c.strokeRect({center.x - 6.0f, center.y - 6.0f, 12.0f, 12.0f}, color, 1.3f, kRadiusMark);
    for (const Point pip : {Point{-2.3f, -2.3f}, Point{2.3f, -2.3f}, Point{0.0f, 0.0f}, Point{-2.3f, 2.3f},
                            Point{2.3f, 2.3f}})
        c.fillCircle({center.x + pip.x, center.y + pip.y}, 1.2f, color);
}

// A check mark.
void doneIcon(Canvas &c, Point center, Color color) {
    const Point check[] = {{center.x - 6.0f, center.y + 0.5f}, {center.x - 2.0f, center.y + 4.5f},
                           {center.x + 6.0f, center.y - 4.5f}};
    c.polyline(check, std::size(check), color, 1.8f);
}

void bookIcon(Canvas &c, Point m, Color color) {
    // Two pages from the spine, their top edges dipping to it, and a line of text on each.
    for (const float side : {-1.0f, 1.0f}) {
        const Point page[] = {{m.x, m.y - 3.5f},
                              {m.x + side * 3.0f, m.y - 5.0f},
                              {m.x + side * 7.0f, m.y - 5.0f},
                              {m.x + side * 7.0f, m.y + 4.0f},
                              {m.x + side * 3.0f, m.y + 4.0f},
                              {m.x, m.y + 5.5f}};
        c.polyline(page, std::size(page), color, 1.2f);
        for (const float y : {-1.5f, 1.0f})
            c.line({m.x + side * 2.0f, m.y + y - 0.5f}, {m.x + side * 5.0f, m.y + y - 0.5f}, color, 1.0f);
    }
    c.line({m.x, m.y - 3.5f}, {m.x, m.y + 5.5f}, color, 1.2f);
}

void editIcon(Canvas &c, Point center, Color color) {
    // Along the pencil from its tip (lower left) to its end (upper right), and across it.
    const Point along{0.7071f, -0.7071f}, across{0.7071f, 0.7071f};
    auto at = [&](float s, float t) {
        return Point{center.x + along.x * s + across.x * t, center.y + along.y * s + across.y * t};
    };
    constexpr float kTip = -6.0f, kWood = -2.5f, kBand = 3.5f, kEnd = 6.0f, kHalf = 2.0f;
    const Point outline[] = {at(kTip, 0.0f), at(kWood, kHalf),  at(kEnd, kHalf),
                             at(kEnd, -kHalf), at(kWood, -kHalf), at(kTip, 0.0f)};
    c.polyline(outline, std::size(outline), color, 1.2f);
    c.line(at(kWood, kHalf), at(kWood, -kHalf), color, 1.0f);
    c.line(at(kBand, kHalf), at(kBand, -kHalf), color, 1.0f);
    const Point lead[] = {at(kTip, 0.0f), at(kTip + 1.6f, 0.9f), at(kTip + 1.6f, -0.9f)};
    c.fillPolygon(lead, std::size(lead), color);
}

namespace {
// An arrowhead at `tip`, pointing along (dx, dy) (a unit vector), `size` long.
void arrowTip(Canvas &c, Point tip, float dx, float dy, float size, Color color, float width) {
    const Point back{tip.x - dx * size, tip.y - dy * size};
    c.line({back.x - dy * size, back.y + dx * size}, tip, color, width);
    c.line({back.x + dy * size, back.y - dx * size}, tip, color, width);
}
} // namespace

void collapseIcon(Canvas &c, Point m, Color color) {
    c.line({m.x, m.y - 5.5f}, {m.x, m.y + 5.5f}, color, 1.4f);
    for (float side : {-1.0f, 1.0f}) {
        const Point tip{m.x + side * 2.5f, m.y};
        c.line({m.x + side * 8.0f, m.y}, tip, color, 1.4f);
        arrowTip(c, tip, -side, 0.0f, 3.0f, color, 1.4f);
    }
}

void expandIcon(Canvas &c, Point m, Color color) {
    constexpr float k = 0.7071f;
    for (float side : {-1.0f, 1.0f}) {
        const Point tip{m.x + side * 5.5f, m.y - side * 5.5f};
        c.line({m.x + side * 1.0f, m.y - side * 1.0f}, tip, color, 1.4f);
        arrowTip(c, tip, side * k, -side * k, 3.0f, color, 1.4f);
    }
}

void shapeToolIcon(Canvas &c, Point m, int tool, Color color) {
    constexpr float kW = 1.4f;
    switch (tool) {
    case 0: // invert: up and down arrows across a middle line
        c.line({m.x, m.y - 6.5f}, {m.x, m.y + 6.5f}, color, kW);
        arrowTip(c, {m.x, m.y - 6.5f}, 0.0f, -1.0f, 3.0f, color, kW);
        arrowTip(c, {m.x, m.y + 6.5f}, 0.0f, 1.0f, 3.0f, color, kW);
        c.line({m.x - 8.0f, m.y}, {m.x - 3.0f, m.y}, color, kW);
        c.line({m.x + 3.0f, m.y}, {m.x + 8.0f, m.y}, color, kW);
        break;
    case 1: // reverse: left and right arrows across an upright line
        c.line({m.x - 6.5f, m.y}, {m.x + 6.5f, m.y}, color, kW);
        arrowTip(c, {m.x - 6.5f, m.y}, -1.0f, 0.0f, 3.0f, color, kW);
        arrowTip(c, {m.x + 6.5f, m.y}, 1.0f, 0.0f, 3.0f, color, kW);
        c.line({m.x, m.y - 7.0f}, {m.x, m.y - 3.0f}, color, kW);
        c.line({m.x, m.y + 3.0f}, {m.x, m.y + 7.0f}, color, kW);
        break;
    case 2: // shift left: an arrow to a line at the left
    case 3: { // shift right: to one at the right
        const float way = tool == 2 ? -1.0f : 1.0f;
        const Point tip{m.x + way * 4.5f, m.y};
        c.line({m.x - way * 5.5f, m.y}, tip, color, kW);
        arrowTip(c, tip, way, 0.0f, 3.5f, color, kW);
        c.line({m.x + way * 7.0f, m.y - 6.0f}, {m.x + way * 7.0f, m.y + 6.0f}, color, kW);
        break;
    }
    case 4: // copy: two sheets, one over the other
        c.strokeRect({m.x - 6.0f, m.y - 2.5f, 8.5f, 9.0f}, color, 1.2f, 1.5f);
        c.line({m.x - 2.0f, m.y - 4.5f}, {m.x - 2.0f, m.y - 6.5f}, color, 1.2f);
        c.line({m.x - 2.0f, m.y - 6.5f}, {m.x + 6.0f, m.y - 6.5f}, color, 1.2f);
        c.line({m.x + 6.0f, m.y - 6.5f}, {m.x + 6.0f, m.y + 2.5f}, color, 1.2f);
        c.line({m.x + 6.0f, m.y + 2.5f}, {m.x + 4.5f, m.y + 2.5f}, color, 1.2f);
        break;
    default: // paste: a clipboard
        c.strokeRect({m.x - 5.5f, m.y - 5.0f, 11.0f, 12.5f}, color, 1.2f, 1.5f);
        c.fillRect({m.x - 3.0f, m.y - 7.0f, 6.0f, 3.5f}, color, 1.0f);
        c.line({m.x - 3.0f, m.y + 0.5f}, {m.x + 3.0f, m.y + 0.5f}, color, 1.2f);
        c.line({m.x - 3.0f, m.y + 3.5f}, {m.x + 2.0f, m.y + 3.5f}, color, 1.2f);
        break;
    }
}

void pointsIcon(Canvas &c, Point m, Color color) {
    c.line({m.x - 6.0f, m.y + 4.0f}, {m.x - 1.5f, m.y - 1.0f}, color, 1.2f);
    c.line({m.x + 1.5f, m.y - 1.0f}, {m.x + 6.0f, m.y + 3.0f}, color, 1.2f);
    c.strokeCircle({m.x, m.y - 2.0f}, 2.2f, color, 1.3f);
}

void stepsIcon(Canvas &c, Point m, Color color) {
    const Point stair[] = {{m.x - 7.0f, m.y + 4.0f}, {m.x - 3.0f, m.y + 4.0f}, {m.x - 3.0f, m.y - 4.0f},
                           {m.x + 3.0f, m.y - 4.0f}, {m.x + 3.0f, m.y + 1.0f}, {m.x + 7.0f, m.y + 1.0f}};
    c.polyline(stair, std::size(stair), color, 1.3f);
}

void gridIcon(Canvas &c, Point m, Color color) {
    for (int i = -1; i <= 1; ++i) {
        c.line({m.x + i * 4.0f, m.y - 6.0f}, {m.x + i * 4.0f, m.y + 6.0f}, color, 1.0f);
        c.line({m.x - 6.0f, m.y + i * 4.0f}, {m.x + 6.0f, m.y + i * 4.0f}, color, 1.0f);
    }
}

void axisIcon(Canvas &c, Point m, int axis, Color color) {
    const float dx = axis == 0 ? 1.0f : 0.0f, dy = axis == 0 ? 0.0f : 1.0f;
    const Point a{m.x - dx * 5.5f, m.y - dy * 5.5f}, b{m.x + dx * 5.5f, m.y + dy * 5.5f};
    c.line(a, b, color, 1.2f);
    arrowTip(c, a, -dx, -dy, 2.5f, color, 1.2f);
    arrowTip(c, b, dx, dy, 2.5f, color, 1.2f);
}

// A filter type's response in a few strokes, for the type buttons: frequency across, level up.
void filterIcon(Canvas &c, Rect r, FilterType type, Color color) {
    std::vector<double> key = curveKey(Curve::FilterIcon, r);
    key.push_back(static_cast<double>(type));
    const std::vector<Point> points = icons.get(key, [&] {
        std::vector<Point> points;
        auto peak = [](float x, float at, float narrow) { return std::exp(-(x - at) * (x - at) * narrow); };
        for (int i = 0; i <= 24; ++i) {
            const float x = i / 24.0f;
            float y = 0.0f;
            switch (type) {
            case FilterType::LowPass: // flat, a little resonance at the corner, then down
                y = x < 0.55f ? 0.35f + 0.35f * peak(x, 0.55f, 80.0f) : 0.7f - 3.4f * (x - 0.55f);
                break;
            case FilterType::HighPass:
                y = x > 0.45f ? 0.35f + 0.35f * peak(x, 0.45f, 80.0f) : 0.7f - 3.4f * (0.45f - x);
                break;
            case FilterType::BandPass:
                y = -0.9f + 1.7f * peak(x, 0.5f, 30.0f);
                break;
            case FilterType::Notch:
                y = 0.5f - 1.4f * peak(x, 0.5f, 120.0f);
                break;
            case FilterType::Comb: // evenly spaced teeth
                y = -0.8f + 1.5f * std::pow(std::abs(std::cos(3.0f * kPi * x)), 6.0f);
                break;
            case FilterType::Ladder: // lower before its corner, a tall, sharp peak there, then a steep fall
                y = x <= 0.5f ? 0.1f + 0.85f * peak(x, 0.5f, 200.0f) : 0.95f - 6.0f * (x - 0.5f);
                break;
            case FilterType::Diode: // a broad, rounded hump before a steep fall
                y = x <= 0.48f ? 0.2f + 0.45f * peak(x, 0.48f, 30.0f) : 0.65f - 4.5f * (x - 0.48f);
                break;
            case FilterType::SallenKeyLow:  // flat, then a jagged peak, for its clipper, and down
            case FilterType::SallenKeyHigh: { // the same the other way round
                const int at = type == FilterType::SallenKeyLow ? i : 24 - i;
                y = at < 10 ? 0.3f : at <= 14 ? 0.3f + (at % 2 ? 0.55f : 0.2f) : 0.6f - 3.4f * (at - 14) / 24.0f;
                break;
            }
            case FilterType::Formant: // three humps, falling, at a vowel's formants
                y = -0.8f + 1.6f * peak(x, 0.25f, 250.0f) + 1.15f * peak(x, 0.5f, 250.0f) +
                    0.8f * peak(x, 0.74f, 250.0f);
                break;
            case FilterType::Morph: // a notch going into a peak, from one response to the next
                y = 0.25f - 1.1f * peak(x, 0.32f, 160.0f) + 0.65f * peak(x, 0.68f, 160.0f);
                break;
            case FilterType::LadderHigh: // the ladder's the other way round: a steep rise, a tall, sharp peak, lower after
                y = x >= 0.5f ? 0.1f + 0.85f * peak(x, 0.5f, 200.0f) : 0.95f - 6.0f * (0.5f - x);
                break;
            case FilterType::LadderBand: // a narrow, tall peak on steep skirts
                y = -0.9f + 1.85f * peak(x, 0.5f, 90.0f);
                break;
            case FilterType::Count:
                break;
            }
            points.push_back({r.x + x * r.w, r.center().y - std::clamp(y, -1.0f, 1.0f) * r.h * 0.5f});
        }
        return points;
    });
    c.polyline(points.data(), points.size(), color, 1.4f);
}

// An effect's tempo sync switch: the delay's, the phaser's or the flanger's.
bool isFxSync(FxParam field) {
    return field == FxParam::DelaySync || field == FxParam::PhaserSync || field == FxParam::FlangerSync;
}

// Effect switches drawn as icons, named in their tooltips: a metronome for any effect's SYNC, two chain links for
// the delay's, the shaper's and the three-band dynamics' LINK, a ball bouncing between two paddles for the
// delay's PING-PONG, and for the shaper's SYM an odd curve, its halves turned about the middle.
bool isFxIconSwitch(FxParam field) {
    return isFxSync(field) || field == FxParam::DelayLink || field == FxParam::ShaperLink ||
           field == FxParam::MdLink || field == FxParam::DelayPingPong || field == FxParam::ShaperSymmetric;
}
void fxSwitchIcon(Canvas &c, Point m, FxParam field, Color color) {
    if (isFxSync(field)) {
        const Point body[] = {{m.x - 5.0f, m.y + 5.5f}, {m.x - 2.0f, m.y - 5.5f}, {m.x + 2.0f, m.y - 5.5f},
                              {m.x + 5.0f, m.y + 5.5f}, {m.x - 5.0f, m.y + 5.5f}};
        c.polyline(body, std::size(body), color, 1.3f);
        c.line({m.x, m.y + 3.5f}, {m.x + 5.5f, m.y - 6.0f}, color, 1.3f);
        c.fillCircle({m.x + 2.8f, m.y - 1.4f}, 1.6f, color);
    } else if (field == FxParam::DelayLink || field == FxParam::ShaperLink || field == FxParam::MdLink) {
        c.strokeRect({m.x - 9.0f, m.y - 3.5f, 11.0f, 7.0f}, color, 1.4f, 3.5f);
        c.strokeRect({m.x - 2.0f, m.y - 3.5f, 11.0f, 7.0f}, color, 1.4f, 3.5f);
    } else if (field == FxParam::ShaperSymmetric) {
        c.line({m.x, m.y - 6.0f}, {m.x, m.y + 6.0f}, color.alpha(0.45f), 1.0f);
        std::vector<Point> points;
        for (int i = 0; i <= 24; ++i) { // a curve rising to level off, its left half the right one turned over
            const float t = i / 12.0f - 1.0f;
            points.push_back({m.x + 9.0f * t, m.y - 5.0f * std::tanh(2.5f * t)});
        }
        c.polyline(points.data(), points.size(), color, 1.4f);
        c.fillCircle(m, 1.6f, color);
    } else {
        c.line({m.x - 8.5f, m.y - 5.5f}, {m.x - 8.5f, m.y + 5.5f}, color, 1.6f);
        c.line({m.x + 8.5f, m.y - 5.5f}, {m.x + 8.5f, m.y + 5.5f}, color, 1.6f);
        const Point path[] = {{m.x - 6.0f, m.y - 4.0f}, {m.x + 6.0f, m.y}, {m.x - 6.0f, m.y + 4.0f}};
        c.polyline(path, std::size(path), color.alpha(0.6f), 1.0f);
        c.fillCircle({m.x - 4.5f, m.y + 3.0f}, 1.8f, color);
    }
}

// An LFO's clock modes, named in their tooltips: RETRIGGER a rise that starts again at each dot (a note), FREE an
// infinity sign, ANCHOR an anchor, ONE-SHOT a single cycle that then stays where it ends; and a Curve's SUSTAIN a rise,
// a level between two ticks (its loop) and a fall.
void lfoClockIcon(Canvas &c, Point m, LfoClock clock, Color color, float scale) {
    auto at = [&](float x, float y) { return Point{m.x + x * scale, m.y + y * scale}; };
    const std::vector<double> key{static_cast<double>(Curve::ModeIcon), m.x, m.y, static_cast<double>(clock), scale};
    const std::vector<Point> points = icons.get(key, [&] {
        std::vector<Point> points;
        if (clock == LfoClock::Retrigger) {
            for (int half = 0; half < 2; ++half)
                for (int i = 0; i <= 12; ++i)
                    points.push_back(at(-10.0f + half * 10.0f + i * (10.0f / 12.0f),
                                        4.0f - 8.0f * std::sin(i / 12.0f * 0.5f * kPi)));
        } else if (clock == LfoClock::Free || clock == LfoClock::Global) {
            for (int i = 0; i <= 48; ++i) {
                const float t = i / 48.0f * 2.0f * kPi, d = 1.0f + std::sin(t) * std::sin(t);
                points.push_back(at(10.0f * std::cos(t) / d, 11.0f * std::sin(t) * std::cos(t) / d));
            }
        } else if (clock == LfoClock::Anchor) { // its arms, the rest drawn below
            for (int i = 0; i <= 24; ++i) {
                const float t = (0.1f + 0.8f * i / 24.0f) * kPi;
                points.push_back(at(-5.0f * std::cos(t), 0.2f + 5.0f * std::sin(t)));
            }
        } else if (clock == LfoClock::Sustain) { // the ticks drawn below
            for (const Point p : {Point{-10.0f, 5.0f}, Point{-6.0f, -3.0f}, Point{6.0f, -3.0f}, Point{10.0f, 5.0f}})
                points.push_back(at(p.x, p.y));
        } else {
            for (int i = 0; i <= 24; ++i)
                points.push_back(at(-10.0f + i * 0.5f, -4.5f * std::sin(i / 24.0f * 2.0f * kPi)));
            points.push_back(at(10.0f, 0.0f));
        }
        return points;
    });
    if (clock == LfoClock::Retrigger) { // the notes that start it
        c.fillCircle(at(-10.0f, 4.0f), 1.6f * scale, color);
        c.fillCircle(at(0.0f, 4.0f), 1.6f * scale, color);
    } else if (clock == LfoClock::Anchor) { // its ring, shank and stock, within 6 px of the middle, as the buttons hold
        c.strokeCircle(at(0.0f, -4.0f), 1.4f * scale, color, 1.1f);
        c.line(at(0.0f, -2.6f), at(0.0f, 5.2f), color, 1.4f);
        c.line(at(-2.8f, -0.8f), at(2.8f, -0.8f), color, 1.4f);
    } else if (clock == LfoClock::OneShot) {
        c.fillCircle(points.back(), 1.7f * scale, color);
    } else if (clock == LfoClock::Global) { // the one loop, with the note that starts it again at its crossing
        c.fillCircle(at(0.0f, 0.0f), 2.0f * scale, color);
    } else if (clock == LfoClock::Sustain) { // where its loop starts and ends, over the level
        for (const float x : {-3.0f, 3.0f})
            c.line(at(x, -6.0f), at(x, -0.5f), color, 1.1f);
    }
    c.polyline(points.data(), points.size(), color, 1.4f);
}

void polaritySign(Canvas &c, Point m, bool minus, Color color) {
    c.line({m.x - 4.5f, m.y}, {m.x + 4.5f, m.y}, color, 1.6f);
    if (!minus)
        c.line({m.x, m.y - 4.5f}, {m.x, m.y + 4.5f}, color, 1.6f);
}

void stereoIcon(Canvas &c, Point m, Color color) {
    for (const float side : {-1.0f, 1.0f}) { // a speaker each side, its cone opening outward
        const float back = m.x + side * 9.0f, mouth = m.x + side * 5.5f;
        const Point body[] = {{back, m.y - 2.0f}, {m.x + side * 11.5f, m.y - 2.0f}, {m.x + side * 11.5f, m.y + 2.0f},
                              {back, m.y + 2.0f}};
        const Point cone[] = {{back, m.y - 2.0f}, {mouth, m.y - 5.0f}, {mouth, m.y + 5.0f}, {back, m.y + 2.0f}};
        c.fillPolygon(body, std::size(body), color);
        c.fillPolygon(cone, std::size(cone), color);
    }
}

void speakerIcon(Canvas &c, Point m, Color color) {
    // Its box at the left, its cone opening to the right, and two waves going out from it (an arc's angle runs
    // clockwise from 12 o'clock, so 3 o'clock is half pi).
    const Point body[] = {{m.x - 7.0f, m.y - 2.0f}, {m.x - 4.0f, m.y - 2.0f}, {m.x - 4.0f, m.y + 2.0f},
                          {m.x - 7.0f, m.y + 2.0f}};
    const Point cone[] = {{m.x - 4.0f, m.y - 2.0f}, {m.x, m.y - 5.0f}, {m.x, m.y + 5.0f}, {m.x - 4.0f, m.y + 2.0f}};
    c.fillPolygon(body, std::size(body), color);
    c.fillPolygon(cone, std::size(cone), color);
    constexpr float kRight = kPi * 0.5f;
    c.arc({m.x, m.y}, 3.5f, kRight - 0.75f, kRight + 0.75f, color, 1.3f);
    c.arc({m.x, m.y}, 6.5f, kRight - 0.8f, kRight + 0.8f, color, 1.3f);
}

void noteIcon(Canvas &c, Point m, Color color) {
    // Its head an ellipse tilted up to the right, low and left of the middle; its stem up from the head's right; its
    // flag curling down to the right from the stem's top.
    const Point head{m.x - 1.8f, m.y + 3.8f};
    constexpr float kTilt = -0.35f, kRx = 3.2f, kRy = 2.2f;
    Point ellipse[16];
    for (int i = 0; i < 16; ++i) {
        const float a = i * 2.0f * kPi / 16.0f, x = kRx * std::cos(a), y = kRy * std::sin(a);
        ellipse[i] = {head.x + x * std::cos(kTilt) - y * std::sin(kTilt), head.y + x * std::sin(kTilt) + y * std::cos(kTilt)};
    }
    c.fillPolygon(ellipse, std::size(ellipse), color);
    const float stem = head.x + 2.8f;
    c.line({stem, head.y - 0.8f}, {stem, m.y - 6.0f}, color, 1.4f);
    const Point flag[] = {{stem, m.y - 6.0f}, {stem + 2.2f, m.y - 4.2f}, {stem + 3.6f, m.y - 2.4f}, {stem + 3.0f, m.y - 0.2f}};
    c.polyline(flag, std::size(flag), color, 1.4f);
}

void envModeIcon(Canvas &c, Point m, int mode, Color color, float scale) {
    auto at = [&](float x, float y) { return Point{m.x + x * scale, m.y + y * scale}; };
    if (mode == 2) { // its four levels, L1 to L4, as bars on a baseline
        c.line(at(-8.0f, 5.0f), at(8.0f, 5.0f), color.alpha(0.5f), 1.0f);
        const float x[] = {-5.25f, -1.75f, 1.75f, 5.25f}, top[] = {-5.0f, -1.5f, 0.0f, 2.5f};
        for (int k = 0; k < 4; ++k)
            c.line(at(x[k], 4.5f), at(x[k], top[k]), color, 2.4f);
        return;
    }
    if (mode == 0) {
        const Point points[] = {at(-8.0f, 5.0f), at(-5.0f, -4.5f), at(-3.0f, -4.5f), at(0.5f, 0.0f), at(4.5f, 0.0f),
                                at(7.5f, 5.0f)};
        c.polyline(points, std::size(points), color, 1.3f);
        return;
    }
    // Up, down a little and up again, as a curve drawn through its points (three of them dots).
    const Point points[] = {at(-7.0f, 4.5f),  at(-5.5f, -0.5f), at(-4.0f, -3.5f), at(-2.5f, -3.8f), at(-1.0f, -1.5f),
                            at(0.5f, 0.8f),   at(2.0f, 1.2f),   at(3.5f, 0.2f),   at(5.2f, -2.0f),  at(7.0f, -4.5f)};
    c.polyline(points, std::size(points), color, 1.3f);
    for (const Point &p : {points[0], points[6], points[9]})
        c.fillCircle(p, 1.6f * scale, color);
}

void polarityIcon(Canvas &c, Point m, bool bipolar, Color color, float scale) {
    const std::vector<double> key{static_cast<double>(Curve::PolarityIcon), m.x, m.y, bipolar ? 1.0 : 0.0, scale};
    const std::vector<Point> points = icons.get(key, [&] {
        std::vector<Point> points;
        for (int i = 0; i <= 16; ++i) {
            const float t = i / 16.0f;
            points.push_back({m.x + (-5.0f + 10.0f * t) * scale,
                              m.y + scale * (bipolar ? -3.5f * std::sin(2.0f * kPi * t)
                                                     : 3.5f - 3.5f * (1.0f - std::cos(2.0f * kPi * t)))});
        }
        return points;
    });
    const float base = bipolar ? m.y : m.y + 3.5f * scale;
    c.line({m.x - 5.5f * scale, base}, {m.x + 5.5f * scale, base}, color.alpha(0.5f), 1.0f);
    c.polyline(points.data(), points.size(), color, 1.3f);
}

void auxReverseIcon(Canvas &c, Point m, Color color) {
    for (const float side : {-1.0f, 1.0f}) { // up on the left, down on the right
        const float x = m.x + 2.75f * side, tip = m.y + 4.5f * side; // the right one's tip at its foot
        c.line({x, m.y - 4.5f * side}, {x, tip}, color, 1.3f);
        const Point head[] = {{x - 2.5f, tip - 2.5f * side}, {x, tip}, {x + 2.5f, tip - 2.5f * side}};
        c.polyline(head, std::size(head), color, 1.3f);
    }
}

void warpIcon(Canvas &c, Rect r, OpWarp warp, Color color) {
    std::vector<double> key = curveKey(Curve::WarpIcon, r);
    key.push_back(static_cast<double>(warp));
    const std::vector<Point> points = icons.get(key, [&] {
        // Steps at full, so its eight steps read as steps at this size (at three quarters they blur into a sine),
        // traced finely enough that each rise stays sharp. Sync at 6.25 times a cycle, which still reads at this size.
        const bool steps = warp == OpWarp::Steps;
        const double amount = steps ? 1.0 : warp == OpWarp::Sync ? 5.25 / (kMaxSyncWarp - 1.0) : 0.75;
        const WarpCoefs coefs = warpCoefs(warp, amount);
        const int n = steps ? 160 : 40;
        std::vector<Point> line;
        for (int i = 0; i <= n; ++i) {
            const double p = i == n ? 1.0 : static_cast<double>(i) / n;
            const double y = std::sin(2.0 * std::numbers::pi * warpPhase(coefs, p));
            line.push_back({r.x + r.w * static_cast<float>(i) / n, r.center().y - static_cast<float>(y) * r.h * 0.5f});
        }
        return line;
    });
    c.polyline(points.data(), points.size(), color, 1.3f);
}

void uniCurveIcon(Canvas &c, Point m, UniCurve curve, Color color) {
    const UnisonSpreadOut at = unisonSpread(5, curve, UniPan::Ramp, 0.0, 3u, 0); // Random's: one such spread
    for (int k = 0; k < 5; ++k) {
        const float x = std::round(m.x + static_cast<float>(at.detune[k]) * 6.0f) + 0.5f;
        c.line({x, m.y - 4.5f}, {x, m.y + 4.5f}, k == 2 && curve != UniCurve::Random ? color : color.alpha(0.8f), 1.3f);
    }
}

void uniPanIcon(Canvas &c, Point m, UniPan pan, Color color) {
    const UnisonSpreadOut at = unisonSpread(5, UniCurve::Linear, pan, 0.0, 5u, 0);
    for (int k = 0; k < 5; ++k)
        c.fillCircle({m.x + static_cast<float>(at.pan[k]) * 6.0f, m.y + 5.0f - 2.5f * k}, 1.5f, color);
}

void routeModeIcon(Canvas &c, Point m, RouteMode mode, Color color, float scale) {
    auto at = [&](float x, float y) { return Point{m.x + x * scale, m.y + y * scale}; };
    const float width = scale < 0.9f ? 1.1f : 1.4f;
    switch (mode) {
    case RouteMode::LinearFm:
        c.line(at(-4.5f, 4.0f), at(4.5f, -4.0f), color, width);
        c.line(at(-5.0f, 4.5f), at(5.0f, 4.5f), color.alpha(0.5f), 1.0f);
        break;
    case RouteMode::ExpFm: {
        const std::vector<double> key{static_cast<double>(Curve::RouteIcon), m.x, m.y, scale};
        const std::vector<Point> points = icons.get(key, [&] {
            std::vector<Point> points;
            for (int i = 0; i <= 12; ++i) {
                const float t = i / 12.0f;
                points.push_back(at(-4.5f + 9.0f * t, 4.0f - 8.0f * (std::exp2(4.0f * t) - 1.0f) / 15.0f));
            }
            return points;
        });
        c.line(at(-5.0f, 4.5f), at(5.0f, 4.5f), color.alpha(0.5f), 1.0f);
        c.polyline(points.data(), points.size(), color, width);
        break;
    }
    case RouteMode::Ring: {
        c.strokeCircle(m, 4.5f * scale, color, width - 0.1f);
        const float d = 4.5f * 0.7071f;
        c.line(at(-d, -d), at(d, d), color, width - 0.2f);
        c.line(at(-d, d), at(d, -d), color, width - 0.2f);
        break;
    }
    default: // Phase
        c.strokeCircle(m, 3.2f * scale, color, width - 0.1f);
        c.line(at(0.0f, -5.5f), at(0.0f, 5.5f), color, width - 0.1f);
        break;
    }
}

void feedbackModeIcon(Canvas &c, Point m, FeedbackMode mode, Color color, float scale) {
    auto at = [&](float x, float y) { return Point{m.x + x * scale, m.y + y * scale}; };
    const float width = scale < 0.9f ? 1.1f : 1.4f;
    std::vector<Point> points;
    if (mode == FeedbackMode::Dx7) { // a rising wave held in steps
        constexpr float kSteps[] = {3.5f, 1.0f, -2.0f, -4.0f, -2.0f};
        for (int k = 0; k < 5; ++k) {
            points.push_back(at(-5.0f + 2.0f * k, kSteps[k]));
            points.push_back(at(-3.0f + 2.0f * k, kSteps[k]));
        }
    } else {
        for (int i = 0; i <= 16; ++i) {
            const float t = i / 16.0f;
            points.push_back(at(-5.0f + 10.0f * t, -4.0f * std::sin(t * std::numbers::pi_v<float> * 1.5f)));
        }
    }
    c.polyline(points.data(), points.size(), color, width);
}

// A small picture of each effect, for its card's title and the ADD EFFECT list.
void splitIcon(Canvas &c, Rect r, Color color, int bands) {
    const Point from{r.x, r.center().y}, fork{r.x + r.w * 0.4f, r.center().y};
    c.line(from, fork, color, 1.5f);
    for (float y : {-0.45f, 0.45f})
        c.line(fork, {r.right(), r.center().y + y * r.h}, color, 1.5f);
    if (bands >= 3)
        c.line(fork, {r.right(), r.center().y}, color, 1.5f);
}

void joinIcon(Canvas &c, Rect r, Color color, int bands) {
    const Point meet{r.x + r.w * 0.6f, r.center().y};
    c.line({r.x, r.center().y - 0.45f * r.h}, meet, color, 1.5f);
    c.line({r.x, r.center().y + 0.45f * r.h}, meet, color, 1.5f);
    if (bands >= 3)
        c.line({r.x, r.center().y}, meet, color, 1.5f);
    c.line(meet, {r.right(), r.center().y}, color, 1.5f);
}

void binIcon(Canvas &c, Point m, Color color) {
    c.line({m.x - 6.0f, m.y - 4.5f}, {m.x + 6.0f, m.y - 4.5f}, color, 1.3f); // its lid
    const Point handle[] = {{m.x - 2.0f, m.y - 4.5f}, {m.x - 2.0f, m.y - 6.5f}, {m.x + 2.0f, m.y - 6.5f},
                            {m.x + 2.0f, m.y - 4.5f}};
    c.polyline(handle, 4, color, 1.2f);
    const Point body[] = {{m.x - 4.5f, m.y - 3.0f}, {m.x - 3.5f, m.y + 6.5f}, {m.x + 3.5f, m.y + 6.5f},
                          {m.x + 4.5f, m.y - 3.0f}};
    c.polyline(body, 4, color, 1.3f);
    for (const float x : {-1.5f, 1.5f})
        c.line({m.x + x, m.y - 1.0f}, {m.x + x * 0.8f, m.y + 4.5f}, color, 1.1f);
}

void fxModeIcon(Canvas &c, Point m, bool graph, Color color) {
    if (!graph) { // three cards in a row
        for (int i = -1; i <= 1; ++i)
            c.strokeRect({m.x + i * 6.0f - 2.5f, m.y - 5.0f, 5.0f, 10.0f}, color, 1.2f, 1.0f);
        return;
    }
    // A node forking into two, which meet again
    const Point a{m.x - 8.0f, m.y}, b{m.x + 8.0f, m.y}, up{m.x, m.y - 5.0f}, down{m.x, m.y + 5.0f};
    c.line(a, up, color, 1.2f);
    c.line(a, down, color, 1.2f);
    c.line(up, b, color, 1.2f);
    c.line(down, b, color, 1.2f);
    for (const Point p : {a, b, up, down})
        c.fillCircle(p, 1.8f, color);
}

void fxIcon(Canvas &c, Rect r, FxType type, Color color) {
    std::vector<Point> points;
    auto at = [&](float x, float y) { points.push_back({r.x + x * r.w, r.center().y - y * r.h * 0.5f}); };
    auto stroke = [&](Color tint) {
        c.polyline(points.data(), points.size(), tint, 1.4f);
        points.clear();
    };
    auto curve = [&](auto &&y) { // y(x) for x across, -1..1 up
        for (int i = 0; i <= 24; ++i)
            at(i / 24.0f, y(i / 24.0f));
        stroke(color);
    };
    auto bar = [&](float x, float height, Color tint) {
        c.line({r.x + x * r.w, r.bottom()}, {r.x + x * r.w, r.bottom() - height * r.h}, tint, 1.6f);
    };
    auto notch = [](float x, float at, float narrow) { return std::exp(-(x - at) * (x - at) * narrow); };
    switch (type) {
    case FxType::Shaper: // a sine with its top and bottom cut flat
        curve([](float x) { return std::clamp(1.7f * std::sin(2.0f * kPi * x), -1.0f, 1.0f) * 0.8f; });
        break;
    case FxType::Delay: // the sound, then echoes, each softer
        bar(0.1f, 1.0f, color);
        bar(0.5f, 0.6f, color);
        bar(0.9f, 0.32f, color);
        break;
    case FxType::Eq: // three faders
        for (int k = 0; k < 3; ++k) {
            const float x = r.x + (0.17f + 0.33f * k) * r.w;
            const float y = r.y + (k == 1 ? 0.7f : (k == 0 ? 0.35f : 0.5f)) * r.h;
            c.line({x, r.y}, {x, r.bottom()}, color.alpha(0.45f), 1.0f);
            c.fillRect({x - 2.5f, y - 1.5f, 5.0f, 3.0f}, color, 1.0f);
        }
        break;
    case FxType::ParamEq: // a bell
        curve([&](float x) { return -0.6f + 1.4f * notch(x, 0.5f, 25.0f); });
        break;
    case FxType::Filter: // a low-pass, with a little resonance at its corner
        curve([&](float x) { return x < 0.5f ? 0.3f + 0.4f * notch(x, 0.5f, 60.0f) : 0.7f - 3.2f * (x - 0.5f); });
        break;
    case FxType::Compressor: // output against input, bending over at the threshold
        curve([](float x) { return x < 0.55f ? -1.0f + 2.4f * x : 0.32f + 0.5f * (x - 0.55f); });
        break;
    case FxType::MultiDyn: { // over three bands, levels pressed toward the middle: down from above, up from below
        for (float x : {1.0f / 3.0f, 2.0f / 3.0f})
            c.line({r.x + x * r.w, r.y}, {r.x + x * r.w, r.bottom()}, color.alpha(0.4f), 1.0f);
        const float mid = r.center().y;
        c.line({r.x, mid}, {r.right(), mid}, color, 1.4f);
        for (float side : {-1.0f, 1.0f}) { // the arrow down on the left, up on the right
            const float x = r.x + (side < 0.0f ? 0.25f : 0.75f) * r.w;
            const float from = mid + side * 0.5f * r.h, to = mid + side * 0.14f * r.h;
            c.line({x, from}, {x, to + side * 1.5f}, color, 1.4f);
            const Point head[] = {{x - 2.8f, to + side * 2.8f}, {x + 2.8f, to + side * 2.8f}, {x, to}};
            c.fillPolygon(head, 3, color);
        }
        break;
    }
    case FxType::Reverb: // a dense tail dying away
        for (int k = 0; k < 8; ++k)
            bar(0.06f + 0.125f * k, 1.0f - 0.115f * k, color.alpha(k == 0 ? 1.0f : 0.75f));
        break;
    case FxType::Phaser: // a few wide notches
        curve([&](float x) { return 0.6f - 1.4f * (notch(x, 0.28f, 90.0f) + notch(x, 0.72f, 90.0f)); });
        break;
    case FxType::Flanger: // a comb of narrow notches
        curve([&](float x) {
            float y = 0.6f;
            for (int k = 0; k < 4; ++k)
                y -= 1.5f * notch(x, 0.125f + 0.25f * k, 500.0f);
            return y;
        });
        break;
    case FxType::LoFi: { // a sine, faint, and the steps a few bits and a low rate make of it
        for (int i = 0; i <= 24; ++i)
            at(i / 24.0f, 0.75f * std::sin(2.0f * kPi * i / 24.0f));
        stroke(color.alpha(0.35f));
        std::vector<Point> steps;
        for (int k = 0; k < 8; ++k) {
            const float y = std::round(3.0f * std::sin(2.0f * kPi * (k + 0.5f) / 8.0f)) / 3.0f * 0.75f;
            for (const float x : {k / 8.0f, (k + 1) / 8.0f})
                steps.push_back({r.x + x * r.w, r.center().y - y * 0.5f * r.h});
        }
        c.polyline(steps.data(), steps.size(), color, 1.4f);
        break;
    }
    case FxType::Chorus: // three voices of a wave, each a little apart from the next, fainter
        for (int k = 2; k >= 0; --k) {
            for (int i = 0; i <= 24; ++i) {
                const float x = i / 24.0f;
                at(x, 0.6f * std::sin(2.0f * kPi * x + 0.9f * k));
            }
            stroke(color.alpha(1.0f - 0.3f * k));
        }
        break;
    case FxType::Disperser: { // a chirp: the sound smeared, its cycles drawn out
        std::vector<Point> chirp;
        for (int i = 0; i <= 40; ++i) {
            const float x = i / 40.0f;
            chirp.push_back({r.x + x * r.w, r.y + r.h * (0.5f - 0.42f * std::sin(2.0f * kPi * (1.0f + 3.0f * x) * x))});
        }
        c.polyline(chirp.data(), chirp.size(), color, 1.4f);
        break;
    }
    case FxType::FreqShifter: { // a partial, moved along
        bar(0.12f, 0.9f, color.alpha(0.4f));
        bar(0.88f, 0.9f, color);
        const float y = r.y + 0.35f * r.h;
        c.line({r.x + 0.28f * r.w, y}, {r.x + 0.7f * r.w, y}, color, 1.4f);
        const Point head[] = {{r.x + 0.76f * r.w, y}, {r.x + 0.64f * r.w, y - 3.0f}, {r.x + 0.64f * r.w, y + 3.0f}};
        c.fillPolygon(head, 3, color);
        break;
    }
    case FxType::Widener: { // the middle, and the sound spreading out of it to both sides
        const float cx = r.center().x;
        c.line({cx, r.y}, {cx, r.bottom()}, color.alpha(0.5f), 1.4f);
        for (float side : {-1.0f, 1.0f}) {
            const Point wing[] = {{cx + side * 0.2f * r.w, r.y + 0.1f * r.h},
                                  {cx + side * 0.48f * r.w, r.center().y},
                                  {cx + side * 0.2f * r.w, r.bottom() - 0.1f * r.h}};
            c.polyline(wing, 3, color, 1.4f);
        }
        break;
    }
    case FxType::Amp: { // a combo seen from the front: its name and knobs along the top, over the grille cloth
        const Rect box{r.x + 0.7f, r.y + 0.7f, r.w - 1.4f, r.h - 1.4f};
        c.strokeRect(box, color, 1.3f, kRadiusMark);
        const float strip = box.y + 0.34f * box.h, knobs = (box.y + strip) * 0.5f;
        c.line({box.x, strip}, {box.right(), strip}, color, 1.1f);
        c.line({box.x + 0.14f * box.w, knobs}, {box.x + 0.36f * box.w, knobs}, color, 1.4f); // the name
        for (float x : {0.57f, 0.72f, 0.87f})
            c.fillCircle({box.x + x * box.w, knobs}, 1.0f, color);
        for (float t : {0.3f, 0.65f}) { // the cloth
            const float y = strip + t * (box.bottom() - strip);
            c.line({box.x + 0.14f * box.w, y}, {box.right() - 0.14f * box.w, y}, color.alpha(0.6f), 1.0f);
        }
        break;
    }
    case FxType::Utility: { // the stereo field as its display draws it: wide at the top, the bass narrowed to the middle
        const float cx = r.center().x, waist = r.y + 0.62f * r.h;
        for (float side : {-1.0f, 1.0f}) {
            std::vector<Point> edge;
            for (int i = 0; i <= 8; ++i) {
                const float t = i / 8.0f; // from the top down to the waist
                edge.push_back({cx + side * 0.46f * r.w * (1.0f - t * t), r.y + 0.08f * r.h + t * (waist - r.y - 0.08f * r.h)});
            }
            c.polyline(edge.data(), edge.size(), color, 1.4f);
        }
        c.line({cx, waist}, {cx, r.bottom() - 0.04f * r.h}, color, 1.4f);
        break;
    }
    case FxType::MultiComp: // retired, never offered
    case FxType::None:
    case FxType::Count:
        break;
    }
}

// A band shape's response in a few strokes: frequency across, level up. Cuts show a little resonance
// at their corner, which tells them from the shelves.
void peqIcon(Canvas &c, Rect r, PeqType type, Color color) {
    std::vector<double> key = curveKey(Curve::PeqIcon, r);
    key.push_back(static_cast<double>(type));
    const std::vector<Point> points = icons.get(key, [&] {
        std::vector<Point> points;
        const double q = normFromQ(isCut(type) ? 2.2 : 0.7);
        for (int i = 0; i <= 20; ++i) {
            const double x = i / 20.0;
            const double db = 20.0 * std::log10(peqResponse(cutoffFromNorm(0.15 + 0.7 * x), type, 0.5, 9.0, q));
            points.push_back({r.x + static_cast<float>(x) * r.w,
                              r.center().y - static_cast<float>(std::clamp(db, -15.0, 15.0) / 15.0) * r.h * 0.5f});
        }
        // Centered by the height the curve takes, not by its 0 dB line: a bell rises above it, a cut falls below.
        const auto [low, high] = std::minmax_element(points.begin(), points.end(),
                                                     [](Point a, Point b) { return a.y < b.y; });
        const float shift = r.center().y - 0.5f * (low->y + high->y);
        for (Point &point : points)
            point.y += shift;
        return points;
    });
    c.polyline(points.data(), points.size(), color, 1.4f);
}

// --- Wave icons, one cycle across r.

std::vector<Point> lfoPoints(LfoShape shape, Rect r) {
    std::vector<Point> points;
    auto at = [&](float t, float v) { points.push_back({r.x + t * r.w, r.center().y - v * r.h * 0.5f}); };
    switch (shape) {
    case LfoShape::Sine:
        for (int i = 0; i <= 48; ++i)
            at(i / 48.0f, std::sin(2.0f * kPi * i / 48.0f));
        break;
    case LfoShape::Triangle:
        at(0.0f, 0.0f);
        at(0.25f, 1.0f);
        at(0.75f, -1.0f);
        at(1.0f, 0.0f);
        break;
    case LfoShape::Saw:
        at(0.0f, -1.0f);
        at(1.0f, 1.0f);
        at(1.0f, -1.0f);
        break;
    case LfoShape::Square:
        at(0.0f, 1.0f);
        at(0.5f, 1.0f);
        at(0.5f, -1.0f);
        at(1.0f, -1.0f);
        break;
    case LfoShape::Random: {
        const float steps[] = {0.35f, -0.7f, 0.85f, -0.25f};
        for (int i = 0; i < 4; ++i) {
            at(i / 4.0f, steps[i]);
            at((i + 1) / 4.0f, steps[i]);
        }
        break;
    }
    case LfoShape::Custom: // straight lines between points you can drag; see customShapeDots()
        at(0.0f, -0.7f);
        at(0.35f, 0.8f);
        at(0.7f, -0.1f);
        at(1.0f, 0.6f);
        break;
    case LfoShape::Count:
        break;
    }
    return points;
}

// The Custom icon's line has a dot on each point, like the shape editor's handles.
void customShapeDots(Canvas &c, Rect r, Color color) {
    for (const Point &point : lfoPoints(LfoShape::Custom, r)) {
        c.fillCircle(point, 2.6f, kRaised);
        c.strokeCircle(point, 2.0f, color, 1.3f);
    }
}

std::vector<Point> wavePoints(OpWave wave, Rect r) {
    switch (wave) {
    case OpWave::Sine:
        return lfoPoints(LfoShape::Sine, r);
    case OpWave::Triangle:
        return lfoPoints(LfoShape::Triangle, r);
    case OpWave::Saw:
        return lfoPoints(LfoShape::Saw, r);
    case OpWave::Square:
        return lfoPoints(LfoShape::Square, r);
    default:
        break;
    }
    std::vector<Point> points;
    auto at = [&](float t, float v) { points.push_back({r.x + t * r.w, r.center().y - v * r.h * 0.5f}); };
    switch (wave) {
    case OpWave::Pulse:
        at(0.0f, 1.0f);
        at(0.25f, 1.0f);
        at(0.25f, -1.0f);
        at(1.0f, -1.0f);
        break;
    case OpWave::HalfSine:
        for (int i = 0; i <= 24; ++i)
            at(i / 48.0f, 2.0f * std::sin(kPi * i / 24.0f) - 1.0f);
        at(1.0f, -1.0f);
        break;
    case OpWave::AbsSine:
        for (int i = 0; i <= 48; ++i)
            at(i / 48.0f, 2.0f * std::abs(std::sin(2.0f * kPi * i / 48.0f)) - 1.0f);
        break;
    case OpWave::AltSine: // a whole sine in the first half, then flat
        for (int i = 0; i <= 24; ++i)
            at(i / 48.0f, std::sin(2.0f * kPi * i / 24.0f));
        at(1.0f, 0.0f);
        break;
    case OpWave::Organ: // its drawbars added up
        for (int i = 0; i <= 48; ++i) {
            const float t = 2.0f * kPi * i / 48.0f;
            at(i / 48.0f, 0.44f * (std::sin(t) + std::sin(2.0f * t) +
                                   0.5f * (std::sin(3.0f * t) + std::sin(4.0f * t)) +
                                   0.25f * (std::sin(6.0f * t) + std::sin(8.0f * t))));
        }
        break;
    case OpWave::Vowel: // a ripple at the formant, dying away through each cycle
        for (int i = 0; i <= 48; ++i) {
            const float t = i / 48.0f;
            at(t, std::exp(-3.5f * t) * std::sin(2.0f * kPi * 4.0f * t + 0.6f));
        }
        break;
    case OpWave::Noise: {
        const float values[] = {0.1f, 0.8f, -0.5f, 0.3f, -0.9f, 0.6f, -0.2f, 0.9f, -0.7f, 0.2f, -0.4f, 0.7f, -0.8f};
        for (int i = 0; i < 13; ++i)
            at(i / 12.0f, values[i]);
        break;
    }
    case OpWave::Custom: // a few partials added up, standing for whatever was drawn
        for (int i = 0; i <= 48; ++i) {
            const float t = 2.0f * kPi * i / 48.0f;
            at(i / 48.0f, 0.65f * std::sin(t) + 0.35f * std::sin(3.0f * t + 0.6f) + 0.2f * std::sin(5.0f * t));
        }
        break;
    default:
        break;
    }
    return points;
}

// An LFO shape's or a wave's icon, as lfoPoints() and wavePoints() draw it, kept with the other icons.
std::vector<Point> shapeIcon(LfoShape shape, Rect r) {
    std::vector<double> key = curveKey(Curve::LfoIcon, r);
    key.push_back(static_cast<double>(shape));
    return icons.get(key, [&] { return lfoPoints(shape, r); });
}
std::vector<Point> waveIcon(OpWave wave, Rect r) {
    std::vector<double> key = curveKey(Curve::WaveIcon, r);
    key.push_back(static_cast<double>(wave));
    return icons.get(key, [&] { return wavePoints(wave, r); });
}

// --- The type lists' icons.

namespace {
// A curve across `r`, x from 0 to 1 at `n` steps, y from -1 (bottom) to 1 (top), its points kept as the icons' are.
template <class F>
std::vector<Point> iconCurve(Rect r, int kind, int which, int n, F &&y) {
    const std::vector<double> key{static_cast<double>(Curve::TypeIcon), r.x, r.y, r.w, r.h, static_cast<double>(kind),
                                  static_cast<double>(which)};
    return icons.get(key, [&] {
        std::vector<Point> points;
        for (int i = 0; i <= n; ++i) {
            const double x = static_cast<double>(i) / n;
            points.push_back({r.x + static_cast<float>(x) * r.w,
                              r.center().y - static_cast<float>(std::clamp(y(x), -1.0, 1.0)) * 0.5f * r.h});
        }
        return points;
    });
}
} // namespace

// Its transfer curve, input across and output up, driven so its character shows, scaled to fill the box; Custom a
// line through points, as an LFO's Custom shape is drawn; Stack three layers stacked, a flat plate and two under it.
void clipModeIcon(Canvas &c, Rect r, ClipMode mode, Color color) {
    if (mode == ClipMode::Stack) {
        const float m = r.center().x, w = 7.0f, h = 2.0f;
        const Point plate[] = {{m - w, r.y + h}, {m, r.y}, {m + w, r.y + h}, {m, r.y + 2.0f * h}, {m - w, r.y + h}};
        c.polyline(plate, 5, color, 1.3f);
        for (const float dy : {2.8f, 5.6f}) {
            const Point layer[] = {{m - w, r.y + h + dy}, {m, r.y + 2.0f * h + dy}, {m + w, r.y + h + dy}};
            c.polyline(layer, 3, color, 1.3f);
        }
        return;
    }
    if (mode == ClipMode::Custom) {
        const Point points[] = {{r.x, r.bottom()}, {r.x + 0.35f * r.w, r.y + 0.6f * r.h},
                                {r.x + 0.65f * r.w, r.y + 0.4f * r.h}, {r.right(), r.y}};
        c.polyline(points, 4, color, 1.5f);
        for (const Point p : points)
            c.fillCircle(p, 1.6f, color);
        return;
    }
    const double drive = mode == ClipMode::SineFold || mode == ClipMode::Fold ? 2.2 : mode == ClipMode::Hard ? 1.6 : 2.5;
    double top = -1.0; // how far it reaches, worked out only as the cache takes its points
    const std::vector<Point> points = iconCurve(r, 0, static_cast<int>(mode), 40, [&](double x) {
        if (top < 0.0) {
            top = 0.0;
            for (int i = 0; i <= 40; ++i)
                top = std::max(top, std::abs(clipShape(mode, drive * (2.0 * i / 40.0 - 1.0))));
        }
        return clipShape(mode, drive * (2.0 * x - 1.0)) / std::max(top, 1e-6);
    });
    c.polyline(points.data(), points.size(), color, 1.5f);
}

namespace {
// An arc about `m`, `radius` across and `ry` up and down, from angle `from` to `to` (radians, 0 to the right, going
// clockwise on screen as y grows down).
std::vector<Point> iconArc(Point m, float radius, float ry, float from, float to, int steps = 16) {
    std::vector<Point> points;
    for (int i = 0; i <= steps; ++i) {
        const float t = from + (to - from) * i / steps;
        points.push_back({m.x + radius * std::cos(t), m.y + ry * std::sin(t)});
    }
    return points;
}
void iconLine(Canvas &c, std::initializer_list<Point> points, Color color, float width = 1.3f) {
    c.polyline(points.begin(), points.size(), color, width);
}
} // namespace

// The reverb's algorithms as the places they sound like: a hall's columns under its roof, a room as a box seen from
// its open side, a plate hung on its two wires, and a shimmer's sparkles.
void reverbTypeIcon(Canvas &c, Rect r, ReverbType type, Color color) {
    const Point m = r.center();
    switch (type) {
    case ReverbType::Hall:
        iconLine(c, {{m.x - 8.0f, m.y - 2.0f}, {m.x, m.y - 6.0f}, {m.x + 8.0f, m.y - 2.0f}, {m.x - 8.0f, m.y - 2.0f}},
                 color);
        for (const float x : {-5.5f, -1.8f, 1.8f, 5.5f})
            c.line({m.x + x, m.y - 1.0f}, {m.x + x, m.y + 4.5f}, color, 1.2f);
        c.line({m.x - 8.0f, m.y + 5.5f}, {m.x + 8.0f, m.y + 5.5f}, color, 1.3f);
        break;
    case ReverbType::Room: // the back wall, and the floor's and ceiling's edges running out to the front
        c.strokeRect({m.x - 3.0f, m.y - 3.0f, 6.0f, 6.0f}, color, 1.2f);
        for (const float sx : {-1.0f, 1.0f})
            for (const float sy : {-1.0f, 1.0f})
                c.line({m.x + 3.0f * sx, m.y + 3.0f * sy}, {m.x + 7.5f * sx, m.y + 6.0f * sy}, color, 1.2f);
        break;
    case ReverbType::Plate:
        c.line({m.x - 4.0f, m.y - 6.0f}, {m.x - 4.0f, m.y - 2.5f}, color, 1.0f);
        c.line({m.x + 4.0f, m.y - 6.0f}, {m.x + 4.0f, m.y - 2.5f}, color, 1.0f);
        c.strokeRect({m.x - 7.0f, m.y - 2.5f, 14.0f, 8.0f}, color, 1.3f);
        c.line({m.x - 4.0f, m.y + 1.5f}, {m.x + 4.0f, m.y + 1.5f}, color, 1.0f); // a ripple across it
        break;
    default: { // Shimmer: a four-pointed star and two small ones
        auto star = [&](Point p, float size) {
            const float k = 0.28f * size;
            iconLine(c, {{p.x, p.y - size}, {p.x + k, p.y - k}, {p.x + size, p.y}, {p.x + k, p.y + k}, {p.x, p.y + size},
                         {p.x - k, p.y + k}, {p.x - size, p.y}, {p.x - k, p.y - k}, {p.x, p.y - size}},
                     color, 1.2f);
        };
        star({m.x - 2.0f, m.y + 0.5f}, 5.5f);
        star({m.x + 5.5f, m.y - 4.0f}, 2.5f);
        c.fillCircle({m.x + 6.0f, m.y + 4.0f}, 1.2f, color);
        break;
    }
    }
}

// The amp's models as what they play: a clean tone's gem, the blues' notes, a crunch's crackle, a lead's flame, a heavy
// anvil, a bass clef and a fuzzy ball.
void ampModelIcon(Canvas &c, Rect r, AmpModel model, Color color) {
    const Point m = r.center();
    switch (model) {
    case AmpModel::Clean: // a cut gem: its crown, its girdle and its point
        iconLine(c, {{m.x - 7.0f, m.y - 2.0f}, {m.x - 4.0f, m.y - 5.5f}, {m.x + 4.0f, m.y - 5.5f}, {m.x + 7.0f, m.y - 2.0f},
                     {m.x, m.y + 6.0f}, {m.x - 7.0f, m.y - 2.0f}, {m.x + 7.0f, m.y - 2.0f}},
                 color);
        iconLine(c, {{m.x - 2.0f, m.y - 5.5f}, {m.x - 3.0f, m.y - 2.0f}, {m.x, m.y + 6.0f}, {m.x + 3.0f, m.y - 2.0f},
                     {m.x + 2.0f, m.y - 5.5f}},
                 color, 1.0f);
        break;
    case AmpModel::Blues: // two quavers beamed together
        for (const float x : {-4.5f, 3.5f}) {
            c.fillCircle({m.x + x, m.y + 4.0f}, 2.2f, color);
            c.line({m.x + x + 2.0f, m.y + 4.0f}, {m.x + x + 2.0f, m.y - 5.0f}, color, 1.2f);
        }
        c.line({m.x - 2.5f, m.y - 5.0f}, {m.x + 5.5f, m.y - 6.0f}, color, 2.0f);
        break;
    case AmpModel::Crunch: // a crackle
        iconLine(c, {{m.x - 8.0f, m.y + 1.0f}, {m.x - 5.0f, m.y - 4.0f}, {m.x - 2.5f, m.y + 3.0f}, {m.x, m.y - 6.0f},
                     {m.x + 2.5f, m.y + 5.0f}, {m.x + 5.0f, m.y - 3.0f}, {m.x + 8.0f, m.y + 1.0f}},
                 color);
        break;
    case AmpModel::Lead: { // a flame: a round foot, rising to a tip with a lick of flame beside it
        std::vector<Point> flame = iconArc({m.x, m.y + 2.0f}, 4.5f, 4.0f, 0.0f, kPi, 12);
        for (const Point p : {Point{-4.0f, -1.5f}, Point{-1.5f, -4.0f}, Point{0.5f, -7.0f}, Point{1.5f, -3.5f},
                              Point{3.5f, -5.0f}, Point{4.5f, -1.0f}, Point{4.5f, 2.0f}})
            flame.push_back({m.x + p.x, m.y + p.y});
        c.polyline(flame.data(), flame.size(), color, 1.3f);
        iconLine(c, {{m.x - 1.5f, m.y + 4.5f}, {m.x - 1.5f, m.y + 1.5f}, {m.x + 0.5f, m.y - 1.0f}, {m.x + 1.5f, m.y + 2.5f},
                     {m.x - 1.5f, m.y + 4.5f}},
                 color, 1.0f);
        break;
    }
    case AmpModel::Heavy: // an anvil: its face and horn, its waist and its foot
        iconLine(c, {{m.x - 8.0f, m.y - 3.5f}, {m.x + 7.0f, m.y - 3.5f}, {m.x + 7.0f, m.y - 0.5f}, {m.x + 3.0f, m.y - 0.5f},
                     {m.x + 2.0f, m.y + 2.5f}, {m.x + 5.0f, m.y + 5.0f}, {m.x - 5.0f, m.y + 5.0f}, {m.x - 2.0f, m.y + 2.5f},
                     {m.x - 3.0f, m.y - 0.5f}, {m.x - 4.5f, m.y - 0.5f}, {m.x - 8.0f, m.y - 3.5f}},
                 color);
        break;
    case AmpModel::Bass: { // a bass clef: its curl and its two dots
        std::vector<Point> curl = iconArc({m.x - 2.0f, m.y - 1.5f}, 4.0f, 4.0f, 1.0f * kPi, 2.2f * kPi);
        curl.push_back({m.x - 6.0f, m.y + 6.0f});
        c.polyline(curl.data(), curl.size(), color, 1.4f);
        c.fillCircle({m.x - 5.5f, m.y - 1.5f}, 1.3f, color);
        c.fillCircle({m.x + 5.0f, m.y - 3.5f}, 1.1f, color);
        c.fillCircle({m.x + 5.0f, m.y + 0.5f}, 1.1f, color);
        break;
    }
    default: // Fuzz: a ball of fuzz, spikes all round
        c.strokeCircle(m, 3.0f, color, 1.2f);
        for (int i = 0; i < 10; ++i) {
            const float t = i * 2.0f * kPi / 10.0f;
            c.line({m.x + 4.0f * std::cos(t), m.y + 4.0f * std::sin(t)},
                   {m.x + 6.5f * std::cos(t), m.y + 6.0f * std::sin(t)}, color, 1.1f);
        }
        break;
    }
}

// CC a knob turned, Pressure a key pressed down onto its bed, Slide a finger moving up and down.
void midiInputIcon(Canvas &c, Rect r, MidiInput input, Color color) {
    const Point m = r.center();
    if (input == MidiInput::Cc) {
        c.strokeCircle(m, 4.5f, color, 1.3f);
        c.line(m, {m.x + 2.6f, m.y - 3.4f}, color, 1.3f);
    } else if (input == MidiInput::Pressure) {
        c.line({m.x - 6.0f, r.bottom()}, {m.x + 6.0f, r.bottom()}, color, 1.3f);
        c.line({m.x, r.y}, {m.x, r.bottom() - 3.0f}, color, 1.3f);
        c.line({m.x - 2.5f, r.bottom() - 5.5f}, {m.x, r.bottom() - 3.0f}, color, 1.3f);
        c.line({m.x + 2.5f, r.bottom() - 5.5f}, {m.x, r.bottom() - 3.0f}, color, 1.3f);
    } else {
        c.line({m.x, r.y}, {m.x, r.bottom()}, color, 1.3f);
        for (const float way : {-1.0f, 1.0f}) {
            const Point tip{m.x, way < 0.0f ? r.y : r.bottom()};
            c.line(tip, {tip.x - 2.5f, tip.y - way * 2.5f}, color, 1.3f);
            c.line(tip, {tip.x + 2.5f, tip.y - way * 2.5f}, color, 1.3f);
        }
    }
}

} // namespace fmvibe::gui::detail
