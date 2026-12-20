# Phase 13.3 (VAMP parity G19): a studio's payment processor, mode and keys,
# kept in config_secrets (encrypted at rest by the secrets service) and read
# through Payments::ProcessorSettings. Platform links libsodium already (auth),
# which the settings' key fingerprint uses.
target_sources(honuware_platform PRIVATE
    processor_settings_store.h
    processor_settings_store.cpp
)

target_sources(${HONUWARE_TESTS_TARGET} PUBLIC
    processor_settings_store_test.cpp
)
