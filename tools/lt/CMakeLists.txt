if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.25)
    project(lt_tool LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    enable_testing()
endif()

if(NOT TARGET lt_titledb)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../src/titledb ${CMAKE_CURRENT_BINARY_DIR}/titledb)
endif()

add_executable(lt
    main.cpp)

target_link_libraries(lt PRIVATE lt_titledb)
target_compile_features(lt PRIVATE cxx_std_20)
target_compile_definitions(lt PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(lt PRIVATE /W4 /permissive- /utf-8)
    # Sin enlace incremental la dirección de una función es la función y no un salto
    # intermedio: la prueba analiza el propio ejecutable de la herramienta.
    target_link_options(lt PRIVATE /INCREMENTAL:NO)
endif()

# Recorre la herramienta de principio a fin sobre su propio ejecutable.
add_test(NAME lt_cli
    COMMAND ${CMAKE_COMMAND}
        -DLT=$<TARGET_FILE:lt>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/cli-test
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_test.cmake)
set_tests_properties(lt_cli PROPERTIES TIMEOUT 120)
