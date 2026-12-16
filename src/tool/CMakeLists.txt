# Command-line tool for importing and checking data, without the interface.
add_executable(hasten-tool main.cpp)
target_link_libraries(hasten-tool PRIVATE core project_options)
