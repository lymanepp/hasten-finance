# Accounting code. This library must never depend on Qt.
add_library(core STATIC dates.cpp dates.h money.cpp money.h)
target_include_directories(core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(core PRIVATE project_options)
