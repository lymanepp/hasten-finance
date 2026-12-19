add_executable(money_test money_test.cpp)
target_link_libraries(money_test PRIVATE core project_options)
add_test(NAME money COMMAND money_test)

add_test(NAME app_opens COMMAND app --smoke-test)
set_tests_properties(app_opens PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/lsan.supp"
    TIMEOUT 30)

add_executable(date_test date_test.cpp)
target_link_libraries(date_test PRIVATE core project_options)
add_test(NAME dates COMMAND date_test)

add_executable(ledger_test ledger_test.cpp)
target_link_libraries(ledger_test PRIVATE core project_options)
add_test(NAME ledger COMMAND ledger_test)

add_executable(schema_test schema_test.cpp)
target_link_libraries(schema_test PRIVATE core project_options)
add_test(NAME schema COMMAND schema_test ${PROJECT_SOURCE_DIR}/src/core/sql/schema.sql)

add_executable(qif_test qif_test.cpp)
target_link_libraries(qif_test PRIVATE core project_options)
add_test(NAME qif COMMAND qif_test)

add_executable(import_test import_test.cpp)
target_link_libraries(import_test PRIVATE core project_options)
add_test(NAME import COMMAND import_test)

# The speed budgets from the plan, on a generated file and a 10x copy. Only
# a release build's times mean anything, so only it runs them as tests: with
# a multi-configuration generator (Visual Studio), only `ctest -C Release`.
add_executable(speed_test speed_test.cpp sample_qif.cpp)
target_link_libraries(speed_test PRIVATE core project_options)
if(CMAKE_CONFIGURATION_TYPES)
    add_test(NAME speed COMMAND speed_test CONFIGURATIONS Release)
    add_test(NAME speed_10x COMMAND speed_test --scale 10 CONFIGURATIONS Release)
elseif(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_test(NAME speed COMMAND speed_test)
    add_test(NAME speed_10x COMMAND speed_test --scale 10)
endif()
if(TEST speed)
    # Labeled so CI can skip them: shared runners' times vary too much to judge a budget.
    set_tests_properties(speed speed_10x PROPERTIES RUN_SERIAL TRUE TIMEOUT 600 LABELS speed)
endif()

add_test(NAME tool_files COMMAND ${CMAKE_COMMAND} -DTOOL=$<TARGET_FILE:hasten-tool>
    -P ${CMAKE_CURRENT_SOURCE_DIR}/tool_files.cmake)

add_executable(feed_test feed_test.cpp)
target_link_libraries(feed_test PRIVATE core project_options)
add_test(NAME feed COMMAND feed_test)

add_executable(feed_connections_test feed_connections_test.cpp)
target_link_libraries(feed_connections_test PRIVATE core project_options)
add_test(NAME feed_connections COMMAND feed_connections_test)

add_executable(description_test description_test.cpp)
target_link_libraries(description_test PRIVATE core project_options)
add_test(NAME description COMMAND description_test)

# Phase 1 exercises the ledger directly, independently of the importer.
add_executable(database_test database_test.cpp)
target_link_libraries(database_test PRIVATE core project_options)
foreach(scenario transfers rollback bulk history portfolio rounding range review feed upgrade)
    add_test(NAME database_${scenario} COMMAND database_test ${scenario})
    set_tests_properties(database_${scenario} PROPERTIES LABELS phase1)
endforeach()

add_executable(ledger_integrity_test ledger_integrity_test.cpp)
target_link_libraries(ledger_integrity_test PRIVATE core project_options)
foreach(scenario mutations arithmetic images migration connections constraints boundaries interrupted links)
    add_test(NAME ledger_${scenario} COMMAND ledger_integrity_test ${scenario})
    set_tests_properties(ledger_${scenario} PROPERTIES LABELS phase1 TIMEOUT 120)
endforeach()
foreach(point before after)
    add_test(NAME ledger_crash_${point} COMMAND ${CMAKE_COMMAND}
        -DPROGRAM=$<TARGET_FILE:ledger_integrity_test> -DPOINT=${point}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/ledger_crash.cmake)
    set_tests_properties(ledger_crash_${point} PROPERTIES LABELS phase1 TIMEOUT 30 RUN_SERIAL TRUE)
endforeach()

set_tests_properties(ledger schema PROPERTIES LABELS phase1)
if(TEST speed)
    set_property(TEST speed speed_10x APPEND PROPERTY LABELS phase1)
endif()

add_executable(simplefin_test simplefin_test.cpp)
target_link_libraries(simplefin_test PRIVATE core project_options)
add_test(NAME simplefin COMMAND simplefin_test)

add_executable(simplefin_http_test simplefin_http_test.cpp)
target_link_libraries(simplefin_http_test PRIVATE feedclient project_options)
add_test(NAME simplefin_http COMMAND simplefin_http_test)
set_tests_properties(simplefin_http PROPERTIES TIMEOUT 30)

add_executable(link_test link_test.cpp)
target_link_libraries(link_test PRIVATE core project_options)
add_test(NAME feed_links COMMAND link_test)
add_executable(matcher_test matcher_test.cpp)
target_link_libraries(matcher_test PRIVATE core project_options)
add_test(NAME matcher COMMAND matcher_test)

add_executable(download_test download_test.cpp)
target_link_libraries(download_test PRIVATE core project_options)
add_test(NAME download COMMAND download_test)

add_executable(audit_test audit_test.cpp)
target_link_libraries(audit_test PRIVATE core project_options)
add_test(NAME audit COMMAND audit_test)

add_executable(sync_test sync_test.cpp)
target_link_libraries(sync_test PRIVATE feedclient project_options)
add_dependencies(sync_test hasten-tool)
add_test(NAME sync COMMAND sync_test $<TARGET_FILE:hasten-tool>)
set_tests_properties(sync PROPERTIES TIMEOUT 60)

add_executable(reconcile_test reconcile_test.cpp)
target_link_libraries(reconcile_test PRIVATE core project_options)
add_test(NAME reconcile COMMAND reconcile_test)
