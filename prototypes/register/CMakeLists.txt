# Throwaway register prototype for check 4 in docs/PLAN.md. It answers whether
# a Qt Widgets register is fast and good-looking enough on Linux and Windows.
# Its database is a stand-in; the real one is designed in phase 1.
find_package(Qt6 6.12 REQUIRED COMPONENTS Widgets Sql)

qt_add_executable(register_prototype WIN32
    main.cpp
    dateedit.cpp dateedit.h
    registerdelegate.cpp registerdelegate.h
    registermodel.cpp registermodel.h
    registerview.cpp registerview.h
    registerwindow.cpp registerwindow.h
    sampledata.cpp sampledata.h
    splitdialog.cpp splitdialog.h
    theme.cpp theme.h)
set_target_properties(register_prototype PROPERTIES AUTOMOC ON)
target_compile_definitions(register_prototype PRIVATE QT_NO_CAST_FROM_ASCII QT_NO_CAST_TO_ASCII)
target_link_libraries(register_prototype PRIVATE core project_options Qt6::Widgets Qt6::Sql)

if(BUILD_TESTING)
    add_test(NAME register_prototype COMMAND register_prototype --smoke-test)
    set_tests_properties(register_prototype PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;LSAN_OPTIONS=suppressions=${PROJECT_SOURCE_DIR}/tests/lsan.supp"
        TIMEOUT 60)
endif()
