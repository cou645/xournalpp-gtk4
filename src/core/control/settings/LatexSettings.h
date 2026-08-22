/*
 * Xournal++
 *
 * Latex settings
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <string>

#include "model/Font.h"
#include "filesystem.h"

class LatexSettings {
public:
    bool autoCheckDependencies{true};
    std::string defaultText{"x^2"};
    fs::path globalTemplatePath{};
#ifdef __APPLE__
    std::string genCmd{"/Library/TeX/texbin/pdflatex -halt-on-error -interaction=nonstopmode '{}'"};
#else
    std::string genCmd{"pdflatex -halt-on-error -interaction=nonstopmode '{}'"};
#endif

    /**
     * LaTeX editor theme. Only used if linked with the GtkSourceView
     * library.
     */
    std::string sourceViewThemeId{};
    bool sourceViewAutoIndent{true};
    bool sourceViewSyntaxHighlight{true};
    bool sourceViewShowLineNumbers{false};

    /**
     * Font to be used by the editor.
     */
    XojFont editorFont{"Monospace", 12};
    bool useCustomEditorFont{false};

    bool editorWordWrap{true};

    bool useExternalEditor{false};
    bool externalEditorAutoConfirm{false};
    std::string externalEditorCmd{};
    std::string temporaryFileExt{"tex"};

    /**
     * Patch 13.8: whether the LaTeX_completion.txt-based autocompletion popup (patch 13.1 onwards) is
     * offered while typing in the internal editor.
     */
    bool autocompletionEnabled{true};

    /**
     * Patch 13.17: how many letters after the backslash must be typed before the completion popup can
     * open (e.g. 2 means "\df" is enough). Always clamped to at least 1 when Preferences are applied
     * (see LatexSettingsPanel::save()) - a value below 1 wouldn't correspond to anything typable right
     * after a lone backslash.
     */
    int autocompletionTriggerLength{2};

    /**
     * Patch 13.17: which character (if any) commitCompletion() appends after a term that already
     * contains a placeholder of its own (see IntEdLatexDialog.cpp's own PLACEHOLDER_* constants for
     * the exact set) - 0 = none (nothing is appended at all, not even a trailing space), 1 = bullet
     * (U+2022, "\u2022"), 2 = large circle (U+25EF, "\u25ef", the default, matching patch 13.16's prior
     * hardcoded behavior), 3 = ellipsis (U+2026, "\u2026"). Matches the row order of the combo box in
     * Preferences.
     */
    int autocompletionTrailingPlaceholder{2};

    /**
     * Patch 13.18: whether the completion popup can be triggered by cursor navigation alone (arrow
     * keys, mouse click - see the "mark-set" signal handler and updateCompletionPopup()'s own
     * isNavigation parameter in IntEdLatexDialog.cpp), with no actual typing involved. Typing itself
     * is entirely unaffected either way - only navigation-only triggers are gated by this.
     */
    bool autocompletionOnNavigation{true};
};
