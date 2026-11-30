cmake_minimum_required(VERSION 3.25)

project(LowtideVI
    VERSION 0.1.0
    DESCRIPTION "Lowtide VI"
    LANGUAGES CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Lowtide VI solo se compila para Windows de 64 bits.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

# Biblioteca de C estática en todo el proyecto. El anfitrión comparte proceso con el
# juego, y el juego usa la biblioteca de C de Windows como si fuera el único: si el
# anfitrión la usara también, los dos se pisarían el arranque y la salida.
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Piezas. Cada una se compila también por separado desde su propio directorio.
add_subdirectory(src/core)       # lt_core: telemetría y configuración
add_subdirectory(src/titledb)    # lt_titledb: base de funciones
add_subdirectory(tools/lt)       # lt: herramienta de la base de funciones
add_subdirectory(tests/fixture)  # lt_fixture_title: título de prueba
add_subdirectory(src/hook)       # lt_hook: zona de código y gestor de ganchos
add_subdirectory(src/loader)     # lt_loader: copia preparada, carga y enlace de importaciones
add_subdirectory(src/console)    # lt_console: lo que el juego pide a la consola
add_subdirectory(src/graphics)   # lt_graphics: el dispositivo gráfico que recibe el juego
add_subdirectory(src/port)       # lt_port: funciones del motor sustituidas por las nuestras

add_executable(lowtide
    # El primero de la lista, siempre: contiene la reserva de almacenamiento por hilo.
    src/tls_reserve.cpp
    src/host.h
    src/main.cpp
    src/run.cpp)

target_link_libraries(lowtide PRIVATE lt_loader lt_console lt_graphics lt_port)

target_compile_definitions(lowtide PRIVATE
    LOWTIDE_VERSION="${PROJECT_VERSION}"
    NOMINMAX
    WIN32_LEAN_AND_MEAN)

if(MSVC)
    # Sin enlace incremental: recoloca las variables por hilo, y la reserva para el
    # juego tiene que quedar la primera (src/tls_reserve.cpp).
    target_link_options(lowtide PRIVATE /INCREMENTAL:NO)
    target_compile_options(lowtide PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(lowtide PRIVATE -Wall -Wextra -Wpedantic)
endif()

# La herramienta lt sobre el título de prueba.
set(lt_fixture_scan_noload "")
if(TARGET lt_fixture_title_noload)
    set(lt_fixture_scan_noload "-DNOLOAD=$<TARGET_FILE:lt_fixture_title_noload>")
endif()
add_test(NAME lt_fixture_scan
    COMMAND ${CMAKE_COMMAND}
        -DLT=$<TARGET_FILE:lt>
        -DTITLE=$<TARGET_FILE:lt_fixture_title>
        ${lt_fixture_scan_noload}
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/fixture-scan
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixture_scan.cmake)
set_tests_properties(lt_fixture_scan PROPERTIES TIMEOUT 120)

# El anfitrión sobre el título de prueba que importa de una biblioteca inexistente: tiene
# que cargarlo, enlazarlo y parar sin ejecutar nada.
if(TARGET lt_fixture_title_noload)
    add_test(NAME lowtide_load
        COMMAND lowtide load $<TARGET_FILE:lt_fixture_title_noload>
                --local ${CMAKE_CURRENT_BINARY_DIR}/host-local --denied --verify)
    set_tests_properties(lowtide_load PROPERTIES TIMEOUT 120
        PASS_REGULAR_EXPRESSION "estado: importaciones enlazadas"
        FAIL_REGULAR_EXPRESSION " [1-9][0-9]* con huella distinta")
endif()

# El anfitrión ejecutando el título de prueba de principio a fin.
add_test(NAME lowtide_run
    COMMAND ${CMAKE_COMMAND}
        -DHOST=$<TARGET_FILE:lowtide>
        -DTITLE=$<TARGET_FILE:lt_fixture_title>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/host-run-local
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/host_run.cmake)
set_tests_properties(lowtide_run PROPERTIES TIMEOUT 180)

# El guardián del repositorio necesita el sh que trae Git para Windows. El que hay en
# System32 es el lanzador de WSL y no sirve.
find_package(Git QUIET)
if(GIT_EXECUTABLE)
    get_filename_component(lt_git_dir "${GIT_EXECUTABLE}" DIRECTORY)
    find_program(LT_GUARD_SH
        NAMES sh
        # git.exe puede estar en cmd/, en bin/ o en la carpeta del compilador (mingw64/bin,
        # ucrt64/bin...); sh.exe está en bin/ y en usr/bin/ de la instalación.
        HINTS "${lt_git_dir}" "${lt_git_dir}/../bin" "${lt_git_dir}/../usr/bin"
              "${lt_git_dir}/../../bin" "${lt_git_dir}/../../usr/bin"
        NO_DEFAULT_PATH
        DOC "Intérprete sh de Git para las pruebas del guardián")
    mark_as_advanced(LT_GUARD_SH)
endif()
if(LT_GUARD_SH)
    add_test(NAME lt_guard
        COMMAND "${LT_GUARD_SH}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/guard/test.sh")
    set_tests_properties(lt_guard PROPERTIES TIMEOUT 600)
    # Nada de lo que hay en el árbol puede infringir las reglas del propio repositorio.
    add_test(NAME lt_guard_tree
        COMMAND "${LT_GUARD_SH}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/guard/guard.sh" --all
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(lt_guard_tree PROPERTIES TIMEOUT 300)
else()
    message(STATUS "lt_guard: no se encuentra el sh de Git; se omiten las pruebas del guardián.")
endif()
