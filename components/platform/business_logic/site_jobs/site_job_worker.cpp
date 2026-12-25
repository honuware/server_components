#include "site_job_worker.h"

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

#include "util/aws/aws_api.h"
#include "util/clock.h"
#include "util/logging.h"

namespace SiteJobs {
namespace {

using TableHelpers::SiteJobRow;

constexpr int64_t kFirstRetryUs = int64_t{60} * 1000000;  // doubled for each one after it
constexpr size_t kLongestError = 1000;

SiteJobSetup WithClock(SiteJobSetup setup) {
    if (!setup.nowUs) setup.nowUs = Util::NowUs;
    return setup;
}

struct Failure {
    std::string message;
    bool mayPass = false;
    std::string retryFrom;
};

// Only what may be shown: a step's failure is AWS's own message, or ours.
Failure FailureOf(const std::exception& error) {
    Failure failure;
    failure.message = std::string(error.what()).substr(0, kLongestError);
    if (const auto* aws = dynamic_cast<const Aws::AwsError*>(&error)) {
        // Something with our name made since we looked: the next run finds it.
        failure.mayPass =
            aws->MayPass() || aws->GetKind() == Aws::AwsError::Kind::AlreadyExists;
        if (!aws->Code().empty()) {
            failure.message = "AWS answered " + aws->Code() + ": " + failure.message;
        }
    } else if (const auto* final = dynamic_cast<const CannotSucceed*>(&error)) {
        failure.retryFrom = final->RetryFrom();
    } else {
        // PostgreSQL's further lines quote the row it refused, secrets and all.
        failure.message = failure.message.substr(0, failure.message.find('\n'));
        // An invalid argument is the request's, and stays wrong.
        failure.mayPass = dynamic_cast<const std::invalid_argument*>(&error) == nullptr;
    }
    return failure;
}

std::string NextStep(const SiteJobRow& job) {
    const std::vector<std::string> steps = StepsOf(job);
    const auto at = std::find(steps.begin(), steps.end(), job.step);
    return at == steps.end() || at + 1 == steps.end() ? std::string() : *(at + 1);
}

}  // namespace

Worker::Worker(SiteJobSetup setup, Watcher watcher)
    : setup_(WithClock(std::move(setup))), steps_(setup_), watcher_(std::move(watcher)),
      jobs_(setup_.controlDatabaseHelper) {}

bool Worker::RunOne() {
    std::optional<SiteJobRow> job;
    const int64_t nowUs = setup_.nowUs();
    setup_.controlProvider->RunInTransaction([&](Transaction& transaction) {
        job = jobs_.Claim(transaction, nowUs, nowUs + kLeaseUs);
    });
    if (!job) {
        return false;
    }
    while (RunStep(*job)) {
        bool mine = false;
        const int64_t leaseUntilUs = std::max(setup_.nowUs() + kLeaseUs, job->leaseUntilUs);
        setup_.controlProvider->RunInTransaction([&](Transaction& transaction) {
            mine = jobs_.RenewLease(transaction, *job, leaseUntilUs);
        });
        if (!mine) break;
    }
    return true;
}

int Worker::RunDue() {
    int count = 0;
    while (RunOne()) {
        ++count;
    }
    return count;
}

bool Worker::RunStep(SiteJobRow& job) {
    const std::string step = job.step;
    StepResult result;
    std::optional<Failure> failure;
    try {
        result = steps_.Run(job);
    } catch (const std::exception& error) {
        failure = FailureOf(error);
    }
    if (watcher_) watcher_(step, Moment::StepRan);

    const int64_t nowUs = setup_.nowUs();
    std::string outcome;
    std::string message;
    bool goesOn = false;
    if (failure) {
        ++job.attempts;
        message = failure->message;
        if (failure->mayPass && job.attempts < kFailuresAllowed) {
            const int64_t waitUs = kFirstRetryUs << (job.attempts - 1);
            outcome = DbSchema::kSiteJobEventRetrying;
            job.status = DbSchema::kSiteJobQueued;
            job.nextRunUs = nowUs + waitUs;
            job.detail = message + "\n\nIt's tried again in " +
                std::to_string(waitUs / kFirstRetryUs) + " min.";
        } else {
            outcome = DbSchema::kSiteJobEventFailed;
            job.status = DbSchema::kSiteJobFailed;
            job.detail = message;
            if (!failure->retryFrom.empty()) job.step = failure->retryFrom;
        }
    } else {
        job.attempts = 0;
        job.detail = result.detail;
        switch (result.next) {
        case StepResult::Next::Go: {
            const std::string next = NextStep(job);
            outcome = DbSchema::kSiteJobEventDone;
            message = result.detail;
            goesOn = !next.empty();
            if (goesOn) {
                job.step = next;
            } else {
                job.status = DbSchema::kSiteJobDone;
            }
            break;
        }
        case StepResult::Next::Again:
            goesOn = true;
            break;
        case StepResult::Next::Later:
            job.status = DbSchema::kSiteJobWaiting;
            job.nextRunUs = nowUs + result.waitUs;
            break;
        case StepResult::Next::WhenConfirmed:
            job.status = DbSchema::kSiteJobWaiting;
            job.nextRunUs = std::nullopt;
            break;
        }
    }

    bool saved = false;
    setup_.controlProvider->RunInTransaction([&](Transaction& transaction) {
        saved = jobs_.SaveClaimed(transaction, job);
        if (!saved) {
            return;
        }
        if (!outcome.empty()) {
            jobs_.AddEvent(transaction, job.id, step, outcome, message);
        }
        if (job.status == DbSchema::kSiteJobFailed) {
            SetUnfinishedDomains(transaction, setup_.controlDatabaseHelper, job,
                DbSchema::kDomainStatusFailed, job.detail);
        }
    });
    LogInfo() << "[site_jobs] event=step job=" << job.id << " kind=" << job.kind
              << " site=" << job.siteKey << " step=" << step << " status=" << job.status
              << " saved=" << (saved ? "true" : "false") << "\n";
    if (watcher_) watcher_(step, Moment::StepSaved);
    return saved && goesOn;
}

}  // namespace SiteJobs
