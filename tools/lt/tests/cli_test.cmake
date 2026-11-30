# Recorre la herramienta lt de principio a fin sobre su propio ejecutable.
# Uso: cmake -DLT=<lt.exe> -DWORK=<carpeta de trabajo> -P cli_test.cmake

if(NOT LT OR NOT WORK)
    message(FATAL_ERROR "faltan -DLT y -DWORK")
endif()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
set(LOCAL "${WORK}/local")

# Ejecuta lt, exige el código de salida esperado y deja en `out_var` todo lo que imprimió.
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

# Sin base todavía: las órdenes que la necesitan fallan y dicen qué hacer.
run_lt(1 out info)
expect_contains("${out}" "lt scan" "info sin base")
run_lt(2 out)
run_lt(2 out bogus)
run_lt(2 out scan)
run_lt(1 out scan "${WORK}/no-existe.exe")
run_lt(0 out help)
expect_contains("${out}" "names import" "ayuda")

# Un fichero que no es un ejecutable.
file(WRITE "${WORK}/texto.exe" "esto no es un ejecutable, pero tiene mas de sesenta y cuatro bytes de largo\n")
run_lt(1 out scan "${WORK}/texto.exe")
expect_contains("${out}" "MZ" "fichero que no es ejecutable")

# Escanear el propio ejecutable.
run_lt(0 out scan "${LT}")
expect_contains("${out}" "funciones" "scan")
if(NOT out MATCHES "compilaci[^ ]+ +([0-9a-f]+)")
    message(FATAL_ERROR "scan no imprime la compilacion:\n${out}")
endif()
set(build "${CMAKE_MATCH_1}")
string(LENGTH "${build}" build_length)
if(NOT build_length EQUAL 16)
    message(FATAL_ERROR "identificador de compilacion inesperado: '${build}'")
endif()
if(NOT out MATCHES "anomal[^ ]+ +0\n")
    message(FATAL_ERROR "se esperaban cero anomalias:\n${out}")
endif()
if(NOT EXISTS "${LOCAL}/${build}/title.ltdb")
    message(FATAL_ERROR "scan no ha escrito ${LOCAL}/${build}/title.ltdb")
endif()
file(READ "${LOCAL}/current.txt" current)
string(STRIP "${current}" current)
if(NOT current STREQUAL build)
    message(FATAL_ERROR "current.txt dice '${current}' y la compilacion es '${build}'")
endif()

run_lt(0 out info)
if(NOT out MATCHES "entrada +\\+0x([0-9a-f]+)")
    message(FATAL_ERROR "info no imprime la entrada:\n${out}")
endif()
set(entry "${CMAKE_MATCH_1}")

# Dirección sin nombre: recibe el genérico. Relativa y absoluta dan lo mismo.
run_lt(0 out sym "0x${entry}")
expect_contains("${out}" "fn_${entry}" "sym de una direccion sin nombre")
run_lt(0 out sym "fn_${entry}")
expect_contains("${out}" "+0x${entry}" "sym del nombre generico")
run_lt(1 out sym NoExiste)
expect_contains("${out}" "nombre desconocido" "sym de un nombre que no existe")
run_lt(1 out sym 0xFFFFFFFFFFFF)
expect_contains("${out}" "fuera de la imagen" "sym de una direccion ajena")

# Poner nombre.
file(WRITE "${WORK}/lista.txt" "# lista de prueba\n${entry}\tEntry\tmedido\tpunto de entrada\n")
run_lt(0 out names import "${WORK}/lista.txt")
expect_contains("${out}" "nombres nuevos: 1" "names import")
if(NOT EXISTS "${LOCAL}/${build}/names.tsv")
    message(FATAL_ERROR "names import no ha escrito names.tsv")
endif()
run_lt(0 out sym Entry)
expect_contains("${out}" "+0x${entry}" "sym por nombre")
expect_contains("${out}" "medido" "sym por nombre")
run_lt(0 out sym "0x${entry}")
expect_contains("${out}" "Entry" "sym de una direccion con nombre")
run_lt(0 out names list)
expect_contains("${out}" "Entry" "names list")
expect_contains("${out}" "punto de entrada" "names list")
run_lt(0 out names check)
expect_contains("${out}" "no v" "names check")
run_lt(0 out info)
expect_contains("${out}" "medido 1" "info con nombres")

# Repetir la importación no cambia nada; cambiar el nombre exige --replace.
run_lt(0 out names import "${WORK}/lista.txt")
expect_contains("${out}" "sin cambios: 1" "names import repetido")
file(WRITE "${WORK}/renombrar.txt" "${entry}\tEntryPoint\tleido\n")
run_lt(1 out names import "${WORK}/renombrar.txt")
expect_contains("${out}" "Entry" "names import sin --replace")
run_lt(0 out names import "${WORK}/renombrar.txt" --replace)
run_lt(0 out sym EntryPoint)
run_lt(1 out sym Entry)

# Una lista con líneas malas: se rechazan con su número de línea y el resto se guarda.
file(WRITE "${WORK}/mala.txt" "1\tEnCabecera\nzz\tSinDireccion\n")
run_lt(1 out names import "${WORK}/mala.txt")
expect_contains("${out}" "2:" "names import con errores")
run_lt(2 out names)
run_lt(2 out names bogus)
run_lt(2 out names import)

# Volver a escanear conserva los nombres y los comprueba.
run_lt(0 out scan "${LT}")
expect_contains("${out}" "nombres comprobados: 1" "scan con nombres")

# Elegir compilación a mano.
string(SUBSTRING "${build}" 0 6 prefix)
run_lt(0 out --build "${prefix}" info)
run_lt(1 out --build "zzzz" info)

# Si el código deja de ser el que era cuando se nombró, la comprobación lo dice.
file(READ "${LOCAL}/${build}/names.tsv" names)
string(REGEX REPLACE "\t[0-9a-f]+\t\n" "\t00000000000000000000000000000000\t\n" tampered "${names}")
if(tampered STREQUAL names)
    message(FATAL_ERROR "no se ha podido alterar la huella de names.tsv:\n${names}")
endif()
file(WRITE "${LOCAL}/${build}/names.tsv" "${tampered}")
run_lt(1 out names check)
expect_contains("${out}" "ha cambiado" "names check con huella alterada")

# Un fichero de nombres ilegible se rechaza entero en vez de usarse a medias.
file(WRITE "${LOCAL}/${build}/names.tsv" "esto no son cinco columnas\n")
run_lt(1 out info)
expect_contains("${out}" "names.tsv" "names.tsv ilegible")

message(STATUS "lt_cli: OK")
