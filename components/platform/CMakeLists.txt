# Phase 3.1.2: honuware_platform begins moving under components/platform/. This
# root is ADDED to platform's PUBLIC include dirs while src/ is KEPT (platform
# still has framework files — framework db_schema/table_helpers/endpoints — in
# src/ until steps 3.1.3–3.1.4 move them and 3.1.5 flips the root). So platform
# resolves moved framework headers here and not-yet-moved ones via src/; app
# code (knotty_yoga_core) reaches everything here by linking platform.
#
# First pieces: the framework business-logic subdirs auth/images/migration (clean
# whole-directory moves; their payment/scheduling/skills siblings are app and
# stay in src/business_logic/).
target_include_directories(honuware_platform PUBLIC ${CMAKE_CURRENT_LIST_DIR})

# H2 extraction: the framework halves of create_database (framework table DDL +
# framework baseline seed) a consuming app composes with its own app halves.
target_sources(honuware_platform PRIVATE
    business_logic/create_framework_tables.h
    business_logic/create_framework_tables.cpp
)
target_sources(${HONUWARE_TESTS_TARGET} PUBLIC
    business_logic/create_framework_tables_test.cpp
)

# Helpdesk Phase 2: the assistant's settings, limits and retention.
add_subdirectory(business_logic/assistant)
# Helpdesk Phase 3: its conversation engine.
add_subdirectory(business_logic/assistant/engine)
# Helpdesk Phase 12: the assistant for signed-out visitors, over the engine.
add_subdirectory(business_logic/assistant/visitor)
# Helpdesk Phase 10: what studios ask the platform team.
add_subdirectory(business_logic/platform_requests)
add_subdirectory(business_logic/auth)
# Tenant Theming and Branding (D11): the per-tenant content-slot registry +
# value validation that GET /api/site_info and the Site Theme manage endpoints
# both read.
add_subdirectory(business_logic/branding)
add_subdirectory(business_logic/images)
add_subdirectory(business_logic/migration)
# Phase 13.3: a studio's payment processor, mode and keys, in config_secrets.
add_subdirectory(business_logic/payments)
# H13: the framework's scheduled jobs (cleanups + the admin-alerts digest).
add_subdirectory(business_logic/scheduled_jobs)
# Multi-tenancy control plane (tenancy plan Phase 1): control-DB access +
# TenantResolver. Depends on the tenants schema/table-helper added below.
add_subdirectory(business_logic/tenancy)
# The engine that sets sites up; uses business_logic/tenancy.
add_subdirectory(business_logic/site_jobs)
# Multi-tenant Phase 12: who may open the platform's console, support sign-ins
# and the nightly totals. All of it is kept in the control database.
add_subdirectory(business_logic/console)
# H14: the small work queue for jobs that wait on the network (work_items).
add_subdirectory(business_logic/work_queue)
# VAMP parity Phase 12: merging a duplicate account into the one being kept.
add_subdirectory(business_logic/person_merge)

# Phase 3.1.3: the framework schema + table-helpers + admin-metadata driver.
#   db_schema/               — framework table DDL + column constants (people,
#                              permissions, roles, sessions, device_tokens,
#                              admin_* metadata, photos, ...); app tables stay in
#                              src/db_schema/.
#   sql_util/table_helpers/  — framework CRUD wrappers (admin_*, photo_*,
#                              auth_events, ...); app table helpers stay in
#                              src/sql_util/table_helpers/.
#   sql_util/json/           — database_rest_helper, the admin_* metadata REST
#                              driver (whole dir; key_value_table_json already
#                              went to components/data in 3.1).
add_subdirectory(db_schema)
add_subdirectory(sql_util/table_helpers)
add_subdirectory(sql_util/json)

# Phase 3.1.4: the framework endpoints + web core — the app-agnostic WebApp /
# RoutingBase impl (web_app_framework), the framework request/session façade
# (endpoint_auth_helper), the middleware guards (cloudfront origin, CSRF, security
# headers), health, and the generic CRUD + schema-metadata endpoints (add_item,
# update_item, delete_item, get_row(s)/by_values, get_table_rows, get_fk_options,
# resolve_fk_display, db_schema). App endpoints + web_app.cpp registration table +
# endpoint_test_helper stay in src/endpoints/.
add_subdirectory(endpoints)
