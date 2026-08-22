/*
 * Xournal++
 *
 * Latex dialog for the internal editor
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <string>  // for string
#include <vector>  // for vector

#include <cairo.h>               // for cairo_t
#include <gtk/gtk.h>             // for GtkWidget, GtkTextBuffer, GtkWindow
#include <gtk/gtkcssprovider.h>  // for GtkCssProvider
#include <poppler.h>             // for PopplerDocument, PopplerPage

#include "util/raii/GObjectSPtr.h"

#include "AbstractLatexDialog.h"

class LatexController;
class LatexSettings;
class GladeSearchpath;

class IntEdLatexDialog final: public AbstractLatexDialog {
public:
    IntEdLatexDialog() = delete;
    IntEdLatexDialog(const IntEdLatexDialog& other) = delete;
    IntEdLatexDialog& operator=(const IntEdLatexDialog& other) = delete;
    IntEdLatexDialog(GladeSearchpath* gladeSearchPath, std::unique_ptr<LatexController> texCtrl);
    virtual ~IntEdLatexDialog();

public:
    // Necessary for the controller in order to connect the 'text-changed'
    // signal handler
    GtkTextBuffer* getTextBuffer();
    std::string getBufferContents() override;

private:
    // Text field
    xoj::util::GObjectSPtr<GtkCssProvider> cssProvider;  ///< For tex code display font and size
    GtkWidget* texBox;
    GtkTextBuffer* textBuffer;

    /**
     * The final LaTeX string to save once the dialog is closed.
     */
    std::string finalLatex;

    std::function<void()> callback;

    // Patch 13.1 ("LaTeX completion"): user-defined autocompletion, loaded from
    // <config folder>/LaTeX_completion.txt. Each non-empty line is a full LaTeX term (e.g.
    // "\dfrac{•}{•}") to offer whenever the user types a backslash followed by at least the term's
    // own first two letters as a prefix.
    std::vector<std::string> completionTerms;  ///< All terms loaded from the file, in file order
    std::vector<std::string> currentMatches;   ///< Up to 4 terms currently matching the typed prefix
    int selectedMatchIndex = 0;
    xoj::util::GObjectSPtr<GtkWidget> completionPopover;

    /// Patch 13.13: set when F1 explicitly dismisses the popup, so that mere cursor navigation
    /// (mark-set) doesn't immediately reopen it - any actual typing (changed) resets it back to
    /// false, restoring normal behavior.
    bool completionSuppressedByF1 = false;

    void loadCompletionTerms();
    /// Returns the "\XX..." word ending at the cursor (backslash included), or an empty string if the
    /// cursor isn't immediately preceded by such a word (letters only after the backslash).
    std::string getCurrentLatexWord() const;
    /// Patch 13.15: like getCurrentLatexWord(), but spans BOTH sides of the cursor - the full
    /// "\XX..." word the cursor currently sits somewhere within, regardless of exactly where in it.
    /// Used specifically to detect an already-complete term while merely navigating through its
    /// middle (getCurrentLatexWord() alone only sees the left-hand portion in that case).
    std::string getFullLatexWordAroundCursor() const;
    /// Patch 13.16: `isNavigation` is true when called from cursor-movement-only triggers (the
    /// "mark-set" signal) rather than actual typing (the "changed" signal). In that case, any term
    /// containing a placeholder is excluded from the suggestions entirely: such a term can never be
    /// reliably identified as "already complete" (commitCompletion() always appends an extra trailing
    /// placeholder to it, so a plain text match against the dictionary's own copy never succeeds),
    /// so it must not be offered while merely navigating through it (see point 1 raised by the user).
    void updateCompletionPopup(bool isNavigation = false);
    void showOrRefreshCompletionPopup();
    void hideCompletionPopup();
    void commitCompletion();
    void moveCompletionSelection(int delta);
    /// Patch 13.3: on Tab (forward=true) or Shift+Tab (forward=false), selects the next/previous "•"
    /// placeholder found looking right/left from the cursor (or current selection). Returns true if
    /// Tab/Shift+Tab's normal action should be blocked (i.e. at least one placeholder exists anywhere
    /// in the buffer), regardless of whether one was actually found in the searched direction.
    bool navigatePlaceholder(bool forward);
};
