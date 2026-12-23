#include "business_logic/live/participation_service.h"

#include <atomic>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/live/live_settings.h"
#include "sql_util/database_access/pooled_transaction_provider.h"
#include "sql_util/table_helpers/live_signals.h"
#include "sql_util/table_helpers/live_table_test_support.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/global_database_test_support.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Live {
namespace {

using namespace LiveTest;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using Outcome = ParticipationResult::Outcome;
using HostMove = ParticipationResult (ParticipationService::*)(Transaction&, int64_t);

const std::vector<std::string> kStatuses = {
    "requested", "invited", "on_stage", "declined", "left", "removed" };

const std::map<std::string, HostMove> kHostMoves = {
    { "invited", &ParticipationService::Invite }, { "declined", &ParticipationService::Decline },
    { "left", &ParticipationService::SendBack }, { "removed", &ParticipationService::Remove } };

struct Stage {
    Secrets::Test::SecretsHelperTestPtr secrets = Secrets::Test::MakeTestSecretsHelper();
    ParticipationService service;
    int64_t session;
    int64_t ana;
    int64_t bo;

    Stage(Transaction& transaction, TestDatabaseUtil& testDb)
        : service(testDb.GetDatabaseHelper(), secrets),
          session(AddSession(transaction, testDb, "One")),
          ana(AddPerson(transaction, testDb, "ana@example.com")),
          bo(AddPerson(transaction, testDb, "bo@example.com")) {}

    ConsentInput Consent(Transaction& transaction) const {
        return { true, true, true, LiveSettings(transaction, secrets).ConsentVersion() };
    }
    ParticipationResult Ask(Transaction& transaction, int64_t person) {
        return service.Request(transaction, session, person, Consent(transaction));
    }
};

TEST(ParticipationServiceTest, EveryPairOfStatuses) {
    const std::set<std::pair<std::string, std::string>> allowed = {
        { "requested", "invited" }, { "requested", "declined" }, { "requested", "left" },
        { "invited", "on_stage" }, { "invited", "declined" }, { "invited", "left" },
        { "invited", "removed" }, { "on_stage", "left" }, { "on_stage", "removed" } };
    for (const std::string& from : kStatuses) {
        for (const std::string& to : kStatuses) {
            EXPECT_EQ(ParticipationService::CanMove(from, to), allowed.count({ from, to }) == 1)
                << from << " to " << to;
        }
        EXPECT_FALSE(ParticipationService::CanMove(from, "elsewhere"));
        EXPECT_FALSE(ParticipationService::CanMove("elsewhere", from));
    }
}

// The same through the calls themselves: a refused move leaves the row alone.
TEST(ParticipationServiceTest, EveryCallFromEveryStatus) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipationMoves", [&](Transaction& transaction) {
        Stage stage(transaction, testDb);
        int people = 0;
        for (const std::string& from : kStatuses) {
            const auto add = [&](int64_t session) {
                const int64_t person = AddPerson(
                    transaction, testDb, "p" + std::to_string(++people) + "@example.com");
                return std::make_pair(
                    person, AddParticipant(transaction, testDb, session, person, from));
            };
            for (const auto& [to, move] : kHostMoves) {
                // A session each, so that the stage is never full.
                const int64_t id = add(AddSession(transaction, testDb, from + to)).second;
                const ParticipationResult result = (stage.service.*move)(transaction, id);
                const bool moved = ParticipationService::CanMove(from, to);
                EXPECT_EQ(result.outcome, moved ? Outcome::Done : Outcome::Refused) << from << to;
                EXPECT_EQ(StatusOf(transaction, id), moved ? to : from) << from << to;
                if (moved) {
                    EXPECT_EQ(result.participant.status, to);
                }
            }
            const int64_t entered = AddSession(transaction, testDb, from + " enters");
            const auto [enterer, entererId] = add(entered);
            EXPECT_EQ(stage.service.Enter(transaction, entered, enterer).outcome,
                from == "invited" ? Outcome::Done : Outcome::Refused) << from;
            EXPECT_EQ(StatusOf(transaction, entererId), from == "invited" ? "on_stage" : from);

            const int64_t left = AddSession(transaction, testDb, from + " leaves");
            const auto [leaver, leaverId] = add(left);
            const bool wasOpen = ParticipationService::CanMove(from, "left");
            const ParticipationResult result = stage.service.Leave(transaction, left, leaver);
            EXPECT_EQ(result.outcome, Outcome::Done) << from;
            EXPECT_EQ(result.participant.status, wasOpen ? "left" : from);
            EXPECT_EQ(StatusOf(transaction, leaverId), wasOpen ? "left" : from);
        }
        for (const auto& [to, move] : kHostMoves) {
            EXPECT_EQ((stage.service.*move)(transaction, 999999999).outcome, Outcome::NotFound) << to;
        }
        EXPECT_EQ(stage.service.Enter(transaction, stage.session, stage.ana).outcome, Outcome::NotFound);
        EXPECT_EQ(stage.service.Leave(transaction, stage.session, stage.ana).outcome, Outcome::NotFound);
    });
}

TEST(ParticipationServiceTest, NothingWithoutEveryBoxAndTheCurrentWording) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipationConsent", [&](Transaction& transaction) {
        Stage stage(transaction, testDb);
        const auto expectRefused = [&](const std::string& field, auto change) {
            ConsentInput consent = stage.Consent(transaction);
            change(consent);
            const ParticipationResult result =
                stage.service.Request(transaction, stage.session, stage.ana, consent);
            EXPECT_EQ(result.outcome, Outcome::Invalid) << field;
            EXPECT_EQ(result.field, field);
        };
        expectRefused("agrees_to_recording", [](ConsentInput& consent) { consent.agreesToRecording = false; });
        expectRefused("agrees_to_being_shown", [](ConsentInput& consent) { consent.agreesToBeingShown = false; });
        expectRefused("confirms_adult", [](ConsentInput& consent) { consent.confirmsAdult = false; });
        expectRefused("consent_version", [](ConsentInput& consent) { consent.version = ""; });
        const ConsentInput old = stage.Consent(transaction);
        stage.secrets->AddSecretTest(kConsentTextSetting, "New wording.");
        expectRefused("consent_version", [&](ConsentInput& consent) { consent = old; });
        EXPECT_EQ(CountRows(transaction, "live_participants"), 0);

        // A site that doesn't ask about age records what was said.
        stage.secrets->AddSecretTest(kConfirmAdultSetting, "off");
        ConsentInput consent = stage.Consent(transaction);
        consent.confirmsAdult = false;
        const ParticipationResult result =
            stage.service.Request(transaction, stage.session, stage.ana, consent);
        ASSERT_EQ(result.outcome, Outcome::Done) << result.message;
        EXPECT_EQ(result.participant.status, "requested");
        EXPECT_TRUE(result.participant.HasConsented());
        EXPECT_FALSE(result.participant.confirmedAdult);
        EXPECT_EQ(result.participant.consentVersion, consent.version);
    });
}

// A row that got in some other way still can't be brought on.
TEST(ParticipationServiceTest, InvitingSomebodyWithoutConsentIsRefused) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipationNoConsent", [&](Transaction& transaction) {
        Stage stage(transaction, testDb);
        const int64_t id = AddParticipant(transaction, testDb, stage.session, stage.ana, "requested");
        transaction.RunSqlStatement("UPDATE live_participants SET agreed_to_recording = false");
        EXPECT_EQ(stage.service.Invite(transaction, id).outcome, Outcome::Refused);
        EXPECT_EQ(StatusOf(transaction, id), "requested");
        EXPECT_EQ(stage.service.Enter(transaction, stage.session, stage.ana).outcome, Outcome::Refused);
        EXPECT_EQ(StatusOf(transaction, id), "requested");
    });
}

TEST(ParticipationServiceTest, AskingAgain) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipationAgain", [&](Transaction& transaction) {
        Stage stage(transaction, testDb);
        const int64_t first = stage.Ask(transaction, stage.ana).participant.id;
        EXPECT_EQ(stage.Ask(transaction, stage.ana).outcome, Outcome::Refused);
        stage.service.Decline(transaction, first);
        const ParticipationResult second = stage.Ask(transaction, stage.ana);
        ASSERT_EQ(second.outcome, Outcome::Done);
        EXPECT_NE(second.participant.id, first);
        stage.service.Invite(transaction, second.participant.id);
        stage.service.SendBack(transaction, second.participant.id);
        const ParticipationResult third = stage.Ask(transaction, stage.ana);
        ASSERT_EQ(third.outcome, Outcome::Done);
        stage.service.Invite(transaction, third.participant.id);
        stage.service.Remove(transaction, third.participant.id);
        EXPECT_EQ(stage.Ask(transaction, stage.ana).outcome, Outcome::Refused);
        EXPECT_EQ(stage.Ask(transaction, stage.bo).outcome, Outcome::Done);
        // Removed from this session, not from the next.
        EXPECT_EQ(stage.service.Request(transaction, AddSession(transaction, testDb, "Next", "scheduled"),
            stage.ana, stage.Consent(transaction)).outcome, Outcome::Done);
    });
}

TEST(ParticipationServiceTest, TheStageLimitCountsTheInvited) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipationLimit", [&](Transaction& transaction) {
        Stage stage(transaction, testDb);
        const int64_t cy = AddPerson(transaction, testDb, "cy@example.com");
        const int64_t anaId = stage.Ask(transaction, stage.ana).participant.id;
        const int64_t boId = stage.Ask(transaction, stage.bo).participant.id;
        const int64_t cyId = stage.Ask(transaction, cy).participant.id;
        EXPECT_EQ(stage.service.Invite(transaction, anaId).outcome, Outcome::Done);
        EXPECT_EQ(stage.service.Enter(transaction, stage.session, stage.ana).outcome, Outcome::Done);
        EXPECT_EQ(stage.service.Invite(transaction, boId).outcome, Outcome::Done);
        EXPECT_EQ(stage.service.Invite(transaction, cyId).outcome, Outcome::Refused);
        EXPECT_EQ(StatusOf(transaction, cyId), "requested");
        stage.service.Leave(transaction, stage.session, stage.ana);
        EXPECT_EQ(stage.service.Invite(transaction, cyId).outcome, Outcome::Done);
    });
}

TEST(ParticipationServiceTest, NothingOnceTheSessionIsOver) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipationOver", [&](Transaction& transaction) {
        Stage stage(transaction, testDb);
        const int64_t anaId = AddParticipant(transaction, testDb, stage.session, stage.ana, "invited");
        for (const std::string& status : { "ended", "cancelled" }) {
            transaction.RunSqlStatement("UPDATE live_sessions SET status = $1", status);
            EXPECT_EQ(stage.Ask(transaction, stage.bo).outcome, Outcome::Refused);
            EXPECT_EQ(stage.service.Enter(transaction, stage.session, stage.ana).outcome, Outcome::Refused);
            for (const auto& [to, move] : kHostMoves) {
                EXPECT_EQ((stage.service.*move)(transaction, anaId).outcome, Outcome::Refused) << to;
            }
            EXPECT_EQ(StatusOf(transaction, anaId), "invited");
        }
        EXPECT_EQ(stage.service.Request(transaction, stage.session + 1000, stage.bo,
            stage.Consent(transaction)).outcome, Outcome::Refused);
    });
}

TEST(ParticipationServiceTest, GoingEndsTheConnection) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipationConnection", [&](Transaction& transaction) {
        Stage stage(transaction, testDb);
        const auto connect = [&](int64_t session, int64_t person, const std::string& hash) {
            const int64_t id = AddParticipant(transaction, testDb, session, person, "invited");
            TableHelpers::LiveSignals(testDb.GetDatabaseHelper()).AddSignal(transaction, {
                { "live_session_id", std::to_string(session) }, { "participant_id", std::to_string(id) },
                { "sender", "guest" }, { "recipient", "host" }, { "kind", "offer" }, { "body", "x" } });
            TableHelpers::LiveGuestViewKeys(testDb.GetDatabaseHelper())
                .AddKey(transaction, id, hash, stage.ana);
            return id;
        };
        connect(stage.session, stage.bo, "stays");
        int round = 0;
        for (HostMove move : { &ParticipationService::Decline, &ParticipationService::SendBack,
                 &ParticipationService::Remove }) {
            const int64_t session = AddSession(transaction, testDb, "Round " + std::to_string(round));
            const int64_t id = connect(session, stage.ana, "goes" + std::to_string(round++));
            EXPECT_EQ((stage.service.*move)(transaction, id).outcome, Outcome::Done);
            EXPECT_EQ(CountRows(transaction, "live_signals"), 1);
            EXPECT_EQ(CountRows(transaction, "live_guest_view_keys WHERE revoked_at IS NULL"), 1);
        }
        stage.service.Leave(transaction, stage.session, stage.bo);
        EXPECT_EQ(CountRows(transaction, "live_signals"), 0);
        EXPECT_EQ(CountRows(transaction, "live_guest_view_keys WHERE revoked_at IS NULL"), 0);
    });
}

TEST(ParticipationServiceTest, OnlyAGuestOnStageSeesTheOthersNames) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ParticipationNames", [&](Transaction& transaction) {
        Stage stage(transaction, testDb);
        const int64_t cy = AddPerson(transaction, testDb, "cy@example.com");
        AddParticipant(transaction, testDb, stage.session, stage.ana, "on_stage");
        AddParticipant(transaction, testDb, stage.session, stage.bo, "on_stage");
        AddParticipant(transaction, testDb, stage.session, cy, "invited");
        const auto others = [&](int64_t person) {
            return stage.service.OthersOnStage(
                transaction, *stage.service.Find(transaction, stage.session, person));
        };
        EXPECT_THAT(others(stage.ana), ElementsAre("bo Guest"));
        EXPECT_THAT(others(cy), IsEmpty());
        EXPECT_EQ(stage.service.List(transaction, stage.session).size(), 3u);
        EXPECT_FALSE(stage.service.Find(transaction, stage.session + 1000, stage.ana).has_value());
    });
}

// Two hosts inviting different people at the same moment, with one place left. In a
// database of its own, made fresh on each run, so that committing is safe.
TEST(ParticipationServiceTest, TwoInvitationsAtOnceFillOnePlace) {
    auto& support = GlobalDatabaseTestSupport::GetInstance();
    DatabaseHelper databaseHelper =
        support.EnsureNamedDatabase("test_honuware_live_stage", support.GetDatabaseInfo());
    PooledTransactionProvider pool(databaseHelper.GetDatabaseName(), /*maxConnections=*/2);
    constexpr int kRounds = 20;
    TestDatabaseUtil testDb;
    std::vector<std::pair<int64_t, int64_t>> pairs;
    pool.RunInTransaction([&](Transaction& transaction) {
        const int64_t ana = AddPerson(transaction, testDb, "ana@example.com");
        const int64_t bo = AddPerson(transaction, testDb, "bo@example.com");
        for (int i = 0; i < kRounds; ++i) {
            const int64_t session = AddSession(transaction, testDb, std::to_string(i));
            pairs.emplace_back(AddParticipant(transaction, testDb, session, ana, "requested"),
                AddParticipant(transaction, testDb, session, bo, "requested"));
        }
    });
    const auto secrets = Secrets::Test::MakeTestSecretsHelper();
    secrets->AddSecretTest(kStageLimitSetting, "1");
    std::atomic<int> done{ 0 };
    std::atomic<int> refused{ 0 };
    std::atomic<int> arrived{ 0 };
    const auto run = [&](bool first) {
        arrived.fetch_add(1);
        while (arrived.load() < 2) {
        }
        for (int i = 0; i < kRounds; ++i) {
            pool.RunInTransaction([&](Transaction& transaction) {
                const ParticipationResult result = ParticipationService(databaseHelper, secrets)
                    .Invite(transaction, first ? pairs[i].first : pairs[i].second);
                ++(result.outcome == Outcome::Done ? done : refused);
            });
        }
    };
    std::future<void> a = std::async(std::launch::async, run, true);
    std::future<void> b = std::async(std::launch::async, run, false);
    a.get();
    b.get();
    EXPECT_EQ(done.load(), kRounds);
    EXPECT_EQ(refused.load(), kRounds);
    pool.RunInTransaction([&](Transaction& transaction) {
        EXPECT_EQ(CountRows(transaction, "live_participants WHERE status = 'invited'"), kRounds);
    });
}

}  // namespace
}  // namespace Live
