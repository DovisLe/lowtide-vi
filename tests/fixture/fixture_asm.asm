; Marcadores en ensamblador del "título" de prueba. Cada procedimiento fija una forma
; de código que el compilador de C++ no garantiza: marco con datos de desenrollado,
; hoja sin ellos, acceso directo al bloque del hilo y funciones mínimas.

OPTION CASEMAP:NONE

EXTERN fx_riprel_cell:QWORD

.code

; uint64 fx_asm_frame(uint64 (*callback)(uint64), uint64 argument)
; Devuelve callback(argument) + argument. El argumento se guarda en un registro no
; volátil para que un desenrollado incorrecto se note en el resultado.
ALIGN 16
fx_asm_frame PROC FRAME
    push rbp
    .pushreg rbp
    push rbx
    .pushreg rbx
    sub rsp, 28h
    .allocstack 28h
    lea rbp, [rsp+20h]
    .setframe rbp, 20h
    .endprolog
    mov rbx, rdx
    mov rax, rcx
    mov rcx, rdx
    call rax
    add rax, rbx
    lea rsp, [rbp+8]
    pop rbx
    pop rbp
    ret
fx_asm_frame ENDP

; uint64 fx_asm_leaf(uint64 a, uint64 b): a + 2*b. Hoja: no toca la pila y por eso
; no declara datos de desenrollado.
ALIGN 16
fx_asm_leaf PROC
    lea rax, [rcx+rdx*2]
    ret
fx_asm_leaf ENDP

; void* fx_asm_tls_base(): lee el puntero a los bloques por hilo del bloque de
; entorno del hilo, igual que el acceso implícito que genera el compilador.
ALIGN 16
fx_asm_tls_base PROC
    mov rax, qword ptr gs:[58h]
    ret
fx_asm_tls_base ENDP

; void fx_asm_ret(): la función más corta posible.
ALIGN 16
fx_asm_ret PROC
    ret
fx_asm_ret ENDP

; uint64 fx_asm_backedge(uint64 count): suma count + (count-1) + ... + 1.
; El salto del bucle cae dentro de los primeros cinco bytes de la función, que es
; justo lo que un gancho no puede sobrescribir sin romperla.
ALIGN 16
fx_asm_backedge PROC
    xor eax, eax
again:
    add rax, rcx
    dec rcx
    jnz again
    ret
fx_asm_backedge ENDP

; uint64 fx_asm_riprel(uint64 addend): fx_riprel_cell + addend. La primera
; instrucción es relativa a rip en cualquier configuración de compilación.
ALIGN 16
fx_asm_riprel PROC
    mov rax, qword ptr [fx_riprel_cell]
    add rax, rcx
    ret
fx_asm_riprel ENDP

; uint64 fx_asm_call_target(uint64 (*callback)(uint64), uint64 argument)
; Salta a callback(argument) sin dejar marco propio: quien llamó a esta función es,
; para el desenrollado, quien llamó a callback.
ALIGN 16
fx_asm_call_target PROC
    mov rax, rcx
    mov rcx, rdx
    jmp rax
fx_asm_call_target ENDP

; uint64 fx_asm_call_first(uint64 (*callback)(uint64), uint64 argument)
; Devuelve callback(argument) + 1. La segunda instrucción ya es una llamada: cae dentro
; de los bytes que un gancho tiene que mover, así que con un gancho puesto la dirección
; de retorno de esa llamada queda dentro del trampolín.
ALIGN 16
fx_asm_call_first PROC FRAME
    sub rsp, 28h
    .allocstack 28h
    .endprolog
    call fx_asm_call_target
    inc rax
    add rsp, 28h
    ret
fx_asm_call_first ENDP

; uint64 fx_asm_short_branch(uint64 a): 7 si a es cero, 2*a si no.
; Un salto corto dentro de los cinco primeros bytes, con destino fuera de ellos: al
; mover esos bytes el salto ya no alcanza y hay que ensancharlo.
ALIGN 16
fx_asm_short_branch PROC
    test rcx, rcx
    jz short fx_short_zero
    lea rax, [rcx+rcx]
    ret
fx_short_zero:
    mov eax, 7
    ret
fx_asm_short_branch ENDP

; Objetivos de búsqueda. Nunca se llaman: contienen instrucciones de caché que no
; todos los procesadores tienen.

; void fx_asm_scan_clwb(void* line)
ALIGN 16
fx_asm_scan_clwb PROC
    clwb byte ptr [rcx]
    ret
fx_asm_scan_clwb ENDP

; void fx_asm_scan_clzero(void* line)
ALIGN 16
fx_asm_scan_clzero PROC
    mov rax, rcx
    clzero
    ret
fx_asm_scan_clzero ENDP

; void fx_asm_zero_lines(void* begin, void* end)
; Pone a cero, de 64 en 64 bytes, las lineas de cache de [begin, end). El salto del
; bucle vuelve justo a la instruccion clzero.
ALIGN 16
fx_asm_zero_lines PROC
    mov rax, rcx
zero_next:
    clzero
    add rax, 40h
    cmp rax, rdx
    jb zero_next
    ret
fx_asm_zero_lines ENDP

; uint64_t fx_asm_insert_field(uint64_t into, uint64_t from)
; Copia los 16 bits bajos de `from` a `into` a partir del bit 8, con insertq, dentro
; de una funcion con marco.
ALIGN 16
fx_asm_insert_field PROC FRAME
    sub rsp, 28h
    .allocstack 28h
    .endprolog
    movq xmm0, rcx
    movq xmm1, rdx
    insertq xmm0, xmm1, 16, 8
    movq rax, xmm0
    add rsp, 28h
    ret
fx_asm_insert_field ENDP

END
