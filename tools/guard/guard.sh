#!/bin/sh
# Guardián del repositorio de Lowtide VI (ver NOTICE.md y README.md de este directorio).
#
#   guard.sh [--staged]        contenido preparado para el commit (lo que usa el gancho)
#   guard.sh --all [DIR]       ficheros versionados y sin versionar que git no ignora
#   guard.sh [--] FICHERO...   ficheros concretos del árbol de trabajo
#
# Salida: 0 limpio, 1 hay algo prohibido, 2 error de uso o interno.
# Ante la duda falla: un error interno también impide el commit.

# Los patrones trabajan con bytes; así el resultado no depende de la configuración regional.
LC_ALL=C
export LC_ALL

max_bytes=524288

die() {
    printf 'lt-guard: %s\n' "$*" >&2
    exit 2
}

usage() {
    cat <<'EOF'
Uso: guard.sh [--staged]
     guard.sh --all [DIR]
     guard.sh [--] FICHERO...
Sin argumentos revisa el contenido preparado para el commit.
EOF
}

mode=staged
case "${1-}" in
    "") ;;
    --staged) shift; [ $# -eq 0 ] || die "--staged no admite argumentos" ;;
    --all) mode=all; shift ;;
    -h|--help) usage; exit 0 ;;
    --) mode=files; shift ;;
    -*) usage >&2; exit 2 ;;
    *) mode=files ;;
esac

tmp=$(mktemp -d) || die "no se pudo crear el directorio temporal"
trap 'rm -rf "$tmp"' EXIT
trap 'exit 2' HUP INT TERM

manifest=$tmp/manifest
names=$tmp/names
: > "$manifest" || die "no se pudo escribir en el directorio temporal"

tab=$(printf '\t')
nl='
'

# Sitúa el proceso en la raíz del árbol de trabajo: las rutas de git son relativas a ella.
enter_repo() {
    cdup=$(git rev-parse --show-cdup 2>/dev/null) || die "esto no es un repositorio git"
    if [ -n "$cdup" ]; then
        cd "$cdup" || die "no se pudo entrar en la raíz del repositorio"
    fi
}

# Formato del manifiesto: clase, TAB, de dónde leer, TAB, nombre que se muestra.
#   F fichero legible · N nombre que git tuvo que entrecomillar · X no se pudo leer
case $mode in
staged)
    enter_repo
    # Sin -z porque sh no lee campos separados por NUL. Con quotePath=false git solo
    # entrecomilla nombres con caracteres de control, y esos se rechazan sin más.
    git -c core.quotePath=false diff --cached --name-only --no-renames \
        --diff-filter=ACMRT > "$names" || die "git diff --cached ha fallado"
    n=0
    while IFS= read -r path; do
        n=$((n + 1))
        case $path in
        '"'*)
            printf 'N\t\t%s\n' "$path" >> "$manifest"
            ;;
        *)
            # Etapa 0 explícita: un nombre como "1:x" se leería si no como etapa 1.
            # Se mira el índice y no la copia de trabajo, que puede diferir.
            if git show --no-textconv ":0:$path" > "$tmp/blob.$n" 2>/dev/null; then
                printf 'F\t%s\t%s\n' "$tmp/blob.$n" "$path" >> "$manifest"
            else
                printf 'X\tno se pudo leer el contenido preparado\t%s\n' "$path" >> "$manifest"
            fi
            ;;
        esac
    done < "$names"
    ;;
all)
    if [ $# -gt 1 ]; then
        die "--all admite como mucho un directorio"
    fi
    if [ $# -eq 1 ]; then
        cd "$1" || die "no se pudo entrar en $1"
    fi
    enter_repo
    git -c core.quotePath=false ls-files -c -o --exclude-standard > "$names" \
        || die "git ls-files ha fallado"
    while IFS= read -r path; do
        case $path in
        '"'*)
            printf 'N\t\t%s\n' "$path" >> "$manifest"
            ;;
        *)
            # Lo borrado sin preparar y los repositorios anidados no son ficheros: se saltan.
            if [ -f "$path" ]; then
                printf 'F\t./%s\t%s\n' "$path" "$path" >> "$manifest"
            fi
            ;;
        esac
    done < "$names"
    ;;
files)
    [ $# -gt 0 ] || die "falta al menos un fichero"
    for f do
        case $f in
        *"$tab"*|*"$nl"*)
            printf 'N\t\t%s\n' "$(printf '%s' "$f" | tr '\t\n' '??')" >> "$manifest"
            continue
            ;;
        esac
        name=$f
        case $f in
        *\\*) name=$(printf '%s' "$f" | tr '\\' '/') ;;
        esac
        # El prefijo ./ evita que awk tome un nombre como "-" por la entrada estándar.
        case $f in
        /*|?:*) src=$f ;;
        *) src=./$f ;;
        esac
        if [ -d "$f" ]; then
            printf 'X\tes un directorio (usa --all)\t%s\n' "$name" >> "$manifest"
        elif [ -f "$f" ]; then
            printf 'F\t%s\t%s\n' "$src" "$name" >> "$manifest"
        else
            printf 'X\tno existe o no se puede leer\t%s\n' "$name" >> "$manifest"
        fi
    done
    ;;
esac

# Un único awk revisa todos los ficheros: en Windows crear procesos es lo caro.
# El programa va entre comillas simples, así que dentro no puede haber ninguna.
guard_awk='
function report(name, nr, rule, msg) {
    bad++
    if (!(name in bad_files)) { bad_files[name] = 1; nbad_files++ }
    if (nr > 0) printf "%s:%d: [%s] %s%s\n", name, nr, rule, msg, hint
    else printf "%s: [%s] %s\n", name, rule, msg
}

# Constantes que cualquier programa usa y que no delatan una dirección.
# Recibe el literal en mayúsculas y sin ceros a la izquierda.
function generic(h,   p, b) {
    if (h ~ /^[0F]+$/) return 1
    if (h ~ /^[1248]0*$/) return 1
    if (h ~ /^[137]?F*[8CE]?0*$/) return 1
    if (h in magic) return 1
    # El mismo byte repetido: 0xCCCCCCCC, 0x01010101...
    p = substr("00000000", 1, 8 - length(h)) h
    b = substr(p, 1, 2)
    return (p == (b b b b)) ? 1 : 0
}

function add_magic(words,   n, i, list) {
    n = split(words, list, " ")
    for (i = 1; i <= n; i++) magic[list[i]] = 1
}

# Trocea un texto en palabras y anota cuántos pares hexadecimales aporta cada una
# (0 = corta la racha) y si es inequívocamente hexadecimal (prefijo o letra).
function tokenize(text,   s, n, i, t, len) {
    s = text
    gsub(/\\x/, " 0x", s)
    gsub(/[ \t\r,"\047]+/, " ", s)
    gsub(/[^0-9A-Za-z_ ]+/, " # ", s)
    n = split(s, tok, " ")
    for (i = 1; i <= n; i++) {
        t = tok[i]
        tok_pairs[i] = 0
        tok_strong[i] = 0
        tok_byte[i] = 0
        if (t ~ /^0[xX][0-9A-Fa-f]+$/) {
            len = length(t) - 2
            if (len == 2) {
                tok_pairs[i] = 1; tok_strong[i] = 1; tok_byte[i] = 1
            } else if (len >= 32 && len % 2 == 0) {
                tok_pairs[i] = len / 2; tok_strong[i] = 1
            }
        } else if (t ~ /^[0-9A-Fa-f]+$/ && length(t) % 2 == 0) {
            tok_pairs[i] = length(t) / 2
            tok_strong[i] = (t ~ /[A-Fa-f]/) ? 1 : 0
            tok_byte[i] = (length(t) == 2)
        }
    }
    return n
}

function check_name(name,   low, base, ext) {
    low = tolower(name)
    gsub(/\\/, "/", low)
    base = low
    sub(/^.*\//, "", base)
    # Windows ignora puntos y espacios finales: "x.exe." abre "x.exe".
    sub(/[. ]+$/, "", base)
    if (low ~ /(^|\/)local\//)
        report(name, 0, "R8 nombre", "está bajo un directorio llamado local")
    if (base == "title.ltdb" || base == "names.tsv")
        report(name, 0, "R8 nombre", "nombre reservado para los datos locales")
    if (match(base, /\.[^.]*$/)) {
        ext = substr(base, RSTART + 1)
        if (ext in bad_ext)
            report(name, 0, "R6 binario", "extensión prohibida ." ext)
    }
}

function scan_line(name, nr, line,   allow, r, s, n, i, lit, len, hit1, head, rest, addr, pref, pairs, toks, bytes_only, strong) {
    allow = 0
    hint = ""
    if (match(line, /lt-guard: allow/)) {
        r = substr(line, RSTART + RLENGTH)
        if (r ~ /^[ \t]/) {
            gsub(/\*\/|-->|[ \t\r]/, "", r)
            if (length(r) >= 3) allow = 1
        }
        if (!allow) hint = " (el marcador lt-guard: allow necesita un motivo)"
    }

    # Reglas 1 y 2: literales con prefijo 0x.
    if (line ~ /0[xX][0-9A-Fa-f]/) {
        s = line
        # Cada literal queda aislado entre saltos de línea; así el coste es lineal.
        gsub(/0[xX][0-9A-Fa-f]+([\047_][0-9A-Fa-f]+)*/, "\n&\n", s)
        n = split(s, part, "\n")
        hit1 = 0
        for (i = 2; i <= n; i += 2) {
            lit = toupper(substr(part[i], 3))
            gsub(/[\047_]/, "", lit)
            sub(/^0+/, "", lit)
            len = length(lit)
            if (len == 9 && substr(lit, 1, 2) == "14") {
                if (!hit1) {
                    r = hint; hint = allow ? " (esta regla no admite excepciones)" : ""
                    report(name, nr, "R1 dirección", "literal hexadecimal dentro del rango de imagen por defecto de un ejecutable de 64 bits")
                    hint = r
                }
                hit1 = 1
            } else if (len >= 5 && len <= 8 && !allow && !(lit in seen) && !generic(lit)) {
                seen[lit] = 1
                nlit++
                if (nlit == table_min) lit_line = nr
            }
        }
    }

    if (allow) {
        # Una línea eximida corta la racha de la regla 4 en vez de sumarse a ella.
        run = 0; run_strong = 0; run_reported = 0
        return
    }

    # Regla 5: rutas locales. Se exige que la letra de unidad no forme parte de una
    # palabra (https:// no es una ruta) y que tras la barra no venga un comentario.
    if (line ~ /(^|[^A-Za-z0-9_])[A-Za-z]:(\\|\/([^*\/]|$))/)
        report(name, nr, "R5 ruta", "ruta absoluta con letra de unidad")
    if (line ~ /[\\\/][Uu][Ss][Ee][Rr][Ss][\\\/]/)
        report(name, nr, "R5 ruta", "ruta con un directorio Users")

    # Regla 3: dirección al principio de la línea y bytes a continuación.
    if (match(line, /^[ \t]*(0[xX])?[0-9A-Fa-f]+([ \t]*[:=|][ \t]*|[ \t]+)/)) {
        head = substr(line, 1, RLENGTH)
        rest = substr(line, RLENGTH + 1)
        addr = head
        gsub(/[ \t:=|]/, "", addr)
        pref = (addr ~ /^0[xX]/)
        if (pref) addr = substr(addr, 3)
        # Con al menos una cifra: "added", "decade"... son palabras, no direcciones.
        if (length(addr) >= 5 && length(addr) <= 16 && addr ~ /[0-9]/) {
            n = tokenize(rest)
            pairs = 0; toks = 0; bytes_only = 1
            strong = (pref || addr ~ /[A-Fa-f]/)
            for (i = 1; i <= n && tok_pairs[i] > 0; i++) {
                pairs += tok_pairs[i]
                toks++
                if (!tok_byte[i]) bytes_only = 0
                if (tok_strong[i]) strong = 1
            }
            if (strong && (pairs >= 4 || (pairs >= 2 && bytes_only)))
                report(name, nr, "R3 gancho", "dirección seguida de bytes hexadecimales")
        }
    }

    # Regla 4: la racha sobrevive al salto de línea para cazar tablas de 8 bytes por fila.
    if (run > 0 || line ~ /(^|[^0-9A-Za-z_])(0[xX]|\\x)?([0-9A-Fa-f][0-9A-Fa-f])+([^0-9A-Za-z_]|$)/) {
        n = tokenize(line)
        for (i = 1; i <= n; i++) {
            if (tok_pairs[i] == 0) {
                run = 0; run_strong = 0; run_reported = 0
                continue
            }
            run += tok_pairs[i]
            if (tok_strong[i]) run_strong = 1
            # Sin ninguna letra ni prefijo es una tabla de números decimales.
            if (run >= dump_min && run_strong && !run_reported) {
                report(name, nr, "R4 volcado", dump_min " o más pares hexadecimales seguidos")
                run_reported = 1
            }
        }
    }
}

function check_content(src, name,   line, r, nr, bytes, binary) {
    nr = 0; bytes = 0; binary = 0
    split("", seen)
    nlit = 0; lit_line = 0
    run = 0; run_strong = 0; run_reported = 0
    while ((r = (getline line < src)) > 0) {
        nr++
        # RT da el tamaño exacto; sin gawk se supone un salto por línea.
        bytes += length(line) + (is_gawk ? length(RT) : 1)
        if (bytes > limit) break
        if (binary) continue
        if (index(line, nul) > 0) {
            hint = ""
            report(name, nr, "R6 binario", "contiene un byte NUL")
            binary = 1
            continue
        }
        scan_line(name, nr, line)
    }
    close(src)
    hint = ""
    if (r < 0)
        report(name, 0, "error", "no se pudo leer")
    if (bytes > limit)
        report(name, 0, "R7 tamaño", "ocupa más de " (limit / 1024) " KiB")
    if (nlit >= table_min)
        report(name, lit_line, "R2 tabla", nlit " literales hexadecimales distintos de 5 a 8 cifras (se admiten " (table_min - 1) "); el número " table_min " está aquí")
}

BEGIN {
    FS = "\t"
    BINMODE = 3
    table_min = 6
    dump_min = 16
    nul = sprintf("%c", 0)
    if (length("a" nul "b") != 3) {
        print "lt-guard: este awk no conserva los bytes NUL; hace falta gawk"
        fatal = 1
        exit 2
    }
    is_gawk = (PROCINFO["version"] != "")
    n = split("exe dll sys pdb obj lib bin rpf ttpf ltdb db sqlite dat dmp 7z zip " \
              "com scr ocx efi ilk exp pch res o a so dylib sqlite3 db3 mdmp dump " \
              "rar gz xz bz2 zst tar cab msi iso img xvd msixvc", list, " ")
    for (i = 1; i <= n; i++) bad_ext[list[i]] = 1
    # Números mágicos de formatos de ejecutable (en los dos órdenes de bytes) y
    # valores de relleno habituales. Sin prefijo, para que no cuenten como literales.
    add_magic("7F454C46 464C457F FEEDFACE FEEDFACF CEFAEDFE CFFAEDFE") # lt-guard: allow números mágicos
    add_magic("CAFEBABE BEBAFECA 68636952 536E6144 53445352 3031424E") # lt-guard: allow números mágicos
    add_magic("DEADBEEF DEADC0DE BAADF00D FEEEFEEE 12345678 87654321") # lt-guard: allow valores de relleno
}

{
    files++
    hint = ""
    if ($1 == "N") {
        report($3, 0, "R8 nombre", "nombre con caracteres de control")
    } else if ($1 == "X") {
        report($3, 0, "error", $2)
    } else {
        check_name($3)
        check_content($2, $3)
    }
}

END {
    if (fatal) exit 2
    if (bad > 0) {
        printf "lt-guard: %d problema(s) en %d de %d fichero(s).\n", bad, nbad_files, files
        print "lt-guard: una línea con \"lt-guard: allow <motivo>\" queda exenta de las reglas 2 a 5."
        exit 1
    }
}
'

awk -v limit="$max_bytes" "$guard_awk" < "$manifest" >&2
rc=$?
case $rc in
    0|1) exit $rc ;;
    *) die "el análisis ha fallado (awk terminó con $rc)" ;;
esac
