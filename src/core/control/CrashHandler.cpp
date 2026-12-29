#include "CrashHandler.h"

#include <array>
#include <atomic>
#include <csignal>
#include <iostream>
#include <string>

#include "control/xojfile/SaveHandler.h"  // for SaveHandler
#include "util/PathUtil.h"
#include "util/Stacktrace.h"
#include "util/VersionInfo.h"

#include "filesystem.h"  // for path

static std::atomic<const Document*> document = nullptr;
static std::array<std::atomic<const Document*>, 256> furtherDocuments{};
static std::atomic<int> alreadyCrashed = 0;

extern "C" void forceClose(int sig) {
    g_warning("Force close requested with signal %i", sig);
    emergencySave();
    exit(1);
}

void setEmergencyDocument(const Document* doc) { document = doc; }

void addEmergencyDocument(const Document* doc) {
    for (auto& slot: furtherDocuments) {
        const Document* expected = nullptr;
        if (slot.compare_exchange_strong(expected, doc)) {
            return;
        }
    }
    g_warning("Too many open documents: one of them would not be saved in case of a crash");
}

void removeEmergencyDocument(const Document* doc) {
    for (auto& slot: furtherDocuments) {
        const Document* expected = doc;
        slot.compare_exchange_strong(expected, nullptr);
    }
}

static void emergencySave(const Document* doc, const fs::path& filepath) {
    SaveHandler handler;
    handler.prepareSave(doc, filepath);
    handler.saveTo(filepath);

    if (!handler.getErrorMessage().empty()) {
        std::cerr << "Error: " << handler.getErrorMessage() << std::endl;
    } else {
        std::cerr << "Successfully saved document to \"" << char_cast(filepath.u8string()) << "\"" << std::endl;
    }
}

void emergencySave() {
    if (document) {
        std::cerr << "Trying to emergency save the current open document..." << std::endl;
        emergencySave(document, Util::getConfigFile("emergencysave.xopp"));
    }
    int n = 2;
    for (auto& slot: furtherDocuments) {
        if (const Document* doc = slot; doc) {
            fs::path filepath;
            do {  // Do not overwrite the files of an earlier crash
                filepath = Util::getConfigFile("emergencysave-" + std::to_string(n++) + ".xopp");
            } while (fs::exists(filepath));
            emergencySave(doc, filepath);
        }
    }
}


/// Print a backtrace and try to make an emergency save
extern "C" void crashHandler(int sig) {
    int crash = ++alreadyCrashed;

    std::cerr << "\n\n\n*************************************************************************\n\n";
    std::cerr << "[Crash Handler] Crashed " << crash << " time(s) with signal " << sig << std::endl;
    if (crash == 1) {  // Avoid a loop in case we crash again on emergencySave()
        std::cerr << xoj::util::getVersionInfo() << std::endl;

        std::cerr << "\nTry to get a stacktrace...\n";

        Stacktrace::printStacktrace(std::cerr);
        std::cerr << std::endl;

        emergencySave();
    }

#ifdef __unix__
    // Forward the signal for the system's default handling - we may get a coredump
    std::signal(sig, SIG_DFL);
    kill(getpid(), sig);
#endif

    exit(crash);
}

void installCrashHandlers() {
    std::signal(SIGTERM, forceClose);
    std::signal(SIGINT, forceClose);
    std::signal(SIGSEGV, crashHandler);
    std::signal(SIGFPE, crashHandler);
    std::signal(SIGILL, crashHandler);
    std::signal(SIGABRT, crashHandler);
#ifdef SIGTRAP
    std::signal(SIGTRAP, crashHandler);
#endif
}
