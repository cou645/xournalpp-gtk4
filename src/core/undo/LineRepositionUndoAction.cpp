#include "LineRepositionUndoAction.h"

#include <utility>  // for move

#include "control/Control.h"
#include "model/Document.h"
#include "model/Element.h"  // for Element
#include "model/PageRef.h"  // for PageRef
#include "model/XojPage.h"  // for XojPage
#include "util/Range.h"     // for Range
#include "util/i18n.h"      // for _

LineRepositionUndoAction::LineRepositionUndoAction(const PageRef& page,
                                                    std::vector<std::pair<Element*, double>> elementsWithDelta,
                                                    bool isXAxis):
        UndoAction("LineRepositionUndoAction"), elementsWithDelta(std::move(elementsWithDelta)), isXAxis(isXAxis) {
    this->page = page;
}

LineRepositionUndoAction::~LineRepositionUndoAction() { this->page = nullptr; }

auto LineRepositionUndoAction::undo(Control* control) -> bool {
    apply(-1.0);
    this->undone = true;
    return true;
}

auto LineRepositionUndoAction::redo(Control* control) -> bool {
    apply(1.0);
    this->undone = false;
    return true;
}

void LineRepositionUndoAction::apply(double sign) {
    if (this->elementsWithDelta.empty()) {
        return;
    }

    Range r(elementsWithDelta.front().first->getX(), elementsWithDelta.front().first->getY());

    for (auto& [element, delta]: this->elementsWithDelta) {
        r.addPoint(element->getX(), element->getY());
        r.addPoint(element->getX() + element->getElementWidth(), element->getY() + element->getElementHeight());
        if (isXAxis) {
            element->move(sign * delta, 0);
        } else {
            element->move(0, sign * delta);
        }
        r.addPoint(element->getX(), element->getY());
        r.addPoint(element->getX() + element->getElementWidth(), element->getY() + element->getElementHeight());
    }

    this->page->fireRangeChanged(r);
}

auto LineRepositionUndoAction::getText() -> std::string { return _("Reposition aligned line"); }
