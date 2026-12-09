/**
 * ============================================================================
 * PROC.C - GERENCIAMENTO DE PROCESSOS (v4.2 - DSG EXPLICITO)
 * ============================================================================
 *
 * ---------------------------------------------------------------------------
 * NOVIDADE v4.2
 * ---------------------------------------------------------------------------
 * [NOVO] Dynamic Stack Growth com estado no PCB e validacao em O(1).
 *        stack_try_grow() decide se um #PF e crescimento legitimo da pilha
 *        ou ponteiro invalido, usando quatro criterios:
 *          - endereco na faixa permitida
 *          - abaixo do que ja esta mapeado (crescimento, nao proteccao)
 *          - perto do RSP actual (guarda contra ponteiro selvagem)
 *          - orcamento de paginas disponivel
 *
 * ---------------------------------------------------------------------------
 * CORRECOES v4.2
 * ---------------------------------------------------------------------------
 * [FIX 1] kill_process tinha TRES "return" no meio do K_TRY. Saim sem
 *         passar pelo K_EXCEPT, deixando slots empilhados em
 *         g_k_exception_sp. Com o tempo o push devolvia -1 e o corpo do
 *         K_TRY era PULADO — codigo sem proteccao. Foi a causa dos panics
 *         do EHCI. Agora saida UNICA via flag + break.
 *
 * [FIX 2] schedule: o laco de procura do proximo READY nao tinha guarda
 *         de NULL. Se head ficasse NULL a meio (cleanup concorrente),
 *         desreferenciava NULL. Agora verifica em cada passo.
 *
 * [FIX 3] process_cleanup_zombies: o "continue" apos libertar o no
 *         avancava curr mas nao ajustava prev correctamente em todos os
 *         caminhos. Reestruturado com prev explicito e sem continue.
 *
 * [FIX 4] get_process_info_list: escrevia directo no buffer do usuario.
 *         Agora monta em estrutura do kernel e copia com o CR3 do
 *         processo activo, restaurando no fim.
 *
 * ---------------------------------------------------------------------------
 * MANTIDO
 * ---------------------------------------------------------------------------
 * create_process com saida unica (sem return no meio do K_TRY).
 * Contexto de filesystem proprio (fs_ctx_t) inicializado apos o memset.
 * terminate_current_process apenas marca ZOMBIE; a memoria e devolvida
 * pelo task_b via process_cleanup_zombies, noutro contexto de CR3.
 * sys_sleep usa a frequencia real do PIT.
 * ============================================================================
 */

#include "drivers/proc.h"
#include "drivers/video.h"
#include "drivers/timer.h"
#include "util/string.h"
#include "include/elf.h"
#include "mem/heap.h"
#include "mem/vmm.h"
#include "mem/pmm.h"
#include "drivers/shell/shell_commands.h"
#include "drivers/keyboard.h"
#include "drivers/kernel_try.h"
#include "fs/fat32_file.h"

/* Seletores da GDT */
#define GDT_KERNEL_CODE 0x08
#define GDT_KERNEL_DATA 0x10
#define GDT_USER_CODE   0x1B
#define GDT_USER_DATA   0x23

/* ============================================================================
   DIAGNOSTICO DO DSG
   
   0 = silencioso
   1 = imprime cada crescimento e cada recusa no serial
   
   Ligar para investigar Page Faults em Ring 3. Mostra se o fault era
   crescimento legitimo ou nao, e porque foi recusado.
============================================================================ */
#define STACK_DIAG   1

/* ============================================================================
   GLOBAIS DE PROCESSOS E PONTE TASK_D <-> SYSCALL
============================================================================ */
process_t* head = NULL;
process_t* current_process = NULL;
process_t* foreground_process = NULL;
static uint64_t next_pid = 1;

volatile int g_exec_pending_flag = 0;
char g_pending_elf_path[128] = {0};
uint64_t g_last_exec_pid = 0;

extern void tss_set_stack(uint64_t stack);
extern void elf_unload_failed_pml4(uint64_t* pml4_phys);
extern uint64_t read_cr3(void);
extern void write_cr3(uint64_t cr3);
extern volatile uint64_t system_ticks;
extern uint32_t global_ui_color;

extern int term_cursor_x;
extern int term_cursor_y;
extern uint32_t term_color;

/* ============================================================================
   HELPERS
============================================================================ */

static void proc_print(const char* str) {
    if (!str) return;
    while (*str) terminal_putc(*str++);
}

#if STACK_DIAG
static void dsg_str(const char* s) { vga_print_string((char*)s, 0, 39); }
static void dsg_dec(uint64_t v) {
    char n[24];
    int_to_string((int)v, n);
    vga_print_string(n, 0, 39);
}
static void dsg_hex(uint64_t v) {
    char n[24];
    hex_to_string((uintptr_t)v, n);
    vga_print_string(n, 0, 39);
}
#endif

/* ============================================================================
   [1] INICIALIZACAO
============================================================================ */

void scheduler_init(void) {
    head = NULL;
    current_process = NULL;
    foreground_process = NULL;
    next_pid = 1;
    g_exec_pending_flag = 0;
    g_last_exec_pid = 0;
}

/* ============================================================================
   INFO DA PILHA PARA O RING 3
   
   Chamada pelo SYS_STACK_INFO. Preenche em estrutura do KERNEL e o
   dispatcher copia para o usuario — nunca escrevemos directo no buffer
   do app, porque o CR3 activo pode nao ser o dele.
============================================================================ */

int proc_get_stack_info(sys_stack_info_t* out) {
    if (!out) return 0;

    process_t* p = current_process;
    if (!p) return 0;

    out->pages         = p->stack_pages;
    out->growth_faults = p->stack_growth_faults;
    out->mapped_bottom = p->stack_mapped_bottom;
    out->max_bytes     = USER_STACK_MAX_BYTES;

    /* Ring 0 nao tem DSG: pilha fixa. Devolve os zeros, mas sinaliza
       sucesso para o caller poder mostrar "nao aplicavel". */
    return 1;
}

/* ============================================================================
   [2] DYNAMIC STACK GROWTH
   
   Chamada pelo handler de #PF quando o endereco pode estar na faixa da
   pilha do usuario. Valida em O(1) e mapeia uma pagina se for crescimento.
   
   Devolve 1 se cresceu (o handler retorna ao Ring 3 transparentemente),
   0 se nao e crescimento legitimo (o handler termina o processo).
   
   ---------------------------------------------------------------------------
   PORQUE CADA GUARDA EXISTE
   ---------------------------------------------------------------------------
   IN_RANGE     fora de [BOTTOM_LIMIT, TOP) nao e pilha — e outro mapa.
   
   IS_GROWTH    se addr >= mapped_bottom, a pagina JA esta mapeada. O fault
                e de proteccao (escrita em pagina read-only, por exemplo),
                nao de ausencia. Mapear outra vez nao resolveria.
   
   NEAR_RSP     um crescimento legitimo esta perto do ponteiro de pilha.
                Se addr estiver 1 MB abaixo do RSP, nao e a pilha a crescer:
                e um ponteiro selvagem que caiu na faixa. Sem esta guarda,
                um bug do app fazia o kernel alocar ate esgotar o PMM.
   
   HAS_BUDGET   limite duro de 8 MB. Estouro real de pilha deve terminar
                o processo, nao crescer para sempre.
============================================================================ */

int stack_try_grow(process_t* p, uint64_t fault_addr, uint64_t fault_rsp) {
    if (!p) return 0;
    if (p->privilege != RING3) return 0;

    /* processos criados antes desta versao podem ter o campo a zero */
    if (p->stack_mapped_bottom == 0) {
        p->stack_mapped_bottom = USER_STACK_TOP - USER_STACK_INIT_BYTES;
        p->stack_pages = USER_STACK_INIT_PAGES;
    }

    /* --- guarda 1: faixa --- */
    if (!STACK_ADDR_IN_RANGE(fault_addr)) {
#if STACK_DIAG
        dsg_str("[DSG] recusado: fora da faixa addr=");
        dsg_hex(fault_addr);
        dsg_str("\n");
#endif
        return 0;
    }

    /* --- guarda 2: e crescimento? --- */
    if (!STACK_IS_GROWTH(p, fault_addr)) {
#if STACK_DIAG
        dsg_str("[DSG] recusado: ja mapeado (fault de proteccao) addr=");
        dsg_hex(fault_addr);
        dsg_str(" bottom=");
        dsg_hex(p->stack_mapped_bottom);
        dsg_str("\n");
#endif
        return 0;
    }

    /* --- guarda 3: proximidade ao RSP --- */
    if (!STACK_NEAR_RSP(fault_addr, fault_rsp)) {
#if STACK_DIAG
        dsg_str("[DSG] recusado: longe do RSP addr=");
        dsg_hex(fault_addr);
        dsg_str(" rsp=");
        dsg_hex(fault_rsp);
        dsg_str(" delta=");
        dsg_dec(fault_rsp > fault_addr ? (fault_rsp - fault_addr) : 0);
        dsg_str("\n");
#endif
        return 0;
    }

    /* --- guarda 4: orcamento --- */
    if (!STACK_HAS_BUDGET(p)) {
#if STACK_DIAG
        dsg_str("[DSG] recusado: orcamento esgotado pid=");
        dsg_dec(p->pid);
        dsg_str(" paginas=");
        dsg_dec(p->stack_pages);
        dsg_str("\n");
#endif
        return 0;
    }

    /* --- mapeia a pagina do fault --- */
    uint64_t va = fault_addr & ~0xFFFULL;

    void* phys = pmm_alloc_block();
    if (!phys) {
#if STACK_DIAG
        dsg_str("[DSG] recusado: sem memoria fisica\n");
#endif
        return 0;
    }

    if (!vmm_map_user(p->cr3, va, (uint64_t)phys)) {
        pmm_free_block(phys);
#if STACK_DIAG
        dsg_str("[DSG] recusado: vmm_map_user falhou va=");
        dsg_hex(va);
        dsg_str("\n");
#endif
        return 0;
    }

    /* Zera a pagina. O va pertence ao espaco do processo, portanto
       precisamos do CR3 dele para escrever. O handler comutou para o
       CR3 do kernel — trocamos temporariamente e restauramos. */
    {
        uint64_t alvo   = p->cr3 & ~0xFFFULL;
        uint64_t antes  = read_cr3() & ~0xFFFULL;
        if (antes != alvo) write_cr3(alvo);
        memset((void*)va, 0, 4096);
        if (antes != alvo) write_cr3(antes);
    }

    p->stack_mapped_bottom = va;
    p->stack_pages++;
    p->stack_growth_faults++;

#if STACK_DIAG
    dsg_str("[DSG] cresceu pid=");
    dsg_dec(p->pid);
    dsg_str(" va=");
    dsg_hex(va);
    dsg_str(" paginas=");
    dsg_dec(p->stack_pages);
    dsg_str(" total=");
    dsg_dec(p->stack_growth_faults);
    dsg_str("\n");
#endif

    return 1;
}

void stack_report(process_t* p) {
    if (!p) return;
    vga_print_string("[STACK] pid=", 0, 39);
    char n[24];
    int_to_string((int)p->pid, n); vga_print_string(n, 0, 39);
    vga_print_string(" ", 0, 39);
    vga_print_string(p->name, 0, 39);
    vga_print_string(" bottom=", 0, 39);
    hex_to_string((uintptr_t)p->stack_mapped_bottom, n); vga_print_string(n, 0, 39);
    vga_print_string(" paginas=", 0, 39);
    int_to_string((int)p->stack_pages, n); vga_print_string(n, 0, 39);
    vga_print_string(" crescimentos=", 0, 39);
    int_to_string((int)p->stack_growth_faults, n); vga_print_string(n, 0, 39);
    vga_print_string("\n", 0, 39);
}

/* ============================================================================
   [3] LISTAGEM DE PROCESSOS
============================================================================ */

void list_processes(void) {
    K_TRY {
        process_t* curr = head;
        int safety_limit = 0;

        term_color = 0xFFFF00;
        terminal_print("\nPID  NAME          STATE       RING  RIP                CR3\n");
        terminal_print("---------------------------------------------------------------------------\n");
        term_color = 0xFFFFFFFF;

        while (curr != NULL && safety_limit < MAX_PROCESSES) {
            safety_limit++;

            draw_dec(term_cursor_x, term_cursor_y, curr->pid, term_color);

            term_cursor_x = 45;
            if (curr->name[0] >= 32 && curr->name[0] <= 126) terminal_print(curr->name);
            else terminal_print("Unknown");

            term_cursor_x = 140;
            if (curr->state == PROCESS_RUNNING) {
                term_color = 0x00FF00; terminal_print("Running ");
            } else if (curr->state == PROCESS_READY) {
                term_color = 0xCCCCCC; terminal_print("Ready   ");
            } else if (curr->state == PROCESS_SLEEPING) {
                term_color = 0xFFFF00; terminal_print("Sleeping");
            } else {
                term_color = 0xFF0000; terminal_print("Zombie  ");
            }
            term_color = 0xFFFFFFFF;

            term_cursor_x = 250;
            if (curr == current_process) {
                terminal_print("R0    [CURRENT]");
                term_cursor_x += 160;
            } else {
                interrupt_frame_t* frame = (interrupt_frame_t*)curr->stack_top;
                if ((uint64_t)frame > 0xFFFF800000000000ULL || (uint64_t)frame < 0x100000) {
                    terminal_print("R?    Invalid Stack");
                    term_cursor_x += 160;
                } else {
                    uint64_t saved_rip = frame->rip;
                    uint64_t saved_cs  = frame->cs;
                    int ring = (int)(saved_cs & 0x03);

                    terminal_print("R");
                    draw_dec(term_cursor_x, term_cursor_y, ring,
                             (ring == 3 ? 0x00FF00 : 0xFFFFFF));
                    term_cursor_x += 20;
                    draw_hex(term_cursor_x, term_cursor_y, saved_rip, 0xAAAAAA);
                    term_cursor_x += 150;
                }
            }

            draw_hex(term_cursor_x, term_cursor_y, curr->cr3, 0x00AAAA);
            terminal_print("\n");

            if (curr->next == curr) break;   /* auto-loop: lista corrompida */
            curr = curr->next;
        }

        extern int refresh_screen;
        refresh_screen = 1;
    }
    K_EXCEPT {
        vga_print_string("\n[PROC Error] Falha ao listar processos (lista/ponteiro corrompido)!", 0, 39);
    }
    K_END_TRY
}

/* ============================================================================
   [4] CRIACAO DE PROCESSOS
   
   Saida UNICA: nenhum return no meio do K_TRY. Os returns vazavam slots
   da pilha de proteccao e faziam o K_TRY ser pulado mais tarde.
============================================================================ */

uint64_t create_process(void (*entry_point)(), int privilege_level,
                        const char* name, uint64_t cr3) {
    uint64_t created_pid = (uint64_t)-1;

    K_TRY {
        void* raw = kmalloc(sizeof(process_t) + 15);
        if (!raw) {
            vga_print_string("\n[PROC ERROR] Falha ao alocar raw_mem_ptr!", 0, 39);
        } else {
            process_t* new_proc = (process_t*)(((uintptr_t)raw + 15) & ~0xFULL);
            memset(new_proc, 0, sizeof(process_t));
            new_proc->raw_mem_ptr = (uint64_t)raw;

            /* ---- contexto de filesystem (DEPOIS do memset) ---- */
            new_proc->fs.dev_id      = 0;
            new_proc->fs.dir_cluster = 2;
            new_proc->fs.valido      = 0;
            new_proc->fs.reservado   = 0;

            /* ==========================================================
               [NOVO v4.2] ESTADO DO DYNAMIC STACK GROWTH
               
               Ring 3: pilha cresce dinamicamente a partir do topo.
               Ring 0: pilha fixa de STACK_SIZE, campos a zero.
            ========================================================== */
            if (privilege_level == RING3) {
                new_proc->stack_mapped_bottom = USER_STACK_TOP - USER_STACK_INIT_BYTES;
                new_proc->stack_pages         = USER_STACK_INIT_PAGES;
            } else {
                new_proc->stack_mapped_bottom = 0;
                new_proc->stack_pages         = 0;
            }
            new_proc->stack_growth_faults = 0;

            /* ---- contexto FPU/SSE ---- */
            memset(new_proc->fpu_context, 0, 512);
            *(uint32_t*)&new_proc->fpu_context[24] = 0x1F80;   /* MXCSR */
            *(uint16_t*)&new_proc->fpu_context[0]  = 0x037F;   /* FCW */

            new_proc->pid = next_pid++;
            strncpy(new_proc->name, name, MAX_PROCESS_NAME - 1);
            new_proc->name[MAX_PROCESS_NAME - 1] = '\0';
            new_proc->privilege = privilege_level;
            new_proc->state = PROCESS_READY;

            if (current_process != NULL) new_proc->parent_pid = current_process->pid;
            else                         new_proc->parent_pid = 0;

            new_proc->is_foreground = 0;
            new_proc->cr3 = (cr3 == 0) ? (read_cr3() & ~0xFFFULL)
                                       : (cr3 & ~0xFFFULL);

            void* kernel_stack = kmalloc(STACK_SIZE);
            if (!kernel_stack) {
                vga_print_string("\n[PROC ERROR] Falha ao alocar kernel_stack!", 0, 39);
                kfree(raw);
            } else {
                new_proc->stack_mem = kernel_stack;

                uint64_t kstack_top =
                    (uint64_t)((uint8_t*)kernel_stack + STACK_SIZE) & ~15ULL;

                interrupt_frame_t* frame =
                    (interrupt_frame_t*)(kstack_top - sizeof(interrupt_frame_t));
                memset(frame, 0, sizeof(interrupt_frame_t));

                frame->rflags = 0x202;                  /* IF=1 */
                frame->rip    = (uint64_t)entry_point;

                int priv_ok = 1;

                if (privilege_level == RING3) {
                    frame->cs  = GDT_USER_CODE;
                    frame->ss  = GDT_USER_DATA;
                    frame->rsp = USER_STACK_TOP;
                } else if (privilege_level == RING0) {
                    frame->cs  = GDT_KERNEL_CODE;
                    frame->ss  = GDT_KERNEL_DATA;
                    frame->rsp = kstack_top;
                } else {
                    vga_print_string("\n[PROC ERROR] Privilege level invalido!", 0, 39);
                    kfree(kernel_stack);
                    kfree(raw);
                    priv_ok = 0;
                }

                if (priv_ok) {
                    new_proc->stack_top = (uint64_t)frame;

                    __asm__ volatile("cli");
                    new_proc->next = head;
                    head = new_proc;
                    if (current_process == NULL) current_process = new_proc;
                    __asm__ volatile("sti");

                    created_pid = new_proc->pid;

                    {
                        char n[24];
                        vga_print_string("\n[PROC] criado pid=", 0, 39);
                        int_to_string((int)created_pid, n); vga_print_string(n, 0, 39);
                        vga_print_string(" ring=", 0, 39);
                        int_to_string(privilege_level, n); vga_print_string(n, 0, 39);
                        vga_print_string(" ", 0, 39);
                        vga_print_string(new_proc->name, 0, 39);
                    }
                }
            }
        }
    }
    K_EXCEPT {
        vga_print_string("\n[PROC CRITICAL] Excecao em create_process!", 0, 39);
        created_pid = (uint64_t)-1;
    }
    K_END_TRY

    return created_pid;
}

/* ============================================================================
   [5] AGENDADOR
   
   [FIX v4.2] Guardas de NULL no laco de procura. Se head ficar NULL a
   meio (cleanup concorrente), o laco antigo desreferenciava NULL.
============================================================================ */

uint64_t schedule(uint64_t current_rsp) {
    if (head == NULL) return current_rsp;

    uint64_t next_rsp = current_rsp;

    K_TRY {
        /* ---- 1. acorda os que dormem ---- */
        process_t* scan = head;
        uint32_t scan_guard = 0;
        while (scan != NULL && scan_guard < MAX_PROCESSES) {
            scan_guard++;
            if (scan->state == PROCESS_SLEEPING) {
                if (system_ticks >= scan->wake_up_time) {
                    scan->state = PROCESS_READY;
                }
            }
            if (scan->next == scan) break;   /* auto-loop */
            scan = scan->next;
        }

        /* ---- 2. salva o contexto actual ---- */
        if (current_process != NULL) {
            current_process->stack_top = current_rsp;

            if (current_process->state > PROCESS_ZOMBIE) {
                if (((uintptr_t)current_process->fpu_context & 0xF) == 0) {
                    __asm__ volatile("fxsave %0" : "=m" (current_process->fpu_context));
                }
            }
            if (current_process->state == PROCESS_RUNNING) {
                current_process->state = PROCESS_READY;
            }
        }

        /* ---- 3. escolhe o proximo READY (round-robin) ---- */
        process_t* next_proc = (current_process && current_process->next)
                             ? current_process->next : head;

        if (next_proc == NULL) next_proc = head;

        process_t* start_proc = next_proc;
        uint32_t voltas = 0;

        /* [FIX] guarda de NULL em cada passo, e limite de voltas */
        while (next_proc != NULL && next_proc->state != PROCESS_READY) {
            if (++voltas > MAX_PROCESSES) break;
            next_proc = (next_proc->next) ? next_proc->next : head;
            if (next_proc == start_proc) break;   /* volta completa */
        }

        /* fallback: ninguem pronto */
        if (next_proc == NULL || next_proc->state != PROCESS_READY) {
            if (current_process && current_process->state == PROCESS_READY) {
                next_proc = current_process;
            } else {
                next_proc = head;
            }
        }

        if (next_proc == NULL) {
            /* lista vazia: mantem o stack actual */
            next_rsp = current_rsp;
        } else {
            /* ---- 4. prepara o contexto seleccionado ---- */
            current_process = next_proc;
            current_process->state = PROCESS_RUNNING;

            uint64_t next_cr3 = current_process->cr3 & ~0xFFFULL;
            if (next_cr3 != 0) {
                if ((read_cr3() & ~0xFFFULL) != next_cr3) {
                    write_cr3(next_cr3);
                }
            }

            if (((uintptr_t)current_process->fpu_context & 0xF) == 0) {
                __asm__ volatile("fxrstor %0" : : "m" (current_process->fpu_context));
            }

            if (current_process->stack_mem != NULL) {
                uint64_t kstack_for_cpu =
                    (uint64_t)((uint8_t*)current_process->stack_mem + STACK_SIZE);
                tss_set_stack(kstack_for_cpu);
            }

            next_rsp = current_process->stack_top;
        }
    }
    K_EXCEPT {
        vga_print_string("\n[PROC CRITICAL] Excecao no Schedule! Mantendo stack atual.", 0, 39);
        next_rsp = current_rsp;
    }
    K_END_TRY

    return next_rsp;
}

/* ============================================================================
   [6] ENCERRAMENTO
   
   Apenas marca ZOMBIE e cede a CPU. A memoria fisica e devolvida pelo
   task_b via process_cleanup_zombies, que corre noutro contexto de CR3.
   
   NAO chamar elf_unload_failed_pml4 aqui: aquela funcao tem a guarda
   "if (pml4_phys == read_cr3()) return;" e retornaria sem libertar nada,
   porque o CR3 ainda aponta para estas tabelas.
============================================================================ */

void terminate_current_process(void) {
    if (current_process == NULL || current_process->pid <= 1) {
        proc_print("\n[Erro] Tentativa de fechar processo vital do Kernel!\n");
        return;
    }

    K_TRY {
        __asm__ volatile("cli");

        current_process->state = PROCESS_ZOMBIE;

        proc_print("\n[Kernel] Processo isolado para descarte: ");
        proc_print(current_process->name);
        proc_print("\n");

#if STACK_DIAG
        if (current_process->privilege == RING3) {
            stack_report(current_process);
        }
#endif

        __asm__ volatile("int $0x20");
        __asm__ volatile("sti");
    }
    K_EXCEPT {
        vga_print_string("\n[PROC Fault] Excecao em terminate_current_process!", 0, 39);
    }
    K_END_TRY

    while (1) { __asm__ volatile("hlt"); }
}

/* ============================================================================
   [7] LIMPEZA DE ZUMBIS
   
   [FIX v4.2] Reestruturado sem "continue". O avanco de curr e prev e
   explicito em ambos os caminhos, para nao saltar nos.
============================================================================ */

void process_cleanup_zombies(void) {
    K_TRY {
        process_t* curr = head;
        process_t* prev = NULL;
        uint64_t kernel_cr3 = read_cr3() & ~0xFFFULL;
        uint32_t guard = 0;

        while (curr != NULL && guard < MAX_PROCESSES) {
            guard++;

            int deve_apagar = (curr->state == PROCESS_ZOMBIE) &&
                              (curr != current_process) &&
                              (curr->pid > 1);

            if (!deve_apagar) {
                prev = curr;
                curr = curr->next;
            } else {
                process_t* to_delete = curr;
                process_t* proximo   = curr->next;

                /* desencaixa da lista */
                if (prev == NULL) head = proximo;
                else              prev->next = proximo;

                /* devolve as tabelas de paginas, se nao forem as activas */
                if (to_delete->cr3 != 0 &&
                    (to_delete->cr3 & ~0xFFFULL) != kernel_cr3) {
                    elf_unload_failed_pml4((uint64_t*)(to_delete->cr3 & ~0xFFFULL));
                }

                if (to_delete->stack_mem != NULL) {
                    kfree(to_delete->stack_mem);
                    to_delete->stack_mem = NULL;
                }

                if (to_delete->raw_mem_ptr != 0) {
                    kfree((void*)(uintptr_t)to_delete->raw_mem_ptr);
                } else {
                    kfree(to_delete);
                }

                /* prev mantem-se; curr avanca para o proximo */
                curr = proximo;
            }
        }
    }
    K_EXCEPT {
        vga_print_string("\n[PROC Fault] Excecao capturada em process_cleanup_zombies!", 0, 39);
    }
    K_END_TRY
}

/* ============================================================================
   [8] KILL
   
   [FIX v4.2] Os tres "return" no meio do K_TRY foram eliminados.
   Saim sem passar pelo K_EXCEPT e deixavam slots empilhados — o mesmo
   bug que causou os panics do EHCI. Agora saida unica.
============================================================================ */

int kill_process(uint64_t pid) {
    if (pid <= 3) {
        proc_print("\n[Kernel Erro] Tentativa de matar processo vital ou protegido!\n");
        return -1;
    }

    int result = -1;
    int sou_eu = 0;

    K_TRY {
        __asm__ volatile("cli");

        process_t* target = find_process_by_pid(pid);

        if (target == NULL) {
            result = -1;
        } else if (target->state == PROCESS_ZOMBIE) {
            result = 0;
        } else {
            target->state = PROCESS_ZOMBIE;

            proc_print("\n[Kernel] Processo finalizado via SYS_KILL: ");
            proc_print(target->name);
            proc_print("\n");

            if (target->is_foreground) {
                process_t* pai = find_process_by_pid(target->parent_pid);
                if (pai) {
                    pai->is_foreground = 1;
                    foreground_process = pai;
                }
            }

            sou_eu = (target == get_current_process());
            result = 0;
        }

        __asm__ volatile("sti");
    }
    K_EXCEPT {
        vga_print_string("\n[PROC Fault] Excecao capturada em kill_process!", 0, 39);
        __asm__ volatile("sti");
        result = -1;
        sou_eu = 0;
    }
    K_END_TRY

    /* Fora do K_TRY: se o alvo somos nós, cedemos e nao voltamos.
       Fazer isto dentro do bloco protegido deixaria o slot activo. */
    if (sou_eu) {
        force_reschedule();
        while (1) { __asm__ volatile("hlt"); }
    }

    if (result == 0) {
        force_reschedule();
    }

    return result;
}

/* ============================================================================
   [9] CONSULTAS E SYSCALLS
============================================================================ */

void force_reschedule(void) {
    __asm__ volatile("int $0x20");
}

void sys_sleep(uint64_t ms) {
    if (ms == 0 || current_process == NULL) return;

    K_TRY {
        __asm__ volatile("cli");

        /* Usa a frequencia REAL do PIT. Arredonda para cima para
           garantir pelo menos o tempo pedido. */
        uint64_t hz = timer_get_frequency();
        if (hz == 0) hz = 100;
        uint64_t ticks_to_wait = (ms * hz + 999) / 1000;
        if (ticks_to_wait == 0) ticks_to_wait = 1;

        current_process->wake_up_time = timer_get_ticks() + ticks_to_wait;
        current_process->state = PROCESS_SLEEPING;

        __asm__ volatile("int $0x20");
        __asm__ volatile("sti");
    }
    K_EXCEPT {
        vga_print_string("\n[PROC Fault] Excecao em sys_sleep!", 0, 39);
        __asm__ volatile("sti");
    }
    K_END_TRY
}

process_t* find_process_by_pid(uint64_t pid) {
    process_t* found = NULL;

    K_TRY {
        process_t* curr = head;
        uint32_t guard = 0;
        while (curr != NULL && guard < MAX_PROCESSES) {
            guard++;
            if (curr->pid == pid) { found = curr; break; }
            if (curr->next == curr) break;
            curr = curr->next;
        }
    }
    K_EXCEPT {
        found = NULL;
    }
    K_END_TRY

    return found;
}

process_t* get_current_process(void) {
    return current_process;
}

uint64_t get_current_pid(void) {
    return current_process ? current_process->pid : 0;
}

uint64_t sys_get_param(uint64_t id) {
    switch (id) {
        case 0: return current_process ? current_process->pid : 0;
        case 1: return system_ticks;
        case 2: return current_process ? (uint64_t)current_process->privilege : 0;
        /* [NOVO] diagnostico do DSG acessivel do Ring 3 */
        case 3: return current_process ? current_process->stack_pages : 0;
        case 4: return current_process ? current_process->stack_growth_faults : 0;
        case 5: return current_process ? current_process->stack_mapped_bottom : 0;
        default: return 0;
    }
}

int sys_set_param(uint64_t id, uint64_t value) {
    switch (id) {
        case 100:
            global_ui_color = (uint32_t)value;
            return 0;
        default:
            return -1;
    }
}

/* ============================================================================
   [10] LISTA PARA O TASK MANAGER
   
   [FIX v4.2] Monta em estrutura do kernel e copia com o CR3 do processo
   garantido. Antes escrevia directo no buffer do usuario, dependendo do
   CR3 activo ser o dele — o que nem sempre e verdade se houve preempcao.
============================================================================ */

int get_process_info_list(TProcessInfo* user_buffer, int max_items) {
    if (!user_buffer || max_items <= 0) return 0;
    if (max_items > 64) max_items = 64;

    int count = 0;

    K_TRY {
        /* buffer temporario no heap do kernel (visivel em qualquer CR3) */
        TProcessInfo* kbuf = (TProcessInfo*)kmalloc(sizeof(TProcessInfo) * (size_t)max_items);
        if (!kbuf) {
            count = -1;
        } else {
            process_t* curr = head;
            uint32_t guard = 0;

            while (curr != NULL && count < max_items && guard < MAX_PROCESSES) {
                guard++;

                if (curr->state == PROCESS_ZOMBIE) {
                    curr = curr->next;
                    continue;
                }

                kbuf[count].pid   = curr->pid;
                kbuf[count].state = curr->state;
                kbuf[count].cr3   = curr->cr3;

                for (int i = 0; i < 15; i++) {
                    kbuf[count].name[i] = curr->name[i];
                    if (curr->name[i] == '\0') break;
                }
                kbuf[count].name[15] = '\0';

                count++;
                if (curr->next == curr) break;
                curr = curr->next;
            }

            /* copia para o usuario com o CR3 dele activo */
            if (count > 0) {
                process_t* me = current_process;
                uint64_t antes = read_cr3() & ~0xFFFULL;
                uint64_t alvo  = me ? (me->cr3 & ~0xFFFULL) : antes;

                if (alvo != 0 && antes != alvo) write_cr3(alvo);
                memcpy(user_buffer, kbuf, sizeof(TProcessInfo) * (size_t)count);
                if (alvo != 0 && antes != alvo) write_cr3(antes);
            }

            kfree(kbuf);
        }
    }
    K_EXCEPT {
        vga_print_string("\n[PROC Fault] Buffer do usuario invalido em get_process_info_list!", 0, 39);
        count = -1;
    }
    K_END_TRY

    return count;
}
