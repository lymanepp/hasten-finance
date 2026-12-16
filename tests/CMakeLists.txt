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
