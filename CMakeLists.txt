cmake_minimum_required(VERSION 3.20)
project(BePassenger VERSION 1.0.15 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(UNIX AND NOT APPLE)
    add_library(be_passenger SHARED
        core/passenger_core.cpp
        pengvin/pengvin_main.cpp
    )
    target_include_directories(be_passenger PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/pengvin/include
    )
    set_target_properties(be_passenger PROPERTIES
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
    )
    target_compile_options(be_passenger PRIVATE -Wall -Wextra -Wpedantic -fno-math-errno)
    target_link_options(be_passenger PRIVATE -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/pengvin/exports.map)

    add_executable(test_passenger_core
        core/passenger_core.cpp
        tests/test_passenger_core.cpp
    )
    target_include_directories(test_passenger_core PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/pengvin/include
    )
    target_link_libraries(test_passenger_core PRIVATE dl)
elseif(WIN32)
    add_library(BePassenger SHARED
        core/passenger_core.cpp
        vicehook/vicehook_main.cpp
    )
    target_include_directories(BePassenger PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    set_target_properties(BePassenger PROPERTIES
        PREFIX ""
        SUFFIX ".asi"
    )
    if(MSVC)
        target_compile_options(BePassenger PRIVATE /W4 /MT)
    else()
        target_link_options(BePassenger PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
endif()
