# Linux and Windows build against the same Qt release.
find_package(Qt6 6.12 REQUIRED COMPONENTS Widgets Network)

configure_file(product.h.in ${CMAKE_CURRENT_BINARY_DIR}/product.h @ONLY)

set(shell_sources reconciledialog.cpp reconciledialog.h downloadpanel.cpp downloadpanel.h accountdialog.cpp accountdialog.h connectdialog.cpp connectdialog.h connectionsdialog.cpp connectionsdialog.h categoryfield.cpp categoryfield.h newledgerdialog.cpp newledgerdialog.h dateedit.cpp dateedit.h mainwindow.cpp mainwindow.h
    registermodel.cpp registermodel.h registerview.cpp registerview.h splitdialog.cpp splitdialog.h)
qt_add_executable(app WIN32 main.cpp ${shell_sources})
set_target_properties(app PROPERTIES AUTOMOC ON)
string(TOLOWER "${PRODUCT_NAME}" product_binary)
set_target_properties(app PROPERTIES OUTPUT_NAME "${product_binary}")
target_compile_definitions(app PRIVATE QT_NO_CAST_FROM_ASCII QT_NO_CAST_TO_ASCII)
target_include_directories(app PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(app PRIVATE core feedclient project_options Qt6::Widgets)

install(TARGETS app RUNTIME DESTINATION bin)

if(BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    qt_add_executable(shell_test ../../tests/shell_test.cpp ${shell_sources})
    # A console program on Windows too, so CI shows which check failed.
    set_target_properties(shell_test PROPERTIES AUTOMOC ON WIN32_EXECUTABLE FALSE)
    target_include_directories(shell_test PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(shell_test PRIVATE core feedclient project_options Qt6::Widgets Qt6::Test)
    # Keep normal failure output and per-function timings for CI diagnostics.
    add_test(NAME shell COMMAND shell_test -o -,txt -o shell-timing.xml,xml)
    # One timeout covers all GUI functions, including ledger creation and
    # backups. Allow slower runners headroom while bounding modal hangs.
    set_tests_properties(shell PROPERTIES RUN_SERIAL TRUE TIMEOUT 60
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;LSAN_OPTIONS=suppressions=${PROJECT_SOURCE_DIR}/tests/lsan.supp")
endif()

if(BUILD_TESTING AND CMAKE_BUILD_TYPE STREQUAL "Release")
    qt_add_executable(download_speed ../../tests/download_speed.cpp downloadpanel.cpp downloadpanel.h dateedit.cpp dateedit.h)
    set_target_properties(download_speed PROPERTIES AUTOMOC ON WIN32_EXECUTABLE FALSE)
    target_include_directories(download_speed PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(download_speed PRIVATE core project_options Qt6::Widgets)
    add_test(NAME download_speed COMMAND download_speed)
    add_test(NAME download_tied COMMAND download_speed --tied)
    set_tests_properties(download_speed download_tied PROPERTIES LABELS speed ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

if(BUILD_TESTING AND CMAKE_BUILD_TYPE STREQUAL "Release")
    qt_add_executable(reconcile_speed ../../tests/reconcile_speed.cpp reconciledialog.cpp reconciledialog.h dateedit.cpp dateedit.h)
    set_target_properties(reconcile_speed PROPERTIES AUTOMOC ON WIN32_EXECUTABLE FALSE)
    target_include_directories(reconcile_speed PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(reconcile_speed PRIVATE core project_options Qt6::Widgets)
    add_test(NAME reconcile_speed COMMAND reconcile_speed)
    set_tests_properties(reconcile_speed PROPERTIES RUN_SERIAL TRUE LABELS speed ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()
