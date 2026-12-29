/*
 * Xournal++
 *
 * Autosave job
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <string>  // for string

#include "Job.h"         // for Job, JobType
#include "filesystem.h"  // for path

class Control;
class SaveHandler;

class AutosaveJob: public Job {
public:
    AutosaveJob(Control* control);

protected:
    ~AutosaveJob() override;

public:
    void run() override;
    void afterRun() override;

    JobType getType() override;

private:
    /// @return error message, empty if everything went well
    static std::string write(SaveHandler& handler, const fs::path& filepath);

    Control* control = nullptr;
    std::string error;
};
