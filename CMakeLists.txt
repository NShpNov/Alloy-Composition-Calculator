cmake_minimum_required(VERSION 3.20)
project(AlloyCompositionCalculator LANGUAGES C CXX)

include(FetchContent)

option(ALLOY_USE_SYSTEM_HIGHS "Use an installed HiGHS CMake package" OFF)
set(PYBIND11_FINDPYTHON ON CACHE BOOL "" FORCE)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(BUILD_CXX ON CACHE BOOL "" FORCE)
set(BUILD_CXX_EXE OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_EXTRAS_LIB OFF CACHE BOOL "" FORCE)
set(BUILD_OPENBLAS OFF CACHE BOOL "" FORCE)
set(FORTRAN OFF CACHE BOOL "" FORCE)
set(ZLIB OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    pybind11
    GIT_REPOSITORY https://github.com/pybind/pybind11.git
    GIT_TAG v2.13.6
    GIT_SHALLOW TRUE
)

find_package(Python REQUIRED COMPONENTS Interpreter Development.Module)
set(PYTHON_EXECUTABLE "${Python_EXECUTABLE}" CACHE FILEPATH
    "Python interpreter used by pybind11" FORCE)
FetchContent_MakeAvailable(pybind11)

if(ALLOY_USE_SYSTEM_HIGHS)
    find_package(highs CONFIG REQUIRED)
    set(ALLOY_HIGHS_TARGET highs::highs)
else()
    FetchContent_Declare(
        highs
        GIT_REPOSITORY https://github.com/ERGO-Code/HiGHS.git
        GIT_TAG v1.16.1
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(highs)
    set(ALLOY_HIGHS_TARGET highs)
endif()

pybind11_add_module(_alloy_native logic/alloy_native.cpp)
target_link_libraries(_alloy_native PRIVATE ${ALLOY_HIGHS_TARGET})
target_compile_definitions(_alloy_native PRIVATE PYBIND11_DETAILED_ERROR_MESSAGES)

set_target_properties(_alloy_native PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/logic"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/logic"
)

foreach(config Debug Release RelWithDebInfo MinSizeRel)
    string(TOUPPER "${config}" config_upper)
    set_target_properties(_alloy_native PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY_${config_upper} "${CMAKE_CURRENT_SOURCE_DIR}/logic"
        RUNTIME_OUTPUT_DIRECTORY_${config_upper} "${CMAKE_CURRENT_SOURCE_DIR}/logic"
    )
endforeach()
