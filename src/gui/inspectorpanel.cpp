// The inspector (InspectorPanel, see inspectorpanel.h): the lens over the routing panel's left end and the page of the
// node it shows, an operator's, a filter's or a shaper's: their widgets and popups, painting (the lens, the title, the
// unison copies, the scope, the noise's spectrum, the I/O rows, the filter's response and the shaper's curve), the
// waves and their list, the tabs, the filter's handle and the I/O rows' scrolling. The knobs, switches, lists,
// depths and envelope on its pages are the View's, as wherever they show; a filter's display is filterdisplay.h's,
// shared with the filter effect's card.

#include "inspectorpanel.h"

#include "filterdisplay.h"
#include "icons.h"
#include "layout.h"
#include "lists.h"
#include "routing.h"
#include "shapeeditor.h"
#include "theme.h"
#include "../rateenvelope.h"
#include "../uistrings.h"
#include "../unison.h"
#include "../warp.h"
#include "../wavetable.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iterator>

namespace fmvibe::gui {

using namespace detail;

namespace {
// A Rate/Level envelope's rate and level of segment `k` (0-3).
int rateParam(int op, int k) { return paramIndex(op, static_cast<OpParam>(static_cast<int>(OpParam::EnvRate1) + k)); }
int rateLevelParam(int op, int k) {
    return paramIndex(op, static_cast<OpParam>(static_cast<int>(OpParam::EnvLevel1) + k));
}

// `value` as `format` prints it, for the numbers a wording takes.
std::string number(const char *format, double value) {
    char text[32];
    std::snprintf(text, sizeof(text), format, value);
    return text;
}

} // namespace

InspectorPanel::InspectorPanel(PanelHost &host, ShapeEditor &shapes)
    : host_(host), shapes_(shapes), mods_(host.modulationModel()), routing_(host.routingModel()),
      table_(paramTable()) {}

bool InspectorPanel::covered() const {
    const RoutingView view = controller().layout().view;
    const int shape = shapes_.shapeEditing();
    const bool editor = shape >= 0 || shapes_.partialEditing() >= 0; // over the panels' row
    return (view == RoutingView::Fx && shape < 0) ||
           ((view == RoutingView::Mods || view == RoutingView::Seq) && !editor) ||
           (shape >= 0 && !isShaperCurve(shape));
}

int InspectorPanel::scopeShown() const {
    const int node = controller().layout().selectedNode;
    return node < kOps && !covered() && opTabShown(node) == InspectorTab::Warp ? node : -1;
}

int InspectorPanel::opPageShown() const {
    const int node = controller().layout().selectedNode;
    return node >= 0 && node < kOps && !covered() ? node : -1;
}

Rect InspectorPanel::opWell(int op) const {
    const InspectorTab shown = opTabShown(op);
    return shown == InspectorTab::Inputs                              ? kOpWellTall
           : shown == InspectorTab::Envelope && opEnvRates(op) ? kOpRateWell
                                                                     : kOpWell;
}

bool InspectorPanel::onPageWell(Rect r) const {
    if (covered())
        return false;
    const int node = controller().layout().selectedNode;
    const Rect well = node < kOps ? opWell(node) : kBoxIoWell;
    return well.contains(r.center());
}

void InspectorPanel::forgetScoped() {
    assignments_.forget();
}

std::vector<Assignment> InspectorPanel::assignments() const {
    return assignments_.get(host_, [&] { return mods_.assignments(); });
}

bool InspectorPanel::isNoise(int op) const {
    return std::lround(value(paramIndex(op, OpParam::Wave))) == static_cast<long>(OpWave::Noise);
}

std::pair<double, double> InspectorPanel::reach(int param, double set) const {
    double low = set, high = set;
    for (const Assignment &m : assignments()) {
        if (m.target != param || m.bypassed || !mods_.sourceOn(m.source))
            continue;
        const auto [down, up] = modReach(m);
        low += down;
        high += up;
    }
    return {std::clamp(low, 0.0, 1.0), std::clamp(high, 0.0, 1.0)};
}

void InspectorPanel::showNode(int node) {
    // The selected tab switches its operator or filter on and off; another tab selects that one,
    // switching it on if it was off, but for a node the graph shows dim (see graphNodes()), which stays off. A name
    // in the matrix does the same.
    UiLayout &layout = controller().layout();
    if (layout.selectedNode == node)
        edit(enabledParam(node), routing_.nodeOn(node) ? 0.0 : 1.0);
    else if (!routing_.nodeOn(node) && !routing_.nodeDim(node))
        edit(enabledParam(node), 1.0);
    layout.selectedNode = node;
    shapes_.closePartialsBut(node); // another node shown closes the partial editor
}

// --- Widgets.

void InspectorPanel::widgets(std::vector<Widget> &list) const {
    const WidgetAdder add{list};
    auto merge = [&list](size_t from) { mergeButtons(list, from); };
    auto knob = [&](int param, Point center, float diameter, const char *label) {
        add(Kind::Knob, knobRect(center, diameter), param);
        list.back().label = label;
    };
    // A drawn shaper curve is edited right in its display, as in the big editor its edit button (beside its curve's
    // list, ClipDisplay) opens.
    auto drawnCurve = [&](int unit, Rect display) { shapes_.drawnWidgets(list, unit, display); };

    // Tabs, then the selected operator, filter or shaper.
    const int node = controller().layout().selectedNode;
    for (int i = 0; i < kNodes; ++i) // the operators', the filters' and the shapers', in three groups
        add(Kind::NodeTab, nodeTabRect(i), -1, i);
    add(Kind::Toggle, {kInspector.right() - 16.0f - 26.0f, kInspector.y + 37.0f, 26.0f, 19.0f}, enabledParam(node));
    if (node < kOps) // its letter, the handle of its output as a modulation source
        add(Kind::MacroHandle, kOpNameHandle, -1, kOpSource + node);
    auto knobRow =[&](const int (&params)[5], const char *const (&labels)[5]) {
        for (int i = 0; i < 5; ++i)
            if (params[i] >= 0)
                knob(params[i], {kInspector.x + 34.0f + i * 58.0f, kBoxKnobsY}, 34.0f, labels[i]);
    };
    // An operator's block: the left column's two places (-2, -1), then the right column's four (see opKnobCenter()).
    auto opKnobRow = [&](const int (&params)[6], const char *const (&labels)[6]) {
        for (int i = 0; i < 6; ++i)
            if (params[i] >= 0)
                knob(params[i], opKnobCenter(i - 2), kOpKnobD, labels[i]);
    };
    const Str envLabels[] = {Str::LabelAttack, Str::LabelHold, Str::LabelDecay, Str::LabelSustain, Str::LabelRelease};
    // A node's I/O list: a row per route into it and out of it, the name showing its node, the buttons picking its mode
    // (a route into an operator's), the label setting its depth as a wire's does. Its feedback comes last of the
    // inputs, and its line to OUT last of the outputs. Past what the list holds they scroll, cut off at its ends.
    auto ioWidgets = [&](int at) {
        const Rect clip = detail::ioList(ioTop(at));
        auto shown = [&](float y) { return y + kInputsRowSpan > clip.y && y < clip.bottom(); };
        for (const IoRow &row : ioRows(at)) {
            const float y = ioY(at, row.at);
            if (!shown(y))
                continue;
            const size_t start = list.size();
            const int from = row.kind == IoRow::Kind::Out ? at : row.node;
            const int to = row.kind == IoRow::Kind::Out ? row.node : at;
            switch (row.kind) {
            case IoRow::Kind::In:
            case IoRow::Kind::Out: {
                add(Kind::MatrixLabel, inputsName(y), -1, row.node);
                if (to < kOps) {
                    const size_t buttons = list.size();
                    for (int m = 0; m < static_cast<int>(RouteMode::Count); ++m)
                        add(Kind::Choice, inputsMode(y, m), routeModeParam(from, to), from, m);
                    merge(buttons);
                }
                add(Kind::WireLabel, inputsDepth(y), routeParam(from, to), from, to);
                break;
            }
            case IoRow::Kind::Feedback:
                if (at < kOps) { // an operator's feedback's modes (FeedbackMode), as a route's
                    const size_t buttons = list.size();
                    for (int m = 0; m < static_cast<int>(FeedbackMode::Count); ++m)
                        add(Kind::Choice, inputsMode(y, m), feedbackModeIndex(at), at, m);
                    merge(buttons);
                }
                add(Kind::WireLabel, inputsDepth(y), routeParam(at, at), at, at);
                break;
            case IoRow::Kind::Bus: // as the OUT label in the graph
                add(Kind::OutLabel, inputsDepth(y), outParam(at), at, -1);
                break;
            default:
                break;
            }
            for (size_t i = start; i < list.size(); ++i)
                list[i].clip = clip;
        }
        if (ioEnd(at) > 0.0f)
            add(Kind::InputsScroll, ioScrollTrack(ioTop(at)).inset(-3.0f));
    };
    if (isShaperNode(node)) {
        // The curve's list and the symmetric and link switches (the Stack curve's Stack stepper left of LINK, without
        // a label), then drive, output and mix, centered under the display, what goes straight out being its line to
        // OUT's label; a drawn curve is edited in the display unless its big editor has it.
        const int shaper = shaperOfNode(node);
        const ClipMode mode = clipMode(value(paramIndex(shaper, ShaperParam::Mode)));
        const bool custom = mode == ClipMode::Custom, stacked = mode == ClipMode::Stack;
        add(Kind::ListButton, shaperModeButton(custom, stacked), paramIndex(shaper, ShaperParam::Mode));
        if (custom)
            add(Kind::ClipDisplay, kShaperEditButton, -1, kFxSlots + shaper);
        if (stacked) { // its rect the knob's place alone, its field placed with the other steppers'
            knob(paramIndex(shaper, ShaperParam::Stack), kShaperStackCenter, kShaperStackKnob, nullptr);
            list.back().rect.h = kShaperStackKnob;
        }
        const size_t switches = list.size();
        if (custom)
            add(Kind::Toggle, kShaperSymButton, paramIndex(shaper, ShaperParam::Symmetric));
        add(Kind::Toggle, kShaperLinkButton, paramIndex(shaper, ShaperParam::Link));
        merge(switches);
        const int params[] = {paramIndex(shaper, ShaperParam::Drive), paramIndex(shaper, ShaperParam::Output),
                              paramIndex(shaper, ShaperParam::Mix)};
        const Str labels[] = {Str::LabelDrive, Str::LabelOutput, Str::LabelMix};
        const float step = (kInspector.w - 32.0f) / 4.0f; // as far apart as four were, the three in the middle
        for (int i = 0; i < 3; ++i)
            knob(params[i], {kInspector.x + 0.5f * kInspector.w + step * static_cast<float>(i - 1), kBoxKnobsY},
                 34.0f, tr(labels[i]));
        if (clipMode(value(paramIndex(shaper, ShaperParam::Mode))) == ClipMode::Custom &&
            shapes_.shapeEditing() != shaperCurve(shaper))
            drawnCurve(kFxSlots + shaper, kShaperDisplay);
        ioWidgets(node);
    } else if (node < kOps) {
        const int op = node;
        // One segmented row, the list's button last in it.
        const size_t waves = list.size();
        for (int b = 0; b + 1 < kWaveButtons; ++b)
            add(Kind::WaveButton, waveButton(b), -1, op, static_cast<int>(kCommonWaves[b]));
        add(Kind::WaveMore, waveButton(kWaveButtons - 1), -1, op);
        merge(waves);
        // The tabs, a noise operator's without the scope, then what the shown one holds.
        const InspectorTab tab = opTabShown(op);
        for (int t = 0; t < static_cast<int>(InspectorTab::Count); ++t)
            if (const auto shown = static_cast<InspectorTab>(t);
                shown != InspectorTab::Scope && (!isNoise(op) || shown != InspectorTab::Warp))
                add(Kind::OpTab, opTab(t, isNoise(op)), -1, t);
        if (tab == InspectorTab::Warp)
            for (int k = 0; k < 3; ++k)
                add(Kind::ScopeCycles, scopeCycleButton(k), -1, op, kScopeCycleChoices[k]);
        if (isNoise(op)) {
            // Its slope and stereo spread take the Ratio readout's place; the unison row shows the spectrum. Noise
            // has no cycle to start, so no Phase.
            const int params[] = {paramIndex(op, OpParam::NoiseSlope), paramIndex(op, OpParam::UnisonSpread), -1, -1,
                                  -1, paramIndex(op, OpParam::Pan)};
            const char *const labels[] = {tr(Str::LabelSlope), tr(Str::LabelSpread), nullptr,
                                          nullptr,             nullptr,              tr(Str::LabelPan)};
            opKnobRow(params, labels);
        } else {
            // The Ratio readout takes the first two places; fixed, Freq and Mult take its place, Pitch and Detune moving
            // it from there.
            const bool fixed = isFixed(op);
            const int params[] = {fixed ? paramIndex(op, OpParam::FixedFreq) : -1,
                                  fixed ? paramIndex(op, OpParam::FixedMult) : -1,
                                  paramIndex(op, OpParam::Transpose), paramIndex(op, OpParam::Detune),
                                  paramIndex(op, OpParam::Phase), paramIndex(op, OpParam::Pan)};
            const char *const labels[] = {fixed ? tr(Str::LabelFreq) : nullptr,
                                          fixed ? tr(Str::LabelMult) : nullptr,
                                          tr(Str::LabelPitch),
                                          tr(Str::LabelDetune),
                                          tr(Str::LabelPhase),
                                          tr(Str::LabelPan)};
            opKnobRow(params, labels);
            if (!fixed) {
                add(Kind::Knob, {kRatioBox.x, kRatioBox.y, kRatioBox.w, kRatioLabelY + 17.0f - kRatioBox.y},
                    paramIndex(op, OpParam::Ratio));
                list.back().label = tr(Str::LabelRatio);
            }
            add(Kind::Toggle, kFixedSwitch, paramIndex(op, OpParam::Fixed));
            if (isCustomWave(op))
                add(Kind::PartialEdit, kPartialEditButton, -1, op);
            const int unison[] = {paramIndex(op, OpParam::Unison), paramIndex(op, OpParam::UnisonDetune),
                                  paramIndex(op, OpParam::UnisonSpread), paramIndex(op, OpParam::UnisonBlend),
                                  paramIndex(op, OpParam::PhaseRandom)};
            const Str unisonLabels[] = {Str::LabelUnison, Str::LabelDetune, Str::LabelSpread, Str::LabelBlend,
                                        Str::LabelRndPhase};
            const float step = (kInspector.w - 32.0f) / 5.0f;
            if (tab == InspectorTab::Unison) {
                // How the copies spread in pitch and where they sit, as buttons along the well's bottom, each its icon
                // (named in its tooltip), as the WARP tab's warps.
                size_t buttons = list.size();
                for (int m = 0; m < static_cast<int>(UniCurve::Count); ++m)
                    add(Kind::Choice, uniCurveButton(m), paramIndex(op, OpParam::UnisonCurve), op, m);
                merge(buttons);
                buttons = list.size();
                for (int m = 0; m < static_cast<int>(UniPan::Count); ++m)
                    add(Kind::Choice, uniPanButton(m), paramIndex(op, OpParam::UnisonPan), op, m);
                merge(buttons);
                for (int i = 0; i < 5; ++i)
                    knob(unison[i], {kInspector.x + 16.0f + step * (i + 0.5f), kUnisonKnobsY}, kOpKnobD,
                         tr(unisonLabels[i]));
            }
        }
        if (tab == InspectorTab::Inputs)
            ioWidgets(op);
        if (tab == InspectorTab::Warp) {
            // The warps as buttons, each its icon (named in its tooltip), its amount, and hard sync to the note.
            const size_t buttons = list.size();
            for (int m = 0; m < static_cast<int>(OpWarp::Count); ++m)
                add(Kind::Choice, warpButton(m), paramIndex(op, OpParam::Warp), op, m);
            merge(buttons);
            knob(paramIndex(op, OpParam::WarpAmount), kWarpAmountKnob, kOpKnobD, tr(Str::LabelAmount));
            add(Kind::Toggle, kSyncButton, paramIndex(op, OpParam::Sync));
        }
        if (tab == InspectorTab::Keys) {
            // Keyboard level scaling: the breakpoint and each side's depth as knobs under the well, each side's curve
            // switch in the display's top corners, and the breakpoint and the depths as handles on the display.
            const int params[] = {paramIndex(op, OpParam::KeyBreak), paramIndex(op, OpParam::KeyLeftDepth),
                                  paramIndex(op, OpParam::KeyRightDepth)};
            const Str labels[] = {Str::LabelBreak, Str::LabelLeftDepth, Str::LabelRightDepth};
            for (int i = 0; i < 3; ++i)
                knob(params[i], keyScaleKnob(i), kOpKnobD, tr(labels[i]));
            // The Rate/Level envelope's Rate Scaling, faint while the envelope is another (where it does nothing).
            knob(paramIndex(op, OpParam::EnvRateScale), keyScaleKnob(3), kOpKnobD, tr(Str::LabelRateScale));
            list.back().faint = !opEnvRates(op);
            add(Kind::Toggle, keyCurveButton(0), paramIndex(op, OpParam::KeyLeftCurve));
            add(Kind::Toggle, keyCurveButton(1), paramIndex(op, OpParam::KeyRightCurve));
            for (int b : {1, 2, 0}) { // the breakpoint last, so it wins where they meet
                const Point at = keyPoint(op, b);
                add(Kind::KeyPoint, {at.x - 7.0f, at.y - 7.0f, 14.0f, 14.0f}, params[b], op, b);
            }
        }
        if (tab == InspectorTab::Envelope) {
            // ADSR over Curve; for a drawn envelope, One-Shot | Sustain, its sync switch, its Length and its pencil,
            // else the AHDSR's knobs: along the row under the well.
            const size_t modes = list.size();
            for (int mode = 0; mode < static_cast<int>(OpEnvMode::Count); ++mode)
                add(Kind::Choice, opEnvModeButton(mode), paramIndex(op, OpParam::EnvMode), op, mode);
            merge(modes);
            if (opEnvRates(op)) { // its rates over its levels, bare, its Output Level and Amp Mod, and the breakpoints
                for (int k = 0; k < 4; ++k)
                    for (int row = 0; row < 2; ++row) {
                        add(Kind::Knob, knobRect(opRateKnob(k, row), kOpKnobD),
                            row == 0 ? rateParam(op, k) : rateLevelParam(op, k));
                        list.back().rect.h = kOpKnobD; // nothing under it, so the row under it takes the mouse
                        list.back().bare = true;
                    }
                knob(paramIndex(op, OpParam::EnvOut), opRateLevelKnob(0), kOpKnobD, tr(Str::LabelOut));
                knob(paramIndex(op, OpParam::EnvAtten), opRateLevelKnob(1), kOpKnobD, tr(Str::LabelAmpMod));
                const RateShape &shape = rateShape(op);
                for (int b = 0; b < 4; ++b) { // the display between two breakpoints, under them, lit under the mouse
                    const float from = b == 0 ? kOpRateDisplay.x : shape.points[b - 1].x;
                    const float to = b == 3 ? kOpRateDisplay.right() : shape.points[b].x;
                    add(Kind::RateArea, {from, kOpRateDisplay.y, to - from, kOpRateDisplay.h}, -1, op, b);
                }
                for (int b = 0; b < 4; ++b) {
                    const Point at = shape.points[b];
                    add(Kind::RatePoint, {at.x - 7.0f, at.y - 7.0f, 14.0f, 14.0f}, rateLevelParam(op, b), op, b);
                }
            } else if (opEnvDrawn(op)) {
                const size_t sustain = list.size();
                for (int s = 0; s < 2; ++s)
                    add(Kind::Choice, opEnvSustainButton(s), paramIndex(op, OpParam::EnvSustain), op, s);
                merge(sustain);
                add(Kind::Toggle, opEnvSyncButton(), paramIndex(op, OpParam::EnvSync));
                const bool synced = value(paramIndex(op, OpParam::EnvSync)) >= 0.5;
                knob(paramIndex(op, synced ? OpParam::EnvDivision : OpParam::EnvLength), kOpEnvLengthKnob, kOpKnobD,
                     tr(Str::LabelLength));
                knob(paramIndex(op, OpParam::EnvSlew), kOpEnvSlewKnob, kOpKnobD, tr(Str::LabelSlew));
                shapes_.opEnvWidgets(list, op);
            } else {
                const int ahdsr[] = {paramIndex(op, OpParam::Attack), paramIndex(op, OpParam::Hold),
                                     paramIndex(op, OpParam::Decay), paramIndex(op, OpParam::Sustain),
                                     paramIndex(op, OpParam::Release)};
                for (int i = 0; i < 5; ++i)
                    knob(ahdsr[i], opEnvKnob(i), kOpKnobD, tr(envLabels[i]));
            }
        }
    } else {
        const int filter = node - kOps;
        const auto filterType = filterTypeOf(value(paramIndex(filter, FilterParam::Type)));
        // Its type's list (as a shaper's curve's), then in the same row its Model list (short, see kModelListPlain), its
        // slope's and a morph's notch switch.
        const bool models = hasFilterModels(filterType), morph = filterType == FilterType::Morph;
        add(Kind::ListButton, filterTypeButton(), paramIndex(filter, FilterParam::Type));
        if (models)
            add(Kind::ListButton, filterRowModelButton(), paramIndex(filter, FilterParam::Type), kModelListPlain);
        if (morph)
            add(Kind::Toggle, filterRowModelButton(), paramIndex(filter, FilterParam::MorphMode));
        add(Kind::ListButton, filterRowSlopeButton(), paramIndex(filter, FilterParam::Slope));
        const FilterKnobLabels names = filterKnobLabels(filterType, false);
        const int params[] = {paramIndex(filter, FilterParam::Cutoff), paramIndex(filter, FilterParam::Resonance),
                              paramIndex(filter, FilterParam::KeyTrack), paramIndex(filter, FilterParam::Drive),
                              paramIndex(filter, FilterParam::Mix)};
        const char *const labels[] = {tr(names.cutoff), tr(names.resonance), tr(Str::LabelKeyTrack),
                                      tr(Str::LabelDrive), tr(Str::LabelMix)};
        if (filterType == FilterType::Formant || filterType == FilterType::Morph) { // the six closer together
            const bool formant = filterType == FilterType::Formant;
            const int six[] = {params[0],
                               params[1],
                               paramIndex(filter, formant ? FilterParam::Vowel : FilterParam::Morph),
                               params[2],
                               params[3],
                               params[4]};
            const char *const sixLabels[] = {
                labels[0], labels[1], tr(formant ? Str::LabelVowel : Str::LabelMorph), labels[2], labels[3], labels[4]};
            for (int i = 0; i < 6; ++i)
                knob(six[i], filterSixKnob(i), kFilterSixKnobD, sixLabels[i]);
        } else {
            knobRow(params, labels);
        }
        const Point handle = filterHandle(kFilterDisplay, value(params[0]), value(params[1]));
        add(Kind::FilterPoint, {handle.x - 8.0f, handle.y - 8.0f, 16.0f, 16.0f}, -1, filter);
        ioWidgets(node);
    }
    // The operator's envelope's handles, on its ENVELOPE tab, as the View lists every envelope's.
    if (node < kOps && opTabShown(node) == InspectorTab::Envelope && !opEnvDrawn(node) && !opEnvRates(node))
        host_.envelopeWidgets(list, node);
}

void InspectorPanel::popups(std::vector<Widget> &list) const {
    if (covered())
        return;
    const WidgetAdder add{list};
    const int open = host_.openList();
    // A shaper's list of curves or a filter's types or slopes, under its button on its page.
    const int pageNode = controller().layout().selectedNode;
    const bool shaperList = shaperOf(open) >= 0 && pageNode == kOps + kFilters + shaperOf(open);
    const bool slopeList =
        open >= 0 && isFilterNode(pageNode) && open == paramIndex(pageNode - kOps, FilterParam::Slope);
    const bool typeList =
        open >= 0 && isFilterNode(pageNode) && open == paramIndex(pageNode - kOps, FilterParam::Type);
    const bool model = typeList && host_.openListModel(); // its Model list, beside its slope's
    if (shaperList || slopeList || typeList) {
        const Rect button = slopeList ? filterRowSlopeButton()
                            : model     ? filterModelMenuButton(filterRowModelButton())
                            : typeList  ? kFilterTypeButton
                                         : shaperModeButton(clipMode(value(open)) == ClipMode::Custom,
                                                            clipMode(value(open)) == ClipMode::Stack);
        const int shown = static_cast<int>(std::lround(value(open)));
        const int items = listCount(open, shown, model);
        add(Kind::ListMenu, {0.0f, 0.0f, View::kWidth, host_.height()}, -1, 0);
        add(Kind::ListMenu, listMenu(button, items), -1, 1);
        for (int item = 0; item < items; ++item)
            add(Kind::ListItem, listMenuItem(button, items, item), open, model ? kModelList : -1,
                listItemValue(open, item, shown, model));
    }
    // The open list of more waves, under "...", while its operator shows in the inspector.
    if (waveMenu_ >= 0 && waveMenu_ == controller().layout().selectedNode) {
        add(Kind::WaveMenu, {0.0f, 0.0f, View::kWidth, host_.height()}, -1, 0);
        add(Kind::WaveMenu, waveMenu(), -1, 1);
        for (size_t i = 0; i < std::size(kMoreWaves); ++i)
            add(Kind::WaveMenuItem, waveMenuItem(static_cast<int>(i)), -1, waveMenu_, static_cast<int>(kMoreWaves[i]));
    }
}

// --- Painting.

void InspectorPanel::paintBack(Canvas &c) {
    const int node = controller().layout().selectedNode;
    // The lens: a card floating over the panel's left end, the graph's backdrop faintly through it, outlined in the
    // color of the node it shows; a notch on its right side where the leader from that node meets it.
    const Color edge = nodeColor(node).alpha(0.35f);
    const Color face = kRaised.alpha(0.92f);
    // In a flat theme, as its cards, on its shadow alone without an outline.
    softShadow(c, kInspector, kRadiusPanel, 4, 1.25f, 4.0f, lightTheme() ? 0.05f : 0.16f); // clear of the panel's top
    c.fillRect(kInspector, face, kRadiusPanel); // outlined over the tabs' band, below
    // The routing graph shows the node, while it shows (as RoutingPanel::graphShown() has it).
    const bool graph = controller().layout().view == RoutingView::Graph && !host_.shapeEditorOpen() &&
                       !host_.partialEditorOpen();
    if (const std::optional<Point> leader = lensLeaderStart(routing_, node, graph)) {
        const float x = kInspector.right(), y = leader->y;
        const Point notch[] = {{x - 1.0f, y - 6.0f}, {x + 6.0f, y}, {x - 1.0f, y + 6.0f}};
        c.fillPolygon(notch, 3, face);
        const Point side[] = {{x, y - 6.0f}, {x + 6.0f, y}, {x, y + 6.0f}};
        if (outlined())
            c.polyline(side, 3, edge, 1.0f);
    }
    // The tabs on a band of their own, a shade darker than the face, its top corners the lens's, and a hairline under
    // it parting them from the page.
    const Rect band{kInspector.x, kInspector.y, kInspector.w, kNodeTabBandH};
    c.pushClip(band);
    c.fillRect(kInspector, Color{0.0f, 0.0f, 0.0f, lightTheme() ? 0.035f : 0.2f}, kRadiusPanel);
    c.popClip();
    if (outlined())
        c.strokeRect(kInspector, edge, 1.0f, kRadiusPanel);
    c.line({kInspector.x + 1.0f, band.bottom() + 0.5f}, {kInspector.right() - 1.0f, band.bottom() + 0.5f}, kBorder,
           1.0f);
    // The tabs' groups, a hairline between two.
    const float tabsMid = kInspector.y + 0.5f * kNodeTabBandH;
    for (int group = 1; group <= 2; ++group) {
        const float x = nodeTabDivider(group);
        c.line({x, tabsMid - 7.0f}, {x, tabsMid + 7.0f}, kBorder, 1.0f);
    }
    // The title row leaves room for the on/off switch at the right.
    Rect summaryRect{kTitleRow.x, kTitleRow.y, kInspector.w - 84.0f, kTitleRow.h};
    const char *dot = "  \xC2\xB7  ";
    // While the node is off, the page under its title is drawn dimmed (its widgets are too, see dimmedAreas()).
    struct PageDim {
        Canvas &c;
        bool on;
        PageDim(Canvas &canvas, bool dim) : c(canvas), on(dim) {
            if (on)
                c.pushLayer({0.0f, 0.0f}, kDimOpacity, kInspectorPage);
        }
        ~PageDim() {
            if (on)
                c.popLayer();
        }
    };
    // A page's displays (an operator's tabs', a filter's response, a shaper's curve, their I/O lists) are drawn in the
    // lens's own shade of the displays (inspectorDisplay()).
    struct LensDisplay {
        Color saved = look.display;
        LensDisplay() { look.display = inspectorDisplay(); }
        ~LensDisplay() { look.display = saved; }
    };

    if (isShaperNode(node)) {
        const int shaper = shaperOfNode(node);
        paintPageTitle(c, node, summaryRect, clipModeName(clipMode(value(paramIndex(shaper, ShaperParam::Mode)))),
                       boxRoutes(node));
        const PageDim page(c, !routing_.nodeOn(node));
        const LensDisplay display;
        paintShaperPage(c, shaper);
        return;
    }
    if (node < kOps) {
        const int op = node;
        const double ratio = ratioHundredths(value(paramIndex(op, OpParam::Ratio))) / 100.0;
        std::string head, summary;
        summaryRect.w -= kFixedSwitch.w + 4.0f; // the keyboard switch, left of the power switch
        if (isCustomWave(op))
            summaryRect.w -= kPartialEditButton.w + 4.0f; // and a Custom wave's edit button, left of that
        if (isNoise(op)) {
            char slope[32];
            const int slopeParam = paramIndex(op, OpParam::NoiseSlope);
            formatParam(slopeParam, value(slopeParam), slope, sizeof(slope));
            head = waveName(OpWave::Noise);
            summary = dot + std::string(slope);
        } else {
            head = waveName(static_cast<OpWave>(std::lround(value(paramIndex(op, OpParam::Wave)))));
            summary = dot + (isFixed(op) ? fixedHzText(op, false) : number("%.2f", ratio));
        }
        const long copies = std::lround(value(paramIndex(op, OpParam::Unison)));
        if (copies > 1 && !isNoise(op))
            summary += dot + trf(Str::SummaryUnison, {std::to_string(copies)});
        if (!isNoise(op) && value(paramIndex(op, OpParam::Sync)) >= 0.5)
            summary += dot + std::string(tr(Str::SummarySync));
        if (const OpWarp warp = opWarp(op); !isNoise(op) && warp != OpWarp::Off)
            summary += dot + std::string(warpName(warp));
        std::string feeds;
        if (value(paramIndex(op, OpParam::Out)) > 0.0)
            feeds = tr(Str::SummaryOut);
        for (int to = 0; to < kNodes; ++to)
            if (to != op && routing_.nodeOn(to) && value(routeParam(op, to)) > 0.0)
                feeds += (feeds.empty() ? "" : ", ") + std::string(kNodeNames[to]);
        if (!feeds.empty())
            summary += dot + trf(Str::SummaryTo, {feeds});
        paintPageTitle(c, node, summaryRect, head, summary);
        const PageDim page(c, !routing_.nodeOn(node));
        const LensDisplay display;
        const AccentAs accent(opColor(op)); // its widgets too (see View::paint())
        // The line between the operator's sound and its tabs, then the well: the tabs along its top edge, on a line
        // the shown one's accent sits on, and the display under them.
        c.line({kInspector.x + 16.0f, kOpRuleY}, {kInspector.right() - 16.0f, kOpRuleY}, kBorder, 1.0f);
        const InspectorTab shown = opTabShown(op);
        const Rect well = opWell(op);
        c.fillRect(well, kDisplayColor, kRadiusCard);
        c.line({well.x, kOpTabsY + kOpTabH - 0.5f}, {well.right(), kOpTabsY + kOpTabH - 0.5f}, kBorder, 1.0f);
        switch (shown) {
        case InspectorTab::Unison:
            if (isNoise(op))
                paintNoiseSlope(c, kNoiseRect, op);
            else
                paintUnison(c, kUnisonRect, op);
            break;
        case InspectorTab::Envelope:
            if (opEnvRates(op))
                paintRateEnvelope(c, op);
            else if (opEnvDrawn(op))
                shapes_.paintOpEnvelope(c, op);
            else
                host_.paintEnvelope(c, kOpEnvRect, op, kAccent, true);
            break;
        case InspectorTab::Scope:
        case InspectorTab::Warp:
            paintScope(c, kScopeRect, op);
            break;
        case InspectorTab::Keys:
            paintKeyScale(c, op);
            break;
        case InspectorTab::Inputs:
        case InspectorTab::Count:
            paintIo(c, op);
            break;
        }
        return;
    }

    const int filter = node - kOps;
    const auto type = static_cast<FilterType>(std::lround(value(paramIndex(filter, FilterParam::Type))));
    std::string head = filterTypeName(type);
    if (hasSlope(type))
        head += " " + std::to_string(slopeDb(playedSlope(type, filterSlope(value(paramIndex(filter, FilterParam::Slope)))))) +
                " dB";
    paintPageTitle(c, node, summaryRect, head, boxRoutes(node));
    const PageDim page(c, !routing_.nodeOn(node));
    const LensDisplay display;
    // A voice filter tracks the newest voice's note; with none, the curve is back at the knob's C4.
    const Telemetry &t = host_.telemetry();
    const FilterReads reads{[this](int index) { return value(index); },
                            [this](int index) {
                                const ParamDef &def = table_[index];
                                return (host_.liveValue(index) - def.min) / (def.max - def.min);
                            },
                            [this](int param, double set) { return reach(param, set); }};
    paintFilterResponse(c, kFilterDisplay, voiceFilterParams(filter), reads, t.voices > 0 ? t.notePitch : 60.0,
                        kFilterColor, &t.filterSpectrum[filter], t.age);
    c.fillRect(kBoxIoWell, kDisplayColor, kRadiusCard);
    paintIo(c, node);
}

// A filter's or shaper's routes, for its page's summary: what goes into it, the filters and shapers it feeds and the
// output, and the operators it modulates.
std::string InspectorPanel::boxRoutes(int node) const {
    const std::string dot = "  \xC2\xB7  ";
    std::string from, to, mods;
    auto name = [](std::string &list, const char *node) { list += (list.empty() ? "" : ", ") + std::string(node); };
    for (int other = 0; other < kNodes; ++other) {
        if (other == node || !routing_.nodeOn(other))
            continue;
        if (value(routeParam(other, node)) > 0.0)
            name(from, kNodeNames[other]);
        if (value(routeParam(node, other)) > 0.0)
            name(other < kOps ? mods : to, kNodeNames[other]);
    }
    if (value(outParam(node)) > 0.0)
        name(to, tr(Str::SummaryOut));
    std::string text = dot + (from.empty() ? std::string(tr(Str::SummaryNoInput)) : trf(Str::SummaryFrom, {from}));
    if (!to.empty())
        text += dot + trf(Str::SummaryTo, {to});
    if (!mods.empty())
        text += dot + trf(Str::SummaryMods, {mods});
    return text;
}

// A page's title: the node's letter in its color at the heading's size, then the summary's head (an operator's wave,
// a filter's type, a shaper's curve) in full text and the rest dimmed, cut off at r's right end.
void InspectorPanel::paintPageTitle(Canvas &c, int node, Rect r, const std::string &head, const std::string &rest) {
    const char *const letter = kNodeNames[node];
    const float letterW = std::ceil(c.textWidth(letter, kTextHeading, true)) + 8.0f;
    c.text({r.x, r.y, letterW, r.h}, letter, kTextHeading, nodeColor(node), Align::Left, true);
    const Rect text{r.x + letterW, r.y, std::max(r.w - letterW, 0.0f), r.h};
    const float headW = std::min(std::ceil(c.textWidth(head, kTextBody)) + 1.0f, text.w);
    c.text({text.x, text.y, headW, text.h}, head, kTextBody, kText, Align::Left);
    if (text.w > headW)
        c.text({text.x + headW, text.y, text.w - headW, text.h}, rest, kTextBody, kDim, Align::Left);
}

void InspectorPanel::paintShaperPage(Canvas &c, int shaper) {
    c.fillRect(kShaperDisplay, kDisplayColor, kRadiusCard);
    shapes_.paintShaperCurve(c, kShaperDisplay, kFxSlots + shaper);
    c.fillRect(kBoxIoWell, kDisplayColor, kRadiusCard);
    paintIo(c, kOps + kFilters + shaper);
}

// Where the unison copies sit: left to right by stereo position, up and down by detune.
void InspectorPanel::paintUnison(Canvas &c, Rect r, int op) {
    c.fillRect(r, kDisplayColor, kRadiusCard);
    c.line({r.center().x, r.y + 6.0f}, {r.center().x, r.bottom() - 6.0f}, kBorder, 1.0f);
    c.line({r.x + 18.0f, r.center().y}, {r.right() - 18.0f, r.center().y}, kBorder.alpha(0.6f), 1.0f);
    c.text({r.x + 4.0f, r.bottom() - 14.0f, 12.0f, 12.0f}, "L", kTextLabel, kFaint);
    c.text({r.right() - 16.0f, r.bottom() - 14.0f, 12.0f, 12.0f}, "R", kTextLabel, kFaint);
    const int copies = std::clamp(static_cast<int>(std::lround(value(paramIndex(op, OpParam::Unison)))), 1, kMaxUnison);
    // As the voices spread them (unison.h); the Random modes as one note might.
    const auto curve = static_cast<UniCurve>(std::clamp(std::lround(value(paramIndex(op, OpParam::UnisonCurve))), 0L,
                                                        static_cast<long>(UniCurve::Count) - 1));
    const auto pan = static_cast<UniPan>(std::clamp(std::lround(value(paramIndex(op, OpParam::UnisonPan))), 0L,
                                                    static_cast<long>(UniPan::Count) - 1));
    const int detuneParam = paramIndex(op, OpParam::UnisonDetune), spreadParam = paramIndex(op, OpParam::UnisonSpread);
    const int blendParam = paramIndex(op, OpParam::UnisonBlend);
    // Each copy's dot and its stem, by Detune, Spread and Blend as `get` reads them; `faint` for where the knobs set
    // them while modulation takes them elsewhere.
    auto copiesAt = [&](const auto &get, bool faint) {
        // Up and down by detune, its whole range from the middle to an edge.
        const double detune = unisonDetuneCents(get(detuneParam)) / kMaxUnisonDetune;
        const double spread = get(spreadParam);
        const UnisonSpreadOut at = unisonSpread(copies, curve, pan, get(blendParam), 1u, op);
        double loudest = 0.0;
        for (int k = 0; k < copies; ++k)
            loudest = std::max(loudest, at.weight[k]);
        for (int k = 0; k < copies; ++k) {
            const Point dot{r.center().x + static_cast<float>(at.pan[k] * spread) * (r.w * 0.5f - 24.0f),
                            r.center().y - static_cast<float>(at.detune[k] * detune) * (r.h * 0.5f - 10.0f)};
            // Blend shows in each copy's size and strength: the quieter, the smaller and fainter.
            const float level = static_cast<float>(at.weight[k] / loudest);
            const Color color = (copies > 1 ? kAccent : kDim).alpha((0.35f + 0.65f * level) * (faint ? 0.4f : 1.0f));
            if (!faint)
                c.line({dot.x, r.center().y}, dot, color.alpha(0.4f * level), 1.5f);
            c.fillCircle(dot, 1.5f + 2.5f * level, color);
        }
    };
    // The copies as modulation takes them now; while that isn't where the knobs set them, faint dots show where they do.
    auto now = [this](int index) { return host_.liveValue(index); };
    auto setAt = [this](int index) { return value(index); };
    if (now(detuneParam) != setAt(detuneParam) || now(spreadParam) != setAt(spreadParam) ||
        now(blendParam) != setAt(blendParam))
        copiesAt(setAt, true);
    copiesAt(now, false);
}

bool InspectorPanel::isCustomWave(int op) const {
    return std::lround(value(paramIndex(op, OpParam::Wave))) == static_cast<long>(OpWave::Custom);
}

bool InspectorPanel::isFixed(int op) const {
    return value(paramIndex(op, OpParam::Fixed)) >= 0.5;
}

// A fixed operator's Freq x Mult (see detail::fixedHzText()).
std::string InspectorPanel::fixedHzText(int op, bool compact) const {
    return detail::fixedHzText(value(paramIndex(op, OpParam::FixedFreq)), value(paramIndex(op, OpParam::FixedMult)),
                               compact);
}

// Switched to fixed, the operator plays where its ratio put it at A4: its Freq and Mult are set to that, with the
// smallest Mult that keeps the Freq in its range, in the same undo step.
void InspectorPanel::switchFixed(int op) {
    const int fixed = paramIndex(op, OpParam::Fixed);
    std::vector<std::pair<int, double>> changes;
    if (!isFixed(op)) {
        const double hz = 440.0 * ratioFromNorm(value(paramIndex(op, OpParam::Ratio)));
        int mult = 0;
        while (mult + 1 < kFixedMultCount && hz / kFixedMults[mult] > kMaxFixedFreq)
            ++mult;
        changes.push_back({paramIndex(op, OpParam::FixedFreq), normFromFixedFreq(hz / kFixedMults[mult])});
        changes.push_back({paramIndex(op, OpParam::FixedMult), static_cast<double>(mult)});
    }
    changes.push_back({fixed, isFixed(op) ? 0.0 : 1.0});
    mods_.editMany(changes);
}

std::vector<InspectorPanel::IoRow> InspectorPanel::ioRows(int node) const {
    using K = IoRow::Kind;
    std::vector<IoRow> rows;
    float at = 0.0f;
    auto put = [&](K kind, int other, bool outputs, float h) {
        rows.push_back({kind, other, outputs, at});
        at += h;
    };
    put(K::Heading, -1, false, kIoHeadH);
    size_t first = rows.size();
    for (int from = 0; from < kNodes; ++from)
        if (from != node && routing_.nodeOn(from) && routing_.wired(routeParam(from, node)))
            put(K::In, from, false, kInputsStep);
    if (routing_.wired(routeParam(node, node)))
        put(K::Feedback, node, false, kInputsStep);
    if (rows.size() == first)
        put(K::None, -1, false, kIoNoneH);
    at += kIoGap;
    put(K::Heading, -1, true, kIoHeadH);
    first = rows.size();
    for (int to = 0; to < kNodes; ++to)
        if (to != node && routing_.nodeOn(to) && routing_.wired(routeParam(node, to)))
            put(K::Out, to, true, kInputsStep);
    if (routing_.goesOut(node))
        put(K::Bus, -1, true, kInputsStep);
    if (rows.size() == first)
        put(K::None, -1, true, kIoNoneH);
    return rows;
}

// Down to the last row's foot: a route's handles under its depth, a line's text.
float InspectorPanel::ioLength(const std::vector<IoRow> &rows) {
    if (rows.empty())
        return 0.0f;
    const IoRow &last = rows.back();
    return last.at + (last.kind == IoRow::Kind::None ? kIoNoneH : kInputsRowSpan);
}

float InspectorPanel::ioTop(int node) {
    return node < kOps ? kInputsTop : kBoxIoTop;
}

bool InspectorPanel::ioShown(int node) const {
    return node >= kOps ? node < kNodes : node >= 0 && opTabShown(node) == InspectorTab::Inputs;
}

float InspectorPanel::ioEnd(int node) const {
    return std::max((ioLength(ioRows(node)) - (kInputsBottom - ioTop(node))) / kInputsStep, 0.0f);
}

float InspectorPanel::ioFirst(int node) const {
    return std::clamp(ioScroll_, 0.0f, ioEnd(node));
}

float InspectorPanel::ioY(int node, float at) const {
    return ioTop(node) + at - ioFirst(node) * kInputsStep;
}

Rect InspectorPanel::ioThumb(int node) const {
    const Rect track = ioScrollTrack(ioTop(node));
    const float length = std::max(ioLength(ioRows(node)), 1.0f);
    const float h = std::max(track.h * std::min((kInputsBottom - ioTop(node)) / length, 1.0f), 16.0f);
    return {track.x, track.y + (track.h - h) * ioFirst(node) / std::max(ioEnd(node), 0.001f), track.w, h};
}

// The sections' headings, the names of the nodes routed into and out of the node and their modes' names (a route
// into a filter or a shaper takes none: the other node's title in their place), its feedback's row, OUT's, or a line
// saying a section has none; the buttons and labels draw themselves, cut off at the list's ends as they scroll.
void InspectorPanel::paintIo(Canvas &c, int node) {
    using K = IoRow::Kind;
    const Rect clip = detail::ioList(ioTop(node));
    c.pushClip(clip);
    const std::optional<Widget> &hover = host_.hovered();
    for (const IoRow &row : ioRows(node)) {
        const float y = ioY(node, row.at);
        if (y + kInputsRowSpan <= clip.y || y >= clip.bottom())
            continue;
        const float left = inputsName(y).x;
        const Rect rest{inputsMode(y, 0).x, y, inputsDepth(y).x - inputsMode(y, 0).x - 6.0f, 18.0f};
        switch (row.kind) {
        case K::Heading:
            c.text({left, y, kOpWell.right() - 12.0f - left, 14.0f},
                   tr(row.outputs ? Str::HeadingOutputs : Str::HeadingInputs), kTextLabel, kFaint, Align::Left, true);
            break;
        case K::None:
            c.text({left, y, kOpWell.right() - 12.0f - left, 18.0f}, tr(row.outputs ? Str::OutputsNone : Str::InputsNone),
                   kTextBody, kFaint.alpha(0.6f), Align::Left);
            break;
        case K::In:
        case K::Out: {
            const bool hovered = hover && hover->kind == Kind::MatrixLabel && hover->a == row.node &&
                                 hover->rect.y == inputsName(y).y;
            c.text(inputsName(y), kNodeNames[row.node], kTextBody, hovered ? kText : nodeColor(row.node), Align::Left,
                   true);
            const int from = row.kind == K::Out ? node : row.node, to = row.kind == K::Out ? row.node : node;
            if (to < kOps)
                c.text(inputsModeName(y), routeModeName(routeMode(value(routeModeParam(from, to)))), kTextLabel, kDim,
                       Align::Left);
            else // into a filter or a shaper, which takes no mode
                c.text(rest, nodeTitle(row.node), kTextLabel, kDim, Align::Left);
            break;
        }
        case K::Feedback:
            c.text(inputsName(y), kNodeNames[node], kTextBody, nodeColor(node), Align::Left, true);
            if (node < kOps) // its mode's name, after its buttons
                c.text(inputsModeName(y), feedbackModeName(feedbackMode(value(feedbackModeIndex(node)))), kTextLabel,
                       kDim, Align::Left);
            else
                c.text(rest, trf(Str::InputsFeedbackBox, {kNodeNames[node]}), kTextLabel, kDim, Align::Left);
            break;
        case K::Bus:
            c.text({left, y, inputsDepth(y).x - left - 6.0f, 18.0f}, tr(Str::BusOut), kTextBody, kDim, Align::Left,
                   true);
            speakerIcon(c, inputsMode(y, 0).center(), kDim); // in the modes' column, where a route's buttons go
            break;
        }
    }
    c.popClip();
}

Point InspectorPanel::keyPoint(int op, int handle) const {
    const double breakpoint = value(paramIndex(op, OpParam::KeyBreak));
    if (handle == 0)
        return {keyScaleX(breakpoint), keyScaleY(0.0)};
    const Rect plot = keyScalePlot();
    const double key = keyDepthHandleKey(handle, breakpoint);
    auto get = [&](OpParam f) { return value(paramIndex(op, f)); };
    const double db = keyScaleDb(key, breakpoint, get(OpParam::KeyLeftDepth), get(OpParam::KeyRightDepth),
                                 get(OpParam::KeyLeftCurve), get(OpParam::KeyRightCurve));
    // On the curve (held to the display's edge where the curve runs past it), and held inside the display a little in
    // from its ends, so a breakpoint near one keeps its handle in reach.
    return {std::clamp(keyScaleX(key), plot.x + 4.0f, plot.right() - 4.0f), keyScaleY(db)};
}

// A depth's handle rides the curve, which moves `factor` times the depth where the handle is: within the display the
// handle follows the mouse, the depth moving 1/factor dB a dB. Where the curve runs past the display's top or bottom
// the handle stays on that edge, and the depth moves a dB a dB, as it would an octave out, until the curve comes back
// in. So the drag goes from where the depth was, without a jump, and back to it when the mouse comes back.
double InspectorPanel::keyDepthDragged(int op, int handle, double start, double moved) const {
    const double breakpoint = value(paramIndex(op, OpParam::KeyBreak));
    const double curve = value(paramIndex(op, handle == 1 ? OpParam::KeyLeftCurve : OpParam::KeyRightCurve));
    const double factor = std::max(keyScaleFactor(keyDepthHandleKey(handle, breakpoint), breakpoint, curve), 1.0);
    const double bottom = kKeyScaleBottomDb, top = kKeyScaleTopDb, lo = bottom / factor, hi = top / factor;
    const double at = start < lo ? bottom + (start - lo) : start > hi ? top + (start - hi) : start * factor;
    const double to = at + moved;
    const double depth = to < bottom ? lo + (to - bottom) : to > top ? hi + (to - top) : to / factor;
    const int index = paramIndex(op, handle == 1 ? OpParam::KeyLeftDepth : OpParam::KeyRightDepth);
    return std::clamp(depth, table_[index].min, table_[index].max);
}

// The operator's level across the keys, in dB from kKeyScaleTopDb down to kKeyScaleBottomDb: a line at 0 dB, faint
// lines at each C (C4 marked), the breakpoint's dashed line, the curve with the area under it filled, and, while notes
// play, the newest voice's key on it.
void InspectorPanel::paintKeyScale(Canvas &c, int op) {
    const Rect plot = keyScalePlot();
    for (int key = 12; key <= 120; key += 12) {
        const float x = keyScaleX(key);
        c.line({x, plot.y}, {x, plot.bottom()}, kBorder.alpha(key == 60 ? 0.9f : 0.45f), 1.0f);
    }
    c.text({keyScaleX(60.0) - 20.0f, plot.bottom() + 1.0f, 40.0f, 11.0f}, "C4", kTextSmall, kFaint, Align::Center);
    c.line({plot.x, keyScaleY(0.0)}, {plot.right(), keyScaleY(0.0)}, kBorder, 1.0f);
    auto get = [&](OpParam f) { return value(paramIndex(op, f)); };
    const double breakpoint = get(OpParam::KeyBreak), left = get(OpParam::KeyLeftDepth),
                 right = get(OpParam::KeyRightDepth), leftCurve = get(OpParam::KeyLeftCurve),
                 rightCurve = get(OpParam::KeyRightCurve);
    auto dbAt = [&](double key) { return keyScaleDb(key, breakpoint, left, right, leftCurve, rightCurve); };
    const float breakX = keyScaleX(breakpoint);
    c.line({breakX, plot.y}, {breakX, plot.bottom()}, kAccent.alpha(0.45f), 1.0f, true);
    std::vector<Point> points;
    for (int k = 0; k <= 254; ++k) // every half note, the breakpoint's own place among them
        points.push_back({keyScaleX(k * 0.5), keyScaleY(dbAt(k * 0.5))});
    std::vector<Point> area = points;
    area.push_back({plot.right(), plot.bottom()});
    area.push_back({plot.x, plot.bottom()});
    c.fillPolygon(area.data(), area.size(), kAccent.alpha(0.12f));
    plotLine(c, points.data(), points.size(), kAccent, 2.0f);
    // While notes play, the newest voice's note: a line down through it and a dot where it meets the curve.
    const Telemetry &t = host_.telemetry();
    if (t.voices > 0 && routing_.nodeOn(op)) {
        const double note = t.notePitch;
        const float x = keyScaleX(note);
        c.line({x, plot.y}, {x, plot.bottom()}, kAccent.alpha(0.35f), 1.0f, true);
        const Point dot{x, keyScaleY(dbAt(note))};
        c.fillCircle(dot, 7.0f, kAccent.alpha(0.25f));
        c.fillCircle(dot, 3.5f, kText);
    }
}

void InspectorPanel::paintKeyReadout(Canvas &c, const Widget &w) {
    char a[32];
    formatParam(w.param, value(w.param), a, sizeof(a));
    const std::string text = trf(w.b == 0 ? Str::CaptionKeyBreak : Str::CaptionKeyDepth, {a});
    // Over the display's top middle, between the curve switches, on a backdrop of its color.
    const Rect r = kKeyScaleRect;
    const float width = c.textWidth(text, kTextLabel);
    const float x = r.center().x - width * 0.5f;
    c.fillRect({x - 5.0f, r.y + 5.0f, width + 10.0f, 15.0f}, kDisplayColor.alpha(0.85f), kRadiusMark);
    c.text({x, r.y + 5.0f, width, 15.0f}, text, kTextLabel, kText, Align::Center);
}

bool InspectorPanel::opEnvDrawn(int op) const {
    return opEnvMode(value(paramIndex(op, OpParam::EnvMode))) == OpEnvMode::Curve;
}

bool InspectorPanel::opEnvRates(int op) const {
    return opEnvMode(value(paramIndex(op, OpParam::EnvMode))) == OpEnvMode::Rates;
}

const RateShape &InspectorPanel::rateShape(int op) const {
    RateEnvelope::Settings s;
    std::vector<double> key{static_cast<double>(op)};
    for (int k = 0; k < 4; ++k) {
        s.rates[k] = value(rateParam(op, k));
        s.levels[k] = value(rateLevelParam(op, k));
        key.insert(key.end(), {s.rates[k], s.levels[k]});
    }
    s.scaling = RateEnvelope::scalingSpeeds(value(paramIndex(op, OpParam::EnvRateScale)), 60.0);
    key.push_back(s.scaling);
    // Its output level, at C4 with the keyboard scaling there, as the engine plays it: a quiet operator's attacks are
    // shorter, as the DX7's are.
    const double envOut = value(paramIndex(op, OpParam::EnvOut));
    const double kls = keyScaleDb(60.0, value(paramIndex(op, OpParam::KeyBreak)),
                                  value(paramIndex(op, OpParam::KeyLeftDepth)),
                                  value(paramIndex(op, OpParam::KeyRightDepth)),
                                  value(paramIndex(op, OpParam::KeyLeftCurve)),
                                  value(paramIndex(op, OpParam::KeyRightCurve)));
    s.out = std::max(0.0, std::min(127.0, envOut + kls / 0.75) * 32.0);
    key.insert(key.end(), {envOut, kls});
    if (key != rateKey_) {
        rateKey_ = key;
        rateShape_ = rateShapeOf(s, kOpRatePlot);
    }
    return rateShape_;
}

// The segment of an operator's Rate/Level envelope under the mouse or held: by its breakpoint, the display between its
// breakpoints or one of its two knobs; -1 for none. One held wins over one under the mouse. `byArea` says whether it
// is the display between its breakpoints.
int InspectorPanel::rateFocus(int op, bool *byArea) const {
    std::vector<Widget> own;
    widgets(own);
    auto found = [&](const Widget &w, int k) {
        if (byArea)
            *byArea = w.kind == Kind::RateArea;
        return k;
    };
    auto segmentOf = [&](const Widget &w) {
        if (w.kind == Kind::RatePoint || w.kind == Kind::RateArea)
            return w.a == op ? w.b : -1;
        if (w.kind == Kind::Knob)
            for (int k = 0; k < 4; ++k)
                if (w.param == rateParam(op, k) || w.param == rateLevelParam(op, k))
                    return k;
        return -1;
    };
    for (const Widget &w : own)
        if (host_.isActive(w) && segmentOf(w) >= 0)
            return found(w, segmentOf(w));
    for (const Widget &w : own)
        if (host_.isHovered(w) && segmentOf(w) >= 0)
            return found(w, segmentOf(w));
    return -1;
}

// The operator's Rate/Level envelope as it runs from a note at C4, laid out as the AHDSR's display is: the grid's
// lines, the curve over a faint fill, the segment under the mouse or held lit behind, a dashed line where it holds at
// L3 while the key is down, and while notes play a line across at the newest voice's level and a dot where it is on
// the curve. Its handles are widgets. Under it, the knobs' labels: R and L by their rows, the segments' numbers over
// their columns (the one lit on the display lit too), and the rule before Output Level.
void InspectorPanel::paintRateEnvelope(Canvas &c, int op) {
    const Rect r = kOpRateDisplay;
    for (int i = 1; i < 4; ++i)
        c.line({r.x + 8.0f, r.y + r.h * i / 4.0f}, {r.right() - 8.0f, r.y + r.h * i / 4.0f}, kBorder.alpha(0.6f), 1.0f);
    const RateShape &s = rateShape(op);
    const Rect plot = kOpRatePlot;
    const int k = rateFocus(op);
    rateLit_ = k;
    if (k >= 0) {
        const float from = k == 0 ? plot.x : k == 3 ? s.release.front().x : s.points[k - 1].x;
        c.fillRect({from, r.y + 4.0f, s.points[k].x - from, r.h - 8.0f}, kAccent.alpha(0.07f), kRadiusMark);
    }
    const Str rows[] = {Str::LabelRateRow, Str::LabelLevelRow};
    for (int row = 0; row < 2; ++row)
        c.text(opRateRowLabel(row), tr(rows[row]), kTextLabel, kDim);
    for (int segment = 0; segment < 4; ++segment)
        c.text(opRateColumnLabel(segment), std::to_string(segment + 1), kTextLabel, segment == k ? kText : kDim,
               Align::Center, segment == k);
    c.line({kOpRateRuleX, kOpRateRowY - 14.0f}, {kOpRateRuleX, kOpRateRowY + kOpRateRowStep + 14.0f}, kBorder, 1.0f);
    std::vector<Point> area = s.rise;
    area.insert(area.end(), s.release.begin(), s.release.end());
    area.push_back({s.release.back().x, plot.bottom()});
    area.push_back({plot.x, plot.bottom()});
    c.fillPolygon(area.data(), area.size(), kAccent.alpha(0.12f));
    plotLine(c, s.rise.data(), s.rise.size(), kAccent, 2.0f);
    c.line(s.rise.back(), s.release.front(), kAccent.alpha(0.6f), 1.5f, true); // held at L3 while the key is down
    plotLine(c, s.release.data(), s.release.size(), kAccent, 2.0f);
    const Telemetry &t = host_.telemetry();
    if (t.voices > 0 && routing_.nodeOn(op)) { // as the AHDSR's: a line at its level, and a dot on the curve
        const float y = rateY(plot, rateUnitsOfGain(std::clamp(t.opEnvLevels[op], 0.0f, 1.0f)));
        c.line({r.x + 8.0f, y}, {r.right() - 8.0f, y}, kAccent.alpha(0.35f), 1.0f, true);
        if (Point dot; s.dotAt(t.opEnvPhase[op], dot)) {
            c.fillCircle(dot, 7.0f, kAccent.alpha(0.25f));
            c.fillCircle(dot, 3.5f, kText);
        }
    }
}

// A segment's readout while its breakpoint or one of its knobs is under the mouse or held: its rate and level, and how
// long it takes from a C4, at the display's top right as the AHDSR's readouts are.
void InspectorPanel::paintRateReadout(Canvas &c, int op, int k) {
    char rate[32], level[32], time[32];
    formatParam(rateParam(op, k), value(rateParam(op, k)), rate, sizeof(rate));
    formatParam(rateLevelParam(op, k), value(rateLevelParam(op, k)), level, sizeof(level));
    const double seconds = rateShape(op).seconds[k];
    std::snprintf(time, sizeof(time), seconds < 1.0 ? "%.0f ms" : seconds < 10.0 ? "%.2f s" : "%.1f s",
                  seconds < 1.0 ? seconds * 1000.0 : seconds);
    const std::string text = trf(Str::CaptionRatePoint, {std::to_string(k + 1), rate, level, time});
    const Rect r = kOpRateDisplay;
    const float right = r.right() - 8.0f, width = c.textWidth(text, kTextLabel);
    c.fillRect({right - width - 5.0f, r.y + 2.0f, width + 10.0f, 14.0f}, kDisplayColor.alpha(0.85f), kRadiusMark);
    c.text({r.x, r.y + 2.0f, right - r.x, 14.0f}, text, kTextLabel, kText, Align::Right);
}

InspectorTab InspectorPanel::opTabShown(int op) const {
    const InspectorTab tab = controller().layout().opTab;
    if (tab == InspectorTab::Scope || tab == InspectorTab::Warp) // the scope is on the WARP tab
        return isNoise(op) ? InspectorTab::Envelope : InspectorTab::Warp;
    return tab;
}

// Whether a source modulates one of the knobs on an operator's tab, which shows a ring on the tab.
bool InspectorPanel::opTabModulated(int op, InspectorTab tab) const {
    std::vector<int> params;
    if (tab == InspectorTab::Unison && !isNoise(op))
        params = {paramIndex(op, OpParam::Unison), paramIndex(op, OpParam::UnisonDetune),
                  paramIndex(op, OpParam::UnisonSpread), paramIndex(op, OpParam::UnisonBlend),
                  paramIndex(op, OpParam::PhaseRandom)};
    if (tab == InspectorTab::Envelope && opEnvRates(op)) {
        for (int k = 0; k < 8; ++k)
            params.push_back(paramIndex(op, static_cast<OpParam>(static_cast<int>(OpParam::EnvRate1) + k)));
        params.push_back(paramIndex(op, OpParam::EnvOut));
        params.push_back(paramIndex(op, OpParam::EnvAtten));
    } else if (tab == InspectorTab::Envelope)
        params = opEnvDrawn(op) ? std::vector<int>{paramIndex(op, value(paramIndex(op, OpParam::EnvSync)) >= 0.5
                                                                  ? OpParam::EnvDivision // the Length knob, synced
                                                                  : OpParam::EnvLength),
                                                   paramIndex(op, OpParam::EnvSlew)}
                                : std::vector<int>{paramIndex(op, OpParam::Attack), paramIndex(op, OpParam::Hold),
                                                   paramIndex(op, OpParam::Decay), paramIndex(op, OpParam::Sustain),
                                                   paramIndex(op, OpParam::Release)};
    if (tab == InspectorTab::Warp && !isNoise(op))
        params = {paramIndex(op, OpParam::WarpAmount)};
    if (tab == InspectorTab::Keys)
        params = {paramIndex(op, OpParam::KeyBreak), paramIndex(op, OpParam::KeyLeftDepth),
                  paramIndex(op, OpParam::KeyRightDepth), paramIndex(op, OpParam::EnvRateScale)};
    for (const Assignment &m : assignments())
        if (std::find(params.begin(), params.end(), m.target) != params.end())
            return true;
    return false;
}

OpWarp InspectorPanel::opWarp(int op) const {
    return static_cast<OpWarp>(std::clamp(std::lround(value(paramIndex(op, OpParam::Warp))), 0L,
                                          static_cast<long>(OpWarp::Count) - 1));
}

bool InspectorPanel::opSynced(int op) const {
    return !isNoise(op) && value(paramIndex(op, OpParam::Sync)) >= 0.5;
}

// `cycles` of the operator's wave across `r`, as it plays it: read through its warp (unless `plain`), and synced, a
// cycle of the note each, its own cycles restarting at its Phase (at its ratio over the note; fixed, over a C4). The
// wave is its icon's shape, or a Custom wave's partials (its overtones at Overtones' share), at full scale between r's
// top and bottom.
std::vector<Point> InspectorPanel::opWavePoints(int op, Rect r, int cycles, bool plain) const {
    const auto wave = static_cast<OpWave>(std::lround(value(paramIndex(op, OpParam::Wave))));
    std::function<double(double)> shape;
    if (wave == OpWave::Custom) {
        std::vector<std::pair<double, double>> partials; // level, phase
        const int count = std::clamp(static_cast<int>(std::lround(value(partialCountIndex(op)))), 1, kPartials);
        for (int k = 0; k < count; ++k)
            partials.emplace_back(value(partialLevelIndex(op, k)), value(partialPhaseIndex(op, k)));
        auto sum = [partials](double t, double overtones) { // its overtones at `overtones` of their levels
            double x = 0.0;
            for (size_t k = 0; k < partials.size(); ++k)
                x += partials[k].first * std::sin(2.0 * kPi * (partials[k].second + (k + 1.0) * t)) *
                     (k == 0 ? 1.0 : overtones);
            return x;
        };
        double peak = 1e-9; // the wave as drawn
        for (int i = 0; i < 256; ++i)
            peak = std::max(peak, std::abs(sum(i / 256.0, 1.0)));
        const double overtones = std::clamp(value(paramIndex(op, OpParam::Overtones)), 0.0, 1.0);
        shape = [sum, peak, overtones](double t) { return sum(t, overtones) / peak; };
    } else {
        // Its icon's points along a cycle 1 wide, -1..1 tall: a value between two of them is on the line between.
        const std::vector<Point> points = wavePoints(wave, {0.0f, -1.0f, 1.0f, 2.0f});
        shape = [points](double t) {
            for (size_t k = 1; k < points.size(); ++k)
                if (points[k].x >= t && points[k].x > points[k - 1].x) {
                    const double f = (t - points[k - 1].x) / (points[k].x - points[k - 1].x);
                    return -(points[k - 1].y + (points[k].y - points[k - 1].y) * std::clamp(f, 0.0, 1.0));
                }
            return points.empty() ? 0.0 : -static_cast<double>(points.back().y);
        };
    }
    const WarpCoefs coefs = warpCoefs(plain ? OpWarp::Off : opWarp(op), value(paramIndex(op, OpParam::WarpAmount)));
    const bool synced = opSynced(op);
    double over = 1.0; // its cycles to the note's, synced
    if (synced) {
        const double fixed =
            fixedHz(value(paramIndex(op, OpParam::FixedFreq)), value(paramIndex(op, OpParam::FixedMult)));
        over = isFixed(op) ? fixed / 261.63
                           : ratioFromNorm(value(paramIndex(op, OpParam::Ratio))) *
                                 std::exp2(value(paramIndex(op, OpParam::Transpose)) / 12.0 +
                                           value(paramIndex(op, OpParam::Detune)) / 1200.0);
        over = std::clamp(over, 0.01, 64.0);
    }
    const double start = synced ? value(paramIndex(op, OpParam::Phase)) : 0.0;
    const int steps = std::max(64, static_cast<int>(r.w * 2.0f));
    std::vector<Point> points;
    points.reserve(static_cast<size_t>(steps) + 1);
    for (int i = 0; i <= steps; ++i) {
        const double t = static_cast<double>(i) / steps * cycles;
        double p = t;
        if (synced) {
            const double note = std::min(t - std::floor(t), i == steps ? 1.0 : 0.999999);
            p = start + note * over;
        }
        p -= std::floor(p);
        if (i == steps && !synced)
            p = 1.0; // the cycle's end, not its start again
        const double y = std::clamp(shape(warpPhase(coefs, p)), -1.15, 1.15);
        points.push_back(
            {r.x + r.w * static_cast<float>(i) / steps, r.center().y - static_cast<float>(y) * r.h * 0.5f});
    }
    return points;
}

// The operator's output in the newest voice, a point per bin across the display: the cycles the switch in the corner
// picks, at their real level between dashed lines at full scale, the level its peaks follow in the corner. A slow operator's span is drawn as it fills, up to
// its cursor, the last one's rest faintly after it. With nothing captured, the wave's plain shape is drawn faintly, or,
// warped or synced, the wave as they make it over its plain shape; the warp is named along the bottom.
void InspectorPanel::paintScope(Canvas &c, Rect r, int op) {
    c.fillRect(r, kDisplayColor, kRadiusCard);
    const int cycles = controller().layout().scopeCycles;
    const Rect inner{r.x + 8.0f, r.y + 26.0f, r.w - 16.0f, r.h - 46.0f};
    const float middle = inner.center().y;
    const float half = inner.h * 0.5f;
    c.line({inner.x, inner.y}, {inner.right(), inner.y}, kBorder, 1.0f, true);
    c.line({inner.x, inner.bottom()}, {inner.right(), inner.bottom()}, kBorder, 1.0f, true);
    c.line({inner.x, middle}, {inner.right(), middle}, kBorder.alpha(0.6f), 1.0f);
    for (int k = 1; k < cycles; ++k) {
        const float x = inner.x + inner.w * k / cycles;
        c.line({x, inner.y - 6.0f}, {x, inner.bottom() + 6.0f}, kBorder.alpha(0.6f), 1.0f, true);
    }

    // The warp along the bottom: its name and amount, and SYNC while synced.
    const OpWarp warp = opWarp(op);
    const bool shaped = warp != OpWarp::Off || opSynced(op);
    if (shaped) {
        std::string caption = warpName(warp);
        if (warp != OpWarp::Off) {
            char amount[32];
            const int param = paramIndex(op, OpParam::WarpAmount);
            formatParam(param, value(param), amount, sizeof(amount));
            caption += std::string("  ") + amount;
        }
        if (opSynced(op))
            caption += std::string("  \xC2\xB7  ") + tr(Str::CaptionNoteSync);
        c.text({r.x + 8.0f, r.bottom() - 17.0f, r.w - 16.0f, 14.0f}, caption, kTextSmall, kDim, Align::Left);
    }

    const int bins = cycles * kScopeBinsPerCycle;
    if (host_.telemetry().voices == 0 || host_.telemetry().scopeBins != bins) {
        // No note: the wave as the operator plays it (warped, and synced a cycle of the note each), over its plain
        // shape faintly while either changes it.
        if (shaped) {
            const std::vector<Point> plain = opWavePoints(op, inner, cycles, true);
            c.polyline(plain.data(), plain.size(), kDim.alpha(0.45f), 1.0f, true);
        }
        // Unchanged, the plain shape faintly, as a stand-in for the trace; warped or synced, what they make of it.
        const std::vector<Point> points = opWavePoints(op, inner, cycles, false);
        if (shaped)
            c.polyline(points.data(), points.size(), kAccent.alpha(0.85f), 1.5f);
        else
            c.polyline(points.data(), points.size(), kDim.alpha(0.5f), 1.5f, true);
        return;
    }
    // A bin per point, but no more points than the display has pixels across, twice over.
    const int step = std::max(1, bins / static_cast<int>(inner.w * 2.0f));
    auto at = [&](int bin) { // full scale at the dashed lines; louder runs a little past them
        const float level = std::clamp(host_.telemetry().scope[bin], -1.15f, 1.15f);
        return Point{inner.x + inner.w * bin / (bins - 1), middle - level * half};
    };
    const int cursor = host_.telemetry().scopeCursor < 0.0f
                           ? bins
                           : std::clamp(static_cast<int>(host_.telemetry().scopeCursor * bins), 0, bins);
    std::vector<Point> fresh, stale;
    for (int bin = 0; bin < bins; bin += step)
        (bin < cursor ? fresh : stale).push_back(at(bin));
    if (!stale.empty() && !fresh.empty())
        stale.insert(stale.begin(), fresh.back());
    if (stale.size() > 1)
        c.polyline(stale.data(), stale.size(), kAccent.alpha(0.3f), 1.5f);
    if (fresh.size() > 1)
        plotLine(c, fresh.data(), fresh.size(), kAccent, 1.5f);
    if (cursor < bins) {
        const float x = inner.x + inner.w * cursor / bins;
        c.line({x, inner.y - 6.0f}, {x, inner.bottom() + 6.0f}, kDim, 1.0f);
    }
    if (opScopeLevel_ > 1e-4f) // its level, steadier than each span's peak (see followScopeLevel())
        c.text({r.x + 8.0f, r.y + 6.0f, 100.0f, 16.0f}, number("%.1f dB", 20.0 * std::log10(opScopeLevel_)), kTextLabel,
               kFaint, Align::Left);
}

// The noise's spectrum from 20 Hz to 20 kHz, over faint white, pink and brown slopes.
void InspectorPanel::paintNoiseSlope(Canvas &c, Rect r, int op) {
    c.fillRect(r, kDisplayColor, kRadiusCard);
    const Rect inner{r.x + 10.0f, r.y + 8.0f, r.w - 56.0f, r.h - 16.0f};
    // Every slope starts at the top left, at 20 Hz; brown falls the full height by 20 kHz.
    auto line = [&](double slope, Color color, float width) {
        c.line({inner.x, inner.y}, {inner.right(), inner.y + static_cast<float>(slope) * inner.h}, color, width);
    };
    const Str names[] = {Str::NoiseWhiteCaption, Str::NoisePinkCaption, Str::NoiseBrownCaption};
    for (int i = 0; i < 3; ++i) {
        line(i * 0.5, kBorder, 1.0f);
        const float y = inner.y + i * 0.5f * inner.h;
        c.text({inner.right() + 6.0f, y - 6.0f, 40.0f, 12.0f}, tr(names[i]), kTextLabel, kFaint, Align::Left);
    }
    const float drop = static_cast<float>(value(paramIndex(op, OpParam::NoiseSlope))) * inner.h;
    const Point slope[] = {{inner.x, inner.y}, {inner.right(), inner.y + drop}};
    plotLine(c, slope, 2, kAccent, 2.0f);
}

bool InspectorPanel::paintWidget(Canvas &c, const Widget &w, bool hovered) {
    const bool active = host_.isActive(w);
    switch (w.kind) {
    case Kind::OpTab: {
        // Names on the tabs' line, the shown one's accent over it; one with a modulated knob, shown or hidden, has a
        // ring, as a modulated knob does (a filled dot on a tab says what it shows is at work).
        const int op = controller().layout().selectedNode;
        const auto tab = static_cast<InspectorTab>(w.a);
        const bool selected = opTabShown(op) == tab;
        const Str names[] = {isNoise(op) ? Str::TabSpectrum : Str::TabUnison, Str::TabEnvelope, Str::TabScope,
                             Str::TabIo, Str::TabWarp, Str::TabKeys};
        static_assert(std::size(names) == static_cast<size_t>(InspectorTab::Count));
        paintTab(c, w.rect, tr(names[w.a]), selected, hovered, kAccent);
        if (opTabModulated(op, tab))
            c.strokeCircle(opTabRing(w.a, isNoise(op)), kTabRingRadius, kAccent, kTabRingWidth);
        break;
    }
    case Kind::ScopeCycles: {
        const bool selected = controller().layout().scopeCycles == w.b;
        host_.paintButtonFace(c, w, selected, hovered, kAccent, 0.22f, kRadiusControl);
        c.text(w.rect, std::to_string(w.b), kTextLabel, selected ? litInk(kText) : (hovered ? kText : kDim),
               Align::Center, selected);
        break;
    }
    case Kind::MacroHandle: { // an operator's letter (see paintPageTitle()), lit under the mouse and while dragged
        if (!isOpSource(w.a))
            return false;
        if (hovered || active) {
            const int op = w.a - kOpSource;
            // As far either side of the letter, however wide it is.
            const float pad = kTitleRow.x - w.rect.x;
            const float width = c.textWidth(kNodeNames[op], kTextHeading, true);
            c.fillRect({w.rect.x, w.rect.y, width + 2.0f * pad, w.rect.h}, nodeColor(op).alpha(0.25f), kRadiusControl);
            c.text({kTitleRow.x, w.rect.y, kTitleLetterW, w.rect.h}, kNodeNames[op], kTextHeading, nodeColor(op), Align::Left,
                   true);
        }
        break;
    }
    case Kind::NodeTab: {
        const bool selected = controller().layout().selectedNode == w.a;
        const bool enabled = routing_.nodeOn(w.a);
        const Color color = nodeColor(w.a);
        // On the lens, the panel's color, as the nodes in the graph are; a switched-off one's not filled.
        c.fillRect(w.rect, selected ? color.alpha(enabled ? 1.0f : kDimOpacity) : (hovered ? kTrack : kPanel.alpha(enabled ? 1.0f : 0.0f)),
                   kRadiusControl);
        // An enabled node's name takes a little of its color.
        // On its solid fill, in the ink a flat theme's lit switches take.
        const Color ink = look.flat ? litInk(kText) : kBackground;
        c.text(w.rect, kNodeNames[w.a], kTextBody, selected ? ink : (enabled ? mix(kDim, color, 0.3f) : kFaint),
               Align::Center, true);
        if (enabled) // the dot says the node is switched on
            c.fillCircle(nodeTabDot(w.a), kTabDotRadius, selected ? ink : color);
        break;
    }
    case Kind::WaveButton: {
        const bool selected = std::lround(value(paramIndex(w.a, OpParam::Wave))) == w.b;
        host_.paintButtonFace(c, w, selected, hovered, kAccent, 0.18f, kRadiusControl); // a part of the waves' row
        const std::vector<Point> points =
            waveIcon(static_cast<OpWave>(w.b), {w.rect.x + 6.0f, w.rect.y + 6.0f, w.rect.w - 12.0f, w.rect.h - 12.0f});
        c.polyline(points.data(), points.size(), selected ? litInk(kAccent) : hovered ? kText : kDim, 1.5f);
        break;
    }
    case Kind::WaveMore: {
        // Three dots, or the glyph of the wave picked from the list, with a chevron.
        const auto wave = static_cast<OpWave>(std::lround(value(paramIndex(w.a, OpParam::Wave))));
        const bool selected = isMoreWave(wave);
        const bool lit = hovered || waveMenu_ == w.a;
        host_.paintButtonFace(c, w, selected, lit, kAccent, 0.18f, kRadiusControl); // the last part of the waves' row
        if (selected) {
            const Rect icon{w.rect.x + 4.0f, w.rect.y + 6.0f, w.rect.w - 15.0f, w.rect.h - 12.0f};
            const std::vector<Point> points = waveIcon(wave, icon);
            c.polyline(points.data(), points.size(), litInk(kAccent), 1.5f);
            paintChevron(c, {w.rect.right() - 6.0f, w.rect.center().y}, look.flat ? litInk(kText) : lit ? kText : kDim,
                         ChevronWay::Down, true);
        } else {
            for (int d = -1; d <= 1; ++d)
                c.fillCircle({w.rect.center().x + d * 5.0f, w.rect.center().y}, 1.6f, lit ? kText : kDim);
        }
        break;
    }
    case Kind::WaveMenu:
        if (w.a == 1) {
            paintMenuPanel(c, w.rect);
        }
        break;
    case Kind::WaveMenuItem: {
        const bool selected = std::lround(value(paramIndex(w.a, OpParam::Wave))) == w.b;
        paintMenuRow(c, w.rect, hovered, selected);
        const Rect icon{w.rect.x + 8.0f, w.rect.y + 7.0f, 22.0f, w.rect.h - 14.0f};
        const std::vector<Point> points = waveIcon(static_cast<OpWave>(w.b), icon);
        c.polyline(points.data(), points.size(), selected ? kAccent : kDim, 1.5f);
        c.text({icon.right() + 10.0f, w.rect.y, w.rect.right() - icon.right() - 14.0f, w.rect.h},
               waveName(static_cast<OpWave>(w.b)), kTextBody, hovered || selected ? kText : kDim, Align::Left, selected);
        break;
    }
    case Kind::InputsScroll: {
        const bool lit = hovered || active;
        const int node = controller().layout().selectedNode;
        paintScrollbar(c, ioScrollTrack(ioTop(node)), ioThumb(node), lit);
        break;
    }
    case Kind::RateArea: // lit under the mouse by paintRateEnvelope()
        break;
    case Kind::RatePoint: // as an envelope's points are; the lit segment's picked
        paintCurvePoint(c, w.rect.center(), kAccent, hovered || active, rateLit_ == w.b);
        break; // its readout goes over the other handles (paintRateReadout())
    case Kind::KeyPoint: { // as an envelope's points are; the breakpoint's a ring with a dot in it
        const Point center = w.rect.center();
        const bool focused = hovered || active;
        paintCurvePoint(c, center, kAccent, focused, false);
        if (w.b == 0 && !focused)
            c.fillCircle(center, 1.6f, kAccent);
        break; // its readout goes over the other handles (paintKeyReadout())
    }
    case Kind::FilterPoint: // a voice filter's; the filter effect's (b = 1) is the View's
        if (w.b == 1)
            return false;
        paintFilterHandle(c, w.rect.center(), hovered || active, kFilterColor, kFilterDisplay,
                          voiceFilterParams(w.a), [this](int index) { return value(index); });
        break;
    default:
        return false;
    }
    return true;
}

// The name tag of a hovered wave button, painted after every widget so the ones below don't cover it.
void InspectorPanel::paintOverWidgets(Canvas &c) {
    // A keyboard scaling handle's readout, over the other handles, while it is under the mouse or held; a Rate/Level
    // segment's while its breakpoint or one of its knobs is (not the display between its breakpoints).
    if (!covered()) {
        std::vector<Widget> own;
        widgets(own);
        int rateOp = -1;
        for (const Widget &k : own)
            if (k.kind == Kind::KeyPoint && (host_.isHovered(k) || host_.isActive(k)))
                paintKeyReadout(c, k);
            else if (k.kind == Kind::RatePoint)
                rateOp = k.a;
        bool byArea = false;
        if (const int k = rateOp >= 0 ? rateFocus(rateOp, &byArea) : -1; k >= 0 && !byArea)
            paintRateReadout(c, rateOp, k);
    }
    const std::optional<Widget> &w = host_.hovered();
    if (!w || (w->kind != Kind::WaveButton && w->kind != Kind::WaveMore) || waveMenu_ >= 0 || !host_.isHovered(*w) ||
        covered())
        return;
    std::vector<Widget> list; // still one of its widgets
    widgets(list);
    if (std::none_of(list.begin(), list.end(), [&](const Widget &own) { return own.same(*w); }))
        return;
    const auto picked = static_cast<OpWave>(std::lround(value(paramIndex(w->a, OpParam::Wave))));
    const char *name = w->kind == Kind::WaveButton ? waveName(static_cast<OpWave>(w->b))
                       : isMoreWave(picked)          ? waveName(picked)
                                                     : tr(Str::TipMoreWaves);
    paintTooltip(c, w->rect.center().x, w->rect.bottom() + 6.0f, name); // as every tooltip
}

std::string InspectorPanel::tooltip(const Widget &w) const {
    const int param = w.param;
    if (w.kind == Kind::NodeTab || w.kind == Kind::MatrixLabel) {
        const bool on = routing_.nodeOn(w.a);
        const std::string title = nodeTitle(w.a);
        return controller().layout().selectedNode != w.a
                   ? trf(on || routing_.nodeDim(w.a) ? Str::TipShowNode : Str::TipSwitchOnAndShow, {title})
                   : trf(on ? Str::TipSwitchNodeOff : Str::TipSwitchNodeOn, {title});
    }
    if (w.kind != Kind::Choice && w.kind != Kind::Toggle)
        return {};
    if (isFeedbackModeParam(param)) { // an operator's feedback's row's buttons
        const Str tips[] = {Str::TipFeedbackSmooth, Str::TipFeedbackDx7};
        static_assert(std::size(tips) == static_cast<size_t>(FeedbackMode::Count));
        return tr(tips[std::clamp(w.b, 0, static_cast<int>(FeedbackMode::Count) - 1)]);
    }
    if (routeModeFrom(param) >= 0) { // an I/O row's buttons
        const Str tips[] = {Str::TipRoutePhase, Str::TipRouteLinearFm, Str::TipRouteExpFm, Str::TipRouteRing};
        static_assert(std::size(tips) == static_cast<size_t>(RouteMode::Count));
        return tr(tips[std::clamp(w.b, 0, static_cast<int>(RouteMode::Count) - 1)]);
    }
    if (isPowerParam(param))
        return tr(Str::TipNodePower);
    if (fixedSwitchOp(param) >= 0)
        return tr(value(param) >= 0.5 ? Str::TipFixedOn : Str::TipFixedOff);
    if (opOfField(param, OpParam::Sync) >= 0)
        return tr(Str::TipHardSync);
    if (opOfField(param, OpParam::Warp) >= 0) {
        const Str tips[] = {Str::TipWarpOff,   Str::TipWarpBend,  Str::TipWarpSqueeze,
                            Str::TipWarpPulse, Str::TipWarpSteps, Str::TipWarpSync};
        static_assert(std::size(tips) == static_cast<size_t>(OpWarp::Count));
        return tr(tips[std::clamp(w.b, 0, static_cast<int>(OpWarp::Count) - 1)]);
    }
    if (opOfField(param, OpParam::UnisonCurve) >= 0) {
        const Str tips[] = {Str::TipUniCurveLinear, Str::TipUniCurveCenter, Str::TipUniCurveSupersaw,
                            Str::TipUniCurveRandom};
        static_assert(std::size(tips) == static_cast<size_t>(UniCurve::Count));
        return tr(tips[std::clamp(w.b, 0, static_cast<int>(UniCurve::Count) - 1)]);
    }
    if (w.kind == Kind::Toggle && isKeyCurveParam(param))
        return tr(Str::TipKeyExp);
    if (opOfField(param, OpParam::UnisonPan) >= 0) {
        const Str tips[] = {Str::TipUniPanRamp, Str::TipUniPanAlternate, Str::TipUniPanRandom};
        static_assert(std::size(tips) == static_cast<size_t>(UniPan::Count));
        return tr(tips[std::clamp(w.b, 0, static_cast<int>(UniPan::Count) - 1)]);
    }
    return {};
}

std::optional<CursorKind> InspectorPanel::cursor(const Widget &w) const {
    if (w.kind == Kind::WaveMenu) // the open list's own panel and what is around it, where a click picks nothing
        return CursorKind::Arrow;
    if (w.kind == Kind::KeyPoint) // the breakpoint across, a depth up and down
        return w.b == 0 ? CursorKind::Horizontal : CursorKind::Vertical;
    if (w.kind == Kind::RatePoint) // its level up and down, its rate across
        return CursorKind::Move;
    return std::nullopt;
}

// --- What moves.

// While notes play, the operator's envelope on its ENVELOPE tab and its scope; the scope's level, of the part of its
// span filled so far (none while it captures nothing); and the voice filters' spectra on the filter page, which go on
// falling away after the audio stops, until they are gone. Each only in the inspector.
void InspectorPanel::poll(const Telemetry &t, std::vector<Rect> &repaint) {
    const Telemetry &was = host_.telemetry();
    if (t.voices > 0 || was.voices > 0) {
        if (t.opLevels != was.opLevels || t.opEnvLevels != was.opEnvLevels || t.opEnvPos != was.opEnvPos ||
            t.opEnvPhase != was.opEnvPhase)
            repaint.push_back(kInspector);
        if (t.scope != was.scope || t.scopeBins != was.scopeBins || t.scopeCursor != was.scopeCursor)
            repaint.push_back(kInspector);
        if (t.notePitch != was.notePitch || t.voices != was.voices) // the KEYS tab's dot on the newest voice's key
            repaint.push_back(kInspector);
    }
    float opPeak = 0.0f;
    if (t.voices > 0 && t.scopeBins > 0) {
        const int bins = std::min(t.scopeBins, kScopeBins);
        const int filled =
            t.scopeCursor < 0.0f ? bins : std::clamp(static_cast<int>(t.scopeCursor * bins), 0, bins);
        for (int bin = 0; bin < filled; ++bin)
            opPeak = std::max(opPeak, std::abs(t.scope[bin]));
    } else {
        opScopeLevel_ = 0.0f;
    }
    if (followScopeLevel(opScopeLevel_, opPeak) && opScopeLevel_ > 1e-4f)
        repaint.push_back(kInspector);
    auto showing = [](const Spectrum &spectrum) {
        return std::any_of(spectrum.begin(), spectrum.end(), [](float level) { return level > 1e-4f; });
    };
    if (t.age < 1.5f && std::any_of(t.filterSpectrum.begin(), t.filterSpectrum.end(), showing))
        repaint.push_back(kInspector);
}

// --- Input.

bool InspectorPanel::press(const Widget &w, Point p, Modifiers) {
    UiLayout &layout = controller().layout();
    switch (w.kind) {
    case Kind::InputsScroll: { // as the MODS view's
        const int op = layout.selectedNode;
        const Rect track = ioScrollTrack(ioTop(op));
        const Rect thumb = ioThumb(op);
        if (p.y < thumb.y || p.y >= thumb.bottom())
            ioScroll_ = (p.y - thumb.h * 0.5f - track.y) / std::max(track.h - thumb.h, 1.0f) * ioEnd(op);
        drag_ = {DragKind::InputsScroll, w, ioFirst(op)};
        host_.startDrag(*this, w, p, false);
        break;
    }
    case Kind::NodeTab:
    case Kind::MatrixLabel:
        showNode(w.a);
        break;
    case Kind::OpTab:
        layout.opTab = static_cast<InspectorTab>(w.a);
        break;
    case Kind::ScopeCycles:
        layout.scopeCycles = w.b;
        break;
    case Kind::WaveButton:
        edit(paramIndex(w.a, OpParam::Wave), w.b);
        break;
    case Kind::WaveMore:
        waveMenu_ = waveMenu_ == w.a ? -1 : w.a;
        break;
    case Kind::WaveMenu:
        if (w.a == 0) // a click anywhere else closes the list
            waveMenu_ = -1;
        break;
    case Kind::WaveMenuItem: {
        waveMenu_ = -1;
        const UndoScope step(controller());
        const auto before = static_cast<OpWave>(std::lround(value(paramIndex(w.a, OpParam::Wave))));
        edit(paramIndex(w.a, OpParam::Wave), w.b);
        if (w.b == static_cast<int>(OpWave::Custom)) { // a drawn wave opens its partials
            // The partials start as the wave it was, so it sounds the same until they are drawn; after
            // Noise, or Custom again, they stay as they were.
            std::array<double, 2 * kPartials> partials{};
            if (wavePartials(before, partials)) {
                std::vector<std::pair<int, double>> changes;
                for (int k = 0; k < kPartials; ++k) {
                    changes.push_back({partialLevelIndex(w.a, k), partials[2 * k]});
                    changes.push_back({partialPhaseIndex(w.a, k), partials[2 * k + 1]});
                }
                mods_.editMany(changes);
            }
            shapes_.openPartials(w.a);
        }
        break;
    }
    case Kind::RatePoint: // its level and rate in one gesture
        drag_ ={DragKind::RatePoint, w, static_cast<float>(value(rateParam(w.a, w.b))),
                 static_cast<float>(value(w.param))};
        controller().beginEdit(rateParam(w.a, w.b));
        controller().beginEdit(w.param);
        host_.startDrag(*this, w, p, false);
        break;
    case Kind::KeyPoint:
        drag_ = {DragKind::KeyPoint, w, 0.0f, 0.0f, value(w.param)};
        controller().beginEdit(w.param);
        host_.startDrag(*this, w, p, false);
        break;
    case Kind::FilterPoint:
        if (w.b == 1)
            return false; // the filter effect's, the View's
        drag_ = {DragKind::FilterPoint, w, 0.0f};
        for (int index : {voiceFilterParams(w.a).cutoff, voiceFilterParams(w.a).resonance})
            controller().beginEdit(index);
        host_.startDrag(*this, w, p, false);
        break;
    case Kind::Toggle: // the Fixed switch, with its Freq and Mult
        if (fixedSwitchOp(w.param) < 0)
            return false;
        switchFixed(fixedSwitchOp(w.param));
        break;
    default:
        return false;
    }
    return true;
}

void InspectorPanel::drag(const DragState &d) {
    const Point p = d.now;
    switch (drag_.kind) {
    case DragKind::FilterPoint: { // its cutoff across, its resonance up and down
        const auto [cutoff, resonance] = filterHandleValues(kFilterDisplay, p);
        auto set = [&](int index, double v) {
            v = std::clamp(v, table_[index].min, table_[index].max);
            if (v != value(index))
                controller().setValue(index, v);
        };
        const FilterParams f = voiceFilterParams(drag_.widget.a);
        set(f.cutoff, cutoff);
        set(f.resonance, resonance);
        break;
    }
    case DragKind::KeyPoint: { // the breakpoint across, onto whole notes; a depth up and down, along the curve
        const int index = drag_.widget.param;
        const double v = drag_.widget.b == 0
                             ? std::clamp(std::round(keyScaleKey(p.x)), table_[index].min, table_[index].max)
                             : keyDepthDragged(drag_.widget.a, drag_.widget.b, drag_.startDepth,
                                               keyScaleDbAt(p.y) - keyScaleDbAt(d.start.y));
        if (v != value(index))
            controller().setValue(index, v);
        break;
    }
    case DragKind::RatePoint: { // from where it was: its level up and down on the display, its rate a step every 2 px
        const int rate = rateParam(drag_.widget.a, drag_.widget.b), level = drag_.widget.param;
        const double units = rateUnits(drag_.startLevel) + (d.start.y - p.y) / kOpRatePlot.h * RateEnvelope::kFullUnits;
        const double l = std::round(rateLevelOf(std::clamp(units, 0.0, RateEnvelope::kFullUnits)));
        const double r = std::clamp(std::round(drag_.startValue - (p.x - d.start.x) * 0.5), 0.0, 99.0);
        if (l != value(level))
            controller().setValue(level, l);
        if (r != value(rate)) // across: right is slower, so later
            controller().setValue(rate, r);
        break;
    }
    case DragKind::InputsScroll: { // the I/O list's rows follow its thumb
        const int op = controller().layout().selectedNode;
        const float room = ioScrollTrack(ioTop(op)).h - ioThumb(op).h;
        if (room > 0.0f)
            ioScroll_ = std::clamp(drag_.startValue + (p.y - d.start.y) / room * ioEnd(op), 0.0f, ioEnd(op));
        break;
    }
    case DragKind::None:
        break;
    }
}

void InspectorPanel::release() {
    if (drag_.kind == DragKind::FilterPoint) {
        const FilterParams f = voiceFilterParams(drag_.widget.a);
        for (int index : {f.cutoff, f.resonance})
            controller().endEdit(index);
    }
    if (drag_.kind == DragKind::KeyPoint)
        controller().endEdit(drag_.widget.param);
    if (drag_.kind == DragKind::RatePoint) {
        controller().endEdit(rateParam(drag_.widget.a, drag_.widget.b));
        controller().endEdit(drag_.widget.param);
    }
    drag_ = Drag{};
}

bool InspectorPanel::dragsOnTouch(const Widget &w) const {
    return w.kind == Kind::InputsScroll || w.kind == Kind::KeyPoint || w.kind == Kind::RatePoint;
}

bool InspectorPanel::doubleClick(const Widget &w, Point, Modifiers) {
    if (w.kind != Kind::KeyPoint)
        return false;
    edit(w.param, table_[w.param].def); // the breakpoint back to C4, a depth to none
    return true;
}

// The Fixed switch as a click on it: on upward, off downward, with its Freq and Mult.
bool InspectorPanel::wheelOn(const Widget &w, Point, float steps, Modifiers) {
    if (w.kind != Kind::Toggle || fixedSwitchOp(w.param) < 0)
        return false;
    const int whole = host_.wheelNotches(w.param, steps);
    if (whole != 0 && (whole > 0) != (value(w.param) >= 0.5))
        switchFixed(fixedSwitchOp(w.param));
    return true;
}

// Over a node's I/O rows (but not on a depth or a mode's button), a notch scrolls them a row.
bool InspectorPanel::wheelBehind(Point p, float steps) {
    if (!ioScrollAt(p) || steps == 0.0f)
        return false;
    const int node = controller().layout().selectedNode;
    ioScroll_ = std::clamp(ioFirst(node) - steps, 0.0f, ioEnd(node));
    return true;
}

// The list of more waves' entries take no pan; around them, the pan closes it and goes on.
bool InspectorPanel::blocksPan(const Widget &w) const {
    return w.kind == Kind::WaveMenuItem || (w.kind == Kind::WaveMenu && w.a != 0);
}

std::optional<std::pair<int, float>> InspectorPanel::panAt(Point p) const {
    if (!ioScrollAt(p) || ioEnd(controller().layout().selectedNode) <= 0.0f)
        return std::nullopt;
    return std::pair{0, ioFirst(controller().layout().selectedNode)};
}

std::optional<float> InspectorPanel::pan(int, float first, float, float down) {
    const int node = controller().layout().selectedNode;
    const float wanted = first - down / kInputsStep;
    const float to = std::clamp(wanted, 0.0f, std::max(ioShown(node) ? ioEnd(node) : 0.0f, 0.0f));
    ioScroll_ = to;
    return to != wanted ? std::optional(to) : std::nullopt;
}

bool InspectorPanel::ioScrollAt(Point p) const {
    const int node = controller().layout().selectedNode;
    return !covered() && ioShown(node) && detail::ioList(ioTop(node)).contains(p);
}

} // namespace fmvibe::gui
