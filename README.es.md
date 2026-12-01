# Lowtide VI

Proyecto propio en C++ para ejecutar en Windows un juego de consola x64, centrado en
sustituir su parte gráfica por código escrito para Direct3D 12 de PC. No es un fork de
ningún proyecto. Está en desarrollo, lleno de fallos, y no promete nada.

[English version](README.md), que lleva el estado al día, lo que hace falta para
ejecutarlo y los créditos.

Estado: carga el juego, contesta lo que pide a la consola, le da un dispositivo gráfico
propio y ejecuta sus dibujos en la tarjeta con Direct3D 12. Se ven **las primeras
pantallas de menú** y nada más: falta el texto dinámico, los muestreadores son
provisionales y no llega al mundo. El detalle, en `docs/DISENO.md`.

## Compilar

Hace falta CMake 3.25 o posterior, Visual Studio con el compilador de C++ para x64 y
Git para Windows (su `sh` ejecuta el guardián).

La primera vez que se configura hace falta conexión: CMake descarga Zydis, el
desensamblador, en una versión fijada. Queda en la carpeta de compilación, no en el
repositorio.

```powershell
cmake -S . -B build
```

```powershell
cmake --build build --config Release
```

## Probar

```powershell
ctest --test-dir build -C Release --output-on-failure
```

Son veinte pruebas. La del guardián tarda cerca de un minuto porque hace intentos de
commit reales en un repositorio desechable.

## Activar el guardián

Una vez por copia del repositorio. A partir de ahí, `git commit` rechaza lo que
`NOTICE.md` prohíbe:

```powershell
git config core.hooksPath tools/guard/hooks
```

## La herramienta `lt`

Trabaja sobre la carpeta `local/`, que git ignora: lo que guarda depende de la copia
del ejecutable que tenga cada uno.

```powershell
.\build\tools\lt\Release\lt.exe scan <ruta del ejecutable>
```

```powershell
.\build\tools\lt\Release\lt.exe info
```

| Orden | Qué hace |
|---|---|
| `lt scan <ejecutable>` | Analiza el ejecutable y guarda su base de funciones. |
| `lt info` | Resumen de la base: funciones, importaciones, nombres. |
| `lt sym <dirección o nombre>...` | Traduce direcciones a nombres y nombres a direcciones. |
| `lt names import <fichero>` | Incorpora una lista de nombres y sella cada uno con la huella de su función. |
| `lt names check` | Comprueba que cada nombre sigue apuntando al mismo código. |
| `lt names list` | Lista los nombres. |

La lista que se importa tiene una función por línea, separada por tabuladores:
dirección, nombre, evidencia (`leido`, `medido` o `deducido`) y una nota opcional.

## El anfitrión `lowtide`

```powershell
build\Release\lowtide.exe load <ejecutable del juego>
```

Prepara una copia del ejecutable en la carpeta local, deja que Windows la cargue,
reescribe las instrucciones que este procesador no tiene, enlaza cada importación a su
pasarela y cuenta cómo queda todo: qué va a Windows, qué a las bibliotecas del juego y
qué funciones no tienen todavía a nadie detrás. No llama al punto de entrada.

| Opción | Para qué |
|---|---|
| `--local <carpeta>` | Carpeta local (por defecto `LOWTIDE_LOCAL`, o `./local`). |
| `--verify` | Comprueba la huella de todas las funciones, no una muestra. Tarda un minuto. |
| `--denied` | Lista una por una las importaciones sin nadie detrás. |
| `--no-rewrite` | No reescribe las instrucciones de consola. |

```powershell
build\Release\lowtide.exe run <ejecutable del juego>
```

Hace lo mismo y después le da el control al juego. Cuando se para, dice por qué, dónde
y qué funciones importadas había llamado. `--seconds <n>` fija cuánto se le deja correr
(30 por defecto); `--keep-going` anota las funciones sin implementar, les devuelve cero
y sigue, para ver de una pasada qué pide el arranque. Con `--draw` pone además la tarjeta de verdad debajo del
dispositivo gráfico.

Las reglas de importación propias de un juego van en `imports.tsv`, dentro de su
carpeta local: biblioteca, símbolo (`*` para todos) y clase (`propia`, `windows`,
`juego` o `denegada`), separados por tabuladores.

## Estructura

| Ruta | Contenido |
|---|---|
| `src/core/` | Telemetría y configuración (`lt_core`) |
| `src/titledb/` | Base de funciones (`lt_titledb`) |
| `src/hook/` | Zona de código y gestor de ganchos (`lt_hook`), y `lt_hookscan` |
| `src/loader/` | Cargador (`lt_loader`): copia preparada, pase de instrucciones, reglas de importación y pasarelas; `lt_instrscan` y `lt_procmodel` |
| `src/console/` | Lo que el juego pide a la consola (`lt_console`): memoria, ficheros, lectura de disco, red sin salida y mando sin dispositivos |
| `src/graphics/` | El dispositivo gráfico que recibe el juego (`lt_graphics`) y, en `host/`, la tarjeta de verdad debajo |
| `src/port/` | El port (`lt_port`): funciones del motor del juego sustituidas por las nuestras; los datos de cada versión se leen de la carpeta local |
| `src/main.cpp`, `src/run.cpp` | El anfitrión `lowtide` |
| `LICENSE` | GPL-3.0-or-later |
| `tools/lt/` | Herramienta de la base de funciones |
| `tools/guard/` | Guardián del repositorio y sus pruebas |
| `tests/fixture/` | Título de prueba |
| `tests/integration/` | Prueba de la herramienta sobre el título de prueba |
| `docs/DISENO.md` | Diseño del proyecto, fases y estado |
| `NOTICE.md` | Lo que nunca entra en el repositorio |
| `local/` | Datos de trabajo que no se versionan (ignorada por git) |
