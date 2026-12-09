/**
 * ============================================================================
 * TIMER.H - PIT TIMER INTERFACE - V3.1 (COM INSTRUMENTACAO PARA TIMER LAB)
 * ============================================================================
 *
 * [NOVO v3.1] Estatisticas de timing para a ferramenta Timer Lab:
 *   - contador de ticks e de chamadas ao escalonador
 *   - intervalo real entre IRQs medido em ciclos de CPU (RDTSC)
 *   - minimo/maximo/medio para detectar jitter e perda de ticks
 *   - tempo gasto dentro do handler (schedule + cleanup)
 *   - referencia de TSC no boot para calcular frequencia da CPU
 *
 * A API original permanece intacta. Nenhum chamador precisa mudar.
 * ============================================================================
 */

#ifndef TIMER_H
#define TIMER_H

#include <stdint.h>

/* --- CONFIGURACOES DO HARDWARE PIT (Intel 8253/8254) --- */

#define PIT_DATA_PORT_0    0x40      /* Canal 0: ligado a IRQ0 */
#define PIT_COMMAND_PORT   0x43      /* Porta de controle */
#define PIT_BASE_FREQ      1193182   /* Frequencia base em Hz */

/* --- API ORIGINAL --- */

void     timer_init(uint32_t frequency);
uint64_t timer_handler(uint64_t rsp);
uint64_t timer_get_ticks(void);
void     timer_wait(uint64_t ticks);
uint64_t read_cmos_time(void);

/* ============================================================================
   INSTRUMENTACAO — para o Timer Lab
   
   Todas as metricas sao somente leitura do ponto de vista do app.
   O kernel escreve; o Ring 3 le via syscall.
============================================================================ */

typedef struct {
    /* configuracao */
    uint64_t pit_freq_hz;        /* frequencia programada */
    uint64_t pit_divisor;        /* divisor enviado ao 8254 */
    uint64_t periodo_tsc;        /* ciclos esperados entre ticks */
    /* contadores */
    uint64_t ticks_total;        /* IRQs de timer atendidas */
    uint64_t sched_calls;        /* vezes que schedule foi chamado */
    uint64_t tsc_freq_est;       /* frequencia estimada da CPU em Hz */
    /* intervalo entre IRQs, em ciclos de TSC */
    uint64_t tsc_boot;           /* TSC na inicializacao */
    uint64_t tsc_ultimo;         /* TSC da ultima IRQ */
    uint64_t interval_last;
    uint64_t interval_min;
    uint64_t interval_max;
    uint64_t interval_soma;      /* para media */
    uint64_t interval_n;         /* quantas amostras */
    /* custo do handler, em ciclos de TSC */
    uint64_t handler_last;
    uint64_t handler_min;
    uint64_t handler_max;
    uint64_t handler_soma;
    /* deteccao de anomalia */
    uint64_t ticks_perdidos;     /* intervalos > 1.5x o esperado */
    uint64_t ticks_duplos;       /* intervalos < 0.5x o esperado */
    uint64_t handler_longo;      /* handler passou de meio periodo */
} timer_stats_t;

/* Preenche a estrutura com o snapshot atual. Nao aloca memoria. */
void timer_get_stats(timer_stats_t* out);

/* Zera as metricas acumuladas (nao zera system_ticks). */
void timer_reset_stats(void);

/* Le o Time Stamp Counter. Disponivel para outros modulos. */
static inline uint64_t timer_rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

/* Frequencia efetiva do PIT em Hz (para converter ms em ticks) */
uint64_t timer_get_frequency(void);

/* Calibra a frequencia do TSC contra o RTC. Bloqueante por ~1s. */
void timer_calibrar_tsc(void);

#endif /* TIMER_H */
