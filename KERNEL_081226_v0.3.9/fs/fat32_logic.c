/**
 * ============================================================================
 * FAT32 LOGIC - v4.0 (CONTEXTO EXPLICITO)
 * ============================================================================
 *
 * ---------------------------------------------------------------------------
 * MUDANCA ESTRUTURAL
 * ---------------------------------------------------------------------------
 * Ate a v3.3 todas as funcoes liam disk_bpb, fat_start_sector,
 * data_start_sector, current_dir_cluster e fat32_current_dev_id — GLOBAIS.
 * Isso impedia dois processos em unidades diferentes: o segundo sobrescrevia
 * a geometria do primeiro a meio de uma leitura.
 *
 * Agora a implementacao real esta nas variantes _ctx, que recebem o snapshot
 * fat32_op_ctx_t e usam apenas ctx->*. As funcoes antigas ficaram como
 * wrappers que capturam o contexto e delegam.
 *
 * ---------------------------------------------------------------------------
 * CORRECOES ALEM DO CONTEXTO
 * ---------------------------------------------------------------------------
 * [FIX 1] find_entry resolvia apenas nomes simples. Um caminho com mais de
 *         um nivel ("a/b/arq") era convertido para 8.3 como lixo. Agora
 *         resolve componente a componente a partir do dir do contexto.
 *
 * [FIX 2] find_free_cluster varria a FAT desde o sector 0 a CADA chamada.
 *         Escrever N clusters custava O(N^2) leituras de sector. Agora ha
 *         um cursor por volume que continua de onde parou, com wrap-around.
 *
 * [FIX 3] set_cluster_entry apagava os 4 bits superiores da entrada FAT.
 *         A especificacao exige preserva-los. Agora faz read-modify-write
 *         da mascara.
 *
 * [FIX 4] Leituras de entrada FAT usavam *(uint32_t*)&buf[off] — acesso
 *         desalinhado potencial. Agora memcpy para uma variavel local.
 *
 * ---------------------------------------------------------------------------
 * MANTIDO da v3.3
 * ---------------------------------------------------------------------------
 * find_free_cluster nunca devolve 0, 1 nem o cluster da raiz.
 * get_next / set_entry validam limites antes de tocar o disco.
 * find_entry tem guarda de auto-loop (next == cluster).
 * Buffers de sector na PILHA (512 B) — visiveis em qualquer CR3.
 * ============================================================================
 */

#include "fs/fat32.h"
#include "fs/fat32_logic.h"
#include "drivers/hw/ahci_hal.h"
#include "util/string.h"

extern int storage_read_sectors(uint8_t dev_id, uint32_t lba, uint32_t count, void* buffer);
extern int storage_write_sectors(uint8_t dev_id, uint32_t lba, uint32_t count, const void* buffer);

/* ============================================================================
   [1] HELPERS DE CONTEXTO
============================================================================ */

static inline uint32_t ctx_fat_size(const fat32_op_ctx_t* c) {
    return (c->bpb.fat_size_16 != 0) ? c->bpb.fat_size_16 : c->bpb.fat_size_32;
}

static inline uint32_t ctx_root(const fat32_op_ctx_t* c) {
    return (c->bpb.root_cluster >= 2) ? c->bpb.root_cluster : 2;
}

uint32_t fat32_max_cluster_ctx(const fat32_op_ctx_t* c) {
    if (!c) return 0;
    /* 512 bytes por sector / 4 bytes por entrada = 128 entradas */
    return ctx_fat_size(c) * 128u;
}

uint32_t fat32_cluster_to_lba_ctx(const fat32_op_ctx_t* c, uint32_t cluster) {
    if (!c) return 0;
    if (cluster < 2) cluster = ctx_root(c);
    return c->data_start + ((cluster - 2) * c->bpb.sectors_per_cluster);
}

/* ============================================================================
   [2] CURSOR DE CLUSTERS LIVRES
   
   [FIX] Antes cada find_free_cluster comecava no sector 0 da FAT. Para
   escrever um ficheiro de N clusters eram N varrimentos completos.
   
   O cursor guarda o proximo sector a examinar. Quando chega ao fim,
   volta ao inicio uma unica vez (wrap) para reutilizar clusters libertados.
============================================================================ */

static uint32_t g_free_cursor[3] = {0, 0, 0};

void fat32_reset_free_cursor(uint8_t dev_id) {
    if (dev_id < 3) g_free_cursor[dev_id] = 0;
}

/* ============================================================================
   [3] TABELA FAT
============================================================================ */

uint32_t fat32_get_next_cluster_ctx(const fat32_op_ctx_t* c, uint32_t cluster) {
    if (!c) return FAT32_EOF;

    uint32_t limite = fat32_max_cluster_ctx(c);
    if (cluster < 2 || cluster >= limite) return FAT32_EOF;

    __attribute__((aligned(16))) uint8_t buf[512];

    uint32_t fat_offset = cluster * 4u;
    uint32_t fat_sector = c->fat_start + (fat_offset / 512u);
    uint32_t ent_offset = fat_offset % 512u;

    if (storage_read_sectors(c->dev_id, fat_sector, 1, buf) == 0)
        return FAT32_EOF;

    /* [FIX] memcpy em vez de cast desalinhado */
    uint32_t val;
    memcpy(&val, &buf[ent_offset], 4);
    return val & FAT32_CLUSTER_MASK;
}

void fat32_set_cluster_entry_ctx(const fat32_op_ctx_t* c, uint32_t cluster, uint32_t value) {
    if (!c) return;

    uint32_t limite = fat32_max_cluster_ctx(c);
    if (cluster < 2 || cluster >= limite) return;

    __attribute__((aligned(16))) uint8_t buf[512];

    uint32_t fat_sector = c->fat_start + (cluster / 128u);
    uint32_t fat_index  = cluster % 128u;

    if (storage_read_sectors(c->dev_id, fat_sector, 1, buf) == 0) return;

    uint32_t old;
    memcpy(&old, &buf[fat_index * 4u], 4);

    /* [FIX] preserva os 4 bits superiores, conforme a especificacao FAT */
    uint32_t novo = (old & 0xF0000000u) | (value & FAT32_CLUSTER_MASK);
    memcpy(&buf[fat_index * 4u], &novo, 4);

    storage_write_sectors(c->dev_id, fat_sector, 1, buf);
}

uint32_t fat32_find_free_cluster_ctx(const fat32_op_ctx_t* c) {
    if (!c) return 0;
    if (c->dev_id >= 3) return 0;

    uint32_t fat_size = ctx_fat_size(c);
    uint32_t root_c   = ctx_root(c);
    if (fat_size == 0) return 0;

    __attribute__((aligned(16))) uint8_t buf[512];

    uint8_t  dev   = c->dev_id;
    uint32_t start = g_free_cursor[dev];
    if (start >= fat_size) start = 0;

    /* duas passagens no maximo: do cursor ao fim, depois do inicio ao cursor */
    for (uint32_t pass = 0; pass < 2; pass++) {
        uint32_t ini = (pass == 0) ? start : 0;
        uint32_t fim = (pass == 0) ? fat_size : start;

        for (uint32_t s = ini; s < fim; s++) {
            if (storage_read_sectors(dev, c->fat_start + s, 1, buf) == 0)
                return 0;

            for (uint32_t i = 0; i < 128; i++) {
                uint32_t cluster = (s * 128u) + i;
                if (cluster < 2)      continue;   /* 0 e 1: reservados */
                if (cluster == root_c) continue;  /* raiz: jamais alocar */

                uint32_t val;
                memcpy(&val, &buf[i * 4u], 4);
                if ((val & FAT32_CLUSTER_MASK) == FAT32_FREE_CLUSTER) {
                    /* avanca o cursor para a posicao seguinte */
                    uint32_t prox = cluster + 1u;
                    g_free_cursor[dev] = (prox / 128u);
                    if (g_free_cursor[dev] >= fat_size) g_free_cursor[dev] = 0;
                    return cluster;
                }
            }
        }
        /* se o cursor ja era 0, a segunda passagem seria redundante */
        if (start == 0) break;
    }

    g_free_cursor[dev] = 0;
    return 0;   /* volume cheio */
}

/* ============================================================================
   [4] SANEAMENTO DA FAT
============================================================================ */

int fat32_sanitize_fat_ctx(const fat32_op_ctx_t* c) {
    if (!c) return 0;

    __attribute__((aligned(16))) uint8_t buf[512];
    if (storage_read_sectors(c->dev_id, c->fat_start, 1, buf) == 0) return 0;

    uint32_t t[128];
    memcpy(t, buf, 512);

    uint32_t root_c = ctx_root(c);
    int mudou = 0;

    if ((t[0] & FAT32_CLUSTER_MASK) == 0) { t[0] = 0x0FFFFFF8u; mudou = 1; }
    if ((t[1] & FAT32_CLUSTER_MASK) == 0) { t[1] = 0x0FFFFFFFu; mudou = 1; }

    /* o cluster da raiz nunca pode constar como livre */
    if (root_c < 128 && (t[root_c] & FAT32_CLUSTER_MASK) == 0) {
        t[root_c] = 0x0FFFFFF8u;
        mudou = 1;
    }

    if (mudou) {
        memcpy(buf, t, 512);
        if (storage_write_sectors(c->dev_id, c->fat_start, 1, buf) == 0) return 0;
    }
    return mudou;
}

/* ============================================================================
   [5] NOMES 8.3 — sem estado
============================================================================ */

void fat32_to_83_filename(const char* input, char* output) {
    for (int k = 0; k < 11; k++) output[k] = ' ';
    if (!input) return;

    /* "." e ".." sao literais */
    if (input[0] == '.') {
        output[0] = '.';
        if (input[1] == '.') output[1] = '.';
        return;
    }

    int i = 0, j = 0;
    while (input[i] != '.' && input[i] != '\0' && j < 8) {
        char ch = input[i++];
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        output[j++] = ch;
    }
    if (input[i] == '.') {
        i++; j = 8;
        while (input[i] != '\0' && j < 11) {
            char ch = input[i++];
            if (ch >= 'a' && ch <= 'z') ch -= 32;
            output[j++] = ch;
        }
    }
}

void fat32_format_name_for_display(char* dest, unsigned char* src) {
    int p = 0;
    for (int i = 0; i < 8; i++)
        if (src[i] != ' ') dest[p++] = (char)src[i];

    if (src[8] != ' ') {
        dest[p++] = '.';
        for (int i = 8; i < 11; i++)
            if (src[i] != ' ') dest[p++] = (char)src[i];
    }
    dest[p] = '\0';
}

/* ============================================================================
   [6] BUSCA EM DIRECTORIO ESPECIFICO
   
   Percorre a cadeia de clusters do directorio, sector a sector, e compara
   os 11 bytes do nome. Guarda de auto-loop na FAT.
============================================================================ */

int fat32_find_in_dir_ctx(const fat32_op_ctx_t* c, uint32_t dir_cluster,
                          const char fat_name[11],
                          fat32_directory_entry_t* out_entry,
                          uint32_t* out_lba, uint32_t* out_offset) {
    if (!c || !fat_name || !out_entry) return -1;

    __attribute__((aligned(16))) uint8_t buf[512];

    uint32_t spc = c->bpb.sectors_per_cluster;
    if (spc == 0) return -1;

    uint32_t cluster = dir_cluster;
    if (cluster < 2) cluster = ctx_root(c);

    uint32_t limite = fat32_max_cluster_ctx(c);

    while (cluster >= 2 && cluster < FAT32_EOC && cluster < limite) {
        uint32_t lba = fat32_cluster_to_lba_ctx(c, cluster);

        for (uint32_t s = 0; s < spc; s++) {
            if (storage_read_sectors(c->dev_id, lba + s, 1, buf) == 0)
                return -1;

            fat32_directory_entry_t* e = (fat32_directory_entry_t*)buf;
            for (int i = 0; i < 16; i++) {
                /* 0x00 = fim do directorio: nada mais adiante */
                if (e[i].filename[0] == 0x00) return -1;
                /* 0xE5 = entrada apagada */
                if ((uint8_t)e[i].filename[0] == 0xE5) continue;
                /* 0x0F = LFN: ignorar, so suportamos 8.3 */
                if (e[i].attributes == 0x0F) continue;

                if (memcmp(e[i].filename, fat_name, 11) == 0) {
                    memcpy(out_entry, &e[i], sizeof(fat32_directory_entry_t));
                    if (out_lba)    *out_lba    = lba + s;
                    if (out_offset) *out_offset = (uint32_t)(i * 32);
                    return 0;
                }
            }
        }

        uint32_t next = fat32_get_next_cluster_ctx(c, cluster);
        if (next == cluster) break;          /* auto-loop na FAT */
        cluster = next;
    }
    return -1;
}

/* ============================================================================
   [7] BUSCA COM RESOLUCAO DE CAMINHO
   
   [FIX] A versao antiga convertia o caminho INTEIRO para 8.3, o que fazia
   "pasta/arq.txt" virar lixo. Agora separa em componentes e desce a
   arvore a partir do directorio do contexto.
   
   Aceita:  "ARQ.TXT"  "pasta/arq.txt"  "/pasta/arq.txt"  "a/b/c.txt"
   As barras iniciais sao ignoradas — o caminho e sempre relativo ao
   dir_cluster do contexto, nao a raiz absoluta do volume.
============================================================================ */

static int find_entry_resolvido_ctx(const fat32_op_ctx_t* c, const char* name,
                                    fat32_directory_entry_t* out_entry,
                                    uint32_t* out_lba, uint32_t* out_offset) {
    if (!c || !name || !out_entry) return -1;

    uint32_t dir = c->dir_cluster;
    if (dir < 2) dir = ctx_root(c);

    const char* p = name;
    while (*p == '/' || *p == '\\') p++;

    /* caminho vazio: refere o proprio directorio */
    if (*p == '\0') return -1;

    while (*p) {
        /* extrai um componente */
        char comp[64];
        int n = 0;
        while (*p && *p != '/' && *p != '\\' && n < 63) comp[n++] = *p++;
        comp[n] = '\0';
        while (*p == '/' || *p == '\\') p++;

        if (comp[0] == '\0') continue;

        /* "." fica no mesmo directorio */
        if (strcmp(comp, ".") == 0) {
            if (*p == '\0') return -1;   /* "." sozinho nao e entrada valida */
            continue;
        }

        char fat_name[11];
        fat32_to_83_filename(comp, fat_name);

        fat32_directory_entry_t achado;
        uint32_t lba = 0, off = 0;
        if (fat32_find_in_dir_ctx(c, dir, fat_name, &achado, &lba, &off) != 0)
            return -1;

        if (*p == '\0') {
            /* ultimo componente: e este que queremos */
            memcpy(out_entry, &achado, sizeof(fat32_directory_entry_t));
            if (out_lba)    *out_lba    = lba;
            if (out_offset) *out_offset = off;
            return 0;
        }

        /* componente intermedio: tem de ser directorio */
        if (!(achado.attributes & 0x10)) return -1;

        uint32_t sub = (((uint32_t)achado.cluster_high << 16) |
                        achado.cluster_low) & FAT32_CLUSTER_MASK;

        /* ".." na entrada de subdiretorio: cluster 0 significa raiz */
        if (sub < 2) sub = ctx_root(c);
        dir = sub;
    }

    return -1;
}

int fat32_find_entry_ctx(const fat32_op_ctx_t* c, const char* name,
                         fat32_directory_entry_t* out_entry) {
    return find_entry_resolvido_ctx(c, name, out_entry, NULL, NULL);
}

int fat32_find_entry_ext_ctx(const fat32_op_ctx_t* c, const char* name,
                             fat32_directory_entry_t* out_entry,
                             uint32_t* out_lba, uint32_t* out_offset) {
    return find_entry_resolvido_ctx(c, name, out_entry, out_lba, out_offset);
}

/* ============================================================================
   [8] WRAPPERS DE COMPATIBILIDADE
   
   Capturam o contexto e delegam. Codigo antigo continua a funcionar sem
   alteracao. Codigo novo deve usar as variantes _ctx para nao capturar o
   contexto repetidamente na mesma operacao.
   
   NOTA: estes wrappers NAO tomam vol_lock. Quem chama e responsavel,
   como sempre foi nesta camada.
============================================================================ */

uint32_t fat32_cluster_to_lba(uint32_t cluster) {
    fat32_op_ctx_t c;
    if (!fat32_get_op_ctx(&c)) return 0;
    return fat32_cluster_to_lba_ctx(&c, cluster);
}

uint32_t fat32_get_next_cluster(uint32_t cluster) {
    fat32_op_ctx_t c;
    if (!fat32_get_op_ctx(&c)) return FAT32_EOF;
    return fat32_get_next_cluster_ctx(&c, cluster);
}

void fat32_set_cluster_entry(uint32_t cluster, uint32_t value) {
    fat32_op_ctx_t c;
    if (!fat32_get_op_ctx(&c)) return;
    fat32_set_cluster_entry_ctx(&c, cluster, value);
}

uint32_t fat32_find_free_cluster(void) {
    fat32_op_ctx_t c;
    if (!fat32_get_op_ctx(&c)) return 0;
    return fat32_find_free_cluster_ctx(&c);
}

int fat32_sanitize_fat(void) {
    fat32_op_ctx_t c;
    if (!fat32_get_op_ctx(&c)) return 0;
    return fat32_sanitize_fat_ctx(&c);
}

int fat32_find_entry(const char* name, fat32_directory_entry_t* out_entry) {
    fat32_op_ctx_t c;
    if (!fat32_get_op_ctx(&c)) return -1;
    return fat32_find_entry_ctx(&c, name, out_entry);
}

int fat32_find_entry_ext(const char* name, fat32_directory_entry_t* out_entry,
                         uint32_t* out_lba, uint32_t* out_offset) {
    fat32_op_ctx_t c;
    if (!fat32_get_op_ctx(&c)) return -1;
    return fat32_find_entry_ext_ctx(&c, name, out_entry, out_lba, out_offset);
}
