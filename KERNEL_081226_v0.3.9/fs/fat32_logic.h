/**
 * ============================================================================
 * FAT32 LOGIC - HEADER (v4.0 - CONTEXTO EXPLICITO)
 * ============================================================================
 *
 * ---------------------------------------------------------------------------
 * DUAS FAMILIAS DE FUNCOES
 * ---------------------------------------------------------------------------
 * _ctx  — recebem o snapshot fat32_op_ctx_t explicitamente. Sao as que o
 *         codigo novo deve usar. Nenhuma le as globais.
 *
 * sem sufixo — wrappers de compatibilidade. Capturam o contexto via
 *         fat32_get_op_ctx() e delegam na variante _ctx. Mantidos para
 *         codigo antigo (terminal texto, fat32_dir.c, ferramentas).
 *
 * Ambas as familias assumem que o chamador ja tomou fat32_vol_lock(dev).
 * Nenhuma delas toma lock internamente — isso permitiria reentrancia
 * acidental e deadlocks entre funcoes que se chamam.
 *
 * ---------------------------------------------------------------------------
 * CONVENCAO DE RETORNO
 * ---------------------------------------------------------------------------
 * get_next_cluster / find_free_cluster : valor de cluster, ou 0x0FFFFFFF
 *                                        (EOC) em falha / fim de cadeia
 * set_cluster_entry                    : void, ignora clusters invalidos
 * find_entry / find_entry_ext          : 0 encontrou, -1 nao encontrado
 * sanitize_fat                         : 1 reparou algo, 0 intacto ou falha
 * ============================================================================
 */

#ifndef FS_FAT32_LOGIC_H
#define FS_FAT32_LOGIC_H

#include <stdint.h>
#include "fs/fat32.h"

/* ============================================================================
   VARIANTES COM CONTEXTO EXPLICITO — usar em codigo novo
   
   Todas recebem o snapshot e usam APENAS ctx->*. Nenhum acesso a globais.
   Chamador deve ter fat32_vol_lock(ctx->dev_id) tomado.
============================================================================ */

/**
 * @brief LBA do primeiro sector do cluster, com a geometria do snapshot.
 *        Clusters < 2 sao normalizados para root_cluster do contexto.
 */
uint32_t fat32_cluster_to_lba_ctx(const fat32_op_ctx_t* c, uint32_t cluster);

/**
 * @brief Limite superior de cluster que cabe na FAT deste volume.
 *        entradas = fat_size * 128 (512 bytes / 4 bytes por entrada).
 */
uint32_t fat32_max_cluster_ctx(const fat32_op_ctx_t* c);

/**
 * @brief Le a entrada FAT do cluster e devolve o proximo da cadeia.
 * @return Proximo cluster (& 0x0FFFFFFF), ou 0x0FFFFFFF em falha/limite.
 */
uint32_t fat32_get_next_cluster_ctx(const fat32_op_ctx_t* c, uint32_t cluster);

/**
 * @brief Escreve a entrada FAT do cluster, preservando os 4 bits altos.
 *        Ignora silenciosamente clusters < 2 ou fora do limite da FAT.
 */
void fat32_set_cluster_entry_ctx(const fat32_op_ctx_t* c, uint32_t cluster, uint32_t value);

/**
 * @brief Procura um cluster livre na FAT.
 *
 * Usa um cursor por volume para evitar varrer desde o inicio a cada
 * chamada (era O(N^2) ao escrever ficheiros de muitos clusters).
 * Nunca devolve 0, 1 nem o cluster da raiz.
 *
 * @return Cluster livre, ou 0 se o volume estiver cheio.
 */
uint32_t fat32_find_free_cluster_ctx(const fat32_op_ctx_t* c);

/**
 * @brief Reinicia o cursor de busca de clusters livres deste volume.
 *        Chamar apos mount ou quando se souber que clusters foram libertados.
 */
void fat32_reset_free_cursor(uint8_t dev_id);

/**
 * @brief Procura uma entrada no directorio ctx->dir_cluster.
 *
 * Aceita nome simples ("ARQ.TXT") ou caminho relativo ("pasta/arq.txt"),
 * resolvendo componente a componente a partir do diretorio do contexto.
 * Barras iniciais sao ignoradas (o caminho e sempre relativo ao contexto).
 *
 * @param name      Nome ou caminho relativo.
 * @param out_entry Saida, 32 bytes. Nao pode ser NULL.
 * @return 0 encontrou, -1 nao encontrado ou erro de leitura.
 */
int fat32_find_entry_ctx(const fat32_op_ctx_t* c, const char* name,
                         fat32_directory_entry_t* out_entry);

/**
 * @brief Igual a find_entry_ctx, mas devolve tambem a localizacao fisica
 *        da entrada, para poder modifica-la no disco.
 *
 * @param out_lba    Sector absoluto onde a entrada esta. Opcional.
 * @param out_offset Byte offset dentro do sector (multiplo de 32). Opcional.
 * @return 0 encontrou, -1 nao encontrado.
 */
int fat32_find_entry_ext_ctx(const fat32_op_ctx_t* c, const char* name,
                             fat32_directory_entry_t* out_entry,
                             uint32_t* out_lba, uint32_t* out_offset);

/**
 * @brief Procura entrada num directorio ESPECIFICO, nao no do contexto.
 *        Usada pela resolucao de caminhos e por listagens.
 *
 * @param dir_cluster Cluster do directorio onde procurar.
 * @param fat_name    Nome JA convertido para 8.3 (11 bytes).
 * @return 0 encontrou, -1 nao encontrado.
 */
int fat32_find_in_dir_ctx(const fat32_op_ctx_t* c, uint32_t dir_cluster,
                          const char fat_name[11],
                          fat32_directory_entry_t* out_entry,
                          uint32_t* out_lba, uint32_t* out_offset);

/**
 * @brief Saneia o 1o sector da FAT do volume do contexto (idempotente).
 *
 * Repara SOMENTE entradas zeradas: FAT[0] = media descriptor,
 * FAT[1] = reservado, FAT[raiz] = EOC. Minima intervencao.
 *
 * NOTA: escreve no disco. Desactivado por omissao no mount porque escreve
 * nas entradas 0/1/raiz; reactivar so com geometria comprovada.
 *
 * @return 1 reparou algo, 0 intacto ou falha de leitura.
 */
int fat32_sanitize_fat_ctx(const fat32_op_ctx_t* c);

/* ============================================================================
   WRAPPERS DE COMPATIBILIDADE
   
   Capturam o contexto via fat32_get_op_ctx() e delegam. Para codigo antigo.
   Codigo novo deve usar as variantes _ctx directamente, evitando capturar
   o contexto varias vezes na mesma operacao.
============================================================================ */

uint32_t fat32_cluster_to_lba(uint32_t cluster);
uint32_t fat32_get_next_cluster(uint32_t current_cluster);
void     fat32_set_cluster_entry(uint32_t cluster, uint32_t value);
uint32_t fat32_find_free_cluster(void);
int      fat32_sanitize_fat(void);

int fat32_find_entry(const char* name, fat32_directory_entry_t* out_entry);
int fat32_find_entry_ext(const char* name, fat32_directory_entry_t* out_entry,
                         uint32_t* out_lba, uint32_t* out_offset);

/* ============================================================================
   NOMES 8.3 — sem estado, nao precisam de contexto
============================================================================ */

/**
 * @brief Converte nome livre para o formato 8.3 (11 bytes, sem terminador).
 *        Maiusculas, espacos como padding. Trata "." e "..".
 */
void fat32_to_83_filename(const char* input, char* output);

/**
 * @brief Converte os 11 bytes 8.3 para nome exibivel com ponto e terminador.
 *        dest precisa de pelo menos 13 bytes.
 */
void fat32_format_name_for_display(char* dest, unsigned char* src);

#endif /* FS_FAT32_LOGIC_H */
