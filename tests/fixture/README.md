# Título de prueba

`lt_fixture_title` es un ejecutable propio de Windows x64 que imita los rasgos
estructurales de un ejecutable grande, para probar el analizador, la base de funciones,
el gestor de ganchos y el cargador sin ningún juego. Es un sujeto de pruebas: otras
piezas lo examinan y, más adelante, lo cargan y lo parchean. Todo su contenido está
escrito aquí; no contiene bytes ni datos de ningún otro programa.

## Compilar y probar

Este directorio se compila solo o desde el proyecto raíz con `add_subdirectory`.
Necesita MSVC para x64 con su ensamblador (`ml64`).

```powershell
cmake -S tests/fixture -B build-wf/fixture
```

```powershell
cmake --build build-wf/fixture --config Release
```

```powershell
ctest --test-dir build-wf/fixture -C Release --output-on-failure
```

La prueba `lt_fixture_title_selfcheck` ejecuta el propio título. Imprime una línea por
comprobación (`ok` o `FAIL` con el motivo), termina con `FIXTURE OK` y devuelve 0; con
cualquier fallo devuelve 1. Pasa en Debug y en Release.

## Objetivos

| Objetivo | Qué es |
|---|---|
| `lt_fixture_title` | El título de prueba. Se ejecuta como autocomprobación. |
| `lt_fixture_module` | Los mismos marcadores como biblioteca cargable, para las pruebas que necesitan el código del título dentro de su propio proceso (el gestor de ganchos). |
| `lt_fixture_title_noload` | El mismo título más dos importaciones de `lt_absent_console.dll`, una biblioteca que no existe. Windows no puede arrancarlo; sirve para probar un cargador frente a importaciones sin resolver. No está registrado como prueba. |

La biblioteca de importación de la variante `noload` se genera con el bibliotecario de
MSVC a partir de `fixture_absent.def`. Si CMake no encuentra `lib.exe`, la variante se
omite con un aviso y el resto se compila igual.

## Decisiones de compilación

- **Biblioteca de C estática.** El ejecutable es autocontenido, solo importa de
  bibliotecas del sistema y lleva dentro miles de funciones de la biblioteca de C con
  sus datos de desenrollado, como un ejecutable grande.
- **Sin enlace incremental** (`/INCREMENTAL:NO`). Así cada exportación apunta al primer
  byte de su función y no a un salto intermedio, también en Debug.
- **Sin plegado de funciones idénticas** (`/OPT:NOICF`) y sin optimización entre
  unidades. Cada marcador conserva su propio cuerpo y su propia dirección en Release.
  Además todos están exportados, lo que impide que el enlazador los descarte, y los
  llama la autocomprobación desde otra unidad de compilación.
- **`/EHs` sin la `c`.** Los marcadores tienen enlace C para exportarse con su nombre
  tal cual, y algunos lanzan excepciones; con `/EHsc` el compilador daría por hecho que
  no.

## Exportaciones

Cada marcador es una función `noinline` exportada por nombre. Los nombres salen de
`fixture_exports.def`; la autocomprobación falla si la tabla de exportaciones de la
imagen no coincide exactamente con esta lista.

### Direccionamiento relativo a rip

| Nombre | Qué demuestra |
|---|---|
| `fx_riprel_global` | Función de C++ cuyo inicio lee y escribe `fx_riprel_cell` con operandos relativos a rip. En Release es la primera instrucción; en Debug el compilador le antepone un `push` de dos bytes, de modo que la instrucción relativa empieza igualmente dentro de los cinco primeros bytes. |
| `fx_asm_riprel` | Lo mismo en ensamblador: la primera instrucción es relativa a rip en cualquier configuración. Devuelve `fx_riprel_cell` más su argumento. |
| `fx_riprel_cell` (dato) | Variable global de 64 bits a la que apuntan las dos anteriores. |

### Excepciones de C++

| Nombre | Qué demuestra |
|---|---|
| `fx_cxx_throw` | Lanza una excepción de C++ con el código recibido. |
| `fx_cxx_middle` | Marco intermedio con un objeto local cuyo destructor cuenta los desenrollados; llama a `fx_cxx_throw` si el código no es cero. |
| `fx_cxx_catch` | Llama a `fx_cxx_middle` dentro de un `try` y captura la excepción, que cruza el marco intermedio. |

### Excepciones estructuradas

| Nombre | Qué demuestra |
|---|---|
| `fx_seh_fault` | Provoca el fallo: lectura por puntero nulo o `RaiseException` con un código propio, según el modo. |
| `fx_seh_filter` | Función de filtro: anota el código visto y decide si se maneja. |
| `fx_seh_guard` | Manejador `__try`/`__except` que rodea a `fx_seh_fault`. |

### Almacenamiento por hilo e hilos

| Nombre | Qué demuestra |
|---|---|
| `fx_tls_touch` | Lee y escribe dos variables `thread_local`: una inicializada a cero y otra con valor inicial en la plantilla. Contiene el acceso implícito que genera el compilador (lectura de `gs:[58h]` e índice del módulo). |
| `fx_tls_cell` | Devuelve la dirección de la variable a cero en el hilo que llama. |
| `fx_tls_owner_id` | Lee una `thread_local` con constructor y destructor, construida al nacer cada hilo. |
| `fx_tls_callback` | Función de aviso TLS registrada en la sección `.CRT$XLF` de la biblioteca de C. Cuenta altas y bajas de proceso e hilo y comprueba que el bloque del hilo nace como copia de la plantilla. |
| `fx_tls_stat` | Devuelve los contadores de la función de aviso y de los objetos por hilo. |
| `fx_thread_body` | Cuerpo común de los hilos de prueba: comprueba la plantilla y ejercita las variables por hilo. |
| `fx_thread_native` | Crea hilos con `CreateThread`, los suelta a la vez y espera a que terminen. |
| `fx_thread_std` | Lo mismo con `std::thread`. |

El ejecutable tiene directorio TLS con plantilla no vacía (contiene el valor inicial y
la marca de texto `lt-fixture-tls`) y lista de funciones de aviso.

### Despacho virtual y tabla de punteros

| Nombre | Qué demuestra |
|---|---|
| `fx_virtual_make` | Devuelve, como puntero a la interfaz, una de dos implementaciones de una clase con funciones virtuales. |
| `fx_virtual_call` | Llama a dos funciones virtuales a través del puntero a la interfaz. |
| `fx_op_add`, `fx_op_sub`, `fx_op_xor`, `fx_op_rol` | Destinos de la tabla de punteros a función. |
| `fx_table_call` | Llamada indirecta a través de `fx_op_table`. |
| `fx_op_table` (dato) | Tabla modificable de cuatro punteros a función; es el objetivo natural de un intercambio de puntero. |

### Tabla de saltos

| Nombre | Qué demuestra |
|---|---|
| `fx_switch_dense` | `switch` de dieciséis casos consecutivos con cuerpos distintos, que se compila a una tabla de saltos con salto indirecto por registro. |

### Ensamblador (`fixture_asm.asm`)

| Nombre | Qué demuestra |
|---|---|
| `fx_asm_frame` | Función con marco y directivas de desenrollado completas (registros guardados, reserva de pila y registro de marco). Llama a la función que recibe; una excepción lanzada desde ella cruza el marco. |
| `fx_asm_leaf` | Función hoja sin datos de desenrollado. |
| `fx_asm_tls_base` | Lee el puntero a los bloques por hilo con `mov rax, gs:[58h]`, como el acceso TLS implícito. |
| `fx_asm_ret` | Un único `ret`. |
| `fx_asm_backedge` | Bucle cuyo salto hacia atrás cae dentro de los cinco primeros bytes de la función: un inicio que un gancho debe rechazar. |
| `fx_asm_call_target` | Salta a la función que recibe sin dejar marco propio. |
| `fx_asm_call_first` | Su segunda instrucción es una llamada relativa: con un gancho puesto, la dirección de retorno de esa llamada queda dentro del trampolín. |
| `fx_asm_short_branch` | Salto condicional corto dentro de los cinco primeros bytes con destino fuera de ellos: al mover el inicio hay que ensancharlo. |
| `fx_asm_scan_clwb` | Objetivo de búsqueda con la instrucción `clwb`. **Nunca se llama.** |
| `fx_asm_scan_clzero` | Objetivo de búsqueda con la instrucción `clzero`. **Nunca se llama.** |
| `fx_asm_zero_lines` | Bucle que pone memoria a cero con `clzero`; el salto del bucle vuelve justo a esa instrucción. Función hoja. **Nunca se llama.** |
| `fx_asm_insert_field` | Copia un campo de bits con `insertq` dentro de una función con marco. **Nunca se llama.** |

Las cuatro últimas existen para que un analizador las encuentre y un cargador las
reescriba: la autocomprobación no las ejecuta, porque no todos los procesadores tienen
esas instrucciones. Las dos primeras solo las lee; las otras dos tienen la forma en
que esas instrucciones aparecen en un programa real, y quien las reescriba sí puede
ejecutarlas después.

### Solo en `lt_fixture_title_noload`

| Nombre | Qué demuestra |
|---|---|
| `fx_absent_probe` | Llama a `fx_absent_query` y `fx_absent_notify`, importadas de `lt_absent_console.dll`. Existe para que el enlazador conserve esas importaciones. |

## Qué comprueba la autocomprobación

Además de ejecutar cada marcador y comparar su resultado, examina la imagen ya cargada
para confirmar que la forma del código es la prometida:

- la tabla de exportaciones contiene exactamente los nombres de arriba, cada uno apunta
  a su símbolo y no hay dos con la misma dirección;
- el operando relativo a rip de `fx_riprel_global` y `fx_asm_riprel` apunta a
  `fx_riprel_cell`;
- el directorio TLS tiene plantilla, índice y lista de avisos, y el bloque del hilo
  contiene las variables por hilo;
- los hilos reciben bloques distintos entre sí y del hilo principal;
- `fx_switch_dense` contiene un salto indirecto por registro;
- `fx_asm_frame` tiene entrada de desenrollado y deja pasar una excepción de C++;
  `fx_asm_leaf` y `fx_asm_ret` no tienen ninguna;
- los objetivos de búsqueda contienen la codificación de `clwb` y `clzero`.
