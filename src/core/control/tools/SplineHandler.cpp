#include "SplineHandler.h"

#include <algorithm>  // for max, max_element
#include <cmath>      // for pow, M_PI, cos, sin
#include <cstddef>    // for size_t
#include <list>       // for list, operator!=
#include <memory>     // for allocator_traits<>...
#include <optional>   // for optional
#include <utility>    // for move

#include <gdk/gdkkeysyms.h>  // for GDK_KEY_Escape

#include "control/Control.h"                       // for Control
#include "control/layer/LayerController.h"         // for LayerController
#include "control/settings/Settings.h"             // for Settings
#include "control/tools/InputHandler.h"            // for InputHandler
#include "control/tools/SnapToGridInputHandler.h"  // for SnapToGridInputHan...
#include "control/zoom/ZoomControl.h"
#include "gui/MainWindow.h"                      // for MainWindow
#include "gui/XournalView.h"                     // for XournalView
#include "gui/XournalppCursor.h"                 // for XournalppCursor
#include "gui/inputdevices/InputEvents.h"        // for KeyEvent
#include "gui/inputdevices/PositionInputData.h"  // for PositionInputData
#include "model/Document.h"                      // for Document
#include "model/Element.h"                       // for Element
#include "model/Layer.h"                         // for Layer
#include "model/SplineSegment.h"                 // for SplineSegment
#include "model/Stroke.h"                        // for Stroke
#include "model/XojPage.h"                       // for XojPage
#include "undo/InsertUndoAction.h"               // for InsertUndoAction
#include "undo/UndoRedoHandler.h"                // for UndoRedoHandler
#include "util/Assert.h"                         // for xoj_assert
#include "util/DispatchPool.h"
#include "util/Rectangle.h"                      // for Rectangle
#include "view/overlays/SplineToolView.h"

SplineHandler::SplineHandler(Control* control, const PageRef& page):
        InputHandler(control, page),
        snappingHandler(control->getSettings()),
        viewPool(std::make_shared<xoj::util::DispatchPool<xoj::view::SplineToolView>>()) {
    snappingHandler.setPageRef(page);
    this->control->getZoomControl()->addZoomListener(this);
    this->knotsAttractionRadius = KNOTS_ATTRACTION_RADIUS_IN_PIXELS / this->control->getZoomControl()->getZoom();
}

SplineHandler::~SplineHandler() { this->control->getZoomControl()->removeZoomListener(this); }

std::unique_ptr<xoj::view::OverlayView> SplineHandler::createView(xoj::view::Repaintable* parent) const {
    return std::make_unique<xoj::view::SplineToolView>(this, parent);
}

constexpr double SHIFT_AMOUNT = 1.0;
/// Patch 10.10.2.4: this used to be a compile-time constant here (ALIGNMENT_SNAP_TOLERANCE_PX = 6.0)
/// - it is now user-configurable via Preferences instead, see
/// Settings::getSplineAlignmentSnapTolerancePx() (a separate setting from EditSelection.cpp's own
/// alignment tolerance, despite the original constant sharing the same name).
constexpr double ROTATE_AMOUNT = 5.0;
constexpr double SCALE_AMOUNT = 1.05;
constexpr double MAX_TANGENT_LENGTH = 2000.0;
constexpr double MIN_TANGENT_LENGTH = 1.0;

auto SplineHandler::onKeyPressEvent(const KeyEvent& event) -> bool {
    if (!stroke) {
        return false;
    }

    xoj_assert(!this->knots.empty() && this->knots.size() == this->tangents.size());
    Range rg = this->computeLastSegmentRepaintRange();

    switch (event.keyval) {
        case GDK_KEY_BackSpace: {
            if (this->knots.size() == 1) {
                return true;
            }
            this->deleteLastKnotWithTangent();
            xoj_assert(!this->knots.empty() && this->knots.size() == this->tangents.size());
            const Point& p = this->knots.back();
            const Point& t = this->tangents.back();
            rg.addPoint(p.x - t.x, p.y - t.y);  // Ensure the tangent vector gets its color updated
            break;
        }
        case GDK_KEY_Right: {
            this->movePoint(SHIFT_AMOUNT, 0);
            rg = rg.unite(this->computeLastSegmentRepaintRange());
            break;
        }
        case GDK_KEY_Left: {
            this->movePoint(-SHIFT_AMOUNT, 0);
            rg = rg.unite(this->computeLastSegmentRepaintRange());
            break;
        }
        case GDK_KEY_Up: {
            this->movePoint(0, -SHIFT_AMOUNT);
            rg = rg.unite(this->computeLastSegmentRepaintRange());
            break;
        }
        case GDK_KEY_Down: {
            this->movePoint(0, SHIFT_AMOUNT);
            rg = rg.unite(this->computeLastSegmentRepaintRange());
            break;
        }
        case GDK_KEY_r:
        case GDK_KEY_R: {  // r like "rotate"
            double angle = (event.keyval == GDK_KEY_R) ? -ROTATE_AMOUNT : ROTATE_AMOUNT;
            double xOld = this->tangents.back().x;
            double yOld = this->tangents.back().y;
            double xNew = cos(angle * M_PI / 180) * xOld + sin(angle * M_PI / 180) * yOld;
            double yNew = -sin(angle * M_PI / 180) * xOld + cos(angle * M_PI / 180) * yOld;
            this->modifyLastTangent(Point(xNew, yNew));
            rg = rg.unite(this->computeLastSegmentRepaintRange());
            break;
        }
        case GDK_KEY_s:
        case GDK_KEY_S: {  // s like "scale"
            double xOld = this->tangents.back().x;
            double yOld = this->tangents.back().y;
            double length = 2 * sqrt(pow(xOld, 2) + pow(yOld, 2));
            double factor = 1;
            if (event.keyval == GDK_KEY_S) {
                if (length >= MIN_TANGENT_LENGTH) {
                    factor = 1 / SCALE_AMOUNT;
                }
            } else if (length <= MAX_TANGENT_LENGTH) {
                factor = SCALE_AMOUNT;
            }
            double xNew = xOld * factor;
            double yNew = yOld * factor;
            this->modifyLastTangent(Point(xNew, yNew));
            rg = rg.unite(this->computeLastSegmentRepaintRange());
            break;
        }
        default:
            return false;
    }

    this->viewPool->dispatch(xoj::view::SplineToolView::FLAG_DIRTY_REGION, rg);
    return true;
}

bool SplineHandler::onKeyReleaseEvent(const KeyEvent& event) {
    if (event.keyval == GDK_KEY_Escape) {
        this->finalizeSpline();
        return true;
    }
    return false;
}

/**
 * "Ordinary" (green/pink) alignment guide for the spline's moving point (patch 8.9): finds the
 * closest edge or center, on a single axis, among every element on `layer` that is currently
 * visible, within `tolerance` of `value`. Mirrors the "ordinary tier" of EditSelection's own
 * alignment system (see EditSelection.cpp), but simplified for a single point rather than a moving
 * box - only three candidates per element (near edge, center, far edge), no boosted/equidistant/etc.
 * tiers. `getAxisRange` extracts an element's own [from, from+size] range on the axis being matched;
 * `getPerpFrom`/`getPerpTo` extract its range on the OTHER axis. The matched element's own
 * perpendicular range (otherPerpFrom/otherPerpTo) is returned as-is, NOT yet combined with any point
 * - the caller combines it with the FINAL, fully-resolved point once known (patch 8.9.1), since at
 * the time this search runs the other axis may not have been resolved yet.
 */
struct SplinePointAlignmentMatch {
    double offset;
    double coordinate;
    double otherPerpFrom;
    double otherPerpTo;
    bool isCenter;
};

template <typename AxisRangeFn, typename PerpFromFn, typename PerpToFn>
static auto findSplinePointAlignment(double value, double tolerance, Layer* layer,
                                      const xoj::util::Rectangle<double>& visibleRect, AxisRangeFn getAxisRange,
                                      PerpFromFn getPerpFrom, PerpToFn getPerpTo)
        -> std::optional<SplinePointAlignmentMatch> {
    std::optional<SplinePointAlignmentMatch> best;
    double bestDist = tolerance;
    for (auto& elPtr: layer->getElements()) {
        const Element* el = elPtr.get();
        double eh = el->getElementHeight();
        double ey = el->getY();
        double ew = el->getElementWidth();
        double ex = el->getX();
        if (!(ex <= visibleRect.x + visibleRect.width && visibleRect.x <= ex + ew &&
              ey <= visibleRect.y + visibleRect.height && visibleRect.y <= ey + eh)) {
            continue;
        }
        xoj::util::Rectangle<double> snapped = el->getSnappedBounds();
        auto [from, size] = getAxisRange(snapped);
        double candidates[3] = {from, from + size / 2, from + size};
        bool candidateIsCenter[3] = {false, true, false};
        for (int i = 0; i < 3; ++i) {
            double dist = std::abs(value - candidates[i]);
            if (dist < bestDist) {
                bestDist = dist;
                best = SplinePointAlignmentMatch{candidates[i] - value, candidates[i], getPerpFrom(snapped),
                                                  getPerpTo(snapped), candidateIsCenter[i]};
            }
        }
    }
    return best;
}

static auto findSplinePointAlignmentX(double x, double tolerance, Layer* layer,
                                       const xoj::util::Rectangle<double>& visibleRect)
        -> std::optional<SplinePointAlignmentMatch> {
    return findSplinePointAlignment(
            x, tolerance, layer, visibleRect,
            [](const xoj::util::Rectangle<double>& r) { return std::pair{r.x, r.width}; },
            [](const xoj::util::Rectangle<double>& r) { return r.y; },
            [](const xoj::util::Rectangle<double>& r) { return r.y + r.height; });
}

static auto findSplinePointAlignmentY(double y, double tolerance, Layer* layer,
                                       const xoj::util::Rectangle<double>& visibleRect)
        -> std::optional<SplinePointAlignmentMatch> {
    return findSplinePointAlignment(
            y, tolerance, layer, visibleRect,
            [](const xoj::util::Rectangle<double>& r) { return std::pair{r.y, r.height}; },
            [](const xoj::util::Rectangle<double>& r) { return r.x; },
            [](const xoj::util::Rectangle<double>& r) { return r.x + r.width; });
}

/// Bounding Range of a single alignment guide (patch 8.9.1), so its area can be included in the
/// repaint range whenever it appears, moves, or disappears - fixing the same kind of "ghosting" bug
/// already fixed for the blue grid markers in patch 8.4.2.
static auto splineGuideRange(const std::optional<SplineAlignmentGuide>& guide, bool isVertical) -> Range {
    if (!guide) {
        return Range();
    }
    if (isVertical) {
        return Range(guide->coordinate, guide->from, guide->coordinate, guide->to);
    }
    return Range(guide->from, guide->coordinate, guide->to, guide->coordinate);
}


auto SplineHandler::onMotionNotifyEvent(const PositionInputData& pos, double zoom) -> bool {
    if (!stroke) {
        return false;
    }

    xoj_assert(!this->knots.empty() && this->knots.size() == this->tangents.size());

    Range rg = this->computeLastSegmentRepaintRange();
    if (this->isButtonPressed) {
        this->activeGuideX.reset();
        this->activeGuideY.reset();
        if (this->inFirstKnotAttractionZone) {
            // The button was pressed within the attraction zone. Wait for unpress to confirm/deny spline finalization
            return true;
        }
        Point newTangent = Point(pos.x / zoom - this->currPoint.x, pos.y / zoom - this->currPoint.y);
        if (validMotion(newTangent, this->tangents.back())) {
            this->modifyLastTangent(newTangent);
        }
    } else {
        this->buttonDownPoint = Point(pos.x / zoom, pos.y / zoom);
        bool nowInAttractionZone =
                this->buttonDownPoint.lineLengthTo(this->knots.front()) < this->knotsAttractionRadius;
        if (nowInAttractionZone) {
            this->activeGuideX.reset();
            this->activeGuideY.reset();
            if (this->inFirstKnotAttractionZone) {
                // No need to update anything while staying in the attraction zone
                return true;
            }
        } else {
            Point snapped = snappingHandler.snap(this->buttonDownPoint, knots.back(), pos.isAltDown());

            // Ordinary (green/pink) alignment for the moving point (patch 8.9, corrected in 8.9.2):
            // on any axis where a match is found, it REPLACES the angle/distance snap computed just
            // above outright - it does not merely compete with it. Never considers the spline's own
            // knots so far, only other elements already on the page.
            //
            // Guides are only finalized (patch 8.9.1) once BOTH axes are resolved, using the FINAL
            // snapped point rather than the raw cursor position, so a guide always connects the other
            // element's anchor to the spline preview's actual anchor point, not to the mouse cursor.
            // The previous frame's guides (if any) are kept aside so their old area, along with the
            // new one, gets included in the repaint range below - fixing the same kind of "ghosting"
            // bug already fixed for the blue grid markers in patch 8.4.2.
            std::optional<SplineAlignmentGuide> oldGuideX = this->activeGuideX;
            std::optional<SplineAlignmentGuide> oldGuideY = this->activeGuideY;
            this->activeGuideX.reset();
            this->activeGuideY.reset();

            std::optional<SplinePointAlignmentMatch> matchX;
            std::optional<SplinePointAlignmentMatch> matchY;
            Layer* layer = this->page->getSelectedLayer();
            // Patch 11.10.2: gated on isSnapToObjects() here (the actual call site) rather than
            // inside Settings::isSplineSnappingEnabled() itself - see that getter's own doc comment
            // for why.
            if (layer != nullptr && control->getSettings() != nullptr &&
                control->getSettings()->isSnapToObjects() && control->getSettings()->isSplineSnappingEnabled()) {
                xoj::util::Rectangle<double>* visibleRectPtr =
                        this->control->getWindow()->getXournal()->getVisibleRect(this->control->getCurrentPageNo());
                if (visibleRectPtr != nullptr) {
                    xoj::util::Rectangle<double> visibleRect = *visibleRectPtr;
                    delete visibleRectPtr;
                    double tolerance = control->getSettings()->getSplineAlignmentSnapTolerancePx() / zoom;

                    // Ordinary (green/pink) alignment now REPLACES the angle/distance snap on any
                    // axis where a match is found (patch 8.9.2, correcting the original "closest
                    // wins" design of patch 8.9) - it no longer competes with it, it simply takes
                    // priority outright.
                    matchX = findSplinePointAlignmentX(this->buttonDownPoint.x, tolerance, layer, visibleRect);
                    matchY = findSplinePointAlignmentY(this->buttonDownPoint.y, tolerance, layer, visibleRect);
                }
            }
            if (matchX) {
                snapped.x = this->buttonDownPoint.x + matchX->offset;
            }
            if (matchY) {
                snapped.y = this->buttonDownPoint.y + matchY->offset;
            }
            // Now that `snapped` is final, build the guides so they connect to it rather than to the
            // raw cursor position.
            if (matchX) {
                this->activeGuideX = SplineAlignmentGuide{matchX->coordinate,
                                                           std::min(matchX->otherPerpFrom, snapped.y),
                                                           std::max(matchX->otherPerpTo, snapped.y),
                                                           matchX->isCenter};
            }
            if (matchY) {
                this->activeGuideY = SplineAlignmentGuide{matchY->coordinate,
                                                           std::min(matchY->otherPerpFrom, snapped.x),
                                                           std::max(matchY->otherPerpTo, snapped.x),
                                                           matchY->isCenter};
            }

            double guidePadding = std::max(1.5 / zoom, this->stroke->getWidth());
            Range guidesRg = splineGuideRange(oldGuideX, true);
            guidesRg = guidesRg.unite(splineGuideRange(oldGuideY, false));
            guidesRg = guidesRg.unite(splineGuideRange(this->activeGuideX, true));
            guidesRg = guidesRg.unite(splineGuideRange(this->activeGuideY, false));
            if (guidesRg.isValid()) {
                guidesRg.addPadding(guidePadding);
                rg = rg.unite(guidesRg);
            }

            this->currPoint = snapped;
        }
        this->inFirstKnotAttractionZone = nowInAttractionZone;
    }
    rg = rg.unite(this->computeLastSegmentRepaintRange());

    this->viewPool->dispatch(xoj::view::SplineToolView::FLAG_DIRTY_REGION, rg);
    return true;
}

void SplineHandler::onSequenceCancelEvent() {
    //  Touch screen sequence changed from normal to swipe/zoom/scroll sequence
    isButtonPressed = false;
    if (!stroke) {
        return;
    }

    if (this->knots.size() <= 1) {
        this->clearTinySpline();
    } else {
        auto rg = this->computeLastSegmentRepaintRange();
        this->deleteLastKnotWithTangent();
        this->viewPool->dispatch(xoj::view::SplineToolView::FLAG_DIRTY_REGION, rg);
    }
}

void SplineHandler::onButtonReleaseEvent(const PositionInputData& pos, double zoom) {
    this->isButtonPressed = false;
    if (this->inFirstKnotAttractionZone) {
        // The click began in the first knot's attraction zone
        // Finalize the spline if we still are in this zone, cancel the sequence otherwise
        const Point p(pos.x / zoom, pos.y / zoom);
        double dist = p.lineLengthTo(this->knots.front());
        if (dist < this->knotsAttractionRadius) {
            finalizeSpline();
        } else {
            this->inFirstKnotAttractionZone = false;
            onSequenceCancelEvent();
        }
    }
}

void SplineHandler::onButtonPressEvent(const PositionInputData& pos, double zoom) {
    this->isButtonPressed = true;

    if (!stroke) {
        // This should only happen right after the SplineHandler's creation, before any views got attached
        xoj_assert(this->viewPool->empty());

        stroke = createStroke(this->control);
        xoj_assert(this->knots.empty() && this->tangents.empty());
        this->buttonDownPoint = Point(pos.x / zoom, pos.y / zoom);
        this->currPoint = snappingHandler.snapToGrid(this->buttonDownPoint, pos.isAltDown());
        this->addKnot(this->currPoint);
    } else {
        xoj_assert(!this->knots.empty());
        this->buttonDownPoint = Point(pos.x / zoom, pos.y / zoom);
        // Patch 11.8: `this->currPoint` is NOT recomputed here anymore - it already holds the correct
        // value set by the preceding onMotionNotifyEvent() call, which (unlike snappingHandler.snap()
        // alone) also accounts for the full ordinary (green/pink) alignment guide matching. Discarding
        // that and recomputing via snappingHandler.snap() here (as before) meant a snapped moving
        // point would visibly jump back to the raw cursor position right as the segment got committed
        // - the click should always commit whatever was actually being previewed, snapped or not.
        double dist = this->buttonDownPoint.lineLengthTo(this->knots.front());
        if (dist < this->knotsAttractionRadius) {  // now the spline is closed and finalized
            this->addKnotWithTangent(this->knots.front(), this->tangents.front());
            this->inFirstKnotAttractionZone = true;
            auto rg = this->computeLastSegmentRepaintRange();
            this->viewPool->dispatch(xoj::view::SplineToolView::FLAG_DIRTY_REGION, rg);
        } else if (validMotion(currPoint, this->knots.back())) {
            this->addKnot(this->currPoint);
            auto rg = this->computeLastSegmentRepaintRange();
            this->viewPool->dispatch(xoj::view::SplineToolView::FLAG_DIRTY_REGION, rg);
        }
    }
}

void SplineHandler::onButtonDoublePressEvent(const PositionInputData&, double) { finalizeSpline(); }

void SplineHandler::movePoint(double dx, double dy) {
    // move last non dynamically changing point
    if (!this->knots.empty()) {
        this->knots.back().x += dx;
        this->knots.back().y += dy;
    }
}

void SplineHandler::clearTinySpline() {
    auto rg = this->computeLastSegmentRepaintRange();
    // Clearing the knots ensures the view will not draw anything (thus the repainting will erase everything)
    this->knots.clear();
    this->tangents.clear();
    this->stroke.reset();
    // Repaints and deletes the views
    this->viewPool->dispatchAndClear(xoj::view::SplineToolView::FINALIZATION_REQUEST, rg);
}

void SplineHandler::finalizeSpline() {
    xoj_assert(this->stroke);

    auto optData = getData();
    xoj_assert(optData);
    auto& data = optData.value();

    if (data.knots.size() < 2) {  // This is not a valid spline
        clearTinySpline();
        return;
    }

    stroke->setPointVector(linearizeSpline(data));
    stroke->freeUnusedPointItems();

    Layer* layer = page->getSelectedLayer();

    UndoRedoHandler* undo = control->getUndoRedoHandler();
    undo->addUndoAction(std::make_unique<InsertUndoAction>(page, layer, stroke.get()));

    auto ptr = stroke.get();
    Document* doc = control->getDocument();
    doc->lock();
    layer->addElement(std::move(stroke));
    doc->unlock();
    auto rg = this->computeTotalRepaintRange(data, ptr->getWidth());
    this->viewPool->dispatchAndClear(xoj::view::SplineToolView::FINALIZATION_REQUEST, rg);

    // Wait until this finishes before releasing `stroke`, so that PageView::elementChanged does not needlessly rerender
    // the stroke
    this->page->fireElementChanged(ptr);

    control->getCursor()->updateCursor();
}

void SplineHandler::zoomChanged() {
    this->knotsAttractionRadius = KNOTS_ATTRACTION_RADIUS_IN_PIXELS / this->control->getZoomControl()->getZoom();
}

void SplineHandler::addKnot(const Point& p) { addKnotWithTangent(p, Point(0, 0)); }

void SplineHandler::addKnotWithTangent(const Point& p, const Point& t) {
    this->knots.push_back(p);
    this->tangents.push_back(t);
}

void SplineHandler::modifyLastTangent(const Point& t) {
    xoj_assert(!this->tangents.empty());
    this->tangents.back() = t;
}

void SplineHandler::deleteLastKnotWithTangent() {
    xoj_assert(this->knots.size() > 1 && this->knots.size() == this->tangents.size());
    this->knots.pop_back();
    this->tangents.pop_back();
}

auto SplineHandler::computeTotalRepaintRange(const Data& data, double strokeWidth) const -> Range {
    std::vector<double> xCoords = {};
    std::vector<double> yCoords = {};
    for (auto p: data.knots) {
        xCoords.push_back(p.x);
        yCoords.push_back(p.y);
    }
    for (size_t i = 0; i < data.knots.size(); i++) {
        xCoords.push_back(data.knots[i].x + data.tangents[i].x);
        xCoords.push_back(data.knots[i].x - data.tangents[i].x);
        yCoords.push_back(data.knots[i].y + data.tangents[i].y);
        yCoords.push_back(data.knots[i].y - data.tangents[i].y);
    }
    xCoords.push_back(data.currPoint.x);
    yCoords.push_back(data.currPoint.y);

    double minX = *std::min_element(xCoords.begin(), xCoords.end());
    double maxX = *std::max_element(xCoords.begin(), xCoords.end());
    double minY = *std::min_element(yCoords.begin(), yCoords.end());
    double maxY = *std::max_element(yCoords.begin(), yCoords.end());

    Range rg(minX, minY, maxX, maxY);
    rg.addPadding(std::max(data.knotsAttractionRadius, strokeWidth));  // Circles around the knots and the spline width
    return rg;
}

Range SplineHandler::computeLastSegmentRepaintRange() const {
    xoj_assert(!this->knots.empty() && this->knots.size() == this->tangents.size());

    Range rg(this->currPoint.x, this->currPoint.y);
    const Point& p = this->knots.back();
    const Point& t = this->tangents.back();
    rg.addPoint(p.x + t.x, p.y + t.y);
    rg.addPoint(p.x - t.x, p.y - t.y);
    if (auto n = this->knots.size(); n > 1) {
        const Point& q = this->knots[n - 2];
        const Point& s = this->tangents[n - 2];
        rg.addPoint(q.x + s.x, q.y + s.y);
        rg.addPoint(q.x, q.y);  // Enough for the last segment.
    }

    // Ensure the range contains the spline (with its width) and the knots' circles
    rg.addPadding(std::max(this->knotsAttractionRadius, this->stroke->getWidth()));

    if (const Point& q = this->knots.front(); this->inFirstKnotAttractionZone) {
        // Make sure the range contains the last spline segment in case the spline is closed.
        // The last segment has a width fixed in pixels. The appropriate padding to account for this width will be added
        // on the View side.
        const double r = this->knotsAttractionRadius;
        rg = rg.unite(Range(q.x - r, q.y - r, q.x + r, q.y + r));
        const Point& s = this->tangents.front();
        rg.addPoint(q.x - s.x, q.y - s.y);
    } else if (this->stroke->getFill() != -1) {
        // If the stroke is filled, we need to update the filling as well. Changes in the filling happen in the convex
        // hull of the last segment and the first knot, so adding the first knot to the range is enough at this point.
        rg.addPoint(q.x, q.y);
    }
    return rg;
}

auto SplineHandler::getViewPool() const -> const std::shared_ptr<xoj::util::DispatchPool<xoj::view::SplineToolView>>& {
    return viewPool;
}

auto SplineHandler::getData() const -> std::optional<Data> {
    if (this->knots.empty()) {
        return std::nullopt;
    }
    return Data{this->knots,       this->tangents,   this->currPoint, this->knotsAttractionRadius,
                this->inFirstKnotAttractionZone, this->activeGuideX, this->activeGuideY};
}

auto SplineHandler::linearizeSpline(const SplineHandler::Data& data) -> std::vector<Point> {
    xoj_assert(!data.knots.empty() && data.knots.size() == data.tangents.size());

    std::vector<Point> result;

    auto itKnot1 = data.knots.begin();
    auto itKnot2 = std::next(itKnot1);
    auto itTgt1 = data.tangents.begin();
    auto itTgt2 = std::next(itTgt1);
    auto end = data.knots.end();
    for (; itKnot2 != end; ++itKnot1, ++itKnot2, ++itTgt1, ++itTgt2) {
        SplineSegment seg(*itKnot1, Point(itKnot1->x + itTgt1->x, itKnot1->y + itTgt1->y),
                          Point(itKnot2->x - itTgt2->x, itKnot2->y - itTgt2->y), *itKnot2);
        auto pts = seg.toPointSequence();
        std::move(pts.begin(), pts.end(), std::back_inserter(result));
    }
    result.emplace_back(data.knots.back());

    return result;
}
