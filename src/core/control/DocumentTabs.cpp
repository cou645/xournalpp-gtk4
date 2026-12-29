#include "DocumentTabs.h"

#include <algorithm>     // for find_if, any_of
#include <shared_mutex>  // for shared_lock
#include <system_error>  // for error_code
#include <utility>       // for move

#include <glib.h>  // for g_warning, g_timeout_add

#include "control/jobs/AutosaveJob.h"       // for AutosaveJob
#include "control/jobs/XournalScheduler.h"  // for XournalScheduler
#include "control/settings/Settings.h"      // for Settings
#include "control/xojfile/SaveHandler.h"    // for SaveHandler
#include "gui/MainWindow.h"                 // for MainWindow
#include "gui/XournalView.h"                // for XournalView
#include "model/Document.h"                 // for Document
#include "model/DocumentHandler.h"          // for DocumentHandler
#include "undo/UndoRedoHandler.h"           // for UndoRedoHandler
#include "util/PathUtil.h"                  // for getAutosaveFilepath, clearExtensions
#include "util/StringUtils.h"               // for char_cast
#include "util/i18n.h"                      // for _

#include "Control.h"       // for Control
#include "CrashHandler.h"  // for addEmergencyDocument
#include "NavigationHistory.h"  // for NavigationHistory
#include "ToolHandler.h"        // for ToolHandler

struct DocumentTabs::Parked {
    DocumentHandler noListeners;
    Document doc{&noListeners};
    UndoRedoHandler::State undo;  // After doc: refers to its layers
    std::unique_ptr<NavigationHistory> navHistory;
    ToolHandler::State tools;
};

struct DocumentTabs::Tab {
    size_t id;
    std::unique_ptr<Parked> parked;  ///< nullptr for the active tab
    bool autosaveDue = false;
    fs::path autosaveFile;
};

static void removeFile(const fs::path& file) {
    if (std::error_code err; !file.empty() && !fs::remove(file, err) && err) {
        g_warning("Could not remove old autosave file \"%s\": %s", char_cast(file.u8string().c_str()),
                  err.message().c_str());
    }
}

DocumentTabs::DocumentTabs(Control* control): control(control) { tabs.push_back(std::make_unique<Tab>(Tab{0})); }

DocumentTabs::~DocumentTabs() {
    for (auto& tab: tabs) {
        if (tab->parked) {
            removeEmergencyDocument(&tab->parked->doc);
        }
        removeFile(tab->autosaveFile);
    }
}

auto DocumentTabs::list() const -> std::vector<Info> {
    std::vector<Info> res;
    for (size_t i = 0; i < tabs.size(); i++) {
        const auto& parked = tabs[i]->parked;
        Document* doc = parked ? &parked->doc : control->getDocument();
        std::shared_lock lock(*doc);
        const auto path = doc->getFilepath().empty() ? doc->getPdfFilepath() : doc->getFilepath();
        res.push_back({path.empty() ? std::string(_("Unsaved Document")) :
                                     std::string(char_cast(path.filename().u8string())),
                       doc->getFilepath(), parked ? parked->undo.isChanged() : control->getUndoRedoHandler()->isChanged(),
                       i == active});
    }
    return res;
}

void DocumentTabs::park() {
    control->prepareToLeaveDocument();

    auto* doc = control->getDocument();
    auto* undo = control->getUndoRedoHandler();
    auto parked = std::make_unique<Parked>();
    {
        std::scoped_lock lock(*doc, parked->doc);
        parked->doc = *doc;
    }
    if (undo->isChanged()) {
        addEmergencyDocument(&parked->doc);
    }

    // Nothing changes while it is parked, so that one autosave now covers it
    const bool autosave = requestAutosave() && control->getSettings()->isAutosaveEnabled();
    parked->undo = undo->takeState();
    parked->tools = control->getToolHandler()->getState();
    parked->navHistory = std::exchange(control->navHistory, std::make_unique<NavigationHistory>(control));
    {
        std::lock_guard lock(mutex);
        exchanging = true;
        tabs[active]->parked = std::move(parked);
    }
    if (autosave) {
        control->startAutosave();
    }
}

void DocumentTabs::unpark(size_t index) {
    std::unique_ptr<Parked> parked;
    {
        std::lock_guard lock(mutex);
        exchanging = true;
        active = index;
        parked = std::move(tabs[index]->parked);
    }
    control->getWindow()->showView(index);
    control->closeDocument();
    {
        auto* doc = control->getDocument();
        std::scoped_lock lock(*doc, parked->doc);
        *doc = parked->doc;
    }
    control->navHistory = std::move(parked->navHistory);
    control->getUndoRedoHandler()->setState(std::move(parked->undo));
    removeEmergencyDocument(&parked->doc);
    {
        std::lock_guard lock(mutex);
        exchanging = false;
    }
    control->getWindow()->getXournal()->resume();
    control->getToolHandler()->setState(parked->tools);
    control->documentShown();
}

bool DocumentTabs::add() {
    if (control->isBlocked()) {
        return false;
    }
    park();
    {
        std::lock_guard lock(mutex);
        active++;
        tabs.insert(tabs.begin() + static_cast<std::ptrdiff_t>(active), std::make_unique<Tab>(Tab{nextId++}));
    }
    control->getWindow()->addView(active);
    control->showNewDocument();
    {
        std::lock_guard lock(mutex);
        exchanging = false;
    }
    return true;
}

bool DocumentTabs::activate(size_t index) {
    if (index >= tabs.size() || control->isBlocked()) {
        return false;
    }
    if (index != active) {
        park();
        unpark(index);
    }
    return true;
}

size_t DocumentTabs::getActiveId() const { return tabs[active]->id; }

auto DocumentTabs::indexOf(size_t id) const -> std::optional<size_t> {
    const auto it = std::find_if(tabs.begin(), tabs.end(), [&](auto& tab) { return tab->id == id; });
    return it == tabs.end() ? std::nullopt : std::make_optional(static_cast<size_t>(it - tabs.begin()));
}

auto DocumentTabs::find(const fs::path& filepath) const -> std::optional<size_t> {
    for (size_t i = 0; i < tabs.size(); i++) {
        Document* doc = tabs[i]->parked ? &tabs[i]->parked->doc : control->getDocument();
        std::shared_lock lock(*doc);
        const auto path = doc->getFilepath().empty() ? doc->getPdfFilepath() : doc->getFilepath();
        if (std::error_code err; !path.empty() && (path == filepath || fs::equivalent(path, filepath, err))) {
            return i;
        }
    }
    return std::nullopt;
}

bool DocumentTabs::isUnused() const {
    auto* undo = control->getUndoRedoHandler();
    Document* doc = control->getDocument();
    std::shared_lock lock(*doc);
    return doc->getFilepath().empty() && doc->getPdfFilepath().empty() && !undo->canUndo() && !undo->canRedo() &&
           !undo->isChanged();
}

void DocumentTabs::open(fs::path filepath, bool reload, std::function<void(std::function<void(bool)>)> load,
                        std::function<void(bool)> callback) {
    whenIdle([=, this]() {
        if (const auto index = find(filepath); index) {
            activate(*index);
            if (!reload) {
                callback(true);
                return;
            }
        } else if (!isUnused()) {
            const size_t previous = tabs[active]->id;
            add();
            load([this, previous, id = tabs[active]->id, callback](bool success) {
                if (!success && tabs[active]->id == id) {
                    closeActive([this, previous](bool) {
                        if (const auto index = indexOf(previous); index) {
                            activate(*index);
                        }
                    });
                }
                callback(success);
            });
            return;
        }
        control->prepareToLeaveDocument();
        load(callback);
    });
}

void DocumentTabs::show(size_t index) {
    if (index < tabs.size()) {
        whenIdle([this, id = tabs[index]->id]() {
            if (const auto index = indexOf(id); index) {
                activate(*index);
            }
        });
    }
}

void DocumentTabs::showNeighbour(int direction) {
    show((active + tabs.size() + static_cast<size_t>(direction)) % tabs.size());
}

void DocumentTabs::close(size_t index) {
    if (index >= tabs.size()) {
        return;
    }
    whenIdle([this, id = tabs[index]->id]() {
        const auto index = indexOf(id);
        const size_t shown = tabs[active]->id;
        if (!index || !activate(*index)) {
            return;
        }
        closeActive([this, shown](bool closed) {
            if (const auto index = indexOf(shown); closed && index) {
                activate(*index);
            }
        });
    });
}

void DocumentTabs::closeActive(std::function<void(bool)> callback) {
    const size_t id = tabs[active]->id;
    control->close(
            [this, id, callback = std::move(callback)](bool closed) {
                if (!closed) {
                    callback(false);
                    return;
                }
                whenIdle([this, id, callback]() {
                    if (tabs[active]->id != id) {  // Another tab was activated in the meantime
                        callback(false);
                        return;
                    }
                    std::unique_ptr<Tab> old;
                    {
                        std::lock_guard lock(mutex);
                        tabs[active]->autosaveDue = false;
                    }
                    if (tabs.size() == 1) {
                        {
                            std::lock_guard lock(mutex);
                            old = std::exchange(tabs[0], std::make_unique<Tab>(Tab{nextId++}));
                        }
                        control->showNewDocument();
                    } else {
                        const size_t next = active + 1 < tabs.size() ? active + 1 : active - 1;
                        const size_t closing = active;
                        unpark(next);
                        control->getWindow()->removeView(closing);
                        std::lock_guard lock(mutex);
                        old = std::move(tabs[closing]);
                        tabs.erase(tabs.begin() + static_cast<std::ptrdiff_t>(closing));
                        active = next > closing ? next - 1 : next;
                    }
                    removeFile(old->autosaveFile);
                    control->getWindow()->updateTabTitles();
                    callback(true);
                });
            },
            false);
}

void DocumentTabs::askToSaveAll(std::function<void(bool)> callback, bool allowCancel) {
    std::vector<size_t> ids{tabs[active]->id};
    for (auto& tab: tabs) {
        if (tab->parked && tab->parked->undo.isChanged()) {
            ids.push_back(tab->id);
        }
    }
    askToSave(std::move(ids), std::move(callback), allowCancel);
}

void DocumentTabs::askToSave(std::vector<size_t> ids, std::function<void(bool)> callback, bool allowCancel) {
    if (ids.empty()) {
        callback(true);
        return;
    }
    if (tabs[active]->id != ids.front()) {
        if (control->isBlocked()) {
            whenIdle([=, this]() { askToSave(ids, callback, allowCancel); });
            return;
        }
        const auto it = std::find_if(tabs.begin(), tabs.end(), [&](auto& tab) { return tab->id == ids.front(); });
        if (it != tabs.end()) {
            activate(static_cast<size_t>(it - tabs.begin()));
        }
    }
    ids.erase(ids.begin());
    control->close(
            [this, ids = std::move(ids), callback = std::move(callback), allowCancel](bool closed) {
                if (!closed) {
                    callback(false);
                    return;
                }
                if (ids.empty()) {
                    callback(true);
                    return;
                }
                whenIdle([this, ids, callback, allowCancel]() { askToSave(ids, callback, allowCancel); });
            },
            false, allowCancel);
}

void DocumentTabs::whenIdle(std::function<void()> f) {
    if (!control->isBlocked()) {
        f();
        return;
    }
    struct Data {
        DocumentTabs* self;
        std::function<void()> f;
    };
    g_timeout_add_full(
            G_PRIORITY_DEFAULT, 20,
            +[](gpointer p) -> gboolean {
                auto* data = static_cast<Data*>(p);
                if (data->self->control->isBlocked()) {
                    return G_SOURCE_CONTINUE;
                }
                data->f();
                return G_SOURCE_REMOVE;
            },
            new Data{this, std::move(f)}, +[](gpointer p) { delete static_cast<Data*>(p); });
}

bool DocumentTabs::requestAutosave() {
    auto* undo = control->getUndoRedoHandler();
    const bool changed = undo->isChangedAutosave();
    undo->documentAutosaved();

    std::lock_guard lock(mutex);
    if (changed) {
        tabs[active]->autosaveDue = true;
    }
    return std::any_of(tabs.begin(), tabs.end(), [](auto& tab) { return tab->autosaveDue; });
}

auto DocumentTabs::prepareAutosave(SaveHandler& handler) -> std::optional<Autosave> {
    std::lock_guard lock(mutex);
    for (auto& tab: tabs) {
        if (!tab->autosaveDue || (!tab->parked && exchanging)) {
            continue;  // Not due, or left for the next autosave
        }
        Document* doc = tab->parked ? &tab->parked->doc : control->getDocument();
        std::shared_lock docLock(*doc);

        const auto name = [&](bool addId) {
            auto filepath = doc->getFilepath();
            if (filepath.empty()) {
                filepath = Util::getAutosaveFilepath();
                addId = tab->id != 0;
            } else {
                filepath.replace_filename(fs::path(".") += filepath.filename());
            }
            Util::clearExtensions(filepath);
            if (addId) {
                filepath += "-" + std::to_string(tab->id);
            }
            return filepath += ".autosave.xopp";
        };
        auto filepath = name(false);
        if (std::any_of(tabs.begin(), tabs.end(),
                        [&](auto& other) { return other != tab && other->autosaveFile == filepath; })) {
            filepath = name(true);  // The same file is open in two tabs
        }

        handler.prepareSave(doc, filepath);
        tab->autosaveDue = false;
        return Autosave{tab->id, std::move(filepath)};
    }
    return std::nullopt;
}

void DocumentTabs::autosaveDone(const Autosave& autosave, SaveHandler& handler, bool success) {
    std::lock_guard lock(mutex);
    const auto it = std::find_if(tabs.begin(), tabs.end(), [&](auto& tab) { return tab->id == autosave.id; });
    if (it == tabs.end()) {  // Closed in the meantime
        removeFile(autosave.filepath);
        return;
    }
    Tab& tab = **it;
    if (tab.parked || !exchanging) {
        Document* doc = tab.parked ? &tab.parked->doc : control->getDocument();
        std::lock_guard docLock(*doc);
        handler.updateDocumentInfo(doc);
    }
    if (success && tab.autosaveFile != autosave.filepath) {
        removeFile(tab.autosaveFile);
        tab.autosaveFile = autosave.filepath;
    }
}
