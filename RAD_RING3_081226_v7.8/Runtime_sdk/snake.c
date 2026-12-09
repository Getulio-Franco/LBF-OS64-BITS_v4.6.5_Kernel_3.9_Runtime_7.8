/* ============================================================================
   SNAKE LBF v2.2 - com MIXER DE AUDIO (so acao, sem fundo)
   
   [FIX v2.2] LOGICA POR FRAME, IGUAL AO ARKANOID
   
   A v2.1 usava um acumulador de milissegundos alimentado pela diferenca
   de get_system_ticks(). Como esse valor retorna TICKS e nao ms, a
   velocidade mudava conforme a frequencia do PIT:
     - PIT a 100 Hz: cada tick valia 10ms, dt pequeno, cobra lentissima
     - PIT a 1000 Hz: cada tick vale 1ms, dt real, cobra 10x mais rapida
   
   O Arkanoid nao tem esse problema porque toda a sua logica avanca por
   FRAME: tick++, contadores decrementados, velocidades fixas por frame.
   Nenhum delta de tempo entra na conta.
   
   Agora o Snake faz o mesmo:
     - passo_frames: quantos frames entre cada celula
     - g_frame_cont: contador que dispara o passo ao atingir o alvo
     - g_interp: fracao do passo para interpolacao suave
     - todos os timers (poder, comida, combo, msg) em FRAMES
   
   Resultado: velocidade identica com PIT a 100, 250 ou 1000 Hz.
   
   MANTIDO DA v2.1
   - Mixer de audio em software (4 slots simultaneos)
   - Sem som de passo, sem camada continua
   - 8 fases procedurais, 4 comidas, 4 power-ups
   - Cobra com cabeca, escamas, cauda afinando, interpolacao
   - Fila de 2 direcoes, combo, high score em SNAKE.DAT
   
   CONTROLES
     WASD / setas    direcao
     Mouse           clique na arena guia a cobra
     ESPACO          iniciar / pause / proxima fase
     P pause   M mute   R reiniciar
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

#define APP_TITLE   "Snake LBF v2.2"

#define WIN_W       900
#define WIN_H       680

#define GX          20
#define GY          60
#define GW          640
#define GH          560

#define PX          (GX + GW + 20)
#define PY          GY
#define PW          (WIN_W - PX - 20)

#define TILE        20
#define COLS        32
#define ROWS        28

#define MAX_CORPO   240
#define MAX_PARTS   140
#define N_FASES     8

#define HS_FILE     "SNAKE.DAT"

#define K_UP        17
#define K_DOWN      18
#define K_LEFT      19
#define K_RIGHT     20
#define K_ESC       27

#define M_PI_F      3.14159265358979f

/* --- VELOCIDADE EM FRAMES ---
   Com sys_sleep(16) o loop roda a ~60 fps.
     7 frames por celula = ~8.5 celulas/s  (fase 1, confortavel)
     4 frames por celula = ~15 celulas/s   (fase 8, desafiador)
   O piso de 3 frames evita ficar injogavel com cobra longa. */
#define PASSO_INICIAL   7
#define PASSO_POR_FASE  0.45f
#define PASSO_MINIMO    4.0f
#define PASSO_PISO_ABS  3

int my_app_slot = -1;
TGUIEnvironment MyApp;

/* ============================================================================
   [2] TIPOS E TABELAS
============================================================================ */

typedef struct { int x, y; } Cel;
typedef struct { float x, y, dx, dy; int vida; uint32_t cor; } Particula;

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
static const char* letra_poder[N_PODER] = { "E", "I", "X", "W" };

/* Duracao dos poderes em FRAMES (~10s a 60fps) */
#define PODER_FRAMES    600

/* ============================================================================
   [3] ESTADO
============================================================================ */

static Cel g_corpo[MAX_CORPO];
static Cel g_prev[MAX_CORPO];
static int g_len;
static int g_dir_x, g_dir_y;

static int g_fila_dx[2], g_fila_dy[2];
static int g_fila_n;

static bool g_obs[ROWS][COLS];
static int  g_n_obs;

static Cel  g_comida;
static int  g_tipo_comida;
static int  g_comida_timer;
static bool g_especial;

static Cel  g_poder_cel;
static int  g_poder_tipo;
static bool g_poder_no_chao;
static int  g_poder_spawn_timer;

static Particula g_parts[MAX_PARTS];

static int vidas, score, fase, hiscore;
static int combo, combo_max, combo_timer;
static int coletas, meta;
static int poder[N_PODER];

/* --- TIMING POR FRAME (nao usa mais milissegundos) --- */
static float passo_frames;      /* alvo atual, pode ser fracionario */
static int   passo_alvo;        /* arredondado para inteiro */
static int   g_frame_cont;      /* frames desde o ultimo passo */
static float g_interp = 0.0f;

static int tick, msg_timer, shake, flash;
static char msg[64];

static bool pausado = false, mudo = false;
static bool game_over = false, fase_limpa = false;
static bool esperando = true;

static uint32_t rng_state = 20240601u;

/* ============================================================================
   [4] HELPERS MATEMATICOS E DE TEXTO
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

static void Borda(int x, int y, int w, int h, uint32_t cor) {
    if (w <= 0 || h <= 0) return;
    graphics_fill_rect(x,         y,         w, 1, cor);
    graphics_fill_rect(x,         y + h - 1, w, 1, cor);
    graphics_fill_rect(x,         y,         1, h, cor);
    graphics_fill_rect(x + w - 1, y,         1, h, cor);
}

/* Recalcula o alvo inteiro a partir do valor fracionario */
static void Atualizar_Passo_Alvo(void) {
    passo_alvo = (int)(passo_frames + 0.5f);
    if (passo_alvo < PASSO_PISO_ABS) passo_alvo = PASSO_PISO_ABS;
}

/* ============================================================================
   [5] AUDIO — MIXER EM SOFTWARE, SOMENTE EVENTOS
============================================================================ */

#define MIX_FRAMES  24000
#define MIX_TICKS   30
#define SFX_MAX     15000
#define EV_SLOTS    4

enum {
    S_COME = 0, S_DOURADA, S_ESPECIAL, S_MORTE, S_FASE,
    S_GAMEOVER, S_PODER, S_ESCUDO, S_COMBO, S_INICIO,
    N_SFX
};

static int16_t sfx[N_SFX][SFX_MAX] __attribute__((aligned(4096)));
static uint32_t sfx_frames[N_SFX];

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
            case S_ESCUDO:
                n = 6500; break;
            case S_COME: case S_DOURADA: case S_ESPECIAL:
            case S_PODER: case S_COMBO:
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
                case S_COME:
                    freq = 600.0f + 700.0f*t;
                    val = (msin(acc)*0.6f + msin(acc*1.5f)*0.3f + msin(acc*2.5f)*0.1f)
                          * 15000.0f * env;
                    break;
                case S_DOURADA: {
                    int d = (int)(t*4.0f);
                    float mult[] = {1.0f, 1.25f, 1.5f, 2.0f};
                    freq = 700.0f * mult[d > 3 ? 3 : d];
                    float loc = (t*4.0f) - (float)d;
                    val = (msin(acc)*0.7f + msin(acc*2.0f)*0.3f) * 15000.0f * (1.0f-loc*0.4f);
                    break;
                }
                case S_ESPECIAL:
                    freq = 1100.0f + 500.0f*msin(t*30.0f);
                    val = (msin(acc)*0.6f + msin(acc*3.0f)*0.4f) * 13000.0f * env;
                    break;
                case S_MORTE:
                    freq = 460.0f - 420.0f*t;
                    if (freq < 35.0f) freq = 35.0f;
                    val = (msin(acc)*0.7f + (frand()-0.5f)*0.3f) * 18000.0f * env;
                    break;
                case S_FASE: {
                    int d = (int)(t*6.0f);
                    float mult[] = {1.0f, 1.25f, 1.5f, 2.0f, 2.5f, 3.0f};
                    freq = 420.0f * mult[d > 5 ? 5 : d];
                    float loc = (t*6.0f) - (float)d;
                    val = msin(acc) * 15000.0f * (1.0f - loc*0.45f);
                    break;
                }
                case S_GAMEOVER: {
                    int d = (int)(t*4.0f);
                    float mult[] = {1.0f, 0.8f, 0.63f, 0.5f};
                    freq = 380.0f * mult[d > 3 ? 3 : d];
                    float loc = (t*4.0f) - (float)d;
                    val = (msin(acc)*0.7f + msin(acc*0.5f)*0.3f) * 16000.0f * (1.0f-loc*0.4f);
                    break;
                }
                case S_PODER:
                    freq = 500.0f + 900.0f*t;
                    val = msin(acc) * 14000.0f * (1.0f - t*0.55f);
                    break;
                case S_ESCUDO:
                    freq = 750.0f + 250.0f*msin(t*28.0f);
                    val = (msin(acc)*0.7f + msin(acc*2.0f)*0.3f) * 12000.0f * env;
                    break;
                case S_COMBO:
                    freq = 800.0f + 400.0f*msin(t*22.0f);
                    val = (msin(acc)*0.6f + msin(acc*1.5f)*0.4f) * 13000.0f * env;
                    break;
                default: {
                    int d = (int)(t*3.0f);
                    float mult[] = {1.0f, 1.5f, 2.0f};
                    freq = 440.0f * mult[d > 2 ? 2 : d];
                    float loc = (t*3.0f) - (float)d;
                    val = msin(acc) * 14000.0f * (1.0f - loc*0.5f);
                    break;
                }
            }

            acc += (2.0f*M_PI_F*freq) / sr;
            if (acc > 2.0f*M_PI_F) acc -= 2.0f*M_PI_F;
            sfx[s][i] = (int16_t)val;
        }
    }

    for (int i = 0; i < EV_SLOTS; i++) { ev[i].id=-1; ev[i].pos=0; ev[i].prio=0; }
}

static void Tocar(int id, int prio) {
    if (mudo || id < 0 || id >= N_SFX) return;
    if (prio == 0 && ev_cool > 0) return;

    int livre = -1;
    for (int i = 0; i < EV_SLOTS; i++)
        if (ev[i].id < 0) { livre = i; break; }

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

    mix_tick_count = MIX_TICKS;
}

static void Audio_Stop(void) {
    sys_audio_stop();
    audio_rodando = false;
    for (int i = 0; i < EV_SLOTS; i++) { ev[i].id=-1; ev[i].pos=0; ev[i].prio=0; }
    mix_tick_count = MIX_TICKS;
}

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
            if (idx < sfx_frames[ev[s].id])
                v += (float)sfx[ev[s].id][idx] * 0.90f;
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
   [7] GERADOR DE MAPAS PROCEDURAL
============================================================================ */

static bool Zona_Segura(int x, int y) {
    if (y >= 12 && y <= 16 && x >= 4 && x <= 16) return true;
    if (x <= 1 || x >= COLS-2 || y <= 1 || y >= ROWS-2) return true;
    return false;
}

static void Limpar_Map(void) {
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < COLS; c++)
            g_obs[r][c] = false;
    g_n_obs = 0;
}

static void Por_Bloco(int x, int y) {
    if (x < 0 || x >= COLS || y < 0 || y >= ROWS) return;
    if (Zona_Segura(x, y)) return;
    if (g_obs[y][x]) return;
    g_obs[y][x] = true;
    g_n_obs++;
}

static void Por_Linha_H(int x0, int x1, int y) {
    for (int x = x0; x <= x1; x++) Por_Bloco(x, y);
}

static void Gerar_Mapa(int f) {
    Limpar_Map();

    switch (f) {
        case 1:
            break;

        case 2: {
            for (int x = 4; x < COLS-4; x++) {
                if (x != 10 && x != 16 && x != 22) Por_Bloco(x, 4);
                if (x != 10 && x != 16 && x != 22) Por_Bloco(x, ROWS-5);
            }
            for (int y = 4; y < ROWS-4; y++) {
                if (y != 10 && y != 14 && y != 20) Por_Bloco(4, y);
                if (y != 10 && y != 14 && y != 20) Por_Bloco(COLS-5, y);
            }
            break;
        }

        case 3: {
            int cx = COLS/2, cy = ROWS/2;
            for (int x = cx-6; x <= cx+6; x++) {
                Por_Bloco(x, cy-1);
                Por_Bloco(x, cy);
                Por_Bloco(x, cy+1);
            }
            for (int y = cy-6; y <= cy+6; y++) {
                Por_Bloco(cx-1, y);
                Por_Bloco(cx, y);
                Por_Bloco(cx+1, y);
            }
            break;
        }

        case 4: {
            for (int x = 6; x < COLS-4; x += 5) {
                int h = 4 + rand_int(6);
                int y0 = (x % 10 == 1) ? 3 : ROWS - 3 - h;
                for (int y = y0; y < y0 + h; y++) Por_Bloco(x, y);
            }
            break;
        }

        case 5: {
            int cx = COLS/2, cy = ROWS/2;
            for (int d = 0; d < 8; d++) {
                Por_Bloco(cx + d, cy - d);
                Por_Bloco(cx + d, cy + d);
                Por_Bloco(cx - d, cy - d);
                Por_Bloco(cx - d, cy + d);
            }
            for (int d = 0; d < 5; d++) {
                Por_Bloco(cx + 10 + d, cy - d);
                Por_Bloco(cx + 10 + d, cy + d);
                Por_Bloco(cx - 10 - d, cy - d);
                Por_Bloco(cx - 10 - d, cy + d);
            }
            break;
        }

        case 6: {
            for (int y = 5; y < ROWS-3; y += 5) {
                int abertura = 4 + rand_int(8);
                for (int x = 3; x < COLS-3; x++) {
                    if (x >= abertura && x < abertura + 6) continue;
                    Por_Bloco(x, y);
                }
            }
            break;
        }

        case 7: {
            int tw = 4, th = 4;
            for (int dy = 0; dy < th; dy++)
                for (int dx = 0; dx < tw; dx++) {
                    Por_Bloco(3+dx, 3+dy);
                    Por_Bloco(COLS-4-dx, 3+dy);
                    Por_Bloco(3+dx, ROWS-4-dy);
                    Por_Bloco(COLS-4-dx, ROWS-4-dy);
                }
            Por_Linha_H(8, COLS-9, ROWS/2);
            g_obs[ROWS/2][COLS/2] = false;
            g_obs[ROWS/2][COLS/2-1] = false;
            g_obs[ROWS/2][COLS/2+1] = false;
            g_n_obs -= 3;
            break;
        }

        case 8: {
            int n = 30 + rand_int(20);
            for (int i = 0; i < n; i++) {
                int x = 3 + rand_int(COLS-6);
                int y = 3 + rand_int(ROWS-6);
                Por_Bloco(x, y);
                if (frand() < 0.4f) Por_Bloco(x+1, y);
                if (frand() < 0.3f) Por_Bloco(x, y+1);
            }
            break;
        }
    }
}

/* ============================================================================
   [8] SPAWN E INICIALIZACAO
============================================================================ */

static bool Cel_Livre(int x, int y) {
    if (x < 0 || x >= COLS || y < 0 || y >= ROWS) return false;
    if (g_obs[y][x]) return false;
    for (int i = 0; i < g_len; i++)
        if (g_corpo[i].x == x && g_corpo[i].y == y) return false;
    if (g_poder_no_chao && g_poder_cel.x == x && g_poder_cel.y == y) return false;
    return true;
}

static void Spawn_Comida(void) {
    int tent = 0;
    do {
        g_comida.x = rand_int(COLS);
        g_comida.y = rand_int(ROWS);
        tent++;
    } while (!Cel_Livre(g_comida.x, g_comida.y) && tent < 500);

    float r = frand();
    if (r < 0.08f)      g_tipo_comida = C_DOURADA;
    else if (r < 0.18f) g_tipo_comida = C_RAPIDA;
    else if (r < 0.26f) g_tipo_comida = C_LENTA;
    else                g_tipo_comida = C_NORMAL;

    g_especial = (g_tipo_comida != C_NORMAL);
    g_comida_timer = g_especial ? (360 + rand_int(240)) : 0;
}

static void Spawn_Poder(void) {
    int tent = 0;
    do {
        g_poder_cel.x = rand_int(COLS);
        g_poder_cel.y = rand_int(ROWS);
        tent++;
    } while (!Cel_Livre(g_poder_cel.x, g_poder_cel.y) && tent < 300);

    g_poder_tipo = rand_int(N_PODER);
    g_poder_no_chao = true;
    g_poder_spawn_timer = 480;
}

static void Init_Cobra(void) {
    g_len = 4;
    for (int i = 0; i < g_len; i++) {
        g_corpo[i].x = 10 - i;
        g_corpo[i].y = 14;
        g_prev[i] = g_corpo[i];
    }
    g_dir_x = 1; g_dir_y = 0;
    g_fila_n = 0;
    g_frame_cont = 0;
    g_interp = 0.0f;
}

static void Nova_Fase(int f) {
    fase = f;
    Gerar_Mapa(f);
    Init_Cobra();
    Spawn_Comida();
    g_poder_no_chao = false;
    g_poder_spawn_timer = 300 + rand_int(300);

    for (int i = 0; i < N_PODER; i++) poder[i] = 0;
    coletas = 0;
    meta = 10 + f * 2;
    combo = 0;
    combo_timer = 0;

    /* velocidade em FRAMES por celula */
    passo_frames = (float)PASSO_INICIAL - (float)(f - 1) * PASSO_POR_FASE;
    if (passo_frames < PASSO_MINIMO) passo_frames = PASSO_MINIMO;
    Atualizar_Passo_Alvo();

    fase_limpa = false;
    esperando = false;

    char m[64];
    s_copy(m, sizeof(m), "FASE ");
    num_cat(m, sizeof(m), f);
    Msg(m);
}

static void Novo_Jogo(void) {
    vidas = 3; score = 0; combo = 0; combo_max = 0;
    game_over = false; pausado = false;
    shake = 0; flash = 0;
    Nova_Fase(1);
    esperando = true;
    Msg("ESPACO PARA COMECAR");
}

static void Perder_Vida(void) {
    vidas--;
    combo = 0;
    shake = 14; flash = 8;
    for (int i = 0; i < N_PODER; i++) poder[i] = 0;

    float cx = GX + g_corpo[0].x * TILE + TILE*0.5f;
    float cy = GY + g_corpo[0].y * TILE + TILE*0.5f;
    for (int k = 0; k < 20; k++) {
        for (int i = 0; i < MAX_PARTS; i++) {
            if (g_parts[i].vida > 0) continue;
            g_parts[i].x = cx; g_parts[i].y = cy;
            float ang = frand() * 2.0f * M_PI_F;
            float spd = 1.0f + frand() * 3.5f;
            g_parts[i].dx = mcos(ang) * spd;
            g_parts[i].dy = msin(ang) * spd;
            g_parts[i].vida = 14 + rand_int(12);
            g_parts[i].cor = 0x40FF60;
            break;
        }
    }

    if (vidas <= 0) {
        game_over = true;
        Tocar(S_GAMEOVER, 2);
        if (score > hiscore) { hiscore = score; Salvar_Hiscore(); Msg("NOVO RECORDE!"); }
    } else {
        Tocar(S_MORTE, 2);
        Init_Cobra();
        Spawn_Comida();
        g_poder_no_chao = false;
        Msg("VIDA PERDIDA");
    }
}

/* ============================================================================
   [9] LOGICA DO JOGO
============================================================================ */

static void Enfileirar_Dir(int dx, int dy) {
    int ult_dx = g_dir_x, ult_dy = g_dir_y;
    if (g_fila_n > 0) { ult_dx = g_fila_dx[g_fila_n-1]; ult_dy = g_fila_dy[g_fila_n-1]; }
    if (dx == -ult_dx && dy == -ult_dy) return;
    if (dx == ult_dx && dy == ult_dy) return;
    if (g_fila_n >= 2) return;
    g_fila_dx[g_fila_n] = dx;
    g_fila_dy[g_fila_n] = dy;
    g_fila_n++;
}

static void Aplicar_Poder(int tipo) {
    poder[tipo] = PODER_FRAMES;
    Tocar(S_PODER, 1);
    Msg(nome_poder[tipo]);
}

static void Coletar_Comida(void) {
    int pts = pts_comida[g_tipo_comida] * (1 + (fase-1)/2);
    if (poder[P_DOBRO] > 0) pts *= 2;

    combo++;
    combo_timer = 120;
    if (combo > combo_max) combo_max = combo;
    int mult = 1 + combo / 5;
    if (mult > 4) mult = 4;
    pts *= mult;

    score += pts;
    coletas++;

    if (g_len < MAX_CORPO) {
        g_corpo[g_len] = g_corpo[g_len - 1];
        g_prev[g_len] = g_corpo[g_len];
        g_len++;
    }

    switch (g_tipo_comida) {
        case C_DOURADA:
            Tocar(S_DOURADA, 1);
            break;
        case C_RAPIDA:
            /* menos frames por celula = mais rapido */
            passo_frames -= 0.8f;
            if (passo_frames < 2.5f) passo_frames = 2.5f;
            Atualizar_Passo_Alvo();
            Tocar(S_COME, 0);
            break;
        case C_LENTA:
            /* mais frames por celula = mais lento */
            passo_frames += 1.2f;
            if (passo_frames > 12.0f) passo_frames = 12.0f;
            Atualizar_Passo_Alvo();
            Tocar(S_COME, 0);
            break;
        default:
            Tocar(S_COME, 0);
            break;
    }

    if (combo >= 3 && combo % 3 == 0) Tocar(S_COMBO, 1);

    float cx = GX + g_comida.x * TILE + TILE*0.5f;
    float cy = GY + g_comida.y * TILE + TILE*0.5f;
    uint32_t pc = cor_comida[g_tipo_comida];
    for (int k = 0; k < 8; k++) {
        for (int i = 0; i < MAX_PARTS; i++) {
            if (g_parts[i].vida > 0) continue;
            g_parts[i].x = cx; g_parts[i].y = cy;
            float ang = frand() * 2.0f * M_PI_F;
            float spd = 0.8f + frand() * 2.5f;
            g_parts[i].dx = mcos(ang) * spd;
            g_parts[i].dy = msin(ang) * spd;
            g_parts[i].vida = 10 + rand_int(10);
            g_parts[i].cor = pc;
            break;
        }
    }

    if (!g_poder_no_chao && frand() < 0.15f) Spawn_Poder();

    if (coletas >= meta) {
        fase_limpa = true;
        score += 500 + vidas * 150;
        Tocar(S_FASE, 2);
        if (score > hiscore) { hiscore = score; Salvar_Hiscore(); }
        Msg("FASE CONCLUIDA!");
    } else {
        Spawn_Comida();
    }
}

static void Passo_Cobra(void) {
    for (int i = 0; i < g_len; i++) g_prev[i] = g_corpo[i];

    if (g_fila_n > 0) {
        g_dir_x = g_fila_dx[0];
        g_dir_y = g_fila_dy[0];
        for (int i = 0; i < g_fila_n - 1; i++) {
            g_fila_dx[i] = g_fila_dx[i+1];
            g_fila_dy[i] = g_fila_dy[i+1];
        }
        g_fila_n--;
    }

    for (int i = g_len - 1; i > 0; i--) {
        g_corpo[i] = g_corpo[i-1];
    }
    g_corpo[0].x += g_dir_x;
    g_corpo[0].y += g_dir_y;

    if (poder[P_WRAP] > 0) {
        if (g_corpo[0].x < 0) g_corpo[0].x = COLS - 1;
        if (g_corpo[0].x >= COLS) g_corpo[0].x = 0;
        if (g_corpo[0].y < 0) g_corpo[0].y = ROWS - 1;
        if (g_corpo[0].y >= ROWS) g_corpo[0].y = 0;
    }

    int hx = g_corpo[0].x, hy = g_corpo[0].y;
    bool morreu = false;

    if (hx < 0 || hx >= COLS || hy < 0 || hy >= ROWS) {
        if (poder[P_WRAP] <= 0) morreu = true;
    }

    if (!morreu && hx >= 0 && hx < COLS && hy >= 0 && hy < ROWS) {
        if (g_obs[hy][hx]) {
            if (poder[P_ESCUDO] > 0) {
                poder[P_ESCUDO] = 0;
                Tocar(S_ESCUDO, 1);
                Msg("ESCUDO ABSORVEU!");
                g_corpo[0].x -= g_dir_x;
                g_corpo[0].y -= g_dir_y;
                for (int i = 0; i < g_len - 1; i++) g_corpo[i] = g_corpo[i+1];
                return;
            }
            morreu = true;
        }
    }

    if (!morreu) {
        for (int i = 1; i < g_len; i++) {
            if (g_corpo[i].x == hx && g_corpo[i].y == hy) {
                if (poder[P_ESCUDO] > 0) {
                    poder[P_ESCUDO] = 0;
                    Tocar(S_ESCUDO, 1);
                    Msg("ESCUDO ABSORVEU!");
                    g_corpo[0].x -= g_dir_x;
                    g_corpo[0].y -= g_dir_y;
                    for (int i = 0; i < g_len - 1; i++) g_corpo[i] = g_corpo[i+1];
                    return;
                }
                morreu = true;
                break;
            }
        }
    }

    if (morreu) { Perder_Vida(); return; }

    if (hx == g_comida.x && hy == g_comida.y) {
        Coletar_Comida();
    }

    if (g_poder_no_chao && hx == g_poder_cel.x && hy == g_poder_cel.y) {
        g_poder_no_chao = false;
        Aplicar_Poder(g_poder_tipo);
    }
}

static void Update_Parts(void) {
    for (int i = 0; i < MAX_PARTS; i++) {
        Particula* p = &g_parts[i];
        if (p->vida <= 0) continue;
        p->x += p->dx; p->y += p->dy;
        p->dy += 0.12f; p->dx *= 0.98f;
        p->vida--;
    }
}

/* [FIX] Sem parametro dt: tudo avanca por FRAME, como no Arkanoid.
   Isso torna a velocidade independente da frequencia do PIT. */
static void Update_Game(void) {
    tick++;
    Audio_Tick();
    if (msg_timer > 0) msg_timer--;
    if (shake > 0) shake--;
    if (flash > 0) flash--;
    if (combo_timer > 0) { combo_timer--; if (combo_timer == 0) combo = 0; }

    for (int i = 0; i < N_PODER; i++)
        if (poder[i] > 0) poder[i]--;

    if (g_comida_timer > 0) {
        g_comida_timer--;
        if (g_comida_timer == 0) Spawn_Comida();
    }

    if (g_poder_no_chao) {
        g_poder_spawn_timer--;
        if (g_poder_spawn_timer <= 0) g_poder_no_chao = false;
    } else {
        g_poder_spawn_timer--;
        if (g_poder_spawn_timer <= 0 && frand() < 0.3f) Spawn_Poder();
    }

    if (poder[P_IMA] > 0 && tick % 30 == 0) {
        int dx = g_corpo[0].x - g_comida.x;
        int dy = g_corpo[0].y - g_comida.y;
        if (dx > 0 && Cel_Livre(g_comida.x + 1, g_comida.y)) g_comida.x++;
        else if (dx < 0 && Cel_Livre(g_comida.x - 1, g_comida.y)) g_comida.x--;
        else if (dy > 0 && Cel_Livre(g_comida.x, g_comida.y + 1)) g_comida.y++;
        else if (dy < 0 && Cel_Livre(g_comida.x, g_comida.y - 1)) g_comida.y--;
    }

    Update_Parts();

    if (pausado || game_over || fase_limpa || esperando) return;

    /* cobra longa acelera um pouco: reduz o alvo em 1 frame a cada
       40 celulas de comprimento, com piso absoluto */
    int alvo = passo_alvo - ((g_len - 4) / 40);
    if (alvo < PASSO_PISO_ABS) alvo = PASSO_PISO_ABS;

    g_frame_cont++;
    if (g_frame_cont >= alvo) {
        g_frame_cont = 0;
        Passo_Cobra();
    }

    g_interp = (float)g_frame_cont / (float)alvo;
    if (g_interp > 1.0f) g_interp = 1.0f;
}

/* ============================================================================
   [10] RENDER
============================================================================ */

static void Render_Painel(void) {
    graphics_fill_rect(PX, PY, PW, GH, 0x101828);
    Borda(PX, PY, PW, GH, 0x405070);

    int y = PY + 12;
    char b[80];

    sys_draw_string(PX + 12, y, "SNAKE", 0x40FF80, 1); y += 14;
    sys_draw_string(PX + 12, y, "LBF v2.2", 0x607090, 1); y += 22;

    sys_draw_string(PX + 12, y, "PONTOS", 0x8090A0, 1); y += 12;
    b[0]='\0'; num_cat(b, sizeof(b), score);
    sys_draw_string(PX + 12, y, b, 0xFFFFFF, 1); y += 20;

    sys_draw_string(PX + 12, y, "RECORDE", 0x8090A0, 1); y += 12;
    b[0]='\0'; num_cat(b, sizeof(b), hiscore);
    sys_draw_string(PX + 12, y, b, 0xFFD700, 1); y += 20;

    sys_draw_string(PX + 12, y, "FASE", 0x8090A0, 1); y += 12;
    b[0]='\0'; num_cat(b, sizeof(b), fase);
    s_cat(b, sizeof(b), " / "); num_cat(b, sizeof(b), N_FASES);
    sys_draw_string(PX + 12, y, b, 0x40D0FF, 1); y += 20;

    sys_draw_string(PX + 12, y, "VIDAS", 0x8090A0, 1); y += 14;
    for (int i = 0; i < vidas && i < 9; i++) {
        int nx = PX + 12 + i * 14;
        graphics_fill_rect(nx + 4, y, 3, 3, 0x40FF60);
        graphics_fill_rect(nx, y + 3, 11, 4, 0x40FF60);
    }
    y += 18;

    sys_draw_string(PX + 12, y, "COMBO", 0x8090A0, 1); y += 12;
    b[0]='\0'; num_cat(b, sizeof(b), combo);
    if (combo >= 3) {
        int m = 1 + combo/5; if (m > 4) m = 4;
        s_cat(b, sizeof(b), "  x"); num_cat(b, sizeof(b), m);
    }
    sys_draw_string(PX + 12, y, b, combo >= 3 ? 0xFF8000 : 0xC0C0C0, 1); y += 20;

    sys_draw_string(PX + 12, y, "TAMANHO", 0x8090A0, 1); y += 12;
    b[0]='\0'; num_cat(b, sizeof(b), g_len);
    sys_draw_string(PX + 12, y, b, 0xC0C0C0, 1); y += 16;

    graphics_fill_rect(PX + 12, y, PW - 24, 6, 0x203040);
    if (meta > 0) {
        int w = (PW - 24) * coletas / meta;
        if (w > PW - 24) w = PW - 24;
        graphics_fill_rect(PX + 12, y, w, 6, 0x40FF80);
    }
    b[0]='\0'; num_cat(b, sizeof(b), coletas);
    s_cat(b, sizeof(b), "/"); num_cat(b, sizeof(b), meta);
    sys_draw_string(PX + 12, y + 10, b, 0x8090A0, 1);
    y += 28;

    sys_draw_string(PX + 12, y, "PODERES", 0x8090A0, 1); y += 14;
    int algum = 0;
    for (int i = 0; i < N_PODER; i++) {
        if (poder[i] <= 0) continue;
        algum = 1;
        graphics_fill_rect(PX + 12, y, 10, 9, cor_poder[i]);
        sys_draw_string(PX + 14, y + 1, letra_poder[i], 0x000000, 1);
        sys_draw_string(PX + 28, y + 1, nome_poder[i], cor_poder[i], 1);
        int w = (PW - 40) * poder[i] / PODER_FRAMES;
        graphics_fill_rect(PX + 28, y + 10, w, 2, cor_poder[i]);
        y += 16;
    }
    if (!algum) { sys_draw_string(PX + 12, y, "(nenhum)", 0x506070, 1); y += 14; }
    y += 8;

    sys_draw_string(PX + 12, y, "COMIDAS", 0x8090A0, 1); y += 14;
    for (int i = 0; i < N_COMIDA; i++) {
        graphics_fill_rect(PX + 12, y + 1, 8, 8, cor_comida[i]);
        b[0]='\0'; num_cat(b, sizeof(b), pts_comida[i]);
        s_cat(b, sizeof(b), " pts");
        char linha[48];
        s_copy(linha, sizeof(linha), nome_comida[i]);
        s_cat(linha, sizeof(linha), "  ");
        s_cat(linha, sizeof(linha), b);
        sys_draw_string(PX + 26, y + 1, linha, 0x90A0B0, 1);
        y += 12;
    }
    y += 8;

    sys_draw_string(PX + 12, y, "WASD / setas", 0x607080, 1); y += 12;
    sys_draw_string(PX + 12, y, "Mouse guia", 0x607080, 1); y += 12;
    sys_draw_string(PX + 12, y, "ESPACO inicia", 0x607080, 1); y += 12;
    sys_draw_string(PX + 12, y, "P pause  M som", 0x607080, 1); y += 12;
    sys_draw_string(PX + 12, y, "R reiniciar", 0x607080, 1); y += 14;
    sys_draw_string(PX + 12, y, mudo ? "SOM: OFF" : "SOM: ON",
                    mudo ? 0x804040 : 0x40A060, 1);
}

static void Render_Game(void) {
    int sx = 0, sy = 0;
    if (shake > 0) {
        sx = (int)((frand() - 0.5f) * (float)shake * 0.6f);
        sy = (int)((frand() - 0.5f) * (float)shake * 0.6f);
    }

    for (int i = 0; i < 8; i++) {
        uint32_t c = 0x040810 + (uint32_t)(i * 2) * 0x010102;
        graphics_fill_rect(GX, GY + i * (GH / 8), GW, GH / 8, c);
    }

    for (int x = 0; x <= COLS; x++)
        graphics_fill_rect(GX + x * TILE, GY, 1, GH, 0x0A1020);
    for (int y = 0; y <= ROWS; y++)
        graphics_fill_rect(GX, GY + y * TILE, GW, 1, 0x0A1020);

    Borda(GX - 2, GY - 2, GW + 4, GH + 4, 0x506890);
    Borda(GX - 1, GY - 1, GW + 2, GH + 2, 0x283848);

    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < COLS; c++) {
            if (!g_obs[r][c]) continue;
            int bx = GX + c * TILE + sx;
            int by = GY + r * TILE + sy;
            graphics_fill_rect(bx + 1, by + 1, TILE - 2, TILE - 2, 0x405878);
            graphics_fill_rect(bx + 1, by + 1, TILE - 2, 2, 0x607898);
            graphics_fill_rect(bx + 1, by + TILE - 3, TILE - 2, 2, 0x283848);
        }

    {
        int fx = GX + g_comida.x * TILE + sx;
        int fy = GY + g_comida.y * TILE + sy;
        uint32_t cc = cor_comida[g_tipo_comida];

        bool visivel = true;
        if (g_comida_timer > 0 && g_comida_timer < 90)
            visivel = ((tick / 6) % 2 == 0);

        if (visivel) {
            float pulso = 1.0f + 0.15f * msin((float)tick * 0.15f);
            int half = (int)(TILE * 0.5f * pulso);
            int cx = fx + TILE/2, cy = fy + TILE/2;
            graphics_fill_rect(cx - half, cy - half, half*2, half*2, cc);
            graphics_fill_rect(cx - half + 2, cy - half + 2, half*2 - 4, 3,
                               Shade(cc, 60));
            graphics_fill_rect(cx - 2, cy - 2, 4, 4, Shade(cc, 80));
        }
    }

    if (g_poder_no_chao) {
        bool vis = (g_poder_spawn_timer > 90) || ((tick / 5) % 2 == 0);
        if (vis) {
            int px = GX + g_poder_cel.x * TILE + sx;
            int py = GY + g_poder_cel.y * TILE + sy;
            uint32_t pc = cor_poder[g_poder_tipo];
            graphics_fill_rect(px + 2, py + 2, TILE - 4, TILE - 4, pc);
            Borda(px + 1, py + 1, TILE - 2, TILE - 2, Shade(pc, 60));
            sys_draw_string(px + 6, py + 5, letra_poder[g_poder_tipo], 0x000000, 1);
        }
    }

    for (int i = g_len - 1; i >= 0; i--) {
        float ix = (float)g_prev[i].x + ((float)g_corpo[i].x - (float)g_prev[i].x) * g_interp;
        float iy = (float)g_prev[i].y + ((float)g_corpo[i].y - (float)g_prev[i].y) * g_interp;

        if (g_corpo[i].x - g_prev[i].x > COLS/2 || g_prev[i].x - g_corpo[i].x > COLS/2)
            ix = (float)g_corpo[i].x;
        if (g_corpo[i].y - g_prev[i].y > ROWS/2 || g_prev[i].y - g_corpo[i].y > ROWS/2)
            iy = (float)g_corpo[i].y;

        int bx = GX + (int)(ix * TILE) + sx;
        int by = GY + (int)(iy * TILE) + sy;

        if (i == 0) {
            uint32_t hc = game_over ? 0x606060 :
                          (poder[P_ESCUDO] > 0) ? 0x40A0E0 : 0x40FF60;
            graphics_fill_rect(bx + 1, by + 1, TILE - 2, TILE - 2, hc);
            graphics_fill_rect(bx + 2, by + 2, TILE - 4, 3, Shade(hc, 50));

            int ex1, ey1, ex2, ey2;
            if (g_dir_x == 1)       { ex1=bx+12; ey1=by+4;  ex2=bx+12; ey2=by+12; }
            else if (g_dir_x == -1) { ex1=bx+4;  ey1=by+4;  ex2=bx+4;  ey2=by+12; }
            else if (g_dir_y == -1) { ex1=bx+4;  ey1=by+4;  ex2=bx+12; ey2=by+4; }
            else                    { ex1=bx+4;  ey1=by+12; ex2=bx+12; ey2=by+12; }
            graphics_fill_rect(ex1, ey1, 4, 4, 0xFFFFFF);
            graphics_fill_rect(ex2, ey2, 4, 4, 0xFFFFFF);
            graphics_fill_rect(ex1+1, ey1+1, 2, 2, 0x000000);
            graphics_fill_rect(ex2+1, ey2+1, 2, 2, 0x000000);

            if (!game_over && (tick / 8) % 3 != 0) {
                uint32_t lc = 0xFF4060;
                if (g_dir_x == 1)      graphics_fill_rect(bx+TILE-1, by+8, 4, 2, lc);
                else if (g_dir_x == -1) graphics_fill_rect(bx-3, by+8, 4, 2, lc);
                else if (g_dir_y == -1) graphics_fill_rect(bx+8, by-3, 2, 4, lc);
                else                   graphics_fill_rect(bx+8, by+TILE-1, 2, 4, lc);
            }
        } else {
            float frac = (float)i / (float)g_len;
            int pad = 1 + (int)(frac * 3.0f);
            int sz = TILE - pad * 2;
            if (sz < 4) sz = 4;

            uint32_t bc = game_over ? Shade(0x606060, -(int)(frac * 40.0f))
                                    : Shade(0x30CC50, -(int)(frac * 60.0f));
            if (poder[P_ESCUDO] > 0) bc = Shade(bc, -20);

            graphics_fill_rect(bx + pad, by + pad, sz, sz, bc);

            if (sz > 6)
                graphics_fill_rect(bx + pad + 1, by + pad + 1, sz - 2, 2,
                                   Shade(bc, 40));

            if (i % 3 == 0 && sz > 8)
                graphics_fill_rect(bx + pad + sz/2 - 1, by + pad + sz/2 - 1,
                                   3, 3, Shade(bc, -30));
        }
    }

    for (int i = 0; i < MAX_PARTS; i++) {
        Particula* p = &g_parts[i];
        if (p->vida <= 0) continue;
        int sz = p->vida > 10 ? 3 : 2;
        graphics_fill_rect((int)p->x + sx, (int)p->y + sy, sz, sz, p->cor);
    }

    if (msg_timer > 0) {
        int tw = (int)strlen(msg) * 8;
        int mx = GX + (GW - tw)/2;
        graphics_fill_rect(mx - 8, GY + 8, tw + 16, 16, 0x000000);
        sys_draw_string(mx, GY + 12, msg, 0xFFD700, 1);
    }

    if (esperando && !game_over) {
        graphics_fill_rect(GX+GW/2-140, GY+GH/2-40, 280, 80, 0x102040);
        Borda(GX+GW/2-140, GY+GH/2-40, 280, 80, 0x4080D0);
        sys_draw_string(GX+GW/2-80, GY+GH/2-24, "SNAKE LBF v2.2", 0x40FF80, 1);
        sys_draw_string(GX+GW/2-100, GY+GH/2+4, "ESPACO para comecar", 0xFFFF00, 1);
    } else if (pausado) {
        graphics_fill_rect(GX+GW/2-110, GY+GH/2-30, 220, 60, 0x102040);
        Borda(GX+GW/2-110, GY+GH/2-30, 220, 60, 0x4080D0);
        sys_draw_string(GX+GW/2-28, GY+GH/2-16, "PAUSADO", 0xFFFFFF, 1);
        sys_draw_string(GX+GW/2-64, GY+GH/2+6, "P para continuar", 0xFFD700, 1);
    } else if (game_over) {
        graphics_fill_rect(GX+GW/2-160, GY+GH/2-55, 320, 110, 0x301010);
        Borda(GX+GW/2-160, GY+GH/2-55, 320, 110, 0xA03030);
        sys_draw_string(GX+GW/2-40, GY+GH/2-40, "GAME OVER", 0xFFFFFF, 1);
        char b[64];
        s_copy(b, sizeof(b), "PONTOS: "); num_cat(b, sizeof(b), score);
        sys_draw_string(GX+GW/2-60, GY+GH/2-14, b, 0xFFD700, 1);
        s_copy(b, sizeof(b), "TAMANHO MAX: "); num_cat(b, sizeof(b), g_len);
        sys_draw_string(GX+GW/2-80, GY+GH/2+2, b, 0xC0C0C0, 1);
        s_copy(b, sizeof(b), "COMBO MAX: "); num_cat(b, sizeof(b), combo_max);
        sys_draw_string(GX+GW/2-68, GY+GH/2+18, b, 0xC0C0C0, 1);
        sys_draw_string(GX+GW/2-108, GY+GH/2+38, "ESPACO ou R para recomecar", 0xFFFF00, 1);
    } else if (fase_limpa) {
        graphics_fill_rect(GX+GW/2-170, GY+GH/2-55, 340, 110, 0x103010);
        Borda(GX+GW/2-170, GY+GH/2-55, 340, 110, 0x30A030);
        char b[64];
        if (fase >= N_FASES) {
            sys_draw_string(GX+GW/2-56, GY+GH/2-40, "JOGO COMPLETO!", 0xFFFFFF, 1);
            s_copy(b, sizeof(b), "TOTAL: "); num_cat(b, sizeof(b), score);
            sys_draw_string(GX+GW/2-56, GY+GH/2-12, b, 0xFFD700, 1);
            sys_draw_string(GX+GW/2-100, GY+GH/2+24, "ESPACO para jogar de novo", 0xFFFF00, 1);
        } else {
            sys_draw_string(GX+GW/2-56, GY+GH/2-40, "FASE CONCLUIDA", 0xFFFFFF, 1);
            s_copy(b, sizeof(b), "BONUS: ");
            num_cat(b, sizeof(b), 500 + vidas*150);
            sys_draw_string(GX+GW/2-56, GY+GH/2-12, b, 0xFFD700, 1);
            sys_draw_string(GX+GW/2-108, GY+GH/2+24, "ESPACO para a proxima fase", 0xFFFF00, 1);
        }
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
   [11] IPC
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
    if (b0) memset(b0, 0, WIN_W * WIN_H * 4);
    if (b1) memset(b1, 0, WIN_W * WIN_H * 4);
    IPC_WINDOW_LIST[my_app_slot].is_active = 0;
    sys_sleep(50);
}

/* ============================================================================
   [12] ENTRADA
============================================================================ */

static void Tratar_Tecla(unsigned char k) {
    if (k == 0) return;

    if (k == 'w' || k == 'W' || k == K_UP)    { Enfileirar_Dir(0, -1); return; }
    if (k == 's' || k == 'S' || k == K_DOWN)  { Enfileirar_Dir(0,  1); return; }
    if (k == 'a' || k == 'A' || k == K_LEFT)  { Enfileirar_Dir(-1, 0); return; }
    if (k == 'd' || k == 'D' || k == K_RIGHT) { Enfileirar_Dir( 1, 0); return; }

    if (k == ' ') {
        if (game_over) { Audio_Stop(); Novo_Jogo(); return; }
        if (fase_limpa) {
            Audio_Stop();
            if (fase >= N_FASES) Novo_Jogo();
            else Nova_Fase(fase + 1);
            return;
        }
        if (esperando) {
            esperando = false;
            Tocar(S_INICIO, 1);
            Msg("VAI!");
            return;
        }
        pausado = !pausado;
        if (pausado) Audio_Stop();
        Msg(pausado ? "PAUSADO" : "CONTINUANDO");
        return;
    }

    if (k == 'p' || k == 'P') {
        if (!game_over && !fase_limpa && !esperando) {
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
}

/* ============================================================================
   [13] MAIN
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

                if (rx >= GX && rx < GX + GW && ry >= GY && ry < GY + GH) {
                    if (esperando) {
                        esperando = false;
                        Tocar(S_INICIO, 1);
                        Msg("VAI!");
                    } else if (!pausado && !game_over && !fase_limpa) {
                        int cx = GX + g_corpo[0].x * TILE + TILE/2;
                        int cy = GY + g_corpo[0].y * TILE + TILE/2;
                        int ddx = rx - cx, ddy = ry - cy;
                        if (ddx > 0 && ddx > (ddy > 0 ? ddy : -ddy))
                            Enfileirar_Dir(1, 0);
                        else if (ddx < 0 && -ddx > (ddy > 0 ? ddy : -ddy))
                            Enfileirar_Dir(-1, 0);
                        else if (ddy > 0)
                            Enfileirar_Dir(0, 1);
                        else
                            Enfileirar_Dir(0, -1);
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
