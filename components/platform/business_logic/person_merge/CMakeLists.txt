# VAMP parity Phase 12: merging a duplicate account into the one being kept,
# found from the schema's own foreign keys (person_merges table).
target_sources(honuware_platform PRIVATE
    person_merge_rules.h
    person_merge_rules.cpp
    person_merge_helper.h
    person_merge_helper.cpp
)

target_sources(${HONUWARE_TESTS_TARGET} PUBLIC
    person_merge_rules_test.cpp
    person_merge_helper_test.cpp
)
