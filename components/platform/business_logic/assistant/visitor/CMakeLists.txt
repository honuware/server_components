# Helpdesk Phase 12: the assistant for people who aren't signed in -- who a
# visitor is, what they're told, and which tools they get.
target_sources(honuware_platform PRIVATE
    assistant_visitor_cookie.h
    assistant_visitor_cookie.cpp
    assistant_visitor_prompt.h
    assistant_visitor_prompt.cpp
    assistant_visitor_tools.h
    assistant_visitor_tools.cpp
    assistant_visitor_conversation.h
    assistant_visitor_conversation.cpp
)

target_sources(${HONUWARE_TESTS_TARGET} PUBLIC
    assistant_visitor_cookie_test.cpp
    assistant_visitor_prompt_test.cpp
    assistant_visitor_tools_test.cpp
    assistant_visitor_conversation_test.cpp
)
