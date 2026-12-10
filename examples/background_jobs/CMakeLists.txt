add_library(parity_background_jobs_service STATIC BackgroundJobs.cpp BackgroundJobs.h JobActions.h)
parity_configure_target(parity_background_jobs_service)
target_include_directories(parity_background_jobs_service PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(parity_background_jobs_service PUBLIC Parity::App Parity::State
    PRIVATE Threads::Threads)
set_target_properties(parity_background_jobs_service PROPERTIES FOLDER Examples)

if(PARITY_BUILD_EXAMPLES)
    add_executable(parity_background_jobs Main.cpp)
    parity_configure_target(parity_background_jobs)
    target_link_libraries(parity_background_jobs PRIVATE
        parity_background_jobs_service Parity::ManagedApp Parity::Entry)
    set_target_properties(parity_background_jobs PROPERTIES FOLDER Examples
        RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
    if(TARGET Parity::CliEntry)
        add_executable(parity_cli_background_jobs CliMain.cpp)
        parity_configure_target(parity_cli_background_jobs)
        target_link_libraries(parity_cli_background_jobs PRIVATE parity_background_jobs_service Parity::CliEntry)
        set_target_properties(parity_cli_background_jobs PROPERTIES FOLDER Examples
            RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
    endif()
endif()
