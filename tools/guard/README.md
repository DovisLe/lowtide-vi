# Guardián del repositorio

Comprobación previa al commit que hace cumplir `NOTICE.md`: en el repositorio solo
entra mecanismo, nunca datos que dependan de una copia del juego ni de una máquina.

## Qué bloquea

| Regla | Qué rechaza |
|---|---|
| R1 dirección | Un literal hexadecimal dentro del rango de imagen por defecto de un ejecutable de Windows de 64 bits: el prefijo, `14` y exactamente siete cifras más. Se ignoran los ceros a la izquierda y los separadores de cifras. |
| R2 tabla | Un fichero con seis o más literales con prefijo distintos, de cinco a ocho cifras significativas. No cuentan las constantes genéricas: máscaras de `F` y `0`, bits sueltos o contiguos, un mismo byte repetido, números mágicos de formatos de ejecutable y valores de relleno conocidos. |
| R3 gancho | Una línea que empieza por una dirección hexadecimal (de 5 a 16 cifras) seguida de bytes hexadecimales. |
| R4 volcado | Dieciséis o más pares hexadecimales seguidos: sueltos, pegados, con comas, con prefijo o como escapes de cadena. La cuenta continúa de una línea a la siguiente. |
| R5 ruta | Una letra de unidad seguida de dos puntos y barra (normal o invertida), y cualquier ruta con un directorio `Users`. |
| R6 binario | Extensiones de binario, archivo comprimido o base de datos (`exe`, `dll`, `pdb`, `bin`, `rpf`, `zip`...; la lista completa está en `guard.sh`) y cualquier fichero con un byte NUL. |
| R7 tamaño | Ficheros de más de 512 KiB. |
| R8 nombre | `title.ltdb` y `names.tsv` en cualquier directorio, todo lo que cuelgue de un directorio llamado `local` y los nombres con caracteres de control. |

Cada aviso tiene la forma `ruta:línea: [regla] motivo`.

## Cómo permitir una línea

Una línea que contenga el marcador seguido de un motivo queda exenta de las reglas 2
a 5:

```cpp
static const std::uint8_t prologue[] = {...};  // lt-guard: allow bytes escritos para la prueba
```

El motivo es obligatorio (tres caracteres o más). Las reglas 1, 6, 7 y 8 no admiten
excepciones. La exención vale solo para esa línea: una tabla de varias filas lleva el
marcador en cada una.

## Cómo se usa

Activar el gancho, una vez por copia del repositorio:

```sh
git config core.hooksPath tools/guard/hooks
```

A partir de ahí `git commit` revisa el contenido preparado (el del índice, no el de
la copia de trabajo). También se puede lanzar a mano desde cualquier directorio del
repositorio:

```sh
sh tools/guard/guard.sh              # lo preparado para el commit
sh tools/guard/guard.sh --all        # todo lo versionado y lo no ignorado
sh tools/guard/guard.sh a.cpp b.md   # ficheros concretos
```

Termina con 0 si no hay nada, 1 si hay algo prohibido y 2 ante un error propio, que
también impide el commit.

Pruebas, en un repositorio desechable dentro del directorio temporal:

```sh
sh tools/guard/test.sh
```

## Límites

- Necesita el `sh` y el `awk` (gawk) que trae Git para Windows.
- Es una red contra descuidos, no contra quien quiera saltársela: `git commit
  --no-verify` no la ejecuta.
- Fuera de Windows, `hooks/pre-commit` necesita el permiso de ejecución.
