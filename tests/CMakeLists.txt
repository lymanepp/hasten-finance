add_executable(money_test money_test.cpp)
target_link_libraries(money_test PRIVATE core project_options)
add_test(NAME money COMMAND money_test)

add_test(NAME app_opens COMMAND app --smoke-test)
set_tests_properties(app_opens PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/lsan.supp"
    TIMEOUT 30)
