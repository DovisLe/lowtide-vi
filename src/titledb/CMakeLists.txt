if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.25)
    project(lt_titledb LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    enable_testing()
    set(LT_TITLEDB_TOP_LEVEL ON)
endif()

# tools/lt puede haber añadido ya este directorio por su cuenta.
if(TARGET lt_titledb)
    return()
endif()

option(LT_TITLEDB_BUILD_TESTS "Compila las pruebas de lt_titledb" ON)
option(LT_WARNINGS_AS_ERRORS "Trata los avisos del compilador como errores" OFF)

function(lt_titledb_apply_defaults target)
    target_compile_features(${target} PUBLIC cxx_std_20)
    target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
        if(LT_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    endif()
endfunction()

add_library(lt_titledb STATIC
    src/database.cpp
    src/files.cpp
    src/function_table.cpp
    src/hash.cpp
    src/names.cpp
    src/pe.cpp
    src/symbolize.cpp
    src/bytes.h
    include/lt/titledb/database.h
    include/lt/titledb/files.h
    include/lt/titledb/function_table.h
    include/lt/titledb/hash.h
    include/lt/titledb/names.h
    include/lt/titledb/pe.h
    include/lt/titledb/symbolize.h)

target_include_directories(lt_titledb PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(lt_titledb PUBLIC bcrypt)
lt_titledb_apply_defaults(lt_titledb)

if(LT_TITLEDB_BUILD_TESTS)
    add_executable(lt_titledb_tests
        tests/titledb_tests.cpp
        tests/pe_builder.h)
    target_link_libraries(lt_titledb_tests PRIVATE lt_titledb version delayimp)
    # Las comprobaciones mínimas de las pruebas son las mismas que usa lt_core.
    target_include_directories(lt_titledb_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
    lt_titledb_apply_defaults(lt_titledb_tests)
    if(MSVC)
        # Sin enlace incremental la dirección de una función es la función y no un salto
        # intermedio; la carga diferida da a la prueba un descriptor real que leer.
        target_link_options(lt_titledb_tests PRIVATE /INCREMENTAL:NO /DELAYLOAD:version.dll)
    endif()
    add_test(NAME lt_titledb_tests COMMAND lt_titledb_tests)
endif()

if(LT_TITLEDB_TOP_LEVEL)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../tools/lt ${CMAKE_CURRENT_BINARY_DIR}/tools-lt)
endif()
