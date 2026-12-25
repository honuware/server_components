#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/site_jobs/site_job_config.h"
#include "business_logic/site_jobs/site_job_requests.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction_provider.h"
#include "sql_util/schema/database_info.h"
#include "sql_util/table_helpers/site_jobs.h"
#include "util/secrets/secrets_helper.h"

namespace SiteJobs {

inline constexpr std::string_view kStepCheckRequest = "check_request";
inline constexpr std::string_view kStepMakeSite = "make_site";
inline constexpr std::string_view kStepMakeAddress = "make_address";
inline constexpr std::string_view kStepWaitDeployed = "wait_deployed";
inline constexpr std::string_view kStepCheckHealth = "check_health";

inline constexpr std::string_view kStepSaveDomain = "save_domain";
inline constexpr std::string_view kStepCreateZone = "create_zone";
inline constexpr std::string_view kStepCopyRecords = "copy_records";
inline constexpr std::string_view kStepConfirmRecords = "confirm_records";
inline constexpr std::string_view kStepAddRecords = "add_records";
inline constexpr std::string_view kStepShowNameServers = "show_name_servers";
inline constexpr std::string_view kStepShowRecords = "show_records";
inline constexpr std::string_view kStepWaitDns = "wait_dns";
inline constexpr std::string_view kStepRequestCertificate = "request_certificate";
inline constexpr std::string_view kStepWaitCertificate = "wait_certificate";
inline constexpr std::string_view kStepAttachCertificate = "attach_certificate";
inline constexpr std::string_view kStepMakePrimary = "make_primary";

inline constexpr std::string_view kStepLeaveCloudFront = "leave_cloudfront";
inline constexpr std::string_view kStepForgetDomain = "forget_domain";

inline constexpr std::string_view kStepSetStatus = "set_status";
inline constexpr std::string_view kStepSwitchAddress = "switch_address";

// The steps of a job, in order. They follow from its kind and its request.
std::vector<std::string> StepsOf(const TableHelpers::SiteJobRow& job);

// Sets the status of the domains an add_domain job is about, but never of one that
// is active already, nor of the ones in `except`.
void SetUnfinishedDomains(Transaction& transaction, DatabaseHelper controlDatabaseHelper,
    const TableHelpers::SiteJobRow& job, std::string_view status, std::string_view detail,
    const std::vector<std::string>& except = {});

// Thrown by a step that can't succeed however often it's run: the job fails at once.
class CannotSucceed : public std::runtime_error {
public:
    explicit CannotSucceed(const std::string& message, std::string_view retryFrom = {})
        : std::runtime_error(message), retryFrom_(retryFrom) {}
    // The step a person's Retry starts from; empty for the one that failed.
    const std::string& RetryFrom() const { return retryFrom_; }

private:
    std::string retryFrom_;
};

struct StepResult {
    enum class Next {
        Go,             // finished: on to the next step
        Again,          // save what it found, then run it again now
        Later,          // not yet: run it again after `waitUs`
        WhenConfirmed,  // only a person moves it on
    };
    Next next = Next::Go;
    std::string detail;  // what a person needs to know or do now
    int64_t waitUs = 0;
};

// The app's create-and-seed function for a new site: the schema and the first data,
// in an empty database. As Tenancy::CreatePopulateFn, with what was asked for.
using SeedSiteFn =
    std::function<void(DatabaseHelper, DbSchema::DatabaseInfo, const CreateSiteRequest&)>;

// What the engine is given.
struct SiteJobSetup {
    TransactionProviderPtr controlProvider;
    DatabaseHelper controlDatabaseHelper;
    SiteJobConfig config;
    SiteServices services;
    Secrets::SecretsAtRestPtr secretsAtRest;
    // The app's schema, for a database of this name.
    std::function<DbSchema::DatabaseInfo(const std::string& databaseName)> siteDatabaseInfo;
    SeedSiteFn seedSite;
    std::function<int64_t()> nowUs;  // Util::NowUs when it's empty
};

// Runs one step of a job. Every step can be run twice: it first looks for what it
// was about to make. No step deletes a database or a hosted zone. No transaction is
// open while one talks to anything on the network.
class SiteJobSteps {
public:
    explicit SiteJobSteps(SiteJobSetup setup);

    // Runs job.step. It may change job.progress, tenantId and domainId, and take back
    // the confirmation, all of which the caller saves, even when it throws. Throws
    // CannotSucceed, or Aws::AwsError and any other std::exception for what may pass.
    StepResult Run(TableHelpers::SiteJobRow& job);

private:
    using Job = TableHelpers::SiteJobRow;

    StepResult CheckRequest(Job& job);
    StepResult MakeSite(Job& job);
    StepResult MakeAddress(Job& job);
    StepResult WaitDeployed(Job& job);
    StepResult CheckHealth(Job& job);

    StepResult SaveDomain(Job& job);
    StepResult CreateZone(Job& job);
    StepResult CopyRecords(Job& job);
    StepResult ConfirmRecords(Job& job);
    StepResult AddRecords(Job& job);
    StepResult ShowNameServers(Job& job);
    StepResult ShowRecords(Job& job);
    StepResult WaitDns(Job& job);
    StepResult RequestCertificate(Job& job);
    StepResult WaitCertificate(Job& job);
    StepResult AttachCertificate(Job& job);
    StepResult MakePrimary(Job& job);

    StepResult LeaveCloudFront(Job& job);
    StepResult ForgetDomain(Job& job);

    StepResult SetStatus(Job& job);
    StepResult SwitchAddress(Job& job);

    std::string AddressOf(const std::string& siteKey) const;
    std::string RoutingEndpoint();
    // When this step began to wait, noted in job.progress the first time.
    int64_t WaitingSinceUs(Job& job);
    // Later, after `firstWaitUs` for the first hour and hourly after it. Throws
    // CannotSucceed once the job has waited as long as config allows.
    StepResult WaitForDns(Job& job, int64_t firstWaitUs, const std::string& detail,
        std::string_view retryFrom = {});
    void InControl(const std::function<void(Transaction&)>& work);

    SiteJobSetup setup_;
};

}  // namespace SiteJobs
