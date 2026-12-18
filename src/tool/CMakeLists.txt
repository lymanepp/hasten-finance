# Command-line tool for importing and checking data, without the interface.
add_executable(hasten-tool main.cpp report.cpp report.h files.h)
target_link_libraries(hasten-tool PRIVATE feedclient project_options)
install(TARGETS hasten-tool RUNTIME DESTINATION bin)
