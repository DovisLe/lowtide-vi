# Prueba de integración: la herramienta lt sobre el título de prueba, que es lo más
# parecido a un ejecutable grande que hay en el repositorio.
# Uso: cmake -DLT=<lt.exe> -DTITLE=<lt_fixture_title.exe> [-DNOLOAD=<variante>] -DWORK=<carpeta>
#            -P fixture_scan.cmake

if(NOT LT OR NOT TITLE OR NOT WORK)
    message(FATAL_ERROR "faltan -DLT, -DTITLE y -DWORK")
endif()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
set(LOCAL "${WORK}/local")

function(run_lt expected_exit out_var)
    execute_process(
        COMMAND "${LT}" --local "${LOCAL}" ${ARGN}
        RESULT_VARIABLE code
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err)
    if(NOT code EQUAL expected_exit)
        message(FATAL_ERROR "lt ${ARGN}: salida ${code}, se esperaba ${expected_exit}\n${out}\n${err}")
    endif()
    set(${out_var} "${out}${err}" PARENT_SCOPE)
endfunction()

function(expect_contains text needle what)
    string(FIND "${text}" "${needle}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "${what}: falta '${needle}' en:\n${text}")
    endif()
endfunction()

# Dirección relativa (ocho cifras) de un nombre, tal y como la imprime 'lt sym'.
function(rva_of name out_var)
    run_lt(0 out sym "${name}")
    if(NOT out MATCHES "\\+0x([0-9a-f]+)  ")
        message(FATAL_ERROR "sym ${name} no imprime ninguna direccion\n${out}")
    endif()
    set(${out_var} "${CMAKE_MATCH_1}" PARENT_SCOPE)
endfunction()

run_lt(0 scan_out scan "${TITLE}")
if(NOT scan_out MATCHES "compilaci[^ ]+ +([0-9a-f]+)")
    message(FATAL_ERROR "scan no imprime la compilacion:\n${scan_out}")
endif()
set(build "${CMAKE_MATCH_1}")
if(NOT scan_out MATCHES "anomal[^ ]+ +0\n")
    message(FATAL_ERROR "el título de prueba no debería tener anomalías:\n${scan_out}")
endif()
if(NOT scan_out MATCHES "funciones +([0-9]+)")
    message(FATAL_ERROR "scan no imprime el número de funciones:\n${scan_out}")
endif()
if(CMAKE_MATCH_1 LESS 300)
    message(FATAL_ERROR "se esperaban cientos de funciones y hay ${CMAKE_MATCH_1}")
endif()
if(NOT scan_out MATCHES "exportaciones +([0-9]+)")
    message(FATAL_ERROR "scan no imprime las exportaciones:\n${scan_out}")
endif()
if(CMAKE_MATCH_1 LESS 30)
    message(FATAL_ERROR "se esperaban al menos 30 exportaciones y hay ${CMAKE_MATCH_1}")
endif()

# Las funciones exportadas se resuelven por su nombre sin haber puesto ninguno a mano.
foreach(name IN ITEMS fx_cxx_throw fx_cxx_catch fx_seh_guard fx_tls_touch fx_thread_body
                      fx_virtual_call fx_table_call fx_switch_dense fx_asm_frame)
    run_lt(0 out sym "${name}")
    expect_contains("${out}" "${name}  [" "sym ${name}")
endforeach()

# Una dirección de dentro de una función dice de cuál es y a qué distancia.
rva_of(fx_switch_dense switch_rva)
math(EXPR inside "0x${switch_rva} + 9" OUTPUT_FORMAT HEXADECIMAL)
run_lt(0 out sym "${inside}")
expect_contains("${out}" "fx_switch_dense+0x9" "sym de una dirección interior")

# Las funciones hoja no tienen fila en la tabla: se nombran solo por estar exportadas, y
# no se les puede poner otro nombre porque no hay tamaño ni huella que sellar.
rva_of(fx_asm_leaf leaf_rva)
run_lt(0 out sym "0x${leaf_rva}")
expect_contains("${out}" "fx_asm_leaf" "sym de una función hoja exportada")
file(WRITE "${WORK}/hoja.txt" "${leaf_rva}\tFixture.Leaf\tleido\n")
run_lt(1 out names import "${WORK}/hoja.txt")
expect_contains("${out}" "no es el inicio" "nombrar una función hoja")

# Poner nombres propios encima de los exportados.
rva_of(fx_cxx_throw throw_rva)
rva_of(fx_tls_touch tls_rva)
rva_of(fx_asm_frame frame_rva)
file(WRITE "${WORK}/nombres.txt"
    "# Nombres de prueba para el título de prueba\n"
    "${throw_rva}\tFixture::Throw\tmedido\tlanza la excepción de C++\n"
    "${tls_rva}\tFixture::TlsTouch\tleido\n"
    "${frame_rva}\tFixture::AsmFrame\n")
run_lt(0 out names import "${WORK}/nombres.txt")
expect_contains("${out}" "nombres nuevos: 3" "names import")
run_lt(0 out sym Fixture::Throw Fixture::TlsTouch Fixture::AsmFrame)
expect_contains("${out}" "medido" "evidencia de un nombre")
expect_contains("${out}" "deducido" "evidencia por defecto")
run_lt(0 out sym "0x${throw_rva}")
expect_contains("${out}" "Fixture::Throw" "el nombre propio tapa al exportado")
run_lt(1 out sym fx_cxx_throw)
run_lt(0 out names check)
expect_contains("${out}" "nombres comprobados: 3" "names check")
run_lt(0 out info)
expect_contains("${out}" "nombres         3" "info")

# Escanear otra vez el mismo fichero da la misma compilación y conserva los nombres.
run_lt(0 out scan "${TITLE}")
expect_contains("${out}" "${build}" "segundo scan")
expect_contains("${out}" "nombres comprobados: 3" "segundo scan")

# Otro ejecutable es otra compilación, con su propia carpeta y sin nombres.
if(NOLOAD AND EXISTS "${NOLOAD}")
    run_lt(0 out scan "${NOLOAD}")
    if(NOT out MATCHES "compilaci[^ ]+ +([0-9a-f]+)")
        message(FATAL_ERROR "scan no imprime la compilacion:\n${out}")
    endif()
    set(other "${CMAKE_MATCH_1}")
    if(other STREQUAL build)
        message(FATAL_ERROR "dos ejecutables distintos no pueden compartir compilación")
    endif()
    # Sus importaciones de una biblioteca que no existe se leen igual.
    expect_contains("${out}" "importaciones" "scan de la variante que no carga")
    run_lt(0 out info)
    expect_contains("${out}" "${other}" "la compilación por defecto es la del último scan")
    expect_contains("${out}" "nombres         0" "la otra compilación no hereda nombres")
    run_lt(0 out --build "${build}" info)
    expect_contains("${out}" "nombres         3" "elegir compilación")
    run_lt(1 out --build "${build}" sym fx_absent_probe)
    run_lt(0 out --build "${other}" sym fx_absent_probe)
endif()

message(STATUS "lt_fixture_scan: OK")
