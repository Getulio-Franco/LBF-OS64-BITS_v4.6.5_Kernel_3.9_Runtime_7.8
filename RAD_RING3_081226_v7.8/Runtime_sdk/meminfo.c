/* ============================================================================
   LBF MEMINFO v2.0 - Monitor de Memoria Fisica (Ring 3)
   
   Monitor profissional com serie temporal, analise de deltas e deteccao
   de vazamento. Consulta as syscalls de memoria do Kernel:
     - sys_get_total_memory()   total de RAM gerenciada pelo PMM
     - sys_get_used_memory()    paginas ocupadas
     - sys_get_free_memory()    paginas livres
   
   NOVIDADES v2.0
   - Grafico de linha com historico de 180 amostras (~90s a 500ms)
   - Escala automatica do eixo Y com faixa de valores legivel
   - Painel de metricas: pico, minimo livre, delta da sessao, tendencia
   - Detector de vazamento: compara baseline vs atual apos N amostras
   - Medidor de pressao com zonas coloridas e marcadores de limite
   - Barra de ocupacao segmentada com escala percentual
   - Cartoes com hierarquia tipografica e indicador de variacao
   - Log com timestamp relativo e classificacao por severidade
   - Teclas de atalho: F5 atualizar, ESPACO auto, P processos,
     T teste, E exportar, L limpar, G grafico, ESC pausa auto
   
   ARQUITETURA
   - Nao-bloqueante: coleta em passo unico no loop principal
   - Redraw so quando ha mudanca ou interacao
   - Serie temporal em buffer circular de tamanho fixo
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

#define APP_TITLE       "LBF MemInfo v2.0"

#define WIN_W           880
#define WIN_H           640

#define MSG_LEN         256
#define MAX_PROCS       32
#define SERIE_LEN       180      /* amostras no grafico */

#define CLICK_COOLDOWN  8
#define CLICK_QUIET     3

#define K_ESC           27
#define K_F5            133
#define K_UP            17
#define K_DOWN          18
#define K_PGUP          23
#define K_PGDN          24

/* --- Layout vertical --- */
#define LY_TOOLBAR      38
#define LY_SEC1         74       /* titulo secao resumo */
#define LY_CARDS        92
#define CARDS_H         66
#define LY_SEC2         172      /* titulo secao ocupacao */
#define LY_BAR          190
#define BAR_H           26
#define LY_SCALE        220
#define LY_SEC3         244      /* titulo secao grafico */
#define LY_GRAPH        262
#define GRAPH_H         132
#define LY_SEC4         408      /* titulo secao log */
#define LY_LOG          426
#define LOG_H           168
#define LY_STATUS       606

/* --- Layout horizontal --- */
#define MX              14
#define CONTENT_W       (WIN_W - MX*2)

/* --- Paleta --- */
#define C_JANELA        0xD8D8D8
#define C_FUNDO_SEC     0xECECEC
#define C_CARD          0xF4F4F4
#define C_CARD_ALT      0xE8E8E8
#define C_BRANCO        0xFFFFFF
#define C_PRETO         0x101010
#define C_TEXTO         0x202020
#define C_TEXTO_FRACO   0x606060
#define C_TEXTO_MUTED   0x888888
#define C_BORDA_CLARA   0xFFFFFF
#define C_BORDA_ESCURA  0x909090
#define C_BORDA_MEDIA   0xB0B0B0
#define C_GRADE         0xD0D0D0
#define C_GRADE_FORTE   0xB8B8B8

#define C_AZUL          0x1B4F8A
#define C_AZUL_CLARO    0x3A7BC8
#define C_VERDE         0x1D7A3E
#define C_VERDE_CLARO   0x35B05F
#define C_AMBAR         0xC07800
#define C_VERMELHO      0xA32020
#define C_ROXO          0x6B3FA0
#define C_CIANO         0x1B7A8A

#define C_GRAF_FUNDO    0xFAFAFA
#define C_GRAF_LINHA    0x1B4F8A
#define C_GRAF_FILL     0xDCE8F4
#define C_GRAF_PICO     0xA32020

int my_app_slot = -1;
TGUIEnvironment MyApp;

/* --- Controles --- */
static TGUIControl* BtnAtualizar  = NULL;
static TGUIControl* BtnAuto       = NULL;
static TGUIControl* BtnProcessos  = NULL;
static TGUIControl* BtnTeste      = NULL;
static TGUIControl* BtnExportar   = NULL;
static TGUIControl* BtnLimpar     = NULL;
static TGUIControl* BtnBaseline   = NULL;

static TGUIControl* MemoLog       = NULL;
static TGUIControl* LblStatus     = NULL;

/* ============================================================================
   [2] ESTADO
============================================================================ */

/* Leituras atuais */
static uint64_t g_total = 0;
static uint64_t g_used  = 0;
static uint64_t g_free  = 0;
static uint32_t g_pct   = 0;

/* Metricas acumuladas */
static uint64_t g_pico_used  = 0;
static uint64_t g_min_free   = 0xFFFFFFFFFFFFFFFFULL;
static uint64_t g_baseline   = 0;      /* referencia para detectar vazamento */
static uint64_t g_anterior   = 0;      /* leitura anterior, para delta */
static int64_t  g_delta_inst = 0;      /* variacao da ultima amostra */
static uint32_t g_amostras   = 0;
static uint32_t g_tick_base  = 0;      /* ticks no inicio, para timestamp */

/* Serie temporal circular */
static uint64_t g_serie[SERIE_LEN];
static int      g_serie_n    = 0;      /* quantas preenchidas */
static int      g_serie_head = 0;      /* proxima posicao a escrever */

/* Controle de atualizacao */
static bool     g_auto       = true;
static uint32_t g_tick_cnt   = 0;
static uint32_t g_intervalo  = 30;     /* ~500ms */
static bool     g_mostra_graf = true;

/* Teste de alocacao */
static void*    g_test_ptr   = NULL;
static uint32_t g_test_kb    = 256;

static char     g_status[MSG_LEN] = "Pronto.";

static void Flush_Grafico(void);
static void Set_Status(const char* m);
static void log_line(const char* m);

/* ============================================================================
   [3] HELPERS DE TEXTO
============================================================================ */

static void s_copy(char* o, size_t n, const char* i) {
    if (!o || n == 0) return;
    if (!i) i = "";
    strncpy(o, i, n-1);
    o[n-1] = '\0';
}
static void s_cat(char* o, size_t n, const char* i) {
    if (!o || n == 0 || !i) return;
    size_t u = strlen(o);
    if (u >= n-1) return;
    strncat(o, i, n-u-1);
    o[n-1] = '\0';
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

/* Formata bytes com unidade apropriada e uma casa decimal em MB/GB */
static void fmt_bytes(char* o, size_t n, uint64_t b) {
    o[0] = '\0';
    const uint64_t KB = 1024ULL;
    const uint64_t MB = KB*1024ULL;
    const uint64_t GB = MB*1024ULL;

    if (b >= GB) {
        u64_cat(o, n, b/GB);
        s_cat(o, n, ".");
        u64_cat(o, n, ((b%GB)*10)/GB);
        s_cat(o, n, " GB");
    } else if (b >= MB) {
        u64_cat(o, n, b/MB);
        s_cat(o, n, ".");
        u64_cat(o, n, ((b%MB)*10)/MB);
        s_cat(o, n, " MB");
    } else if (b >= KB) {
        u64_cat(o, n, b/KB);
        s_cat(o, n, " KB");
    } else {
        u64_cat(o, n, b);
        s_cat(o, n, " B");
    }
}

/* Versao curta sem espaco, para o grafico */
static void fmt_curto(char* o, size_t n, uint64_t b) {
    o[0] = '\0';
    const uint64_t MB = 1024ULL*1024ULL;
    const uint64_t GB = MB*1024ULL;
    if (b >= GB) {
        u64_cat(o, n, b/GB); s_cat(o, n, ".");
        u64_cat(o, n, ((b%GB)*10)/GB); s_cat(o, n, "G");
    } else if (b >= MB) {
        u64_cat(o, n, b/MB); s_cat(o, n, "M");
    } else {
        u64_cat(o, n, b/1024ULL); s_cat(o, n, "K");
    }
}

/* ============================================================================
   [4] LOG COM TIMESTAMP E SEVERIDADE
============================================================================ */

static void log_raw(const char* m) {
    char buf[600];
    s_copy(buf, sizeof(buf), m);
    s_cat(buf, sizeof(buf), "\n");
    if (MemoLog) GUI_Memo_AddStr(MemoLog, buf);
}

/* Prefixa com tempo decorrido em segundos desde o inicio */
static void log_line(const char* m) {
    uint32_t agora = (uint32_t)get_system_ticks();
    uint32_t seg = (agora - g_tick_base) / 100;
    char b[600];
    s_copy(b, sizeof(b), "[");
    u64_cat(b, sizeof(b), seg/60);
    s_cat(b, sizeof(b), ":");
    uint32_t ss = seg%60;
    if (ss < 10) s_cat(b, sizeof(b), "0");
    u64_cat(b, sizeof(b), ss);
    s_cat(b, sizeof(b), "] ");
    s_cat(b, sizeof(b), m);
    log_raw(b);
}

static void log_clear(void) { if (MemoLog) GUI_Memo_Clear(MemoLog); }

/* ============================================================================
   [5] COLETA E ANALISE
============================================================================ */

static void Serie_Push(uint64_t v) {
    g_serie[g_serie_head] = v;
    g_serie_head = (g_serie_head + 1) % SERIE_LEN;
    if (g_serie_n < SERIE_LEN) g_serie_n++;
}

/* Le a serie na ordem cronologica: idx 0 = mais antiga */
static uint64_t Serie_Get(int idx) {
    if (idx < 0 || idx >= g_serie_n) return 0;
    int start = (g_serie_n < SERIE_LEN) ? 0 : g_serie_head;
    return g_serie[(start + idx) % SERIE_LEN];
}

static void Coletar(bool registrar) {
    uint64_t ant = g_used;

    g_total = sys_get_total_memory();
    g_used  = sys_get_used_memory();
    g_free  = sys_get_free_memory();
    g_amostras++;

    g_delta_inst = (int64_t)g_used - (int64_t)ant;
    g_anterior = ant;

    if (g_used > g_pico_used) g_pico_used = g_used;
    if (g_free < g_min_free)  g_min_free  = g_free;
    if (g_baseline == 0)      g_baseline  = g_used;

    uint64_t base = (g_total > 0) ? g_total : (g_used + g_free);
    g_pct = (base > 0) ? (uint32_t)((g_used * 100ULL) / base) : 0;
    if (g_pct > 100) g_pct = 100;

    Serie_Push(g_used);

    if (registrar) {
        char st[24], su[24], sf[24], m[MSG_LEN];
        fmt_bytes(st, sizeof(st), g_total);
        fmt_bytes(su, sizeof(su), g_used);
        fmt_bytes(sf, sizeof(sf), g_free);

        s_copy(m, sizeof(m), "#");
        u64_cat(m, sizeof(m), g_amostras);
        s_cat(m, sizeof(m), "  uso=");
        s_cat(m, sizeof(m), su);
        s_cat(m, sizeof(m), "  livre=");
        s_cat(m, sizeof(m), sf);
        s_cat(m, sizeof(m), "  (");
        u64_cat(m, sizeof(m), g_pct);
        s_cat(m, sizeof(m), "%)");
        if (g_delta_inst != 0) {
            char d[24];
            fmt_bytes(d, sizeof(d), (uint64_t)(g_delta_inst<0?-g_delta_inst:g_delta_inst));
            s_cat(m, sizeof(m), "  delta=");
            if (g_delta_inst > 0) s_cat(m, sizeof(m), "+");
            else s_cat(m, sizeof(m), "-");
            s_cat(m, sizeof(m), d);
        }
        log_line(m);
    }
}

/* ============================================================================
   [6] PRIMITIVAS DE DESENHO
============================================================================ */

static void Ret(int x,int y,int w,int h,uint32_t c) {
    if (w>0 && h>0) sys_draw_rect(x,y,w,h,c);
}

/* Moldura classica: luz em cima/esquerda, sombra embaixo/direita */
static void Moldura(int x,int y,int w,int h) {
    Ret(x,     y,     w, 1, C_BORDA_CLARA);
    Ret(x,     y,     1, h, C_BORDA_CLARA);
    Ret(x,     y+h-1, w, 1, C_BORDA_ESCURA);
    Ret(x+w-1, y,     1, h, C_BORDA_ESCURA);
}

/* Moldura fina de um pixel em tom medio */
static void Contorno(int x,int y,int w,int h,uint32_t c) {
    Ret(x,     y,     w, 1, c);
    Ret(x,     y+h-1, w, 1, c);
    Ret(x,     y,     1, h, c);
    Ret(x+w-1, y,     1, h, c);
}

static void Texto(int x,int y,const char* s,uint32_t c,int scale) {
    sys_draw_string(x,y,(char*)s,c,scale);
}

static int TextoW(const char* s,int scale) { return (int)strlen(s)*8*scale; }

static void TextoCentro(int cx,int y,const char* s,uint32_t c,int scale) {
    Texto(cx - TextoW(s,scale)/2, y, s, c, scale);
}

static void TextoDireita(int rx,int y,const char* s,uint32_t c,int scale) {
    Texto(rx - TextoW(s,scale), y, s, c, scale);
}

/* Titulo de secao com linha divisoria */
static void Secao(int y,const char* titulo,const char* nota) {
    Ret(MX, y, CONTENT_W, 16, C_FUNDO_SEC);
    Texto(MX+4, y+4, titulo, C_TEXTO, 1);
    if (nota && nota[0]) TextoDireita(MX+CONTENT_W-4, y+4, nota, C_TEXTO_MUTED, 1);
    Ret(MX, y+16, CONTENT_W, 1, C_BORDA_MEDIA);
}

/* ============================================================================
   [7] CARTOES DE METRICA
============================================================================ */

static void Card(int x,int y,int w,int h,
                 const char* titulo, const char* valor,
                 const char* sub, uint32_t cor_valor, uint32_t cor_faixa) {
    Ret(x, y, w, h, C_CARD);
    Moldura(x, y, w, h);
    /* faixa colorida no topo identifica a metrica */
    Ret(x+1, y+1, w-2, 3, cor_faixa);

    Texto(x+10, y+12, titulo, C_TEXTO_FRACO, 1);
    Texto(x+10, y+28, valor, cor_valor, 2);
    if (sub && sub[0]) Texto(x+10, y+h-16, sub, C_TEXTO_MUTED, 1);
}

static void Desenhar_Cards(void) {
    int gap = 10;
    int cw = (CONTENT_W - gap*3) / 4;
    int x0 = MX;

    char s_tot[24], s_use[24], s_fre[24], s_pic[24], sub[48];

    fmt_bytes(s_tot, sizeof(s_tot), g_total);
    fmt_bytes(s_use, sizeof(s_use), g_used);
    fmt_bytes(s_fre, sizeof(s_fre), g_free);
    fmt_bytes(s_pic, sizeof(s_pic), g_pico_used);

    /* 1. Total */
    s_copy(sub, sizeof(sub), "gerenciada pelo PMM");
    Card(x0, LY_CARDS, cw, CARDS_H, "MEMORIA TOTAL", s_tot, sub, C_AZUL, C_AZUL);

    /* 2. Em uso, com percentual */
    s_copy(sub, sizeof(sub), "");
    u64_cat(sub, sizeof(sub), g_pct);
    s_cat(sub, sizeof(sub), "% da RAM");
    uint32_t c_use = (g_pct>=85)?C_VERMELHO:((g_pct>=60)?C_AMBAR:C_VERDE);
    Card(x0+cw+gap, LY_CARDS, cw, CARDS_H, "EM USO", s_use, sub, c_use, c_use);

    /* 3. Livre */
    uint64_t pct_livre = (g_total>0)?(g_free*100ULL/g_total):0;
    s_copy(sub, sizeof(sub), "");
    u64_cat(sub, sizeof(sub), pct_livre);
    s_cat(sub, sizeof(sub), "% disponivel");
    Card(x0+(cw+gap)*2, LY_CARDS, cw, CARDS_H, "LIVRE", s_fre, sub, C_VERDE, C_VERDE);

    /* 4. Pico da sessao */
    uint64_t pct_pico = (g_total>0)?(g_pico_used*100ULL/g_total):0;
    s_copy(sub, sizeof(sub), "max ");
    u64_cat(sub, sizeof(sub), pct_pico);
    s_cat(sub, sizeof(sub), "% atingido");
    Card(x0+(cw+gap)*3, LY_CARDS, cw, CARDS_H, "PICO DA SESSAO", s_pic, sub, C_ROXO, C_ROXO);
}

/* ============================================================================
   [8] BARRA DE OCUPACAO SEGMENTADA
============================================================================ */

static void Desenhar_Barra(void) {
    int bx = MX, by = LY_BAR, bw = CONTENT_W, bh = BAR_H;

    Ret(bx, by, bw, bh, C_BRANCO);
    Contorno(bx, by, bw, bh, C_BORDA_ESCURA);

    int util = bw - 2;
    int w = (int)((uint64_t)util * g_pct / 100ULL);
    if (w < 0) w = 0;
    if (w > util) w = util;

    uint32_t cor = (g_pct>=85)?C_VERMELHO:((g_pct>=60)?C_AMBAR:C_VERDE);
    uint32_t clara = (g_pct>=85)?0xC85050:((g_pct>=60)?0xE0A040:C_VERDE_CLARO);

    if (w > 0) {
        Ret(bx+1, by+1, w, bh-2, cor);
        /* brilho no topo do preenchimento */
        Ret(bx+1, by+1, w, 3, clara);
    }

    /* marcadores de limite em 60% e 85% */
    int m60 = bx+1 + (int)((uint64_t)util*60/100);
    int m85 = bx+1 + (int)((uint64_t)util*85/100);
    for (int yy = by+1; yy < by+bh-1; yy++) {
        Ret(m60, yy, 1, 1, 0x806000);
        Ret(m85, yy, 1, 1, 0x802020);
    }

    /* texto central */
    char su[24], st[24], txt[96];
    fmt_bytes(su, sizeof(su), g_used);
    fmt_bytes(st, sizeof(st), g_total);
    s_copy(txt, sizeof(txt), "");
    u64_cat(txt, sizeof(txt), g_pct);
    s_cat(txt, sizeof(txt), "%   ");
    s_cat(txt, sizeof(txt), su);
    s_cat(txt, sizeof(txt), " / ");
    s_cat(txt, sizeof(txt), st);

    uint32_t ct = (w > bw/2) ? C_BRANCO : C_TEXTO;
    TextoCentro(bx+bw/2, by+9, txt, ct, 1);

    /* escala abaixo */
    int sy = LY_SCALE;
    for (int p = 0; p <= 100; p += 10) {
        int px = bx+1 + (int)((uint64_t)util*p/100);
        Ret(px, sy, 1, (p%50==0)?5:3, C_GRADE_FORTE);
        if (p%50==0) {
            char lb[8]; lb[0]='\0'; u64_cat(lb,sizeof(lb),p);
            s_cat(lb,sizeof(lb),"%");
            if (p == 0) Texto(px, sy+7, lb, C_TEXTO_MUTED, 1);
            else if (p == 100) TextoDireita(px+1, sy+7, lb, C_TEXTO_MUTED, 1);
            else TextoCentro(px, sy+7, lb, C_TEXTO_MUTED, 1);
        }
    }
}

/* ============================================================================
   [9] GRAFICO DE SERIE TEMPORAL
============================================================================ */

static void Desenhar_Grafico(void) {
    int gx = MX, gy = LY_GRAPH, gw = CONTENT_W, gh = GRAPH_H;

    /* area de plotagem recuada para os rotulos do eixo Y */
    int pad_l = 56, pad_r = 12, pad_t = 10, pad_b = 20;
    int px = gx + pad_l, py = gy + pad_t;
    int pw = gw - pad_l - pad_r, ph = gh - pad_t - pad_b;

    Ret(gx, gy, gw, gh, C_GRAF_FUNDO);
    Contorno(gx, gy, gw, gh, C_BORDA_ESCURA);

    if (g_serie_n < 2) {
        TextoCentro(gx+gw/2, gy+gh/2-4, "coletando amostras...", C_TEXTO_MUTED, 1);
        return;
    }

    /* faixa do eixo Y: min/max da serie com margem de 8% */
    uint64_t vmin = 0xFFFFFFFFFFFFFFFFULL, vmax = 0;
    for (int i = 0; i < g_serie_n; i++) {
        uint64_t v = Serie_Get(i);
        if (v < vmin) vmin = v;
        if (v > vmax) vmax = v;
    }
    uint64_t span = vmax - vmin;
    uint64_t marg = span / 12;
    if (marg < 1024ULL*1024ULL) marg = 1024ULL*1024ULL;   /* piso de 1 MB */
    if (vmin > marg) vmin -= marg; else vmin = 0;
    vmax += marg;
    if (vmax <= vmin) vmax = vmin + 1;
    span = vmax - vmin;

    /* grade horizontal com rotulos */
    for (int k = 0; k <= 4; k++) {
        int yy = py + (ph * k) / 4;
        Ret(px, yy, pw, 1, (k==0||k==4)?C_GRADE_FORTE:C_GRADE);
        uint64_t val = vmax - (span * k) / 4;
        char lb[24]; fmt_curto(lb, sizeof(lb), val);
        TextoDireita(px-6, yy-4, lb, C_TEXTO_MUTED, 1);
    }

    /* grade vertical a cada 30 amostras */
    for (int a = 0; a < g_serie_n; a += 30) {
        int xx = px + (pw * a) / (g_serie_n - 1);
        Ret(xx, py, 1, ph, C_GRADE);
    }

    /* preenche a area sob a curva */
    for (int i = 0; i < g_serie_n; i++) {
        uint64_t v = Serie_Get(i);
        int xx = px + (pw * i) / (g_serie_n - 1);
        int alt = (int)((uint64_t)ph * (v - vmin) / span);
        if (alt < 0) alt = 0;
        if (alt > ph) alt = ph;
        int yy = py + ph - alt;
        int nx = (i+1 < g_serie_n) ? px + (pw*(i+1))/(g_serie_n-1) : xx+1;
        int larg = nx - xx; if (larg < 1) larg = 1;
        if (xx+larg > px+pw) larg = px+pw-xx;
        if (larg > 0 && alt > 0) Ret(xx, yy, larg, alt, C_GRAF_FILL);
    }

    /* linha da serie: liga pontos consecutivos */
    int prev_x = 0, prev_y = 0;
    for (int i = 0; i < g_serie_n; i++) {
        uint64_t v = Serie_Get(i);
        int xx = px + (pw * i) / (g_serie_n - 1);
        int alt = (int)((uint64_t)ph * (v - vmin) / span);
        if (alt < 0) alt = 0;
        if (alt > ph) alt = ph;
        int yy = py + ph - alt;

        if (i > 0) {
            int dx = xx - prev_x, dy = yy - prev_y;
            int passos = (dx<0?-dx:dx);
            int ady = (dy<0?-dy:dy);
            if (ady > passos) passos = ady;
            if (passos < 1) passos = 1;
            for (int s = 0; s <= passos; s++) {
                int lx = prev_x + dx*s/passos;
                int ly = prev_y + dy*s/passos;
                Ret(lx, ly, 1, 1, C_GRAF_LINHA);
                if (ly+1 <= py+ph) Ret(lx, ly+1, 1, 1, C_AZUL_CLARO);
            }
        }
        prev_x = xx; prev_y = yy;
    }

    /* marcador do pico */
    for (int i = 0; i < g_serie_n; i++) {
        if (Serie_Get(i) == g_pico_used) {
            int xx = px + (pw*i)/(g_serie_n-1);
            int alt = (int)((uint64_t)ph*(g_pico_used-vmin)/span);
            if (alt > ph) alt = ph;
            int yy = py + ph - alt;
            Ret(xx-2, yy-2, 5, 5, C_GRAF_PICO);
            break;
        }
    }

    /* ponto atual destacado */
    {
        uint64_t v = Serie_Get(g_serie_n-1);
        int xx = px + pw - 1;
        int alt = (int)((uint64_t)ph*(v-vmin)/span);
        if (alt > ph) alt = ph;
        int yy = py + ph - alt;
        Ret(xx-3, yy-3, 7, 7, C_VERDE);
        Ret(xx-2, yy-2, 5, 5, C_VERDE_CLARO);
    }

    /* rotulos do eixo X */
    char lb[32];
    s_copy(lb, sizeof(lb), "-");
    u64_cat(lb, sizeof(lb), (uint64_t)((g_serie_n-1)*g_intervalo*16/1000));
    s_cat(lb, sizeof(lb), "s");
    Texto(px, py+ph+6, lb, C_TEXTO_MUTED, 1);
    TextoDireita(px+pw, py+ph+6, "agora", C_TEXTO_MUTED, 1);

    /* legenda no canto superior direito */
    char leg[64];
    s_copy(leg, sizeof(leg), "");
    u64_cat(leg, sizeof(leg), g_serie_n);
    s_cat(leg, sizeof(leg), " amostras");
    TextoDireita(px+pw-4, py+3, leg, C_TEXTO_MUTED, 1);
}

/* ============================================================================
   [10] PAINEL DE ANALISE (linha entre grafico e log)
============================================================================ */

static void Desenhar_Analise(void) {
    int y = LY_SEC3 + GRAPH_H + 22;
    /* fica dentro da faixa entre grafico e titulo do log */
    if (y > LY_SEC4 - 14) y = LY_SEC4 - 14;

    char b[128], v[24];
    int x = MX + 4;

    /* Delta da sessao */
    int64_t delta_sess = (int64_t)g_used - (int64_t)g_baseline;
    s_copy(b, sizeof(b), "Sessao: ");
    if (delta_sess > 0) s_cat(b, sizeof(b), "+");
    fmt_bytes(v, sizeof(v), (uint64_t)(delta_sess<0?-delta_sess:delta_sess));
    if (delta_sess < 0) { s_cat(b, sizeof(b), "-"); }
    s_cat(b, sizeof(b), v);
    uint32_t cd = (delta_sess > 8*1024*1024) ? C_VERMELHO :
                  ((delta_sess > 0) ? C_AMBAR : C_VERDE);
    Texto(x, y, b, cd, 1);
    x += TextoW(b,1) + 22;

    /* Delta instantaneo */
    s_copy(b, sizeof(b), "Ultimo: ");
    if (g_delta_inst > 0) s_cat(b, sizeof(b), "+");
    else if (g_delta_inst < 0) s_cat(b, sizeof(b), "-");
    fmt_bytes(v, sizeof(v), (uint64_t)(g_delta_inst<0?-g_delta_inst:g_delta_inst));
    s_cat(b, sizeof(b), v);
    Texto(x, y, b, C_TEXTO_FRACO, 1);
    x += TextoW(b,1) + 22;

    /* Minimo livre */
    s_copy(b, sizeof(b), "Min livre: ");
    fmt_bytes(v, sizeof(v), g_min_free);
    s_cat(b, sizeof(b), v);
    Texto(x, y, b, C_TEXTO_FRACO, 1);
    x += TextoW(b,1) + 22;

    /* Veredito */
    const char* veredito;
    uint32_t cv;
    if (delta_sess > 16*1024*1024) { veredito = "CRESCIMENTO SUSPEITO"; cv = C_VERMELHO; }
    else if (delta_sess > 4*1024*1024) { veredito = "em observacao"; cv = C_AMBAR; }
    else if (delta_sess < 0) { veredito = "abaixo do baseline"; cv = C_CIANO; }
    else { veredito = "ESTAVEL"; cv = C_VERDE; }
    TextoDireita(MX+CONTENT_W-4, y, veredito, cv, 1);
}

/* ============================================================================
   [11] RENDER PRINCIPAL
============================================================================ */

static void Desenhar_Tudo(void) {
    char nota[80];

    /* Secao 1 — resumo */
    s_copy(nota, sizeof(nota), "amostra #");
    u64_cat(nota, sizeof(nota), g_amostras);
    Secao(LY_SEC1, "RESUMO DE MEMORIA FISICA", nota);
    Desenhar_Cards();

    /* Secao 2 — ocupacao */
    const char* zona = (g_pct>=85)?"PRESSAO ALTA":((g_pct>=60)?"PRESSAO MODERADA":"PRESSAO NORMAL");
    Secao(LY_SEC2, "OCUPACAO", zona);
    Desenhar_Barra();

    /* Secao 3 — serie temporal */
    if (g_mostra_graf) {
        char nt[64];
        s_copy(nt, sizeof(nt), "janela de ");
        u64_cat(nt, sizeof(nt), (uint64_t)(SERIE_LEN*g_intervalo*16/1000));
        s_cat(nt, sizeof(nt), "s  |  G alterna");
        Secao(LY_SEC3, "HISTORICO DE USO", nt);
        Desenhar_Grafico();
        Desenhar_Analise();
    } else {
        Secao(LY_SEC3, "HISTORICO DE USO", "oculto  |  G mostra");
        Ret(MX, LY_GRAPH, CONTENT_W, GRAPH_H, C_FUNDO_SEC);
        Contorno(MX, LY_GRAPH, CONTENT_W, GRAPH_H, C_BORDA_MEDIA);
        TextoCentro(MX+CONTENT_W/2, LY_GRAPH+GRAPH_H/2-4,
                    "grafico oculto - pressione G", C_TEXTO_MUTED, 1);
        Desenhar_Analise();
    }

    /* Secao 4 — log */
    Secao(LY_SEC4, "REGISTRO DE EVENTOS", "F5 atualizar  |  E exportar");
}

static void Flush_Grafico(void) {
    if (my_app_slot < 0 || !MyApp.MainWindow) return;
    gui_draw_form((TForm*)MyApp.MainWindow);
    gui_render_form((TForm*)MyApp.MainWindow);
    Desenhar_Tudo();
    OS_IPC_FlipBuffers(my_app_slot, WIN_W, WIN_H);
}

/* ============================================================================
   [12] IPC
============================================================================ */

typedef struct {
    uint8_t dummy[sizeof(IPC_WINDOW_LIST[0])];
    volatile uint8_t fila_teclado_virtual;
    volatile uint8_t tem_evento_teclado;
} __attribute__((packed)) AppWindowInfoExtended;

static char Obter_Tecla(void) {
    if (my_app_slot < 0) return 0;
    AppWindowInfoExtended* ext = (AppWindowInfoExtended*)&IPC_WINDOW_LIST[my_app_slot];
    if (ext->tem_evento_teclado == 1) {
        char k = (char)ext->fila_teclado_virtual;
        ext->tem_evento_teclado = 0;
        return k;
    }
    return get_key();
}

static void Fechar_Software(void) {
    if (my_app_slot < 0) return;
    if (g_test_ptr) { free(g_test_ptr); g_test_ptr = NULL; }
    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_VISIBLE, 0);
    uint32_t* b0 = (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_0;
    uint32_t* b1 = (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_1;
    if (b0) memset(b0, 0, WIN_W*WIN_H*4);
    if (b1) memset(b1, 0, WIN_W*WIN_H*4);
    IPC_WINDOW_LIST[my_app_slot].is_active = 0;
    sys_sleep(50);
}

/* ============================================================================
   [13] ACOES
============================================================================ */

static void Listar_Processos(void) {
    TProcessInfo procs[MAX_PROCS];
    memset(procs, 0, sizeof(procs));
    int n = sys_get_ps_data(procs, MAX_PROCS);

    log_line("--- PROCESSOS ATIVOS ---");
    if (n <= 0) { log_line("  nenhum processo retornado"); return; }

    for (int i = 0; i < n; i++) {
        char l[MSG_LEN], hx[24];
        s_copy(l, sizeof(l), "  PID ");
        u64_cat(l, sizeof(l), procs[i].pid);
        s_cat(l, sizeof(l), "  ");
        s_cat(l, sizeof(l), procs[i].name[0] ? procs[i].name : "(sem nome)");
        s_cat(l, sizeof(l), "  CR3=0x");
        itoa(procs[i].cr3, hx, 16);
        s_cat(l, sizeof(l), hx);
        log_line(l);
    }
    char t[64];
    s_copy(t, sizeof(t), "  total: ");
    u64_cat(t, sizeof(t), (uint64_t)n);
    s_cat(t, sizeof(t), " processos");
    log_line(t);
    Set_Status("Processos listados.");
}

static void Exportar(void) {
    const char* txt = GUI_Memo_GetText(MemoLog);
    if (!txt || !txt[0]) { Set_Status("Nada para exportar."); return; }

    /* cabecalho com o estado atual antes do log */
    char cab[512], v[24];
    s_copy(cab, sizeof(cab), "LBF MEMINFO v2.0 - RELATORIO\n");
    s_cat(cab, sizeof(cab), "Amostras: "); u64_cat(cab,sizeof(cab),g_amostras); s_cat(cab,sizeof(cab),"\n");
    s_cat(cab, sizeof(cab), "Total: ");   fmt_bytes(v,sizeof(v),g_total); s_cat(cab,sizeof(cab),v); s_cat(cab,sizeof(cab),"\n");
    s_cat(cab, sizeof(cab), "Em uso: ");  fmt_bytes(v,sizeof(v),g_used);  s_cat(cab,sizeof(cab),v); s_cat(cab,sizeof(cab),"\n");
    s_cat(cab, sizeof(cab), "Livre: ");   fmt_bytes(v,sizeof(v),g_free);  s_cat(cab,sizeof(cab),v); s_cat(cab,sizeof(cab),"\n");
    s_cat(cab, sizeof(cab), "Pico: ");    fmt_bytes(v,sizeof(v),g_pico_used); s_cat(cab,sizeof(cab),v); s_cat(cab,sizeof(cab),"\n");
    s_cat(cab, sizeof(cab), "Baseline: ");fmt_bytes(v,sizeof(v),g_baseline); s_cat(cab,sizeof(cab),v); s_cat(cab,sizeof(cab),"\n");
    s_cat(cab, sizeof(cab), "\n--- HISTORICO ---\n");

    sys_fat_chdir("/");
    int rc1 = sys_fat_write("MEMINFO.TXT", (void*)cab, (uint32_t)strlen(cab));
    int rc2 = sys_fat_append("MEMINFO.TXT", (char*)txt, (uint32_t)strlen(txt));

    char m[MSG_LEN];
    if (rc1 == 0 && rc2 == 0) {
        s_copy(m, sizeof(m), "Relatorio salvo: 0:/MEMINFO.TXT (");
        u64_cat(m, sizeof(m), (uint64_t)(strlen(cab)+strlen(txt)));
        s_cat(m, sizeof(m), " bytes)");
        log_line("Relatorio exportado com cabecalho de estado.");
    } else {
        s_copy(m, sizeof(m), "Falha ao exportar (rc=");
        u64_cat(m, sizeof(m), (uint64_t)rc1);
        s_cat(m, sizeof(m), "/");
        u64_cat(m, sizeof(m), (uint64_t)rc2);
        s_cat(m, sizeof(m), ")");
    }
    Set_Status(m);
}

static void OnAtualizar(void* s) {
    (void)s;
    Coletar(true);
    Set_Status("Leitura manual concluida.");
}

static void OnAuto(void* s) {
    (void)s;
    g_auto = !g_auto;
    if (BtnAuto && BtnAuto->KernelHandle)
        gui_set_prop((void*)BtnAuto->KernelHandle, PROP_CAPTION,
                     (uintptr_t)(g_auto ? "AUTO: ON" : "AUTO: OFF"));
    Set_Status(g_auto ? "Atualizacao automatica ativa (500ms)." : "Atualizacao pausada.");
}

static void OnProcessos(void* s) { (void)s; Listar_Processos(); }

static void OnTeste(void* s) {
    (void)s;
    char m[MSG_LEN], v[24];
    if (!g_test_ptr) {
        g_test_ptr = malloc(g_test_kb * 1024);
        if (g_test_ptr) {
            memset(g_test_ptr, 0xAA, g_test_kb * 1024);
            s_copy(m, sizeof(m), "TESTE: alocado ");
            u64_cat(m, sizeof(m), g_test_kb);
            s_cat(m, sizeof(m), " KB via malloc/sbrk");
            log_line(m);
            Set_Status("Bloco de teste alocado.");
        } else {
            log_line("TESTE: falha na alocacao");
            Set_Status("Falha ao alocar bloco de teste.");
        }
    } else {
        free(g_test_ptr);
        g_test_ptr = NULL;
        s_copy(m, sizeof(m), "TESTE: liberado ");
        u64_cat(m, sizeof(m), g_test_kb);
        s_cat(m, sizeof(m), " KB via free()");
        log_line(m);
        Set_Status("Bloco de teste liberado.");
    }
    Coletar(true);
    (void)v;
}

static void OnExportar(void* s) { (void)s; Exportar(); }

static void OnLimpar(void* s) {
    (void)s;
    log_clear();
    g_amostras = 0;
    g_pico_used = 0;
    g_min_free = 0xFFFFFFFFFFFFFFFFULL;
    g_serie_n = 0;
    g_serie_head = 0;
    g_tick_base = (uint32_t)get_system_ticks();
    log_line("Historico e metricas reiniciados.");
    Coletar(false);
    g_baseline = g_used;
    Set_Status("Metricas zeradas. Novo baseline definido.");
}

static void OnBaseline(void* s) {
    (void)s;
    Coletar(false);
    g_baseline = g_used;
    char m[MSG_LEN], v[24];
    fmt_bytes(v, sizeof(v), g_baseline);
    s_copy(m, sizeof(m), "Novo baseline: ");
    s_cat(m, sizeof(m), v);
    log_line(m);
    Set_Status("Baseline redefinido para o uso atual.");
}

/* ============================================================================
   [14] TECLADO E BOTOES
============================================================================ */

static bool Handle_Key(char key) {
    if (key == 0) return false;
    unsigned char k = (unsigned char)key;

    if (k == K_F5) { OnAtualizar(NULL); return true; }
    if (k == ' ')  { OnAuto(NULL); return true; }
    if (k == 'p' || k == 'P') { OnProcessos(NULL); return true; }
    if (k == 't' || k == 'T') { OnTeste(NULL); return true; }
    if (k == 'e' || k == 'E') { OnExportar(NULL); return true; }
    if (k == 'l' || k == 'L') { OnLimpar(NULL); return true; }
    if (k == 'b' || k == 'B') { OnBaseline(NULL); return true; }
    if (k == 'g' || k == 'G') { g_mostra_graf = !g_mostra_graf; return true; }
    if (k == K_ESC) { if (g_auto) OnAuto(NULL); return true; }
    return false;
}

static TGUIControl* Botoes[12];
static int n_botoes = 0;
static void Reg(TGUIControl* b) { if (b && n_botoes < 12) Botoes[n_botoes++] = b; }

static void Button_Press(TGUIControl* b) {
    if (b && b->KernelHandle) gui_set_prop((void*)b->KernelHandle, PROP_STATE, 2);
}
static void Buttons_Release(void) {
    for (int i = 0; i < n_botoes; i++)
        if (Botoes[i] && Botoes[i]->KernelHandle)
            gui_set_prop((void*)Botoes[i]->KernelHandle, PROP_STATE, 0);
}

/* ============================================================================
   [15] LAYOUT
============================================================================ */

static void Criar_Layout(void) {
    int x = MX, y = LY_TOOLBAR, h = 26;

    BtnAtualizar = GUI_CreateButton(&MyApp, x,      y, 104, h, "ATUALIZAR", OnAtualizar); x += 110;
    BtnAuto      = GUI_CreateButton(&MyApp, x,      y, 100, h, "AUTO: ON",  OnAuto);      x += 106;
    BtnProcessos = GUI_CreateButton(&MyApp, x,      y, 104, h, "PROCESSOS", OnProcessos); x += 110;
    BtnTeste     = GUI_CreateButton(&MyApp, x,      y, 110, h, "TESTE 256K",OnTeste);     x += 116;
    BtnBaseline  = GUI_CreateButton(&MyApp, x,      y, 100, h, "BASELINE", OnBaseline);  x += 106;
    BtnExportar  = GUI_CreateButton(&MyApp, x,      y, 100, h, "EXPORTAR", OnExportar);  x += 106;
    BtnLimpar    = GUI_CreateButton(&MyApp, x,      y,  92, h, "LIMPAR",   OnLimpar);

    MemoLog = GUI_CreateMemo(&MyApp, MX, LY_LOG, CONTENT_W, LOG_H);
    if (MemoLog && MemoLog->KernelHandle)
        gui_set_prop((void*)MemoLog->KernelHandle, PROP_COLOR, C_BRANCO);

    LblStatus = GUI_CreateLabel(&MyApp, MX, LY_STATUS, "Pronto.");

    Reg(BtnAtualizar); Reg(BtnAuto); Reg(BtnProcessos); Reg(BtnTeste);
    Reg(BtnBaseline); Reg(BtnExportar); Reg(BtnLimpar);
}

/* ============================================================================
   [16] MAIN
============================================================================ */

int main(int argc, char* argv[]) {
    (void)argc; (void)argv;

    static int ultimo_x = 0, ultimo_y = 0, mouse_hold = 0;
    static int click_cool = 0, click_quiet = CLICK_QUIET, mouse_down = 0;
    bool primeiro = true;
    bool ultimo_foco = false;

    graphics_init_app(WIN_W, WIN_H);
    wm_init();

    my_app_slot = OS_IPC_RegisterApp(APP_TITLE, WIN_W, WIN_H);
    if (my_app_slot == -1) return -1;

    graphics_set_slot(my_app_slot);
    GUI_InitApplication(&MyApp, my_app_slot, APP_TITLE, WIN_W, WIN_H);
    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_COLOR, C_JANELA);

    Criar_Layout();

    g_tick_base = (uint32_t)get_system_ticks();

    log_raw("LBF MemInfo v2.0 - Monitor de Memoria Fisica");
    log_raw("Syscalls: SYS_GET_TOTAL_MEMORY / USED / FREE");
    log_raw("Atalhos: F5 atualizar  ESPACO auto  P processos  T teste");
    log_raw("         B baseline  E exportar  L limpar  G grafico  ESC pausa");
    log_raw("");

    Coletar(true);
    g_baseline = g_used;
    Set_Status("Monitor ativo. Baseline registrado.");
    Flush_Grafico();

    while (1) {
        if (IPC_WINDOW_LIST[my_app_slot].is_active == 0) {
            Fechar_Software();
            break;
        }

        bool focado = (IPC_CONTROL->active_focus_slot == my_app_slot);
        bool redraw = false;

        if (primeiro) { primeiro = false; redraw = true; }

        if (focado != ultimo_foco) {
            ultimo_foco = focado;
            if (MyApp.MainWindow) ((TForm*)MyApp.MainWindow)->ActiveFocus = focado;
            redraw = true;
        }

        if (g_auto) {
            g_tick_cnt++;
            if (g_tick_cnt >= g_intervalo) {
                g_tick_cnt = 0;
                Coletar(false);
                redraw = true;
            }
        }

        if (focado) {
            char key = Obter_Tecla();
            if (key != 0) {
                if (!Handle_Key(key)) GUI_ProcessKeyboard(&MyApp, key);
                redraw = true;
            }
        }

        if (click_cool > 0) click_cool--;

        if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
            IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
            click_quiet = 0;

            if (focado) {
                int rx = IPC_WINDOW_LIST[my_app_slot].local_click_x;
                int ry = IPC_WINDOW_LIST[my_app_slot].local_click_y;
                ultimo_x = rx; ultimo_y = ry;

                if (dentro(MemoLog, rx, ry)) {
                    mouse_down = 1;
                    mouse_hold = 0;
                    events_process_mouse(rx, ry, 1, 0);
                    if (GUI_ProcessMouseClick(&MyApp, rx, ry)) redraw = true;
                } else if (click_cool == 0) {
                    click_cool = CLICK_COOLDOWN;
                    mouse_hold = 3;
                    mouse_down = 1;
                    for (int i = 0; i < n_botoes; i++)
                        if (dentro(Botoes[i], rx, ry)) { Button_Press(Botoes[i]); break; }
                    events_process_mouse(rx, ry, 1, 0);
                    if (GUI_ProcessMouseClick(&MyApp, rx, ry)) redraw = true;
                }
            }
        } else {
            if (click_quiet < CLICK_QUIET) click_quiet++;
        }

        if (mouse_hold > 0) {
            mouse_hold--;
            if (mouse_hold == 0) { Buttons_Release(); redraw = true; }
        }

        if (click_quiet >= CLICK_QUIET && mouse_down) {
            events_process_mouse(ultimo_x, ultimo_y, 0, 0);
            GUI_MouseRelease(&MyApp);
            mouse_down = 0;
            redraw = true;
        }

        if (redraw) Flush_Grafico();
        sys_sleep(focado ? 16 : 32);
    }

    sys_exit();
    return 0;
}
