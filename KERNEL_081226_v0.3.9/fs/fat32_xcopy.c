/**
 * ============================================================================
 * FAT32 COPY / MOVE - v5.2 (CONTEXTO POR PROCESSO + CROSS-VOLUME)
 * ============================================================================
 *
 * ---------------------------------------------------------------------------
 * NOVIDADE v5.2: DIAGNOSTICO DO PAGE FAULT INTERMITENTE
 * ---------------------------------------------------------------------------
 * Apos habilitar a escrita USB, a copia C:->D: passou a funcionar. Mas a
 * copia D:->C: falha AS VEZES com Page Fault em Ring 3, depois do return.
 *
 * Indicio nos logs: o bloco de 32 KB muda de endereco entre copias
 *   1a D->C: buf_s=0xC0734DB0 (32K)  buf_d=0xC072F0B0 (512)
 *   2a C->D: buf_s=0xC072F0B0 (512)  buf_d=0xC0734DB0 (32K)  <- reutilizado
 *   3a C->D: buf_s=0xC072F0B0 (512)  buf_d=0xC0733D90 (32K)  <- endereco novo
 * Um alocador que cresce para cima nao faria isto sem coalescing. Suspeita:
 * kfree de bloco grande corrompe a lista livre, e o fault aparece no
 * kmalloc/kfree seguinte — o que explica a intermitencia.
 *
 * Esta versao acrescenta tres niveis de diagnostico, todos desligados por
 * defeito:
 *
 *   XCOPY_DIAG     fases da copia (o que ja existia)
 *   XCOPY_HEAPCHK  poison + verificacao dos buffers, marcadores em cada
 *                  kmalloc/kfree, e sonda do heap apos libertar
 *   XCOPY_TRACE    marcadores em TODOS os caminhos de return
 *
 * Para investigar o fault: ligar XCOPY_HEAPCHK e XCOPY_TRACE.
 *
 * ---------------------------------------------------------------------------
 * CORRECOES MANTIDAS da v5.1
 * ---------------------------------------------------------------------------
 * Helpers definidos antes de qualquer uso.
 * Testes destrutivos T1/T2/T3 fora do caminho normal.
 * Rollback usa xc_apagar_entrada (nao cria entrada vazia).
 * xc_escrever_cadeia removida (nunca era chamada).
 *
 * ---------------------------------------------------------------------------
 * COMO A COPIA CROSS-VOLUME FUNCIONA
 * ---------------------------------------------------------------------------
 * Contextos independentes da origem e do destino. Le cluster da origem,
 * acumula num buffer do tamanho do cluster de DESTINO, descarrega quando
 * enche. Geometrias diferentes funcionam.
 *
 * Os locks NUNCA sao tomados em simultaneo: liberta-se o da origem antes
 * de tomar o do destino. Evita deadlock entre copias em direccoes opostas.
 *
 * Buffers via kmalloc (heap 0xC0000000+), visiveis em qualquer CR3.
 * ============================================================================
 */

#include "fs/fat32.h"
#include "fs/fat32_logic.h"
#include "fs/fat32_file.h"
#include "fs/fat32_dir.h"
#include "fs/fat32_xcopy.h"
#include "drivers/pd/storage.h"
#include "drivers/video.h"
#include "util/string.h"
#include "mem/heap.h"

extern int storage_read_sectors(uint8_t dev_id, uint32_t lba, uint32_t count, void* buffer);
extern int storage_write_sectors(uint8_t dev_id, uint32_t lba, uint32_t count, const void* buffer);

/* ============================================================================
   INTERRUPTORES DE DIAGNOSTICO
   
   Todos a 0 = producao. Ligar apenas para investigar.
============================================================================ */

/* Fases da copia: leituras, escritas, clusters, resultados */
#define XCOPY_DIAG      1  // 1 ligado 0 desligado

/* Heap: poison dos buffers, verificacao antes do kfree, marcadores em
   cada alocacao/libertacao, sonda apos libertar.
   LIGAR PARA INVESTIGAR O PAGE FAULT. */
#define XCOPY_HEAPCHK   1  // 1 ligado 0 desligado

/* Marcadores em todos os caminhos de return. Mostra se o fault e
   dentro desta funcao ou depois dela. */
#define XCOPY_TRACE     1  // 1 ligado 0 desligado

/* ============================================================================
   [0] HELPERS — DEFINIDOS PRIMEIRO
============================================================================ */

static void xc_dbg(const char* s) {
#if XCOPY_DIAG
    vga_print_string(s, 0, 39);
#else
    (void)s;
#endif
}

static void xc_dbg_n(const char* label, uint32_t v) {
#if XCOPY_DIAG
    char n[24];
    vga_print_string(label, 0, 39);
    int_to_string((int)v, n);
    vga_print_string(n, 0, 39);
#else
    (void)label; (void)v;
#endif
}

static void xc_nl(void) {
#if XCOPY_DIAG
    vga_print_string("\n", 0, 39);
#endif
}

/* ---- marcadores de heap ---- */
static void xc_hp(const char* s) {
#if XCOPY_HEAPCHK
    vga_print_string(s, 0, 39);
#else
    (void)s;
#endif
}

static void xc_hp_n(const char* label, uint32_t v) {
#if XCOPY_HEAPCHK
    char n[24];
    vga_print_string(label, 0, 39);
    int_to_string((int)v, n);
    vga_print_string(n, 0, 39);
#else
    (void)label; (void)v;
#endif
}

static void xc_hp_h(const char* label, uintptr_t v) {
#if XCOPY_HEAPCHK
    char n[24];
    vga_print_string(label, 0, 39);
    hex_to_string(v, n);
    vga_print_string(n, 0, 39);
#else
    (void)label; (void)v;
#endif
}

static void xc_hp_nl(void) {
#if XCOPY_HEAPCHK
    vga_print_string("\n", 0, 39);
#endif
}

/* ---- marcadores de return ---- */
static void xc_tr(const char* s) {
#if XCOPY_TRACE
    vga_print_string(s, 0, 39);
#else
    (void)s;
#endif
}

static void xcopy_msg(const char* m) {
    terminal_print("[XCOPY] ");
    terminal_print(m);
    terminal_print("\n");
}

static inline uint32_t xc_cluster_of(const fat32_directory_entry_t* e) {
    return (((uint32_t)e->cluster_high << 16) | e->cluster_low) & FAT32_CLUSTER_MASK;
}

/* ============================================================================
   [0b] VERIFICACAO DE INTEGRIDADE DOS BUFFERS
   
   Escreve um padrao conhecido em todo o buffer e verifica-o antes do
   kfree. Se algum byte mudou, algo escreveu fora do seu limite — e o
   endereco culpado fica registado.
   
   Isto detecta corrupcao CAUSADA por esta funcao. Para detectar corrupcao
   RECEBIDA do alocador, usamos a sonda abaixo.
============================================================================ */

#if XCOPY_HEAPCHK

/* Preenche com padrao derivado do endereco, para distinguir buffers */
static void xc_poison(uint8_t* p, uint32_t n, uint8_t seed) {
    if (!p) return;
    for (uint32_t i = 0; i < n; i++) p[i] = (uint8_t)(seed ^ (i & 0xFF));
}

/* Verifica o padrao. Devolve o numero de bytes alterados e o primeiro offset. */
static uint32_t xc_check(const uint8_t* p, uint32_t n, uint8_t seed, uint32_t* first_off) {
    uint32_t bad = 0;
    *first_off = 0xFFFFFFFFu;
    if (!p) return 0;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t esperado = (uint8_t)(seed ^ (i & 0xFF));
        if (p[i] != esperado) {
            if (!bad) *first_off = i;
            bad++;
        }
    }
    return bad;
}

/**
 * @brief Sonda do heap: aloca e liberta blocos pequenos DEPOIS dos grandes.
 *
 * Se a lista livre ficou corrompida pelo kfree do bloco de 32 KB, esta
 * sonda crasha ou devolve NULL. E o teste que separa "corrupcao causada
 * aqui" de "alocador ja doente".
 */
static void xc_heap_probe(const char* tag) {
    xc_hp("[PROBE] ");
    xc_hp(tag);
    xc_hp(" inicio\n");

    void* a = kmalloc(64);
    xc_hp_h("[PROBE] a=", (uintptr_t)a);
    xc_hp_nl();
    if (!a) { xc_hp("[PROBE] a NULL — heap esgotado ou corrompido\n"); return; }

    void* b = kmalloc(4096);
    xc_hp_h("[PROBE] b=", (uintptr_t)b);
    xc_hp_nl();
    if (!b) { xc_hp("[PROBE] b NULL\n"); kfree(a); return; }

    /* escreve e verifica */
    memset(a, 0x5A, 64);
    memset(b, 0xA5, 4096);

    uint8_t* pa = (uint8_t*)a;
    uint8_t* pb = (uint8_t*)b;
    int ok = 1;
    for (int i = 0; i < 64; i++)   if (pa[i] != 0x5A) { ok = 0; break; }
    for (int i = 0; i < 4096; i++) if (pb[i] != 0xA5) { ok = 0; break; }

    xc_hp_n("[PROBE] integridade ok=", ok);
    xc_hp_nl();
    if (!ok) xc_hp("[PROBE] >>> HEAP CORROMPIDO <<<\n");

    xc_hp("[PROBE] a kfree(a)\n");
    kfree(a);
    xc_hp("[PROBE] a kfree(b)\n");
    kfree(b);
    xc_hp("[PROBE] fim\n");
}

#endif /* XCOPY_HEAPCHK */

/* ============================================================================
   [1] BUSCA POR CAMINHO
============================================================================ */

int fat32_find_entry_path(const char* path, fat32_directory_entry_t* out_entry) {
    if (!path || !out_entry) return -1;

    fat32_op_ctx_t ctx;
    if (!fat32_get_op_ctx(&ctx)) return -1;

    fat32_vol_lock(ctx.dev_id);
    int rc = fat32_find_entry_ctx(&ctx, path, out_entry);
    fat32_vol_unlock(ctx.dev_id);
    return rc;
}

/* ============================================================================
   [2] COPIA NA MESMA UNIDADE
   
   Sem lock externo: as funcoes de fat32_file.c ja se auto-travam.
============================================================================ */

int fat32_copy_file(const char* source, const char* destination) {
    if (!source || !destination) return XC_ERR_ARGS;

    fat32_op_ctx_t ctx;
    if (!fat32_get_op_ctx(&ctx)) return XC_ERR_NOCTX;

    fat32_directory_entry_t entry;
    if (fat32_find_entry_path(source, &entry) != 0) {
        xcopy_msg("origem nao encontrada.");
        return FS_NOT_FOUND;
    }
    if (entry.attributes & 0x10) {
        xcopy_msg("origem eh directorio: cp de pastas nao suportado.");
        return XC_ERR_ORIG_DIR;
    }
    uint32_t file_size = entry.file_size;
    uint32_t src_first = xc_cluster_of(&entry);

    /* origem == destino pelo CLUSTER, nao pela string */
    {
        fat32_directory_entry_t dst_check;
        if (fat32_find_entry_path(destination, &dst_check) == 0) {
            uint32_t dst_first = xc_cluster_of(&dst_check);
            int mesmo_cluster = (src_first >= 2 && dst_first == src_first);
            int ambos_vazios  = (file_size == 0 && dst_check.file_size == 0 &&
                                 src_first < 2 && dst_first < 2);
            if (mesmo_cluster || ambos_vazios) {
                xcopy_msg("origem == destino: abortado.");
                return XC_ERR_MESMO;
            }
        }
    }

    uint32_t chunk = (uint32_t)ctx.bpb.sectors_per_cluster * 512u;
    if (chunk == 0) chunk = 4096;
    if (chunk > XCOPY_MAX_CHUNK) chunk = XCOPY_MAX_CHUNK;

    xc_hp("[CP-K] kmalloc chunk=");
    xc_hp_n("", chunk);
    xc_hp_nl();
    uint8_t* buf = (uint8_t*)kmalloc(chunk);
    xc_hp_h("[CP-K] buf=", (uintptr_t)buf);
    xc_hp_nl();

    if (!buf) {
        xcopy_msg("sem memoria para o buffer de fatia.");
        return XC_ERR_MEM;
    }

    int rc = FS_SUCCESS;
    uint32_t off = 0;
    int first = 1;

    if (file_size == 0) {
        if (fat32_write_file(destination, buf, 0) != FS_SUCCESS)
            rc = XC_ERR_WRITE;
    } else {
        while (off < file_size) {
            uint32_t n = file_size - off;
            if (n > chunk) n = chunk;

            if (fat32_read_file_at_offset(source, buf, n, off) != FS_SUCCESS) {
                rc = XC_ERR_READ; break;
            }
            if (first) {
                if (fat32_write_file(destination, buf, n) != FS_SUCCESS) {
                    rc = XC_ERR_WRITE; break;
                }
                first = 0;
            } else {
                if (fat32_append_file(destination, buf, n) != FS_SUCCESS) {
                    rc = XC_ERR_APPEND; break;
                }
            }
            off += n;
        }
    }

    xc_hp("[CP-K] a kfree(buf)\n");
    kfree(buf);
    xc_hp("[CP-K] buf libertado\n");

#if XCOPY_HEAPCHK
    xc_heap_probe("apos copy_file mesma unidade");
#endif

    if (rc != FS_SUCCESS) {
        fat32_delete_file(destination);
        xcopy_msg("falha a meio: destino parcial removido.");
        return rc;
    }

    fat32_directory_entry_t dst_entry;
    if (fat32_find_entry_path(destination, &dst_entry) != 0 ||
        dst_entry.file_size != file_size) {
        xcopy_msg("verificacao de tamanho falhou.");
        return XC_ERR_VERIFY;
    }

    return FS_SUCCESS;
}

int fat32_move_file(const char* source, const char* destination) {
    int rc = fat32_copy_file(source, destination);
    if (rc != FS_SUCCESS) return rc;

    if (fat32_delete_file(source) != FS_SUCCESS) {
        xcopy_msg("move: copia ok, mas delete da origem falhou.");
        return XC_ERR_DELETE;
    }
    return FS_SUCCESS;
}

/* ============================================================================
   [3] HELPERS CROSS-VOLUME
============================================================================ */

static int xc_ctx_de_unidade(uint8_t dev, fat32_op_ctx_t* out) {
    if (!out || dev >= FAT32_MAX_DEV) return 0;
    if (!fat32_unidade_pronta(dev)) return 0;
    return fat32_ctx_de_unidade(dev, 0, out);
}

static void xc_free_chain(const fat32_op_ctx_t* d, uint32_t first) {
    uint32_t limite = fat32_max_cluster_ctx(d);
    uint32_t c = first & FAT32_CLUSTER_MASK;
    uint32_t guard = 0;

    while (c >= 2 && c < FAT32_EOC && c < limite && guard < 200000u) {
        guard++;
        uint32_t nx = fat32_get_next_cluster_ctx(d, c) & FAT32_CLUSTER_MASK;
        fat32_set_cluster_entry_ctx(d, c, 0);
        if (nx == c) break;
        c = nx;
    }
}

static int xc_apagar_entrada(const fat32_op_ctx_t* d, uint32_t dir_c,
                             const char fat_name[11]) {
    __attribute__((aligned(16))) uint8_t sect[512];
    uint32_t spc = d->bpb.sectors_per_cluster;
    uint32_t limite = fat32_max_cluster_ctx(d);
    uint32_t scan = dir_c;
    uint32_t guard = 0;

    if (dir_c < 2 || spc == 0 || spc > 128) return 0;

    while (scan >= 2 && scan < FAT32_EOC && scan < limite && guard < 4096u) {
        guard++;
        uint32_t lba = fat32_cluster_to_lba_ctx(d, scan);

        for (uint32_t s = 0; s < spc; s++) {
            if (storage_read_sectors(d->dev_id, lba + s, 1, sect) == 0) continue;
            fat32_directory_entry_t* e = (fat32_directory_entry_t*)sect;

            for (int i = 0; i < 16; i++) {
                uint8_t f = (uint8_t)e[i].filename[0];
                if (f == 0x00) return 1;
                if (f == 0xE5) continue;
                if (e[i].attributes == 0x0F) continue;

                if (memcmp(e[i].filename, fat_name, 11) == 0) {
                    uint32_t old = xc_cluster_of(&e[i]);
                    e[i].filename[0] = (char)0xE5;
                    if (storage_write_sectors(d->dev_id, lba + s, 1, sect) == 0)
                        return 0;
                    xc_free_chain(d, old);
                    return 1;
                }
            }
        }
        uint32_t nx = fat32_get_next_cluster_ctx(d, scan) & FAT32_CLUSTER_MASK;
        if (nx == scan) break;
        scan = nx;
    }
    return 1;
}

static int xc_publicar_entrada(const fat32_op_ctx_t* d, uint32_t dir_c,
                               const char fat_name[11], uint32_t first_cluster,
                               uint32_t file_size) {
    __attribute__((aligned(16))) uint8_t sect[512];
    uint32_t spc = d->bpb.sectors_per_cluster;
    uint32_t limite = fat32_max_cluster_ctx(d);

    xc_dbg_n("[PUB] dir_c=", dir_c);
    xc_dbg_n(" spc=", spc);
    xc_dbg_n(" first_cl=", first_cluster);
    xc_dbg_n(" size=", file_size);
    xc_nl();

    if (dir_c < 2 || spc == 0 || spc > 128) {
        xc_dbg("[PUB] parametros absurdos\n");
        return 0;
    }

    /* FASE A: overwrite */
    {
        uint32_t scan = dir_c;
        int stop = 0;
        uint32_t guard = 0;

        while (scan >= 2 && scan < FAT32_EOC && scan < limite && !stop) {
            if (++guard > 4096u) break;
            uint32_t lba = fat32_cluster_to_lba_ctx(d, scan);

            for (uint32_t s = 0; s < spc && !stop; s++) {
                if (storage_read_sectors(d->dev_id, lba + s, 1, sect) == 0) continue;
                fat32_directory_entry_t* e = (fat32_directory_entry_t*)sect;

                for (int i = 0; i < 16; i++) {
                    uint8_t f = (uint8_t)e[i].filename[0];
                    if (f == 0x00) { stop = 1; break; }
                    if (f == 0xE5) continue;
                    if (e[i].attributes == 0x0F) continue;

                    if (memcmp(e[i].filename, fat_name, 11) == 0) {
                        uint32_t old = xc_cluster_of(&e[i]);
                        xc_dbg_n("[PUB-A] existe old_cl=", old);
                        xc_nl();
                        e[i].filename[0] = (char)0xE5;
                        if (storage_write_sectors(d->dev_id, lba + s, 1, sect) == 0) {
                            xc_dbg("[PUB-A] write delete falhou\n");
                            return 0;
                        }
                        xc_free_chain(d, old);
                        stop = 1;
                        break;
                    }
                }
            }
            if (stop) break;
            uint32_t nx = fat32_get_next_cluster_ctx(d, scan) & FAT32_CLUSTER_MASK;
            if (nx == scan) break;
            scan = nx;
        }
    }

    /* FASE B: slot livre */
    {
        uint32_t scan = dir_c, last = 0;
        uint32_t guard = 0;

        while (scan >= 2 && scan < FAT32_EOC && scan < limite) {
            if (++guard > 4096u) break;
            last = scan;
            uint32_t lba = fat32_cluster_to_lba_ctx(d, scan);

            for (uint32_t s = 0; s < spc; s++) {
                if (storage_read_sectors(d->dev_id, lba + s, 1, sect) == 0) continue;
                fat32_directory_entry_t* e = (fat32_directory_entry_t*)sect;

                for (int i = 0; i < 16; i++) {
                    uint8_t f = (uint8_t)e[i].filename[0];
                    if (f == 0x00 || f == 0xE5) {
                        xc_dbg_n("[PUB-B] slot s=", s);
                        xc_dbg_n(" i=", i);
                        xc_nl();

                        memset(&e[i], 0, 32);
                        memcpy(e[i].filename, fat_name, 11);
                        e[i].attributes   = 0x20;
                        e[i].cluster_high = (uint16_t)((first_cluster >> 16) & 0xFFFF);
                        e[i].cluster_low  = (uint16_t)(first_cluster & 0xFFFF);
                        e[i].file_size    = file_size;

                        int wok = storage_write_sectors(d->dev_id, lba + s, 1, sect);
                        xc_dbg_n("[PUB-B] write wok=", wok);
                        xc_nl();
                        if (wok == 0) return 0;
                        return 1;
                    }
                }
            }
            uint32_t nx = fat32_get_next_cluster_ctx(d, scan) & FAT32_CLUSTER_MASK;
            if (nx == scan) break;
            scan = nx;
        }

        /* FASE C: estende */
        if (last >= 2 && last < FAT32_EOC) {
            uint32_t ext = fat32_find_free_cluster_ctx(d) & FAT32_CLUSTER_MASK;
            xc_dbg_n("[PUB-C] extensao cl=", ext);
            xc_nl();

            if (ext >= 2) {
                fat32_set_cluster_entry_ctx(d, ext, FAT32_EOC);

                memset(sect, 0, 512);
                fat32_directory_entry_t* e = (fat32_directory_entry_t*)sect;
                memcpy(e[0].filename, fat_name, 11);
                e[0].attributes   = 0x20;
                e[0].cluster_high = (uint16_t)((first_cluster >> 16) & 0xFFFF);
                e[0].cluster_low  = (uint16_t)(first_cluster & 0xFFFF);
                e[0].file_size    = file_size;

                uint32_t base = fat32_cluster_to_lba_ctx(d, ext);
                int ok = 1;
                for (uint32_t s = 0; s < spc; s++) {
                    if (s > 0) memset(sect, 0, 512);
                    if (storage_write_sectors(d->dev_id, base + s, 1, sect) == 0) {
                        ok = 0; break;
                    }
                }
                if (ok) {
                    fat32_set_cluster_entry_ctx(d, last, ext);
                    return 1;
                }
                fat32_set_cluster_entry_ctx(d, ext, 0);
            }
        }
    }

    xc_dbg("[PUB] falha: sem slot e sem extensao\n");
    return 0;
}

/* ============================================================================
   [4] COPIA ENTRE UNIDADES
============================================================================ */

int fat32_copy_file_x(uint8_t dev_src, const char* src,
                      uint8_t dev_dst, const char* dst) {

    xc_tr("\n[R] copy_x ENTRADA\n");
    xc_dbg_n("[XC-1] dev_src=", dev_src);
    xc_dbg_n(" dev_dst=", dev_dst);
    xc_nl();

    if (!src || !dst) { xc_tr("[R] saida ARGS\n"); return XC_ERR_ARGS; }
    if (dev_src >= FAT32_MAX_DEV || dev_dst >= FAT32_MAX_DEV) {
        xc_tr("[R] saida DEV\n"); return XC_ERR_DEV;
    }

    /* ---- mesma unidade ---- */
    if (dev_src == dev_dst) {
        xc_tr("[R] mesma unidade -> copy_file\n");
        fat32_op_ctx_t atual;
        if (!fat32_get_op_ctx(&atual)) { xc_tr("[R] saida NOCTX\n"); return XC_ERR_NOCTX; }

        if (atual.dev_id != dev_src) {
            uint8_t  old_dev = atual.dev_id;
            uint32_t old_dir = atual.dir_cluster;
            if (!fat32_bind_unidade(dev_src)) { xc_tr("[R] saida DEV bind\n"); return XC_ERR_DEV; }
            int rc = fat32_copy_file(src, dst);
            fat32_bind_unidade(old_dev);
            fat32_set_cwd(old_dir);
            fat32_release_unidade();
            xc_tr("[R] saida copy_file mesma unidade\n");
            return rc;
        }
        int rc = fat32_copy_file(src, dst);
        xc_tr("[R] saida copy_file directa\n");
        return rc;
    }

    /* ---- XC-2: contextos ---- */
    fat32_op_ctx_t cs, cd;
    if (!xc_ctx_de_unidade(dev_src, &cs)) {
        xcopy_msg("unidade de origem nao montada.");
        xc_tr("[R] saida DEV origem\n");
        return XC_ERR_DEV;
    }
    if (!xc_ctx_de_unidade(dev_dst, &cd)) {
        xcopy_msg("unidade de destino nao montada.");
        xc_tr("[R] saida DEV destino\n");
        return XC_ERR_DEV;
    }

    xc_dbg_n("[XC-2] SRC spc=", cs.bpb.sectors_per_cluster);
    xc_dbg_n(" DST spc=", cd.bpb.sectors_per_cluster);
    xc_nl();

    /* ---- XC-3: metadados da origem ---- */
    fat32_directory_entry_t entry;
    fat32_vol_lock(dev_src);
    int achou = (fat32_find_entry_ctx(&cs, src, &entry) == 0);
    fat32_vol_unlock(dev_src);

    if (!achou) {
        xcopy_msg("origem nao encontrada.");
        xc_tr("[R] saida NOT_FOUND\n");
        return FS_NOT_FOUND;
    }
    if (entry.attributes & 0x10) {
        xcopy_msg("origem eh directorio.");
        xc_tr("[R] saida ORIG_DIR\n");
        return XC_ERR_ORIG_DIR;
    }

    uint32_t file_size = entry.file_size;
    uint32_t src_c     = xc_cluster_of(&entry);

    xc_dbg_n("[XC-3] size=", file_size);
    xc_dbg_n(" first_cl=", src_c);
    xc_nl();

    if (file_size > 0 && src_c < 2) {
        xcopy_msg("origem inconsistente: tamanho>0 sem cluster.");
        xc_tr("[R] saida READ inconsistente\n");
        return XC_ERR_READ;
    }

    /* ---- XC-4: nome e directorio de destino ---- */
    const char* leaf = dst;
    for (const char* p = dst; *p; p++)
        if (*p == '/' || *p == '\\') leaf = p + 1;

    char fat_name[11];
    fat32_to_83_filename(leaf, fat_name);

    uint32_t dst_dir = cd.bpb.root_cluster;
    {
        char parent[256];
        size_t plen = (size_t)(leaf - dst);
        if (plen > 0 && plen < sizeof(parent)) {
            memcpy(parent, dst, plen);
            parent[plen] = '\0';
            while (plen > 0 && (parent[plen-1] == '/' || parent[plen-1] == '\\'))
                parent[--plen] = '\0';

            if (plen > 0) {
                fat32_directory_entry_t pd;
                fat32_vol_lock(dev_dst);
                int ok = (fat32_find_entry_ctx(&cd, parent, &pd) == 0);
                fat32_vol_unlock(dev_dst);
                if (!ok || !(pd.attributes & 0x10)) {
                    xcopy_msg("directorio de destino nao existe.");
                    xc_tr("[R] saida NOT_FOUND pai\n");
                    return FS_NOT_FOUND;
                }
                dst_dir = xc_cluster_of(&pd);
                if (dst_dir < 2) dst_dir = cd.bpb.root_cluster;
            }
        }
    }

    /* ==========================================================
       XC-5: BUFFERS — com poison e marcadores detalhados
       
       [HEAPCHK] Cada kmalloc e kfree tem marcador proprio. Se o
       Page Fault acontecer entre dois marcadores, sabemos qual
       operacao do alocador o causou.
    ========================================================== */
    uint32_t spc_s = cs.bpb.sectors_per_cluster;
    uint32_t spc_d = cd.bpb.sectors_per_cluster;
    uint32_t bpc_s = spc_s * 512u;
    uint32_t bpc_d = spc_d * 512u;

    if (bpc_s == 0 || bpc_d == 0 || bpc_s > 65536u || bpc_d > 65536u) {
        xcopy_msg("geometria invalida.");
        xc_tr("[R] saida DEV geometria\n");
        return XC_ERR_DEV;
    }

    xc_hp("[K] bpc_s=");
    xc_hp_n("", bpc_s);
    xc_hp(" bpc_d=");
    xc_hp_n("", bpc_d);
    xc_hp_nl();

#if XCOPY_HEAPCHK
    xc_heap_probe("ANTES de alocar os buffers da copia");
#endif

    xc_hp("[K] a kmalloc(buf_s)\n");
    uint8_t* buf_s = (uint8_t*)kmalloc(bpc_s);
    xc_hp_h("[K] buf_s=", (uintptr_t)buf_s);
    xc_hp_nl();

    xc_hp("[K] a kmalloc(buf_d)\n");
    uint8_t* buf_d = (uint8_t*)kmalloc(bpc_d);
    xc_hp_h("[K] buf_d=", (uintptr_t)buf_d);
    xc_hp_nl();

    if (!buf_s || !buf_d) {
        xc_hp("[K] NULL — a libertar\n");
        if (buf_s) kfree(buf_s);
        if (buf_d) kfree(buf_d);
        xcopy_msg("sem memoria para os buffers.");
        xc_tr("[R] saida MEM\n");
        return XC_ERR_MEM;
    }

#if XCOPY_HEAPCHK
    /* Poison inicial: se algum byte mudar sem termos escrito la,
       ha outra coisa a escrever no nosso buffer. */
    xc_poison(buf_s, bpc_s, 0x11);
    xc_poison(buf_d, bpc_d, 0x22);
    xc_hp("[K] poison aplicado\n");
#endif

    /* ---- XC-6: entrada vazia ---- */
    xc_hp("[K] antes de publicar entrada vazia\n");
    fat32_vol_lock(dev_dst);
    int pub = xc_publicar_entrada(&cd, dst_dir, fat_name, 0, 0);
    fat32_vol_unlock(dev_dst);

    xc_dbg_n("[XC-6] pub=", pub);
    xc_nl();
    xc_hp("[K] depois de publicar entrada vazia\n");

    if (!pub) {
        xc_hp("[K] pub falhou — a kfree(buf_s)\n");
        kfree(buf_s);
        xc_hp("[K] buf_s ok — a kfree(buf_d)\n");
        kfree(buf_d);
        xc_hp("[K] buf_d ok\n");
#if XCOPY_HEAPCHK
        xc_heap_probe("apos falha pub + kfree");
#endif
        xcopy_msg("nao criou a entrada de destino.");
        xc_tr("[R] saida WRITE pub\n");
        return XC_ERR_WRITE;
    }

    /* ---- XC-7..11: loop de copia ---- */
    int rc = FS_SUCCESS;
    uint32_t copied = 0, pending = 0;
    uint32_t dst_first = 0, dst_prev = 0;
    uint32_t cur_s = src_c;
    uint32_t iter = 0;

    memset(buf_d, 0, bpc_d);

    while (copied < file_size) {
        if (++iter > 200000u) { rc = XC_ERR_READ; break; }
        if (cur_s < 2 || cur_s >= FAT32_EOC) { rc = XC_ERR_READ; break; }

        uint32_t lba_s = fat32_cluster_to_lba_ctx(&cs, cur_s);

        xc_dbg_n("[XC-7] read lba=", lba_s);
        xc_dbg_n(" count=", spc_s);
        xc_nl();

        fat32_vol_lock(dev_src);
        int rok = storage_read_sectors(dev_src, lba_s, spc_s, buf_s);
        uint32_t next_s = 0;
        if (rok != 0) next_s = fat32_get_next_cluster_ctx(&cs, cur_s) & FAT32_CLUSTER_MASK;
        fat32_vol_unlock(dev_src);

        if (rok == 0) { rc = XC_ERR_READ; break; }

        uint32_t avail = file_size - copied;
        if (avail > bpc_s) avail = bpc_s;

        uint32_t off_in = 0;
        while (off_in < avail) {
            uint32_t space = bpc_d - pending;
            uint32_t n = avail - off_in;
            if (n > space) n = space;
            if (n == 0) { rc = XC_ERR_WRITE; break; }

            if (pending + n > bpc_d || off_in + n > bpc_s) {
                xc_hp("[K] OVERFLOW detectado!\n");
                rc = XC_ERR_WRITE; break;
            }

            memcpy(buf_d + pending, buf_s + off_in, n);
            pending += n;
            off_in  += n;
            copied  += n;

            if (pending == bpc_d || copied >= file_size) {
                fat32_vol_lock(dev_dst);

                uint32_t cl = fat32_find_free_cluster_ctx(&cd) & FAT32_CLUSTER_MASK;
                if (cl < 2) {
                    fat32_vol_unlock(dev_dst);
                    xc_dbg("[XC-9] sem cluster livre\n");
                    rc = XC_ERR_WRITE;
                    break;
                }

                fat32_set_cluster_entry_ctx(&cd, cl, FAT32_EOC);
                if (dst_prev >= 2) fat32_set_cluster_entry_ctx(&cd, dst_prev, cl);
                if (dst_first == 0) dst_first = cl;

                uint32_t lba_d = fat32_cluster_to_lba_ctx(&cd, cl);
                xc_dbg_n("[XC-10] write lba=", lba_d);
                xc_dbg_n(" count=", spc_d);
                xc_nl();

                int wok = storage_write_sectors(dev_dst, lba_d, spc_d, buf_d);
                fat32_vol_unlock(dev_dst);

                xc_dbg_n("[XC-10] wok=", wok);
                xc_nl();

                if (wok == 0) { rc = XC_ERR_WRITE; break; }

                dst_prev = cl;
                pending = 0;
                memset(buf_d, 0, bpc_d);
            }
        }

        if (rc != FS_SUCCESS) break;
        if (copied >= file_size) break;
        if (next_s == cur_s || next_s < 2) { rc = XC_ERR_READ; break; }
        cur_s = next_s;
    }

    xc_dbg_n("[XC-11] rc=", (uint32_t)(int64_t)rc);
    xc_dbg_n(" copied=", copied);
    xc_nl();

    /* ==========================================================
       LIBERTACAO DOS BUFFERS — ponto suspeito do Page Fault
       
       Verificamos o poison do buf_s antes de libertar: ele nao
       deve ter sido alterado fora das areas que lemos do disco.
       Como lemos o cluster inteiro, o conteudo e do disco — nao
       podemos verificar o padrao. Mas verificamos se os ENDERECOS
       ainda sao os mesmos e se a sonda do heap passa.
    ========================================================== */
    xc_hp_h("[K] antes do free buf_s=", (uintptr_t)buf_s);
    xc_hp(" buf_d=");
    xc_hp_h("", (uintptr_t)buf_d);
    xc_hp_nl();

    xc_hp("[K] a kfree(buf_s)\n");
    kfree(buf_s);
    xc_hp("[K] buf_s libertado\n");

    xc_hp("[K] a kfree(buf_d)\n");
    kfree(buf_d);
    xc_hp("[K] buf_d libertado\n");

#if XCOPY_HEAPCHK
    xc_heap_probe("APOS kfree dos buffers da copia");
#endif

    /* ---- XC-12: rollback ---- */
    if (rc != FS_SUCCESS) {
        xc_hp("[K] rollback: a libertar cadeia\n");
        fat32_vol_lock(dev_dst);
        xc_free_chain(&cd, dst_first);
        xc_apagar_entrada(&cd, dst_dir, fat_name);
        fat32_vol_unlock(dev_dst);
        xc_hp("[K] rollback feito\n");

        xcopy_msg("falha a meio: destino limpo.");
        xc_tr("[R] saida erro loop\n");
        return rc;
    }

    /* ---- XC-13: tamanho final ---- */
    xc_hp("[K] a publicar tamanho final\n");
    fat32_vol_lock(dev_dst);
    int ok = xc_publicar_entrada(&cd, dst_dir, fat_name, dst_first, file_size);
    fat32_vol_unlock(dev_dst);
    xc_hp("[K] publicar final feito\n");

    if (!ok) {
        fat32_vol_lock(dev_dst);
        xc_free_chain(&cd, dst_first);
        xc_apagar_entrada(&cd, dst_dir, fat_name);
        fat32_vol_unlock(dev_dst);
        xcopy_msg("falha ao publicar tamanho final.");
        xc_tr("[R] saida VERIFY publicar\n");
        return XC_ERR_VERIFY;
    }

    /* ---- XC-14: verificacao ---- */
    fat32_directory_entry_t chk;
    fat32_vol_lock(dev_dst);
    int found = (fat32_find_entry_ctx(&cd, dst, &chk) == 0);
    fat32_vol_unlock(dev_dst);

    if (!found || chk.file_size != file_size) {
        xcopy_msg("verificacao de tamanho falhou.");
        xc_tr("[R] saida VERIFY tamanho\n");
        return XC_ERR_VERIFY;
    }

    xc_dbg("[XC-14] SUCESSO\n");

#if XCOPY_HEAPCHK
    xc_heap_probe("ANTES do return de sucesso");
#endif

    xc_tr("[R] copy_x SAIDA sucesso\n");
    return FS_SUCCESS;
}

/* ============================================================================
   [5] MOVE ENTRE UNIDADES
============================================================================ */

int fat32_move_file_x(uint8_t dev_src, const char* src,
                      uint8_t dev_dst, const char* dst) {
    xc_tr("\n[R] move_x ENTRADA\n");

    int rc = fat32_copy_file_x(dev_src, src, dev_dst, dst);
    xc_tr("[R] move_x voltou do copy_x\n");
    if (rc != FS_SUCCESS) { xc_tr("[R] move_x saida erro copy\n"); return rc; }

    fat32_op_ctx_t atual;
    uint8_t  old_dev = 0;
    uint32_t old_dir = 2;
    int tinha_ctx = fat32_get_op_ctx(&atual);
    if (tinha_ctx) { old_dev = atual.dev_id; old_dir = atual.dir_cluster; }

    xc_tr("[R] move_x a bind origem\n");
    if (!fat32_bind_unidade(dev_src)) {
        xcopy_msg("move: copia ok, mas nao consegui activar a origem para apagar.");
        xc_tr("[R] move_x saida DELETE bind\n");
        return XC_ERR_DELETE;
    }

    xc_tr("[R] move_x a apagar origem\n");
    int del = fat32_delete_file(src);
    xc_tr("[R] move_x voltou do delete\n");

    if (tinha_ctx) {
        fat32_bind_unidade(old_dev);
        fat32_set_cwd(old_dir);
    }
    fat32_release_unidade();

    if (del != FS_SUCCESS) {
        xcopy_msg("move: copia ok, delete da origem falhou.");
        xc_tr("[R] move_x saida DELETE\n");
        return XC_ERR_DELETE;
    }

    xc_tr("[R] move_x SAIDA sucesso\n");
    return FS_SUCCESS;
}
