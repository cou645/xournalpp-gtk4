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
#include "control/zoom/ZoomControl.h"       // for ZoomControl
#include "model/Document.h"                 // for Document
#include "model/DocumentHandler.h"          // for DocumentHandler
#include "undo/UndoRedoHandler.h"           // for UndoRedoHandler
#include "util/PathUtil.h"                  // for getAutosaveFilepath, clearExtensions
#include "util/StringUtils.h"               // for char_cast
#include "util/i18n.h"                      // for _

#include "Control.h"       // for Control
#include "CrashHandler.h"  // for addEmergencyDocument

struct DocumentTabs::Parked {
    DocumentHandler noListeners;
    Document doc{&noListeners};
    UndoRedoHandler::State undo;  // After doc: refers to its layers
    View view{};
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
    if (this->pendingViewId) {
        g_source_remove(this->pendingViewId);
    }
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
    parked->view = pendingView.value_or(View{control->getCurrentPageNo(), control->getZoomControl()->getZoomReal(),
                                             control->getZoomControl()->isZoomFitMode()});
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
    control->closeDocument();
    {
        auto* doc = control->getDocument();
        std::scoped_lock lock(*doc, parked->doc);
        *doc = parked->doc;
    }
    control->getUndoRedoHandler()->setState(std::move(parked->undo));
    removeEmergencyDocument(&parked->doc);
    {
        std::lock_guard lock(mutex);
        exchanging = false;
    }
    control->documentShown();
    restoreView(parked->view);
}

void DocumentTabs::restoreView(const View& view) {
    pendingView = view;
    if (!pendingViewId) {
        pendingViewId = g_idle_add_full(
                G_PRIORITY_DEFAULT_IDLE,
                +[](gpointer data) -> gboolean {
                    auto* self = static_cast<DocumentTabs*>(data);
                    self->pendingViewId = 0;
                    if (auto view = std::exchange(self->pendingView, std::nullopt); view) {
                        self->control->getZoomControl()->setZoomFitMode(view->zoomFit);
                        self->control->showPosition(view->page, view->zoom);
                    }
                    return G_SOURCE_REMOVE;
                },
                this, nullptr);
    }
}

bool DocumentTabs::add() {
    if (control->isBlocked()) {
        return false;
    }
    park();
    pendingView.reset();
    {
        std::lock_guard lock(mutex);
        active++;
        tabs.insert(tabs.begin() + static_cast<std::ptrdiff_t>(active), std::make_unique<Tab>(Tab{nextId++}));
    }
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
                    pendingView.reset();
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
                        std::lock_guard lock(mutex);
                        old = std::move(tabs[closing]);
                        tabs.erase(tabs.begin() + static_cast<std::ptrdiff_t>(closing));
                        active = next > closing ? next - 1 : next;
                    }
                    removeFile(old->autosaveFile);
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
