/**
 * ============================================================================
 * FAT32 COPY / MOVE - HEADER (v5.0)
 * ============================================================================
 *
 * ---------------------------------------------------------------------------
 * NOVIDADE v5.0: COPIA ENTRE UNIDADES
 * ---------------------------------------------------------------------------
 * fat32_copy_file opera dentro da unidade do contexto do processo.
 * fat32_copy_file_x copia entre unidades DIFERENTES (C: <-> D:), lendo da
 * origem e escrevendo no destino com contextos independentes.
 *
 * ---------------------------------------------------------------------------
 * REGRAS DE PROJETO (aprendidas com os bugs anteriores)
 * ---------------------------------------------------------------------------
 * 1. SEM trava externa ao chamar as funcoes de fat32_file.c: elas ja tomam
 *    fat32_vol_lock internamente. Segurar o lock aqui e chama-las = deadlock
 *    recursivo. Foi exactamente o hang antigo do copy.
 *
 *    A operacao cross-volume usa I/O DIRECTO (storage_read/write_sectors)
 *    com locks proprios, porque precisa de coordenar dois volumes.
 *
 * 2. SEM kmalloc do arquivo inteiro: copia em fatias limitadas a 16 KB.
 *    ELF de 100 KB+ nao estoura o heap.
 *
 * 3. Buffers via kmalloc (heap 0xC0000000+), visivel em qualquer CR3.
 *    Nunca pmm_alloc_block — causava #PF em syscall Ring 3.
 *
 * 4. Falha a meio => destino parcial removido, sem lixo nem orfaos.
 *
 * 5. Verificacao final: tamanho do destino == tamanho da origem.
 *
 * 6. Guardas: origem==destino (por cluster, nao por string), origem
 *    diretorio, origem inexistente.
 * ============================================================================
 */

#ifndef FS_FAT32_COPY_H
#define FS_FAT32_COPY_H

#include <stdint.h>
#include "fs/fat32.h"
#include "fs/fat32_file.h"   /* FS_SUCCESS, FS_NOT_FOUND, ... */

/* ============================================================================
   CODIGOS DE ERRO PROPRIOS DO XCOPY
   
   Distintos dos FS_* para o caller saber em que fase falhou.
============================================================================ */
#define XC_ERR_ARGS        -1   /* argumentos nulos                    */
#define XC_ERR_MESMO       -2   /* origem == destino (auto-truncamento) */
#define XC_ERR_ORIG_DIR    -3   /* origem eh directorio                */
#define XC_ERR_MEM         -4   /* kmalloc do buffer falhou            */
#define XC_ERR_READ        -5   /* falha de leitura na origem          */
#define XC_ERR_WRITE       -6   /* falha de escrita no destino         */
#define XC_ERR_APPEND      -7   /* falha de append no destino          */
#define XC_ERR_VERIFY      -8   /* tamanho final nao confere           */
#define XC_ERR_DELETE      -9   /* move: copia ok, delete da origem falhou */
#define XC_ERR_DEV        -10   /* unidade invalida ou nao montada     */
#define XC_ERR_NOCTX      -11   /* contexto do processo indisponivel   */

/* Teto do buffer de fatia, mesmo em clusters grandes (128 * 512 = 64 KB) */
#define XCOPY_MAX_CHUNK  16384u

/* ============================================================================
   MESMA UNIDADE — usam as funcoes de fat32_file.c
============================================================================ */

/**
 * @brief Copia um arquivo dentro da unidade do contexto do processo.
 *
 * Fatias de ate XCOPY_MAX_CHUNK. Primeira fatia via fat32_write_file
 * (cria/trunca com overwrite seguro), restantes via fat32_append_file.
 *
 * Aceita caminhos relativos com varios niveis ("pasta/sub/arq.bin").
 * A comparacao origem==destino e feita pelo CLUSTER da entrada, nao pela
 * string — "a.txt" e "./a.txt" sao correctamente detectados como iguais.
 *
 * @return FS_SUCCESS (0), FS_NOT_FOUND, ou XC_ERR_*.
 */
int fat32_copy_file(const char* source, const char* destination);

/**
 * @brief Move arquivo: copia e apaga a origem.
 * @return FS_SUCCESS, XC_ERR_DELETE se a copia passou mas o delete falhou,
 *         ou o erro da copia.
 */
int fat32_move_file(const char* source, const char* destination);

/**
 * @brief Busca entrada por caminho, com resolucao de varios niveis.
 *
 * [FIX v5.0] Delega em fat32_find_entry_ctx, que ja resolve componente a
 * componente. A versao anterior duplicava a logica e so suportava um nivel.
 *
 * @return 0 encontrou, -1 nao encontrado.
 */
int fat32_find_entry_path(const char* path, fat32_directory_entry_t* out_entry);

/* ============================================================================
   ENTRE UNIDADES — I/O directo com dois contextos
============================================================================ */

/**
 * @brief Copia arquivo de uma unidade para outra (ex: C: -> D:).
 *
 * Faz I/O directo (storage_read_sectors / storage_write_sectors) com
 * locks separados por volume, porque as funcoes de fat32_file.c operam
 * apenas na unidade do contexto do processo.
 *
 * Ordem: le metadados da origem, cria o destino vazio, copia fatia a fatia,
 * verifica o tamanho final. Em falha remove o destino parcial.
 *
 * Se dev_src == dev_dst, delega em fat32_copy_file (mais simples e ja
 * testado nesse caminho).
 *
 * @param dev_src  Unidade de origem (0=SATA/C:, 1=USB/D:, 2=USB/E:).
 * @param src      Caminho na origem, relativo ao dir do contexto ou a raiz.
 * @param dev_dst  Unidade de destino.
 * @param dst      Caminho no destino.
 *
 * @return FS_SUCCESS (0) ou XC_ERR_*.
 */
int fat32_copy_file_x(uint8_t dev_src, const char* src,
                      uint8_t dev_dst, const char* dst);

/**
 * @brief Move arquivo entre unidades: copia e apaga a origem.
 *
 * O delete da origem corre no contexto da unidade de origem, temporarily
 * aplicado ao processo chamador e restaurado no fim.
 *
 * @return FS_SUCCESS ou XC_ERR_*.
 */
int fat32_move_file_x(uint8_t dev_src, const char* src,
                      uint8_t dev_dst, const char* dst);

#endif /* FS_FAT32_COPY_H */
