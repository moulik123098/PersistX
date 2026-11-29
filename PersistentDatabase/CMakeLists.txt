cmake_minimum_required(VERSION 3.16)
project(DatabaseProject CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(APPLE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "10.15")
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

add_library(persistx_core STATIC
    src/Page.cpp
    src/PageManager.cpp
    src/DiskManager.cpp
    src/BufferPool.cpp
    src/BPlusTree.cpp
    src/QueryEngine.cpp
    src/WALManager.cpp
)
target_include_directories(persistx_core PUBLIC include)

add_executable(db_engine src/main.cpp)
target_link_libraries(db_engine PRIVATE persistx_core)

include(CTest)
if(BUILD_TESTING)
    foreach(test_name IN ITEMS
        test_disk_and_buffer
        test_slotted_page
        test_bplus_tree
        test_wal_recovery
    )
        add_executable(${test_name} tests/${test_name}.cpp)
        target_link_libraries(${test_name} PRIVATE persistx_core)
        add_test(NAME ${test_name} COMMAND ${test_name})
    endforeach()
endif()
