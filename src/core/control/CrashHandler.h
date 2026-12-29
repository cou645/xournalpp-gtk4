/*
 * Xournal++
 *
 * Error handler, prints a stacktrace if Xournal++ crashes
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

class Document;
/// The document that is shown
void setEmergencyDocument(const Document* doc);
/// Further documents with unsaved changes. They must not be modified while they are registered
void addEmergencyDocument(const Document* doc);
void removeEmergencyDocument(const Document* doc);
void installCrashHandlers();
void emergencySave();
