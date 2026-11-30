if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.25)
    project(lt_core LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    enable_testing()
endif()

add_library(lt_core STATIC
    include/lt/core/config.h
    include/lt/core/json.h
    include/lt/core/telemetry.h
    src/config.cpp
    src/json.cpp
    src/telemetry.cpp)

target_include_directories(lt_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)

target_compile_features(lt_core PUBLIC cxx_std_20)

target_compile_definitions(lt_core PRIVATE
    NOMINMAX
    WIN32_LEAN_AND_MEAN)

if(MSVC)
    target_compile_options(lt_core PRIVATE /W4 /permissive- /utf-8)
endif()

# Cada prueba es un ejecutable suelto: devuelve distinto de cero si algo falla.
foreach(lt_core_test IN ITEMS counters ring json config)
    set(lt_core_target lt_core_test_${lt_core_test})
    add_executable(${lt_core_target}
        tests/test_${lt_core_test}.cpp
        tests/check.h
        tests/mini_json.h)
    target_link_libraries(${lt_core_target} PRIVATE lt_core)
    target_compile_definitions(${lt_core_target} PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(${lt_core_target} PRIVATE /W4 /permissive- /utf-8)
    endif()
    add_test(NAME lt_core.${lt_core_test} COMMAND ${lt_core_target})
    set_tests_properties(lt_core.${lt_core_test} PROPERTIES TIMEOUT 120)
endforeach()
