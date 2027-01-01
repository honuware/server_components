# Helpdesk Phase 3: the assistant's conversation engine -- tools, the prompt, the
# turn loop and the threads it runs on. Its routes are in endpoints/.
target_sources(honuware_platform PRIVATE
    assistant_text.h
    assistant_text.cpp
    assistant_same_question.h
    assistant_same_question.cpp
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
    assistant_tool_picker.h
    assistant_tool_picker.cpp
    assistant_second_look.h
    assistant_second_look.cpp
    assistant_worker_pool.h
    assistant_worker_pool.cpp
    assistant_turn_runner.h
    assistant_turn_runner.cpp
)

target_sources(${HONUWARE_TESTS_TARGET} PUBLIC
    assistant_engine_test_util.h
    assistant_engine_test_util.cpp
    assistant_text_test.cpp
    assistant_same_question_test.cpp
    assistant_tool_test.cpp
    assistant_catalogs_test.cpp
    assistant_page_tools_test.cpp
    assistant_context_test.cpp
    assistant_prompt_test.cpp
    assistant_tool_picker_test.cpp
    assistant_second_look_test.cpp
    assistant_worker_pool_test.cpp
    assistant_turn_runner_test.cpp
)
