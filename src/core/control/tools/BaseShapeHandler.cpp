#include "BaseShapeHandler.h"

#include <algorithm>  // for min, max
#include <cmath>   // for pow, NAN
#include <memory>  // for make_unique, __share...

#include <gdk/gdkkeysyms.h>  // for GDK_KEY_Alt_L, GDK_K...

#include "control/Control.h"                       // for Control
#include "control/layer/LayerController.h"         // for LayerController
#include "control/settings/Settings.h"             // for Settings
#include "control/tools/InputHandler.h"            // for InputHandler
#include "control/tools/SnapToGridInputHandler.h"  // for SnapToGridInputHandler
#include "gui/XournalppCursor.h"                   // for XournalppCursor
#include "gui/inputdevices/PositionInputData.h"    // for PositionInputData
#include "model/Document.h"                        // for Document
#include "model/Layer.h"                           // for Layer
#include "model/Stroke.h"                          // for Stroke
#include "model/XojPage.h"                         // for XojPage
#include "undo/InsertUndoAction.h"                 // for InsertUndoAction
#include "undo/UndoRedoHandler.h"                  // for UndoRedoHandler
#include "util/Assert.h"                           // for xoj_assert
#include "util/DispatchPool.h"                     // for DispatchPool
#include "util/gdk4_helper.h"                      // for GDK_ALT_MASK
#include "view/overlays/ShapeToolView.h"           // for ShapeToolView


/**
 * Below this length (in document points), a segment isn't considered eligible for the "line
 * crossing" snap assist - neither the line being drawn nor the line/arrow it might cross.
 *
 * Patch 10.10.4: this used to be a compile-time constant here (LINE_CROSS_MIN_LENGTH = 50.0) - it is
 * now user-configurable via Preferences instead, see Settings::getLineCrossMinLength().
 */

/// How close to perfectly horizontal/vertical (in document points, on the perpendicular coordinate)
/// a segment must be to count as axis-aligned for the "line crossing" snap assist.
constexpr double LINE_CROSS_AXIS_TOLERANCE = 3.0;

/// Half the length, in document points, of each 15pt marker drawn by the "line crossing" snap assist.
constexpr double LINE_CROSS_MARKER_HALF_SIZE = 7.5;

/// Patch 10.10.2.3: this used to be a compile-time constant here (LINE_CROSS_SNAP_TOLERANCE_PX = 6.0)
/// - it is now user-configurable via Preferences instead, see Settings::getLineCrossSnapTolerancePx().

BaseShapeHandler::BaseShapeHandler(Control* control, const PageRef& page, bool flipShift, bool flipControl):
        InputHandler(control, page),
        flipShift(flipShift),
        flipControl(flipControl),
        snappingHandler(control->getSettings()),
        viewPool(std::make_shared<xoj::util::DispatchPool<xoj::view::ShapeToolView>>()) {
    snappingHandler.setPageRef(page);
}

BaseShapeHandler::~BaseShapeHandler() = default;

void BaseShapeHandler::updateShape(bool isAltDown, bool isShiftDown, bool isControlDown) {
    auto [shape, rg] = this->createShape(isAltDown, isShiftDown, isControlDown);
    std::swap(shape, this->shape);
    // The line-crossing snap assist's markers (see applyLineCrossingSnap()) can sit outside the
    // shape's own bounding box - most notably the "far" marker, before the line has actually reached
    // it. Without this, the dirty-region tracking below would never invalidate their pixels,
    // leaving stale markers on screen from a previous frame (wrong position, or shown when no
    // longer relevant).
    if (this->lineCrossingGuide) {
        for (const Point& center: {this->lineCrossingGuide->nearCenter, this->lineCrossingGuide->farCenter}) {
            rg.addPoint(center.x - LINE_CROSS_MARKER_HALF_SIZE, center.y - LINE_CROSS_MARKER_HALF_SIZE);
            rg.addPoint(center.x + LINE_CROSS_MARKER_HALF_SIZE, center.y + LINE_CROSS_MARKER_HALF_SIZE);
        }
    }
    if (this->diagonalSnapGuide) {
        // The two green lines run along the square's own edges, already covered by the shape's own
        // bounding box in the vast majority of cases - but unite them in anyway for safety (e.g. an
        // ellipse's Range is computed from its own points, which is a good approximation of the
        // bounding box but not necessarily pixel-exact at the corners).
        rg.addPoint(this->diagonalSnapGuide->corner1.x, this->diagonalSnapGuide->corner1.y);
        rg.addPoint(this->diagonalSnapGuide->corner2.x, this->diagonalSnapGuide->corner2.y);
    }
    Range repaintRange = rg.unite(lastSnappingRange);
    lastSnappingRange = rg;
    repaintRange.addPadding(0.5 * this->stroke->getWidth());
    viewPool->dispatch(xoj::view::ShapeToolView::FLAG_DIRTY_REGION, repaintRange);
}

void BaseShapeHandler::cancelStroke() {
    this->shape.clear();
    this->lineCrossingGuide.reset();
    this->diagonalSnapGuide.reset();
    Range repaintRange = this->lastSnappingRange;
    repaintRange.addPadding(0.5 * this->stroke->getWidth());
    this->viewPool->dispatchAndClear(xoj::view::ShapeToolView::FINALIZATION_REQUEST, repaintRange);
    this->lastSnappingRange = Range();
}

auto BaseShapeHandler::onKeyEvent(const KeyEvent& event, bool pressed) -> bool {
    bool isAltDown = event.state & GDK_ALT_MASK;
    bool isShiftDown = event.state & GDK_SHIFT_MASK;
    bool isControlDown = event.state & GDK_CONTROL_MASK;
    // event->state contains the modifiers' states BEFORE the current event
    if (event.keyval == GDK_KEY_Shift_L || event.keyval == GDK_KEY_Shift_R) {
        isShiftDown = pressed;
    } else if (event.keyval == GDK_KEY_Control_L || event.keyval == GDK_KEY_Control_R) {
        isControlDown = pressed;
    } else if (event.keyval == GDK_KEY_Alt_L || event.keyval == GDK_KEY_Alt_R) {
        isAltDown = pressed;
    } else {
        return false;
    }
    this->updateShape(isAltDown, isShiftDown, isControlDown);

    return true;
}

auto BaseShapeHandler::onKeyPressEvent(const KeyEvent& event) -> bool { return onKeyEvent(event, true); }

auto BaseShapeHandler::onKeyReleaseEvent(const KeyEvent& event) -> bool { return onKeyEvent(event, false); }


auto BaseShapeHandler::onMotionNotifyEvent(const PositionInputData& pos, double zoom) -> bool {
    Point newPoint(pos.x / zoom, pos.y / zoom);
    if (!validMotion(newPoint, this->currPoint)) {
        return true;
    }
    this->currPoint = newPoint;
    this->lastZoom = zoom;

    this->updateShape(pos.isAltDown(), pos.isShiftDown(), pos.isControlDown());

    return true;
}

void BaseShapeHandler::onSequenceCancelEvent() { this->cancelStroke(); }

void BaseShapeHandler::onButtonReleaseEvent(const PositionInputData& pos, double zoom) {
    control->getCursor()->activateDrawDirCursor(false);  // in case released within  fixate_Dir_Mods_Dist

    if (this->shape.size() <= 1) {
        // We need at least two points to make a stroke (it can be twice the same)
        this->cancelStroke();
        return;
    }

    Layer* layer = page->getSelectedLayer();

    UndoRedoHandler* undo = control->getUndoRedoHandler();

    stroke->setPointVector(this->shape, &lastSnappingRange);
    stroke->setArrowKind(this->getArrowKind());
    this->lineCrossingGuide.reset();
    this->diagonalSnapGuide.reset();

    Range repaintRange = lastSnappingRange;
    repaintRange.addPadding(0.5 * this->stroke->getWidth());
    this->viewPool->dispatchAndClear(xoj::view::ShapeToolView::FINALIZATION_REQUEST, repaintRange);

    undo->addUndoAction(std::make_unique<InsertUndoAction>(page, layer, stroke.get()));

    auto ptr = stroke.get();
    Document* doc = control->getDocument();
    doc->lock();
    layer->addElement(std::move(stroke));
    doc->unlock();
    page->fireElementChanged(ptr);

    control->getCursor()->updateCursor();
}

void BaseShapeHandler::onButtonPressEvent(const PositionInputData& pos, double zoom) {
    xoj_assert(this->viewPool->empty());
    this->buttonDownPoint.x = pos.x / zoom;
    this->buttonDownPoint.y = pos.y / zoom;

    this->startPoint = snappingHandler.snapToGrid(this->buttonDownPoint, pos.isAltDown());
    this->currPoint = this->startPoint;

    this->stroke = createStroke(this->control);
}

void BaseShapeHandler::onButtonDoublePressEvent(const PositionInputData&, double) {
    // nothing to do
}

void BaseShapeHandler::modifyModifiersByDrawDir(double width, double height, double zoom, bool changeCursor) {
    bool gestureShift = this->flipShift;
    bool gestureControl = this->flipControl;

    if (this->drawModifierFixed == NONE) {
        // User hasn't dragged out past DrawDirModsRadius  i.e. modifier not yet locked.
        gestureShift = (width < 0) != gestureShift;
        gestureControl = (height < 0) != gestureControl;

        this->modShift = this->modShift == !gestureShift;
        this->modControl = this->modControl == !gestureControl;

        double fixate_Dir_Mods_Dist = control->getSettings()->getDrawDirModsRadius() / zoom;
        xoj_assert(fixate_Dir_Mods_Dist > 0.0);
        if (std::abs(width) > fixate_Dir_Mods_Dist || std::abs(height) > fixate_Dir_Mods_Dist) {
            this->drawModifierFixed = static_cast<DIRSET_MODIFIERS>(SET | (gestureShift ? SHIFT : NONE) |
                                                                    (gestureControl ? CONTROL : NONE));
            if (changeCursor) {
                control->getCursor()->activateDrawDirCursor(false);
            }
        } else {
            if (changeCursor) {
                control->getCursor()->activateDrawDirCursor(true, this->modShift, this->modControl);
            }
        }
    } else {
        gestureShift = gestureShift == !(this->drawModifierFixed & SHIFT);
        gestureControl = gestureControl == !(this->drawModifierFixed & CONTROL);
        this->modShift = this->modShift == !gestureShift;
        this->modControl = this->modControl == !gestureControl;
    }
}

/**
 * If `el` is a Stroke with at least 2 points, returns its two "shaft" endpoints: for a plain
 * straight line, its only two points; for an arrow (single or double-ended - see
 * ArrowHandler::createShape()), its first and last point specifically, which are always the true
 * shaft start and tip regardless of however many arrowhead "wing" points lie in between. Returns
 * nullopt for anything else (not a Stroke, or fewer than 2 points).
 */
static auto getLineShaftEndpoints(const Element* el) -> std::optional<std::pair<Point, Point>> {
    const auto* stroke = dynamic_cast<const Stroke*>(el);
    if (stroke == nullptr || stroke->getPointCount() < 2) {
        return std::nullopt;
    }
    const Point* pts = stroke->getPoints();
    return std::make_pair(pts[0], pts[stroke->getPointCount() - 1]);
}

auto BaseShapeHandler::applyLineCrossingSnap(Point rawEnd) -> Point {
    this->lineCrossingGuide.reset();

    // Patch 11.10.2: gated on isSnapToObjects() here (the actual call site) rather than inside the
    // getter itself - see Settings::isCoordinateSystemAssistEnabled()'s own doc comment for why.
    if (control != nullptr && control->getSettings() != nullptr &&
        (!control->getSettings()->isSnapToObjects() ||
         !control->getSettings()->isCoordinateSystemAssistEnabled())) {
        return rawEnd;
    }

    double dx = rawEnd.x - this->startPoint.x;
    double dy = rawEnd.y - this->startPoint.y;
    double lineCrossMinLength = (control != nullptr && control->getSettings() != nullptr)
                                         ? control->getSettings()->getLineCrossMinLength()
                                         : 50.0;  // matches Settings::lineCrossMinLength's own default
    bool drawingVertical = std::abs(dx) <= LINE_CROSS_AXIS_TOLERANCE && std::abs(dy) > lineCrossMinLength;
    bool drawingHorizontal = std::abs(dy) <= LINE_CROSS_AXIS_TOLERANCE && std::abs(dx) > lineCrossMinLength;
    if (!drawingVertical && !drawingHorizontal) {
        return rawEnd;
    }

    Layer* layer = this->page->getSelectedLayer();
    if (layer == nullptr) {
        return rawEnd;
    }

    double currentLength = drawingVertical ? std::abs(dy) : std::abs(dx);
    double lineCrossTolerancePx =
            (control != nullptr && control->getSettings() != nullptr)
                    ? control->getSettings()->getLineCrossSnapTolerancePx()
                    : 6.0;  // matches Settings::alignmentSnapTolerancePx's own default, just in case
    double tolerance = lineCrossTolerancePx / this->lastZoom;

    bool found = false;
    double bestTargetLength = 0;
    double bestDistFromCurrent = 0;

    for (auto& elPtr: layer->getElements()) {
        auto shaft = getLineShaftEndpoints(elPtr.get());
        if (!shaft) {
            continue;
        }
        double odx = shaft->second.x - shaft->first.x;
        double ody = shaft->second.y - shaft->first.y;
        double targetLength = std::hypot(odx, ody);
        if (targetLength <= lineCrossMinLength) {
            continue;
        }
        bool targetIsVertical = std::abs(odx) <= LINE_CROSS_AXIS_TOLERANCE;
        bool targetIsHorizontal = std::abs(ody) <= LINE_CROSS_AXIS_TOLERANCE;

        if (drawingVertical) {
            if (!targetIsHorizontal) {
                continue;
            }
            double minX = std::min(shaft->first.x, shaft->second.x);
            double maxX = std::max(shaft->first.x, shaft->second.x);
            if (this->startPoint.x < minX || this->startPoint.x > maxX) {
                continue;
            }
            // The target must actually lie in the direction being drawn (above if drawing upward,
            // below if drawing downward) - otherwise it could never really be "crossed" by extending
            // the current line further, no matter how far it goes.
            double targetY = shaft->first.y;  // either endpoint works: nearly equal for a horizontal target
            if ((dy > 0 && targetY < this->startPoint.y) || (dy < 0 && targetY > this->startPoint.y)) {
                continue;
            }
            // The markers only appear once the line being drawn has ALREADY crossed the target's
            // height, not in anticipation of reaching it - i.e. targetY must already lie between the
            // origin and the current (raw, pre-snap) endpoint.
            if (targetY < std::min(this->startPoint.y, rawEnd.y) || targetY > std::max(this->startPoint.y, rawEnd.y)) {
                continue;
            }
        } else {
            if (!targetIsVertical) {
                continue;
            }
            double minY = std::min(shaft->first.y, shaft->second.y);
            double maxY = std::max(shaft->first.y, shaft->second.y);
            if (this->startPoint.y < minY || this->startPoint.y > maxY) {
                continue;
            }
            double targetX = shaft->first.x;
            if ((dx > 0 && targetX < this->startPoint.x) || (dx < 0 && targetX > this->startPoint.x)) {
                continue;
            }
            if (targetX < std::min(this->startPoint.x, rawEnd.x) || targetX > std::max(this->startPoint.x, rawEnd.x)) {
                continue;
            }
        }

        double distFromCurrent = std::abs(currentLength - targetLength);
        if (!found || distFromCurrent < bestDistFromCurrent) {
            found = true;
            bestDistFromCurrent = distFromCurrent;
            bestTargetLength = targetLength;
        }
    }

    if (!found || currentLength > bestTargetLength + tolerance) {
        return rawEnd;
    }

    double sign = drawingVertical ? (dy >= 0 ? 1.0 : -1.0) : (dx >= 0 ? 1.0 : -1.0);
    Point farCenter = drawingVertical ? Point(this->startPoint.x, this->startPoint.y + sign * bestTargetLength)
                                       : Point(this->startPoint.x + sign * bestTargetLength, this->startPoint.y);
    this->lineCrossingGuide = LineCrossingGuide{this->startPoint, farCenter, drawingVertical};

    if (bestDistFromCurrent < tolerance) {
        return drawingVertical ? Point(rawEnd.x, this->startPoint.y + sign * bestTargetLength)
                                : Point(this->startPoint.x + sign * bestTargetLength, rawEnd.y);
    }
    return rawEnd;
}

auto BaseShapeHandler::getShape() const -> const std::vector<Point>& { return this->shape; }

auto BaseShapeHandler::createView(xoj::view::Repaintable* parent) const -> std::unique_ptr<xoj::view::OverlayView> {
    return std::make_unique<xoj::view::ShapeToolView>(this, parent);
}

auto BaseShapeHandler::getViewPool() const
        -> const std::shared_ptr<xoj::util::DispatchPool<xoj::view::ShapeToolView>>& {
    return viewPool;
}
