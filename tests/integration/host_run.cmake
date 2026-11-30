# El anfitrión ejecutando el título de prueba: lo carga, le da el control y el título
# pasa su propia autocomprobación dentro del proceso del anfitrión.
#
# Una de sus comprobaciones tiene que fallar, y solo esa, porque mira algo que el
# cargador cambia a propósito: scan.clwb busca una instrucción que el pase de
# instrucciones ha anulado.
#
# Uso: cmake -DHOST=<lowtide> -DTITLE=<título de prueba> -DWORK=<carpeta> -P host_run.cmake

foreach(required HOST TITLE WORK)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "falta -D${required}=...")
    endif()
endforeach()

execute_process(
    COMMAND "${HOST}" run "${TITLE}" --local "${WORK}" --seconds 60
    RESULT_VARIABLE code
    OUTPUT_VARIABLE output
    ERROR_VARIABLE errors)

function(expect text)
    string(FIND "${output}" "${text}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "no aparece '${text}' en la salida:\n${output}\n${errors}")
    endif()
endfunction()

expect("arranca en")
expect("FAIL scan.clwb")
expect("FIXTURE FAILED (1)")
expect("FIN: el juego ha pedido terminar (ExitProcess)")

string(REGEX MATCHALL "\nok +[a-z_.]+" passed "${output}")
list(LENGTH passed passed_count)
if(passed_count LESS 30)
    message(FATAL_ERROR "solo pasan ${passed_count} comprobaciones del título:\n${output}")
endif()
if(NOT code EQUAL 1)
    message(FATAL_ERROR "el anfitrión ha salido con ${code}; se esperaba el 1 del título\n${output}\n${errors}")
endif()
message(STATUS "el título de prueba se ejecuta dentro del anfitrión: ${passed_count} comprobaciones pasan")
