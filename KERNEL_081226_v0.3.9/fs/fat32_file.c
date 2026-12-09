/* ============================================================================
   FAT32 FILE OPERATIONS v4.0 - LBF-OS64BITS
   
   ---------------------------------------------------------------------------
   MUDANCA ESTRUTURAL: CONTEXTO POR PROCESSO
   ---------------------------------------------------------------------------
   Ate a v3.4 todas as funcoes liam estado GLOBAL:
       disk_bpb, current_dir_cluster, fat32_current_dev_id
   
   Isso tornava impossivel dois processos em unidades diferentes: o segundo
   sobrescrevia a geometria do primeiro. Pior — mesmo com a tabela g_reservas
   a proteger, havia janelas entre calcular o LBA e ler o sector.
   
   Agora cada operacao:
     1. captura o contexto UMA VEZ via fat32_get_op_ctx(&ctx)
     2. toma o lock DO VOLUME (nao global)
     3. usa apenas ctx.* e as variantes _ctx das funcoes de logica
   
   Nenhum acesso a globais dentro dos caminhos de I/O. Outro processo pode
   trocar de unidade livremente sem afectar esta operacao.
   
   ---------------------------------------------------------------------------
   LOCK POR VOLUME
   ---------------------------------------------------------------------------
   Antes: um unico fat32_lock global. Dois processos em unidades diferentes
   ficavam serializados sem necessidade, e o spin girava sem ceder CPU.
   
   Agora: fat32_vol_lock(dev) / fat32_vol_unlock(dev). Um lock por unidade,
   com cedencia de CPU apos algumas tentativas.
   
   O simbolo fat32_lock continua definido para compatibilidade com codigo
   externo que o referencie, mas NAO e usado nos caminhos de I/O deste ficheiro.
   
   ---------------------------------------------------------------------------
   MANTIDO da v3.4
   ---------------------------------------------------------------------------
   (1) Sucesso exige leitura ESCRITA completa — nunca sucesso silencioso
       com buffer parcial.
   (2) Reserva do cluster na FAT ANTES de gravar conteudo.
   (3) Entrada de diretorio actualizada ANTES de libertar o lock.
   (4) Rollback de cadeia em qualquer falha (sem clusters orfaos).
   (5) Deteccao de fim-de-cadeia prematuro e de loop na FAT.
   (6) Arquivo vazio: read devolve SUCCESS com 0 bytes.
   (7) Buffers de cluster via kmalloc (heap 0xC0000000+, visivel em qualquer
       CR3) — nunca pmm_alloc_block, que causava #PF em syscall Ring 3.
   
   CONVENCAO DE RETORNO (inalterada)
     FS_SUCCESS      0
     FS_ERROR_READ  -1
     FS_ERROR_WRITE -2
     FS_DISK_FULL   -3
     FS_ALREADY_EXISTS -4
     FS_NOT_FOUND   -5
============================================================================ */

#include "fs/fat32_file.h"
#include "fs/fat32.h"
#include "fs/fat32_logic.h"
#include "drivers/hw/ahci_hal.h"
#include "drivers/pd/storage.h"
#include "drivers/video.h"
#include "util/string.h"
#include "mem/heap.h"

/* Globais mantidas apenas para compatibilidade de link. NENHUM caminho
   de I/O deste ficheiro as le — usam ctx capturado no inicio. */
extern uint32_t current_dir_cluster;
extern fat32_bpb_t disk_bpb;
extern uint8_t fat32_current_dev_id;

/* [LEGADO] Simbolo do antigo lock global. Definido como int simples para
   nao quebrar link de codigo externo que ainda o referencie. NAO e usado
   nos caminhos abaixo — todos usam fat32_vol_lock(dev).
   Pode ser removido quando se confirmar que ninguem o referencia. */
int fat32_lock = 0;

/* ============================================================================
   HELPERS INTERNOS — todos recebem contexto explicito
============================================================================ */

static inline uint32_t entry_cluster(const fat32_directory_entry_t* e) {
    return (((uint32_t)e->cluster_high << 16) | e->cluster_low) & 0x0FFFFFFF;
}

static inline int cluster_valido(uint32_t c) {
    return (c >= 2 && c < FAT32_EOC);
}

/* Bytes por cluster do CONTEXTO, nao do global. */
static inline uint32_t ctx_bpc(const fat32_op_ctx_t* c) {
    return c->bpb.sectors_per_cluster * 512u;
}

/* LBA do cluster com a geometria DO SNAPSHOT. */
static inline uint32_t ctx_lba(const fat32_op_ctx_t* c, uint32_t cluster) {
    if (cluster < 2) cluster = c->bpb.root_cluster;
    return c->data_start + ((cluster - 2) * c->bpb.sectors_per_cluster);
}

/**
 * @brief Libera uma cadeia de clusters no volume do contexto.
 *        Chamar COM vol_lock segurado.
 */
static void free_chain_ctx(const fat32_op_ctx_t* c, uint32_t first_c) {
    uint32_t cur = first_c & 0x0FFFFFFF;
    while (cluster_valido(cur)) {
        uint32_t next = fat32_get_next_cluster_ctx(c, cur) & 0x0FFFFFFF;
        fat32_set_cluster_entry_ctx(c, cur, 0);
        if (next == cur) break;          /* loop na FAT */
        cur = next;
    }
}

/**
 * @brief Zera um cluster inteiro no volume do contexto.
 * @return 1 em sucesso, 0 em falha.
 */
static int zero_cluster_ctx(const fat32_op_ctx_t* c, uint32_t cl) {
    uint32_t bytes = ctx_bpc(c);
    uint8_t* z = (uint8_t*)kmalloc(bytes);
    if (!z) return 0;
    memset(z, 0, bytes);
    int ok = (storage_write_sectors(c->dev_id, ctx_lba(c, cl),
                                    c->bpb.sectors_per_cluster, z) != 0);
    kfree(z);
    return ok;
}

/**
 * @brief Resolve "subdir/arquivo.ext" -> cluster do diretorio + nome simples.
 *        Parte do dir_cluster DO CONTEXTO, nao do global.
 *        Chamar COM vol_lock segurado.
 */
static int resolve_parent_ctx(const fat32_op_ctx_t* c, const char* path,
                              uint32_t* out_dir_c, const char** out_leaf) {
    uint32_t dir_c = c->dir_cluster & 0x0FFFFFFF;
    if (dir_c < 2) dir_c = c->bpb.root_cluster;
    *out_leaf = path;

    int last_slash = -1;
    for (int i = 0; path[i] != '\0'; i++)
        if (path[i] == '/') last_slash = i;

    if (last_slash < 0) { *out_dir_c = dir_c; return 1; }
    if (last_slash >= 127) return 0;

    char dir_name[128];
    memcpy(dir_name, path, (size_t)last_slash);
    dir_name[last_slash] = '\0';
    *out_leaf = path + last_slash + 1;

    fat32_directory_entry_t dir_entry;
    if (fat32_find_entry_ctx(c, dir_name, &dir_entry) != 0) return 0;
    if (!(dir_entry.attributes & 0x10)) return 0;

    dir_c = entry_cluster(&dir_entry);
    if (dir_c < 2) dir_c = c->bpb.root_cluster;
    *out_dir_c = dir_c;
    return 1;
}

/**
 * @brief Procura slot livre no diretorio e escreve a entrada.
 *        Estende a cadeia do diretorio se necessario (FAT32 permite).
 *        Chamar COM vol_lock segurado.
 *
 * @return FS_SUCCESS, FS_ERROR_WRITE ou FS_DISK_FULL
 */
static int dir_insert_entry_ctx(const fat32_op_ctx_t* c, uint32_t dir_c,
                                const char fat_name[11], uint8_t attr,
                                uint32_t first_cluster, uint32_t file_size) {
    __attribute__((aligned(16))) uint8_t sect[512];
    uint32_t spc = c->bpb.sectors_per_cluster;
    uint32_t last_c = 0;
    uint32_t scan = dir_c;

    while (cluster_valido(scan)) {
        last_c = scan;
        uint32_t lba = ctx_lba(c, scan);
        for (uint32_t s = 0; s < spc; s++) {
            if (storage_read_sectors(c->dev_id, lba + s, 1, sect) == 0) continue;
            for (int i = 0; i < 512; i += 32) {
                if (sect[i] == 0x00 || (uint8_t)sect[i] == 0xE5) {
                    fat32_directory_entry_t* e = (fat32_directory_entry_t*)&sect[i];
                    memcpy(e->filename, fat_name, 11);
                    e->attributes   = attr;
                    e->cluster_high = (uint16_t)((first_cluster >> 16) & 0xFFFF);
                    e->cluster_low  = (uint16_t)(first_cluster & 0xFFFF);
                    e->file_size    = file_size;
                    if (storage_write_sectors(c->dev_id, lba + s, 1, sect) == 0)
                        return FS_ERROR_WRITE;
                    return FS_SUCCESS;
                }
            }
        }
        uint32_t nxt = fat32_get_next_cluster_ctx(c, scan) & 0x0FFFFFFF;
        if (nxt == scan) break;
        scan = nxt;
    }

    /* diretorio cheio: estende a cadeia */
    if (cluster_valido(last_c)) {
        uint32_t ext = fat32_find_free_cluster_ctx(c) & 0x0FFFFFFF;
        if (ext != 0) {
            fat32_set_cluster_entry_ctx(c, ext, FAT32_EOC);
            if (zero_cluster_ctx(c, ext)) {
                fat32_set_cluster_entry_ctx(c, last_c, ext);

                memset(sect, 0, 512);
                fat32_directory_entry_t* e = (fat32_directory_entry_t*)&sect[0];
                memcpy(e->filename, fat_name, 11);
                e->attributes   = attr;
                e->cluster_high = (uint16_t)((first_cluster >> 16) & 0xFFFF);
                e->cluster_low  = (uint16_t)(first_cluster & 0xFFFF);
                e->file_size    = file_size;

                if (storage_write_sectors(c->dev_id, ctx_lba(c, ext), 1, sect) != 0)
                    return FS_SUCCESS;

                /* falhou: desfaz a extensao */
                fat32_set_cluster_entry_ctx(c, last_c, FAT32_EOC);
                fat32_set_cluster_entry_ctx(c, ext, 0);
            } else {
                fat32_set_cluster_entry_ctx(c, ext, 0);
            }
        }
    }

    return FS_DISK_FULL;
}

/* ============================================================================
   LEITURA
============================================================================ */

/**
 * @brief Le uma porcao de arquivo a partir de offset.
 *
 * So devolve FS_SUCCESS se leu EXACTAMENTE o pedido (apos clamp contra o
 * tamanho real). Cadeia curta, loop na FAT ou falha de disco devolvem
 * FS_ERROR_READ em vez de sucesso com buffer parcial.
 */
int fat32_read_file_at_offset(const char* name, uint8_t* buffer,
                              uint32_t size, uint32_t offset) {
    if (!buffer || !name) return FS_ERROR_READ;
    if ((uintptr_t)name < 0x1000) return FS_ERROR_READ;
    if (size == 0) return FS_SUCCESS;

    /* captura o contexto UMA VEZ */
    fat32_op_ctx_t ctx;
    if (!fat32_get_op_ctx(&ctx)) return FS_ERROR_READ;

    uint8_t  dev   = ctx.dev_id;
    uint32_t spc   = ctx.bpb.sectors_per_cluster;
    uint32_t bytes = ctx_bpc(&ctx);

    fat32_vol_lock(dev);

    fat32_directory_entry_t entry;
    if (fat32_find_entry_ctx(&ctx, name, &entry) != 0) {
        fat32_vol_unlock(dev);
        return FS_NOT_FOUND;
    }

    if (entry.file_size == 0) { fat32_vol_unlock(dev); return FS_SUCCESS; }
    if (offset >= entry.file_size) { fat32_vol_unlock(dev); return FS_ERROR_READ; }
    if (offset + size > entry.file_size) size = entry.file_size - offset;
    if (size == 0) { fat32_vol_unlock(dev); return FS_SUCCESS; }

    uint32_t current_c = entry_cluster(&entry);
    if (!cluster_valido(current_c)) { fat32_vol_unlock(dev); return FS_ERROR_READ; }

    /* pula clusters ate ao do offset */
    uint32_t skip = offset / bytes;
    for (uint32_t j = 0; j < skip; j++) {
        uint32_t next = fat32_get_next_cluster_ctx(&ctx, current_c) & 0x0FFFFFFF;
        if (next == current_c || !cluster_valido(next)) {
            fat32_vol_unlock(dev);
            return FS_ERROR_READ;
        }
        current_c = next;
    }

    uint32_t internal_offset = offset % bytes;
    uint32_t total_read = 0;
    int status = FS_SUCCESS;

    /* kmalloc: heap 0xC0000000+, visivel em qualquer CR3.
       Nunca pmm_alloc_block — causava #PF em syscall Ring 3. */
    uint8_t* temp_c = (uint8_t*)kmalloc(bytes);
    if (!temp_c) { fat32_vol_unlock(dev); return FS_ERROR_READ; }

    while (total_read < size) {
        if (!cluster_valido(current_c)) { status = FS_ERROR_READ; break; }

        uint32_t lba = ctx_lba(&ctx, current_c);
        if (storage_read_sectors(dev, lba, spc, temp_c) == 0) {
            status = FS_ERROR_READ; break;
        }

        uint32_t avail = bytes - internal_offset;
        uint32_t to_copy = size - total_read;
        if (to_copy > avail) to_copy = avail;

        memcpy(buffer + total_read, temp_c + internal_offset, to_copy);
        total_read += to_copy;
        internal_offset = 0;

        if (total_read >= size) break;

        uint32_t next_c = fat32_get_next_cluster_ctx(&ctx, current_c) & 0x0FFFFFFF;
        if (next_c == current_c || !cluster_valido(next_c)) {
            status = FS_ERROR_READ; break;
        }
        current_c = next_c;
    }

    kfree(temp_c);
    if (total_read != size) status = FS_ERROR_READ;

    fat32_vol_unlock(dev);
    return status;
}

int fat32_read_file(const char* name, uint8_t* buffer, uint32_t max_size) {
    return fat32_read_file_at_offset(name, buffer, max_size, 0);
}

/**
 * @brief Variante para Ring 3: devolve BYTES LIDOS ou -1.
 *        Usa o mesmo contexto e o mesmo lock do read_at.
 */
int fat32_read_file_user(const char* name, uint8_t* buffer, uint32_t size) {
    if (!buffer || !name || size == 0) return -1;
    if ((uintptr_t)name < 0x1000) return -1;

    fat32_op_ctx_t ctx;
    if (!fat32_get_op_ctx(&ctx)) return -1;

    uint32_t want = size;

    fat32_vol_lock(ctx.dev_id);
    fat32_directory_entry_t entry;
    if (fat32_find_entry_ctx(&ctx, name, &entry) != 0) {
        fat32_vol_unlock(ctx.dev_id);
        return -1;
    }
    if (want > entry.file_size) want = entry.file_size;
    fat32_vol_unlock(ctx.dev_id);

    if (want == 0) return 0;           /* arquivo vazio */

    if (fat32_read_file_at_offset(name, buffer, want, 0) != FS_SUCCESS)
        return -1;

    return (int)want;
}

/**
 * @brief Le e exibe arquivo texto no console VESA.
 */
int fat32_display_file(const char* target_name) {
    if (!target_name) return FS_ERROR_READ;

    fat32_op_ctx_t ctx;
    if (!fat32_get_op_ctx(&ctx)) return FS_ERROR_READ;

    fat32_directory_entry_t entry;
    fat32_vol_lock(ctx.dev_id);
    int achou = (fat32_find_entry_ctx(&ctx, target_name, &entry) == 0);
    fat32_vol_unlock(ctx.dev_id);

    if (!achou) return FS_NOT_FOUND;

    uint32_t fsize = entry.file_size;
    if (fsize == 0) return FS_SUCCESS;

    uint8_t* file_data = (uint8_t*)kmalloc(fsize + 1);
    if (!file_data) return FS_ERROR_READ;

    int rc = fat32_read_file(target_name, file_data, fsize);
    if (rc != FS_SUCCESS) { kfree(file_data); return rc; }
    file_data[fsize] = '\0';

    uint32_t cur_x = 20, cur_y = 150;
    uint32_t color = 0x00FFFFFF;

    for (uint32_t i = 0; i < fsize; i++) {
        char c = (char)file_data[i];
        if (c == '\n') { cur_x = 20; cur_y += 16; }
        else if (c >= 32 && c <= 126) { draw_char(cur_x, cur_y, c, color, 1); cur_x += 8; }
        if (cur_x > 1000) { cur_x = 20; cur_y += 16; }
        if (cur_y > 740) break;
    }

    kfree(file_data);
    return FS_SUCCESS;
}

/* ============================================================================
   ESCRITA
============================================================================ */

/**
 * @brief Grava/cria arquivo (overwrite seguro, diretorio extensivel).
 *        Suporta "subdir/arquivo.ext". size==0 cria vazio.
 */
int fat32_write_file(const char* name, uint8_t* input_buffer, uint32_t size) {
    if (!name) return FS_ERROR_WRITE;
    if (size > 0 && !input_buffer) return FS_ERROR_WRITE;

    fat32_op_ctx_t ctx;
    if (!fat32_get_op_ctx(&ctx)) return FS_ERROR_WRITE;

    uint8_t  dev   = ctx.dev_id;
    uint32_t spc   = ctx.bpb.sectors_per_cluster;
    uint32_t bytes = ctx_bpc(&ctx);

    fat32_vol_lock(dev);

    /* 1) Resolve diretorio de destino NO CONTEXTO */
    uint32_t dir_c = 0;
    const char* leaf = NULL;
    if (!resolve_parent_ctx(&ctx, name, &dir_c, &leaf)) {
        fat32_vol_unlock(dev);
        return FS_NOT_FOUND;
    }

    char fat_name[11];
    fat32_to_83_filename(leaf, fat_name);

    /* 2) Overwrite: marca 0xE5 e liberta clusters velhos sob o mesmo lock */
    {
        uint32_t scan_c = dir_c;
        int stop = 0;
        while (cluster_valido(scan_c) && !stop) {
            uint32_t lba = ctx_lba(&ctx, scan_c);
            for (uint32_t s = 0; s < spc && !stop; s++) {
                __attribute__((aligned(16))) uint8_t dsect[512];
                if (storage_read_sectors(dev, lba + s, 1, dsect) == 0) continue;
                for (int i = 0; i < 512; i += 32) {
                    if (dsect[i] == 0x00) { stop = 1; break; }
                    if ((uint8_t)dsect[i] == 0xE5) continue;
                    fat32_directory_entry_t* e = (fat32_directory_entry_t*)&dsect[i];
                    if (memcmp(e->filename, fat_name, 11) == 0) {
                        uint32_t old_c = entry_cluster(e);
                        e->filename[0] = (char)0xE5;
                        storage_write_sectors(dev, lba + s, 1, dsect);
                        free_chain_ctx(&ctx, old_c);
                        stop = 1;
                        break;
                    }
                }
            }
            if (stop) break;
            uint32_t nxt = fat32_get_next_cluster_ctx(&ctx, scan_c) & 0x0FFFFFFF;
            if (nxt == scan_c) break;
            scan_c = nxt;
        }
    }

    /* 3) Aloca cadeia de dados com rollback.
          Marca EOC ANTES de gravar: ninguem ve o cluster como livre
          enquanto ele ja esta em uso. */
    uint32_t bytes_left = size;
    uint32_t first_c = 0, prev_c = 0;
    uint8_t* data_ptr = input_buffer;
    uint8_t* cluster_buf = NULL;

    if (size > 0) {
        cluster_buf = (uint8_t*)kmalloc(bytes);
        if (!cluster_buf) { fat32_vol_unlock(dev); return FS_ERROR_WRITE; }
    }

    while (bytes_left > 0) {
        uint32_t cur = fat32_find_free_cluster_ctx(&ctx) & 0x0FFFFFFF;
        if (cur == 0) {
            if (first_c) free_chain_ctx(&ctx, first_c);
            kfree(cluster_buf);
            fat32_vol_unlock(dev);
            return FS_DISK_FULL;
        }

        fat32_set_cluster_entry_ctx(&ctx, cur, FAT32_EOC);
        if (prev_c != 0) fat32_set_cluster_entry_ctx(&ctx, prev_c, cur);
        if (first_c == 0) first_c = cur;

        memset(cluster_buf, 0, bytes);
        uint32_t to_write = (bytes_left > bytes) ? bytes : bytes_left;
        memcpy(cluster_buf, data_ptr, to_write);

        if (storage_write_sectors(dev, ctx_lba(&ctx, cur), spc, cluster_buf) == 0) {
            free_chain_ctx(&ctx, first_c);
            kfree(cluster_buf);
            fat32_vol_unlock(dev);
            return FS_ERROR_WRITE;
        }

        data_ptr   += to_write;
        bytes_left -= to_write;
        prev_c = cur;
    }

    if (cluster_buf) kfree(cluster_buf);

    /* 4) Insere a entrada no diretorio (com extensao se necessario) */
    int rc = dir_insert_entry_ctx(&ctx, dir_c, fat_name, 0x20, first_c, size);
    if (rc != FS_SUCCESS && first_c) free_chain_ctx(&ctx, first_c);

    fat32_vol_unlock(dev);
    return rc;
}

/**
 * @brief Grava em offset especifico (read-modify-write), expandindo a cadeia.
 *        Reserva o cluster na FAT ANTES de gravar conteudo, e actualiza a
 *        entrada de diretorio antes de libertar o lock.
 */
int fat32_write_file_at_offset(const char* name, uint8_t* buffer,
                               uint32_t size, uint32_t offset) {
    if (!name || !buffer || size == 0) return FS_ERROR_WRITE;

    fat32_op_ctx_t ctx;
    if (!fat32_get_op_ctx(&ctx)) return FS_ERROR_WRITE;

    uint8_t  dev   = ctx.dev_id;
    uint32_t spc   = ctx.bpb.sectors_per_cluster;
    uint32_t bytes = ctx_bpc(&ctx);

    fat32_vol_lock(dev);

    fat32_directory_entry_t entry;
    uint32_t entry_lba = 0, entry_off = 0;
    if (fat32_find_entry_ext_ctx(&ctx, name, &entry, &entry_lba, &entry_off) != 0) {
        fat32_vol_unlock(dev);
        return FS_NOT_FOUND;
    }

    uint32_t first_c = entry_cluster(&entry);
    if (!cluster_valido(first_c)) first_c = 0;

    /* caminha e CONSTROI a cadeia ate ao cluster do offset */
    uint32_t target_idx = offset / bytes;
    uint32_t cur = first_c;
    int build_ok = 1;
    int build_status = FS_ERROR_WRITE;

    for (uint32_t i = 0; i <= target_idx && build_ok; i++) {
        if (i == 0) {
            if (cur == 0) {
                cur = fat32_find_free_cluster_ctx(&ctx) & 0x0FFFFFFF;
                if (!cur) { build_ok = 0; build_status = FS_DISK_FULL; break; }
                fat32_set_cluster_entry_ctx(&ctx, cur, FAT32_EOC);
                if (!zero_cluster_ctx(&ctx, cur)) {
                    fat32_set_cluster_entry_ctx(&ctx, cur, 0);
                    build_ok = 0; break;
                }
                first_c = cur;
            }
        } else {
            uint32_t next = fat32_get_next_cluster_ctx(&ctx, cur) & 0x0FFFFFFF;
            if (!cluster_valido(next)) {
                next = fat32_find_free_cluster_ctx(&ctx) & 0x0FFFFFFF;
                if (!next) { build_ok = 0; build_status = FS_DISK_FULL; break; }
                fat32_set_cluster_entry_ctx(&ctx, next, FAT32_EOC);
                if (!zero_cluster_ctx(&ctx, next)) {
                    fat32_set_cluster_entry_ctx(&ctx, next, 0);
                    build_ok = 0; break;
                }
                fat32_set_cluster_entry_ctx(&ctx, cur, next);
            }
            cur = next;
        }
    }

    if (!build_ok) {
        fat32_vol_unlock(dev);
        return build_status;
    }

    /* read-modify-write cluster a cluster */
    uint32_t pos = offset, remaining = size;
    uint8_t* data = buffer;
    uint8_t* cbuf = (uint8_t*)kmalloc(bytes);
    if (!cbuf) { fat32_vol_unlock(dev); return FS_ERROR_WRITE; }

    int write_ok = 1;

    while (remaining > 0) {
        uint32_t internal = pos % bytes;
        uint32_t chunk = remaining;
        if (chunk > bytes - internal) chunk = bytes - internal;

        if (storage_read_sectors(dev, ctx_lba(&ctx, cur), spc, cbuf) == 0) {
            write_ok = 0; break;
        }
        memcpy(cbuf + internal, data, chunk);
        if (storage_write_sectors(dev, ctx_lba(&ctx, cur), spc, cbuf) == 0) {
            write_ok = 0; break;
        }

        data += chunk; remaining -= chunk; pos += chunk;

        if (remaining > 0) {
            uint32_t next = fat32_get_next_cluster_ctx(&ctx, cur) & 0x0FFFFFFF;
            if (!cluster_valido(next)) {
                next = fat32_find_free_cluster_ctx(&ctx) & 0x0FFFFFFF;
                if (!next) { write_ok = 0; break; }
                fat32_set_cluster_entry_ctx(&ctx, next, FAT32_EOC);
                if (!zero_cluster_ctx(&ctx, next)) {
                    fat32_set_cluster_entry_ctx(&ctx, next, 0);
                    write_ok = 0; break;
                }
                fat32_set_cluster_entry_ctx(&ctx, cur, next);
            }
            cur = next;
        }
    }

    kfree(cbuf);

    if (!write_ok) { fat32_vol_unlock(dev); return FS_ERROR_WRITE; }

    /* actualiza tamanho + primeiro cluster ANTES de libertar o lock */
    __attribute__((aligned(16))) uint8_t sect[512];
    if (storage_read_sectors(dev, entry_lba, 1, sect) != 0) {
        fat32_directory_entry_t* e = (fat32_directory_entry_t*)(sect + entry_off);
        if (offset + size > e->file_size) e->file_size = offset + size;
        e->cluster_high = (uint16_t)((first_c >> 16) & 0xFFFF);
        e->cluster_low  = (uint16_t)(first_c & 0xFFFF);
        if (storage_write_sectors(dev, entry_lba, 1, sect) == 0) {
            fat32_vol_unlock(dev);
            return FS_ERROR_WRITE;
        }
    }

    fat32_vol_unlock(dev);
    return FS_SUCCESS;
}

/**
 * @brief Deleta arquivo e limpa a FAT.
 */
int fat32_delete_file(const char* filename) {
    if (!filename) return FS_ERROR_WRITE;

    fat32_op_ctx_t ctx;
    if (!fat32_get_op_ctx(&ctx)) return FS_ERROR_WRITE;

    uint8_t  dev = ctx.dev_id;
    uint32_t spc = ctx.bpb.sectors_per_cluster;

    fat32_vol_lock(dev);

    uint32_t dir_c = 0;
    const char* leaf = NULL;
    if (!resolve_parent_ctx(&ctx, filename, &dir_c, &leaf)) {
        fat32_vol_unlock(dev);
        return FS_NOT_FOUND;
    }

    char fat_name[11];
    fat32_to_83_filename(leaf, fat_name);
    __attribute__((aligned(16))) uint8_t sect[512];

    int resultado = FS_NOT_FOUND;

    while (cluster_valido(dir_c)) {
        uint32_t lba = ctx_lba(&ctx, dir_c);
        int fim = 0;
        for (uint32_t s = 0; s < spc && !fim; s++) {
            if (storage_read_sectors(dev, lba + s, 1, sect) == 0) continue;
            fat32_directory_entry_t* e = (fat32_directory_entry_t*)sect;
            for (int i = 0; i < 16; i++) {
                if (e[i].filename[0] == 0x00) { fim = 1; break; }
                if ((uint8_t)e[i].filename[0] == 0xE5) continue;
                if (memcmp(e[i].filename, fat_name, 11) == 0) {
                    uint32_t c = entry_cluster(&e[i]);
                    e[i].filename[0] = (char)0xE5;
                    if (storage_write_sectors(dev, lba + s, 1, sect) == 0) {
                        resultado = FS_ERROR_WRITE;
                    } else {
                        free_chain_ctx(&ctx, c);
                        resultado = FS_SUCCESS;
                    }
                    fat32_vol_unlock(dev);
                    return resultado;
                }
            }
        }
        if (fim) break;
        uint32_t nxt = fat32_get_next_cluster_ctx(&ctx, dir_c) & 0x0FFFFFFF;
        if (nxt == dir_c) break;
        dir_c = nxt;
    }

    fat32_vol_unlock(dev);
    return resultado;
}

/**
 * @brief Anexa dados ao fim de arquivo existente.
 */
int fat32_append_file(const char* filename, uint8_t* data, uint32_t data_len) {
    if (!filename || !data || data_len == 0) return FS_SUCCESS;

    fat32_op_ctx_t ctx;
    if (!fat32_get_op_ctx(&ctx)) return FS_ERROR_WRITE;

    uint8_t  dev   = ctx.dev_id;
    uint32_t spc   = ctx.bpb.sectors_per_cluster;
    uint32_t bytes = ctx_bpc(&ctx);

    fat32_vol_lock(dev);

    uint32_t dir_c = 0;
    const char* leaf = NULL;
    if (!resolve_parent_ctx(&ctx, filename, &dir_c, &leaf)) {
        fat32_vol_unlock(dev);
        return FS_NOT_FOUND;
    }

    char fat_name[11];
    fat32_to_83_filename(leaf, fat_name);

    /* localiza a entrada, guardando LBA e indice para actualizar depois */
    fat32_directory_entry_t entry;
    uint32_t entry_lba = 0;
    int entry_idx = 0;
    int found = 0;
    __attribute__((aligned(16))) uint8_t sect[512];

    uint32_t scan_c = dir_c;
    while (cluster_valido(scan_c) && !found) {
        uint32_t lba = ctx_lba(&ctx, scan_c);
        for (uint32_t s = 0; s < spc && !found; s++) {
            if (storage_read_sectors(dev, lba + s, 1, sect) == 0) continue;
            fat32_directory_entry_t* es = (fat32_directory_entry_t*)sect;
            for (int i = 0; i < 16; i++) {
                if (es[i].filename[0] == 0x00) break;
                if ((uint8_t)es[i].filename[0] == 0xE5) continue;
                if (memcmp(es[i].filename, fat_name, 11) == 0) {
                    entry = es[i];
                    entry_lba = lba + s;
                    entry_idx = i;
                    found = 1;
                    break;
                }
            }
        }
        if (!found) {
            uint32_t nxt = fat32_get_next_cluster_ctx(&ctx, scan_c) & 0x0FFFFFFF;
            if (nxt == scan_c) break;
            scan_c = nxt;
        }
    }

    if (!found) { fat32_vol_unlock(dev); return FS_NOT_FOUND; }

    uint32_t first_c = entry_cluster(&entry);
    uint32_t last_c  = first_c;

    /* arquivo vazio: aloca o primeiro cluster */
    if (!cluster_valido(last_c)) {
        last_c = fat32_find_free_cluster_ctx(&ctx) & 0x0FFFFFFF;
        if (!last_c) { fat32_vol_unlock(dev); return FS_DISK_FULL; }
        fat32_set_cluster_entry_ctx(&ctx, last_c, FAT32_EOC);
        if (!zero_cluster_ctx(&ctx, last_c)) {
            fat32_set_cluster_entry_ctx(&ctx, last_c, 0);
            fat32_vol_unlock(dev);
            return FS_ERROR_WRITE;
        }
        first_c = last_c;
    } else {
        while (1) {
            uint32_t nxt = fat32_get_next_cluster_ctx(&ctx, last_c) & 0x0FFFFFFF;
            if (nxt == last_c || !cluster_valido(nxt)) break;
            last_c = nxt;
        }
    }

    uint32_t pos = entry.file_size % bytes;
    uint32_t written = 0;

    uint8_t* buf = (uint8_t*)kmalloc(bytes);
    if (!buf) { fat32_vol_unlock(dev); return FS_ERROR_WRITE; }

    /* preenche o resto do ultimo cluster, se houver espaco */
    if (pos != 0 && entry.file_size > 0) {
        uint32_t space = bytes - pos;
        if (storage_read_sectors(dev, ctx_lba(&ctx, last_c), spc, buf) == 0) {
            kfree(buf); fat32_vol_unlock(dev); return FS_ERROR_WRITE;
        }
        uint32_t to_copy = (data_len < space) ? data_len : space;
        memcpy(buf + pos, data, to_copy);
        if (storage_write_sectors(dev, ctx_lba(&ctx, last_c), spc, buf) == 0) {
            kfree(buf); fat32_vol_unlock(dev); return FS_ERROR_WRITE;
        }
        written = to_copy;
    }

    /* clusters novos para o resto */
    uint32_t prev = last_c;
    int status = FS_SUCCESS;

    while (written < data_len) {
        uint32_t new_c = fat32_find_free_cluster_ctx(&ctx) & 0x0FFFFFFF;
        if (!new_c) { status = FS_DISK_FULL; break; }

        fat32_set_cluster_entry_ctx(&ctx, new_c, FAT32_EOC);
        fat32_set_cluster_entry_ctx(&ctx, prev, new_c);

        memset(buf, 0, bytes);
        uint32_t to_c = data_len - written;
        if (to_c > bytes) to_c = bytes;
        memcpy(buf, data + written, to_c);

        if (storage_write_sectors(dev, ctx_lba(&ctx, new_c), spc, buf) == 0) {
            status = FS_ERROR_WRITE; break;
        }
        written += to_c;
        prev = new_c;
    }

    /* actualiza a entrada mesmo em falha parcial: os bytes gravados
       ficam contabilizados, senao a FAT teria clusters em uso sem
       tamanho correspondente na entrada. */
    if (written > 0) {
        if (storage_read_sectors(dev, entry_lba, 1, sect) != 0) {
            fat32_directory_entry_t* e = &((fat32_directory_entry_t*)sect)[entry_idx];
            e->file_size   += written;
            e->cluster_high = (uint16_t)((first_c >> 16) & 0xFFFF);
            e->cluster_low  = (uint16_t)(first_c & 0xFFFF);
            storage_write_sectors(dev, entry_lba, 1, sect);
        }
    }

    kfree(buf);
    fat32_vol_unlock(dev);
    return status;
}

/* ============================================================================
   DIRETORIO / METADADOS
============================================================================ */

/**
 * @brief Cria subdiretorio no diretorio DO CONTEXTO, com "." e "..".
 */
int fat32_create_dir(const char* name) {
    if (!name) return FS_ERROR_WRITE;

    fat32_op_ctx_t ctx;
    if (!fat32_get_op_ctx(&ctx)) return FS_ERROR_WRITE;

    uint8_t  dev   = ctx.dev_id;
    uint32_t spc   = ctx.bpb.sectors_per_cluster;
    uint32_t bytes = ctx_bpc(&ctx);

    fat32_vol_lock(dev);

    char fat_name[11];
    fat32_to_83_filename(name, fat_name);

    fat32_directory_entry_t dummy;
    if (fat32_find_entry_ctx(&ctx, name, &dummy) == 0) {
        fat32_vol_unlock(dev);
        return FS_ALREADY_EXISTS;
    }

    uint32_t new_cluster = fat32_find_free_cluster_ctx(&ctx) & 0x0FFFFFFF;
    if (new_cluster == 0) { fat32_vol_unlock(dev); return FS_DISK_FULL; }

    fat32_set_cluster_entry_ctx(&ctx, new_cluster, FAT32_EOC);

    uint8_t* cluster_buf = (uint8_t*)kmalloc(bytes);
    if (!cluster_buf) {
        fat32_set_cluster_entry_ctx(&ctx, new_cluster, 0);
        fat32_vol_unlock(dev);
        return FS_ERROR_WRITE;
    }
    memset(cluster_buf, 0, bytes);

    /* entrada "." */
    fat32_directory_entry_t* dot = (fat32_directory_entry_t*)&cluster_buf[0];
    memset(dot->filename, ' ', 11);
    dot->filename[0] = '.';
    dot->attributes = 0x10;
    dot->cluster_high = (uint16_t)((new_cluster >> 16) & 0xFFFF);
    dot->cluster_low  = (uint16_t)(new_cluster & 0xFFFF);
    dot->file_size = 0;

    /* entrada ".." — pai DO CONTEXTO, nao o global */
    uint32_t parent_c = ctx.dir_cluster & 0x0FFFFFFF;
    if (parent_c == ctx.bpb.root_cluster) parent_c = 0;   /* raiz: convencao FAT32 */

    fat32_directory_entry_t* dotdot = (fat32_directory_entry_t*)&cluster_buf[32];
    memset(dotdot->filename, ' ', 11);
    dotdot->filename[0] = '.';
    dotdot->filename[1] = '.';
    dotdot->attributes = 0x10;
    dotdot->cluster_high = (uint16_t)((parent_c >> 16) & 0xFFFF);
    dotdot->cluster_low  = (uint16_t)(parent_c & 0xFFFF);
    dotdot->file_size = 0;

    if (storage_write_sectors(dev, ctx_lba(&ctx, new_cluster), spc, cluster_buf) == 0) {
        kfree(cluster_buf);
        fat32_set_cluster_entry_ctx(&ctx, new_cluster, 0);
        fat32_vol_unlock(dev);
        return FS_ERROR_WRITE;
    }
    kfree(cluster_buf);

    int rc = dir_insert_entry_ctx(&ctx, ctx.dir_cluster, fat_name, 0x10, new_cluster, 0);
    if (rc != FS_SUCCESS) fat32_set_cluster_entry_ctx(&ctx, new_cluster, 0);

    fat32_vol_unlock(dev);
    return rc;
}

/**
 * @brief Renomeia arquivo (nao move entre diretorios).
 */
int fat32_rename(const char* old_name, const char* new_name) {
    if (!old_name || !new_name) return -1;

    fat32_op_ctx_t ctx;
    if (!fat32_get_op_ctx(&ctx)) return -1;

    uint8_t dev = ctx.dev_id;
    fat32_vol_lock(dev);

    fat32_directory_entry_t entry;
    uint32_t setor_da_entrada = 0, offset_no_setor = 0;

    if (fat32_find_entry_ext_ctx(&ctx, old_name, &entry,
                                 &setor_da_entrada, &offset_no_setor) != 0) {
        fat32_vol_unlock(dev);
        return -1;
    }

    fat32_directory_entry_t dummy;
    if (fat32_find_entry_ctx(&ctx, new_name, &dummy) == 0) {
        fat32_vol_unlock(dev);
        return -2;                     /* destino ja existe */
    }

    __attribute__((aligned(16))) uint8_t setor_buffer[512];
    if (storage_read_sectors(dev, setor_da_entrada, 1, setor_buffer) == 0) {
        fat32_vol_unlock(dev);
        return -3;
    }

    fat32_directory_entry_t* e =
        (fat32_directory_entry_t*)&setor_buffer[offset_no_setor];
    char nome_fat[11];
    fat32_to_83_filename(new_name, nome_fat);
    memcpy(e->filename, nome_fat, 11);

    if (storage_write_sectors(dev, setor_da_entrada, 1, setor_buffer) == 0) {
        fat32_vol_unlock(dev);
        return -4;
    }

    fat32_vol_unlock(dev);
    return 0;
}

/**
 * @brief Metadados de arquivo ou pasta.
 */
int fat32_stat(const char* name, file_info_t* out_info) {
    if (!name || !out_info) return -1;

    fat32_op_ctx_t ctx;
    if (!fat32_get_op_ctx(&ctx)) return -1;

    fat32_vol_lock(ctx.dev_id);

    fat32_directory_entry_t entry;
    if (fat32_find_entry_ctx(&ctx, name, &entry) != 0) {
        fat32_vol_unlock(ctx.dev_id);
        return -1;
    }

    out_info->size = entry.file_size;
    out_info->attributes = entry.attributes;

    fat32_vol_unlock(ctx.dev_id);
    return 0;
}
