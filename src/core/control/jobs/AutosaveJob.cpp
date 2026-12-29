#include "AutosaveJob.h"

#include <glib.h>  // for g_message, g_warning

#include "control/Control.h"              // for Control
#include "control/DocumentTabs.h"         // for DocumentTabs
#include "control/jobs/Job.h"             // for JOB_TYPE_AUTOSAVE, JobType
#include "control/xojfile/SaveHandler.h"  // for SaveHandler
#include "util/PathUtil.h"                // for clearExtensions, getAutosav...
#include "util/XojMsgBox.h"               // for XojMsgBox
#include "util/i18n.h"                    // for FS, _F

#include "filesystem.h"  // for path

AutosaveJob::AutosaveJob(Control* control): control(control) {}

AutosaveJob::~AutosaveJob() = default;

void AutosaveJob::afterRun() {
    std::string msg = FS(_F("Error while autosaving: {1}") % this->error);
    XojMsgBox::showErrorToUser(control->getGtkWindow(), msg);
}

void AutosaveJob::run() {
    auto* tabs = control->getTabs();

    while (true) {
        SaveHandler handler;
        auto autosave = tabs->prepareAutosave(handler);
        if (!autosave) {
            break;
        }
        const auto err = write(handler, autosave->filepath);
        tabs->autosaveDone(*autosave, handler, err.empty());
        if (this->error.empty()) {
            this->error = err;
        }
    }

    if (!this->error.empty()) {
        callAfterRun();
    }
}

auto AutosaveJob::write(SaveHandler& handler, const fs::path& filepath) -> std::string {
    g_message("%s", FS(_F("Autosaving to {1}") % filepath.string()).c_str());

    fs::path tempfile = filepath;
    tempfile += u8"~";
    handler.saveTo(tempfile);

    if (!handler.getErrorMessage().empty()) {
        return handler.getErrorMessage();
    }
    try {
        if (fs::exists(filepath)) {
            fs::path swaptmpfile = filepath;
            swaptmpfile += u8".swap";
            Util::safeRenameFile(filepath, swaptmpfile);
            Util::safeRenameFile(tempfile, filepath);
            // All went well, we can delete the old autosave file
            fs::remove(swaptmpfile);
        } else {
            Util::safeRenameFile(tempfile, filepath);
        }
    } catch (const fs::filesystem_error& e) {
        auto fmtstr = _F("Could not rename autosave file from \"{1}\" to \"{2}\": {3}");
        return FS(fmtstr % tempfile.u8string() % filepath.u8string() % e.what());
    }
    return {};
}

auto AutosaveJob::getType() -> JobType { return JOB_TYPE_AUTOSAVE; }
