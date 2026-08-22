/*
 * Xournal++
 *
 * Undo action for the "line reposition on release" feature (see EditSelection.cpp, patch 8.6.4.5):
 * translates a set of elements, each by its own individual delta along a single axis (X or Y),
 * without ever changing their size. Used to move every same-length line crossing a big perpendicular
 * line so that the correct edge (or center) - depending on the current Top/Middle/Below zone - lands
 * exactly on that big line.
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <string>   // for string
#include <utility>  // for pair
#include <vector>   // for vector

#include "model/PageRef.h"  // for PageRef

#include "UndoAction.h"  // for UndoAction

class Control;
class Document;
class Element;

class LineRepositionUndoAction: public UndoAction {
public:
    LineRepositionUndoAction(const PageRef& page, std::vector<std::pair<Element*, double>> elementsWithDelta,
                              bool isXAxis);
    ~LineRepositionUndoAction() override;

public:
    bool undo(Control* control) override;
    bool redo(Control* control) override;
    std::string getText() override;

private:
    void apply(double sign);

private:
    std::vector<std::pair<Element*, double>> elementsWithDelta;
    bool isXAxis;
};
