/**
 * ============================================================================
 * EHCI_STORAGE.C - USB MASS STORAGE / BULK-ONLY TRANSPORT (v3.1)
 * ============================================================================
 *
 * ---------------------------------------------------------------------------
 * OBJETIVO: fazer o pendrive funcionar tambem no RING 3
 * ---------------------------------------------------------------------------
 * O driver antigo funcionava perfeitamente no terminal texto (Ring 0):
 * enumerava, lia MBR/VBR, listava FAT32, carregava ELF do D:.
 *
 * Mas fazia pmm_alloc_block + vmm_map_area a CADA transferencia. Numa
 * syscall Ring 3 o CR3 ativo e o do PROCESSO, entao o mapeamento ia para
 * o espaco errado -> GP / page fault em get_next_table.
 *
 * O AHCI nao sofre disso porque mapeia o ABAR uma vez no boot. Aqui o
 * bloco de DMA vem do core, alocado e mapeado UMA VEZ no bringup por
 * ehci_dma_alloc(). Nenhuma transferencia toca o PMM nem o VMM.
 *
 * ---------------------------------------------------------------------------
 * O QUE MUDOU EM RELACAO AO ANTIGO (e so isto)
 * ---------------------------------------------------------------------------
 * 1. Bloco vem de ehci_dma_get() em vez de pmm_alloc_block + vmm_map_area.
 * 2. Trava adquirida ANTES de tocar o bloco (era depois da montagem; com
 *    bloco compartilhado isso corromperia).
 * 3. [FIX CRITICO] Trava LIBERADA em todos os caminhos de retorno. A versao
 *    anterior retornava sem unlock em timeout/stall/xacterr — o USB ficava
 *    travado para sempre apos a primeira falha.
 * 4. Sem pmm_free_block: o bloco e permanente.
 *
 * ---------------------------------------------------------------------------
 * O QUE NAO MUDOU
 * ---------------------------------------------------------------------------
 * Layout 0x00/0x80/0x100, valores de token, preenchimento dos buffer[0..4],
 * data toggle manual (DTC=1), limite de 3500 bytes, fracionamento em 6
 * setores, ciclo CBW/dados/CSW completo por pedaco. Tudo como no antigo
 * que funcionava — mexer nisso foi o que quebrou as tentativas anteriores.
 * ============================================================================
 */

#include "ehci_storage.h"
#include "ehci_core.h"
#include "../video.h"
#include "../../util/string.h"
#include "../../mem/vmm.h"  

/* ============================================================================
   [1] CONSTANTES E ESTADO
============================================================================ */

/* Limite sagrado: o dado comeca em offset 0x100 dentro de um bloco de
   4 KB, restando 3840 bytes. Com 3500 ha folga e a transferencia nunca
   cruza a fronteira de pagina — so buffer[0] do qTD e usado. */
#define EHCI_BULK_MAX_BYTES    3500u

/* Setores por transferencia fracionada: 6 * 512 = 3072, abaixo do limite */
#define EHCI_SETORES_POR_VEZ   6u

static uint32_t global_cbw_tag = 0x99000001;

/* Endpoints descobertos na inicializacao */
static uint8_t usb_bulk_in_ep  = 0x81;
static uint8_t usb_bulk_out_ep = 0x02;

/* Rastreadores de Data Toggle (DATA0/DATA1) por direcao */
static uint8_t toggle_out = 0;
static uint8_t toggle_in  = 0;

/* Lazy initialization unificado */
static bool ehci_hardware_inicializado = false;

extern ehci_qh_t* async_head_virt;

static uint32_t gerar_proximo_tag(void) {
    return global_cbw_tag++;
}

/* Traduz o ID logico da unidade do SO para o endereco fisico USB.
   D: = dev_id 1 -> addr 1 | E: = dev_id 2 -> addr 2 */
static uint8_t obter_endereco_usb_por_dev_id(uint8_t dev_id) {
    if (dev_id == 1) return 1;
    if (dev_id == 2) return 2;
    return 0;
}

/* ============================================================================
   CONTEXTO BLINDADO
   
   [FIX] O bloco DMA esta em 0x4000000 (64 MB), endereco FISICO baixo. Essa
   faixa so esta mapeada no PML4 do kernel: as entradas 0-3 do PML4 sao
   PRIVADAS de cada processo. Numa syscall Ring 3 o memset no bloco gerava
   #PF — mesmo mecanismo do panic no fat32_mount.
   
   Alem disso o timer/scheduler trocava o CR3 no meio da transferencia.
   Por isso: cli PRIMEIRO, depois CR3. Na saida, ordem inversa.
   
   Mesmo padrao do ehci_core.c v3.5. Usar SEMPRE em par, saida unica.
============================================================================ */

typedef struct {
    uint64_t cr3_antes;
    uint64_t flags;
} bulk_ctx_t;

static inline bulk_ctx_t bulk_ctx_begin(void) {
    bulk_ctx_t c;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(c.flags) :: "memory");

    uint64_t antes = read_cr3() & ~0xFFFULL;
    if (antes != (uint64_t)PML4_ADDR) {
        write_cr3((uint64_t)PML4_ADDR);
        c.cr3_antes = antes;
    } else {
        c.cr3_antes = 0;
    }
    return c;
}

static inline void bulk_ctx_end(bulk_ctx_t c) {
    if (c.cr3_antes) write_cr3(c.cr3_antes);
    __asm__ volatile("push %0; popfq" :: "r"(c.flags) : "memory", "cc");
}

/* ============================================================================
   [2] MOTOR BULK
   
   Usa o bloco permanente do core. Layout e tokens identicos ao antigo.
   
   [FIX v3.2] Contexto blindado (cli + CR3 do kernel) durante toda a
   transferencia. Saida UNICA: nenhum return no meio, para o CR3 e a
   trava serem sempre restaurados.
============================================================================ */

int ehci_enviar_bulk(uint8_t addr, uint8_t endpoint, void* data_buf,
                     uint32_t data_len, int direction_in) {
    if (!async_head_virt) return 0;

    if (data_len > EHCI_BULK_MAX_BYTES) {
        terminal_print("EHCI_BULK: Erro - buffer excedido!\n");
        return 0;
    }

    /* obtem o bloco permanente: sem alocar, sem mapear */
    uint32_t bloco_phys = 0;
    void*    bloco_virt = NULL;
    if (!ehci_dma_get(&bloco_phys, &bloco_virt)) return 0;

    /* trava ANTES de tocar o bloco compartilhado */
    if (!ehci_async_lock()) return 0;

    /* [FIX] cli primeiro, depois CR3 do kernel */
    bulk_ctx_t ctx = bulk_ctx_begin();

    memset(bloco_virt, 0, 4096);

    ehci_qh_t*  qh          = (ehci_qh_t*)bloco_virt;
    ehci_qtd_t* qtd_bulk    = (ehci_qtd_t*)((uint8_t*)bloco_virt + 0x80);
    uint32_t    buffer_phys = bloco_phys + 0x100;
    void*       buffer_virt = (void*)((uint8_t*)bloco_virt + 0x100);

    uint32_t ep_num = endpoint & 0x0F;

    /* --- QH: DTC=1 para controle manual do Data Toggle --- */
    uint32_t ep_char = (addr & 0x7F) | (ep_num << 8) | (2 << 12)
                     | (512 << 16) | (1 << 14);
    qh->horizontal_link      = 1;
    qh->endpoint_char        = ep_char;
    qh->endpoint_caps        = (1 << 30);
    qh->overlay.next_qtd     = 1;
    qh->overlay.alt_next_qtd = 1;
    qh->overlay.token        = 0;

    uint8_t pid_data = direction_in ? EHCI_PID_IN : EHCI_PID_OUT;

    if (!direction_in && data_buf && data_len > 0)
        memcpy(buffer_virt, data_buf, data_len);

    /* --- qTD unico --- */
    qtd_bulk->next_qtd     = 1;
    qtd_bulk->alt_next_qtd = 1;

    uint32_t p_addr = buffer_phys;
    for (int i = 0; i < 5; i++) {
        qtd_bulk->buffer[i] = p_addr;
        p_addr = (p_addr + 4096) & 0xFFFFF000;
    }

    /* injeta o Data Toggle no bit 31 do token */
    uint32_t current_toggle = direction_in ? toggle_in : toggle_out;
    qtd_bulk->token = EHCI_T_IOC | (data_len << 16) | (pid_data << 8)
                    | (3 << 10) | (current_toggle << 31) | EHCI_T_ACTIVE;

    qh->overlay.next_qtd = bloco_phys + 0x80;

    /* --- insercao na lista assincrona --- */
    uint32_t original_link = async_head_virt->horizontal_link;
    qh->horizontal_link = original_link;
    __asm__ volatile("mfence" ::: "memory");
    async_head_virt->horizontal_link = bloco_phys | (1 << 1);
    __asm__ volatile("mfence" ::: "memory");

    /* --- espera: o token e actualizado pelo HARDWARE via DMA,
       nao depende de IRQ. Com cli podemos esperar em seguranca. --- */
    int timeout = EHCI_TRANSFER_TIMEOUT;
    while (qtd_bulk->token & EHCI_T_ACTIVE) {
        ehci_wait_ms(1);
        if (--timeout <= 0) break;
    }

    /* --- remocao da lista --- */
    async_head_virt->horizontal_link = original_link;
    __asm__ volatile("mfence" ::: "memory");

    uint32_t status_token = qtd_bulk->token;

    /* [FIX] resultado numa variavel: SEM return no meio */
    int ok = 1;
    if (timeout <= 0)                        ok = 0;
    else if (status_token & EHCI_T_HALTED)   ok = 0;
    else if (status_token & EHCI_T_XACTERR)  ok = 0;

    if (ok) {
        /* sucesso: inverte o Data Toggle para a proxima transferencia */
        uint32_t num_packets = (data_len == 0) ? 1 : (data_len + 511) / 512;
        if (num_packets % 2 != 0) {
            if (direction_in) toggle_in ^= 1;
            else              toggle_out ^= 1;
        }

        /* copia ANTES de restaurar o CR3: o buffer do bloco so e
           visivel no contexto do kernel */
        if (direction_in && data_buf && data_len > 0) {
            uint32_t bytes_restantes = (status_token >> 16) & 0x7FFF;
            uint32_t lidos = (bytes_restantes <= data_len)
                           ? (data_len - bytes_restantes) : 0;
            if (lidos > 0) memcpy(data_buf, buffer_virt, lidos);
        }
    }

    /* --- UNICO ponto de saida, ordem inversa da entrada --- */
    bulk_ctx_end(ctx);
    ehci_async_unlock();

    /* relatorio fora da janela blindada */
    if (timeout <= 0)                      terminal_print("EHCI: TIMEOUT\n");
    else if (status_token & EHCI_T_HALTED) terminal_print("EHCI: STALL\n");
    /* XactErr silenciado: nao suja a tela durante o fallback de endpoints */

    return ok;
}

/* ============================================================================
   [3] BULK-ONLY TRANSPORT
   
   Ciclo completo: CBW -> dados (opcional) -> CSW.
   
   Valida ANTES de enviar o CBW: se os dados nao cabem, recusa sem tocar
   no dispositivo. Um CBW orfao dessincroniza o pendrive e exige reconexao
   fisica — foi o que aconteceu quando o ELF pediu 64 KB de uma vez.
============================================================================ */

static int ehci_bot_transfer(uint8_t addr, ehci_cbw_t* cbw,
                             void* data_buf, uint16_t data_len) {
    if (data_len > EHCI_BULK_MAX_BYTES) {
        terminal_print("EHCI_BOT: dados excedem limite, CBW nao enviado\n");
        return 0;
    }

    /* --- 1. CBW pelo endpoint OUT --- */
    if (!ehci_enviar_bulk(addr, usb_bulk_out_ep, cbw, sizeof(ehci_cbw_t), 0))
        return 0;

    /* --- 2. fase de dados --- */
    if (data_len > 0 && data_buf != NULL) {
        if (cbw->flags & CBW_DIR_IN) {
            if (!ehci_enviar_bulk(addr, usb_bulk_in_ep, data_buf, data_len, 1))
                return 0;
        } else {
            if (!ehci_enviar_bulk(addr, usb_bulk_out_ep, data_buf, data_len, 0))
                return 0;
        }
    }

    /* --- 3. CSW pelo endpoint IN --- */
    ehci_csw_t csw;
    memset(&csw, 0, sizeof(ehci_csw_t));

    if (!ehci_enviar_bulk(addr, usb_bulk_in_ep, &csw, sizeof(ehci_csw_t), 1))
        return 0;

    if (csw.signature != CSW_SIGNATURE || csw.status != 0) return 0;

    return 1;
}

/* ============================================================================
   [4] READ CAPACITY
============================================================================ */

int ehci_storage_read_capacity(uint8_t addr, uint32_t* max_lba, uint32_t* block_size) {
    ehci_cbw_t cbw;
    memset(&cbw, 0, sizeof(ehci_cbw_t));

    uint8_t buffer_retorno[8];
    memset(buffer_retorno, 0, 8);

    char b[32];

    cbw.signature         = CBW_SIGNATURE;
    cbw.tag               = gerar_proximo_tag();
    cbw.data_transfer_len = 8;
    cbw.flags             = CBW_DIR_IN;
    cbw.lun               = 0;
    cbw.cb_length         = 10;
    cbw.cb[0]             = SCSI_CMD_READ_CAPACITY_10;

    if (!ehci_bot_transfer(addr, &cbw, buffer_retorno, 8)) return 0;

    uint32_t lba = ((uint32_t)buffer_retorno[0] << 24)
                 | ((uint32_t)buffer_retorno[1] << 16)
                 | ((uint32_t)buffer_retorno[2] << 8)
                 |  (uint32_t)buffer_retorno[3];

    uint32_t tamanho = ((uint32_t)buffer_retorno[4] << 24)
                     | ((uint32_t)buffer_retorno[5] << 16)
                     | ((uint32_t)buffer_retorno[6] << 8)
                     |  (uint32_t)buffer_retorno[7];

    if (max_lba)    *max_lba    = lba;
    if (block_size) *block_size = tamanho;

    terminal_print(" -> Max LBA: "); int_to_string(lba, b); terminal_print(b);
    terminal_print(" | Bloco: ");    int_to_string(tamanho, b); terminal_print(b);
    terminal_print(" bytes\n");

    return 1;
}

/* ============================================================================
   [5] INICIALIZACAO — descoberta de endpoints por tentativa
============================================================================ */

int ehci_storage_init(uint8_t addr, uint32_t* out_max_lba, uint32_t* out_block_size) {
    terminal_print("[USB STORAGE] Acordando endpoints com SET_CONFIGURATION...\n");

    usb_setup_packet_t setup;
    setup.bmRequestType = 0x00;
    setup.bRequest      = 0x09;   /* SET_CONFIGURATION */
    setup.wValue        = 0x0001;
    setup.wLength       = 0x0000;
    setup.wIndex        = 0x0000;

    if (!ehci_enviar_controle(addr, &setup, NULL, 0)) {
        terminal_print("[USB STORAGE] FALHA: Nao foi possivel definir a configuracao.\n");
        return 0;
    }

    ehci_wait_ms(50);

    terminal_print("[USB STORAGE] Buscando portas Mass Storage...\n");

    uint32_t max_lba = 0;
    uint32_t block_size = 0;
    uint8_t ep_pairs[3][2] = { {0x01, 0x81}, {0x02, 0x81}, {0x01, 0x82} };

    for (int p = 0; p < 3; p++) {
        usb_bulk_out_ep = ep_pairs[p][0];
        usb_bulk_in_ep  = ep_pairs[p][1];

        toggle_out = 0;
        toggle_in  = 0;

        for (int i = 0; i < 3; i++) {
            if (ehci_storage_read_capacity(addr, &max_lba, &block_size)) {
                char b[8];
                terminal_print("[USB STORAGE] Capacidade detectada nos EPs: OUT=");
                int_to_string(usb_bulk_out_ep, b); terminal_print(b);
                terminal_print(" IN=");
                int_to_string(usb_bulk_in_ep, b); terminal_print(b);
                terminal_print("\n");

                if (out_max_lba)    *out_max_lba    = max_lba;
                if (out_block_size) *out_block_size = block_size;
                return 1;
            }
            ehci_wait_ms(50);
        }
    }

    terminal_print("[USB STORAGE] FALHA: Pendrive nao respondeu aos comandos SCSI.\n");
    return 0;
}

/* ============================================================================
   [6] LEITURA E ESCRITA DE SETORES — COM FRACIONAMENTO
   
   Cada pedaco tem seu proprio ciclo CBW -> dados -> CSW completo.
   Nenhum CBW fica orfao. 6 setores = 3072 bytes, abaixo dos 3500.
============================================================================ */

int ehci_storage_read_sectors(uint8_t dev_id, uint32_t lba,
                              uint32_t count, void* buffer) {
    if (!buffer || count == 0) return 0;

    if (!ehci_hardware_inicializado) {
        uint32_t mlba = 0, bsize = 0;
        if (ehci_storage_init(1, &mlba, &bsize)) {
            ehci_hardware_inicializado = true;
        } else {
            return 0;
        }
    }

    uint8_t addr = obter_endereco_usb_por_dev_id(dev_id);
    if (addr == 0) return 0;

    uint8_t* dst       = (uint8_t*)buffer;
    uint32_t lba_atual = lba;
    uint32_t restantes = count;

    while (restantes > 0) {
        uint32_t n     = (restantes > EHCI_SETORES_POR_VEZ)
                       ? EHCI_SETORES_POR_VEZ : restantes;
        uint32_t bytes = n * 512u;

        ehci_cbw_t cbw;
        memset(&cbw, 0, sizeof(ehci_cbw_t));
        cbw.signature         = CBW_SIGNATURE;
        cbw.tag               = gerar_proximo_tag();
        cbw.data_transfer_len = bytes;
        cbw.flags             = CBW_DIR_IN;
        cbw.lun               = 0;
        cbw.cb_length         = 10;
        cbw.cb[0]             = SCSI_CMD_READ_10;
        cbw.cb[2] = (lba_atual >> 24) & 0xFF;
        cbw.cb[3] = (lba_atual >> 16) & 0xFF;
        cbw.cb[4] = (lba_atual >> 8)  & 0xFF;
        cbw.cb[5] =  lba_atual        & 0xFF;
        cbw.cb[7] = (n >> 8) & 0xFF;
        cbw.cb[8] =  n       & 0xFF;

        if (!ehci_bot_transfer(addr, &cbw, dst, (uint16_t)bytes))
            return 0;

        dst       += bytes;
        lba_atual += n;
        restantes -= n;
    }

    return 1;
}

int ehci_storage_write_sectors(uint8_t dev_id, uint32_t lba,
                               uint32_t count, const void* buffer) {
    if (!buffer || count == 0) return 0;

    if (!ehci_hardware_inicializado) {
        uint32_t mlba = 0, bsize = 0;
        if (ehci_storage_init(1, &mlba, &bsize)) {
            ehci_hardware_inicializado = true;
        } else {
            return 0;
        }
    }

    uint8_t addr = obter_endereco_usb_por_dev_id(dev_id);
    if (addr == 0) return 0;

    const uint8_t* src = (const uint8_t*)buffer;
    uint32_t lba_atual = lba;
    uint32_t restantes = count;

    while (restantes > 0) {
        uint32_t n     = (restantes > EHCI_SETORES_POR_VEZ)
                       ? EHCI_SETORES_POR_VEZ : restantes;
        uint32_t bytes = n * 512u;

        ehci_cbw_t cbw;
        memset(&cbw, 0, sizeof(ehci_cbw_t));
        cbw.signature         = CBW_SIGNATURE;
        cbw.tag               = gerar_proximo_tag();
        cbw.data_transfer_len = bytes;
        cbw.flags             = CBW_DIR_OUT;
        cbw.lun               = 0;
        cbw.cb_length         = 10;
        cbw.cb[0]             = SCSI_CMD_WRITE_10;
        cbw.cb[2] = (lba_atual >> 24) & 0xFF;
        cbw.cb[3] = (lba_atual >> 16) & 0xFF;
        cbw.cb[4] = (lba_atual >> 8)  & 0xFF;
        cbw.cb[5] =  lba_atual        & 0xFF;
        cbw.cb[7] = (n >> 8) & 0xFF;
        cbw.cb[8] =  n       & 0xFF;

        if (!ehci_bot_transfer(addr, &cbw, (void*)src, (uint16_t)bytes))
            return 0;

        src       += bytes;
        lba_atual += n;
        restantes -= n;
    }

    return 1;
}
