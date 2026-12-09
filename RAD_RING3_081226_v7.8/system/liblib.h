/* ============================================================================
 * liblib.h - Interface Nativa do S.O. LBF-VESA (SDK Ring 3) - v1.0
 * ============================================================================
 * Representacao externa do drivers/syscall.c. Sem dependencias externas.
 * Pura e nativa: nenhum header do kernel e incluido.
 *
 * ---------------------------------------------------------------------------
 * CONVENCAO DE CHAMADA
 * ---------------------------------------------------------------------------
 *   RAX = numero da syscall
 *   RDI = arg1   RSI = arg2   RDX = arg3   R10 = arg4   R8 = arg5
 *
 * O stub _do_syscall (syscall.asm) faz int 0x80. O handler em
 * interrupts.asm le arg4 de [rsp+40] (R10 salvo), NAO de [rsp+96] (RCX).
 *
 * ---------------------------------------------------------------------------
 * NOVIDADE v5.0 DO KERNEL: CAMINHOS COM PREFIXO DE UNIDADE
 * ---------------------------------------------------------------------------
 * Todas as funcoes de arquivo aceitam caminhos COM prefixo:
 *
 *     sys_fat_read("D:/pasta/arq.txt", buf, n)   -> le do USB
 *     sys_fat_copy("C:/a.txt", "D:/a.txt")       -> copia entre unidades!
 *     sys_fat_read("arq.txt", buf, n)            -> unidade do contexto
 *
 * O kernel resolve o prefixo, activa a unidade, executa e restaura o
 * contexto anterior. NAO remova a letra antes de chamar — se remover,
 * o kernel perde a informacao de qual unidade usar.
 *
 * Excepcao: sys_fat_chdir MUDA o contexto de proposito (nao restaura).
 *
 * ---------------------------------------------------------------------------
 * ESTRUTURAS PARTILHADAS
 * ---------------------------------------------------------------------------
 * TProcessInfo, file_info_t, vesa_info_t, rtc_time_t e sys_timer_stats_t
 * tem de ter layout IDENTICO ao do kernel. Nao alterar sem actualizar
 * o lado de la.
 * ============================================================================
 */

#ifndef LIBLIB_H
#define LIBLIB_H

/* ============================================================================
   [1] TIPOS FUNDAMENTAIS
============================================================================ */

typedef __uint128_t        uint128_t;
typedef __UINT64_TYPE__    uint64_t;
typedef __UINT32_TYPE__    uint32_t;
typedef __UINT16_TYPE__    uint16_t;
typedef __UINT8_TYPE__     uint8_t;

typedef __INT64_TYPE__     int64_t;
typedef __INT32_TYPE__     int32_t;
typedef __INT16_TYPE__     int16_t;
typedef __INT8_TYPE__      int8_t;

typedef __INTPTR_TYPE__    intptr_t;
typedef __SIZE_TYPE__      size_t;
typedef __UINTPTR_TYPE__   uintptr_t;
typedef __PTRDIFF_TYPE__   ptrdiff_t;

#ifndef __cplusplus
#define bool  _Bool
#define true  1
#define false 0
#endif

#ifndef NULL
#define NULL ((void*)0)
#endif

typedef __builtin_va_list va_list;
#define va_start(v, l)   __builtin_va_start(v, l)
#define va_end(v)        __builtin_va_end(v)
#define va_arg(v, l)     __builtin_va_arg(v, l)

/* ============================================================================
   [2] ESTRUTURAS DO SISTEMA
   
   Layout espelhado do kernel. Nao alterar sem sincronizar.
============================================================================ */

/* drivers/proc.h — TProcessInfo */
typedef struct {
    uint64_t pid;
    char     name[16];
    uint32_t state;
    uint64_t cr3;
} TProcessInfo;

/* Estado do mouse: 3 x uint64 = 24 bytes */
typedef struct {
    uint64_t x;
    uint64_t y;
    uint64_t buttons;
} mouse_t;

/* SYS_GET_LFB_CRITICAL_DATA */
typedef struct {
    uint64_t lfb_address;
    uint32_t width;
    uint32_t height;
    uint32_t bpp;
    uint32_t pitch;
} vesa_info_t;

/* fs/fat32_file.h — file_info_t.  4 + 1 + 3 padding = 8 bytes */
typedef struct {
    uint32_t size;        /* tamanho em bytes */
    uint8_t  attributes;  /* 0x10 = diretorio, 0x20 = arquivo */
} file_info_t;

/* drivers/rtc.h — rtc_time_t */
typedef struct {
    uint8_t  sec;
    uint8_t  min;
    uint8_t  hour;
    uint8_t  day;
    uint8_t  month;
    uint16_t year;
} rtc_time_t;

/* drivers/timer.h — timer_stats_t.  20 x uint64 = 160 bytes, sem padding */
typedef struct {
    /* configuracao do PIT */
    uint64_t pit_freq_hz;
    uint64_t pit_divisor;
    uint64_t periodo_tsc;
    /* contadores */
    uint64_t ticks_total;
    uint64_t sched_calls;
    uint64_t tsc_freq_est;
    /* intervalo entre IRQs, em ciclos de TSC */
    uint64_t tsc_boot;
    uint64_t tsc_ultimo;
    uint64_t interval_last;
    uint64_t interval_min;
    uint64_t interval_max;
    uint64_t interval_soma;
    uint64_t interval_n;
    /* custo do handler, em ciclos de TSC */
    uint64_t handler_last;
    uint64_t handler_min;
    uint64_t handler_max;
    uint64_t handler_soma;
    /* anomalias */
    uint64_t ticks_perdidos;   /* intervalo > 1.5x esperado */
    uint64_t ticks_duplos;     /* intervalo < 0.5x esperado */
    uint64_t handler_longo;    /* handler passou de meio periodo */
} sys_timer_stats_t;

/* ============================================================================
   INFO DA PILHA DO PROCESSO — SYS_STACK_INFO (97)
   
   Espelho de proc_stack_info_t em drivers/proc.h.
   4 campos de 64 bits = 32 bytes, sem padding.
   
   Preenchida pelo kernel via proc_get_stack_info(). O dispatcher copia
   campo a campo para esta estrutura no Ring 3.
============================================================================ */
typedef struct {
    uint64_t pages;          /* paginas mapeadas actualmente */
    uint64_t growth_faults;  /* quantas vezes cresceu via #PF */
    uint64_t mapped_bottom;  /* limite inferior ja mapeado */
    uint64_t max_bytes;      /* orcamento total (USER_STACK_MAX_BYTES) */
} sys_stack_info_t;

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


/* ============================================================================
   [3] CODIGOS DE RETORNO DO FILESYSTEM
   
   Espelho de fs/fat32_file.h e fs/fat32_xcopy.h. Permite interpretar
   os erros sem incluir headers do kernel.
============================================================================ */

/* fs/fat32_file.h */
#define FS_SUCCESS          0
#define FS_ERROR_READ      -1
#define FS_ERROR_WRITE     -2
#define FS_DISK_FULL       -3
#define FS_ALREADY_EXISTS  -4
#define FS_NOT_FOUND       -5

/* fs/fat32_xcopy.h — erro por fase da copia */
#define XC_ERR_ARGS        -1   /* argumentos nulos */
#define XC_ERR_MESMO       -2   /* origem == destino */
#define XC_ERR_ORIG_DIR    -3   /* origem eh diretorio */
#define XC_ERR_MEM         -4   /* sem memoria para o buffer */
#define XC_ERR_READ        -5   /* falha de leitura na origem */
#define XC_ERR_WRITE       -6   /* falha de escrita no destino */
#define XC_ERR_APPEND      -7   /* falha de append no destino */
#define XC_ERR_VERIFY      -8   /* tamanho final nao confere */
#define XC_ERR_DELETE      -9   /* move: copia ok, delete falhou */
#define XC_ERR_DEV        -10   /* unidade invalida ou nao montada */
#define XC_ERR_NOCTX      -11   /* contexto indisponivel */

/* SYS_SET_DRIVE */
#define DRIVE_OK            1
#define DRIVE_ABSENT       -1   /* hardware ausente / formato nao-FAT32 */
#define DRIVE_BUSY         -2   /* unidade ocupada por outro processo */

/* Unidades logicas */
#define DEV_SATA            0   /* C: */
#define DEV_USB1            1   /* D: */
#define DEV_USB2            2   /* E: */

/* Atributos FAT32 */
#define ATTR_READONLY    0x01
#define ATTR_HIDDEN      0x02
#define ATTR_SYSTEM      0x04
#define ATTR_VOLUME      0x08
#define ATTR_DIR         0x10
#define ATTR_ARCHIVE     0x20

/* ============================================================================
   [4] TABELA DE SYSCALLS — sincronizada com drivers/syscall.h
   
   Os marcados RESERVADO nao tem handler: devolvem sempre -1.
============================================================================ */

/* ---- [A] I/O generico, console e serial ---------------------- 0 .. 9 ---- */
#define SYS_OPEN                    0
#define SYS_READ                    1
#define SYS_WRITE                   2
#define SYS_CLOSE                   3   /* RESERVADO */
#define SYS_CLEAR                   4
#define SYS_MEM_INFO                5
#define SYS_SERIAL_WRITE            6
#define SYS_SERIAL_READ             7
#define SYS_SERIAL_OPEN             8
#define SYS_SERIAL_CLOSE            9

/* ---- [B] Filesystem FAT32 ------------- 10..18, 24, 27..33 -------------- */
#define SYS_FATLS                   10
#define SYS_FATCAT                  11
#define SYS_FATRM                   12
#define SYS_FATCP                   13  /* detecta cross-volume pelos prefixos */
#define SYS_FATRENAME               14  /* letras diferentes => move entre unidades */
#define SYS_FATAPPEND               15
#define SYS_MKDIR                   16
#define SYS_CHDIR                   17
#define SYS_XCOPY                   18  /* RESERVADO */
#define SYS_FATSTAT                 24
#define SYS_FATREADDIR              27
#define SYS_SET_DRIVE               28
#define SYS_FATWRITE                29
#define SYS_FATREAD                 30
#define SYS_FATREADAT               31
#define SYS_FATWRITEAT              32
#define SYS_FATMKDIR                33

/* ---- [C] Processos --------------------------- 19..23, 25 -------------- */
#define SYS_EXEC                    19
#define SYS_EXIT                    20
#define SYS_KILL                    21
#define SYS_PS                      22
#define SYS_GETPID                  23
#define SYS_GET_PS_DATA             25

/* ---- [D] Tempo, parametros e brk ------------- 34, 40, 42..47 ----------- */
#define SYS_RTC                     34
#define SYS_GET_PARAM               40
#define SYS_SLEEP                   42
#define SYS_GET_TICKS               43
#define SYS_SBRK                    45
#define SYS_AUDIO_SUBMIT            47  /* RESERVADO */

/* ---- [E] Rede e monitoramento de memoria ----- 50..56 ------------------ */
#define SYS_NET_SEND                50
#define SYS_NET_RECV                51
#define SYS_NET_GET_MAC             52
#define SYS_DUMP                    53  /* RESERVADO */
#define SYS_GET_TOTAL_MEMORY        54
#define SYS_GET_FREE_MEMORY         55
#define SYS_GET_USED_MEMORY         56

/* ---- [F] Video e input ----------------------- 60..63 ------------------ */
#define SYS_GET_MOUSE               60
#define SYS_GET_KEY                 61
#define SYS_VIDEO_FLIP              62
#define SYS_GET_LFB_CRITICAL_DATA   63

/* ---- [G] Hardware / USB / PCI ---------------- 64..68 ------------------ */
#define SYS_TESTUSB                 64  /* LEGADO — usar SYS_EHCI */
#define SYS_EHCI                    65  /* bringup completo + mount, verboso */
#define SYS_TESTSTORAGE             66  /* LEGADO — usar SYS_EHCI */
#define SYS_GET_PCI_DEVICE          67
#define SYS_LSPCI_TERMINAL          68

/* ---- [H] Debug ------------------------------- 69, 80 ------------------ */
#define SYS_READ_KERNEL_LOG         69
#define SYS_DEBUG                   80

/* ---- [I] Audio AC97 -------------------------- 70..71 ------------------ */
#define SYS_AUDIO_PLAY              70
#define SYS_AUDIO_STOP              71

/* ---- [L] Timing e teclado -------------------- 83..85 ------------------ */
#define SYS_TIMER_STATS             83
#define SYS_TIMER_RESET             84
#define SYS_KEY_STATE               85

/* ---- [M] Arbitragem de unidade --------------- 90..91 ------------------ */
#define SYS_FS_BIND                 90
#define SYS_FS_RELEASE              91

/* ---- [N] Bringup do barramento USB ----------- 92..94 ------------------ */
#define SYS_EHCI_BUS_READY          92
#define SYS_EHCI_BUS_RETRY          93
#define SYS_EHCI_BUS_ADDR           94

/* ---- [O] Copia/move entre unidades explicito - 95..96 ------------------ */
#define SYS_FAT_COPY_X              95
#define SYS_FAT_MOVE_X              96

/* ============================================================================
   [P] DIAGNOSTICO DO DYNAMIC STACK GROWTH                        97
   
   Chamada dedicada, separada do SYS_GET_PARAM para nao alterar os
   significados dos ids legados (1=100, 2=1024, 3=768).
   
   arg1 = ponteiro para sys_stack_info_t (24 bytes) no Ring 3
   Devolve 0 em sucesso, -1 em erro.
============================================================================ */
#define SYS_STACK_INFO              97
#define SYS_DISK_INFO               98

/* ---- [J] Audio Intel HDA --------------------- 100..103 ---------------- */
#define SYS_AUDIO_OPEN              100
#define SYS_AUDIO_WRITE             101
#define SYS_AUDIO_CLOSE             102
#define SYS_AUDIO_SET_VOLUME        103

/* ============================================================================
   [5] MASCARA DE TECLAS (SYS_KEY_STATE)
   
   Espelho dos defines de drivers/keyboard.h.
============================================================================ */

#define KB_UP       (1ULL << 0)
#define KB_DOWN     (1ULL << 1)
#define KB_LEFT     (1ULL << 2)
#define KB_RIGHT    (1ULL << 3)
#define KB_SPACE    (1ULL << 4)
#define KB_ENTER    (1ULL << 5)
#define KB_SHIFT    (1ULL << 6)
#define KB_CTRL     (1ULL << 7)
#define KB_ALT      (1ULL << 8)
#define KB_ESC      (1ULL << 9)
#define KB_F        (1ULL << 10)
#define KB_J        (1ULL << 11)
#define KB_Q        (1ULL << 12)
#define KB_E        (1ULL << 13)
#define KB_R        (1ULL << 14)
#define KB_Z        (1ULL << 15)
#define KB_X        (1ULL << 16)
#define KB_C        (1ULL << 17)
#define KB_V        (1ULL << 18)
#define KB_G        (1ULL << 19)
#define KB_T        (1ULL << 20)
#define KB_Y        (1ULL << 21)
#define KB_U        (1ULL << 22)
#define KB_I        (1ULL << 23)
#define KB_O        (1ULL << 24)
#define KB_P        (1ULL << 25)
#define KB_H        (1ULL << 26)
#define KB_K        (1ULL << 27)
#define KB_L        (1ULL << 28)
#define KB_B        (1ULL << 29)
#define KB_N        (1ULL << 30)
#define KB_M        (1ULL << 31)
#define KB_TAB      (1ULL << 32)

/* ============================================================================
   [6] MOTOR DE CHAMADA (int 0x80)
   
   Implementado em syscall.asm. Todos os wrappers abaixo passam por aqui.
============================================================================ */

extern uint64_t _do_syscall(uint64_t num,
                            uint64_t a1, uint64_t a2, uint64_t a3,
                            uint64_t a4, uint64_t a5);

/* Macros com cast uniforme. Usar SEMPRE estas, nunca _do_syscall directo
   com casts manuais — era fonte de inconsistencia nos wrappers antigos. */
#define SC0(n)             _do_syscall((uint64_t)(n), 0, 0, 0, 0, 0)
#define SC1(n,a)           _do_syscall((uint64_t)(n), (uint64_t)(uintptr_t)(a), 0, 0, 0, 0)
#define SC2(n,a,b)         _do_syscall((uint64_t)(n), (uint64_t)(uintptr_t)(a), \
                                       (uint64_t)(uintptr_t)(b), 0, 0, 0)
#define SC3(n,a,b,c)       _do_syscall((uint64_t)(n), (uint64_t)(uintptr_t)(a), \
                                       (uint64_t)(uintptr_t)(b), \
                                       (uint64_t)(uintptr_t)(c), 0, 0)
#define SC4(n,a,b,c,d)     _do_syscall((uint64_t)(n), (uint64_t)(uintptr_t)(a), \
                                       (uint64_t)(uintptr_t)(b), \
                                       (uint64_t)(uintptr_t)(c), \
                                       (uint64_t)(uintptr_t)(d), 0)
#define SC5(n,a,b,c,d,e)   _do_syscall((uint64_t)(n), (uint64_t)(uintptr_t)(a), \
                                       (uint64_t)(uintptr_t)(b), \
                                       (uint64_t)(uintptr_t)(c), \
                                       (uint64_t)(uintptr_t)(d), \
                                       (uint64_t)(uintptr_t)(e))

/* Aliases dos nomes antigos, para codigo que ja os use */
#define _syscall(n,a,b,c)        SC3(n,a,b,c)
#define _syscall5(n,a,b,c,d,e)   SC5(n,a,b,c,d,e)

/* ============================================================================
   [7] SISTEMA, I/O E PROCESSOS
============================================================================ */

static inline int  sys_open(char* path)                  { return (int)SC1(SYS_OPEN, path); }
static inline int  sys_read(int fd, void* buf, uint32_t n) { return (int)SC3(SYS_READ, fd, buf, n); }
static inline int  sys_write(int fd, const void* buf, uint32_t n) { return (int)SC3(SYS_WRITE, fd, buf, n); }
static inline int  sys_close(int fd)                     { return (int)SC1(SYS_CLOSE, fd); }
static inline void sys_clear(void)                       { SC0(SYS_CLEAR); }

static inline int  putchar(int c) { char ch = (char)c; sys_write(1, &ch, 1); return c; }
static inline char getchar(void)  { char c = 0; while (sys_read(0, &c, 1) == 0); return c; }

/**
 * @brief Carrega e executa um ELF. Assincrono: devolve 0 se aceitou.
 *
 * Aceita caminho com prefixo ("D:/app.elf"). O kernel reserva a unidade
 * do prefixo para o carregamento, evitando que outro processo troque de
 * disco a meio da leitura.
 *
 * @return 0 aceito, -1 argumento invalido, -2 exec ja em andamento,
 *         -3 unidade ocupada/indisponivel.
 */
static inline int sys_exec(const char* elf_path) {
    if (!elf_path) return -1;
    return (int)SC1(SYS_EXEC, elf_path);
}

static inline void sys_exit(void) { SC0(SYS_EXIT); while (1); }
static inline int  sys_kill(uint64_t pid) { return (int)SC1(SYS_KILL, pid); }
static inline uint64_t sys_get_pid(void)  { return SC0(SYS_GETPID); }

static inline int sys_get_ps_data(TProcessInfo* buffer, int max_count) {
    return (int)SC2(SYS_GET_PS_DATA, buffer, max_count);
}

/**
 * @brief Ajusta o break do heap do processo. Base: 0x0000700000000000.
 * @return Break anterior, ou (void*)-1 em falha.
 */
static inline __attribute__((always_inline)) void* sys_sbrk(intptr_t increment) {
    return (void*)SC1(SYS_SBRK, increment);
}

static inline uint64_t sys_get_param(uint64_t id) { return SC1(SYS_GET_PARAM, id); }
static inline int sys_get_rtc(rtc_time_t* t)      { return (int)SC1(SYS_RTC, t); }

/* ============================================================================
   [8] TEMPO E DIAGNOSTICO DE TIMING
============================================================================ */

static inline void     sys_sleep(uint32_t ms)      { SC1(SYS_SLEEP, ms); }
static inline uint64_t get_system_ticks(void)      { return SC0(SYS_GET_TICKS); }

/**
 * @brief Snapshot das metricas do PIT/TSC.
 * @return 0 sucesso, negativo em erro.
 */
static inline int sys_timer_stats(sys_timer_stats_t* out) {
    return (int)SC1(SYS_TIMER_STATS, out);
}

/**
 * @brief Zera min/max/soma/anomalias. Nao zera system_ticks nem a
 *        estimativa de frequencia.
 */
static inline int sys_timer_reset(void) { return (int)SC0(SYS_TIMER_RESET); }

/* ============================================================================
   [9] MEMORIA FISICA
============================================================================ */

static inline uint64_t sys_get_total_memory(void) { return SC0(SYS_GET_TOTAL_MEMORY); }
static inline uint64_t sys_get_free_memory(void)  { return SC0(SYS_GET_FREE_MEMORY); }
static inline uint64_t sys_get_used_memory(void)  { return SC0(SYS_GET_USED_MEMORY); }

/* ============================================================================
   [10] VIDEO E INPUT
============================================================================ */

static inline int  get_video_info(vesa_info_t* info) { return (int)SC1(SYS_GET_LFB_CRITICAL_DATA, info); }
static inline void get_mouse(mouse_t* data)          { SC1(SYS_GET_MOUSE, data); }
static inline char get_key(void)                     { return (char)SC0(SYS_GET_KEY); }
static inline uint64_t sys_key_state(void)           { return SC0(SYS_KEY_STATE); }

/**
 * @brief Envia o backbuffer para a tela.
 * @param backbuffer NULL = apenas flush do buffer do kernel.
 *        Nao-NULL = copia deste endereco primeiro (compatibilidade).
 */
static inline void video_flip(void* backbuffer) { SC1(SYS_VIDEO_FLIP, backbuffer); }

/* ============================================================================
   [11] SERIAL
============================================================================ */

/**
 * @brief Abre uma porta serie. Exclusiva: segundo processo recebe -2.
 * @param port_num 1=COM1(0x3F8) 2=COM2(0x2F8) 3=COM3 4=COM4
 * @return ID da porta (0..3), -1 falha, -2 ja em uso.
 */
static inline int sys_serial_open(int port_num, uint32_t baud) {
    return (int)SC2(SYS_SERIAL_OPEN, port_num, baud);
}
static inline int sys_serial_write(int port_id, char* data, uint32_t size) {
    return (int)SC3(SYS_SERIAL_WRITE, port_id, data, size);
}
static inline int sys_serial_read(int port_id, uint8_t* buffer, uint32_t count) {
    return (int)SC3(SYS_SERIAL_READ, port_id, buffer, count);
}
static inline int sys_serial_close(int port_id) {
    return (int)SC1(SYS_SERIAL_CLOSE, port_id);
}

/* ============================================================================
   [12] FILESYSTEM FAT32
   
   ---------------------------------------------------------------------------
   IMPORTANTE: passar caminhos COM o prefixo de unidade.
   
     sys_fat_read("D:/arq.txt", buf, n)   -> le do USB
     sys_fat_copy("C:/a", "D:/a")         -> copia entre unidades
     sys_fat_read("arq.txt", buf, n)      -> unidade do contexto actual
   
   NAO remover a letra antes de chamar. O kernel precisa dela para saber
   em que unidade operar. Se remover, opera na unidade do contexto.
   ---------------------------------------------------------------------------
============================================================================ */

/* ---- navegacao e listagem ---------------------------------------------- */

/**
 * @brief Lista o directorio actual no terminal texto do kernel.
 *        Para listagem programada usar sys_fat_readdir.
 */
static inline int sys_fat_ls(void) { return (int)SC0(SYS_FATLS); }

/**
 * @brief Muda o directorio (e a unidade, se houver prefixo).
 *
 * Ao contrario das outras, esta NAO restaura o contexto: mudar e o
 * objectivo. Aceita "..", "/", ".", "D:/pasta".
 *
 * @return 0 ok, -1 nao encontrado, -2 nao eh diretorio, -3 erro de disco.
 */
static inline int sys_fat_chdir(const char* target_dir) {
    return (int)SC1(SYS_CHDIR, target_dir);
}

/**
 * @brief Metadados da entrada N-esima do directorio actual.
 *
 * O indice conta apenas entradas validas (ignora apagadas, LFN e
 * volume label), com o mesmo filtro da listagem.
 *
 * @param buf  Saida do nome. Precisa de >= 13 bytes.
 * @return 1 encontrou, 0 fim do directorio, -1 erro.
 */
static inline int sys_fat_readdir(int idx, char* buf, file_info_t* info) {
    return (int)SC3(SYS_FATREADDIR, idx, buf, info);
}

static inline int sys_fat_stat(const char* filename, file_info_t* info) {
    return (int)SC2(SYS_FATSTAT, filename, info);
}

/* ---- leitura ----------------------------------------------------------- */

/**
 * @brief Le arquivo completo (offset 0), em chunks de 32 KB.
 * @return Bytes lidos (>= 0) ou -1. Arquivo vazio devolve 0.
 */
static inline int sys_fat_read(const char* filename, void* buffer, uint32_t size) {
    return (int)SC3(SYS_FATREAD, filename, buffer, size);
}

/**
 * @brief Le porcao a partir de offset. arg4 vai em R10.
 * @return FS_SUCCESS (0) ou FS_ERROR_READ / FS_NOT_FOUND.
 *         NOTA: convencao diferente de sys_fat_read!
 */
static inline int sys_fat_read_at(const char* name, void* buf,
                                  uint32_t size, uint32_t off) {
    return (int)SC4(SYS_FATREADAT, name, buf, size, off);
}

/**
 * @brief Le e imprime arquivo texto no console VESA do kernel.
 */
static inline int sys_fat_cat(const char* filename) {
    return (int)SC1(SYS_FATCAT, filename);
}

/* ---- escrita ----------------------------------------------------------- */

/**
 * @brief Grava/cria arquivo. Sobrescreve se existir. size==0 cria vazio.
 * @return FS_SUCCESS, FS_NOT_FOUND, FS_DISK_FULL, FS_ERROR_WRITE.
 */
static inline int sys_fat_write(const char* path, void* buffer, uint32_t size) {
    return (int)SC3(SYS_FATWRITE, path, buffer, size);
}

/**
 * @brief Grava em offset especifico, expandindo a cadeia se preciso.
 *        O arquivo deve ja existir.
 */
static inline int sys_fat_write_at(const char* name, const void* buf,
                                   uint32_t size, uint32_t off) {
    return (int)SC4(SYS_FATWRITEAT, name, buf, size, off);
}

static inline int sys_fat_append(const char* filename, const char* data, uint32_t size) {
    return (int)SC3(SYS_FATAPPEND, filename, data, size);
}

static inline int sys_fat_rm(const char* target) {
    return (int)SC1(SYS_FATRM, target);
}

/* ---- copia e renomeio -------------------------------------------------- */

/**
 * @brief Copia arquivo. SUPORTA unidades diferentes pelos prefixos.
 *
 *     sys_fat_copy("C:/orig.txt", "D:/dest.txt")   -> C: para D:
 *     sys_fat_copy("a.txt", "b.txt")               -> mesma unidade
 *
 * O kernel compara as unidades ANTES de remover os prefixos e escolhe
 * o caminho interno adequado (local ou cross-volume).
 *
 * @return FS_SUCCESS (0), FS_NOT_FOUND, ou XC_ERR_* (ver seccao [3]).
 */
static inline int sys_fat_copy(const char* source, const char* dest) {
    return (int)SC2(SYS_FATCP, source, dest);
}

/**
 * @brief Renomeia. Se as letras forem diferentes, MOVE entre unidades.
 *
 *     sys_fat_rename("D:/a.txt", "D:/b.txt")   -> renomeia em D:
 *     sys_fat_rename("C:/a.txt", "D:/a.txt")   -> move de C: para D:
 *
 * @return 0 ok. Mesma unidade: -1 nao encontrado, -2 destino existe,
 *         -3/-4 erro de I/O. Entre unidades: XC_ERR_*.
 */
static inline int sys_fat_rename(const char* old_name, const char* new_name) {
    return (int)SC2(SYS_FATRENAME, old_name, new_name);
}

/* ---- directorios ------------------------------------------------------- */

static inline int sys_fat_mkdir(const char* dirname) {
    return (int)SC1(SYS_MKDIR, dirname);
}
/* Alias historico: mesmo handler, numero diferente */
static inline int sys_fat_mkdir_ex(const char* name) {
    return (int)SC1(SYS_FATMKDIR, name);
}

/* ---- variantes explicitas por dev_id ----------------------------------- */

/**
 * @brief Copia entre unidades com dev_id explicitos e caminhos SEM letra.
 *
 * O sys_fat_copy normal ja detecta unidades diferentes pelos prefixos,
 * portanto esta so e util quando o caller ja tem os dev_id separados
 * (ex: painel duplo com duas unidades seleccionadas).
 *
 * @param ds Unidade origem (0=C:, 1=D:, 2=E:)
 * @param s  Caminho na origem, SEM prefixo de letra
 * @param dd Unidade destino
 * @param d  Caminho no destino, SEM prefixo
 * @return FS_SUCCESS ou XC_ERR_*.
 */
static inline int sys_fat_copy_x(uint8_t ds, const char* s,
                                 uint8_t dd, const char* d) {
    return (int)SC4(SYS_FAT_COPY_X, ds, s, dd, d);
}

/**
 * @brief Move entre unidades: copia e apaga a origem.
 * @return FS_SUCCESS, XC_ERR_DELETE se a copia passou mas o delete falhou.
 */
static inline int sys_fat_move_x(uint8_t ds, const char* s,
                                 uint8_t dd, const char* d) {
    return (int)SC4(SYS_FAT_MOVE_X, ds, s, dd, d);
}

/* ============================================================================
   [13] ARBITRAGEM DE UNIDADE
   
   A reserva e POR UNIDADE. Processos em C: e D: coexistem; o conflito
   so ocorre na MESMA unidade, para operacoes compostas que precisam de
   estabilidade entre varias chamadas.
   
   Padrao de uso numa operacao composta:
       if (!sys_fs_bind(dev)) return;   // reserva + activa a unidade
       ... varias chamadas de arquivo ...
       sys_fs_release();                // liberta, mantem o contexto
============================================================================ */

/**
 * @brief Reserva a unidade e escreve o contexto no processo.
 *
 * Faz auto-mount se a unidade ainda nao estiver pronta (incluindo o
 * bringup do EHCI para USB).
 *
 * @return 1 conseguiu, 0 unidade indisponivel ou ocupada.
 */
static inline int sys_fs_bind(uint8_t dev_id) {
    return (int)SC1(SYS_FS_BIND, dev_id);
}

/**
 * @brief Liberta a reserva. O processo continua na sua unidade e
 *        directorio — apenas liberta a exclusividade.
 */
static inline void sys_fs_release(void) { SC0(SYS_FS_RELEASE); }

/**
 * @brief Muda a unidade activa do processo.
 * @return 1 ok, -1 hardware ausente/nao-FAT32, -2 unidade ocupada.
 */
static inline int sys_set_drive(uint8_t dev_id) {
    return (int)SC1(SYS_SET_DRIVE, dev_id);
}

/* ============================================================================
   [14] HARDWARE / USB / PCI
============================================================================ */

/**
 * @brief Bringup fisico do barramento EHCI. Idempotente e blindado.
 *
 * Corre em contexto de kernel (cli + CR3 do kernel), separado do mount
 * por unidade. Pode ser chamado no boot ou pelo app.
 *
 * @return 1 barramento operacional, 0 ausente ou falhou.
 */
static inline int sys_ehci_bus_ready(void) { return (int)SC0(SYS_EHCI_BUS_READY); }

/**
 * @brief Permite nova tentativa de bringup apos falha.
 *        Usar quando o pendrive foi inserido DEPOIS do boot.
 */
static inline void sys_ehci_bus_retry(void) { SC0(SYS_EHCI_BUS_RETRY); }

/**
 * @brief Endereco USB atribuido na enumeracao. 0 = nao enumerado.
 */
static inline int sys_ehci_bus_addr(void) { return (int)SC0(SYS_EHCI_BUS_ADDR); }

/**
 * @brief Bringup completo do subsistema USB + registro de discos + mount.
 *
 * Verboso: imprime no terminal texto do kernel. Para uso normal preferir
 * sys_set_drive / sys_fs_bind, que fazem o bringup automaticamente.
 *
 * @return 1 completou, 0 abortou por hardware ausente.
 */
static inline int sys_ehci_init(void) { return (int)SC0(SYS_EHCI); }

/**
 * @brief Obtem dados de um dispositivo PCI por indice.
 * @param user_dev_ptr Ponteiro para estrutura pci_device_t (12 bytes packed):
 *        uint8 bus, slot, func; uint16 vendor_id, device_id;
 *        uint8 class_id, subclass_id, prog_if, encontrado;
 * @return 0 ok, -1 indice invalido.
 */
static inline int sys_get_pci_device(int index, uintptr_t user_dev_ptr) {
    return (int)SC2(SYS_GET_PCI_DEVICE, index, user_dev_ptr);
}

/**
 * @brief Re-varre o barramento PCI. modo deve ser 0.
 */
static inline int sys_lspci_rescan(void) { return (int)SC1(SYS_LSPCI_TERMINAL, 0); }

/* ============================================================================
   [15] REDE
============================================================================ */

static inline int sys_net_send(const void* buf, uint16_t len) {
    return (int)SC2(SYS_NET_SEND, buf, len);
}

/**
 * @brief Recebe pacote. Passar variavel inicializada para o tamanho.
 *     uint8_t buffer[2048]; uint16_t len = 0;
 *     int res = sys_net_recv(buffer, &len);
 */
static inline int sys_net_recv(void* buf, uint16_t* len) {
    return (int)SC2(SYS_NET_RECV, buf, len);
}

static inline int sys_net_get_mac(uint8_t* out_mac) {
    return (int)SC1(SYS_NET_GET_MAC, out_mac);
}

/* ============================================================================
   [16] AUDIO AC97 (buffer unico, bloqueante)
============================================================================ */

/**
 * @brief Toca buffer PCM. O AC97 base nao faz auto-loop: o Ring 3 reenvia.
 * @return 0 ok, -3 falha.
 */
static inline __attribute__((always_inline))
int sys_audio_play(void* buffer, uint32_t size, bool loop) {
    return (int)SC3(SYS_AUDIO_PLAY, buffer, size, loop);
}

static inline __attribute__((always_inline))
int sys_audio_stop(void) { return (int)SC0(SYS_AUDIO_STOP); }

/* ============================================================================
   [17] AUDIO INTEL HDA (streaming continuo)
============================================================================ */

/**
 * @brief Abre stream de audio para o processo actual.
 * @return ID do stream (0..3) ou -1.
 */
static inline int sys_audio_open(void) { return (int)SC0(SYS_AUDIO_OPEN); }

/**
 * @brief Escreve PCM no stream. Formato: 48 kHz, 16-bit, stereo.
 * @param size Multiplo de 4 (2 canais x 2 bytes).
 * @return Bytes enfileirados ou -1.
 */
static inline int sys_audio_write(int stream_id, void* buffer, uint32_t size) {
    return (int)SC3(SYS_AUDIO_WRITE, stream_id, buffer, size);
}

static inline int sys_audio_close(int stream_id) {
    return (int)SC1(SYS_AUDIO_CLOSE, stream_id);
}

static inline int sys_audio_set_volume(uint8_t percent, bool mute) {
    return (int)SC2(SYS_AUDIO_SET_VOLUME, percent, mute);
}

/* ============================================================================
   [18] DEBUG
============================================================================ */

/**
 * @brief Le mensagens novas do log do kernel.
 * @return Caracteres lidos (0 se nao houver novos).
 */
static inline int sys_read_kernel_log(char* buffer, int max_count) {
    return (int)SC2(SYS_READ_KERNEL_LOG, buffer, max_count);
}

/**
 * @brief Envia mensagem para o debug do kernel (serial + VGA).
 */
static inline int sys_debug(const char* msg) { return (int)SC1(SYS_DEBUG, msg); }

/**
 * @brief Estado da pilha dinamica do processo (DSG).
 *
 * Chamada dedicada, separada do sys_get_param para nao colidir com
 * os ids legados.
 *
 * @param out Estrutura de 32 bytes a preencher.
 * @return 0 sucesso, -1 erro (ponteiro invalido ou sem processo).
 */
static inline int sys_stack_info(sys_stack_info_t* out) {
    return (int)SC1(SYS_STACK_INFO, out);
}

static inline int sys_disk_info(uint8_t dev, disk_info_t* out) {
    return (int)SC2(SYS_DISK_INFO, dev, out);
}

/* ============================================================================
   [19] ALOCACAO DE MEMORIA
   
   Implementadas no runtime do SDK (malloc.c), sobre sys_sbrk.
============================================================================ */

#ifndef MALLOC_FUNCS
#define MALLOC_FUNCS
void* malloc(size_t size);
void* calloc(size_t nmemb, size_t size);
void* realloc(void* ptr, size_t size);
void  free(void* ptr);
#endif

#endif /* LIBLIB_H */
