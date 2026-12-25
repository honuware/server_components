# The engine that sets clients' sites up, gives them domains and suspends them
# (tenancy plan, Phase 11). site_job_board is what a console calls: it only writes
# jobs. site_job_worker runs them, in a program of its own: the public web server
# never holds AWS access. Its AWS clients, and their stand-in, are util/aws.
target_sources(honuware_platform
    PRIVATE
    site_job_board.h
    site_job_board.cpp
    site_job_config.h
    site_job_config.cpp
    site_job_requests.h
    site_job_requests.cpp
    site_job_steps.h
    site_job_steps.cpp
    site_job_worker.h
    site_job_worker.cpp
)

target_sources(${HONUWARE_TESTS_TARGET}
    PUBLIC
    site_job_board_test.cpp
    site_job_config_test.cpp
    site_job_requests_test.cpp
    site_job_worker_test.cpp
)
