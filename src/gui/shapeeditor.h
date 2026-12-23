#pragma once

// The drawn shapes' editors (see shapeeditor.cpp): a Curve source's shape, a shaper's drawn curve (a shaper effect's
// or a voice shaper's), the note source's curve and velocity's, each edited in place (a Curve source's in its card, a
// shaper effect's in its card's display, a voice shaper's on its page in the inspector) or in the full-size editor over the panels' row; and an operator's Custom wave's partials, in their full-size editor there. The
// ShapeEditor keeps which are open, the points picked and its drags, lays out, paints and edits the
// full-size editors as a panel of the editor's (their widgets listed where the routing panel's would be), and owns
// every shape editor's widgets wherever they are listed: what lays out a card or page that holds a shape lists them
// through drawnWidgets() and cardWidgets() and paints them through paintShaperCurve() and paintLfoCard(), and says
// where they show through PanelHost::shapeHome(). What a full-size editor covers the others ask of it (shapeEditing(),
// partialEditing(), shapePanel()), as the panels do through the host.

#include "fxgraphmodel.h"
#include "modulationmodel.h"
#include "panel.h"

#include <array>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace fmvibe::gui {

namespace detail {
enum class Curve; // see icons.h
}

// Drawn shapes, by number: a freeform LFO's (shape = the source), a shaper's curve (shape = kMaxSources + the shaper's
// unit: an effect slot, or kFxSlots + a shaper), the note source's curve (shape = kNoteCurve) or velocity's
// (kVelocityCurve). Shaper units (see shaperParams()): the shaper effects, by slot, then the voices' shapers, kFxSlots +
// the shaper.
constexpr int kNoteCurve = kMaxSources + kShaperUnits;
constexpr int kVelocityCurve = kNoteCurve + 1;
// An operator's drawn envelope (see OpParam::EnvMode): a curve, edited on its ENVELOPE tab or full size over the routing
// panel (as its Custom wave's partials are).
constexpr int kOpEnvCurve = kVelocityCurve + 1;
inline bool isOpEnvCurve(int shape) { return shape >= kOpEnvCurve && shape < kOpEnvCurve + kOps; }
inline int opEnvCurve(int op) { return kOpEnvCurve + op; }
inline int opOfEnvCurve(int shape) { return shape - kOpEnvCurve; }
inline bool isCurve(int shape) { return shape >= kMaxSources; } // a shaper's, the note's or velocity's: no wrap
inline bool isClipCurve(int shape) { return shape >= kMaxSources && shape < kMaxSources + kFxSlots; } // an effect's
inline bool isShaperCurve(int shape) { return shape >= kMaxSources + kFxSlots && shape < kNoteCurve; }
inline bool isNoteCurve(int shape) { return shape == kNoteCurve; }
inline bool isVelocityCurve(int shape) { return shape == kVelocityCurve; }
// The curves of the sources in the keyboard strip, which open from their displays there.
inline bool isStripCurve(int shape) { return isNoteCurve(shape) || isVelocityCurve(shape); }
// The curve of the note source or velocity, and back.
inline int curveOf(int source) { return isVelocity(source) ? kVelocityCurve : kNoteCurve; }
inline int sourceOfCurve(int shape) { return isVelocityCurve(shape) ? kVelocitySource : kNoteSource; }
inline int shaperCurve(int shaper) { return kMaxSources + kFxSlots + shaper; }
int shapeBase(int shape);
// How many points it can have, and how many params it takes from shapeBase() on.
inline int shapeMaxPoints(int shape) { return isStripCurve(shape) ? kMaxNotePoints : kMaxShapePoints; }
inline int shapeParamCount(int shape) { return isStripCurve(shape) ? kNoteCurveParamCount : kShapeParamCount; }

class ShapeEditor : public Panel {
public:
    // A place 0 to 1 along the segment after `point`.
    Point shapeCurvePos(int shape, int point, double along) const;
    explicit ShapeEditor(PanelHost &host);

    // What an LFO's (a Curve's) shape's context menu does to the whole of it, each one undo step: flip it upside down,
    // play it back to front, and move it a grid column earlier or later (round the cycle).
    enum class ShapeTool { Invert, Reverse, ShiftLeft, ShiftRight };
    // Its context menu's commands (see contextMenu()): a bend's Straighten and a point's Delete Point, as the View
    // numbered them, and a Curve's point's Set as Loop Start and Set as Loop End; taken only while its own menu is open,
    // so they may share their numbers with the View's.
    static constexpr int kMenuStraighten = 1;
    static constexpr int kMenuDeletePoint = 5;
    static constexpr int kMenuSetLoopStart = 6;
    static constexpr int kMenuSetLoopEnd = 7;
    static constexpr int kMenuCopyShape = 8; // over any shape: Copy Shape, and Paste Shape while one is copied
    static constexpr int kMenuPasteShape = 9;
    static constexpr int kMenuShapeTool = 10; // plus the ShapeTool, over an LFO's shape
    static constexpr int kMenuResetShape = kMenuShapeTool + static_cast<int>(ShapeTool::ShiftRight) + 1;

    // The big editor shows over the routing panel and the inspector while the LFO's shape is Custom, over the routing
    // panel while the note source's or velocity's curve or a voice shaper's is open, or over the effects for a shaper
    // effect's Custom curve; a shaper effect's card, or a voice shaper's page in the inspector, lets you edit its curve
    // too. A curve's points run from the left edge to the right one; an LFO's wrap around. The shape it shows, or -1.
    int shapeEditing() const;
    // The partial editor: an operator's Custom wave, over the routing panel while the shape editor isn't; or -1.
    int partialEditing() const;
    // The panel the big editor fills.
    Rect shapePanel() const;
    // Opening and closing them. A shape toggled (an effect's or a voice shaper's edit button, the note source's display):
    // open, or closed if it is the one asked for already. Both full-size editors closed (another view shown), the
    // partials of `op` opened in their place, or closed unless they are `op`'s (another node shown).
    void toggleShape(int shape) { shapeEditor_ = shapeEditor_ == shape ? -1 : shape; }
    // An operator's envelope switched to its drawn one (Curve), in one undo step: the first time, while its shape is
    // still as a new patch has it, drawn from its AHDSR (the attack, hold and decay, a flat stretch at the sustain
    // level as Sustain's loop, then the release), keeping their proportions over a Length of a second.
    void drawEnvelope(int op);
    // A shape copied as it is drawn (see shapeclip.h), and the shape copied pasted into one, fitted to it, as one undo
    // step: as it is into a Curve source or an operator's envelope (with its loop region, if it has one); into a shaper's
    // curve with its ends at the curve's, a symmetric curve keeping a point in its middle; into the note source's or
    // velocity's curve thinned to the points they hold. Each says what it did.
    void copyShape(int shape);
    void pasteShape(int shape);
    std::string shapeName(int shape) const; // "LFO 2", "Op A Envelope", "Shaper 1", "Velocity"
    void close();
    void openPartials(int op);
    void closePartialsBut(int op);
    // A drawn shape whose place is taken by something else, or emptied (a source's place, an effect's slot): the
    // full-size editor showing it, if it does, closes.
    void shapeGone(int shape);

    // Lets go of the points picked, as what a panel picks takes over from them.
    void clearShapePick() { shapePick_ = ShapePick{}; }
    // Flips a shaper's Symmetric switch (`param`: an effect's or a voice shaper's), as a click on it does.
    void switchSymmetric(int param);
    // The next grid the shape editor offers along `axis`, `steps` away.
    void stepShapeGrid(int axis, int steps); // through the sizes it offers, stopping at either end
    // Whether a click on `w` draws a step rather than working with points (Shift doing the other).
    bool drawsStep(const Widget &w, Modifiers mods) const;
    // Onto a PointCache key: a drawn shape's point count (its param `base`) and its points, as many as it has.
    void keyShape(std::vector<double> &key, int base) const;

    // What shows a shape in place lists and paints it through these. A shaper's drawn curve in `display` (an effect's
    // card's, or a voice shaper's page's): its plot, its bends and its points. An LFO's card at screen place `card`: its
    // title row's full-size button, its modes with the arrow of the grid's menu, and its plot with its points.
    void drawnWidgets(std::vector<Widget> &list, int unit, Rect display) const;
    void cardWidgets(std::vector<Widget> &list, int lfo, float card) const;
    // An operator's drawn envelope on its ENVELOPE tab (kOpEnvPlot): its plot, loop strip, bends and points; and its
    // painting there, with the ruler's times, the loop and where the newest voice is.
    void opEnvWidgets(std::vector<Widget> &list, int op) const;
    void paintOpEnvelope(Canvas &c, int op);
    // A shaper's transfer curve, or its drawn curve to edit: an effect slot's or (unit kFxSlots + shaper) a voice
    // shaper's.
    void paintShaperCurve(Canvas &c, Rect r, int unit);
    // An LFO card's shape, at screen place `card`.
    void paintLfoCard(Canvas &c, float card, int lfo);

    void forgetScoped() override;
    void widgets(std::vector<Widget> &list) const override; // a full-size editor's, while one is open
    // A Curve's clock list, open under its title row's button; the popup with the grid's size, open on a Curve's card.
    void popups(std::vector<Widget> &list) const override;
    void closePopups() override { gridMenu_ = -1; }
    bool step() override; // that menu closing once its card is gone from view
    void paintBack(Canvas &c) override;                      // a full-size editor, while one is open
    bool paintWidget(Canvas &c, const Widget &w, bool hovered) override;
    std::string tooltip(const Widget &w) const override;
    std::optional<CursorKind> cursor(const Widget &w) const override;
    void pressing(const Widget *hit) override;
    bool press(const Widget &w, Point p, Modifiers mods) override;
    bool doubleClick(const Widget &w, Point p, Modifiers mods) override;
    bool doublePress(const Widget &w) const override;
    void drag(const DragState &d) override;
    void drop(const DragState &d) override;
    void release() override;
    bool dragsOnTouch(const Widget &w) const override;
    bool key(Key key, bool shift) override;
    bool contextMenu(const std::optional<Widget> &hit, Point p, std::vector<MenuItem> &items) override;
    bool menuCommand(int command) override;

private:
    using Kind = WidgetKind;

    Controller &controller() const { return host_.controller(); }
    double value(int index) const { return mods_.value(index); }
    void editMany(const std::vector<std::pair<int, double>> &changes) { mods_.editMany(changes); }
    // The full-size editors: whether either shows now.
    bool open() const { return shapeEditing() >= 0 || partialEditing() >= 0; }
    // How many partials an operator's Custom wave plays, and the editor shows; whether its wave is drawn from partials.
    int partialsShown(int op) const;
    bool isCustomWave(int op) const;
    // Whether a click on a shape draws a step rather than working with points (Shift doing the other), and whether a
    // dragged point snaps to the grid (Ctrl doing the other; the switch only where the grid shows: the big editor and
    // an LFO's card).
    bool shapeSteps(int shape) const;
    bool shapeSnaps(int shape, bool ctrl) const;
    // The big editor's Points | Steps and Snap: left of its grid's size under the plot, or in a shaper effect's
    // narrower editor in its title row.
    Rect shapeModeButton(int mode) const;
    void applyShapeTool(int lfo, ShapeTool tool);
    struct DrawnPoint {
        double x, y, curve; // the curve bends the segment leaving it
    };
    std::vector<DrawnPoint> drawnPoints(int shape) const;
    // The edits that make the shape these points (the first at the start), or nothing when they don't fit in it.
    std::optional<std::vector<std::pair<int, double>>> drawnChanges(int shape,
                                                                    const std::vector<DrawnPoint> &points) const;
    // How to edit a shape in the big editor or an LFO's card, as Points | Steps and Snap have it.
    std::string shapeHint() const;
    // A Curve source's shape (not a retired Custom LFO's): it has a loop (see fmvibe::lfoLoop()) and a ruler reading
    // places along it (see ModulationModel::curvePlace()). Its loop's bar shows but in One-Shot, which plays the whole
    // curve. The strip that holds the bar: over the big editor's plot, with the ruler's labels, or along the top of a
    // card's plot. What a press on it at `x` takes, as on the SEQ view's ruler: an end within 6 px, the loop
    // inside it, or else a new loop drawn across; and where the mouse is on the grid's columns, which a loop's ends
    // snap to.
    bool curveShape(int shape) const;
    bool loopedShape(int shape) const; // a Curve source's or an operator's drawn envelope: a loop and a ruler
    bool loopShown(int shape) const;
    LfoLoop loopOf(int shape) const;
    std::pair<int, int> loopParams(int shape) const; // its loop's start and end params
    // How its places read: a Curve source's as its clock has them, an operator's envelope's as times (or beats
    // synced); and its whole time in seconds or beats.
    struct ShapeClock {
        ShapeTime time;
        double length;
    };
    ShapeClock shapeClock(int shape) const;
    std::string placeText(int shape, double x, bool brief) const;
    Rect loopStrip(int shape) const;
    enum class LoopGrab { New, Move, Start, End };
    LoopGrab loopGrabAt(int shape, float x) const;
    double loopColumn(int shape, Point p) const;
    // Its loop over the plot `r` (what the clock mode doesn't play dimmed, its ends, its bar) and its ruler's labels: in
    // the strip over the big editor's plot, at the foot of a card's (`card`).
    void paintLoop(Canvas &c, int shape, Rect r, bool card);
    // Where notes start an LFO (a Curve), as its card's display marks it while the Phase does something: a faint dashed
    // line across the plot `r` (none at its ends), a solid one while its Phase knob is dragged.
    void paintPhase(Canvas &c, int lfo, Rect r) const;
    // The ruler's labels along a plot `width` wide, at least `gap` apart: where each is (0..1) and what it reads.
    std::vector<std::pair<double, std::string>> rulerMarks(int shape, float width, float gap) const;
    // A Curve's big editor's title row and an operator's envelope's, alike: the name, then the mode list (a Curve's
    // clock modes, as on its card, or an envelope's One-Shot | Sustain), a Curve's Unipolar switch, the sync switch and
    // the knobs side by side (`knob` 0 its Rate, or Length, or the note value it is synced to; 1 a Curve's Phase; 2
    // Slew, an envelope's after its Length), before the hint.
    Rect shapeTitle() const;
    Rect shapeClockList() const;
    Rect shapeUnipolarSwitch() const;
    Rect shapeSyncButton(int shape) const;
    Rect shapeTitleKnob(int shape, int knob) const;
    // Under the plot, left of Points | Steps: the point under the mouse in numbers, else how to edit.
    Rect shapeBelow() const;
    // The note curve's Low (0) and High (1) knobs, where the mode list is.
    Rect noteRangeKnob(int knob) const;
    // Whether Copy Shape has kept a shape for Paste Shape.
    static bool shapeCopied();
    // Its geometry: its buttons, and where a shape is edited (the big editor's plot, or where it shows in place while
    // the big editor doesn't have it: see PanelHost::shapeHome()) and where a value sits there; without a shape, the big
    // editor's.
    Rect shapeArea(int shape = -1) const;
    Rect shapeAreaNow(int shape) const; // shapeArea() worked out
    Rect shapeDone() const;
    Rect shapeReset() const;
    Rect partialRandom() const; // the partial editor's dice, left of its reset button
    Rect partialOvertonesKnob() const; // its Overtones knob, after the partial counts
    Rect shapeGridNumber(int axis) const; // the grid's columns (axis 0) and rows, under the big editor's right end
    Point shapeAt(double x, double y) const { return shapeAt(-1, x, y); }
    Point shapeAt(int shape, double x, double y) const;
    double shapeXAt(int shape, Point p) const;
    double shapeYAt(int shape, Point p) const;
    // The color of a shaper unit: its effect's, or the voice shapers'.
    Color clipColor(int unit) const;
    Color shapeColor(int shape) const;
    int shapeIndex(int shape, int point, PointField field) const;
    int shapePointCount(int shape) const;
    double shapePointX(int shape, int point) const;
    Point shapePointPos(int shape, int point) const;
    Point shapeCurvePos(int shape, int point) const; // the middle of the segment after it, its bend's handle
    void addShapePoint(int shape, Point p);
    // The changes that put a new point at (x, y) among the others, the later ones moving up a place.
    std::vector<std::pair<int, double>> insertShapePoint(int shape, double x, double y) const;
    // A symmetric shaper's curve (see ClipCurve): only its right half is edited, the left drawn as its mirror. Its
    // points left of the middle are hidden, and so are the bends that start there; a click on that half does nothing.
    // Switched on in the editor, the curve gets a point in the middle, which then stays there.
    bool curveSymmetric(int shape) const;
    bool pointShown(int shape, int point) const;
    bool middlePoint(int shape, int point) const;
    bool inMirroredHalf(int shape, Point p) const;
    // The big editor's symmetric switch, for a shaper's Custom curve: left of its Points | Steps.
    Rect shapeSymButton() const;
    // Draws a step into the shape as `before` holds it (its params from shapeBase() on), or as it is when that is
    // empty. False when there's no room for it.
    bool addShapeStep(int shape, Point p, bool snap, const std::vector<double> &before = {});
    void removeShapePoint(int shape, int point);
    void resetShape(int shape);
    // The points picked in a shape editor, which a drag on one of them moves together and Delete removes: picked by a
    // box dragged across the shape from empty space, Shift+click adding a point or taking it away, Ctrl+A picking every
    // one. Not saved; the editor's alone. A click anywhere else lets them go, and so does any change of how many
    // points the shape has.
    struct ShapePick {
        int shape = -1;
        int count = 0; // how many points the shape had, which the points picked are of
        std::vector<int> points; // in order
    };
    ShapePick shapePick_;
    // The points picked of `shape` that it still has and shows (a symmetric curve's mirrored half shows none).
    std::vector<int> shapePicked(int shape) const;
    bool shapePointPicked(int shape, int point) const;
    void setShapePick(int shape, std::vector<int> points);
    // Whether `shape` is shown where it can be edited: the big editor, an LFO's card, a shaper's card or page.
    bool shapeEditable(int shape) const;
    // Whether a point stays where it is across: the first, a curve's last, a symmetric curve's middle.
    bool shapePointPinned(int shape, int point) const;
    // The points picked, moved together after the one grabbed, now at `x`, `y` (see drag()).
    void moveShapePoints(int shape, int grabbed, double x, double y);
    // Removes those of `points` that can go, as many as leave the shape two, as one undo step.
    void removeShapePoints(int shape, const std::vector<int> &points);

    // Painting the full-size editors and what goes with them.
    void paintShapeEditor(Canvas &c, int shape);
    void paintClipCurveEditor(Canvas &c, int shape);
    void paintOpEnvEditor(Canvas &c, int shape);
    // An operator's drawn envelope's outline over `r`, filled from its bottom (no level), and where the newest voice is.
    void paintOpEnvCurve(Canvas &c, int shape, Rect r);
    void paintNoteCurveEditor(Canvas &c);
    void paintVelocityCurveEditor(Canvas &c);
    // The note source's or velocity's curve over the plot `r`, filled under it, and a dot `dot` of the way across it (0..1,
    // below 0 for none).
    void paintSourceCurve(Canvas &c, int shape, detail::Curve curve, Rect r, Color color, double dot);
    // The editor's grid; `zero` is where the zero line goes, and a centered grid stresses its middle line.
    void paintShapeGrid(Canvas &c, Rect area, double zero, bool centered);
    void paintShapeGridControls(Canvas &c);
    void setShapeGrid(int axis, int lines); // told to the plugin only when it changes
    // The popup with the grid's size, open on the card of Curve gridMenu_ (-1: closed): where it shows, or nothing once
    // the card is folded, scrolled away or covered, or its shape is in the full-size editor.
    int gridMenu_ = -1;
    std::optional<Rect> gridMenuRect() const;
    void paintPartialEditor(Canvas &c, int op);
    void paintClipCurveCard(Canvas &c, Rect r, int unit);
    void paintMirroredPoints(Canvas &c, int shape, float radius);

    // A drag of its own (see PanelHost::startDrag()): what it holds, the widget pressed, where the mouse is now, and
    // what each kind keeps.
    enum class DragKind {
        None,
        ShapePoint,
        ShapeCurve,
        ShapeStep, // a step just drawn, following the mouse (shapeBefore: the shape before it)
        ShapeBox,  // a box across a shape from where it was pressed to where the mouse is, picking the points it reaches
        Partials,
        Loop, // a Curve's loop on its strip: loopGrab what it took, loopFrom the column pressed, loopWas the loop then,
              // loopFree whether Shift or Ctrl is held now (off the columns)
        Grid, // the grid's columns or rows, from startValue of them, a size every 10 px up
    };
    struct Drag {
        DragKind kind = DragKind::None;
        Widget widget;
        Point start, now;
        double startValue = 0.0;
        int lastPartial = -1; // drawing partials: the one the last move was over, and its value in startValue
        std::vector<double> shapeBefore; // drawing a step: the shape's params before it
        // Points moved together (DragKind::ShapePoint with more than one picked): which, and where each was as they
        // were grabbed (x, y). Pressed with Shift on one picked already, `unpick` lets it go if it is let go unmoved;
        // pressed without on one of several picked, `narrow` picks it alone then. A box (DragKind::ShapeBox): the
        // points picked before it, which Shift adds it to.
        std::vector<int> points;
        std::vector<std::pair<double, double>> origin;
        bool unpick = false;
        bool narrow = false;
        std::vector<int> boxBase;
        LoopGrab loopGrab = LoopGrab::New;
        double loopFrom = 0.0;
        LfoLoop loopWas;
        bool loopFree = false;
    };
    // The widget a readout names: the point (or partials) being dragged, else the one under the mouse.
    const Widget *focused(DragKind dragged) const;
    // Starts a drag of `kind` on `w`, pressed at `p` (with `step`, its undo step open); and what it does with the mouse
    // at `p`, Ctrl held or not.
    void startDrag(DragKind kind, const Widget &w, Point p, bool step);
    void moveTo(Point p, bool ctrl);
    // A value set as a drag sets it: within its range, and only when it changes.
    void set(int index, double v);

    PanelHost &host_;
    // The patch's modulation and effects, their models telling the editor why they refused an edit (see
    // PanelHost::flash()).
    ModulationModel &mods_;
    FxGraphModel &fx_;
    const ParamTable &table_;
    Drag drag_;
    int shapeEditor_ = -1;                   // the shape the full-size editor shows, or -1
    int partialEditor_ = -1;                 // the operator whose Custom wave's partials it shows, or -1
    std::mt19937 random_{std::random_device{}()}; // the partial editor's dice
    std::pair<int, int> menuPoint_{-1, -1}; // shape and point of the open context menu's Delete Point
    std::pair<int, double> menuLoop_{-1, 0.0}; // shape and place its Set as Loop Start and End take
    int menuShape_ = -1; // the shape its menu was opened over, for Copy Shape and Paste Shape
    int menuCurve_ = -1;                     // the bend the open context menu straightens, or -1
    // Where each shape is edited, kept while the host's scope goes on: by shape + 1, to the last operator's envelope.
    std::array<ScopeCache<Rect>, kOpEnvCurve + kOps + 1> shapeAreas_{};
};

} // namespace fmvibe::gui
