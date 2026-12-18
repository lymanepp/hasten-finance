# Fetching feeds and keeping their credential. Depends on Qt Core and Network
# only, never Widgets, so a command without a window can use it too.
find_package(Qt6 6.12 REQUIRED COMPONENTS Core Network)

set(feedclient_sources schedule.cpp schedule.h sync.cpp sync.h simplefinclient.cpp simplefinclient.h credentialstore.h)
set(credential_backend none)
if(WIN32)
    set(credential_backend win)
elseif(UNIX AND NOT APPLE)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(LIBSECRET IMPORTED_TARGET libsecret-1)
        if(LIBSECRET_FOUND)
            set(credential_backend libsecret)
        endif()
    endif()
endif()
message(STATUS "Credential store: ${credential_backend}")
add_library(feedclient STATIC ${feedclient_sources} credentialstore_${credential_backend}.cpp)
target_include_directories(feedclient PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(feedclient PUBLIC core Qt6::Core Qt6::Network PRIVATE project_options)
if(credential_backend STREQUAL "libsecret")
    target_link_libraries(feedclient PRIVATE PkgConfig::LIBSECRET)
endif()

if(BUILD_TESTING)
    # Round-trips a made-up secret through the system's store, under a name of its own.
    # Skipped (exit code 77) where there is no store to use, as in the Linux container.
    add_executable(credential_test ../../tests/credential_test.cpp)
    target_link_libraries(credential_test PRIVATE feedclient project_options)
    add_test(NAME credential COMMAND credential_test)
    set_tests_properties(credential PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
endif()
