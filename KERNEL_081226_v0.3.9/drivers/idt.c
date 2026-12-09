/**
 * ============================================================================
 * IDT.C - v3.3 (DIAGNOSTICO AVANCADO DE PAGE FAULT)
 * ============================================================================
 *
 * ---------------------------------------------------------------------------
 * NOVIDADE v3.3
 * ---------------------------------------------------------------------------
 * O caso observado: cr2 = 0x7FFFF0000000 (exactamente USER_STACK_TOP),
 * rsp = 0x7FFFEFFFF818 (126 MB abaixo do topo), rbp = 3, e o processo
 * so tinha 6 paginas mapeadas. O DSG recusou correctamente ("fora da
 * faixa") porque TOP nao esta mapeado — a escrita foi num endereco fixo,
 * nao em crescimento de pilha.
 *
 * Para distinguir "loader escreve no topo" de "frame corrompido",
 * acrescentamos:
 *
 *   1. DUMP DOS 15 GPR. Se algum contiver o endereco do fault, sabemos
 *      qual operacao o usou (rdi/rsi = destino de copia, rax = retorno).
 *
 *   2. ANALISE DO RSP. Compara com o topo e com o que esta mapeado.
 *      Um RSP muito abaixo do mapeado e impossivel sem corrupcao.
 *
 *   3. CASOS ESPECIAIS. Detecta cr2 == TOP, rbp nao-endereco, rip fora
 *      da faixa de codigo tipica.
 *
 * Nenhuma destas analises desreferencia memoria do processo — sao
 * apenas comparacoes aritmeticas sobre os valores ja capturados.
 * Seguro mesmo com o espaco do app invalido.
 * ============================================================================
 */

#include <stdint.h>
#include <stddef.h>
#include "idt.h"
#include "drivers/video.h"
#include "drivers/shell/shell.h"
#include "drivers/proc.h"
#include "drivers/io.h"
#include "drivers/hw/serial.h"
#include "mem/vmm.h"
#include "drivers/kernel_try.h"
#include "drivers/audio/hda_dma.h"

extern void kernel_main_return_point(void);
extern process_t* current_process;
extern void isr_mouse();
extern void isr_timer();
extern void isr_keyboard();
extern void isr_serial();
extern void isr_serial2();
extern void isr_hda();
extern void syscall_int_handler();

extern hda_dma_stream_t g_hda_stream;

#define MAX_SERIAL_PORTS 4
extern SerialPort system_serial_ports[MAX_SERIAL_PORTS];

k_exception_frame_t g_k_exception_env = {0};

extern void isr0();  extern void isr1();  extern void isr2();  extern void isr3();
extern void isr4();  extern void isr5();  extern void isr6();  extern void isr7();
extern void isr8();  extern void isr9();  extern void isr10(); extern void isr11();
extern void isr12(); extern void isr13(); extern void isr14(); extern void isr15();
extern void isr16(); extern void isr17(); extern void isr18(); extern void isr19();
extern void isr20(); extern void isr21(); extern void isr22(); extern void isr23();
extern void isr24(); extern void isr25(); extern void isr26(); extern void isr27();
extern void isr28(); extern void isr29(); extern void isr30(); extern void isr31();

struct idt_entry {
    uint16_t base_low;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  flags;
    uint16_t base_mid;
    uint32_t base_high;
    uint32_t reserved;
} __attribute__((packed));

struct idtr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

struct idt_entry idt[256];
struct idtr idtr_ptr;

const char *exception_messages[] = {
    "Division By Zero", "Debug", "NMI", "Breakpoint", "Overflow",
    "Bound Range Exceeded", "Invalid Opcode", "Device Not Available",
    "Double Fault", "Coprocessor Segment Overrun", "Invalid TSS",
    "Segment Not Present", "Stack-Segment Fault", "General Protection Fault",
    "Page Fault", "Reserved", "x87 Float", "Alignment Check", "Machine Check",
    "SIMD Float", "Virtualization", "Control Protection", "Reserved", "Reserved",
    "Reserved", "Reserved", "Reserved", "Reserved", "Hypervisor Err", "VMM Err",
    "Security", "Reserved"
};

/* ============================================================================
   DIAGNOSTICO
   
   IDT_PF_DIAG    1 = imprime detalhes do fault
   IDT_PF_REGS    1 = dump dos 15 GPR (mais linhas, mais informativo)
   IDT_PF_ANALISE 1 = analise aritmetica do RSP e casos especiais
============================================================================ */
#define IDT_PF_DIAG      1
#define IDT_PF_REGS      1
#define IDT_PF_ANALISE   1

#if IDT_PF_DIAG

/* ---- helpers locais, sem depender de util/string.h ---- */

static void pf_str(const char* s) { vga_print_string((char*)s, 0, 39); }

static void pf_hex(uint64_t v) {
    static const char hx[] = "0123456789ABCDEF";
    char b[20];
    b[0] = '0'; b[1] = 'x';
    for (int i = 0; i < 16; i++)
        b[2 + i] = hx[(v >> ((15 - i) * 4)) & 0xF];
    b[18] = 0;
    vga_print_string(b, 0, 39);
}

static void pf_dec(uint64_t v) {
    char b[24];
    int i = 0;
    if (v == 0) b[i++] = '0';
    else {
        char t[24]; int j = 0;
        while (v > 0 && j < 22) { t[j++] = '0' + (char)(v % 10); v /= 10; }
        while (j > 0) b[i++] = t[--j];
    }
    b[i] = 0;
    vga_print_string(b, 0, 39);
}

/* Hex curto, para tabelas de registos */
static void pf_hex8(uint64_t v) {
    static const char hx[] = "0123456789ABCDEF";
    char b[12];
    for (int i = 0; i < 8; i++)
        b[i] = hx[(v >> ((7 - i) * 4)) & 0xF];
    b[8] = 0;
    vga_print_string(b, 0, 39);
}

/* ============================================================================
   CLASSIFICACAO DA FAIXA
============================================================================ */

static void pf_faixa(uint64_t a) {
    pf_str("  faixa=");
    if (a == 0) {
        pf_str("NULL");
    }
    else if (a < 0x1000) {
        pf_str("pagina zero (ponteiro nulo + offset)");
    }
    else if (a >= 0x4000000ULL && a < 0x8000000ULL) {
        pf_str("BLOCO DMA EHCI — falta contexto blindado?");
    }
    else if (a < 0x4000000ULL) {
        pf_str("PMM BAIXO / AHCI — CR3 do processo sem mapeamento?");
    }
    else if (a >= 0xC0000000ULL && a < 0xD0000000ULL) {
        pf_str("HEAP DO KERNEL — alocador corrompido?");
    }
    else if (a >= 0x0000700000000000ULL && a < 0x0000800000000000ULL) {
        pf_str("ESPACO DE USUARIO (heap/pilha do app)");
    }
    else if (a >= 0xFFFF800000000000ULL) {
        pf_str("CANONICO ALTO (kernel)");
    }
    else if (a >= 0x0000800000000000ULL && a < 0xFFFF800000000000ULL) {
        pf_str("NAO-CANONICO — ponteiro corrompido");
    }
    else {
        pf_str("outra");
    }
    pf_str("\n");
}

static void pf_err_bits(uint64_t e) {
    pf_str("  err bits: ");
    pf_str((e & 1) ? "PROTECCAO" : "NAO-PRESENTE");
    pf_str(" | ");
    pf_str((e & 2) ? "ESCRITA" : "LEITURA");
    pf_str(" | ");
    pf_str((e & 4) ? "USER" : "SUPERVISOR");
    if (e & 8)  pf_str(" | RESERVADO");
    if (e & 16) pf_str(" | INSTR-FETCH");
    pf_str("\n");
}

/* ============================================================================
   [NOVO] DUMP DOS REGISTOS
   
   Se algum registo contiver o endereco do fault, isso identifica a
   operacao: rdi/rsi sao destino/origem de copias, rax e retorno,
   rcx e contador. Ajuda a distinguir escrita intencional de lixo.
============================================================================ */
#if IDT_PF_REGS
static void pf_regs_dump(registers_t* r, uint64_t cr2v) {
    pf_str("  --- registos ---\n");

    pf_str("  rax="); pf_hex(r->rax);
    if (r->rax == cr2v) pf_str(" <-- IGUAL a cr2");
    pf_str("\n");

    pf_str("  rbx="); pf_hex(r->rbx);
    if (r->rbx == cr2v) pf_str(" <-- IGUAL a cr2");
    pf_str("\n");

    pf_str("  rcx="); pf_hex(r->rcx);
    if (r->rcx == cr2v) pf_str(" <-- IGUAL a cr2");
    pf_str("\n");

    pf_str("  rdx="); pf_hex(r->rdx);
    if (r->rdx == cr2v) pf_str(" <-- IGUAL a cr2");
    pf_str("\n");

    pf_str("  rsi="); pf_hex(r->rsi);
    if (r->rsi == cr2v) pf_str(" <-- IGUAL a cr2 (origem?)");
    pf_str("\n");

    pf_str("  rdi="); pf_hex(r->rdi);
    if (r->rdi == cr2v) pf_str(" <-- IGUAL a cr2 (destino?)");
    pf_str("\n");

    pf_str("  rbp="); pf_hex(r->rbp);
    pf_str("  rsp="); pf_hex(r->rsp);
    pf_str("\n");

    pf_str("  r8 ="); pf_hex(r->r8);
    pf_str("  r9 ="); pf_hex(r->r9);
    pf_str("\n");

    pf_str("  r10="); pf_hex(r->r10);
    pf_str("  r11="); pf_hex(r->r11);
    pf_str("\n");

    pf_str("  r12="); pf_hex(r->r12);
    pf_str("  r13="); pf_hex(r->r13);
    pf_str("\n");

    pf_str("  r14="); pf_hex(r->r14);
    pf_str("  r15="); pf_hex(r->r15);
    pf_str("\n");
}
#endif

/* ============================================================================
   [NOVO] ANALISE ARITMETICA
   
   Nao desreferencia nada: compara apenas os valores capturados.
   Detecta as assinaturas de corrupcao vs escrita intencional.
============================================================================ */
#if IDT_PF_ANALISE
static void pf_analise(registers_t* r, uint64_t cr2v) {
    process_t* p = get_current_process();

    pf_str("  --- analise ---\n");

    /* ---- caso 1: cr2 exactamente no topo da pilha ---- */
    if (cr2v == USER_STACK_TOP) {
        pf_str("  * cr2 == USER_STACK_TOP exacto.\n");
        pf_str("    O topo NAO esta mapeado (a pilha vai de TOP-24K a TOP-1).\n");
        pf_str("    Escrita aqui e de quem monta argv/auxv, ou ponteiro fixo.\n");
        pf_str("    Verificar elf.c: onde escreve a pilha inicial do processo.\n");
    }

    /* ---- caso 2: cr2 dentro da faixa mas acima do mapeado ---- */
    if (p && p->privilege == RING3 && p->stack_mapped_bottom != 0) {
        if (cr2v >= p->stack_mapped_bottom && cr2v < USER_STACK_TOP) {
            pf_str("  * cr2 esta ACIMA do bottom mapeado: pagina devia existir.\n");
            pf_str("    Fault aqui sugere proteccao ou tabela inconsistente.\n");
        }
        if (cr2v > USER_STACK_TOP) {
            pf_str("  * cr2 ACIMA do topo: fora da pilha, e outro mapa.\n");
        }
    }

    /* ---- caso 3: RSP incoerente com o mapeado ---- */
    if (p && p->privilege == RING3 && p->stack_mapped_bottom != 0) {
        if (r->rsp < p->stack_mapped_bottom) {
            uint64_t dif = p->stack_mapped_bottom - r->rsp;
            pf_str("  * RSP esta ");
            pf_dec(dif / 1024);
            pf_str(" KB ABAIXO do bottom mapeado (");
            pf_hex(p->stack_mapped_bottom);
            pf_str(").\n");
            pf_str("    IMPOSSIVEL sem corrupcao: o DSG teria crescido antes.\n");
            pf_str("    RSP foi sobrescrito, ou houve salto para codigo lixo.\n");
        }
        if (r->rsp >= USER_STACK_TOP) {
            pf_str("  * RSP no topo ou acima: tambem incoerente.\n");
        }
    }

    /* ---- caso 4: RBP nao parece endereco ---- */
    if (r->rbp != 0 && r->rbp < 0x10000ULL) {
        pf_str("  * rbp=");
        pf_dec(r->rbp);
        pf_str(" — valor pequeno, nao e endereco. Frame pointer destruido?\n");
    }
    else if (r->rbp >= 0x0000800000000000ULL && r->rbp < 0xFFFF800000000000ULL) {
        pf_str("  * rbp nao-canonico: frame corrompido.\n");
    }

    /* ---- caso 5: RIP fora da faixa de codigo tipica ---- */
    if ((r->cs & 3) == 3) {
        if (r->rip < 0x400000ULL) {
            pf_str("  * rip abaixo de 0x400000: fora da area de codigo ELF tipica.\n");
        }
        if (r->rip >= 0x0000700000000000ULL) {
            pf_str("  * rip na faixa de dados/pilha: salto para nao-codigo!\n");
        }
    }

    /* ---- caso 6: instrucao fetch ---- */
    if (r->err_code & 16) {
        pf_str("  * INSTR-FETCH: tentou EXECUTAR em endereco invalido.\n");
        pf_str("    Retorno corrompido ou ponteiro de funcao lixo.\n");
    }

    /* ---- resumo do estado da pilha ---- */
    if (p && p->privilege == RING3) {
        pf_str("  pilha: bottom=");
        pf_hex8(p->stack_mapped_bottom);
        pf_str(" pag=");
        pf_dec(p->stack_pages);
        pf_str(" cresc=");
        pf_dec(p->stack_growth_faults);
        pf_str("\n");
    }
}
#endif

/* ============================================================================
   DUMP PRINCIPAL
============================================================================ */

static void pf_dump(registers_t* regs, uint64_t cr2v, uint64_t cr3v, const char* fase) {
    process_t* p = get_current_process();

    pf_str("\n[PF] ---- ");
    pf_str(fase);
    pf_str(" ----\n");

    pf_str("  cr2=");  pf_hex(cr2v);
    pf_str("  rip=");  pf_hex(regs->rip);
    pf_str("\n");

    pf_str("  rsp=");  pf_hex(regs->rsp);
    pf_str("  rbp=");  pf_hex(regs->rbp);
    pf_str("\n");

    pf_str("  err=");  pf_hex(regs->err_code);
    pf_str("  cs=");   pf_hex(regs->cs);
    pf_str("  ring="); pf_dec(regs->cs & 3);
    pf_str("\n");

    pf_str("  cr3_orig="); pf_hex(cr3v);
    pf_str("  pid=");      pf_dec(p ? p->pid : 0);
    if (p) { pf_str("  nome="); pf_str(p->name); }
    pf_str("\n");

    pf_err_bits(regs->err_code);
    pf_faixa(cr2v);

#if IDT_PF_REGS
    pf_regs_dump(regs, cr2v);
#endif

#if IDT_PF_ANALISE
    pf_analise(regs, cr2v);
#endif
}

#endif /* IDT_PF_DIAG */

/* ============================================================================
   HANDLERS DE IRQ
============================================================================ */

void serial_irq_handler(void) {
    for (int i = 0; i < MAX_SERIAL_PORTS; i++) {
        SerialPort* p = &system_serial_ports[i];
        if (!p->in_use) continue;
        if (p->port_base == 0) continue;
        driver_serial_handle_interrupt(p);
    }
}

void hda_irq_handler(void) {
    hda_dma_handle_irq(&g_hda_stream);
}

/* ============================================================================
   HANDLER DE EXCEPCOES
============================================================================ */

void exception_handler(registers_t *regs) {
    __asm__ volatile("cli");

    /* ---- 1. captura CR3 de origem e comuta para o do kernel ---- */
    uint64_t user_cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(user_cr3));
    if (user_cr3 != PML4_ADDR) {
        __asm__ volatile("mov %0, %%cr3" :: "r"((uint64_t)PML4_ADDR) : "memory");
    }

    const char* error_name = (regs->int_no < 32)
                           ? exception_messages[regs->int_no]
                           : "Unknown Exception";

    /* ==========================================================
       2. PAGE FAULT
    ========================================================== */
    if (regs->int_no == 14) {
        uint64_t fault_address;
        __asm__ volatile("mov %%cr2, %0" : "=r"(fault_address));

        process_t* me = get_current_process();

        /* --- tenta DSG primeiro --- */
        if ((regs->cs & 3) != 0 && me) {
            if (stack_try_grow(me, fault_address, regs->rsp)) {
                if (user_cr3 != PML4_ADDR) {
                    __asm__ volatile("mov %0, %%cr3" :: "r"(user_cr3) : "memory");
                }
                return;
            }
        }

        /* --- nao era DSG: diagnostico completo --- */
#if IDT_PF_DIAG
        pf_dump(regs, fault_address, user_cr3, "NAO era DSG");
#endif

        /* --- fallback ao handler antigo --- */
        if ((regs->cs & 0x3) != 0) {
            if (handle_page_fault(user_cr3, fault_address)) {
                if (user_cr3 != PML4_ADDR) {
                    __asm__ volatile("mov %0, %%cr3" :: "r"(user_cr3) : "memory");
                }
                return;
            }
#if IDT_PF_DIAG
            pf_str("[PF] handle_page_fault tambem nao resolveu\n");
#endif
        }
    }

    /* ==========================================================
       3. RING 0 — K_TRY ou panic
    ========================================================== */
    if ((regs->cs & 0x3) == 0) {
        if (g_k_exception_env.active) {
#if IDT_PF_DIAG
            pf_str("[K_TRY] excecao absorvida int=");
            pf_dec(regs->int_no);
            pf_str(" rip=");
            pf_hex(regs->rip);
            pf_str(" -> recovery rip=");
            pf_hex(g_k_exception_env.rip);
            pf_str("\n");
#endif
            g_k_exception_env.active = 0;
            g_k_exception_env.last_error = regs->int_no;

            regs->rip = g_k_exception_env.rip;
            regs->rsp = g_k_exception_env.rsp;
            regs->rbp = g_k_exception_env.rbp;
            regs->rbx = g_k_exception_env.rbx;
            regs->r12 = g_k_exception_env.r12;
            regs->r13 = g_k_exception_env.r13;
            regs->r14 = g_k_exception_env.r14;
            regs->r15 = g_k_exception_env.r15;
            regs->rax = regs->int_no;

            if (regs->int_no == 14) {
                __asm__ volatile("mov %0, %%cr3" :: "r"((uint64_t)PML4_ADDR) : "memory");
            }
            return;
        }

        /* --- PANIC FATAL --- */
        vga_print_string("\n!!! KERNEL PANIC FATAL NO RING 0 !!!\nErro: ", 0, 39);
        vga_print_string((char*)error_name, 0, 39);

#if IDT_PF_DIAG
        pf_str("\n  int="); pf_dec(regs->int_no);
        pf_str("  rip="); pf_hex(regs->rip);
        pf_str("  rsp="); pf_hex(regs->rsp);
        pf_str("\n  err="); pf_hex(regs->err_code);
        pf_str("  cr3_orig="); pf_hex(user_cr3);
        pf_str("\n");
        if (regs->int_no == 14) {
            uint64_t fa;
            __asm__ volatile("mov %%cr2, %0" : "=r"(fa));
            pf_dump(regs, fa, user_cr3, "PANIC RING 0");
        }
#if IDT_PF_REGS
        else {
            pf_regs_dump(regs, 0);
        }
#endif
#endif
        while (1) { __asm__ volatile("hlt"); }

    } else {
        /* ==========================================================
           4. RING 3 — termina o processo
        ========================================================== */
        vga_print_string("\n[IDT] App de Ring 3 travou: ", 0, 39);
        vga_print_string((char*)error_name, 0, 39);

#if IDT_PF_DIAG
        {
            process_t* p = get_current_process();
            pf_str("\n  pid="); pf_dec(p ? p->pid : 0);
            if (p) { pf_str("  nome="); pf_str(p->name); }
            pf_str("  rip="); pf_hex(regs->rip);
            pf_str("\n");
        }
#endif

        if (user_cr3 != PML4_ADDR) {
            __asm__ volatile("mov %0, %%cr3" :: "r"(user_cr3) : "memory");
        }

        process_t* proc = get_current_process();
        if (proc && proc->pid > 2) {
#if IDT_PF_DIAG
            pf_str("[IDT] a terminar o processo...\n");
#endif
            terminate_current_process();
#if IDT_PF_DIAG
            pf_str("[IDT] terminate retornou (nao devia)\n");
#endif
        } else {
#if IDT_PF_DIAG
            pf_str("[IDT] pid<=2: halt\n");
#endif
            while (1) { __asm__ volatile("cli; hlt"); }
        }
    }
}

/* ============================================================================
   MONTAGEM DA IDT
============================================================================ */

void set_idt_gate(int n, uint64_t handler, uint8_t flags) {
    idt[n].base_low  = (uint16_t)(handler & 0xFFFF);
    idt[n].selector  = 0x08;
    idt[n].ist       = 0;
    idt[n].flags     = flags;
    idt[n].base_mid  = (uint16_t)((handler >> 16) & 0xFFFF);
    idt[n].base_high = (uint32_t)((handler >> 32) & 0xFFFFFFFF);
    idt[n].reserved  = 0;
}

void init_idt(void) {
    outb(0x20, 0x11); outb(0xA0, 0x11);
    outb(0x21, 0x20); outb(0xA1, 0x28);
    outb(0x21, 0x04); outb(0xA1, 0x02);
    outb(0x21, 0x01); outb(0xA1, 0x01);

    outb(0x21, 0xE8);
    outb(0xA1, 0xEF);

    uint64_t isr_pointers[32] = {
        (uint64_t)isr0,  (uint64_t)isr1,  (uint64_t)isr2,  (uint64_t)isr3,
        (uint64_t)isr4,  (uint64_t)isr5,  (uint64_t)isr6,  (uint64_t)isr7,
        (uint64_t)isr8,  (uint64_t)isr9,  (uint64_t)isr10, (uint64_t)isr11,
        (uint64_t)isr12, (uint64_t)isr13, (uint64_t)isr14, (uint64_t)isr15,
        (uint64_t)isr16, (uint64_t)isr17, (uint64_t)isr18, (uint64_t)isr19,
        (uint64_t)isr20, (uint64_t)isr21, (uint64_t)isr22, (uint64_t)isr23,
        (uint64_t)isr24, (uint64_t)isr25, (uint64_t)isr26, (uint64_t)isr27,
        (uint64_t)isr28, (uint64_t)isr29, (uint64_t)isr30, (uint64_t)isr31
    };

    for (int i = 0; i < 32; i++) {
        set_idt_gate(i, isr_pointers[i], 0x8E);
    }

    set_idt_gate(32,  (uint64_t)isr_timer,    0x8E);
    set_idt_gate(33,  (uint64_t)isr_keyboard, 0x8E);
    set_idt_gate(35,  (uint64_t)isr_serial2,  0x8E);
    set_idt_gate(36,  (uint64_t)isr_serial,   0x8E);
    set_idt_gate(43,  (uint64_t)isr_hda,      0x8E);
    set_idt_gate(44,  (uint64_t)isr_mouse,    0x8E);

    set_idt_gate(128, (uint64_t)syscall_int_handler, 0xEE);

    idtr_ptr.limit = (uint16_t)(sizeof(struct idt_entry) * 256) - 1;
    idtr_ptr.base = (uint64_t)&idt;

    __asm__ volatile("lidt %0" : : "m"(idtr_ptr));
    __asm__ volatile("sti");
}
