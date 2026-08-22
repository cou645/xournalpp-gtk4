#include "ShapeToolView.h"

#include <vector>

#include "control/tools/BaseShapeHandler.h"
#include "model/Point.h"
#include "util/raii/CairoWrappers.h"
#include "view/Repaintable.h"
#include "view/StrokeViewHelper.h"

using namespace xoj::view;

ShapeToolView::ShapeToolView(const BaseShapeHandler* toolHandler, Repaintable* parent):
        BaseShapeOrSplineToolView(toolHandler, parent), toolHandler(toolHandler) {
    this->registerToPool(toolHandler->getViewPool());
}

ShapeToolView::~ShapeToolView() noexcept { this->unregisterFromPool(); }

void ShapeToolView::draw(cairo_t* cr) const {
    const auto& pts = this->toolHandler->getShape();

    if (pts.empty()) {
        // The input sequence has been cancelled. This view should soon be deleted
        return;
    }

    xoj::util::CairoSaveGuard saveGuard(cr);  // cairo_save

    cairo_t* effCr = this->prepareContext(cr);

    StrokeViewHelper::pathToCairo(effCr, pts);

    this->commitDrawing(cr);

    // "Line crossing" snap assist (see BaseShapeHandler::applyLineCrossingSnap()): two short pink
    // markers, perpendicular to the line/arrow being drawn, illustrating a matching length found on
    // another line/arrow already on the page. Drawn in document-space coordinates, same as `pts`
    // above - no manual zoom scaling needed here.
    if (auto guide = this->toolHandler->getLineCrossingGuide()) {
        constexpr double MARKER_HALF_SIZE = 7.5;  // 15pt marker, centered on the guide point
        cairo_set_source_rgb(cr, 1.0, 0.0, 0.8);  // bright pink, matching the alignment-snapping system
        cairo_set_line_width(cr, 1.0);
        // Patch 11.1: this assist's guide must always be a solid line, regardless of the current
        // tool's own line style (e.g. dashed/dotted) - prepareContext() above applies that style to
        // `cr`, and it would otherwise still be active here since guides are drawn on the same
        // context, after the main shape.
        cairo_set_dash(cr, nullptr, 0, 0);
        for (const Point& center: {guide->nearCenter, guide->farCenter}) {
            if (guide->perpendicularIsHorizontal) {
                cairo_move_to(cr, center.x - MARKER_HALF_SIZE, center.y);
                cairo_line_to(cr, center.x + MARKER_HALF_SIZE, center.y);
            } else {
                cairo_move_to(cr, center.x, center.y - MARKER_HALF_SIZE);
                cairo_line_to(cr, center.x, center.y + MARKER_HALF_SIZE);
            }
            cairo_stroke(cr);
        }
    }

    // Diagonal (equal width/height) snap assist for ellipses (see EllipseHandler::createShape()):
    // two green lines along the two edges of the (now square) bounding box that meet at the corner
    // nearest the cursor.
    if (auto guide = this->toolHandler->getDiagonalSnapGuide()) {
        cairo_set_source_rgb(cr, 0.0, 0.8, 0.2);  // green, matching the alignment-snapping system
        // Drawn in document-space coordinates (like everything else here), so the line width must be
        // divided by zoom to render at a constant 1.5 screen pixels - matching the thickness of
        // EditSelection's own alignment guides, which are drawn in already-zoomed pixel coordinates.
        cairo_set_line_width(cr, 1.5 / this->toolHandler->getLastZoom());
        // Patch 11.1: same reasoning as the line-crossing guide above - always solid, regardless of
        // the current tool's own line style.
        cairo_set_dash(cr, nullptr, 0, 0);
        cairo_move_to(cr, guide->corner2.x, guide->corner1.y);
        cairo_line_to(cr, guide->corner2.x, guide->corner2.y);
        cairo_line_to(cr, guide->corner1.x, guide->corner2.y);
        cairo_stroke(cr);
    }
}

bool ShapeToolView::isViewOf(const OverlayBase* overlay) const { return overlay == this->toolHandler; }

void ShapeToolView::on(ShapeToolView::FlagDirtyRegionRequest, const Range& rg) {
    maskWipeExtent = maskWipeExtent.unite(rg);
    this->parent->flagDirtyRegion(rg);
}

void ShapeToolView::deleteOn(ShapeToolView::FinalizationRequest, const Range& rg) {
    this->parent->drawAndDeleteToolView(this, rg);
}
