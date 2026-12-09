/**
 * ============================================================================
 * FAT32.C - CONTEXTO POR PROCESSO, MOUNT E ARBITRAGEM (v5.0)
 * ============================================================================
 *
 * ---------------------------------------------------------------------------
 * MUDANCA ESTRUTURAL v5.0: O CONTEXTO VIVE NO PROCESSO
 * ---------------------------------------------------------------------------
 * Ate a v4.x este ficheiro publicava a geometria montada nas GLOBAIS:
 *     disk_bpb, fat_start_sector, data_start_sector,
 *     current_dir_cluster, fat32_current_dev_id
 *
 * Isso tornava impossivel dois processos em unidades diferentes. O mount de
 * D: sobrescrevia a geometria que um leitor de C: estava a usar a meio.
 *
 * Agora:
 *   - unidades_sistema[dev] e a UNICA fonte de verdade da geometria
 *   - cada processo tem o seu fs_ctx_t (dev_id + dir_cluster) no process_t
 *   - fat32_get_op_ctx() devolve um SNAPSHOT imutavel para a operacao
 *   - as globais sao apenas um espelho do contexto activo, para compatibilidade
 *     com o terminal texto (Ring 0) e codigo legado. NENHUM caminho de I/O
 *     de fat32_file.c as le.
 *
 * ---------------------------------------------------------------------------
 * LOCK POR VOLUME
 * ---------------------------------------------------------------------------
 * fat32_vol_lock(dev) / fat32_vol_unlock(dev): um lock por unidade, com
 * cedencia de CPU. Operacoes em unidades distintas correm em paralelo.
 *
 * ---------------------------------------------------------------------------
 * ARBITRAGEM REVISTA
 * ---------------------------------------------------------------------------
 * Antes: qualquer reserva em unidade diferente bloqueava a troca. Era
 * necessario enquanto o contexto era global.
 *
 * Agora: a reserva e POR UNIDADE. Dois processos em C: e D: coexistem.
 * Dois processos a escrever na MESMA unidade serializam via vol_lock.
 * A reserva serve para operacoes compostas (exec, copy) que precisam de
 * estabilidade entre varias chamadas.
 *
 * ---------------------------------------------------------------------------
 * MANTIDO
 * ---------------------------------------------------------------------------
 * Mount com variaveis locais e validacao completa antes de publicar.
 * Buffer de sector na PILHA (nunca pmm_alloc_block — causava #PF em Ring 3).
 * FAT12/16 e exFAT/NTFS detectados explicitamente.
 * Bringup USB via ehci_bus_ready(), que corre blindado em contexto de kernel.
 * sanitize desativado.
 * ============================================================================
 */

#include "fs/fat32.h"
#include "drivers/video.h"
#include "drivers/proc.h"
#include "util/string.h"
#include "../mem/heap.h"
#include "fs/fat32_logic.h"
#include "drivers/pd/ehci_pci.h"
#include "drivers/pd/ehci_core.h"
#include "drivers/pd/storage.h"
#include "drivers/pd/ehci_storage.h"

#define FS_MAX_RESERVAS  32

/* --- abstracoes de baixo nivel --- */
extern int storage_read_sectors(uint8_t dev_id, uint32_t lba, uint32_t count, void* buffer);
extern int storage_write_sectors(uint8_t dev_id, uint32_t lba, uint32_t count, const void* buffer);

/* ============================================================================
   [1] ESTADO
   
   unidades_sistema[] e a fonte de verdade. As globais sao espelho.
============================================================================ */

/* [LEGADO] Espelho do contexto activo. Actualizado por fat32_sync_globals().
   Nenhum caminho de I/O de fat32_file.c le estas variaveis — usam o snapshot
   de fat32_get_op_ctx(). Mantidas para o terminal texto e codigo antigo. */
fat32_bpb_t disk_bpb;
uint32_t    current_dir_cluster = 2;
uint32_t    fat_start_sector;
uint32_t    data_start_sector;
uint32_t    fat32_partition_offset = 0;
uint8_t     fat32_current_dev_id = 0;

/* Fonte de verdade: geometria por unidade. 0=SATA/C:, 1=USB/D:, 2=USB/E: */
static fat32_volume_t unidades_sistema[3] = {0};

/* Trava de publicacao das globais e da tabela de unidades */
static volatile int fat_lock = 0;

/* O hardware USB so e acordado uma vez para todo o sistema */
static bool    usb_hardware_inicializado = false;
static uint8_t g_usb_addr_ativo = 0;

#define DISKINFO_MAX_FAT_SECTORS   2048u

extern int storage_dev_pronto(uint8_t dev_id);
extern int storage_usb_write_habilitada(void);

static void fat32_log(const char* msg) {
    terminal_print("[FAT32] ");
    terminal_print(msg);
    terminal_print("\n");
}

/* ============================================================================
   [2] TRAVAS
   
   fat_ctx_lock  — protege a tabela de unidades e o espelho global
   fat32_vol_lock — protege o I/O de uma unidade especifica
   
   Ambas cedem CPU apos algumas tentativas: girar sem ceder com o cli da
   syscall podia travar se o dono fosse preemptado.
============================================================================ */

static void fat_ctx_lock(void) {
    uint32_t t = 0;
    while (__sync_lock_test_and_set(&fat_lock, 1)) {
        __asm__ volatile("pause");
        if (++t > 2000) { t = 0; force_reschedule(); }
    }
}

static void fat_ctx_unlock(void) {
    __sync_lock_release(&fat_lock);
}

static volatile int g_vol_lock[3] = {0, 0, 0};

void fat32_vol_lock(uint8_t dev_id) {
    if (dev_id >= 3) return;
    uint32_t t = 0;
    while (__sync_lock_test_and_set(&g_vol_lock[dev_id], 1)) {
        __asm__ volatile("pause");
        if (++t > 2000) { t = 0; force_reschedule(); }
    }
}

void fat32_vol_unlock(uint8_t dev_id) {
    if (dev_id >= 3) return;
    __sync_lock_release(&g_vol_lock[dev_id]);
}

/* ============================================================================
   [3] ESPELHO GLOBAL
   
   Copia a geometria da unidade activa para as globais legadas. Chamado
   quando um processo faz bind ou troca de unidade, para que o terminal
   texto e codigo antigo vejam o mesmo contexto.
   
   NAO e usado pelos caminhos de I/O modernos.
============================================================================ */

static void fat32_sync_globals(uint8_t dev_id, uint32_t dir_cluster) {
    if (dev_id >= 3) return;
    if (!unidades_sistema[dev_id].inicializado) return;

    fat_ctx_lock();

    fat32_current_dev_id   = dev_id;
    disk_bpb               = unidades_sistema[dev_id].bpb;
    fat_start_sector       = unidades_sistema[dev_id].fat_start;
    data_start_sector      = unidades_sistema[dev_id].data_start;
    fat32_partition_offset = unidades_sistema[dev_id].partition_offset;
    current_dir_cluster    = dir_cluster;

    fat_ctx_unlock();
}

/* ============================================================================
   [4] CONTEXTO DA OPERACAO
   
   Devolve um SNAPSHOT: copia a geometria, nao guarda ponteiro. Quem chama
   usa este valor ate ao fim da operacao, mesmo que outro processo troque
   de unidade nesse intervalo.
============================================================================ */

int fat32_get_op_ctx(fat32_op_ctx_t* out) {
    if (!out) return 0;

    process_t* me = get_current_process();

    uint8_t  dev;
    uint32_t dir;

    if (me && me->fs.valido) {
        /* contexto PROPRIO deste processo */
        dev = me->fs.dev_id;
        dir = me->fs.dir_cluster;
    } else {
        /* Ring 0 / boot / processo sem bind: espelho global */
        dev = fat32_current_dev_id;
        dir = current_dir_cluster;
    }

    if (dev >= 3) return 0;

    /* leitura da tabela sob lock: o mount pode estar a publicar */
    fat_ctx_lock();
    int pronto = unidades_sistema[dev].inicializado;
    if (pronto) {
        out->dev_id           = dev;
        out->bpb              = unidades_sistema[dev].bpb;
        out->fat_start        = unidades_sistema[dev].fat_start;
        out->data_start       = unidades_sistema[dev].data_start;
        out->partition_offset = unidades_sistema[dev].partition_offset;
    }
    fat_ctx_unlock();

    if (!pronto) return 0;

    out->dir_cluster = dir;

    if (out->bpb.sectors_per_cluster == 0) return 0;
    if (out->bpb.bytes_per_sector != 512)  return 0;
    if (out->dir_cluster < 2) out->dir_cluster = out->bpb.root_cluster;
    if (out->dir_cluster < 2) out->dir_cluster = 2;

    return 1;
}

/* ============================================================================
   CONTEXTO DE UNIDADE ARBITRARIA
   
   [NOVO v5.0] Para operacoes cross-volume (xcopy). Ao contrario do
   fat32_get_op_ctx, nao depende do processo chamador: constroi o snapshot
   de QUALQUER unidade montada, a partir da tabela unidades_sistema[].
   
   A leitura da tabela e feita sob fat_ctx_lock, porque um mount pode
   estar a publicar nesse instante.
   
   dir == 0 significa "raiz da unidade".
   
   Devolve 1 se a unidade esta montada e a geometria e valida, 0 caso
   contrario. Quem chama deve tomar fat32_vol_lock(dev) antes de fazer I/O.
============================================================================ */
int fat32_ctx_de_unidade(uint8_t dev, uint32_t dir, fat32_op_ctx_t* out) {
    if (!out || dev >= FAT32_MAX_DEV) return 0;

    fat_ctx_lock();
    int pronto = unidades_sistema[dev].inicializado;
    if (pronto) {
        out->dev_id           = dev;
        out->bpb              = unidades_sistema[dev].bpb;
        out->fat_start        = unidades_sistema[dev].fat_start;
        out->data_start       = unidades_sistema[dev].data_start;
        out->partition_offset = unidades_sistema[dev].partition_offset;
    }
    fat_ctx_unlock();

    if (!pronto) return 0;

    if (dir < 2) dir = out->bpb.root_cluster;
    if (dir < 2) dir = 2;
    out->dir_cluster = dir;

    /* mesma validacao do get_op_ctx: geometria confiavel */
    if (out->bpb.sectors_per_cluster == 0) return 0;
    if (out->bpb.bytes_per_sector != 512)  return 0;

    return 1;
}

/* ============================================================================
   [5] CONTEXTO POR UNIDADE
============================================================================ */

void fat32_salvar_contexto_disco(uint8_t dev_id) {
    if (dev_id >= 3) return;

    fat_ctx_lock();

    unidades_sistema[dev_id].bpb              = disk_bpb;
    unidades_sistema[dev_id].fat_start        = fat_start_sector;
    unidades_sistema[dev_id].data_start       = data_start_sector;
    unidades_sistema[dev_id].root_cluster     = disk_bpb.root_cluster;
    unidades_sistema[dev_id].partition_offset = fat32_partition_offset;

    if (unidades_sistema[dev_id].inicializado == 0)
        unidades_sistema[dev_id].current_cluster = disk_bpb.root_cluster;
    else
        unidades_sistema[dev_id].current_cluster = current_dir_cluster;

    unidades_sistema[dev_id].inicializado = 1;

    fat_ctx_unlock();
}

int fat32_unidade_pronta(uint8_t dev_id) {
    if (dev_id >= 3) return 0;
    return unidades_sistema[dev_id].inicializado ? 1 : 0;
}

/* ============================================================================
   [6] BIND / RELEASE — contexto do processo
   
   [FIX v5.0] O bind escreve em proc->fs, nao nas globais. Cada processo
   fica com a sua unidade e o seu diretorio.
   
   A reserva na tabela e POR UNIDADE: impede duas operacoes compostas
   concorrentes na mesma unidade. Unidades diferentes coexistem.
============================================================================ */

typedef struct {
    uint64_t pid;
    uint8_t  dev_id;
    uint8_t  ativo;
} fs_reserva_t;

static fs_reserva_t g_reservas[FS_MAX_RESERVAS];
static volatile int g_reserva_lock = 0;

static void reserva_lock(void) {
    uint32_t t = 0;
    while (__sync_lock_test_and_set(&g_reserva_lock, 1)) {
        __asm__ volatile("pause");
        if (++t > 2000) { t = 0; force_reschedule(); }
    }
}

static void reserva_unlock(void) {
    __sync_lock_release(&g_reserva_lock);
}

/* Remove reservas de processos mortos. Chamado SOB lock. */
static void reserva_limpar_mortas(void) {
    for (int i = 0; i < FS_MAX_RESERVAS; i++) {
        if (!g_reservas[i].ativo) continue;
        if (find_process_by_pid(g_reservas[i].pid) == NULL) {
            g_reservas[i].ativo = 0;
            g_reservas[i].pid   = 0;
        }
    }
}

/* [FIX v5.0] Conflito apenas na MESMA unidade. Antes bloqueava qualquer
   unidade diferente, o que impedia C: e D: em processos distintos. */
static int reserva_conflito(uint8_t dev_id, uint64_t meu_pid) {
    for (int i = 0; i < FS_MAX_RESERVAS; i++) {
        if (!g_reservas[i].ativo) continue;
        if (g_reservas[i].pid == meu_pid) continue;
        if (g_reservas[i].dev_id == dev_id) return 1;   /* MESMA unidade */
    }
    return 0;
}

static int reserva_set(uint8_t dev_id, uint64_t meu_pid) {
    for (int i = 0; i < FS_MAX_RESERVAS; i++) {
        if (g_reservas[i].ativo && g_reservas[i].pid == meu_pid) {
            g_reservas[i].dev_id = dev_id;
            return 1;
        }
    }
    for (int i = 0; i < FS_MAX_RESERVAS; i++) {
        if (!g_reservas[i].ativo) {
            g_reservas[i].ativo  = 1;
            g_reservas[i].pid    = meu_pid;
            g_reservas[i].dev_id = dev_id;
            return 1;
        }
    }
    return 0;   /* tabela cheia */
}

int fat32_bind_unidade(uint8_t dev_id) {
    if (dev_id >= 3) return 0;

    process_t* me = get_current_process();
    uint64_t meu_pid = me ? me->pid : 0;

    /* garante que a unidade esta montada (auto-init USB se preciso) */
    if (!unidades_sistema[dev_id].inicializado) {
        if (!fat32_mudar_disco_ativo(dev_id)) return 0;
    }

    reserva_lock();
    reserva_limpar_mortas();

    if (reserva_conflito(dev_id, meu_pid)) {
        reserva_unlock();
        return 0;
    }

    int ok = reserva_set(dev_id, meu_pid);
    reserva_unlock();

    if (!ok) return 0;

    /* [FIX v5.0] escreve o contexto NO PROCESSO */
    if (me) {
        if (!me->fs.valido || me->fs.dev_id != dev_id) {
            me->fs.dev_id      = dev_id;
            me->fs.dir_cluster = unidades_sistema[dev_id].root_cluster;
            if (me->fs.dir_cluster < 2) me->fs.dir_cluster = 2;
        }
        me->fs.valido = 1;

        /* espelho global para o terminal texto / codigo legado */
        fat32_sync_globals(dev_id, me->fs.dir_cluster);
    } else {
        /* Ring 0 sem processo: so o espelho */
        fat32_sync_globals(dev_id, unidades_sistema[dev_id].root_cluster);
    }

    return 1;
}

void fat32_release_unidade(void) {
    process_t* me = get_current_process();
    uint64_t meu_pid = me ? me->pid : 0;

    reserva_lock();
    for (int i = 0; i < FS_MAX_RESERVAS; i++) {
        if (g_reservas[i].ativo && g_reservas[i].pid == meu_pid) {
            g_reservas[i].ativo = 0;
            g_reservas[i].pid   = 0;
        }
    }
    reserva_unlock();

    /* NOTA: nao limpa me->fs.valido. O processo continua na sua unidade
       e no seu diretorio; apenas liberta a reserva de exclusividade. */
}

void fat32_release_unidade_pid(uint64_t pid) {
    if (pid == 0) return;

    reserva_lock();
    for (int i = 0; i < FS_MAX_RESERVAS; i++) {
        if (g_reservas[i].ativo && g_reservas[i].pid == pid) {
            g_reservas[i].ativo = 0;
            g_reservas[i].pid   = 0;
        }
    }
    reserva_unlock();
}

int fat32_unidade_ocupada(void) {
    int n = 0;
    reserva_lock();
    reserva_limpar_mortas();
    for (int i = 0; i < FS_MAX_RESERVAS; i++)
        if (g_reservas[i].ativo) n++;
    reserva_unlock();
    return n;
}

/* ============================================================================
   [7] CHDIR POR PROCESSO
   
   [FIX v5.0] Escreve em proc->fs.dir_cluster, nao na global. Dois
   terminais passam a ter directorios independentes.
   
   Devolve o cluster resultante em out_cluster para o caller poder
   actualizar o seu proprio estado se precisar.
============================================================================ */

int fat32_set_cwd(uint32_t cluster) {
    process_t* me = get_current_process();

    if (cluster < 2) cluster = 2;

    if (me && me->fs.valido) {
        me->fs.dir_cluster = cluster;
        fat32_sync_globals(me->fs.dev_id, cluster);
    } else {
        current_dir_cluster = cluster;
    }
    return 1;
}

uint32_t fat32_get_cwd(void) {
    process_t* me = get_current_process();
    if (me && me->fs.valido) return me->fs.dir_cluster;
    return current_dir_cluster;
}

/* ============================================================================
   [8] TROCA DE UNIDADE
============================================================================ */

int fat32_tentar_trocar_unidade(uint8_t dev_id) {
    if (dev_id >= 3) return 0;

    process_t* me = get_current_process();
    uint64_t meu_pid = me ? me->pid : 0;

    reserva_lock();
    reserva_limpar_mortas();

    /* [FIX v5.0] conflito apenas na MESMA unidade */
    if (reserva_conflito(dev_id, meu_pid)) {
        reserva_unlock();
        terminal_print("\n[SISTEMA] Outro processo esta a operar nesta unidade.\n");
        return -1;
    }

    reserva_set(dev_id, meu_pid);
    reserva_unlock();

    if (!fat32_mudar_disco_ativo(dev_id)) {
        fat32_release_unidade_pid(meu_pid);
        return 0;
    }

    /* publica o contexto no processo */
    if (me) {
        me->fs.dev_id      = dev_id;
        me->fs.dir_cluster = unidades_sistema[dev_id].root_cluster;
        if (me->fs.dir_cluster < 2) me->fs.dir_cluster = 2;
        me->fs.valido      = 1;
    }

    fat32_sync_globals(dev_id, me ? me->fs.dir_cluster
                                  : unidades_sistema[dev_id].root_cluster);

    return 1;
}

/* ============================================================================
   [9] AUTO-INIT USB
   
   O bringup fisico vive em ehci_bus_ready(), blindado em contexto de
   kernel e idempotente. Aqui apenas consultamos o estado.
============================================================================ */

int fat32_mudar_disco_ativo(uint8_t dev_id) {
    if (dev_id >= 3) {
        fat32_log("ERRO: ID de dispositivo invalido.");
        return 0;
    }

    if (dev_id == 1 || dev_id == 2) {
        if (unidades_sistema[dev_id].inicializado == 0) {

            uint8_t usb_addr = 0;

            if (!usb_hardware_inicializado) {
                terminal_print("\n[USB] Verificando barramento fisico...\n");

                if (!ehci_bus_ready()) {
                    terminal_print("USB: barramento nao operacional (sem pendrive?).\n");
                    return 0;
                }

                usb_addr = ehci_bus_addr();
                if (usb_addr == 0) {
                    terminal_print("USB: dispositivo sem endereco.\n");
                    return 0;
                }

                g_usb_addr_ativo = usb_addr;
                usb_hardware_inicializado = true;

            } else {
                terminal_print("\n[USB] Controladora ja ativa. Mapeando unidade logica...\n");
                usb_addr = g_usb_addr_ativo;
            }

            if (usb_addr == 0) {
                terminal_print("USB: [FALHA] dispositivo sem endereco atribuido.\n");
                return 0;
            }

            uint32_t usb_max_lba = 0;
            uint32_t usb_block_size = 512;

            if (!ehci_storage_init(usb_addr, &usb_max_lba, &usb_block_size)) {
                terminal_print("USB STORAGE: [FALHA] SCSI nao respondeu.\n");
                return 0;
            }

            {
                char n[16];
                vga_print_string("[USB DIAG] scsi ok addr=", 0, 39);
                int_to_string(usb_addr, n); vga_print_string(n, 0, 39);
                vga_print_string(" maxlba=", 0, 39);
                int_to_string(usb_max_lba, n); vga_print_string(n, 0, 39);
                vga_print_string(" bsize=", 0, 39);
                int_to_string(usb_block_size, n); vga_print_string(n, 0, 39);
                vga_print_string("\n", 0, 39);
            }

            storage_register_device(
                dev_id, "USB Flash Drive", usb_max_lba, usb_block_size,
                (storage_read_func_t)ehci_storage_read_sectors,
                (storage_write_func_t)ehci_storage_write_sectors
            );

            if (!fat32_mount(dev_id)) {
                terminal_print("[FAT32] Falha ao montar volume do Pendrive.\n");
                storage_unregister_device(dev_id);
                return 0;
            }

            terminal_print("[USB] Unidade configurada e montada automaticamente!\n");
        }
    }

    if (unidades_sistema[dev_id].inicializado == 0) {
        fat32_log("ERRO: Unidade nao inicializada/disponivel.");
        return 0;
    }

    /* [FIX v5.0] NAO troca mais as globais aqui. Isso era o que fazia um
       processo mudar a geometria debaixo de outro. A publicacao no
       contexto do chamador e feita por tentar_trocar_unidade / bind. */
    return 1;
}

/* ============================================================================
   [10] MOUNT
   
   [FIX v5.0] Publica APENAS em unidades_sistema[dev]. As globais nao sao
   tocadas — era o ultimo ponto onde um processo sobrescrevia a geometria
   de outro a meio de uma leitura.
   
   Buffer de sector na PILHA, nunca no PMM: o endereco fisico baixo so
   esta mapeado no PML4 do kernel, e o mount corre em syscall Ring 3.
   Medido no panic: rip=0x8141 rdi=0x19ED000 rsi=0xCC rdx=0x200.
============================================================================ */

int fat32_mount(uint8_t dev_id) {
    if (dev_id >= 3) return 0;

    fat32_bpb_t bpb_tmp;
    uint32_t fat_start_tmp  = 0;
    uint32_t data_start_tmp = 0;
    uint32_t partoff_tmp    = 0;
    uint32_t root_tmp       = 0;

    uint8_t sector_buffer[512] __attribute__((aligned(8)));

    memset(&bpb_tmp, 0, sizeof(fat32_bpb_t));

    /* --- 10.1 sector 0 --- */
    memset(sector_buffer, 0xCC, 512);

    if (storage_read_sectors(dev_id, 0, 1, sector_buffer) == 0) {
        fat32_log("ERRO: Falha ao ler o setor 0.");
        return 0;
    }
    if (sector_buffer[510] != 0x55 || sector_buffer[511] != 0xAA) {
        fat32_log("ERRO: setor 0 sem assinatura 55AA.");
        return 0;
    }

    /* --- 10.2 formatos nao suportados --- */
    if (memcmp(&sector_buffer[3], "EXFAT   ", 8) == 0) {
        fat32_log("Volume exFAT: nao suportado. Reformate como FAT32.");
        return 0;
    }
    if (memcmp(&sector_buffer[3], "NTFS    ", 8) == 0) {
        fat32_log("Volume NTFS: nao suportado. Use FAT32.");
        return 0;
    }

    /* --- 10.3 MBR ou superfloppy --- */
    int eh_vbr_direto = (sector_buffer[0] == 0xEB || sector_buffer[0] == 0xE9);

    if (eh_vbr_direto) {
        partoff_tmp = 0;
    } else {
        mbr_partition_t* p1 = (mbr_partition_t*)&sector_buffer[446];
        uint32_t lba  = p1->lba_start;
        uint8_t  tipo = p1->partition_type;

        if (tipo == 0x0B || tipo == 0x0C || tipo == 0x06 ||
            tipo == 0x0E || tipo == 0x01) {
            if (lba > 0 && lba < 120000000) partoff_tmp = lba;
        }
        if (partoff_tmp == 0) {
            fat32_log("AVISO: MBR sem particao reconhecida. Tentando 2048.");
            partoff_tmp = 2048;
        }
    }

    /* --- 10.4 VBR --- */
    if (partoff_tmp != 0) {
        memset(sector_buffer, 0xCC, 512);
        if (storage_read_sectors(dev_id, partoff_tmp, 1, sector_buffer) == 0) {
            fat32_log("ERRO: nao respondeu no VBR.");
            return 0;
        }
    }

    if (sector_buffer[510] != 0x55 || sector_buffer[511] != 0xAA) {
        fat32_log("ERRO: Assinatura invalida no VBR.");
        return 0;
    }
    if (memcmp(&sector_buffer[3], "EXFAT   ", 8) == 0 ||
        memcmp(&sector_buffer[3], "NTFS    ", 8) == 0) {
        fat32_log("Particao exFAT/NTFS: nao suportada. Use FAT32.");
        return 0;
    }

    memcpy(&bpb_tmp, sector_buffer, sizeof(fat32_bpb_t));

    /* --- 10.5 FAT12/16 --- */
    if (bpb_tmp.fat_size_16 != 0 && bpb_tmp.root_entries != 0) {
        fat32_log("Volume FAT12/FAT16: nao suportado. Reformate como FAT32.");
        return 0;
    }

    /* --- 10.6 validacao da geometria --- */
    uint32_t fat_size = (bpb_tmp.fat_size_16 != 0)
                      ? bpb_tmp.fat_size_16 : bpb_tmp.fat_size_32;

    int geo_ok = 1;
    if (bpb_tmp.bytes_per_sector != 512) geo_ok = 0;
    if (bpb_tmp.sectors_per_cluster == 0 ||
        bpb_tmp.sectors_per_cluster > 128) geo_ok = 0;
    if (bpb_tmp.reserved_sectors == 0) geo_ok = 0;
    if (bpb_tmp.fat_count == 0 || bpb_tmp.fat_count > 4) geo_ok = 0;
    if (fat_size == 0) geo_ok = 0;
    if (bpb_tmp.root_cluster < 2) geo_ok = 0;

    if (!geo_ok) {
        char n[16];
        terminal_print("[FAT32] GEOMETRIA INVALIDA: bps=");
        int_to_string(bpb_tmp.bytes_per_sector, n); terminal_print(n);
        terminal_print(" spc=");
        int_to_string(bpb_tmp.sectors_per_cluster, n); terminal_print(n);
        terminal_print(" rsvd=");
        int_to_string(bpb_tmp.reserved_sectors, n); terminal_print(n);
        terminal_print(" nfats=");
        int_to_string(bpb_tmp.fat_count, n); terminal_print(n);
        terminal_print(" fatsz=");
        int_to_string(fat_size, n); terminal_print(n);
        terminal_print(" root=");
        int_to_string(bpb_tmp.root_cluster, n); terminal_print(n);
        terminal_print("\n");
        fat32_log("Mount abortado: geometria nao confiavel.");
        return 0;
    }

    /* --- 10.7 offsets --- */
    fat_start_tmp  = partoff_tmp + bpb_tmp.reserved_sectors;
    data_start_tmp = fat_start_tmp + (bpb_tmp.fat_count * fat_size);
    root_tmp       = bpb_tmp.root_cluster;

    /* [SEGURANCA] sanitize DESATIVADO: escreve nas entradas 0/1/raiz da FAT.
       Reativar somente com geometria comprovada em todos os dispositivos. */

    /* --- 10.8 PUBLICACAO: apenas na tabela por unidade -------------------
       [FIX v5.0] As GLOBAIS NAO sao tocadas. Um mount de D: ja nao altera
       a geometria que um leitor de C: esta a usar.
    -------------------------------------------------------------------- */
    fat32_vol_lock(dev_id);
    fat_ctx_lock();

    unidades_sistema[dev_id].bpb              = bpb_tmp;
    unidades_sistema[dev_id].fat_start        = fat_start_tmp;
    unidades_sistema[dev_id].data_start       = data_start_tmp;
    unidades_sistema[dev_id].root_cluster     = root_tmp;
    unidades_sistema[dev_id].partition_offset = partoff_tmp;
    unidades_sistema[dev_id].current_cluster  = root_tmp;
    unidades_sistema[dev_id].inicializado     = 1;

    fat_ctx_unlock();
    fat32_vol_unlock(dev_id);

    /* Se ainda nao ha nenhuma unidade activa (boot), define o espelho
       global para esta. Caso contrario deixa o espelho como esta. */
    if (fat32_current_dev_id == 0 && !disk_bpb.sectors_per_cluster) {
        fat32_sync_globals(dev_id, root_tmp);
    }

    if (dev_id == 0)      fat32_log("Montado via SATA (Disco 0 -> C:)!");
    else if (dev_id == 1) fat32_log("Montado via USB (Disco 1 -> D:)!");
    else if (dev_id == 2) fat32_log("Montado via USB (Disco 2 -> E:)!");

    return 1;
}

/* Devolve o pid com reserva nesta unidade, 0 se livre */
uint64_t fat32_reserva_dono(uint8_t dev) {
    uint64_t dono = 0;
    fat_ctx_lock();
    for (int i = 0; i < FS_MAX_RESERVAS; i++) {
        if (g_reservas[i].pid != 0 && g_reservas[i].dev_id == dev) {
            dono = g_reservas[i].pid;
            break;
        }
    }
    fat_ctx_unlock();
    return dono;
}

/* Endereco USB atribuido a esta unidade, 0 se nao enumerado */
/*uint32_t fat32_usb_addr(uint8_t dev) {
    (void)dev;
    // enquanto nao houver mapa dev->addr, devolve o addr global 
    extern int ehci_bus_get_addr(void);
    return (uint32_t)ehci_bus_get_addr();
}*/

/* Endereco USB atribuido a esta unidade.
   [NOTA] Enquanto nao houver mapa dev->addr, devolvemos 0.
   O campo aparece como "nao enumerado" no Disk Manager, o que e
   honesto: so temos um pendrive e o addr global nao distingue unidades. */
uint32_t fat32_usb_addr(uint8_t dev) {
    (void)dev;
    return 0;
}

/* ============================================================================
   SYS_DISK_INFO (98) — INFORMACAO DE UNIDADE PARA O RING 3
   
   Geometria da tabela unidades_sistema[] sob fat_ctx_lock.
   Contagem de clusters livres percorre a FAT sob vol_lock, com tecto
   de sectores para nao bloquear volumes grandes.
============================================================================ */

int fat32_disk_info(uint8_t dev, int contar_espaco, disk_info_t* out) {
    if (!out || dev >= FAT32_MAX_DEV) return 0;

    memset(out, 0, sizeof(disk_info_t));
    out->dev_id = dev;
    out->free_clusters = 0xFFFFFFFFu;

    /* ---- presenca e nome ---- */
    out->presente = (uint8_t)(storage_dev_pronto(dev) ? 1 : 0);
    if (dev == 0)      strncpy(out->name, "SATA HDD (AHCI)", 31);
    else if (dev == 1) strncpy(out->name, "USB Flash 1 (EHCI)", 31);
    else               strncpy(out->name, "USB Flash 2 (EHCI)", 31);
    out->name[31] = '\0';

    /* ---- geometria sob lock ---- */
    fat_ctx_lock();
    int pronto = unidades_sistema[dev].inicializado;
    if (pronto) {
        fat32_bpb_t b = unidades_sistema[dev].bpb;
        out->bytes_per_sector    = b.bytes_per_sector;
        out->sectors_per_cluster = b.sectors_per_cluster;
        out->total_sectors       = b.total_sectors_32;
        out->num_fats            = b.fat_count;
        out->sectors_per_fat     = b.fat_size_32;
        out->reserved_sectors    = b.reserved_sectors;
        out->root_cluster        = b.root_cluster;
        out->volume_serial       = b.volume_id;
        memcpy(out->label, b.volume_label, 11);
        out->label[11] = '\0';
        out->partition_offset    = unidades_sistema[dev].partition_offset;
        out->fat_start           = unidades_sistema[dev].fat_start;
        out->data_start          = unidades_sistema[dev].data_start;
    }
    fat_ctx_unlock();

    out->montada       = (uint8_t)(pronto ? 1 : 0);
    out->block_size    = out->bytes_per_sector;
    out->cluster_bytes = out->sectors_per_cluster * out->bytes_per_sector;

    /* trim do label: FAT preenche com espacos */
    {
        int l = (int)strlen(out->label);
        while (l > 0 && out->label[l-1] == ' ') out->label[--l] = '\0';
    }

    if (!pronto) {
        strncpy(out->fs_type, "-", 7);
        out->fs_type[7] = '\0';
        return 1;
    }

    strncpy(out->fs_type, "FAT32", 7);
    out->fs_type[7] = '\0';

    out->write_ok      = (uint8_t)((dev == 0 || storage_usb_write_habilitada()) ? 1 : 0);
    out->reservada_por = fat32_reserva_dono(dev);
    out->usb_addr      = fat32_usb_addr(dev);

    /* ---- clusters e espaco ---- */
        /* ---- clusters e espaco ---- */
    {
        fat32_op_ctx_t ctx;
        if (fat32_ctx_de_unidade(dev, 0, &ctx)) {
            uint32_t maxc = fat32_max_cluster_ctx(&ctx);
            out->total_clusters = (maxc > 2) ? (maxc - 2) : 0;

            if (contar_espaco) {
                uint64_t livres = 0;
                int obtido = 0;

                /* ==================================================
                   TENTATIVA 1: sector FSInfo (rapido e exacto)
                   
                   O FAT32 mantem aqui o contador de clusters livres.
                   Estrutura:
                     0x000  assinatura 0x41615252
                     0x1E4  assinatura 0x61417272
                     0x1E8  free_count  (0xFFFFFFFF = desconhecido)
                     0x1EC  next_free
                     0x1FC  assinatura 0xAA550000
                   
                   Le UM sector em vez de milhares. Se as assinaturas
                   conferirem e o valor for plausivel, usamos.
                ================================================== */
                if (ctx.bpb.fs_info_sector != 0 && ctx.bpb.fs_info_sector != 0xFFFF) {
                    __attribute__((aligned(16))) uint8_t fi[512];
                    uint32_t lba_fi = ctx.partition_offset + ctx.bpb.fs_info_sector;

                    fat32_vol_lock(dev);
                    int ok = storage_read_sectors(dev, lba_fi, 1, fi);
                    fat32_vol_unlock(dev);

                    if (ok != 0) {
                        uint32_t sig1, sig2, sig3, fc;
                        memcpy(&sig1, fi + 0x000, 4);
                        memcpy(&sig2, fi + 0x1E4, 4);
                        memcpy(&fc,   fi + 0x1E8, 4);
                        memcpy(&sig3, fi + 0x1FC, 4);

                        if (sig1 == 0x41615252u &&
                            sig2 == 0x61417272u &&
                            sig3 == 0xAA550000u &&
                            fc != 0xFFFFFFFFu &&
                            fc <= out->total_clusters) {
                            livres = fc;
                            obtido = 1;
                        }
                    }
                }

                /* ==================================================
                   TENTATIVA 2: varrimento COMPLETO da FAT
                   
                   Sem estimativa proporcional — era ela que inflacionava
                   o "em uso". Se vamos contar, contamos tudo.
                   
                   Custo: sectors_per_fat leituras de 1 sector.
                   No pendrive de 57 GB sao 14667 — alguns segundos,
                   mas o valor fica EXACTO.
                ================================================== */
                if (!obtido) {
                    uint64_t liv = 0, usa = 0;
                    uint32_t spf  = ctx.bpb.fat_size_32;
                    uint32_t base = ctx.fat_start;

                    __attribute__((aligned(16))) uint8_t sect[512];

                    fat32_vol_lock(dev);
                    for (uint32_t s = 0; s < spf; s++) {
                        if (storage_read_sectors(dev, base + s, 1, sect) == 0) continue;
                        uint32_t* e = (uint32_t*)sect;
                        for (int i = 0; i < 128; i++) {
                            uint32_t v = e[i] & FAT32_CLUSTER_MASK;
                            if (v == 0) liv++;
                            else usa++;
                        }
                    }
                    fat32_vol_unlock(dev);

                    /* entradas 0 e 1 nao representam clusters */
                    if (liv >= 2) liv -= 2;
                    else if (usa >= 2) usa -= 2;

                    /* sanidade: nao pode exceder o total */
                    if (liv > out->total_clusters) liv = out->total_clusters;

                    livres = liv;
                    obtido = 1;
                }

                if (obtido) {
                    out->free_clusters = livres;
                    out->used_clusters = (out->total_clusters > livres)
                                       ? (out->total_clusters - livres) : 0;
                }
            }
        }
    }

    return 1;
}
