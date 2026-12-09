/* ============================================================================
   LBF TIMER LAB v1.3 - Laboratorio de Timing e Precisao do Kernel
   
   [NOVO v1.3] AUTO-CALIBRACAO PERIODICA (botao CICLO)
   Comeca OFF. Cada clique avanca: OFF -> 10s -> 20s -> 30s -> 60s -> OFF.
   Quando ativo, dispara uma calibracao completa a cada N segundos e
   guarda o resultado no historico. Util para observar como a taxa se
   comporta ao abrir/fechar aplicativos, sem precisar clicar CALIBRAR.
   
   [NOVO v1.3] HISTORICO DE CALIBRACOES
   Guarda as ultimas 8 medicoes de taxa. Mostra minimo, maximo e media
   do periodo observado, revelando se a taxa oscila conforme a carga.
   
   [NOVO v1.3] BASELINE E DETECCAO DE REGRESSAO
   A primeira calibracao (ou tecla B) fixa uma referencia. Se a taxa
   cair mais de 20% ou os outliers saltarem, o app avisa. Serve para
   verificar cada etapa de alteracao do kernel sem lembrar os numeros.
   
   [NOVO v1.3] TAG DE BUILD NO RELATORIO
   O export inclui um identificador configuravel, para rastrear qual
   versao do kernel gerou cada arquivo TIMERLAB.TXT.
   
   MANTIDO DA v1.2
   - Taxa nominal dinamica lida do kernel
   - Jitter por mediana dos desvios, pico separado
   - Auto-escala do grafico, contador de outliers, estabilidade
   - Teste de sleep com 8 tempos e media de 5
============================================================================ */

#include "Runtime_sdk/sdk/libgui.h"
#include "../system/graphics.h"
#include "../gui/wm.h"
#include "../system/string.h"
#include "../system/liblib.h"
#include "../system/sysutils.h"
#include "Runtime_sdk/components/TOS_IPC.h"

void gui_draw_form(TForm* form);
void gui_render_form(TForm* form);
extern void events_process_mouse(int x, int y, int pressed, int button);
extern void* g_focused_control;

/* ============================================================================
   [1] CONFIGURACAO
============================================================================ */

#define APP_TITLE       "LBF Timer Lab v1.3"

/* Identificador desta sessao de testes. Altere a cada etapa do kernel
   para que o relatorio exportado fique rastreavel. */
#define BUILD_TAG       "BASE-1000Hz"

#define WIN_W           920
#define WIN_H           740

#define MSG_LEN         256
#define SERIE_LEN       200
#define SLEEP_CASES     8
#define HIST_LEN        8

#define CLICK_COOLDOWN  8
#define CLICK_QUIET     3

#define K_ESC           27
#define K_F5            133

/* --- Layout vertical --- */
#define LY_TOOLBAR      38
#define LY_SEC1         74
#define LY_CARDS        92
#define CARDS_H         66
#define LY_SEC2         172
#define LY_METRICS      190
#define LY_SEC3         276
#define LY_GRAPH        294
#define GRAPH_H         116
#define LY_SEC4         424
#define LY_SLEEP        442
#define SLEEP_H         92
#define LY_SEC5         548
#define LY_CALIB        566
#define CALIB_H         68
#define LY_LOG          646
#define LOG_H           56
#define LY_STATUS       714

#define MX              14
#define CONTENT_W       (WIN_W - MX*2)

/* --- Paleta --- */
#define C_JANELA        0xD8D8D8
#define C_FUNDO_SEC     0xECECEC
#define C_CARD          0xF4F4F4
#define C_BRANCO        0xFFFFFF
#define C_TEXTO         0x202020
#define C_TEXTO_FRACO   0x606060
#define C_TEXTO_MUTED   0x888888
#define C_BORDA_CLARA   0xFFFFFF
#define C_BORDA_ESCURA  0x909090
#define C_BORDA_MEDIA   0xB0B0B0
#define C_GRADE         0xD8D8D8

#define C_AZUL          0x1B4F8A
#define C_VERDE         0x1D7A3E
#define C_VERDE_CLARO   0x35B05F
#define C_AMBAR         0xC07800
#define C_VERMELHO      0xA32020
#define C_ROXO          0x6B3FA0
#define C_CIANO         0x1B7A8A

#define C_GRAF_FUNDO    0xFAFAFA
#define C_GRAF_LINHA    0x1B4F8A
#define C_GRAF_ALVO     0x1D7A3E

int my_app_slot = -1;
TGUIEnvironment MyApp;

static TGUIControl* BtnAtualizar = NULL;
static TGUIControl* BtnAuto      = NULL;
static TGUIControl* BtnCalibrar  = NULL;
static TGUIControl* BtnCiclo     = NULL;
static TGUIControl* BtnReset     = NULL;
static TGUIControl* BtnTeste     = NULL;
static TGUIControl* BtnExportar  = NULL;
static TGUIControl* BtnLimpar    = NULL;

static TGUIControl* MemoLog      = NULL;
static TGUIControl* LblStatus    = NULL;

/* ============================================================================
   [2] ESTADO
============================================================================ */

static sys_timer_stats_t g_st;
static bool     g_st_ok = false;

/* ---- Calibracao propria contra o RTC ---- */
static bool     g_cal_ok = false;
static bool     g_cal_rodando = false;
static uint64_t g_cal_ticks0 = 0;
static uint64_t g_cal_rtc0 = 0;
static uint32_t g_cal_seg_alvo = 10;
static uint32_t g_cal_seg_atual = 0;
static uint64_t g_taxa_x100 = 0;
static uint64_t g_periodo_real_us = 0;
static uint64_t g_tsc_freq_real = 0;

/* ---- AUTO-CICLO DE CALIBRACAO ----
   Opcoes em segundos. 0 = desligado. */
static const uint32_t g_ciclo_opcoes[] = { 0, 10, 20, 30, 60 };
#define CICLO_N_OPCOES  5
static int      g_ciclo_idx = 0;            /* comeca OFF */
static uint64_t g_ciclo_ultima_ms = 0;      /* quando disparou a ultima */
static uint32_t g_ciclo_contagem = 0;       /* quantas ja rodaram */

/* ---- HISTORICO DE TAXAS ---- */
static uint64_t g_hist_taxa[HIST_LEN];
static uint32_t g_hist_outliers[HIST_LEN];
static uint32_t g_hist_jitter[HIST_LEN];
static int      g_hist_n = 0;
static int      g_hist_head = 0;

/* ---- BASELINE PARA REGRESSAO ---- */
static bool     g_base_ok = false;
static uint64_t g_base_taxa = 0;
static uint32_t g_base_jitter = 0;
static uint32_t g_base_outliers = 0;
static bool     g_regressao = false;
static char     g_regressao_msg[128] = "";

/* Serie de desvios em decimos de percent */
static int      g_serie[SERIE_LEN];
static int      g_serie_n = 0;
static int      g_serie_head = 0;

/* Derivados */
static uint64_t g_int_medio = 0;
static uint64_t g_hdl_medio = 0;
static uint32_t g_jitter_pct = 0;
static uint32_t g_pico_pct = 0;
static uint32_t g_carga_pct = 0;
static uint32_t g_estabilidade = 0;
static uint32_t g_outliers = 0;

/* Teste de sleep */
static const uint32_t g_sleep_ms[SLEEP_CASES] = { 1, 5, 10, 16, 20, 50, 100, 200 };
static int64_t  g_sleep_real[SLEEP_CASES];
static int      g_sleep_idx = 0;
static bool     g_testando = false;
static uint32_t g_sleep_repeticoes = 5;
static int      g_sleep_rep_atual = 0;
static int64_t  g_sleep_acum = 0;

static bool     g_auto = true;
static uint32_t g_tick_cnt = 0;
static uint32_t g_intervalo = 30;
static uint32_t g_amostras = 0;
static uint64_t g_tick_base = 0;
static bool     g_escala_auto = true;

static char     g_status[MSG_LEN] = "Pronto.";

static void Flush_Grafico(void);
static void Set_Status(const char* m);
static void log_line(const char* m);
static void Cal_Iniciar(void);

/* ============================================================================
   [3] HELPERS
============================================================================ */

static void s_copy(char* o, size_t n, const char* i) {
    if (!o || n == 0) return;
    if (!i) i = "";
    strncpy(o, i, n-1); o[n-1] = '\0';
}
static void s_cat(char* o, size_t n, const char* i) {
    if (!o || n == 0 || !i) return;
    size_t u = strlen(o);
    if (u >= n-1) return;
    strncat(o, i, n-u-1); o[n-1] = '\0';
}
static void u64_cat(char* o, size_t n, uint64_t v) {
    char b[24]; itoa(v, b, 10); s_cat(o, n, b);
}
static void i64_cat(char* o, size_t n, int64_t v) {
    if (v < 0) { s_cat(o, n, "-"); u64_cat(o, n, (uint64_t)(-v)); }
    else u64_cat(o, n, (uint64_t)v);
}

static void Label_Set(TGUIControl* l, const char* t) {
    if (!l || !l->KernelHandle || !t) return;
    gui_set_prop((void*)l->KernelHandle, PROP_CAPTION, (uintptr_t)t);
}
static void Set_Status(const char* m) {
    s_copy(g_status, sizeof(g_status), m);
    Label_Set(LblStatus, g_status);
}
static int dentro(TGUIControl* c, int x, int y) {
    return c && x >= c->Left && x < (c->Left + c->Width) &&
                y >= c->Top  && y < (c->Top + c->Height);
}

static uint64_t nominal_hz(void) {
    return (g_st.pit_freq_hz > 0) ? g_st.pit_freq_hz : 100;
}
static uint64_t nominal_us(void) {
    uint64_t hz = nominal_hz();
    return (hz > 0) ? (1000000ULL / hz) : 10000;
}

/* Tempo em ms desde o boot, convertido pela frequencia real do PIT */
static uint64_t Agora_Ms(void) {
    return (get_system_ticks() * 1000ULL) / nominal_hz();
}

static void fmt_ciclos(char* o, size_t n, uint64_t ciclos) {
    o[0] = '\0';
    if (g_tsc_freq_real == 0) {
        u64_cat(o, n, ciclos);
        s_cat(o, n, " cyc");
        return;
    }
    uint64_t us;
    if (ciclos > 0xFFFFFFFFFFFFULL)
        us = (ciclos / g_tsc_freq_real) * 1000000ULL;
    else
        us = (ciclos * 1000000ULL) / g_tsc_freq_real;

    if (us >= 1000000) {
        u64_cat(o,n,us/1000000); s_cat(o,n,".");
        u64_cat(o,n,(us%1000000)/100000); s_cat(o,n," s");
    } else if (us >= 1000) {
        u64_cat(o,n,us/1000); s_cat(o,n,".");
        u64_cat(o,n,(us%1000)/100); s_cat(o,n," ms");
    } else {
        u64_cat(o,n,us); s_cat(o,n," us");
    }
}

static void fmt_hz(char* o, size_t n, uint64_t hz) {
    o[0] = '\0';
    if (hz >= 1000000000ULL) {
        u64_cat(o,n,hz/1000000000ULL); s_cat(o,n,".");
        u64_cat(o,n,(hz%1000000000ULL)/100000000ULL); s_cat(o,n," GHz");
    } else if (hz >= 1000000ULL) {
        u64_cat(o,n,hz/1000000ULL); s_cat(o,n,".");
        u64_cat(o,n,(hz%1000000ULL)/100000ULL); s_cat(o,n," MHz");
    } else if (hz >= 1000ULL) {
        u64_cat(o,n,hz/1000ULL); s_cat(o,n,".");
        u64_cat(o,n,(hz%1000ULL)/100ULL); s_cat(o,n," kHz");
    } else {
        u64_cat(o,n,hz); s_cat(o,n," Hz");
    }
}

static void fmt_us(char* o, size_t n, uint64_t us) {
    o[0] = '\0';
    if (us >= 1000) {
        u64_cat(o,n,us/1000); s_cat(o,n,".");
        u64_cat(o,n,(us%1000)/100); s_cat(o,n," ms");
    } else {
        u64_cat(o,n,us); s_cat(o,n," us");
    }
}

/* Formata taxa x100 como "NNN.NN" */
static void fmt_taxa(char* o, size_t n, uint64_t x100) {
    o[0] = '\0';
    u64_cat(o,n,x100/100); s_cat(o,n,".");
    uint64_t d = x100%100;
    if (d<10) s_cat(o,n,"0");
    u64_cat(o,n,d);
}

static uint64_t rtc_segundos(void) {
    rtc_time_t t;
    if (!sys_get_rtc(&t)) return 0;
    return (uint64_t)t.hour*3600 + (uint64_t)t.min*60 + t.sec;
}

/* ============================================================================
   [4] LOG
============================================================================ */

static void log_raw(const char* m) {
    char b[600];
    s_copy(b,sizeof(b),m); s_cat(b,sizeof(b),"\n");
    if (MemoLog) GUI_Memo_AddStr(MemoLog,b);
}
static void log_line(const char* m) {
    uint64_t seg = (get_system_ticks() - g_tick_base) / nominal_hz();
    char b[600];
    s_copy(b,sizeof(b),"[");
    u64_cat(b,sizeof(b),seg/60); s_cat(b,sizeof(b),":");
    uint64_t ss=seg%60;
    if (ss<10) s_cat(b,sizeof(b),"0");
    u64_cat(b,sizeof(b),ss); s_cat(b,sizeof(b),"] ");
    s_cat(b,sizeof(b),m);
    log_raw(b);
}
static void log_clear(void) { if (MemoLog) GUI_Memo_Clear(MemoLog); }

/* ============================================================================
   [5] HISTORICO E BASELINE
============================================================================ */

static void Hist_Push(uint64_t taxa, uint32_t jitter, uint32_t outl) {
    g_hist_taxa[g_hist_head] = taxa;
    g_hist_jitter[g_hist_head] = jitter;
    g_hist_outliers[g_hist_head] = outl;
    g_hist_head = (g_hist_head+1)%HIST_LEN;
    if (g_hist_n < HIST_LEN) g_hist_n++;
}

static void Hist_Stats(uint64_t* mn, uint64_t* mx, uint64_t* med) {
    *mn = 0; *mx = 0; *med = 0;
    if (g_hist_n == 0) return;
    uint64_t soma = 0;
    *mn = 0xFFFFFFFFFFFFFFFFULL;
    for (int i=0;i<g_hist_n;i++) {
        uint64_t v = g_hist_taxa[i];
        if (v < *mn) *mn = v;
        if (v > *mx) *mx = v;
        soma += v;
    }
    *med = soma / (uint64_t)g_hist_n;
}

static void Base_Fixar(void) {
    if (!g_cal_ok) { Set_Status("Calibre antes de fixar baseline."); return; }
    g_base_ok = true;
    g_base_taxa = g_taxa_x100;
    g_base_jitter = g_jitter_pct;
    g_base_outliers = g_outliers;
    g_regressao = false;
    g_regressao_msg[0] = '\0';

    char m[MSG_LEN], v[32];
    s_copy(m,sizeof(m),"BASELINE fixada: ");
    fmt_taxa(v,sizeof(v),g_base_taxa); s_cat(m,sizeof(m),v);
    s_cat(m,sizeof(m)," Hz, jitter ");
    u64_cat(m,sizeof(m),g_base_jitter/10); s_cat(m,sizeof(m),"%");
    log_line(m);
    Set_Status("Baseline registrada. Regressoes serao avisadas.");
}

static void Base_Verificar(void) {
    if (!g_base_ok || !g_cal_ok) return;

    g_regressao = false;
    g_regressao_msg[0] = '\0';

    /* queda de taxa maior que 20% */
    if (g_taxa_x100 < g_base_taxa) {
        uint64_t queda = g_base_taxa - g_taxa_x100;
        uint64_t pct = (queda*100ULL)/g_base_taxa;
        if (pct > 20) {
            g_regressao = true;
            s_copy(g_regressao_msg,sizeof(g_regressao_msg),"taxa caiu ");
            u64_cat(g_regressao_msg,sizeof(g_regressao_msg),pct);
            s_cat(g_regressao_msg,sizeof(g_regressao_msg),"% vs baseline");
        }
    }

    /* salto de outliers */
    if (!g_regressao && g_outliers > g_base_outliers + 20) {
        g_regressao = true;
        s_copy(g_regressao_msg,sizeof(g_regressao_msg),"outliers saltaram de ");
        u64_cat(g_regressao_msg,sizeof(g_regressao_msg),g_base_outliers);
        s_cat(g_regressao_msg,sizeof(g_regressao_msg)," para ");
        u64_cat(g_regressao_msg,sizeof(g_regressao_msg),g_outliers);
    }

    /* jitter dobrou */
    if (!g_regressao && g_base_jitter > 0 && g_jitter_pct > g_base_jitter*2) {
        g_regressao = true;
        s_copy(g_regressao_msg,sizeof(g_regressao_msg),"jitter dobrou vs baseline");
    }

    if (g_regressao) {
        char m[MSG_LEN];
        s_copy(m,sizeof(m),"REGRESSAO DETECTADA: ");
        s_cat(m,sizeof(m),g_regressao_msg);
        log_line(m);
    }
}

/* ============================================================================
   [6] CALIBRACAO
============================================================================ */

static void Cal_Iniciar(void) {
    if (g_cal_rodando) return;
    uint64_t r = rtc_segundos();
    if (r == 0) { Set_Status("RTC indisponivel."); return; }

    g_cal_rtc0 = r;
    g_cal_ticks0 = get_system_ticks();
    g_cal_seg_atual = 0;
    g_cal_rodando = true;
    g_cal_ok = false;

    char m[MSG_LEN];
    s_copy(m,sizeof(m),"Calibrando por ");
    u64_cat(m,sizeof(m),g_cal_seg_alvo);
    s_cat(m,sizeof(m),"s  (nominal ");
    u64_cat(m,sizeof(m),nominal_hz());
    s_cat(m,sizeof(m)," Hz)");
    log_line(m);
    Set_Status("Calibracao em andamento...");
}

static void Cal_Passo(void) {
    if (!g_cal_rodando) return;

    uint64_t r = rtc_segundos();
    if (r == 0) return;

    int64_t ds = (int64_t)r - (int64_t)g_cal_rtc0;
    if (ds < 0) ds += 86400;
    g_cal_seg_atual = (uint32_t)ds;
    if (ds < (int64_t)g_cal_seg_alvo) return;

    uint64_t dt = get_system_ticks() - g_cal_ticks0;
    if (ds <= 0 || dt == 0) { g_cal_rodando=false; return; }

    g_taxa_x100 = (dt * 100ULL) / (uint64_t)ds;
    g_periodo_real_us = (g_taxa_x100 > 0) ? (100000000ULL / g_taxa_x100) : 0;

    if (g_int_medio > 0)
        g_tsc_freq_real = (g_int_medio * g_taxa_x100) / 100ULL;

    g_cal_ok = true;
    g_cal_rodando = false;
    g_ciclo_ultima_ms = Agora_Ms();
    g_ciclo_contagem++;

    char m[MSG_LEN], v[32];
    s_copy(m,sizeof(m),"CALIBRADO #");
    u64_cat(m,sizeof(m),g_ciclo_contagem);
    s_cat(m,sizeof(m),": ");
    fmt_taxa(v,sizeof(v),g_taxa_x100); s_cat(m,sizeof(m),v);
    s_cat(m,sizeof(m)," Hz reais  vs  ");
    u64_cat(m,sizeof(m),nominal_hz());
    s_cat(m,sizeof(m)," nominais");
    log_line(m);

    s_copy(m,sizeof(m),"  periodo ");
    fmt_us(v,sizeof(v),g_periodo_real_us); s_cat(m,sizeof(m),v);
    s_cat(m,sizeof(m),"  |  TSC ");
    fmt_hz(v,sizeof(v),g_tsc_freq_real); s_cat(m,sizeof(m),v);
    log_line(m);

    uint64_t nom_x100 = nominal_hz()*100ULL;
    uint64_t desvio = (g_taxa_x100>nom_x100) ? (g_taxa_x100-nom_x100)
                                            : (nom_x100-g_taxa_x100);
    uint64_t pct = (nom_x100>0) ? (desvio*100ULL/nom_x100) : 0;

    if (pct <= 2)       log_line("  DIAGNOSTICO: dentro de 2% do nominal. OK.");
    else if (pct <= 10) log_line("  DIAGNOSTICO: desvio ate 10%. Aceitavel.");
    else if (pct <= 30) log_line("  DIAGNOSTICO: desvio significativo.");
    else                log_line("  DIAGNOSTICO: taxa muito fora do nominal.");

    /* guarda no historico e verifica regressao */
    Hist_Push(g_taxa_x100, g_jitter_pct, g_outliers);
    if (!g_base_ok) Base_Fixar();
    else Base_Verificar();

    Set_Status(g_regressao ? "ATENCAO: regressao detectada!" : "Calibracao concluida.");
    g_serie_n=0; g_serie_head=0;
    g_outliers=0;
}

/* Dispara calibracao automatica se o ciclo estiver ativo */
static void Ciclo_Verificar(void) {
    uint32_t intervalo = g_ciclo_opcoes[g_ciclo_idx];
    if (intervalo == 0) return;
    if (g_cal_rodando || g_testando) return;

    uint64_t agora = Agora_Ms();
    if (g_ciclo_ultima_ms == 0) {
        /* primeira vez: dispara imediatamente */
        Cal_Iniciar();
        return;
    }
    if ((agora - g_ciclo_ultima_ms) >= (uint64_t)intervalo*1000ULL) {
        Cal_Iniciar();
    }
}

/* ============================================================================
   [7] COLETA E ANALISE
============================================================================ */

static void Serie_Push(int v) {
    g_serie[g_serie_head]=v;
    g_serie_head=(g_serie_head+1)%SERIE_LEN;
    if (g_serie_n<SERIE_LEN) g_serie_n++;
}
static int Serie_Get(int i) {
    if (i<0||i>=g_serie_n) return 0;
    int start=(g_serie_n<SERIE_LEN)?0:g_serie_head;
    return g_serie[(start+i)%SERIE_LEN];
}

static uint32_t Serie_MedianaAbs(void) {
    if (g_serie_n < 3) return 0;
    int tmp[SERIE_LEN];
    for (int i=0;i<g_serie_n;i++) {
        int v=Serie_Get(i);
        tmp[i]=(v<0)?-v:v;
    }
    for (int i=1;i<g_serie_n;i++) {
        int k=tmp[i], j=i-1;
        while (j>=0 && tmp[j]>k) { tmp[j+1]=tmp[j]; j--; }
        tmp[j+1]=k;
    }
    return (uint32_t)tmp[g_serie_n/2];
}

static void Coletar(bool registrar) {
    int rc = sys_timer_stats(&g_st);
    g_st_ok = (rc==0);
    if (!g_st_ok) { Set_Status("SYS_TIMER_STATS falhou."); return; }

    g_amostras++;

    g_int_medio = (g_st.interval_n>0) ? (g_st.interval_soma/g_st.interval_n) : 0;
    g_hdl_medio = (g_st.interval_n>0) ? (g_st.handler_soma/g_st.interval_n) : 0;

    if (g_cal_ok && g_int_medio>0 && g_taxa_x100>0)
        g_tsc_freq_real = (g_int_medio*g_taxa_x100)/100ULL;

    if (g_int_medio>0) {
        uint64_t c = (g_hdl_medio*100ULL)/g_int_medio;
        g_carga_pct = (c>100)?100:(uint32_t)c;
    } else g_carga_pct=0;

    if (g_int_medio>0 && g_st.interval_last>0) {
        int64_t dif=(int64_t)g_st.interval_last-(int64_t)g_int_medio;
        int64_t dv=(dif*1000LL)/(int64_t)g_int_medio;
        if (dv>1000 || dv<-1000) g_outliers++;
        if (dv>1000) dv=1000;
        if (dv<-1000) dv=-1000;
        Serie_Push((int)dv);
    }

    g_jitter_pct = Serie_MedianaAbs();

    {
        uint32_t mx=0;
        for (int i=0;i<g_serie_n;i++) {
            int v=Serie_Get(i); uint32_t a=(v<0)?(uint32_t)(-v):(uint32_t)v;
            if (a>mx) mx=a;
        }
        g_pico_pct=mx;
    }

    {
        uint32_t dentro5=0;
        for (int i=0;i<g_serie_n;i++) {
            int v=Serie_Get(i); int a=(v<0)?-v:v;
            if (a<=50) dentro5++;
        }
        g_estabilidade = (g_serie_n>0) ? (dentro5*100U/(uint32_t)g_serie_n) : 0;
    }

    if (registrar) {
        char m[MSG_LEN], v[32];
        s_copy(m,sizeof(m),"#"); u64_cat(m,sizeof(m),g_amostras);
        s_cat(m,sizeof(m)," ticks="); u64_cat(m,sizeof(m),g_st.ticks_total);
        s_cat(m,sizeof(m)," int="); fmt_ciclos(v,sizeof(v),g_st.interval_last);
        s_cat(m,sizeof(m),v);
        s_cat(m,sizeof(m)," hdl="); fmt_ciclos(v,sizeof(v),g_st.handler_last);
        s_cat(m,sizeof(m),v);
        s_cat(m,sizeof(m)," carga="); u64_cat(m,sizeof(m),g_carga_pct);
        s_cat(m,sizeof(m),"%");
        log_line(m);
    }
}

/* ============================================================================
   [8] TESTE DE SLEEP
============================================================================ */

static void Teste_Iniciar(void) {
    if (g_testando) return;
    for (int i=0;i<SLEEP_CASES;i++) g_sleep_real[i]=-1;
    g_sleep_idx=0; g_sleep_rep_atual=0; g_sleep_acum=0;
    g_testando=true;
    log_line("--- TESTE DE PRECISAO DO sys_sleep ---");
    Set_Status("Teste em andamento...");
}

static void Teste_Passo(void) {
    if (!g_testando) return;
    if (g_sleep_idx>=SLEEP_CASES) {
        g_testando=false;
        log_line("Teste concluido.");
        Set_Status("Teste de sleep concluido.");
        return;
    }

    uint32_t pedido=g_sleep_ms[g_sleep_idx];
    uint64_t t0=get_system_ticks();
    sys_sleep(pedido);
    uint64_t t1=get_system_ticks();
    uint64_t ticks=t1-t0;

    int64_t real_us;
    if (g_cal_ok && g_periodo_real_us>0)
        real_us=(int64_t)ticks*(int64_t)g_periodo_real_us;
    else
        real_us=(int64_t)ticks*(int64_t)nominal_us();

    g_sleep_acum+=real_us;
    g_sleep_rep_atual++;

    if (g_sleep_rep_atual>=(int)g_sleep_repeticoes) {
        int64_t medio=g_sleep_acum/(int64_t)g_sleep_repeticoes;
        g_sleep_real[g_sleep_idx]=medio;

        char m[MSG_LEN];
        s_copy(m,sizeof(m),"  pediu "); u64_cat(m,sizeof(m),pedido);
        s_cat(m,sizeof(m)," ms -> dormiu "); i64_cat(m,sizeof(m),medio/1000);
        s_cat(m,sizeof(m)," ms ("); u64_cat(m,sizeof(m),ticks);
        s_cat(m,sizeof(m)," ticks)");
        int64_t erro=medio-(int64_t)pedido*1000;
        if (erro!=0) {
            s_cat(m,sizeof(m)," erro ");
            if (erro>0) s_cat(m,sizeof(m),"+");
            i64_cat(m,sizeof(m),erro/1000); s_cat(m,sizeof(m)," ms");
        }
        log_line(m);

        g_sleep_idx++; g_sleep_rep_atual=0; g_sleep_acum=0;
    }
}

/* ============================================================================
   [9] DESENHO
============================================================================ */

static void Ret(int x,int y,int w,int h,uint32_t c){ if(w>0&&h>0) sys_draw_rect(x,y,w,h,c); }
static void Moldura(int x,int y,int w,int h){
    Ret(x,y,w,1,C_BORDA_CLARA); Ret(x,y,1,h,C_BORDA_CLARA);
    Ret(x,y+h-1,w,1,C_BORDA_ESCURA); Ret(x+w-1,y,1,h,C_BORDA_ESCURA);
}
static void Contorno(int x,int y,int w,int h,uint32_t c){
    Ret(x,y,w,1,c); Ret(x,y+h-1,w,1,c); Ret(x,y,1,h,c); Ret(x+w-1,y,1,h,c);
}
static void Texto(int x,int y,const char* s,uint32_t c,int sc){ sys_draw_string(x,y,(char*)s,c,sc); }
static int TextoW(const char* s,int sc){ return (int)strlen(s)*8*sc; }
static void TextoCentro(int cx,int y,const char* s,uint32_t c,int sc){ Texto(cx-TextoW(s,sc)/2,y,s,c,sc); }
static void TextoDir(int rx,int y,const char* s,uint32_t c,int sc){ Texto(rx-TextoW(s,sc),y,s,c,sc); }
static void Secao(int y,const char* tit,const char* nota){
    Ret(MX,y,CONTENT_W,16,C_FUNDO_SEC);
    Texto(MX+4,y+4,tit,C_TEXTO,1);
    if(nota&&nota[0]) TextoDir(MX+CONTENT_W-4,y+4,nota,C_TEXTO_MUTED,1);
    Ret(MX,y+16,CONTENT_W,1,C_BORDA_MEDIA);
}

static void Card(int x,int y,int w,int h,const char* tit,const char* val,
                 const char* sub,uint32_t cv,uint32_t cf){
    Ret(x,y,w,h,C_CARD); Moldura(x,y,w,h);
    Ret(x+1,y+1,w-2,3,cf);
    Texto(x+10,y+11,tit,C_TEXTO_FRACO,1);
    Texto(x+10,y+27,val,cv,2);
    if(sub&&sub[0]) Texto(x+10,y+h-15,sub,C_TEXTO_MUTED,1);
}

static void Desenhar_Cards(void) {
    int gap=10, cw=(CONTENT_W-gap*3)/4;
    char v[40], sub[72];
    uint64_t nom = nominal_hz();

    /* 1. Taxa */
    if (g_cal_ok) {
        fmt_taxa(v,sizeof(v),g_taxa_x100); s_cat(v,sizeof(v)," Hz");
        uint64_t nx=nom*100ULL;
        uint64_t dif=(g_taxa_x100>nx)?(g_taxa_x100-nx):(nx-g_taxa_x100);
        uint64_t pc=(nx>0)?(dif*100ULL/nx):0;
        uint32_t ct=(pc>30)?C_VERMELHO:((pc>10)?C_AMBAR:C_VERDE);
        s_copy(sub,sizeof(sub),"nominal ");
        u64_cat(sub,sizeof(sub),nom); s_cat(sub,sizeof(sub)," Hz");
        Card(MX,LY_CARDS,cw,CARDS_H,"TAXA REAL",v,sub,ct,ct);
    } else {
        fmt_hz(v,sizeof(v),nom);
        s_copy(sub,sizeof(sub),"nominal - calibre!");
        Card(MX,LY_CARDS,cw,CARDS_H,"TAXA NOMINAL",v,sub,C_TEXTO_MUTED,C_AMBAR);
    }

    /* 2. Periodo */
    if (g_cal_ok && g_periodo_real_us>0) {
        fmt_us(v,sizeof(v),g_periodo_real_us);
        s_copy(sub,sizeof(sub),"nominal ");
        char t[24]; fmt_us(t,sizeof(t),nominal_us());
        s_cat(sub,sizeof(sub),t);
        Card(MX+cw+gap,LY_CARDS,cw,CARDS_H,"PERIODO REAL",v,sub,C_CIANO,C_CIANO);
    } else {
        fmt_us(v,sizeof(v),nominal_us());
        s_copy(sub,sizeof(sub),"nao verificado");
        Card(MX+cw+gap,LY_CARDS,cw,CARDS_H,"PERIODO NOMINAL",v,sub,C_TEXTO_MUTED,C_AMBAR);
    }

    /* 3. Jitter */
    s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),g_jitter_pct/10);
    s_cat(v,sizeof(v),"."); u64_cat(v,sizeof(v),g_jitter_pct%10);
    s_cat(v,sizeof(v),"%");
    uint32_t cj=(g_jitter_pct>200)?C_VERMELHO:((g_jitter_pct>50)?C_AMBAR:C_VERDE);
    s_copy(sub,sizeof(sub),"mediana  pico ");
    u64_cat(sub,sizeof(sub),g_pico_pct/10); s_cat(sub,sizeof(sub),"%");
    Card(MX+(cw+gap)*2,LY_CARDS,cw,CARDS_H,"JITTER",v,sub,cj,cj);

    /* 4. Estabilidade */
    s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),g_estabilidade); s_cat(v,sizeof(v),"%");
    uint32_t ce=(g_estabilidade<50)?C_VERMELHO:((g_estabilidade<80)?C_AMBAR:C_VERDE);
    s_copy(sub,sizeof(sub),"dentro de 5%");
    Card(MX+(cw+gap)*3,LY_CARDS,cw,CARDS_H,"ESTABILIDADE",v,sub,ce,ce);
}

static void Linha_M(int x,int y,int w,const char* r,const char* v,uint32_t c){
    Texto(x,y,r,C_TEXTO_FRACO,1); TextoDir(x+w,y,v,c,1);
}

static void Desenhar_Metricas(void) {
    int y0=LY_METRICS, colw=(CONTENT_W-20)/3;
    char v[40];
    int x=MX+4, yy=y0;

    Texto(x,yy,"INTERVALO ENTRE IRQs",C_TEXTO,1); yy+=16;
    fmt_ciclos(v,sizeof(v),g_st.interval_min);
    Linha_M(x,yy,colw,"minimo",v,C_VERDE); yy+=13;
    fmt_ciclos(v,sizeof(v),g_int_medio);
    Linha_M(x,yy,colw,"medio",v,C_TEXTO); yy+=13;
    fmt_ciclos(v,sizeof(v),g_st.interval_max);
    Linha_M(x,yy,colw,"maximo",v,C_AMBAR); yy+=13;
    fmt_ciclos(v,sizeof(v),g_st.interval_last);
    Linha_M(x,yy,colw,"ultimo",v,C_TEXTO_FRACO);

    x=MX+colw+14; yy=y0;
    Texto(x,yy,"CUSTO DA INSTRUMENTACAO",C_TEXTO,1); yy+=16;
    fmt_ciclos(v,sizeof(v),g_st.handler_min);
    Linha_M(x,yy,colw,"minimo",v,C_VERDE); yy+=13;
    fmt_ciclos(v,sizeof(v),g_hdl_medio);
    Linha_M(x,yy,colw,"medio",v,C_TEXTO); yy+=13;
    fmt_ciclos(v,sizeof(v),g_st.handler_max);
    Linha_M(x,yy,colw,"maximo",v,C_AMBAR); yy+=13;
    s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),g_carga_pct); s_cat(v,sizeof(v),"%");
    Linha_M(x,yy,colw,"carga do periodo",v,
                  (g_carga_pct>50)?C_VERMELHO:((g_carga_pct>25)?C_AMBAR:C_VERDE));

    x=MX+(colw+14)*2; yy=y0;
    Texto(x,yy,"CONTADORES",C_TEXTO,1); yy+=16;
    s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),g_st.ticks_total);
    Linha_M(x,yy,colw,"ticks totais",v,C_TEXTO); yy+=13;
    s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),g_st.sched_calls);
    Linha_M(x,yy,colw,"chamadas sched",v,C_TEXTO_FRACO); yy+=13;
    s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),g_outliers);
    Linha_M(x,yy,colw,"outliers (>100%)",v,g_outliers?C_AMBAR:C_VERDE); yy+=13;
    if (g_tsc_freq_real>0) {
        fmt_hz(v,sizeof(v),g_tsc_freq_real);
        Linha_M(x,yy,colw,"TSC calibrado",v,C_VERDE);
    } else {
        fmt_hz(v,sizeof(v),g_st.tsc_freq_est);
        Linha_M(x,yy,colw,"TSC estimado",v,C_AMBAR);
    }
}

static void Desenhar_Grafico(void) {
    int gx=MX,gy=LY_GRAPH,gw=CONTENT_W,gh=GRAPH_H;
    int padl=56,padr=12,padt=10,padb=18;
    int px=gx+padl,py=gy+padt,pw=gw-padl-padr,ph=gh-padt-padb;

    Ret(gx,gy,gw,gh,C_GRAF_FUNDO);
    Contorno(gx,gy,gw,gh,C_BORDA_ESCURA);

    if (g_serie_n<2) {
        TextoCentro(gx+gw/2,gy+gh/2-4,"coletando amostras...",C_TEXTO_MUTED,1);
        return;
    }

    int faixa=200;
    if (g_escala_auto) {
        uint32_t p=g_pico_pct;
        if (p<=50) faixa=50;
        else if (p<=100) faixa=100;
        else if (p<=200) faixa=200;
        else if (p<=500) faixa=500;
        else faixa=1000;
    }
    int meio=py+ph/2;

    for (int k=-2;k<=2;k++) {
        int yy=meio-(ph/2*k)/2;
        Ret(px,yy,pw,1,(k==0)?C_GRAF_ALVO:C_GRADE);
        int val=(faixa*k)/2;
        char lb[20]; lb[0]='\0';
        if(val>0) s_cat(lb,sizeof(lb),"+");
        i64_cat(lb,sizeof(lb),val/10);
        s_cat(lb,sizeof(lb),"%");
        TextoDir(px-6,yy-4,lb,(k==0)?C_VERDE:C_TEXTO_MUTED,1);
    }
    for (int xx=px;xx<px+pw;xx+=4) Ret(xx,meio,2,1,C_VERDE_CLARO);

    int prev_x=0,prev_y=0;
    for (int i=0;i<g_serie_n;i++) {
        int d=Serie_Get(i);
        if(d>faixa)d=faixa; if(d<-faixa)d=-faixa;
        int xx=px+(pw*i)/(g_serie_n-1);
        int yy=meio-(ph/2*d)/faixa;
        if(i>0){
            int dx=xx-prev_x,dy=yy-prev_y;
            int passos=(dx<0?-dx:dx), ady=(dy<0?-dy:dy);
            if(ady>passos)passos=ady;
            if(passos<1)passos=1;
            int ad=(d<0)?-d:d;
            uint32_t cl=(ad>200)?C_VERMELHO:((ad>50)?C_AMBAR:C_GRAF_LINHA);
            for(int s=0;s<=passos;s++){
                int lx=prev_x+dx*s/passos, ly=prev_y+dy*s/passos;
                Ret(lx,ly,1,1,cl);
            }
        }
        prev_x=xx; prev_y=yy;
    }
    {
        int d=Serie_Get(g_serie_n-1);
        if(d>faixa)d=faixa; if(d<-faixa)d=-faixa;
        int yy=meio-(ph/2*d)/faixa;
        Ret(px+pw-4,yy-3,7,7,C_VERDE);
        Ret(px+pw-3,yy-2,5,5,C_VERDE_CLARO);
    }

    char lb[64];
    s_copy(lb,sizeof(lb),"desvio da media  |  escala ");
    i64_cat(lb,sizeof(lb),faixa/10); s_cat(lb,sizeof(lb),"%");
    if(g_escala_auto) s_cat(lb,sizeof(lb)," auto");
    Texto(px,py+ph+5,lb,C_TEXTO_MUTED,1);

    s_copy(lb,sizeof(lb),"");
    u64_cat(lb,sizeof(lb),g_serie_n); s_cat(lb,sizeof(lb)," amostras");
    TextoDir(px+pw,py+ph+5,lb,C_TEXTO_MUTED,1);
}

static void Desenhar_Sleep(void) {
    int x0=MX+4,y0=LY_SLEEP,colw=(CONTENT_W-8)/SLEEP_CASES;
    Texto(x0,y0,"PRECISAO DO sys_sleep  (media de 5)",C_TEXTO,1);
    if(g_testando){
        char b[48]; s_copy(b,sizeof(b),"testando ");
        u64_cat(b,sizeof(b),g_sleep_ms[g_sleep_idx]); s_cat(b,sizeof(b)," ms...");
        TextoDir(MX+CONTENT_W-4,y0,b,C_AMBAR,1);
    } else if (g_cal_ok) {
        TextoDir(MX+CONTENT_W-4,y0,"periodo calibrado",C_VERDE,1);
    } else {
        char b[48]; s_copy(b,sizeof(b),"periodo nominal ");
        u64_cat(b,sizeof(b),nominal_us()/1000); s_cat(b,sizeof(b)," ms");
        TextoDir(MX+CONTENT_W-4,y0,b,C_AMBAR,1);
    }

    int yc=y0+20;
    for(int i=0;i<SLEEP_CASES;i++){
        int cx=x0+i*colw, cw=colw-6;
        Ret(cx,yc,cw,SLEEP_H-26,C_CARD);
        Contorno(cx,yc,cw,SLEEP_H-26,C_BORDA_MEDIA);
        char b[32];
        s_copy(b,sizeof(b),""); u64_cat(b,sizeof(b),g_sleep_ms[i]); s_cat(b,sizeof(b)," ms");
        TextoCentro(cx+cw/2,yc+5,b,C_TEXTO_FRACO,1);
        if(g_sleep_real[i]<0){
            TextoCentro(cx+cw/2,yc+24,"--",C_TEXTO_MUTED,1);
        } else {
            int64_t real_ms=g_sleep_real[i]/1000;
            int64_t erro=real_ms-(int64_t)g_sleep_ms[i];
            int64_t ae=erro<0?-erro:erro;
            s_copy(b,sizeof(b),""); i64_cat(b,sizeof(b),real_ms); s_cat(b,sizeof(b)," ms");
            uint32_t cr=(ae>10)?C_VERMELHO:((ae>2)?C_AMBAR:C_VERDE);
            TextoCentro(cx+cw/2,yc+22,b,cr,1);
            s_copy(b,sizeof(b),"");
            if(erro>0)s_cat(b,sizeof(b),"+");
            i64_cat(b,sizeof(b),erro); s_cat(b,sizeof(b)," ms");
            TextoCentro(cx+cw/2,yc+40,b,cr,1);
            int bw=cw-12, be=(int)((ae*bw)/50);
            if(be>bw)be=bw;
            Ret(cx+6,yc+SLEEP_H-34,bw,4,0xE0E0E0);
            if(be>0)Ret(cx+6,yc+SLEEP_H-34,be,4,cr);
        }
    }
}

static void Desenhar_Calibracao(void) {
    int y=LY_CALIB;
    char b[220], v[32];

    Ret(MX,y,CONTENT_W,CALIB_H,C_CARD);
    Contorno(MX,y,CONTENT_W,CALIB_H,C_BORDA_MEDIA);

    if (g_cal_rodando) {
        s_copy(b,sizeof(b),"CALIBRANDO: ");
        u64_cat(b,sizeof(b),g_cal_seg_atual); s_cat(b,sizeof(b)," / ");
        u64_cat(b,sizeof(b),g_cal_seg_alvo);
        s_cat(b,sizeof(b)," segundos do RTC...");
        Texto(MX+10,y+8,b,C_AMBAR,1);
        int bw=CONTENT_W-20;
        Ret(MX+10,y+26,bw,8,0xE0E0E0);
        int bp=(int)((uint64_t)bw*g_cal_seg_atual/g_cal_seg_alvo);
        if(bp>bw)bp=bw;
        if(bp>0)Ret(MX+10,y+26,bp,8,C_AMBAR);
    } else if (g_cal_ok) {
        s_copy(b,sizeof(b),"CALIBRADO  |  real ");
        fmt_taxa(v,sizeof(v),g_taxa_x100); s_cat(b,sizeof(b),v);
        s_cat(b,sizeof(b)," Hz  |  nominal ");
        u64_cat(b,sizeof(b),nominal_hz()); s_cat(b,sizeof(b)," Hz  |  periodo ");
        fmt_us(v,sizeof(v),g_periodo_real_us); s_cat(b,sizeof(b),v);
        s_cat(b,sizeof(b),"  |  divisor ");
        u64_cat(b,sizeof(b),g_st.pit_divisor);
        Texto(MX+10,y+6,b,C_VERDE,1);

        s_copy(b,sizeof(b),"TSC app ");
        fmt_hz(v,sizeof(v),g_tsc_freq_real); s_cat(b,sizeof(b),v);
        s_cat(b,sizeof(b),"  |  kernel ");
        fmt_hz(v,sizeof(v),g_st.tsc_freq_est); s_cat(b,sizeof(b),v);
        s_cat(b,sizeof(b),"  |  perdidos ");
        u64_cat(b,sizeof(b),g_st.ticks_perdidos);
        s_cat(b,sizeof(b),"  duplos ");
        u64_cat(b,sizeof(b),g_st.ticks_duplos);
        Texto(MX+10,y+22,b,C_TEXTO_FRACO,1);
    } else {
        Texto(MX+10,y+8,"NAO CALIBRADO - conversoes usam valores nominais.",C_VERMELHO,1);
        Texto(MX+10,y+24,"Clique CALIBRAR (C) ou ative o CICLO automatico.",C_TEXTO_FRACO,1);
    }

    /* --- linha de historico e baseline --- */
    {
        uint64_t mn,mx,med;
        Hist_Stats(&mn,&mx,&med);
        s_copy(b,sizeof(b),"HISTORICO (");
        u64_cat(b,sizeof(b),g_hist_n); s_cat(b,sizeof(b),"): ");
        if (g_hist_n>0) {
            s_cat(b,sizeof(b),"min ");
            fmt_taxa(v,sizeof(v),mn); s_cat(b,sizeof(b),v);
            s_cat(b,sizeof(b),"  med ");
            fmt_taxa(v,sizeof(v),med); s_cat(b,sizeof(b),v);
            s_cat(b,sizeof(b),"  max ");
            fmt_taxa(v,sizeof(v),mx); s_cat(b,sizeof(b),v);
            s_cat(b,sizeof(b)," Hz");
        } else s_cat(b,sizeof(b),"sem medicoes ainda");
        Texto(MX+10,y+40,b,C_TEXTO_MUTED,1);
    }

    /* --- estado do ciclo e regressao, alinhados a direita --- */
    {
        uint32_t interv = g_ciclo_opcoes[g_ciclo_idx];
        s_copy(b,sizeof(b),"CICLO: ");
        if (interv==0) s_cat(b,sizeof(b),"OFF");
        else {
            u64_cat(b,sizeof(b),interv); s_cat(b,sizeof(b),"s");
            if (g_cal_ok && !g_cal_rodando) {
                uint64_t resta = (uint64_t)interv*1000ULL - (Agora_Ms()-g_ciclo_ultima_ms);
                if (resta > (uint64_t)interv*1000ULL) resta = 0;
                s_cat(b,sizeof(b),"  proxima em ");
                u64_cat(b,sizeof(b),(resta+999)/1000); s_cat(b,sizeof(b),"s");
            }
        }
        TextoDir(MX+CONTENT_W-10,y+40,b,interv?C_CIANO:C_TEXTO_MUTED,1);
    }

    if (g_base_ok) {
        s_copy(b,sizeof(b),"BASELINE ");
        fmt_taxa(v,sizeof(v),g_base_taxa); s_cat(b,sizeof(b),v);
        s_cat(b,sizeof(b)," Hz");
        if (g_regressao) {
            s_cat(b,sizeof(b),"  REGRESSAO: ");
            s_cat(b,sizeof(b),g_regressao_msg);
            TextoDir(MX+CONTENT_W-10,y+56,b,C_VERMELHO,1);
        } else {
            s_cat(b,sizeof(b),"  sem regressao");
            TextoDir(MX+CONTENT_W-10,y+56,b,C_VERDE,1);
        }
    }
}

static void Desenhar_Tudo(void) {
    char nota[96];
    s_copy(nota,sizeof(nota),"amostra #"); u64_cat(nota,sizeof(nota),g_amostras);
    s_cat(nota,sizeof(nota),"  |  "); s_cat(nota,sizeof(nota),BUILD_TAG);
    Secao(LY_SEC1,"ESTADO DO TIMER",nota);
    Desenhar_Cards();

    Secao(LY_SEC2,"METRICAS DETALHADAS",
          g_cal_ok?"tempos calibrados":"tempos nominais - calibre");
    Desenhar_Metricas();

    Secao(LY_SEC3,"JITTER (desvio da media)","A alterna escala");
    Desenhar_Grafico();

    Secao(LY_SEC4,"TESTE DE PRECISAO","T inicia");
    Desenhar_Sleep();

    Secao(LY_SEC5,"CALIBRACAO E HISTORICO","C calibra  |  G ciclo  |  B baseline");
    Desenhar_Calibracao();
}

static void Flush_Grafico(void) {
    if(my_app_slot<0||!MyApp.MainWindow)return;
    gui_draw_form((TForm*)MyApp.MainWindow);
    gui_render_form((TForm*)MyApp.MainWindow);
    Desenhar_Tudo();
    OS_IPC_FlipBuffers(my_app_slot,WIN_W,WIN_H);
}

/* ============================================================================
   [10] IPC
============================================================================ */

typedef struct {
    uint8_t dummy[sizeof(IPC_WINDOW_LIST[0])];
    volatile uint8_t fila_teclado_virtual;
    volatile uint8_t tem_evento_teclado;
} __attribute__((packed)) AppWindowInfoExtended;

static char Obter_Tecla(void){
    if(my_app_slot<0)return 0;
    AppWindowInfoExtended* e=(AppWindowInfoExtended*)&IPC_WINDOW_LIST[my_app_slot];
    if(e->tem_evento_teclado==1){
        char k=(char)e->fila_teclado_virtual;
        e->tem_evento_teclado=0; return k;
    }
    return get_key();
}

static void Fechar_Software(void){
    if(my_app_slot<0)return;
    if(MyApp.MainWindow)gui_set_prop(MyApp.MainWindow,PROP_VISIBLE,0);
    uint32_t* b0=(uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_0;
    uint32_t* b1=(uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_1;
    if(b0)memset(b0,0,WIN_W*WIN_H*4);
    if(b1)memset(b1,0,WIN_W*WIN_H*4);
    IPC_WINDOW_LIST[my_app_slot].is_active=0;
    sys_sleep(50);
}

/* ============================================================================
   [11] ACOES
============================================================================ */

static void OnAtualizar(void* s){ (void)s; Coletar(true); Set_Status("Leitura concluida."); }

static void OnAuto(void* s){
    (void)s; g_auto=!g_auto;
    if(BtnAuto&&BtnAuto->KernelHandle)
        gui_set_prop((void*)BtnAuto->KernelHandle,PROP_CAPTION,
                     (uintptr_t)(g_auto?"AUTO: ON":"AUTO: OFF"));
    Set_Status(g_auto?"Auto ativo.":"Auto pausado.");
}

static void OnCalibrar(void* s){ (void)s; Cal_Iniciar(); }

/* Avanca a opcao do ciclo: OFF -> 10 -> 20 -> 30 -> 60 -> OFF */
static void OnCiclo(void* s){
    (void)s;
    g_ciclo_idx = (g_ciclo_idx+1) % CICLO_N_OPCOES;
    uint32_t interv = g_ciclo_opcoes[g_ciclo_idx];

    char cap[32], m[MSG_LEN];
    s_copy(cap,sizeof(cap),"CICLO: ");
    if (interv==0) {
        s_cat(cap,sizeof(cap),"OFF");
        s_copy(m,sizeof(m),"Auto-calibracao desligada.");
    } else {
        u64_cat(cap,sizeof(cap),interv); s_cat(cap,sizeof(cap),"s");
        s_copy(m,sizeof(m),"Auto-calibracao a cada ");
        u64_cat(m,sizeof(m),interv);
        s_cat(m,sizeof(m)," segundos.");
        g_ciclo_ultima_ms = 0;   /* dispara na proxima volta */
    }
    if(BtnCiclo&&BtnCiclo->KernelHandle)
        gui_set_prop((void*)BtnCiclo->KernelHandle,PROP_CAPTION,(uintptr_t)cap);
    log_line(m);
    Set_Status(m);
}

static void OnBaseline(void* s){ (void)s; Base_Fixar(); }

static void OnReset(void* s){
    (void)s; sys_timer_reset();
    g_serie_n=0; g_serie_head=0; g_outliers=0;
    log_line("Metricas do kernel zeradas.");
    Coletar(false);
    Set_Status("Contadores reiniciados.");
}

static void OnTeste(void* s){ (void)s; Teste_Iniciar(); }

static void OnExportar(void* s){
    (void)s;
    char cab[1400], v[32];
    s_copy(cab,sizeof(cab),"LBF TIMER LAB v1.3 - RELATORIO\n");
    s_cat(cab,sizeof(cab),"BUILD: "); s_cat(cab,sizeof(cab),BUILD_TAG);
    s_cat(cab,sizeof(cab),"\n\n");
    s_cat(cab,sizeof(cab),"PIT nominal: "); fmt_hz(v,sizeof(v),nominal_hz());
    s_cat(cab,sizeof(cab),v); s_cat(cab,sizeof(cab),"\n");
    s_cat(cab,sizeof(cab),"Divisor: "); u64_cat(cab,sizeof(cab),g_st.pit_divisor);
    s_cat(cab,sizeof(cab),"\n");
    if (g_cal_ok) {
        s_cat(cab,sizeof(cab),"Taxa REAL: ");
        fmt_taxa(v,sizeof(v),g_taxa_x100); s_cat(cab,sizeof(cab),v);
        s_cat(cab,sizeof(cab)," Hz\n");
        s_cat(cab,sizeof(cab),"Periodo REAL: "); u64_cat(cab,sizeof(cab),g_periodo_real_us);
        s_cat(cab,sizeof(cab)," us\n");
        s_cat(cab,sizeof(cab),"TSC app: "); fmt_hz(v,sizeof(v),g_tsc_freq_real);
        s_cat(cab,sizeof(cab),v); s_cat(cab,sizeof(cab),"\n");
        s_cat(cab,sizeof(cab),"TSC kernel: "); fmt_hz(v,sizeof(v),g_st.tsc_freq_est);
        s_cat(cab,sizeof(cab),v); s_cat(cab,sizeof(cab),"\n");
    } else s_cat(cab,sizeof(cab),"NAO CALIBRADO\n");

    s_cat(cab,sizeof(cab),"Jitter mediana: "); u64_cat(cab,sizeof(cab),g_jitter_pct/10);
    s_cat(cab,sizeof(cab),"."); u64_cat(cab,sizeof(cab),g_jitter_pct%10);
    s_cat(cab,sizeof(cab),"%\nPico: "); u64_cat(cab,sizeof(cab),g_pico_pct/10);
    s_cat(cab,sizeof(cab),"%\nEstabilidade: "); u64_cat(cab,sizeof(cab),g_estabilidade);
    s_cat(cab,sizeof(cab),"%\nCarga: "); u64_cat(cab,sizeof(cab),g_carga_pct);
    s_cat(cab,sizeof(cab),"%\nTicks: "); u64_cat(cab,sizeof(cab),g_st.ticks_total);
    s_cat(cab,sizeof(cab),"\nOutliers: "); u64_cat(cab,sizeof(cab),g_outliers);
    s_cat(cab,sizeof(cab),"\nPerdidos: "); u64_cat(cab,sizeof(cab),g_st.ticks_perdidos);
    s_cat(cab,sizeof(cab),"\nDuplos: "); u64_cat(cab,sizeof(cab),g_st.ticks_duplos);

    /* historico */
    s_cat(cab,sizeof(cab),"\n\n--- HISTORICO DE CALIBRACOES ---\n");
    if (g_hist_n==0) s_cat(cab,sizeof(cab),"(vazio)\n");
    for (int i=0;i<g_hist_n;i++) {
        s_cat(cab,sizeof(cab),"#"); u64_cat(cab,sizeof(cab),i+1);
        s_cat(cab,sizeof(cab),"  ");
        fmt_taxa(v,sizeof(v),g_hist_taxa[i]); s_cat(cab,sizeof(cab),v);
        s_cat(cab,sizeof(cab)," Hz  jitter ");
        u64_cat(cab,sizeof(cab),g_hist_jitter[i]/10);
        s_cat(cab,sizeof(cab),"%  outliers ");
        u64_cat(cab,sizeof(cab),g_hist_outliers[i]);
        s_cat(cab,sizeof(cab),"\n");
    }

    if (g_base_ok) {
        s_cat(cab,sizeof(cab),"\nBASELINE: ");
        fmt_taxa(v,sizeof(v),g_base_taxa); s_cat(cab,sizeof(cab),v);
        s_cat(cab,sizeof(cab)," Hz\nRegressao: ");
        s_cat(cab,sizeof(cab), g_regressao ? g_regressao_msg : "nao detectada");
        s_cat(cab,sizeof(cab),"\n");
    }

    s_cat(cab,sizeof(cab),"\n--- SLEEP ---\n");
    for(int i=0;i<SLEEP_CASES;i++){
        if(g_sleep_real[i]<0)continue;
        s_cat(cab,sizeof(cab),"pediu "); u64_cat(cab,sizeof(cab),g_sleep_ms[i]);
        s_cat(cab,sizeof(cab)," ms -> "); i64_cat(cab,sizeof(cab),g_sleep_real[i]/1000);
        s_cat(cab,sizeof(cab)," ms\n");
    }
    s_cat(cab,sizeof(cab),"\n--- LOG ---\n");
    const char* txt=GUI_Memo_GetText(MemoLog);
    sys_fat_chdir("/");
    int r1=sys_fat_write("TIMERLAB.TXT",(void*)cab,(uint32_t)strlen(cab));
    int r2=(txt&&txt[0])?sys_fat_append("TIMERLAB.TXT",(char*)txt,(uint32_t)strlen(txt)):0;
    if(r1==0&&r2==0){ log_line("Exportado: 0:/TIMERLAB.TXT"); Set_Status("Relatorio salvo."); }
    else Set_Status("Falha ao exportar.");
}

static void OnLimpar(void* s){
    (void)s; log_clear(); g_amostras=0; g_outliers=0;
    g_tick_base=get_system_ticks();
    log_line("Log limpo."); Set_Status("Pronto.");
}

/* ============================================================================
   [12] TECLADO E BOTOES
============================================================================ */

static bool Handle_Key(char key){
    if(key==0)return false;
    unsigned char k=(unsigned char)key;
    if(k==K_F5){OnAtualizar(NULL);return true;}
    if(k==' '){OnAuto(NULL);return true;}
    if(k=='c'||k=='C'){OnCalibrar(NULL);return true;}
    if(k=='g'||k=='G'){OnCiclo(NULL);return true;}
    if(k=='b'||k=='B'){OnBaseline(NULL);return true;}
    if(k=='r'||k=='R'){OnReset(NULL);return true;}
    if(k=='t'||k=='T'){OnTeste(NULL);return true;}
    if(k=='e'||k=='E'){OnExportar(NULL);return true;}
    if(k=='l'||k=='L'){OnLimpar(NULL);return true;}
    if(k=='a'||k=='A'){g_escala_auto=!g_escala_auto;return true;}
    if(k==K_ESC){if(g_auto)OnAuto(NULL);return true;}
    return false;
}

static TGUIControl* Botoes[12];
static int n_botoes=0;
static void Reg(TGUIControl* b){if(b&&n_botoes<12)Botoes[n_botoes++]=b;}
static void Button_Press(TGUIControl* b){
    if(b&&b->KernelHandle)gui_set_prop((void*)b->KernelHandle,PROP_STATE,2);
}
static void Buttons_Release(void){
    for(int i=0;i<n_botoes;i++)
        if(Botoes[i]&&Botoes[i]->KernelHandle)
            gui_set_prop((void*)Botoes[i]->KernelHandle,PROP_STATE,0);
}

static void Criar_Layout(void){
    int x=MX,y=LY_TOOLBAR,h=26;
    BtnAtualizar=GUI_CreateButton(&MyApp,x,y, 96,h,"ATUALIZAR",OnAtualizar); x+=102;
    BtnAuto     =GUI_CreateButton(&MyApp,x,y, 92,h,"AUTO: ON", OnAuto);      x+=98;
    BtnCalibrar =GUI_CreateButton(&MyApp,x,y, 96,h,"CALIBRAR", OnCalibrar);  x+=102;
    BtnCiclo    =GUI_CreateButton(&MyApp,x,y,104,h,"CICLO: OFF",OnCiclo);    x+=110;
    BtnReset    =GUI_CreateButton(&MyApp,x,y, 78,h,"ZERAR",    OnReset);     x+=84;
    BtnTeste    =GUI_CreateButton(&MyApp,x,y,112,h,"TESTE SLEEP",OnTeste);   x+=118;
    BtnExportar =GUI_CreateButton(&MyApp,x,y, 96,h,"EXPORTAR", OnExportar);  x+=102;
    BtnLimpar   =GUI_CreateButton(&MyApp,x,y, 84,h,"LIMPAR",   OnLimpar);

    MemoLog=GUI_CreateMemo(&MyApp,MX,LY_LOG,CONTENT_W,LOG_H);
    if(MemoLog&&MemoLog->KernelHandle)
        gui_set_prop((void*)MemoLog->KernelHandle,PROP_COLOR,C_BRANCO);
    LblStatus=GUI_CreateLabel(&MyApp,MX,LY_STATUS,"Pronto.");

    Reg(BtnAtualizar);Reg(BtnAuto);Reg(BtnCalibrar);Reg(BtnCiclo);
    Reg(BtnReset);Reg(BtnTeste);Reg(BtnExportar);Reg(BtnLimpar);
}

/* ============================================================================
   [13] MAIN
============================================================================ */

int main(int argc,char* argv[]){
    (void)argc;(void)argv;
    static int ultimo_x=0,ultimo_y=0,mouse_hold=0;
    static int click_cool=0,click_quiet=CLICK_QUIET,mouse_down=0;
    bool primeiro=true,ultimo_foco=false;

    graphics_init_app(WIN_W,WIN_H);
    wm_init();
    my_app_slot=OS_IPC_RegisterApp(APP_TITLE,WIN_W,WIN_H);
    if(my_app_slot==-1)return -1;
    graphics_set_slot(my_app_slot);
    GUI_InitApplication(&MyApp,my_app_slot,APP_TITLE,WIN_W,WIN_H);
    if(MyApp.MainWindow)gui_set_prop(MyApp.MainWindow,PROP_COLOR,C_JANELA);

    Criar_Layout();

    log_raw("LBF Timer Lab v1.3 - auto-ciclo, historico e deteccao de regressao");
    log_raw("Atalhos: F5 ler  C calibrar  G ciclo  B baseline  T sleep");
    log_raw("         R zerar  A escala  E exportar  L limpar");
    log_raw("");

    Coletar(false);
    g_tick_base=get_system_ticks();

    {
        char m[MSG_LEN];
        s_copy(m,sizeof(m),"Build: "); s_cat(m,sizeof(m),BUILD_TAG);
        s_cat(m,sizeof(m),"  |  kernel ");
        u64_cat(m,sizeof(m),nominal_hz());
        s_cat(m,sizeof(m)," Hz (divisor ");
        u64_cat(m,sizeof(m),g_st.pit_divisor);
        s_cat(m,sizeof(m),")");
        log_raw(m);
    }
    log_raw("CICLO comeca OFF. Clique para escolher 10/20/30/60 segundos.");
    log_raw("");

    Set_Status("Aberto. C calibra, G ativa o ciclo automatico.");
    Flush_Grafico();

    while(1){
        if(IPC_WINDOW_LIST[my_app_slot].is_active==0){Fechar_Software();break;}
        bool focado=(IPC_CONTROL->active_focus_slot==my_app_slot);
        bool redraw=false;

        if(primeiro){primeiro=false;redraw=true;}
        if(focado!=ultimo_foco){
            ultimo_foco=focado;
            if(MyApp.MainWindow)((TForm*)MyApp.MainWindow)->ActiveFocus=focado;
            redraw=true;
        }

        if(g_auto&&!g_testando){
            g_tick_cnt++;
            if(g_tick_cnt>=g_intervalo){g_tick_cnt=0;Coletar(false);redraw=true;}
        }

        if(g_cal_rodando){
            static uint32_t cc=0;
            if(++cc>=30){cc=0;Cal_Passo();redraw=true;}
        }

        /* auto-ciclo: verifica se esta na hora de recalibrar */
        {
            uint32_t antes = g_cal_rodando ? 1 : 0;
            Ciclo_Verificar();
            if (!antes && g_cal_rodando) redraw=true;
        }

        /* atualiza a contagem regressiva do ciclo a cada segundo */
        if (g_ciclo_opcoes[g_ciclo_idx] != 0 && !g_cal_rodando) {
            static uint64_t ult_tick_vis = 0;
            uint64_t agora = Agora_Ms();
            if (agora - ult_tick_vis >= 1000) { ult_tick_vis = agora; redraw=true; }
        }

        if(g_testando){Teste_Passo();redraw=true;}

        if(focado){
            char key=Obter_Tecla();
            if(key!=0){
                if(!Handle_Key(key))GUI_ProcessKeyboard(&MyApp,key);
                redraw=true;
            }
        }

        if(click_cool>0)click_cool--;
        if(IPC_WINDOW_LIST[my_app_slot].has_click_event==1){
            IPC_WINDOW_LIST[my_app_slot].has_click_event=0;
            click_quiet=0;
            if(focado){
                int rx=IPC_WINDOW_LIST[my_app_slot].local_click_x;
                int ry=IPC_WINDOW_LIST[my_app_slot].local_click_y;
                ultimo_x=rx;ultimo_y=ry;
                if(dentro(MemoLog,rx,ry)){
                    mouse_down=1;mouse_hold=0;
                    events_process_mouse(rx,ry,1,0);
                    if(GUI_ProcessMouseClick(&MyApp,rx,ry))redraw=true;
                } else if(click_cool==0){
                    click_cool=CLICK_COOLDOWN;mouse_hold=3;mouse_down=1;
                    for(int i=0;i<n_botoes;i++)
                        if(dentro(Botoes[i],rx,ry)){Button_Press(Botoes[i]);break;}
                    events_process_mouse(rx,ry,1,0);
                    if(GUI_ProcessMouseClick(&MyApp,rx,ry))redraw=true;
                }
            }
        } else { if(click_quiet<CLICK_QUIET)click_quiet++; }

        if(mouse_hold>0){mouse_hold--;if(mouse_hold==0){Buttons_Release();redraw=true;}}
        if(click_quiet>=CLICK_QUIET&&mouse_down){
            events_process_mouse(ultimo_x,ultimo_y,0,0);
            GUI_MouseRelease(&MyApp);mouse_down=0;redraw=true;
        }

        if(redraw)Flush_Grafico();
        sys_sleep(focado?16:32);
    }
    sys_exit();
    return 0;
}
