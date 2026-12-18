cmake_minimum_required(VERSION 3.22)

# The product name is defined here and nowhere else.
set(PRODUCT_NAME "Hasten")
set(PRODUCT_TAGLINE "Your money, without the wait.")
set(PRODUCT_URL "https://github.com/lymanepp/hasten-finance")

project(finance_app VERSION 0.0.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)
option(BUILD_PROTOTYPES "Build the throwaway prototypes in prototypes/" ON)
option(ENABLE_SANITIZERS "Build with address and undefined-behavior checkers (GCC/Clang)" OFF)

add_library(project_options INTERFACE)
if(MSVC)
    target_compile_options(project_options INTERFACE /W4 /permissive- /utf-8
        $<$<BOOL:${WARNINGS_AS_ERRORS}>:/WX>)
else()
    target_compile_options(project_options INTERFACE -Wall -Wextra -Wpedantic -Wshadow -Wconversion
        $<$<BOOL:${WARNINGS_AS_ERRORS}>:-Werror>)
    if(ENABLE_SANITIZERS)
        target_compile_options(project_options INTERFACE
            -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
        target_link_options(project_options INTERFACE -fsanitize=address,undefined)
    endif()
endif()

include(CTest)
include(cmake/sqlite.cmake)
add_subdirectory(src/core)
add_subdirectory(src/feedclient)
add_subdirectory(src/app)
add_subdirectory(src/tool)
if(BUILD_PROTOTYPES)
    add_subdirectory(prototypes/register)
endif()
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
