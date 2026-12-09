/**
 * ============================================================================
 * AHCI_CMD.C - COMANDOS SATA DE LEITURA E ESCRITA (v2.2)
 * ============================================================================
 *
 * ---------------------------------------------------------------------------
 * LICAO 1: A ASSINATURA DO SINTOMA IDENTIFICA A CLASSE DO BUG
 * ---------------------------------------------------------------------------
 *
 *   Falha PROGRESSIVA (abre 4 ou 5 apps, depois nada abre)
 *     -> estado compartilhado sem protecao, vazamento, corrupcao acumulada
 *
 *   Falha TOTAL E IMEDIATA (nada funciona desde o boot)
 *     -> condicao logica que nunca pode ser verdadeira
 *
 * Exemplo real da v2.0: eu exigia PxCMD.CR zerado antes de montar comando.
 * CR fica SETADO permanentemente enquanto ST=1 — e o estado NORMAL do
 * engine. A condicao nunca era satisfeita, nenhuma leitura funcionava,
 * nem a do FAT32 no boot. Tela preta imediata. Quem indica comando em
 * voo e apenas PxCI.
 *
 * ---------------------------------------------------------------------------
 * LICAO 2: NUNCA FORCAR TRAVA DE HARDWARE  [FIX PRINCIPAL DA v2.2]
 * ---------------------------------------------------------------------------
 *
 * A v2.1 tinha isto na espera da trava:
 *
 *     if (++tentativas > LIMITE) {
 *         g_ahci_lock = 1;          // ROUBA a trava do dono atual
 *         return;                   // e segue como se fosse dono
 *     }
 *
 * Parecia uma guarda sensata contra deadlock. Era um mecanismo de
 * corrupcao. Consequencias:
 *
 *   1. Dois processos passam a montar comando na MESMA Command Table
 *      enquanto o hardware a le via DMA — exatamente o bug que a trava
 *      deveria impedir.
 *
 *   2. Quando o primeiro termina, ahci_lock_release() zera a trava que
 *      agora pertence ao segundo. Um terceiro entra. O caos se propaga.
 *
 *   3. A recovery de um processo para o engine no meio do comando do
 *      outro, cancelando I/O legitimo.
 *
 * Sintoma: os primeiros apps abrem (pouca concorrencia, ninguem espera
 * muito). Depois de 4 ou 5, a espera passa do limite, a trava e roubada,
 * e o subsistema de disco entra em estado inconsistente. Nada mais abre.
 *
 * REGRA: se o dono nao liberou, a operacao FALHA LIMPO. Nunca roubar.
 * Uma leitura que falha e recuperavel pelo chamador; memoria corrompida
 * pelo DMA nao e.
 *
 * ---------------------------------------------------------------------------
 * LICAO 3: NAO RECUPERAR PORTA COM COMANDO ALHEIO EM VOO
 * ---------------------------------------------------------------------------
 *
 * A recovery limpa PxCMD.ST, o que CANCELA qualquer comando ativo. Se
 * outro contexto tem I/O em andamento, isso destroi a transferencia dele.
 * Agora a recovery so roda quando PxCI do nosso slot esta livre, ou
 * quando somos comprovadamente o dono da trava.
 *
 * ---------------------------------------------------------------------------
 * LICAO 4: QUANDO ALGO FUNCIONA, ISSO E EVIDENCIA
 * ---------------------------------------------------------------------------
 *
 * Eu havia afirmado que `dbc | (1U << 31)` era um bug porque dbc tem
 * 22 bits. Tecnicamente o bit era truncado — mas o codigo ANTIGO
 * FUNCIONAVA. Isso deveria ter me dito que aquilo nao era a causa de
 * nada. A diferenca em relacao ao que funciona e mais informativa que
 * a teoria sobre o que "deveria" estar errado.
 *
 * ---------------------------------------------------------------------------
 * O QUE ESTA VERSAO FAZ
 * ---------------------------------------------------------------------------
 *
 * [FIX v2.2] Trava com timeout que RETORNA FALHA, nunca força.
 * [FIX v2.2] Release so libera se o processo atual e o dono.
 * [FIX v2.2] Recovery protegida: nao cancela comando alheio em voo.
 * [FIX v2.2] Contadores de diagnostico para o Timer Lab / klog.
 *
 * [FIX v2.1] Verificacao de slot livre consulta APENAS PxCI.
 * [FIX v2.1] PxCI e write-1-to-set: escrever 0 nao limpa. Removido.
 * [FIX v2.1] Sem return dentro do K_TRY: saida por flags, garantindo
 *            que K_END_TRY execute e a trava seja liberada.
 *
 * [FIX v2.0] Serializacao do slot 0 / Command Table compartilhada.
 *            Espera CEDE CPU (force_reschedule), nunca gira com cli.
 * [FIX v2.0] Limite de PRDT respeitado: 4 MB por entrada (dbc de 22 bits).
 * ============================================================================
 */

#include "ahci_cmd.h"
#include "ahci_mem.h"
#include "../../util/string.h"
#include "../../drivers/video.h"
#include "../../drivers/kernel_try.h"
#include "../../drivers/proc.h"
#include "../../drivers/io.h"

/* ============================================================================
   [1] ESTRUTURAS DE HARDWARE
============================================================================ */

/* Entrada da Physical Region Descriptor Table */
typedef struct {
    uint32_t dba;       /* endereco fisico do buffer, 32 bits baixos */
    uint32_t dbau;      /* 32 bits altos */
    uint32_t rsv0;
    uint32_t dbc:22;    /* byte count MENOS UM, maximo 4 MB */
    uint32_t rsv1:9;
    uint32_t i:1;       /* interrupt on completion */
} __attribute__((packed)) ahci_prdt_entry_t;

/* Command Table: FIS + ATAPI + reservado + PRDT */
typedef struct {
    uint8_t  cfis[64];
    uint8_t  acmd[16];
    uint8_t  rsv[48];
    ahci_prdt_entry_t prdt_entry[1];
} __attribute__((packed)) ahci_cmd_table_t;

/* Command Header na Command List Base */
typedef struct {
    uint32_t cfl:5; uint32_t a:1; uint32_t w:1; uint32_t p:1;
    uint32_t r:1;   uint32_t b:1; uint32_t c:1; uint32_t rsv0:1;
    uint32_t pmp:4; uint32_t prdtl:16;
    uint32_t prdbc;
    uint32_t ctba;
    uint32_t ctbau;
    uint32_t rsv1[4];
} __attribute__((packed)) ahci_cmd_header_t;

/* FIS de Registro Host-to-Device */
typedef struct {
    uint8_t  fis_type;   /* 0x27 = RegH2D */
    uint8_t  pmport:4;
    uint8_t  rsv0:3;
    uint8_t  c:1;        /* 1 = comando, 0 = controle */
    uint8_t  command;
    uint8_t  featuresl;
    uint8_t  lba0;
    uint8_t  lba1;
    uint8_t  lba2;
    uint8_t  device;
    uint8_t  lba3;
    uint8_t  lba4;
    uint8_t  lba5;
    uint8_t  featuresh;
    uint8_t  countl;
    uint8_t  counth;
    uint8_t  rsv1;
    uint8_t  control;
    uint8_t  rsv2[4];
} __attribute__((packed)) fis_reg_h2d_t;

/* ============================================================================
   [2] CONSTANTES
============================================================================ */

#define AHCI_SLOT           0
#define AHCI_CLB_OFFSET_CT  8192        /* CT logo apos a Command List */
#define AHCI_CT_STRIDE      256         /* cada Command Table ocupa 256 bytes */

/* Bits do registrador PxCMD

   ATENCAO: CR e FR sao indicadores de ENGINE LIGADO, nao de comando
   em voo. Ficam setados em operacao normal. Use PxCI para saber se
   ha comando pendente. */
#define PxCMD_ST    (1U << 0)   /* start: liga o engine de comandos */
#define PxCMD_FRE   (1U << 4)   /* FIS receive enable */
#define PxCMD_FR    (1U << 14)  /* FIS receive running (engine ligado) */
#define PxCMD_CR    (1U << 15)  /* command list running (engine ligado) */

#define PxIS_TFES   (1U << 30)  /* task file error status */
#define PxTFD_ERR   (1U << 0)

/* Comandos ATA */
#define ATA_READ_DMA        0xC8
#define ATA_READ_DMA_EXT    0x25
#define ATA_WRITE_DMA       0xCA
#define ATA_WRITE_DMA_EXT   0x35

/* Limites e timeouts */
#define PRDT_MAX_BYTES      (4ULL * 1024ULL * 1024ULL)
#define TIMEOUT_COMANDO     5000000UL
#define TIMEOUT_SLOT        500000UL
#define TIMEOUT_ENGINE      500000UL

/* Espera da trava: cada tentativa cede CPU, entao o numero de tentativas
   nao corresponde a tempo de parede — depende da carga. Um valor alto
   evita falso timeout sob carga intensa, mas ainda detecta dono morto. */
#define LOCK_MAX_TENTATIVAS 400000UL

/* ============================================================================
   [3] DIAGNOSTICO
   
   Contadores consultaveis para entender o comportamento sob carga.
   Se lock_timeouts cresce, a concorrencia esta alta — mas o driver
   continua CORRETO, apenas recusando operacoes em vez de corromper.
============================================================================ */

static volatile uint64_t g_stat_comandos   = 0;
static volatile uint64_t g_stat_timeouts   = 0;
static volatile uint64_t g_stat_lock_falhas = 0;
static volatile uint64_t g_stat_recovery   = 0;
static volatile uint64_t g_stat_erros_dev  = 0;

/* ============================================================================
   [4] TRAVA GLOBAL DO SLOT
   
   Protege a Command Table compartilhada.
   
   [FIX v2.2] Retorna 0 em timeout. NUNCA rouba a trava.
   [FIX v2.2] Release verifica ownership.
   
   A espera CEDE a CPU em vez de girar com interrupcoes desligadas:
   se girasse com cli, o dono nunca seria escalonado e o sistema
   travaria permanentemente.
============================================================================ */

static volatile int      g_ahci_lock  = 0;
static volatile uint64_t g_ahci_owner = 0;

/* Retorna 1 se adquiriu, 0 se timeout. Chamador DEVE abortar em 0. */
static int ahci_lock_acquire(void) {
    uint64_t meu_pid = get_current_pid();
    uint32_t tentativas = 0;

    while (1) {
        uint64_t flags = cli_save();

        if (g_ahci_lock == 0) {
            g_ahci_lock  = 1;
            g_ahci_owner = meu_pid;
            sti_restore(flags);
            return 1;
        }

        sti_restore(flags);

        /* cede a CPU para o dono progredir e liberar */
        force_reschedule();

        if (++tentativas > LOCK_MAX_TENTATIVAS) {
            /* [FIX] NAO forca. Aborta limpo. O chamador pode tentar
               de novo; memoria corrompida pelo DMA nao tem volta. */
            g_stat_lock_falhas++;
            vga_print_string("\n[AHCI] timeout na trava: comando recusado.", 0, 39);
            return 0;
        }
    }
}

static void ahci_lock_release(void) {
    uint64_t flags = cli_save();

    /* [FIX] So libera se somos o dono. Evita liberar a trava de outro
       processo caso tenhamos abortado por timeout. */
    if (g_ahci_lock && g_ahci_owner == get_current_pid()) {
        g_ahci_owner = 0;
        g_ahci_lock  = 0;
    }

    sti_restore(flags);
}

/* ============================================================================
   [5] CONTROLE DO ENGINE
============================================================================ */

/* Espera o SLOT ficar livre. Retorna 1 se conseguiu.

   Verifica APENAS PxCI. CR fica ligado em operacao normal e nao deve
   entrar nesta condicao — foi o erro da v2.0 que bloqueou todo o I/O. */
static int ahci_espera_slot_livre(volatile ahci_port_reg_t* port) {
    uint32_t t = TIMEOUT_SLOT;
    while (t--) {
        if (!(port->ci & (1U << AHCI_SLOT))) return 1;
        __asm__ volatile("pause");
    }
    return 0;
}

/* Para o engine, restaura os ponteiros, limpa erros e religa.

   [FIX v2.2] Chamador deve garantir que nao ha comando alheio em voo:
   limpar ST CANCELA qualquer transferencia ativa. Use somente quando
   somos o dono da trava E o slot esta livre, ou em erro do nosso
   proprio comando. */
static void ahci_recuperar_porta(volatile ahci_port_reg_t* port,
                                 uint64_t expected_clb,
                                 uint64_t expected_ct) {
    g_stat_recovery++;

    /* 1. manda parar o engine de comandos */
    uint32_t cmd_salvo = port->cmd;
    port->cmd = cmd_salvo & ~PxCMD_ST;
    __asm__ volatile("mfence" ::: "memory");

    /* 2. espera CR cair. Com ST=0 o CR realmente zera. */
    uint32_t t = TIMEOUT_ENGINE;
    while (t--) {
        if (!(port->cmd & PxCMD_CR)) break;
        __asm__ volatile("pause");
    }

    /* 3. restaura o Command List Base */
    port->clb  = (uint32_t)(expected_clb & 0xFFFFFFFF);
    port->clbu = (uint32_t)(expected_clb >> 32);

    /* 4. restaura o Command Header do slot */
    ahci_cmd_header_t* hdr =
        &((ahci_cmd_header_t*)(uintptr_t)expected_clb)[AHCI_SLOT];
    hdr->ctba  = (uint32_t)(expected_ct & 0xFFFFFFFF);
    hdr->ctbau = (uint32_t)(expected_ct >> 32);
    hdr->prdtl = 1;
    hdr->cfl   = 5;
    hdr->prdbc = 0;

    /* 5. limpa status e erros.
       PxCI e write-1-to-set: escrever 0 nao limpa nada, entao nao
       tocamos nele. Os bits caem quando o hardware completa. */
    port->is   = 0xFFFFFFFF;
    port->serr = 0xFFFFFFFF;
    __asm__ volatile("mfence" ::: "memory");

    /* 6. religa FRE e ST */
    port->cmd = cmd_salvo | PxCMD_FRE | PxCMD_ST;
    __asm__ volatile("mfence" ::: "memory");

    /* 7. assentamento curto. NAO esperamos CR zerar: ele vai subir
       de novo porque acabamos de ligar ST. */
    for (int k = 0; k < 2000; k++) __asm__ volatile("pause");
}

/* ============================================================================
   [6] NUCLEO COMUM DE COMANDO
   
   Leitura e escrita diferem apenas no bit W do header e no opcode ATA.
   Centralizar evita divergencia entre os dois caminhos — que foi o que
   aconteceu no driver original, com codigo duplicado e ligeiramente
   diferente em cada funcao.
============================================================================ */

static bool ahci_comando(volatile ahci_port_reg_t* port, int port_no,
                         uint64_t lba, uint32_t count, uint64_t buffer_phys,
                         int eh_escrita) {
    /* --- validacao de parametros, fora do K_TRY --- */
    if (!port || port_no != 0) return false;
    if (count == 0) return false;
    if (buffer_phys == 0) return false;

    uint64_t total_bytes = (uint64_t)count * 512ULL;
    if (total_bytes > PRDT_MAX_BYTES) {
        vga_print_string("\n[AHCI] requisicao excede 4 MB por PRDT.", 0, 39);
        return false;
    }

    const uint64_t expected_clb = AHCI_MEM_SAFE_BASE + (port_no * 0x100000);
    const uint64_t expected_ct  = expected_clb + AHCI_CLB_OFFSET_CT
                                + (AHCI_SLOT * AHCI_CT_STRIDE);

    /* ------------------------------------------------------------------
       6.1 Adquire a trava. Se nao conseguir, ABORTA — nao forca.
       Este e o ponto que a v2.1 fazia errado.
    ------------------------------------------------------------------ */
    if (!ahci_lock_acquire()) {
        return false;
    }

    g_stat_comandos++;

    bool success = false;
    int  abortar = 0;

    K_TRY {
        /* --------------------------------------------------------------
           6.2 Verifica o Command List Base
           
           Somos donos da trava. Se o slot estiver ocupado neste ponto,
           algo externo baguncou — abortamos em vez de resetar.
        -------------------------------------------------------------- */
        uint64_t clb_phys = ((uint64_t)port->clbu << 32) | port->clb;
        if (clb_phys != expected_clb) {
            vga_print_string("\n[AHCI] CLB divergente.", 0, 39);

            if (port->ci & (1U << AHCI_SLOT)) {
                vga_print_string("\n[AHCI] slot ativo: abortando sem reset.", 0, 39);
                abortar = 1;
            } else {
                ahci_recuperar_porta(port, expected_clb, expected_ct);
                clb_phys = expected_clb;
            }
        }

        if (!abortar) {
            ahci_cmd_header_t* cmd_header =
                &((ahci_cmd_header_t*)(uintptr_t)clb_phys)[AHCI_SLOT];

            /* ----------------------------------------------------------
               6.3 Garante que o SLOT esta livre antes de tocar na tabela.
               
               So verifica PxCI. CR fica ligado em operacao normal.
            ---------------------------------------------------------- */
            if (!ahci_espera_slot_livre(port)) {
                vga_print_string("\n[AHCI] slot ocupado apos espera.", 0, 39);

                /* Somos donos da trava: se ainda assim ha comando em voo,
                   ele e nosso de uma tentativa anterior que nao completou.
                   Recuperar aqui e legitimo. */
                ahci_recuperar_porta(port, expected_clb, expected_ct);

                if (!ahci_espera_slot_livre(port)) {
                    vga_print_string("\n[AHCI] slot nao liberou: abortando.", 0, 39);
                    abortar = 1;
                }
            }

            if (!abortar) {
                /* ------------------------------------------------------
                   6.4 Verifica o Command Table Base Address
                ------------------------------------------------------ */
                uint64_t ct_phys = ((uint64_t)cmd_header->ctbau << 32)
                                 | cmd_header->ctba;

                if (ct_phys != expected_ct) {
                    vga_print_string("\n[AHCI] CTBA divergente.", 0, 39);

                    if (port->ci & (1U << AHCI_SLOT)) {
                        vga_print_string("\n[AHCI] slot ativo: abortando sem reset.", 0, 39);
                        abortar = 1;
                    } else {
                        ahci_recuperar_porta(port, expected_clb, expected_ct);
                        ct_phys = expected_ct;
                    }
                }

                if (!abortar) {
                    /* --------------------------------------------------
                       6.5 Monta a Command Table
                       
                       Exclusividade garantida: somos donos da trava e
                       o slot esta livre. Nenhum outro processo pode
                       estar aqui, e o hardware nao le esta tabela.
                    -------------------------------------------------- */
                    ahci_cmd_table_t* cmd_table =
                        (ahci_cmd_table_t*)(uintptr_t)ct_phys;
                    memset(cmd_table, 0, sizeof(ahci_cmd_table_t));

                    cmd_table->prdt_entry[0].dba  =
                        (uint32_t)(buffer_phys & 0xFFFFFFFF);
                    cmd_table->prdt_entry[0].dbau =
                        (uint32_t)(buffer_phys >> 32);

                    /* dbc tem 22 bits: valor e (bytes - 1). O bit de
                       interrupcao vai no campo 'i' proprio. */
                    cmd_table->prdt_entry[0].dbc =
                        (uint32_t)(total_bytes - 1);
                    cmd_table->prdt_entry[0].i   = 1;

                    cmd_header->prdtl = 1;
                    cmd_header->cfl   = 5;      /* FIS de 20 bytes / 4 */
                    cmd_header->w     = eh_escrita ? 1 : 0;
                    cmd_header->prdbc = 0;
                    cmd_header->a     = 0;      /* nao e ATAPI */
                    cmd_header->p     = 0;
                    cmd_header->r     = 0;
                    cmd_header->b     = 0;
                    cmd_header->c     = 0;

                    /* --------------------------------------------------
                       6.6 Monta o FIS
                    -------------------------------------------------- */
                    fis_reg_h2d_t* fis = (fis_reg_h2d_t*)cmd_table->cfis;
                    fis->fis_type = 0x27;
                    fis->c        = 1;

                    bool lba48 = (lba > 0x0FFFFFFFULL) || (count > 256);
                    if (lba48) {
                        fis->command = eh_escrita ? ATA_WRITE_DMA_EXT
                                                  : ATA_READ_DMA_EXT;
                        fis->device  = 0x40;    /* bit LBA */
                        fis->lba3    = (uint8_t)(lba >> 24);
                        fis->lba4    = (uint8_t)(lba >> 32);
                        fis->lba5    = (uint8_t)(lba >> 40);
                    } else {
                        fis->command = eh_escrita ? ATA_WRITE_DMA
                                                  : ATA_READ_DMA;
                        fis->device  = 0xE0 | ((lba >> 24) & 0x0F);
                    }

                    fis->lba0   = (uint8_t)(lba >> 0);
                    fis->lba1   = (uint8_t)(lba >> 8);
                    fis->lba2   = (uint8_t)(lba >> 16);
                    fis->countl = (uint8_t)(count & 0xFF);
                    fis->counth = (uint8_t)((count >> 8) & 0xFF);

                    /* --------------------------------------------------
                       6.7 Limpa status e dispara
                    -------------------------------------------------- */
                    port->is   = 0xFFFFFFFF;
                    port->serr = 0xFFFFFFFF;
                    __asm__ volatile("mfence" ::: "memory");

                    port->ci = (1U << AHCI_SLOT);
                    __asm__ volatile("mfence" ::: "memory");

                    /* --------------------------------------------------
                       6.8 Espera a conclusao
                       
                       NAO usamos cli: o tick precisa continuar rodando.
                       A exclusividade vem da trava, nao de interrupcoes
                       desligadas. Girar com cli causou as pausas de
                       700 ms medidas pelo Timer Lab.
                    -------------------------------------------------- */
                    uint32_t timeout = TIMEOUT_COMANDO;
                    int concluiu = 0;

                    while (timeout--) {
                        if (!(port->ci & (1U << AHCI_SLOT))) {
                            concluiu = 1;
                            break;
                        }

                        if ((port->is & PxIS_TFES) || (port->tfd & PxTFD_ERR)) {
                            g_stat_erros_dev++;
                            vga_print_string("\n[AHCI] erro de dispositivo.", 0, 39);
                            port->is   = 0xFFFFFFFF;
                            port->serr = 0xFFFFFFFF;
                            /* erro no NOSSO comando: recuperar e legitimo */
                            ahci_recuperar_porta(port, expected_clb, expected_ct);
                            abortar = 1;
                            break;
                        }
                        __asm__ volatile("pause");
                    }

                    if (!abortar) {
                        if (concluiu) {
                            success = true;
                        } else {
                            g_stat_timeouts++;
                            vga_print_string("\n[AHCI] timeout de comando.", 0, 39);
                            ahci_recuperar_porta(port, expected_clb, expected_ct);
                        }
                    }
                }
            }
        }
    }
    K_EXCEPT {
        vga_print_string("\n[AHCI Fault] excecao durante comando!", 0, 39);
        success = false;
        /* Somos donos da trava: recuperar para o proximo comando nao
           herdar estado ruim. */
        ahci_recuperar_porta(port, expected_clb, expected_ct);
    }
    K_END_TRY

    ahci_lock_release();
    return success;
}

/* ============================================================================
   [7] API PUBLICA
============================================================================ */

bool ahci_cmd_ler_setores(volatile ahci_port_reg_t* port, int port_no,
                          uint64_t lba, uint32_t count, uint64_t buffer_phys) {
    return ahci_comando(port, port_no, lba, count, buffer_phys, 0);
}

bool ahci_cmd_escrever_setores(volatile ahci_port_reg_t* port, int port_no,
                               uint64_t lba, uint32_t count, uint64_t buffer_phys) {
    return ahci_comando(port, port_no, lba, count, buffer_phys, 1);
}

/* ----------------------------------------------------------------------------
   Diagnostico: imprime os contadores no terminal do kernel.
   Util para entender se a recusa de comandos esta acontecendo sob carga.
---------------------------------------------------------------------------- */
void ahci_cmd_dump_stats(void) {
    char b[160];
    char n[24];

    terminal_print("\n[AHCI STATS]\n");

    terminal_print("  comandos:        ");
    int_to_string((uint64_t)g_stat_comandos, n);
    terminal_print(n); terminal_print("\n");

    terminal_print("  timeouts cmd:    ");
    int_to_string((uint64_t)g_stat_timeouts, n);
    terminal_print(n); terminal_print("\n");

    terminal_print("  falhas de trava: ");
    int_to_string((uint64_t)g_stat_lock_falhas, n);
    terminal_print(n); terminal_print("\n");

    terminal_print("  recoveries:      ");
    int_to_string((uint64_t)g_stat_recovery, n);
    terminal_print(n); terminal_print("\n");

    terminal_print("  erros device:    ");
    int_to_string((uint64_t)g_stat_erros_dev, n);
    terminal_print(n); terminal_print("\n");

    (void)b;
}
