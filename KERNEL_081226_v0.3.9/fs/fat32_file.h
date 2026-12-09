/**
 * ============================================================================
 * FAT32 FILE OPERATIONS - HEADER V4.0
 * ============================================================================
 * Localizacao: fs/fat32_file.h
 *
 * ---------------------------------------------------------------------------
 * CONTRATO A PARTIR DA V4.0: CONTEXTO POR PROCESSO
 * ---------------------------------------------------------------------------
 * Todas as funcoes deste modulo capturam o contexto de filesystem do processo
 * actual UMA VEZ no inicio da operacao, via fat32_get_op_ctx(), e usam esse
 * snapshot ate ao fim. Nenhuma delas le as globais disk_bpb,
 * current_dir_cluster ou fat32_current_dev_id durante o I/O.
 *
 * Consequencias para quem chama:
 *
 *   1. A unidade e o diretorio usados sao os DO PROCESSO chamador, nao os
 *      globais do kernel. Dois processos podem estar em unidades diferentes
 *      sem interferir.
 *
 *   2. O lock tomado e POR VOLUME (fat32_vol_lock(dev)), nao global.
 *      Operacoes em unidades distintas correm em paralelo; operacoes na
 *      mesma unidade serializam.
 *
 *   3. Os buffers passados devem ser de KERNEL (pilha do kernel ou heap em
 *      0xC0000000+). Buffers em endereco fisico baixo do PMM causam #PF
 *      quando a operacao corre em syscall Ring 3.
 *
 *   4. As funcoes NAO tomam o lock entre chamadas. Se o chamador precisar
 *      de atomicidade entre duas operacoes (ex: stat + read), deve envolver
 *      ambas em fat32_vol_lock / fat32_vol_unlock explicitamente.
 *
 * ---------------------------------------------------------------------------
 * DEPENDENCIAS
 * ---------------------------------------------------------------------------
 * Este header declara apenas a interface publica. A implementacao requer:
 *   - fs_ctx_t no process_t (drivers/proc.h)
 *   - fat32_op_ctx_t, fat32_get_op_ctx, fat32_vol_lock/unlock (fs/fat32.h)
 *   - variantes _ctx das funcoes de logica (fs/fat32_logic.h)
 * ============================================================================
 */
 
 /* ============================================================================
   [REMOVIDO v4.1] O extern spinlock_t fat32_lock e o #include "util/sync.h"
   
   O lock global foi substituido por fat32_vol_lock(dev). Nenhuma funcao
   deste modulo o usa, e nenhum outro ficheiro o referencia. A definicao
   continua em fat32_file.c apenas como simbolo de compatibilidade.
============================================================================ */

#ifndef FS_FAT32_FILE_H
#define FS_FAT32_FILE_H

#include <stdint.h>
#include "util/sync.h"   /* spinlock_t — para o lock legado declarado abaixo */

/* ============================================================================
   CODIGOS DE RETORNO
============================================================================ */
#define FS_SUCCESS          0
#define FS_ERROR_READ      -1
#define FS_ERROR_WRITE     -2
#define FS_DISK_FULL       -3
#define FS_ALREADY_EXISTS  -4
#define FS_NOT_FOUND       -5

/* ============================================================================
   ESTRUTURAS DE INTERCAMBIO RING0 / RING3
   
   Layout tem de ser IDENTICO ao file_info_t do sdk/liblib.h.
   size (4 bytes) + attributes (1 byte) + 3 de padding = 8 bytes.
   Nao alterar sem actualizar o lado do usuario.
============================================================================ */
typedef struct {
    uint32_t size;       /* Tamanho em bytes */
    uint8_t  attributes; /* Atributos FAT32 (0x10 = diretorio, 0x20 = arquivo) */
} file_info_t;

/* ============================================================================
   LEITURA
============================================================================ */

/**
 * @brief Le e exibe o conteudo de um arquivo de texto no console VESA.
 *
 * Contexto: do processo chamador. Lock: por volume, apenas na localizacao
 * da entrada; a leitura subsequente toma o seu proprio lock.
 *
 * @param filename Nome do arquivo (formato curto 8.3 ou "subdir/arq.ext").
 * @return FS_SUCCESS, FS_NOT_FOUND ou FS_ERROR_READ.
 */
int fat32_display_file(const char* filename);

/**
 * @brief Le um arquivo completo para um buffer de memoria (offset 0).
 *
 * Equivale a fat32_read_file_at_offset(name, buffer, max_size, 0).
 * So devolve FS_SUCCESS se leu EXACTAMENTE o pedido apos clamp contra o
 * tamanho real do arquivo. Leitura parcial devolve FS_ERROR_READ.
 *
 * @param filename Nome do arquivo.
 * @param buffer   Destino. Deve ser memoria de kernel (pilha ou heap).
 * @param max_size Limite de leitura.
 * @return FS_SUCCESS, FS_NOT_FOUND ou FS_ERROR_READ.
 */
int fat32_read_file(const char* filename, uint8_t* buffer, uint32_t max_size);

/**
 * @brief Le uma porcao de arquivo a partir de um deslocamento.
 *
 * Usada pelo loader ELF e por leituras fatiadas de arquivos grandes.
 *
 * Semantica de retorno:
 *   - size == 0                  -> FS_SUCCESS (nada a fazer)
 *   - arquivo vazio              -> FS_SUCCESS (semantica correta de vazio)
 *   - offset >= file_size        -> FS_ERROR_READ
 *   - offset + size > file_size  -> clamp; le ate ao fim
 *   - cadeia curta / loop na FAT -> FS_ERROR_READ, nunca sucesso parcial
 *
 * @param filename Nome do arquivo.
 * @param buffer   Destino. Deve ser memoria de kernel.
 * @param size     Quantidade de bytes a ler.
 * @param offset   Ponto de partida dentro do arquivo, em bytes.
 * @return FS_SUCCESS, FS_NOT_FOUND ou FS_ERROR_READ.
 */
int fat32_read_file_at_offset(const char* filename, uint8_t* buffer,
                              uint32_t size, uint32_t offset);

/**
 * @brief Variante de leitura para Ring 3: devolve BYTES LIDOS ou -1.
 *
 * Diferenca de convencao em relacao as outras: o retorno e a contagem,
 * nao um codigo FS_*. Usada por SYS_FATREAD.
 *
 * Faz clamp de size contra o tamanho real antes de ler. Arquivo vazio
 * devolve 0, nao erro.
 *
 * @param name     Nome do arquivo.
 * @param buffer   Destino. Deve ser memoria de kernel.
 * @param max_size Bytes pedidos.
 * @return Bytes lidos (>= 0) ou -1 em falha.
 */
int fat32_read_file_user(const char* name, uint8_t* buffer, uint32_t max_size);

/* ============================================================================
   ESCRITA
============================================================================ */

/**
 * @brief Grava ou cria arquivo, com overwrite seguro.
 *
 * Suporta "subdir/arquivo.ext" (um nivel). size == 0 cria arquivo vazio.
 * Se o arquivo ja existir, marca a entrada antiga como 0xE5 e liberta a
 * cadeia de clusters sob o mesmo lock antes de alocar a nova.
 *
 * Reserva cada cluster na FAT como EOC ANTES de gravar o conteudo, para
 * que nenhuma leitura concorrente o veja como livre. Em qualquer falha
 * faz rollback da cadeia ja alocada.
 *
 * @param filename     Nome do arquivo.
 * @param input_buffer Dados a gravar. Pode ser NULL apenas se size == 0.
 * @param size         Tamanho dos dados em bytes.
 * @return FS_SUCCESS, FS_NOT_FOUND, FS_DISK_FULL ou FS_ERROR_WRITE.
 */
int fat32_write_file(const char* filename, uint8_t* input_buffer, uint32_t size);

/**
 * @brief Grava em offset especifico (read-modify-write), expandindo a cadeia.
 *
 * Constroi os clusters intermedios se o offset estiver alem do fim actual.
 * Actualiza file_size e o primeiro cluster na entrada de diretorio ANTES
 * de libertar o lock, para ninguem ver tamanho velho com dados novos.
 *
 * @param name   Nome do arquivo. Deve ja existir.
 * @param buffer Dados a gravar. Memoria de kernel.
 * @param size   Bytes a gravar. Deve ser > 0.
 * @param offset Posicao inicial dentro do arquivo.
 * @return FS_SUCCESS, FS_NOT_FOUND, FS_DISK_FULL ou FS_ERROR_WRITE.
 */
int fat32_write_file_at_offset(const char* name, uint8_t* buffer,
                               uint32_t size, uint32_t offset);

/**
 * @brief Adiciona conteudo ao final de um arquivo existente.
 *
 * Preenche o resto do ultimo cluster se houver espaco, depois aloca
 * clusters novos. Se houver falha parcial, actualiza file_size com os
 * bytes efectivamente gravados — senao a FAT teria clusters em uso sem
 * tamanho correspondente na entrada.
 *
 * @param filename Nome do arquivo alvo. Deve ja existir.
 * @param data     Dados a anexar. Memoria de kernel.
 * @param data_len Tamanho dos dados. Se 0, devolve FS_SUCCESS sem fazer nada.
 * @return FS_SUCCESS, FS_NOT_FOUND, FS_DISK_FULL ou FS_ERROR_WRITE.
 */
int fat32_append_file(const char* filename, uint8_t* data, uint32_t data_len);

/**
 * @brief Remove arquivo e liberta todos os seus clusters na FAT.
 *
 * Suporta "subdir/arquivo.ext". Marca a entrada como 0xE5 e so depois
 * liberta a cadeia, ambos sob o mesmo lock.
 *
 * @param filename Nome do arquivo a excluir.
 * @return FS_SUCCESS, FS_NOT_FOUND ou FS_ERROR_WRITE.
 */
int fat32_delete_file(const char* filename);

/* ============================================================================
   DIRETORIO E METADADOS
============================================================================ */

/**
 * @brief Cria subdiretorio no diretorio DO PROCESSO chamador.
 *
 * Cria as entradas "." e ".." correctamente. O ".." aponta para o
 * dir_cluster do contexto, ou 0 se o pai for a raiz (convencao FAT32).
 * Estende a cadeia do diretorio pai se estiver cheio.
 *
 * @param name Nome do novo diretorio.
 * @return FS_SUCCESS, FS_ALREADY_EXISTS, FS_DISK_FULL ou FS_ERROR_WRITE.
 */
int fat32_create_dir(const char* name);

/**
 * @brief Renomeia arquivo ou pasta. NAO move entre diretorios nem unidades.
 *
 * Atencao a convencao de retorno: esta funcao usa codigos proprios,
 * diferentes dos FS_* das outras.
 *
 * @param old_name Nome actual.
 * @param new_name Novo nome.
 * @return  0 sucesso
 *         -1 nao encontrado (ou ponteiros invalidos)
 *         -2 destino ja existe
 *         -3 falha ao ler o sector da entrada
 *         -4 falha ao gravar o sector da entrada
 */
int fat32_rename(const char* old_name, const char* new_name);

/**
 * @brief Obtem metadados de arquivo ou pasta.
 *
 * Convencao propria: 0 sucesso, -1 nao encontrado. O handler de
 * SYS_FATSTAT repassa directo e o Ring 3 testa == 0.
 *
 * @param name     Nome do item.
 * @param out_info Saida. Deve ser memoria de kernel; o handler de syscall
 *                 copia campo a campo para o buffer do usuario.
 * @return 0 sucesso, -1 nao encontrado.
 */
int fat32_stat(const char* name, file_info_t* out_info);

#endif /* FS_FAT32_FILE_H */
