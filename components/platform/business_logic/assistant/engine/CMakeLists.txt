# Helpdesk Phase 3: the assistant's conversation engine -- tools, the prompt, the
# turn loop and the threads it runs on. Its routes are in endpoints/.
target_sources(honuware_platform PRIVATE
    assistant_text.h
    assistant_text.cpp
    assistant_tool.h
    assistant_tool.cpp
    assistant_catalogs.h
    assistant_catalogs.cpp
    assistant_page_tools.h
    assistant_page_tools.cpp
    assistant_context.h
    assistant_context.cpp
    assistant_prompt.h
    assistant_prompt.cpp
)

target_sources(${HONUWARE_TESTS_TARGET} PUBLIC
    assistant_engine_test_util.h
    assistant_engine_test_util.cpp
    assistant_text_test.cpp
    assistant_tool_test.cpp
    assistant_catalogs_test.cpp
    assistant_page_tools_test.cpp
    assistant_context_test.cpp
    assistant_prompt_test.cpp
)
