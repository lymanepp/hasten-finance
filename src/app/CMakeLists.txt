# Linux and Windows build against the same Qt release.
find_package(Qt6 6.12 REQUIRED COMPONENTS Widgets)

configure_file(product.h.in ${CMAKE_CURRENT_BINARY_DIR}/product.h @ONLY)

qt_add_executable(app WIN32 main.cpp mainwindow.cpp mainwindow.h)
set_target_properties(app PROPERTIES AUTOMOC ON)
string(TOLOWER "${PRODUCT_NAME}" product_binary)
set_target_properties(app PROPERTIES OUTPUT_NAME "${product_binary}")
target_compile_definitions(app PRIVATE QT_NO_CAST_FROM_ASCII QT_NO_CAST_TO_ASCII)
target_include_directories(app PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(app PRIVATE core project_options Qt6::Widgets)

install(TARGETS app RUNTIME DESTINATION bin)
