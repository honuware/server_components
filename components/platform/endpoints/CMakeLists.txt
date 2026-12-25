# Phase 3.1.4: the framework endpoints + web core (honuware_platform),
# split from src/endpoints/. The app endpoints + web_app.cpp registration
# table + endpoint_test_helper stay in src/endpoints/. CROW reaches these
# framework endpoints transitively (platform -> data -> foundation, both of
# which link CROW_LIB PUBLIC); only the tests need an explicit GTEST link.

target_sources(honuware_platform
    PRIVATE
    web_app_types.h
    web_app.h
    web_app_framework.cpp
    endpoint_auth_helper.h
    endpoint_auth_helper.cpp
    cloudfront_origin_guard.h
    cloudfront_origin_guard.cpp
    request_site.h
    request_site.cpp
    tenant_resolution_guard.h
    tenant_resolution_guard.cpp
    csrf_guard.h
    csrf_guard.cpp
    csv_response.h
    csv_response.cpp
    security_headers.h
    security_headers.cpp
    health.h
    health.cpp
    site_info.h
    site_info.cpp
    page_route.h
    page_route.cpp
    # Beta feedback 13.1: the page's tags for the browser; robots + sitemap.
    get_page_head.h
    get_page_head.cpp
    # Phase 13: /api/payment_config and the Stripe webhook.
    get_payment_config.h
    get_payment_config.cpp
    post_stripe_webhook.h
    post_stripe_webhook.cpp
    # Phase 26: PayPal's and Authorize.Net's webhooks.
    post_paypal_webhook.h
    post_paypal_webhook.cpp
    post_authorize_net_webhook.h
    post_authorize_net_webhook.cpp
    robots_and_sitemap.h
    robots_and_sitemap.cpp
    web_manifest.h
    web_manifest.cpp
    site_font_face.h
    site_font_face.cpp
    manage_site_theme.h
    manage_site_theme.cpp
    manage_site_fonts.h
    manage_site_fonts.cpp
    # VAMP parity Phase 12: merging a duplicate account into the one kept.
    merge_people.h
    merge_people.cpp
    manage_site_theme_bundle.h
    manage_site_theme_bundle.cpp
    site_asset.h
    site_asset.cpp
    add_item.h
    add_item.cpp
    add_item_fetch_primary_key.h
    add_item_fetch_primary_key.cpp
    update_item.h
    update_item.cpp
    delete_item.h
    delete_item.cpp
    get_row.h
    get_row.cpp
    get_rows_by_column.h
    get_rows_by_column.cpp
    get_row_by_values.h
    get_row_by_values.cpp
    get_table_rows.h
    get_table_rows.cpp
    get_filtered_table_rows.h
    get_filtered_table_rows.cpp
    get_fk_options.h
    get_fk_options.cpp
    resolve_fk_display.h
    resolve_fk_display.cpp
    db_schema.h
    db_schema.cpp
    # Phase 0.2a (H8): account/user + photo endpoints extracted from the app.
    account_activation.h
    account_activation.cpp
    verify.h
    verify.cpp
    login.h
    login.cpp
    logout.h
    logout.cpp
    me.h
    me.cpp
    remember.h
    remember.cpp
    get_user_info.h
    get_user_info.cpp
    set_user_info.h
    set_user_info.cpp
    update_user_password.h
    update_user_password.cpp
    # Finishing website Phase 11.4: forgot password.
    forgot_password.h
    forgot_password.cpp
    # VAMP Phase 22: sign in with Google and Microsoft.
    external_sign_in.h
    external_sign_in.cpp
    external_logins.h
    external_logins.cpp
    stand_in_sign_in.h
    stand_in_sign_in.cpp
    reset_password.h
    reset_password.cpp
    password_rules.h
    password_rules.cpp
    # Security finding S3: following the email-change confirmation link.
    confirm_email_change.h
    confirm_email_change.cpp
    has_photo.h
    has_photo.cpp
    upload_photo.h
    upload_photo.cpp
    upload_user_photo.h
    upload_user_photo.cpp
    delete_photo.h
    delete_photo.cpp
    photo_access.h
    photo_access.cpp
    get_photo.h
    get_photo.cpp
    # CommunityFinder CM3 Phase 2 §13.1: the image upload limit.
    image_upload_settings.h
    image_upload_settings.cpp
    # Phase 0.2b (H8): register + get_scaled_photo, with their framework seams
    # (PostRegisterHook / PublicPhotoTables — app-configured via WebApp::SetService).
    registration_hooks.h
    register.h
    register.cpp
    public_photo_tables.h
    get_scaled_photo.h
    get_scaled_photo.cpp
    # Beta feedback 9.8: public pictures CloudFront can keep for a year.
    public_photo.h
    public_photo.cpp
    # H13: the scheduled jobs every site runs, moved up from the apps, and the
    # handler an app's own job endpoints share with them.
    scheduled_job_handler.h
    scheduled_job_handler.cpp
    admin_cleanup_expired_tokens.h
    admin_cleanup_expired_tokens.cpp
    admin_cleanup_login_attempts.h
    admin_cleanup_login_attempts.cpp
    admin_cleanup_scaled_photos.h
    admin_cleanup_scaled_photos.cpp
    # Helpdesk Phase 3: the assistant, answered from its own threads.
    deferred_response.h
    deferred_response.cpp
    assistant_service.h
    assistant_service.cpp
    assistant.h
    assistant.cpp
    # Helpdesk Phase 10: Manage > Helpdesk, and what goes to the platform team.
    assistant_reports.h
    assistant_reports.cpp
    # Helpdesk Phase 11: before a second studio has it.
    assistant_studio_guard.h
    assistant_studio_guard.cpp
    platform_requests.h
    platform_requests.cpp
    # Multi-tenant Phase 12: the console's gate and code, support, the nightly totals.
    admin_site_daily_totals.h
    admin_site_daily_totals.cpp
    console_code.h
    console_code.cpp
    console_operator.h
    console_operator.cpp
    console_route.h
    console_route.cpp
    support_sign_in.h
    support_sign_in.cpp
    platform_request_tool.h
    platform_request_tool.cpp
    # Helpdesk Phase 12: the assistant for signed-out visitors.
    visitor_assistant_service.h
    visitor_assistant_service.cpp
    visitor_assistant.h
    visitor_assistant.cpp
    admin_assistant_retention.h
    admin_assistant_retention.cpp
    admin_cleanup_idempotency_keys.h
    admin_cleanup_idempotency_keys.cpp
    admin_notify_admin_alerts.h
    admin_notify_admin_alerts.cpp
    register_framework_endpoints.h
    register_framework_endpoints.cpp
)

target_sources(${HONUWARE_TESTS_TARGET}
    PUBLIC
    add_item_test.cpp
    add_item_fetch_primary_key_test.cpp
    db_schema_test.cpp
    web_app_types_test.cpp
    delete_item_test.cpp
    get_filtered_table_rows_test.cpp
    get_fk_options_test.cpp
    resolve_fk_display_test.cpp
    get_rows_by_column_test.cpp
    get_row_test.cpp
    get_row_by_values_test.cpp
    update_item_test.cpp
    endpoint_auth_helper_test.cpp
    cloudfront_origin_guard_test.cpp
    request_site_test.cpp
    tenant_resolution_guard_test.cpp
    csrf_guard_test.cpp
    csv_response_test.cpp
    # Finishing website Phase 4.4: the scheduler's ApiClient against a live
    # WebApp (real cookies, CsrfGuard on).
    api_client_end_to_end_test.cpp
    concurrent_session_requests_test.cpp
    security_headers_test.cpp
    health_test.cpp
    site_info_test.cpp
    page_route_test.cpp
    get_page_head_test.cpp
    get_payment_config_test.cpp
    post_stripe_webhook_test.cpp
    post_paypal_webhook_test.cpp
    post_authorize_net_webhook_test.cpp
    robots_and_sitemap_test.cpp
    web_manifest_test.cpp
    site_font_face_test.cpp
    manage_site_theme_test.cpp
    manage_site_fonts_test.cpp
    merge_people_test.cpp
    manage_site_theme_bundle_test.cpp
    web_app_tenancy_test.cpp
    endpoint_auth_helper_tenancy_test.cpp
    get_table_rows_test.cpp
    # Phase 0.2a (H8): account/user + photo endpoint tests.
    account_activation_test.cpp
    verify_test.cpp
    login_test.cpp
    logout_test.cpp
    me_test.cpp
    remember_test.cpp
    get_user_info_test.cpp
    set_user_info_test.cpp
    update_user_password_test.cpp
    forgot_password_test.cpp
    register_answer_test.cpp
    register_test.cpp
    password_rules_test.cpp
    password_policy_routes_test.cpp
    external_sign_in_test.cpp
    external_logins_test.cpp
    stand_in_sign_in_test.cpp
    reset_password_test.cpp
    confirm_email_change_test.cpp
    has_photo_test.cpp
    upload_photo_test.cpp
    upload_user_photo_test.cpp
    delete_photo_test.cpp
    get_photo_test.cpp
    image_upload_settings_test.cpp
    # H15: the per-row rule on the public scaled-photo read.
    get_scaled_photo_test.cpp
    public_photo_test.cpp
    # H13: the scheduled-job endpoints.
    scheduled_job_test_support.h
    scheduled_job_test_support.cpp
    scheduled_job_handler_test.cpp
    admin_cleanup_expired_tokens_test.cpp
    admin_cleanup_login_attempts_test.cpp
    admin_cleanup_scaled_photos_test.cpp
    admin_assistant_retention_test.cpp
    deferred_response_test.cpp
    assistant_service_test.cpp
    assistant_test.cpp
    assistant_live_server_test.cpp
    assistant_tables_access_test.cpp
    assistant_reports_test.cpp
    assistant_studio_guard_test.cpp
    platform_requests_test.cpp
    admin_site_daily_totals_test.cpp
    console_code_test.cpp
    console_operator_test.cpp
    console_route_test.cpp
    support_sign_in_test.cpp
    platform_request_tool_test.cpp
    visitor_assistant_test.cpp
    admin_cleanup_idempotency_keys_test.cpp
    admin_notify_admin_alerts_test.cpp
)

target_link_libraries(${HONUWARE_TESTS_TARGET} PUBLIC ${GTEST_LIB})
