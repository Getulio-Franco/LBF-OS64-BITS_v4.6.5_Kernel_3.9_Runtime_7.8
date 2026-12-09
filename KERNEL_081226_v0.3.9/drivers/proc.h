/**
 * ============================================================================
 * PROC.H - GERENCIAMENTO DE PROCESSOS (PCB) - V4.2 (DSG EXPLICITO)
 * ============================================================================
 *
 * ---------------------------------------------------------------------------
 * NOVIDADE v4.2: ESTADO DO DYNAMIC STACK GROWTH NO PCB
 * ---------------------------------------------------------------------------
 * Ate aqui o DSG existia apenas como macros de limite. O handler de
 * Page Fault nao tinha como saber quanto da pilha ja estava mapeado,
 * nem validar rapidamente se um endereco era crescimento legitimo.
 *
 * Agora o process_t guarda:
 *   stack_mapped_bottom  ate onde a pilha esta mapeada (desce ao crescer)
 *   stack_pages          quantas paginas foram mapeadas
 *   stack_growth_faults  contador de crescimentos (diagnostico)
 *
 * Com isto o handler decide em O(1):
 *   - endereco dentro da faixa permitida?
 *   - endereco abaixo do que ja esta mapeado (crescimento) ou acima (lixo)?
 *   - perto enough do RSP actual? (guarda contra ponteiro selvagem)
 *   - ainda ha orcamento de paginas?
 *
 * ---------------------------------------------------------------------------
 * COMO O DSG FUNCIONA
 * ---------------------------------------------------------------------------
 * A pilha do usuario vive em [USER_STACK_BOTTOM_LIMIT, USER_STACK_TOP).
 * Cresce PARA BAIXO. No arranque mapeamos USER_STACK_INIT_PAGES (24 KB)
 * immediately abaixo do topo.
 *
 * Quando o programa escreve abaixo do mapeado:
 *   1. #PF com cr2 na faixa da pilha
 *   2. handler valida (macros abaixo)
 *   3. aloca pagina fisica, mapeia em cr2 & ~0xFFF
 *   4. actualiza stack_mapped_bottom e stack_pages
 *   5. retorna — o programa continua sem saber
 *
 * Se o endereco for abaixo do limite, ou muito acima do RSP, ou o
 * orcamento esgotar: NAO e crescimento. E estouro ou ponteiro invalido,
 * e o processo deve terminar.
 * ============================================================================
 */

#ifndef PROC_H
#define PROC_H

#include <stdint.h>
#include <stdbool.h>

/* ============================================================================
   FRAME DE INTERRUPCAO (pilha x86_64 do kernel)
   
   Offsets apos PUSH_ALL (15 regs), confirmados por medicao:
     r15=0 r14=8 r13=16 r12=24 r11=32 r10=40 r9=48 r8=56
     rbp=64 rdi=72 rsi=80 rdx=88 rcx=96 rbx=104 rax=112
     int_no=120 err_code=128 rip=136 cs=144 rflags=152 rsp=160 ss=168
   
   ATENCAO: arg4 da syscall vem de [rsp+40] (R10), nao de [rsp+96] (RCX).
============================================================================ */
typedef struct {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rdi, rsi, rbp, rbx, rdx, rcx, rax;
    uint64_t int_no, err_code;
    uint64_t rip, cs, rflags, rsp, ss;
} interrupt_frame_t;

/* Exportada para o Ring 3 (Task Manager) */
typedef struct {
    uint64_t pid;
    char name[16];
    uint32_t state;
    uint64_t cr3;
} TProcessInfo;

/* ============================================================================
   MEMORIA E LIMITES
============================================================================ */
#define STACK_SIZE        8192      /* pilha do KERNEL, por processo */
#define MAX_PROCESS_NAME  32
#define MAX_PROCESSES     64

/* ============================================================================
   PILHA DO USUARIO — DYNAMIC STACK GROWTH
   
   Topo canonico seguro, muito abaixo do limite proibido.
   A pilha cresce PARA BAIXO a partir do topo.
============================================================================ */
#define USER_STACK_TOP          0x00007FFFF0000000ULL

/* Tamanho inicial: 6 paginas = 24 KB */
#define USER_STACK_INIT_PAGES   6
#define USER_STACK_INIT_BYTES   (USER_STACK_INIT_PAGES * 4096)

/* Limite maximo: 8 MB = 2048 paginas */
#define USER_STACK_MAX_BYTES    (8 * 1024 * 1024)
#define USER_STACK_MAX_PAGES    (USER_STACK_MAX_BYTES / 4096)
#define USER_STACK_BOTTOM_LIMIT (USER_STACK_TOP - USER_STACK_MAX_BYTES)

/* ---------------------------------------------------------------------------
   GUARDA DE PROXIMIDADE AO RSP
   
   Um crescimento legitimo esta PERTO do ponteiro de pilha actual. Se o
   endereco do fault estiver muito abaixo do RSP, nao e crescimento — e
   um ponteiro selvagem que por acaso caiu na faixa da pilha.
   
   Sem esta guarda, um bug do app fazia o kernel alocar paginas
   indefinidamente ate esgotar a memoria fisica.
   
   64 KB de folga: cobre qualquer frame local razoavel, incluindo os
   buffers de 32 KB que o xcopy usa (mas esses sao kmalloc, nao pilha).
--------------------------------------------------------------------------- */
#define USER_STACK_GUARD_BYTES  (64 * 1024)

/* ---------------------------------------------------------------------------
   MACROS DE VALIDACAO DO DSG
   
   Usadas pelo handler de Page Fault. Todas em O(1), sem consultar o VMM.
--------------------------------------------------------------------------- */

/* O endereco esta na faixa permitida para a pilha? */
#define STACK_ADDR_IN_RANGE(a) \
    (((uint64_t)(a)) >= USER_STACK_BOTTOM_LIMIT && \
     ((uint64_t)(a)) <  USER_STACK_TOP)

/* E crescimento (abaixo do que ja esta mapeado)? */
#define STACK_IS_GROWTH(p, a) \
    (((uint64_t)(a)) < (p)->stack_mapped_bottom)

/* Esta perto enough do RSP actual? (guarda contra ponteiro selvagem) */
#define STACK_NEAR_RSP(a, rsp) \
    (((uint64_t)(a) + USER_STACK_GUARD_BYTES) >= (uint64_t)(rsp))

/* Ainda ha orcamento de paginas? */
#define STACK_HAS_BUDGET(p) \
    ((p)->stack_pages < USER_STACK_MAX_PAGES)

/* Validacao completa: pode crescer? */
#define STACK_CAN_GROW(p, a, rsp) \
    (STACK_ADDR_IN_RANGE(a) && \
     STACK_IS_GROWTH(p, a)  && \
     STACK_NEAR_RSP(a, rsp) && \
     STACK_HAS_BUDGET(p))

/* ============================================================================
   ESTADOS, RINGS E SINAIS
============================================================================ */
#define PROCESS_ZOMBIE    0
#define PROCESS_READY     1
#define PROCESS_RUNNING   2
#define PROCESS_SLEEPING  3
#define PROCESS_WAITING   4

#define PROCESS_DEAD      PROCESS_ZOMBIE
#define PROCESS_ALIVE     PROCESS_READY

#define RING0             0
#define RING3             3

#define SIG_EVENT_MOUSE     (1 << 0)
#define SIG_EVENT_KEYBOARD  (1 << 1)
#define SIG_EVENT_TERMINATE (1 << 2)
#define SIG_EVENT_IPC       (1 << 3)

/* ============================================================================
   CONTEXTO DE FILESYSTEM POR PROCESSO
   
   Cada processo tem a sua unidade e o seu diretorio. As globais do FAT32
   sao apenas espelho de compatibilidade para o terminal texto (Ring 0).
============================================================================ */
typedef struct {
    uint8_t  dev_id;        /* 0=SATA/C:, 1=USB/D:, 2=USB/E: */
    uint8_t  valido;        /* 0 = ainda nao fez bind */
    uint16_t reservado;
    uint32_t dir_cluster;   /* cwd proprio deste processo */
} fs_ctx_t;

/* ============================================================================
   BLOCO DE CONTROLE DE PROCESSO
============================================================================ */
typedef struct process {
    uint64_t pid;
    char     name[MAX_PROCESS_NAME];

    union {
        uint64_t cr3;
        uint64_t pml4_physical;
    };

    uint64_t heap_end;          /* malloc / sys_sbrk */
    uint64_t stack_top;         /* RSP salvo -> interrupt_frame_t */
    void*    stack_mem;         /* base da pilha do KERNEL, para kfree */
    int      privilege;
    int      state;
    uint64_t wake_up_time;
    int      is_foreground;
    uint64_t parent_pid;
    uint64_t pending_signals;
    void*    message_queue;
    struct process* next;
    uint64_t raw_mem_ptr;
    uint64_t exec_result;

    /* Contexto de filesystem proprio */
    fs_ctx_t fs;

    /* ==========================================================
       [NOVO v4.2] ESTADO DO DYNAMIC STACK GROWTH
       
       Inicializado em create_process / create_elf_process:
         stack_mapped_bottom = USER_STACK_TOP - USER_STACK_INIT_BYTES
         stack_pages         = USER_STACK_INIT_PAGES
         stack_growth_faults = 0
       
       Para processos Ring 0 estes campos ficam a zero: a pilha do
       kernel e fixa (STACK_SIZE), nao cresce dinamicamente.
    ========================================================== */
    uint64_t stack_mapped_bottom;   /* limite inferior ja mapeado */
    uint32_t stack_pages;           /* paginas mapeadas ate agora */
    uint32_t stack_growth_faults;   /* quantas vezes cresceu (diag) */

    uint8_t  fpu_context[512] __attribute__((aligned(16)));
} process_t;

/* ============================================================================
   INFO DA PILHA DO PROCESSO — SYS_STACK_INFO (97)
   
   Espelho de proc_stack_info_t em drivers/proc.h.
   4 campos de 64 bits = 32 bytes, sem padding.
   
   Preenchida pelo kernel via proc_get_stack_info(). O dispatcher copia
   campo a campo para esta estrutura no Ring 3.
============================================================================ */
typedef struct {
    uint64_t pages;          /* paginas mapeadas actualmente */
    uint64_t growth_faults;  /* quantas vezes cresceu via #PF */
    uint64_t mapped_bottom;  /* limite inferior ja mapeado */
    uint64_t max_bytes;      /* orcamento total (USER_STACK_MAX_BYTES) */
} sys_stack_info_t;

/* ============================================================================
   GLOBAIS
============================================================================ */
extern process_t* head;
extern process_t* current_process;
extern process_t* foreground_process;

extern volatile int g_exec_pending_flag;
extern char g_pending_elf_path[128];
extern uint64_t g_last_exec_pid;

/* ============================================================================
   INTERFACE
============================================================================ */

void scheduler_init(void);
uint64_t create_process(void (*entry_point)(), int privilege_level,
                        const char* name, uint64_t cr3);
uint64_t create_elf_process(const char* path);
void terminate_current_process(void);

uint64_t schedule(uint64_t current_rsp);
void force_reschedule(void);
process_t* get_current_process(void);
process_t* find_process_by_pid(uint64_t pid);
int kill_process(uint64_t pid);
void list_processes(void);

uint64_t sys_get_param(uint64_t id);
int sys_set_param(uint64_t id, uint64_t value);
void sys_sleep(uint64_t ms);
uint64_t get_current_pid(void);
int get_process_info_list(TProcessInfo* user_buffer, int max_items);
void process_cleanup_zombies(void);

/* ---------------------------------------------------------------------------
   [NOVO] API DO DSG
   
   stack_try_grow: chamada pelo handler de #PF. Valida e mapeia uma pagina.
                   Devolve 1 se cresceu, 0 se nao e crescimento legitimo.
   
   stack_report:   diagnostico do estado da pilha de um processo.
--------------------------------------------------------------------------- */
int  stack_try_grow(process_t* p, uint64_t fault_addr, uint64_t fault_rsp);
void stack_report(process_t* p);

/* Preenche out com o estado da pilha do processo actual.
   Devolve 1 se valido, 0 se nao ha processo ou e Ring 0. */
int proc_get_stack_info(sys_stack_info_t* out);

#endif /* PROC_H */
