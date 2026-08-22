#include "ClipboardHandler.h"

#include <set>      // for multiset, operator!=
#include <utility>  // for move
#include <vector>   // for vector

#include <cairo-svg.h>      // for cairo_svg_surface_c...
#include <cairo.h>          // for cairo_create, cairo...
#include <glib-object.h>    // for g_object_unref, g_s...
#if GTK_MAJOR_VERSION == 3
#include <gdk/gdkpixbuf.h>  // for gdk_pixbuf_get_from_surface
#endif

#include "control/tools/EditSelection.h"          // for EditSelection
#include "model/Element.h"                        // for Element, ELEMENT_TEXT
#include "model/Text.h"                           // for Text
#include "util/Util.h"                            // for DPI_NORMALIZATION_F...
#include "util/gtk4_helper.h"                     // for gtk_widget_get_clipboard
#include "util/safe_casts.h"                      // for as_unsigned
#include "util/serializing/BinObjectEncoding.h"   // for BinObjectEncoding
#include "util/serializing/ObjectInputStream.h"   // for ObjectInputStream
#include "util/serializing/ObjectOutputStream.h"  // for ObjectOutputStream
#include "view/ElementContainerView.h"            // for ElementContainerView
#include "view/View.h"                            // for Context

#include "config.h"  // for PROJECT_STRING

using std::string;

ClipboardListener::~ClipboardListener() = default;

ClipboardHandler::ClipboardHandler(ClipboardListener* listener, GtkWidget* widget) {
    this->listener = listener;
    this->clipboard = gtk_widget_get_clipboard(widget);

    this->listener->clipboardCutCopyEnabled(false);

#if GTK_MAJOR_VERSION == 3
    this->handlerId = g_signal_connect(this->clipboard, "owner-change", G_CALLBACK(&ownerChangedCallback), this);
    gtk_clipboard_request_contents(clipboard, gdk_atom_intern_static_string("TARGETS"),
                                   reinterpret_cast<GtkClipboardReceivedFunc>(receivedClipboardContents), this);
#else
    this->handlerId = g_signal_connect(this->clipboard, "changed", G_CALLBACK(&ownerChangedCallback), this);
    this->clipboardUpdated();
#endif
}

ClipboardHandler::~ClipboardHandler() { g_signal_handler_disconnect(this->clipboard, this->handlerId); }

#if GTK_MAJOR_VERSION == 3
static GdkAtom atomXournal = gdk_atom_intern_static_string("application/xournal");
#else
static constexpr auto MIME_XOURNAL = "application/xournal";
#endif

auto ClipboardHandler::paste() -> bool {
#if GTK_MAJOR_VERSION == 3
    /* Request targets again, since the owner-change signal is not emitted on MacOS and under X11 with no XFIXES
     * extension. See https://docs.gtk.org/gdk3/struct.EventOwnerChange.html and
     * https://gitlab.gnome.org/GNOME/gtk/-/issues/1757 */
    gtk_clipboard_request_contents(clipboard, gdk_atom_intern_static_string("TARGETS"),
                                   reinterpret_cast<GtkClipboardReceivedFunc>(receivedClipboardContents), this);

    if (this->containsXournal) {
        gtk_clipboard_request_contents(this->clipboard, atomXournal,
                                       reinterpret_cast<GtkClipboardReceivedFunc>(pasteClipboardContents), this);
        return true;
    }
    if (this->containsText) {
        gtk_clipboard_request_text(this->clipboard, reinterpret_cast<GtkClipboardTextReceivedFunc>(pasteClipboardText),
                                   this);
        return true;
    }
    if (this->containsImage) {
        gtk_clipboard_request_image(this->clipboard,
                                    reinterpret_cast<GtkClipboardImageReceivedFunc>(pasteClipboardImage), this);
        return true;
    }

    return false;
#else
    // GdkClipboard::formats is always current - re-derive containsText/Xournal/Image synchronously
    // instead of the GTK3 round-trip through receivedClipboardContents.
    this->clipboardUpdated();

    if (this->containsXournal) {
        const char* mimeTypes[] = {MIME_XOURNAL, nullptr};
        gdk_clipboard_read_async(this->clipboard, mimeTypes, G_PRIORITY_DEFAULT, nullptr,
                                 reinterpret_cast<GAsyncReadyCallback>(pasteClipboardContents), this);
        return true;
    }
    if (this->containsText) {
        gdk_clipboard_read_text_async(this->clipboard, nullptr,
                                      reinterpret_cast<GAsyncReadyCallback>(pasteClipboardText), this);
        return true;
    }
    if (this->containsImage) {
        gdk_clipboard_read_texture_async(this->clipboard, nullptr,
                                         reinterpret_cast<GAsyncReadyCallback>(pasteClipboardImage), this);
        return true;
    }

    return false;
#endif
}

auto ClipboardHandler::cut() -> bool {
    bool result = this->copy();
    this->listener->deleteSelection();

    return result;
}

auto ElementCompareFunc(const Element* a, const Element* b) -> bool {
    if (a->getY() == b->getY()) {
        return (a->getX() - b->getX()) < 0;
    }
    return (a->getY() - b->getY()) < 0;
}

#if GTK_MAJOR_VERSION == 3
static GdkAtom atomSvg1 = gdk_atom_intern_static_string("image/svg");
static GdkAtom atomSvg2 = gdk_atom_intern_static_string("image/svg+xml");

// The contents of the clipboard
class ClipboardContents {
public:
    ClipboardContents(string text, GdkPixbuf* image, string svg, GString* str) {
        this->text = std::move(text);
        this->image = image;
        this->svg = std::move(svg);
        this->str = str;
    }

    ~ClipboardContents() {
        g_object_unref(this->image);
        g_string_free(this->str, true);
    }


    static void getFunction(GtkClipboard* clipboard, GtkSelectionData* selection, guint info,
                            ClipboardContents* contents) {
        GdkAtom target = gtk_selection_data_get_target(selection);

        if (target == gdk_atom_intern_static_string("UTF8_STRING")) {
            gtk_selection_data_set_text(selection, contents->text.c_str(), -1);
        } else if (target == gdk_atom_intern_static_string("image/png") ||
                   target == gdk_atom_intern_static_string("image/jpeg") ||
                   target == gdk_atom_intern_static_string("image/gif")) {
            gtk_selection_data_set_pixbuf(selection, contents->image);
        } else if (atomSvg1 == target || atomSvg2 == target) {
            gtk_selection_data_set(selection, target, 8, reinterpret_cast<guchar const*>(contents->svg.c_str()),
                                   static_cast<gint>(contents->svg.length()));
        } else if (atomXournal == target) {
            gtk_selection_data_set(selection, target, 8, reinterpret_cast<guchar*>(contents->str->str),
                                   static_cast<gint>(contents->str->len));
        }
    }

    static void clearFunction(GtkClipboard* clipboard, ClipboardContents* contents) { delete contents; }

private:
    string text;
    GdkPixbuf* image;
    string svg;
    GString* str;
};
#else
static constexpr auto MIME_SVG = "image/svg+xml";
#endif

static auto svgWriteFunction(GString* string, const unsigned char* data, unsigned int length) -> cairo_status_t {
    g_string_append_len(string, reinterpret_cast<const gchar*>(data), length);
    return CAIRO_STATUS_SUCCESS;
}

auto ClipboardHandler::copy() -> bool {
    if (!this->selection) {
        return false;
    }

    /////////////////////////////////////////////////////////////////
    // prepare xournal contents
    /////////////////////////////////////////////////////////////////

    ObjectOutputStream out(new BinObjectEncoding());

    out.writeString(PROJECT_STRING);

    this->selection->serialize(out);

    /////////////////////////////////////////////////////////////////
    // prepare text contents
    /////////////////////////////////////////////////////////////////

    std::multiset<const Text*, decltype(&ElementCompareFunc)> textElements(ElementCompareFunc);

    for (const Element* e: this->selection->getElementsView()) {
        if (e->getType() == ELEMENT_TEXT) {
            textElements.insert(dynamic_cast<const Text*>(e));
        }
    }

    string text{};
    for (const Text* t: textElements) {
        if (!text.empty()) {
            text += "\n";
        }
        text += t->getText();
    }

    /////////////////////////////////////////////////////////////////
    // prepare image contents: PNG
    /////////////////////////////////////////////////////////////////

    double dpiFactor = 1.0 / Util::DPI_NORMALIZATION_FACTOR * 300.0;

    int width = static_cast<int>(selection->getWidth() * dpiFactor);
    int height = static_cast<int>(selection->getHeight() * dpiFactor);
    cairo_surface_t* surfacePng = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    cairo_t* crPng = cairo_create(surfacePng);
    cairo_scale(crPng, dpiFactor, dpiFactor);

    cairo_translate(crPng, -selection->getOriginalXOnView(), -selection->getOriginalYOnView());

    xoj::view::ElementContainerView view(this->selection);
    view.draw(xoj::view::Context::createDefault(crPng));

    cairo_destroy(crPng);

#if GTK_MAJOR_VERSION == 3
    GdkPixbuf* image = gdk_pixbuf_get_from_surface(surfacePng, 0, 0, width, height);
#else
    // gdk_pixbuf_get_from_surface()/<gdk/gdkpixbuf.h> don't exist under GTK4. Rather than guess at
    // GdkMemoryTexture's raw pixel format/byte order, reuse the same "encode to memory" approach
    // already used for SVG below, and let gdk_texture_new_from_bytes() decode the PNG itself.
    GString* pngString = g_string_sized_new(1048576);  // 1MB
    cairo_surface_write_to_png_stream(surfacePng, reinterpret_cast<cairo_write_func_t>(svgWriteFunction), pngString);
    GBytes* pngBytes = g_bytes_new(pngString->str, pngString->len);
    GdkTexture* texture = gdk_texture_new_from_bytes(pngBytes, nullptr);
    g_bytes_unref(pngBytes);
    g_string_free(pngString, true);
#endif

    cairo_surface_destroy(surfacePng);

    /////////////////////////////////////////////////////////////////
    // prepare image contents: SVG
    /////////////////////////////////////////////////////////////////

    GString* svgString = g_string_sized_new(1048576);  // 1MB

    cairo_surface_t* surfaceSVG =
            cairo_svg_surface_create_for_stream(reinterpret_cast<cairo_write_func_t>(svgWriteFunction), svgString,
                                                selection->getWidth(), selection->getHeight());
    cairo_t* crSVG = cairo_create(surfaceSVG);

    cairo_translate(crSVG, -selection->getOriginalXOnView(), -selection->getOriginalYOnView());
    view.draw(xoj::view::Context::createDefault(crSVG));

    cairo_surface_destroy(surfaceSVG);
    cairo_destroy(crSVG);

    /////////////////////////////////////////////////////////////////
    // copy to clipboard
    /////////////////////////////////////////////////////////////////

#if GTK_MAJOR_VERSION == 3
    GtkTargetList* list = gtk_target_list_new(nullptr, 0);
    GtkTargetEntry* targets = nullptr;
    int n_targets = 0;

    // if we have text elements...
    if (!text.empty()) {
        gtk_target_list_add_text_targets(list, 0);
    }
    // we always copy an image to clipboard
    gtk_target_list_add_image_targets(list, 0, true);
    gtk_target_list_add(list, atomSvg1, 0, 0);
    gtk_target_list_add(list, atomSvg2, 0, 0);
    gtk_target_list_add(list, atomXournal, 0, 0);

    targets = gtk_target_table_new_from_list(list, &n_targets);

    auto* contents = new ClipboardContents(text, image, svgString->str, out.stealData());

    gtk_clipboard_set_with_data(this->clipboard, targets, static_cast<guint>(n_targets),
                                reinterpret_cast<GtkClipboardGetFunc>(ClipboardContents::getFunction),
                                reinterpret_cast<GtkClipboardClearFunc>(ClipboardContents::clearFunction), contents);
    gtk_clipboard_set_can_store(this->clipboard, nullptr, 0);

    gtk_target_table_free(targets, n_targets);
    gtk_target_list_unref(list);

    g_string_free(svgString, true);
#else
    // Every format is already computed eagerly above (same as the GTK3 path), so we build one
    // GdkContentProvider per format up front instead of GTK3's lazy get/clear-function callbacks.
    std::vector<GdkContentProvider*> providers;

    if (!text.empty()) {
        providers.push_back(gdk_content_provider_new_typed(G_TYPE_STRING, text.c_str()));
    }

    // `texture` was already built directly from the cairo surface above.
    providers.push_back(gdk_content_provider_new_typed(GDK_TYPE_TEXTURE, texture));
    g_object_unref(texture);

    GBytes* svgBytes = g_bytes_new(svgString->str, svgString->len);
    providers.push_back(gdk_content_provider_new_for_bytes(MIME_SVG, svgBytes));
    g_bytes_unref(svgBytes);
    g_string_free(svgString, true);

    GString* xournalData = out.stealData();
    GBytes* xournalBytes = g_bytes_new(xournalData->str, xournalData->len);
    providers.push_back(gdk_content_provider_new_for_bytes(MIME_XOURNAL, xournalBytes));
    g_bytes_unref(xournalBytes);
    g_string_free(xournalData, true);

    // Todo(gtk4): double check GdkContentProvider ref-counting for new_union()'s array argument -
    // does it take its own ref on each element, or does it take over the caller's reference? We
    // currently leave the per-format providers' initial ref alone (a possible minor one-shot leak
    // per copy() if it's the latter) rather than risk an early unref causing a use-after-free.
    GdkContentProvider* provider = gdk_content_provider_new_union(providers.data(), providers.size());
    gdk_clipboard_set_content(this->clipboard, provider);
    g_object_unref(provider);
#endif

    return true;
}

void ClipboardHandler::setSelection(EditSelection* selection) {
    this->selection = selection;

    this->listener->clipboardCutCopyEnabled(selection != nullptr);
}

void ClipboardHandler::setCopyCutEnabled(bool enabled) {
    if (enabled) {
        listener->clipboardCutCopyEnabled(true);
    } else if (!selection) {
        listener->clipboardCutCopyEnabled(false);
    }
}

#if GTK_MAJOR_VERSION == 3
void ClipboardHandler::ownerChangedCallback(GtkClipboard* clip, GdkEvent* event, ClipboardHandler* handler) {
    if (gdk_event_get_event_type(event) == GDK_OWNER_CHANGE) {
        handler->clipboardUpdated(event->owner_change.selection);
    }
}

void ClipboardHandler::clipboardUpdated(GdkAtom atom) {
    gtk_clipboard_request_contents(clipboard, gdk_atom_intern_static_string("TARGETS"),
                                   reinterpret_cast<GtkClipboardReceivedFunc>(receivedClipboardContents), this);
}

void ClipboardHandler::pasteClipboardImage(GtkClipboard* clipboard, GdkPixbuf* pixbuf, ClipboardHandler* handler) {
    if (pixbuf) {
        handler->listener->clipboardPasteImage(pixbuf);
    } else {
        g_warning("Trying to paste image, but pixbuf is null");
    }
}

void ClipboardHandler::pasteClipboardContents(GtkClipboard* clipboard, GtkSelectionData* selectionData,
                                              ClipboardHandler* handler) {
    ObjectInputStream in;

    if (in.read(reinterpret_cast<const char*>(gtk_selection_data_get_data(selectionData)),
                as_unsigned(gtk_selection_data_get_length(selectionData)))) {
        handler->listener->clipboardPasteXournal(in);
    }
}

void ClipboardHandler::pasteClipboardText(GtkClipboard* clipboard, const gchar* text, ClipboardHandler* handler) {
    if (text) {
        handler->listener->clipboardPasteText(text);
    }
}

auto gtk_selection_data_targets_include_xournal(GtkSelectionData* selection_data) -> gboolean {
    GdkAtom* targets = nullptr;
    gint n_targets = 0;
    gboolean result = false;

    if (gtk_selection_data_get_targets(selection_data, &targets, &n_targets)) {
        for (int i = 0; i < n_targets; i++) {
            if (targets[i] == atomXournal) {
                result = true;
                break;
            }
        }
        g_free(targets);
    }

    return result;
}

void ClipboardHandler::receivedClipboardContents(GtkClipboard* clipboard, GtkSelectionData* selectionData,
                                                 ClipboardHandler* handler) {
    handler->containsText = gtk_selection_data_targets_include_text(selectionData);
    handler->containsXournal = gtk_selection_data_targets_include_xournal(selectionData);
    handler->containsImage = gtk_selection_data_targets_include_image(selectionData, false);

    handler->listener->clipboardPasteEnabled(handler->containsText || handler->containsXournal ||
                                             handler->containsImage);
}
#else
void ClipboardHandler::ownerChangedCallback(GdkClipboard* clip, ClipboardHandler* handler) {
    handler->clipboardUpdated();
}

void ClipboardHandler::clipboardUpdated() {
    GdkContentFormats* formats = gdk_clipboard_get_formats(this->clipboard);
    this->containsText = gdk_content_formats_contain_gtype(formats, G_TYPE_STRING);
    this->containsXournal = gdk_content_formats_contain_mime_type(formats, MIME_XOURNAL);
    this->containsImage = gdk_content_formats_contain_gtype(formats, GDK_TYPE_TEXTURE);

    this->listener->clipboardPasteEnabled(this->containsText || this->containsXournal || this->containsImage);
}

void ClipboardHandler::pasteClipboardImage(GObject* clipboard, GAsyncResult* result, ClipboardHandler* handler) {
    GError* error = nullptr;
    GdkTexture* texture = gdk_clipboard_read_texture_finish(GDK_CLIPBOARD(clipboard), result, &error);
    if (texture) {
        GdkPixbuf* pixbuf = gdk_pixbuf_get_from_texture(texture);
        g_object_unref(texture);
        handler->listener->clipboardPasteImage(pixbuf);
    } else {
        g_warning("Trying to paste image, but got error: %s", error ? error->message : "(unknown)");
        g_clear_error(&error);
    }
}

void ClipboardHandler::pasteClipboardContents(GObject* clipboard, GAsyncResult* result, ClipboardHandler* handler) {
    GError* error = nullptr;
    const char* mimeType = nullptr;
    GInputStream* stream = gdk_clipboard_read_finish(GDK_CLIPBOARD(clipboard), result, &mimeType, &error);
    if (!stream) {
        g_warning("Failed to read clipboard xournal contents: %s", error ? error->message : "(unknown)");
        g_clear_error(&error);
        return;
    }

    GOutputStream* memStream = g_memory_output_stream_new_resizable();
    if (g_output_stream_splice(memStream, stream,
                               static_cast<GOutputStreamSpliceFlags>(G_OUTPUT_STREAM_SPLICE_CLOSE_SOURCE |
                                                                      G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET),
                               nullptr, &error) >= 0) {
        const auto* data = static_cast<const char*>(g_memory_output_stream_get_data(G_MEMORY_OUTPUT_STREAM(memStream)));
        gsize size = g_memory_output_stream_get_data_size(G_MEMORY_OUTPUT_STREAM(memStream));

        ObjectInputStream in;
        if (in.read(data, as_unsigned(size))) {
            handler->listener->clipboardPasteXournal(in);
        }
    } else {
        g_warning("Failed to read clipboard xournal contents: %s", error ? error->message : "(unknown)");
        g_clear_error(&error);
    }
    g_object_unref(memStream);
}

void ClipboardHandler::pasteClipboardText(GObject* clipboard, GAsyncResult* result, ClipboardHandler* handler) {
    GError* error = nullptr;
    char* text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(clipboard), result, &error);
    if (text) {
        handler->listener->clipboardPasteText(text);
        g_free(text);
    } else {
        g_clear_error(&error);
    }
}
#endif
