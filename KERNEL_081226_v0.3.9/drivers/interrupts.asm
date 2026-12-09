; ============================================================================
; INTERRUPTS.ASM - ISR STUBS, IRQs, SYSCALL E K_SETJMP
; ============================================================================
;
; ---------------------------------------------------------------------------
; LAYOUT DA PILHA (conferido com PUSH_ALL e registers_t)
; ---------------------------------------------------------------------------
; A CPU empilha:  [SS] [RSP] RFLAGS CS RIP [err_code se houver]
; O stub empilha: int_no (e err_code fake quando a CPU nao fornece)
; PUSH_ALL empilha 15 registradores.
;
; Offsets a partir do RSP apos PUSH_ALL:
;   r15=0   r14=8   r13=16  r12=24  r11=32  r10=40  r9=48   r8=56
;   rbp=64  rdi=72  rsi=80  rdx=88  rcx=96  rbx=104 rax=112
;   int_no=120  err_code=128  rip=136  cs=144  rflags=152  rsp=160  ss=168
;
; O registers_t deve seguir esta ordem exacta:
;   uint64_t r15,r14,r13,r12,r11,r10,r9,r8;
;   uint64_t rbp,rdi,rsi,rdx,rcx,rbx,rax;
;   uint64_t int_no,err_code;
;   uint64_t rip,cs,rflags,rsp,ss;
;
; ---------------------------------------------------------------------------
; CORRECOES DESTA REVISAO
; ---------------------------------------------------------------------------
; [FIX 1] Vetor 29 (VMM Communication Exception) TEM codigo de erro.
;         Estava ISR_NOERRCODE, o que empilhava um zero extra e desalinhava
;         o iretq. Agora ISR_ERRCODE.
;
; [FIX 2] cli na entrada da syscall e dos IRQs. O set_idt_gate usa 0xEE
;         (interrupt gate) para o vetor 128, que NAO limpa IF. Uma IRQ
;         podia disparar no meio da syscall, o scheduler corria e trocava
;         o CR3 — medido nos logs como mudanca de CR3 dentro do driver.
;         Os POP_ALL/iretq restauram o RFLAGS original, incluindo IF.
;
; [FIX 3] k_setjmp guarda RFLAGS no offset 72 (padding da struct, nao
;         altera o layout nem o tamanho). Permite ao handler restaurar
;         o estado de interrupcoes do ponto protegido.
; ============================================================================

[BITS 64]
SECTION .text

; --- IMPORTACOES ---
extern mouse_handler
extern keyboard_handler
extern timer_handler
extern syscall_handler
extern exception_handler
extern serial_irq_handler
extern hda_irq_handler

; --- EXPORTACOES (Hardware e Syscall) ---
global isr_mouse
global isr_keyboard
global isr_timer
global isr_serial
global isr_serial2
global isr_hda
global syscall_int_handler
global k_setjmp

; --- EXPORTACOES (Excecoes 0-31) ---
%assign i 0
%rep 32
    global isr%+i
%assign i i+1
%endrep

; -------------------------------------------------------------------------
; MACROS DE CONTEXTO
; -------------------------------------------------------------------------
%macro PUSH_ALL 0
    push rax
    push rbx
    push rcx
    push rdx
    push rsi
    push rdi
    push rbp
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15
%endmacro

%macro POP_ALL 0
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rbp
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rbx
    pop rax
%endmacro

; -------------------------------------------------------------------------
; STUB COMUM PARA EXCECOES
;
; Quando o exception_handler detecta um K_TRY activo, ele restaura regs->rip
; e regs->rsp e retorna para ca. O POP_ALL le da pilha FISICA de interrupcao
; (nao de regs->rsp), por isso os callee-saved vem do ponto do fault. O iretq
; entao salta para env.rip com env.rsp — o que funciona porque o K_EXCEPT
; so usa variaveis locais reconstruidas a partir do rbp restaurado.
; -------------------------------------------------------------------------
isr_common_stub:
    PUSH_ALL
    mov rdi, rsp
    call exception_handler
    POP_ALL
    add rsp, 16           ; remove int_no + err_code
    iretq

; -------------------------------------------------------------------------
; MACROS PARA EXCECOES
; -------------------------------------------------------------------------
%macro ISR_NOERRCODE 1
isr%1:
    cli
    push qword 0          ; err_code fake (a CPU nao fornece)
    push qword %1         ; int_no
    jmp isr_common_stub
%endmacro

%macro ISR_ERRCODE 1
isr%1:
    cli
    push qword %1         ; int_no (err_code ja veio da CPU)
    jmp isr_common_stub
%endmacro

; -------------------------------------------------------------------------
; VETORES 0-31
;
; Com codigo de erro automatico da CPU: 8, 10, 11, 12, 13, 14, 17, 21, 29, 30
; -------------------------------------------------------------------------
ISR_NOERRCODE 0           ; Division By Zero
ISR_NOERRCODE 1           ; Debug
ISR_NOERRCODE 2           ; NMI
ISR_NOERRCODE 3           ; Breakpoint
ISR_NOERRCODE 4           ; Overflow
ISR_NOERRCODE 5           ; Bound Range Exceeded
ISR_NOERRCODE 6           ; Invalid Opcode
ISR_NOERRCODE 7           ; Device Not Available
ISR_ERRCODE   8           ; Double Fault
ISR_NOERRCODE 9           ; Coprocessor Segment Overrun (legacy)
ISR_ERRCODE   10          ; Invalid TSS
ISR_ERRCODE   11          ; Segment Not Present
ISR_ERRCODE   12          ; Stack-Segment Fault
ISR_ERRCODE   13          ; General Protection Fault
ISR_ERRCODE   14          ; Page Fault
ISR_NOERRCODE 15          ; Reserved
ISR_NOERRCODE 16          ; x87 Floating Point
ISR_ERRCODE   17          ; Alignment Check
ISR_NOERRCODE 18          ; Machine Check
ISR_NOERRCODE 19          ; SIMD Floating Point
ISR_NOERRCODE 20          ; Virtualization
ISR_ERRCODE   21          ; Control Protection
ISR_NOERRCODE 22          ; Reserved
ISR_NOERRCODE 23          ; Reserved
ISR_NOERRCODE 24          ; Reserved
ISR_NOERRCODE 25          ; Reserved
ISR_NOERRCODE 26          ; Reserved
ISR_NOERRCODE 27          ; Reserved
ISR_NOERRCODE 28          ; Hypervisor Injection
ISR_ERRCODE   29          ; [FIX] VMM Communication — TEM codigo de erro
ISR_ERRCODE   30          ; Security Exception
ISR_NOERRCODE 31          ; Reserved

; -------------------------------------------------------------------------
; HARDWARE INTERRUPTS (IRQs)
;
; [FIX] cli na entrada. O iretq restaura o RFLAGS empilhado pela CPU,
; que contem o IF do momento da interrupcao — nada se perde.
; -------------------------------------------------------------------------
isr_timer:
    cli
    push qword 0
    push qword 32
    PUSH_ALL

    mov rdi, rsp
    call timer_handler
    mov rsp, rax          ; o scheduler pode devolver outra pilha

    ; verifica o CPL do frame para escolher os segmentos de dados.
    ; CS esta em offset 144 (15 regs*8 + int_no 8 + err 8 = 136, CS em 144)
    mov rax, [rsp + 144]
    and rax, 3
    cmp rax, 3
    jne .skip_user_segments

    mov ax, 0x23
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    jmp .finish_timer

.skip_user_segments:
    mov ax, 0x10
    mov ds, ax
    mov es, ax

.finish_timer:
    mov al, 0x20
    out 0x20, al

    POP_ALL
    add rsp, 16
    iretq

isr_keyboard:
    cli
    push qword 0
    push qword 33
    PUSH_ALL
    mov rdi, rsp
    call keyboard_handler
    mov al, 0x20
    out 0x20, al
    POP_ALL
    add rsp, 16
    iretq

; IRQ4 -> vetor 36 (COM1 / COM3)
isr_serial:
    cli
    push qword 0
    push qword 36
    PUSH_ALL
    mov rdi, rsp
    call serial_irq_handler
    mov al, 0x20
    out 0xA0, al
    out 0x20, al
    POP_ALL
    add rsp, 16
    iretq

; IRQ3 -> vetor 35 (COM2 / COM4)
isr_serial2:
    cli
    push qword 0
    push qword 35
    PUSH_ALL
    mov rdi, rsp
    call serial_irq_handler
    mov al, 0x20
    out 0xA0, al
    out 0x20, al
    POP_ALL
    add rsp, 16
    iretq

; IRQ11 -> vetor 43 (Intel HDA)
isr_hda:
    cli
    push qword 0
    push qword 43
    PUSH_ALL
    mov rdi, rsp
    call hda_irq_handler
    mov al, 0x20
    out 0xA0, al
    out 0x20, al
    POP_ALL
    add rsp, 16
    iretq

; IRQ12 -> vetor 44 (Mouse PS/2)
isr_mouse:
    cli
    push qword 0
    push qword 44
    PUSH_ALL
    mov rdi, rsp
    call mouse_handler
    mov al, 0x20
    out 0xA0, al
    out 0x20, al
    POP_ALL
    add rsp, 16
    iretq

; -------------------------------------------------------------------------
; SYSCALL COMPATIBILITY LAYER
;
; Convencao do _do_syscall no userland:
;   RAX = num, RDI = a1, RSI = a2, RDX = a3, R10 = a4, R8 = a5
;
; [FIX CRITICO] O gate 128 e 0xEE (interrupt gate, DPL=3), que NAO limpa IF.
; Sem o cli abaixo, uma IRQ podia disparar durante a syscall, o scheduler
; corria e trocava o CR3 para outro processo. O codigo de kernel continuava
; a executar no espaco de endereco errado — foi o que os logs mostraram:
;   EHCI_XFER: agora=0x1000    mapped=1
;   EHCI_XFER: agora=0x168D000 mapped=0   <-- mudou no meio da operacao
;
; O iretq final restaura o RFLAGS do processo, incluindo IF=1.
; -------------------------------------------------------------------------
syscall_int_handler:
    cli                   ; [FIX] fecha a janela antes de qualquer trabalho
    push qword 0
    push qword 128
    PUSH_ALL

    mov rdi, [rsp + 112]  ; num  <- RAX
    mov rsi, [rsp + 72]   ; arg1 <- RDI
    mov rdx, [rsp + 80]   ; arg2 <- RSI
    mov rcx, [rsp + 88]   ; arg3 <- RDX
    mov r8,  [rsp + 40]   ; arg4 <- R10
    mov r9,  [rsp + 56]   ; arg5 <- R8

    call syscall_handler
    mov [rsp + 112], rax  ; retorno vai no slot do RAX

    POP_ALL
    add rsp, 16
    iretq

; -------------------------------------------------------------------------
; K_SETJMP — captura contexto para o K_TRY
;
; Estrutura k_exception_frame_t:
;   +0  rsp    +8  rbp    +16 rip    +24 rbx
;   +32 r12    +40 r13    +48 r14    +56 r15
;   +64 active (uint32)   +68 last_error (uint32)
;   +72 rflags (uint64)  <-- [NOVO] usa o padding, sizeof continua 80
;
; O rsp salvo e o DE DENTRO do k_setjmp, com o endereco de retorno na pilha.
; Isto e intencional: o handler poe regs->rip = env.rip e regs->rsp = env.rsp
; e deixa o iretq fazer a retomada, que consome o slot correctamente.
;
; Retorno: 0 na primeira passagem. O handler poe rax != 0 antes de retomar,
; fazendo o macro cair no ramo K_EXCEPT.
; -------------------------------------------------------------------------
k_setjmp:
    mov [rdi + 0],  rsp
    mov [rdi + 8],  rbp

    mov rax, [rsp]            ; ponto de retorno dentro do chamador
    mov [rdi + 16], rax

    mov [rdi + 24], rbx
    mov [rdi + 32], r12
    mov [rdi + 40], r13
    mov [rdi + 48], r14
    mov [rdi + 56], r15

    mov dword [rdi + 64], 0   ; active
    mov dword [rdi + 68], 0   ; last_error

    ; [NOVO] guarda RFLAGS para o handler poder restaurar o IF do ponto
    ; protegido. Fica no padding da struct, nao altera o layout.
    pushfq
    pop rax
    mov [rdi + 72], rax

    xor eax, eax
    ret

section .note.GNU-stack noalloc noexec nowrite progbits
