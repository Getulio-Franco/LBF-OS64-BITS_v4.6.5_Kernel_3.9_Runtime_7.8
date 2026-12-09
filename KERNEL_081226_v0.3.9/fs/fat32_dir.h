/**
 * ============================================================================
 * FAT32 DIRECTORY MANAGEMENT - HEADER (v4.0)
 * ============================================================================
 *
 * ---------------------------------------------------------------------------
 * CONTRATO A PARTIR DA V4.0
 * ---------------------------------------------------------------------------
 * Todas as funcoes capturam o contexto do processo chamador via
 * fat32_get_op_ctx() e usam esse snapshot ate ao fim. Nenhuma le as globais
 * disk_bpb / current_dir_cluster / fat32_current_dev_id durante o I/O.
 *
 * O lock tomado e POR VOLUME. Operacoes em unidades distintas correm em
 * paralelo; na mesma unidade serializam.
 *
 * Buffers de sector vivem na PILHA do kernel (512 B), visivel em qualquer
 * CR3. Nunca pmm_alloc_block — causava #PF em syscall Ring 3.
 *
 * ---------------------------------------------------------------------------
 * FILTRO DE ENTRADAS — uniforme em todo o modulo
 * ---------------------------------------------------------------------------
 * Sao ignoradas: 0x00 (fim), 0xE5 (apagada), attr 0x0F (LFN),
 * attr & 0x08 (volume label). "." e ".." SAO devolvidos por
 * get_entry_by_index — quem lista decide se os mostra.
 *
 * Este filtro tem de ser identico em list_directory e get_entry_by_index,
 * senao os indices divergem e o readdir devolve nomes desalinhados.
 * ============================================================================
 */

#ifndef FS_DIR_H
#define FS_DIR_H

#include <stdint.h>
#include "fs/fat32.h"

/* ============================================================================
   LISTAGEM NO TERMINAL TEXTO
============================================================================ */

/**
 * @brief Lista o conteudo de um directorio no terminal texto.
 *
 * @param cluster Cluster inicial. Se < 2, usa o dir do contexto.
 *        Passar 0 significa "directorio actual do processo".
 *
 * Usa terminal_print, o caminho de saida do shell texto. Nao depende
 * de VESA nem de UI grafica.
 */
void fat32_list_directory(uint32_t cluster);

/* ============================================================================
   CRIACAO
============================================================================ */

/**
 * @brief Cria subdiretorio no directorio DO PROCESSO chamador.
 *
 * Alias de fat32_create_dir (fs/fat32_file.c), que cria ".", "..",
 * estende o pai se necessario e faz rollback em falha.
 *
 * @return 0 sucesso, -1 falha (nome existe, disco cheio, erro de I/O).
 */
int fat32_create_directory(const char* dir_name);

/* ============================================================================
   NAVEGACAO
============================================================================ */

/**
 * @brief Altera o directorio de trabalho DO PROCESSO chamador (comando CD).
 *
 * [FIX v4.0] Escreve via fat32_set_cwd(), que actualiza proc->fs.dir_cluster.
 * Antes escrevia na global current_dir_cluster, partilhada por todos os
 * processos — dois terminais nao podiam ter directorios diferentes.
 *
 * Aceita: nome simples, "..", "/", "." e caminhos relativos ("a/b").
 *
 * @return 0 sucesso, -1 nao encontrado ou nao e directorio.
 */
int fat32_change_directory(const char* folder_name);

/* ============================================================================
   ENUMERACAO POR INDICE
   
   Usada por SYS_FATREADDIR. O indice conta apenas entradas VALIDAS,
 * com o mesmo filtro de list_directory.
============================================================================ */

/**
 * @brief Busca metadados da entrada N-esima de um directorio.
 *
 * @param cluster      Cluster do directorio. Se < 2, usa o do contexto.
 * @param target_index Indice base 0, contando so entradas validas.
 * @param name_out     Saida do nome formatado. Precisa de >= 13 bytes.
 * @param size_out     Saida do tamanho. Opcional (pode ser NULL).
 * @param attr_out     Saida dos atributos. Opcional (pode ser NULL).
 *
 * @return 1 encontrou, 0 fim do directorio, -1 erro.
 */
int fat32_get_entry_by_index(uint32_t cluster, int target_index,
                             char* name_out, uint32_t* size_out, uint8_t* attr_out);

/* ============================================================================
   VARIANTES COM CONTEXTO EXPLICITO
   
   Para quem ja tem o snapshot e o lock tomados (ex: fat32_xcopy.c).
   Nao capturam contexto nem tomam lock internamente.
============================================================================ */

/**
 * @brief Igual a get_entry_by_index, mas com contexto explicito.
 *        Chamador deve ter fat32_vol_lock(c->dev_id) tomado.
 */
int fat32_get_entry_by_index_ctx(const fat32_op_ctx_t* c, uint32_t cluster,
                                 int target_index, char* name_out,
                                 uint32_t* size_out, uint8_t* attr_out);

/**
 * @brief Conta entradas validas num directorio. Util para diagnostico
 *        e para alocar buffers de listagem.
 * @return Contagem, ou 0 em erro / directorio vazio.
 */
int fat32_count_entries_ctx(const fat32_op_ctx_t* c, uint32_t cluster);

#endif /* FS_DIR_H */
