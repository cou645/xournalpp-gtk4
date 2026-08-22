#include "EditSelection.h"

#include <algorithm>  // for min, max, stable_sort
#include <cmath>      // for abs, cos, sin, cop...
#include <cstddef>    // for size_t
#include <limits>     // for numeric_limits
#include <memory>     // for make_unique, __sha...
#include <numeric>    // for reduce
#include <string>     // for string
#include <utility>

#include <gdk/gdk.h>  // for gdk_cairo_set_sour...

#include "control/Control.h"                       // for Control
#include "control/settings/Settings.h"             // for Settings
#include "control/tools/CursorSelectionType.h"     // for CURSOR_SELECTION_NONE
#include "control/tools/SnapToGridInputHandler.h"  // for SnapToGridInputHan...
#include "control/zoom/ZoomControl.h"              // for ZoomControl
#include "gui/Layout.h"                            // for Layout
#include "gui/PageView.h"                          // for XojPageView
#include "gui/XournalView.h"                       // for XournalView
#include "gui/XournalppCursor.h"                   // for XournalppCursor
#include "model/Document.h"                        // for Document
#include "model/Element.h"                         // for Element::Index
#include "model/ElementInsertionPosition.h"
#include "model/Layer.h"                          // for Layer
#include "model/LineStyle.h"                      // for LineStyle
#include "model/BackgroundConfig.h"                // for BackgroundConfig
#include "model/PageType.h"                        // for PageType, PageTypeFormat
#include "model/Point.h"                          // for Point
#include "model/Stroke.h"                         // for Stroke
#include "model/Image.h"                          // for Image
#include "model/Text.h"                           // for Text
#include "model/TexImage.h"                       // for TexImage
#include "model/XojPage.h"                        // for XojPage
#include "undo/ArrangeUndoAction.h"               // for ArrangeUndoAction
#include "undo/InsertUndoAction.h"                // for InsertsUndoAction
#include "undo/LineRepositionUndoAction.h"        // for LineRepositionUndoAction
#include "undo/UndoRedoHandler.h"                 // for UndoRedoHandler
#include "util/Range.h"                           // for Range
#include "util/Util.h"                            // for cairo_set_dash_from_vector
#include "util/glib_casts.h"                      // for wrap_v
#include "util/i18n.h"                            // for _
#include "util/serializing/ObjectInputStream.h"   // for ObjectInputStream
#include "util/serializing/ObjectOutputStream.h"  // for ObjectOutputStream

#include "EditSelectionContents.h"  // for EditSelectionConte...

class XojFont;

using std::vector;
using xoj::util::Rectangle;

/// Smallest can scale down to, in pixels.
constexpr size_t MINPIXSIZE = 5;

/// Padding for ui buttons
constexpr int DELETE_PADDING = 20;
constexpr int ROTATE_PADDING = 8;

/// Number of times to trigger edge pan timer per second
constexpr unsigned int PAN_TIMER_RATE = 30;

/**
 * Patch 9.2: tolerance in screen pixels (independent of zoom) used ONLY by the "second pass" of
 * findAlignmentX/Y() - see the fuller comment near findAlignmentY() itself. Declared here, near the
 * top of the file, since EditSelection::mouseDown() (defined shortly below) needs it too.
 */
constexpr double ALIGNMENT_GROUP_TOLERANCE_PX = 0.5;

namespace SelectionFactory {
/// @return Bounds and SnappingBounds
static auto computeBoxes(const InsertionOrder& elts) -> std::pair<Range, Range> {
    return std::transform_reduce(
            elts.begin(), elts.end(), std::pair<Range, Range>(),
            [](auto&& p, auto&& q) {
                return std::pair<Range, Range>(p.first.unite(q.first), p.second.unite(q.second));
            },
            [](auto&& e) { return std::make_pair(Range(e.e->boundingRect()), Range(e.e->getSnappedBounds())); });
}

auto createFromFloatingElement(Control* ctrl, const PageRef& page, Layer* layer, XojPageView* view, ElementPtr eOwn)
        -> std::unique_ptr<EditSelection> {
    auto* e = eOwn.get();  // Order of parameter evaluation is unspecified, eOwn.get() must be evaluated before moving
    InsertionOrder i{1};
    i[0] = InsertionPosition{std::move(eOwn)};
    return std::make_unique<EditSelection>(ctrl, std::move(i), page, layer, view, Range(e->boundingRect()),
                                           Range(e->getSnappedBounds()));
}

auto createFromFloatingElements(Control* ctrl, const PageRef& page, Layer* layer, XojPageView* view,
                                InsertionOrder elts) -> std::pair<std::unique_ptr<EditSelection>, Range> {
    xoj_assert(std::is_sorted(elts.begin(), elts.end()));
    auto [bounds, snappingBounds] = computeBoxes(elts);
    return std::make_pair(
            std::make_unique<EditSelection>(ctrl, std::move(elts), page, layer, view, bounds, snappingBounds), bounds);
}

auto createFromElementOnActiveLayer(Control* ctrl, const PageRef& page, XojPageView* view, const Element* e,
                                    Element::Index pos) -> std::unique_ptr<EditSelection> {
    Document* doc = ctrl->getDocument();
    Layer* layer = nullptr;

    InsertionOrder i(1);
    i[0] = [&] {
        std::lock_guard lock(*doc);  // lock scope
        layer = page->getSelectedLayer();
        return layer->removeElementAt(e, pos);
    }();
    page->fireElementChanged(e);
    return std::make_unique<EditSelection>(ctrl, std::move(i), page, layer, view, Range(e->boundingRect()),
                                           Range(e->getSnappedBounds()));
}

auto createFromElementsOnActiveLayer(Control* ctrl, const PageRef& page, XojPageView* view, InsertionOrderRef elts)
        -> std::unique_ptr<EditSelection> {
    xoj_assert(std::is_sorted(elts.begin(), elts.end()));
    Document* doc = ctrl->getDocument();
    Layer* layer = nullptr;
    auto ownedElts = [&] {
        std::lock_guard lock(*doc);  // lock scope
        layer = page->getSelectedLayer();
        return layer->removeElementsAt(elts);
    }();

    auto [bounds, snappingBounds] = computeBoxes(ownedElts);
    page->fireRangeChanged(bounds);

    return std::make_unique<EditSelection>(ctrl, std::move(ownedElts), page, layer, view, bounds, snappingBounds);
}

auto addElementFromActiveLayer(Control* ctrl, EditSelection* base, const Element* e, Element::Index pos)
        -> std::unique_ptr<EditSelection> {
    Document* doc = ctrl->getDocument();
    Layer* layer = base->getSourceLayer();
    auto ownedElem = [&] {
        std::lock_guard lock(*doc);  // lock scope
        return layer->removeElementAt(e, pos);
    }();
    pos = ownedElem.pos;
    const PageRef& page = base->getSourcePage();
    page->fireElementChanged(e);

    InsertionOrder elts = base->makeMoveEffective();
    xoj_assert(!elts.empty());
    xoj_assert(std::is_sorted(elts.begin(), elts.end()));
    /**
     * To sort out the proper Element::Index of the added element *e,  we need to imagine elts were added to the layer,
     * so that the index may need to be increased.
     * Explicitly, we need to insert (e, pos + n) at position n so that the resulting vector is still sorted. Figuring
     * out the value of n requires our own binary search (std::lower_bound won't work).
     */
    auto begin = elts.begin(), first = begin, last = elts.end();
    while (first != last) {
        auto it = std::next(first, std::distance(first, last) / 2);
        if (it->pos <= pos + std::distance(begin, it)) {
            first = std::next(it);
        } else {
            last = it;
        }
    }
    ownedElem.pos += std::distance(begin, first);
    elts.insert(first, std::move(ownedElem));
    xoj_assert(std::is_sorted(elts.begin(), elts.end()));

    auto [bounds, snappingBounds] = computeBoxes(elts);

    return std::make_unique<EditSelection>(ctrl, std::move(elts), page, layer, base->getView(), bounds, snappingBounds);
}

auto addElementsFromActiveLayer(Control* ctrl, EditSelection* base, const InsertionOrderRef& newElts)
        -> std::unique_ptr<EditSelection> {
    xoj_assert(std::is_sorted(newElts.begin(), newElts.end()));
    Document* doc = ctrl->getDocument();
    Layer* layer = base->getSourceLayer();
    auto ownedElts = [&] {  // lock scope
        std::lock_guard lock(*doc);
        return layer->removeElementsAt(newElts);
    }();

    auto [bounds, snappingBounds] = computeBoxes(ownedElts);
    const PageRef& page = base->getSourcePage();
    page->fireRangeChanged(bounds);

    InsertionOrder oldElts = base->makeMoveEffective();
    xoj_assert(std::is_sorted(oldElts.begin(), oldElts.end()));
    auto [oldBounds, oldSnappingBounds] = computeBoxes(oldElts);

    InsertionOrder newSelection;
    newSelection.reserve(oldElts.size() + newElts.size());
    /**
     * To sort out the proper Element::Indices, we need to imagine oldElts were added back to the layer, so that some of
     * newElts' would see their indices increase. A simple std::merge won't do. See comment in addElementFromActiveLayer
     */
    auto oldIt = oldElts.begin(), oldEnd = oldElts.end();
    std::ptrdiff_t shift = 0;  // number of elements from oldElts that have been added to newSelection

    for (auto newIt = ownedElts.begin(), newEnd = ownedElts.end(); newIt != newEnd;) {
        if (oldIt == oldEnd) {
            xoj_assert(shift == static_cast<std::ptrdiff_t>(oldElts.size()));
            for (; newIt != newEnd; ++newIt) {
                newSelection.emplace_back(std::move(newIt->e), newIt->pos + shift);
            }
            break;
        }

        if (oldIt->pos < newIt->pos + shift) {
            newSelection.emplace_back(std::move(*oldIt));
            ++oldIt;
            ++shift;
        } else {
            newSelection.emplace_back(std::move(newIt->e), newIt->pos + shift);
            ++newIt;
        }
    }
    std::move(oldIt, oldEnd, std::back_inserter(newSelection));
    xoj_assert(newSelection.size() == oldElts.size() + newElts.size());
    xoj_assert(std::is_sorted(newSelection.begin(), newSelection.end()));
    return std::make_unique<EditSelection>(ctrl, std::move(newSelection), page, layer, base->getView(),
                                           bounds.unite(oldBounds), snappingBounds.unite(oldSnappingBounds));
}
};  // namespace SelectionFactory

static int getBtnWidth(Control* c) {
    return std::max(10, round_cast<int>(c->getZoomControl()->getZoom100Value() * Util::DPI_NORMALIZATION_FACTOR / 8));
}

EditSelection::EditSelection(Control* ctrl, InsertionOrder elts, const PageRef& page, Layer* layer, XojPageView* view,
                             const Range& bounds, const Range& snappingBounds):
        snappedBounds(snappingBounds),
        btnWidth(getBtnWidth(ctrl)),
        sourcePage(page),
        sourceLayer(layer),
        settings(ctrl->getSettings()),
        view(view),
        undo(ctrl->getUndoRedoHandler()),
        snappingHandler(ctrl->getSettings()) {
    snappingHandler.setPageRef(page);
    // make the visible bounding box large enough so that anchors do not collapse even for horizontal/vertical strokes
    const double PADDING = 12.;
    x = bounds.minX - PADDING;
    y = bounds.minY - PADDING;
    width = bounds.getWidth() + 2 * PADDING;
    height = bounds.getHeight() + 2 * PADDING;

    this->contents = std::make_unique<EditSelectionContents>(this->getRect(), this->snappedBounds, this->sourcePage,
                                                             this->sourceLayer, this->view);
    this->contents->replaceInsertionOrder(std::move(elts));

    cairo_matrix_init_identity(&this->cmatrix);
    this->view->getXournal()->getCursor()->setRotationAngle(0);
    this->view->getXournal()->getCursor()->setMirror(false);

    for (const auto& e: contents->getElementsView()) {
        this->preserveAspectRatio = this->preserveAspectRatio || e->rescaleOnlyAspectRatio();
        this->supportMirroring = this->supportMirroring && e->rescaleWithMirror();
        this->supportRotation = this->supportRotation && e->getType() == ELEMENT_STROKE;
    }
}


EditSelection::EditSelection(Control* ctrl, const PageRef& page, Layer* layer, XojPageView* view):
        snappedBounds(Rectangle<double>{}),
        btnWidth(getBtnWidth(ctrl)),
        sourcePage(page),
        sourceLayer(layer),
        settings(ctrl->getSettings()),
        view(view),
        undo(ctrl->getUndoRedoHandler()),
        snappingHandler(ctrl->getSettings()) {
    snappingHandler.setPageRef(page);
}

EditSelection::~EditSelection() {
    this->edgePanHandler.cancel();
    finalizeSelection();
}

/**
 * Patch 15.2: pixel tolerance (in document points, independent of zoom) within which the arrowhead's
 * tip snaps to the nearest point on another stroke's path. Deliberately a plain, independent
 * constant here - not shared with alignment_snap's own tolerance setting (if that separate,
 * independent patch series happens to be applied too), since this is an unrelated snapping
 * mechanism (a single point onto a stroke's path, not a bounding box edge/center onto another's).
 */
constexpr double ARROWHEAD_SNAP_TOLERANCE = 8.0;

/**
 * Returns the closest point to `p` lying on the segment [a, b] (clamped to the segment, not the
 * infinite line through it).
 */
static auto closestPointOnSegment(const Point& p, const Point& a, const Point& b) -> Point {
    double abx = b.x - a.x;
    double aby = b.y - a.y;
    double lengthSq = abx * abx + aby * aby;
    if (lengthSq < 1e-9) {
        return a;  // degenerate (zero-length) segment
    }
    double t = ((p.x - a.x) * abx + (p.y - a.y) * aby) / lengthSq;
    t = std::clamp(t, 0.0, 1.0);
    return Point(a.x + t * abx, a.y + t * aby);
}

/// Normalizes an angle, in radians, into (-pi, pi].
static auto normalizeAngle(double a) -> double {
    while (a <= -M_PI) {
        a += 2 * M_PI;
    }
    while (a > M_PI) {
        a -= 2 * M_PI;
    }
    return a;
}

/**
 * Patch 15.11: true if the given raw direction angle (atan2(dy, dx), this document's Y-down space)
 * falls within the "normal" (non-inverted) arrowhead mode's allowed half of the compass - visually:
 * from just past "left" (exclusive) through "up" to "right" (inclusive). The complementary half (used
 * when the arrowhead is in "inverted" mode, see Stroke::isArrowHeadInverted()) is everything else:
 * from just past "right" (exclusive) through "down" to "left" (inclusive). The two halves are exact
 * diametric opposites of one another, split along the horizontal ("left"-"right") axis.
 */
static auto isNormalModeAngle(double rawAngle) -> bool {
    constexpr double UP = -(M_PI / 2);
    double rel = normalizeAngle(rawAngle - UP);
    return rel > -(M_PI / 2) && rel <= (M_PI / 2);
}

void EditSelection::snapArrowHeadTip(double& dx, double& dy) {
    auto elements = this->getElementsView();
    if (elements.size() != 1) {
        return;
    }
    const auto* stroke = dynamic_cast<const Stroke*>(*elements.begin());
    if (!stroke || !stroke->hasSnappableTip() || stroke->getPointCount() < 3) {
        return;
    }

    // Patch 15.4: CORRECTIF - EditSelection's own (x, y, width, height) is a PADDED view of the
    // element's true bounds (see the constructor: a fixed 12-point margin added symmetrically on
    // every side, "so anchors do not collapse even for horizontal/vertical strokes"). Mixing this
    // padded x/y with the stroke's own unpadded getElementWidth()/Height() (patch 15.3's bug) shifted
    // the computed center away from the true visual center by roughly that padding amount. Since the
    // padding is symmetric, using this->width/height instead (which carry that exact same padding)
    // cancels it out correctly: this->x + this->width / 2 always equals the element's own true
    // center, regardless of the padding's actual value.
    Point prospectiveTip{this->x + this->width / 2 + dx, this->y + this->height / 2 + dy};

    Point best = prospectiveTip;
    Point bestSegA{};
    Point bestSegB{};
    double bestDistSq = ARROWHEAD_SNAP_TOLERANCE * ARROWHEAD_SNAP_TOLERANCE;
    bool found = false;
    for (auto& elPtr: this->sourceLayer->getElements()) {
        const Element* other = elPtr.get();
        if (other == stroke) {
            continue;
        }
        const auto* otherStroke = dynamic_cast<const Stroke*>(other);
        if (!otherStroke) {
            continue;
        }
        const auto& pts = otherStroke->getPointVector();
        for (size_t i = 0; i + 1 < pts.size(); ++i) {
            Point candidate = closestPointOnSegment(prospectiveTip, pts[i], pts[i + 1]);
            double ddx = candidate.x - prospectiveTip.x;
            double ddy = candidate.y - prospectiveTip.y;
            double distSq = ddx * ddx + ddy * ddy;
            if (distSq < bestDistSq) {
                bestDistSq = distSq;
                best = candidate;
                bestSegA = pts[i];
                bestSegB = pts[i + 1];
                found = true;
            }
        }
    }

    if (found) {
        dx += best.x - prospectiveTip.x;
        dy += best.y - prospectiveTip.y;
    }

    // Patch 15.5/15.6: keep the arrowhead's own orientation in sync with the tangent of whichever
    // segment it is (now) snapped to - see this method's own doc comment in the header for the full
    // rule.
    //
    // Patch 15.9: CORRECTIF - the invisible vector (center to tip) must always be the reference for
    // "up"/"down"/direction, which means it must be measured from the stroke's OWN CURRENT raw
    // points, not assumed to always be -pi/2 ("up"). That assumption only holds for a
    // freshly-spawned arrowhead: once a previous rotate-and-finalize cycle has baked a rotation into
    // the raw points (from an earlier drag-and-snap, or an earlier "R" press), the raw tip no longer
    // points up on its own - and this->rotation resets to 0 on every brand-new EditSelection (e.g.
    // right after a deselect then re-select), so treating it as "relative to a fixed up" produced a
    // mismatched orientation as soon as the arrowhead was re-selected. rawTipAngle below is
    // recomputed fresh every time instead, directly from the three points as they currently stand.
    constexpr double UP_ABS = -(M_PI / 2);
    constexpr double DOWN_ABS = M_PI / 2;
    bool inverted = stroke->isArrowHeadInverted();
    Point rawTip = stroke->getPoint(1);
    Point rawLegA = stroke->getPoint(0);
    Point rawLegB = stroke->getPoint(2);
    Point rawCenter{(rawLegA.x + rawLegB.x) / 2, (rawLegA.y + rawLegB.y) / 2};
    double rawTipAngle = std::atan2(rawTip.y - rawCenter.y, rawTip.x - rawCenter.x);
    if (!found) {
        this->rotation = (inverted ? DOWN_ABS : UP_ABS) - rawTipAngle;
        this->arrowHeadWasSnapped = false;
        return;
    }

    double tangentA = std::atan2(bestSegB.y - bestSegA.y, bestSegB.x - bestSegA.x);
    double tangentB = normalizeAngle(tangentA + M_PI);
    double chosen;
    if (!this->arrowHeadWasSnapped) {
        // Patch 15.11: pick whichever of the two colinear tangent directions actually points within
        // the current mode's allowed half of the compass (see isNormalModeAngle()'s own doc comment).
        // Since that allowed half and its "inverted" complement are two exact diametric halves, and
        // tangentA/tangentB are themselves always exactly 180 degrees apart, exactly one of the two is
        // ever compliant with the current mode - the other is always compliant with the opposite mode.
        // This replaces the previous "shortest rotation from up (normal) / down (inverted)" heuristic
        // (patch 15.5/15.6), which could pick a direction violating the mode's allowed half.
        bool tangentAOk = inverted ? !isNormalModeAngle(tangentA) : isNormalModeAngle(tangentA);
        chosen = tangentAOk ? tangentA : tangentB;
    } else {
        // Remains snapped: whichever of the two tangent directions is closest to the current
        // orientation, so it never suddenly flips 180 degrees while being dragged along a line.
        // Same rule regardless of inverted mode - only the initial choice above differs by mode.
        double currentOrientation = normalizeAngle(this->rotation + rawTipAngle);
        double diffA = std::abs(normalizeAngle(tangentA - currentOrientation));
        double diffB = std::abs(normalizeAngle(tangentB - currentOrientation));
        chosen = diffA <= diffB ? tangentA : tangentB;
    }
    this->rotation = chosen - rawTipAngle;
    this->arrowHeadWasSnapped = true;
}

/**
 * Patch 15.6: see this method's own doc comment in the header.
 */
auto EditSelection::toggleArrowHeadInvert() -> bool {
    auto elements = this->getElementsView();
    if (elements.size() != 1) {
        return false;
    }
    // Patch 15.7: CORRECTIF - getElementsView()'s iterator actually yields "const Element*" (despite
    // the container's own template argument saying "Element*" - the const-ness is propagated by the
    // const-qualified accessor method itself), so a direct dynamic_cast<Stroke*> doesn't compile
    // (casting away constness). The underlying Stroke is genuinely mutable here (this same object is
    // freely mutated elsewhere, e.g. in finalizeSelection()), so a const_cast on top of a const
    // dynamic_cast is safe and standard practice for this situation.
    const auto* constStroke = dynamic_cast<const Stroke*>(*elements.begin());
    auto* stroke = const_cast<Stroke*>(constStroke);
    if (!stroke || !stroke->hasSnappableTip()) {
        return false;
    }
    stroke->setArrowHeadInverted(!stroke->isArrowHeadInverted());
    this->rotation = normalizeAngle(this->rotation + M_PI);
    this->view->getXournal()->repaintSelection();
    return true;
}

/**
 * Finishes all pending changes, move the elements, scale the elements and add
 * them to new layer if any or to the old if no new layer
 */
void EditSelection::finalizeSelection() {
    XojPageView* v = getPageViewUnderCursor();
    if (v == nullptr) {  // Not on any page - move back to original page and position
        double ox = this->snappedBounds.x - this->x;
        double oy = this->snappedBounds.y - this->y;
        this->x = this->contents->getOriginalX();
        this->y = this->contents->getOriginalY();
        this->snappedBounds.x = this->x + ox;
        this->snappedBounds.y = this->y + oy;
        v = this->contents->getSourceView();

        PageRef page = v->getPage();
        Layer* layer = page->getSelectedLayer();
        // Create an Undo action to compensate - avoids Segfault/Freeze if the user presses undo after this happened
        this->contents->updateContent(this->getRect(), this->snappedBounds, this->rotation, this->preserveAspectRatio,
                                      layer, page, this->undo, CURSOR_SELECTION_MOVE);
    }


    this->view = v;

    auto insertOrder =
            this->contents->makeMoveEffective(this->getRect(), this->snappedBounds, this->preserveAspectRatio);


    auto* doc = view->getXournal()->getControl()->getDocument();
    doc->lock();

    Layer* destinationLayer = this->view->getPage()->getSelectedLayer();
    for (auto&& [e, index]: insertOrder) {
        if (index == Element::InvalidIndex) {
            // if the element didn't have a source layer (e.g, clipboard)
            destinationLayer->addElement(std::move(e));
        } else {
            destinationLayer->insertElement(std::move(e), index);
        }
    }
    doc->unlock();


    // Calculate new clip region delta due to rotation:
    double addW =
            std::abs(this->width * cos(this->rotation)) + std::abs(this->height * sin(this->rotation)) - this->width;
    double addH =
            std::abs(this->width * sin(this->rotation)) + std::abs(this->height * cos(this->rotation)) - this->height;


    this->view->rerenderRect(this->x - addW / 2.0, this->y - addH / 2.0, this->width + addW, this->height + addH);

    // This is needed if the selection not was 100% on a page
    this->view->getXournal()->repaintSelection(true);
}

auto EditSelection::makeMoveEffective() -> InsertionOrder {
    return contents->makeMoveEffective(this->getRect(), this->snappedBounds, this->preserveAspectRatio);
}


/**
 * get the X coordinate relative to the provided view (getView())
 * in document coordinates
 */
auto EditSelection::getXOnView() const -> double { return this->x; }

/**
 * get the Y coordinate relative to the provided view (getView())
 * in document coordinates
 */
auto EditSelection::getYOnView() const -> double { return this->y; }

auto EditSelection::getOriginalXOnView() -> double { return this->contents->getOriginalX(); }

auto EditSelection::getOriginalYOnView() -> double { return this->contents->getOriginalY(); }

/**
 * get the width in document coordinates (multiple with zoom)
 */
auto EditSelection::getWidth() const -> double { return this->width; }

/**
 * get the height in document coordinates (multiple with zoom)
 */
auto EditSelection::getHeight() const -> double { return this->height; }

/**
 * get the bounding rectangle in document coordinates (multiple with zoom)
 */
auto EditSelection::getRect() const -> Rectangle<double> {
    return Rectangle<double>{this->x, this->y, this->width, this->height};
}

/**
 * gets the minimal bounding box containing all elements of the selection used for e.g. grid snapping
 */
auto EditSelection::getSnappedBounds() const -> Rectangle<double> { return Rectangle<double>{this->snappedBounds}; }

/**
 * get the original bounding rectangle in document coordinates
 */
auto EditSelection::getOriginalBounds() const -> Rectangle<double> {
    return Rectangle<double>{this->contents->getOriginalBounds()};
}

/**
 * Get the rotation angle of the selection
 */
auto EditSelection::getRotation() const -> double { return this->rotation; }

/**
 * Get if the selection supports being rotated
 */
auto EditSelection::isRotationSupported() const -> bool { return this->supportRotation; }

/**
 * Get the source page (where the selection was done)
 */
auto EditSelection::getSourcePage() const -> PageRef { return this->sourcePage; }

/**
 * Get the source layer (form where the Elements come)
 */
auto EditSelection::getSourceLayer() const -> Layer* { return this->sourceLayer; }

/**
 * Sets the tool size for pen or eraser, returs an undo action
 * (or nullptr if nothing is done)
 */
auto EditSelection::setSize(ToolSize size, const double* thicknessPen, const double* thicknessHighlighter,
                            const double* thicknessEraser) -> UndoActionPtr {
    return this->contents->setSize(size, thicknessPen, thicknessHighlighter, thicknessEraser);
}

/**
 * Fills the stroke, return an undo action
 * (Or nullptr if nothing done, e.g. because there is only an image)
 */
auto EditSelection::setFill(int alphaPen, int alphaHighligther) -> UndoActionPtr {
    return this->contents->setFill(alphaPen, alphaHighligther);
}

/**
 * Set the line style of all elements, return an undo action
 * (Or nullptr if nothing done)
 */
auto EditSelection::setLineStyle(LineStyle style) -> UndoActionPtr { return this->contents->setLineStyle(style); }

/**
 * Set the color of all elements, return an undo action
 * (Or nullptr if nothing done, e.g. because there is only an image)
 */
auto EditSelection::setColor(Color color) -> UndoActionPtr { return this->contents->setColor(color); }

/**
 * Sets the font of all containing text elements, return an undo action
 * (or nullptr if there are no Text elements)
 */
auto EditSelection::setFont(const XojFont& font) -> UndoActionPtr { return this->contents->setFont(font); }

/**
 * Fills de undo item if the selection is deleted
 * the selection is cleared after
 */
void EditSelection::fillUndoItem(DeleteUndoAction* undo) { this->contents->fillUndoItem(undo); }

/**
 * Add an element to this selection
 *
 */
void EditSelection::addElement(ElementPtr eOwned, Element::Index order) {
    auto e = eOwned.get();
    this->contents->addElement(std::move(eOwned), order);
    this->preserveAspectRatio = this->preserveAspectRatio || e->rescaleOnlyAspectRatio();
    this->supportMirroring = this->supportMirroring && e->rescaleWithMirror();
    this->supportRotation = this->supportRotation && e->getType() == ELEMENT_STROKE;
}

/**
 * Returns all containing elements of this selection
 */
auto EditSelection::getElementsView() const -> xoj::util::PointerContainerView<std::vector<Element*>> {
    return this->contents->getElementsView();
}

void EditSelection::forEachElement(std::function<void(const Element*)> f) const {
    this->contents->forEachElement(std::move(f));
}

/**
 * Returns the insert order of this selection
 */
auto EditSelection::getInsertionOrder() const -> const InsertionOrder& { return this->contents->getInsertionOrder(); }

auto EditSelection::rearrangeInsertionOrder(const OrderChange change) -> UndoActionPtr {
    InsertionOrder orderOwned = this->contents->stealInsertionOrder();
    auto oldOrd = refInsertionOrder(orderOwned);
    std::string desc = _("Arrange");
    switch (change) {
        case OrderChange::BringToFront:
            for (auto& [_, i]: orderOwned) {
                i = std::numeric_limits<Element::Index>::max();
            }
            break;
        case OrderChange::BringForward:
            // Set indices of elements to range from [max(indices) + 1, max(indices) + 1 + num elements)
            if (!orderOwned.empty()) {
                Element::Index i = orderOwned.back().pos + 1;
                for (auto& [_, pos]: orderOwned) {
                    pos = i++;
                }
            }
            desc = _("Bring forward");
            break;
        case OrderChange::SendBackward:
            // Set indices of elements to range from [min(indices) - 1, min(indices) + num elements - 1)
            if (!orderOwned.empty()) {
                Element::Index i = orderOwned.front().pos;
                i = i > 0 ? i - 1 : 0;
                for (auto& [_, pos]: orderOwned) {
                    pos = i++;
                }
            }
            desc = _("Send backward");
            break;
        case OrderChange::SendToBack:
            Element::Index i = 0;
            for (auto& [_, pos]: orderOwned) {
                pos = i++;
            }
            desc = _("Send to back");
            break;
    }


    auto newOrd = refInsertionOrder(orderOwned);
    this->contents->replaceInsertionOrder(std::move(orderOwned));
    PageRef page = this->view->getPage();

    return std::make_unique<ArrangeUndoAction>(page, page->getSelectedLayer(), desc, std::move(oldOrd),
                                               std::move(newOrd));
}

/**
 * Finish the current movement
 * (should be called in the mouse-button-released event handler)
 */
// "Line reposition on release" (patch 8.6.4.5) - defined later in this file (after its
// dependencies like THIN_AXIS_THRESHOLD/rangesOverlap/BLUE_GRID_LENGTH_EPS), forward-declared here
// so EditSelection::mouseUp() below can call it.
static void applyLineRepositionOnRelease(Control* control, Layer* layer, const PageRef& page,
                                          const Element* bigLine, bool isXAxis, int zone,
                                          const std::vector<const Element*>& selfElements);

void EditSelection::mouseUp() {
    if (this->mouseDownType == CURSOR_SELECTION_DELETE) {
        this->view->getXournal()->deleteSelection();
        return;
    }


    PageRef page = this->view->getPage();
    Layer* layer = page->getSelectedLayer();
    this->rotation = snappingHandler.snapAngle(this->rotation, false);

    this->sourcePage = page;
    this->sourceLayer = layer;

    this->contents->updateContent(this->getRect(), this->snappedBounds, this->rotation, this->preserveAspectRatio,
                                  layer, page, this->undo, this->mouseDownType);

    // "Line reposition on release" (patch 8.6.4.5) - only for an actual move (not a resize/rotate),
    // and only if a boosted (blue) match was active when the drag ended; activeBoostedTarget could
    // otherwise be a stale leftover from an earlier move gesture during this same selection.
    if (this->mouseDownType == CURSOR_SELECTION_MOVE && this->activeBoostedTarget != nullptr) {
        applyLineRepositionOnRelease(this->view->getXournal()->getControl(), layer, page, this->activeBoostedTarget,
                                     this->activeBoostedIsXAxis, this->activeBoostedZone,
                                     this->getElementsView().clone());
    }

    this->mouseDownType = CURSOR_SELECTION_NONE;
    this->activeGuidesX.clear();
    this->activeGuidesY.clear();
    this->activeBlueGridMarkers.clear();
    this->activeBoostedTarget = nullptr;

    const bool wasEdgePanning = this->isEdgePanning();
    this->setEdgePan(false);
    updateMatrix();
    if (wasEdgePanning) {
        this->ensureWithinVisibleArea();
    }
}

// "Starting zone" detection (patch 8.6.4.6) - defined later in this file (after its dependencies
// like THIN_AXIS_THRESHOLD/rangesOverlap and findAlignmentX/Y themselves), forward-declared here so
// EditSelection::mouseDown() below can call it.
static int computeStartingZone(double x, double y, double width, double height, Layer* layer,
                                const std::vector<const Element*>& excluded,
                                const xoj::util::Rectangle<double>& visibleRect, double tolerance,
                                double groupTolerance, double textYCenterFraction, double crossBoostFactor,
                                double smallMarkMaxLength, bool selfIsLine, bool selfIsSingleLineText,
                                bool& outWasBoosted);

void EditSelection::mouseDown(CursorSelectionType type, double x, double y) {
    double zoom = this->view->getXournal()->getZoom();

    this->mouseDownType = type;

    // coordinates relative to top left corner of snapped bounds in coordinate system which is not modified
    this->relMousePosX = x / zoom - this->snappedBounds.x;
    this->relMousePosY = y / zoom - this->snappedBounds.y;

    // coordinates relative to top left corner of snapped bounds in coordinate system which is rotated to make bounding
    // box edges horizontal/vertical
    cairo_matrix_transform_point(&this->cmatrix, &x, &y);
    this->relMousePosRotX = x / zoom - this->snappedBounds.x;
    this->relMousePosRotY = y / zoom - this->snappedBounds.y;

    // "Blue grid" starting zone (patch 8.6.4.6): capture, once at the start of this drag, which zone
    // self was already in (Middle if not boosted at all) - see computeStartingZone(). Used later in
    // mouseMove()/paint() to shift the whole grid preview by the right amount as the zone changes.
    this->startingBoostedZone = 0;
    this->startingWasBoosted = false;
    {
        std::vector<const Element*> excludedForStart = this->getElementsView().clone();
        xoj::util::Rectangle<double>* visibleRectPtrForStart = this->view->getXournal()->getVisibleRect(this->view);
        if (visibleRectPtrForStart != nullptr) {
            xoj::util::Rectangle<double> visibleRectForStart = *visibleRectPtrForStart;
            delete visibleRectPtrForStart;
            // Patch 10.10.2: uses the same settings-backed tolerance as the rest of the alignment
            // system, so this "starting zone" computation always stays in sync with it.
            double toleranceForStart = settings->getAlignmentSnapTolerancePx() / zoom;
            double groupToleranceForStart =
                    toleranceForStart * (ALIGNMENT_GROUP_TOLERANCE_PX / settings->getAlignmentSnapTolerancePx());
            // Patch 10.10.3: true only if self is a single plain 2-point line (never an arrow) - see
            // the identical check in mouseMove() below for the full rationale.
            bool selfIsLineForStart = false;
            {
                auto selfElementsForLineCheck = this->getElementsView();
                if (selfElementsForLineCheck.size() == 1) {
                    if (const auto* selfStroke = dynamic_cast<const Stroke*>(*selfElementsForLineCheck.begin())) {
                        selfIsLineForStart =
                                selfStroke->getArrowKind() == ArrowKind::NONE && selfStroke->getPointCount() == 2;
                    }
                }
            }
            // Patch 11.6: true only if self is a single Text element whose content has no line break
            // - see the identical check in mouseMove() below for the full rationale.
            bool selfIsSingleLineTextForStart = false;
            {
                auto selfElementsForTextCheck = this->getElementsView();
                if (selfElementsForTextCheck.size() == 1) {
                    if (const auto* selfText = dynamic_cast<const Text*>(*selfElementsForTextCheck.begin())) {
                        selfIsSingleLineTextForStart = selfText->getText().find('\n') == std::string::npos;
                    }
                }
            }
            this->startingBoostedZone =
                    computeStartingZone(this->snappedBounds.x, this->snappedBounds.y, this->snappedBounds.width,
                                         this->snappedBounds.height, this->sourceLayer, excludedForStart,
                                         visibleRectForStart, toleranceForStart, groupToleranceForStart,
                                         settings->getTextYCenterFraction(),
                                         settings->getPerpendicularCrossBoostFactor(),
                                         settings->getSmallMarkMaxLength(), selfIsLineForStart,
                                         selfIsSingleLineTextForStart, this->startingWasBoosted);
        }
    }
}

/**
 * Smart alignment guides (sub-patch 1: silent snap, no visual guide line yet).
 *
 * Tolerance in screen pixels (independent of zoom) within which a candidate edge/center of the
 * moving selection's bounding box is considered "aligned" with a candidate edge/center of another
 * element on the same layer.
 *
 * Patch 10.10.2: this used to be a compile-time constant here (ALIGNMENT_SNAP_TOLERANCE_PX = 6.0) -
 * it is now user-configurable via Preferences instead, see Settings::getAlignmentSnapTolerancePx().
 */

/**
 * Patch 9.2: tolerance in screen pixels (independent of zoom) used ONLY by the "second pass" of
 * findAlignmentX/Y() - the pass that, once the winning offset from the first pass is known, looks
 * for every OTHER element whose own candidate also lands within tolerance of that final position, so
 * their guides can all be shown together (revealing a whole group of coinciding anchors, not just
 * the one that won the first pass). Deliberately much stricter than the base alignment tolerance
 * (Settings::getAlignmentSnapTolerancePx(), which governs the first pass, i.e. whether the snap
 * triggers at all): two elements whose anchors merely happen to be a few pixels apart should not
 * both draw a guide and give the false impression that they are aligned with each other. Declared
 * near the top of the file (see ALIGNMENT_GROUP_TOLERANCE_PX above) since EditSelection::mouseDown()
 * needs it too, and that method is defined before this point in the file.
 */

/**
 * Result of a successful alignment match: `offset` is the amount to shift the moving object's
 * coordinate to align exactly; `coordinate` is the aligned value itself (for drawing the guide
 * line); `extentFrom`/`extentTo` delimit, on the perpendicular axis, the segment spanning both the
 * moving object and the matched object, so the drawn guide line visually connects the two.
 * `isCenter` is true if either of the two matched candidates was a center point (rather than an
 * edge); `isBoosted` is true for the special "small stroke crossing a big perpendicular stroke,
 * center-to-center" case (see isSmallCrossingBigPerpendicular()), drawn in a distinct color.
 * `equidistantGaps`/`equidistantPlacement` are only set for an equidistant ("equal spacing") match
 * (see findEquidistantX/Y()): each pair in `equidistantGaps` is a (from, to) span, in primary-axis
 * document coordinates, of one gap in the chain to be drawn as a double-headed arrow; all of them
 * are drawn at the same `equidistantPlacement` coordinate on the perpendicular axis. Empty/0 (their
 * default) for every other kind of match, which just draws the plain coordinate/extentFrom/extentTo
 * line instead - see paint().
 */
struct AlignmentMatch {
    double offset;
    double coordinate;
    double extentFrom;
    double extentTo;
    bool isCenter;
    bool isBoosted;
    /// For the "table center" feature (see findTableCenterX/Y()): true when a Text/TexImage/Image is
    /// centered between two same-length parallel lines, drawn in yellow with top priority on its axis.
    bool isTableCenter = false;
    /// For a boosted (blue) match only: the "big line" element that was matched, needed by the
    /// "blue grid" feature (see computeBlueGrid()) to search for other small crossing lines on it.
    const Element* boostedTarget = nullptr;
    bool selfIsCenter = false;
    bool otherIsCenter = false;
    bool selfOnFromSide = true;
    std::vector<std::pair<double, double>> equidistantGaps;
    double equidistantPlacement = 0;
    bool isPageCenter = false;
    bool hasPageMargin = false;
    double pageMarginX = 0;
    /// Patch 11.5: see AlignmentGuide::isBoostedButFree in EditSelection.h for the full explanation -
    /// copied through to it via the AlignmentGuide construction below.
    bool isBoostedButFree = false;
};

/// Result of a full search on one axis: the offset that was chosen, plus every guide line
/// (AlignmentGuide) consistent with that same offset - there can be more than one when several
/// anchor points happen to agree at once (see findAlignmentX/Y()).
struct AlignmentSearchResult {
    double offset;
    std::vector<AlignmentMatch> guides;
};

/// A single candidate coordinate for alignment, tagged with whether it is a center point.
struct AlignmentCandidate {
    double value;
    bool isCenter;
};

/**
 * Below this size (in document points), a box is considered to have no meaningful "thickness axis"
 * of its own (e.g. a horizontal or vertical straight line) - see buildCandidates().
 */
constexpr double THIN_AXIS_THRESHOLD = 3.0;

/**
 * When a small line-like element is moved across a much bigger perpendicular line-like element
 * (e.g. a short axis tick dragged onto a long axis line), a center-to-center match between the two
 * gets an extended tolerance (this factor), takes exclusive priority over any other match on that
 * axis (only the blue guide is shown, even if other alignments would also be in tolerance), and is
 * drawn in a distinct color, since that is a very deliberate, common alignment (e.g. centering a
 * graduation mark on an axis).
 *
 * Patch 10.10.2.6: this used to be a compile-time constant here (PERPENDICULAR_CROSS_BOOST_FACTOR =
 * 4.0) - it is now user-configurable via Preferences instead, see
 * Settings::getPerpendicularCrossBoostFactor(). Only findAlignmentX/Y() use it as a parameter (free
 * functions without direct access to `settings`) - EditSelection::mouseMove() itself calls the
 * getter directly.
 */
/// Tolerance factor for snapping a small line to one of the big line's own two endpoints (patch
/// 8.6.5) - deliberately much smaller than the perpendicular cross boost factor, since this snap is
/// a precise "line up exactly with the end" gesture rather than the generous perpendicular-cross
/// boost.
///
/// Patch 10.10.2.7: this used to be a compile-time constant here (LINE_END_ANCHOR_TOLERANCE_FACTOR =
/// 0.9) - it is now user-configurable via Preferences instead, see
/// Settings::getLineEndAnchorToleranceFactor(). Used directly in EditSelection::mouseMove() (a
/// member method with direct access to `settings`), no parameter threading needed.

/**
 * The "small stroke crossing a big perpendicular stroke" boost only applies if the small stroke's
 * own length (its extent along its own axis, e.g. a vertical tick's height) is at most this many
 * document points - the same unit used for arrow-key nudging.
 *
 * Patch 10.10.2.9: this used to be a compile-time constant here (PERPENDICULAR_CROSS_MAX_SELF_LENGTH
 * = 15.0) - it was briefly user-configurable via its own Preferences entry.
 *
 * Patch 10.10.3: that separate setting was merged into Settings::getSmallMarkMaxLength() instead
 * (passed in here under the still-generic `maxSelfLength` parameter name) - see isSmallMark()'s own
 * comment for the reasoning. Only ever called with this value for a plain line's own length; never
 * for anything else.
 */

/**
 * Fraction (0 to 1, from the top) of a Text element's height used as its horizontal-alignment (Y)
 * anchor, instead of the true geometric center (0.5). Text bounding boxes include descender space
 * below the baseline, which pulls the geometric center lower than where a horizontal alignment
 * "feels" visually centered on the text - this constant lets that be tuned independently of
 * everything else. Deliberately left at an easily-noticeable default; tune to taste.
 *
 * Patch 10.10.2.2: this used to be a compile-time constant here (TEXT_Y_CENTER_FRACTION = 0.6) - it
 * is now user-configurable via Preferences instead, see Settings::getTextYCenterFraction(). Only
 * findAlignmentY() uses it (passed in as a parameter, since it's a free function without direct
 * access to `settings`) - findAlignmentX() has no equivalent, horizontal centering always uses the
 * true geometric 0.5.
 */

/**
 * Below this length (in document points, measured as the larger of an element's own width/height),
 * an element is considered a "small mark" for anchor purposes - see buildCandidates()'s
 * `forceCenterOnly` parameter. Distinct from THIN_AXIS_THRESHOLD (which only concerns a single axis
 * relative to a long line) - this instead looks at the object as a whole, so a small tick or cross
 * mark always gets a single center anchor on *both* axes, regardless of how it happens to be
 * proportioned.
 *
 * Patch 10.10.2.8: this used to be a compile-time constant here (SMALL_MARK_MAX_LENGTH = 15.0) - it
 * is now user-configurable via Preferences instead, see Settings::getSmallMarkMaxLength(). Passed
 * into isSmallMark() as a parameter, since it is a free function without direct access to `settings`.
 *
 * Patch 10.10.3: for a plain 2-point line (ArrowKind::NONE - never an arrow), this configurable
 * value is ALSO the same one used by isSmallCrossingBigPerpendicular() to gate the "boosted" tier -
 * merging what used to be a separate PERPENDICULAR_CROSS_MAX_SELF_LENGTH setting (patch 10.10.2.9),
 * since for a line, "small enough to force center-only" and "short enough to be a graduation mark"
 * were judged the same question. For anything that is NOT a plain line (any other shape, or an
 * arrow), the user-configurable value is ignored entirely and a fixed, non-configurable 15.0 is used
 * instead - see FIXED_NON_LINE_SMALL_MARK_MAX_LENGTH below.
 */

/// Patch 10.10.3: fixed fallback used by isSmallMark() for anything that is not a plain 2-point line
/// (arrows included) - intentionally NOT user-configurable, since the "small mark" question for a
/// non-line shape (a cross, a dot, an arrow...) was judged not worth exposing on its own.
constexpr double FIXED_NON_LINE_SMALL_MARK_MAX_LENGTH = 15.0;

/// True if an element whose own bounding box is `width` x `height` counts as a "small mark". `isLine`
/// (true only for a plain 2-point stroke, ArrowKind::NONE) selects whether the user-configurable
/// `smallMarkMaxLength` applies, or the fixed FIXED_NON_LINE_SMALL_MARK_MAX_LENGTH instead - see the
/// comment above.
static auto isSmallMark(double width, double height, bool isLine, double smallMarkMaxLength) -> bool {
    double effectiveMaxLength = isLine ? smallMarkMaxLength : FIXED_NON_LINE_SMALL_MARK_MAX_LENGTH;
    return std::max(width, height) < effectiveMaxLength;
}

/**
 * True if `stroke` matches the exact point pattern produced by Control::insertCross() (see
 * createFloatingMark()/insertCross() in Control.cpp): exactly 5 points forming two perpendicular
 * diagonals of equal arm length, crossing at the middle point of the list. There is no persisted
 * "this is a cross" flag in the data model (unlike ArrowKind for arrows), so this is a geometric
 * deduction, same spirit as the arrow-shaft detection used elsewhere in this file before ArrowKind
 * existed. A false positive would require another stroke to coincidentally match this exact
 * geometry, which is vanishingly unlikely for anything not created by insertCross() itself.
 */
static auto isCrossShape(const Stroke* stroke) -> bool {
    if (stroke == nullptr || stroke->getPointCount() != 5) {
        return false;
    }
    const Point* p = stroke->getPoints();
    constexpr double EPS = 0.01;
    Point mid1((p[0].x + p[1].x) / 2, (p[0].y + p[1].y) / 2);
    Point mid2((p[3].x + p[4].x) / 2, (p[3].y + p[4].y) / 2);
    if (std::abs(mid1.x - p[2].x) > EPS || std::abs(mid1.y - p[2].y) > EPS) {
        return false;
    }
    if (std::abs(mid2.x - p[2].x) > EPS || std::abs(mid2.y - p[2].y) > EPS) {
        return false;
    }
    double d1x = p[1].x - p[0].x;
    double d1y = p[1].y - p[0].y;
    double d2x = p[4].x - p[3].x;
    double d2y = p[4].y - p[3].y;
    if (std::abs(d1x * d2x + d1y * d2y) > EPS) {
        return false;  // the two diagonals must be perpendicular
    }
    double len0 = std::hypot(p[0].x - p[2].x, p[0].y - p[2].y);
    double len1 = std::hypot(p[1].x - p[2].x, p[1].y - p[2].y);
    double len3 = std::hypot(p[3].x - p[2].x, p[3].y - p[2].y);
    double len4 = std::hypot(p[4].x - p[2].x, p[4].y - p[2].y);
    double avg = (len0 + len1 + len3 + len4) / 4;
    if (avg < EPS) {
        return false;
    }
    for (double l: {len0, len1, len3, len4}) {
        if (std::abs(l - avg) > EPS) {
            return false;
        }
    }
    return true;
}

/**
 * Builds the 1 or 3 alignment candidates for a box spanning [from, from + size] on one axis.
 * `forceCenterOnly` (set by the caller for a "small mark" or a cross - see SMALL_MARK_MAX_LENGTH and
 * isCrossShape()) always collapses to the single center candidate, tagged as a genuine center match
 * (green). Otherwise, if the box is merely "thin" on this one axis (size <= THIN_AXIS_THRESHOLD,
 * e.g. the thickness of an otherwise-long horizontal or vertical line), the single candidate is
 * still returned, but tagged as an edge match (pink) instead: there was no real edge-vs-center choice
 * on a thin axis, so a guide line running parallel to the line it came from shouldn't imply a
 * deliberate centering the way a true 3-way choice does. Otherwise, offers the normal 3 candidates.
 * `centerFraction` (0 to 1) chooses where the center candidate sits within the box, in every branch
 * (e.g. TEXT_Y_CENTER_FRACTION only has any effect because of this).
 */
static auto buildCandidates(double from, double size, double centerFraction = 0.5, bool forceCenterOnly = false)
        -> std::vector<AlignmentCandidate> {
    if (forceCenterOnly) {
        return {{from + size * centerFraction, true}};
    }
    if (size <= THIN_AXIS_THRESHOLD) {
        return {{from + size * centerFraction, false}};
    }
    return {{from, false}, {from + size * centerFraction, true}, {from + size, false}};
}

/// True if the two given [x, x+w] x [y, y+h] boxes intersect at all.
static auto boxesIntersect(double x1, double y1, double w1, double h1, double x2, double y2, double w2, double h2)
        -> bool {
    return x1 <= x2 + w2 && x2 <= x1 + w1 && y1 <= y2 + h2 && y2 <= y1 + h1;
}

/// True if the two given ranges [a1, a2] and [b1, b2] overlap at all.
static auto rangesOverlap(double a1, double a2, double b1, double b2) -> bool { return a1 <= b2 && b1 <= a2; }

/**
 * Which axis a "perpendicular cross" check is being performed for - see
 * isSmallCrossingBigPerpendicular(). A vertical self ticked onto a horizontal other only makes
 * sense as a Y-axis match (aligning the tick's own vertical center to the long line's flat
 * position); a horizontal self ticked onto a vertical other only makes sense as an X-axis match.
 * The opposite pairing for a given axis (e.g. a horizontal self matched to a vertical other on the
 * Y axis) would mean "snap this small stroke to the middle of the big one's own length" - not a
 * meaningful crossing, and specifically the behavior this axis restriction excludes.
 */
enum class CrossAxis { X, Y };

/**
 * True if `self` (width x height) and `other` (width x height) form a meaningful "small stroke
 * crossing a big perpendicular stroke" relationship *for the given axis* (see CrossAxis): one is
 * "thin" per THIN_AXIS_THRESHOLD on one axis while the other is thin on the *perpendicular* axis,
 * `self` is shorter, along its own length, than `other` is along its own length, and `self`'s own
 * length is at most PERPENDICULAR_CROSS_MAX_SELF_LENGTH - i.e. a short axis tick being placed onto a
 * long axis line. Only ONE of the two possible orientations is valid per axis (see CrossAxis docs),
 * so a given (self, other) pair can be eligible on at most one axis at a time - never both at once.
 * Does NOT check whether they actually currently overlap in position - see rangesOverlap(), checked
 * separately by the caller, which has the position information.
 */
static auto isSmallCrossingBigPerpendicular(double selfWidth, double selfHeight, double otherWidth,
                                             double otherHeight, CrossAxis axis, double maxSelfLength) -> bool {
    bool selfVertical = selfWidth <= THIN_AXIS_THRESHOLD && selfHeight > THIN_AXIS_THRESHOLD;
    bool selfHorizontal = selfHeight <= THIN_AXIS_THRESHOLD && selfWidth > THIN_AXIS_THRESHOLD;
    bool otherVertical = otherWidth <= THIN_AXIS_THRESHOLD && otherHeight > THIN_AXIS_THRESHOLD;
    bool otherHorizontal = otherHeight <= THIN_AXIS_THRESHOLD && otherWidth > THIN_AXIS_THRESHOLD;

    if (axis == CrossAxis::Y) {
        return selfVertical && otherHorizontal && selfHeight < otherWidth && selfHeight <= maxSelfLength;
    }
    return selfHorizontal && otherVertical && selfWidth < otherHeight && selfWidth <= maxSelfLength;
}

/**
 * Vertical (for a horizontal chain) or horizontal (for a vertical chain) offset, in document
 * points, between the row/column of objects being equally spaced and the double-arrow chain drawn
 * to illustrate it - see findEquidistantX/Y() and paint(). The chain is drawn on the "outside" of
 * the objects (below a horizontal row, to the right of a vertical column).
 */
constexpr double EQUIDISTANT_ARROW_MARGIN = 10.0;

/**
 * Equidistant ("equal spacing") snapping: if the moving box, placed at x (width wide), would end up
 * adjacent to one of two other elements B and C on `layer`, at exactly the same gap that already
 * separates B and C from each other, returns the match (offset to apply, and a guide spanning from
 * the moving box to the far element). Covers extending an existing rhythm at either end (self-B-C or
 * B-C-self); does not cover inserting self *between* B and C by bisecting their gap. B and C are only
 * considered together if a single horizontal line could pass through the moving box and both of them
 * (their Y-extents, together with [yTop, yBottom], must have a common intersection) - same
 * "overlap on the perpendicular axis" rule used elsewhere, not requiring perfect alignment.
 * Always renders pink (this is not an edge/center anchor match, just reused for visual consistency).
 */
static auto findEquidistantX(double x, double width, double yTop, double yBottom, double tolerance, Layer* layer,
                              const std::vector<const Element*>& excluded,
                              const xoj::util::Rectangle<double>& visibleRect) -> std::optional<AlignmentMatch> {
    std::vector<const Element*> candidates;
    for (auto& elPtr: layer->getElements()) {
        const Element* el = elPtr.get();
        if (std::find(excluded.begin(), excluded.end(), el) != excluded.end()) {
            continue;
        }
        double ew = el->getElementWidth();
        double ex = el->getX();
        double eh = el->getElementHeight();
        double ey = el->getY();
        if (!boxesIntersect(ex, ey, ew, eh, visibleRect.x, visibleRect.y, visibleRect.width, visibleRect.height)) {
            continue;
        }
        candidates.push_back(el);
    }

    std::optional<AlignmentMatch> best;
    double bestDist = tolerance;

    for (const Element* b: candidates) {
        for (const Element* c: candidates) {
            if (b == c) {
                continue;
            }
            xoj::util::Rectangle<double> bb = b->getSnappedBounds();
            xoj::util::Rectangle<double> cb = c->getSnappedBounds();
            if (bb.x + bb.width > cb.x) {
                continue;  // only consider b strictly to the left of c (each pair handled once)
            }
            double gap = cb.x - (bb.x + bb.width);
            if (gap <= 0) {
                continue;
            }
            double maxStart = std::max({yTop, bb.y, cb.y});
            double minEnd = std::min({yBottom, bb.y + bb.height, cb.y + cb.height});
            if (maxStart > minEnd) {
                continue;
            }

            // self extends the row on the left: self, b, c
            double unionFrom = std::min({yTop, bb.y, cb.y});
            double unionTo = std::max({yBottom, bb.y + bb.height, cb.y + cb.height});
            double placement = std::max({yBottom, bb.y + bb.height, cb.y + cb.height}) + EQUIDISTANT_ARROW_MARGIN;
            double targetLeft = bb.x - gap - width;
            double distLeft = std::abs(targetLeft - x);
            if (distLeft < bestDist) {
                bestDist = distLeft;
                best = AlignmentMatch{targetLeft - x, targetLeft, unionFrom, unionTo, false, false};
                best->equidistantGaps = {{targetLeft + width, bb.x}, {bb.x + bb.width, cb.x}};
                best->equidistantPlacement = placement;
            }
            // self extends the row on the right: b, c, self
            double targetRight = cb.x + cb.width + gap;
            double distRight = std::abs(targetRight - x);
            if (distRight < bestDist) {
                bestDist = distRight;
                best = AlignmentMatch{targetRight - x, targetRight, unionFrom, unionTo, false, false};
                best->equidistantGaps = {{bb.x + bb.width, cb.x}, {cb.x + cb.width, targetRight}};
                best->equidistantPlacement = placement;
            }
        }
    }
    return best;
}

/// Same as findEquidistantX(), but along the vertical axis (stacking a row top-to-bottom).
static auto findEquidistantY(double y, double height, double xLeft, double xRight, double tolerance, Layer* layer,
                              const std::vector<const Element*>& excluded,
                              const xoj::util::Rectangle<double>& visibleRect) -> std::optional<AlignmentMatch> {
    std::vector<const Element*> candidates;
    for (auto& elPtr: layer->getElements()) {
        const Element* el = elPtr.get();
        if (std::find(excluded.begin(), excluded.end(), el) != excluded.end()) {
            continue;
        }
        double ew = el->getElementWidth();
        double ex = el->getX();
        double eh = el->getElementHeight();
        double ey = el->getY();
        if (!boxesIntersect(ex, ey, ew, eh, visibleRect.x, visibleRect.y, visibleRect.width, visibleRect.height)) {
            continue;
        }
        candidates.push_back(el);
    }

    std::optional<AlignmentMatch> best;
    double bestDist = tolerance;

    for (const Element* b: candidates) {
        for (const Element* c: candidates) {
            if (b == c) {
                continue;
            }
            xoj::util::Rectangle<double> bb = b->getSnappedBounds();
            xoj::util::Rectangle<double> cb = c->getSnappedBounds();
            if (bb.y + bb.height > cb.y) {
                continue;
            }
            double gap = cb.y - (bb.y + bb.height);
            if (gap <= 0) {
                continue;
            }
            double maxStart = std::max({xLeft, bb.x, cb.x});
            double minEnd = std::min({xRight, bb.x + bb.width, cb.x + cb.width});
            if (maxStart > minEnd) {
                continue;
            }

            double unionFrom = std::min({xLeft, bb.x, cb.x});
            double unionTo = std::max({xRight, bb.x + bb.width, cb.x + cb.width});
            double placement = std::max({xRight, bb.x + bb.width, cb.x + cb.width}) + EQUIDISTANT_ARROW_MARGIN;
            double targetTop = bb.y - gap - height;
            double distTop = std::abs(targetTop - y);
            if (distTop < bestDist) {
                bestDist = distTop;
                best = AlignmentMatch{targetTop - y, targetTop, unionFrom, unionTo, false, false};
                best->equidistantGaps = {{targetTop + height, bb.y}, {bb.y + bb.height, cb.y}};
                best->equidistantPlacement = placement;
            }
            double targetBottom = cb.y + cb.height + gap;
            double distBottom = std::abs(targetBottom - y);
            if (distBottom < bestDist) {
                bestDist = distBottom;
                best = AlignmentMatch{targetBottom - y, targetBottom, unionFrom, unionTo, false, false};
                best->equidistantGaps = {{bb.y + bb.height, cb.y}, {cb.y + cb.height, targetBottom}};
                best->equidistantPlacement = placement;
            }
        }
    }
    return best;
}

/**
 * Searches for alignment matches of the moving box's y-candidates (see buildCandidates()) against
 * every other element on `layer` (elements in `excluded` are always skipped, i.e. the elements
 * currently being moved; elements whose *visual* bounding box doesn't currently intersect
 * `visibleRect` are ignored, i.e. scrolled out of view).
 *
 * First looks for a "boosted" perpendicular-cross center match (see isSmallCrossingBigPerpendicular());
 * if one is found, it is returned alone (a single blue guide), ignoring every
 * other possible match on this axis entirely.
 *
 * Otherwise, finds the single closest ordinary match (center or edge, computed from each element's
 * *snapped* bounds - Element::getSnappedBounds() - rather than its visual bounds, so a selected
 * element's own candidates line up exactly with an identical, unselected element's; a Text element's
 * center candidate uses TEXT_Y_CENTER_FRACTION instead of the true geometric center). Once that
 * match's offset is known, a second pass collects every other match - possibly against different
 * elements too - that the *same* offset would also satisfy, so e.g. two identically-sized objects
 * whose top, center and bottom all align at once are all drawn, not just one of them.
 *
 * xLeft/xRight are the moving box's horizontal extent, used both for the crossing/overlap check and
 * to compute each guide line's span (perpendicular axis).
 */
/**
 * Below this gap (in document points) between the moving object's own extent and the matched
 * element's own extent (on the perpendicular axis), the guide line still spans their full union, as
 * before - the objects are close enough (or overlapping) that trimming wouldn't help. Above it, the
 * line is trimmed to just the empty gap between their two nearest edges, so it no longer runs on top
 * of either object's body (most noticeable when aligning two objects that are long on the
 * perpendicular axis, e.g. two perpendicular lines).
 */
constexpr double GUIDE_TRIM_MIN_GAP = 5.0;

/**
 * Computes the [from, to] span (perpendicular axis) for a guide line connecting an object spanning
 * [selfLo, selfHi] to another spanning [otherLo, otherHi]. If the two don't overlap and the gap
 * between their nearest edges exceeds GUIDE_TRIM_MIN_GAP, the line is trimmed to exactly that gap
 * (the empty space between them). Otherwise (overlapping, or too close to bother trimming), the
 * line spans their full union, as it always did before this trimming was added.
 */
static void computeGuideExtent(double selfLo, double selfHi, double otherLo, double otherHi, double& outFrom,
                                double& outTo) {
    if (selfHi <= otherLo && otherLo - selfHi > GUIDE_TRIM_MIN_GAP) {
        outFrom = selfHi;
        outTo = otherLo;
        return;
    }
    if (otherHi <= selfLo && selfLo - otherHi > GUIDE_TRIM_MIN_GAP) {
        outFrom = otherHi;
        outTo = selfLo;
        return;
    }
    outFrom = std::min(selfLo, otherLo);
    outTo = std::max(selfHi, otherHi);
}

/**
 * Result of computePageCenterX(): `centerX` is the horizontal center to snap to; `marginX`, if set,
 * is the position of the page's own vertical margin line (only for a Lined background), drawn as an
 * extra guide alongside the center line - see paint().
 */
struct PageCenterInfo {
    double centerX;
    std::optional<double> marginX;
};

/**
 * Computes where "horizontally centered on the page" means for `page`. For a plain page, this is
 * simply half the page width. For a Lined background (ruled paper with a vertical margin line -
 * see LinedBackgroundView), the margin splits the page into a usable area on one side and a margin
 * strip on the other; centering is done within that usable area instead of the full page width, and
 * the margin's own position is also returned, matching the same "margin < 0 means the line goes on
 * the right" convention as LinedBackgroundView itself.
 */
static auto computePageCenterX(const XojPage* page) -> PageCenterInfo {
    double pageWidth = page->getWidth();
    PageType bg = page->getBackgroundType();
    if (bg.format == PageTypeFormat::Lined) {
        BackgroundConfig config(bg.config);
        double margin = 72.0;  // matches LinedBackgroundView's own default
        config.loadValue(background_config_strings::CFG_MARGIN, margin);
        bool marginOnRight = margin < 0;
        if (marginOnRight) {
            margin += pageWidth;
        }
        double centerX = marginOnRight ? margin / 2.0 : (margin + pageWidth) / 2.0;
        return {centerX, margin};
    }
    return {pageWidth / 2.0, std::nullopt};
}

/**
 * Result of computeBlueGridX/Y(): if `forceOffset` is set, the moving object's position along the
 * sliding axis MUST snap to it (there are 2+ equally-spaced same-size crossing lines already on the
 * big line - a real grid). Otherwise (exactly one same-size crossing line found), `forceOffset` is
 * unset and the result is purely indicative: self can keep moving freely along the sliding axis.
 * `markerPositions` are the sliding-axis coordinates of every marker to draw (one short segment each,
 * parallel to self); `perpendicular` is the coordinate shared by all of them (the axis already fixed
 * by the boosted match); `markerHalfLength` is half of self's own length.
 */
struct BlueGridResult {
    std::optional<double> forceOffset;
    std::vector<double> markerPositions;
    double perpendicular;
    double markerHalfLength;
};

/**
 * Below this (document points), two positions are considered "exactly" the same length/spacing for
 * the "blue grid" feature - a tiny epsilon for floating-point safety, not a real user-facing
 * tolerance (which is deliberately zero for the grid-spacing check, per design).
 */
constexpr double BLUE_GRID_LENGTH_EPS = 0.5;

/**
 * Minimum allowed distance (in document points) between the moving object and the one fixed
 * same-size line found in the "blue grid" Case A (see computeBlueGridX/Y()). Trying to bring them
 * closer than this freezes the moving object at exactly this distance (on whichever side it
 * currently approaches from), until the cursor's raw position would put it further than this same
 * distance on the *other* side, at which point it jumps straight to the cursor's actual position and
 * resumes following it normally.
 */
constexpr double BLUE_GRID_MIN_SPACING = 5.0;

/**
 * If `bigLine` (already the target of an active boosted/blue match on the Y axis, i.e. `bigLine` is
 * horizontal and self is a small vertical line/arrow centered on it) has exactly one *other* small
 * vertical line/arrow of the same length as `selfLength` also crossing it, returns markers
 * extending the self-to-that-line spacing beyond self, in the direction away from it, all the way to
 * the end of `bigLine`'s shaft - purely indicative, `forceOffset` unset. If it has two or more such
 * lines, and they are spaced by exact multiples (including 1x) of their smallest mutual gap (strictly,
 * no tolerance), returns markers for the entire grid in both directions across the whole shaft, and
 * forces self to the grid position closest to `selfPos`. Otherwise (2+ found but not a valid regular
 * grid) returns nullopt - no markers, no forced offset. `selfPos` is self's current raw (pre-snap)
 * center position along X.
 */
static auto computeBlueGridX(const Element* bigLine, double selfPos, double selfLength, Layer* layer,
                              const std::vector<const Element*>& excluded) -> std::optional<BlueGridResult> {
    xoj::util::Rectangle<double> bigShaft = bigLine->getSnappedBounds();
    double shaftLo = bigShaft.x;
    double shaftHi = bigShaft.x + bigShaft.width;
    double perpendicular = bigShaft.y + bigShaft.height / 2;

    std::vector<double> otherPositions;
    for (auto& elPtr: layer->getElements()) {
        const Element* el = elPtr.get();
        if (el == bigLine || std::find(excluded.begin(), excluded.end(), el) != excluded.end()) {
            continue;
        }
        xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
        bool isVerticalLike = shaft.width <= THIN_AXIS_THRESHOLD && shaft.height > THIN_AXIS_THRESHOLD;
        if (!isVerticalLike || std::abs(shaft.height - selfLength) > BLUE_GRID_LENGTH_EPS) {
            continue;
        }
        if (!rangesOverlap(shaftLo, shaftHi, shaft.x, shaft.x + shaft.width) ||
            perpendicular < shaft.y || perpendicular > shaft.y + shaft.height) {
            continue;
        }
        otherPositions.push_back(shaft.x + shaft.width / 2);
    }
    if (otherPositions.empty()) {
        return std::nullopt;
    }
    std::sort(otherPositions.begin(), otherPositions.end());

    if (otherPositions.size() == 1) {
        double fixedPos = otherPositions[0];
        double signedD = selfPos - fixedPos;
        double effectivePos = selfPos;
        std::optional<double> forceOffset;
        if (std::abs(signedD) < BLUE_GRID_MIN_SPACING) {
            double clampSign = (signedD >= 0) ? 1.0 : -1.0;
            effectivePos = fixedPos + clampSign * BLUE_GRID_MIN_SPACING;
            forceOffset = effectivePos;
        }
        double d = std::abs(effectivePos - fixedPos);
        if (d < 1e-6) {
            return std::nullopt;
        }
        double sign = (effectivePos >= fixedPos) ? 1.0 : -1.0;
        std::vector<double> markers;
        for (double p = effectivePos + sign * d; (sign > 0 ? p <= shaftHi : p >= shaftLo); p += sign * d) {
            markers.push_back(p);
        }
        if (markers.empty()) {
            return std::nullopt;
        }
        return BlueGridResult{forceOffset, markers, perpendicular, selfLength / 2};
    }

    std::vector<double> gaps;
    for (size_t i = 1; i < otherPositions.size(); ++i) {
        gaps.push_back(otherPositions[i] - otherPositions[i - 1]);
    }
    double minGap = *std::min_element(gaps.begin(), gaps.end());
    if (minGap <= BLUE_GRID_LENGTH_EPS) {
        return std::nullopt;
    }
    for (double g: gaps) {
        double rounded = std::round(g / minGap);
        if (rounded < 1.0 || std::abs(g - rounded * minGap) > BLUE_GRID_LENGTH_EPS) {
            return std::nullopt;
        }
    }

    std::vector<double> markers;
    double p = otherPositions[0];
    while (p - minGap >= shaftLo - BLUE_GRID_LENGTH_EPS) {
        p -= minGap;
    }
    for (; p <= shaftHi + BLUE_GRID_LENGTH_EPS; p += minGap) {
        markers.push_back(p);
    }
    if (markers.empty()) {
        return std::nullopt;
    }
    double closest = markers[0];
    for (double m: markers) {
        if (std::abs(selfPos - m) < std::abs(selfPos - closest)) {
            closest = m;
        }
    }
    return BlueGridResult{closest, markers, perpendicular, selfLength / 2};
}

/// Same as computeBlueGridX(), but for a Y-axis boosted match: `bigLine` is vertical, self is a
/// small horizontal line/arrow, and the grid runs along Y instead of X.
static auto computeBlueGridY(const Element* bigLine, double selfPos, double selfLength, Layer* layer,
                              const std::vector<const Element*>& excluded) -> std::optional<BlueGridResult> {
    xoj::util::Rectangle<double> bigShaft = bigLine->getSnappedBounds();
    double shaftLo = bigShaft.y;
    double shaftHi = bigShaft.y + bigShaft.height;
    double perpendicular = bigShaft.x + bigShaft.width / 2;

    std::vector<double> otherPositions;
    for (auto& elPtr: layer->getElements()) {
        const Element* el = elPtr.get();
        if (el == bigLine || std::find(excluded.begin(), excluded.end(), el) != excluded.end()) {
            continue;
        }
        xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
        bool isHorizontalLike = shaft.height <= THIN_AXIS_THRESHOLD && shaft.width > THIN_AXIS_THRESHOLD;
        if (!isHorizontalLike || std::abs(shaft.width - selfLength) > BLUE_GRID_LENGTH_EPS) {
            continue;
        }
        if (!rangesOverlap(shaftLo, shaftHi, shaft.y, shaft.y + shaft.height) ||
            perpendicular < shaft.x || perpendicular > shaft.x + shaft.width) {
            continue;
        }
        otherPositions.push_back(shaft.y + shaft.height / 2);
    }
    if (otherPositions.empty()) {
        return std::nullopt;
    }
    std::sort(otherPositions.begin(), otherPositions.end());

    if (otherPositions.size() == 1) {
        double fixedPos = otherPositions[0];
        double signedD = selfPos - fixedPos;
        double effectivePos = selfPos;
        std::optional<double> forceOffset;
        if (std::abs(signedD) < BLUE_GRID_MIN_SPACING) {
            double clampSign = (signedD >= 0) ? 1.0 : -1.0;
            effectivePos = fixedPos + clampSign * BLUE_GRID_MIN_SPACING;
            forceOffset = effectivePos;
        }
        double d = std::abs(effectivePos - fixedPos);
        if (d < 1e-6) {
            return std::nullopt;
        }
        double sign = (effectivePos >= fixedPos) ? 1.0 : -1.0;
        std::vector<double> markers;
        for (double p = effectivePos + sign * d; (sign > 0 ? p <= shaftHi : p >= shaftLo); p += sign * d) {
            markers.push_back(p);
        }
        if (markers.empty()) {
            return std::nullopt;
        }
        return BlueGridResult{forceOffset, markers, perpendicular, selfLength / 2};
    }

    std::vector<double> gaps;
    for (size_t i = 1; i < otherPositions.size(); ++i) {
        gaps.push_back(otherPositions[i] - otherPositions[i - 1]);
    }
    double minGap = *std::min_element(gaps.begin(), gaps.end());
    if (minGap <= BLUE_GRID_LENGTH_EPS) {
        return std::nullopt;
    }
    for (double g: gaps) {
        double rounded = std::round(g / minGap);
        if (rounded < 1.0 || std::abs(g - rounded * minGap) > BLUE_GRID_LENGTH_EPS) {
            return std::nullopt;
        }
    }

    std::vector<double> markers;
    double p = otherPositions[0];
    while (p - minGap >= shaftLo - BLUE_GRID_LENGTH_EPS) {
        p -= minGap;
    }
    for (; p <= shaftHi + BLUE_GRID_LENGTH_EPS; p += minGap) {
        markers.push_back(p);
    }
    if (markers.empty()) {
        return std::nullopt;
    }
    double closest = markers[0];
    for (double m: markers) {
        if (std::abs(selfPos - m) < std::abs(selfPos - closest)) {
            closest = m;
        }
    }
    return BlueGridResult{closest, markers, perpendicular, selfLength / 2};
}

/**
 * "Line reposition on release" (patch 8.6.4.5): if the moving line was boost-snapped (blue) to
 * `bigLine` when the drag ended, every OTHER plain line of the exact same length crossing `bigLine`
 * the same way (see the eligibility rule below) - the moving line included - is translated (never
 * resized) so that the point matching the current zone lands exactly on `bigLine`: its bottom edge
 * for the "negative" zone (e.g. above a horizontal big line), its center for the middle zone, its
 * top edge for the "positive" zone (e.g. below it). `isXAxis` says whether the crossing is on the X
 * or Y axis (i.e. whether "family" lines are horizontal or vertical). Registers a single
 * LineRepositionUndoAction covering every line actually moved (elements already exactly at their
 * target position are skipped, so releasing without any real zone change is a no-op). Only plain
 * lines (no ArrowKind) ever participate - see patch 8.6.3.2. The currently-selected element(s) are
 * checked separately from `layer->getElements()`, since they are physically removed from the layer
 * for the duration of the selection (see createFromElementOnActiveLayer()) and would otherwise never
 * take part in their own family's transformation.
 */
static void applyLineRepositionOnRelease(Control* control, Layer* layer, const PageRef& page,
                                          const Element* bigLine, bool isXAxis, int zone,
                                          const std::vector<const Element*>& selfElements) {
    if (bigLine == nullptr) {
        return;
    }
    xoj::util::Rectangle<double> bigShaft = bigLine->getSnappedBounds();
    double crossingCoord = isXAxis ? (bigShaft.x + bigShaft.width / 2) : (bigShaft.y + bigShaft.height / 2);

    // Determine self's own length (the "same length as the moving line" filter) from whichever of
    // the selected elements is itself an eligible plain line.
    double selfLength = -1;
    for (const Element* el: selfElements) {
        const auto* stroke = dynamic_cast<const Stroke*>(el);
        if (stroke != nullptr && stroke->getArrowKind() == ArrowKind::NONE && stroke->getPointCount() == 2) {
            xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
            selfLength = isXAxis ? shaft.width : shaft.height;
            break;
        }
    }
    if (selfLength < 0) {
        return;
    }

    auto isEligibleFamilyMember = [&](const Element* el) -> bool {
        if (el == bigLine) {
            return false;
        }
        const auto* stroke = dynamic_cast<const Stroke*>(el);
        if (stroke == nullptr || stroke->getArrowKind() != ArrowKind::NONE || stroke->getPointCount() != 2) {
            return false;
        }
        xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
        bool matchesOrientation = isXAxis ? (shaft.height <= THIN_AXIS_THRESHOLD && shaft.width > THIN_AXIS_THRESHOLD)
                                           : (shaft.width <= THIN_AXIS_THRESHOLD && shaft.height > THIN_AXIS_THRESHOLD);
        if (!matchesOrientation) {
            return false;
        }
        double length = isXAxis ? shaft.width : shaft.height;
        if (std::abs(length - selfLength) > BLUE_GRID_LENGTH_EPS) {
            return false;
        }
        if (isXAxis) {
            return rangesOverlap(bigShaft.y, bigShaft.y + bigShaft.height, shaft.y, shaft.y + shaft.height) &&
                   crossingCoord >= shaft.x && crossingCoord <= shaft.x + shaft.width;
        }
        return rangesOverlap(bigShaft.x, bigShaft.x + bigShaft.width, shaft.x, shaft.x + shaft.width) &&
               crossingCoord >= shaft.y && crossingCoord <= shaft.y + shaft.height;
    };

    // The currently-selected line is deliberately NOT added to `family` here (patch 8.6.7): it was
    // already dynamically anchored to the correct zone-specific reference point live during the drag
    // (see the "Dynamic anchor" code in mouseMove()), and its final position was already committed by
    // updateContent() just before this function runs. Repositioning it again here would move it a
    // second time, off of its already-correct spot. selfElements is still used above purely to learn
    // self's own length.
    std::vector<Element*> family;
    for (auto& elPtr: layer->getElements()) {
        Element* el = elPtr.get();
        if (isEligibleFamilyMember(el)) {
            family.push_back(el);
        }
    }
    if (family.empty()) {
        return;
    }

    std::vector<std::pair<Element*, double>> elementsWithDelta;
    constexpr double MOVE_EPS = 0.01;  // skip elements already exactly at their target position
    for (Element* el: family) {
        xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
        double refPoint;
        if (zone < 0) {
            refPoint = isXAxis ? (shaft.x + shaft.width) : (shaft.y + shaft.height);  // far edge
        } else if (zone > 0) {
            refPoint = isXAxis ? shaft.x : shaft.y;  // near edge
        } else {
            refPoint = isXAxis ? (shaft.x + shaft.width / 2) : (shaft.y + shaft.height / 2);  // center
        }
        double delta = crossingCoord - refPoint;
        if (std::abs(delta) > MOVE_EPS) {
            elementsWithDelta.emplace_back(el, delta);
        }
    }
    if (elementsWithDelta.empty()) {
        return;
    }

    auto action = std::make_unique<LineRepositionUndoAction>(page, elementsWithDelta, isXAxis);
    action->redo(control);
    control->getUndoRedoHandler()->addUndoAction(std::move(action));
}


/**
 * "Ordinary anchor point depends on mode" (patch 8.6.8, point 2): determines which single point
 * should represent a plain small line `el` for the ORDINARY (green/pink) tier's own candidate list,
 * instead of the usual three (near edge, center, far edge). Purely geometric, deduced fresh each
 * time from `el`'s own current shape and any big perpendicular line it happens to cross right now -
 * nothing is stored. Returns -1 if `el`'s far edge (e.g. bottom, for a vertical line) coincides with
 * a crossing big line's center (i.e. el is in "Top" mode), +1 if its near edge does ("Below" mode),
 * or 0 for every other case (not a plain line, not crossing any big line at all, or crossing one but
 * still centered on it, i.e. "Middle") - 0 means "use the ordinary center", matching the same value
 * used elsewhere for Middle.
 */
static std::optional<int> detectLineZoneForOrdinaryAnchor(const Element* el, Layer* layer,
                                                            const std::vector<const Element*>& excluded,
                                                            double smallMarkMaxLength) {
    const auto* stroke = dynamic_cast<const Stroke*>(el);
    if (stroke == nullptr || stroke->getArrowKind() != ArrowKind::NONE || stroke->getPointCount() != 2) {
        return std::nullopt;
    }
    xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
    bool isVertical = shaft.width <= THIN_AXIS_THRESHOLD && shaft.height > THIN_AXIS_THRESHOLD;
    bool isHorizontal = shaft.height <= THIN_AXIS_THRESHOLD && shaft.width > THIN_AXIS_THRESHOLD;
    if (!isVertical && !isHorizontal) {
        return std::nullopt;
    }
    // Patch 11.7: this whole "family" mechanism (forcing a single, always-pink ordinary-tier
    // candidate for a line that crosses a big perpendicular line) is only appropriate for genuinely
    // SMALL lines (graduation ticks) - the same length bound used to decide boosted-tier eligibility
    // elsewhere (Settings::getSmallMarkMaxLength()). A longer line that happens to geometrically cross
    // some other perpendicular line keeps the normal 3-candidate (near/center/far) ordinary-tier
    // behavior and its usual colors, regardless of any "family" it might otherwise appear to belong
    // to - fixes a regression from patch 11.5.3, where any line crossing a big line lost 2 of its 3
    // candidates as soon as a horizontal line was also present on the page, even for lines far too
    // long to be a graduation tick.
    double lineLength = isVertical ? shaft.height : shaft.width;
    if (lineLength >= smallMarkMaxLength) {
        return std::nullopt;
    }
    // Patch 11.5.3: tracks whether `el` was found crossing ANY big line at all (regardless of
    // Top/Below/Middle), so the two different reasons for returning a Middle-equivalent value can be
    // told apart below - genuinely centered on a real big line (0) vs. not crossing any big line at
    // all (nullopt, unchanged from before).
    bool foundCrossingBigLine = false;
    for (auto& bigPtr: layer->getElements()) {
        const Element* big = bigPtr.get();
        if (big == el || std::find(excluded.begin(), excluded.end(), big) != excluded.end()) {
            continue;
        }
        xoj::util::Rectangle<double> bigShaft = big->getSnappedBounds();
        if (isVertical) {
            bool bigIsHorizontal = bigShaft.height <= THIN_AXIS_THRESHOLD && bigShaft.width > THIN_AXIS_THRESHOLD;
            if (!bigIsHorizontal ||
                !rangesOverlap(bigShaft.x, bigShaft.x + bigShaft.width, shaft.x, shaft.x + shaft.width)) {
                continue;
            }
            foundCrossingBigLine = true;
            double bigCenter = bigShaft.y + bigShaft.height / 2;
            double farEdge = shaft.y + shaft.height;
            double nearEdge = shaft.y;
            if (std::abs(farEdge - bigCenter) < BLUE_GRID_LENGTH_EPS) {
                return -1;
            }
            if (std::abs(nearEdge - bigCenter) < BLUE_GRID_LENGTH_EPS) {
                return 1;
            }
        } else {
            bool bigIsVertical = bigShaft.width <= THIN_AXIS_THRESHOLD && bigShaft.height > THIN_AXIS_THRESHOLD;
            if (!bigIsVertical ||
                !rangesOverlap(bigShaft.y, bigShaft.y + bigShaft.height, shaft.y, shaft.y + shaft.height)) {
                continue;
            }
            foundCrossingBigLine = true;
            double bigCenter = bigShaft.x + bigShaft.width / 2;
            double farEdge = shaft.x + shaft.width;
            double nearEdge = shaft.x;
            if (std::abs(farEdge - bigCenter) < BLUE_GRID_LENGTH_EPS) {
                return -1;
            }
            if (std::abs(nearEdge - bigCenter) < BLUE_GRID_LENGTH_EPS) {
                return 1;
            }
        }
    }
    return foundCrossingBigLine ? std::optional<int>(0) : std::nullopt;
}

/// Given a plain small line's own zone (see detectLineZoneForOrdinaryAnchor()), builds the single
/// forced ordinary-tier candidate representing it: its far edge for Top (-1), near edge for Below
/// (+1), or its own geometric center for Middle (0) - matching the "family" anchor conventions used
/// throughout the rest of this feature (patch 8.6.8). Patch 11.5.3: the Middle candidate is tagged
/// isCenter=false (not true) - a line that belongs to a graduation family should always render its
/// ordinary-tier guide as pink, not green, regardless of which of the three modes it happens to be
/// in right now, since all three represent the same family-anchor concept from the user's point of
/// view.
static auto buildForcedLineCandidate(double from, double size, int zone) -> std::vector<AlignmentCandidate> {
    if (zone < 0) {
        return {{from + size, false}};
    }
    if (zone > 0) {
        return {{from, false}};
    }
    return {{from + size / 2, false}};
}


/**
 * If the moving text box, placed at x (width wide) with Y-extent [yTop, yBottom], has two vertical
 * lines/arrows of the same length on `layer` whose own Y-extent fully contains [yTop, yBottom] (i.e.
 * they bound a table column, extending past the textbox on both ends), returns a match centering the
 * textbox horizontally between them. The guide is drawn in yellow, parallel to the two lines (i.e.
 * vertical), spanning the shared (overlapping) length of the two lines. Only ever called when the
 * moving selection is a single Text, TexImage, or Image.
 */
static auto findTableCenterX(double x, double width, double yTop, double yBottom, double tolerance, Layer* layer,
                              const std::vector<const Element*>& excluded) -> std::optional<AlignmentMatch> {
    std::vector<xoj::util::Rectangle<double>> verticalLines;
    for (auto& elPtr: layer->getElements()) {
        const Element* el = elPtr.get();
        if (std::find(excluded.begin(), excluded.end(), el) != excluded.end()) {
            continue;
        }
        xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
        bool isVerticalLine = shaft.width <= THIN_AXIS_THRESHOLD && shaft.height > THIN_AXIS_THRESHOLD;
        if (!isVerticalLine) {
            continue;
        }
        if (shaft.y > yTop || shaft.y + shaft.height < yBottom) {
            continue;  // must extend past the textbox on both ends
        }
        verticalLines.push_back(shaft);
    }

    std::optional<AlignmentMatch> best;
    double bestDist = tolerance;
    double selfCenter = x + width / 2;
    for (size_t i = 0; i < verticalLines.size(); ++i) {
        for (size_t j = 0; j < verticalLines.size(); ++j) {
            if (i == j) {
                continue;
            }
            const auto& left = verticalLines[i];
            const auto& right = verticalLines[j];
            if (!(left.x < right.x)) {
                continue;  // only consider "left" strictly left of "right" (each pair handled once)
            }
            if (std::abs(left.height - right.height) > tolerance) {
                continue;  // same length, within the usual tolerance
            }
            // Patch 11.10: reject this pair if it isn't the smallest possible cell - i.e. if some
            // other vertical line on the layer lies strictly between them. Without this check, a
            // 2x2 (or larger) block of same-length lines could be mistaken for a single wide "cell"
            // spanning multiple real columns, and the resulting guideline could land exactly on top
            // of one of the table's own intermediate lines.
            bool hasLineBetween = false;
            for (size_t k = 0; k < verticalLines.size(); ++k) {
                if (k == i || k == j) {
                    continue;
                }
                if (verticalLines[k].x > left.x && verticalLines[k].x < right.x) {
                    hasLineBetween = true;
                    break;
                }
            }
            if (hasLineBetween) {
                continue;
            }
            double midpoint = (left.x + right.x) / 2;
            double dist = std::abs(selfCenter - midpoint);
            if (dist < bestDist) {
                bestDist = dist;
                double spanFrom = std::max(left.y, right.y);
                double spanTo = std::min(left.y + left.height, right.y + right.height);
                best = AlignmentMatch{midpoint - selfCenter, midpoint, spanFrom, spanTo, true, false};
                best->isTableCenter = true;
            }
        }
    }

    // Patch 11.9: independently reimplements the "3-sided cell" concept from the (separate)
    // table_writing_assist patch series - NOT a code dependency, just the same geometric rule (patch
    // 12.4's rule 5 there): a cell missing exactly one of its 4 sides has that side closed off by the
    // matching endpoint of whichever adjacent perpendicular line was found. Here specifically: the
    // nearest top/bottom horizontals (any lengths) plus exactly one of left/right - the missing one
    // is closed off, giving a well-defined cell center even with only 3 sides drawn. Competes for
    // `best` exactly like the search above (an additional case of the same already-implemented
    // "table center" alignment, not a new tier). The guide's own extent, like the search above,
    // always matches the length of whichever single vertical line is actually present (the one
    // parallel to this axis) - never derived from the perpendicular top/bottom lines.
    {
        double selfY = (yTop + yBottom) / 2.0;
        double leftX = -std::numeric_limits<double>::infinity();
        double rightX = std::numeric_limits<double>::infinity();
        double topY = -std::numeric_limits<double>::infinity();
        double bottomY = std::numeric_limits<double>::infinity();
        bool hasLeft = false;
        bool hasRight = false;
        bool hasTop = false;
        bool hasBottom = false;
        xoj::util::Rectangle<double> leftLine;
        xoj::util::Rectangle<double> rightLine;
        xoj::util::Rectangle<double> topLine;
        xoj::util::Rectangle<double> bottomLine;
        for (auto& elPtr: layer->getElements()) {
            const Element* el = elPtr.get();
            if (std::find(excluded.begin(), excluded.end(), el) != excluded.end()) {
                continue;
            }
            xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
            bool isVertical = shaft.width <= THIN_AXIS_THRESHOLD && shaft.height > THIN_AXIS_THRESHOLD;
            bool isHorizontal = shaft.height <= THIN_AXIS_THRESHOLD && shaft.width > THIN_AXIS_THRESHOLD;
            if (isVertical && shaft.y <= selfY && selfY <= shaft.y + shaft.height) {
                double lineX = shaft.x + shaft.width / 2.0;
                if (lineX <= selfCenter && lineX > leftX) {
                    leftX = lineX;
                    hasLeft = true;
                    leftLine = shaft;
                } else if (lineX > selfCenter && lineX < rightX) {
                    rightX = lineX;
                    hasRight = true;
                    rightLine = shaft;
                }
            } else if (isHorizontal && shaft.x <= selfCenter && selfCenter <= shaft.x + shaft.width) {
                double lineY = shaft.y + shaft.height / 2.0;
                if (lineY <= selfY && lineY > topY) {
                    topY = lineY;
                    hasTop = true;
                    topLine = shaft;
                } else if (lineY > selfY && lineY < bottomY) {
                    bottomY = lineY;
                    hasBottom = true;
                    bottomLine = shaft;
                }
            }
        }
        if (hasTop && hasBottom && (hasLeft != hasRight)) {
            auto rectanglesIntersect = [](const xoj::util::Rectangle<double>& a,
                                           const xoj::util::Rectangle<double>& b) {
                return a.x <= b.x + b.width && a.x + a.width >= b.x && a.y <= b.y + b.height &&
                       a.y + a.height >= b.y;
            };
            bool consistent = (!hasLeft || rectanglesIntersect(topLine, leftLine)) &&
                              (!hasLeft || rectanglesIntersect(bottomLine, leftLine)) &&
                              (!hasRight || rectanglesIntersect(topLine, rightLine)) &&
                              (!hasRight || rectanglesIntersect(bottomLine, rightLine));
            if (consistent) {
                if (!hasRight) {
                    rightX = topLine.x + topLine.width;
                }
                if (!hasLeft) {
                    leftX = topLine.x;
                }
                double midpoint = (leftX + rightX) / 2.0;
                double dist = std::abs(selfCenter - midpoint);
                if (dist < bestDist) {
                    bestDist = dist;
                    const auto& presentLine = hasLeft ? leftLine : rightLine;
                    double spanFrom = presentLine.y;
                    double spanTo = presentLine.y + presentLine.height;
                    best = AlignmentMatch{midpoint - selfCenter, midpoint, spanFrom, spanTo, true, false};
                    best->isTableCenter = true;
                }
            }
        }
    }

    return best;
}

/// Same as findTableCenterX(), but for two horizontal lines bounding a table row, centering the
/// textbox vertically between them.
static auto findTableCenterY(double y, double height, double xLeft, double xRight, double tolerance, Layer* layer,
                              const std::vector<const Element*>& excluded) -> std::optional<AlignmentMatch> {
    std::vector<xoj::util::Rectangle<double>> horizontalLines;
    for (auto& elPtr: layer->getElements()) {
        const Element* el = elPtr.get();
        if (std::find(excluded.begin(), excluded.end(), el) != excluded.end()) {
            continue;
        }
        xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
        bool isHorizontalLine = shaft.height <= THIN_AXIS_THRESHOLD && shaft.width > THIN_AXIS_THRESHOLD;
        if (!isHorizontalLine) {
            continue;
        }
        if (shaft.x > xLeft || shaft.x + shaft.width < xRight) {
            continue;
        }
        horizontalLines.push_back(shaft);
    }

    std::optional<AlignmentMatch> best;
    double bestDist = tolerance;
    double selfCenter = y + height / 2;
    for (size_t i = 0; i < horizontalLines.size(); ++i) {
        for (size_t j = 0; j < horizontalLines.size(); ++j) {
            if (i == j) {
                continue;
            }
            const auto& top = horizontalLines[i];
            const auto& bottom = horizontalLines[j];
            if (!(top.y < bottom.y)) {
                continue;
            }
            if (std::abs(top.width - bottom.width) > tolerance) {
                continue;
            }
            // Patch 11.10: see findTableCenterX()'s own comment above - mirrored here for the Y axis.
            bool hasLineBetween = false;
            for (size_t k = 0; k < horizontalLines.size(); ++k) {
                if (k == i || k == j) {
                    continue;
                }
                if (horizontalLines[k].y > top.y && horizontalLines[k].y < bottom.y) {
                    hasLineBetween = true;
                    break;
                }
            }
            if (hasLineBetween) {
                continue;
            }
            double midpoint = (top.y + bottom.y) / 2;
            double dist = std::abs(selfCenter - midpoint);
            if (dist < bestDist) {
                bestDist = dist;
                double spanFrom = std::max(top.x, bottom.x);
                double spanTo = std::min(top.x + top.width, bottom.x + bottom.width);
                best = AlignmentMatch{midpoint - selfCenter, midpoint, spanFrom, spanTo, true, false};
                best->isTableCenter = true;
            }
        }
    }

    // Patch 11.9: see findTableCenterX()'s own comment for the full explanation - mirrored here for
    // the Y axis: nearest left/right verticals (any lengths) plus exactly one of top/bottom, the
    // missing one closed off via the same rule. The guide's own extent always matches the length of
    // whichever single horizontal line is actually present (the one parallel to this axis) - never
    // derived from the perpendicular left/right lines.
    {
        double selfX = (xLeft + xRight) / 2.0;
        double leftX = -std::numeric_limits<double>::infinity();
        double rightX = std::numeric_limits<double>::infinity();
        double topY = -std::numeric_limits<double>::infinity();
        double bottomY = std::numeric_limits<double>::infinity();
        bool hasLeft = false;
        bool hasRight = false;
        bool hasTop = false;
        bool hasBottom = false;
        xoj::util::Rectangle<double> leftLine;
        xoj::util::Rectangle<double> rightLine;
        xoj::util::Rectangle<double> topLine;
        xoj::util::Rectangle<double> bottomLine;
        for (auto& elPtr: layer->getElements()) {
            const Element* el = elPtr.get();
            if (std::find(excluded.begin(), excluded.end(), el) != excluded.end()) {
                continue;
            }
            xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
            bool isVertical = shaft.width <= THIN_AXIS_THRESHOLD && shaft.height > THIN_AXIS_THRESHOLD;
            bool isHorizontal = shaft.height <= THIN_AXIS_THRESHOLD && shaft.width > THIN_AXIS_THRESHOLD;
            if (isVertical && shaft.y <= selfCenter && selfCenter <= shaft.y + shaft.height) {
                double lineX = shaft.x + shaft.width / 2.0;
                if (lineX <= selfX && lineX > leftX) {
                    leftX = lineX;
                    hasLeft = true;
                    leftLine = shaft;
                } else if (lineX > selfX && lineX < rightX) {
                    rightX = lineX;
                    hasRight = true;
                    rightLine = shaft;
                }
            } else if (isHorizontal && shaft.x <= selfX && selfX <= shaft.x + shaft.width) {
                double lineY = shaft.y + shaft.height / 2.0;
                if (lineY <= selfCenter && lineY > topY) {
                    topY = lineY;
                    hasTop = true;
                    topLine = shaft;
                } else if (lineY > selfCenter && lineY < bottomY) {
                    bottomY = lineY;
                    hasBottom = true;
                    bottomLine = shaft;
                }
            }
        }
        if (hasLeft && hasRight && (hasTop != hasBottom)) {
            auto rectanglesIntersect = [](const xoj::util::Rectangle<double>& a,
                                           const xoj::util::Rectangle<double>& b) {
                return a.x <= b.x + b.width && a.x + a.width >= b.x && a.y <= b.y + b.height &&
                       a.y + a.height >= b.y;
            };
            bool consistent = (!hasTop || rectanglesIntersect(leftLine, topLine)) &&
                              (!hasTop || rectanglesIntersect(rightLine, topLine)) &&
                              (!hasBottom || rectanglesIntersect(leftLine, bottomLine)) &&
                              (!hasBottom || rectanglesIntersect(rightLine, bottomLine));
            if (consistent) {
                if (!hasBottom) {
                    bottomY = leftLine.y + leftLine.height;
                }
                if (!hasTop) {
                    topY = leftLine.y;
                }
                double midpoint = (topY + bottomY) / 2.0;
                double dist = std::abs(selfCenter - midpoint);
                if (dist < bestDist) {
                    bestDist = dist;
                    const auto& presentLine = hasTop ? topLine : bottomLine;
                    double spanFrom = presentLine.x;
                    double spanTo = presentLine.x + presentLine.width;
                    best = AlignmentMatch{midpoint - selfCenter, midpoint, spanFrom, spanTo, true, false};
                    best->isTableCenter = true;
                }
            }
        }
    }

    return best;
}

static auto findAlignmentY(double y, double height, double xLeft, double xRight, double tolerance,
                            double groupTolerance, double textYCenterFraction, double crossBoostFactor,
                            double smallMarkMaxLength, bool selfIsLine, bool selfIsSingleLineText, Layer* layer,
                            const std::vector<const Element*>& excluded,
                            const xoj::util::Rectangle<double>& visibleRect) -> std::optional<AlignmentSearchResult> {
    // Patch 11.6: self's own Y-axis center candidate uses the same Text-aware center fraction as
    // other elements do (see candidatesOther below) - previously hardcoded to 0.5 regardless of
    // whether self happened to be a single-line Text itself, which was an asymmetry bug (a selected
    // single-line textbox's OWN center guideline never honored getTextYCenterFraction(), while it
    // correctly did so when that same textbox was the *other*, non-moving element).
    double selfCenterFraction = selfIsSingleLineText ? textYCenterFraction : 0.5;
    const std::vector<AlignmentCandidate> candidatesSelf = buildCandidates(
            y, height, selfCenterFraction, isSmallMark(xRight - xLeft, height, selfIsLine, smallMarkMaxLength));

    // --- boosted (blue) tier: exclusive, uses shaft bounds ---
    std::optional<AlignmentMatch> bestBoosted;
    double bestBoostedDist = tolerance * crossBoostFactor;
    for (auto& elPtr: layer->getElements()) {
        const Element* el = elPtr.get();
        if (std::find(excluded.begin(), excluded.end(), el) != excluded.end()) {
            continue;
        }
        double eh = el->getElementHeight();
        double ey = el->getY();
        double ew = el->getElementWidth();
        double ex = el->getX();
        if (!boxesIntersect(ex, ey, ew, eh, visibleRect.x, visibleRect.y, visibleRect.width, visibleRect.height)) {
            continue;
        }
        xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
        bool crossEligible = isSmallCrossingBigPerpendicular(xRight - xLeft, height, shaft.width, shaft.height, CrossAxis::Y, smallMarkMaxLength) &&
                              rangesOverlap(xLeft, xRight, shaft.x, shaft.x + shaft.width);
        if (!crossEligible) {
            continue;
        }
        double coValue = shaft.y + shaft.height / 2;
        double dist = std::abs((y + height / 2) - coValue);
        if (dist < bestBoostedDist) {
            bestBoostedDist = dist;
            bestBoosted = AlignmentMatch{coValue - (y + height / 2),
                                          coValue,
                                          std::min(xLeft, shaft.x),
                                          std::max(xRight, shaft.x + shaft.width),
                                          true,
                                          true};
            bestBoosted->boostedTarget = el;
        }
    }
    if (bestBoosted) {
        return AlignmentSearchResult{bestBoosted->offset, {*bestBoosted}};
    }

    // --- ordinary tier: single closest match, any kind ---
    std::optional<AlignmentMatch> bestAny;
    double bestAnyDist = tolerance;
    for (auto& elPtr: layer->getElements()) {
        const Element* el = elPtr.get();
        if (std::find(excluded.begin(), excluded.end(), el) != excluded.end()) {
            continue;
        }
        double eh = el->getElementHeight();
        double ey = el->getY();
        double ew = el->getElementWidth();
        double ex = el->getX();
        if (!boxesIntersect(ex, ey, ew, eh, visibleRect.x, visibleRect.y, visibleRect.width, visibleRect.height)) {
            continue;
        }
        xoj::util::Rectangle<double> snapped = el->getSnappedBounds();
        // An element eligible for the boosted (blue) perpendicular-cross relationship with this
        // selection is skipped here entirely: its along-axis center (e.g. a long arrow's own
        // vertical mid-point, on the crossed axis) shouldn't also offer a separate ordinary match.
        if ((isSmallCrossingBigPerpendicular(xRight - xLeft, height, snapped.width, snapped.height, CrossAxis::X, smallMarkMaxLength) ||
             isSmallCrossingBigPerpendicular(xRight - xLeft, height, snapped.width, snapped.height, CrossAxis::Y, smallMarkMaxLength)) &&
            rangesOverlap(xLeft, xRight, snapped.x, snapped.x + snapped.width)) {
            continue;
        }
        // Patch 11.6: a multi-line Text's own center guideline is always the true geometric
        // center (0.5), never the configurable fraction - that fraction exists specifically to
        // compensate for a SINGLE line of text's visual weight not sitting at its exact geometric
        // middle (ascenders/descenders), which isn't a meaningful concept for a multi-line block.
        const Text* otherText = dynamic_cast<const Text*>(el);
        bool otherIsSingleLineText = otherText != nullptr && otherText->getText().find('\n') == std::string::npos;
        double otherCenterFraction = otherIsSingleLineText ? textYCenterFraction : 0.5;
        std::vector<AlignmentCandidate> candidatesOther;
        if (auto lineZone = detectLineZoneForOrdinaryAnchor(el, layer, excluded, smallMarkMaxLength); lineZone.has_value()) {
            candidatesOther = buildForcedLineCandidate(snapped.y, snapped.height, *lineZone);
        } else {
            const Stroke* otherStrokeForSmallMark = dynamic_cast<const Stroke*>(el);
            bool otherIsLine = otherStrokeForSmallMark != nullptr &&
                                otherStrokeForSmallMark->getArrowKind() == ArrowKind::NONE &&
                                otherStrokeForSmallMark->getPointCount() == 2;
            candidatesOther = buildCandidates(
                    snapped.y, snapped.height, otherCenterFraction,
                    isSmallMark(snapped.width, snapped.height, otherIsLine, smallMarkMaxLength) ||
                     isCrossShape(otherStrokeForSmallMark));
        }
        for (auto& cs: candidatesSelf) {
            for (auto& co: candidatesOther) {
                double dist = std::abs(cs.value - co.value);
                if (dist < bestAnyDist) {
                    bestAnyDist = dist;
                    double guideFrom;
                    double guideTo;
                    computeGuideExtent(xLeft, xRight, snapped.x, snapped.x + snapped.width, guideFrom, guideTo);
                    bestAny = AlignmentMatch{co.value - cs.value,
                                              co.value,
                                              guideFrom,
                                              guideTo,
                                              cs.isCenter || co.isCenter,
                                              false};
                    bestAny->selfIsCenter = cs.isCenter;
                    bestAny->otherIsCenter = co.isCenter;
                    bestAny->selfOnFromSide = xLeft <= snapped.x;
                }
            }
        }
    }
    if (!bestAny) {
        return std::nullopt;
    }

    // --- second pass: collect every match consistent with the chosen offset ---
    double offset = bestAny->offset;
    // Patch 9.2/10.10.2: `groupTolerance` is a much stricter tolerance than the first pass'
    // `tolerance` - see ALIGNMENT_GROUP_TOLERANCE_PX's own comment for why. Now received directly as
    // a parameter, computed once by the caller (which has access to `settings`).
    std::vector<AlignmentMatch> guides;
    for (auto& elPtr: layer->getElements()) {
        const Element* el = elPtr.get();
        if (std::find(excluded.begin(), excluded.end(), el) != excluded.end()) {
            continue;
        }
        double eh = el->getElementHeight();
        double ey = el->getY();
        double ew = el->getElementWidth();
        double ex = el->getX();
        if (!boxesIntersect(ex, ey, ew, eh, visibleRect.x, visibleRect.y, visibleRect.width, visibleRect.height)) {
            continue;
        }
        xoj::util::Rectangle<double> snapped = el->getSnappedBounds();
        if ((isSmallCrossingBigPerpendicular(xRight - xLeft, height, snapped.width, snapped.height, CrossAxis::X, smallMarkMaxLength) ||
             isSmallCrossingBigPerpendicular(xRight - xLeft, height, snapped.width, snapped.height, CrossAxis::Y, smallMarkMaxLength)) &&
            rangesOverlap(xLeft, xRight, snapped.x, snapped.x + snapped.width)) {
            continue;
        }
        // Patch 11.6: a multi-line Text's own center guideline is always the true geometric
        // center (0.5), never the configurable fraction - that fraction exists specifically to
        // compensate for a SINGLE line of text's visual weight not sitting at its exact geometric
        // middle (ascenders/descenders), which isn't a meaningful concept for a multi-line block.
        const Text* otherText = dynamic_cast<const Text*>(el);
        bool otherIsSingleLineText = otherText != nullptr && otherText->getText().find('\n') == std::string::npos;
        double otherCenterFraction = otherIsSingleLineText ? textYCenterFraction : 0.5;
        std::vector<AlignmentCandidate> candidatesOther;
        if (auto lineZone = detectLineZoneForOrdinaryAnchor(el, layer, excluded, smallMarkMaxLength); lineZone.has_value()) {
            candidatesOther = buildForcedLineCandidate(snapped.y, snapped.height, *lineZone);
        } else {
            const Stroke* otherStrokeForSmallMark = dynamic_cast<const Stroke*>(el);
            bool otherIsLine = otherStrokeForSmallMark != nullptr &&
                                otherStrokeForSmallMark->getArrowKind() == ArrowKind::NONE &&
                                otherStrokeForSmallMark->getPointCount() == 2;
            candidatesOther = buildCandidates(
                    snapped.y, snapped.height, otherCenterFraction,
                    isSmallMark(snapped.width, snapped.height, otherIsLine, smallMarkMaxLength) ||
                     isCrossShape(otherStrokeForSmallMark));
        }
        for (auto& cs: candidatesSelf) {
            for (auto& co: candidatesOther) {
                if (std::abs((cs.value + offset) - co.value) < groupTolerance) {
                    double guideFrom;
                    double guideTo;
                    computeGuideExtent(xLeft, xRight, snapped.x, snapped.x + snapped.width, guideFrom, guideTo);
                    AlignmentMatch guide{offset, co.value, guideFrom, guideTo, cs.isCenter || co.isCenter, false};
                    guide.selfIsCenter = cs.isCenter;
                    guide.otherIsCenter = co.isCenter;
                    guide.selfOnFromSide = xLeft <= snapped.x;
                    guides.push_back(guide);
                }
            }
        }
    }
    return AlignmentSearchResult{offset, guides};
}

/// Same as findAlignmentY(), but for the horizontal candidates (left / horizontal-center / right).
/// yTop/yBottom are the moving box's vertical extent, used for the crossing/overlap check and the
/// guide line's span. Unlike findAlignmentY(), there is no Text-specific center fraction here.
static auto findAlignmentX(double x, double width, double yTop, double yBottom, double tolerance,
                            double groupTolerance, double crossBoostFactor, double smallMarkMaxLength,
                            bool selfIsLine, Layer* layer, const std::vector<const Element*>& excluded,
                            const xoj::util::Rectangle<double>& visibleRect) -> std::optional<AlignmentSearchResult> {
    const std::vector<AlignmentCandidate> candidatesSelf =
            buildCandidates(x, width, 0.5, isSmallMark(width, yBottom - yTop, selfIsLine, smallMarkMaxLength));

    // --- boosted (blue) tier: exclusive, uses shaft bounds ---
    std::optional<AlignmentMatch> bestBoosted;
    double bestBoostedDist = tolerance * crossBoostFactor;
    for (auto& elPtr: layer->getElements()) {
        const Element* el = elPtr.get();
        if (std::find(excluded.begin(), excluded.end(), el) != excluded.end()) {
            continue;
        }
        double ew = el->getElementWidth();
        double ex = el->getX();
        double eh = el->getElementHeight();
        double ey = el->getY();
        if (!boxesIntersect(ex, ey, ew, eh, visibleRect.x, visibleRect.y, visibleRect.width, visibleRect.height)) {
            continue;
        }
        xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
        bool crossEligible = isSmallCrossingBigPerpendicular(width, yBottom - yTop, shaft.width, shaft.height, CrossAxis::X, smallMarkMaxLength) &&
                              rangesOverlap(yTop, yBottom, shaft.y, shaft.y + shaft.height);
        if (!crossEligible) {
            continue;
        }
        double coValue = shaft.x + shaft.width / 2;
        double dist = std::abs((x + width / 2) - coValue);
        if (dist < bestBoostedDist) {
            bestBoostedDist = dist;
            bestBoosted = AlignmentMatch{coValue - (x + width / 2),
                                          coValue,
                                          std::min(yTop, shaft.y),
                                          std::max(yBottom, shaft.y + shaft.height),
                                          true,
                                          true};
            bestBoosted->boostedTarget = el;
        }
    }
    if (bestBoosted) {
        return AlignmentSearchResult{bestBoosted->offset, {*bestBoosted}};
    }

    // --- ordinary tier: single closest match, any kind ---
    std::optional<AlignmentMatch> bestAny;
    double bestAnyDist = tolerance;
    for (auto& elPtr: layer->getElements()) {
        const Element* el = elPtr.get();
        if (std::find(excluded.begin(), excluded.end(), el) != excluded.end()) {
            continue;
        }
        double ew = el->getElementWidth();
        double ex = el->getX();
        double eh = el->getElementHeight();
        double ey = el->getY();
        if (!boxesIntersect(ex, ey, ew, eh, visibleRect.x, visibleRect.y, visibleRect.width, visibleRect.height)) {
            continue;
        }
        xoj::util::Rectangle<double> snapped = el->getSnappedBounds();
        // An element eligible for the boosted (blue) perpendicular-cross relationship with this
        // selection is skipped here entirely: its along-axis center (e.g. a long arrow's own
        // horizontal mid-point, on the crossed axis) shouldn't also offer a separate ordinary match.
        if ((isSmallCrossingBigPerpendicular(width, yBottom - yTop, snapped.width, snapped.height, CrossAxis::X, smallMarkMaxLength) ||
             isSmallCrossingBigPerpendicular(width, yBottom - yTop, snapped.width, snapped.height, CrossAxis::Y, smallMarkMaxLength)) &&
            rangesOverlap(yTop, yBottom, snapped.y, snapped.y + snapped.height)) {
            continue;
        }
        std::vector<AlignmentCandidate> candidatesOther;
        if (auto lineZone = detectLineZoneForOrdinaryAnchor(el, layer, excluded, smallMarkMaxLength); lineZone.has_value()) {
            candidatesOther = buildForcedLineCandidate(snapped.x, snapped.width, *lineZone);
        } else {
            const Stroke* otherStrokeForSmallMark = dynamic_cast<const Stroke*>(el);
            bool otherIsLine = otherStrokeForSmallMark != nullptr &&
                                otherStrokeForSmallMark->getArrowKind() == ArrowKind::NONE &&
                                otherStrokeForSmallMark->getPointCount() == 2;
            candidatesOther = buildCandidates(
                    snapped.x, snapped.width, 0.5,
                    isSmallMark(snapped.width, snapped.height, otherIsLine, smallMarkMaxLength) ||
                     isCrossShape(otherStrokeForSmallMark));
        }
        for (auto& cs: candidatesSelf) {
            for (auto& co: candidatesOther) {
                double dist = std::abs(cs.value - co.value);
                if (dist < bestAnyDist) {
                    bestAnyDist = dist;
                    double guideFrom;
                    double guideTo;
                    computeGuideExtent(yTop, yBottom, snapped.y, snapped.y + snapped.height, guideFrom, guideTo);
                    bestAny = AlignmentMatch{co.value - cs.value,
                                              co.value,
                                              guideFrom,
                                              guideTo,
                                              cs.isCenter || co.isCenter,
                                              false};
                    bestAny->selfIsCenter = cs.isCenter;
                    bestAny->otherIsCenter = co.isCenter;
                    bestAny->selfOnFromSide = yTop <= snapped.y;
                }
            }
        }
    }
    if (!bestAny) {
        return std::nullopt;
    }

    // --- second pass: collect every match consistent with the chosen offset ---
    double offset = bestAny->offset;
    // Patch 9.2/10.10.2: see the Y-axis findAlignmentY() above for the full explanation.
    std::vector<AlignmentMatch> guides;
    for (auto& elPtr: layer->getElements()) {
        const Element* el = elPtr.get();
        if (std::find(excluded.begin(), excluded.end(), el) != excluded.end()) {
            continue;
        }
        double ew = el->getElementWidth();
        double ex = el->getX();
        double eh = el->getElementHeight();
        double ey = el->getY();
        if (!boxesIntersect(ex, ey, ew, eh, visibleRect.x, visibleRect.y, visibleRect.width, visibleRect.height)) {
            continue;
        }
        xoj::util::Rectangle<double> snapped = el->getSnappedBounds();
        if ((isSmallCrossingBigPerpendicular(width, yBottom - yTop, snapped.width, snapped.height, CrossAxis::X, smallMarkMaxLength) ||
             isSmallCrossingBigPerpendicular(width, yBottom - yTop, snapped.width, snapped.height, CrossAxis::Y, smallMarkMaxLength)) &&
            rangesOverlap(yTop, yBottom, snapped.y, snapped.y + snapped.height)) {
            continue;
        }
        std::vector<AlignmentCandidate> candidatesOther;
        if (auto lineZone = detectLineZoneForOrdinaryAnchor(el, layer, excluded, smallMarkMaxLength); lineZone.has_value()) {
            candidatesOther = buildForcedLineCandidate(snapped.x, snapped.width, *lineZone);
        } else {
            const Stroke* otherStrokeForSmallMark = dynamic_cast<const Stroke*>(el);
            bool otherIsLine = otherStrokeForSmallMark != nullptr &&
                                otherStrokeForSmallMark->getArrowKind() == ArrowKind::NONE &&
                                otherStrokeForSmallMark->getPointCount() == 2;
            candidatesOther = buildCandidates(
                    snapped.x, snapped.width, 0.5,
                    isSmallMark(snapped.width, snapped.height, otherIsLine, smallMarkMaxLength) ||
                     isCrossShape(otherStrokeForSmallMark));
        }
        for (auto& cs: candidatesSelf) {
            for (auto& co: candidatesOther) {
                if (std::abs((cs.value + offset) - co.value) < groupTolerance) {
                    double guideFrom;
                    double guideTo;
                    computeGuideExtent(yTop, yBottom, snapped.y, snapped.y + snapped.height, guideFrom, guideTo);
                    AlignmentMatch guide{offset, co.value, guideFrom, guideTo, cs.isCenter || co.isCenter, false};
                    guide.selfIsCenter = cs.isCenter;
                    guide.otherIsCenter = co.isCenter;
                    guide.selfOnFromSide = yTop <= snapped.y;
                    guides.push_back(guide);
                }
            }
        }
    }
    return AlignmentSearchResult{offset, guides};
}/**
 * "Starting zone" detection (patch 8.6.4.6): mirrors the "already repositioned" virtual-center trick
 * used during dragging (see EditSelection::mouseMove()), but applied ONCE, at the very start of a
 * drag (see EditSelection::mouseDown()), to self's own pre-drag geometry [x, y, width, height]. Tries
 * self's true center first (Middle, zone 0), then each of its own edges as a virtual center: if
 * self's own top edge is the one actually touching a big line (i.e. self extends downward from it),
 * that's the "Below" zone (+1); if self's own bottom edge is the anchor (self extends upward), that's
 * the "Top" zone (-1). Checks both axes (Y first, then X). Returns 0 (Middle) if self isn't currently
 * boosted at all.
 */
static int computeStartingZone(double x, double y, double width, double height, Layer* layer,
                                const std::vector<const Element*>& excluded,
                                const xoj::util::Rectangle<double>& visibleRect, double tolerance,
                                double groupTolerance, double textYCenterFraction, double crossBoostFactor,
                                double smallMarkMaxLength, bool selfIsLine, bool selfIsSingleLineText, bool& outWasBoosted) {
    outWasBoosted = false;
    auto matchYReal = findAlignmentY(y, height, x, x + width, tolerance, groupTolerance, textYCenterFraction,
                                      crossBoostFactor, smallMarkMaxLength, selfIsLine, selfIsSingleLineText, layer,
                                      excluded, visibleRect);
    if (matchYReal && !matchYReal->guides.empty() && matchYReal->guides.front().isBoosted) {
        outWasBoosted = true;
        return 0;
    }
    auto matchYTop = findAlignmentY(y - height / 2, height, x, x + width, tolerance, groupTolerance,
                                     textYCenterFraction, crossBoostFactor, smallMarkMaxLength, selfIsLine, selfIsSingleLineText,
                                     layer, excluded, visibleRect);
    if (matchYTop && !matchYTop->guides.empty() && matchYTop->guides.front().isBoosted) {
        outWasBoosted = true;
        return 1;  // top edge is the anchor -> self extends downward -> "Below"
    }
    auto matchYBottom = findAlignmentY(y + height / 2, height, x, x + width, tolerance, groupTolerance,
                                        textYCenterFraction, crossBoostFactor, smallMarkMaxLength, selfIsLine,
                                        selfIsSingleLineText, layer, excluded, visibleRect);
    if (matchYBottom && !matchYBottom->guides.empty() && matchYBottom->guides.front().isBoosted) {
        outWasBoosted = true;
        return -1;  // bottom edge is the anchor -> self extends upward -> "Top"
    }

    auto matchXReal = findAlignmentX(x, width, y, y + height, tolerance, groupTolerance, crossBoostFactor,
                                      smallMarkMaxLength, selfIsLine, layer, excluded, visibleRect);
    if (matchXReal && !matchXReal->guides.empty() && matchXReal->guides.front().isBoosted) {
        outWasBoosted = true;
        return 0;
    }
    auto matchXLeft = findAlignmentX(x - width / 2, width, y, y + height, tolerance, groupTolerance,
                                      crossBoostFactor, smallMarkMaxLength, selfIsLine, layer, excluded,
                                      visibleRect);
    if (matchXLeft && !matchXLeft->guides.empty() && matchXLeft->guides.front().isBoosted) {
        outWasBoosted = true;
        return 1;
    }
    auto matchXRight = findAlignmentX(x + width / 2, width, y, y + height, tolerance, groupTolerance,
                                       crossBoostFactor, smallMarkMaxLength, selfIsLine, layer, excluded,
                                       visibleRect);
    if (matchXRight && !matchXRight->guides.empty() && matchXRight->guides.front().isBoosted) {
        outWasBoosted = true;
        return -1;
    }
    return 0;
}

void EditSelection::mouseMove(double mouseX, double mouseY, bool alt) {
    double zoom = this->view->getXournal()->getZoom();

    if (this->mouseDownType == CURSOR_SELECTION_MOVE) {
        // compute translation (without snapping)
        double dx = mouseX / zoom - this->snappedBounds.x - this->relMousePosX;
        double dy = mouseY / zoom - this->snappedBounds.y - this->relMousePosY;

        // Smart alignment guides: snap the moving selection's bounding box edges/centers to those of
        // other elements on the same layer, if close enough, and remember the match to draw a guide
        // line connecting the two objects (see paint()). Only elements currently visible on screen
        // are considered (an anchor point scrolled out of view would be a confusing match).
        bool objectSnappedX = false;
        bool objectSnappedY = false;
        if (settings != nullptr && settings->isSnapToObjects() && this->sourceLayer != nullptr &&
            this->rotation == 0.0) {
            xoj::util::Rectangle<double>* visibleRectPtr = this->view->getXournal()->getVisibleRect(this->view);
            if (visibleRectPtr != nullptr) {
                xoj::util::Rectangle<double> visibleRect = *visibleRectPtr;
                delete visibleRectPtr;

                double tolerance = settings->getAlignmentSnapTolerancePx() / zoom;
                // Patch 10.10.2: computed once here (mirroring `tolerance` itself) and threaded
                // through to findAlignmentX/Y() as an explicit parameter, since those are free
                // functions without direct access to `settings`.
                double groupTolerance =
                        tolerance * (ALIGNMENT_GROUP_TOLERANCE_PX / settings->getAlignmentSnapTolerancePx());
                std::vector<const Element*> excluded = this->getElementsView().clone();
                double candidateX = this->snappedBounds.x + dx;
                double candidateY = this->snappedBounds.y + dy;
                double width = this->snappedBounds.width;
                double height = this->snappedBounds.height;

                // Patch 10.10.3: true only if self is a single plain 2-point line (ArrowKind::NONE) -
                // computed once, up front, since it's now needed by findAlignmentX/Y() themselves
                // (isSmallMark(), ordinary tier) as well as by the arrow-discard check just below
                // (boosted tier).
                bool selfIsLine = false;
                bool selfIsArrow = false;
                {
                    auto selfElementsForLineCheck = this->getElementsView();
                    if (selfElementsForLineCheck.size() == 1) {
                        if (const auto* selfStroke = dynamic_cast<const Stroke*>(*selfElementsForLineCheck.begin())) {
                            selfIsArrow = selfStroke->getArrowKind() != ArrowKind::NONE;
                            selfIsLine = !selfIsArrow && selfStroke->getPointCount() == 2;
                        }
                    }
                }

                // Patch 11.6: true only if self is a single Text element whose content has no line
                // break - see findAlignmentY()'s own comment on selfCenterFraction for why this
                // matters.
                bool selfIsSingleLineText = false;
                {
                    auto selfElementsForTextCheck = this->getElementsView();
                    if (selfElementsForTextCheck.size() == 1) {
                        if (const auto* selfText = dynamic_cast<const Text*>(*selfElementsForTextCheck.begin())) {
                            selfIsSingleLineText = selfText->getText().find('\n') == std::string::npos;
                        }
                    }
                }

                auto matchX = findAlignmentX(candidateX, width, candidateY, candidateY + height, tolerance,
                                              groupTolerance, settings->getPerpendicularCrossBoostFactor(),
                                              settings->getSmallMarkMaxLength(), selfIsLine, this->sourceLayer,
                                              excluded, visibleRect);
                auto matchY = findAlignmentY(candidateY, height, candidateX, candidateX + width, tolerance,
                                              groupTolerance, settings->getTextYCenterFraction(),
                                              settings->getPerpendicularCrossBoostFactor(),
                                              settings->getSmallMarkMaxLength(), selfIsLine, selfIsSingleLineText,
                                              this->sourceLayer, excluded, visibleRect);

                // An arrow or double arrow, however small, is never eligible to be the "small"
                // crossing side of a boosted (blue) match - only plain lines are. If self is an
                // arrow and the search above found one anyway, discard it outright: on that axis,
                // self simply gets no alignment snap at all in that case (not even the ordinary
                // tier), rather than threading an extra flag through findAlignmentX/Y themselves.
                if (selfIsArrow) {
                    if (matchX && !matchX->guides.empty() && matchX->guides.front().isBoosted) {
                        matchX = std::nullopt;
                    }
                    if (matchY && !matchY->guides.empty() && matchY->guides.front().isBoosted) {
                        matchY = std::nullopt;
                    }
                }

                // "Already halved" self detection (patch 8.6.4, point 3): if self doesn't already have
                // a boosted match using its own true center, try treating each of its own edges as a
                // "virtual center" instead (by searching with a same-size box centered on that edge) -
                // this lets a line that was previously halved by the "half/double on release" feature
                // (now anchored at one edge rather than truly centered) still find and reconnect to the
                // big line it was cut from. Whichever of the three (real center, virtual near-edge
                // center, virtual far-edge center) gives the closest boosted match wins; offsets are
                // translated back to the real candidateX/candidateY frame before use. Arrows are
                // excluded here too, matching the "only plain lines" scope of the whole feature.
                //
                // selfAnchorY/selfAnchorX track which point should stand in for "self's position" when
                // computing the Top/Middle/Below zone further below: self's true center by default, or
                // whichever edge just won a virtual match above (the point actually touching the big
                // line right now).
                double selfAnchorY = candidateY + height / 2;
                double selfAnchorX = candidateX + width / 2;
                {
                    bool selfIsArrowForVirtualCheck = false;
                    auto selfElementsForVirtualCheck = this->getElementsView();
                    if (selfElementsForVirtualCheck.size() == 1) {
                        if (const auto* selfStroke = dynamic_cast<const Stroke*>(*selfElementsForVirtualCheck.begin())) {
                            selfIsArrowForVirtualCheck = selfStroke->getArrowKind() != ArrowKind::NONE;
                        }
                    }
                    if (!selfIsArrowForVirtualCheck) {
                        bool matchYAlreadyBoosted = matchY && !matchY->guides.empty() && matchY->guides.front().isBoosted;
                        if (!matchYAlreadyBoosted) {
                            auto matchYVirtualTop = findAlignmentY(candidateY - height / 2, height, candidateX, candidateX + width,
                                                            tolerance, groupTolerance, settings->getTextYCenterFraction(),
                                                            settings->getPerpendicularCrossBoostFactor(),
                                                            settings->getSmallMarkMaxLength(),
                                                            selfIsLine, selfIsSingleLineText,
                                                            this->sourceLayer, excluded, visibleRect);
                            auto matchYVirtualBottom = findAlignmentY(candidateY + height / 2, height, candidateX, candidateX + width,
                                                               tolerance, groupTolerance, settings->getTextYCenterFraction(),
                                                               settings->getPerpendicularCrossBoostFactor(),
                                                               settings->getSmallMarkMaxLength(),
                                                               selfIsLine, selfIsSingleLineText,
                                                               this->sourceLayer, excluded, visibleRect);
                            bool topIsBoosted = matchYVirtualTop && !matchYVirtualTop->guides.empty() &&
                                                 matchYVirtualTop->guides.front().isBoosted;
                            bool bottomIsBoosted = matchYVirtualBottom && !matchYVirtualBottom->guides.empty() &&
                                                    matchYVirtualBottom->guides.front().isBoosted;
                            std::optional<double> bestRealOffsetY;
                            if (topIsBoosted) {
                                double realOffset = matchYVirtualTop->offset - height / 2;
                                bestRealOffsetY = realOffset;
                                matchY = AlignmentSearchResult{realOffset, matchYVirtualTop->guides};
                                selfAnchorY = candidateY;  // the top edge (raw, pre-snap, like the default case)
                            }
                            if (bottomIsBoosted) {
                                double realOffset = matchYVirtualBottom->offset + height / 2;
                                if (!bestRealOffsetY || std::abs(realOffset) < std::abs(*bestRealOffsetY)) {
                                    matchY = AlignmentSearchResult{realOffset, matchYVirtualBottom->guides};
                                    selfAnchorY = candidateY + height;  // the bottom edge (raw, pre-snap)
                                }
                            }
                        }
                        bool matchXAlreadyBoosted = matchX && !matchX->guides.empty() && matchX->guides.front().isBoosted;
                        if (!matchXAlreadyBoosted) {
                            auto matchXVirtualLeft = findAlignmentX(candidateX - width / 2, width, candidateY, candidateY + height,
                                                             tolerance, groupTolerance,
                                                             settings->getPerpendicularCrossBoostFactor(),
                                                             settings->getSmallMarkMaxLength(),
                                                             selfIsLine,
                                                             this->sourceLayer, excluded, visibleRect);
                            auto matchXVirtualRight = findAlignmentX(candidateX + width / 2, width, candidateY, candidateY + height,
                                                              tolerance, groupTolerance,
                                                              settings->getPerpendicularCrossBoostFactor(),
                                                              settings->getSmallMarkMaxLength(),
                                                              selfIsLine,
                                                              this->sourceLayer, excluded, visibleRect);
                            bool leftIsBoosted = matchXVirtualLeft && !matchXVirtualLeft->guides.empty() &&
                                                  matchXVirtualLeft->guides.front().isBoosted;
                            bool rightIsBoosted = matchXVirtualRight && !matchXVirtualRight->guides.empty() &&
                                                   matchXVirtualRight->guides.front().isBoosted;
                            std::optional<double> bestRealOffsetX;
                            if (leftIsBoosted) {
                                double realOffset = matchXVirtualLeft->offset - width / 2;
                                bestRealOffsetX = realOffset;
                                matchX = AlignmentSearchResult{realOffset, matchXVirtualLeft->guides};
                                selfAnchorX = candidateX;  // the left edge (raw, pre-snap, like the default case)
                            }
                            if (rightIsBoosted) {
                                double realOffset = matchXVirtualRight->offset + width / 2;
                                if (!bestRealOffsetX || std::abs(realOffset) < std::abs(*bestRealOffsetX)) {
                                    matchX = AlignmentSearchResult{realOffset, matchXVirtualRight->guides};
                                    selfAnchorX = candidateX + width;  // the right edge (raw, pre-snap)
                                }
                            }
                        }
                    }
                }


                // Equidistant ("equal spacing") snapping competes with the ordinary alignment match on
                // each axis, whichever is closer wins; it never overrides a boosted (blue) match.
                bool matchXIsBoosted = matchX && !matchX->guides.empty() && matchX->guides.front().isBoosted;
                bool matchYIsBoosted = matchY && !matchY->guides.empty() && matchY->guides.front().isBoosted;

                // "Blue grid" (see computeBlueGridX/Y()): if one axis is boosted, look on the OTHER
                // (sliding) axis for other same-size small lines/arrows already crossing the same big
                // line. If found, this entirely replaces whatever the ordinary/equidistant search
                // below would otherwise do for that axis - setting matchXIsBoosted/matchYIsBoosted to
                // true here makes the existing equidistant-blending code skip it automatically.
                const Element* xBoostedTarget = matchXIsBoosted ? matchX->guides.front().boostedTarget : nullptr;
                const Element* yBoostedTarget = matchYIsBoosted ? matchY->guides.front().boostedTarget : nullptr;

                // "Half/double on release" (see EditSelection::mouseUp(), patch 8.6.4): tracks which
                // third of the boosted snap zone the moving line currently sits in (-1 = the "negative"
                // side, e.g. above a horizontal big line; 0 = middle; +1 = the "positive" side, e.g.
                // below it), purely for live visual feedback (truncating the blue grid markers below)
                // and for EditSelection::mouseUp() to read once the drag ends.
                this->activeBoostedTarget = nullptr;
                this->activeBoostedIsXAxis = false;
                this->activeBoostedZone = 0;
                // "Line-end anchors" (patch 8.6.5): flags/coordinates for the self-shaped blue overlay
                // guide, set below when self snaps to one of the big line's own two endpoints.
                bool endpointGuideActiveX = false;
                double endpointGuideCoordX = 0;
                double endpointGuideFromX = 0;
                double endpointGuideToX = 0;
                bool endpointGuideActiveY = false;
                double endpointGuideCoordY = 0;
                double endpointGuideFromY = 0;
                double endpointGuideToY = 0;
                if (yBoostedTarget != nullptr) {
                    xoj::util::Rectangle<double> targetShaft = yBoostedTarget->getSnappedBounds();
                    double targetCenter = targetShaft.y + targetShaft.height / 2;
                    double signedOffset = selfAnchorY - targetCenter;
                    double zoneR = tolerance * settings->getPerpendicularCrossBoostFactor();
                    this->activeBoostedTarget = yBoostedTarget;
                    this->activeBoostedIsXAxis = false;
                    if (settings->isGraduationOrientationEnabled()) {
                        this->activeBoostedZone = (signedOffset < -zoneR / 3) ? -1 : (signedOffset > zoneR / 3 ? 1 : 0);

                        // "Fresh line" zone override (patch 8.6.6): a small line that wasn't already
                        // boost-snapped to ANY big line when this drag started (this->startingWasBoosted
                        // == false) may not settle into Top/Below on its own just because the cursor
                        // dragged it into that zone - it must default to Middle, UNLESS other same-size,
                        // same-orientation lines are already established on THIS big line, in which case
                        // it follows their mode instead. A line that WAS already attached somewhere at
                        // mouseDown keeps full free transition between zones, as before.
                        if (!this->startingWasBoosted) {
                            int familyMode = 0;
                            bool familyFound = false;
                            double selfLengthForFamily = height;
                            for (auto& elPtr: this->sourceLayer->getElements()) {
                                Element* el = elPtr.get();
                                if (el == yBoostedTarget) {
                                    continue;
                                }
                                auto* otherStroke = dynamic_cast<Stroke*>(el);
                                if (otherStroke == nullptr || otherStroke->getArrowKind() != ArrowKind::NONE) {
                                    continue;
                                }
                                xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
                                bool isVerticalShaft =
                                        shaft.width <= THIN_AXIS_THRESHOLD && shaft.height > THIN_AXIS_THRESHOLD;
                                if (!isVerticalShaft ||
                                    std::abs(shaft.height - selfLengthForFamily) > BLUE_GRID_LENGTH_EPS) {
                                    continue;
                                }
                                if (!rangesOverlap(targetShaft.x, targetShaft.x + targetShaft.width, shaft.x,
                                                    shaft.x + shaft.width)) {
                                    continue;
                                }
                                double shaftCenterY = shaft.y + shaft.height / 2;
                                if (std::abs(shaftCenterY - targetCenter) > tolerance * settings->getPerpendicularCrossBoostFactor()) {
                                    continue;
                                }
                                double farEdge = shaft.y + shaft.height;
                                double nearEdge = shaft.y;
                                if (std::abs(farEdge - targetCenter) < BLUE_GRID_LENGTH_EPS) {
                                    familyMode = -1;
                                } else if (std::abs(nearEdge - targetCenter) < BLUE_GRID_LENGTH_EPS) {
                                    familyMode = 1;
                                } else {
                                    familyMode = 0;
                                }
                                familyFound = true;
                                break;
                            }
                            this->activeBoostedZone = familyFound ? familyMode : 0;
                        }
                    } else {
                        // "Graduation orientation" disabled (patch 10.6B): never switch modes by
                        // cursor position - always Middle, regardless of where the cursor is or
                        // whether this line was already part of an established family.
                        this->activeBoostedZone = 0;
                    }

                    // Dynamic anchor (patch 8.6.4.6): self's own snapped position tracks whichever
                    // reference point matches the CURRENT zone (bottom edge for -1, center for 0, top
                    // edge for +1), not always its true center - so self visually moves together with
                    // the "family" grid preview as the zone changes mid-drag. Guides are left as-is
                    // (still correctly flagged boosted), only the offset is replaced.
                    double refPointY;
                    if (this->activeBoostedZone < 0) {
                        refPointY = candidateY + height;
                    } else if (this->activeBoostedZone > 0) {
                        refPointY = candidateY;
                    } else {
                        refPointY = candidateY + height / 2;
                    }
                    matchY->offset = targetCenter - refPointY;

                    // "Line-end anchors" (patch 8.6.5): while this big line has only 1 or 2 small
                    // lines crossing it (self included), its own two endpoints become additional
                    // anchor points for self's OTHER axis (the one along the big line's length) -
                    // letting self snap so it crosses right at one end. Independent of the Y offset
                    // above; only touches matchX.
                    {
                        xoj::util::Rectangle<double> bigShaft = targetShaft;
                        int existingCount = 0;
                        for (auto& elPtr: this->sourceLayer->getElements()) {
                            Element* el = elPtr.get();
                            if (el == yBoostedTarget) {
                                continue;
                            }
                            auto* otherStroke = dynamic_cast<Stroke*>(el);
                            if (otherStroke == nullptr) {
                                continue;
                            }
                            xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
                            bool isVerticalShaft =
                                    shaft.width <= THIN_AXIS_THRESHOLD && shaft.height > THIN_AXIS_THRESHOLD;
                            if (!isVerticalShaft) {
                                continue;
                            }
                            if (!rangesOverlap(bigShaft.x, bigShaft.x + bigShaft.width, shaft.x,
                                                shaft.x + shaft.width)) {
                                continue;
                            }
                            double shaftCenterY = shaft.y + shaft.height / 2;
                            if (std::abs(shaftCenterY - targetCenter) > tolerance * settings->getPerpendicularCrossBoostFactor()) {
                                continue;
                            }
                            existingCount++;
                        }
                        // Endpoint anchoring applies whenever there are at most 2 small lines
                        // (self included) crossing the big line - matching the "1 or 2 small lines"
                        // intent of patch 8.6.5 (existingCount counts self too, so this is
                        // existingCount <= 2, not <= 1 as originally miscoded). If "Graduation
                        // assist" (patch 10.6A) is disabled, this restriction is lifted entirely:
                        // endpoint anchoring then always applies, regardless of how many lines are
                        // already boosted on the big line, since there is no family/grid concept to
                        // protect from conflicting with in that case.
                        //
                        // Patch 11.3: with 3+ lines AND Graduation assist enabled, the "Lock X to
                        // start" branch below only makes sense if those lines actually form a valid,
                        // regular grid (see computeBlueGridX()'s own return value) - if they don't
                        // (e.g. irregularly spaced), there is no family to protect either, so this
                        // falls back to endpoint anchoring too, exactly as if existingCount <= 2.
                        bool tryEndpointAnchor = !settings->isGraduationAssistEnabled() || existingCount <= 2;
                        bool gridWasInvalid = false;
                        if (!tryEndpointAnchor) {
                            // Patch 11.5.2: fixed a parameter mix-up from patch 11.3 - self is
                            // vertical here (crossing a horizontal big line), so its relevant length
                            // for family/grid matching is `height`, not `width` (matching the
                            // existing marker-computing call further below, which already used
                            // `height` correctly). The mismatch could make this check see an invalid
                            // grid even when a perfectly valid one (shown via markers) existed,
                            // wrongly triggering patch 11.5's red guide.
                            auto gridCheck = computeBlueGridX(yBoostedTarget, candidateX + width / 2, height,
                                                               this->sourceLayer, excluded);
                            tryEndpointAnchor = !gridCheck.has_value();
                            gridWasInvalid = tryEndpointAnchor;
                        }
                        if (tryEndpointAnchor) {
                            double selfCenterX = candidateX + width / 2;
                            double leftEnd = bigShaft.x;
                            double rightEnd = bigShaft.x + bigShaft.width;
                            double endpointTolerance = tolerance * settings->getLineEndAnchorToleranceFactor();
                            double bestOffset = 0;
                            bool found = false;
                            if (std::abs(selfCenterX - leftEnd) <= endpointTolerance) {
                                bestOffset = leftEnd - selfCenterX;
                                found = true;
                            }
                            if (std::abs(selfCenterX - rightEnd) <= endpointTolerance &&
                                (!found || std::abs(rightEnd - selfCenterX) < std::abs(bestOffset))) {
                                bestOffset = rightEnd - selfCenterX;
                                found = true;
                            }
                            if (found) {
                                matchX = AlignmentSearchResult{bestOffset, {}};
                                endpointGuideActiveX = true;
                                endpointGuideCoordX = selfCenterX + bestOffset;
                                endpointGuideFromX = candidateY + matchY->offset;
                                endpointGuideToX = candidateY + height + matchY->offset;
                            } else if (gridWasInvalid && matchY) {
                                // Patch 11.5: self is free to slide along the big line right now (not
                                // near an endpoint, and the existing family isn't a valid regular grid)
                                // - the crossing guide on the big line (matchY) is still shown, since
                                // self IS still boosted to it, but colored red instead of blue to signal
                                // that Graduation assist can't actually lock it in place here.
                                for (auto& g: matchY->guides) {
                                    g.isBoostedButFree = true;
                                }
                            }
                        } else {
                            // "Lock X to start" (patch 8.6.8, point 1): with 3 or more lines already
                            // on this big line, forming a valid regular grid (see the condition
                            // above), the line-end anchors don't apply - during a Top/Middle/Below
                            // mode transition, self's X position (along the big line's length) should
                            // stay exactly where it was when the drag started, rather than drifting
                            // with the raw mouse X. Only reached when "Graduation assist" is enabled
                            // and a valid grid was found - it only makes sense together with the
                            // graduation/family grid preview (patch 10.6A).
                            matchX = AlignmentSearchResult{this->snappedBounds.x - candidateX, {}};
                        }
                    }
                } else if (xBoostedTarget != nullptr) {
                    xoj::util::Rectangle<double> targetShaft = xBoostedTarget->getSnappedBounds();
                    double targetCenter = targetShaft.x + targetShaft.width / 2;
                    double signedOffset = selfAnchorX - targetCenter;
                    double zoneR = tolerance * settings->getPerpendicularCrossBoostFactor();
                    this->activeBoostedTarget = xBoostedTarget;
                    this->activeBoostedIsXAxis = true;
                    if (settings->isGraduationOrientationEnabled()) {
                        this->activeBoostedZone = (signedOffset < -zoneR / 3) ? -1 : (signedOffset > zoneR / 3 ? 1 : 0);

                        // "Fresh line" zone override (patch 8.6.6), mirrored for the X-boosted case -
                        // see the Y-branch above for the full explanation.
                        if (!this->startingWasBoosted) {
                            int familyMode = 0;
                            bool familyFound = false;
                            double selfLengthForFamily = width;
                            for (auto& elPtr: this->sourceLayer->getElements()) {
                                Element* el = elPtr.get();
                                if (el == xBoostedTarget) {
                                    continue;
                                }
                                auto* otherStroke = dynamic_cast<Stroke*>(el);
                                if (otherStroke == nullptr || otherStroke->getArrowKind() != ArrowKind::NONE) {
                                    continue;
                                }
                                xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
                                bool isHorizontalShaft =
                                        shaft.height <= THIN_AXIS_THRESHOLD && shaft.width > THIN_AXIS_THRESHOLD;
                                if (!isHorizontalShaft ||
                                    std::abs(shaft.width - selfLengthForFamily) > BLUE_GRID_LENGTH_EPS) {
                                    continue;
                                }
                                if (!rangesOverlap(targetShaft.y, targetShaft.y + targetShaft.height, shaft.y,
                                                    shaft.y + shaft.height)) {
                                    continue;
                                }
                                double shaftCenterX = shaft.x + shaft.width / 2;
                                if (std::abs(shaftCenterX - targetCenter) > tolerance * settings->getPerpendicularCrossBoostFactor()) {
                                    continue;
                                }
                                double farEdge = shaft.x + shaft.width;
                                double nearEdge = shaft.x;
                                if (std::abs(farEdge - targetCenter) < BLUE_GRID_LENGTH_EPS) {
                                    familyMode = -1;
                                } else if (std::abs(nearEdge - targetCenter) < BLUE_GRID_LENGTH_EPS) {
                                    familyMode = 1;
                                } else {
                                    familyMode = 0;
                                }
                                familyFound = true;
                                break;
                            }
                            this->activeBoostedZone = familyFound ? familyMode : 0;
                        }
                    } else {
                        // "Graduation orientation" disabled (patch 10.6B): never switch modes by
                        // cursor position - always Middle.
                        this->activeBoostedZone = 0;
                    }

                    double refPointX;
                    if (this->activeBoostedZone < 0) {
                        refPointX = candidateX + width;
                    } else if (this->activeBoostedZone > 0) {
                        refPointX = candidateX;
                    } else {
                        refPointX = candidateX + width / 2;
                    }
                    matchX->offset = targetCenter - refPointX;

                    // "Line-end anchors" (patch 8.6.5), mirrored for the X-boosted case (self
                    // horizontal, big line vertical): its own two endpoints (top/bottom) become
                    // additional anchor points for self's Y position.
                    {
                        xoj::util::Rectangle<double> bigShaft = targetShaft;
                        int existingCount = 0;
                        for (auto& elPtr: this->sourceLayer->getElements()) {
                            Element* el = elPtr.get();
                            if (el == xBoostedTarget) {
                                continue;
                            }
                            auto* otherStroke = dynamic_cast<Stroke*>(el);
                            if (otherStroke == nullptr) {
                                continue;
                            }
                            xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
                            bool isHorizontalShaft =
                                    shaft.height <= THIN_AXIS_THRESHOLD && shaft.width > THIN_AXIS_THRESHOLD;
                            if (!isHorizontalShaft) {
                                continue;
                            }
                            if (!rangesOverlap(bigShaft.y, bigShaft.y + bigShaft.height, shaft.y,
                                                shaft.y + shaft.height)) {
                                continue;
                            }
                            double shaftCenterX = shaft.x + shaft.width / 2;
                            if (std::abs(shaftCenterX - targetCenter) > tolerance * settings->getPerpendicularCrossBoostFactor()) {
                                continue;
                            }
                            existingCount++;
                        }
                        // See the Y-boosted branch above for the full explanation of this condition.
                        // Patch 11.3: see the Y-boosted branch above for the full explanation.
                        bool tryEndpointAnchor = !settings->isGraduationAssistEnabled() || existingCount <= 2;
                        bool gridWasInvalid = false;
                        if (!tryEndpointAnchor) {
                            // Patch 11.5.2: see the Y-boosted branch above for the full explanation -
                            // self is horizontal here, so its relevant length is `width`, not `height`.
                            auto gridCheck = computeBlueGridY(xBoostedTarget, candidateY + height / 2, width,
                                                               this->sourceLayer, excluded);
                            tryEndpointAnchor = !gridCheck.has_value();
                            gridWasInvalid = tryEndpointAnchor;
                        }
                        if (tryEndpointAnchor) {
                            double selfCenterY = candidateY + height / 2;
                            double topEnd = bigShaft.y;
                            double bottomEnd = bigShaft.y + bigShaft.height;
                            double endpointTolerance = tolerance * settings->getLineEndAnchorToleranceFactor();
                            double bestOffset = 0;
                            bool found = false;
                            if (std::abs(selfCenterY - topEnd) <= endpointTolerance) {
                                bestOffset = topEnd - selfCenterY;
                                found = true;
                            }
                            if (std::abs(selfCenterY - bottomEnd) <= endpointTolerance &&
                                (!found || std::abs(bottomEnd - selfCenterY) < std::abs(bestOffset))) {
                                bestOffset = bottomEnd - selfCenterY;
                                found = true;
                            }
                            if (found) {
                                matchY = AlignmentSearchResult{bestOffset, {}};
                                endpointGuideActiveY = true;
                                endpointGuideCoordY = selfCenterY + bestOffset;
                                endpointGuideFromY = candidateX + matchX->offset;
                                endpointGuideToY = candidateX + width + matchX->offset;
                            } else if (gridWasInvalid && matchX) {
                                // Patch 11.5: see the Y-boosted branch above for the full explanation.
                                for (auto& g: matchX->guides) {
                                    g.isBoostedButFree = true;
                                }
                            }
                        } else {
                            // "Lock Y to start" (patch 8.6.8, point 1), mirrored for the X-boosted
                            // case: self's Y position should stay exactly where it was at mouseDown.
                            // Only reached when "Graduation assist" is enabled and a valid grid was
                            // found (see the condition above).
                            matchY = AlignmentSearchResult{this->snappedBounds.y - candidateY, {}};
                        }
                    }
                }
                this->activeBlueGridMarkers.clear();
                if (matchYIsBoosted && yBoostedTarget != nullptr) {
                    // Suppress patch 8.1's equidistant behavior on X unconditionally while Y is
                    // boosted, even if no same-size crossing line is found below (e.g. self is the
                    // first small line of its size on this big line) - the blue tier's own semantics
                    // should never be second-guessed by the generic equidistant search.
                    matchXIsBoosted = true;
                    if (settings->isGraduationAssistEnabled()) {
                        if (auto grid = computeBlueGridX(yBoostedTarget, candidateX + width / 2, height,
                                                          this->sourceLayer, excluded)) {
                            for (double pos: grid->markerPositions) {
                                this->activeBlueGridMarkers.push_back(
                                        BlueGridMarker{pos, grid->perpendicular, grid->markerHalfLength, true});
                            }
                            if (grid->forceOffset) {
                                matchX = AlignmentSearchResult{*grid->forceOffset - (candidateX + width / 2), {}};
                            }
                            // Patch 11.5: if the grid doesn't force an offset (e.g. only 2 lines so
                            // far - "indicative only" markers, per computeBlueGridX()'s own doc
                            // comment), matchX is deliberately left untouched here, rather than being
                            // nulled out - so a genuine ordinary-tier (pink/green) match already found
                            // on self's own axis is not silently discarded just because self happens
                            // to also be boosted on the other axis.
                        }
                    }
                }
                if (matchXIsBoosted && xBoostedTarget != nullptr) {
                    matchYIsBoosted = true;
                    if (settings->isGraduationAssistEnabled()) {
                        if (auto grid = computeBlueGridY(xBoostedTarget, candidateY + height / 2, width,
                                                          this->sourceLayer, excluded)) {
                            for (double pos: grid->markerPositions) {
                                this->activeBlueGridMarkers.push_back(
                                        BlueGridMarker{grid->perpendicular, pos, grid->markerHalfLength, false});
                            }
                            if (grid->forceOffset) {
                                matchY = AlignmentSearchResult{*grid->forceOffset - (candidateY + height / 2), {}};
                            }
                            // Patch 11.5: see the X-axis case above for the full explanation.
                        }
                    }
                }

                if (!matchXIsBoosted && settings->isEquidistantSnappingEnabled()) {
                    if (auto equidistantX = findEquidistantX(candidateX, width, candidateY, candidateY + height,
                                                              tolerance, this->sourceLayer, excluded, visibleRect)) {
                        if (!matchX || std::abs(equidistantX->offset) < std::abs(matchX->offset)) {
                            matchX = AlignmentSearchResult{equidistantX->offset, {*equidistantX}};
                        }
                    }
                }
                if (!matchYIsBoosted && settings->isEquidistantSnappingEnabled()) {
                    if (auto equidistantY = findEquidistantY(candidateY, height, candidateX, candidateX + width,
                                                              tolerance, this->sourceLayer, excluded, visibleRect)) {
                        if (!matchY || std::abs(equidistantY->offset) < std::abs(matchY->offset)) {
                            matchY = AlignmentSearchResult{equidistantY->offset, {*equidistantY}};
                        }
                    }
                }

                // Snap to the page's own horizontal center (accounting for a Lined background's
                // margin, if any). Competes with the ordinary X match on closeness, like equidistant
                // snapping does, but never overrides a boosted (blue) match.
                bool matchXIsBoostedForPageCenter = matchX && !matchX->guides.empty() && matchX->guides.front().isBoosted;
                if (!matchXIsBoostedForPageCenter && this->sourcePage && settings->isPageCenteringSnappingEnabled()) {
                    PageCenterInfo pageCenter = computePageCenterX(this->sourcePage.get());
                    double pageCenterOffset = pageCenter.centerX - (candidateX + width / 2.0);
                    if (std::abs(pageCenterOffset) < tolerance &&
                        (!matchX || std::abs(pageCenterOffset) < std::abs(matchX->offset))) {
                        AlignmentMatch pageMatch{pageCenterOffset,
                                                  pageCenter.centerX,
                                                  visibleRect.y,
                                                  visibleRect.y + visibleRect.height,
                                                  false,
                                                  false};
                        pageMatch.isPageCenter = true;
                        if (pageCenter.marginX) {
                            pageMatch.hasPageMargin = true;
                            pageMatch.pageMarginX = *pageCenter.marginX;
                        }
                        matchX = AlignmentSearchResult{pageCenterOffset, {pageMatch}};
                    }
                }

                // "Table center" (see findTableCenterX/Y()): only relevant when the moving selection is
                // a single Text, TexImage, or Image. Takes strict priority over whatever pink/green
                // match (ordinary tier, equidistant) already exists on its own axis - if found, it
                // fully replaces it, rather than competing on closeness like equidistant does. Never
                // overrides a boosted (blue) match; does not affect the other axis at all.
                auto selfElements = this->getElementsView();
                bool selfIsTableTarget = selfElements.size() == 1 &&
                                          (dynamic_cast<const Text*>(*selfElements.begin()) != nullptr ||
                                           dynamic_cast<const TexImage*>(*selfElements.begin()) != nullptr ||
                                           dynamic_cast<const Image*>(*selfElements.begin()) != nullptr);
                if (selfIsTableTarget && settings->isTableContentCenteringAssistEnabled()) {
                    bool matchXIsBoostedForTable = matchX && !matchX->guides.empty() && matchX->guides.front().isBoosted;
                    bool matchYIsBoostedForTable = matchY && !matchY->guides.empty() && matchY->guides.front().isBoosted;
                    if (!matchXIsBoostedForTable) {
                        if (auto tableX = findTableCenterX(candidateX, width, candidateY, candidateY + height,
                                                            tolerance, this->sourceLayer, excluded)) {
                            matchX = AlignmentSearchResult{tableX->offset, {*tableX}};
                        }
                    }
                    if (!matchYIsBoostedForTable) {
                        if (auto tableY = findTableCenterY(candidateY, height, candidateX, candidateX + width,
                                                            tolerance, this->sourceLayer, excluded)) {
                            matchY = AlignmentSearchResult{tableY->offset, {*tableY}};
                        }
                    }
                }

                if (matchX) {
                    dx += matchX->offset;
                    objectSnappedX = true;
                    this->activeGuidesX.clear();
                    for (auto& g: matchX->guides) {
                        this->activeGuidesX.push_back(
                                AlignmentGuide{g.coordinate, g.extentFrom, g.extentTo, g.isCenter, g.isBoosted, g.isTableCenter, g.selfIsCenter, g.otherIsCenter, g.selfOnFromSide, g.equidistantGaps, g.equidistantPlacement, g.isPageCenter, g.hasPageMargin, g.pageMarginX, g.isBoostedButFree});
                    }
                } else {
                    this->activeGuidesX.clear();
                }
                if (matchY) {
                    dy += matchY->offset;
                    objectSnappedY = true;
                    this->activeGuidesY.clear();
                    for (auto& g: matchY->guides) {
                        this->activeGuidesY.push_back(
                                AlignmentGuide{g.coordinate, g.extentFrom, g.extentTo, g.isCenter, g.isBoosted, g.isTableCenter, g.selfIsCenter, g.otherIsCenter, g.selfOnFromSide, g.equidistantGaps, g.equidistantPlacement, g.isPageCenter, g.hasPageMargin, g.pageMarginX, g.isBoostedButFree});
                    }
                } else {
                    this->activeGuidesY.clear();
                }

                // "Line-end anchors" (patch 8.6.5): push the self-shaped blue overlay guide(s), if
                // any were found above. Uses designated initializers so this compiles regardless of
                // how many extra trailing fields AlignmentGuide has picked up from other patches.
                if (endpointGuideActiveX) {
                    this->activeGuidesX.push_back(AlignmentGuide{.coordinate = endpointGuideCoordX,
                                                                  .from = endpointGuideFromX,
                                                                  .to = endpointGuideToX,
                                                                  .isCenter = false,
                                                                  .isBoosted = true});
                }
                if (endpointGuideActiveY) {
                    this->activeGuidesY.push_back(AlignmentGuide{.coordinate = endpointGuideCoordY,
                                                                  .from = endpointGuideFromY,
                                                                  .to = endpointGuideToY,
                                                                  .isCenter = false,
                                                                  .isBoosted = true});
                }
            }
        } else {
            this->activeGuidesX.clear();
            this->activeGuidesY.clear();
            this->activeBlueGridMarkers.clear();
            this->activeBoostedTarget = nullptr;
        }

        // find corner of reduced bounding box in rotated coordinate system closest to grabbing position
        double cx = this->snappedBounds.x;
        double cy = this->snappedBounds.y;
        if ((this->relMousePosRotX > this->snappedBounds.width / 2) ==
            (this->snappedBounds.width > 0)) {  // closer to the right side
            cx += this->snappedBounds.width;
        }
        if ((this->relMousePosRotY > this->snappedBounds.height / 2) ==
            (this->snappedBounds.height > 0)) {  // closer to the lower side
            cy += this->snappedBounds.height;
        }

        // compute corner of reduced bounding box in unmodified coordinate system closest to grabbing position
        cairo_matrix_t inv = this->cmatrix;
        cairo_matrix_invert(&inv);
        cx *= zoom;
        cy *= zoom;
        cairo_matrix_transform_point(&inv, &cx, &cy);
        cx /= zoom;
        cy /= zoom;

        // compute position where unsnapped corner would move
        Point p = Point(cx + dx, cy + dy);

        // snap this corner to the grid - but not on an axis where an object-alignment guide already
        // snapped it precisely above, or the grid could nudge it slightly off that exact alignment.
        if (objectSnappedX && objectSnappedY) {
            // both axes already precisely aligned to another object; leave p untouched
        } else if (objectSnappedX) {
            p.y = snappingHandler.snapVertically(p.y, alt);
        } else if (objectSnappedY) {
            p.x = snappingHandler.snapHorizontally(p.x, alt);
        } else {
            p = snappingHandler.snapToGrid(p, alt);
        }

        // move
        if (!this->edgePanInhibitNext) {
            double moveDx = p.x - cx;
            double moveDy = p.y - cy;
            // Patch 15.2: possibly adjusts the move so an arrowhead's tip lands on the nearest point
            // of another stroke's path - a no-op for any other kind of selection.
            snapArrowHeadTip(moveDx, moveDy);
            moveSelection(moveDx, moveDy);
            this->setEdgePan(true);
        } else {
            this->edgePanInhibitNext = false;
        }
    } else if (this->mouseDownType == CURSOR_SELECTION_ROTATE && supportRotation) {  // catch rotation here
        double rdx = mouseX / zoom - this->snappedBounds.x - this->snappedBounds.width / 2;
        double rdy = mouseY / zoom - this->snappedBounds.y - this->snappedBounds.height / 2;

        double angle = atan2(rdy, rdx);
        this->rotation = angle;
        this->view->getXournal()->getCursor()->setRotationAngle(180 / M_PI * angle);
    } else {
        // Translate mouse position into rotated coordinate system:
        double rx = mouseX;
        double ry = mouseY;
        cairo_matrix_transform_point(&this->cmatrix, &rx, &ry);
        rx /= zoom;
        ry /= zoom;

        double minSize = MINPIXSIZE / zoom;

        // store pull direction value
        int xSide = 0;
        int ySide = 0;
        if (this->mouseDownType == CURSOR_SELECTION_TOP_LEFT) {
            xSide = -1;
            ySide = -1;
        } else if (this->mouseDownType == CURSOR_SELECTION_TOP_RIGHT) {
            xSide = 1;
            ySide = -1;
        } else if (this->mouseDownType == CURSOR_SELECTION_BOTTOM_LEFT) {
            xSide = -1;
            ySide = 1;
        } else if (this->mouseDownType == CURSOR_SELECTION_BOTTOM_RIGHT) {
            xSide = 1;
            ySide = 1;
        } else if (this->mouseDownType == CURSOR_SELECTION_TOP) {
            ySide = -1;
        } else if (this->mouseDownType == CURSOR_SELECTION_BOTTOM) {
            ySide = 1;
        } else if (this->mouseDownType == CURSOR_SELECTION_LEFT) {
            xSide = -1;
        } else if (this->mouseDownType == CURSOR_SELECTION_RIGHT) {
            xSide = 1;
        }
        // sanity check
        if (xSide || ySide) {
            // get normalized direction vector for input interpretation (dependent on aspect ratio)
            double diag = hypot(xSide * this->width, ySide * this->height);
            double nx = xSide * this->width / diag;
            double ny = ySide * this->height / diag;

            int xMul = (xSide + 1) / 2;
            int yMul = (ySide + 1) / 2;
            double xOffset =
                    (rx - this->x) - this->width * xMul;  // x-offset from corner/side that is used for resizing
            double yOffset =
                    (ry - this->y) - this->height * yMul;  // y-offset from corner/side that is used for resizing

            // calculate scale factor using dot product
            double f = (xOffset * nx + yOffset * ny + diag) / diag;
            f = std::copysign(std::max(std::abs(f), minSize / std::min(std::abs(this->width), std::abs(this->height))),
                              f);
            if (supportMirroring || f > 0) {
                scaleShift(xSide ? f : 1, ySide ? f : 1, xSide == -1, ySide == -1);

                // in each case first scale without snapping consideration then snap
                // take care that wSnap and hSnap are not too small
                double snappedX =
                        snappingHandler.snapHorizontally(this->snappedBounds.x + this->snappedBounds.width * xMul, alt);
                double snappedY =
                        snappingHandler.snapVertically(this->snappedBounds.y + this->snappedBounds.height * yMul, alt);
                double dx = snappedX - this->snappedBounds.x - this->snappedBounds.width * xMul;
                double dy = snappedY - this->snappedBounds.y - this->snappedBounds.height * yMul;
                double fx = (std::abs(this->snappedBounds.width) > minSize) ?
                                    (this->snappedBounds.width + dx * xSide) / this->snappedBounds.width :
                                    1;
                double fy = (std::abs(this->snappedBounds.height) > minSize) ?
                                    (this->snappedBounds.height + dy * ySide) / this->snappedBounds.height :
                                    1;
                f = (((std::abs(dx) < std::abs(dy)) && (fx != 1)) || fy == 1) ? fx : fy;
                f = (std::abs(this->width) * std::abs(f) < minSize || std::abs(this->height) * std::abs(f) < minSize) ?
                            1 :
                            f;
                scaleShift(xSide ? f : 1, ySide ? f : 1, xSide == -1, ySide == -1);

                this->view->getXournal()->getCursor()->setMirror(this->width * this->height < 0);
            }
        }
    }

    this->view->getXournal()->repaintSelection();

    if (this->mouseDownType == CURSOR_SELECTION_MOVE) {
        XojPageView* v = getPageViewUnderCursor();

        if (v && v != this->view) {
            XournalView* xournal = this->view->getXournal();
            const auto pageNr = xournal->getControl()->getDocument()->indexOf(v->getPage());

            xournal->pageSelected(pageNr);

            translateToView(v);
        }
    }
}

// scales with scale factors fx and fy fixing the corner of the reduced bounding box defined by changeLeft and
// changeTop
void EditSelection::scaleShift(double fx, double fy, bool changeLeft, bool changeTop) {
    double dx = (changeLeft) ? this->snappedBounds.width * (1 - fx) : 0;
    double dy = (changeTop) ? this->snappedBounds.height * (1 - fy) : 0;
    this->width *= fx;
    this->height *= fy;
    this->snappedBounds.width *= fx;
    this->snappedBounds.height *= fy;

    this->x += dx + (this->x - this->snappedBounds.x) * (fx - 1);
    this->y += dy + (this->y - this->snappedBounds.y) * (fy - 1);
    this->snappedBounds.x += dx;
    this->snappedBounds.y += dy;

    // compute new rotation center
    double cx = this->snappedBounds.x + this->snappedBounds.width / 2;
    double cy = this->snappedBounds.y + this->snappedBounds.height / 2;
    // transform it back with old rotation center
    double zoom = this->view->getXournal()->getZoom();
    double cxRot = cx * zoom;
    double cyRot = cy * zoom;
    cairo_matrix_t inv = this->cmatrix;
    cairo_matrix_invert(&inv);
    cairo_matrix_transform_point(&inv, &cxRot, &cyRot);
    cxRot /= zoom;
    cyRot /= zoom;
    // move to compensate for changed rotation centers
    moveSelection(cxRot - cx, cyRot - cy);
}

auto EditSelection::getPageViewUnderCursor() -> XojPageView* {
    double zoom = view->getXournal()->getZoom();

    // get grabbing hand position
    auto p = this->view->getPixelPosition();
    double hx = p.x + (this->snappedBounds.x + this->relMousePosX) * zoom;
    double hy = p.y + (this->snappedBounds.y + this->relMousePosY) * zoom;


    Layout* layout = this->view->getXournal()->getLayout();
    XojPageView* v = layout->getPageViewAt(static_cast<int>(hx), static_cast<int>(hy));

    return v;
}

/**
 * Translate all coordinates which are relative to the current view to the new view,
 * and set the attribute view to the new view
 */
void EditSelection::translateToView(XojPageView* v) {
    double zoom = view->getXournal()->getZoom();

    double ox = this->snappedBounds.x - this->x;
    double oy = this->snappedBounds.y - this->y;

    auto diff = this->view->getPixelPosition() - v->getPixelPosition();

    this->x += diff.x / zoom;
    this->y += diff.y / zoom;
    this->snappedBounds.x = this->x + ox;
    this->snappedBounds.y = this->y + oy;

    this->view = v;
}

void EditSelection::copySelection() {
    // clone elements in the insert order
    auto const& orig = getInsertionOrder();
    InsertionOrder clonedInsertionOrder;
    clonedInsertionOrder.reserve(orig.size());
    for (const auto& [e, index]: orig) {
        clonedInsertionOrder.emplace_back(e->clone(), index);
    }

    // apply transformations and add to layer
    finalizeSelection();

    // restore insert order
    contents->replaceInsertionOrder(std::move(clonedInsertionOrder));

    // add undo action
    PageRef page = this->view->getPage();
    Layer* layer = page->getSelectedLayer();
    undo->addUndoAction(std::make_unique<InsertsUndoAction>(page, layer, getElementsView().clone()));
}

/**
 * If the selection should moved (or rescaled)
 */
auto EditSelection::isMoving() const -> bool { return this->mouseDownType != CURSOR_SELECTION_NONE; }

auto EditSelection::isDeleting() const -> bool { return this->mouseDownType == CURSOR_SELECTION_DELETE; }


/**
 * Move the selection
 */

void EditSelection::updateMatrix() {
    double zoom = this->view->getXournal()->getZoom();
    // store rotation matrix for pointer use; the center of the rotation is the center of the bounding box
    double rx = (this->snappedBounds.x + this->snappedBounds.width / 2) * zoom;
    double ry = (this->snappedBounds.y + this->snappedBounds.height / 2) * zoom;

    cairo_matrix_init_identity(&this->cmatrix);
    cairo_matrix_translate(&this->cmatrix, rx, ry);
    cairo_matrix_rotate(&this->cmatrix, -this->rotation);
    cairo_matrix_translate(&this->cmatrix, -rx, -ry);
}

void EditSelection::moveSelection(double dx, double dy, bool addMoveUndo) {
    this->x += dx;
    this->y += dy;
    this->snappedBounds.x += dx;
    this->snappedBounds.y += dy;

    updateMatrix();

    if (addMoveUndo) {
        XojPageView* v = getPageViewUnderCursor();

        if (v && v != this->view) {
            XournalView* xournal = this->view->getXournal();
            const auto pageNr = xournal->getControl()->getDocument()->indexOf(v->getPage());

            xournal->pageSelected(pageNr);

            translateToView(v);
        }
        this->contents->updateContent(this->getRect(), this->snappedBounds, this->rotation, this->preserveAspectRatio,
                                      this->view->getPage()->getSelectedLayer(), this->view->getPage(), this->undo,
                                      CURSOR_SELECTION_MOVE);
    }

    this->view->getXournal()->repaintSelection();
}

void EditSelection::setEdgePan(bool pan) {
    if (pan && !this->edgePanHandler) {
        this->edgePanHandler =
                g_timeout_add(1000 / PAN_TIMER_RATE, xoj::util::wrap_v<EditSelection::handleEdgePan>, this);
    } else if (!pan) {
        this->edgePanHandler.cancel();
        this->edgePanInhibitNext = false;
    }
}

bool EditSelection::isEdgePanning() const { return this->edgePanHandler; }

bool EditSelection::handleEdgePan(EditSelection* self) {
    if (self->view->getXournal()->getControl()->getZoomControl()->isZoomPresentationMode()) {
        self->edgePanHandler.consume();
        self->edgePanInhibitNext = false;
        return false;
    }


    Layout* layout = self->view->getXournal()->getLayout();
    const Settings* const settings = self->getView()->getXournal()->getControl()->getSettings();
    const double zoom = self->view->getXournal()->getZoom();

    // Helper function to compute scroll amount for a single dimension, based on visible region and selection bbox
    const auto computeScrollAmt = [&](double visMin, double visLen, double bboxMin, double bboxLen, double layoutSize,
                                      double relMousePos) -> double {
        const bool belowMin = bboxMin < visMin;
        const bool aboveMax = bboxMin + bboxLen > visMin + visLen;
        const double visMax = visMin + visLen;
        const double bboxMax = bboxMin + bboxLen;

        const bool isLargeSelection = bboxLen > visLen;
        const auto centerVis = (visMin + visLen / 2);
        const auto mouseDiff = (bboxMin + relMousePos * zoom - centerVis);

        // Scroll amount multiplier
        double mult = 0.0;

        const double maxMult = settings->getEdgePanMaxMult();
        int panDir = 0;

        // If the selection is larger than the view, scroll based on mouse position relative to the center of the
        // visible view Otherwise calculate bonus scroll amount due to proportion of selection out of view.
        if (isLargeSelection) {
            mult = maxMult * std::abs(mouseDiff) / (visLen);
            if (mouseDiff > 0.1 * visLen / 2.0) {
                panDir = 1;
            } else if (mouseDiff < -0.1 * visLen / 2.0) {
                panDir = -1;
            }
        } else {
            if (aboveMax) {
                panDir = 1;
                mult = maxMult * std::min(bboxLen, bboxMax - visMax) / bboxLen;
            } else if (belowMin) {
                panDir = -1;
                mult = maxMult * std::min(bboxLen, visMin - bboxMin) / bboxLen;
            }
        }

        // Base amount to translate selection (in document coordinates) per timer tick
        const double panSpeed = settings->getEdgePanSpeed();
        const double translateAmt = visLen * panSpeed / (100.0 * PAN_TIMER_RATE);

        // Amount to scroll the visible area by (in layout coordinates), accounting for multiplier
        double layoutScroll = zoom * panDir * (translateAmt * mult);

        // If scrolling past layout boundaries, clamp scroll amount to boundary
        if (visMin + layoutScroll < 0) {
            layoutScroll = -visMin;
        } else if (visMax + layoutScroll > layoutSize) {
            layoutScroll = std::max(0.0, layoutSize - visMax);
        }

        return layoutScroll;
    };
    // Compute scroll (for layout) and translation (for selection) for x and y
    const int layoutWidth = layout->getTotalPixelWidth();
    const int layoutHeight = layout->getTotalPixelHeight();
    const auto visRect = layout->getVisibleRect();
    const auto bbox = self->getBoundingBoxInView();
    const auto layoutScrollX =
            computeScrollAmt(visRect.x, visRect.width, bbox.x, bbox.width, layoutWidth, self->relMousePosX);
    const auto layoutScrollY =
            computeScrollAmt(visRect.y, visRect.height, bbox.y, bbox.height, layoutHeight, self->relMousePosY);
    const auto translateX = layoutScrollX / zoom;
    const auto translateY = layoutScrollY / zoom;

    // Perform the scrolling
    if (self->isMoving() && (layoutScrollX != 0.0 || layoutScrollY != 0.0)) {
        layout->scrollRelative(layoutScrollX, layoutScrollY);  // May create a page
        self->moveSelection(translateX, translateY);

        if (XojPageView* v = self->getPageViewUnderCursor(); v && v != self->view) {
            XournalView* xournal = self->view->getXournal();
            xournal->pageSelected(xournal->getControl()->getDocument()->indexOf(v->getPage()));

            self->translateToView(v);
        }

        // To prevent the selection from jumping and to reduce jitter, block the selection movement triggered by user
        // input
        self->edgePanInhibitNext = true;

        return true;
    } else {
        // No panning, so disable the timer.
        self->edgePanHandler.consume();
        self->edgePanInhibitNext = false;

        return false;
    }
}

auto EditSelection::getBoundingBoxInView() const -> Rectangle<double> {
    auto viewpos = this->view->getPixelPosition();
    double zoom = this->view->getXournal()->getZoom();

    double sin = std::sin(this->rotation);
    double cos = std::cos(this->rotation);
    double w = std::abs(this->width * cos) + std::abs(this->height * sin);
    double h = std::abs(this->width * sin) + std::abs(this->height * cos);
    double cx = this->x + this->width / 2.0;
    double cy = this->y + this->height / 2.0;
    double minx = cx - w / 2.0;
    double miny = cy - h / 2.0;

    return {viewpos.x + minx * zoom, viewpos.y + miny * zoom, w * zoom, h * zoom};
}

void EditSelection::ensureWithinVisibleArea() {
    const Rectangle<double> viewRect = this->getBoundingBoxInView();
    // need to modify this to take into account the position
    // of the object, plus typecast because XojPageView takes ints
    this->view->getXournal()->ensureRectIsVisible(static_cast<int>(viewRect.x), static_cast<int>(viewRect.y),
                                                  static_cast<int>(viewRect.width), static_cast<int>(viewRect.height));
}

/**
 * Get the cursor type for the current position (if 0 then the default cursor should be used)
 */
auto EditSelection::getSelectionTypeForPos(double x, double y, double zoom) -> CursorSelectionType {
    double x1 = getXOnView() * zoom;
    double x2 = x1 + this->width * zoom;
    double y1 = getYOnView() * zoom;
    double y2 = y1 + this->height * zoom;
    double xmin = std::min(x1, x2);
    double xmax = std::max(x1, x2);
    double ymin = std::min(y1, y2);
    double ymax = std::max(y1, y2);

    cairo_matrix_transform_point(&this->cmatrix, &x, &y);


    const int EDGE_PADDING = (this->btnWidth / 2) + 2;
    const int BORDER_PADDING = (this->btnWidth / 2);

    if (x1 - EDGE_PADDING <= x && x <= x1 + EDGE_PADDING && y1 - EDGE_PADDING <= y && y <= y1 + EDGE_PADDING) {
        return CURSOR_SELECTION_TOP_LEFT;
    }

    if (x2 - EDGE_PADDING <= x && x <= x2 + EDGE_PADDING && y1 - EDGE_PADDING <= y && y <= y1 + EDGE_PADDING) {
        return CURSOR_SELECTION_TOP_RIGHT;
    }

    if (x1 - EDGE_PADDING <= x && x <= x1 + EDGE_PADDING && y2 - EDGE_PADDING <= y && y <= y2 + EDGE_PADDING) {
        return CURSOR_SELECTION_BOTTOM_LEFT;
    }

    if (x2 - EDGE_PADDING <= x && x <= x2 + EDGE_PADDING && y2 - EDGE_PADDING <= y && y <= y2 + EDGE_PADDING) {
        return CURSOR_SELECTION_BOTTOM_RIGHT;
    }

    if (xmin - (DELETE_PADDING + this->btnWidth) - BORDER_PADDING <= x &&
        x <= xmin - (DELETE_PADDING + this->btnWidth) + BORDER_PADDING && y1 - BORDER_PADDING <= y &&
        y <= y1 + BORDER_PADDING) {
        return CURSOR_SELECTION_DELETE;
    }


    if (supportRotation && xmax - BORDER_PADDING + ROTATE_PADDING + this->btnWidth <= x &&
        x <= xmax + BORDER_PADDING + ROTATE_PADDING + this->btnWidth && (y2 + y1) / 2 - 4 - BORDER_PADDING <= y &&
        (y2 + y1) / 2 + 4 + BORDER_PADDING >= y) {
        return CURSOR_SELECTION_ROTATE;
    }

    if (!this->preserveAspectRatio) {
        if (xmin <= x && x <= xmax) {
            if (y1 - BORDER_PADDING <= y && y <= y1 + BORDER_PADDING) {
                return CURSOR_SELECTION_TOP;
            }

            if (y2 - BORDER_PADDING <= y && y <= y2 + BORDER_PADDING) {
                return CURSOR_SELECTION_BOTTOM;
            }
        }

        if (ymin <= y && y <= ymax) {
            if (x1 - BORDER_PADDING <= x && x <= x1 + BORDER_PADDING) {
                return CURSOR_SELECTION_LEFT;
            }

            if (x2 - BORDER_PADDING <= x && x <= x2 + BORDER_PADDING) {
                return CURSOR_SELECTION_RIGHT;
            }
        }
    }

    if (xmin <= x && x <= xmax && ymin <= y && y <= ymax) {
        return CURSOR_SELECTION_MOVE;
    }

    return CURSOR_SELECTION_NONE;
}

/**
 * Paints the selection to cr, with the given zoom factor. The coordinates of cr
 * should be relative to the provided view by getView() (use translateEvent())
 */
/**
 * Draws a double-headed arrow from (x1, y1) to (x2, y2) (already in screen/pixel coordinates, i.e.
 * pre-multiplied by zoom) on `cr`, using whatever source color/line width is currently set. Used to
 * illustrate an equidistant ("equal spacing") match - see findEquidistantX/Y() and paint().
 */
static void drawDoubleArrow(cairo_t* cr, double x1, double y1, double x2, double y2) {
    constexpr double ARROW_HEAD_LENGTH_PX = 7.0;
    constexpr double ARROW_HEAD_ANGLE = M_PI / 7.0;  // ~25 degrees between each wing and the shaft

    cairo_move_to(cr, x1, y1);
    cairo_line_to(cr, x2, y2);
    cairo_stroke(cr);

    double angle = std::atan2(y2 - y1, x2 - x1);

    // Head at (x1, y1), wings pointing back along the shaft (towards (x2, y2)'s opposite direction).
    double back1 = angle + M_PI;
    cairo_move_to(cr, x1, y1);
    cairo_line_to(cr, x1 + ARROW_HEAD_LENGTH_PX * std::cos(back1 - ARROW_HEAD_ANGLE),
                  y1 + ARROW_HEAD_LENGTH_PX * std::sin(back1 - ARROW_HEAD_ANGLE));
    cairo_move_to(cr, x1, y1);
    cairo_line_to(cr, x1 + ARROW_HEAD_LENGTH_PX * std::cos(back1 + ARROW_HEAD_ANGLE),
                  y1 + ARROW_HEAD_LENGTH_PX * std::sin(back1 + ARROW_HEAD_ANGLE));

    // Head at (x2, y2), wings pointing back along the shaft towards (x1, y1).
    double back2 = angle;
    cairo_move_to(cr, x2, y2);
    cairo_line_to(cr, x2 - ARROW_HEAD_LENGTH_PX * std::cos(back2 - ARROW_HEAD_ANGLE),
                  y2 - ARROW_HEAD_LENGTH_PX * std::sin(back2 - ARROW_HEAD_ANGLE));
    cairo_move_to(cr, x2, y2);
    cairo_line_to(cr, x2 - ARROW_HEAD_LENGTH_PX * std::cos(back2 + ARROW_HEAD_ANGLE),
                  y2 - ARROW_HEAD_LENGTH_PX * std::sin(back2 + ARROW_HEAD_ANGLE));
    cairo_stroke(cr);
}

void EditSelection::paint(cairo_t* cr, double zoom) {
    double x = this->x;
    double y = this->y;


    if (std::abs(this->rotation) > std::numeric_limits<double>::epsilon()) {
        this->rotation = snappingHandler.snapAngle(this->rotation, false);


        double rx = (snappedBounds.x + snappedBounds.width / 2) * zoom;
        double ry = (snappedBounds.y + snappedBounds.height / 2) * zoom;

        cairo_translate(cr, rx, ry);
        cairo_rotate(cr, this->rotation);

        // Draw the rotation point for debugging
        // cairo_set_source_rgb(cr, 0, 1, 0);
        // cairo_rectangle(cr, 0, 0, 10, 10);
        // cairo_stroke(cr);

        cairo_translate(cr, -rx, -ry);
    }
    this->contents->paint(cr, x, y, this->rotation, this->width, this->height, zoom);

    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    // Smart alignment guides: a bounded line connecting the moving selection to whichever element(s)
    // it is currently aligned with. Pink for an edge alignment, green if either matched anchor was a
    // center point, blue for the special "small stroke crossing a big perpendicular stroke" case.
    if (!this->activeGuidesX.empty() || !this->activeGuidesY.empty()) {
        cairo_save(cr);
        cairo_set_line_width(cr, 1.5);
        cairo_set_dash(cr, nullptr, 0, 0);

        for (auto& guide: this->activeGuidesX) {
            double gx = guide.coordinate * zoom;
            if (guide.isBoosted) {
                if (guide.isBoostedButFree) {
                    cairo_set_source_rgb(cr, 0.9, 0.1, 0.1);  // red: boosted crossing shown, but
                                                               // Graduation assist can't lock here
                                                               // (patch 11.5, see patch 11.3)
                } else {
                    cairo_set_source_rgb(cr, 0.0, 0.55, 1.0);  // vivid electric blue
                }
                cairo_move_to(cr, gx, guide.from * zoom);
                cairo_line_to(cr, gx, guide.to * zoom);
                cairo_stroke(cr);
            } else if (guide.isPageCenter) {
                cairo_set_source_rgb(cr, 0.75, 0.75, 0.75);  // light gray
                cairo_move_to(cr, gx, guide.from * zoom);
                cairo_line_to(cr, gx, guide.to * zoom);
                cairo_stroke(cr);
                if (guide.hasPageMargin) {
                    double mx = guide.pageMarginX * zoom;
                    cairo_move_to(cr, mx, guide.from * zoom);
                    cairo_line_to(cr, mx, guide.to * zoom);
                    cairo_stroke(cr);
                }
            } else if (!guide.equidistantGaps.empty()) {
                cairo_set_source_rgb(cr, 1.0, 0.0, 0.8);  // bright pink
                double py = guide.equidistantPlacement * zoom;
                for (auto& [gapFrom, gapTo]: guide.equidistantGaps) {
                    drawDoubleArrow(cr, gapFrom * zoom, py, gapTo * zoom, py);
                }
            } else {
                double mid = (guide.from + guide.to) / 2 * zoom;
                bool firstHalfIsCenter = guide.selfOnFromSide ? guide.selfIsCenter : guide.otherIsCenter;
                bool secondHalfIsCenter = guide.selfOnFromSide ? guide.otherIsCenter : guide.selfIsCenter;
                cairo_set_source_rgb(cr, firstHalfIsCenter ? 0.0 : 1.0, firstHalfIsCenter ? 0.8 : 0.0,
                                     firstHalfIsCenter ? 0.2 : 0.8);
                cairo_move_to(cr, gx, guide.from * zoom);
                cairo_line_to(cr, gx, mid);
                cairo_stroke(cr);
                cairo_set_source_rgb(cr, secondHalfIsCenter ? 0.0 : 1.0, secondHalfIsCenter ? 0.8 : 0.0,
                                     secondHalfIsCenter ? 0.2 : 0.8);
                cairo_move_to(cr, gx, mid);
                cairo_line_to(cr, gx, guide.to * zoom);
                cairo_stroke(cr);
            }
        }
        for (auto& guide: this->activeGuidesY) {
            double gy = guide.coordinate * zoom;
            if (guide.isBoosted) {
                if (guide.isBoostedButFree) {
                    cairo_set_source_rgb(cr, 0.9, 0.1, 0.1);  // red: see the activeGuidesX loop above
                } else {
                    cairo_set_source_rgb(cr, 0.0, 0.55, 1.0);  // vivid electric blue
                }
                cairo_move_to(cr, guide.from * zoom, gy);
                cairo_line_to(cr, guide.to * zoom, gy);
                cairo_stroke(cr);
            } else if (!guide.equidistantGaps.empty()) {
                cairo_set_source_rgb(cr, 1.0, 0.0, 0.8);  // bright pink
                double px = guide.equidistantPlacement * zoom;
                for (auto& [gapFrom, gapTo]: guide.equidistantGaps) {
                    drawDoubleArrow(cr, px, gapFrom * zoom, px, gapTo * zoom);
                }
            } else {
                double mid = (guide.from + guide.to) / 2 * zoom;
                bool firstHalfIsCenter = guide.selfOnFromSide ? guide.selfIsCenter : guide.otherIsCenter;
                bool secondHalfIsCenter = guide.selfOnFromSide ? guide.otherIsCenter : guide.selfIsCenter;
                cairo_set_source_rgb(cr, firstHalfIsCenter ? 0.0 : 1.0, firstHalfIsCenter ? 0.8 : 0.0,
                                     firstHalfIsCenter ? 0.2 : 0.8);
                cairo_move_to(cr, guide.from * zoom, gy);
                cairo_line_to(cr, mid, gy);
                cairo_stroke(cr);
                cairo_set_source_rgb(cr, secondHalfIsCenter ? 0.0 : 1.0, secondHalfIsCenter ? 0.8 : 0.0,
                                     secondHalfIsCenter ? 0.2 : 0.8);
                cairo_move_to(cr, mid, gy);
                cairo_line_to(cr, guide.to * zoom, gy);
                cairo_stroke(cr);
            }
        }
        cairo_restore(cr);
    }

    // "Blue grid" markers (see computeBlueGridX/Y() in EditSelection.cpp): short segments, parallel
    // to the moving object's own small line/arrow, at each candidate position along the big line it
    // is boost-snapped to.
    if (!this->activeBlueGridMarkers.empty()) {
        cairo_save(cr);
        cairo_set_line_width(cr, 1.5);
        cairo_set_dash(cr, nullptr, 0, 0);
        cairo_set_source_rgb(cr, 0.0, 0.55, 1.0);  // vivid electric blue, matching the boosted tier
        // Shift the whole grid preview along its own axis based on how the CURRENT zone differs from
        // the STARTING zone (the one self was already in when this drag began - see
        // EditSelection::mouseDown()/computeStartingZone()): delta = (current - starting) * halfLength,
        // per line. This matches, for example, Middle -> Top shifting everything by -halfLength (half
        // the line's own length, toward the "negative" direction), and Below -> Top by a full length.
        for (auto& marker: this->activeBlueGridMarkers) {
            double shift = (this->activeBoostedZone - this->startingBoostedZone) * marker.halfLength * zoom;
            double mx = marker.x * zoom;
            double my = marker.y * zoom;
            double half = marker.halfLength * zoom;
            if (marker.isVertical) {
                double shiftedY = my + shift;
                cairo_move_to(cr, mx, shiftedY - half);
                cairo_line_to(cr, mx, shiftedY + half);
            } else {
                double shiftedX = mx + shift;
                cairo_move_to(cr, shiftedX - half, my);
                cairo_line_to(cr, shiftedX + half, my);
            }
            cairo_stroke(cr);
        }
        cairo_restore(cr);
    }

    // "Table center" guides (see findTableCenterX/Y()) always render on top in yellow, regardless of
    // how the main guide loop above colored them (they also satisfy isCenter, so that loop draws them
    // too - this separate pass paints over in yellow, giving them priority on their axis without
    // needing to touch that loop's own, more intricate color-selection logic).
    if (!this->activeGuidesX.empty() || !this->activeGuidesY.empty()) {
        cairo_save(cr);
        cairo_set_line_width(cr, 1.5);
        cairo_set_dash(cr, nullptr, 0, 0);
        cairo_set_source_rgb(cr, 0.9, 0.75, 0.0);  // gold/yellow
        for (auto& guide: this->activeGuidesX) {
            if (!guide.isTableCenter) {
                continue;
            }
            double gx = guide.coordinate * zoom;
            cairo_move_to(cr, gx, guide.from * zoom);
            cairo_line_to(cr, gx, guide.to * zoom);
            cairo_stroke(cr);
        }
        for (auto& guide: this->activeGuidesY) {
            if (!guide.isTableCenter) {
                continue;
            }
            double gy = guide.coordinate * zoom;
            cairo_move_to(cr, guide.from * zoom, gy);
            cairo_line_to(cr, guide.to * zoom, gy);
            cairo_stroke(cr);
        }
        cairo_restore(cr);
    }

    GdkRGBA selectionColor = view->getSelectionColor();

    // set the line always the same size on display
    cairo_set_line_width(cr, 1);

    const std::vector<double> dashes = {10.0, 10.0};
    Util::cairo_set_dash_from_vector(cr, dashes, 0);
    gdk_cairo_set_source_rgba(cr, &selectionColor);

    cairo_rectangle(cr, std::min(x, x + width) * zoom, std::min(y, y + height) * zoom, std::abs(width) * zoom,
                    std::abs(height) * zoom);

    // for debugging
    // cairo_rectangle(cr, snappedBounds.x * zoom, snappedBounds.y * zoom, snappedBounds.width * zoom,
    // snappedBounds.height * zoom);

    cairo_stroke_preserve(cr);
    auto applied = GdkRGBA{selectionColor.red, selectionColor.green, selectionColor.blue, 0.3};
    gdk_cairo_set_source_rgba(cr, &applied);
    cairo_fill(cr);

    ToolHandler* toolHandler = view->getXournal()->getControl()->getToolHandler();
    if (toolHandler->getToolType() != TOOL_HAND) {
        cairo_set_dash(cr, nullptr, 0, 0);
        if (!this->preserveAspectRatio) {
            // top
            drawAnchorRect(cr, x + width / 2, y, zoom);
            // bottom
            drawAnchorRect(cr, x + width / 2, y + height, zoom);
            // left
            drawAnchorRect(cr, x, y + height / 2, zoom);
            // right
            drawAnchorRect(cr, x + width, y + height / 2, zoom);

            if (supportRotation) {
                // rotation handle
                drawAnchorRotation(cr,
                                   std::min(x, x + width) + std::abs(width) + (ROTATE_PADDING + this->btnWidth) / zoom,
                                   y + height / 2, zoom);
            }
        }

        // top left
        drawAnchorRect(cr, x, y, zoom);
        // top right
        drawAnchorRect(cr, x + width, y, zoom);
        // bottom left
        drawAnchorRect(cr, x, y + height, zoom);
        // bottom right
        drawAnchorRect(cr, x + width, y + height, zoom);

        drawDeleteRect(cr, std::min(x, x + width) - (DELETE_PADDING + this->btnWidth) / zoom, y, zoom);
    }
}

void EditSelection::drawAnchorRotation(cairo_t* cr, double x, double y, double zoom) {
    GdkRGBA selectionColor = view->getSelectionColor();
    gdk_cairo_set_source_rgba(cr, &selectionColor);
    cairo_rectangle(cr, x * zoom - (this->btnWidth / 2), y * zoom - (this->btnWidth / 2), this->btnWidth,
                    this->btnWidth);
    cairo_stroke_preserve(cr);
    cairo_set_source_rgb(cr, 1, 0, 0);
    cairo_fill(cr);
}

/**
 * draws an idicator where you can scale the selection
 */
void EditSelection::drawAnchorRect(cairo_t* cr, double x, double y, double zoom) {
    GdkRGBA selectionColor = view->getSelectionColor();
    gdk_cairo_set_source_rgba(cr, &selectionColor);
    cairo_rectangle(cr, x * zoom - (this->btnWidth / 2), y * zoom - (this->btnWidth / 2), this->btnWidth,
                    this->btnWidth);
    cairo_stroke_preserve(cr);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_fill(cr);
}


/**
 * draws an idicator where you can delete the selection
 */
void EditSelection::drawDeleteRect(cairo_t* cr, double x, double y, double zoom) const {
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_rectangle(cr, x * zoom - (this->btnWidth / 2), y * zoom - (this->btnWidth / 2), this->btnWidth,
                    this->btnWidth);
    cairo_stroke(cr);
    cairo_set_source_rgb(cr, 1, 0, 0);
    cairo_move_to(cr, x * zoom - (this->btnWidth / 2), y * zoom - (this->btnWidth / 2));
    cairo_rel_move_to(cr, this->btnWidth, 0);
    cairo_rel_line_to(cr, -this->btnWidth, this->btnWidth);
    cairo_rel_move_to(cr, this->btnWidth, 0);
    cairo_rel_line_to(cr, -this->btnWidth, -this->btnWidth);
    cairo_stroke(cr);
}


auto EditSelection::getView() -> XojPageView* { return this->view; }

void EditSelection::serialize(ObjectOutputStream& out) const {
    out.writeObject("EditSelection");

    out.writeDouble(this->x);
    out.writeDouble(this->y);
    out.writeDouble(this->width);
    out.writeDouble(this->height);

    out.writeDouble(this->snappedBounds.x);
    out.writeDouble(this->snappedBounds.y);
    out.writeDouble(this->snappedBounds.width);
    out.writeDouble(this->snappedBounds.height);

    out.writeDouble(this->rotation);

    this->contents->serialize(out);
    out.endObject();

    out.writeInt(static_cast<int>(this->getInsertionOrder().size()));
    for (const Element* e: this->getElementsView()) {
        e->serialize(out);
    }
}

void EditSelection::readSerialized(ObjectInputStream& in) {
    in.readObject("EditSelection");
    this->x = in.readDouble();
    this->y = in.readDouble();
    this->width = in.readDouble();
    this->height = in.readDouble();

    double xSnap = in.readDouble();
    double ySnap = in.readDouble();
    double wSnap = in.readDouble();
    double hSnap = in.readDouble();
    this->snappedBounds = Rectangle<double>{xSnap, ySnap, wSnap, hSnap};

    this->rotation = in.readDouble();

    this->contents =
            std::make_unique<EditSelectionContents>(xoj::util::Rectangle<double>(), xoj::util::Rectangle<double>(),
                                                    this->sourcePage, this->sourceLayer, this->view);
    this->contents->readSerialized(in);

    in.endObject();
}
