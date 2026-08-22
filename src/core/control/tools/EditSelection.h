/*
 * Xournal++
 *
 * A selection for editing, every selection (Rect, Lasso...) is
 * converted to this one if the selection is finished
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <array>
#include <memory>  // for unique_ptr
#include <optional>
#include <string>
#include <utility>  // for pair
#include <vector>   // for vector

#include <cairo.h>  // for cairo_t, cairo_matrix_t

#include "control/ToolEnums.h"               // for ToolSize
#include "model/Element.h"                   // for Element, Element::Index
#include "model/ElementContainer.h"          // for ElementContainer
#include "model/ElementInsertionPosition.h"  // for InsertionOrder
#include "model/PageRef.h"                   // for PageRef
#include "undo/UndoAction.h"                 // for UndoAction (ptr only)
#include "util/Color.h"                      // for Color
#include "util/PointerContainerView.h"       // for PointerContainerView
#include "util/Rectangle.h"                  // for Rectangle
#include "util/raii/GSourceURef.h"           // for GSourceURef
#include "util/serializing/Serializable.h"   // for Serializable

#include "CursorSelectionType.h"     // for CursorSelectionType, CURS...
#include "SnapToGridInputHandler.h"  // for SnapToGridInputHandler

class UndoRedoHandler;
class Layer;
class XojPageView;
class Selection;
class EditSelectionContents;
class DeleteUndoAction;
class LineStyle;
class ObjectInputStream;
class Settings;
class ObjectOutputStream;
class XojFont;
class Document;
class EditSelection;

namespace SelectionFactory {
auto createFromFloatingElement(Control* ctrl, const PageRef& page, Layer* layer, XojPageView* view, ElementPtr e)
        -> std::unique_ptr<EditSelection>;
auto createFromFloatingElements(Control* ctrl, const PageRef& page, Layer* layer, XojPageView* view,
                                InsertionOrder elts)  //
        -> std::pair<std::unique_ptr<EditSelection>, Range>;
auto createFromElementOnActiveLayer(Control* ctrl, const PageRef& page, XojPageView* view, const Element* e,
                                    Element::Index pos = Element::InvalidIndex)  //
        -> std::unique_ptr<EditSelection>;
auto createFromElementsOnActiveLayer(Control* ctrl, const PageRef& page, XojPageView* view, InsertionOrderRef elts)
        -> std::unique_ptr<EditSelection>;
/**
 * @brief Creates a new instance containing base->getElements() and *e. The content of *base is cleared but *base is not
 * destroyed.
 */
auto addElementFromActiveLayer(Control* ctrl, EditSelection* base, const Element* e, Element::Index pos)
        -> std::unique_ptr<EditSelection>;
/**
 * @brief Creates a new instance containing base->getElements() and the content of elts. The content of *base is cleared
 * but *base is not destroyed.
 */
auto addElementsFromActiveLayer(Control* ctrl, EditSelection* base, const InsertionOrderRef& elts)
        -> std::unique_ptr<EditSelection>;
};  // namespace SelectionFactory

class EditSelection: public ElementContainer, public Serializable {
public:
    EditSelection(Control* ctrl, InsertionOrder elts, const PageRef& page, Layer* layer, XojPageView* view,
                  const Range& bounds, const Range& snappingBounds);

    /// Construct an empty selection
    EditSelection(Control* ctrl, const PageRef& page, Layer* layer, XojPageView* view);

    ~EditSelection() override;

public:
    /**
     * get the X coordinate relative to the provided view (getView())
     * in document coordinates
     */
    double getXOnView() const;

    /**
     * Get the Y coordinate relative to the provided view (getView())
     * in document coordinates
     */
    double getYOnView() const;

    /**
     * @return The original X coordinates of the provided view in document
     * coordinates.
     */
    double getOriginalXOnView();

    /**
     * @return The original Y coordinates of the provided view in document
     * coordinates.
     */
    double getOriginalYOnView();

    /**
     * Get the width in document coordinates (multiple with zoom)
     */
    double getWidth() const;

    /**
     * Get the height in document coordinates (multiple with zoom)
     */
    double getHeight() const;

    /**
     * Get the bounding rectangle in document coordinates (multiple with zoom)
     */
    xoj::util::Rectangle<double> getRect() const;

    /**
     * gets the minimal bounding box containing all elements of the selection used for e.g. grid snapping
     */
    xoj::util::Rectangle<double> getSnappedBounds() const;

    /**
     * get the original bounding rectangle in document coordinates
     */
    xoj::util::Rectangle<double> getOriginalBounds() const;

    /**
     * Get the rotation angle of the selection
     */
    double getRotation() const;

    /**
     * Get if the selection supports being rotated
     */
    bool isRotationSupported() const;

    /**
     * Get the source page (where the selection was done)
     */
    PageRef getSourcePage() const;

    /**
     * Get the source layer (form where the Elements come)
     */
    Layer* getSourceLayer() const;

    inline XojPageView* getView() const { return view; }

public:
    /**
     * Sets the tool size for pen or eraser, returns an undo action
     * (or nullptr if nothing is done)
     */
    UndoActionPtr setSize(ToolSize size, const double* thicknessPen, const double* thicknessHighlighter,
                          const double* thicknessEraser);

    /**
     * Set the line style of all strokes, return an undo action
     * (Or nullptr if nothing done)
     */
    UndoActionPtr setLineStyle(LineStyle style);

    /**
     * Set the color of all elements, return an undo action
     * (Or nullptr if nothing done, e.g. because there is only an image)
     */
    UndoActionPtr setColor(Color color);

    /**
     * Sets the font of all containing text elements, return an undo action
     * (or nullptr if there are no Text elements)
     */
    UndoActionPtr setFont(const XojFont& font);

    /**
     * Fills the undo item if the selection is deleted
     * the selection is cleared after
     */
    void fillUndoItem(DeleteUndoAction* undo);

    /**
     * Fills the stroke, return an undo action
     * (Or nullptr if nothing done, e.g. because there is only an image)
     */
    UndoActionPtr setFill(int alphaPen, int alphaHighligther);

public:
    /**
     * Add an element to the this selection
     * @param pos: specifies the index of the element from the source layer,
     * in case we want to replace it back where it came from.
     */
    void addElement(ElementPtr e, Element::Index pos);

    /**
     * Returns all containing elements of this selection
     */
    auto getElementsView() const -> xoj::util::PointerContainerView<std::vector<Element*>>;

    void forEachElement(std::function<void(const Element*)> f) const override;

    /**
     * Returns the insert order of this selection
     */
    auto getInsertionOrder() const -> InsertionOrder const&;

    enum class OrderChange {
        BringToFront,
        BringForward,
        SendBackward,
        SendToBack,
    };

    static constexpr std::array<std::string_view, 4> orderChangeNames{"bringToFront", "bringForward", "sendBackward",
                                                                      "sendToBack"};
    static constexpr std::array<OrderChange, 4> allChanges = {OrderChange::BringToFront, OrderChange::BringForward,
                                                              OrderChange::SendBackward, OrderChange::SendToBack};

    static constexpr auto orderChangeToString(const OrderChange change) -> std::string_view {
        return orderChangeNames.at(static_cast<size_t>(change));
    }

    /**
     * Change the insert order of this selection.
     */
    auto rearrangeInsertionOrder(const OrderChange change) -> UndoActionPtr;

    /**
     * Finish the current movement
     * (should be called in the mouse-button-released event handler)
     */
    void mouseUp();

    /**
     * Move the selection
     */
    void moveSelection(double dx, double dy, bool addMoveUndo = false);

    /**
     * Patch 15.6: if this selection is a single Stroke with hasSnappableTip() (an arrowhead mark),
     * toggles its "inverted" mode (Stroke::setArrowHeadInverted()) and immediately rotates it by 180
     * degrees (this->rotation += pi) to match. Returns true if applied (there was a single arrowhead
     * selected), false otherwise (nothing to do - the caller can then let the key press fall through
     * to whatever it would otherwise do). Public: called from XournalView::onKeyPressEvent() on "R".
     */
    bool toggleArrowHeadInvert();

    /**
     * Get the cursor type for the current position (if 0 then the default cursor should be used)
     */
    CursorSelectionType getSelectionTypeForPos(double x, double y, double zoom);

    /**
     * Paints the selection to cr, with the given zoom factor. The coordinates of cr
     * should be relative to the provided view by getView() (use translateEvent())
     */
    void paint(cairo_t* cr, double zoom);

    /**
     * Gets the selection's bounding box in view coordinates. This takes document zoom
     * and selection rotation into account.
     */
    auto getBoundingBoxInView() const -> xoj::util::Rectangle<double>;

    /**
     * If the selection is outside the visible area correct the coordinates
     */
    void ensureWithinVisibleArea();

public:
    /**
     * Handles mouse input for moving and resizing, in pixel-coordinates relative to "view"
     */
    void mouseDown(CursorSelectionType type, double x, double y);

    /**
     * Handles mouse input for moving and resizing, in pixel-coordinates relative to "view"
     */
    void mouseMove(double x, double y, bool alt);

    /**
     * If the user is currently moving the selection.
     */
    bool isMoving() const;

    /**
     * If the user started pressing the delete button
     */
    bool isDeleting() const;

    void copySelection();

public:
    XojPageView* getView();

public:
    // Serialize interface
    void serialize(ObjectOutputStream& out) const override;
    void readSerialized(ObjectInputStream& in) override;


    /// Applies the transformation to the selected elements, empties the selection and return the modified elements
    InsertionOrder makeMoveEffective();

private:
    /**
     * Draws an indicator where you can scale the selection
     */
    void drawAnchorRect(cairo_t* cr, double x, double y, double zoom);

    /**
     * Draws an indicator where you can rotate the selection
     */
    void drawAnchorRotation(cairo_t* cr, double x, double y, double zoom);


    /**
     * Draws an indicator where you can delete the selection
     */
    void drawDeleteRect(cairo_t* cr, double x, double y, double zoom) const;


    /**
     * Finishes all pending changes, move the elements, scale the elements and add
     * them to new layer if any or to the old if no new layer
     */
    void finalizeSelection();

    /**
     * Patch 15.2/15.5: if this selection is a single Stroke with hasSnappableTip() (an arrowhead
     * mark, see Control::insertArrowHead()), its bounding-box center is a single snappable anchor
     * point: whenever the selection is moved, that point magnetically snaps to the nearest point
     * along any other stroke's own path on the source layer (found by projecting the tip onto every
     * line segment of every other stroke, clamped to the segment, and keeping the closest result
     * overall), within a fixed pixel tolerance - no guideline is drawn for this, unlike
     * alignment_snap. Given the proposed (dx, dy) translation, adjusts it in place so the tip lands
     * exactly on the nearest qualifying point, if one is close enough; otherwise leaves it untouched.
     *
     * Patch 15.5: also keeps the arrowhead's own orientation (this->rotation) in sync with the
     * tangent direction of whichever segment it is currently snapped to, imagining an invisible
     * vector from the object's center to its own tip:
     * - Not snapped: orientation resets to "pointing up" (this->rotation = 0, its as-drawn
     *   orientation).
     * - Newly snapped (was not snapped on the previous call): of the segment's two possible tangent
     *   directions (180 degrees apart), the one reached by the shortest counterclockwise rotation
     *   starting from "up" is used.
     * - Remains snapped (was already snapped on the previous call, whether to the same point or a
     *   different one reached by continuing to drag along the stroke(s)): of the two tangent
     *   directions, the one closest to the arrowhead's current orientation is used instead, so it
     *   never suddenly flips 180 degrees while being dragged smoothly along a line.
     */
    void snapArrowHeadTip(double& dx, double& dy);

    /**
     * Gets the PageView under the cursor
     */
    XojPageView* getPageViewUnderCursor();

    /**
     * Translate all coordinates which are relative to the current view to the new view,
     * and set the attribute view to the new view
     */
    void translateToView(XojPageView* v);

    /**
     * Updates rotation matrix
     */
    void updateMatrix();

    /**
     * scales and shifts to update bounding boxes
     */
    void scaleShift(double fx, double fy, bool changeLeft, bool changeTop);

    /**
     * Set edge panning signal.
     */
    void setEdgePan(bool edgePan);

    /**
     * Whether the edge pan signal is set.
     */
    bool isEdgePanning() const;

    static bool handleEdgePan(EditSelection* self);

private:  // DATA
    /**
     * The position (and rotation) relative to the current view
     */
    double x{};
    double y{};
    double rotation = 0;

    /// Patch 15.5: tracks whether the arrowhead's single anchor point was snapped to another
    /// stroke on the PREVIOUS call to snapArrowHeadTip() - see that method's own doc comment.
    bool arrowHeadWasSnapped = false;

    /**
     * Use to translate to rotated selection
     */
    cairo_matrix_t cmatrix{};

    /**
     * The size, including the padding and frame
     */
    double width{};
    double height{};

    /**
     * The size and dimensions for snapping
     */
    xoj::util::Rectangle<double> snappedBounds{};


    /**
     * Mouse coordinates for moving / resizing
     */
    CursorSelectionType mouseDownType = CURSOR_SELECTION_NONE;
    double relMousePosX{};
    double relMousePosY{};
    double relMousePosRotX{};
    double relMousePosRotY{};

    /**
     * If both scale axes should have the same scale factor, e.g. for Text
     * (we can only set the font size for text)
     */
    bool preserveAspectRatio = false;

    /**
     * If mirrors are allowed e.g. for strokes
     */
    bool supportMirroring = true;

    /**
     * Support rotation
     */
    bool supportRotation = true;

    /**
     * Size of the editing handles
     */
    int btnWidth{8};

    /**
     * The source page (form where the Elements come)
     */
    PageRef sourcePage;

    /**
     * The source layer (form where the Elements come)
     */
    Layer* sourceLayer{};

    /**
     * Used to check whether object-alignment snapping ("smart guides") is enabled.
     */
    const Settings* settings{};

    /**
     * A single marker of the "blue grid" feature (see computeBlueGridX/Y() in EditSelection.cpp):
     * a short segment, parallel to the moving selection's own small line/arrow, at one candidate
     * position along the big line it is boost-snapped to. `x`/`y` is the marker's center;
     * `halfLength` is half of the moving object's own length; `isVertical` says whether it should be
     * drawn as a short vertical segment (moving object is vertical) or horizontal (moving object is
     * horizontal).
     */
    struct BlueGridMarker {
        double x;
        double y;
        double halfLength;
        bool isVertical;
    };

    /**
     * A single active alignment guide line: `coordinate` is the aligned x (for a vertical guide) or
     * y (for a horizontal guide); `from`/`to` delimit the segment (in the perpendicular axis) that
     * spans between the moving selection and the element it is aligned with, so the drawn line
     * visually connects the two. `equidistantGaps`/`equidistantPlacement`, if non-empty, mean this
     * guide is an equidistant ("equal spacing") match instead: each pair is one gap in the chain to
     * draw as a double-headed arrow (in primary-axis coordinates), all at `equidistantPlacement` on
     * the perpendicular axis - see paint().
     */
    struct AlignmentGuide {
        double coordinate;
        double from;
        double to;
        bool isCenter;
        bool isBoosted;
        bool isTableCenter = false;
        bool selfIsCenter = false;
        bool otherIsCenter = false;
        bool selfOnFromSide = true;
        std::vector<std::pair<double, double>> equidistantGaps;
        double equidistantPlacement = 0;
        bool isPageCenter = false;
        bool hasPageMargin = false;
        double pageMarginX = 0;
        /// Patch 11.5: true if this guide indicates a boosted crossing point that Graduation assist
        /// would normally lock onto, but currently can't - because the small lines already on this
        /// big line (3+, self included) don't form a valid, regular grid (see computeBlueGridX/Y() and
        /// patch 11.3) - so self can actually be dragged freely along the big line right now, even
        /// though this guide is shown. Rendered in red instead of the usual blue, to signal this.
        bool isBoostedButFree = false;
    };

    /// Vertical guide lines (constant x), set during mouseMove() while dragging, if any. Usually a
    /// single line, but can hold several simultaneously when multiple anchor points agree on the
    /// same alignment (e.g. two identically-sized objects whose top, center and bottom all line up
    /// at once) - see findAlignmentX/Y() in EditSelection.cpp.
    std::vector<AlignmentGuide> activeGuidesX;
    /// Horizontal guide lines (constant y), same as activeGuidesX but for the Y axis.
    std::vector<AlignmentGuide> activeGuidesY;

    /// Active markers for the "blue grid" feature (see computeBlueGridX/Y() in EditSelection.cpp),
    /// set during mouseMove() while dragging, if any.
    std::vector<BlueGridMarker> activeBlueGridMarkers;

    /// The "big line" element the moving object is currently boost-snapped to, or nullptr if not
    /// currently boosted - set during mouseMove(), read by mouseUp() for the "half/double on
    /// release" feature (see patch 8.6.4) and by paint() to truncate the blue grid markers.
    const Element* activeBoostedTarget = nullptr;
    /// True if activeBoostedTarget's crossing is on the X axis (self horizontal, big line vertical),
    /// false if on Y. Only meaningful when activeBoostedTarget is not nullptr.
    bool activeBoostedIsXAxis = false;
    /// Which third of the boosted snap zone the moving line currently sits in: -1 for the "negative"
    /// side (e.g. above a horizontal big line), 0 for the middle third, +1 for the "positive" side
    /// (e.g. below it). Only meaningful when activeBoostedTarget is not nullptr.
    int activeBoostedZone = 0;
    /// The zone (see activeBoostedZone) self was already in when the current drag started - computed
    /// once in mouseDown() via computeStartingZone(). Used to shift the whole "blue grid" preview by
    /// the right amount as the zone changes mid-drag (patch 8.6.4.6).
    int startingBoostedZone = 0;
    /// True if self was already boost-snapped to SOME big line at the moment this drag started (see
    /// startingBoostedZone/computeStartingZone(), patch 8.6.4.6). When false (self is a "fresh" line,
    /// not previously attached anywhere), Top/Below zone transitions are disabled for this drag - see
    /// the "fresh line" override in mouseMove() (patch 8.6.6): a fresh line can only settle into
    /// Middle, unless other same-size/orientation lines are already established on the big line it
    /// is approaching, in which case it follows their mode instead.
    bool startingWasBoosted = false;

    /**
     * The contents of the selection
     */
    std::unique_ptr<EditSelectionContents> contents;

private:  // HANDLER
    /**
     * The page view for the anchor
     */
    XojPageView* view{};

    /**
     * Undo redo handler
     */
    UndoRedoHandler* undo{};

    /**
     * The handler for snapping points
     */
    SnapToGridInputHandler snappingHandler;

    /**
     * Edge pan timer
     */
    xoj::util::GSourceURef edgePanHandler;

    /**
     * Inhibit the next move event after edge panning finishes. This prevents
     * the selection from teleporting if the page has changed during panning.
     * Additionally, this reduces the amount of "jitter" resulting from moving
     * the selection in mouseDown while edge panning.
     */
    bool edgePanInhibitNext = false;
};
