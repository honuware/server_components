# util/claude is honuware_claude: the Claude Messages API client, its prices and
# the stand-in models. It links honuware_foundation ONLY: util/aws signs,
# util/http sends, and what a deployment chooses comes in through ClaudeConfig.
# The stand-ins are here and not in honuware_testing because a walkthrough's real
# server runs on one.
target_sources(honuware_claude
    PRIVATE
    claude_client.h
    claude_client.cpp
    claude_config.h
    claude_config.cpp
    claude_messages.h
    claude_messages.cpp
    claude_prices.h
    claude_prices.cpp
    claude_stand_in.h
    claude_stand_in.cpp
    raw_json.h
    raw_json.cpp
)

target_sources(${HONUWARE_TESTS_TARGET}
    PUBLIC
    claude_client_test.cpp
    claude_config_test.cpp
    claude_messages_test.cpp
    claude_prices_test.cpp
    claude_stand_in_test.cpp
    raw_json_test.cpp
)

target_link_libraries(honuware_claude PUBLIC honuware_foundation)
