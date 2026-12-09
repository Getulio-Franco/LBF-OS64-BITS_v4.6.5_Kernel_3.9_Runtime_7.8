/**
 * ============================================================================
 * FAT32 DIRECTORY MANAGEMENT - v4.0 (CONTEXTO POR PROCESSO)
 * ============================================================================
 *
 * ---------------------------------------------------------------------------
 * MUDANCA ESTRUTURAL
 * ---------------------------------------------------------------------------
 * Ate a v3.4 todas as funcoes liam disk_bpb, current_dir_cluster e
 * fat32_current_dev_id — GLOBAIS. Dois processos em unidades diferentes era
 * impossivel: o segundo sobrescrevia a geometria do primeiro.
 *
 * Agora cada operacao captura o contexto UMA VEZ via fat32_get_op_ctx() e
 * usa as variantes _ctx da logica. O change_directory escreve via
 * fat32_set_cwd(), que actualiza proc->fs.dir_cluster.
 *
 * ---------------------------------------------------------------------------
 * CORRECOES ALEM DO CONTEXTO
 * ---------------------------------------------------------------------------
 * [FIX 1] Filtro de entradas UNIFORME. O list_directory ignorava volume
 *         label (attr & 0x08) mas o get_entry_by_index nao. Com um label
 *         no volume, os indices divergiam e o readdir devolvia nomes
 *         desalinhados em relacao ao que o list mostrava.
 *
 * [FIX 2] create_directory duplicava fat32_create_dir com menos garantias:
 *         sem rollback, sem extensao do directorio pai, sem validar
 *         escrita. Agora e um alias fino.
 *
 * [FIX 3] Diagnostico de boot removido ([DBG] dev=, dump de 32 bytes).
 *         Cumpriu o seu papel ao localizar o bug do memset; agora so
 *         sujava o ecra.
 *
 * [FIX 4] Buffers de sector na PILHA em vez de kmalloc(512). Mais barato,
 *         nao falha, e visivel em qualquer CR3 tal como o heap.
 *
 * [FIX 5] Lock por volume em todas as operacoes. Antes nenhuma tomava
 *         lock — o create_directory escrevia sem proteccao.
 *
 * [FIX 6] Guarda de auto-loop na FAT em todos os percursos de cadeia.
 *
 * [FIX 7] get_entry_by_index aceita size_out / attr_out NULL.
 * ============================================================================
 */

#include "fs/fat32.h"
#include "fs/fat32_dir.h"
#include "fs/fat32_logic.h"
#include "fs/fat32_file.h"
#include "drivers/hw/ahci_hal.h"
#include "drivers/video.h"
#include "util/string.h"
#include "mem/heap.h"

extern int storage_read_sectors(uint8_t dev_id, uint32_t lba, uint32_t count, void* buffer);
extern int storage_write_sectors(uint8_t dev_id, uint32_t lba, uint32_t count, const void* buffer);

/* ============================================================================
   [1] FILTRO DE ENTRADAS — UNIFORME EM TODO O MODULO
   
   Tem de ser identico em listagem e enumeracao por indice, senao os
   indices divergem. Centralizado aqui para nao haver duas copias.
   
   Devolve:
     0 = entrada valida, contar/mostrar
     1 = ignorar (apagada, LFN, volume label)
     2 = fim do directorio (0x00), parar de percorrer
============================================================================ */

#define ENT_VALIDA   0
#define ENT_IGNORAR  1
#define ENT_FIM      2

static inline int classificar_entrada(const fat32_directory_entry_t* e) {
    uint8_t first = (uint8_t)e->filename[0];

    if (first == 0x00) return ENT_FIM;
    if (first == 0xE5) return ENT_IGNORAR;
    if (e->attributes == 0x0F) return ENT_IGNORAR;      /* LFN */
    if (e->attributes & 0x08) return ENT_IGNORAR;       /* volume label */

    return ENT_VALIDA;
}

static inline uint32_t entry_cluster_of(const fat32_directory_entry_t* e) {
    return (((uint32_t)e->cluster_high << 16) | e->cluster_low) & FAT32_CLUSTER_MASK;
}

/* ============================================================================
   [2] LISTAGEM NO TERMINAL TEXTO
============================================================================ */

void fat32_list_directory(uint32_t cluster) {
    fat32_op_ctx_t ctx;
    if (!fat32_get_op_ctx(&ctx)) {
        terminal_print("[FAT32] unidade nao disponivel\n");
        return;
    }

    /* cluster < 2 significa "directorio actual do contexto" */
    if (cluster < 2) cluster = ctx.dir_cluster;
    if (cluster < 2) cluster = ctx.bpb.root_cluster;

    __attribute__((aligned(16))) uint8_t sect[512];

    uint32_t spc    = ctx.bpb.sectors_per_cluster;
    uint32_t limite = fat32_max_cluster_ctx(&ctx);
    char nome[13];
    char num[16];
    int itens = 0;

    fat32_vol_lock(ctx.dev_id);

    while (cluster >= 2 && cluster < FAT32_EOC && cluster < limite) {
        uint32_t base_lba = fat32_cluster_to_lba_ctx(&ctx, cluster);

        for (uint32_t s = 0; s < spc; s++) {
            if (storage_read_sectors(ctx.dev_id, base_lba + s, 1, sect) == 0) {
                fat32_vol_unlock(ctx.dev_id);
                terminal_print("[FAT32] erro de leitura do directorio\n");
                return;
            }

            fat32_directory_entry_t* e = (fat32_directory_entry_t*)sect;

            for (int i = 0; i < 16; i++) {
                int cls = classificar_entrada(&e[i]);
                if (cls == ENT_FIM) goto fim;
                if (cls == ENT_IGNORAR) continue;

                fat32_format_name_for_display(nome, e[i].filename);

                if (e[i].attributes & 0x10) {
                    terminal_print("  <DIR>   ");
                    terminal_print(nome);
                    terminal_print("\n");
                } else {
                    terminal_print("  FILE    ");
                    terminal_print(nome);

                    /* alinha a coluna do tamanho */
                    int len = (int)strlen(nome);
                    for (int p = len; p < 14; p++) terminal_print(" ");

                    int_to_string(e[i].file_size, num);
                    terminal_print(num);
                    terminal_print(" bytes\n");
                }
                itens++;
            }
        }

        uint32_t next = fat32_get_next_cluster_ctx(&ctx, cluster);
        if (next == cluster) break;          /* auto-loop na FAT */
        cluster = next;
    }

fim:
    fat32_vol_unlock(ctx.dev_id);

    terminal_print("\n  ");
    int_to_string((uint32_t)itens, num);
    terminal_print(num);
    terminal_print(" item(ns)\n");
}

/* ============================================================================
   [3] CRIACAO — alias de fat32_create_dir
   
   [FIX] A versao anterior duplicava a logica com menos garantias: sem
   rollback da cadeia em falha, sem extensao do directorio pai quando
   cheio, sem verificar o retorno das escritas. O fat32_create_dir de
   fat32_file.c ja faz tudo isso correctamente.
============================================================================ */

int fat32_create_directory(const char* dir_name) {
    if (!dir_name) return -1;
    int rc = fat32_create_dir(dir_name);
    return (rc == FS_SUCCESS) ? 0 : -1;
}

/* ============================================================================
   [4] NAVEGACAO (CD)
   
   [FIX v4.0] Escreve via fat32_set_cwd(), que actualiza
   proc->fs.dir_cluster. Antes escrevia na global, partilhada por todos.
============================================================================ */

int fat32_change_directory(const char* folder_name) {
    if (!folder_name) return -1;

    fat32_op_ctx_t ctx;
    if (!fat32_get_op_ctx(&ctx)) return -1;

    uint32_t root = ctx.bpb.root_cluster;
    if (root < 2) root = 2;

    fat32_vol_lock(ctx.dev_id);

    /* --- casos especiais: raiz e "." --- */
    if (folder_name[0] == '\0' ||
        strcmp(folder_name, "/")  == 0 ||
        strcmp(folder_name, "\\") == 0 ||
        strcmp(folder_name, ".")  == 0) {
        fat32_vol_unlock(ctx.dev_id);
        if (folder_name[0] == '\0' ||
            strcmp(folder_name, "/")  == 0 ||
            strcmp(folder_name, "\\") == 0) {
            fat32_set_cwd(root);
        }
        /* "." fica onde esta */
        return 0;
    }

    /* --- ".." le a entrada do proprio directorio --- */
    if (strcmp(folder_name, "..") == 0) {
        uint32_t cur = ctx.dir_cluster;
        if (cur < 2) cur = root;

        /* na raiz, ".." fica na raiz */
        if (cur == root) {
            fat32_vol_unlock(ctx.dev_id);
            fat32_set_cwd(root);
            return 0;
        }

        char dotdot[11];
        fat32_to_83_filename("..", dotdot);

        fat32_directory_entry_t dd;
        if (fat32_find_in_dir_ctx(&ctx, cur, dotdot, &dd, NULL, NULL) != 0) {
            fat32_vol_unlock(ctx.dev_id);
            return -1;
        }

        uint32_t pai = entry_cluster_of(&dd);
        /* convencao FAT32: cluster 0 no ".." significa raiz */
        if (pai < 2) pai = root;

        fat32_vol_unlock(ctx.dev_id);
        fat32_set_cwd(pai);
        return 0;
    }

    /* --- nome simples ou caminho relativo --- */
    fat32_directory_entry_t entry;
    if (fat32_find_entry_ctx(&ctx, folder_name, &entry) != 0) {
        fat32_vol_unlock(ctx.dev_id);
        return -1;
    }

    if (!(entry.attributes & 0x10)) {
        fat32_vol_unlock(ctx.dev_id);
        return -1;                          /* nao e directorio */
    }

    uint32_t target = entry_cluster_of(&entry);
    if (target < 2) target = root;

    fat32_vol_unlock(ctx.dev_id);
    fat32_set_cwd(target);
    return 0;
}

/* ============================================================================
   [5] ENUMERACAO POR INDICE — versao com contexto
   
   Percorre a cadeia contando apenas entradas validas, com o MESMO filtro
   da listagem. Guarda de auto-loop.
============================================================================ */

int fat32_get_entry_by_index_ctx(const fat32_op_ctx_t* c, uint32_t cluster,
                                 int target_index, char* name_out,
                                 uint32_t* size_out, uint8_t* attr_out) {
    if (!c || !name_out || target_index < 0) return -1;

    if (cluster < 2) cluster = c->dir_cluster;
    if (cluster < 2) cluster = c->bpb.root_cluster;

    __attribute__((aligned(16))) uint8_t sect[512];

    uint32_t spc    = c->bpb.sectors_per_cluster;
    uint32_t limite = fat32_max_cluster_ctx(c);
    if (spc == 0) return -1;

    int idx = 0;

    while (cluster >= 2 && cluster < FAT32_EOC && cluster < limite) {
        uint32_t base_lba = fat32_cluster_to_lba_ctx(c, cluster);

        for (uint32_t s = 0; s < spc; s++) {
            if (storage_read_sectors(c->dev_id, base_lba + s, 1, sect) == 0)
                return -1;

            fat32_directory_entry_t* e = (fat32_directory_entry_t*)sect;

            for (int i = 0; i < 16; i++) {
                int cls = classificar_entrada(&e[i]);
                if (cls == ENT_FIM)     return 0;    /* fim do directorio */
                if (cls == ENT_IGNORAR) continue;

                if (idx == target_index) {
                    /* nome formatado: 12 chars + terminador = 13 */
                    fat32_format_name_for_display(name_out, e[i].filename);
                    if (size_out) *size_out = e[i].file_size;
                    if (attr_out) *attr_out = e[i].attributes;
                    return 1;
                }
                idx++;
            }
        }

        uint32_t next = fat32_get_next_cluster_ctx(c, cluster);
        if (next == cluster) break;
        cluster = next;
    }

    return 0;   /* passou do fim */
}

/* Wrapper publico: captura contexto e toma lock. */
int fat32_get_entry_by_index(uint32_t cluster, int target_index,
                             char* name_out, uint32_t* size_out, uint8_t* attr_out) {
    if (!name_out || target_index < 0) return -1;

    fat32_op_ctx_t ctx;
    if (!fat32_get_op_ctx(&ctx)) return -1;

    fat32_vol_lock(ctx.dev_id);
    int rc = fat32_get_entry_by_index_ctx(&ctx, cluster, target_index,
                                          name_out, size_out, attr_out);
    fat32_vol_unlock(ctx.dev_id);
    return rc;
}

/* ============================================================================
   [6] CONTAGEM — diagnostico e alocacao de buffers
============================================================================ */

int fat32_count_entries_ctx(const fat32_op_ctx_t* c, uint32_t cluster) {
    if (!c) return 0;

    if (cluster < 2) cluster = c->dir_cluster;
    if (cluster < 2) cluster = c->bpb.root_cluster;

    __attribute__((aligned(16))) uint8_t sect[512];

    uint32_t spc    = c->bpb.sectors_per_cluster;
    uint32_t limite = fat32_max_cluster_ctx(c);
    if (spc == 0) return 0;

    int total = 0;

    while (cluster >= 2 && cluster < FAT32_EOC && cluster < limite) {
        uint32_t base_lba = fat32_cluster_to_lba_ctx(c, cluster);

        for (uint32_t s = 0; s < spc; s++) {
            if (storage_read_sectors(c->dev_id, base_lba + s, 1, sect) == 0)
                return total;

            fat32_directory_entry_t* e = (fat32_directory_entry_t*)sect;
            for (int i = 0; i < 16; i++) {
                int cls = classificar_entrada(&e[i]);
                if (cls == ENT_FIM)     return total;
                if (cls == ENT_IGNORAR) continue;
                total++;
            }
        }

        uint32_t next = fat32_get_next_cluster_ctx(c, cluster);
        if (next == cluster) break;
        cluster = next;
    }
    return total;
}
