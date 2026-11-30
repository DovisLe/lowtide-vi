if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.25)
    project(lt_hook LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    enable_testing()
endif()

if(NOT TARGET lt_core)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../core ${CMAKE_CURRENT_BINARY_DIR}/core)
endif()
if(NOT TARGET lt_titledb)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../titledb ${CMAKE_CURRENT_BINARY_DIR}/titledb)
endif()
if(NOT TARGET lt_fixture_module)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../tests/fixture ${CMAKE_CURRENT_BINARY_DIR}/fixture)
endif()

# Zydis: el desensamblador. Se descarga al configurar, en una versión fijada por su
# identificador de commit, y no se copia al repositorio (docs/DISENO.md, sección 5).
include(FetchContent)
set(ZYDIS_BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_MAN OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_DOXYGEN OFF CACHE BOOL "" FORCE)
set(ZYDIS_FEATURE_ENCODER OFF CACHE BOOL "" FORCE)
set(ZYDIS_FEATURE_FORMATTER OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zydis
    GIT_REPOSITORY https://github.com/zyantific/zydis.git
    GIT_TAG a2278f1d254e492f6a6b39f6cb5d1f5d515659dc # v4.1.1  lt-guard: allow identificador de commit de Zydis
    GIT_SHALLOW FALSE)
FetchContent_MakeAvailable(zydis)

add_library(lt_hook STATIC
    include/lt/hook/code_zone.h
    include/lt/hook/decode.h
    include/lt/hook/hook_manager.h
    include/lt/hook/patch_plan.h
    include/lt/hook/typed.h
    src/code_zone.cpp
    src/decode.cpp
    src/hook_manager.cpp
    src/patch_plan.cpp)

target_include_directories(lt_hook PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(lt_hook
    PUBLIC lt_core lt_titledb
    # ntdll: la tabla de desenrollado ampliable solo se exporta desde ahí.
    PRIVATE Zydis ntdll)
target_compile_features(lt_hook PUBLIC cxx_std_20)
target_compile_definitions(lt_hook PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(lt_hook PRIVATE /W4 /permissive- /utf-8)
endif()

# Cuenta, sin cargar nada, cuántas funciones de un ejecutable admiten gancho.
add_executable(lt_hookscan
    tools/hookscan.cpp)
target_link_libraries(lt_hookscan PRIVATE lt_hook)
target_compile_definitions(lt_hookscan PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(lt_hookscan PRIVATE /W4 /permissive- /utf-8)
endif()

add_executable(lt_hook_tests
    tests/hook_tests.cpp)
target_link_libraries(lt_hook_tests PRIVATE lt_hook)
target_include_directories(lt_hook_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests
    ${CMAKE_CURRENT_SOURCE_DIR}/../../tests/fixture)
target_compile_definitions(lt_hook_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(lt_hook_tests PRIVATE /W4 /permissive- /utf-8)
    target_link_options(lt_hook_tests PRIVATE /INCREMENTAL:NO)
endif()
add_dependencies(lt_hook_tests lt_fixture_module)

# La prueba carga el título de prueba como biblioteca y engancha sus funciones.
add_test(NAME lt_hook_tests COMMAND lt_hook_tests $<TARGET_FILE:lt_fixture_module>)
set_tests_properties(lt_hook_tests PROPERTIES TIMEOUT 300)

# La herramienta de recuento sobre el título de prueba: tiene que acabar y dar cifras.
add_test(NAME lt_hookscan COMMAND lt_hookscan $<TARGET_FILE:lt_fixture_title>)
set_tests_properties(lt_hookscan PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "admiten gancho +[1-9]")
