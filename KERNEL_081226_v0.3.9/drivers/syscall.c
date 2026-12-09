/**
 * ============================================================================
 * SYSTEM CALL DISPATCHER - v5.0 (CONTEXTO DE FS POR PROCESSO)
 * ============================================================================
 *
 * ---------------------------------------------------------------------------
 * MUDANCAS v5.0 — adaptacao ao novo sistema de arquivos
 * ---------------------------------------------------------------------------
 * O FAT32 passou a ter contexto POR PROCESSO (proc->fs) e lock POR VOLUME.
 * As globais disk_bpb / current_dir_cluster / fat32_current_dev_id sao agora
 * apenas um espelho de compatibilidade. Este dispatcher deixou de as usar
 * nos caminhos de I/O:
 *
 *   1. chdir_resolve usa fat32_op_ctx_t + variantes _ctx da logica, e
 *      escreve o resultado via fat32_set_cwd(). Dois processos passam a
 *      ter directorios independentes.
 *
 *   2. fs_bind_path() resolve o prefixo de unidade ("D:/arq"), reserva e
 *      troca o contexto, e devolve o caminho sem a letra. Os wrappers do
 *      liblib.h continuam a enviar caminhos com prefixo, como sempre.
 *
 *   3. SYS_FATCP compara as unidades dos dois prefixos ANTES de os remover.
 *      Se forem diferentes usa fat32_copy_file_x (cross-volume); se iguais
 *      usa fat32_copy_file. Sem API nova, sem wrapper novo.
 *
 *   4. SYS_FATLS e SYS_FATREADDIR usam fat32_get_cwd().
 *
 *   5. ehci_bringup: adicionado ehci_dma_alloc() (faltava — o async_list
 *      exige o bloco ja alocado) e verificacao dos retornos de deteccao
 *      e enumeracao.
 *
 * ---------------------------------------------------------------------------
 * MANTIDO da v4.1
 * ---------------------------------------------------------------------------
 * Mesma numeracao, mesmos nomes, mesmos agrupamentos por subsistema.
 * Validacao de ponteiros centralizada em user_ptr / user_buf.
 * ============================================================================
 */

#include "drivers/syscall.h"
#include "drivers/video.h"
#include "drivers/timer.h"
#include "drivers/proc.h"
#include "drivers/keyboard.h"
#include "drivers/io.h"
#include "drivers/rtc.h"

#include "fs/fat32.h"
#include "fs/fat32_file.h"
#include "fs/fat32_logic.h"
#include "fs/fat32_xcopy.h"
#include "fs/fat32_dir.h"

#include "mem/heap.h"
#include "mem/vmm.h"
#include "mem/pmm.h"

#include "util/string.h"
#include "util/sysutils.h"
#include "include/elf.h"

#include "drivers/hw/disk.h"
#include "drivers/hw/serial.h"
#include "drivers/hw/pic.h"
#include "drivers/shell/shell_commands.h"

#include "drivers/pd/ehci_pci.h"
#include "drivers/pd/ehci_core.h"
#include "drivers/pd/storage.h"
#include "drivers/pd/ehci_storage.h"

#include "drivers/pci/barramento_pci.h"

#include "drivers/audio/ac97.h"
#include "drivers/audio/audio_server.h"
#include "drivers/audio/hda_volume.h"

#include "drivers/net/net_driver_e1000.h"
#include "drivers/net/net_pci.h"

/* ============================================================================
   [1] CONSTANTES E EXTERNS
============================================================================ */

#define MSR_EFER    0xC0000080
#define MSR_STAR    0xC0000081
#define MSR_LSTAR   0xC0000082

/* Limite superior do espaco de endereco de usuario. */
#define USER_SPACE_MAX  0x00007FFFFFFFFFFF00ULL

/* Chunk de leitura FAT32 — folga para o controlador AHCI */
#define FAT_CHUNK_SIZE  32768

extern void syscall_handler_64(void);

/* video */
extern uint8_t* lfb_ptr;
extern uint8_t* ram_buffer;
extern uint32_t screen_width;
extern uint32_t screen_height;
extern uint32_t screen_bpp;
extern int      screen_pitch;
extern int      bpp_bytes;
extern int      refresh_screen;

/* input */
extern volatile int      mouse_x;
extern volatile int      mouse_y;
extern volatile uint32_t mouse_buttons;

/* processos */
extern process_t* foreground_process;

/* task_d — exec assincrono */
extern volatile int g_exec_pending_flag;
extern char         g_pending_elf_path[128];
extern uint64_t     g_last_exec_pid;

/* serial */
extern SerialPort com1_port;
bool serial_available(SerialPort* port);
bool serial_read(SerialPort* port, char* data);
void serial_write(SerialPort* port, char data);

/* storage */
extern int ahci_hal_ler(uint32_t lba, uint32_t count, void* buffer);
extern void set_current_disk_target(int disk_id);

/* audio */
extern audio_server_t* g_audio_server;

/* debug */
extern uint32_t kdebug_read_bytes(char* dest_buf, uint32_t max_bytes);

void terminal_print_hex8(uint8_t num);
void terminal_print_hex16(uint16_t num);

volatile uint64_t pai_solicitante_pid = 0;
volatile uint64_t g_exec_reserva_pid = 0;

/* ============================================================================
   [2] VALIDACAO DE PONTEIROS DE USUARIO
============================================================================ */

static inline bool user_ptr(const void* p) {
    if (!p) return false;
    return ((uint64_t)p < USER_SPACE_MAX);
}

static inline bool user_buf(const void* p, uint64_t len) {
    if (!p || len == 0) return false;
    uint64_t a = (uint64_t)p;
    if (a >= USER_SPACE_MAX) return false;
    if (a + len < a) return false;              /* overflow */
    if ((a + len) > USER_SPACE_MAX) return false;
    return true;
}

static inline bool is_user_pointer(const void* ptr, uint64_t len) {
    return user_buf(ptr, len);
}

/* ============================================================================
   [3] HELPERS DE CAMINHO E CONTEXTO DE UNIDADE
   
   O novo FAT32 tem contexto por processo. Estes helpers traduzem o
   prefixo de unidade que os apps enviam ("C:/", "D:/", "0:/") numa
   reserva + troca de contexto, e devolvem o caminho sem a letra.
============================================================================ */

/* Converte a letra de unidade em dev_id. -1 se invalida. */
static inline int drive_char_to_dev(char c) {
    if (c == 'c' || c == 'C' || c == '0') return 0;
    if (c == 'd' || c == 'D' || c == '1') return 1;
    if (c == 'e' || c == 'E' || c == '2') return 2;
    return -1;
}

/* Devolve o dev_id do prefixo, ou -1 se o caminho nao tiver prefixo. */
static inline int path_get_dev(const char* p) {
    if (!p) return -1;
    if (p[0] && p[1] == ':') return drive_char_to_dev(p[0]);
    return -1;
}

/* Remove prefixo de drive e barras iniciais. Nao altera o original. */
static const char* strip_drive(const char* path) {
    if (!path) return NULL;
    if (path[0] && path[1] == ':') path += 2;
    while (*path == '/' || *path == '\\') path++;
    return path;
}

/* Estado para desfazer um bind temporario no fim da operacao. */
typedef struct {
    int      mudou;
    uint8_t  dev_antigo;
    uint32_t dir_antigo;
    int      tinha_ctx;
} fs_scope_t;

/**
 * @brief Reserva e activa a unidade do prefixo do caminho.
 *
 * Se o caminho nao tiver prefixo, nao faz nada — usa o contexto actual.
 * Se tiver e for diferente do actual, faz bind (que escreve proc->fs)
 * e guarda o estado anterior para fs_scope_end() restaurar.
 *
 * @param path    Caminho tal como veio do usuario.
 * @param out_rel Saida: caminho sem prefixo nem barras iniciais.
 * @param scope   Saida: estado para restaurar. Zeros se nada mudou.
 * @return 1 ok, 0 falha (unidade invalida, ausente ou ocupada).
 */
static int fs_scope_begin(const char* path, const char** out_rel, fs_scope_t* scope) {
    scope->mudou = 0;
    scope->tinha_ctx = 0;
    scope->dev_antigo = 0;
    scope->dir_antigo = 2;

    *out_rel = strip_drive(path);

    int dev = path_get_dev(path);
    if (dev < 0) return 1;                 /* sem prefixo: contexto actual */
    if (dev >= FAT32_MAX_DEV) return 0;

    fat32_op_ctx_t ctx;
    if (fat32_get_op_ctx(&ctx)) {
        scope->tinha_ctx  = 1;
        scope->dev_antigo = ctx.dev_id;
        scope->dir_antigo = ctx.dir_cluster;
        if (ctx.dev_id == (uint8_t)dev) return 1;   /* ja esta na unidade */
    }

    if (!fat32_bind_unidade((uint8_t)dev)) return 0;

    scope->mudou = 1;
    return 1;
}

/* Desfaz o bind temporario. Idempotente. */
static void fs_scope_end(fs_scope_t* scope) {
    if (!scope->mudou) return;

    if (scope->tinha_ctx) {
        fat32_bind_unidade(scope->dev_antigo);
        fat32_set_cwd(scope->dir_antigo);
    }
    fat32_release_unidade();
    scope->mudou = 0;
}

/* ============================================================================
   [4] ADAPTADORES DE STORAGE UNIFICADO
============================================================================ */

static int usb_read_adapter(uint32_t lba, uint32_t count, void* buffer) {
    return ehci_storage_read_sectors(1, lba, count, buffer);
}

static int usb_write_adapter(uint32_t lba, uint32_t count, const void* buffer) {
    return ehci_storage_write_sectors(1, lba, count, buffer);
}

/* ============================================================================
   [5] INICIALIZACAO DOS MSRs
============================================================================ */

void init_syscall_msrs(void) {
    uint32_t low, high;
    uint64_t handler_addr = (uint64_t)syscall_handler_64;

    low  = (uint32_t)handler_addr;
    high = (uint32_t)(handler_addr >> 32);
    __asm__ volatile ("wrmsr" : : "c"(MSR_LSTAR), "a"(low), "d"(high));

    uint32_t star_high = (0x10 << 16) | 0x08;
    __asm__ volatile ("wrmsr" : : "c"(MSR_STAR), "a"(0), "d"(star_high));

    __asm__ volatile ("rdmsr" : "=a"(low), "=d"(high) : "c"(MSR_EFER));
    low |= 1;
    __asm__ volatile ("wrmsr" : : "c"(MSR_EFER), "a"(low), "d"(high));
}

/* ============================================================================
   [6] HELPER: RESOLUCAO DE CAMINHO (SYS_CHDIR)
   
   [FIX v5.0] Reescrito sobre o contexto por processo:
     - captura fat32_op_ctx_t UMA VEZ (snapshot imutavel)
     - usa as variantes _ctx da logica, nunca as globais
     - escreve o resultado via fat32_set_cwd(), que actualiza proc->fs
   
   Antes escrevia em current_dir_cluster, partilhada por todos os
   processos: dois terminais nao podiam ter directorios diferentes.
   
   Retornos: 0 sucesso, -1 nao encontrado, -2 nao eh diretorio, -3 erro de disco
============================================================================ */

static uint64_t chdir_resolve(const char* path) {
    if (!path) return (uint64_t)(int64_t)-1;

    /* --- prefixo de unidade: activa essa unidade primeiro --- */
    const char* rel = NULL;
    fs_scope_t scope;
    if (!fs_scope_begin(path, &rel, &scope))
        return (uint64_t)(int64_t)-3;

    /* aliases da raiz */
    int vai_raiz = (rel[0] == '\0' ||
                    strcmp(rel, "/")   == 0 ||
                    strcmp(rel, "\\")  == 0 ||
                    strcmp(rel, ".")   == 0);

    fat32_op_ctx_t ctx;
    if (!fat32_get_op_ctx(&ctx)) {
        fs_scope_end(&scope);
        return (uint64_t)(int64_t)-3;
    }

    uint32_t root = ctx.bpb.root_cluster;
    if (root < 2) root = 2;

    if (vai_raiz) {
        /* "." mantem o cwd; os outros vao para a raiz */
        if (strcmp(rel, ".") != 0) fat32_set_cwd(root);
        fs_scope_end(&scope);
        return 0;
    }

    uint32_t cur = fat32_get_cwd() & FAT32_CLUSTER_MASK;
    if (cur < 2) cur = root;

    uint32_t spc    = ctx.bpb.sectors_per_cluster;
    uint32_t limite = fat32_max_cluster_ctx(&ctx);
    uint64_t resultado = 0;

    fat32_vol_lock(ctx.dev_id);

    const char* p = rel;
    while (*p) {
        /* extrai um componente */
        char comp[64];
        int i = 0;
        while (*p && *p != '/' && *p != '\\' && i < 63) comp[i++] = *p++;
        comp[i] = '\0';
        while (*p == '/' || *p == '\\') p++;

        if (comp[0] == '\0' || strcmp(comp, ".") == 0) continue;

        /* ".." le a entrada '..' do cluster actual */
        if (strcmp(comp, "..") == 0) {
            if (cur == root) continue;

            char dotdot[11];
            fat32_to_83_filename("..", dotdot);

            fat32_directory_entry_t dd;
            if (fat32_find_in_dir_ctx(&ctx, cur, dotdot, &dd, NULL, NULL) != 0) {
                resultado = (uint64_t)(int64_t)-3;
                break;
            }
            uint32_t par = (((uint32_t)dd.cluster_high << 16) |
                            dd.cluster_low) & FAT32_CLUSTER_MASK;
            cur = (par < 2) ? root : par;
            continue;
        }

        /* componente normal */
        char fat_name[11];
        fat32_to_83_filename(comp, fat_name);

        fat32_directory_entry_t de;
        if (fat32_find_in_dir_ctx(&ctx, cur, fat_name, &de, NULL, NULL) != 0) {
            resultado = (uint64_t)(int64_t)-1;
            break;
        }
        if (!(de.attributes & 0x10)) {
            resultado = (uint64_t)(int64_t)-2;
            break;
        }

        uint32_t found = (((uint32_t)de.cluster_high << 16) |
                          de.cluster_low) & FAT32_CLUSTER_MASK;
        cur = (found < 2) ? root : found;

        if (cur >= limite) {
            resultado = (uint64_t)(int64_t)-3;
            break;
        }
        (void)spc;
    }

    fat32_vol_unlock(ctx.dev_id);

    if (resultado == 0) fat32_set_cwd(cur);

    /* NOTA: nao faz fs_scope_end aqui. O chdir MUDA o contexto de
       proposito — desfazer anularia a navegacao. A reserva tomada pelo
       bind fica com o processo ate ao proximo release, como antes. */
    (void)scope;
    return resultado;
}

/* ============================================================================
   [7] HELPER: BRINGUP DO SUBSISTEMA USB (SYS_EHCI)
   
   [FIX v5.0] Ordem correcta e verificacao de retornos:
     PCI -> core -> dma_alloc -> detectar -> async_list -> enumerar
   
   Faltava ehci_dma_alloc(): o init_async_list exige g_bloco_virt != NULL
   e falhava sempre neste caminho. Os retornos de detectar_dispositivos e
   ler_identificacao eram ignorados.
============================================================================ */

static uint64_t ehci_bringup(void) {
    terminal_print("\n=== INICIANDO SUBSISTEMA USB E ARMAZENAMENTO ===\n");

    /* FASE 1 — controlador EHCI via PCI */
    terminal_print("USB: Inicializando controlador EHCI via PCI...\n");
    if (!ehci_pci_init()) {
        terminal_print("USB: [FALHA] Controlador EHCI nao respondeu.\n");
        return 0;
    }
    terminal_print("USB: [OK] Controlador EHCI inicializado!\n");

    /* FASE 2 — reset do core */
    if (!ehci_core_init()) {
        terminal_print("USB: [FALHA] Erro no Core Reset.\n");
        return 0;
    }

    /* [FIX] bloco DMA permanente — o async_list depende dele */
    if (!ehci_dma_alloc()) {
        terminal_print("USB: [FALHA] sem memoria DMA.\n");
        return 0;
    }

    /* [FIX] detectar ANTES de ligar o motor, e verificar o retorno */
    int porta = ehci_detectar_dispositivos();
    if (porta < 0) {
        terminal_print("USB: [AVISO] Nenhum pendrive detectado nas portas.\n");
        return 0;
    }

    if (!ehci_init_async_list()) {
        terminal_print("USB: [FALHA] Erro ao ativar o motor de DMA.\n");
        return 0;
    }

    /* [FIX] verificar a enumeracao antes de prosseguir */
    if (!ehci_ler_identificacao()) {
        terminal_print("USB: [FALHA] enumeracao nao completou.\n");
        return 0;
    }
    terminal_print("USB: [OK] Barramento, Portas e DMA operacionais!\n");

    /* FASE 3 — registro de discos e montagem */
    terminal_print("\n=== REGISTRANDO DISCOS E SISTEMAS DE ARQUIVOS ===\n");
    storage_init();

    storage_register_device(
        STORAGE_DEV_SATA, "SATA Hard Disk", 200000, 512,
        (storage_read_func_t)ahci_hal_ler, NULL
    );

    uint32_t usb_max_lba = 0;
    uint32_t usb_block_size = 512;
    uint8_t  usb_addr = ehci_bus_addr();
    if (usb_addr == 0) usb_addr = 1;

    if (!ehci_storage_init(usb_addr, &usb_max_lba, &usb_block_size)) {
        terminal_print("USB STORAGE: [FALHA] SCSI nao respondeu.\n");
        return 0;
    }

    storage_register_device(
        STORAGE_DEV_USB, "USB Flash Drive", usb_max_lba, usb_block_size,
        (storage_read_func_t)usb_read_adapter,
        (storage_write_func_t)usb_write_adapter
    );
    terminal_print("USB STORAGE: Registrado como Disco 1!\n");

    terminal_print("FAT32: Montando o volume do Pendrive...\n");
    if (fat32_mount(STORAGE_DEV_USB)) {
        terminal_print("\n[SUCESSO] FAT32 do Pendrive montado!\n");
    } else {
        terminal_print("\n[FALHA] MBR/VBR sem FAT32 valido.\n");
    }

    return 1;
}

/* ============================================================================
   [8] DISPATCHER PRINCIPAL
============================================================================ */

uint64_t syscall_handler(uint64_t syscall_num,
                         uint64_t arg1, uint64_t arg2, uint64_t arg3,
                         uint64_t arg4, uint64_t arg5) {

    switch (syscall_num) {

    /* ========================================================================
       [A] I/O GENERICO E CONSOLE
    ======================================================================== */

    case SYS_OPEN:
        if (!user_ptr((const void*)arg1)) return (uint64_t)(int64_t)-1;
        return (uint64_t)sys_open((char*)arg1);

    case SYS_READ:
        return (uint64_t)sys_read((int)arg1, (uint8_t*)arg2, (uint32_t)arg3);

    case SYS_WRITE: {
        int    fd    = (int)arg1;
        char*  buf   = (char*)arg2;
        size_t count = (size_t)arg3;
        if (!user_ptr(buf)) return 0;
        return sys_write(fd, (uint8_t*)buf, count);
    }

    case SYS_CLEAR:
        __asm__ volatile("cli");
        terminal_clear();
        refresh_screen = 1;
        __asm__ volatile("sti");
        return 0;

    case SYS_MEM_INFO:
        if (!arg1 || !arg2) return (uint64_t)(int64_t)-1;
        get_system_memory_info((size_t*)arg1, (size_t*)arg2);
        return 0;

    /* ---- SERIAL -------------------------------------------------------- */

    case SYS_SERIAL_OPEN: {
        int      port_num = (int)arg1;
        uint32_t baud     = (uint32_t)arg2;

        if (port_num < 1 || port_num > 4) return (uint64_t)(int64_t)-1;
        int idx = port_num - 1;

        if (system_serial_ports[idx].in_use) return (uint64_t)(int64_t)-2;

        uint16_t base_addr = 0;
        uint8_t  irq_num   = 0;
        switch (port_num) {
            case 1: base_addr = 0x3F8; irq_num = 4; break;
            case 2: base_addr = 0x2F8; irq_num = 3; break;
            case 3: base_addr = 0x3E8; irq_num = 4; break;
            case 4: base_addr = 0x2E8; irq_num = 3; break;
        }

        __asm__ volatile("cli");
        int init_status = driver_serial_init(&system_serial_ports[idx],
                                             base_addr, irq_num, baud);
        if (init_status == 0) {
            system_serial_ports[idx].in_use = true;
            pic_unmask(irq_num);
            __asm__ volatile("sti");
            return (uint64_t)idx;
        }
        __asm__ volatile("sti");
        return (uint64_t)(int64_t)-1;
    }

    case SYS_SERIAL_WRITE: {
        int    port_id = (int)arg1;
        char*  buf     = (char*)arg2;
        size_t count   = (size_t)arg3;

        if (port_id < 0 || port_id >= MAX_SERIAL_PORTS) return 0;
        if (!system_serial_ports[port_id].in_use) return 0;
        if (!user_ptr(buf)) return 0;

        for (size_t i = 0; i < count; i++)
            serial_write(&system_serial_ports[port_id], buf[i]);
        return count;
    }

    case SYS_SERIAL_READ: {
        int      port_id = (int)arg1;
        uint8_t* buf     = (uint8_t*)arg2;
        uint32_t count   = (uint32_t)arg3;

        if (port_id < 0 || port_id >= MAX_SERIAL_PORTS) return (uint64_t)(int64_t)-1;
        if (!system_serial_ports[port_id].in_use) return (uint64_t)(int64_t)-1;
        if (!user_ptr(buf)) return (uint64_t)(int64_t)-1;

        uint32_t lidos = 0;
        char c;
        while (lidos < count &&
               serial_available(&system_serial_ports[port_id])) {
            if (serial_read(&system_serial_ports[port_id], &c))
                buf[lidos++] = (uint8_t)c;
        }
        return (uint64_t)lidos;
    }

    case SYS_SERIAL_CLOSE: {
        int idx = (int)arg1;
        if (idx < 0 || idx >= MAX_SERIAL_PORTS) return (uint64_t)(int64_t)-1;
        if (!system_serial_ports[idx].in_use) return 0;

        __asm__ volatile("cli");

        outb(system_serial_ports[idx].port_base + 1, 0x00);
        io_wait();
        outb(system_serial_ports[idx].port_base + 4, 0x00);
        io_wait();

        uint8_t irq_num = system_serial_ports[idx].irq;
        system_serial_ports[idx].rx_head = 0;
        system_serial_ports[idx].rx_tail = 0;
        system_serial_ports[idx].in_use  = false;

        bool ainda_usada = false;
        for (int i = 0; i < MAX_SERIAL_PORTS; i++) {
            if (i == idx) continue;
            if (system_serial_ports[i].in_use &&
                system_serial_ports[i].irq == irq_num) {
                ainda_usada = true;
                break;
            }
        }
        if (!ainda_usada) pic_mask(irq_num);

        __asm__ volatile("sti");
        return 0;
    }

    /* ========================================================================
       [B] SISTEMA DE ARQUIVOS FAT32
       
       Todos os casos que recebem caminho usam fs_scope_begin para activar
       a unidade do prefixo, e fs_scope_end para restaurar. O contexto
       resultante fica em proc->fs, nao nas globais.
    ======================================================================== */

    case SYS_FATLS:
        /* [FIX] cwd DO PROCESSO, nao a global */
        fat32_list_directory(fat32_get_cwd());
        return 0;

    case SYS_FATCAT: {
        const char* full = (const char*)arg1;
        if (!user_ptr(full)) return (uint64_t)(int64_t)-1;

        const char* rel; fs_scope_t sc;
        if (!fs_scope_begin(full, &rel, &sc)) return (uint64_t)(int64_t)-1;
        int rc = fat32_display_file(rel);
        fs_scope_end(&sc);
        return (uint64_t)(int64_t)rc;
    }

    case SYS_FATRM: {
        const char* full = (const char*)arg1;
        if (!user_ptr(full)) return (uint64_t)(int64_t)-1;

        const char* rel; fs_scope_t sc;
        if (!fs_scope_begin(full, &rel, &sc)) return (uint64_t)(int64_t)-1;
        int rc = fat32_delete_file(rel);
        fs_scope_end(&sc);
        return (uint64_t)(int64_t)rc;
    }

    case SYS_FATCP: {
        const char* src  = (const char*)arg1;
        const char* dest = (const char*)arg2;
        if (!user_ptr(src) || !user_ptr(dest)) return (uint64_t)(int64_t)-1;

        /* [FIX v5.0] Compara as unidades ANTES de remover os prefixos.
           Se forem diferentes, usa o caminho cross-volume. Assim o
           wrapper sys_fat_copy original suporta C: -> D: sem API nova. */
        int ds = path_get_dev(src);
        int dd = path_get_dev(dest);

        fat32_op_ctx_t ctx;
        uint8_t atual = fat32_get_op_ctx(&ctx) ? ctx.dev_id : 0;
        if (ds < 0) ds = (int)atual;
        if (dd < 0) dd = (int)atual;

        if (ds >= FAT32_MAX_DEV || dd >= FAT32_MAX_DEV)
            return (uint64_t)(int64_t)-1;

        const char* s_rel = strip_drive(src);
        const char* d_rel = strip_drive(dest);

        int rc;
        if (ds != dd) {
            /* entre unidades: I/O directo com dois contextos */
            rc = fat32_copy_file_x((uint8_t)ds, s_rel, (uint8_t)dd, d_rel);
        } else {
            /* mesma unidade: activa-a e usa o caminho simples */
            const char* rel; fs_scope_t sc;
            if (!fs_scope_begin(src, &rel, &sc))
                return (uint64_t)(int64_t)-1;
            rc = fat32_copy_file(s_rel, d_rel);
            fs_scope_end(&sc);
        }
        return (uint64_t)(int64_t)rc;
    }

    case SYS_FATRENAME: {
        const char* old_full = (const char*)arg1;
        const char* new_full = (const char*)arg2;
        if (!user_ptr(old_full) || !user_ptr(new_full))
            return (uint64_t)(int64_t)-1;

        int ds = path_get_dev(old_full);
        int dd = path_get_dev(new_full);
        fat32_op_ctx_t ctx;
        uint8_t atual = fat32_get_op_ctx(&ctx) ? ctx.dev_id : 0;
        if (ds < 0) ds = (int)atual;
        if (dd < 0) dd = (int)atual;

        /* letras diferentes: e um MOVE entre unidades */
        if (ds != dd) {
            int rc = fat32_move_file_x((uint8_t)ds, strip_drive(old_full),
                                       (uint8_t)dd, strip_drive(new_full));
            return (uint64_t)(int64_t)rc;
        }

        const char* rel; fs_scope_t sc;
        if (!fs_scope_begin(old_full, &rel, &sc))
            return (uint64_t)(int64_t)-1;
        int rc = fat32_rename(strip_drive(old_full), strip_drive(new_full));
        fs_scope_end(&sc);
        return (uint64_t)(int64_t)rc;
    }

    case SYS_FATAPPEND: {
        const char* full = (const char*)arg1;
        uint8_t*    data = (uint8_t*)arg2;
        uint32_t    len  = (uint32_t)arg3;
        if (!user_ptr(full) || !user_ptr(data)) return (uint64_t)(int64_t)-1;

        const char* rel; fs_scope_t sc;
        if (!fs_scope_begin(full, &rel, &sc)) return (uint64_t)(int64_t)-1;
        int rc = fat32_append_file(rel, data, len);
        fs_scope_end(&sc);
        return (uint64_t)(int64_t)rc;
    }

    case SYS_MKDIR:
    case SYS_FATMKDIR: {
        const char* full = (const char*)arg1;
        if (!user_ptr(full)) return (uint64_t)(int64_t)-1;

        const char* rel; fs_scope_t sc;
        if (!fs_scope_begin(full, &rel, &sc)) return (uint64_t)(int64_t)-1;
        int rc = fat32_create_dir(rel);
        fs_scope_end(&sc);
        return (uint64_t)(int64_t)rc;
    }

    case SYS_CHDIR:
        return chdir_resolve((const char*)arg1);

    case SYS_FS_BIND:
        return (uint64_t)fat32_bind_unidade((uint8_t)arg1);

    case SYS_FS_RELEASE:
        fat32_release_unidade();
        return 0;

    case SYS_SET_DRIVE: {
        uint8_t dev_id = (uint8_t)arg1;
        if (dev_id >= FAT32_MAX_DEV) return 0;

        int rc = fat32_tentar_trocar_unidade(dev_id);
        if (rc == -1) return (uint64_t)(int64_t)-2;   /* ocupada */
        if (rc == 0)  return (uint64_t)(int64_t)-1;   /* ausente / nao-FAT32 */
        return 1;
    }

    case SYS_FATSTAT: {
        const char*  full      = (const char*)arg1;
        file_info_t* user_info = (file_info_t*)arg2;
        if (!user_ptr(full) || !user_ptr(user_info))
            return (uint64_t)(int64_t)-1;

        const char* rel; fs_scope_t sc;
        if (!fs_scope_begin(full, &rel, &sc)) return (uint64_t)(int64_t)-1;

        /* coleta em estrutura do kernel antes de copiar para o usuario */
        file_info_t kinfo;
        int rc = fat32_stat(rel, &kinfo);
        fs_scope_end(&sc);

        if (rc != 0) return (uint64_t)(int64_t)rc;
        user_info->size       = kinfo.size;
        user_info->attributes = kinfo.attributes;
        return 0;
    }

    case SYS_FATREADDIR: {
        int          index = (int)arg1;
        char*        ubuf  = (char*)arg2;
        file_info_t* info  = (file_info_t*)arg3;
        if (!user_ptr(ubuf) || !user_ptr(info)) return (uint64_t)(int64_t)-1;

        uint32_t size = 0;
        uint8_t  attr = 0;
        char     local_name[16];

        /* [FIX] cwd DO PROCESSO */
        int rc = fat32_get_entry_by_index(fat32_get_cwd(), index,
                                          local_name, &size, &attr);
        if (rc == 1) {
            strcpy(ubuf, local_name);
            info->size       = size;
            info->attributes = attr;
        }
        return (uint64_t)(int64_t)rc;
    }

    case SYS_FATREAD: {
        const char* full = (const char*)arg1;
        uint8_t*    data = (uint8_t*)arg2;
        uint32_t    size = (uint32_t)arg3;
        if (!user_ptr(full) || !user_ptr(data)) return (uint64_t)(int64_t)-1;

        const char* rel; fs_scope_t sc;
        if (!fs_scope_begin(full, &rel, &sc)) return (uint64_t)(int64_t)-1;

        /* fracionamento em chunks de 32 KB para folga do AHCI */
        uint32_t total = 0;
        while (total < size) {
            uint32_t n = size - total;
            if (n > FAT_CHUNK_SIZE) n = FAT_CHUNK_SIZE;

            int st = fat32_read_file_at_offset(rel, data + total, n, total);
            if (st != FS_SUCCESS) {
                if (total > 0) break;
                fs_scope_end(&sc);
                return (uint64_t)(int64_t)-1;
            }
            total += n;
        }
        fs_scope_end(&sc);
        return (uint64_t)total;
    }

    case SYS_FATWRITE: {
        const char* full = (const char*)arg1;
        uint8_t*    data = (uint8_t*)arg2;
        uint32_t    size = (uint32_t)arg3;
        if (!user_ptr(full) || !user_ptr(data)) return (uint64_t)(int64_t)-1;

        const char* rel; fs_scope_t sc;
        if (!fs_scope_begin(full, &rel, &sc)) return (uint64_t)(int64_t)-1;
        int rc = fat32_write_file(rel, data, size);
        fs_scope_end(&sc);
        return (uint64_t)(int64_t)rc;
    }

    case SYS_FATREADAT: {
        const char* full = (const char*)arg1;
        uint8_t*    buf  = (uint8_t*)arg2;
        uint32_t    size = (uint32_t)arg3;
        uint32_t    off  = (uint32_t)arg4;   /* vem de R10, [rsp+40] */
        if (!user_ptr(full) || !user_ptr(buf)) return (uint64_t)(int64_t)-1;

        const char* rel; fs_scope_t sc;
        if (!fs_scope_begin(full, &rel, &sc)) return (uint64_t)(int64_t)-1;
        int rc = fat32_read_file_at_offset(rel, buf, size, off);
        fs_scope_end(&sc);
        return (uint64_t)(int64_t)rc;
    }

    case SYS_FATWRITEAT: {
        const char* full = (const char*)arg1;
        uint8_t*    buf  = (uint8_t*)arg2;
        uint32_t    size = (uint32_t)arg3;
        uint32_t    off  = (uint32_t)arg4;
        if (!user_ptr(full) || !user_ptr(buf) || size == 0)
            return (uint64_t)(int64_t)-1;

        const char* rel; fs_scope_t sc;
        if (!fs_scope_begin(full, &rel, &sc)) return (uint64_t)(int64_t)-1;
        int rc = fat32_write_file_at_offset(rel, buf, size, off);
        fs_scope_end(&sc);
        return (uint64_t)(int64_t)rc;
    }

    /* Cross-volume explicito: mantido para acesso directo por dev_id.
       O SYS_FATCP normal ja detecta unidades diferentes sozinho. */
    case SYS_FAT_COPY_X: {
        if (!user_ptr((const void*)arg2) || !user_ptr((const void*)arg4))
            return (uint64_t)(int64_t)-1;
        int rc = fat32_copy_file_x((uint8_t)arg1, (const char*)arg2,
                                   (uint8_t)arg3, (const char*)arg4);
        return (uint64_t)(int64_t)rc;
    }

    case SYS_FAT_MOVE_X: {
        if (!user_ptr((const void*)arg2) || !user_ptr((const void*)arg4))
            return (uint64_t)(int64_t)-1;
        int rc = fat32_move_file_x((uint8_t)arg1, (const char*)arg2,
                                   (uint8_t)arg3, (const char*)arg4);
        return (uint64_t)(int64_t)rc;
    }

    /* ========================================================================
       [C] PROCESSOS
    ======================================================================== */

    case SYS_EXEC: {
        if (!arg1) return (uint64_t)(int64_t)-1;
        if (g_exec_pending_flag == 1) return (uint64_t)(int64_t)-2;

        const char* user_path = (const char*)arg1;
        if (!user_ptr(user_path)) return (uint64_t)(int64_t)-1;

        /* [FIX] Usa a unidade do CONTEXTO do processo, nao a global. */
        fat32_op_ctx_t ctx;
        uint8_t dev = fat32_get_op_ctx(&ctx) ? ctx.dev_id : 0;

        int pref = path_get_dev(user_path);
        if (pref >= 0 && pref < FAT32_MAX_DEV) dev = (uint8_t)pref;

        if (!fat32_bind_unidade(dev)) {
            terminal_print("\n[EXEC] Unidade ocupada ou indisponivel.\n");
            return (uint64_t)(int64_t)-3;
        }

        {
            process_t* me = get_current_process();
            g_exec_reserva_pid = me ? me->pid : 0;
        }

        /* guarda o caminho SEM prefixo: o loader opera na unidade activa */
        const char* rel = strip_drive(user_path);
        int i = 0;
        while (rel[i] != '\0' && i < 127) {
            g_pending_elf_path[i] = rel[i];
            i++;
        }
        g_pending_elf_path[i] = '\0';

        g_exec_pending_flag = 1;
        return 0;
    }

    case SYS_EXIT:
        fat32_release_unidade();
        terminate_current_process();
        return 0;

    case SYS_KILL:
        return kill_process((uint64_t)arg1);

    case SYS_PS:
        list_processes();
        return 0;

    case SYS_GETPID: {
        process_t* me = get_current_process();
        return me ? me->pid : 0;
    }

    case SYS_GET_PS_DATA: {
        TProcessInfo* ubuf = (TProcessInfo*)arg1;
        int max_items = (int)arg2;

        if (!ubuf || max_items <= 0) return 0;
        if (!user_ptr(ubuf)) return 0;
        if (max_items > 32) max_items = 32;

        return get_process_info_list(ubuf, max_items);
    }

    case SYS_SBRK: {
        intptr_t increment = (intptr_t)arg1;
        process_t* proc = get_current_process();
        if (!proc) return (uint64_t)(int64_t)-1;
        if (proc->heap_end == 0) proc->heap_end = 0x0000700000000000;

        uint64_t old_break = proc->heap_end;
        if (increment == 0) return old_break;

        uint64_t new_break = old_break + increment;
        if (new_break < 0x0000700000000000) return (uint64_t)(int64_t)-1;

        if (increment > 0) {
            uint64_t start_page = (old_break + 4095) & ~4095ULL;
            uint64_t end_page   = (new_break + 4095) & ~4095ULL;

            for (uint64_t va = start_page; va < end_page; va += 4096) {
                void* phys = pmm_alloc_block();
                if (!phys) return (uint64_t)(int64_t)-1;
                if (!vmm_map_user(proc->cr3, va, (uint64_t)phys)) {
                    pmm_free_block(phys);
                    return (uint64_t)(int64_t)-1;
                }
                memset((void*)va, 0, 4096);
            }
        }
        proc->heap_end = new_break;
        return old_break;
    }

    /* ========================================================================
       [D] TEMPO, MEMORIA E PARAMETROS
    ======================================================================== */

    case SYS_RTC: {
        rtc_time_t* user_t = (rtc_time_t*)arg1;
        if (!user_ptr(user_t)) return 0;
        rtc_time_t ktime;
        rtc_read_time(&ktime);
        *user_t = ktime;
        return 1;
    }

    case SYS_SLEEP:
        sys_sleep((uint64_t)arg1);
        return 0;

    case SYS_GET_TICKS:
        return timer_get_ticks();

    case SYS_GET_PARAM:
        return sys_get_kernel_data(arg1);
    
        case SYS_STACK_INFO: {
        /* arg1 = ponteiro para sys_stack_info_t (32 bytes) no Ring 3 */
        sys_stack_info_t* user_out = (sys_stack_info_t*)arg1;
        if (!user_buf(user_out, sizeof(sys_stack_info_t)))
            return (uint64_t)(int64_t)-1;

        /* preenche em estrutura do kernel */
        sys_stack_info_t kinfo;
        if (!proc_get_stack_info(&kinfo))
            return (uint64_t)(int64_t)-1;

        /* copia campo a campo para o usuario */
        user_out->pages         = kinfo.pages;
        user_out->growth_faults = kinfo.growth_faults;
        user_out->mapped_bottom = kinfo.mapped_bottom;
        user_out->max_bytes     = kinfo.max_bytes;
        return 0;
    }
    
    case SYS_DISK_INFO: {
        /* arg1 = dev_id (numerico), arg2 = ponteiro para sys_disk_info_t */
        uint8_t dev = (uint8_t)arg1;
        disk_info_t* user_out = (disk_info_t*)arg2;

        if (dev >= FAT32_MAX_DEV) return (uint64_t)(int64_t)-1;
        if (!user_buf(user_out, sizeof(disk_info_t))) return (uint64_t)(int64_t)-1;

        disk_info_t kinfo;
        if (!fat32_disk_info(dev, 1, &kinfo)) return (uint64_t)(int64_t)-1;

        memcpy(user_out, &kinfo, sizeof(disk_info_t));
        return 0;
    }

    case SYS_GET_TOTAL_MEMORY:
        return get_total_memory();

    case SYS_GET_FREE_MEMORY:
        return get_free_memory();

    case SYS_GET_USED_MEMORY:
        return get_used_memory();

    /* ========================================================================
       [E] REDE
    ======================================================================== */

    case SYS_NET_SEND: {
        const void* buffer = (const void*)arg1;
        uint16_t    len    = (uint16_t)arg2;
        if (!buffer || len == 0 || len > 1518) return (uint64_t)(int64_t)-1;
        if (!is_user_pointer(buffer, len)) return (uint64_t)(int64_t)-1;
        return e1000_send_packet(buffer, len);
    }

    case SYS_NET_RECV: {
        void*     user_buffer = (void*)arg1;
        uint16_t* user_len    = (uint16_t*)arg2;
        if (!user_buffer || !user_len) return (uint64_t)(int64_t)-1;
        uint16_t len = 0;
        int ret = e1000_receive_packet(user_buffer, &len);
        if (ret == 0) *user_len = len;
        return ret;
    }

    case SYS_NET_GET_MAC: {
        uint8_t* out_mac = (uint8_t*)arg1;
        if (!is_user_pointer(out_mac, 6)) return (uint64_t)(int64_t)-1;
        e1000_get_mac_address(out_mac);
        return 0;
    }

    /* ========================================================================
       [F] VIDEO E INPUT
    ======================================================================== */

    case SYS_GET_MOUSE: {
        uint64_t* user_mouse = (uint64_t*)arg1;
        if (!user_ptr(user_mouse)) return 0;
        user_mouse[0] = (uint64_t)mouse_x;
        user_mouse[1] = (uint64_t)mouse_y;
        user_mouse[2] = (uint64_t)mouse_buttons;
        return 1;
    }

    case SYS_GET_KEY:
        return (uint64_t)keyboard_pop_char();

    case SYS_KEY_STATE:
        return keyboard_get_mask();

    case SYS_VIDEO_FLIP: {
        if (arg1 != 0 && user_ptr((const void*)arg1)) {
            size_t total_bytes = screen_pitch * screen_height;
            memcpy(ram_buffer, (void*)arg1, total_bytes);
        }
        video_flush();
        return 0;
    }

    case SYS_GET_LFB_CRITICAL_DATA: {
        typedef struct {
            uint64_t lfb_address;
            uint32_t width;
            uint32_t height;
            uint32_t bpp;
            uint32_t pitch;
        } LFBInfo;

        LFBInfo* user_info = (LFBInfo*)arg1;
        if (!user_ptr(user_info)) return 0;

        user_info->lfb_address = (uint64_t)lfb_ptr;
        user_info->width       = screen_width;
        user_info->height      = screen_height;
        user_info->bpp         = screen_bpp;
        user_info->pitch       = screen_width * (screen_bpp / 8);
        return 0;
    }

    /* ========================================================================
       [G] HARDWARE / USB / PCI
    ======================================================================== */

    case SYS_EHCI:
        return ehci_bringup();

    case SYS_EHCI_BUS_READY:
        return (uint64_t)ehci_bus_ready();

    case SYS_EHCI_BUS_RETRY:
        ehci_bus_retry();
        return 0;

    case SYS_EHCI_BUS_ADDR:
        return (uint64_t)ehci_bus_addr();

    case SYS_GET_PCI_DEVICE: {
        int index = (int)arg1;
        pci_device_t* user_dev = (pci_device_t*)arg2;
        if (index < 0 || index >= pci_device_count || !user_ptr(user_dev))
            return (uint64_t)(int64_t)-1;
        *user_dev = pci_device_list[index];
        return 0;
    }

    case SYS_LSPCI_TERMINAL: {
        int modo = (int)arg1;
        if (modo == 0) {
            pci_device_count = 0;
            pci_iniciar_barramento();
            return 0;
        }
        return (uint64_t)(int64_t)-1;
    }

    /* ========================================================================
       [H] DEBUG
    ======================================================================== */

    case SYS_READ_KERNEL_LOG: {
        char*    user_buffer = (char*)arg1;
        uint32_t max_bytes   = (uint32_t)arg2;
        if (!user_buffer || max_bytes == 0) return 0;
        if (!user_ptr(user_buffer)) return 0;
        return kdebug_read_bytes(user_buffer, max_bytes);
    }

    case SYS_DEBUG: {
        char* msg = (char*)arg1;
        if (user_ptr(msg)) vga_print_string(msg, 0, 38);
        return 0;
    }

    /* ========================================================================
       [I] AUDIO AC97
    ======================================================================== */

    case SYS_AUDIO_PLAY: {
        void*    user_buffer = (void*)arg1;
        uint32_t size        = (uint32_t)arg2;
        if (!user_buffer || size == 0) return (uint64_t)(int64_t)-1;
        if (!user_ptr(user_buffer)) return (uint64_t)(int64_t)-1;

        uint64_t rflags;
        __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
        int bytes_played = ac97_play_user_buffer(user_buffer, size);
        __asm__ volatile("push %0; popfq" :: "r"(rflags));

        return (bytes_played >= 0) ? 0 : (uint64_t)(int64_t)-3;
    }

    case SYS_AUDIO_STOP:
        ac97_stop();
        return 0;

    /* ========================================================================
       [J] AUDIO INTEL HDA
    ======================================================================== */

    case SYS_AUDIO_OPEN: {
        if (!g_audio_server || !g_audio_server->is_initialized)
            return (uint64_t)(int64_t)-1;
        process_t* current = get_current_process();
        uint32_t pid = current ? current->pid : 0;
        return (uint64_t)audio_server_open_stream(g_audio_server, pid);
    }

    case SYS_AUDIO_WRITE: {
        if (!g_audio_server || !g_audio_server->is_initialized)
            return (uint64_t)(int64_t)-1;

        int         stream_id  = (int)arg1;
        const void* user_buf   = (const void*)arg2;
        uint32_t    size_bytes = (uint32_t)arg3;
        if (!user_buf || size_bytes == 0) return (uint64_t)(int64_t)-1;

        audio_server_poll(g_audio_server);
        int written = audio_server_write(g_audio_server, stream_id,
                                         user_buf, size_bytes);
        return (uint64_t)(int64_t)written;
    }

    case SYS_AUDIO_CLOSE: {
        if (!g_audio_server || !g_audio_server->is_initialized)
            return (uint64_t)(int64_t)-1;
        audio_server_close_stream(g_audio_server, (int)arg1);
        return 0;
    }

    case SYS_AUDIO_SET_VOLUME:
        if (!g_audio_server) return (uint64_t)(int64_t)-1;
        audio_server_set_volume(g_audio_server, (uint8_t)arg1, (bool)arg2);
        return 0;

    /* ========================================================================
       [L] DIAGNOSTICO DE TIMING (Timer Lab)
    ======================================================================== */

    case SYS_TIMER_STATS: {
        timer_stats_t* u = (timer_stats_t*)arg1;
        if (!user_ptr(u)) return (uint64_t)(int64_t)-1;

        static timer_stats_t k_snap;
        timer_get_stats(&k_snap);

        u->pit_freq_hz    = k_snap.pit_freq_hz;
        u->pit_divisor    = k_snap.pit_divisor;
        u->periodo_tsc    = k_snap.periodo_tsc;
        u->ticks_total    = k_snap.ticks_total;
        u->sched_calls    = k_snap.sched_calls;
        u->tsc_freq_est   = k_snap.tsc_freq_est;
        u->tsc_boot       = k_snap.tsc_boot;
        u->tsc_ultimo     = k_snap.tsc_ultimo;
        u->interval_last  = k_snap.interval_last;
        u->interval_min   = k_snap.interval_min;
        u->interval_max   = k_snap.interval_max;
        u->interval_soma  = k_snap.interval_soma;
        u->interval_n     = k_snap.interval_n;
        u->handler_last   = k_snap.handler_last;
        u->handler_min    = k_snap.handler_min;
        u->handler_max    = k_snap.handler_max;
        u->handler_soma   = k_snap.handler_soma;
        u->ticks_perdidos = k_snap.ticks_perdidos;
        u->ticks_duplos   = k_snap.ticks_duplos;
        u->handler_longo  = k_snap.handler_longo;
        return 0;
    }

    case SYS_TIMER_RESET:
        timer_reset_stats();
        return 0;

    /* ========================================================================
       DESCONHECIDA
    ======================================================================== */

    default:
        return (uint64_t)(int64_t)-1;
    }
}

/* ============================================================================
   [9] PARAMETROS SIMPLES DO KERNEL
============================================================================ */

uint64_t sys_get_kernel_data(uint64_t param_id) {
    switch (param_id) {
        case 1: return 100;
        case 2: return 1024;
        case 3: return 768;
        default: return 0;
    }
}
