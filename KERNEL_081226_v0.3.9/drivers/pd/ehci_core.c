/**
 * ============================================================================
 * EHCI_CORE.C - USB 2.0 HOST CONTROLLER (v3.6)
 * ============================================================================
 *
 * Correções principais:
 *
 * 1. Bloco DMA fixo em 0x04000000 e head em 0x04001000.
 *    Não usa mais pmm_alloc_block + vmm_map_area no caminho do EHCI.
 *
 * 2. Contexto blindado:
 *    - salva RFLAGS;
 *    - cli antes de trocar CR3;
 *    - troca para PML4_ADDR;
 *    - restaura CR3;
 *    - restaura RFLAGS.
 *
 * 3. ehci_bus_ready():
 *    bringup físico completo, idempotente, próprio para ser chamado no boot
 *    ou por syscall controlada.
 *
 * 4. ehci_ler_identificacao_addr(new_addr):
 *    permite enumerar com endereço USB parametrizado.
 *
 * 5. lock/unlock preservam RFLAGS, não fazem sti cego.
 *
 * 6. Transferência de controle com saída única.
 * ============================================================================
 */

#include "ehci_core.h"
#include "ehci_pci.h"
#include "../video.h"
#include "../proc.h"
#include "../../util/string.h"
#include "../../mem/pmm.h"
#include "../../mem/vmm.h"

extern volatile ehci_regs_t* ehci_regs;
extern uintptr_t ehci_base_virt;

/* ============================================================================
   [1] RESERVA FÍSICA FIXA
============================================================================ */

#define EHCI_DMA_WORK_PHYS   0x04000000ULL   /* 64 MB */
#define EHCI_DMA_HEAD_PHYS   0x04001000ULL   /* 64 MB + 4 KB */

/* ============================================================================
   [2] ESTADO GLOBAL
============================================================================ */

ehci_qh_t* async_head_virt = NULL;
static uint32_t async_head_phys = 0;

static char str_buf[32];

static void*    g_bloco_virt = NULL;
static uint32_t g_bloco_phys = 0;

static int     g_bus_ready = 0;
static int     g_bus_tried = 0;
static uint8_t g_bus_addr  = 0;

/* ============================================================================
   [3] CONTEXTO BLINDADO
============================================================================ */

typedef struct {
    uint64_t cr3_antes;
    uint64_t flags;
} ehci_ctx_t;

static inline ehci_ctx_t ehci_ctx_begin(void) {
    ehci_ctx_t c;

    __asm__ volatile(
        "pushfq\n\t"
        "pop %0\n\t"
        "cli"
        : "=r"(c.flags)
        :
        : "memory"
    );

    uint64_t antes = read_cr3() & ~0xFFFULL;

    if (antes != (uint64_t)PML4_ADDR) {
        write_cr3((uint64_t)PML4_ADDR);
        c.cr3_antes = antes;
    } else {
        c.cr3_antes = 0;
    }

    return c;
}

static inline void ehci_ctx_end(ehci_ctx_t c) {
    if (c.cr3_antes) {
        write_cr3(c.cr3_antes);
    }

    __asm__ volatile(
        "push %0\n\t"
        "popfq"
        :
        : "r"(c.flags)
        : "memory", "cc"
    );
}

/* ============================================================================
   [4] PROTÓTIPOS INTERNOS / COMPATIBILIDADE
============================================================================ */

int ehci_dma_alloc(void);
int ehci_dma_get(uint32_t* out_phys, void** out_virt);

int ehci_async_lock(void);
void ehci_async_unlock(void);

void ehci_wait_ms(uint32_t ms);

int ehci_core_init(void);
int ehci_detectar_dispositivos(void);
int ehci_reset_porta(uint8_t porta_idx);
int ehci_reset_porta_idx(uint8_t porta_idx);
int ehci_init_async_list(void);

int ehci_enviar_controle(uint8_t addr, usb_setup_packet_t* setup,
                         void* data_buf, uint16_t data_len);

int ehci_set_address(uint8_t old_addr, uint8_t new_addr);
int ehci_ler_identificacao(void);
int ehci_ler_identificacao_addr(uint8_t new_addr);

int ehci_bus_ready(void);
void ehci_bus_retry(void);
uint8_t ehci_bus_addr(void);

/* ============================================================================
   [5] BLOCO PERMANENTE DE DMA
============================================================================ */

int ehci_dma_alloc(void) {
    if (g_bloco_virt) return 1;

    ehci_ctx_t ctx = ehci_ctx_begin();

    g_bloco_phys = (uint32_t)EHCI_DMA_WORK_PHYS;
    g_bloco_virt = (void*)(uintptr_t)EHCI_DMA_WORK_PHYS;

    /* Reserva as páginas para o PMM não entregar a outro subsistema. */
    pmm_mark_block((void*)(uintptr_t)EHCI_DMA_WORK_PHYS);
    pmm_mark_block((void*)(uintptr_t)EHCI_DMA_HEAD_PHYS);

    memset(g_bloco_virt, 0, 4096);

    int mapped = vmm_is_mapped((uint64_t)g_bloco_phys);

    ehci_ctx_end(ctx);

    {
        char n[24];
        vga_print_string("EHCI_DMA: fixo phys=0x", 0, 39);
        hex_to_string(g_bloco_phys, n);
        vga_print_string(n, 0, 39);

        vga_print_string(" mapped=", 0, 39);
        int_to_string(mapped, n);
        vga_print_string(n, 0, 39);

        vga_print_string("\nEHCI_DMA: bloco pronto\n", 0, 39);
    }

    return 1;
}

int ehci_dma_get(uint32_t* out_phys, void** out_virt) {
    if (!g_bloco_virt) return 0;

    if (out_phys) *out_phys = g_bloco_phys;
    if (out_virt) *out_virt = g_bloco_virt;

    return 1;
}

/* ============================================================================
   [6] TRAVA DO BLOCO COMPARTILHADO
============================================================================ */

#define EHCI_LOCK_MAX_TENTATIVAS  200000UL

static volatile int      g_lock = 0;
static volatile uint64_t g_owner = 0;
static volatile uint64_t g_lock_falhas = 0;

int ehci_async_lock(void) {
    uint64_t me = get_current_pid();
    uint32_t t = 0;

    while (1) {
        uint64_t f;

        __asm__ volatile(
            "pushfq\n\t"
            "pop %0\n\t"
            "cli"
            : "=r"(f)
            :
            : "memory"
        );

        if (g_lock == 0) {
            g_lock = 1;
            g_owner = me;

            __asm__ volatile(
                "push %0\n\t"
                "popfq"
                :
                : "r"(f)
                : "memory", "cc"
            );

            return 1;
        }

        __asm__ volatile(
            "push %0\n\t"
            "popfq"
            :
            : "r"(f)
            : "memory", "cc"
        );

        if (f & (1ULL << 9)) {
            force_reschedule();
        }

        if (++t > EHCI_LOCK_MAX_TENTATIVAS) {
            g_lock_falhas++;
            return 0;
        }
    }
}

void ehci_async_unlock(void) {
    uint64_t f;

    __asm__ volatile(
        "pushfq\n\t"
        "pop %0\n\t"
        "cli"
        : "=r"(f)
        :
        : "memory"
    );

    if (g_lock && g_owner == get_current_pid()) {
        g_owner = 0;
        g_lock = 0;
    }

    __asm__ volatile(
        "push %0\n\t"
        "popfq"
        :
        : "r"(f)
        : "memory", "cc"
    );
}

/* ============================================================================
   [7] TEMPO E DIAGNÓSTICO
============================================================================ */

void ehci_wait_ms(uint32_t ms) {
    volatile uint32_t delay = ms * 100000;
    while (delay--) {
        __asm__ volatile("pause");
    }
}

void ehci_dump_qh(const char* name, ehci_qh_t* qh) {
    if (!qh) return;

    ehci_ctx_t ctx = ehci_ctx_begin();
    uint32_t hlink = qh->horizontal_link;
    uint32_t epchar = qh->endpoint_char;
    ehci_ctx_end(ctx);

    terminal_print(name);
    terminal_print(" QH: hlink=");
    hex_to_string(hlink, str_buf);
    terminal_print(str_buf);
    terminal_print(" epchar=");
    hex_to_string(epchar, str_buf);
    terminal_print(str_buf);
    terminal_print("\n");
}

void ehci_dump_qtd(const char* name, ehci_qtd_t* qtd) {
    if (!qtd) return;

    ehci_ctx_t ctx = ehci_ctx_begin();
    uint32_t next = qtd->next_qtd;
    uint32_t token = qtd->token;
    ehci_ctx_end(ctx);

    terminal_print(name);
    terminal_print(" qTD: next=");
    hex_to_string(next, str_buf);
    terminal_print(str_buf);
    terminal_print(" token=");
    hex_to_string(token, str_buf);
    terminal_print(str_buf);
    terminal_print("\n");
}

void ehci_dump_stats(void) {
    char n[24];

    terminal_print("\n[EHCI STATS]\n  falhas de trava: ");
    int_to_string(g_lock_falhas, n);
    terminal_print(n);

    terminal_print("\n  bloco phys: 0x");
    hex_to_string(g_bloco_phys, n);
    terminal_print(n);

    terminal_print("\n  head phys: 0x");
    hex_to_string(async_head_phys, n);
    terminal_print(n);

    terminal_print("\n");
}

/* ============================================================================
   [8] INICIALIZAÇÃO DO CONTROLADOR
============================================================================ */

int ehci_core_init(void) {
    terminal_print("EHCI_CORE: Inicializando Core USB 2.0...\n");

    if (ehci_regs == 0) return 0;

    ehci_ctx_t ctx = ehci_ctx_begin();

    int ok = 1;
    int fase_erro = 0;
    uint32_t hcc_val = 0;

    {
        volatile uint32_t* hcc = (volatile uint32_t*)(ehci_base_virt + 0x08);
        hcc_val = *hcc;
    }

    /* HALT */
    ehci_regs->usbcmd &= ~(1 << 0);

    int timeout = 1000000;
    while (!(ehci_regs->usbsts & (1 << 12))) {
        if (--timeout <= 0) {
            ok = 0;
            fase_erro = 1;
            break;
        }
    }

    /* HCRESET */
    if (ok) {
        ehci_regs->usbcmd |= (1 << 1);

        timeout = 1000000;
        while (ehci_regs->usbcmd & (1 << 1)) {
            if (--timeout <= 0) {
                ok = 0;
                fase_erro = 2;
                break;
            }
        }
    }

    if (ok) {
        ehci_wait_ms(10);

        ehci_regs->usbsts = 0x3F;
        ehci_regs->usbintr = 0;
        ehci_regs->configflag = 1;

        /* RUN */
        ehci_regs->usbcmd |= (1 << 0);

        timeout = 1000000;
        while (ehci_regs->usbsts & (1 << 12)) {
            if (--timeout <= 0) {
                ok = 0;
                fase_erro = 3;
                break;
            }
        }
    }

    ehci_ctx_end(ctx);

    {
        char n[16];

        terminal_print("EHCI: HCCPARAMS=0x");
        hex_to_string(hcc_val, n);
        terminal_print(n);

        terminal_print(" 64bit=");
        int_to_string(hcc_val & 1, n);
        terminal_print(n);

        terminal_print("\n");
    }

    if (fase_erro == 1) terminal_print("EHCI_CORE: ERRO - Timeout HALT\n");
    if (fase_erro == 2) terminal_print("EHCI_CORE: ERRO - Timeout HCRESET\n");
    if (fase_erro == 3) terminal_print("EHCI_CORE: ERRO - Timeout RUN\n");

    if (ok) terminal_print("EHCI_CORE: Controlador ativo!\n");

    return ok;
}

/* ============================================================================
   [9] PORTAS
============================================================================ */

static int reset_porta_interno(uint8_t porta_idx) {
    uint32_t port_reg = ehci_regs->portsc[porta_idx];

    ehci_regs->portsc[porta_idx] =
        (port_reg & ~EHCI_PORT_ENABLE) | EHCI_PORT_RESET;

    ehci_wait_ms(50);

    ehci_regs->portsc[porta_idx] &= ~EHCI_PORT_RESET;

    int timeout = 10000;
    while (ehci_regs->portsc[porta_idx] & EHCI_PORT_RESET) {
        if (--timeout <= 0) break;
    }

    ehci_wait_ms(10);

    return (ehci_regs->portsc[porta_idx] & EHCI_PORT_ENABLE) ? 1 : 0;
}

int ehci_reset_porta_idx(uint8_t porta_idx) {
    if (!ehci_regs) return 0;

    ehci_ctx_t ctx = ehci_ctx_begin();
    int habilitou = reset_porta_interno(porta_idx);
    ehci_ctx_end(ctx);

    if (habilitou) {
        terminal_print("EHCI_CORE: Porta habilitada em High-Speed!\n");
    } else {
        terminal_print("EHCI_CORE: Aviso - Porta nao habilitou.\n");
    }

    return habilitou;
}

int ehci_reset_porta(uint8_t porta_idx) {
    return ehci_reset_porta_idx(porta_idx);
}

/**
 * Mantém compatibilidade com o código antigo:
 * retorna o índice da primeira porta conectada, ou -1.
 *
 * Observação: reseta a porta encontrada, como a versão antiga fazia.
 */
int ehci_detectar_dispositivos(void) {
    if (!ehci_regs) return -1;

    ehci_ctx_t ctx = ehci_ctx_begin();

    int achou = -1;
    int habilitou = 0;

    volatile uint32_t* hcsparams =
        (volatile uint32_t*)(ehci_base_virt + 0x04);

    uint8_t n_ports = (*hcsparams) & 0x0F;

    for (uint8_t i = 0; i < n_ports; i++) {
        uint32_t port_status = ehci_regs->portsc[i];

        if (port_status & EHCI_PORT_CONNECTED) {
            ehci_regs->portsc[i] |=
                (EHCI_PORT_CHANGE_CONNECT | EHCI_PORT_CHANGE_ENABLE);

            habilitou = reset_porta_interno(i);
            achou = (int)i;
            break;
        }
    }

    ehci_ctx_end(ctx);

    if (achou >= 0) {
        terminal_print("Porta conectada detectada. Resetando...\n");

        if (habilitou) {
            terminal_print("EHCI_CORE: Porta habilitada em High-Speed!\n");
        } else {
            terminal_print("EHCI_CORE: Aviso - Porta nao habilitou.\n");
        }
    }

    return achou;
}

/* ============================================================================
   [10] LISTA ASSÍNCRONA
============================================================================ */

int ehci_init_async_list(void) {
    if (!g_bloco_virt) {
        terminal_print("EHCI: chame ehci_dma_alloc antes do async\n");
        return 0;
    }

    if (!ehci_regs) return 0;

    ehci_ctx_t ctx = ehci_ctx_begin();

    int ok = 1;

    if (!async_head_virt) {
        async_head_phys = (uint32_t)EHCI_DMA_HEAD_PHYS;
        async_head_virt = (ehci_qh_t*)(uintptr_t)EHCI_DMA_HEAD_PHYS;
    }

    memset((void*)async_head_virt, 0, sizeof(ehci_qh_t));

    async_head_virt->horizontal_link = async_head_phys | (1 << 1);
    async_head_virt->endpoint_char = (1 << 27) | (2 << 12) | (1 << 14);
    async_head_virt->overlay.next_qtd = 1;
    async_head_virt->overlay.alt_next_qtd = 1;
    async_head_virt->overlay.token = 0;

    __asm__ volatile("mfence" ::: "memory");

    ehci_regs->asynclistaddr = async_head_phys;
    ehci_regs->usbcmd |= (1 << 5);

    int timeout = 1000000;
    while (!(ehci_regs->usbsts & (1 << 15))) {
        if (--timeout <= 0) {
            ok = 0;
            break;
        }
    }

    ehci_ctx_end(ctx);

    if (ok) {
        terminal_print("EHCI_CORE: Motor DMA ativo (Async Schedule ON)!\n");
    } else {
        terminal_print("EHCI_CORE: ERRO - Async Schedule nao ativou.\n");
    }

    return ok;
}

/* ============================================================================
   [11] TRANSFERÊNCIA DE CONTROLE
============================================================================ */

int ehci_enviar_controle(uint8_t addr, usb_setup_packet_t* setup,
                         void* data_buf, uint16_t data_len) {
    if (!setup || !async_head_virt || !g_bloco_virt) return 0;

    if (data_len > 3500) {
        terminal_print("EHCI_CTRL: Erro - buffer excedido!\n");
        return 0;
    }

    if (!ehci_async_lock()) return 0;

    ehci_ctx_t ctx = ehci_ctx_begin();

    uint64_t cr3_op = read_cr3() & ~0xFFFULL;
    int mapped_op = vmm_is_mapped((uint64_t)g_bloco_phys);

    uint32_t bloco_phys = g_bloco_phys;
    void* bloco_virt = g_bloco_virt;

    memset(bloco_virt, 0, 4096);

    ehci_qh_t* qh = (ehci_qh_t*)bloco_virt;
    ehci_qtd_t* qtd_setup = (ehci_qtd_t*)((uint8_t*)bloco_virt + 0x80);
    ehci_qtd_t* qtd_data = (ehci_qtd_t*)((uint8_t*)bloco_virt + 0xA0);
    ehci_qtd_t* qtd_status = (ehci_qtd_t*)((uint8_t*)bloco_virt + 0xC0);

    uint32_t buffer_phys = bloco_phys + 0x100;
    void* buffer_virt = (void*)((uint8_t*)bloco_virt + 0x100);

    uint32_t ep_char =
        (addr & 0x7F) |
        (0 << 8) |
        (2 << 12) |
        (64 << 16) |
        (1 << 14);

    qh->horizontal_link = 1;
    qh->endpoint_char = ep_char;
    qh->endpoint_caps = (1 << 30);
    qh->overlay.next_qtd = 1;
    qh->overlay.alt_next_qtd = 1;
    qh->overlay.token = 0;

    memcpy(buffer_virt, setup, 8);

    qtd_setup->next_qtd = bloco_phys + 0xA0;
    qtd_setup->alt_next_qtd = 1;
    qtd_setup->buffer[0] = buffer_phys;
    qtd_setup->token =
        EHCI_T_DATA0 |
        (8 << 16) |
        (EHCI_PID_SETUP << 8) |
        (3 << 10) |
        EHCI_T_ACTIVE;

    ehci_qtd_t* last_qtd = qtd_setup;

    if (data_len > 0) {
        uint32_t data_buffer_phys = buffer_phys + 64;
        void* data_buffer_virt = (void*)((uint8_t*)buffer_virt + 64);

        uint8_t direction = setup->bmRequestType & 0x80;
        uint8_t pid_data = direction ? EHCI_PID_IN : EHCI_PID_OUT;

        if (direction == 0 && data_buf) {
            memcpy(data_buffer_virt, data_buf, data_len);
        }

        qtd_data->next_qtd = bloco_phys + 0xC0;
        qtd_data->alt_next_qtd = 1;
        qtd_data->buffer[0] = data_buffer_phys;
        qtd_data->token =
            EHCI_T_DATA1 |
            ((uint32_t)data_len << 16) |
            (pid_data << 8) |
            (3 << 10) |
            EHCI_T_ACTIVE;

        last_qtd = qtd_data;
    } else {
        qtd_setup->next_qtd = bloco_phys + 0xC0;
    }

    uint8_t direction = setup->bmRequestType & 0x80;
    uint8_t pid_status =
        (direction && data_len > 0) ? EHCI_PID_OUT : EHCI_PID_IN;

    if (data_len == 0) pid_status = EHCI_PID_IN;

    qtd_status->next_qtd = 1;
    qtd_status->alt_next_qtd = 1;
    qtd_status->buffer[0] = buffer_phys;
    qtd_status->token =
        EHCI_T_DATA1 |
        EHCI_T_IOC |
        (0 << 16) |
        (pid_status << 8) |
        (3 << 10) |
        EHCI_T_ACTIVE;

    last_qtd->next_qtd = bloco_phys + 0xC0;
    qh->overlay.next_qtd = bloco_phys + 0x80;

    uint32_t original_link = async_head_virt->horizontal_link;

    qh->horizontal_link = original_link;
    __asm__ volatile("mfence" ::: "memory");

    async_head_virt->horizontal_link = bloco_phys | (1 << 1);
    __asm__ volatile("mfence" ::: "memory");

    uint64_t cr3_inicio = read_cr3() & ~0xFFFULL;

    int timeout = EHCI_TRANSFER_TIMEOUT;
    while (qtd_status->token & EHCI_T_ACTIVE) {
        ehci_wait_ms(1);
        if (--timeout <= 0) break;
    }

    uint64_t cr3_fim = read_cr3() & ~0xFFFULL;

    async_head_virt->horizontal_link = original_link;
    __asm__ volatile("mfence" ::: "memory");

    uint32_t status_token = qtd_status->token;

    int ok = 1;

    if (timeout <= 0) {
        ok = 0;
    } else if (status_token & EHCI_T_HALTED) {
        ok = 0;
    } else if (status_token & EHCI_T_XACTERR) {
        ok = 0;
    }

    if (ok && data_len > 0 && data_buf && (setup->bmRequestType & 0x80)) {
        void* data_buffer_virt = (void*)((uint8_t*)buffer_virt + 64);
        uint32_t restantes = (qtd_data->token >> 16) & 0x7FFF;
        uint32_t lidos = (restantes <= data_len) ? (data_len - restantes) : 0;

        if (lidos > 0) {
            memcpy(data_buf, data_buffer_virt, lidos);
        }
    }

    ehci_ctx_end(ctx);
    ehci_async_unlock();

    {
        char n[24];

        vga_print_string("EHCI_XFER: cr3=", 0, 39);
        hex_to_string(cr3_op, n);
        vga_print_string(n, 0, 39);

        vga_print_string(" mapped=", 0, 39);
        int_to_string(mapped_op, n);
        vga_print_string(n, 0, 39);

        vga_print_string("\n", 0, 39);

        if (cr3_fim != cr3_inicio) {
            vga_print_string(">>> EHCI: CR3 MUDOU NA ESPERA! ini=", 0, 39);
            hex_to_string(cr3_inicio, n);
            vga_print_string(n, 0, 39);

            vga_print_string(" fim=", 0, 39);
            hex_to_string(cr3_fim, n);
            vga_print_string(n, 0, 39);

            vga_print_string(" <<<\n", 0, 39);
        }
    }

    if (timeout <= 0) {
        terminal_print("EHCI_CORE: TIMEOUT!\n");
    } else if (status_token & EHCI_T_HALTED) {
        terminal_print("EHCI_CORE: STALL / ERRO\n");
    } else if (status_token & EHCI_T_XACTERR) {
        terminal_print("EHCI_CORE: XactErr\n");
    }

    if (ok) {
        terminal_print("EHCI_CORE: Transferencia Concluida.\n");
    }

    return ok;
}

/* ============================================================================
   [12] ENUMERAÇÃO
============================================================================ */

int ehci_set_address(uint8_t old_addr, uint8_t new_addr) {
    usb_setup_packet_t setup;

    setup.bmRequestType = 0x00;
    setup.bRequest = 0x05;       /* SET_ADDRESS */
    setup.wValue = new_addr;
    setup.wIndex = 0;
    setup.wLength = 0;

    return ehci_enviar_controle(old_addr, &setup, NULL, 0);
}

int ehci_ler_identificacao_addr(uint8_t new_addr) {
    if (new_addr == 0 || new_addr > 127) return 0;

    usb_setup_packet_t setup;

    setup.bmRequestType = 0x80;
    setup.bRequest = 0x06;       /* GET_DESCRIPTOR */
    setup.wValue = 0x0100;       /* Device Descriptor */
    setup.wIndex = 0x0000;
    setup.wLength = 8;

    uint8_t desc_buf[18];
    memset(desc_buf, 0, 18);

    if (!ehci_enviar_controle(0, &setup, desc_buf, 8)) {
        terminal_print("EHCI_CORE: Falha na leitura inicial.\n");
        return 0;
    }

    if (desc_buf[0] != 18) {
        terminal_print("EHCI_CORE: Descritor invalido.\n");
        return 0;
    }

    setup.wLength = 18;

    if (!ehci_enviar_controle(0, &setup, desc_buf, 18)) {
        terminal_print("EHCI_CORE: Falha ao ler descritor completo.\n");
        return 0;
    }

    uint16_t vendor_id =
        (uint16_t)((desc_buf[9] << 8) | desc_buf[8]);

    uint16_t product_id =
        (uint16_t)((desc_buf[11] << 8) | desc_buf[10]);

    terminal_print("\n=== DEVICE ===\nVendor: ");
    hex_to_string(vendor_id, str_buf);
    terminal_print(str_buf);

    terminal_print("\nProduct: ");
    hex_to_string(product_id, str_buf);
    terminal_print(str_buf);

    terminal_print("\nUSB addr=");
    {
        char n[16];
        int_to_string(new_addr, n);
        terminal_print(n);
    }

    terminal_print("\n==============\n");

    ehci_wait_ms(10);

    if (!ehci_set_address(0, new_addr)) {
        terminal_print("EHCI_CORE: SET_ADDRESS falhou.\n");
        return 0;
    }

    ehci_wait_ms(10);

    /*
     * Confirma que o dispositivo responde no novo endereço.
     */
    setup.wLength = 18;
    memset(desc_buf, 0, 18);

    if (!ehci_enviar_controle(new_addr, &setup, desc_buf, 18)) {
        terminal_print("EHCI_CORE: device nao respondeu no novo endereco.\n");
        return 0;
    }

    return 1;
}

int ehci_ler_identificacao(void) {
    return ehci_ler_identificacao_addr(1);
}

/* ============================================================================
   [13] BRINGUP DO BARRAMENTO
============================================================================ */

int ehci_bus_ready(void) {
    if (g_bus_ready) return 1;

    if (g_bus_tried) return 0;
    g_bus_tried = 1;

    ehci_ctx_t ctx = ehci_ctx_begin();

    int ok = 0;
    int fase = 0;

    do {
        if (!ehci_pci_init()) {
            fase = 1;
            break;
        }

        if (!ehci_core_init()) {
            fase = 2;
            break;
        }

        if (!ehci_dma_alloc()) {
            fase = 3;
            break;
        }

        int porta = ehci_detectar_dispositivos();
        if (porta < 0) {
            fase = 4;
            break;
        }

        if (!ehci_init_async_list()) {
            fase = 5;
            break;
        }

        if (!ehci_ler_identificacao_addr(1)) {
            fase = 6;
            break;
        }

        g_bus_addr = 1;
        ok = 1;

    } while (0);

    ehci_ctx_end(ctx);

    {
        char n[16];

        vga_print_string("[EHCI BUS] ready=", 0, 39);
        int_to_string(ok, n);
        vga_print_string(n, 0, 39);

        if (!ok) {
            vga_print_string(" falhou_fase=", 0, 39);
            int_to_string(fase, n);
            vga_print_string(n, 0, 39);
        }

        vga_print_string("\n", 0, 39);
    }

    if (ok) {
        g_bus_ready = 1;
    }

    return ok;
}

void ehci_bus_retry(void) {
    if (!g_bus_ready) {
        g_bus_tried = 0;
    }
}

uint8_t ehci_bus_addr(void) {
    return g_bus_addr;
}
