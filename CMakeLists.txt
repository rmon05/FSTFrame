# C++ project configs + core library
cmake_minimum_required(VERSION 3.20)
project(FSTFrame LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)
add_library(fstframe src/dataframe.cpp src/read_csv.cpp src/task_scheduler.cpp)
target_include_directories(fstframe PUBLIC src)
target_link_libraries(fstframe PUBLIC Threads::Threads)

# enable GCC instrumentation for gcovr line and branch coverage reports
option(FSTFRAME_ENABLE_COVERAGE "Enable GCC coverage instrumentation" OFF)
if(FSTFRAME_ENABLE_COVERAGE)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        message(FATAL_ERROR "FSTFRAME_ENABLE_COVERAGE requires GCC")
    endif()

    target_compile_options(fstframe PRIVATE --coverage -O0 -g)
    target_link_options(fstframe INTERFACE --coverage)
endif()

# configure and build Python extension
find_package(Python 3 REQUIRED COMPONENTS Interpreter Development.Module)
include(FetchContent)
FetchContent_Declare(
    pybind11
    GIT_REPOSITORY https://github.com/pybind/pybind11.git
    GIT_TAG v3.0.2
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(pybind11)

pybind11_add_module(_fstframe src/bindings.cpp)
target_link_libraries(_fstframe PRIVATE fstframe)
set_target_properties(_fstframe PROPERTIES
    PREFIX ""
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/python/fstframe"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/python/fstframe"
)

# build and configure C++ unit tests
include(CTest)
if(BUILD_TESTING)
    include(FetchContent)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.17.0
        GIT_SHALLOW TRUE
    )
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)

    add_executable(read_csv_test tests/read_csv_test.cpp)
    target_link_libraries(read_csv_test PRIVATE fstframe GTest::gtest_main)

    include(GoogleTest)

    add_executable(dataframe_test tests/dataframe_test.cpp)
    target_link_libraries(dataframe_test PRIVATE fstframe GTest::gtest_main)

    add_executable(task_scheduler_test tests/task_scheduler_test.cpp)
    target_link_libraries(task_scheduler_test PRIVATE fstframe GTest::gtest_main)

    gtest_discover_tests(read_csv_test)
    gtest_discover_tests(dataframe_test)
    gtest_discover_tests(task_scheduler_test)

    if(FSTFRAME_ENABLE_COVERAGE)
        # Instrument test translation units so inline code is included in coverage reports.
        # Exercise the portable stream fallback for floating-point parsing.
        target_compile_definitions(fstframe PRIVATE FSTFRAME_FORCE_FLOAT_STREAM_PARSER)
        target_compile_options(read_csv_test PRIVATE --coverage -O0 -g)
        target_compile_options(dataframe_test PRIVATE --coverage -O0 -g)
        target_compile_options(task_scheduler_test PRIVATE --coverage -O0 -g)
    endif()

endif()
