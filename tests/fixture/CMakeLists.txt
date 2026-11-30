if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.25)
    project(LowtideFixture
        DESCRIPTION "Lowtide VI: titulo de prueba"
        LANGUAGES CXX ASM_MASM)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    enable_testing()
endif()

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "El titulo de prueba solo se compila con MSVC para Windows de 64 bits.")
endif()

# El proyecto raíz solo activa C++; el ensamblador lo necesita este directorio.
get_property(lt_fixture_languages GLOBAL PROPERTY ENABLED_LANGUAGES)
if(NOT "ASM_MASM" IN_LIST lt_fixture_languages)
    enable_language(ASM_MASM)
endif()

set(lt_fixture_sources
    fixture.h
    fixture_main.cpp
    fixture_markers.cpp
    fixture_seh.cpp
    fixture_tls.cpp
    fixture_asm.asm)

set(lt_fixture_exports "${CMAKE_CURRENT_SOURCE_DIR}/fixture_exports.def")

function(lt_fixture_configure target)
    set_target_properties(${target} PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        # Sin optimización entre unidades: fundiría los marcadores con quien los llama.
        INTERPROCEDURAL_OPTIMIZATION OFF
        # Biblioteca de C estática: el ejecutable se parece más a uno grande y
        # autocontenido, y solo importa de las bibliotecas del sistema.
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
        LINK_DEPENDS "${lt_fixture_exports}")
    target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    # /EHs sin la c: las funciones con enlace C de este ejecutable lanzan excepciones,
    # y con /EHsc el compilador daría por hecho que no.
    target_compile_options(${target} PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8;/EHs;/EHc->)
    # Sin enlace incremental las exportaciones apuntan al código y no a un salto
    # intermedio; sin plegado de funciones idénticas cada marcador conserva su dirección.
    target_link_options(${target} PRIVATE
        /INCREMENTAL:NO
        /OPT:NOICF
        "/DEF:${lt_fixture_exports}")
endfunction()

add_executable(lt_fixture_title ${lt_fixture_sources})
lt_fixture_configure(lt_fixture_title)

# Los mismos marcadores como biblioteca: una prueba la carga en su propio proceso para
# enganchar sus funciones, igual que más adelante se cargará el ejecutable de verdad.
add_library(lt_fixture_module SHARED ${lt_fixture_sources})
lt_fixture_configure(lt_fixture_module)

add_test(NAME lt_fixture_title_selfcheck COMMAND lt_fixture_title)
set_tests_properties(lt_fixture_title_selfcheck PROPERTIES TIMEOUT 60)

# Variante que importa de una biblioteca que no existe. No puede ejecutarse y no se
# registra como prueba: sirve para probar un cargador frente a importaciones sin
# resolver. Su biblioteca de importación se genera a partir de un archivo de
# definición de módulo.
get_filename_component(lt_fixture_linker_dir "${CMAKE_LINKER}" DIRECTORY)
get_filename_component(lt_fixture_compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
find_program(LT_FIXTURE_LIBRARIAN
    NAMES lib
    HINTS "${lt_fixture_linker_dir}" "${lt_fixture_compiler_dir}"
    DOC "Bibliotecario de MSVC para generar la biblioteca de importación")
mark_as_advanced(LT_FIXTURE_LIBRARIAN)

if(LT_FIXTURE_LIBRARIAN)
    set(lt_fixture_absent_def "${CMAKE_CURRENT_SOURCE_DIR}/fixture_absent.def")
    set(lt_fixture_absent_lib "${CMAKE_CURRENT_BINARY_DIR}/lt_absent_console.lib")
    add_custom_command(
        OUTPUT "${lt_fixture_absent_lib}"
        COMMAND "${LT_FIXTURE_LIBRARIAN}" /NOLOGO /MACHINE:X64
                "/DEF:${lt_fixture_absent_def}" "/OUT:${lt_fixture_absent_lib}"
        DEPENDS "${lt_fixture_absent_def}"
        COMMENT "Generando la biblioteca de importación de lt_absent_console"
        VERBATIM)
    add_custom_target(lt_fixture_absent_import DEPENDS "${lt_fixture_absent_lib}")

    add_executable(lt_fixture_title_noload ${lt_fixture_sources} fixture_absent.cpp)
    lt_fixture_configure(lt_fixture_title_noload)
    add_dependencies(lt_fixture_title_noload lt_fixture_absent_import)
    target_link_libraries(lt_fixture_title_noload PRIVATE "${lt_fixture_absent_lib}")
else()
    message(STATUS "lt_fixture_title_noload: no se encuentra lib.exe; se omite la variante.")
endif()
