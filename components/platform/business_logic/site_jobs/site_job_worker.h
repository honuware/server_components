#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "business_logic/site_jobs/site_job_steps.h"

namespace SiteJobs {

// Runs the jobs a JobBoard writes. Any number of workers may run at once, in one
// program or several: a job belongs to the worker that holds its lease, and one
// whose worker is gone is taken over, from the step it was at, when the lease runs
// out.
//
// A step that fails is run again after a longer and longer wait; the fifth failure
// in a row, or an answer that can't change (a refused permission, a domain that's
// taken), makes the job `failed`, until a person's Retry.
class Worker {
public:
    // Longer than any step takes: each request a step makes has a time limit.
    static constexpr int64_t kLeaseUs = int64_t{15} * 60 * 1000000;
    static constexpr int kFailuresAllowed = 5;

    // For tests, which stop a worker dead by throwing from it.
    enum class Moment {
        StepRan,    // its work is done, and nobody has been told
        StepSaved,  // the job says so
    };
    using Watcher = std::function<void(const std::string& step, Moment moment)>;

    explicit Worker(SiteJobSetup setup, Watcher watcher = {});

    // Takes one job that's due, and runs its steps until it has to wait or is
    // finished. False when no job was due.
    bool RunOne();

    // RunOne until no job is due. Returns how many it ran.
    int RunDue();

private:
    // Runs the job's step and saves what came of it. True when the next step can
    // run at once.
    bool RunStep(TableHelpers::SiteJobRow& job);

    SiteJobSetup setup_;
    SiteJobSteps steps_;
    Watcher watcher_;
    TableHelpers::SiteJobs jobs_;
};

}  // namespace SiteJobs
