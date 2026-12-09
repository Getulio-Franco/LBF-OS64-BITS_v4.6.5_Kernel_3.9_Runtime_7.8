/* ============================================================================
   SNAKE LBF v2.0 - Jogo da cobrinha completo para o LBF-OS64BITS
   
   Base de render do Arkanoid/Space Invaders (os que funcionam):
   - Fundo da arena em 8 FAIXAS (fill_rect unico grande nao chega a tela)
   - Bordas via Borda() de 4 retangulos finos (graphics_draw_rect PREENCHE)
   - Janela 900x680, arena 640x560 + painel lateral
   
   RECURSOS
   - 8 fases com layouts de obstaculos desenhados (paredes, cruz, labirinto)
   - 4 tipos de comida: normal, dourada (bonus), rapida, lenta
   - Comida especial com tempo limitado e piscagem de aviso
   - Power-ups: escudo, imã, pontos dobrados, atravessar parede
   - Cobra com corpo desenhado (cabeca com olhos, escamas, cauda afinando)
   - Movimento interpolado suave entre celulas (nao salta)
   - Fila de direcoes: 2 comandos por tick, sem perder curva rapida
   - Combo por coletas rapidas consecutivas
   - Velocidade progressiva por fase e por comprimento
   - High score persistente em SNAKE.DAT
   - Particulas, shake, flash, mensagens
   - 14 efeitos sonoros sintetizados
   - Pause, mute, restart, controle por teclado E mouse
   
   CONTROLES
     WASD ou setas    direcao
     Mouse            clique na arena guia a cobra naquela direcao
     ESPACO           pause / confirmar / proxima fase
     P                pause
     M                mute
     R                reiniciar
   
   AUDIO
   sys_audio_play com PCM 48kHz 16-bit stereo, prioridade por evento.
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
   [1] CONFIGURACAO
============================================================================ */

#define APP_TITLE   "Snake LBF v2.0"

#define WIN_W       900
#define WIN_H       680

#define GX          20
#define GY          60
#define GW          640
#define GH          560

#define PX          (GX + GW + 20)
#define PY          GY
#define PW          (WIN_W - PX - 20)

/* Grade: 32 x 28 celulas de 20px = 640 x 560 */
#define TILE        20
#define COLS        32
#define ROWS        28

#define MAX_CORPO   220
#define MAX_OBS     160
#define MAX_PARTS   140
#define N_FASES     8

#define HS_FILE     "SNAKE.DAT"

#define K_UP        17
#define K_DOWN      18
#define K_LEFT      19
#define K_RIGHT     20
#define K_ESC       27

#define M_PI_F      3.14159265358979f

int my_app_slot = -1;
TGUIEnvironment MyApp;

/* ============================================================================
   [2] TIPOS
============================================================================ */

typedef struct { int x, y; } Cel;

typedef struct {
    float x, y, dx, dy;
    int vida;
    uint32_t cor;
} Particula;

/* Tipos de comida */
#define C_NORMAL    0
#define C_DOURADA   1
#define C_RAPIDA    2
#define C_LENTA     3
#define N_COMIDA    4

static const uint32_t cor_comida[N_COMIDA] = {
    0xE04050, 0xFFD700, 0x40C0FF, 0xA060E0
};
static const char* nome_comida[N_COMIDA] = {
    "NORMAL", "DOURADA", "RAPIDA", "LENTA"
};
static const int pts_comida[N_COMIDA] = { 10, 50, 20, 15 };

/* Power-ups ativos */
#define P_ESCUDO    0
#define P_IMA       1
#define P_DOBRO     2
#define P_WRAP      3
#define N_PODER     4

static const char* nome_poder[N_PODER] = {
    "ESCUDO", "IMA", "PONTOS x2", "ATRAVESSAR"
};
static const uint32_t cor_poder[N_PODER] = {
    0x40A0E0, 0xFF8040, 0xFFD700, 0x40E0A0
};

/* ============================================================================
   [3] ESTADO
============================================================================ */

static Cel g_corpo[MAX_CORPO];
static int g_len;
static int g_dir_x, g_dir_y;

/* Fila de direcoes pendentes (ate 2) */
static int g_fila_dx[2], g_fila_dy[2];
static int g_fila_n;

/* Interpolacao visual: posicao anterior de cada segmento */
static Cel g_prev[MAX_CORPO];
static float g_interp;         /* 0..1 dentro do tick */

static bool g_obs[ROWS][COLS];
static int  g_n_obs;

static Cel  g_comida;
static int  g_tipo_comida;
static int  g_comida_timer;    /* frames restantes (0 = sem prazo) */
static bool g_comida_especial;

static Particula g_parts[MAX_PARTS];

static int vidas, score, fase, hiscore;
static int combo, combo_max, combo_timer;
static int coletas, coletas_meta;
static int poder[N_PODER];     /* frames restantes de cada poder */

static int tick_ms;            /* acumulador de tempo */
static int passo_ms;           /* intervalo do passo da cobra */
static int tick;
static int msg_timer, shake, flash;
static char msg[64];

static bool pausado = false, mudo = false;
static bool game_over = false, fase_limpa = false;
static bool esperando_inicio = true;

static uint32_t rng_state = 20240601u;

/* ============================================================================
   [4] HELPERS
============================================================================ */

static void s_copy(char* out, size_t n, const char* in) {
    if (!out || n == 0) return;
    if (!in) in = "";
    strncpy(out, in, n-1);
    out[n-1] = '\0';
}
static void s_cat(char* out, size_t n, const char* in) {
    if (!out || n == 0 || !in) return;
    size_t u = strlen(out);
    if (u >= n-1) return;
    strncat(out, in, n-u-1);
    out[n-1] = '\0';
}
static void num_cat(char* out, size_t n, int v) {
    char b[16];
    itoa((uint64_t)(uint32_t)v, b, 10);
    s_cat(out, n, b);
}
static void Msg(const char* m) { s_copy(msg, sizeof(msg), m); msg_timer = 100; }

static float frand(void) {
    rng_state = rng_state * 1103515245u + 12345u;
    return (float)((rng_state >> 16) & 0x7FFF) / 32767.0f;
}
static int rand_int(int n) {
    if (n <= 0) return 0;
    return (int)(frand() * (float)n) % n;
}

static float msin(float x) {
    while (x >  M_PI_F) x -= 2.0f * M_PI_F;
    while (x < -M_PI_F) x += 2.0f * M_PI_F;
    float x2=x*x, x3=x*x2, x5=x3*x2, x7=x5*x2;
    return x - x3/6.0f + x5/120.0f - x7/5040.0f;
}
static float mcos(float x) { return msin(x + M_PI_F*0.5f); }

static uint32_t Shade(uint32_t c, int d) {
    int r=(int)((c>>16)&0xFF)+d, g=(int)((c>>8)&0xFF)+d, b=(int)(c&0xFF)+d;
    if(r<0)r=0; if(r>255)r=255;
    if(g<0)g=0; if(g>255)g=255;
    if(b<0)b=0; if(b>255)b=255;
    return ((uint32_t)r<<16)|((uint32_t)g<<8)|(uint32_t)b;
}

/* Contorno real: graphics_draw_rect do SDK preenche */
static void Borda(int x, int y, int w, int h, uint32_t cor) {
    if (w <= 0 || h <= 0) return;
    graphics_fill_rect(x,         y,         w, 1, cor);
    graphics_fill_rect(x,         y + h - 1, w, 1, cor);
    graphics_fill_rect(x,         y,         1, h, cor);
    graphics_fill_rect(x + w - 1, y,         1, h, cor);
}

/* ============================================================================
   [5] AUDIO
============================================================================ */

#define SFX_CURTO   2400
#define SFX_MEDIO   6000
#define SFX_LONGO   14000

enum {
    S_MOVE = 0, S_COME, S_DOIRADA, S_ESPECIAL, S_MORTE, S_FASE,
    S_GAMEOVER, S_PODER, S_ESCUDO, S_COMBO, S_VIDA, S_INICIO,
    S_PASSO_A, S_PASSO_B,
    N_SFX
};

static int16_t sfx[N_SFX][SFX_LONGO * 2] __attribute__((aligned(4096)));
static uint32_t sfx_len[N_SFX];

static void Gerar_SFX(void) {
    const float sr = 48000.0f;

    for (int s = 0; s < N_SFX; s++) {
        int n;
        switch (s) {
            case S_MOVE: case S_PASSO_A: case S_PASSO_B: case S_ESCUDO:
                n = SFX_CURTO; break;
            case S_COME: case S_DOIRADA: case S_ESPECIAL:
            case S_PODER: case S_COMBO: case S_VIDA:
                n = SFX_MEDIO; break;
            default: n = SFX_LONGO; break;
        }
        if (s == S_PASSO_A || s == S_PASSO_B) n = 1400;
        sfx_len[s] = (uint32_t)(n * 4);

        float acc = 0.0f;
        for (int i = 0; i < n; i++) {
            float t = (float)i / (float)n;
            float env = 1.0f - t;
            float freq, val;

            switch (s) {
                case S_MOVE:
                    freq = 900.0f - 500.0f * t;
                    val = (msin(acc)*0.7f + msin(acc*2.0f)*0.3f) * 9000.0f * env * env;
                    break;
                case S_COME:
                    freq = 600.0f + 700.0f * t;
                    val = (msin(acc)*0.6f + msin(acc*1.5f)*0.3f + msin(acc*2.5f)*0.1f)
                          * 15000.0f * env;
                    break;
                case S_DOIRADA: {
                    int d = (int)(t * 4.0f);
                    float mult[] = {1.0f, 1.25f, 1.5f, 2.0f};
                    freq = 700.0f * mult[d > 3 ? 3 : d];
                    float loc = (t*4.0f) - (float)d;
                    val = (msin(acc)*0.7f + msin(acc*2.0f)*0.3f) * 15000.0f * (1.0f-loc*0.4f);
                    break;
                }
                case S_ESPECIAL:
                    freq = 1100.0f + 500.0f * msin(t * 30.0f);
                    val = (msin(acc)*0.6f + msin(acc*3.0f)*0.4f) * 13000.0f * env;
                    break;
                case S_MORTE:
                    freq = 460.0f - 420.0f * t;
                    if (freq < 35.0f) freq = 35.0f;
                    val = (msin(acc)*0.7f + (frand()-0.5f)*0.3f) * 19000.0f * env;
                    break;
                case S_FASE: {
                    int d = (int)(t * 6.0f);
                    float mult[] = {1.0f, 1.25f, 1.5f, 2.0f, 2.5f, 3.0f};
                    freq = 420.0f * mult[d > 5 ? 5 : d];
                    float loc = (t*6.0f) - (float)d;
                    val = msin(acc) * 16000.0f * (1.0f - loc*0.45f);
                    break;
                }
                case S_GAMEOVER: {
                    int d = (int)(t * 4.0f);
                    float mult[] = {1.0f, 0.8f, 0.63f, 0.5f};
                    freq = 380.0f * mult[d > 3 ? 3 : d];
                    float loc = (t*4.0f) - (float)d;
                    val = (msin(acc)*0.7f + msin(acc*0.5f)*0.3f) * 17000.0f * (1.0f-loc*0.4f);
                    break;
                }
                case S_PODER:
                    freq = 500.0f + 900.0f * t;
                    val = msin(acc) * 15000.0f * (1.0f - t*0.55f);
                    break;
                case S_ESCUDO:
                    freq = 750.0f + 250.0f * msin(t*28.0f);
                    val = (msin(acc)*0.7f + msin(acc*2.0f)*0.3f) * 12000.0f * env;
                    break;
                case S_COMBO:
                    freq = 800.0f + 400.0f * msin(t*22.0f);
                    val = (msin(acc)*0.6f + msin(acc*1.5f)*0.4f) * 13000.0f * env;
                    break;
                case S_VIDA:
                    freq = 600.0f + 400.0f*t + 200.0f*msin(t*18.0f);
                    val = (msin(acc) + msin(acc*1.5f)*0.4f) * 12000.0f * env;
                    break;
                case S_INICIO: {
                    int d = (int)(t * 3.0f);
                    float mult[] = {1.0f, 1.5f, 2.0f};
                    freq = 440.0f * mult[d > 2 ? 2 : d];
                    float loc = (t*3.0f) - (float)d;
                    val = msin(acc) * 14000.0f * (1.0f - loc*0.5f);
                    break;
                }
                default: {
                    /* passos: dois tons graves alternados, discretos */
                    freq = (s == S_PASSO_A) ? 110.0f : 92.0f;
                    float e = (t < 0.2f) ? (t/0.2f) : (1.0f - (t-0.2f)/0.8f);
                    if (e < 0) e = 0;
                    val = (msin(acc)*0.85f + msin(acc*2.0f)*0.15f) * 7000.0f * e;
                    break;
                }
            }

            acc += (2.0f * M_PI_F * freq) / sr;
            if (acc > 2.0f*M_PI_F) acc -= 2.0f*M_PI_F;

            int16_t v = (int16_t)val;
            sfx[s][i*2] = v;
            sfx[s][i*2+1] = v;
        }
    }
}

static int sfx_cool = 0, sfx_prio = 0, sfx_busy = 0;

static void Tocar(int id, int prio) {
    if (mudo || id < 0 || id >= N_SFX) return;
    if (sfx_busy > 0 && prio < sfx_prio) return;
    if (sfx_cool > 0 && prio == 0) return;
    if (sfx_busy > 0) sys_audio_stop();

    sys_audio_play(sfx[id], sfx_len[id], false);
    sfx_prio = prio;
    sfx_cool = (prio == 0) ? 2 : 0;

    int frames = (int)(sfx_len[id] / 4 / 800);
    if (frames < 1) frames = 1;
    if (frames > 22) frames = 22;
    sfx_busy = frames;
}

static void Audio_Tick(void) {
    if (sfx_cool > 0) sfx_cool--;
    if (sfx_busy > 0) { sfx_busy--; if (sfx_busy == 0) sfx_prio = 0; }
}

/* ============================================================================
   [6] HIGH SCORE
============================================================================ */

static void Carregar_Hiscore(void) {
    hiscore = 0;
    file_info_t fi;
    if (sys_fat_stat(HS_FILE, &fi) != 0) return;
    if (fi.size < 1 || fi.size > 64) return;
    char buf[64];
    int n = sys_fat_read(HS_FILE, buf, fi.size);
    if (n < 1) return;
    buf[n] = '\0';
    hiscore = atoi(buf);
    if (hiscore < 0) hiscore = 0;
}

static void Salvar_Hiscore(void) {
    char buf[32];
    buf[0] = '\0';
    num_cat(buf, sizeof(buf), hiscore);
    s_cat(buf, sizeof(buf), "\n");
    sys_fat_write(HS_FILE, buf, (uint32_t)strlen(buf));
}

/* ============================================================================
   [7] FASES — mapas de obstaculos
   
   '#' parede    '.' livre
   32 colunas x 28 linhas. A cobra nasce no centro (linha 14).
============================================================================ */

static const char* g_mapa[N_FASES][ROWS] = {
    /* FASE 1 — arena limpa */
    { NULL },
    /* FASE 2 — quatro cantos */
    {
        "................................",
        "..####....................####..",
        "..#..........................#..",
        "..#..........................#..",
        "................................",
        "................................",
        "................................",
        "................................",
        "................................",
        "................................",
        "................................",
        "................................",
        "................................",
        "................................",
        "................................",
        "................................",
        "................................",
       ......
