/*
 * Xournal++
 *
 * Handles input of the ruler
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <memory>  // for shared_ptr
#include <optional> // for optional
#include <utility>  // for pair
#include <vector>   // for vector

#include <gdk/gdk.h>  // for GdkEventKey

#include "model/PageRef.h"  // for PageRef
#include "model/Point.h"    // for Point
#include "model/Stroke.h"   // for ArrowKind
#include "util/Range.h"     // for Range

#include "InputHandler.h"            // for InputHandler
#include "SnapToGridInputHandler.h"  // for SnapToGridInputHandler

class PositionInputData;

namespace xoj::util {
template <class T>
class DispatchPool;
}

namespace xoj::view {
class OverlayView;
class Repaintable;
class ShapeToolView;
};

enum DIRSET_MODIFIERS { NONE = 0, SET = 1, SHIFT = 1 << 1, CONTROL = 1 << 2 };


class BaseShapeHandler: public InputHandler {
public:
    BaseShapeHandler(Control* control, const PageRef& page, bool flipShift = false, bool flipControl = false);

    ~BaseShapeHandler() override;

    void onSequenceCancelEvent() override;
    bool onMotionNotifyEvent(const PositionInputData& pos, double zoom) override;
    void onButtonReleaseEvent(const PositionInputData& pos, double zoom) override;
    void onButtonPressEvent(const PositionInputData& pos, double zoom) override;
    void onButtonDoublePressEvent(const PositionInputData& pos, double zoom) override;
    bool onKeyPressEvent(const KeyEvent& event) override;
    bool onKeyReleaseEvent(const KeyEvent& event) override;

    std::unique_ptr<xoj::view::OverlayView> createView(xoj::view::Repaintable* parent) const override;

    const std::shared_ptr<xoj::util::DispatchPool<xoj::view::ShapeToolView>>& getViewPool() const;

    /**
     * @brief Get the shape's points.
     */
    const std::vector<Point>& getShape() const;

    /**
     * Last zoom level seen in onMotionNotifyEvent(), exposed so views (e.g. ShapeToolView) can draw
     * overlay guides at a constant on-screen thickness, matching EditSelection's alignment guides,
     * regardless of the actual zoom level - see lastZoom's own doc comment below for why it exists.
     */
    double getLastZoom() const { return lastZoom; }

    /**
     * @brief Whether this shape tool produces an arrow (and if so, single- or double-ended), so that
     * the finalized Stroke can be tagged accordingly (see Stroke::setArrowKind()). NONE by default;
     * overridden by ArrowHandler.
     */
    virtual ArrowKind getArrowKind() const { return ArrowKind::NONE; }

    /**
     * Two 15pt markers, drawn perpendicular to the line/arrow currently being drawn, illustrating a
     * matching length found on another line/arrow already on the page - see applyLineCrossingSnap().
     * `nearCenter` sits at the fixed origin point of the line being drawn; `farCenter` sits at the
     * target distance away, in the direction being drawn. `perpendicularIsHorizontal` is true when
     * the line being drawn is vertical (so the markers themselves are drawn as short horizontal
     * segments), false when it is horizontal (markers drawn as short vertical segments).
     */
    struct LineCrossingGuide {
        Point nearCenter;
        Point farCenter;
        bool perpendicularIsHorizontal;
    };
    const std::optional<LineCrossingGuide>& getLineCrossingGuide() const { return lineCrossingGuide; }

    /**
     * Two green guide lines shown when a shape's bounding box has been snapped to a square (equal
     * width and height) - see EllipseHandler::createShape(). `corner1` and `corner2` are the two
     * opposite corners of the (now square) bounding box; the two lines are drawn along the edges
     * meeting at `corner2` (the one nearer the cursor), from `corner2` to each adjacent corner.
     */
    struct DiagonalSnapGuide {
        Point corner1;
        Point corner2;
    };
    const std::optional<DiagonalSnapGuide>& getDiagonalSnapGuide() const { return diagonalSnapGuide; }

private:
    /**
     * @brief Create the shape (to be drawn and added as a stroke), depending on the last event in
     * @return Pair [vector, range] where vector contains the points drawing the shape and range is the smallest range
     * containing all those points. WARNING: Stroke thickness is not taken into account.
     */
    virtual std::pair<std::vector<Point>, Range> createShape(bool isAltDown, bool isShiftDown, bool isControlDown) = 0;

    /**
     * @brief Update the current shape with the latest event info.
     *      Also warns the listeners about the change, usually triggering a redraw during the next screen update.
     */
    void updateShape(bool isAltDown, bool isShiftDown, bool isControlDown);

    /**
     * @brief Cancel the current shape creation: clears all data and wipes any drawing made
     */
    void cancelStroke();

    bool onKeyEvent(const KeyEvent& event, bool pressed);

protected:
    /**
     * modifyModifiersByDrawDir
     * @brief 	Toggle shift and control modifiers depending on initial drawing direction.
     */
    void modifyModifiersByDrawDir(double width, double height, double zoom, bool changeCursor = true);

    /**
     * If the segment from `this->startPoint` to `rawEnd` is axis-aligned (horizontal or vertical,
     * within a small tolerance) and longer than 50pt, and another sufficiently long, perpendicular
     * line/arrow already on the page crosses its path, updates `lineCrossingGuide` with two 15pt
     * markers illustrating that other line's length, and returns `rawEnd` snapped to match that exact
     * length if it is already close enough (same tolerance as the rest of the alignment-snapping
     * system). Otherwise clears `lineCrossingGuide` and returns `rawEnd` unchanged. Meant to be called
     * by a line-like shape's own createShape() (RulerHandler, ArrowHandler) right after computing its
     * own raw endpoint - not used by shapes like Rectangle or Ellipse. A Stroke with an ArrowKind
     * (single or double) is treated purely by its own shaft (first/last point), ignoring any
     * arrowhead "wing" points, on both ends of the comparison - a fresh arrow being drawn, and an
     * existing arrow being crossed.
     */
    Point applyLineCrossingSnap(Point rawEnd);

protected:
    std::vector<Point> shape;

    /**
     * @brief Bounding box of the stroke after its last update
     *      WARNING: The stroke width is not taken into account (i.e. this is the snapping box)
     */
    Range lastSnappingRange;

    DIRSET_MODIFIERS drawModifierFixed = NONE;
    bool flipShift =
            false;  // use to reverse Shift key modifier action. i.e.  for separate Rectangle and Square Tool buttons.
    bool flipControl = false;  // use to reverse Control key modifier action.
    bool modShift = false;
    bool modControl = false;
    SnapToGridInputHandler snappingHandler;

    Point currPoint;
    Point buttonDownPoint;  // used for tapSelect and filtering - never snapped to grid.
    Point startPoint;       // May be snapped to grid

    /// Last zoom level seen in onMotionNotifyEvent() - createShape() has no zoom parameter of its
    /// own, but applyLineCrossingSnap() needs one to convert its pixel-based tolerance.
    double lastZoom = 1.0;

    std::optional<LineCrossingGuide> lineCrossingGuide;
    std::optional<DiagonalSnapGuide> diagonalSnapGuide;

    std::shared_ptr<xoj::util::DispatchPool<xoj::view::ShapeToolView>> viewPool;
};
