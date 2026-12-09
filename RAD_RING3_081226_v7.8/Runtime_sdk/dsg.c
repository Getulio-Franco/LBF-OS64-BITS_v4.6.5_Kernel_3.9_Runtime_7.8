/* ============================================================================
   LBF DSG MANAGER v5.0
   Gerenciador de Diagnostico do Dynamic Stack Growth
   
   Ferramenta de diagnostico do subsistema de memoria dinamica do LBF-OS.
   Mede, valida e reporta o comportamento do crescimento automatico da
   pilha do processo (DSG), via SYS_STACK_INFO (97).
   
   ---------------------------------------------------------------------------
   CORRECOES v5.0
   ---------------------------------------------------------------------------
   [FIX 1] CONTADORES ACUMULAVAM. g_total_ok/falha/inconc/jaex eram
           incrementados a cada execucao sem nunca serem repostos.
           O card mostrava "3/3" com 6 testes na tabela, e "5/12"
           depois de duas suites. Agora sao recalculados a partir do
           estado actual de cada teste — sempre coerentes com a tabela.
   
   [FIX 2] CODIGO MORTO NO DIAGNOSTICO. O total usado nas condicoes nao
           incluia g_total_jaex, portanto o ramo "DSG JA COMPROVADO"
           nunca era alcancado. Corrigido com Recalcular_Totais().
   
   [FIX 3] COLUNA DE ESTADO ESTOURAVA. "JA EXERCITADO" tem 13 chars
           (104 px) numa coluna de 104 px. Abreviado para "JA EXERC."
           e coluna alargada.
   
   [FIX 4] fmt_bytes usava divisores errados para os decimais
           (104858 e 103 em vez de 104857 e 102).
   
   ---------------------------------------------------------------------------
   NOVIDADES v5.0
   ---------------------------------------------------------------------------
   [NOVO] Titulo real na barra: identifica o que a ferramenta e e faz.
   
   [NOVO] VERIFICACAO DE COERENCIA. As paginas ganhas desde o arranque
          devem igualar o numero de crescimentos registados pelo kernel.
          Se divergirem, ha mapeamento sem contagem ou vice-versa.
   
   [NOVO] BASELINE da primeira leitura, para comparar evolucao.
   
   [NOVO] Card de SAUDE com veredito derivado de todos os indicadores.
   
   [NOVO] Tecla R repoe os resultados sem apagar o registo.
   
   [NOVO] Exportacao com nome unico por PID: DSG_<pid>.TXT
   
   ---------------------------------------------------------------------------
   ESTADOS
     0  nao executado
     1  OK             passou E mediu crescimento
     2  FALHA          dados corrompidos ou erro real
     3  INCONCLUSIVO   passou mas nada cresceu e nunca houve crescimento
     4  JA EXERCITADO  reutilizou paginas de crescimento anterior
   ============================================================================ */

#include "sdk/libgui.h"
#include "../system/graphics.h"
#include "../gui/wm.h"
#include "../system/string.h"
#include "../system/liblib.h"
#include "../system/sysutils.h"
#include "components/TOS_IPC.h"

void gui_draw_form(TForm* form);
void gui_render_form(TForm* form);
extern void events_process_mouse(int x, int y, int pressed, int button);
extern void* g_focused_control;

/* ============================================================================
   [1] IDENTIDADE E CONFIGURACAO
============================================================================ */

/* Nome real: o que a ferramenta e */
#define APP_NAME    "LBF DSG Manager"
#define APP_VER     "v5.0"
#define APP_TITLE   "LBF DSG Manager v5.0 - Gerenciador de Diagnostico do Dynamic Stack Growth"
#define APP_SHORT   "DSG Manager v5.0"
#define BUILD_TAG   "DSG-SYS97"

#define WIN_W       920
#define WIN_H       780

#define MSG_LEN     256
#define N_TESTES    6
#define HIST_LEN    40

#define CLICK_COOLDOWN  8
#define CLICK_QUIET     3
#define K_F5            133

/* --- Layout vertical --- */
#define LY_TOOLBAR   38
#define LY_SEC1      74
#define LY_CARDS     92
#define CARDS_H      66
#define LY_SEC2      172
#define LY_MAPA      190
#define MAPA_H       74
#define LY_SEC3      278
#define LY_TABELA    296
#define LY_SEC4      458
#define LY_DIAG      476
#define DIAG_H       96
#define LY_SEC5      586
#define LY_LOGBAR    604
#define LOGBAR_H     26
#define LY_LOG       638
#define LOG_H        110
#define LY_STATUS    754

#define MX           14
#define CONTENT_W    (WIN_W - MX*2)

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
#define C_CIANO         0x1B7A8A
#define C_ROXO          0x6B3FA0

#define C_GRAF_FUNDO    0xFAFAFA

/* --- Parametros dos testes --- */
#define T1_NIVEIS       48
#define T1_FRAME        4096
#define T2_BLOCO        (64 * 1024)
#define T3_PAGINAS      32
#define T5_ALVO_KB      2048
#define T5_PASSO_KB     32
#define T6_CICLOS       4
#define T6_NIVEIS       24
#define T7_NIVEIS       160
#define T7_FRAME        4096

/* Faixa plausivel da pilha do usuario */
#define STACK_VA_MIN    0x00007FFF00000000ULL
#define STACK_VA_MAX    0x00007FFFF0000000ULL
#define STACK_MAX_PAGS  4096u
#define U64_INVALIDO    0xFFFFFFFFFFFFFFFFULL

int my_app_slot = -1;
TGUIEnvironment MyApp;

static TGUIControl *BtnT1, *BtnT2, *BtnT3, *BtnT6, *BtnT5, *BtnT7;
static TGUIControl *BtnSuite, *BtnInfo, *BtnReset, *BtnExport, *BtnClear;
static TGUIControl *MemoLog, *LblStatus;

/* ============================================================================
   [2] ESTADO
============================================================================ */

typedef struct {
    const char* nome;
    const char* desc;
    int         estado;
    uint64_t    pag_ganhas;
    uint64_t    pf;
    uint64_t    ticks;
    char        nota[64];
} teste_res_t;

static teste_res_t g_res[N_TESTES] = {
    { "T1", "recursao incremental", 0,0,0,0, "" },
    { "T2", "bloco unico 64 KB",    0,0,0,0, "" },
    { "T3", "integridade/aliasing", 0,0,0,0, "" },
    { "T6", "ida e volta",          0,0,0,0, "" },
    { "T5", "limite 2 MB",          0,0,0,0, "" },
    { "T7", "crescimento forcado",  0,0,0,0, "" }
};

/* Snapshot do kernel */
static sys_stack_info_t g_si;
static bool     g_si_ok = false;
static bool     g_instr_ok = false;

static uint64_t g_paginas = 0;
static uint64_t g_crescimentos = 0;
static uint64_t g_bottom = 0;
static uint64_t g_max_bytes = 8*1024*1024;

/* Baseline da primeira leitura valida */
static bool     g_base_ok = false;
static uint64_t g_base_paginas = 0;
static uint64_t g_base_cresc = 0;

/* Coerencia: paginas ganhas desde a base vs crescimentos registados */
static bool     g_coerente = true;
static int64_t  g_coerencia_dif = 0;

/* Totais RECALCULADOS a partir do estado dos testes */
static uint32_t g_n_ok = 0;
static uint32_t g_n_falha = 0;
static uint32_t g_n_inconc = 0;
static uint32_t g_n_jaex = 0;
static uint32_t g_n_corridos = 0;

static uint64_t g_tick_base = 0;
static uint32_t g_suites = 0;
static uint32_t g_execucoes = 0;
static bool     g_rodando = false;

static uint64_t g_hist[HIST_LEN];
static int      g_hist_n = 0;
static int      g_hist_head = 0;

static char     g_status[MSG_LEN] = "Pronto.";

static void Flush_Grafico(void);
static void Set_Status(const char* m);
static void log_line(const char* m);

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

static void hex_cat(char* o, size_t n, uint64_t v) {
    static const char hx[] = "0123456789ABCDEF";
    char h[20]; int k = 0;
    if (v == 0) h[k++] = '0';
    else {
        char t[20]; int j = 0;
        while (v > 0 && j < 16) { t[j++] = hx[v & 0xF]; v >>= 4; }
        while (j > 0) h[k++] = t[--j];
    }
    h[k] = '\0';
    s_cat(o, n, h);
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

/* [FIX 4] divisores decimais correctos */
static void fmt_bytes(char* o, size_t n, uint64_t b) {
    o[0] = '\0';
    if (b >= 1048576) {
        u64_cat(o,n,b/1048576); s_cat(o,n,".");
        u64_cat(o,n,(b%1048576)/104857); s_cat(o,n," MB");
    } else if (b >= 1024) {
        u64_cat(o,n,b/1024); s_cat(o,n,".");
        u64_cat(o,n,(b%1024)/102); s_cat(o,n," KB");
    } else {
        u64_cat(o,n,b); s_cat(o,n," B");
    }
}

static uint64_t Uso_Pct(void) {
    if (g_max_bytes == 0) return 0;
    return (g_paginas * 4096ULL * 100ULL) / g_max_bytes;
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
    uint64_t seg = (get_system_ticks() - g_tick_base) / 100;
    char b[600];
    s_copy(b,sizeof(b),"[");
    u64_cat(b,sizeof(b),seg/60); s_cat(b,sizeof(b),":");
    uint64_t ss = seg%60;
    if (ss<10) s_cat(b,sizeof(b),"0");
    u64_cat(b,sizeof(b),ss); s_cat(b,sizeof(b),"] ");
    s_cat(b,sizeof(b),m);
    log_raw(b);
}

/* ============================================================================
   [5] MEDICOES, BASELINE E COERENCIA
============================================================================ */

static void Verificar_Coerencia(void) {
    if (!g_base_ok || !g_instr_ok) { g_coerente = true; g_coerencia_dif = 0; return; }

    uint64_t pag_delta = g_paginas - g_base_paginas;
    uint64_t pf_delta  = g_crescimentos - g_base_cresc;

    g_coerencia_dif = (int64_t)pag_delta - (int64_t)pf_delta;
    g_coerente = (g_coerencia_dif == 0);
}

static void Coletar(void) {
    int rc = sys_stack_info(&g_si);
    g_si_ok = (rc == 0);

    if (!g_si_ok) {
        g_paginas = 0; g_crescimentos = 0; g_bottom = 0;
        return;
    }

    g_paginas      = (g_si.pages > STACK_MAX_PAGS) ? 0 : g_si.pages;
    g_crescimentos = (g_si.growth_faults > 1000000ULL) ? 0 : g_si.growth_faults;

    if (g_si.mapped_bottom >= STACK_VA_MIN && g_si.mapped_bottom <= STACK_VA_MAX)
        g_bottom = g_si.mapped_bottom;
    else
        g_bottom = 0;

    if (g_si.max_bytes >= 4096 && g_si.max_bytes <= (64ULL*1024*1024))
        g_max_bytes = g_si.max_bytes;

    /* baseline na primeira leitura valida */
    if (!g_base_ok && g_paginas > 0) {
        g_base_ok = true;
        g_base_paginas = g_paginas;
        g_base_cresc = g_crescimentos;
    }

    Verificar_Coerencia();
}

static void Hist_Push(uint64_t v) {
    g_hist[g_hist_head] = v;
    g_hist_head = (g_hist_head+1) % HIST_LEN;
    if (g_hist_n < HIST_LEN) g_hist_n++;
}

static uint64_t Hist_Get(int i) {
    if (i<0||i>=g_hist_n) return 0;
    int start = (g_hist_n<HIST_LEN)?0:g_hist_head;
    return g_hist[(start+i)%HIST_LEN];
}

/* ============================================================================
   [6] VALIDACAO DA INSTRUMENTACAO
============================================================================ */

static void Verificar_Instrumentacao(void) {
    sys_stack_info_t si;
    char m[MSG_LEN];

    int rc = sys_stack_info(&si);

    if (rc != 0) {
        g_instr_ok = false;
        log_line("ERRO: SYS_STACK_INFO (97) devolveu erro.");
        log_line("      Verificar case 97 em syscall.c e proc_get_stack_info.");
        log_line("      Confirmar SYS_STACK_INFO=97 nos dois headers.");
        Set_Status("SYS_STACK_INFO indisponivel.");
        return;
    }

    if (si.pages == U64_INVALIDO || si.mapped_bottom == U64_INVALIDO) {
        g_instr_ok = false;
        log_line("ERRO: campos devolvem -1.");
        log_line("      Validacao de ponteiro no dispatcher a recusar?");
        Set_Status("Campos com -1.");
        return;
    }

    if (si.pages == 0 && si.mapped_bottom == 0) {
        g_instr_ok = false;
        log_line("AVISO: campos a zero.");
        log_line("      create_process inicializa stack_pages/mapped_bottom?");
        Set_Status("Campos do DSG a zero.");
        return;
    }

    if (si.pages > STACK_MAX_PAGS ||
        (si.mapped_bottom != 0 &&
         (si.mapped_bottom < STACK_VA_MIN || si.mapped_bottom > STACK_VA_MAX))) {
        g_instr_ok = false;
        log_line("ERRO: valores fora do intervalo plausivel.");
        s_copy(m,sizeof(m),"  pages=");
        u64_cat(m,sizeof(m),si.pages);
        s_cat(m,sizeof(m)," bottom=0x");
        hex_cat(m,sizeof(m),si.mapped_bottom);
        log_line(m);
        Set_Status("Campos do DSG com lixo.");
        return;
    }

    g_instr_ok = true;
    s_copy(m,sizeof(m),"Instrumentacao OK: ");
    u64_cat(m,sizeof(m),si.pages);
    s_cat(m,sizeof(m)," paginas, ");
    u64_cat(m,sizeof(m),si.growth_faults);
    s_cat(m,sizeof(m)," crescimentos, orcamento ");
    fmt_bytes(m,sizeof(m),si.max_bytes);
    log_line(m);

    s_copy(m,sizeof(m),"  bottom 0x");
    hex_cat(m,sizeof(m),si.mapped_bottom);
    log_line(m);
}

/* ============================================================================
   [7] TESTES
   
   Todos escrevem de CIMA para BAIXO — como a pilha cresce de facto.
============================================================================ */

/* ---- T1 ---- */
static volatile int t1_sink = 0;

static int t1_rec(int nivel, int max) {
    volatile unsigned char f[T1_FRAME];
    for (int i = T1_FRAME-1; i >= 0; i -= 512)
        f[i] = (unsigned char)(nivel ^ (i >> 8));
    f[0] = (unsigned char)nivel;
    int meu = (int)f[0] + (int)f[T1_FRAME-1];
    if (nivel < max) meu += t1_rec(nivel+1, max);
    if (f[0] != (unsigned char)nivel) return -1000000;
    t1_sink += meu;
    return meu;
}

static void Run_T1(void) {
    uint64_t p0=g_paginas, c0=g_crescimentos, t0=get_system_ticks();
    int r = t1_rec(1, T1_NIVEIS);
    uint64_t t=get_system_ticks()-t0;
    Coletar();
    g_res[0].ticks=t;
    g_res[0].pag_ganhas=g_paginas-p0;
    g_res[0].pf=g_crescimentos-c0;
    g_res[0].estado=(r==-1000000)?2:1;
    s_copy(g_res[0].nota,sizeof(g_res[0].nota),
           (r==-1000000)?"dados corrompidos":"48 niveis intactos");
    Hist_Push(g_res[0].pag_ganhas);
}

/* ---- T2 ---- */
static volatile unsigned char t2_erros = 0;

static void t2_bloco(void) {
    volatile unsigned char b[T2_BLOCO];
    for (int i=T2_BLOCO-1;i>=0;i-=4096) b[i]=(unsigned char)(i>>12);
    b[0]=0x5A;
    int e=0;
    for (int i=T2_BLOCO-1;i>=0;i-=4096) if(b[i]!=(unsigned char)(i>>12)) e++;
    if (b[0]!=0x5A) e++;
    t2_erros=(unsigned char)e;
}

static void Run_T2(void) {
    uint64_t p0=g_paginas, c0=g_crescimentos, t0=get_system_ticks();
    t2_bloco();
    uint64_t t=get_system_ticks()-t0;
    Coletar();
    g_res[1].ticks=t;
    g_res[1].pag_ganhas=g_paginas-p0;
    g_res[1].pf=g_crescimentos-c0;
    g_res[1].estado=(t2_erros==0)?1:2;
    if (t2_erros==0) s_copy(g_res[1].nota,sizeof(g_res[1].nota),"16 paginas verificadas");
    else {
        s_copy(g_res[1].nota,sizeof(g_res[1].nota),"erros: ");
        u64_cat(g_res[1].nota,sizeof(g_res[1].nota),t2_erros);
    }
    Hist_Push(g_res[1].pag_ganhas);
}

/* ---- T3 ---- */
static volatile int t3_erros=0, t3_ruim=-1;

static void t3_area(void) {
    volatile unsigned char a[T3_PAGINAS*4096];
    for (int p=T3_PAGINAS-1;p>=0;p--) {
        unsigned char pat=(unsigned char)(0x10+p);
        int base=p*4096;
        a[base+4095]=pat; a[base+2048]=pat; a[base+1]=pat; a[base]=pat;
    }
    t3_erros=0; t3_ruim=-1;
    for (int p=0;p<T3_PAGINAS;p++) {
        unsigned char esp=(unsigned char)(0x10+p);
        int base=p*4096, ruim=0;
        if(a[base]!=esp)ruim=1;
        if(a[base+1]!=esp)ruim=1;
        if(a[base+2048]!=esp)ruim=1;
        if(a[base+4095]!=esp)ruim=1;
        if(ruim){ if(t3_ruim<0)t3_ruim=p; t3_erros++; }
    }
}

static void Run_T3(void) {
    uint64_t p0=g_paginas, c0=g_crescimentos, t0=get_system_ticks();
    t3_area();
    uint64_t t=get_system_ticks()-t0;
    Coletar();
    g_res[2].ticks=t;
    g_res[2].pag_ganhas=g_paginas-p0;
    g_res[2].pf=g_crescimentos-c0;
    g_res[2].estado=(t3_erros==0)?1:2;
    if (t3_erros==0) s_copy(g_res[2].nota,sizeof(g_res[2].nota),"sem aliasing");
    else {
        s_copy(g_res[2].nota,sizeof(g_res[2].nota),"ALIASING pag ");
        u64_cat(g_res[2].nota,sizeof(g_res[2].nota),(uint64_t)t3_ruim);
    }
    Hist_Push(g_res[2].pag_ganhas);
}

/* ---- T6 ---- */
static volatile int t6_erro=0;
static uint64_t t6_pag_ciclo[T6_CICLOS];

static void t6_desce(int n,int max) {
    volatile unsigned char b[4096];
    for(int i=4095;i>=0;i-=1024) b[i]=(unsigned char)n;
    b[0]=(unsigned char)n;
    if(n<max) t6_desce(n+1,max);
    if(b[0]!=(unsigned char)n) t6_erro=1;
}

static void Run_T6(void) {
    uint64_t p0=g_paginas, c0=g_crescimentos, t0=get_system_ticks();
    t6_erro=0;
    for(int c=0;c<T6_CICLOS;c++){
        uint64_t pa=g_paginas;
        t6_desce(1,T6_NIVEIS);
        Coletar();
        t6_pag_ciclo[c]=g_paginas-pa;
    }
    uint64_t t=get_system_ticks()-t0;
    Coletar();
    g_res[3].ticks=t;
    g_res[3].pag_ganhas=g_paginas-p0;
    g_res[3].pf=g_crescimentos-c0;
    int reutilizou=(t6_pag_ciclo[T6_CICLOS-1]==0);
    g_res[3].estado=(t6_erro==0 && reutilizou)?1:2;
    if (t6_erro) s_copy(g_res[3].nota,sizeof(g_res[3].nota),"dados corrompidos");
    else if (!reutilizou) {
        s_copy(g_res[3].nota,sizeof(g_res[3].nota),"realocou ");
        u64_cat(g_res[3].nota,sizeof(g_res[3].nota),t6_pag_ciclo[T6_CICLOS-1]);
        s_cat(g_res[3].nota,sizeof(g_res[3].nota)," pag");
    } else s_copy(g_res[3].nota,sizeof(g_res[3].nota),"reutilizou tudo");
    Hist_Push(g_res[3].pag_ganhas);
}

/* ---- T5 ---- */
static volatile int t5_niveis=0;

static int t5_desce(int kb) {
    if(kb<=0) return 0;
    volatile unsigned char b[T5_PASSO_KB*1024];
    for(int i=T5_PASSO_KB*1024-1;i>=0;i-=4096) b[i]=(unsigned char)(kb&0xFF);
    b[0]=(unsigned char)(kb&0xFF);
    t5_niveis++;
    int r=0;
    if(kb>T5_PASSO_KB) r=t5_desce(kb-T5_PASSO_KB);
    unsigned char e=(unsigned char)(kb&0xFF);
    if(b[0]!=e) return -1;
    if(b[T5_PASSO_KB*1024-1]!=e) return -1;
    return r;
}

static void Run_T5(void) {
    uint64_t p0=g_paginas, c0=g_crescimentos, t0=get_system_ticks();
    t5_niveis=0;
    int r=t5_desce(T5_ALVO_KB);
    uint64_t t=get_system_ticks()-t0;
    Coletar();
    g_res[4].ticks=t;
    g_res[4].pag_ganhas=g_paginas-p0;
    g_res[4].pf=g_crescimentos-c0;
    g_res[4].estado=(r==0)?1:2;
    if(r==0){
        s_copy(g_res[4].nota,sizeof(g_res[4].nota),"");
        u64_cat(g_res[4].nota,sizeof(g_res[4].nota),(uint64_t)t5_niveis);
        s_cat(g_res[4].nota,sizeof(g_res[4].nota)," niveis ok");
    } else s_copy(g_res[4].nota,sizeof(g_res[4].nota),"corrupcao profunda");
    Hist_Push(g_res[4].pag_ganhas);
}

/* ---- T7 ---- */
static volatile int t7_erros=0, t7_niveis=0;

static void t7_desce(int nivel, int max) {
    volatile unsigned char f[T7_FRAME];
    for (int i=T7_FRAME-1;i>=0;i-=256)
        f[i]=(unsigned char)((nivel+(i>>8))&0xFF);
    f[0]=(unsigned char)(nivel&0xFF);
    t7_niveis++;
    if (nivel<max) t7_desce(nivel+1,max);
    unsigned char esp=(unsigned char)(nivel&0xFF);
    if (f[0]!=esp) t7_erros++;
    if (f[T7_FRAME-1]!=(unsigned char)((nivel+((T7_FRAME-1)>>8))&0xFF)) t7_erros++;
}

static void Run_T7(void) {
    uint64_t p0=g_paginas, c0=g_crescimentos, t0=get_system_ticks();
    t7_erros=0; t7_niveis=0;
    t7_desce(1,T7_NIVEIS);
    uint64_t t=get_system_ticks()-t0;
    Coletar();
    g_res[5].ticks=t;
    g_res[5].pag_ganhas=g_paginas-p0;
    g_res[5].pf=g_crescimentos-c0;

    if (t7_erros) {
        g_res[5].estado=2;
        s_copy(g_res[5].nota,sizeof(g_res[5].nota),"erros: ");
        u64_cat(g_res[5].nota,sizeof(g_res[5].nota),(uint64_t)t7_erros);
    } else if (!g_instr_ok) {
        g_res[5].estado=3;
        s_copy(g_res[5].nota,sizeof(g_res[5].nota),"sem instrumentacao");
    } else if (g_res[5].pf==0) {
        if (g_crescimentos>0) {
            g_res[5].estado=4;
            s_copy(g_res[5].nota,sizeof(g_res[5].nota),"reutilizou (ja provado)");
        } else {
            g_res[5].estado=3;
            s_copy(g_res[5].nota,sizeof(g_res[5].nota),"0 #PF: loader mapeou?");
        }
    } else {
        g_res[5].estado=1;
        s_copy(g_res[5].nota,sizeof(g_res[5].nota),"");
        u64_cat(g_res[5].nota,sizeof(g_res[5].nota),g_res[5].pf);
        s_cat(g_res[5].nota,sizeof(g_res[5].nota)," #PF forcados");
    }
    Hist_Push(g_res[5].pag_ganhas);
}

/* ============================================================================
   [8] EXECUCAO
   
   [FIX 1] Recalcular_Totais percorre o estado actual dos testes. Os
   totais deixam de acumular entre execucoes — o card passa a bater
   certo com a tabela.
============================================================================ */

static const char* Nome_Estado(int e) {
    switch(e){
        case 1: return "OK";
        case 2: return "FALHA";
        case 3: return "INCONCL.";
        case 4: return "JA EXERC.";
        default: return "--";
    }
}

static const char* Nome_Estado_Longo(int e) {
    switch(e){
        case 1: return "OK";
        case 2: return "FALHA";
        case 3: return "INCONCLUSIVO";
        case 4: return "JA EXERCITADO";
        default: return "nao executado";
    }
}

static void Recalcular_Totais(void) {
    g_n_ok=0; g_n_falha=0; g_n_inconc=0; g_n_jaex=0; g_n_corridos=0;
    for (int i=0;i<N_TESTES;i++) {
        switch(g_res[i].estado){
            case 1: g_n_ok++; g_n_corridos++; break;
            case 2: g_n_falha++; g_n_corridos++; break;
            case 3: g_n_inconc++; g_n_corridos++; break;
            case 4: g_n_jaex++; g_n_corridos++; break;
            default: break;
        }
    }
}

static void Log_Res(int i) {
    char m[MSG_LEN];
    s_copy(m,sizeof(m),g_res[i].nome);
    s_cat(m,sizeof(m)," ");
    s_cat(m,sizeof(m),g_res[i].desc);
    s_cat(m,sizeof(m),": ");
    s_cat(m,sizeof(m),Nome_Estado_Longo(g_res[i].estado));
    s_cat(m,sizeof(m),"  pag+");
    u64_cat(m,sizeof(m),g_res[i].pag_ganhas);
    s_cat(m,sizeof(m)," #PF+");
    u64_cat(m,sizeof(m),g_res[i].pf);
    s_cat(m,sizeof(m)," ");
    u64_cat(m,sizeof(m),g_res[i].ticks);
    s_cat(m,sizeof(m)," ticks  ");
    s_cat(m,sizeof(m),g_res[i].nota);
    log_line(m);
}

static void Executar(int i) {
    if (g_rodando || i<0 || i>=N_TESTES) return;
    g_rodando = true;
    g_execucoes++;

    char m[MSG_LEN];
    s_copy(m,sizeof(m),"a correr "); s_cat(m,sizeof(m),g_res[i].nome);
    s_cat(m,sizeof(m),"...");
    Set_Status(m);
    Flush_Grafico();

    Coletar();

    switch(i){
        case 0: Run_T1(); break;
        case 1: Run_T2(); break;
        case 2: Run_T3(); break;
        case 3: Run_T6(); break;
        case 4: Run_T5(); break;
        case 5: Run_T7(); break;
    }

    /* Classificacao do "nao cresceu".
       T6 reutilizar e o objectivo; T7 trata o seu caso internamente. */
    if (g_res[i].estado==1 && i!=3 && i!=5) {
        if (!g_instr_ok) {
            g_res[i].estado=3;
            s_copy(g_res[i].nota,sizeof(g_res[i].nota),"sem instrumentacao");
        } else if (g_res[i].pag_ganhas==0 && g_res[i].pf==0) {
            if (g_crescimentos>0) {
                g_res[i].estado=4;
                s_copy(g_res[i].nota,sizeof(g_res[i].nota),"reutilizou (ja provado)");
            } else {
                g_res[i].estado=3;
                s_copy(g_res[i].nota,sizeof(g_res[i].nota),"ja mapeado: nao exercitou");
            }
        }
    }

    Recalcular_Totais();
    Log_Res(i);

    if (!g_coerente) {
        s_copy(m,sizeof(m),"AVISO: coerencia quebrada, dif=");
        i64_cat(m,sizeof(m),g_coerencia_dif);
        log_line(m);
    }

    s_copy(m,sizeof(m),g_res[i].nome);
    s_cat(m,sizeof(m),": ");
    s_cat(m,sizeof(m),Nome_Estado_Longo(g_res[i].estado));
    Set_Status(m);
    g_rodando=false;
}

static void Suite(void) {
    if (g_rodando) return;
    g_suites++;
    log_line("======== SUITE COMPLETA ========");
    Coletar();
    uint64_t p0=g_paginas, t0=get_system_ticks();

    for (int i=0;i<N_TESTES;i++) { Executar(i); Flush_Grafico(); }

    char m[MSG_LEN];
    s_copy(m,sizeof(m),"SUITE: ");
    u64_cat(m,sizeof(m),g_n_ok); s_cat(m,sizeof(m)," ok, ");
    u64_cat(m,sizeof(m),g_n_jaex); s_cat(m,sizeof(m)," ja exerc, ");
    u64_cat(m,sizeof(m),g_n_inconc); s_cat(m,sizeof(m)," inconcl, ");
    u64_cat(m,sizeof(m),g_n_falha); s_cat(m,sizeof(m)," falhas  | pag+");
    u64_cat(m,sizeof(m),g_paginas-p0);
    s_cat(m,sizeof(m),"  ");
    u64_cat(m,sizeof(m),get_system_ticks()-t0); s_cat(m,sizeof(m)," ticks");
    log_line(m);

    if (g_n_falha) Set_Status("Suite: FALHAS detectadas.");
    else if (g_n_inconc) Set_Status("Suite: inconclusiva. Ver diagnostico.");
    else if (g_n_jaex) Set_Status("Suite: DSG comprovado (alguns reutilizaram).");
    else Set_Status("Suite: todos OK com medicao real.");
}

static void Reset_Resultados(void) {
    for (int i=0;i<N_TESTES;i++) {
        g_res[i].estado=0;
        g_res[i].pag_ganhas=0;
        g_res[i].pf=0;
        g_res[i].ticks=0;
        g_res[i].nota[0]='\0';
    }
    Recalcular_Totais();
    g_hist_n=0; g_hist_head=0;
    log_line("Resultados repostos. A pilha do processo mantem-se.");
    Set_Status("Resultados limpos. Prima A para nova suite.");
}

static void Mostrar_Info(void) {
    Coletar();
    char m[MSG_LEN], v[32];

    s_copy(m,sizeof(m),"SYSCALL 97: ");
    s_cat(m,sizeof(m), g_si_ok?"OK":"FALHOU");
    s_cat(m,sizeof(m),"  |  instrumentacao ");
    s_cat(m,sizeof(m), g_instr_ok?"valida":"INVALIDA");
    log_line(m);

    s_copy(m,sizeof(m),"PILHA: ");
    u64_cat(m,sizeof(m),g_paginas); s_cat(m,sizeof(m)," paginas (");
    fmt_bytes(v,sizeof(v),g_paginas*4096); s_cat(m,sizeof(m),v);
    s_cat(m,sizeof(m),")  crescimentos ");
    u64_cat(m,sizeof(m),g_crescimentos);
    log_line(m);

    s_copy(m,sizeof(m),"  bottom 0x");
    hex_cat(m,sizeof(m),g_bottom);
    s_cat(m,sizeof(m),"  orcamento ");
    fmt_bytes(v,sizeof(v),g_max_bytes); s_cat(m,sizeof(m),v);
    s_cat(m,sizeof(m),"  uso ");
    u64_cat(m,sizeof(m),Uso_Pct()); s_cat(m,sizeof(m),"%");
    log_line(m);

    if (g_base_ok) {
        s_copy(m,sizeof(m),"BASELINE: ");
        u64_cat(m,sizeof(m),g_base_paginas);
        s_cat(m,sizeof(m)," paginas, ");
        u64_cat(m,sizeof(m),g_base_cresc);
        s_cat(m,sizeof(m)," crescimentos  |  ganho ");
        u64_cat(m,sizeof(m),g_paginas-g_base_paginas);
        s_cat(m,sizeof(m)," pag");
        log_line(m);

        s_copy(m,sizeof(m),"COERENCIA: pag+");
        u64_cat(m,sizeof(m),g_paginas-g_base_paginas);
        s_cat(m,sizeof(m)," vs #PF+");
        u64_cat(m,sizeof(m),g_crescimentos-g_base_cresc);
        s_cat(m,sizeof(m),g_coerente?"  IGUAIS (ok)":"  DIVERGENTES!");
        log_line(m);
    }
    Set_Status("Estado registado.");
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
    char v[40], sub[90];

    /* 1. Paginas */
    s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),g_paginas);
    s_copy(sub,sizeof(sub),""); fmt_bytes(sub,sizeof(sub),g_paginas*4096);
    if (g_base_ok && g_paginas>g_base_paginas) {
        s_cat(sub,sizeof(sub),"  (+");
        u64_cat(sub,sizeof(sub),g_paginas-g_base_paginas);
        s_cat(sub,sizeof(sub),")");
    }
    Card(MX,LY_CARDS,cw,CARDS_H,"PAGINAS MAPEADAS",v,sub,
         g_instr_ok?C_AZUL:C_TEXTO_MUTED, g_instr_ok?C_AZUL:C_AMBAR);

    /* 2. Orcamento */
    uint64_t uso=Uso_Pct();
    s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),uso); s_cat(v,sizeof(v),"%");
    s_copy(sub,sizeof(sub),"de ");
    fmt_bytes(sub,sizeof(sub),g_max_bytes);
    uint32_t cu=(uso>80)?C_VERMELHO:((uso>50)?C_AMBAR:C_VERDE);
    Card(MX+cw+gap,LY_CARDS,cw,CARDS_H,"ORCAMENTO",v,sub,cu,cu);

    /* 3. Crescimentos + coerencia */
    s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),g_crescimentos);
    if (!g_instr_ok) s_copy(sub,sizeof(sub),"instrumentacao invalida");
    else if (!g_coerente) {
        s_copy(sub,sizeof(sub),"COERENCIA dif ");
        i64_cat(sub,sizeof(sub),g_coerencia_dif);
    } else s_copy(sub,sizeof(sub),"page faults atendidos");
    uint32_t cc = !g_instr_ok?C_TEXTO_MUTED:(g_coerente?C_CIANO:C_VERMELHO);
    Card(MX+(cw+gap)*2,LY_CARDS,cw,CARDS_H,"CRESCIMENTOS",v,sub,cc,cc);

    /* 4. Resultado — agora coerente com a tabela */
    if (g_n_corridos==0) {
        s_copy(v,sizeof(v),"--");
        s_copy(sub,sizeof(sub),"nenhum teste corrido");
        Card(MX+(cw+gap)*3,LY_CARDS,cw,CARDS_H,"RESULTADO",v,sub,C_TEXTO_MUTED,C_AMBAR);
    } else {
        s_copy(v,sizeof(v),"");
        u64_cat(v,sizeof(v),g_n_ok+g_n_jaex); s_cat(v,sizeof(v),"/");
        u64_cat(v,sizeof(v),g_n_corridos);
        s_copy(sub,sizeof(sub),"");
        if (g_n_falha) { u64_cat(sub,sizeof(sub),g_n_falha); s_cat(sub,sizeof(sub)," falha "); }
        if (g_n_inconc) { u64_cat(sub,sizeof(sub),g_n_inconc); s_cat(sub,sizeof(sub)," inconcl "); }
        if (g_n_jaex) { u64_cat(sub,sizeof(sub),g_n_jaex); s_cat(sub,sizeof(sub)," reutil"); }
        if (!sub[0]) s_copy(sub,sizeof(sub),"todos com medicao");
        uint32_t cr=g_n_falha?C_VERMELHO:(g_n_inconc?C_AMBAR:(g_n_jaex?C_CIANO:C_VERDE));
        Card(MX+(cw+gap)*3,LY_CARDS,cw,CARDS_H,"TESTES VALIDOS",v,sub,cr,cr);
    }
}

static void Desenhar_Mapa(void) {
    int gx=MX, gy=LY_MAPA, gw=CONTENT_W, gh=MAPA_H;
    Ret(gx,gy,gw,gh,C_GRAF_FUNDO);
    Contorno(gx,gy,gw,gh,C_BORDA_ESCURA);

    int padl=70,padr=70,padt=22,padb=24;
    int px=gx+padl,py=gy+padt,pw=gw-padl-padr,ph=gh-padt-padb;

    Texto(gx+8,gy+6,"MAPA DA PILHA",C_TEXTO,1);
    TextoDir(gx+gw-8,gy+6,"cresce <- para a esquerda",C_TEXTO_MUTED,1);

    Ret(px,py,pw,ph,0xE8E8E8);
    Contorno(px,py,pw,ph,C_BORDA_MEDIA);

    uint64_t bytes=g_paginas*4096;
    int wm=(g_max_bytes>0)?(int)((bytes*pw)/g_max_bytes):0;
    if(wm>pw)wm=pw;

    /* parte baseline em tom mais escuro, ganho em claro */
    if (wm>0) {
        int wb=0;
        if (g_base_ok && g_max_bytes>0)
            wb=(int)((g_base_paginas*4096ULL*pw)/g_max_bytes);
        if(wb>wm)wb=wm;
        if(wb>0) Ret(px+pw-wb,py,wb,ph,0x1D7A3E);
        if(wm>wb) Ret(px+pw-wm,py,wm-wb,ph,g_instr_ok?C_VERDE_CLARO:0xC0C0C0);
        for(int k=1;k<4;k++) Ret(px+pw-(pw*k)/4,py,1,ph,C_GRADE);
    }

    TextoDir(px-6,py+ph/2-4,"limite",C_TEXTO_MUTED,1);
    Texto(px+pw+6,py+ph/2-4,"topo",C_TEXTO_MUTED,1);

    char lb[32];
    Texto(px,py+ph+6,"0",C_TEXTO_MUTED,1);
    for(int k=1;k<=3;k++){
        s_copy(lb,sizeof(lb),"");
        fmt_bytes(lb,sizeof(lb),(g_max_bytes*(uint64_t)(4-k))/4);
        TextoCentro(px+pw*k/4,py+ph+6,lb,C_TEXTO_MUTED,1);
    }
    s_copy(lb,sizeof(lb),""); fmt_bytes(lb,sizeof(lb),g_max_bytes);
    TextoDir(px+pw,py+ph+6,lb,C_TEXTO_MUTED,1);

    if(wm>60){
        char b[40]; s_copy(b,sizeof(b),"");
        fmt_bytes(b,sizeof(b),bytes);
        TextoDir(px+pw-6,py+ph/2-4,b,0xFFFFFF,1);
    }
    if(!g_instr_ok) TextoCentro(px+pw/2,py+ph/2-4,"sem dados validos",C_AMBAR,1);
}

static void Desenhar_Tabela(void) {
    int x0=MX+4,y0=LY_TABELA;
    /* [FIX 3] coluna de estado alargada para 96 e nomes abreviados */
    int c_nome=40,c_desc=176,c_est=96,c_pag=64,c_pf=60,c_tick=64;
    int xn=x0,xd=xn+c_nome,xe=xd+c_desc,xp=xe+c_est,xf=xp+c_pag,xt=xf+c_pf;
    int xn2=xt+c_tick;

    Ret(MX,y0,CONTENT_W,16,C_FUNDO_SEC);
    Texto(xn,y0+3,"TESTE",C_TEXTO_FRACO,1);
    Texto(xd,y0+3,"DESCRICAO",C_TEXTO_FRACO,1);
    Texto(xe,y0+3,"ESTADO",C_TEXTO_FRACO,1);
    Texto(xp,y0+3,"PAG+",C_TEXTO_FRACO,1);
    Texto(xf,y0+3,"#PF+",C_TEXTO_FRACO,1);
    Texto(xt,y0+3,"TICKS",C_TEXTO_FRACO,1);
    Texto(xn2,y0+3,"NOTA",C_TEXTO_FRACO,1);
    Ret(MX,y0+16,CONTENT_W,1,C_BORDA_MEDIA);

    int yy=y0+22;
    for(int i=0;i<N_TESTES;i++){
        if(i%2==0) Ret(MX,yy-3,CONTENT_W,20,0xF8F8F8);
        Texto(xn,yy,g_res[i].nome,C_TEXTO,1);
        Texto(xd,yy,g_res[i].desc,C_TEXTO_FRACO,1);

        char b[32];
        if(g_res[i].estado==0){
            Texto(xe,yy,"--",C_TEXTO_MUTED,1);
            Texto(xp,yy,"-",C_TEXTO_MUTED,1);
            Texto(xf,yy,"-",C_TEXTO_MUTED,1);
            Texto(xt,yy,"-",C_TEXTO_MUTED,1);
            Texto(xn2,yy,"nao executado",C_TEXTO_MUTED,1);
        } else {
            uint32_t ce=(g_res[i].estado==1)?C_VERDE:
                        ((g_res[i].estado==2)?C_VERMELHO:
                        ((g_res[i].estado==4)?C_CIANO:C_AMBAR));
            Texto(xe,yy,Nome_Estado(g_res[i].estado),ce,1);
            s_copy(b,sizeof(b),""); u64_cat(b,sizeof(b),g_res[i].pag_ganhas);
            Texto(xp,yy,b,C_TEXTO,1);
            s_copy(b,sizeof(b),""); u64_cat(b,sizeof(b),g_res[i].pf);
            Texto(xf,yy,b,C_TEXTO,1);
            s_copy(b,sizeof(b),""); u64_cat(b,sizeof(b),g_res[i].ticks);
            Texto(xt,yy,b,C_TEXTO_FRACO,1);
            Texto(xn2,yy,g_res[i].nota,ce,1);
        }
        yy+=20;
    }
}

static void Desenhar_Diag(void) {
    int y=LY_DIAG;
    Ret(MX,y,CONTENT_W,DIAG_H,C_CARD);
    Contorno(MX,y,CONTENT_W,DIAG_H,C_BORDA_MEDIA);

    char b[240];
    int textw=CONTENT_W-210;
    (void)textw;

    if (!g_si_ok) {
        Texto(MX+10,y+8,"SYSCALL 97 INDISPONIVEL",C_VERMELHO,1);
        Texto(MX+10,y+26,"sys_stack_info() devolveu erro. Verificar o case SYS_STACK_INFO",C_TEXTO_FRACO,1);
        Texto(MX+10,y+42,"em syscall.c, proc_get_stack_info em proc.c, e o numero 97",C_TEXTO_FRACO,1);
        Texto(MX+10,y+58,"nos dois headers (syscall.h e liblib.h).",C_TEXTO_FRACO,1);
    } else if (!g_coerente) {
        Texto(MX+10,y+8,"INCOERENCIA NOS CONTADORES DO KERNEL",C_VERMELHO,1);
        s_copy(b,sizeof(b),"Paginas ganhas ");
        u64_cat(b,sizeof(b),g_paginas-g_base_paginas);
        s_cat(b,sizeof(b)," vs crescimentos ");
        u64_cat(b,sizeof(b),g_crescimentos-g_base_cresc);
        s_cat(b,sizeof(b),"  (dif ");
        i64_cat(b,sizeof(b),g_coerencia_dif);
        s_cat(b,sizeof(b),")");
        Texto(MX+10,y+26,b,C_VERMELHO,1);
        Texto(MX+10,y+42,"Cada pagina mapeada devia corresponder a um #PF atendido.",C_TEXTO_FRACO,1);
        Texto(MX+10,y+58,"Verificar stack_try_grow: incrementa stack_pages e growth_faults juntos?",C_TEXTO_FRACO,1);
        Texto(MX+10,y+74,"Ou ha mapeamento feito por outro caminho (loader, sbrk).",C_TEXTO_MUTED,1);
    } else if (g_n_corridos==0) {
        Texto(MX+10,y+8,"NENHUM TESTE EXECUTADO",C_AMBAR,1);
        Texto(MX+10,y+26,"Prima A para a suite, ou 1/2/3/5/6/7 para testes individuais.",C_TEXTO_FRACO,1);
        Texto(MX+10,y+42,"R repoe os resultados. I mostra o estado detalhado da pilha.",C_TEXTO_FRACO,1);
        Texto(MX+10,y+58,"O T7 exige page faults: prova o DSG mesmo com pilha ja mapeada.",C_TEXTO_MUTED,1);
    } else if (g_n_falha) {
        Texto(MX+10,y+8,"DIAGNOSTICO: FALHAS DETECTADAS",C_VERMELHO,1);
        int idx=-1;
        for(int i=0;i<N_TESTES;i++) if(g_res[i].estado==2){idx=i;break;}
        if(idx>=0){
            s_copy(b,sizeof(b),g_res[idx].nome);
            s_cat(b,sizeof(b)," falhou: ");
            s_cat(b,sizeof(b),g_res[idx].nota);
            Texto(MX+10,y+26,b,C_VERMELHO,1);
            const char* dica="Ver os marcadores [DSG] no serial.";
            if(idx==2) dica="ALIASING: verificar vmm_map_user e pmm_alloc_block.";
            if(idx==3) dica="stack_mapped_bottom nao mantido entre chamadas.";
            if(idx==0) dica="Guarda de proximidade ao RSP apertada. Ver proc.h.";
            if(idx==1) dica="Salto de RSP excede USER_STACK_GUARD_BYTES.";
            if(idx==4) dica="Orcamento ou mapeamento em profundidade.";
            if(idx==5) dica="Corrupcao em recursao profunda. Ver VMM/PMM.";
            Texto(MX+10,y+42,dica,C_TEXTO_FRACO,1);
        }
        Texto(MX+10,y+58,"Os marcadores [DSG] no serial dizem qual guarda recusou.",C_TEXTO_MUTED,1);
    } else if (g_n_inconc) {
        Texto(MX+10,y+8,"DIAGNOSTICO: INCONCLUSIVO",C_AMBAR,1);
        if(!g_instr_ok){
            Texto(MX+10,y+26,"A syscall responde mas os campos nao sao plausiveis.",C_TEXTO_FRACO,1);
            Texto(MX+10,y+42,"create_process inicializa stack_pages e stack_mapped_bottom?",C_TEXTO_FRACO,1);
            Texto(MX+10,y+58,"Ou a estrutura esta desalinhada entre kernel e SDK.",C_AMBAR,1);
        } else {
            Texto(MX+10,y+26,"Nenhum #PF ocorreu e nunca houve crescimento nesta instancia.",C_TEXTO_FRACO,1);
            Texto(MX+10,y+42,"O ELF loader pode estar a mapear a pilha toda no arranque.",C_TEXTO_FRACO,1);
            Texto(MX+10,y+58,"Comparar com USER_STACK_INIT_PAGES (6 paginas).",C_AMBAR,1);
        }
    } else if (g_n_jaex) {
        Texto(MX+10,y+8,"DIAGNOSTICO: DSG COMPROVADO",C_CIANO,1);
        s_copy(b,sizeof(b),"");
        u64_cat(b,sizeof(b),g_n_ok);
        s_cat(b,sizeof(b)," testes mediram crescimento, ");
        u64_cat(b,sizeof(b),g_n_jaex);
        s_cat(b,sizeof(b)," reutilizaram paginas ja mapeadas.");
        Texto(MX+10,y+26,b,C_TEXTO_FRACO,1);
        Texto(MX+10,y+42,"Reutilizar e o comportamento correcto: a pilha nao encolhe.",C_TEXTO_FRACO,1);
        s_copy(b,sizeof(b),"Total ");
        u64_cat(b,sizeof(b),g_crescimentos);
        s_cat(b,sizeof(b)," crescimentos, ");
        u64_cat(b,sizeof(b),g_paginas);
        s_cat(b,sizeof(b)," paginas. Coerencia verificada.");
        Texto(MX+10,y+58,b,C_TEXTO_MUTED,1);
        Texto(MX+10,y+74,"Para ver crescimento novo: R repoe resultados, ou reabrir o app.",C_TEXTO_MUTED,1);
    } else {
        Texto(MX+10,y+8,"DIAGNOSTICO: DSG OPERACIONAL E COMPROVADO",C_VERDE,1);
        s_copy(b,sizeof(b),"Todos os ");
        u64_cat(b,sizeof(b),g_n_ok);
        s_cat(b,sizeof(b)," testes passaram com medicao real.");
        Texto(MX+10,y+26,b,C_TEXTO_FRACO,1);
        Texto(MX+10,y+42,"Crescimento, integridade, reutilizacao e #PF forcados correctos.",C_TEXTO_FRACO,1);
        s_copy(b,sizeof(b),"Paginas ");
        u64_cat(b,sizeof(b),g_paginas);
        s_cat(b,sizeof(b),"  |  crescimentos ");
        u64_cat(b,sizeof(b),g_crescimentos);
        s_cat(b,sizeof(b),"  |  coerencia OK");
        Texto(MX+10,y+58,b,C_TEXTO_MUTED,1);
    }

    /* mini-grafico */
    if(g_hist_n>0){
        int bx=MX+CONTENT_W-190,by=y+10,bw=180,bh=DIAG_H-20;
        Ret(bx,by,bw,bh,C_GRAF_FUNDO);
        Contorno(bx,by,bw,bh,C_BORDA_MEDIA);
        Texto(bx+4,by+3,"PAGINAS POR TESTE",C_TEXTO_MUTED,1);
        uint64_t mx=1;
        for(int i=0;i<g_hist_n;i++) if(Hist_Get(i)>mx)mx=Hist_Get(i);
        int n=g_hist_n; if(n>28)n=28;
        int start=g_hist_n-n, cw=(bw-8)/28;
        for(int i=0;i<n;i++){
            uint64_t v=Hist_Get(start+i);
            int hh=(int)((v*(bh-22))/mx);
            if(hh<1&&v>0)hh=1;
            Ret(bx+4+i*cw,by+bh-4-hh,cw-1,hh,v>0?C_AZUL:0xD0D0D0);
        }
    }
}

static void Desenhar_Tudo(void) {
    char nota[128];
    s_copy(nota,sizeof(nota),"exec ");
    u64_cat(nota,sizeof(nota),g_execucoes);
    s_cat(nota,sizeof(nota),"  suite #");
    u64_cat(nota,sizeof(nota),g_suites);
    s_cat(nota,sizeof(nota),"  |  "); s_cat(nota,sizeof(nota),BUILD_TAG);
    Secao(LY_SEC1,"ESTADO DA PILHA DO PROCESSO",nota);
    Desenhar_Cards();

    Secao(LY_SEC2,"MAPA DE OCUPACAO","verde escuro = inicial, claro = ganho");
    Desenhar_Mapa();

    Secao(LY_SEC3,"RESULTADOS POR TESTE","1 2 3 5 6 7 individual | A suite | R repor");
    Desenhar_Tabela();

    Secao(LY_SEC4,"DIAGNOSTICO DO SUBSISTEMA","interpretacao automatica");
    Desenhar_Diag();

    Secao(LY_SEC5,"REGISTO DE EVENTOS","L limpar  |  E exportar  |  F5 actualizar");
}

static void Flush_Grafico(void) {
    if(my_app_slot<0||!MyApp.MainWindow)return;
    gui_draw_form((TForm*)MyApp.MainWindow);
    gui_render_form((TForm*)MyApp.MainWindow);
    Desenhar_Tudo();
    OS_IPC_FlipBuffers(my_app_slot,WIN_W,WIN_H);
}

/* ============================================================================
   [10] EXPORTAR — nome unico por PID
============================================================================ */

static void Exportar(void) {
    char cab[2200], v[32], nome[32];

    s_copy(cab,sizeof(cab),APP_NAME); s_cat(cab,sizeof(cab)," ");
    s_cat(cab,sizeof(cab),APP_VER); s_cat(cab,sizeof(cab)," - RELATORIO\n");
    s_cat(cab,sizeof(cab),"Gerenciador de Diagnostico do Dynamic Stack Growth\n");
    s_cat(cab,sizeof(cab),"BUILD: "); s_cat(cab,sizeof(cab),BUILD_TAG);
    s_cat(cab,sizeof(cab),"\nSYSCALL: SYS_STACK_INFO (97)\nPID: ");
    u64_cat(cab,sizeof(cab),sys_get_pid());
    s_cat(cab,sizeof(cab),"\n");

    s_cat(cab,sizeof(cab),"\n--- ESTADO ---\n");
    s_cat(cab,sizeof(cab),"Syscall: "); s_cat(cab,sizeof(cab),g_si_ok?"OK":"FALHOU");
    s_cat(cab,sizeof(cab),"\nInstrumentacao: "); s_cat(cab,sizeof(cab),g_instr_ok?"valida":"INVALIDA");
    s_cat(cab,sizeof(cab),"\nPaginas: "); u64_cat(cab,sizeof(cab),g_paginas);
    s_cat(cab,sizeof(cab),"\nBytes: "); fmt_bytes(v,sizeof(v),g_paginas*4096); s_cat(cab,sizeof(cab),v);
    s_cat(cab,sizeof(cab),"\nCrescimentos: "); u64_cat(cab,sizeof(cab),g_crescimentos);
    s_cat(cab,sizeof(cab),"\nBottom: 0x"); hex_cat(cab,sizeof(cab),g_bottom);
    s_cat(cab,sizeof(cab),"\nOrcamento: "); fmt_bytes(v,sizeof(v),g_max_bytes); s_cat(cab,sizeof(cab),v);
    s_cat(cab,sizeof(cab),"\nUso: "); u64_cat(cab,sizeof(cab),Uso_Pct()); s_cat(cab,sizeof(cab),"%\n");

    if (g_base_ok) {
        s_cat(cab,sizeof(cab),"\n--- BASELINE E COERENCIA ---\n");
        s_cat(cab,sizeof(cab),"Inicial: "); u64_cat(cab,sizeof(cab),g_base_paginas);
        s_cat(cab,sizeof(cab)," paginas, "); u64_cat(cab,sizeof(cab),g_base_cresc);
        s_cat(cab,sizeof(cab)," crescimentos\nGanho: ");
        u64_cat(cab,sizeof(cab),g_paginas-g_base_paginas);
        s_cat(cab,sizeof(cab)," paginas, ");
        u64_cat(cab,sizeof(cab),g_crescimentos-g_base_cresc);
        s_cat(cab,sizeof(cab)," #PF\nCoerencia: ");
        s_cat(cab,sizeof(cab),g_coerente?"IGUAIS (ok)":"DIVERGENTES");
        if(!g_coerente){ s_cat(cab,sizeof(cab)," dif "); i64_cat(cab,sizeof(cab),g_coerencia_dif); }
        s_cat(cab,sizeof(cab),"\n");
    }

    s_cat(cab,sizeof(cab),"\n--- RESULTADOS ---\n");
    for(int i=0;i<N_TESTES;i++){
        s_cat(cab,sizeof(cab),g_res[i].nome); s_cat(cab,sizeof(cab)," ");
        s_cat(cab,sizeof(cab),g_res[i].desc); s_cat(cab,sizeof(cab),": ");
        s_cat(cab,sizeof(cab),Nome_Estado_Longo(g_res[i].estado));
        if(g_res[i].estado==0){ s_cat(cab,sizeof(cab),"\n"); continue; }
        s_cat(cab,sizeof(cab),"  pag+"); u64_cat(cab,sizeof(cab),g_res[i].pag_ganhas);
        s_cat(cab,sizeof(cab)," #PF+"); u64_cat(cab,sizeof(cab),g_res[i].pf);
        s_cat(cab,sizeof(cab)," ticks "); u64_cat(cab,sizeof(cab),g_res[i].ticks);
        s_cat(cab,sizeof(cab),"  "); s_cat(cab,sizeof(cab),g_res[i].nota);
        s_cat(cab,sizeof(cab),"\n");
    }
    s_cat(cab,sizeof(cab),"\nTotais: "); u64_cat(cab,sizeof(cab),g_n_ok);
    s_cat(cab,sizeof(cab)," ok, "); u64_cat(cab,sizeof(cab),g_n_jaex);
    s_cat(cab,sizeof(cab)," ja exerc, "); u64_cat(cab,sizeof(cab),g_n_inconc);
    s_cat(cab,sizeof(cab)," inconcl, "); u64_cat(cab,sizeof(cab),g_n_falha);
    s_cat(cab,sizeof(cab)," falhas\n");

    s_cat(cab,sizeof(cab),"\n--- REGISTO ---\n");
    const char* txt=MemoLog?GUI_Memo_GetText(MemoLog):NULL;

    s_copy(nome,sizeof(nome),"DSG_");
    u64_cat(nome,sizeof(nome),sys_get_pid());
    s_cat(nome,sizeof(nome),".TXT");

    sys_fat_chdir("/");
    int r1=sys_fat_write(nome,(void*)cab,(uint32_t)strlen(cab));
    int r2=(txt&&txt[0])?sys_fat_append(nome,(char*)txt,(uint32_t)strlen(txt)):0;

    if(r1==0&&r2==0){
        char m[MSG_LEN];
        s_copy(m,sizeof(m),"Exportado: C:/"); s_cat(m,sizeof(m),nome);
        log_line(m); Set_Status(m);
    } else Set_Status("Falha ao exportar.");
}

/* ============================================================================
   [11] IPC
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
   [12] ACOES E TECLADO
============================================================================ */

static void OnT1(void* s){(void)s;Executar(0);}
static void OnT2(void* s){(void)s;Executar(1);}
static void OnT3(void* s){(void)s;Executar(2);}
static void OnT6(void* s){(void)s;Executar(3);}
static void OnT5(void* s){(void)s;Executar(4);}
static void OnT7(void* s){(void)s;Executar(5);}
static void OnSuite(void* s){(void)s;Suite();}
static void OnInfo(void* s){(void)s;Mostrar_Info();}
static void OnReset(void* s){(void)s;Reset_Resultados();}
static void OnExport(void* s){(void)s;Exportar();}
static void OnClear(void* s){
    (void)s;
    if(MemoLog)GUI_Memo_Clear(MemoLog);
    g_tick_base=get_system_ticks();
    log_line("Registo limpo.");
    Set_Status("Pronto.");
}

static bool Handle_Key(char key){
    if(key==0)return false;
    unsigned char k=(unsigned char)key;
    if(k=='1'){OnT1(NULL);return true;}
    if(k=='2'){OnT2(NULL);return true;}
    if(k=='3'){OnT3(NULL);return true;}
    if(k=='6'){OnT6(NULL);return true;}
    if(k=='5'){OnT5(NULL);return true;}
    if(k=='7'){OnT7(NULL);return true;}
    if(k=='a'||k=='A'){OnSuite(NULL);return true;}
    if(k=='i'||k=='I'){OnInfo(NULL);return true;}
    if(k=='r'||k=='R'){OnReset(NULL);return true;}
    if(k=='e'||k=='E'){OnExport(NULL);return true;}
    if(k=='l'||k=='L'){OnClear(NULL);return true;}
    if(k==K_F5){Coletar();Verificar_Instrumentacao();Set_Status("Estado actualizado.");return true;}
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

/* ============================================================================
   [13] LAYOUT
============================================================================ */

static int LarguraBtn(const char* txt){ return (int)strlen(txt)*8+22; }

static void Criar_Layout(void){
    int x=MX,y=LY_TOOLBAR,h=26,gap=4,w;

    /* ---- toolbar superior: 10 botoes, ~860 px ---- */
    const char* t1="T1 RECURSAO";
    const char* t2="T2 BLOCO";
    const char* t3="T3 ALIASING";
    const char* t6="T6 CICLOS";
    const char* t5="T5 2MB";
    const char* t7="T7 FORCADO";
    const char* ta="SUITE";
    const char* ti="ESTADO";
    const char* tr="REPOR";
    const char* te="EXPORTAR";

    w=LarguraBtn(t1); BtnT1=GUI_CreateButton(&MyApp,x,y,w,h,t1,OnT1); x+=w+gap;
    w=LarguraBtn(t2); BtnT2=GUI_CreateButton(&MyApp,x,y,w,h,t2,OnT2); x+=w+gap;
    w=LarguraBtn(t3); BtnT3=GUI_CreateButton(&MyApp,x,y,w,h,t3,OnT3); x+=w+gap;
    w=LarguraBtn(t6); BtnT6=GUI_CreateButton(&MyApp,x,y,w,h,t6,OnT6); x+=w+gap;
    w=LarguraBtn(t5); BtnT5=GUI_CreateButton(&MyApp,x,y,w,h,t5,OnT5); x+=w+gap;
    w=LarguraBtn(t7); BtnT7=GUI_CreateButton(&MyApp,x,y,w,h,t7,OnT7); x+=w+gap;
    w=LarguraBtn(ta); BtnSuite=GUI_CreateButton(&MyApp,x,y,w,h,ta,OnSuite); x+=w+gap;
    w=LarguraBtn(ti); BtnInfo=GUI_CreateButton(&MyApp,x,y,w,h,ti,OnInfo); x+=w+gap;
    w=LarguraBtn(tr); BtnReset=GUI_CreateButton(&MyApp,x,y,w,h,tr,OnReset); x+=w+gap;
    w=LarguraBtn(te); BtnExport=GUI_CreateButton(&MyApp,x,y,w,h,te,OnExport);

    /* ==========================================================
       [FIX v5.1] LIMPAR saiu do toolbar superior.
       
       Com 11 botoes a soma passava dos 920 px da janela e o ultimo
       ficava cortado. Agora vive na linha de acoes do registo,
       onde ha espaco e faz mais sentido contextual.
    ========================================================== */
    {
        int bx=MX, by=LY_LOGBAR;
        const char* tl="LIMPAR REGISTO (L)";
        w=LarguraBtn(tl);
        BtnClear=GUI_CreateButton(&MyApp,bx,by,w,h,tl,OnClear);
        bx+=w+8;

        /* etiqueta informativa a direita do botao */
        GUI_CreateLabel(&MyApp,bx,by+7,
            "F5 actualizar estado  |  I estado detalhado  |  E exportar relatorio");
    }

    MemoLog=GUI_CreateMemo(&MyApp,MX,LY_LOG,CONTENT_W,LOG_H);
    if(MemoLog&&MemoLog->KernelHandle)
        gui_set_prop((void*)MemoLog->KernelHandle,PROP_COLOR,C_BRANCO);

    LblStatus=GUI_CreateLabel(&MyApp,MX,LY_STATUS,"Pronto.");

    Reg(BtnT1);Reg(BtnT2);Reg(BtnT3);Reg(BtnT6);Reg(BtnT5);Reg(BtnT7);
    Reg(BtnSuite);Reg(BtnInfo);Reg(BtnReset);Reg(BtnExport);Reg(BtnClear);
}

/* ============================================================================
   [14] MAIN
============================================================================ */

int main(int argc,char* argv[]){
    (void)argc;(void)argv;
    static int ultimo_x=0,ultimo_y=0,mouse_hold=0;
    static int click_cool=0,click_quiet=CLICK_QUIET,mouse_down=0;
    bool primeiro=true,ultimo_foco=false;

    graphics_init_app(WIN_W,WIN_H);
    wm_init();

    /* registo com nome curto para a lista de janelas */
    my_app_slot=OS_IPC_RegisterApp(APP_SHORT,WIN_W,WIN_H);
    if(my_app_slot==-1)return -1;
    graphics_set_slot(my_app_slot);

    /* barra de titulo com o nome REAL do que a ferramenta e e faz */
    GUI_InitApplication(&MyApp,my_app_slot,APP_TITLE,WIN_W,WIN_H);
    if(MyApp.MainWindow)gui_set_prop(MyApp.MainWindow,PROP_COLOR,C_JANELA);

    Criar_Layout();

    log_raw("==========================================================");
    log_raw(APP_NAME " " APP_VER);
    log_raw("Gerenciador de Diagnostico do Dynamic Stack Growth");
    log_raw("LBF-OS 64 bits - subsistema de memoria dinamica");
    log_raw("==========================================================");
    log_raw("");
    log_raw("Medicao via SYS_STACK_INFO (97), estrutura de 32 bytes.");
    log_raw("");
    log_raw("Atalhos: 1 2 3 5 6 7 testes | A suite | R repor | I estado");
    log_raw("         E exportar | L limpar | F5 actualizar");
    log_raw("");
    log_raw("ESTADOS: OK = mediu crescimento | JA EXERC. = reutilizou");
    log_raw("         INCONCL. = nada cresceu | FALHA = erro real");
    log_raw("");

    g_tick_base=get_system_ticks();
    Coletar();
    Verificar_Instrumentacao();
    Recalcular_Totais();

    {
        char m[MSG_LEN];
        s_copy(m,sizeof(m),"Build "); s_cat(m,sizeof(m),BUILD_TAG);
        s_cat(m,sizeof(m),"  |  pid "); u64_cat(m,sizeof(m),sys_get_pid());
        s_cat(m,sizeof(m),"  |  paginas iniciais "); u64_cat(m,sizeof(m),g_paginas);
        log_raw(m);
    }
    log_raw("");

    if(!g_si_ok) Set_Status("SYS_STACK_INFO indisponivel. Ver case 97.");
    else if(!g_instr_ok) Set_Status("Campos invalidos. Ver create_process.");
    else Set_Status("Pronto. A = suite completa, R = repor resultados.");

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
