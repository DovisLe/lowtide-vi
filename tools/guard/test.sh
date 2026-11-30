#!/bin/sh
# Pruebas del guardián: intentos de commit reales en un repositorio desechable.
# Imprime una línea por caso y termina con un código distinto de cero si alguno falla.
#
# Los datos prohibidos se fabrican aquí por piezas: escritos tal cual, el propio
# guardián rechazaría este fichero.

LC_ALL=C
export LC_ALL

case $0 in
    */*) here=${0%/*} ;;
    *) here=. ;;
esac
here=$(cd "$here" && pwd) || exit 2
guard=$here/guard.sh

# Si esto se lanza desde un gancho, git deja variables que apuntan al repositorio real.
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_PREFIX GIT_OBJECT_DIRECTORY

work=$(mktemp -d) || exit 2
trap 'cd /; rm -rf "$work"' EXIT
trap 'exit 2' HUP INT TERM

# Configuración global vacía solo para estos procesos: el resultado no depende de la
# del usuario, y la del usuario no se toca.
: > "$work/gitconfig"
GIT_CONFIG_GLOBAL=$work/gitconfig
GIT_AUTHOR_NAME='lt-guard test'
GIT_AUTHOR_EMAIL='lt-guard@example.invalid'
GIT_COMMITTER_NAME=$GIT_AUTHOR_NAME
GIT_COMMITTER_EMAIL=$GIT_AUTHOR_EMAIL
export GIT_CONFIG_GLOBAL GIT_AUTHOR_NAME GIT_AUTHOR_EMAIL GIT_COMMITTER_NAME GIT_COMMITTER_EMAIL

repo=$work/repo
git init -q -b main "$repo" || exit 2
: > "$repo/.git/lt-guard-test"
cd "$repo" || exit 2
# A partir de aquí todo git actúa sobre el directorio actual: se comprueba que es el
# repositorio desechable antes de configurar nada.
if [ "$(git rev-parse --git-dir)" != ".git" ] || [ ! -f .git/lt-guard-test ]; then
    echo "test.sh: el directorio actual no es el repositorio de pruebas" >&2
    exit 2
fi
git config core.hooksPath "$here/hooks"
git config core.autocrlf false
git config commit.gpgsign false

pass=0
fail=0

ok() {
    pass=$((pass + 1))
    printf 'ok     %s\n' "$1"
}

ko() {
    fail=$((fail + 1))
    printf 'FALLO  %s\n' "$1"
    if [ -n "${2-}" ]; then
        printf '%s\n' "$2" | sed 's/^/         | /'
    fi
}

head_id() {
    git rev-parse -q --verify HEAD 2>/dev/null || echo none
}

reset_repo() {
    if git rev-parse -q --verify HEAD >/dev/null 2>&1; then
        git reset -q --hard HEAD
    else
        git rm -rfq --cached . >/dev/null 2>&1
    fi
    git clean -qfdx
}

# Escribe la entrada estándar en un fichero, creando sus directorios.
put() {
    case $1 in
        */*) mkdir -p "${1%/*}" ;;
    esac
    cat > "$1"
}

stage() {
    git add -f -A . || echo "test.sh: git add ha fallado" >&2
}

# expect_commit DESCRIPCIÓN: lo preparado tiene que entrar.
expect_commit() {
    before=$(head_id)
    out=$(git commit -q -m "$1" 2>&1)
    rc=$?
    after=$(head_id)
    if [ "$rc" -eq 0 ] && [ "$before" != "$after" ]; then
        ok "$1"
    else
        ko "$1" "$out"
    fi
    reset_repo
}

# expect_block DESCRIPCIÓN REGLA [TEXTO]: el commit no entra, y es por esa regla.
expect_block() {
    before=$(head_id)
    out=$(git commit -q -m "$1" 2>&1)
    rc=$?
    after=$(head_id)
    good=1
    [ "$rc" -ne 0 ] || good=0
    [ "$before" = "$after" ] || good=0
    case $out in
        *"[$2 "*) ;;
        *) good=0 ;;
    esac
    if [ -n "${3-}" ]; then
        case $out in
            *"$3"*) ;;
            *) good=0 ;;
        esac
    fi
    if [ "$good" -eq 1 ]; then
        ok "$1"
    else
        ko "$1" "(código $rc) $out"
    fi
    reset_repo
}

# expect_rc DESCRIPCIÓN CÓDIGO ORDEN...: para los modos que no pasan por git commit.
expect_rc() {
    desc=$1
    want=$2
    shift 2
    out=$("$@" 2>&1)
    rc=$?
    if [ "$rc" -eq "$want" ]; then
        ok "$desc"
    else
        ko "$desc" "(código $rc, se esperaba $want) $out"
    fi
}

# --- Fábrica de datos -------------------------------------------------------------

bs='\'
marker='lt-guard: allow'

# Literal hexadecimal con prefijo a partir de sus cifras.
lit() {
    printf '0%s%s' x "$1"
}

# bytes CANTIDAD FORMATO: valores distintos, el primero con letra hexadecimal.
bytes() {
    i=0
    while [ "$i" -lt "$1" ]; do
        # shellcheck disable=SC2059
        printf "$2" $((74 + i * 11))
        i=$((i + 1))
    done
}

image_addr=$(lit 14 && printf '%s' 0012340)
drive_path=$(printf '%s:%sproyecto%sdatos' D / /)
drive_path_bs=$(printf '%s:%sproyecto%sdatos' D "$bs" "$bs")
users_path=$(printf '%sUsers%salguien%snotas.txt' / / /)

# Seis literales distintos de siete cifras; $1 se añade al final de cada línea.
address_table() {
    for d in 1 2 3 4 5 6; do
        printf 'const unsigned k%s = %s; %s\n' "$d" "$(lit "4a1b${d}c7")" "${1-}"
    done
}

# --- Antes del primer commit ------------------------------------------------------

printf 'ruta = "%s"\n' "$drive_path" | put inicial.txt
stage
expect_block "sin commits previos: una ruta local bloquea el primer commit" R5

put src/limpio.cpp <<EOF
// Fichero normal: nada de esto debe molestar al guardian.
#include <cstdint>
// Ver https://example.org/docs/a/b y la hora 12:30.
namespace lt {
constexpr std::uint32_t mask = $(lit FFFFFFFF);
constexpr std::uint32_t page = $(lit 1000);
constexpr std::uint32_t top_bit = $(lit 80000000);
constexpr std::uint32_t seed = $(lit 9e3779b9);
constexpr int primes[] = {11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61, 67, 71, 73, 79};
// {550e8400-e29b-41d4-a716-446655440000} es un identificador, no un volcado.
// 12345 10 20 30 son numeros decimales.
// Added de fe: una frase que empieza por letras hexadecimales.
int f(int a) { return a ? a : -a; }
}  // namespace lt
EOF
printf 'target_compile_options(x PRIVATE $<1:/W4>)\n' | put CMakeLists.txt
stage
expect_commit "fichero fuente limpio: entra"

if [ "$(head_id)" = none ]; then
    # Sin un commit de base los casos siguientes no podrían limpiar entre sí.
    git commit -q --allow-empty --no-verify -m base
fi

# --- Regla 1: direcciones dentro del rango de imagen --------------------------------

printf 'void* p = (void*)%s;\n' "$image_addr" | put a.cpp
stage
expect_block "regla 1: literal en el rango de imagen" R1 "a.cpp:1:"

printf 'p = 0X14%s\n' "00ABCDE" | put a.txt
stage
expect_block "regla 1: prefijo y cifras en mayúsculas" R1

printf 'p = %s%s;\n' "$(lit 0000000)" "1400abcde" | put a.txt
stage
expect_block "regla 1: con ceros a la izquierda" R1

printf "auto p = %s'4000'1000;\n" "$(lit 1)" | put a.cpp
stage
expect_block "regla 1: con separadores de cifras" R1

printf 'p = %s; // %s direccion de prueba\n' "$image_addr" "$marker" | put a.cpp
stage
expect_block "regla 1: el marcador no la exime" R1

{
    printf 'a = %s;\n' "$(lit 14123456)"
    printf 'b = %s;\n' "$(lit 1412345678)"
    printf 'c = %s;\n' "$(lit 150012340)"
    printf 'd = %s;\n' "$(lit 14)"
} | put a.txt
stage
expect_commit "regla 1: con seis u ocho cifras más no es el rango de imagen"

# --- Regla 2: tablas de direcciones ------------------------------------------------

address_table | put tabla.h
stage
expect_block "regla 2: seis literales distintos de 5 a 8 cifras" R2 "tabla.h:6:"

address_table | sed 5q | put tabla.h
address_table | sed 3q >> tabla.h
stage
expect_commit "regla 2: cinco distintos, aunque se repitan, entran"

for v in FFFFFFFF 80000000 7FFFFFFF FFFFF000 00FF00FF 7F454C46 FEEDFACE CCCCCCCC 00100000; do # lt-guard: allow constantes genéricas de prueba
    printf 'x = %s;\n' "$(lit "$v")"
done | put genericas.h
stage
expect_commit "regla 2: máscaras, bits sueltos y números mágicos no cuentan"

address_table "// $marker valores inventados para la prueba" | put tabla.h
stage
expect_commit "regla 2: las líneas con marcador no cuentan"

address_table "// $marker" | put tabla.h
stage
expect_block "regla 2: un marcador sin motivo no exime" R2

# --- Regla 3: líneas de gancho ------------------------------------------------------

printf '%s%s %s %s %s %s\n' 1a2b 3c4d 48 89 5c 24 | put ganchos.txt
stage
expect_block "regla 3: dirección seguida de bytes" R3 "ganchos.txt:1:"

printf '%s: %s %s\n' "$(lit 1a2b3c)" 90 90 | put ganchos.txt
stage
expect_block "regla 3: con prefijo y dos puntos" R3

printf '%s%s %s %s %s %s ; %s formato de ejemplo inventado\n' 1a2b 3c4d 48 89 5c 24 "$marker" | put ganchos.txt
stage
expect_commit "regla 3: con marcador entra"

# --- Regla 4: volcados de bytes ----------------------------------------------------

{ bytes 16 '%02x '; echo; } | put volcado.txt
stage
expect_block "regla 4: dieciséis pares separados por espacios" R4 "volcado.txt:1:"

{
    echo 'static const unsigned char code[] = {'
    printf '    '; bytes 8 "$(lit '%02x, ')"; echo
    printf '    '; bytes 8 "$(lit '%02x, ')"; echo
    echo '};'
} | put volcado.cpp
stage
expect_block "regla 4: tabla de ocho bytes por fila en dos filas" R4 "volcado.cpp:3:"

{ printf 'huella = '; bytes 16 '%02x'; echo; } | put volcado.txt
stage
expect_block "regla 4: treinta y dos cifras seguidas sin separadores" R4

{ printf 'const char* s = "'; bytes 16 "${bs}${bs}x%02x"; echo '";'; } | put volcado.cpp
stage
expect_block "regla 4: bytes escritos como escapes de cadena" R4

{ bytes 15 '%02x '; echo; } | put volcado.txt
stage
expect_commit "regla 4: quince pares entran"

{ bytes 16 '%02x '; printf '# %s bytes inventados para la prueba\n' "$marker"; } | put volcado.txt
stage
expect_commit "regla 4: con marcador entra"

{
    i=0
    while [ "$i" -lt 16 ]; do
        printf '%d, ' $((1000 + i * 37))
        i=$((i + 1))
    done
    echo
} | put decimales.txt
stage
expect_commit "regla 4: una tabla de números decimales entra"

# --- Regla 5: rutas locales ----------------------------------------------------------

printf 'set(ROOT "%s")\n' "$drive_path" | put rutas.cmake
stage
expect_block "regla 5: letra de unidad con barra" R5 "rutas.cmake:1:"

printf 'const char* root = "%s";\n' "$drive_path_bs" | put rutas.cpp
stage
expect_block "regla 5: letra de unidad con barra invertida" R5

printf 'ver %s\n' "$users_path" | put rutas.md
stage
expect_block "regla 5: directorio Users" R5

printf 'ejemplo: %s (%s ruta de ejemplo en la documentación)\n' "$drive_path" "$marker" | put rutas.md
stage
expect_commit "regla 5: con marcador entra"

printf 'ejemplo: %s (%s)\n' "$drive_path" "$marker" | put rutas.md
stage
expect_block "regla 5: un marcador sin motivo no exime" R5

# --- Regla 6: binarios ---------------------------------------------------------------

exts="exe dll sys pdb obj lib bin rpf ttpf ltdb db sqlite dat dmp 7z zip"
count=0
for e in $exts; do
    echo texto | put "bin/fichero.$e"
    count=$((count + 1))
done
stage
before=$(head_id)
out=$(git commit -q -m extensiones 2>&1)
rc=$?
hits=$(printf '%s\n' "$out" | grep -c 'R6 binario')
if [ "$rc" -ne 0 ] && [ "$before" = "$(head_id)" ] && [ "$hits" -eq "$count" ]; then
    ok "regla 6: las $count extensiones prohibidas, cada una señalada"
else
    ko "regla 6: las $count extensiones prohibidas, cada una señalada" "(código $rc, $hits avisos) $out"
fi
reset_repo

echo texto | put Herramienta.EXE
stage
expect_block "regla 6: la extensión no distingue mayúsculas" R6 "Herramienta.EXE"

printf 'texto\000con un byte nulo\n' | put datos.txt
stage
expect_block "regla 6: byte NUL en un fichero de texto" R6 "datos.txt:1:"

printf '// %s es de prueba\nlinea\000rota\n' "$marker" | put datos.txt
stage
expect_block "regla 6: el marcador no exime un byte NUL" R6 "datos.txt:2:"

# --- Regla 7: tamaño -----------------------------------------------------------------

awk 'BEGIN { for (i = 0; i < 8192; i++) printf "%-62s.\n", "relleno" }' | put grande.txt
size=$(wc -c < grande.txt | tr -d ' ')
if [ "$size" -ne 524288 ]; then
    ko "regla 7: preparación del fichero de 512 KiB" "ocupa $size bytes"
fi
stage
expect_commit "regla 7: exactamente 512 KiB entra"

awk 'BEGIN { for (i = 0; i < 8192; i++) printf "%-62s.\n", "relleno" }' | put grande.txt
printf 'x' >> grande.txt
stage
expect_block "regla 7: un byte más de 512 KiB" R7 "grande.txt"

awk -v m="$marker" 'BEGIN { for (i = 0; i < 9000; i++) printf "%-40s %s es de prueba\n", "relleno", m }' | put grande.txt
stage
expect_block "regla 7: el marcador no exime el tamaño" R7

# --- Regla 8: nombres reservados ------------------------------------------------------

echo texto | put title.ltdb
stage
expect_block "regla 8: title.ltdb" R8

echo texto | put names.tsv
stage
expect_block "regla 8: names.tsv en la raíz" R8

printf '# %s es de prueba\n' "$marker" | put datos/juego/names.tsv
stage
expect_block "regla 8: names.tsv en un subdirectorio, con marcador" R8 "datos/juego/names.tsv"

echo texto | put local/notas.txt
stage
expect_block "regla 8: directorio local en la raíz" R8

echo texto | put src/local/notas.txt
stage
expect_block "regla 8: directorio local anidado" R8

echo texto | put localizacion/local.txt
stage
expect_commit "regla 8: local como parte de otro nombre entra"

# --- Nombres con espacios -------------------------------------------------------------

printf 'ruta = %s\n' "$drive_path" | put "dir con espacios/fichero malo.txt"
stage
expect_block "espacios: se revisa y se nombra el fichero" R5 "dir con espacios/fichero malo.txt:1:"

echo texto | put "dir con espacios/fichero bueno.txt"
stage
expect_commit "espacios: un fichero limpio entra"

# --- Se mira lo preparado, no la copia de trabajo ------------------------------------

printf 'ruta = %s\n' "$drive_path" | put indice.txt
stage
echo "ruta = corregida" > indice.txt
expect_block "índice: lo preparado es malo aunque la copia de trabajo esté corregida" R5 "indice.txt:1:"

echo "ruta = limpia" | put indice.txt
stage
printf 'ruta = %s\n' "$drive_path" > indice.txt
expect_commit "índice: lo preparado es limpio aunque la copia de trabajo no lo esté"

git rm -q src/limpio.cpp
expect_commit "borrar un fichero entra"

# --- Otros modos -----------------------------------------------------------------------

expect_rc "--all: árbol limpio" 0 sh "$guard" --all

printf 'ruta = %s\n' "$drive_path" | put "sin versionar.txt"
expect_rc "--all: ve un fichero sin versionar" 1 sh "$guard" --all
expect_rc "ficheros: uno malo con espacios en el nombre" 1 sh "$guard" "sin versionar.txt"
expect_rc "ficheros: uno limpio" 0 sh "$guard" CMakeLists.txt
expect_rc "ficheros: uno que no existe" 1 sh "$guard" no-existe.txt
reset_repo

{ bytes 16 '%02x '; printf '\r\n'; } | put crlf.txt
expect_rc "ficheros: finales de línea CRLF" 1 sh "$guard" crlf.txt
reset_repo

printf 'ruta = %s\n' "$drive_path" | put sub/malo.txt
stage
expect_rc "--staged desde un subdirectorio" 1 sh -c 'cd sub && exec sh "$1" --staged' sh "$guard"
reset_repo

# Solo lectura: el modo de ficheros no llama a git.
expect_rc "los ficheros del propio guardián pasan" 0 \
    sh -c 'cd "$1" && exec sh ./guard.sh guard.sh test.sh README.md hooks/pre-commit .gitattributes' sh "$here"

echo "---"
echo "$pass casos correctos, $fail fallidos"
[ "$fail" -eq 0 ]
