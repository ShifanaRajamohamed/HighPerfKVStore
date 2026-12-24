cmake_minimum_required(VERSION 3.16)

project(HighPerfKVStore VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(KVSTORE_BUILD_TESTS "Build GoogleTest unit tests" ON)

find_package(Threads REQUIRED)

add_library(kvstore STATIC
    src/kv_store.cpp
    src/lru_cache.cpp
    src/wal.cpp
)

target_include_directories(kvstore
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(kvstore
    PUBLIC
        Threads::Threads
)

if(MSVC)
    target_compile_options(kvstore PRIVATE /W4 /WX)
else()
    target_compile_options(kvstore PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(kvstore_cli
    src/main.cpp
)

target_link_libraries(kvstore_cli
    PRIVATE
        kvstore
)

if(MSVC)
    target_compile_options(kvstore_cli PRIVATE /W4 /WX)
else()
    target_compile_options(kvstore_cli PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(KVSTORE_BUILD_TESTS)
    enable_testing()

    find_package(GTest QUIET)
    if(NOT GTest_FOUND)
        include(FetchContent)
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/googletest-1.14.0/CMakeLists.txt")
            FetchContent_Declare(
                googletest
                SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/googletest-1.14.0"
            )
        else()
            FetchContent_Declare(
                googletest
                URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.zip
                DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            )
        endif()
        FetchContent_MakeAvailable(googletest)
    endif()

    add_executable(kvstore_tests
        tests/kv_store_test.cpp
        tests/lru_cache_test.cpp
        tests/wal_test.cpp
    )

    target_link_libraries(kvstore_tests
        PRIVATE
            kvstore
            GTest::gtest_main
    )

    if(MSVC)
        target_compile_options(kvstore_tests PRIVATE /W4 /WX)
    else()
        target_compile_options(kvstore_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    include(GoogleTest)
    gtest_discover_tests(kvstore_tests)
endif()
