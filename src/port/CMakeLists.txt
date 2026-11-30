if(NOT TARGET lt_loader)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../loader ${CMAKE_CURRENT_BINARY_DIR}/loader)
endif()
if(NOT TARGET lt_graphics)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../graphics ${CMAKE_CURRENT_BINARY_DIR}/graphics)
endif()

# El port del apartado gráfico: funciones del motor sustituidas por las nuestras.
add_library(lt_port STATIC
    include/lt/port/port.h
    src/flush.cpp
    src/flush.h
    src/layout.cpp
    src/layout.h
    src/port.cpp
    src/table_fill.cpp
    src/table_fill.h)

target_include_directories(lt_port PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
# lt_graphics: la lista apunta lo que recibe (lt/graphics/capture.h) para comparar.
target_link_libraries(lt_port PUBLIC lt_loader lt_graphics)
target_compile_features(lt_port PUBLIC cxx_std_20)
target_compile_definitions(lt_port PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(lt_port PRIVATE /W4 /permissive- /utf-8)
endif()

# Prueba sin juego: memoria inventada con una forma inventada.
add_executable(lt_port_tests
    tests/port_tests.cpp)
target_link_libraries(lt_port_tests PRIVATE lt_port)
target_include_directories(lt_port_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests
    ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(lt_port_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(lt_port_tests PRIVATE /W4 /permissive- /utf-8)
endif()

add_test(NAME lt_port_tests COMMAND lt_port_tests)
set_tests_properties(lt_port_tests PROPERTIES TIMEOUT 120)
