/**
 * ============================================================================
 * FAT32.H - INTERFACE DO SISTEMA DE ARQUIVOS (v5.0)
 * ============================================================================
 *
 * ---------------------------------------------------------------------------
 * CONTRATO A PARTIR DA V5.0: CONTEXTO POR PROCESSO
 * ---------------------------------------------------------------------------
 * A fonte de verdade da geometria e a tabela interna unidades_sistema[dev],
 * preenchida pelo mount. Cada processo tem o seu proprio contexto
 * (fs_ctx_t no process_t): unidade activa + diretorio actual.
 *
 * As variaveis globais declaradas abaixo sao apenas um ESPELHO do contexto
 * activo, mantido para o terminal texto (Ring 0) e codigo legado. NENHUM
 * caminho de I/O de fat32_file.c as le.
 *
 * Para operar sobre arquivos, o padrao correcto e:
 *
 *     fat32_op_ctx_t ctx;
 *     if (!fat32_get_op_ctx(&ctx)) return erro;
 *     fat32_vol_lock(ctx.dev_id);
 *     ... usar ctx.* e as variantes _ctx da logica ...
 *     fat32_vol_unlock(ctx.dev_id);
 *
 * O snapshot e imutavel durante a operacao: outro processo pode trocar de
 * unidade livremente sem afectar esta leitura ou escrita.
 *
 * ---------------------------------------------------------------------------
 * ARBITRAGEM REVISTA
 * ---------------------------------------------------------------------------
 * Antes: qualquer reserva em unidade DIFERENTE bloqueava a troca. Era
 * necessario enquanto o contexto era global.
 *
 * Agora: a reserva e POR UNIDADE. Dois processos em C: e D: coexistem.
 * A reserva serve para operacoes compostas (exec, copy) que precisam de
 * estabilidade entre varias chamadas. O I/O concorrente na mesma unidade
 * serializa via fat32_vol_lock.
 * ============================================================================
 */

#ifndef FS_FAT32_H
#define FS_FAT32_H

#include <stdint.h>

/* ============================================================================
   CONSTANTES DE CLUSTER
============================================================================ */
#define FAT32_FREE_CLUSTER     0x00000000
#define FAT32_RESERVED_CLUSTER 0x00000001
#define FAT32_BAD_CLUSTER      0x0FFFFFF7
#define FAT32_EOC              0x0FFFFFF8  /* End of Chain (minimo) */
#define FAT32_EOF              0x0FFFFFFF  /* End of File (maximo) */
#define FAT32_CLUSTER_MASK     0x0FFFFFFF  /* ignora os 4 bits superiores */

/* Unidades logicas do sistema */
#define FAT32_DEV_SATA   0   /* C: */
#define FAT32_DEV_USB1   1   /* D: */
#define FAT32_DEV_USB2   2   /* E: */
#define FAT32_MAX_DEV    3

/* ============================================================================
   ESTRUTURAS DE DISCO (layout on-disk, nao alterar)
============================================================================ */

/**
 * @struct mbr_partition_t
 * @brief Entrada de particao na MBR (sector 0), 16 bytes.
 */
typedef struct __attribute__((packed)) {
    uint8_t  drive_status;     /* 0x80 = activo/bootavel, 0x00 = inactivo */
    uint8_t  chs_start[3];     /* CHS inicial (legado) */
    uint8_t  partition_type;   /* 0x0B / 0x0C = FAT32 LBA */
    uint8_t  chs_end[3];       /* CHS final (legado) */
    uint32_t lba_start;        /* sector absoluto onde a particao comeca */
    uint32_t total_sectors;    /* sectores mapeados nesta particao */
} mbr_partition_t;

/**
 * @struct fat32_directory_entry_t
 * @brief Entrada de directorio 8.3, 32 bytes.
 */
typedef struct __attribute__((packed)) {
    uint8_t  filename[11];         /* 8 nome + 3 extensao */
    uint8_t  attributes;           /* 0x10=dir, 0x20=arq, 0x0F=LFN */
    uint8_t  reserved_nt;
    uint8_t  creation_time_ms;
    uint16_t creation_time;
    uint16_t creation_date;
    uint16_t last_access_date;
    uint16_t cluster_high;         /* parte alta do cluster */
    uint16_t modification_time;
    uint16_t modification_date;
    uint16_t cluster_low;          /* parte baixa do cluster */
    uint32_t file_size;            /* tamanho real em bytes */
} fat32_directory_entry_t;

/**
 * @struct fat32_bpb_t
 * @brief BIOS Parameter Block do sector de boot FAT32.
 */
typedef struct __attribute__((packed)) {
    uint8_t  jmp[3];
    char     oem_name[8];
    uint16_t bytes_per_sector;
    uint8_t  sectors_per_cluster;
    uint16_t reserved_sectors;
    uint8_t  fat_count;
    uint16_t root_entries;         /* sempre 0 no FAT32 */
    uint16_t total_sectors_16;
    uint8_t  media_type;
    uint16_t fat_size_16;
    uint16_t sectors_per_track;
    uint16_t head_count;
    uint32_t hidden_sectors;
    uint32_t total_sectors_32;

    /* extensao FAT32 */
    uint32_t fat_size_32;
    uint16_t extended_flags;
    uint16_t fat_version;
    uint32_t root_cluster;
    uint16_t fs_info_sector;
    uint16_t backup_boot_sector;
    uint8_t  reserved[12];
    uint8_t  drive_number;
    uint8_t  reserved1;
    uint8_t  boot_signature;
    uint32_t volume_id;
    char     volume_label[11];
    char     system_id[8];
} fat32_bpb_t;

/* ============================================================================
   CONTEXTO POR UNIDADE
   
   Preenchido pelo mount. E a FONTE DE VERDADE da geometria.
   Definicao exposta para ferramentas de diagnostico; o acesso normal
   passa por fat32_get_op_ctx().
============================================================================ */
typedef struct {
    fat32_bpb_t bpb;
    uint32_t    fat_start;
    uint32_t    data_start;
    uint32_t    root_cluster;
    uint32_t    current_cluster;
    uint32_t    partition_offset;
    uint8_t     inicializado;
} fat32_volume_t;

/* ============================================================================
   SNAPSHOT DE OPERACAO
   
   [FIX v5.0] Copia a geometria por VALOR, nao guarda ponteiro. Quem chama
   usa este snapshot ate ao fim da operacao, mesmo que outro processo
   troque de unidade ou faca mount nesse intervalo.
============================================================================ */
typedef struct {
    uint8_t     dev_id;
    uint32_t    dir_cluster;
    fat32_bpb_t bpb;
    uint32_t    fat_start;
    uint32_t    data_start;
    uint32_t    partition_offset;
} fat32_op_ctx_t;

/* ============================================================================
   SYS_DISK_INFO (98) — INFORMACAO DE UNIDADES DE DISCO
   
   Nome do lado do KERNEL: disk_info_t
   Espelho no SDK:         sys_disk_info_t  (sdk/liblib.h)
   
   Mesma convencao dos outros pares: timer_stats_t / sys_timer_stats_t.
   O LAYOUT tem de ser identico nos dois lados; os nomes distinguem
   quem esta a usar.
   
   Preenchida por fat32_disk_info() sob fat_ctx_lock + vol_lock.
   O dispatcher copia para o buffer do Ring 3 depois de validar.
============================================================================ */
typedef struct {
    uint64_t total_sectors;
    uint64_t free_clusters;      /* 0xFFFFFFFF = nao contabilizado */
    uint64_t used_clusters;
    uint64_t total_clusters;
    uint64_t volume_serial;
    uint64_t reservada_por;      /* pid com reserva, 0 = livre */
    uint32_t bytes_per_sector;
    uint32_t sectors_per_cluster;
    uint32_t cluster_bytes;
    uint32_t block_size;
    uint32_t partition_offset;
    uint32_t fat_start;
    uint32_t data_start;
    uint32_t root_cluster;
    uint32_t num_fats;
    uint32_t sectors_per_fat;
    uint32_t reserved_sectors;
    uint32_t usb_addr;
    uint8_t  dev_id;
    uint8_t  presente;
    uint8_t  montada;
    uint8_t  write_ok;
    char     name[32];
    char     label[12];
    char     fs_type[8];
} disk_info_t;

/**
 * @brief Preenche out com geometria, espaco e estado da unidade.
 *
 * A geometria vem da tabela unidades_sistema[] sob fat_ctx_lock.
 * A contagem de clusters livres percorre a FAT sob vol_lock, com tecto
 * de sectores para nao bloquear volumes grandes.
 *
 * @param dev            0=SATA/C:, 1=USB1/D:, 2=USB2/E:
 * @param contar_espaco  1 = percorre a FAT (lento), 0 = so geometria
 * @param out            Estrutura a preencher, no espaco do kernel
 * @return 1 sucesso, 0 dev invalido ou ponteiro nulo
 */
int fat32_disk_info(uint8_t dev, int contar_espaco, disk_info_t* out);

/* ============================================================================
   GLOBAIS LEGADAS
   
   [DEPRECATED v5.0] Espelho do contexto activo, actualizado por bind e
   troca de unidade. Mantidas para o terminal texto (Ring 0) e codigo
   antigo. Codigo NOVO deve usar fat32_get_op_ctx() / fat32_get_cwd().
   
   Nao escrever directamente nestas variaveis: usar fat32_set_cwd().
============================================================================ */
extern fat32_bpb_t disk_bpb;
extern uint32_t    current_dir_cluster;
extern uint32_t    fat_start_sector;
extern uint32_t    data_start_sector;
extern uint32_t    fat32_partition_offset;
extern uint8_t     fat32_current_dev_id;

/* ============================================================================
   MOUNT E CONTEXTO DE UNIDADE
============================================================================ */

/**
 * @brief Monta o volume da unidade dev_id.
 *
 * Le MBR/VBR, valida a geometria e publica APENAS na tabela por unidade.
 * Nao toca as globais — um mount de D: ja nao altera a geometria que um
 * leitor de C: esta a usar.
 *
 * Recusa explicitamente FAT12/16, exFAT e NTFS com mensagem propria.
 *
 * @return 1 montado, 0 falha (hardware, formato ou geometria invalida).
 */
int fat32_mount(uint8_t dev_id);

/**
 * @brief Copia as globais legadas para a tabela da unidade.
 *        Caminho de compatibilidade. O mount normal nao usa isto.
 */
void fat32_salvar_contexto_disco(uint8_t dev_id);

/**
 * @brief Consulta se a unidade ja esta montada.
 * @return 1 pronta, 0 nao montada ou dev_id invalido.
 */
int fat32_unidade_pronta(uint8_t dev_id);

/**
 * @brief Garante que a unidade esta montada, fazendo auto-init USB se preciso.
 *
 * [FIX v5.0] NAO troca mais as globais. Apenas garante o mount. A
 * publicacao no contexto do chamador e feita por bind / tentar_trocar.
 *
 * @return 1 unidade disponivel, 0 falha.
 */
int fat32_mudar_disco_ativo(uint8_t dev_id);

/* ============================================================================
   CONTEXTO DA OPERACAO
============================================================================ */

/**
 * @brief Preenche out com o snapshot do contexto do processo actual.
 *
 * Se o processo tem fs.valido, usa o seu dev_id e dir_cluster. Caso
 * contrario (Ring 0, boot, processo sem bind) usa o espelho global.
 *
 * Valida a geometria antes de devolver: sectors_per_cluster != 0 e
 * bytes_per_sector == 512.
 *
 * @return 1 contexto valido, 0 unidade nao montada ou geometria invalida.
 */
int fat32_get_op_ctx(fat32_op_ctx_t* out);

/**
 * @brief Define o diretorio actual DO PROCESSO chamador.
 *
 * [FIX v5.0] Escreve em proc->fs.dir_cluster, nao na global. Dois
 * terminais passam a ter directorios independentes. Actualiza tambem
 * o espelho global para o terminal texto ver o mesmo contexto.
 *
 * @param cluster Cluster do directorio. Valores < 2 sao normalizados para 2.
 * @return 1 sempre (funcao de conveniencia).
 */
int fat32_set_cwd(uint32_t cluster);

/**
 * @brief Diretorio actual DO PROCESSO chamador, ou o espelho global se
 *        o processo ainda nao fez bind.
 */
uint32_t fat32_get_cwd(void);

/* ============================================================================
   LOCK POR VOLUME
   
   Um lock por unidade, com cedencia de CPU apos algumas tentativas.
   Operacoes em unidades distintas correm em paralelo; na mesma unidade
   serializam.
   
   Substitui o fat32_lock global, que continua definido em fat32_file.c
   apenas para compatibilidade de link.
============================================================================ */
void fat32_vol_lock(uint8_t dev_id);
void fat32_vol_unlock(uint8_t dev_id);

/* ============================================================================
   BIND / RESERVA DE UNIDADE
   
   [FIX v5.0] O bind escreve o contexto NO PROCESSO (proc->fs) e reserva
   a unidade na tabela. O conflito e apenas na MESMA unidade — processos
   em C: e D: coexistem sem interferir.
============================================================================ */

/**
 * @brief Regista que o processo actual opera na unidade dev_id.
 *
 * Faz auto-mount se a unidade ainda nao estiver pronta. Escreve
 * proc->fs.dev_id e dir_cluster (raiz da unidade, se for a primeira vez).
 *
 * @return 1 conseguiu, 0 unidade indisponivel, tabela cheia ou outra
 *         operacao composta activa na MESMA unidade.
 */
int fat32_bind_unidade(uint8_t dev_id);

/**
 * @brief Liberta a reserva do processo actual.
 *        NAO limpa o contexto: o processo continua na sua unidade e
 *        diretorio; apenas liberta a exclusividade.
 */
void fat32_release_unidade(void);

/**
 * @brief Liberta a reserva de um PID especifico.
 *        Usado pelo task_d, que corre em contexto diferente de quem reservou.
 */
void fat32_release_unidade_pid(uint64_t pid);

/**
 * @brief Quantos processos tem unidade reservada. Diagnostico.
 */
int fat32_unidade_ocupada(void);

/**
 * @brief Tenta mudar a unidade activa do processo chamador.
 *
 * Reserva, garante o mount, publica o contexto no processo e actualiza
 * o espelho global.
 *
 * @return  1 trocou
 *          0 falha de hardware / mount / formato nao-FAT32
 *         -1 outra operacao composta activa nesta unidade
 */
int fat32_tentar_trocar_unidade(uint8_t dev_id);

/* ============================================================================
   LOGICA DE CLUSTERS — versoes legadas
   
   Usam o espelho global. Mantidas para codigo antigo. Codigo novo deve
   usar as variantes _ctx declaradas em fs/fat32_logic.h, que recebem o
   snapshot explicitamente.
============================================================================ */
uint32_t fat32_cluster_to_lba(uint32_t cluster);
uint32_t fat32_get_next_cluster(uint32_t current_cluster);
void     fat32_set_cluster_entry(uint32_t cluster, uint32_t value);
uint32_t fat32_find_free_cluster(void);

int fat32_find_entry(const char* name, fat32_directory_entry_t* out_entry);
int fat32_find_entry_ext(const char* name, fat32_directory_entry_t* out_entry,
                         uint32_t* out_lba, uint32_t* out_offset);

/* ============================================================================
   NOMES 8.3
============================================================================ */
void fat32_to_83_filename(const char* input, char* output);
void fat32_format_name_for_display(char* dest, unsigned char* src);

/* ============================================================================
   OPERACOES DE ARQUIVO
   
   Implementadas em fs/fat32_file.c. Declaradas tambem em fs/fat32_file.h
   com a documentacao completa dos codigos de retorno. Repetidas aqui por
   compatibilidade com codigo que inclui apenas fat32.h.
============================================================================ */
int fat32_write_file(const char* name, uint8_t* buffer, uint32_t size);
int fat32_read_file(const char* name, uint8_t* buffer, uint32_t max_size);
int fat32_display_file(const char* name);
int fat32_delete_file(const char* name);
int fat32_append_file(const char* name, uint8_t* buffer, uint32_t size);

/* ============================================================================
   DIRECTORIOS
   
   fat32_list_directory e fat32_change_directory vivem noutros modulos
   (fat32_dir.c). fat32_create_directory e um alias historico de
   fat32_create_dir, implementado em fat32_file.c.
============================================================================ */
void fat32_list_directory(uint32_t cluster);
int  fat32_change_directory(const char* name);
int  fat32_create_directory(const char* name);

/**
 * @brief Snapshot de uma unidade ARBITRARIA, nao a do processo.
 *
 * Para operacoes cross-volume (copia entre C: e D:). Le a geometria da
 * tabela por unidade sob lock, independente do contexto do chamador.
 *
 * @param dev Unidade (0=SATA/C:, 1=USB/D:, 2=USB/E:)
 * @param dir Cluster do directorio. 0 = raiz da unidade.
 * @param out Saida do snapshot.
 * @return 1 unidade montada e geometria valida, 0 caso contrario.
 */
int fat32_ctx_de_unidade(uint8_t dev, uint32_t dir, fat32_op_ctx_t* out);
uint64_t fat32_reserva_dono(uint8_t dev);
uint32_t fat32_usb_addr(uint8_t dev);

/**
 * @brief Preenche out com geometria, espaco e estado da unidade.
 *
 * A geometria vem da tabela unidades_sistema[] sob fat_ctx_lock.
 * A contagem de clusters livres percorre a FAT sob vol_lock, com tecto
 * de sectores para nao bloquear volumes grandes.
 *
 * @param dev            0=SATA/C:, 1=USB1/D:, 2=USB2/E:
 * @param contar_espaco  1 = percorre a FAT (lento), 0 = so geometria
 * @param out            Estrutura a preencher, no espaco do kernel
 * @return 1 sucesso, 0 dev invalido ou ponteiro nulo
 */
int fat32_disk_info(uint8_t dev, int contar_espaco, disk_info_t* out);

#endif /* FS_FAT32_H */
