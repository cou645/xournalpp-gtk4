/*
 * Xournal++
 *
 * The documents that are open at the same time
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cstddef>     // for size_t
#include <functional>  // for function
#include <memory>      // for unique_ptr
#include <mutex>       // for mutex
#include <optional>    // for optional
#include <string>      // for string
#include <vector>      // for vector

#include "filesystem.h"  // for path

class Control;
class Document;
class SaveHandler;

/**
 * Only the active document is in Control's Document and UndoRedoHandler. The others are parked here: their pages, undo
 * and navigation history. Each has its own view, see MainWindow::showView(). Everything that works on "the document" therefore needs no knowledge of tabs.
 *
 * All methods must be called from the UI thread, except for prepareAutosave() and autosaveDone().
 */
class DocumentTabs {
public:
    explicit DocumentTabs(Control* control);
    DocumentTabs(const DocumentTabs&) = delete;
    DocumentTabs& operator=(const DocumentTabs&) = delete;
    /// Deletes the autosave files
    ~DocumentTabs();

    struct Info {
        std::string title;
        fs::path filepath;
        bool changed;
        bool active;
    };
    std::vector<Info> list() const;

    /**
     * Opens an empty document in a new tab after the active one and activates it.
     * @return false if this is not possible now, because a job such as saving uses the active document
     */
    bool add();
    /// @return false if there is no such tab or if this is not possible now, see add()
    bool activate(size_t index);
    /**
     * Closes the active tab, asking to save its changes. Closing the last one leaves an empty document.
     * @param callback Called with true if the tab was closed. Not called if the user cancels choosing a file name
     */
    void closeActive(std::function<void(bool)> callback = [](bool) {});
    /// Closes any tab and shows the same one as before, if possible. Waits for jobs using the active document
    void close(size_t index);
    /// Shows a tab. Waits for jobs using the active document
    void show(size_t index);
    /// Shows the next tab, or the previous one with -1
    void showNeighbour(int direction);
    /**
     * Calls load to put a document in place: in a new tab, unless the active one is still unused.
     * If the file is open already, only shows its tab.
     * @param reload if the file is open already, call load to replace it there
     * @param load must call its argument once, telling if it succeeded
     */
    void open(fs::path filepath, bool reload, std::function<void(std::function<void(bool)>)> load,
              std::function<void(bool)> callback);
    /// Identifies the active tab as long as it is open
    size_t getActiveId() const;

    /**
     * Asks to save the changes of each tab in turn, showing it. Closes nothing, so cancelling loses nothing.
     * @param callback See closeActive()
     */
    void askToSaveAll(std::function<void(bool)> callback, bool allowCancel);

    /// Marks the changed documents for the next autosave. @return true if there is something to autosave
    bool requestAutosave();

    struct Autosave {
        size_t id;
        fs::path filepath;
    };
    /**
     * Fills the handler with the next document that is due. Can be called from any thread.
     */
    std::optional<Autosave> prepareAutosave(SaveHandler& handler);
    /// To be called after writing the file, successfully or not. Can be called from any thread.
    void autosaveDone(const Autosave& autosave, SaveHandler& handler, bool success);

    /// Calls f once no job uses the active document any more
    void whenIdle(std::function<void()> f);

private:
    struct Parked;
    struct Tab;

    void park();
    void unpark(size_t index);
    std::optional<size_t> indexOf(size_t id) const;
    std::optional<size_t> find(const fs::path& filepath) const;
    /// Is the active document still as empty as it was created?
    bool isUnused() const;
    void askToSave(std::vector<size_t> ids, std::function<void(bool)> callback, bool allowCancel);

    Control* control;

    /// Protects everything below. Never take it while holding the lock of a document
    mutable std::mutex mutex;
    std::vector<std::unique_ptr<Tab>> tabs;
    size_t active = 0;
    size_t nextId = 1;
    /// The active document is being exchanged: Control's Document may be empty or belong to another tab
    bool exchanging = false;
};
