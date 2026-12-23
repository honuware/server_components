# honuware_claude is the client for Claude, Anthropic's model: Amazon Bedrock,
# Claude Platform on AWS or the Claude API, by configuration (Adding an AI
# Helpdesk, Phase 1). It links foundation ONLY and knows nothing of an assistant,
# a database or an application. Its include root is THIS directory, so
# `#include "util/claude/claude_client.h"` resolves here.
target_include_directories(honuware_claude PUBLIC ${CMAKE_CURRENT_LIST_DIR})
add_subdirectory(util/claude)
