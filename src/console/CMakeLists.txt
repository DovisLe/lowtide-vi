if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.25)
    project(lt_console LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    enable_testing()
endif()

if(NOT TARGET lt_loader)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../loader ${CMAKE_CURRENT_BINARY_DIR}/loader)
endif()

# Lo que el juego pide a la consola, escrito para Windows.
add_library(lt_console STATIC
    include/lt/console/audio.h
    include/lt/console/bcpack.h
    include/lt/console/files.h
    include/lt/console/inflate.h
    include/lt/console/input.h
    include/lt/console/libraries.h
    include/lt/console/memory.h
    include/lt/console/network.h
    include/lt/console/runtime.h
    include/lt/console/storage.h
    include/lt/console/system.h
    src/audio.cpp
    src/bcpack.cpp
    src/files.cpp
    src/inflate.cpp
    src/input.cpp
    src/libraries.cpp
    src/memory.cpp
    src/network.cpp
    src/runtime.cpp
    src/runtime_areas.cpp
    src/runtime_areas.h
    src/runtime_async.cpp
    src/runtime_saves.cpp
    src/runtime_store.cpp
    src/runtime_system.cpp
    src/runtime_title.cpp
    src/runtime_user.cpp
    src/storage.cpp
    src/system.cpp)

target_include_directories(lt_console PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(lt_console
    PUBLIC lt_loader
    PRIVATE ws2_32 winhttp xinput)
target_compile_features(lt_console PUBLIC cxx_std_20)
target_compile_definitions(lt_console PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(lt_console PRIVATE /W4 /permissive- /utf-8)
endif()

add_executable(lt_console_tests
    tests/console_tests.cpp)
target_link_libraries(lt_console_tests PRIVATE lt_console)
target_include_directories(lt_console_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
target_compile_definitions(lt_console_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(lt_console_tests PRIVATE /W4 /permissive- /utf-8)
endif()

add_test(NAME lt_console_tests COMMAND lt_console_tests)
set_tests_properties(lt_console_tests PROPERTIES TIMEOUT 120)

add_executable(lt_console_io_tests
    tests/console_io_tests.cpp)
target_link_libraries(lt_console_io_tests PRIVATE lt_console ws2_32 winhttp)
target_include_directories(lt_console_io_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
target_compile_definitions(lt_console_io_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(lt_console_io_tests PRIVATE /W4 /permissive- /utf-8)
endif()

# No sale de este equipo: todo lo que prueba es que lo de fuera se corta.
add_test(NAME lt_console_io_tests COMMAND lt_console_io_tests)
set_tests_properties(lt_console_io_tests PROPERTIES TIMEOUT 120)

add_executable(lt_console_storage_tests
    tests/console_storage_tests.cpp
    tests/inflate_vectors.h)
target_link_libraries(lt_console_storage_tests PRIVATE lt_console)
target_include_directories(lt_console_storage_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
target_compile_definitions(lt_console_storage_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(lt_console_storage_tests PRIVATE /W4 /permissive- /utf-8)
endif()

add_test(NAME lt_console_storage_tests
    COMMAND lt_console_storage_tests ${CMAKE_CURRENT_BINARY_DIR}/storage-tests)
set_tests_properties(lt_console_storage_tests PROPERTIES TIMEOUT 120)

add_executable(lt_console_audio_tests
    tests/console_audio_tests.cpp)
target_link_libraries(lt_console_audio_tests PRIVATE lt_console)
target_include_directories(lt_console_audio_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
target_compile_definitions(lt_console_audio_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(lt_console_audio_tests PRIVATE /W4 /permissive- /utf-8)
endif()

add_test(NAME lt_console_audio_tests COMMAND lt_console_audio_tests)
set_tests_properties(lt_console_audio_tests PROPERTIES TIMEOUT 120)

add_executable(lt_console_runtime_tests
    tests/console_runtime_tests.cpp)
target_link_libraries(lt_console_runtime_tests PRIVATE lt_console)
target_include_directories(lt_console_runtime_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
target_compile_definitions(lt_console_runtime_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(lt_console_runtime_tests PRIVATE /W4 /permissive- /utf-8)
endif()

add_test(NAME lt_console_runtime_tests
    COMMAND lt_console_runtime_tests ${CMAKE_CURRENT_BINARY_DIR}/runtime-tests)
set_tests_properties(lt_console_runtime_tests PROPERTIES TIMEOUT 120)

# BCPack con tablas hechas en la prueba. Si se da LT_BCPACK_TABLES (la ruta del fichero de
# tablas de verdad, que no está en el repositorio), también lo lee; si no, se lo salta.
set(LT_BCPACK_TABLES "" CACHE FILEPATH "Fichero de tablas de BCPack para las pruebas (opcional)")
add_executable(lt_bcpack_tests
    tests/bcpack_tests.cpp)
target_link_libraries(lt_bcpack_tests PRIVATE lt_console)
target_include_directories(lt_bcpack_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
target_compile_definitions(lt_bcpack_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(lt_bcpack_tests PRIVATE /W4 /permissive- /utf-8)
endif()

if(LT_BCPACK_TABLES)
    add_test(NAME lt_bcpack_tests COMMAND lt_bcpack_tests ${LT_BCPACK_TABLES})
else()
    add_test(NAME lt_bcpack_tests COMMAND lt_bcpack_tests)
endif()
set_tests_properties(lt_bcpack_tests PROPERTIES TIMEOUT 120)
