# Accounting code. This library must never depend on Qt.

# The SQL files are built into the library as data (cmake/embed_sql.cmake).
file(GLOB migration_files CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/sql/migrations/*.sql)
list(SORT migration_files)
string(REPLACE ";" "|" migration_arg "${migration_files}")
set(generated_dir ${CMAKE_CURRENT_BINARY_DIR}/generated)
add_custom_command(
    OUTPUT ${generated_dir}/core/sql_files.cpp ${generated_dir}/core/sql_files.h
    COMMAND ${CMAKE_COMMAND} -E make_directory ${generated_dir}/core
    COMMAND ${CMAKE_COMMAND} "-DMIGRATIONS=${migration_arg}"
        -DCONNECTION=${CMAKE_CURRENT_SOURCE_DIR}/sql/connection.sql
        -DOUTPUT_DIR=${generated_dir} -P ${PROJECT_SOURCE_DIR}/cmake/embed_sql.cmake
    DEPENDS ${PROJECT_SOURCE_DIR}/cmake/embed_sql.cmake ${migration_files}
        ${CMAKE_CURRENT_SOURCE_DIR}/sql/connection.sql
    COMMENT "Embedding SQL files"
    VERBATIM)

add_library(core STATIC
    database.cpp database.h
    description.cpp description.h
    download.cpp download.h
    transfer_pairing.cpp transfer_pairing.h
    matcher.cpp matcher.h
    rename.cpp rename.h
    feed.cpp feed.h
    simplefin.cpp simplefin.h credential.h
    balances.cpp balances.h
    reconcile.cpp reconcile.h
    dates.cpp dates.h
    entry.cpp entry.h
    history.cpp history.h
    backup.cpp backup.h
    import_file.cpp import_file.h
    ledger.cpp ledger.h
    qif.cpp qif.h
    qif_import.cpp qif_import.h
    sha256.cpp sha256.h
    validate.cpp validate.h
    money.cpp money.h
    schema.cpp schema.h
    ${generated_dir}/core/sql_files.cpp ${generated_dir}/core/sql_files.h)
target_include_directories(core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/.. ${generated_dir})
target_link_libraries(core PUBLIC sqlite3 PRIVATE project_options)
