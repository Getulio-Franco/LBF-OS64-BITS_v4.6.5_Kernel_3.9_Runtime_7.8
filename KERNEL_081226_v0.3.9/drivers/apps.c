#include "apps.h"
#include "drivers/video.h"
#include "include/elf.h"
#include "drivers/proc.h"
#include "drivers/keyboard.h"
#include "drivers/kernel_try.h" // Proteção K_TRY / K_EXCEPT no Kernel
#include "drivers/timer.h"
#include "fs/fat32.h"
#include <stdint.h>

extern volatile int vga_ring0_enabled;
// Variáveis Globais do Kernel para a ponte Syscall <-> task_d
extern volatile int g_exec_pending_flag;
extern char g_pending_elf_path[128];
extern uint64_t g_last_exec_pid;

void task_a() {
//nunca usar
}

void task_b() {
    while(1) {
        process_cleanup_zombies(); // Ceifador
        for(volatile int i = 0; i < 500000; i++); 
        __asm__ volatile("hlt"); 
    }
}

void task_c() {
    // Aguarda o sistema estabilizar/drivers carregarem
    for(volatile int i = 0; i < 5000000; i++);

    /* Calibra o TSC com interrupcoes ativas e o sistema ja rodando.
       No boot falhava porque o cli bloqueava as IRQs e o polling do
       CMOS competia com a inicializacao dos drivers. */
    K_TRY {
        timer_calibrar_tsc();
    }
    K_EXCEPT {
        vga_print_string("\n[TASK_C] Falha ao calibrar o TSC.", 0, 39);
    }
    K_END_TRY

    // 1. Cria o processo do Explorer
    uint64_t pid_explorer = create_elf_process("EXPLORER.ELF");

    if (pid_explorer != (uint64_t)-1) {
        __asm__ volatile("cli");
        
        process_t* proc_explorer = find_process_by_pid(pid_explorer);
        
        if (proc_explorer) {
            // Se houver um processo anterior em foreground (Ex: o Shell do terminal), 
            // removemos o foco primeiro para não haver duplicidade
            if (foreground_process) {
                foreground_process->is_foreground = 0;
            }

            // 2. Entrega oficialmente o controle do hardware ao Explorer
            proc_explorer->is_foreground = 1;
            foreground_process = proc_explorer;
            
            // O Explorer está pronto e assumiu o foreground. 
            // Desligamos o motor gráfico do Ring 0 imediatamente!
            vga_ring0_enabled = 0; // deliga o db_swap_buffers(); do kernel.c

            // 3. Limpa o lixo residual do buffer do teclado antes da GUI ler
            while(keyboard_pop_char() != 0);
        }
        
        __asm__ volatile("sti");
    }

    // Loop de ociosidade da task de boot
    while(1) {
        __asm__ volatile("hlt");
    }
}

/**
 * ============================================================================
 * TASK_D - EXECUTOR ASSINCRONO DE ELFs (v9_v3)
 * ============================================================================
 *
 * [FIX 1] Libera a reserva de unidade apos o carregamento.
 *
 * O SYS_EXEC reserva a unidade ativa (fat32_bind_unidade) para impedir
 * que outro processo troque de disco no meio da leitura do ELF. Mas o
 * carregamento acontece AQUI, em outro contexto de processo — entao
 * fat32_release_unidade() liberaria a reserva errada (a do task_d, que
 * nao tem nenhuma).
 *
 * Por isso usamos fat32_release_unidade_pid(g_exec_reserva_pid), com o
 * PID de quem realmente reservou, guardado no momento do SYS_EXEC.
 *
 * A liberacao acontece em TODOS os caminhos: sucesso, falha e excecao.
 * Sem isso a unidade ficaria presa para sempre apos um ELF que falha.
 *
 * [FIX 2] sti antes do hlt.
 *
 * O hlt so acorda por interrupcao. Se algum caminho deixar IF=0 — por
 * exemplo uma excecao dentro de uma secao critica do AHCI ou do ELF
 * loader — o hlt travaria permanentemente e nenhum novo exec seria
 * processado. O "sti; hlt" garante o acordar independente do estado
 * anterior. Nao ha janela de risco: o sti so toma efeito apos a
 * instrucao seguinte, entao nao entra IRQ entre ele e o hlt.
 * ============================================================================
 */

extern volatile uint64_t g_exec_reserva_pid;

void task_d() {
    while (1) {
        if (g_exec_pending_flag == 1) {

            /* captura o PID da reserva antes de qualquer coisa, para
               garantir a liberacao mesmo se o K_TRY falhar cedo */
            uint64_t pid_reserva = g_exec_reserva_pid;

            K_TRY {
                vga_print_string("\n[TASK_D v9_v3] indo para o create_elf_process: ", 0, 38);
                vga_print_string(g_pending_elf_path, 30, 38);

                uint64_t pid_filho = create_elf_process(g_pending_elf_path);

                if (pid_filho != 0 && pid_filho != (uint64_t)-1) {
                    __asm__ volatile("cli");

                    process_t* proc_filho = find_process_by_pid(pid_filho);
                    if (proc_filho) {
                        proc_filho->is_foreground = 1;
                        if (foreground_process) {
                            foreground_process->is_foreground = 0;
                        }
                        foreground_process = proc_filho;

                        proc_filho->state = PROCESS_READY;

                        while (keyboard_pop_char() != 0);
                    }

                    g_last_exec_pid = pid_filho;
                    __asm__ volatile("sti");

                    vga_print_string("\n[TASK_D v9_v3] Processo executando, indo ao RING3 ", 0, 39);
                } else {
                    g_last_exec_pid = (uint64_t)-1;
                    vga_print_string("\n[TASK_D v9_v3] ERRO: Falha em create_elf_process!", 0, 39);
                }
            }
            K_EXCEPT {
                __asm__ volatile("sti");
                vga_print_string("\n[TASK_D Fault] Excecao capturada durante a execucao da task_d!", 0, 39);
                g_last_exec_pid = (uint64_t)-1;
            }
            K_END_TRY

            /* ----------------------------------------------------------
               Libera a reserva de unidade em QUALQUER resultado.
               
               Fora do K_TRY para executar mesmo apos excecao.
               Usa o PID de quem reservou, nao o do task_d.
            ---------------------------------------------------------- */
            fat32_release_unidade_pid(pid_reserva);
            g_exec_reserva_pid = 0;

            g_exec_pending_flag = 0;
        }

        /* [FIX] sti garante que o hlt acorde mesmo se algum caminho
           deixou interrupcoes desligadas. Sem isto, uma excecao dentro
           de secao critica travaria o executor para sempre. */
        __asm__ volatile("sti; hlt");
    }
}
