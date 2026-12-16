# Accounting code. This library must never depend on Qt.
add_library(core STATIC
    database.cpp database.h
    dates.cpp dates.h
    ledger.cpp ledger.h
    money.cpp money.h
    schema.cpp schema.h)
target_include_directories(core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(core PUBLIC sqlite3 PRIVATE project_options)
