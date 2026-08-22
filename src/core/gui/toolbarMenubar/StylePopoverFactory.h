/*
 * Xournal++
 *
 * Part of the customizable toolbars
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <functional>  // for function
#include <string>      // for string, allocator
#include <vector>

#include <gtk/gtk.h>  // for GtkWidget

#include "enums/Action.enum.h"  // for Action
#include "gui/PopoverFactory.h"
#include "util/raii/GVariantSPtr.h"

class StylePopoverFactory final: public PopoverFactory {
public:
    struct Entry {
        template <typename T>
        Entry(std::string name, std::string icon, T t):
                name(std::move(name)), icon(std::move(icon)), target(xoj::util::makeGVariantSPtr<T>(t)) {}
        template <typename T>
        Entry(std::string name, T t): name(std::move(name)), target(xoj::util::makeGVariantSPtr<T>(t)) {}
        std::string name;
        std::string icon;
        xoj::util::GVariantSPtr target;  /// Target value of the associated GSimpleAction corresponding to the entry
    };

    /// @param styleAction The action activated when an entry in the popover is clicked
    StylePopoverFactory(Action styleAction, std::vector<Entry> entries);
    ~StylePopoverFactory() override = default;

    GtkWidget* createPopover() const override;

    /// Patch #11: called on every click on an entry, in addition to the normal action/change-state
    /// mechanism - even when the clicked entry is already the active one (in which case GTK's own
    /// change-state signal never fires at all, so nothing else would otherwise happen). Left empty
    /// (the default) for popovers that don't need this - see ToolMenuHandler.cpp for the line style
    /// popover, the only current user.
    std::function<void(GVariant*)> onForceClick;

private:
    std::vector<Entry> entries;
    /// The action activated when an entry in the popover is clicked
    Action styleAction;
};
