if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.25)
    project(lt_loader LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    enable_testing()
endif()

if(NOT TARGET lt_hook)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../hook ${CMAKE_CURRENT_BINARY_DIR}/hook)
endif()

function(lt_loader_configure target)
    target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    endif()
endfunction()

add_library(lt_loader STATIC
    include/lt/loader/address_plan.h
    include/lt/loader/gateway.h
    include/lt/loader/import_policy.h
    include/lt/loader/instruction_pass.h
    include/lt/loader/instruction_scan.h
    include/lt/loader/prepare.h
    include/lt/loader/process_identity.h
    include/lt/loader/title_loader.h
    include/lt/loader/title_tls.h
    include/lt/loader/title_tls_reserve.h
    include/lt/loader/zone_unwind.h
    src/address_plan.cpp
    src/gateway.cpp
    src/import_policy.cpp
    src/instruction_pass.cpp
    src/instruction_scan.cpp
    src/prepare.cpp
    src/process_identity.cpp
    src/title_loader.cpp
    src/title_tls.cpp
    src/zone_unwind.cpp)

target_include_directories(lt_loader PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(lt_loader
    PUBLIC lt_core lt_titledb lt_hook
    # ntdll: la tabla de desenrollado ampliable solo se exporta desde ahí.
    PRIVATE Zydis ntdll)
target_compile_features(lt_loader PUBLIC cxx_std_20)
lt_loader_configure(lt_loader)

# Los dos experimentos del modelo de proceso. La biblioteca ancla solo sirve al segundo.
add_library(lt_anchor SHARED
    tools/anchor.cpp)
lt_loader_configure(lt_anchor)

add_executable(lt_procmodel
    tools/procmodel.cpp)
target_link_libraries(lt_procmodel PRIVATE lt_loader)
lt_loader_configure(lt_procmodel)
add_dependencies(lt_procmodel lt_anchor)

# Cuenta, sin cargar nada, las instrucciones de consola de un ejecutable.
add_executable(lt_instrscan
    tools/instrscan.cpp)
target_link_libraries(lt_instrscan PRIVATE lt_loader)
lt_loader_configure(lt_instrscan)

# Los experimentos sobre el título de prueba: tienen que salir todos bien.
add_test(NAME lt_procmodel
    COMMAND lt_procmodel $<TARGET_FILE:lt_fixture_title> ${CMAKE_CURRENT_BINARY_DIR}/procmodel
            $<TARGET_FILE:lt_anchor>)
set_tests_properties(lt_procmodel PROPERTIES TIMEOUT 180)

add_executable(lt_loader_tests
    tests/loader_tests.cpp)
target_link_libraries(lt_loader_tests PRIVATE lt_loader)
target_include_directories(lt_loader_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
lt_loader_configure(lt_loader_tests)
if(MSVC)
    target_link_options(lt_loader_tests PRIVATE /INCREMENTAL:NO)
endif()

# Las pruebas cargan el título de prueba con el cargador de verdad. Hace falta la
# variante con importaciones de una biblioteca que no existe.
if(TARGET lt_fixture_title_noload)
    add_dependencies(lt_loader_tests lt_fixture_title lt_fixture_title_noload)
    add_test(NAME lt_loader_tests
        COMMAND lt_loader_tests $<TARGET_FILE:lt_fixture_title> $<TARGET_FILE:lt_fixture_title_noload>
                ${CMAKE_CURRENT_BINARY_DIR}/loader-tests)
    set_tests_properties(lt_loader_tests PROPERTIES TIMEOUT 300)
endif()

# El recuento de instrucciones de consola sobre el título de prueba.
add_test(NAME lt_instrscan COMMAND lt_instrscan $<TARGET_FILE:lt_fixture_title>)
set_tests_properties(lt_instrscan PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "instrucciones de consola +4")
