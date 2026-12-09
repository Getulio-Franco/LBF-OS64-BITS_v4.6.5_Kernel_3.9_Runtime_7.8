/**
 * ============================================================================
 * SYSCALL INTERFACE - v5.0 (CONTEXTO DE FS POR PROCESSO)
 * ============================================================================
 *
 * Numeracao IDENTICA a v4.x — nenhum aplicativo precisa ser recompilado.
 *
 * ---------------------------------------------------------------------------
 * CONVENCAO DE REGISTRADORES (System V ABI estendida)
 * ---------------------------------------------------------------------------
 *   RAX = ID da syscall
 *   RDI = arg1    RSI = arg2    RDX = arg3
 *   R10 = arg4    R8  = arg5
 *
 * ATENCAO ao stub em interrupts.asm: arg4 vem de [rsp+40] (R10 salvo),
 * NAO de [rsp+96] (RCX). offsets apos PUSH_ALL (15 regs):
 *   r15=0 r14=8 r13=16 r12=24 r11=32 r10=40 r9=48 r8=56
 *   rbp=64 rdi=72 rsi=80 rdx=88 rcx=96 rbx=104 rax=112
 *
 * ---------------------------------------------------------------------------
 * NOVIDADE v5.0: CAMINHOS COM PREFIXO DE UNIDADE
 * ---------------------------------------------------------------------------
 * O FAT32 passou a ter contexto POR PROCESSO (proc->fs) e lock POR VOLUME.
 * Os handlers de arquivo aceitam caminhos COM prefixo de unidade:
 *
 *     "C:/pasta/arq.txt"   -> opera em dev 0 (SATA)
 *     "D:/arq.txt"         -> opera em dev 1 (USB)
 *     "arq.txt"            -> opera na unidade do contexto do processo
 *
 * O dispatcher resolve o prefixo, activa a unidade, executa e restaura o
 * contexto anterior. Isto permite que SYS_FATCP detecte sozinho quando
 * origem e destino estao em unidades diferentes e use o caminho
 * cross-volume — sem API nova nem wrapper novo.
 *
 * Excepcao: SYS_CHDIR NAO restaura o contexto, porque mudar de unidade
 * e o objectivo da chamada.
 *
 * ---------------------------------------------------------------------------
 * CODIGOS DE RETORNO
 * ---------------------------------------------------------------------------
 * Os handlers devolvem o valor do modulo subjacente, com sign-extension
 * explicita via (int64_t). O Ring 3 recebe em EAX/RAX e testa como int.
 *
 * FS_*    (fs/fat32_file.h)   0 sucesso, -1..-5 erro
 * XC_ERR_*(fs/fat32_xcopy.h)  0 sucesso, -1..-11 erro por fase
 * SYS_SET_DRIVE:  1 ok, -1 hardware ausente, -2 unidade ocupada
 * SYS_FATREAD:    bytes lidos (>=0) ou -1
 * ============================================================================
 */

#ifndef DRIVERS_SYSCALL_H
#define DRIVERS_SYSCALL_H

#include <stdint.h>
#include <stddef.h>

/* ============================================================================
   [A] I/O GENERICO, CONSOLE E SERIAL                          0 .. 9
============================================================================ */
#define SYS_OPEN                    0
#define SYS_READ                    1
#define SYS_WRITE                   2
#define SYS_CLOSE                   3   /* RESERVADO — sem handler, devolve -1 */
#define SYS_CLEAR                   4
#define SYS_MEM_INFO                5
#define SYS_SERIAL_WRITE            6
#define SYS_SERIAL_READ             7
#define SYS_SERIAL_OPEN             8
#define SYS_SERIAL_CLOSE            9

/* ============================================================================
   [B] SISTEMA DE ARQUIVOS FAT32                    10 .. 18, 24, 27 .. 33
   
   Todos aceitam caminho com prefixo de unidade. Ver nota no topo.
============================================================================ */
#define SYS_FATLS                   10  /* lista o cwd DO PROCESSO */
#define SYS_FATCAT                  11
#define SYS_FATRM                   12
#define SYS_FATCP                   13  /* detecta cross-volume pelos prefixos */
#define SYS_FATRENAME               14  /* letras diferentes => move entre unidades */
#define SYS_FATAPPEND               15
#define SYS_MKDIR                   16
#define SYS_CHDIR                   17  /* escreve em proc->fs.dir_cluster */
#define SYS_XCOPY                   18  /* RESERVADO — sem handler, devolve -1 */

#define SYS_FATSTAT                 24
#define SYS_FATREADDIR              27  /* indice no cwd DO PROCESSO */
#define SYS_SET_DRIVE               28  /* 1 ok, -1 ausente, -2 ocupada */
#define SYS_FATWRITE                29
#define SYS_FATREAD                 30  /* devolve bytes lidos ou -1 */
#define SYS_FATREADAT               31  /* arg4 = offset, vem de R10 */
#define SYS_FATWRITEAT              32  /* arg4 = offset, vem de R10 */
#define SYS_FATMKDIR                33  /* alias de SYS_MKDIR */

/* ============================================================================
   [C] PROCESSOS                                    19 .. 23, 25
============================================================================ */
#define SYS_EXEC                    19  /* reserva a unidade do prefixo/contexto */
#define SYS_EXIT                    20  /* liberta a reserva antes de terminar */
#define SYS_KILL                    21
#define SYS_PS                      22
#define SYS_GETPID                  23
#define SYS_GET_PS_DATA             25

/* ============================================================================
   [D] TEMPO, PARAMETROS E BRK                       34, 40, 42 .. 47
============================================================================ */
#define SYS_RTC                     34
#define SYS_GET_PARAM               40
#define SYS_SLEEP                   42
#define SYS_GET_TICKS               43
#define SYS_SBRK                    45
#define SYS_AUDIO_SUBMIT            47  /* RESERVADO — sem handler, devolve -1 */

/* ============================================================================
   [E] REDE E MONITORAMENTO DE MEMORIA               50 .. 56
============================================================================ */
#define SYS_NET_SEND                50
#define SYS_NET_RECV                51
#define SYS_NET_GET_MAC             52
#define SYS_DUMP                    53  /* RESERVADO — sem handler, devolve -1 */

#define SYS_GET_TOTAL_MEMORY        54
#define SYS_GET_FREE_MEMORY         55
#define SYS_GET_USED_MEMORY         56

/* ============================================================================
   [F] VIDEO E INPUT                                 60 .. 63
============================================================================ */
#define SYS_GET_MOUSE               60
#define SYS_GET_KEY                 61
#define SYS_VIDEO_FLIP              62
#define SYS_GET_LFB_CRITICAL_DATA   63

/* ============================================================================
   [G] HARDWARE / USB / PCI                          64 .. 68
============================================================================ */
#define SYS_TESTUSB                 64  /* LEGADO — sem handler, usar SYS_EHCI */
#define SYS_EHCI                    65  /* bringup completo + mount (verboso) */
#define SYS_TESTSTORAGE             66  /* LEGADO — sem handler, usar SYS_EHCI */
#define SYS_GET_PCI_DEVICE          67
#define SYS_LSPCI_TERMINAL          68

/* ============================================================================
   [H] DEBUG                                         69, 80
============================================================================ */
#define SYS_READ_KERNEL_LOG         69
#define SYS_DEBUG                   80

/* ============================================================================
   [I] AUDIO AC97                                    70 .. 71
============================================================================ */
#define SYS_AUDIO_PLAY              70
#define SYS_AUDIO_STOP              71

/* ============================================================================
   [L] DIAGNOSTICO DE TIMING E TECLADO               83 .. 85
============================================================================ */
#define SYS_TIMER_STATS             83
#define SYS_TIMER_RESET             84
#define SYS_KEY_STATE               85  /* mascara de teclas, ver KB_* no liblib.h */

/* ============================================================================
   [M] ARBITRAGEM DE UNIDADE                         90 .. 91
   
   [v5.0] A reserva e POR UNIDADE. Processos em C: e D: coexistem;
   o conflito so ocorre na MESMA unidade, para operacoes compostas
   (exec, copy) que precisam de estabilidade entre varias chamadas.
============================================================================ */
#define SYS_FS_BIND                 90  /* escreve proc->fs.dev_id + dir_cluster */
#define SYS_FS_RELEASE              91  /* liberta a reserva, mantem o contexto */

/* ============================================================================
   [N] BRINGUP DO BARRAMENTO USB (EHCI)              92 .. 94
   
   O bringup fisico (PCI, core reset, DMA, async list, reset de porta,
   enumeracao) era feito dentro de SYS_SET_DRIVE, numa syscall Ring 3.
   Envolvia MMIO e esperas longas com o CR3 do processo activo — origem
   das falhas intermitentes conforme o numero de apps abertos.
   
   Agora corre blindado em contexto de kernel, idempotente, e pode ser
   pedido explicitamente pelo app ou feito no boot.
============================================================================ */
#define SYS_EHCI_BUS_READY          92  /* 1 se barramento operacional */
#define SYS_EHCI_BUS_RETRY          93  /* limpa o cache de tentativa falhada */
#define SYS_EHCI_BUS_ADDR           94  /* endereco USB atribuido, 0 = nenhum */

/* ============================================================================
   [O] COPIA / MOVE ENTRE UNIDADES — EXPLICITO       95 .. 96
   
   Acesso directo por dev_id, sem prefixo nos caminhos. O SYS_FATCP e
   SYS_FATRENAME normais ja detectam unidades diferentes pelos prefixos,
   portanto estes sao opcionais — uteis quando o caller ja tem os dev_id
   separados (ex: painel duplo com duas unidades seleccionadas).
   
   arg1 = dev_src   arg2 = path_src (sem letra)
   arg3 = dev_dst   arg4 = path_dst (sem letra, vem de R10)
   
   Retornos: XC_ERR_* de fs/fat32_xcopy.h
============================================================================ */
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

/* ============================================================================
   [J] AUDIO INTEL HDA                               100 .. 103
============================================================================ */
#define SYS_AUDIO_OPEN              100
#define SYS_AUDIO_WRITE             101
#define SYS_AUDIO_CLOSE             102
#define SYS_AUDIO_SET_VOLUME        103

/* ============================================================================
   TABELA DE ESTADO DOS HANDLERS
   
   Implementados: todos os acima EXCEPTO os marcados RESERVADO/LEGADO.
   Os reservados caem no default do dispatcher e devolvem -1. Sao
   inofensivos, mas codigo que os chame recebe sempre erro.
   
   Reservados/legados sem handler:
     3  SYS_CLOSE          18 SYS_XCOPY        47 SYS_AUDIO_SUBMIT
     53 SYS_DUMP           64 SYS_TESTUSB      66 SYS_TESTSTORAGE
   
   Livres para uso futuro: 26, 35..39, 41, 44, 46, 48..49, 57..59,
   72..79, 81..82, 86..89, 97..99, 104+
============================================================================ */

/* ============================================================================
   API PUBLICA
============================================================================ */

/* Programa MSR_LSTAR / MSR_STAR / MSR_EFER para a via SYSCALL.
   NOTA: o caminho activo dos apps e int 0x80 (syscall_int_handler em
   interrupts.asm). Esta funcao prepara a via rapida mas os wrappers
   do liblib.h usam int 0x80. */
void init_syscall_msrs(void);

/**
 * @brief Dispatcher principal. Chamado pelo stub em interrupts.asm.
 *
 * @param syscall_num ID (vinha de RAX)
 * @param arg1..arg5  Argumentos (RDI, RSI, RDX, R10, R8)
 * @return Valor de retorno da syscall, com sign-extension quando negativo.
 */
uint64_t syscall_handler(uint64_t syscall_num,
                         uint64_t arg1, uint64_t arg2, uint64_t arg3,
                         uint64_t arg4, uint64_t arg5);

/* Parametros simples do kernel: 1=100, 2=1024, 3=768. Outros devolvem 0. */
uint64_t sys_get_kernel_data(uint64_t param_id);

#endif /* DRIVERS_SYSCALL_H */
