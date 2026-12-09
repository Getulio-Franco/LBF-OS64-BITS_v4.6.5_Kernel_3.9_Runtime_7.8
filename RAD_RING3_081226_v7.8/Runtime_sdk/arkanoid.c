/* ============================================================================
   ARKANOID LBF v2.4 - com MIXER DE AUDIO (so acao, sem fundo)
   
   [FIX v2.4] AUDIO MIXADO EM SOFTWARE. O AC97 tem UM canal: cada
   sys_audio_play REINICIA o DMA e corta o som anterior. Com multibola
   varios blocos estouram no mesmo frame e so um som saia.
   
   Mesma tecnica do Space Invaders v2.4 e Top Gear v1.5:
     - Efeitos gerados MONO no boot
     - Tocar() apenas REGISTRA num slot (ate 4 simultaneos)
     - Audio_Tick soma os eventos num buffer stereo e toca uma vez
     - SEM camada continua: so colisao, tiro, power-up, fase
   
   Resultado: bola na raquete + bloco estourando + power-up tocam JUNTOS.
   
   MANTIDO DO v2.3:
   - Movimento da raquete original (vel 11.0f, hold 6 frames)
   - Fisica da bola, sticky, atravessar, sem barreira
   - PADDLE_Y = GY + GH - 40
   - Drops 26x26 coloridos, velocidade dobrada, 4 sub-passos
   - Bordas via Borda(), fundo em 8 faixas
   
   CONTROLES
     A/D ou setas    mover raquete
     Mouse           arrastar na arena
     ESPACO          lancar / proxima fase / atirar
     F               atirar (laser)
     P pause   M mute   R reiniciar   ESC solta sticky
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

#define APP_TITLE   "Arkanoid LBF v2.4"

#define WIN_W       900
#define WIN_H       680

#define GX          20
#define GY          60
#define GW          640
#define GH          560

#define PX          (GX + GW + 20)
#define PY          GY
#define PW          (WIN_W - PX - 20)

#define ROWS        16
#define COLS        13
#define BW          46
#define BH          20
#define BPAD        2
#define GRID_X      (GX + (GW - COLS * BW) / 2)
#define GRID_Y      (GY + 50)

#define MAX_BALLS   8
#define MAX_DROPS   12
#define MAX_SHOTS   8
#define MAX_PARTS   120
#define N_FASES     8

#define BALL_R      5
#define PADDLE_H    12
#define PADDLE_Y    (GY + GH - 40)

#define DROP_SZ     26
#define DROP_HALF   (DROP_SZ / 2)

#define HS_FILE     "ARKANOID.DAT"

#define K_LEFT      19
#define K_RIGHT     20
#define K_UP        17
#define K_DOWN      18
#define K_ESC       27

#define M_PI_F      3.14159265358979f

int my_app_slot = -1;
TGUIEnvironment MyApp;

/* ============================================================================
   [2] TIPOS
============================================================================ */

typedef struct {
    int  hp;
    int  maxhp;
    uint32_t cor;
    int  pontos;
} Bloco;

typedef struct {
    float x, y, dx, dy;
    bool ativa;
    bool atravessa;
} Bola;

typedef struct { float x, y; int tipo; bool ativo; } Drop;
typedef struct { float x, y; bool ativo; } Tiro;
typedef struct { float x,y,dx,dy; int vida; uint32_t cor; } Particula;

#define PU_EXPAND   0
#define PU_SHRINK   1
#define PU_MULTI    2
#define PU_LASER    3
#define PU_SLOW     4
#define PU_STICKY   5
#define PU_VIDA     6
#define PU_BONUS    7
#define PU_THRU     8
#define N_PU        9

static const char* pu_nome[N_PU] = {
    "EXPANDIR", "ENCOLHER", "MULTIBOLA", "LASER", "LENTIDAO",
    "GRUDAR", "VIDA +1", "BONUS", "ATRAVESSAR"
};
static const char* pu_letra[N_PU] = { "E","S","M","L","W","G","V","B","T" };

static const uint32_t pu_cor[N_PU] = {
    0x40C060, 0xE05050, 0x5090E0, 0xFFA030, 0xB070E0,
    0x30D0C0, 0xFF6090, 0xFFD740, 0x40E0D0
};

/* ============================================================================
   [3] ESTADO
============================================================================ */

static Bloco g_blocos[ROWS][COLS];
static Bola  g_bolas[MAX_BALLS];
static Drop  g_drops[MAX_DROPS];
static Tiro  g_tiros[MAX_SHOTS];
static Particula g_parts[MAX_PARTS];

static float paddle_x, paddle_w;
static float paddle_alvo;
static bool  usa_mouse = false;

static int vidas, score, fase, hiscore;
static int combo, combo_max;
static int blocos_restantes;

static bool sticky, laser, thru_ativo;
static int  laser_cool;
static float vel_base;

static bool pausado = false;
static bool mudo = false;
static bool game_over = false;
static bool fase_pronta = false;
static bool fase_limpa = false;
static bool bola_presa = true;

static int tick = 0;
static int msg_timer = 0;
static char msg[64] = "";
static int shake = 0;

static bool key_esq = false, key_dir = false;
static int  key_esq_hold = 0, key_dir_hold = 0;

/* ============================================================================
   [4] HELPERS MATEMATICOS (antes do audio, que usa msin/frand)
============================================================================ */

static float msin(float x) {
    while (x >  M_PI_F) x -= 2.0f * M_PI_F;
    while (x < -M_PI_F) x += 2.0f * M_PI_F;
    float x2 = x*x, x3 = x*x2, x5 = x3*x2, x7 = x5*x2;
    return x - x3/6.0f + x5/120.0f - x7/5040.0f;
}
static float mcos(float x) { return msin(x + M_PI_F * 0.5f); }

static uint32_t rng_state = 12345;
static float frand(void) {
    rng_state = rng_state * 1103515245u + 12345u;
    return (float)((rng_state >> 16) & 0x7FFF) / 32767.0f;
}

static float fmin(float a, float b) { return a < b ? a : b; }
static float fmax(float a, float b) { return a > b ? a : b; }
static float fabsf_(float a) { return a < 0 ? -a : a; }

/* ============================================================================
   [5] AUDIO — MIXER EM SOFTWARE, SOMENTE EVENTOS
   
   O AC97 tem um canal: cada sys_audio_play reinicia o DMA. Portanto
   NUNCA chamamos play para um evento isolado — cortaria os outros.
   
     1. Efeitos gerados uma vez no boot (MONO)
     2. Tocar() registra o evento num slot livre (ate 4)
     3. Audio_Tick soma os slots num buffer stereo e toca uma vez
     4. Sem camada continua: silencio quando nada acontece
============================================================================ */

#define MIX_FRAMES  24000        /* 0,5s a 48kHz */
#define MIX_TICKS   30           /* 24000 / 800 frames por tick */
#define SFX_MAX     15000
#define EV_SLOTS    4

enum {
    S_PADDLE = 0, S_BLOCO, S_BLOCO_DURO, S_PAREDE, S_METAL,
    S_PERDE, S_POWERUP, S_FASE, S_LASER, S_GAMEOVER, S_BONUS, S_VIDA,
    N_SFX
};

/* Efeitos MONO */
static int16_t sfx[N_SFX][SFX_MAX] __attribute__((aligned(4096)));
static uint32_t sfx_frames[N_SFX];

/* Buffer de saida stereo mixado */
static int16_t g_mix[MIX_FRAMES*2] __attribute__((aligned(4096)));

typedef struct {
    int      id;
    uint32_t pos;
    int      prio;
} EvSlot;
static EvSlot ev[EV_SLOTS];
static int ev_cool = 0;

static int  mix_tick_count = MIX_TICKS;
static bool audio_rodando = false;

static void Gerar_SFX(void) {
    const float sr = 48000.0f;

    for (int s = 0; s < N_SFX; s++) {
        int n;
        switch (s) {
            case S_PADDLE: case S_BLOCO: case S_PAREDE:
            case S_BLOCO_DURO: case S_METAL: case S_LASER:
                n = 6500; break;
            case S_POWERUP: case S_BONUS: case S_VIDA:
                n = 9000; break;
            default: n = 15000; break;
        }
        sfx_frames[s] = (uint32_t)n;

        float acc = 0.0f;
        for (int i = 0; i < n; i++) {
            float t = (float)i / (float)n;
            float env = 1.0f - t;
            float freq, val;

            switch (s) {
                case S_PADDLE:
                    freq = 520.0f + 180.0f*t;
                    env = (1.0f-t)*(1.0f-t);
                    val = msin(acc) * 13000.0f * env;
                    break;
                case S_BLOCO:
                    freq = 1100.0f - 350.0f*t;
                    val = (msin(acc)*0.7f + msin(acc*2.0f)*0.3f) * 15000.0f * env;
                    break;
                case S_BLOCO_DURO:
                    freq = 700.0f - 150.0f*t;
                    val = (msin(acc)*0.6f + (frand()-0.5f)*0.4f) * 13000.0f * env;
                    break;
                case S_PAREDE:
                    freq = 260.0f;
                    env = (1.0f-t)*(1.0f-t);
                    val = msin(acc) * 11000.0f * env;
                    break;
                case S_METAL:
                    freq = 1800.0f + 400.0f*msin(t*40.0f);
                    val = (msin(acc)*0.5f + msin(acc*1.41f)*0.5f) * 12000.0f * env;
                    break;
                case S_LASER:
                    freq = 2200.0f - 1600.0f*t;
                    val = (msin(acc)*0.5f + (frand()-0.5f)*0.5f) * 12000.0f * env;
                    break;
                case S_POWERUP:
                    freq = 500.0f + 900.0f*t;
                    val = msin(acc) * 15000.0f * (1.0f - t*0.6f);
                    break;
                case S_BONUS:
                    freq = 800.0f + 600.0f*msin(t*25.0f);
                    val = msin(acc) * 14000.0f * env;
                    break;
                case S_VIDA:
                    freq = 600.0f + 400.0f*t + 200.0f*msin(t*18.0f);
                    val = (msin(acc) + msin(acc*1.5f)*0.4f) * 12000.0f * env;
                    break;
                case S_PERDE:
                    freq = 420.0f - 340.0f*t;
                    if (freq < 60.0f) freq = 60.0f;
                    val = (msin(acc)*0.8f + (frand()-0.5f)*0.2f) * 17000.0f * env;
                    break;
                case S_FASE: {
                    int d = (int)(t*6.0f);
                    float mult[] = {1.0f, 1.25f, 1.5f, 2.0f, 2.5f, 3.0f};
                    freq = 440.0f * mult[d > 5 ? 5 : d];
                    float loc = (t*6.0f) - (float)d;
                    val = msin(acc) * 16000.0f * (1.0f - loc*0.5f);
                    break;
                }
                default: {  /* S_GAMEOVER */
                    int d = (int)(t*4.0f);
                    float mult[] = {1.0f, 0.8f, 0.65f, 0.5f};
                    freq = 400.0f * mult[d > 3 ? 3 : d];
                    float loc = (t*4.0f) - (float)d;
                    val = (msin(acc)*0.7f + msin(acc*0.5f)*0.3f)
                          * 17000.0f * (1.0f - loc*0.4f);
                    break;
                }
            }

            acc += (2.0f*M_PI_F*freq)/sr;
            if (acc > 2.0f*M_PI_F) acc -= 2.0f*M_PI_F;
            sfx[s][i] = (int16_t)val;
        }
    }

    for (int i = 0; i < EV_SLOTS; i++) { ev[i].id = -1; ev[i].pos = 0; ev[i].prio = 0; }
}

/* Registra um evento. NAO chama sys_audio_play. */
static void Tocar(int id, int prio) {
    if (mudo || id < 0 || id >= N_SFX) return;
    if (prio == 0 && ev_cool > 0) return;

    int livre = -1;
    for (int i = 0; i < EV_SLOTS; i++)
        if (ev[i].id < 0) { livre = i; break; }

    /* cheio: substitui o de menor prioridade se o novo for maior */
    if (livre < 0) {
        int pior = 0;
        for (int i = 1; i < EV_SLOTS; i++)
            if (ev[i].prio < ev[pior].prio) pior = i;
        if (prio <= ev[pior].prio) return;
        livre = pior;
    }

    ev[livre].id = id;
    ev[livre].pos = 0;
    ev[livre].prio = prio;
    if (prio == 0) ev_cool = 2;

    mix_tick_count = MIX_TICKS;   /* entra ja na proxima mixagem */
}

static void Audio_Stop(void) {
    sys_audio_stop();
    audio_rodando = false;
    for (int i = 0; i < EV_SLOTS; i++) { ev[i].id = -1; ev[i].pos = 0; ev[i].prio = 0; }
    mix_tick_count = MIX_TICKS;
}

/* Soma os eventos ativos e toca. Sem camada continua. */
static void Mixar_E_Tocar(void) {
    bool tem_evento = false;
    for (int s = 0; s < EV_SLOTS; s++)
        if (ev[s].id >= 0) { tem_evento = true; break; }

    if (!tem_evento) {
        if (audio_rodando) { sys_audio_stop(); audio_rodando = false; }
        return;
    }

    for (int i = 0; i < MIX_FRAMES; i++) {
        float v = 0.0f;

        for (int s = 0; s < EV_SLOTS; s++) {
            if (ev[s].id < 0) continue;
            uint32_t idx = ev[s].pos + (uint32_t)i;
            if (idx < sfx_frames[ev[s].id]) {
                v += (float)sfx[ev[s].id][idx] * 0.90f;
            }
        }

        if (v >  32000.0f) v =  32000.0f;
        if (v < -32000.0f) v = -32000.0f;

        int16_t sv = (int16_t)v;
        g_mix[i*2]   = sv;
        g_mix[i*2+1] = sv;
    }

    for (int s = 0; s < EV_SLOTS; s++) {
        if (ev[s].id < 0) continue;
        ev[s].pos += MIX_FRAMES;
        if (ev[s].pos >= sfx_frames[ev[s].id]) {
            ev[s].id = -1; ev[s].pos = 0; ev[s].prio = 0;
        }
    }

    sys_audio_stop();
    sys_audio_play(g_mix, (uint32_t)(MIX_FRAMES*4), false);
    audio_rodando = true;
    mix_tick_count = 0;
}

static void Audio_Tick(void) {
    if (ev_cool > 0) ev_cool--;

    if (mudo) {
        if (audio_rodando) { sys_audio_stop(); audio_rodando = false; }
        return;
    }

    mix_tick_count++;
    if (mix_tick_count >= MIX_TICKS) Mixar_E_Tocar();
}

/* ============================================================================
   [6] HELPERS DE TEXTO E GRAFICOS
============================================================================ */

static void s_copy(char* out, size_t n, const char* in) {
    if (!out || n == 0) return;
    if (!in) in = "";
    strncpy(out, in, n - 1);
    out[n - 1] = '\0';
}

static void s_cat(char* out, size_t n, const char* in) {
    if (!out || n == 0 || !in) return;
    size_t used = strlen(out);
    if (used >= n - 1) return;
    strncat(out, in, n - used - 1);
    out[n - 1] = '\0';
}

static void num_cat(char* out, size_t n, int v) {
    char b[16];
    itoa((uint64_t)(uint32_t)v, b, 10);
    s_cat(out, n, b);
}

static void Msg(const char* m) {
    s_copy(msg, sizeof(msg), m);
    msg_timer = 90;
}

static uint32_t Cor_Shade(uint32_t c, int delta) {
    int r = (int)((c >> 16) & 0xFF) + delta;
    int g = (int)((c >> 8) & 0xFF) + delta;
    int b = (int)(c & 0xFF) + delta;
    if (r < 0) r = 0; if (r > 255) r = 255;
    if (g < 0) g = 0; if (g > 255) g = 255;
    if (b < 0) b = 0; if (b > 255) b = 255;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static void Borda(int x, int y, int w, int h, uint32_t cor) {
    if (w <= 0 || h <= 0) return;
    graphics_fill_rect(x,       y,       w, 1, cor);
    graphics_fill_rect(x,       y+h-1,   w, 1, cor);
    graphics_fill_rect(x,       y,       1, h, cor);
    graphics_fill_rect(x+w-1,   y,       1, h, cor);
}

/* ============================================================================
   [7] HIGH SCORE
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
   [8] FASES
============================================================================ */

static const char* g_layout[N_FASES][ROWS] = {
    { ".............",".............","1111111111111","2222222222222",
      "aaaaaaaaaaaaa","bbbbbbbbbbbbb","ccccccccccccc",".............", NULL },
    { ".............","......3......",".....222.....","....11111....",
      "...aaaaaaa...","..bbbbbbbbb..",".ccccccccccc.","ddddddddddddd",
      ".............", NULL },
    { ".............","#...........#","#.222222222.#","#.2.......2.#",
      "#.2.aaaaa.2.#","#.2.a...a.2.#","#.2.aaaaa.2.#","#.2.......2.#",
      "#.222222222.#","#...........#",".............", NULL },
    { ".............","1.2.1.2.1.2.1",".2.1.2.1.2.1.","a.b.a.b.a.b.a",
      ".b.a.b.a.b.a.","2.3.2.3.2.3.2",".3.2.3.2.3.2.","c.d.c.d.c.d.c",
      ".d.c.d.c.d.c.",".............", NULL },
    { ".............","......#......",".....3a3.....","....3bbb3....",
      "...3ccccc3...","..3ddddddd3..","...3eeeee3...","....3fff3....",
      ".....3g3.....","......#......",".............", NULL },
    { ".............","#############",".............","3333333333333",
      ".............","##.##.##.##.#",".............","2222222222222",
      ".............","aaaaaaaaaaaaa",".............", NULL },
    { ".............","..3.......3..","...3.....3...","..222222222..",
      ".22.22222.22.","2222222222222","2.222222222.2","2.2.......2.2",
      "...aa...aa...",".............", NULL },
    { ".............","#3#3#3#3#3#3#","3#3#3#3#3#3#3","#2#2#2#2#2#2#",
      "2#2#2#2#2#2#2","#3#3#3#3#3#3#","3#3#3#3#3#3#3","#2#2#2#2#2#2#",
      "2#2#2#2#2#2#2",".............", NULL }
};

static uint32_t Cor_Letra(char c) {
    switch (c) {
        case 'a': return 0xE04040;
        case 'b': return 0xE0A020;
        case 'c': return 0x40C040;
        case 'd': return 0x4080E0;
        case 'e': return 0xA040D0;
        case 'f': return 0x20C0C0;
        case 'g': return 0xE060A0;
        default:  return 0xC0C0C0;
    }
}

static void Montar_Fase(int f) {
    if (f < 1) f = 1;
    if (f > N_FASES) f = N_FASES;
    const char** lay = g_layout[f - 1];
    blocos_restantes = 0;

    for (int r = 0; r < ROWS; r++) {
        const char* linha = (lay[r] != NULL) ? lay[r] : ".............";
        for (int c = 0; c < COLS; c++) {
            Bloco* b = &g_blocos[r][c];
            char ch = linha[c];
            if (!ch) ch = '.';
            b->hp = 0; b->maxhp = 0; b->cor = 0; b->pontos = 0;
            if (ch == '.') continue;
            if (ch == '#') {
                b->hp = -1; b->maxhp = -1;
                b->cor = (f >= 6) ? 0xD4AF37 : 0xA8A8A8;
                continue;
            }
            if (ch >= '1' && ch <= '3') {
                b->hp = ch - '0'; b->maxhp = b->hp;
                b->cor = (b->hp==3)?0x8090B0:(b->hp==2)?0xC07030:0x40A060;
                b->pontos = 50 * b->hp;
            } else {
                b->hp = 1; b->maxhp = 1;
                b->cor = Cor_Letra(ch);
                b->pontos = 60;
            }
            blocos_restantes++;
        }
    }
}

/* ============================================================================
   [9] ENTIDADES
============================================================================ */

static void Limpar_Entidades(void) {
    for (int i = 0; i < MAX_BALLS; i++) g_bolas[i].ativa = false;
    for (int i = 0; i < MAX_DROPS; i++) g_drops[i].ativo = false;
    for (int i = 0; i < MAX_SHOTS; i++) g_tiros[i].ativo = false;
    for (int i = 0; i < MAX_PARTS; i++) g_parts[i].vida = 0;
}

static void Spawn_Particulas(float cx, float cy, uint32_t cor, int n) {
    for (int k = 0; k < n; k++)
        for (int i = 0; i < MAX_PARTS; i++) {
            if (g_parts[i].vida > 0) continue;
            g_parts[i].x = cx; g_parts[i].y = cy;
            float ang = frand() * 2.0f * M_PI_F;
            float spd = 1.0f + frand() * 3.0f;
            g_parts[i].dx = mcos(ang) * spd;
            g_parts[i].dy = msin(ang) * spd - 1.0f;
            g_parts[i].vida = 14 + (int)(frand() * 12.0f);
            g_parts[i].cor = cor;
            break;
        }
}

static void Reset_Bola_Presa(void) {
    for (int i = 0; i < MAX_BALLS; i++) g_bolas[i].ativa = false;
    g_bolas[0].ativa = true;
    g_bolas[0].x = paddle_x + paddle_w * 0.5f;
    g_bolas[0].y = PADDLE_Y - BALL_R - 1;
    g_bolas[0].dx = 0; g_bolas[0].dy = 0;
    g_bolas[0].atravessa = false;
    bola_presa = true;
    fase_pronta = true;
}

static void Lancar_Bola(void) {
    if (!bola_presa) return;
    bola_presa = false;
    fase_pronta = false;
    float ang = (-0.5f + frand()) * 0.8f;
    g_bolas[0].dx = msin(ang) * vel_base;
    g_bolas[0].dy = -mcos(ang) * vel_base;
    Tocar(S_PADDLE, 0);
}

static void Nova_Fase(int f) {
    fase = f;
    Montar_Fase(f);
    Limpar_Entidades();

    paddle_w = 90;
    paddle_x = GX + GW * 0.5f - paddle_w * 0.5f;
    paddle_alvo = paddle_x;

    sticky = false; laser = false; thru_ativo = false;
    laser_cool = 0;
    combo = 0;

    vel_base = 8.4f + (float)(f - 1) * 0.6f;
    if (vel_base > 13.0f) vel_base = 13.0f;

    fase_limpa = false;
    Reset_Bola_Presa();

    char m[64];
    s_copy(m, sizeof(m), "FASE ");
    num_cat(m, sizeof(m), fase);
    Msg(m);
}

static void Novo_Jogo(void) {
    vidas = 3;
    score = 0;
    combo = 0; combo_max = 0;
    game_over = false;
    pausado = false;
    shake = 0;
    Nova_Fase(1);
    Msg("BOA SORTE!");
}

static void Perder_Vida(void) {
    vidas--;
    combo = 0;
    shake = 12;
    sticky = false; laser = false; thru_ativo = false;
    paddle_w = 90;

    if (vidas <= 0) {
        game_over = true;
        Tocar(S_GAMEOVER, 2);
        if (score > hiscore) {
            hiscore = score;
            Salvar_Hiscore();
            Msg("NOVO RECORDE!");
        }
    } else {
        Tocar(S_PERDE, 2);
        Limpar_Entidades();
        Reset_Bola_Presa();
        Msg("VIDA PERDIDA");
    }
}

static void Spawn_Drop(float x, float y) {
    if (frand() > 0.22f) return;

    for (int i = 0; i < MAX_DROPS; i++) {
        if (g_drops[i].ativo) continue;
        g_drops[i].ativo = true;
        g_drops[i].x = x;
        g_drops[i].y = y;
        float r = frand();
        int t;
        if (r < 0.16f)      t = PU_EXPAND;
        else if (r < 0.28f) t = PU_MULTI;
        else if (r < 0.42f) t = PU_LASER;
        else if (r < 0.54f) t = PU_SLOW;
        else if (r < 0.66f) t = PU_STICKY;
        else if (r < 0.76f) t = PU_THRU;
        else if (r < 0.86f) t = PU_SHRINK;
        else if (r < 0.95f) t = PU_BONUS;
        else                t = PU_VIDA;
        g_drops[i].tipo = t;
        return;
    }
}

static void Aplicar_Powerup(int t) {
    char m[80];
    s_copy(m, sizeof(m), pu_nome[t]);

    switch (t) {
        case PU_EXPAND:
            paddle_w += 26;
            if (paddle_w > 180) paddle_w = 180;
            Tocar(S_POWERUP, 1);
            break;
        case PU_SHRINK:
            paddle_w -= 22;
            if (paddle_w < 46) paddle_w = 46;
            Tocar(S_BLOCO_DURO, 1);
            break;
        case PU_MULTI: {
            int criadas = 0;
            for (int i = 0; i < MAX_BALLS && criadas < 3; i++) {
                if (!g_bolas[i].ativa) continue;
                for (int j = 0; j < MAX_BALLS; j++) {
                    if (g_bolas[j].ativa) continue;
                    g_bolas[j] = g_bolas[i];
                    float ang = (frand() - 0.5f) * 1.2f;
                    float dx = g_bolas[i].dx, dy = g_bolas[i].dy;
                    g_bolas[j].dx = dx*mcos(ang) - dy*msin(ang);
                    g_bolas[j].dy = dx*msin(ang) + dy*mcos(ang);
                    criadas++;
                    break;
                }
            }
            Tocar(S_POWERUP, 1);
            break;
        }
        case PU_LASER:
            laser = true;
            Tocar(S_POWERUP, 1);
            break;
        case PU_SLOW:
            for (int i = 0; i < MAX_BALLS; i++) {
                if (!g_bolas[i].ativa) continue;
                g_bolas[i].dx *= 0.72f;
                g_bolas[i].dy *= 0.72f;
            }
            Tocar(S_POWERUP, 1);
            break;
        case PU_STICKY:
            sticky = true;
            Tocar(S_POWERUP, 1);
            break;
        case PU_VIDA:
            vidas++;
            if (vidas > 9) vidas = 9;
            Tocar(S_VIDA, 2);
            break;
        case PU_BONUS:
            score += 500;
            Tocar(S_BONUS, 1);
            break;
        case PU_THRU:
            thru_ativo = true;
            for (int i = 0; i < MAX_BALLS; i++)
                if (g_bolas[i].ativa) g_bolas[i].atravessa = true;
            Tocar(S_POWERUP, 1);
            break;
    }
    Msg(m);
}

static void Atirar(void) {
    if (!laser || laser_cool > 0) return;
    int feitos = 0;
    for (int i = 0; i < MAX_SHOTS && feitos < 2; i++) {
        if (g_tiros[i].ativo) continue;
        g_tiros[i].ativo = true;
        g_tiros[i].x = paddle_x + (feitos == 0 ? 6 : paddle_w - 6);
        g_tiros[i].y = PADDLE_Y - 4;
        feitos++;
    }
    if (feitos) {
        laser_cool = 12;
        Tocar(S_LASER, 0);
    }
}

/* ============================================================================
   [10] COLISAO E FISICA
============================================================================ */

static bool Bater_Bloco(int r, int c, float bx, float by) {
    Bloco* b = &g_blocos[r][c];
    if (b->hp == 0) return false;

    float cx = GRID_X + c*BW + BW*0.5f;
    float cy = GRID_Y + r*BH + BH*0.5f;

    if (b->hp < 0) {
        Tocar(S_METAL, 0);
        Spawn_Particulas(bx, by, 0xFFFFFF, 3);
        return false;
    }

    b->hp--;
    if (b->hp > 0) {
        b->cor = Cor_Shade(b->cor, -28);
        Tocar(S_BLOCO_DURO, 0);
        Spawn_Particulas(bx, by, b->cor, 4);
        score += 10;
        return false;
    }

    Spawn_Particulas(cx, cy, b->cor, 9);
    b->hp = 0;
    blocos_restantes--;

    combo++;
    if (combo > combo_max) combo_max = combo;
    int mult = 1 + (combo / 4);
    if (mult > 5) mult = 5;
    score += b->pontos * mult;

    Tocar(S_BLOCO, 0);
    Spawn_Drop(cx, cy);
    return true;
}

static void Colisao_Blocos(Bola* b) {
    int r0 = (int)((b->y - BALL_R - GRID_Y) / BH) - 1;
    int r1 = (int)((b->y + BALL_R - GRID_Y) / BH) + 1;
    int c0 = (int)((b->x - BALL_R - GRID_X) / BW) - 1;
    int c1 = (int)((b->x + BALL_R - GRID_X) / BW) + 1;
    if (r0 < 0) r0 = 0; if (r1 >= ROWS) r1 = ROWS - 1;
    if (c0 < 0) c0 = 0; if (c1 >= COLS) c1 = COLS - 1;

    for (int r = r0; r <= r1; r++)
        for (int c = c0; c <= c1; c++) {
            if (g_blocos[r][c].hp == 0) continue;

            float bx = GRID_X + c*BW + BPAD;
            float by = GRID_Y + r*BH + BPAD;
            float bw = BW - BPAD*2;
            float bh = BH - BPAD*2;

            if (b->x + BALL_R <= bx || b->x - BALL_R >= bx + bw) continue;
            if (b->y + BALL_R <= by || b->y - BALL_R >= by + bh) continue;

            bool destruiu = Bater_Bloco(r, c, b->x, b->y);
            if (b->atravessa && destruiu) continue;

            float ox = fmin(b->x+BALL_R, bx+bw) - fmax(b->x-BALL_R, bx);
            float oy = fmin(b->y+BALL_R, by+bh) - fmax(b->y-BALL_R, by);

            if (ox < oy) { b->dx = -b->dx; b->x += (b->dx > 0) ? ox : -ox; }
            else         { b->dy = -b->dy; b->y += (b->dy > 0) ? oy : -oy; }
            return;
        }
}

static void Update_Bolas(void) {
    int ativas = 0;

    for (int i = 0; i < MAX_BALLS; i++) {
        Bola* b = &g_bolas[i];
        if (!b->ativa) continue;

        if (bola_presa && i == 0) {
            b->x = paddle_x + paddle_w * 0.5f;
            b->y = PADDLE_Y - BALL_R - 1;
            ativas++;
            continue;
        }

        int passos = 4;
        float pdx = b->dx / (float)passos;
        float pdy = b->dy / (float)passos;

        for (int s = 0; s < passos; s++) {
            b->x += pdx;
            b->y += pdy;

            if (b->x - BALL_R <= GX) {
                b->x = GX + BALL_R;
                b->dx = fabsf_(b->dx);
                pdx = fabsf_(pdx);
                Tocar(S_PAREDE, 0);
            } else if (b->x + BALL_R >= GX + GW) {
                b->x = GX + GW - BALL_R;
                b->dx = -fabsf_(b->dx);
                pdx = -fabsf_(pdx);
                Tocar(S_PAREDE, 0);
            }
            if (b->y - BALL_R <= GY) {
                b->y = GY + BALL_R;
                b->dy = fabsf_(b->dy);
                pdy = fabsf_(pdy);
                Tocar(S_PAREDE, 0);
            }

            if (b->dy > 0 &&
                b->y + BALL_R >= PADDLE_Y && b->y - BALL_R <= PADDLE_Y + PADDLE_H &&
                b->x >= paddle_x - BALL_R && b->x <= paddle_x + paddle_w + BALL_R) {

                b->y = PADDLE_Y - BALL_R;
                float hit = (b->x - (paddle_x + paddle_w*0.5f)) / (paddle_w*0.5f);
                if (hit < -1.0f) hit = -1.0f;
                if (hit >  1.0f) hit =  1.0f;

                float ang = hit * 1.05f;
                float spd = vel_base;
                float atual = fabsf_(b->dx) + fabsf_(b->dy);
                if (atual < vel_base * 1.6f) spd = atual * 0.52f + 0.25f;
                if (spd < vel_base) spd = vel_base;
                if (spd > 15.0f) spd = 15.0f;

                b->dx = msin(ang) * spd;
                b->dy = -mcos(ang) * spd;
                pdx = b->dx / (float)passos;
                pdy = b->dy / (float)passos;

                combo = 0;
                Tocar(S_PADDLE, 0);

                if (sticky) {
                    b->dx = 0; b->dy = 0;
                    int outras = 0;
                    for (int k = 0; k < MAX_BALLS; k++)
                        if (g_bolas[k].ativa && k != i) outras++;
                    if (outras == 0) {
                        bola_presa = true;
                        fase_pronta = true;
                        if (i != 0) { g_bolas[0] = *b; b->ativa = false; }
                    }
                    return;
                }
            }

            Colisao_Blocos(b);
        }

        if (b->y - BALL_R > GY + GH) { b->ativa = false; continue; }
        ativas++;
    }

    if (ativas == 0 && !game_over && !fase_limpa) Perder_Vida();
}

static void Update_Drops(void) {
    for (int i = 0; i < MAX_DROPS; i++) {
        Drop* d = &g_drops[i];
        if (!d->ativo) continue;
        d->y += 2.6f;

        if (d->y - DROP_HALF > GY + GH) { d->ativo = false; continue; }

        if (d->y + DROP_HALF >= PADDLE_Y && d->y - DROP_HALF <= PADDLE_Y + PADDLE_H &&
            d->x + DROP_HALF >= paddle_x && d->x - DROP_HALF <= paddle_x + paddle_w) {
            d->ativo = false;
            Aplicar_Powerup(d->tipo);
        }
    }
}

static void Update_Tiros(void) {
    if (laser_cool > 0) laser_cool--;

    for (int i = 0; i < MAX_SHOTS; i++) {
        Tiro* t = &g_tiros[i];
        if (!t->ativo) continue;
        t->y -= 9.0f;
        if (t->y < GY) { t->ativo = false; continue; }

        int c = (int)((t->x - GRID_X) / BW);
        int r = (int)((t->y - GRID_Y) / BH);
        if (r < 0 || r >= ROWS || c < 0 || c >= COLS) continue;
        if (g_blocos[r][c].hp == 0) continue;

        Bater_Bloco(r, c, t->x, t->y);
        t->ativo = false;
    }
}

static void Update_Particulas(void) {
    for (int i = 0; i < MAX_PARTS; i++) {
        Particula* p = &g_parts[i];
        if (p->vida <= 0) continue;
        p->x += p->dx;
        p->y += p->dy;
        p->dy += 0.22f;
        p->vida--;
    }
}

static void Update_Paddle(void) {
    float vel = 11.0f;

    if (usa_mouse) {
        float alvo = paddle_alvo - paddle_w * 0.5f;
        float dif = alvo - paddle_x;
        if (dif > vel) dif = vel;
        if (dif < -vel) dif = -vel;
        paddle_x += dif;
    } else {
        if (key_esq) paddle_x -= vel;
        if (key_dir) paddle_x += vel;
    }

    if (paddle_x < GX + 2) paddle_x = GX + 2;
    if (paddle_x + paddle_w > GX + GW - 2) paddle_x = GX + GW - 2 - paddle_w;
}

static void Update_Game(void) {
    tick++;
    Audio_Tick();
    if (msg_timer > 0) msg_timer--;
    if (shake > 0) shake--;

    if (key_esq_hold > 0) { key_esq_hold--; if (key_esq_hold == 0) key_esq = false; }
    if (key_dir_hold > 0) { key_dir_hold--; if (key_dir_hold == 0) key_dir = false; }

    Update_Particulas();

    if (pausado || game_over || fase_limpa) return;

    Update_Paddle();
    Update_Bolas();
    Update_Drops();
    Update_Tiros();

    if (blocos_restantes <= 0 && !fase_limpa) {
        fase_limpa = true;
        score += 1000 + vidas * 200;
        Tocar(S_FASE, 2);
        if (score > hiscore) { hiscore = score; Salvar_Hiscore(); }
        Msg("FASE CONCLUIDA!");
    }
}

/* ============================================================================
   [11] RENDER
============================================================================ */

static void Draw_Bloco(int x, int y, int w, int h, uint32_t cor, int hp, int maxhp) {
    graphics_fill_rect(x, y, w, h, cor);
    graphics_fill_rect(x, y, w, 2, Cor_Shade(cor, 55));
    graphics_fill_rect(x, y, 2, h, Cor_Shade(cor, 35));
    graphics_fill_rect(x, y+h-2, w, 2, Cor_Shade(cor, -55));
    graphics_fill_rect(x+w-2, y, 2, h, Cor_Shade(cor, -35));

    if (maxhp > 1 && hp < maxhp) {
        uint32_t esc = Cor_Shade(cor, -70);
        int n = maxhp - hp;
        for (int k = 0; k < n && k < 2; k++) {
            int lx = x + 8 + k*14;
            graphics_fill_rect(lx, y+4, 2, h-8, esc);
            graphics_fill_rect(lx+3, y+6, 2, h-12, esc);
        }
    }
    if (maxhp < 0) {
        graphics_fill_rect(x+4, y+4, w-8, 2, Cor_Shade(cor, 70));
        graphics_fill_rect(x+4, y+h-6, w-8, 1, Cor_Shade(cor, -40));
    }
}

static void Draw_Drop(int cx, int cy, int tipo) {
    uint32_t cor = pu_cor[tipo];
    int x = cx - DROP_HALF;
    int y = cy - DROP_HALF;

    graphics_fill_rect(x, y, DROP_SZ, DROP_SZ, cor);
    graphics_fill_rect(x, y, DROP_SZ, 3, Cor_Shade(cor, 70));
    graphics_fill_rect(x, y, 3, DROP_SZ, Cor_Shade(cor, 40));
    graphics_fill_rect(x, y+DROP_SZ-3, DROP_SZ, 3, Cor_Shade(cor, -60));
    graphics_fill_rect(x+DROP_SZ-3, y, 3, DROP_SZ, Cor_Shade(cor, -40));

    int pulso = (tick/8)%2;
    Borda(x-1, y-1, DROP_SZ+2, DROP_SZ+2,
          pulso ? Cor_Shade(cor, 90) : Cor_Shade(cor, -45));

    graphics_fill_rect(x+7, y+7, DROP_SZ-14, DROP_SZ-14, Cor_Shade(cor, 55));
    sys_draw_string(x+9, y+9, pu_letra[tipo], 0x101018, 1);
}

static void Render_Painel(void) {
    graphics_fill_rect(PX, PY, PW, GH, 0x101828);
    Borda(PX, PY, PW, GH, 0x405070);

    int y = PY + 12;
    char b[80];

    sys_draw_string(PX+12, y, "ARKANOID", 0xFFD700, 1); y += 14;
    sys_draw_string(PX+12, y, "LBF v2.4", 0x607090, 1); y += 24;

    sys_draw_string(PX+12, y, "PONTOS", 0x8090A0, 1); y += 12;
    b[0]='\0'; num_cat(b, sizeof(b), score);
    sys_draw_string(PX+12, y, b, 0xFFFFFF, 1); y += 20;

    sys_draw_string(PX+12, y, "RECORDE", 0x8090A0, 1); y += 12;
    b[0]='\0'; num_cat(b, sizeof(b), hiscore);
    sys_draw_string(PX+12, y, b, 0xFFD700, 1); y += 20;

    sys_draw_string(PX+12, y, "FASE", 0x8090A0, 1); y += 12;
    b[0]='\0'; num_cat(b, sizeof(b), fase);
    s_cat(b, sizeof(b), " / "); num_cat(b, sizeof(b), N_FASES);
    sys_draw_string(PX+12, y, b, 0x00E0FF, 1); y += 20;

    sys_draw_string(PX+12, y, "VIDAS", 0x8090A0, 1); y += 12;
    for (int i = 0; i < vidas && i < 9; i++)
        graphics_fill_rect(PX+12+i*14, y, 10, 8, 0xFF4060);
    y += 20;

    sys_draw_string(PX+12, y, "COMBO", 0x8090A0, 1); y += 12;
    b[0]='\0'; num_cat(b, sizeof(b), combo);
    if (combo >= 4) {
        int mult = 1 + combo/4; if (mult > 5) mult = 5;
        s_cat(b, sizeof(b), "  x"); num_cat(b, sizeof(b), mult);
    }
    sys_draw_string(PX+12, y, b, combo >= 4 ? 0xFF8000 : 0xC0C0C0, 1); y += 20;

    sys_draw_string(PX+12, y, "TIJOLOS", 0x8090A0, 1); y += 12;
    b[0]='\0'; num_cat(b, sizeof(b), blocos_restantes);
    sys_draw_string(PX+12, y, b, 0xC0C0C0, 1); y += 24;

    sys_draw_string(PX+12, y, "ATIVOS", 0x8090A0, 1); y += 14;
    int ny = y;
    if (laser)      { sys_draw_string(PX+12, ny, "LASER", 0xFFA030, 1); ny += 12; }
    if (sticky)     { sys_draw_string(PX+12, ny, "GRUDAR", 0x30D0C0, 1); ny += 12; }
    if (thru_ativo) { sys_draw_string(PX+12, ny, "ATRAVESSA", 0x40E0D0, 1); ny += 12; }
    if (ny == y)    { sys_draw_string(PX+12, ny, "(nenhum)", 0x506070, 1); ny += 12; }
    y = ny + 12;

    sys_draw_string(PX+12, y, "POWER-UPS", 0x8090A0, 1); y += 14;
    for (int i = 0; i < N_PU; i++) {
        graphics_fill_rect(PX+12, y, 11, 10, pu_cor[i]);
        Borda(PX+12, y, 11, 10, Cor_Shade(pu_cor[i], 60));
        sys_draw_string(PX+14, y+1, pu_letra[i], 0x101018, 1);
        sys_draw_string(PX+28, y+1, pu_nome[i], 0x90A0B0, 1);
        y += 12;
    }

    y += 10;
    sys_draw_string(PX+12, y, "A/D ou mouse", 0x607080, 1); y += 12;
    sys_draw_string(PX+12, y, "ESPACO lanca", 0x607080, 1); y += 12;
    sys_draw_string(PX+12, y, "F tiro  P pause", 0x607080, 1); y += 12;
    sys_draw_string(PX+12, y, "M som  R restart", 0x607080, 1); y += 14;

    sys_draw_string(PX+12, y, mudo ? "SOM: OFF" : "SOM: ON",
                    mudo ? 0x804040 : 0x40A060, 1);
}

static void Render_Game(void) {
    int sx = 0, sy = 0;
    if (shake > 0) {
        sx = (int)((frand() - 0.5f) * (float)shake * 0.6f);
        sy = (int)((frand() - 0.5f) * (float)shake * 0.6f);
    }

    for (int i = 0; i < 8; i++) {
        uint32_t c = 0x080C18 + (uint32_t)(i*2) * 0x010102;
        graphics_fill_rect(GX, GY + i*(GH/8), GW, GH/8, c);
    }
    Borda(GX-2, GY-2, GW+4, GH+4, 0x506890);
    Borda(GX-1, GY-1, GW+2, GH+2, 0x283848);

    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < COLS; c++) {
            Bloco* b = &g_blocos[r][c];
            if (b->hp == 0) continue;
            Draw_Bloco(GRID_X+c*BW+BPAD+sx, GRID_Y+r*BH+BPAD+sy,
                       BW-BPAD*2, BH-BPAD*2, b->cor, b->hp, b->maxhp);
        }

    for (int i = 0; i < MAX_PARTS; i++) {
        Particula* p = &g_parts[i];
        if (p->vida <= 0) continue;
        int sz = (p->vida > 10) ? 3 : 2;
        graphics_fill_rect((int)p->x+sx, (int)p->y+sy, sz, sz, p->cor);
    }

    for (int i = 0; i < MAX_DROPS; i++) {
        Drop* d = &g_drops[i];
        if (!d->ativo) continue;
        Draw_Drop((int)d->x+sx, (int)d->y+sy, d->tipo);
    }

    for (int i = 0; i < MAX_SHOTS; i++) {
        Tiro* t = &g_tiros[i];
        if (!t->ativo) continue;
        graphics_fill_rect((int)t->x-1+sx, (int)t->y+sy, 3, 10, 0xFFE040);
        graphics_fill_rect((int)t->x+sx, (int)t->y+2+sy, 1, 6, 0xFFFFFF);
    }

    int px = (int)paddle_x + sx, py = PADDLE_Y + sy;
    int pw = (int)paddle_w;
    uint32_t base = laser ? 0xFFA030 : (sticky ? 0x30D0C0 : 0x4080D0);
    graphics_fill_rect(px, py, pw, PADDLE_H, base);
    graphics_fill_rect(px, py, pw, 3, Cor_Shade(base, 70));
    graphics_fill_rect(px, py+PADDLE_H-3, pw, 3, Cor_Shade(base, -60));
    graphics_fill_rect(px+2, py+3, 4, PADDLE_H-6, 0xE0E0E0);
    graphics_fill_rect(px+pw-6, py+3, 4, PADDLE_H-6, 0xE0E0E0);
    if (laser) {
        graphics_fill_rect(px+4, py-4, 4, 4, 0xFFE040);
        graphics_fill_rect(px+pw-8, py-4, 4, 4, 0xFFE040);
    }

    for (int i = 0; i < MAX_BALLS; i++) {
        Bola* b = &g_bolas[i];
        if (!b->ativa) continue;
        int bx = (int)b->x - BALL_R + sx, by = (int)b->y - BALL_R + sy;
        uint32_t cb = b->atravessa ? 0x00FFD0 : 0xFFFFFF;
        graphics_fill_rect(bx+1, by, BALL_R*2-2, BALL_R*2, cb);
        graphics_fill_rect(bx, by+1, BALL_R*2, BALL_R*2-2, cb);
        graphics_fill_rect(bx+2, by+2, 3, 3, 0xFFFFFF);
    }

    if (msg_timer > 0) {
        int tw = (int)strlen(msg) * 8;
        int mx = GX + (GW - tw)/2;
        graphics_fill_rect(mx-8, GY+8, tw+16, 16, 0x000000);
        sys_draw_string(mx, GY+12, msg, 0xFFD700, 1);
    }

    if (pausado) {
        graphics_fill_rect(GX+GW/2-110, GY+GH/2-30, 220, 60, 0x102040);
        Borda(GX+GW/2-110, GY+GH/2-30, 220, 60, 0x4080D0);
        sys_draw_string(GX+GW/2-28, GY+GH/2-16, "PAUSADO", 0xFFFFFF, 1);
        sys_draw_string(GX+GW/2-64, GY+GH/2+6, "P para continuar", 0xFFD700, 1);
    } else if (game_over) {
        graphics_fill_rect(GX+GW/2-150, GY+GH/2-50, 300, 100, 0x301010);
        Borda(GX+GW/2-150, GY+GH/2-50, 300, 100, 0xA03030);
        sys_draw_string(GX+GW/2-36, GY+GH/2-34, "GAME OVER", 0xFFFFFF, 1);
        char b[64];
        s_copy(b, sizeof(b), "PONTOS: "); num_cat(b, sizeof(b), score);
        sys_draw_string(GX+GW/2-60, GY+GH/2-10, b, 0xFFD700, 1);
        s_copy(b, sizeof(b), "COMBO MAX: "); num_cat(b, sizeof(b), combo_max);
        sys_draw_string(GX+GW/2-68, GY+GH/2+6, b, 0xC0C0C0, 1);
        sys_draw_string(GX+GW/2-104, GY+GH/2+28, "ESPACO ou R para recomecar", 0xFFFF00, 1);
    } else if (fase_limpa) {
        graphics_fill_rect(GX+GW/2-160, GY+GH/2-50, 320, 100, 0x103010);
        Borda(GX+GW/2-160, GY+GH/2-50, 320, 100, 0x30A030);
        char b[64];
        if (fase >= N_FASES) {
            sys_draw_string(GX+GW/2-56, GY+GH/2-34, "JOGO COMPLETO!", 0xFFFFFF, 1);
            s_copy(b, sizeof(b), "TOTAL: "); num_cat(b, sizeof(b), score);
            sys_draw_string(GX+GW/2-56, GY+GH/2-8, b, 0xFFD700, 1);
            sys_draw_string(GX+GW/2-100, GY+GH/2+20, "ESPACO para jogar de novo", 0xFFFF00, 1);
        } else {
            sys_draw_string(GX+GW/2-56, GY+GH/2-34, "FASE CONCLUIDA", 0xFFFFFF, 1);
            s_copy(b, sizeof(b), "BONUS: "); num_cat(b, sizeof(b), 1000+vidas*200);
            sys_draw_string(GX+GW/2-52, GY+GH/2-8, b, 0xFFD700, 1);
            sys_draw_string(GX+GW/2-104, GY+GH/2+20, "ESPACO para a proxima fase", 0xFFFF00, 1);
        }
    } else if (fase_pronta) {
        sys_draw_string(GX+GW/2-88, PADDLE_Y-40,
                        "ESPACO para lancar a bola", 0x90C0FF, 1);
    }

    Render_Painel();
}

static void Flush_Grafico_Janela(void) {
    if (my_app_slot < 0 || !MyApp.MainWindow) return;
    gui_draw_form((TForm*)MyApp.MainWindow);
    gui_render_form((TForm*)MyApp.MainWindow);
    Render_Game();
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

static char Obter_Tecla_Entrada(void) {
    if (my_app_slot < 0) return 0;
    AppWindowInfoExtended* ext = (AppWindowInfoExtended*)&IPC_WINDOW_LIST[my_app_slot];
    if (ext->tem_evento_teclado == 1) {
        char key = (char)ext->fila_teclado_virtual;
        ext->tem_evento_teclado = 0;
        return key;
    }
    return get_key();
}

static void Tratar_Fechamento_Software(void) {
    if (my_app_slot < 0) return;
    Audio_Stop();
    if (score > hiscore) { hiscore = score; Salvar_Hiscore(); }
    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_VISIBLE, 0);
    uint32_t* b0 = (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_0;
    uint32_t* b1 = (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_1;
    if (b0) memset(b0, 0, WIN_W*WIN_H*4);
    if (b1) memset(b1, 0, WIN_W*WIN_H*4);
    IPC_WINDOW_LIST[my_app_slot].is_active = 0;
    sys_sleep(50);
}

/* ============================================================================
   [13] ENTRADA
============================================================================ */

static void Tratar_Tecla(unsigned char k) {
    if (k == 0) return;

    if (k == 'a' || k == 'A' || k == K_LEFT) {
        key_esq = true; key_esq_hold = 6; usa_mouse = false; return;
    }
    if (k == 'd' || k == 'D' || k == K_RIGHT) {
        key_dir = true; key_dir_hold = 6; usa_mouse = false; return;
    }

    if (k == ' ') {
        if (game_over) { Audio_Stop(); Novo_Jogo(); return; }
        if (fase_limpa) {
            Audio_Stop();
            if (fase >= N_FASES) Novo_Jogo();
            else Nova_Fase(fase + 1);
            return;
        }
        if (bola_presa) { Lancar_Bola(); return; }
        if (laser) { Atirar(); return; }
        return;
    }

    if (k == 'f' || k == 'F') { Atirar(); return; }

    if (k == 'p' || k == 'P') {
        if (!game_over && !fase_limpa) {
            pausado = !pausado;
            if (pausado) Audio_Stop();
            Msg(pausado ? "PAUSADO" : "CONTINUANDO");
        }
        return;
    }

    if (k == 'm' || k == 'M') {
        mudo = !mudo;
        if (mudo) Audio_Stop();
        Msg(mudo ? "SOM DESLIGADO" : "SOM LIGADO");
        return;
    }

    if (k == 'r' || k == 'R') { Audio_Stop(); Novo_Jogo(); return; }

    if (k == K_ESC) {
        if (bola_presa && !fase_pronta) { Lancar_Bola(); return; }
        return;
    }
}

/* ============================================================================
   [14] MAIN
============================================================================ */

int main(int argc, char** argv) {
    (void)argc; (void)argv;

    graphics_init_app(WIN_W, WIN_H);
    wm_init();

    my_app_slot = OS_IPC_RegisterApp(APP_TITLE, WIN_W, WIN_H);
    if (my_app_slot == -1) return -1;

    graphics_set_slot(my_app_slot);
    GUI_InitApplication(&MyApp, my_app_slot, APP_TITLE, WIN_W, WIN_H);
    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_COLOR, 0x0A0E18);

    Gerar_SFX();
    Carregar_Hiscore();
    Novo_Jogo();
    Flush_Grafico_Janela();

    bool ultimo_foco = false;
    static int ultimo_mx = -1;
    static int mouse_down = 0, click_quiet = 3;
    static int ultimo_x = 0, ultimo_y = 0;

    while (1) {
        if (IPC_WINDOW_LIST[my_app_slot].is_active == 0) {
            Tratar_Fechamento_Software();
            break;
        }

        bool focado = (IPC_CONTROL->active_focus_slot == my_app_slot);
        if (focado != ultimo_foco) {
            ultimo_foco = focado;
            if (MyApp.MainWindow) ((TForm*)MyApp.MainWindow)->ActiveFocus = focado;
            if (!focado) { key_esq = false; key_dir = false; }
        }

        if (focado) {
            char key = Obter_Tecla_Entrada();
            if (key != 0) Tratar_Tecla((unsigned char)key);
        }

        if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
            IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
            click_quiet = 0;

            if (focado) {
                int rx = IPC_WINDOW_LIST[my_app_slot].local_click_x;
                int ry = IPC_WINDOW_LIST[my_app_slot].local_click_y;
                ultimo_x = rx; ultimo_y = ry;
                mouse_down = 1;

                if (rx >= GX && rx < GX+GW && ry >= GY && ry < GY+GH) {
                    if (rx != ultimo_mx) {
                        paddle_alvo = (float)rx;
                        usa_mouse = true;
                        ultimo_mx = rx;
                    }
                }
                events_process_mouse(rx, ry, 1, 0);
                GUI_ProcessMouseClick(&MyApp, rx, ry);
            }
        } else {
            if (click_quiet < 3) click_quiet++;
        }

        if (click_quiet >= 3 && mouse_down) {
            events_process_mouse(ultimo_x, ultimo_y, 0, 0);
            GUI_MouseRelease(&MyApp);
            mouse_down = 0;
        }

        Update_Game();
        Flush_Grafico_Janela();
        sys_sleep(focado ? 16 : 32);
    }

    sys_exit();
    return 0;
}
