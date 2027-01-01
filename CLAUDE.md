# CLAUDE.md — honuware server components

Guidance for Claude Code when working in this repository. These are the reusable,
application-agnostic components extracted from a Crow/C++ web server. The #1 rule:
**nothing here may depend on an application.** No app tables, app endpoints, brand
strings, or app composition roots. If you find yourself needing one, the boundary
is wrong — stop and reconsider.

## Git

In this repo's own folder, Claude commits and pushes `master` itself (Mason's permission of
12/6/2026), after both platforms' gates pass, and watches CI.

In a **slot's worktree** (`C:\Users\mason\wt\hw\<slot>`, the folder with a `stream.json`;
agentic streams, plan D6), Claude may work on branches named `claude/<project>/<item>`,
committing as each step lands; rebase them onto `master` (or the branch they're stacked on)
and rerun their gates; merge into `master` only after Mason ticks `signed_off` in the work
item's note; and delete a `claude/...` branch once merged. From a stream, never push (Mason
pushes; the apps' pin bump follows), force-push, merge without sign-off, or touch a branch
that isn't `claude/...`.

## The layer DAG is law

Components stack low→high: `foundation → data → services → platform → testing →
tests`, with `square` and `claude` side branches on `foundation` only (`platform`
may link `claude`, never `square`). A target may link only targets **below** it. This is enforced at configure time by
`cmake/honuware_layering.cmake`; an upward/sideways edge fails the build with a
"honuware layering violation" message. To add a component or change an edge, edit
the allow-lists in that file deliberately — it is the single source of truth for
the architecture.

Layer intent:
- **foundation** — `util/` core (types, json_value, logging, thread_pool,
  date_time, error handling, file util, image resize, `http/`). Includes nothing
  outside `util/`.
- **data** — `sql_util/` core (`database_access` incl. `Transaction`, `schema`,
  `json`, `stored_procedures`).
- **services** — `util/secrets` + `util/mail`, plus the `config_secrets` storage
  table the secrets service owns. Services sit **above** data, so `util/mail` and
  `util/secrets` legitimately include `sql_util/database_access` — that is a
  downward edge, not a back-edge; do not "fix" it.
- **platform** — framework `db_schema` + `table_helpers`, `business_logic`
  (auth / images / migration engine), and the web core (WebApp, middleware
  guards, generic CRUD + admin-metadata endpoints). The helpdesk's engine is
  `business_logic/assistant/engine` and its routes `endpoints/assistant.h`. It's
  off until the app calls `InstallAssistant` (`endpoints/assistant_service.h`)
  with its tools, its pages and what the model is told. A large tool set is sent
  mostly deferred, for Claude's tool search to find: the app's `toolLoading`
  (`assistant_tool.h`) names the tools always loaded and the size past which the
  rest are deferred, and a `ToolSet` with nothing deferred must stay the request
  it was, byte for byte (the cached prefix). With `assistant_pick_tools` on, a short
  call before the answer picks which areas of tools (`ToolLoading::areas`) a message
  needs (`assistant_tool_picker.h`), and a system message in the chat loads them.
  Never change a chat's `tools` to load one: the API refuses the thinking it has
  already sent. Instructions that are the same at every studio go in
  `AssistantContextProvider::SharedText`, which is cached for all of them together,
  so nothing of one studio's goes in it. Wrapping those in
  `WithPlatformRequests` (`endpoints/platform_request_tool.h`) lets staff and
  admins write to the platform team; the requests are kept on the site
  `HONUWARE_PLATFORM_SITE_KEY` names (`endpoints/platform_requests.h`). Never open
  a transaction there inside one of the studio's: they may be the same site.
  **Before a second studio** (`assistant_settings.h` has the checks): the platform
  sets `assistant_user_profile_id`, `assistant_included_messages` (0: no allowance,
  only the budget) and `assistant_extra_message_price_cents_per_thousand` in each
  site's `config_secrets`; no route changes them. What a studio may be charged is
  changed only by `PUT /api/assistant/extra_charge_limit`
  (`endpoints/assistant_reports.h`), and counted only under `AssistantLimits`' lock.
  Whatever saves the helpdesk's settings calls `SecondStudioProblem`
  (`endpoints/assistant_studio_guard.h`), with no transaction open, before it
  switches the first group on.
  A studio's house rules (`assistant_house_rules`) are for staff and admins: never
  in a member's or visitor's prompt, nor in what a tool tells them. How a chat went
  wrong is in `assistant_conversation_troubles`, which goes with the chat. The list
  of those (`/api/assistant/troubled`) has nobody's words or name, and an admin
  reads only their own chats and, while the studio shares them, flagged ones: keep
  any new route to it so, as Studio Settings promises it.
  People who aren't signed in have a helpdesk of their own, off until the app
  also calls `InstallVisitorAssistant` (`endpoints/visitor_assistant_service.h`)
  with what's public: `business_logic/assistant/visitor`, and routes under
  `/api/visitor_assistant/`. Where the engine takes a person's id, a visitor has a
  negative one (`TableHelpers::AskerIdOfVisitor`). It is nobody's: never look
  a person up by it.
  A server with many sites finds each request's site in one place,
  `Endpoints::FindRequestSite` (`endpoints/request_site.h`); never read
  `X-Honuware-Site` or `Host` for it anywhere else. Open a site's or the control
  database with `MakeNamedDatabaseHelper`: `MakeProductionDatabaseHelper` lets
  `HONUWARE_DB_NAME` send it elsewhere, and is for the deployment's primary one.
  The control database's tables change through `Tenancy::BuildControlMigrations`,
  never through the framework's migrations.
  Setting a site up, giving it a domain and suspending it are jobs in the control
  database (`business_logic/site_jobs`). A console only writes them, through
  `SiteJobs::JobBoard`; a worker program with AWS access runs them with
  `SiteJobs::Worker`, and the web server never does. A step can be run twice, so it
  looks for what it's about to make first; no step deletes a database or a hosted
  zone; and no secret goes into a job, since jobs are kept and shown. Tests use
  `Aws::StandInAws` (`util/aws/aws_stand_in.h`), never AWS.
- **The platform's console** (`business_logic/console/`, `endpoints/console_operator.h`)
  runs every client's site from the platform's own. Every route of it calls
  `Endpoints::RequireConsoleOperator` before anything else, with no transaction open,
  and is added to `console_operator_test.cpp`'s list. Never use
  `Tenancy::IsPlatformSite` for it: unset, that is every site. An app registers a
  `Tenancy::ControlAccess` service at start-up, or the console answers 503.
- **Platform support on a client's site** is one `people` row with administrator
  rights. A route that changes a password, a role or a payment key calls
  `EndpointAuthHelper::RequireNotSupport` after its own checks. Anything that lists,
  counts, reports on or mails people leaves that row out
  (`TableHelpers::NotSupportPersonSql`).
- **video** — `components/video`, one layer above `platform`: the video catalog's
  tables, access rules, share links and `/api/video*` routes. **Opt-in**: nothing
  below it may name it, and its tests go to `${HONUWARE_VIDEO_TESTS_TARGET}`, never
  `${HONUWARE_TESTS_TARGET}`, which runs in every app (README, "Video").
- **live** — `components/live`, one layer above `video`: live sessions, guests who join
  on camera, the mailbox that connects them, and `/api/live*` routes. **Opt-in** the
  same way, with its tests in `${HONUWARE_LIVE_TESTS_TARGET}`; nothing in `video` may
  name it (README, "Live").
- **claude** — `util/claude`, the client for Claude (Amazon Bedrock, Claude
  Platform on AWS or the Claude API), its prices, and the stand-in models that
  tests and walkthroughs use. It knows nothing of an assistant or a database.
  A user profile goes in the body on Amazon Bedrock and in the
  `anthropic-user-profile-id` header everywhere else; each ignores the other.
  AWS signing and credentials are `util/aws`, in foundation.
- **testing** — the reusable harness (Postgres test support, gtest matchers,
  endpoint test helper, service doubles). Application-agnostic: it takes the
  composed schema as an injected input rather than calling any app root.
- **tests** — the component test-case bag; each component's `*_test.cpp` is
  registered here via `${HONUWARE_TESTS_TARGET}`.

## CMake conventions

- **Register component test sources into `${HONUWARE_TESTS_TARGET}`**, never a
  hardcoded target name. The top-level `CMakeLists.txt` sets it to
  `honuware_tests`; a consuming application sets it to its own test lib. This is
  what lets the same component `CMakeLists.txt` build in both repos.
- **Always list header files in `target_sources()`** alongside their `.cpp`, and
  place each header immediately before its implementation.
- Each component owns its PUBLIC include root (set in the layer's top-level
  `CMakeLists.txt`), which establishes the `#include` prefixes (`util/...`,
  `sql_util/...`, `business_logic/...`, `test/src/util/...`). Includes use those
  full prefixes, not bare same-directory names.

## Environment variables

`README.md` has the general ones. These choose the model an assistant talks to:
one set per deployment, read by `Claude::ClaudeConfig::FromEnvironment()`. A bad
value stops the server at start-up. They have no legacy names.

| variable | behaviour |
|---|---|
| `HONUWARE_ASSISTANT_SOURCE` | where requests go: `off` (default), `bedrock`, `claude_platform_aws`, `claude_api`, or `stand_in`, a made-up model for tests and walkthroughs that a production server refuses to start with |
| `HONUWARE_ASSISTANT_REGION` | the AWS region; `us-west-2` by default |
| `HONUWARE_ASSISTANT_BEDROCK_SERVICE` | which Bedrock address: `runtime` (default) or `mantle` |
| `HONUWARE_ASSISTANT_ENDPOINT` | `global` (default), or `us` to have requests processed only in the US, at 10 percent more. `us` works only with `bedrock`. On `runtime`, a `HONUWARE_ASSISTANT_MODEL` you set must then start with `us.`; with `mantle` you must set one that stays in the US |
| `HONUWARE_ASSISTANT_MODEL` | the model ID. By default Claude Haiku 5.5's: `global.anthropic.claude-haiku-5-5` (`us.` with `us`) on `runtime`, `anthropic.claude-haiku-5-5` on `mantle`, `claude-haiku-5-5` elsewhere |
| `HONUWARE_ASSISTANT_BEDROCK_API_KEY` | optional Bedrock key, used instead of signing with AWS credentials |
| `HONUWARE_ASSISTANT_ANTHROPIC_API_KEY` | needed for `claude_api` |
| `HONUWARE_ASSISTANT_WORKSPACE_ID` | needed for `claude_platform_aws` |
| `HONUWARE_ASSISTANT_PRICES` | replaces the prices in code: US dollars per million tokens of input, output, cache read, 5-minute cache write and 1-hour cache write, as `0.10,0.50,0.01,0.125,0.20` |
| `HONUWARE_ASSISTANT_WORKERS` | threads that run assistant turns, 1 to 64; 4 by default |
| `HONUWARE_ASSISTANT_QUEUE` | turns that may wait for a thread, 1 to 1000; 16 by default |
| `HONUWARE_ASSISTANT_STAND_IN` | with `stand_in`: `rules` (default) for the built-in rules, or the path of a JSON file of rules (`claude_stand_in.h` has the format) |

Signing uses AWS's own variables (`AWS_ACCESS_KEY_ID`, `AWS_SECRET_ACCESS_KEY`,
`AWS_SESSION_TOKEN`, `AWS_PROFILE`, `AWS_SHARED_CREDENTIALS_FILE`, and the ones
ECS sets), then the EC2 instance's role: see `util/aws/aws_credentials.h`.

## Testing conventions

- **No test fixtures.** Each test is self-contained; set up dependencies at the
  top of the test function. Do not use `class XxxTest : public ::testing::Test`.
- **All tables are pre-created** by the harness at startup
  (`GlobalDatabaseTestSupport`). Tests do NOT create tables or stored procedures;
  each test runs in a transaction that is aborted at the end.
- **Add tests when you add methods.** A new method on a class that has a
  `*_test.cpp` must get a corresponding test in the same change.
- **`ThreadPool::Shutdown()` before the next DB read.** Endpoints that enqueue
  async writes via `ThreadPool::GetInstance().Queue(...)` re-enter the test's
  transaction provider on the same libpqxx connection, which is not thread-safe.
  Call `Shutdown()` immediately after `handle_full()` returns, before the first
  DB-touching assertion.
- **`AssistantWorkerPool::WaitUntilIdle()` before touching a helpdesk response.**
  The messages (a visitor's too), confirm and cancel routes answer from its own threads,
  so the response and the test's transaction are theirs until it returns.
- **Don't assume collection order.** Find items by a unique identifier, not by
  array index.

## Windows / Crow gotcha

Use the **PascalCase** `crow::HTTPMethod` aliases — `Post`, `Put`, `Patch`,
`Delete`, `Get`, `Head`, `Options` — never the SCREAMING_CASE forms. On Windows
`winnt.h` `#define DELETE`, and Crow responds by omitting the entire SCREAMING_CASE
half of the enum (so `POST`/`GET`/etc. all vanish too) whenever `<windows.h>` has
been pulled in — which libpqxx often does transitively. The PascalCase aliases are
defined unconditionally on every platform.

Don't name a function after a Win32 one that has `A`/`W` forms — `SendMessage`,
`GetMessage`, `PostMessage`, `CreateFile`, `DeleteFile`, `GetObject`, `LoadLibrary`.
`<windows.h>` `#define`s each to its `A` form, so a file that has it (anything
with Crow or libpqxx) calls `SendMessageA` while the file that defines the
function, without it, makes `SendMessage`: it links on Linux and fails with
LNK2019 on Windows, which only the nightly run builds.

Don't write a character outside ASCII as `\u2019` in a plain `"..."` string. MSVC
builds without `/utf-8`, so it writes the Windows-1252 byte, and Postgres refuses
the text as invalid UTF-8; gcc writes UTF-8. Write the character itself (`"don’t"`)
or its bytes (`"\xE2\x80\x99"`). `U"\u2019"` is fine.

## Common C++ API pitfalls

- Don't loop over a part of a temporary:
  `for (... : Parse(response)["items"].GetArray())`. In C++20 the value `Parse`
  returned is gone before the first turn. It may work on Linux and find nothing on
  Windows. Keep the value in a variable and loop over that.
- `Json::Value` (`util/json_value.h`) wraps crow::json with a custom API. Get
  values with `value.Get<int64_t>()` / `Get<std::string>()` / `Get<bool>()`,
  arrays with `value.GetArray()` / `.GetArray().size()`. There is no
  `GetInt64()`, `ArraySize()`, or `Json::Value::Object(...)`. Build objects with
  `Json::Value(Json::JsonObject{{"k", v}})`.
- `ErrorResponse` (`util/error_response.h`): `BadRequest` (400),
  `NotAuthenticated` (401), `NotAuthorized` (403), `NotFound` (404),
  `ValidationError` (400), `InternalError` (500). There is no `ServerError`.
- Always read the actual header before using an API; do not assume standard
  naming.

## String / email formatting

- Use `FormatString` with `{placeholder}` template constants (`util/types.h`) for
  dynamic strings, not line-by-line stream building.
- Build HTML with `FormatHtml` (`util/html_escape.h`), or an email body with
  `::Mail::FormatMailBody` (`business_logic/branding/mail_layout.h`): every value
  is escaped unless its key is named as HTML the server built. Never `FormatString`
  for HTML: it would make markup of a name or note someone typed. Subjects and
  plain-text bodies do use `FormatString`, unescaped; `SetSubject` removes CR and LF.
- Wrap generated email HTML bodies with `NormalizeCrLf(...)` — mailio requires
  `\r\n` line endings and rejects the bare `\n` in raw string literals.
- Resolve a mail From-address via `::Mail::LoadSenderAddress(secrets, txn)` (note
  the leading `::Mail::` — nested namespaces can shadow it). The brand values it
  reads are supplied by the consuming application's secret defaults, not here.

## Naming

Full descriptive names, not abbreviations. `snake_case` files, `camelCase`
variables, `PascalCase` classes/functions. File names match the primary class
they contain.
