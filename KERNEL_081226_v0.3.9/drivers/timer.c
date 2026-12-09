/**
 * ============================================================================
 * TIMER.C - PIT TIMER - V3.2 (INSTRUMENTADO, MEDICAO HONESTA)
 * ============================================================================
 *
 * [FIX v3.2] REMOVIDA A ESTIMATIVA CIRCULAR DA FREQUENCIA DA CPU
 *
 * A v3.1 fazia:
 *     g_tsc_freq_est = intervalo_medio * g_pit_freq;
 * Isso ASSUME que o PIT dispara na frequencia nominal. Como o "periodo
 * esperado" era derivado dela (tsc_freq / pit_freq), o alvo virava o
 * proprio valor medido. Consequencias medidas no Timer Lab:
 *   - CPU reportada em 164 GHz (real: 3.4 GHz)
 *   - 99.8% das IRQs classificadas como "duplas" falsamente
 *
 * Agora a frequencia vem de CALIBRACAO contra o RTC (independente do PIT).
 * Enquanto nao calibrar, os contadores dependentes de tempo ficam em zero
 * e o campo tsc_freq_est fica 0 — honesto sobre a incerteza.
 *
 * [FIX v3.2] CUSTO DO HANDLER MEDE SO A INSTRUMENTACAO
 * O schedule() troca de processo; o TSC continua contando enquanto outros
 * apps rodam. Medir entrada-e-saida do handler inteiro fazia o "custo"
 * incluir segundos de execucao alheia (valor impossivel de 1.6 ms medio).
 * Agora o custo e registrado ANTES de chamar schedule().
 *
 * [NOVO v3.2] timer_get_frequency() exposta para o sys_sleep converter
 * milissegundos em ticks corretamente, qualquer que seja o divisor do PIT.
 *
 * [FIX v3.2] io_wait() entre as escritas do PIT; modo 2 (rate generator).
 * [FIX v3.2] Reset completo das metricas no init.
 *
 * A logica de escalonamento permanece IDENTICA.
 * ============================================================================
 */

#include "drivers/timer.h"
#include "io.h"
#include "drivers/video.h"
#include "drivers/proc.h"

#ifndef NULL
#define NULL ((void*)0)
#endif

extern void tss_set_stack(uint64_t stack);
extern void pic_send_eoi(uint8_t irq);

volatile uint64_t system_ticks = 0;

/* ============================================================================
   ESTADO DA INSTRUMENTACAO
============================================================================ */

static uint64_t g_pit_freq       = 100;
static uint64_t g_pit_divisor    = 11931;
static uint64_t g_tsc_boot       = 0;
static uint64_t g_tsc_ultimo     = 0;
static uint64_t g_tsc_freq_est   = 0;
static uint64_t g_tsc_calibrado  = 0;   /* 1 = frequencia veio do RTC */

static uint64_t g_sched_calls    = 0;

static uint64_t g_int_last       = 0;
static uint64_t g_int_min        = 0xFFFFFFFFFFFFFFFFULL;
static uint64_t g_int_max        = 0;
static uint64_t g_int_soma       = 0;
static uint64_t g_int_n          = 0;

static uint64_t g_hdl_last       = 0;
static uint64_t g_hdl_min        = 0xFFFFFFFFFFFFFFFFULL;
static uint64_t g_hdl_max        = 0;
static uint64_t g_hdl_soma       = 0;

static uint64_t g_perdidos       = 0;
static uint64_t g_duplos         = 0;
static uint64_t g_hdl_longo      = 0;

/* ============================================================================
   INIT
============================================================================ */

void timer_init(uint32_t frequency) {
    if (frequency == 0) frequency = 100;

    uint32_t divisor = PIT_BASE_FREQ / frequency;
    if (divisor == 0) divisor = 1;
    if (divisor > 65535) divisor = 65535;

    /* Comando 0x34 = canal 0, lo/hi byte, modo 2 (rate generator).
       Modo 2 gera UM pulso por contagem — adequado para IRQ periodica.
       io_wait entre as escritas: o 8254 precisa de tempo de barramento. */
    outb(PIT_COMMAND_PORT, 0x34);
    io_wait();
    outb(PIT_DATA_PORT_0, (uint8_t)(divisor & 0xFF));
    io_wait();
    outb(PIT_DATA_PORT_0, (uint8_t)((divisor >> 8) & 0xFF));
    io_wait();

    g_pit_freq    = PIT_BASE_FREQ / divisor;
    g_pit_divisor = divisor;

    /* reset completo da instrumentacao */
    g_tsc_boot     = timer_rdtsc();
    g_tsc_ultimo   = g_tsc_boot;
    g_tsc_freq_est = 0;
    g_tsc_calibrado = 0;

    g_int_last = 0;
    g_int_min  = 0xFFFFFFFFFFFFFFFFULL;
    g_int_max  = 0;
    g_int_soma = 0;
    g_int_n    = 0;

    g_hdl_last = 0;
    g_hdl_min  = 0xFFFFFFFFFFFFFFFFULL;
    g_hdl_max  = 0;
    g_hdl_soma = 0;

    g_perdidos  = 0;
    g_duplos    = 0;
    g_hdl_longo = 0;

    /* libera IRQ0 no PIC master, preservando as outras mascaras */
    uint8_t mask = inb(0x21);
    outb(0x21, (uint8_t)(mask & ~0x01));
    io_wait();
}

/* ============================================================================
   HANDLER DA IRQ0
   
   [FIX] O custo registrado cobre APENAS a instrumentacao, nao o schedule.
   A logica de escalonamento permanece inalterada.
============================================================================ */

uint64_t timer_handler(uint64_t rsp) {
    uint64_t t_entrada = timer_rdtsc();

    system_ticks++;

    /* ---- intervalo desde a ultima IRQ, em ciclos brutos ---- */
    if (g_tsc_ultimo != 0) {
        uint64_t delta = t_entrada - g_tsc_ultimo;

        g_int_last = delta;
        if (delta < g_int_min) g_int_min = delta;
        if (delta > g_int_max) g_int_max = delta;
        g_int_soma += delta;
        g_int_n++;

        /* anomalias: SO com frequencia calibrada de verdade */
        if (g_tsc_calibrado && g_pit_freq > 0) {
            uint64_t esperado = g_tsc_freq_est / g_pit_freq;
            if (esperado > 0) {
                if (delta > esperado + (esperado >> 1)) g_perdidos++;
                else if (delta < (esperado >> 1))       g_duplos++;
            }
        }
    }
    g_tsc_ultimo = t_entrada;

    /* ---- fim da instrumentacao: registra custo ANTES do schedule ---- */
    uint64_t t_pre_sched = timer_rdtsc();
    uint64_t custo = t_pre_sched - t_entrada;

    g_hdl_last = custo;
    if (custo < g_hdl_min) g_hdl_min = custo;
    if (custo > g_hdl_max) g_hdl_max = custo;
    g_hdl_soma += custo;

    if (g_tsc_calibrado && g_pit_freq > 0) {
        uint64_t meio_periodo = (g_tsc_freq_est / g_pit_freq) >> 1;
        if (meio_periodo > 0 && custo > meio_periodo) g_hdl_longo++;
    }

    /* ---- escalonamento (nao cronometrado: pertence ao processo) ---- */
    g_sched_calls++;
    uint64_t next_rsp = schedule(rsp);

    if (current_process != NULL) {
        uint64_t kernel_stack_top = (uint64_t)current_process->stack_mem + STACK_SIZE;
        tss_set_stack(kernel_stack_top);
    }

    return next_rsp;
}

/* ============================================================================
   API ORIGINAL + NOVA
============================================================================ */

uint64_t timer_get_ticks(void) {
    return system_ticks;
}

/* [NOVO] Frequencia efetiva do PIT. Usada pelo sys_sleep para converter
   milissegundos em ticks sem assumir 100 Hz fixo. */
uint64_t timer_get_frequency(void) {
    return g_pit_freq;
}

void timer_wait(uint64_t ticks) {
    uint64_t start_ticks = system_ticks;
    while ((system_ticks - start_ticks) < ticks) {
        __asm__ volatile("sti");
        __asm__ volatile("hlt");
    }
}

/* ============================================================================
   RTC / CMOS
============================================================================ */

static uint8_t cmos_read(uint8_t reg) {
    outb(0x70, (uint8_t)(0x80 | reg));
    uint8_t v = inb(0x71);
    outb(0x70, 0x00);
    return v;
}

/* [FIX] limite reduzido: o UIP dura no maximo ~2ms, e 1000 leituras
   ja cobrem isso. O limite antigo (100000) fazia cada leitura do segundo
   custar muito tempo, estourando os loops da calibracao. */
static void cmos_wait_ready(void) {
    for (int i = 0; i < 1000; i++) {
        if (!(cmos_read(0x0A) & 0x80)) return;
    }
}

static inline uint8_t bcd2bin(uint8_t v) {
    return (uint8_t)(((v >> 4) * 10) + (v & 0x0F));
}

static const uint16_t dias_antes_mes[12] = {
    0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334
};

uint64_t read_cmos_time(void) {
    cmos_wait_ready();

    uint8_t sec  = cmos_read(0x00);
    uint8_t min  = cmos_read(0x02);
    uint8_t hour = cmos_read(0x04);
    uint8_t day  = cmos_read(0x07);
    uint8_t mon  = cmos_read(0x08);
    uint8_t year = cmos_read(0x09);
    uint8_t regB = cmos_read(0x0B);

    if (!(regB & 0x04)) {
        sec  = bcd2bin(sec);
        min  = bcd2bin(min);
        hour = bcd2bin((uint8_t)(hour & 0x7F));
        day  = bcd2bin(day);
        mon  = bcd2bin(mon);
        year = bcd2bin(year);
    }

    if (!(regB & 0x02) && (hour & 0x80)) {
        hour = (uint8_t)(((hour & 0x7F) + 12) % 24);
    }

    if (mon < 1 || mon > 12 || day < 1 || day > 31 ||
        min > 59 || sec > 59 || hour > 23) {
        return 0;
    }

    uint32_t full_year = 2000u + year;

    uint64_t dias = 0;
    for (uint32_t y = 1970; y < full_year; y++) {
        int bis = ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0);
        dias += bis ? 366 : 365;
    }
    dias += dias_antes_mes[mon - 1];
    if (mon > 2 &&
        ((full_year % 4 == 0 && full_year % 100 != 0) || full_year % 400 == 0))
        dias++;
    dias += (day - 1);

    return dias * 86400ULL + (uint64_t)hour * 3600ULL +
           (uint64_t)min * 60ULL + (uint64_t)sec;
}

/* ============================================================================
   CALIBRACAO DO TSC CONTRA O RTC
   
   Mede quantos ciclos de TSC passam entre duas viradas de segundo do
   RTC. O RTC e independente do PIT, entao isso da a frequencia real.
   
   Deve ser chamada COM INTERRUPCOES ATIVAS e o sistema ja rodando.
   Bloqueante por ~1 segundo.
============================================================================ */

static uint8_t cmos_segundo(void) {
    cmos_wait_ready();
    uint8_t s = cmos_read(0x00);
    uint8_t b = cmos_read(0x0B);
    if (!(b & 0x04)) s = bcd2bin(s);
    return s;
}

void timer_calibrar_tsc(void) {
    /* alinha o inicio com uma virada de segundo */
    uint8_t s0 = cmos_segundo();
    uint64_t guarda;
    for (guarda = 0; guarda < 50000000ULL; guarda++) {
        if (cmos_segundo() != s0) break;
    }
    if (guarda >= 50000000ULL) return;

    uint64_t t_inicio = timer_rdtsc();
    uint8_t s1 = cmos_segundo();

    for (guarda = 0; guarda < 50000000ULL; guarda++) {
        if (cmos_segundo() != s1) break;
    }
    if (guarda >= 50000000ULL) return;

    uint64_t t_fim = timer_rdtsc();
    uint64_t ciclos = t_fim - t_inicio;

    /* sanidade: entre 100 MHz e 10 GHz */
    if (ciclos > 100000000ULL && ciclos < 10000000000ULL) {
        uint64_t flags;
        __asm__ volatile("pushfq\n\tpopq %0\n\tcli" : "=r"(flags) :: "memory");
        g_tsc_freq_est  = ciclos;
        g_tsc_calibrado = 1;
        if (flags & (1ULL << 9)) __asm__ volatile("sti");
        vga_print_string("\n[TIMER] TSC calibrado com sucesso.", 0, 39);
    } else {
        vga_print_string("\n[TIMER] Calibracao fora da faixa: descartada.", 0, 39);
    }
}

/* ============================================================================
   EXPORTACAO DAS ESTATISTICAS
============================================================================ */

void timer_get_stats(timer_stats_t* out) {
    if (!out) return;

    uint64_t flags;
    __asm__ volatile("pushfq\n\tpopq %0\n\tcli" : "=r"(flags) :: "memory");

    out->pit_freq_hz    = g_pit_freq;
    out->pit_divisor    = g_pit_divisor;
    out->tsc_freq_est   = g_tsc_freq_est;
    out->periodo_tsc    = (g_pit_freq > 0 && g_tsc_freq_est > 0)
                        ? (g_tsc_freq_est / g_pit_freq) : 0;

    out->ticks_total    = system_ticks;
    out->sched_calls    = g_sched_calls;

    out->tsc_boot       = g_tsc_boot;
    out->tsc_ultimo     = g_tsc_ultimo;
    out->interval_last  = g_int_last;
    out->interval_min   = (g_int_min == 0xFFFFFFFFFFFFFFFFULL) ? 0 : g_int_min;
    out->interval_max   = g_int_max;
    out->interval_soma  = g_int_soma;
    out->interval_n     = g_int_n;

    out->handler_last   = g_hdl_last;
    out->handler_min    = (g_hdl_min == 0xFFFFFFFFFFFFFFFFULL) ? 0 : g_hdl_min;
    out->handler_max    = g_hdl_max;
    out->handler_soma   = g_hdl_soma;

    out->ticks_perdidos = g_perdidos;
    out->ticks_duplos   = g_duplos;
    out->handler_longo  = g_hdl_longo;

    if (flags & (1ULL << 9)) __asm__ volatile("sti");
}

void timer_reset_stats(void) {
    uint64_t flags;
    __asm__ volatile("pushfq\n\tpopq %0\n\tcli" : "=r"(flags) :: "memory");

    g_int_last = 0;
    g_int_min  = 0xFFFFFFFFFFFFFFFFULL;
    g_int_max  = 0;
    g_int_soma = 0;
    g_int_n    = 0;

    g_hdl_last = 0;
    g_hdl_min  = 0xFFFFFFFFFFFFFFFFULL;
    g_hdl_max  = 0;
    g_hdl_soma = 0;

    g_perdidos  = 0;
    g_duplos    = 0;
    g_hdl_longo = 0;

    g_tsc_ultimo = timer_rdtsc();

    if (flags & (1ULL << 9)) __asm__ volatile("sti");
}
