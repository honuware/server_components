# H14 (CommunityFinder EV6, its OQ10): the small work queue for jobs that wait
# on the network -- start in one short transaction, do the slow part with none
# open, finish in another (work_items table).
target_sources(honuware_platform PRIVATE
    work_queue.h
    work_queue.cpp
)

target_sources(${HONUWARE_TESTS_TARGET} PUBLIC
    work_queue_test.cpp
)
