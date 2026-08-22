#include "TextEditor.h"

#include <algorithm>  // for max, min
#include <cmath>      // for abs
#include <cstring>  // for strcmp, size_t
#include <limits>   // for numeric_limits
#include <memory>   // for allocator, make_unique, __shared_p...
#include <optional> // for optional
#include <string>   // for std::string()
#include <utility>  // for move
#include <vector>   // for vector

#include <gdk/gdkkeysyms.h>  // for GDK_KEY_B, GDK_KEY_ISO_Enter, GDK_...
#include <glib-object.h>     // for g_object_get, g_object_unref, G_CA...

#include "control/AudioController.h"
#include "control/Control.h"  // for Control
#include "control/settings/Settings.h"
#include "gui/MainWindow.h"       // for MainWindow
#include "gui/PageView.h"         // for XojPageView
#include "gui/XournalView.h"      // for XournalView
#include "gui/XournalppCursor.h"  // for XournalppCursor
#include "model/Document.h"       // for Document
#include "model/Element.h"        // for Element
#include "model/Font.h"           // for XojFont
#include "model/Layer.h"          // for Layer
#include "model/Stroke.h"         // for Stroke, ArrowKind
#include "model/Text.h"           // for Text
#include "model/XojPage.h"        // for XojPage
#include "undo/DeleteUndoAction.h"
#include "undo/InsertUndoAction.h"
#include "undo/TextBoxUndoAction.h"
#include "undo/UndoRedoHandler.h"  // for UndoRedoHandler
#include "util/Assert.h"
#include "util/DispatchPool.h"
#include "util/Range.h"
#include "util/glib_casts.h"  // for wrap_for_once_v
#include "util/gtk4_helper.h"
#include "util/raii/CStringWrapper.h"
#include "util/safe_casts.h"  // for round_cast, as_unsigned
#include "view/overlays/TextEditionView.h"

#include "TextEditorKeyBindings.h"

class UndoAction;

/** GtkTextBuffer helper functions **/
static auto getIteratorAtCursor(GtkTextBuffer* buffer) -> GtkTextIter {
    GtkTextIter cursorIter = {nullptr};
    gtk_text_buffer_get_iter_at_mark(buffer, &cursorIter, gtk_text_buffer_get_insert(buffer));
    return cursorIter;
}

/**
 * @brief Compute the byte offset of an iterator in the GtkTextBuffer
 *
 * NB: This is much faster than relying on g_utf8_offset_to_pointer
 */
static auto getByteOffsetOfIterator(GtkTextIter it) -> int {
    // Bytes from beginning of line to iterator
    int pos = gtk_text_iter_get_line_index(&it);
    gtk_text_iter_set_line_index(&it, 0);
    // Count bytes of previous lines
    while (gtk_text_iter_backward_line(&it)) {
        pos += gtk_text_iter_get_bytes_in_line(&it);
    }
    return pos;
}

static auto getByteOffsetOfCursor(GtkTextBuffer* buffer) -> int {
    return getByteOffsetOfIterator(getIteratorAtCursor(buffer));
}

/**
 * @brief Get an iterator at the prescribed byte index.
 *
 * NB: This is much faster than relying on g_utf8_pointer_to_offset for long texts
 */
static auto getIteratorAtByteOffset(GtkTextBuffer* buf, int byteIndex) {
    xoj_assert(byteIndex >= 0);
    GtkTextIter it = {nullptr};
    gtk_text_buffer_get_start_iter(buf, &it);

    // Fast forward to the beginning of the line containing our target destination
    for (int linelength = gtk_text_iter_get_bytes_in_line(&it);
         linelength <= byteIndex && gtk_text_iter_forward_line(&it);
         byteIndex -= std::exchange(linelength, gtk_text_iter_get_bytes_in_line(&it))) {}

    if (!gtk_text_iter_is_end(&it)) {
        gtk_text_iter_set_line_index(&it, byteIndex);
    }
    // else { // byteIndex was either past-the-end or pointed to the end }

    return it;
}

static auto cloneToCString(GtkTextBuffer* buf) {
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buf, &start, &end);
    return xoj::util::OwnedCString::assumeOwnership(gtk_text_iter_get_text(&start, &end));
}

/**
 * @brief Clone the buffer's content
 *
 * This is pretty inefficient: the text gets copied twice
 */
static auto cloneToStdString(GtkTextBuffer* buf) -> std::string { return cloneToCString(buf).get(); }

/**
 * @brief Clone the buffer's content and insert a string into the clone
 * This makes one less copy operation over using cloneToStdString followed by insert()
 * (The text is copied "only" twice, and not three times)
 */
static auto cloneWithInsertToStdString(GtkTextBuffer* buf, std::string_view insertedStr) -> std::string {
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buf, &start, &end);
    GtkTextIter insertionPoint = getIteratorAtCursor(buf);

    auto firstHalf = xoj::util::OwnedCString::assumeOwnership(gtk_text_iter_get_text(&start, &insertionPoint));
    auto secondHalf = xoj::util::OwnedCString::assumeOwnership(gtk_text_iter_get_text(&insertionPoint, &end));

    std::string_view str1(firstHalf);
    std::string_view str2(secondHalf);

    std::string res;
    res.reserve(str1.length() + str2.length() + insertedStr.length());
    res += str1;
    res += insertedStr;
    res += str2;

    return res;
}

TextEditor::TextEditor(Control* control, const PageRef& page, GtkWidget* xournalWidget, double x, double y):
        control(control),
        page(page),
        xournalWidget(xournalWidget),
        imContext(gtk_im_multicontext_new(), xoj::util::adopt),
        buffer(gtk_text_buffer_new(nullptr), xoj::util::adopt),
        viewPool(std::make_shared<xoj::util::DispatchPool<xoj::view::TextEditionView>>()) {
    // Informs the windowing system of the selection -- i.e. for accessibility purposes
#if GTK_MAJOR_VERSION == 3
    gtk_text_buffer_add_selection_clipboard(buffer.get(), gtk_clipboard_get(GDK_SELECTION_PRIMARY));
#else
    gtk_text_buffer_add_selection_clipboard(buffer.get(), gdk_display_get_primary_clipboard(gdk_display_get_default()));
#endif

    this->initializeEditionAt(x, y);

    g_signal_connect(this->buffer.get(), "paste-done", G_CALLBACK(bufferPasteDoneCallback), this);

    {  // Get cursor blinking settings
        GtkSettings* settings = gtk_widget_get_settings(this->xournalWidget);
        g_object_get(settings, "gtk-cursor-blink", &this->cursorBlink, nullptr);
        if (this->cursorBlink) {
            int tmp = 0;
            g_object_get(settings, "gtk-cursor-blink-time", &tmp, nullptr);
            xoj_assert(tmp >= 0);
            auto cursorBlinkingPeriod = static_cast<unsigned int>(tmp);
            this->cursorBlinkingTimeOn = cursorBlinkingPeriod * CURSOR_ON_MULTIPLIER / CURSOR_DIVIDER;
            this->cursorBlinkingTimeOff = cursorBlinkingPeriod - this->cursorBlinkingTimeOn;
        }
    }

    gtk_im_context_set_client_widget(this->imContext.get(), this->xournalWidget);
    gtk_im_context_focus_in(this->imContext.get());

    g_signal_connect(this->imContext.get(), "commit", G_CALLBACK(iMCommitCallback), this);
    g_signal_connect(this->imContext.get(), "preedit-changed", G_CALLBACK(iMPreeditChangedCallback), this);
    g_signal_connect(this->imContext.get(), "retrieve-surrounding", G_CALLBACK(iMRetrieveSurroundingCallback), this);
    g_signal_connect(this->imContext.get(), "delete-surrounding", G_CALLBACK(imDeleteSurroundingCallback), this);

    if (this->originalTextElement) {
        // If editing a preexisting text, put the cursor at the right location
        this->mousePressed(x - textElement->getX(), y - textElement->getY());
    } else if (this->cursorBlink) {
        blinkCallback(this);
    } else {
        this->cursorVisible = true;
    }
}

TextEditor::~TextEditor() {
    gtk_im_context_focus_out(this->imContext.get());

    this->xournalWidget = nullptr;
    control->setCopyCutEnabled(false);

    this->contentsChanged(true);

    finalizeEdition();
}

auto TextEditor::getViewPool() const -> const std::shared_ptr<xoj::util::DispatchPool<xoj::view::TextEditionView>>& {
    return viewPool;
}

auto TextEditor::getTextElement() const -> Text* { return this->textElement.get(); }

bool TextEditor::bufferEmpty() const { return gtk_text_buffer_get_char_count(this->buffer.get()) == 0; }

void TextEditor::replaceBufferContent(const std::string& text) {
    gtk_text_buffer_set_text(this->buffer.get(), text.c_str(), -1);

    GtkTextIter first = {nullptr};
    gtk_text_buffer_get_iter_at_offset(this->buffer.get(), &first, 0);
    gtk_text_buffer_place_cursor(this->buffer.get(), &first);
    this->layoutStatus = LayoutStatus::NEEDS_COMPLETE_UPDATE;
    this->cursorBox = computeCursorBox();
}

void TextEditor::setColor(Color color) {
    this->textElement->setColor(color);
    repaintEditor(false);
}

void TextEditor::setFont(XojFont font) {
    this->textElement->setFont(font);
    afterFontChange();
}

void TextEditor::afterFontChange() {
    this->textElement->updatePangoFont(this->layout.get());
    this->computeVirtualCursorPosition();
    this->repaintEditor();
}

void TextEditor::iMCommitCallback(GtkIMContext* context, const gchar* str, TextEditor* te) {
    gtk_text_buffer_begin_user_action(te->buffer.get());

    bool hadSelection = gtk_text_buffer_get_has_selection(te->buffer.get());
    gtk_text_buffer_delete_selection(te->buffer.get(), true, true);

    if (!strcmp(str, "\n")) {
        if (!gtk_text_buffer_insert_interactive_at_cursor(te->buffer.get(), "\n", 1, true)) {
            gtk_widget_error_bell(te->xournalWidget);
        } else {
            te->contentsChanged(true);
        }
    } else {
        if (!hadSelection && te->cursorOverwrite) {
            auto insert = getIteratorAtCursor(te->buffer.get());
            if (!gtk_text_iter_ends_line(&insert)) {
                te->deleteFromCursor(GTK_DELETE_CHARS, 1);
            }
        }

        if (!gtk_text_buffer_insert_interactive_at_cursor(te->buffer.get(), str, -1, true)) {
            gtk_widget_error_bell(te->xournalWidget);
        }
    }

    gtk_text_buffer_end_user_action(te->buffer.get());
    te->contentsChanged();
    te->repaintEditor();
}

void TextEditor::iMPreeditChangedCallback(GtkIMContext* context, TextEditor* te) {
    xoj::util::OwnedCString str;
    gint cursor_pos = 0;
    GtkTextIter iter = getIteratorAtCursor(te->buffer.get());

    {
        PangoAttrList* attrs = nullptr;
        gtk_im_context_get_preedit_string(context, str.contentReplacer(), &attrs, &cursor_pos);
        if (attrs == nullptr) {
            attrs = pango_attr_list_new();
        }
        te->preeditAttrList.reset(attrs, xoj::util::adopt);
    }

    if (str && str[0] && !gtk_text_iter_can_insert(&iter, true)) {
        /*
         * Keypress events are passed to input method even if cursor position is
         * not editable; so beep here if it's multi-key input sequence, input
         * method will be reset in key-press-event handler.
         */
        gtk_widget_error_bell(te->xournalWidget);
        return;
    }

    te->preeditString = std::move(str);
    te->preeditCursor = cursor_pos;
    te->contentsChanged();
    te->repaintEditor();
}

auto TextEditor::iMRetrieveSurroundingCallback(GtkIMContext* context, TextEditor* te) -> bool {
    GtkTextIter start = getIteratorAtCursor(te->buffer.get());
    GtkTextIter end = start;

    gint pos = gtk_text_iter_get_line_index(&start);
    gtk_text_iter_set_line_offset(&start, 0);
    gtk_text_iter_forward_to_line_end(&end);

    auto text = xoj::util::OwnedCString::assumeOwnership(gtk_text_iter_get_slice(&start, &end));
    gtk_im_context_set_surrounding(context, text.get(), -1, pos);

    return true;
}

auto TextEditor::imDeleteSurroundingCallback(GtkIMContext* context, gint offset, gint n_chars, TextEditor* te) -> bool {
    GtkTextIter start = getIteratorAtCursor(te->buffer.get());
    GtkTextIter end = start;

    gtk_text_iter_forward_chars(&start, offset);
    gtk_text_iter_forward_chars(&end, offset + n_chars);

    gtk_text_buffer_delete_interactive(te->buffer.get(), &start, &end, true);

    te->contentsChanged();
    te->repaintEditor();

    return true;
}

auto TextEditor::onKeyPressEvent(const KeyEvent& event) -> bool {

    // IME needs to handle the input first so the candidate window works correctly
    if (gtk_im_context_filter_keypress(this->imContext.get(), event.sourceEvent.get())) {
        this->needImReset = true;

        GtkTextIter iter = getIteratorAtCursor(this->buffer.get());
        bool canInsert = gtk_text_iter_can_insert(&iter, true);

        if (canInsert) {
            control->getCursor()->setInvisible(true);
        } else {
            this->resetImContext();
        }
        return true;
    }

    return keyBindings.processEvent(this, event);
}

auto TextEditor::onKeyReleaseEvent(const KeyEvent& event) -> bool {
    GtkTextIter iter = getIteratorAtCursor(this->buffer.get());

    if (gtk_text_iter_can_insert(&iter, true) &&
        gtk_im_context_filter_keypress(this->imContext.get(), event.sourceEvent.get())) {
        this->needImReset = true;
        return true;
    }
    return false;
}

void TextEditor::toggleOverwrite() {
    this->cursorOverwrite = !this->cursorOverwrite;
    repaintCursorAfterChange();
}

/**
 * I know it's a bit rough and duplicated
 * Improve that later on...
 */
void TextEditor::decreaseFontSize() {
    XojFont& font = textElement->getFont();
    if (double size = font.getSize(); size > 1) {
        font.setSize(font.getSize() - 1);
        afterFontChange();
    }
}

void TextEditor::increaseFontSize() {
    XojFont& font = textElement->getFont();
    font.setSize(font.getSize() + 1);
    afterFontChange();
}

void TextEditor::toggleBoldFace() {
    // get the current/used font
    XojFont& font = textElement->getFont();
    std::string fontName = font.getName();

    std::size_t found = fontName.find(" Bold");

    // toggle bold
    if (found == std::string::npos) {
        fontName = fontName + " Bold";
    } else {
        fontName = fontName.erase(found, 5);
    }

    font.setName(fontName);
    afterFontChange();
}

void TextEditor::selectAtCursor(TextEditor::SelectType ty) {
    GtkTextIter startPos;
    GtkTextIter endPos;
    gtk_text_buffer_get_selection_bounds(this->buffer.get(), &startPos, &endPos);
    const auto searchFlag = GTK_TEXT_SEARCH_TEXT_ONLY;  // To be used to find double newlines

    switch (ty) {
        case TextEditor::SelectType::WORD: {
            auto currentPos = getIteratorAtCursor(this->buffer.get());
            if (!gtk_text_iter_inside_word(&currentPos)) {
                // Do nothing if cursor is over whitespace
                return;
            }

            if (!gtk_text_iter_starts_word(&currentPos)) {
                gtk_text_iter_backward_word_start(&startPos);
            }
            if (!gtk_text_iter_ends_word(&currentPos)) {
                gtk_text_iter_forward_word_end(&endPos);
            }
            break;
        }
        case TextEditor::SelectType::PARAGRAPH:
            // Note that a GTK "paragraph" is a line, so there's no nice one-liner.
            // We define a paragraph as text separated by double newlines.
            while (!gtk_text_iter_is_start(&startPos)) {
                // There's no GTK function to go to line start, so do it manually.
                while (!gtk_text_iter_starts_line(&startPos)) {
                    if (!gtk_text_iter_backward_word_start(&startPos)) {
                        break;
                    }
                }
                // Check for paragraph start
                GtkTextIter searchPos = startPos;
                gtk_text_iter_backward_chars(&searchPos, 2);
                if (gtk_text_iter_backward_search(&startPos, "\n\n", searchFlag, nullptr, nullptr, &searchPos)) {
                    break;
                }
                gtk_text_iter_backward_line(&startPos);
            }
            while (!gtk_text_iter_ends_line(&endPos)) {
                gtk_text_iter_forward_to_line_end(&endPos);
                // Check for paragraph end
                GtkTextIter searchPos = endPos;
                gtk_text_iter_forward_chars(&searchPos, 2);
                if (gtk_text_iter_forward_search(&endPos, "\n\n", searchFlag, nullptr, nullptr, &searchPos)) {
                    break;
                }
                gtk_text_iter_forward_line(&endPos);
            }
            break;
        case TextEditor::SelectType::ALL:
            gtk_text_buffer_get_bounds(this->buffer.get(), &startPos, &endPos);
            break;
    }

    gtk_text_buffer_select_range(this->buffer.get(), &startPos, &endPos);

    // Selection highlighting is handled through Pango attributes
    this->layoutStatus = LayoutStatus::NEEDS_ATTRIBUTES_UPDATE;
    this->repaintEditor(false);
}

// Patch 12.3.2: forward declaration - detectTableCell() itself is defined much further down in this
// file (right before initializeEditionAt(), patch 12.1), but tryNavigateToAdjacentCell() (patch 12.3)
// needs to call it well before that point.
static auto detectTableCell(double x, double y, Layer* layer, double fontSize,
                             const xoj::util::Rectangle<double>& visibleRect)
        -> std::optional<xoj::util::Rectangle<double>>;

/**
 * Patch 12.3 ("table writing assist"): called only when a tableMode text's cursor just failed to
 * move any further in direction (dx, dy) (dx/dy each in {-1, 0, 1}, exactly one of them non-zero) -
 * i.e. one of the four boundary conditions described by the feature request. Looks for a table cell
 * adjacent to the current one in that direction; if found, either enters the Text element already
 * there (cursor moved to the end of its text) or creates a new, empty, centered Text in it if it's
 * empty - deselecting the current text either way. Returns true if a switch happened, in which case
 * the caller MUST return immediately afterwards without touching `this` again: `this` (along with
 * everything it owns) has very likely just been destroyed, since XojPageView::startText() below ends
 * the current text editing internally before starting the new one, which resets the very unique_ptr
 * that owns it.
 */
bool TextEditor::tryNavigateToAdjacentCell(int dx, int dy) {
    if (!this->tableMode) {
        return false;
    }
    constexpr double SEARCH_EPS = 1.0;  // small nudge past the current cell's edge, into the neighbor
    double searchX = this->tableCellBounds.x + this->tableCellBounds.width / 2.0;
    double searchY = this->tableCellBounds.y + this->tableCellBounds.height / 2.0;
    if (dx < 0) {
        searchX = this->tableCellBounds.x - SEARCH_EPS;
    } else if (dx > 0) {
        searchX = this->tableCellBounds.x + this->tableCellBounds.width + SEARCH_EPS;
    }
    if (dy < 0) {
        searchY = this->tableCellBounds.y - SEARCH_EPS;
    } else if (dy > 0) {
        searchY = this->tableCellBounds.y + this->tableCellBounds.height + SEARCH_EPS;
    }

    Layer* layer = this->page->getSelectedLayer();
    size_t pageIndex = this->control->getDocument()->indexOf(this->page);
    xoj::util::Rectangle<double>* visibleRectPtr =
            this->control->getWindow()->getXournal()->getVisibleRect(pageIndex);
    if (visibleRectPtr == nullptr) {
        return false;
    }
    xoj::util::Rectangle<double> visibleRect = *visibleRectPtr;
    delete visibleRectPtr;
    auto cell = detectTableCell(searchX, searchY, layer, this->control->getSettings()->getFont().getSize(),
                                 visibleRect);
    if (!cell) {
        return false;
    }

    double cellCenterX = cell->x + cell->width / 2.0;
    double cellCenterY = cell->y + cell->height / 2.0;

    // Is there already a Text element inside this neighboring cell?
    bool enteringExisting = false;
    for (auto& elPtr: layer->getElements()) {
        Element* el = elPtr.get();
        if (el->getType() != ELEMENT_TEXT) {
            continue;
        }
        GdkRectangle matchRect = {gint(cellCenterX), gint(cellCenterY), 1, 1};
        if (el->intersectsArea(&matchRect)) {
            enteringExisting = true;
            break;
        }
    }

    // TextEditor doesn't manage its own lifetime - the owning XojPageView does. Find it via the
    // document's page index (this->page is a PageRef, not the index itself) - already computed above.
    XojPageView* pageView = this->control->getWindow()->getXournal()->getViewFor(pageIndex);
    if (pageView == nullptr) {
        return false;
    }

    // From this point on, `this` must NEVER be touched again: XojPageView::startText() below ends
    // the current text editing internally (since the target cell's center cannot intersect the
    // current text's own bounds) before starting the new one - which destroys the very TextEditor
    // that is executing this method.
    pageView->startText(cellCenterX, cellCenterY);
    if (enteringExisting) {
        if (TextEditor* newEditor = pageView->getTextEditor()) {
            newEditor->moveCursor(GTK_MOVEMENT_BUFFER_ENDS, 1, false);
        }
    }
    return true;
}

void TextEditor::moveCursor(GtkMovementStep step, int count, bool extendSelection) {
    resetImContext();

    // Not possible, but we have to handle the events, else the page gets scrolled
    //	if (step == GTK_MOVEMENT_PAGES) {
    //		if (!gtk_text_view_scroll_pages(text_view, count, extend_selection))
    //			gtk_widget_error_bell(GTK_WIDGET (text_view));
    //
    //		gtk_text_view_check_cursor_blink(text_view);
    //		gtk_text_view_pend_cursor_blink(text_view);
    //		return;
    //	} else if (step == GTK_MOVEMENT_HORIZONTAL_PAGES) {
    //		if (!gtk_text_view_scroll_hpages(text_view, count, extend_selection))
    //			gtk_widget_error_bell(GTK_WIDGET (text_view));
    //
    //		gtk_text_view_check_cursor_blink(text_view);
    //		gtk_text_view_pend_cursor_blink(text_view);
    //		return;
    //	}

    GtkTextIter insert = getIteratorAtCursor(this->buffer.get());
    GtkTextIter newplace = insert;

    bool updateVirtualCursor = true;

    switch (step) {
        case GTK_MOVEMENT_LOGICAL_POSITIONS:  // not used!?
            gtk_text_iter_forward_visible_cursor_positions(&newplace, count);
            break;
        case GTK_MOVEMENT_VISUAL_POSITIONS:
            if (count < 0) {
                gtk_text_iter_backward_cursor_position(&newplace);
            } else {
                gtk_text_iter_forward_cursor_position(&newplace);
            }
            break;

        case GTK_MOVEMENT_WORDS:
            if (count < 0) {
                gtk_text_iter_backward_visible_word_starts(&newplace, -count);
            } else if (count > 0) {
                if (!gtk_text_iter_forward_visible_word_ends(&newplace, count)) {
                    gtk_text_iter_forward_to_line_end(&newplace);
                }
            }
            break;

        case GTK_MOVEMENT_DISPLAY_LINES:
            updateVirtualCursor = false;
            jumpALine(&newplace, count);
            break;

        case GTK_MOVEMENT_PARAGRAPHS:
            if (count > 0) {
                if (!gtk_text_iter_ends_line(&newplace)) {
                    gtk_text_iter_forward_to_line_end(&newplace);
                    --count;
                }
                gtk_text_iter_forward_visible_lines(&newplace, count);
                gtk_text_iter_forward_to_line_end(&newplace);
            } else if (count < 0) {
                if (gtk_text_iter_get_line_offset(&newplace) > 0) {
                    gtk_text_iter_set_line_offset(&newplace, 0);
                }
                gtk_text_iter_forward_visible_lines(&newplace, count);
                gtk_text_iter_set_line_offset(&newplace, 0);
            }
            break;

        case GTK_MOVEMENT_DISPLAY_LINE_ENDS:
        case GTK_MOVEMENT_PARAGRAPH_ENDS:
            if (count > 0) {
                if (!gtk_text_iter_ends_line(&newplace)) {
                    gtk_text_iter_forward_to_line_end(&newplace);
                }
            } else if (count < 0) {
                gtk_text_iter_set_line_offset(&newplace, 0);
            }
            break;

        case GTK_MOVEMENT_BUFFER_ENDS:
            if (count > 0) {
                gtk_text_buffer_get_end_iter(this->buffer.get(), &newplace);
            } else if (count < 0) {
                gtk_text_buffer_get_iter_at_offset(this->buffer.get(), &newplace, 0);
            }
            break;

        default:
            break;
    }

    // call moveCursorIterator() even if the cursor hasn't moved, since it cancels the selection
    moveCursorIterator(&newplace, extendSelection);

    if (updateVirtualCursor) {
        computeVirtualCursorPosition();
    }

    if (gtk_text_iter_equal(&insert, &newplace)) {
        // Patch 12.3 ("table writing assist"): the cursor failed to move any further - exactly the
        // "no more room" condition the feature is about. Only plain arrow-key movements (a single
        // character left/right, or one display line up/down) count - not e.g. Ctrl+Arrow (word
        // movement) or Home/End, which use different `step` values and so never reach here.
        if (this->tableMode) {
            int dx = 0;
            int dy = 0;
            if (step == GTK_MOVEMENT_VISUAL_POSITIONS) {
                dx = (count < 0) ? -1 : 1;
            } else if (step == GTK_MOVEMENT_DISPLAY_LINES) {
                dy = (count < 0) ? -1 : 1;
            }
            if ((dx != 0 || dy != 0) && this->tryNavigateToAdjacentCell(dx, dy)) {
                // `this` may have just been destroyed (see tryNavigateToAdjacentCell's own comment) -
                // return immediately, without touching any member or calling anything else below.
                return;
            }
        }
        gtk_widget_error_bell(this->xournalWidget);
    }
}

void TextEditor::findPos(GtkTextIter* iter, double xPos, double yPos) const {
    int index = 0;
    int trailing = 0;
    pango_layout_xy_to_index(this->getUpToDateLayout(), round_cast<int>(xPos * PANGO_SCALE),
                             round_cast<int>(yPos * PANGO_SCALE), &index, &trailing);
    /*
     * trailing is non-zero iff the abscissa is past the middle of the grapheme.
     * In this case, it contains the length of the grapheme in utf8 char count.
     * This way, we put the cursor after the grapheme when clicking past the middle of the grapheme.
     */
    *iter = getIteratorAtByteOffset(this->buffer.get(), index);
    gtk_text_iter_forward_chars(iter, trailing);
}

void TextEditor::updateTextElementContent() { this->textElement->setText(cloneToStdString(this->buffer.get())); }

void TextEditor::contentsChanged(bool forceCreateUndoAction) {
    // Todo: Reinstate text edition undo stack
    this->layoutStatus = LayoutStatus::NEEDS_COMPLETE_UPDATE;
    this->computeVirtualCursorPosition();
}

void TextEditor::markPos(double x, double y, bool extendSelection) {
    GtkTextIter newplace = getIteratorAtCursor(this->buffer.get());

    findPos(&newplace, x, y);

    // call moveCursorIterator() even if the cursor hasn't moved, since it cancels the selection
    moveCursorIterator(&newplace, extendSelection);
    computeVirtualCursorPosition();
}

void TextEditor::mousePressed(double x, double y) {
    this->mouseDown = true;
    // Todo select if SHIFT is pressed
    markPos(x, y, false);
}

void TextEditor::mouseMoved(double x, double y) {
    if (this->mouseDown) {
        markPos(x, y, true);
    }
}

void TextEditor::mouseReleased() { this->mouseDown = false; }

void TextEditor::jumpALine(GtkTextIter* textIter, int count) {
    int cursorLine = gtk_text_iter_get_line(textIter);

    if (cursorLine + count < 0) {
        return;
    }

    PangoLayoutLine* line = pango_layout_get_line_readonly(this->layout.get(), cursorLine + count);
    if (line == nullptr) {
        return;
    }

    int index = 0;
    int trailing = 0;
    pango_layout_line_x_to_index(line, this->virtualCursorAbscissa, &index, &trailing);
    /*
     * trailing is non-zero iff the abscissa is past the middle of the grapheme.
     * In this case, it contains the length of the grapheme in utf8 char count.
     */
    *textIter = getIteratorAtByteOffset(this->buffer.get(), index);
    gtk_text_iter_forward_chars(textIter, trailing);
}

void TextEditor::computeVirtualCursorPosition() {
    int offset = getByteOffsetOfCursor(this->buffer.get());

    PangoRectangle rect = {0};
    pango_layout_index_to_pos(this->getUpToDateLayout(), offset, &rect);
    this->virtualCursorAbscissa = rect.x;
}

void TextEditor::moveCursorIterator(const GtkTextIter* newLocation, gboolean extendSelection) {
    bool selectionChanged = true;
    if (extendSelection) {
        if (auto oldLoc = getIteratorAtCursor(this->buffer.get()); gtk_text_iter_equal(newLocation, &oldLoc)) {
            // Nothing changed
            return;
        }
        gtk_text_buffer_move_mark_by_name(this->buffer.get(), "insert", newLocation);
        control->setCopyCutEnabled(true);
    } else {
        // if !extendSelection, we clear the selection even if the cursor does not move
        selectionChanged = gtk_text_buffer_get_has_selection(this->buffer.get());
        gtk_text_buffer_place_cursor(this->buffer.get(), newLocation);
        control->setCopyCutEnabled(false);
    }

    if (this->cursorBlink) {
        // Whenever the cursor moves, the blinking cycle restarts from the start (i.e. the cursor is first shown).
        this->cursorVisible = false;  // Will be toggled to true by BlinkTimer::callback before the repaint
        blinkCallback(this);
    }

    if (selectionChanged) {
        // The selection background color is set through Pango attributes
        this->layoutStatus = LayoutStatus::NEEDS_ATTRIBUTES_UPDATE;
        // Repaint the entire box. Computing the exact area that was (un)selected would be better but complicated
        this->repaintEditor(false);
    } else {
        repaintCursorAfterChange();
    }
}

void TextEditor::updateCursorBox() {
    this->cursorBox = computeCursorBox();

    if (!viewPool->empty()) {
        // Inform the IM of the cursor location (for word selection popup's location)
        // We use the first view as the main view, as far as the IM is concerned
        auto box = viewPool->front().toWindowCoordinates(xoj::util::Rectangle<double>(this->cursorBox));

        GdkRectangle cursorRect;  // cursor position in window coordinates
        cursorRect.x = static_cast<int>(box.x);
        cursorRect.y = static_cast<int>(box.y);
        cursorRect.height = static_cast<int>(box.height);
        cursorRect.width = static_cast<int>(box.width);
        gtk_im_context_set_cursor_location(this->imContext.get(), &cursorRect);
    }
}

static auto whitespace(gunichar ch, gpointer user_data) -> gboolean { return (ch == ' ' || ch == '\t'); }

static auto not_whitespace(gunichar ch, gpointer user_data) -> gboolean { return !whitespace(ch, user_data); }

static auto find_whitepace_region(const GtkTextIter* center, GtkTextIter* start, GtkTextIter* end) -> gboolean {
    *start = *center;
    *end = *center;

    if (gtk_text_iter_backward_find_char(start, not_whitespace, nullptr, nullptr)) {
        gtk_text_iter_forward_char(start); /* we want the first whitespace... */
    }
    if (whitespace(gtk_text_iter_get_char(end), nullptr)) {
        gtk_text_iter_forward_find_char(end, not_whitespace, nullptr, nullptr);
    }

    return !gtk_text_iter_equal(start, end);
}

void TextEditor::deleteFromCursor(GtkDeleteType type, int count) {

    this->resetImContext();

    if (type == GTK_DELETE_CHARS) {
        // Char delete deletes the selection, if one exists
        if (gtk_text_buffer_delete_selection(this->buffer.get(), true, true)) {
            this->contentsChanged(true);
            this->repaintEditor();
            return;
        }
    }

    GtkTextIter insert = getIteratorAtCursor(this->buffer.get());

    GtkTextIter start = insert;
    GtkTextIter end = insert;

    switch (type) {
        case GTK_DELETE_CHARS:
            gtk_text_iter_forward_cursor_positions(&end, count);
            break;

        case GTK_DELETE_WORD_ENDS:
            if (count > 0) {
                gtk_text_iter_forward_word_ends(&end, count);
            } else if (count < 0) {
                gtk_text_iter_backward_word_starts(&start, 0 - count);
            }
            break;

        case GTK_DELETE_WORDS:
            break;

        case GTK_DELETE_DISPLAY_LINE_ENDS:
            break;

        case GTK_DELETE_DISPLAY_LINES:
            break;

        case GTK_DELETE_PARAGRAPH_ENDS:
            if (count > 0) {
                /* If we're already at a newline, we need to
                 * simply delete that newline, instead of
                 * moving to the next one.
                 */
                if (gtk_text_iter_ends_line(&end)) {
                    gtk_text_iter_forward_line(&end);
                    --count;
                }

                while (count > 0) {
                    if (!gtk_text_iter_forward_to_line_end(&end)) {
                        break;
                    }

                    --count;
                }
            } else if (count < 0) {
                if (gtk_text_iter_starts_line(&start)) {
                    gtk_text_iter_backward_line(&start);
                    if (!gtk_text_iter_ends_line(&end)) {
                        gtk_text_iter_forward_to_line_end(&start);
                    }
                } else {
                    gtk_text_iter_set_line_offset(&start, 0);
                }
                ++count;

                gtk_text_iter_backward_lines(&start, -count);
            }
            break;

        case GTK_DELETE_PARAGRAPHS:
            if (count > 0) {
                gtk_text_iter_set_line_offset(&start, 0);
                gtk_text_iter_forward_to_line_end(&end);

                /* Do the lines beyond the first. */
                while (count > 1) {
                    gtk_text_iter_forward_to_line_end(&end);
                    --count;
                }
            }

            break;

        case GTK_DELETE_WHITESPACE: {
            find_whitepace_region(&insert, &start, &end);
        } break;

        default:
            break;
    }

    if (!gtk_text_iter_equal(&start, &end)) {
        gtk_text_buffer_begin_user_action(this->buffer.get());

        if (!gtk_text_buffer_delete_interactive(this->buffer.get(), &start, &end, true)) {
            gtk_widget_error_bell(this->xournalWidget);
        }

        gtk_text_buffer_end_user_action(this->buffer.get());
    } else {
        gtk_widget_error_bell(this->xournalWidget);
    }

    this->contentsChanged();
    this->repaintEditor();
}

void TextEditor::backspace() {

    resetImContext();

    // Backspace deletes the selection, if one exists
    if (gtk_text_buffer_delete_selection(this->buffer.get(), true, true)) {
        this->contentsChanged();
        this->repaintEditor();
        return;
    }

    GtkTextIter insert = getIteratorAtCursor(this->buffer.get());

    if (gtk_text_buffer_backspace(this->buffer.get(), &insert, true, true)) {
        this->contentsChanged();
        this->repaintEditor();
    } else {
        gtk_widget_error_bell(this->xournalWidget);
    }
}

void TextEditor::linebreak() {
    this->resetImContext();
    iMCommitCallback(nullptr, "\n", this);

    control->getCursor()->setInvisible(true);
}

void TextEditor::tabulation() {
    resetImContext();
    Settings* settings = control->getSettings();
    if (!settings->getUseSpacesAsTab()) {
        iMCommitCallback(nullptr, "\t", this);
    } else {
        std::string indent(static_cast<size_t>(settings->getNumberOfSpacesForTab()), ' ');
        iMCommitCallback(nullptr, indent.c_str(), this);
    }

    control->getCursor()->setInvisible(true);
}


void TextEditor::copyToClipboard() const {
    auto* clipboard = gtk_widget_get_clipboard(this->xournalWidget);
    gtk_text_buffer_copy_clipboard(this->buffer.get(), clipboard);
}

void TextEditor::cutToClipboard() {
    auto* clipboard = gtk_widget_get_clipboard(this->xournalWidget);
    gtk_text_buffer_cut_clipboard(this->buffer.get(), clipboard, true);

    this->contentsChanged(true);
    this->repaintEditor();
}

void TextEditor::pasteFromClipboard() {
    auto* clipboard = gtk_widget_get_clipboard(this->xournalWidget);
    gtk_text_buffer_paste_clipboard(this->buffer.get(), clipboard, nullptr, true);
}

#if GTK_MAJOR_VERSION == 3
void TextEditor::bufferPasteDoneCallback(GtkTextBuffer* buffer, GtkClipboard* clipboard, TextEditor* te) {
#else
void TextEditor::bufferPasteDoneCallback(GtkTextBuffer* buffer, GdkClipboard* clipboard, TextEditor* te) {
#endif
    te->contentsChanged(true);
    te->repaintEditor();
}

void TextEditor::resetImContext() {
    if (this->needImReset) {
        this->needImReset = false;
        gtk_im_context_reset(this->imContext.get());
    }
}

/*
 * Blink!
 */
void TextEditor::blinkCallback(TextEditor* te) {
    te->cursorVisible = !te->cursorVisible;
    auto time = te->cursorVisible ? te->cursorBlinkingTimeOn : te->cursorBlinkingTimeOff;
    te->blinkTimer = g_timeout_add(time, xoj::util::wrap_for_once_v<blinkCallback>, te);

    Range dirtyRange = te->cursorBox;
    dirtyRange.translate(te->textElement->getX(), te->textElement->getY());
    te->viewPool->dispatch(xoj::view::TextEditionView::FLAG_DIRTY_REGION, dirtyRange);
}

void TextEditor::setTextToPangoLayout(PangoLayout* pl) const {
    std::string_view preed(preeditString);

    if (!preed.empty()) {
        // When using an Input Method, we need to insert the preeditString into the text at the cursor location
        std::string txt = cloneWithInsertToStdString(this->buffer.get(), preed);

        int pos = getByteOffsetOfCursor(this->buffer.get());
        xoj::util::PangoAttrListSPtr attrlist(pango_attr_list_new(), xoj::util::adopt);
        pango_attr_list_splice(attrlist.get(), this->preeditAttrList.get(), pos, static_cast<int>(preed.length()));

        pango_layout_set_attributes(pl, attrlist.get());

        pango_layout_set_text(pl, txt.c_str(), static_cast<int>(txt.length()));
    } else {
        setSelectionAttributesToPangoLayout(pl);
        pango_layout_set_text(pl, cloneToCString(this->buffer.get()).get(), -1);
    }
}

Color TextEditor::getSelectionColor() const { return this->control->getSettings()->getSelectionColor(); }

void TextEditor::setSelectionAttributesToPangoLayout(PangoLayout* pl) const {
    xoj::util::PangoAttrListSPtr attrlist(pango_attr_list_new(), xoj::util::adopt);

    GtkTextIter start;
    GtkTextIter end;
    bool hasSelection = gtk_text_buffer_get_selection_bounds(this->buffer.get(), &start, &end);

    if (hasSelection) {
        auto selectionColorU16 = Util::argb_to_ColorU16(this->getSelectionColor());
        PangoAttribute* attrib =
                pango_attr_background_new(selectionColorU16.red, selectionColorU16.green, selectionColorU16.blue);
        attrib->start_index = static_cast<unsigned int>(getByteOffsetOfIterator(start));
        attrib->end_index = static_cast<unsigned int>(getByteOffsetOfIterator(end));

        pango_attr_list_insert(attrlist.get(), attrib);  // attrlist takes ownership of attrib
    }

    pango_layout_set_attributes(pl, attrlist.get());
}

auto TextEditor::computeBoundingBox() const -> Range {
    /*
     * NB: we cannot rely on Text::calcSize directly, since it would not take the size changes due to the IM
     * preeditString into account.
     */
    int w = 0;
    int h = 0;
    pango_layout_get_size(getUpToDateLayout(), &w, &h);
    double width = (static_cast<double>(w)) / PANGO_SCALE;
    double height = (static_cast<double>(h)) / PANGO_SCALE;
    double x = textElement->getX();
    double y = textElement->getY();

    // Warning: width can be negative (e.g. for languages written from right to left)
    Range res(x, y);
    res.addPoint(x + width, y + height);
    return res;
}

auto TextEditor::getUpToDateLayout() const -> PangoLayout* {
    switch (layoutStatus) {
        case LayoutStatus::NEEDS_COMPLETE_UPDATE:
            setTextToPangoLayout(this->layout.get());
            break;
        case LayoutStatus::NEEDS_ATTRIBUTES_UPDATE:
            setSelectionAttributesToPangoLayout(this->layout.get());
            break;
        case LayoutStatus::UP_TO_DATE:
            break;
    }
    layoutStatus = LayoutStatus::UP_TO_DATE;
    return this->layout.get();
}

auto TextEditor::getCursorBox() const -> const Range& { return this->cursorBox; }

auto TextEditor::getContentBoundingBox() const -> const Range& { return this->previousBoundingBox; }

bool TextEditor::isCursorVisible() const { return cursorVisible; }

auto TextEditor::computeCursorBox() const -> Range {
    // Compute the bounding box of the active grapheme (i.e. the one just after the cursor)
    int offset = getByteOffsetOfCursor(this->buffer.get());
    if (this->preeditString && this->preeditCursor != 0) {
        const gchar* preeditText = this->preeditString.get();
        offset += static_cast<int>(g_utf8_offset_to_pointer(preeditText, preeditCursor) - preeditText);
    }
    PangoRectangle rect = {0};
    pango_layout_index_to_pos(getUpToDateLayout(), offset, &rect);
    const double ratio = 1.0 / PANGO_SCALE;

    // Warning: rect.width could be negative (e.g. for languages written from right to left).
    Range res(rect.x * ratio, rect.y * ratio);
    res.addPoint((rect.x + (cursorOverwrite ? rect.width : 0.0)) * ratio, (rect.y + rect.height) * ratio);
    return res;
}

void TextEditor::recenterInTableCell() {
    if (!this->tableMode) {
        return;
    }
    Range box = this->computeBoundingBox();
    double width = box.maxX - box.minX;
    double height = box.maxY - box.minY;
    this->textElement->setX(this->tableCellBounds.x + (this->tableCellBounds.width - width) / 2.0);
    this->textElement->setY(this->tableCellBounds.y + (this->tableCellBounds.height - height) / 2.0);
}

void TextEditor::adjustTableModeFontSize() {
    if (!this->tableMode) {
        return;
    }
    // Patch 12.2: linear search, in small steps, for the font size that best fits the cell right now
    // - shrinking if the text currently overflows (down to MIN_TABLE_MODE_FONT_SIZE), or growing back
    // towards the target size otherwise (patch 12.6 - see below for what that target is), as far as
    // it fits. A linear (not binary) search was chosen deliberately: at typical table font sizes,
    // only a handful of steps are ever needed, so the simplicity is worth more here than the
    // (negligible) performance difference.
    constexpr double FONT_SIZE_STEP = 0.5;
    constexpr double MIN_TABLE_MODE_FONT_SIZE = 6.0;

    auto measure = [this]() -> std::pair<double, double> {
        Range box = this->computeBoundingBox();
        return {box.maxX - box.minX, box.maxY - box.minY};
    };
    auto overflows = [this](double w, double h) {
        // Patch 12.4: text must never touch the cell's own border lines - kept at least MARGIN away
        // from each of them. Centering (recenterInTableCell()) is unaffected and still uses the full
        // cell.
        constexpr double MARGIN = 1.0;
        return w > this->tableCellBounds.width - 2 * MARGIN || h > this->tableCellBounds.height - 2 * MARGIN;
    };
    // Patch 12.6: the grow-back target is the font size as explicitly chosen by the user
    // (Settings::getFont()), queried live - NOT tableModeOriginalFontSize (the size this text
    // happened to have when this editing session started). Settings::getFont() is only ever updated
    // by Control::fontChanged(), which fires exclusively on a genuine user interaction with the font
    // picker - unlike Control::setFontSelected(), which merely updates the picker's displayed value
    // (e.g. every time a text is opened for editing) without touching Settings at all. Using the
    // picker's raw displayed value here would have been circular, since opening this very table-mode
    // text is itself one of the things that overwrites what the picker displays.
    double targetSize = this->control->getSettings()->getFont().getSize();

    auto setSize = [this](double size) {
        this->textElement->getFont().setSize(size);
        this->textElement->updatePangoFont(this->layout.get());
    };

    double currentSize = this->textElement->getFontSize();
    auto [w, h] = measure();

    if (overflows(w, h)) {
        while (currentSize > MIN_TABLE_MODE_FONT_SIZE && overflows(w, h)) {
            currentSize = std::max(MIN_TABLE_MODE_FONT_SIZE, currentSize - FONT_SIZE_STEP);
            setSize(currentSize);
            std::tie(w, h) = measure();
        }
    } else if (currentSize < targetSize) {
        while (currentSize < targetSize) {
            double nextSize = std::min(targetSize, currentSize + FONT_SIZE_STEP);
            setSize(nextSize);
            auto [nw, nh] = measure();
            if (overflows(nw, nh)) {
                setSize(currentSize);  // revert - nextSize doesn't fit
                break;
            }
            currentSize = nextSize;
            w = nw;
            h = nh;
        }
    }
}

void TextEditor::repaintEditor(bool sizeChanged) {
    Range dirtyRange(this->previousBoundingBox);
    if (sizeChanged) {
        this->previousBoundingBox = this->computeBoundingBox();
        dirtyRange = dirtyRange.unite(this->previousBoundingBox);

        // Patch 12.1 ("table writing assist"): keep the text centered within its detected table cell
        // as its content (and therefore its size) changes. Patch 12.2: before recentering, first
        // shrink the font if the text now overflows the cell (down to a 6pt floor), or grow it back
        // towards its original size if there is now room to do so. Repositioning/resizing changes the
        // bounding box again, so it must be recomputed once more for the dirty-region tracking to stay
        // correct.
        if (this->tableMode) {
            this->adjustTableModeFontSize();
            this->recenterInTableCell();
            this->previousBoundingBox = this->computeBoundingBox();
            dirtyRange = dirtyRange.unite(this->previousBoundingBox);
        }
    }
    this->updateCursorBox();
    this->viewPool->dispatch(xoj::view::TextEditionView::FLAG_DIRTY_REGION, dirtyRange);
}

void TextEditor::repaintCursorAfterChange() {
    Range dirtyRange = this->cursorBox;
    this->updateCursorBox();
    dirtyRange = dirtyRange.unite(this->cursorBox);
    dirtyRange.translate(this->textElement->getX(), this->textElement->getY());
    this->viewPool->dispatch(xoj::view::TextEditionView::FLAG_DIRTY_REGION, dirtyRange);
}

void TextEditor::finalizeEdition() {

    auto* doc = this->control->getDocument();
    UndoRedoHandler* undo = this->control->getUndoRedoHandler();

    this->control->setFontSelected(this->control->getSettings()->getFont());

    if (this->bufferEmpty()) {
        // Delete the edited element from layer
        if (originalTextElement) {
            auto eraseDeleteUndoAction = std::make_unique<DeleteUndoAction>(page, true);
            doc->lock();
            Layer* layer = this->page->getSelectedLayer();
            auto [orig, elementIndex] = layer->removeElement(originalTextElement);
            doc->unlock();
            if (elementIndex != Element::InvalidIndex) [[likely]] {
                eraseDeleteUndoAction->addElement(layer, std::move(orig), elementIndex);
                undo->addUndoAction(std::move(eraseDeleteUndoAction));
            }  // A warning has already been issued otherwise
            originalTextElement = nullptr;
        }
        this->viewPool->dispatchAndClear(xoj::view::TextEditionView::FINALIZATION_REQUEST, this->previousBoundingBox);
        return;
    }

    this->updateTextElementContent();
    if (originalTextElement) {
        // Modifying a preexisting element
        this->viewPool->dispatchAndClear(xoj::view::TextEditionView::FINALIZATION_REQUEST, this->previousBoundingBox);

        doc->lock();
        Layer* layer = this->page->getSelectedLayer();
        auto [orig, _] = layer->removeElement(this->originalTextElement);
        auto ptr = this->textElement.get();
        layer->addElement(std::move(this->textElement));
        doc->unlock();

        this->page->fireElementChanged(ptr);

        if (orig) [[likely]] {
            xoj_assert(orig.get() == this->originalTextElement);
            this->originalTextElement->setInEditing(false);
            undo->addUndoAction(std::make_unique<TextBoxUndoAction>(this->page, layer, ptr, std::move(orig)));
        } else {
            // A warning has already been issued
            undo->addUndoAction(std::make_unique<InsertUndoAction>(this->page, layer, ptr));
        }
        originalTextElement = nullptr;
    } else {
        // Creating a new element
        auto ptr = this->textElement.get();
        doc->lock();
        Layer* layer = this->page->getSelectedLayer();
        layer->addElement(std::move(this->textElement));
        doc->unlock();
        this->viewPool->dispatchAndClear(xoj::view::TextEditionView::FINALIZATION_REQUEST, this->previousBoundingBox);
        this->page->fireElementChanged(ptr);
        undo->addUndoAction(std::make_unique<InsertUndoAction>(page, layer, ptr));
    }
}

/**
 * Patch 12.1 ("table writing assist") - geometric threshold below which a stroke's bounding box side
 * counts as "thin" (i.e. it's effectively a straight line, not a genuine 2D shape). Independently
 * reimplemented here from scratch for this feature - deliberately NOT shared with or dependent on the
 * (separate) alignment_snap patch series, which has its own equivalent, user-configurable constant.
 */
constexpr double TABLE_THIN_AXIS_THRESHOLD = 3.0;

/**
 * Looks for a "table cell" containing the point (x, y): a rectangle bounded, on at least 3 of its 4
 * sides (left/right/top/bottom), by the nearest thin, straight strokes whose own extent actually
 * spans across the point on the perpendicular axis (so a line elsewhere on the page, not really
 * forming a wall at this position, is not mistaken for one). If exactly one side has no such
 * bounding stroke (e.g. the open bottom of the last row of a table), that side is mirrored from its
 * opposite side, so the returned cell is always a well-defined rectangle centered on (x, y) along
 * that axis. Returns std::nullopt if fewer than 3 sides are found.
 */
static auto detectTableCell(double x, double y, Layer* layer, double fontSize,
                             const xoj::util::Rectangle<double>& visibleRect)
        -> std::optional<xoj::util::Rectangle<double>> {
    double leftX = -std::numeric_limits<double>::infinity();
    double rightX = std::numeric_limits<double>::infinity();
    double topY = -std::numeric_limits<double>::infinity();
    double bottomY = std::numeric_limits<double>::infinity();
    bool hasLeft = false;
    bool hasRight = false;
    bool hasTop = false;
    bool hasBottom = false;
    // Patch 12.4: the full shaft of each found boundary line is kept around (not just its centerline
    // coordinate), so that if a 4th side is missing, its own endpoint can be used to close off the
    // cell - see below.
    xoj::util::Rectangle<double> leftLine;
    xoj::util::Rectangle<double> rightLine;
    xoj::util::Rectangle<double> topLine;
    xoj::util::Rectangle<double> bottomLine;

    for (auto& elPtr: layer->getElements()) {
        Element* el = elPtr.get();
        if (dynamic_cast<const Stroke*>(el) == nullptr) {
            continue;
        }
        // Patch 12.8: only consider strokes currently visible to the user, not every stroke on the
        // whole page - both for performance on large pages, and because a stroke scrolled far off
        // screen shouldn't silently participate in a cell the user can't even see.
        if (!el->intersectsArea(visibleRect.x, visibleRect.y, visibleRect.width, visibleRect.height)) {
            continue;
        }
        xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
        bool isVertical = shaft.width <= TABLE_THIN_AXIS_THRESHOLD && shaft.height > TABLE_THIN_AXIS_THRESHOLD;
        bool isHorizontal = shaft.height <= TABLE_THIN_AXIS_THRESHOLD && shaft.width > TABLE_THIN_AXIS_THRESHOLD;
        if (isVertical && shaft.y <= y && y <= shaft.y + shaft.height) {
            double lineX = shaft.x + shaft.width / 2.0;
            if (lineX <= x && lineX > leftX) {
                leftX = lineX;
                hasLeft = true;
                leftLine = shaft;
            } else if (lineX > x && lineX < rightX) {
                rightX = lineX;
                hasRight = true;
                rightLine = shaft;
            }
        } else if (isHorizontal && shaft.x <= x && x <= shaft.x + shaft.width) {
            double lineY = shaft.y + shaft.height / 2.0;
            if (lineY <= y && lineY > topY) {
                topY = lineY;
                hasTop = true;
                topLine = shaft;
            } else if (lineY > y && lineY < bottomY) {
                bottomY = lineY;
                hasBottom = true;
                bottomLine = shaft;
            }
        }
    }

    // Patch 12.11: special case - 3+ vertical lines all crossed by ONE shared horizontal line
    // positioned close to their own top extremity (within 25% of the verticals' own length) - see the
    // feature request's screenshots. Rather than treating this as an ordinary 3/4-sided cell, or
    // falling back to the font-size-based slot subdivision (patch 12.7/12.10), the header horizontal
    // line's own distance from the verticals' own top defines a repeating "row height" that tiles
    // seamlessly downward (no gap, unlike patch 12.7's font-based slots) as far as the verticals' own
    // extent allows. This is NOT a general, reversible rule - it only ever applies to this exact
    // configuration (multiple verticals, one crossing horizontal near their top), never to a
    // rotated/mirrored equivalent (multiple horizontals, one crossing vertical near an edge).
    //
    // Patch 12.12: CORRECTIF - a "vertical table" is, by definition, crossed by EXACTLY ONE
    // horizontal line - never more. The rule below used to trigger as soon as topLine alone crossed
    // 3+ verticals near their top, with no check for any OTHER horizontal line crossing those same
    // verticals elsewhere - meaning a genuine classic multi-row table (patch 12.4/12.9/12.10) whose
    // top row simply happened to sit close to the verticals' own top was wrongly hijacked by this
    // special case. A second pass now looks for any other horizontal line crossing any of the same
    // verticals; if one is found, this whole special case is skipped, falling through to the classic
    // detection below instead.
    if (hasLeft && hasRight && hasTop) {
        std::vector<xoj::util::Rectangle<double>> crossedVerticals;
        for (auto& elPtr: layer->getElements()) {
            Element* el = elPtr.get();
            if (dynamic_cast<const Stroke*>(el) == nullptr) {
                continue;
            }
            if (!el->intersectsArea(visibleRect.x, visibleRect.y, visibleRect.width, visibleRect.height)) {
                continue;
            }
            xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
            bool isVertical = shaft.width <= TABLE_THIN_AXIS_THRESHOLD && shaft.height > TABLE_THIN_AXIS_THRESHOLD;
            double lineX = shaft.x + shaft.width / 2.0;
            if (isVertical && shaft.y <= topY && topY <= shaft.y + shaft.height && lineX >= topLine.x &&
                lineX <= topLine.x + topLine.width) {
                crossedVerticals.push_back(shaft);
            }
        }

        bool hasOtherHorizontalCrossing = false;
        for (auto& elPtr: layer->getElements()) {
            Element* el = elPtr.get();
            if (dynamic_cast<const Stroke*>(el) == nullptr) {
                continue;
            }
            if (!el->intersectsArea(visibleRect.x, visibleRect.y, visibleRect.width, visibleRect.height)) {
                continue;
            }
            xoj::util::Rectangle<double> shaft = el->getSnappedBounds();
            bool isHorizontal = shaft.height <= TABLE_THIN_AXIS_THRESHOLD && shaft.width > TABLE_THIN_AXIS_THRESHOLD;
            if (!isHorizontal) {
                continue;
            }
            if (shaft.x == topLine.x && shaft.y == topLine.y && shaft.width == topLine.width &&
                shaft.height == topLine.height) {
                continue;  // this IS topLine itself, encountered again while scanning the layer
            }
            double lineY = shaft.y + shaft.height / 2.0;
            for (const auto& v: crossedVerticals) {
                double vX = v.x + v.width / 2.0;
                if (v.y <= lineY && lineY <= v.y + v.height && vX >= shaft.x && vX <= shaft.x + shaft.width) {
                    hasOtherHorizontalCrossing = true;
                    break;
                }
            }
            if (hasOtherHorizontalCrossing) {
                break;
            }
        }

        double verticalTop = std::min(leftLine.y, rightLine.y);
        double verticalBottom = std::min(leftLine.y + leftLine.height, rightLine.y + rightLine.height);
        double verticalsLength = std::min(leftLine.height, rightLine.height);
        double rowHeight = topY - verticalTop;
        if (!hasOtherHorizontalCrossing && crossedVerticals.size() >= 3 && rowHeight > 0 &&
            rowHeight <= 0.25 * verticalsLength) {
            double rowTop;
            double rowBottom;
            if (y < topY) {
                // Clicked within the header row itself, above the horizontal line.
                rowTop = verticalTop;
                rowBottom = topY;
            } else {
                int rowIndex = static_cast<int>(std::floor((y - topY) / rowHeight));
                rowIndex = std::max(0, rowIndex);
                rowTop = topY + rowIndex * rowHeight;
                rowBottom = rowTop + rowHeight;
            }
            if (rowBottom <= verticalBottom) {
                return xoj::util::Rectangle<double>(leftX, rowTop, rightX - leftX, rowBottom - rowTop);
            }
            // else: no room for a row here - fall through to the classic detection below.
        }
    }

    int foundCount = (hasLeft ? 1 : 0) + (hasRight ? 1 : 0) + (hasTop ? 1 : 0) + (hasBottom ? 1 : 0);
    if (foundCount < 3) {
        return std::nullopt;
    }

    // Patch 12.9: a found boundary that doesn't genuinely connect to ANY of its adjacent found
    // perpendicular boundaries (left-top, left-bottom, right-top, right-bottom - never left-right or
    // top-bottom, which are parallel) is no longer treated as rejecting the whole cell outright
    // (patch 12.8's stricter-but-too-blunt behavior). Instead, that ONE offending boundary alone is
    // dropped (as if it had never been found) - a genuinely 3-sided cell whose open side happens to
    // coincidentally line up with some distant, unrelated stroke elsewhere on the page (or just
    // visible on screen) would otherwise have been rejected entirely, when it should simply fall
    // through to the missing-side handling right below, exactly as if that distant stroke didn't
    // exist at all.
    auto rectanglesIntersect = [](const xoj::util::Rectangle<double>& a, const xoj::util::Rectangle<double>& b) {
        return a.x <= b.x + b.width && a.x + a.width >= b.x && a.y <= b.y + b.height && a.y + a.height >= b.y;
    };
    bool leftConnects = !hasLeft || (hasTop && rectanglesIntersect(leftLine, topLine)) ||
                        (hasBottom && rectanglesIntersect(leftLine, bottomLine)) || (!hasTop && !hasBottom);
    bool rightConnects = !hasRight || (hasTop && rectanglesIntersect(rightLine, topLine)) ||
                         (hasBottom && rectanglesIntersect(rightLine, bottomLine)) || (!hasTop && !hasBottom);
    bool topConnects = !hasTop || (hasLeft && rectanglesIntersect(topLine, leftLine)) ||
                       (hasRight && rectanglesIntersect(topLine, rightLine)) || (!hasLeft && !hasRight);
    bool bottomConnects = !hasBottom || (hasLeft && rectanglesIntersect(bottomLine, leftLine)) ||
                          (hasRight && rectanglesIntersect(bottomLine, rightLine)) || (!hasLeft && !hasRight);
    if (!leftConnects) {
        hasLeft = false;
    }
    if (!rightConnects) {
        hasRight = false;
    }
    if (!topConnects) {
        hasTop = false;
    }
    if (!bottomConnects) {
        hasBottom = false;
    }

    foundCount = (hasLeft ? 1 : 0) + (hasRight ? 1 : 0) + (hasTop ? 1 : 0) + (hasBottom ? 1 : 0);
    if (foundCount < 3) {
        return std::nullopt;
    }

    // Patch 12.7: a column bounded on the left, right and top, but left entirely open at the bottom
    // (no row structure at all below the header line - see the feature request's second example) is
    // subdivided into repeated vertical "slots" instead of forming one giant cell spanning the whole
    // column: each slot is fontSize tall, with a SLOT_GAP gap before the next one starts, both
    // measured from just below the top line - and (x, y) determines which slot is being targeted.
    // Slots stop being offered once they would extend past the bounding verticals' own bottom
    // extremity.
    //
    // Patch 12.10: subdivision only kicks in if there is room for AT LEAST TWO slots (i.e. a single
    // slot plus one full gap plus a second slot) - a single slot's worth of height (or less) doesn't
    // meaningfully subdivide anything, so it falls through to the classic 3-sided rule below (patch
    // 12.4 / rule 5) instead, treating the whole open column as one ordinary cell closed off by the
    // bounding verticals' own bottom extremity.
    if (hasLeft && hasRight && hasTop && !hasBottom) {
        constexpr double SLOT_GAP = 10.0;
        double columnBottomLimit = std::min(leftLine.y + leftLine.height, rightLine.y + rightLine.height);
        double availableHeight = columnBottomLimit - topY;
        double minHeightForTwoSlots = 2 * fontSize + SLOT_GAP;
        if (availableHeight >= minHeightForTwoSlots) {
            double slotPeriod = fontSize + SLOT_GAP;
            int slotIndex = static_cast<int>(std::floor((y - topY) / slotPeriod));
            slotIndex = std::max(0, slotIndex);
            double slotTop = topY + slotIndex * slotPeriod;
            double slotBottom = slotTop + fontSize;
            if (slotBottom > columnBottomLimit) {
                return std::nullopt;
            }
            return xoj::util::Rectangle<double>(leftX, slotTop, rightX - leftX, slotBottom - slotTop);
        }
    }

    // Patch 12.4: a missing side is no longer mirrored from the click point - it is instead closed
    // off by the matching endpoint of whichever adjacent perpendicular line was found (top preferred,
    // then bottom, for a missing left/right side; left preferred, then right, for a missing top/
    // bottom side) - i.e. the actual extremity of that line's own shaft, not a point derived from
    // (x, y).
    if (!hasLeft) {
        leftX = hasTop ? topLine.x : bottomLine.x;
    }
    if (!hasRight) {
        rightX = hasTop ? (topLine.x + topLine.width) : (bottomLine.x + bottomLine.width);
    }
    if (!hasTop) {
        topY = hasLeft ? leftLine.y : rightLine.y;
    }
    if (!hasBottom) {
        bottomY = hasLeft ? (leftLine.y + leftLine.height) : (rightLine.y + rightLine.height);
    }

    return xoj::util::Rectangle<double>(leftX, topY, rightX - leftX, bottomY - topY);
}

void TextEditor::initializeEditionAt(double x, double y) {
    // Is there already a textfield?
    Text* text = nullptr;

    // Should we reverse this loop to select the most recent text rather than the oldest?
    for (auto&& e: this->page->getSelectedLayer()->getElements()) {
        if (e->getType() == ELEMENT_TEXT) {
            GdkRectangle matchRect = {gint(x), gint(y), 1, 1};
            if (e->intersectsArea(&matchRect)) {
                text = dynamic_cast<Text*>(e.get());
                break;
            }
        }
    }

    if (text == nullptr) {
        ToolHandler* h = this->control->getToolHandler();
        this->textElement = std::make_unique<Text>();
        this->textElement->setColor(h->getColor());
        this->textElement->setFont(control->getSettings()->getFont());

        // Patch 12.1 ("table writing assist"): if (x, y) falls inside a detected table cell, center
        // the new (still empty) text within it instead of the usual "top-left at the click point"
        // placement, and remember the cell + the font size at creation time for later (patch 12.1's
        // own dynamic recentering in repaintEditor(), and the future dynamic shrink/grow-back of
        // patch 12.2).
        std::optional<xoj::util::Rectangle<double>> cell;
        {
            size_t pageIndexForCell = this->control->getDocument()->indexOf(this->page);
            xoj::util::Rectangle<double>* visibleRectPtr =
                    this->control->getWindow()->getXournal()->getVisibleRect(pageIndexForCell);
            if (visibleRectPtr != nullptr) {
                cell = detectTableCell(x, y, this->page->getSelectedLayer(),
                                        this->control->getSettings()->getFont().getSize(), *visibleRectPtr);
                delete visibleRectPtr;
            }
        }
        if (cell) {
            this->tableMode = true;
            this->tableCellBounds = *cell;
            this->tableModeOriginalFontSize = this->textElement->getFontSize();
            double width = this->textElement->getElementWidth();
            double height = this->textElement->getElementHeight();
            this->textElement->setX(this->tableCellBounds.x + (this->tableCellBounds.width - width) / 2.0);
            this->textElement->setY(this->tableCellBounds.y + (this->tableCellBounds.height - height) / 2.0);
        } else {
            this->tableMode = false;
            this->textElement->setX(x);
            this->textElement->setY(y - this->textElement->getElementHeight() / 2);
        }

#ifdef ENABLE_AUDIO
        if (auto audioController = control->getAudioController(); audioController && audioController->isRecording()) {
            fs::path audioFilename = audioController->getAudioFilename();
            size_t sttime = audioController->getStartTime();
            size_t milliseconds = (as_unsigned(g_get_monotonic_time() / 1000) - sttime);
            this->textElement->setTimestamp(milliseconds);
            this->textElement->setAudioFilename(audioFilename);
        }
#endif
        this->originalTextElement = nullptr;
    } else {
        this->control->setFontSelected(text->getFont());
        this->originalTextElement = text;

        this->textElement = text->cloneText();

        text->setInEditing(true);
        this->page->fireElementChanged(text);

        // Patch 12.5 ("table writing assist"): if this existing text happens to already be PERFECTLY
        // centered within a detected table cell, re-enter "table mode" for it too, restoring the
        // dynamic font-size adaptation and centering (patches 12.1/12.2) as if it had just been
        // created there - rather than only ever granting these behaviors to brand new texts.
        double textCenterX = this->textElement->getX() + this->textElement->getElementWidth() / 2.0;
        double textCenterY = this->textElement->getY() + this->textElement->getElementHeight() / 2.0;
        std::optional<xoj::util::Rectangle<double>> cell;
        {
            size_t pageIndexForCell = this->control->getDocument()->indexOf(this->page);
            xoj::util::Rectangle<double>* visibleRectPtr =
                    this->control->getWindow()->getXournal()->getVisibleRect(pageIndexForCell);
            if (visibleRectPtr != nullptr) {
                cell = detectTableCell(textCenterX, textCenterY, this->page->getSelectedLayer(),
                                        this->control->getSettings()->getFont().getSize(), *visibleRectPtr);
                delete visibleRectPtr;
            }
        }
        if (cell) {
            constexpr double CENTER_EPS = 0.5;
            double expectedX = cell->x + (cell->width - this->textElement->getElementWidth()) / 2.0;
            double expectedY = cell->y + (cell->height - this->textElement->getElementHeight()) / 2.0;
            if (std::abs(this->textElement->getX() - expectedX) < CENTER_EPS &&
                std::abs(this->textElement->getY() - expectedY) < CENTER_EPS) {
                this->tableMode = true;
                this->tableCellBounds = *cell;
                this->tableModeOriginalFontSize = this->textElement->getFontSize();
            }
        }
    }
    this->layout = this->textElement->createPangoLayout();
    this->previousBoundingBox = Range(this->textElement->boundingRect());
    this->replaceBufferContent(this->textElement->getText());
}
