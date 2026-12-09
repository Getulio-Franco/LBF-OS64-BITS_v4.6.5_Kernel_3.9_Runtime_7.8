/* ============================================================================
   SPACE INVADERS LBF v2.3 - com MIXER DE AUDIO
   
   [FIX v2.3] AUDIO MIXADO EM SOFTWARE. O AC97 tem UM canal: cada
   sys_audio_play REINICIA o DMA e corta o som anterior. Por isso so
   alguns efeitos tocavam — os outros se anulavam.
   
   Mesma tecnica validada no Top Gear v1.5 e no app "Teste Mixagem AC97":
   somar as camadas num buffer unico e tocar esse buffer sai LIMPO.
   
     - Buffer de 24000 frames (0,5s a 48kHz)
     - Camada MARCHA: os 4 tons graves dos aliens, sincronizados com o
       passo, gerados por fase acumulada. E o "motor" deste jogo.
     - Camada AMBIENTE: zumbido grave continuo da nave, bem baixo.
     - Camadas EVENTO: tiro, morte de alien, barreira, UFO, power-up,
       hit na nave... ate 4 simultaneos, somados com clamp.
     - Reenvio so quando o buffer acaba (~30 ticks), com stop antes.
   
   Resultado: marcha + tiro juntos, marcha + explosao juntos, etc.
   
   [v2.2] Bordas via Borda() — graphics_draw_rect PREENCHE no SDK
   [v2.1] Fundo da arena em 8 FAIXAS
   
   RECURSOS
   - 8 ondas com formacoes diferentes
   - 4 tipos de alien, sprites 11x8 com 2 frames de animacao
   - Marcha sincronizada: acelera conforme morrem, som acompanha o passo
   - UFO com bonus variavel e bomba
   - 4 barreiras destrutiveis bloco a bloco
   - 6 power-ups: duplo, triplo, rapido, escudo, vida, bonus
   - Combo, high score em INVADERS.DAT, particulas, shake
   
   CONTROLES
     A/D ou setas    mover nave
     Mouse           mover nave (arrastar na arena)
     ESPACO / W      atirar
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

#define APP_TITLE   "Space Invaders LBF v2.3"

#define WIN_W       900
#define WIN_H       680

#define GX          20
#define GY          60
#define GW          640
#define GH          560

#define PX          (GX + GW + 20)
#define PY          GY
#define PW          (WIN_W - PX - 20)

#define AROWS       7
#define ACOLS       11
#define AW          30
#define AH          22
#define CELL_W      42
#define CELL_H      32
#define GRID_X0     (GX + (GW - ACOLS * CELL_W) / 2)
#define GRID_Y0     (GY + 60)

#define NAVE_W      34
#define NAVE_H      16
#define NAVE_Y      (GY + GH - 46)

#define MAX_TIROS   6
#define MAX_BOMBAS  14
#define MAX_DROPS   8
#define MAX_PARTS   140
#define MAX_ESTRELAS 70

#define N_ONDAS     8

#define N_BARREIRAS 4
#define BAR_CX      11
#define BAR_CY      6
#define BAR_BLK     5

#define HS_FILE     "INVADERS.DAT"

#define K_LEFT      19
#define K_RIGHT     20
#define K_ESC       27

#define M_PI_F      3.14159265358979f

int my_app_slot = -1;
TGUIEnvironment MyApp;

/* ============================================================================
   [2] SPRITES
============================================================================ */

static const char* spr_alien[4][2][8] = {
    {
        { "...#####...", "..#######..", ".#########.", "##.##.##.##",
          "###########", "..##...##..", ".##.###.##.", "##.......##" },
        { "...#####...", "..#######..", ".#########.", "##.##.##.##",
          "###########", ".###...###.", "##..#.#..##", "..##...##.." }
    },
    {
        { "..#.....#..", "...#...#...", "..#######..", ".##.###.##.",
          "###########", "#.#######.#", "#.#.....#.#", "...##.##..." },
        { "..#.....#..", "#..#...#..#", "#.#######.#", "###.###.###",
          "###########", ".#########.", "..#.....#..", ".#.......#." }
    },
    {
        { "....###....", ".#########.", "###########", "###..#..###",
          "###########", "...##.##...", "..##.#.##..", "##.......##" },
        { "....###....", ".#########.", "###########", "###..#..###",
          "###########", "..###.###..", ".##.....##.", "..##...##.." }
    },
    {
        { ".#.......#.", "..#.###.#..", ".#########.", "##.#####.##",
          "###########", "#.#.#.#.#.#", "..#######..", ".#..#.#..#." },
        { ".#.......#.", "#.#.###.#.#", ".#########.", "##.#####.##",
          "###########", ".#.#.#.#.#.", "..#######..", "#.#..#..#.#" }
    }
};

static const uint32_t cor_tipo[4] = { 0xFF4070, 0xFFA030, 0x40D0FF, 0xC060FF };
static const int pontos_tipo[4] = { 40, 30, 20, 60 };

static const char* spr_nave[8] = {
    "........#........",
    ".......###.......",
    ".......###.......",
    "..#############..",
    ".###############.",
    "#################",
    "#################",
    "##.###########.##"
};

static const char* spr_ufo[7] = {
    ".....######.....",
    "...##########...",
    "..############..",
    ".##.##.##.##.##.",
    "################",
    "..###..##..###..",
    "...#........#..."
};

/* ============================================================================
   [3] TIPOS
============================================================================ */

typedef struct { bool vivo; int tipo; bool especial; int hp; } Alien;
typedef struct { float x, y; bool ativo; int tipo; } Tiro;
typedef struct { float x, y, dy; bool ativo; int estilo; float zig; } Bomba;
typedef struct { float x, y; int tipo; bool ativo; } Drop;
typedef struct { float x, y, dx, dy; int vida; uint32_t cor; } Particula;
typedef struct { float x, y; int vel; uint32_t cor; } Estrela;

#define PU_DUPLO    0
#define PU_RAPIDO   1
#define PU_ESCUDO   2
#define PU_VIDA     3
#define PU_BONUS    4
#define PU_TRIPLO   5
#define N_PU        6

static const char* pu_nome[N_PU] = {
    "TIRO DUPLO", "TIRO RAPIDO", "ESCUDO", "VIDA +1", "BONUS", "TIRO TRIPLO"
};
static const char* pu_letra[N_PU] = { "D","R","S","V","B","T" };
static const uint32_t pu_cor[N_PU] = {
    0x40C060, 0xFFD040, 0x40A0E0, 0xFF4080, 0xFFD700, 0xC060FF
};

/* ============================================================================
   [4] ESTADO
============================================================================ */

static Alien g_aliens[AROWS][ACOLS];
static Tiro  g_tiros[MAX_TIROS];
static Bomba g_bombas[MAX_BOMBAS];
static Drop  g_drops[MAX_DROPS];
static Particula g_parts[MAX_PARTS];
static Estrela g_estrelas[MAX_ESTRELAS];
static int   g_barreira[N_BARREIRAS][BAR_CY][BAR_CX];
static int   g_bar_x[N_BARREIRAS];
static int   g_bar_y;

static float nave_x, nave_alvo;
static bool  usa_mouse = false;

static int vidas, score, onda, hiscore;
static int combo, combo_max;
static int aliens_vivos, aliens_total;

static float grid_x, grid_y;
static int   grid_dir;
static int   march_timer, march_interval, march_frame, march_som;

static bool  ufo_ativo;
static float ufo_x;
static int   ufo_dir, ufo_timer, ufo_bonus;

static bool  escudo;
static int   escudo_hp;
static bool  tiro_duplo, tiro_triplo, tiro_rapido;
static int   poder_timer, tiro_cool;

static bool pausado = false, mudo = false;
static bool game_over = false, onda_limpa = false, invasao = false;

static int tick = 0, msg_timer = 0, shake = 0;
static char msg[64] = "";

static bool key_esq = false, key_dir = false, key_tiro = false;
static int  key_esq_hold = 0, key_dir_hold = 0, key_tiro_hold = 0;

/* ============================================================================
   [5] HELPERS GRAFICOS E DE TEXTO
============================================================================ */

static void Borda(int x, int y, int w, int h, uint32_t cor) {
    if (w <= 0 || h <= 0) return;
    graphics_fill_rect(x,         y,         w, 1, cor);
    graphics_fill_rect(x,         y + h - 1, w, 1, cor);
    graphics_fill_rect(x,         y,         1, h, cor);
    graphics_fill_rect(x + w - 1, y,         1, h, cor);
}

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

static uint32_t Shade(uint32_t c, int d) {
    int r = (int)((c>>16)&0xFF)+d, g = (int)((c>>8)&0xFF)+d, b = (int)(c&0xFF)+d;
    if (r<0) r=0; if (r>255) r=255;
    if (g<0) g=0; if (g>255) g=255;
    if (b<0) b=0; if (b>255) b=255;
    return ((uint32_t)r<<16)|((uint32_t)g<<8)|(uint32_t)b;
}

static void Draw_Sprite(const char** linhas, int nl, int nc,
                        int x, int y, int px, uint32_t cor) {
    for (int r = 0; r < nl; r++) {
        const char* L = linhas[r];
        int c = 0;
        while (c < nc) {
            if (L[c] != '#') { c++; continue; }
            int ini = c;
            while (c < nc && L[c] == '#') c++;
            graphics_fill_rect(x + ini*px, y + r*px, (c-ini)*px, px, cor);
        }
    }
}

static float msin(float x) {
    while (x >  M_PI_F) x -= 2.0f * M_PI_F;
    while (x < -M_PI_F) x += 2.0f * M_PI_F;
    float x2 = x*x, x3 = x*x2, x5 = x3*x2, x7 = x5*x2;
    return x - x3/6.0f + x5/120.0f - x7/5040.0f;
}
static float mcos(float x) { return msin(x + M_PI_F * 0.5f); }

static uint32_t rng_state = 987654321u;
static float frand(void) {
    rng_state = rng_state * 1103515245u + 12345u;
    return (float)((rng_state >> 16) & 0x7FFF) / 32767.0f;
}
static int rand_int(int n) {
    if (n <= 0) return 0;
    return (int)(frand() * (float)n) % n;
}

/* ============================================================================
   [6] AUDIO — MIXER EM SOFTWARE
   
   O AC97 tem um canal: cada sys_audio_play reinicia o DMA. Portanto
   NUNCA chamamos play para um evento isolado — cortaria a marcha.
   
     1. Efeitos gerados uma vez no boot (MONO, para mixar)
     2. Tocar() apenas REGISTRA o evento num slot livre
     3. Audio_Tick regenera o buffer quando ele acaba:
          camada MARCHA (continua, fase acumulada)
        + camada AMBIENTE (zumbido da nave)
        + ate 4 EVENTOS somados
     4. stop + play do buffer mixado
   
   A fase da marcha nao zera entre buffers, entao emenda suave.
============================================================================ */

#define MIX_FRAMES  24000        /* 0,5s a 48kHz */
#define MIX_TICKS   30           /* 24000 / 800 frames por tick */
#define SFX_MAX     15000
#define EV_SLOTS    4            /* eventos simultaneos */

enum {
    S_TIRO = 0, S_TIRO_RAP, S_ALIEN_MORRE, S_ELITE_MORRE, S_BARREIRA,
    S_NAVE_HIT, S_UFO, S_UFO_MORRE, S_POWERUP, S_ONDA, S_GAMEOVER,
    S_ESCUDO, S_BOMBA,
    N_SFX
};

/* Efeitos MONO pre-gerados */
static int16_t sfx[N_SFX][SFX_MAX] __attribute__((aligned(4096)));
static uint32_t sfx_frames[N_SFX];

/* Buffer de saida stereo mixado */
static int16_t g_mix[MIX_FRAMES*2] __attribute__((aligned(4096)));

/* Slots de eventos ativos */
typedef struct {
    int      id;
    uint32_t pos;
    int      prio;
} EvSlot;
static EvSlot ev[EV_SLOTS];
static int ev_cool = 0;

/* Fases das camadas continuas */
static float mar_f1=0.0f, mar_f2=0.0f;   /* marcha dos aliens */
static float amb_f1=0.0f, amb_f2=0.0f;   /* ambiente da nave */

static int  mix_tick_count = MIX_TICKS;
static bool audio_rodando = false;

/* Passo da marcha em frames de audio, derivado do march_interval.
   Cada passo do alien dura march_interval ticks de jogo = *800 frames. */
static uint32_t march_step_frames = 27200;
static uint32_t march_cursor = 0;        /* posicao dentro do passo atual */

static void Gerar_SFX(void) {
    const float sr = 48000.0f;

    for (int s = 0; s < N_SFX; s++) {
        int n;
        switch (s) {
            case S_TIRO: case S_TIRO_RAP: case S_BARREIRA:
            case S_ESCUDO: case S_BOMBA:
                n = 6500; break;
            case S_ALIEN_MORRE: case S_ELITE_MORRE: case S_POWERUP:
            case S_UFO_MORRE: case S_UFO:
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
                case S_TIRO:
                    freq = 1400.0f - 1000.0f*t;
                    if (freq < 90.0f) freq = 90.0f;
                    val = (msin(acc)*0.75f + msin(acc*2.5f)*0.25f) * 13000.0f * env*env;
                    break;
                case S_TIRO_RAP:
                    freq = 1900.0f - 1400.0f*t;
                    val = (msin(acc)*0.6f + msin(acc*3.0f)*0.4f) * 11000.0f * env*env;
                    break;
                case S_ALIEN_MORRE:
                    freq = 1300.0f - 900.0f*t;
                    val = (msin(acc)*0.6f + (frand()-0.5f)*0.4f) * 14000.0f * env;
                    break;
                case S_ELITE_MORRE:
                    freq = 900.0f - 600.0f*t;
                    val = (msin(acc)*0.5f + msin(acc*1.5f)*0.3f + (frand()-0.5f)*0.2f)
                          * 15000.0f * env;
                    break;
                case S_BARREIRA:
                    freq = 240.0f - 150.0f*t;
                    val = (msin(acc)*0.6f + (frand()-0.5f)*0.4f) * 11000.0f * env*env;
                    break;
                case S_ESCUDO:
                    freq = 700.0f + 300.0f*msin(t*30.0f);
                    val = (msin(acc)*0.7f + msin(acc*2.0f)*0.3f) * 11000.0f * env;
                    break;
                case S_BOMBA:
                    freq = 380.0f + 200.0f*msin(t*22.0f);
                    val = (msin(acc)*0.8f + msin(acc*1.5f)*0.2f) * 9000.0f * env*env;
                    break;
                case S_NAVE_HIT:
                    freq = 480.0f - 440.0f*t;
                    if (freq < 30.0f) freq = 30.0f;
                    val = (msin(acc)*0.7f + (frand()-0.5f)*0.3f) * 17000.0f * env;
                    break;
                case S_UFO:
                    freq = 620.0f + 180.0f*msin(t*55.0f);
                    val = msin(acc) * 9000.0f * (0.6f + 0.4f*msin(t*12.0f));
                    break;
                case S_UFO_MORRE:
                    freq = 1600.0f - 1200.0f*t;
                    val = (msin(acc)*0.5f + msin(acc*1.41f)*0.3f + (frand()-0.5f)*0.2f)
                          * 15000.0f * env;
                    break;
                case S_POWERUP:
                    freq = 520.0f + 950.0f*t;
                    val = msin(acc) * 14000.0f * (1.0f - t*0.55f);
                    break;
                case S_ONDA: {
                    int d = (int)(t*5.0f);
                    float mult[] = {1.0f, 1.25f, 1.5f, 2.0f, 2.5f};
                    freq = 420.0f * mult[d > 4 ? 4 : d];
                    float loc = (t*5.0f) - (float)d;
                    val = msin(acc) * 15000.0f * (1.0f - loc*0.45f);
                    break;
                }
                default: {  /* S_GAMEOVER */
                    int d = (int)(t*4.0f);
                    float mult[] = {1.0f, 0.82f, 0.66f, 0.5f};
                    freq = 380.0f * mult[d > 3 ? 3 : d];
                    float loc = (t*4.0f) - (float)d;
                    val = (msin(acc)*0.7f + msin(acc*0.5f)*0.3f) * 16000.0f * (1.0f-loc*0.4f);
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

/* Registra um evento. NAO chama sys_audio_play — cortaria a marcha. */
static void Tocar(int id, int prio) {
    if (mudo || id < 0 || id >= N_SFX) return;
    if (prio == 0 && ev_cool > 0) return;

    /* procura slot livre */
    int livre = -1;
    for (int i = 0; i < EV_SLOTS; i++) {
        if (ev[i].id < 0) { livre = i; break; }
    }

    /* se cheio, substitui o de menor prioridade (se o novo for maior) */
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
    if (prio == 0) ev_cool = 3;

    /* forca regeneracao para o evento entrar ja */
    mix_tick_count = MIX_TICKS;
}

static void Audio_Stop(void) {
    sys_audio_stop();
    audio_rodando = false;
    for (int i = 0; i < EV_SLOTS; i++) { ev[i].id = -1; ev[i].pos = 0; ev[i].prio = 0; }
    mix_tick_count = MIX_TICKS;
}

/* Gera o buffer: SOMENTE os eventos de acao.
   [FIX v2.4] Removidas as camadas continuas (marcha dos aliens e zumbido
   da nave). Num jogo de tiro o tum-tum-tum constante atrapalha. Agora
   so tocam tiro, colisao, morte de alien, UFO, power-up, hit — mixados
   entre si quando simultaneos. */
static void Mixar_E_Tocar(void) {
    /* nada ativo: nao gera buffer silencioso */
    bool tem_evento = false;
    for (int s = 0; s < EV_SLOTS; s++)
        if (ev[s].id >= 0) { tem_evento = true; break; }
    if (!tem_evento) {
        if (audio_rodando) { sys_audio_stop(); audio_rodando = false; }
        return;
    }

    for (int i = 0; i < MIX_FRAMES; i++) {
        float v = 0.0f;

        /* camadas EVENTO — ate 4 somados, sem camada continua */
        for (int s = 0; s < EV_SLOTS; s++) {
            if (ev[s].id < 0) continue;
            uint32_t idx = ev[s].pos + (uint32_t)i;
            if (idx < sfx_frames[ev[s].id]) {
                /* volume cheio agora que nao ha marcha para competir */
                v += (float)sfx[ev[s].id][idx] * 0.95f;
            }
        }

        if (v >  32000.0f) v =  32000.0f;
        if (v < -32000.0f) v = -32000.0f;

        int16_t sv = (int16_t)v;
        g_mix[i*2]   = sv;
        g_mix[i*2+1] = sv;
    }

    /* avanca os cursores dos eventos */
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
    if (mix_tick_count >= MIX_TICKS) {
        /* [FIX] so regenera se houver evento ativo — sem camada continua
           nao ha motivo para tocar buffer vazio */
        Mixar_E_Tocar();
    }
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
   [8] ONDAS
============================================================================ */

static const char* g_onda[N_ONDAS][AROWS] = {
    { "***********", "###########", "###########", "###########", "###########",
      NULL, NULL },
    { "###########", "*#########*", ".#########.", "..#######..", "...#####...",
      "....###....", NULL },
    { "*.........*", ".*.......*.", "..*.....*..", "...#...#...", "....#.#....",
      ".....#.....", NULL },
    { "E.E.E.E.E.E", "#.#.#.#.#.#", "#.#.#.#.#.#", "*.*.*.*.*.*", "#.#.#.#.#.#",
      "E.E.E.E.E.E", NULL },
    { ".....E.....", "....###....", "...#####...", "..#######..", ".#########.",
      "*#########*", ".#########." },
    { "E#E#E#E#E#E", "#*#*#*#*#*#", "E#E#E#E#E#E", "#*#*#*#*#*#", "E#E#E#E#E#E",
      "#*#*#*#*#*#", "E#E#E#E#E#E" },
    { "EEEEEEEEEEE", "E.........E", "E.#######.E", "E.#*****#.E", "E.#######.E",
      "E.........E", "EEEEEEEEEEE" },
    { "EEEEEEEEEEE", "*E*E*E*E*E*", "EEEEEEEEEEE", "#*#*#*#*#*#", "EEEEEEEEEEE",
      "*E*E*E*E*E*", "EEEEEEEEEEE" }
};

static void Montar_Onda(int w) {
    if (w < 1) w = 1;
    if (w > N_ONDAS) w = N_ONDAS;
    const char** lay = g_onda[w-1];

    aliens_vivos = 0;
    for (int r = 0; r < AROWS; r++) {
        const char* L = lay[r] ? lay[r] : "...........";
        for (int c = 0; c < ACOLS; c++) {
            Alien* a = &g_aliens[r][c];
            char ch = L[c];
            if (!ch) ch = '.';
            a->vivo = false; a->especial = false; a->hp = 1; a->tipo = 0;
            if (ch == '.') continue;
            a->vivo = true;
            if (ch == 'E') { a->tipo = 3; a->hp = 2; }
            else if (ch == '*') {
                a->tipo = (r < 2) ? 0 : (r < 4 ? 1 : 2);
                a->especial = true;
            } else a->tipo = (r < 2) ? 0 : (r < 4 ? 1 : 2);
            aliens_vivos++;
        }
    }
    aliens_total = aliens_vivos;

    grid_x = GRID_X0;
    grid_y = GRID_Y0;
    grid_dir = 1;
    march_timer = 0; march_frame = 0; march_som = 0;
    march_cursor = 0;
    march_interval = 34 - (w - 1) * 2;
    if (march_interval < 12) march_interval = 12;
}

static void Init_Barreiras(void) {
    int largura = BAR_CX * BAR_BLK;
    int espaco = (GW - N_BARREIRAS * largura) / (N_BARREIRAS + 1);
    g_bar_y = NAVE_Y - 90;

    for (int b = 0; b < N_BARREIRAS; b++) {
        g_bar_x[b] = GX + espaco + b * (largura + espaco);
        for (int r = 0; r < BAR_CY; r++) {
            for (int c = 0; c < BAR_CX; c++) {
                int hp = 4;
                if (r == 0 && (c < 2 || c > BAR_CX - 3)) hp = 0;
                if (r == 1 && (c == 0 || c == BAR_CX - 1)) hp = 0;
                if (r >= BAR_CY - 2 && c >= 3 && c <= BAR_CX - 4) hp = 0;
                g_barreira[b][r][c] = hp;
            }
        }
    }
}

static void Init_Estrelas(void) {
    for (int i = 0; i < MAX_ESTRELAS; i++) {
        g_estrelas[i].x = GX + frand() * GW;
        g_estrelas[i].y = GY + frand() * GH;
        g_estrelas[i].vel = 1 + rand_int(3);
        g_estrelas[i].cor = Shade(0x607090, (int)(frand() * 70.0f));
    }
}

/* ============================================================================
   [9] ENTIDADES
============================================================================ */

static void Limpar_Entidades(void) {
    for (int i = 0; i < MAX_TIROS; i++) g_tiros[i].ativo = false;
    for (int i = 0; i < MAX_BOMBAS; i++) g_bombas[i].ativo = false;
    for (int i = 0; i < MAX_DROPS; i++) g_drops[i].ativo = false;
    for (int i = 0; i < MAX_PARTS; i++) g_parts[i].vida = 0;
}

static void Spawn_Parts(float cx, float cy, uint32_t cor, int n) {
    for (int k = 0; k < n; k++) {
        for (int i = 0; i < MAX_PARTS; i++) {
            if (g_parts[i].vida > 0) continue;
            g_parts[i].x = cx; g_parts[i].y = cy;
            float ang = frand() * 2.0f * M_PI_F;
            float spd = 1.0f + frand() * 3.0f;
            g_parts[i].dx = mcos(ang) * spd;
            g_parts[i].dy = msin(ang) * spd;
            g_parts[i].vida = 12 + rand_int(12);
            g_parts[i].cor = cor;
            break;
        }
    }
}

static void Nova_Onda(int w) {
    onda = w;
    Montar_Onda(w);
    Limpar_Entidades();
    Init_Barreiras();

    nave_x = GX + GW * 0.5f - NAVE_W * 0.5f;
    nave_alvo = nave_x;
    escudo = false; escudo_hp = 0;
    tiro_duplo = false; tiro_triplo = false; tiro_rapido = false;
    poder_timer = 0; tiro_cool = 0; combo = 0;
    ufo_ativo = false; ufo_timer = 300 + rand_int(300);
    onda_limpa = false; invasao = false;

    char m[64];
    s_copy(m, sizeof(m), "ONDA ");
    num_cat(m, sizeof(m), onda);
    Msg(m);
}

static void Novo_Jogo(void) {
    vidas = 3; score = 0; combo = 0; combo_max = 0;
    game_over = false; pausado = false; shake = 0;
    Init_Estrelas();
    Nova_Onda(1);
    Msg("DEFENDA A TERRA!");
}

static void Perder_Vida(void) {
    vidas--;
    combo = 0; shake = 12;
    escudo = false;
    tiro_duplo = false; tiro_triplo = false; tiro_rapido = false;
    poder_timer = 0;

    Spawn_Parts(nave_x + NAVE_W*0.5f, NAVE_Y + NAVE_H*0.5f, 0x40FF60, 20);

    if (vidas <= 0) {
        game_over = true;
        Tocar(S_GAMEOVER, 2);
        if (score > hiscore) { hiscore = score; Salvar_Hiscore(); Msg("NOVO RECORDE!"); }
    } else {
        Tocar(S_NAVE_HIT, 2);
        for (int i = 0; i < MAX_BOMBAS; i++) g_bombas[i].ativo = false;
        Msg("NAVE DESTRUIDA");
    }
}

static void Spawn_Drop(float x, float y) {
    for (int i = 0; i < MAX_DROPS; i++) {
        if (g_drops[i].ativo) continue;
        g_drops[i].ativo = true;
        g_drops[i].x = x; g_drops[i].y = y;
        float r = frand();
        int t;
        if (r < 0.22f)      t = PU_DUPLO;
        else if (r < 0.40f) t = PU_RAPIDO;
        else if (r < 0.60f) t = PU_ESCUDO;
        else if (r < 0.74f) t = PU_TRIPLO;
        else if (r < 0.90f) t = PU_BONUS;
        else                t = PU_VIDA;
        g_drops[i].tipo = t;
        return;
    }
}

static void Aplicar_Powerup(int t) {
    Msg(pu_nome[t]);
    switch (t) {
        case PU_DUPLO:
            tiro_duplo = true; tiro_triplo = false; poder_timer = 900;
            Tocar(S_POWERUP, 1); break;
        case PU_RAPIDO:
            tiro_rapido = true; poder_timer = 900;
            Tocar(S_POWERUP, 1); break;
        case PU_ESCUDO:
            escudo = true; escudo_hp = 3;
            Tocar(S_ESCUDO, 1); break;
        case PU_VIDA:
            vidas++; if (vidas > 9) vidas = 9;
            Tocar(S_POWERUP, 2); break;
        case PU_BONUS:
            score += 750;
            Tocar(S_POWERUP, 1); break;
        case PU_TRIPLO:
            tiro_triplo = true; tiro_duplo = false; poder_timer = 700;
            Tocar(S_POWERUP, 1); break;
    }
}

static void Atirar(void) {
    if (tiro_cool > 0) return;
    int quer = tiro_triplo ? 3 : (tiro_duplo ? 2 : 1);
    int feitos = 0;

    for (int i = 0; i < MAX_TIROS && feitos < quer; i++) {
        if (g_tiros[i].ativo) continue;
        g_tiros[i].ativo = true;
        g_tiros[i].tipo = tiro_rapido ? 1 : 0;
        float cx = nave_x + NAVE_W * 0.5f;
        if (quer == 1)      g_tiros[i].x = cx;
        else if (quer == 2) g_tiros[i].x = cx + (feitos == 0 ? -9.0f : 9.0f);
        else                g_tiros[i].x = cx + (float)(feitos - 1) * 11.0f;
        g_tiros[i].y = NAVE_Y - 6;
        feitos++;
    }
    if (feitos) {
        tiro_cool = tiro_rapido ? 5 : 11;
        Tocar(tiro_rapido ? S_TIRO_RAP : S_TIRO, 0);
    }
}

/* ============================================================================
   [10] COLISOES
============================================================================ */

static bool Bater_Barreira(float x, float y, bool descendo) {
    for (int b = 0; b < N_BARREIRAS; b++) {
        int bx = g_bar_x[b];
        if (x < bx || x >= bx + BAR_CX * BAR_BLK) continue;
        if (y < g_bar_y || y >= g_bar_y + BAR_CY * BAR_BLK) continue;
        int c = (int)((x - bx) / BAR_BLK);
        int r = (int)((y - g_bar_y) / BAR_BLK);
        if (r < 0 || r >= BAR_CY || c < 0 || c >= BAR_CX) continue;
        if (g_barreira[b][r][c] <= 0) continue;

        g_barreira[b][r][c]--;
        if (descendo && frand() < 0.35f) {
            if (c > 0 && g_barreira[b][r][c-1] > 0) g_barreira[b][r][c-1]--;
            if (c < BAR_CX-1 && g_barreira[b][r][c+1] > 0) g_barreira[b][r][c+1]--;
        }
        Spawn_Parts(x, y, 0x40C0C0, 3);
        Tocar(S_BARREIRA, 0);
        return true;
    }
    return false;
}

static void Matar_Alien(int r, int c) {
    Alien* a = &g_aliens[r][c];
    float ax = grid_x + c * CELL_W + AW * 0.5f;
    float ay = grid_y + r * CELL_H + AH * 0.5f;

    a->hp--;
    if (a->hp > 0) {
        Tocar(S_BARREIRA, 0);
        Spawn_Parts(ax, ay, cor_tipo[a->tipo], 3);
        score += 10;
        return;
    }

    a->vivo = false;
    aliens_vivos--;
    combo++;
    if (combo > combo_max) combo_max = combo;
    int mult = 1 + combo / 6; if (mult > 4) mult = 4;
    score += pontos_tipo[a->tipo] * (1 + (onda-1)/2) * mult;

    Spawn_Parts(ax, ay, cor_tipo[a->tipo], a->tipo == 3 ? 12 : 8);
    Tocar(a->tipo == 3 ? S_ELITE_MORRE : S_ALIEN_MORRE, 1);
    if (a->especial) Spawn_Drop(ax, ay);

    if (aliens_total > 0) {
        float frac = (float)aliens_vivos / (float)aliens_total;
        int base = 34 - (onda-1)*2; if (base < 12) base = 12;
        march_interval = 3 + (int)((float)(base - 3) * frac);
        if (march_interval < 3) march_interval = 3;
    }
}

static void Colisao_Tiros(void) {
    for (int i = 0; i < MAX_TIROS; i++) {
        Tiro* t = &g_tiros[i];
        if (!t->ativo) continue;
        t->y -= t->tipo ? 15.0f : 10.0f;
        if (t->y < GY) { t->ativo = false; combo = 0; continue; }

        if (Bater_Barreira(t->x, t->y, false)) { t->ativo = false; continue; }

        if (ufo_ativo) {
            float uy = GY + 22;
            if (t->x >= ufo_x && t->x <= ufo_x + 32 && t->y >= uy && t->y <= uy + 14) {
                ufo_ativo = false; t->ativo = false;
                score += ufo_bonus;
                Spawn_Parts(ufo_x + 16, uy + 7, 0xFF60FF, 16);
                Tocar(S_UFO_MORRE, 1);
                char m[48];
                s_copy(m, sizeof(m), "UFO +"); num_cat(m, sizeof(m), ufo_bonus);
                Msg(m);
                continue;
            }
        }

        int c0 = (int)((t->x - grid_x) / CELL_W);
        int r0 = (int)((t->y - grid_y) / CELL_H);
        bool achou = false;
        for (int dr = 0; dr <= 1 && !achou; dr++) {
            for (int dc = -1; dc <= 1 && !achou; dc++) {
                int r = r0 + dr, c = c0 + dc;
                if (r < 0 || r >= AROWS || c < 0 || c >= ACOLS) continue;
                if (!g_aliens[r][c].vivo) continue;
                float ax = grid_x + c * CELL_W;
                float ay = grid_y + r * CELL_H;
                if (t->x >= ax && t->x <= ax + AW && t->y >= ay && t->y <= ay + AH) {
                    Matar_Alien(r, c);
                    t->ativo = false;
                    achou = true;
                }
            }
        }
    }
}

static void Colisao_Bombas(void) {
    for (int i = 0; i < MAX_BOMBAS; i++) {
        Bomba* b = &g_bombas[i];
        if (!b->ativo) continue;
        b->y += b->dy;
        if (b->estilo == 1) { b->zig += 0.25f; b->x += msin(b->zig) * 1.6f; }
        if (b->y > GY + GH) { b->ativo = false; continue; }
        if (Bater_Barreira(b->x, b->y, true)) { b->ativo = false; continue; }

        if (b->x >= nave_x && b->x <= nave_x + NAVE_W &&
            b->y >= NAVE_Y && b->y <= NAVE_Y + NAVE_H) {
            b->ativo = false;
            if (escudo && escudo_hp > 0) {
                escudo_hp--;
                Tocar(S_ESCUDO, 1);
                Spawn_Parts(b->x, b->y, 0x40A0E0, 6);
                if (escudo_hp <= 0) { escudo = false; Msg("ESCUDO CAIU"); }
            } else Perder_Vida();
        }
    }
}

static void Update_Drops(void) {
    for (int i = 0; i < MAX_DROPS; i++) {
        Drop* d = &g_drops[i];
        if (!d->ativo) continue;
        d->y += 2.4f;
        if (d->y > GY + GH) { d->ativo = false; continue; }
        if (d->y + 10 >= NAVE_Y && d->y <= NAVE_Y + NAVE_H &&
            d->x + 9 >= nave_x && d->x - 9 <= nave_x + NAVE_W) {
            d->ativo = false;
            Aplicar_Powerup(d->tipo);
        }
    }
}

static void Update_Parts(void) {
    for (int i = 0; i < MAX_PARTS; i++) {
        Particula* p = &g_parts[i];
        if (p->vida <= 0) continue;
        p->x += p->dx; p->y += p->dy;
        p->dy += 0.14f; p->dx *= 0.98f;
        p->vida--;
    }
}

static void Update_Estrelas(void) {
    for (int i = 0; i < MAX_ESTRELAS; i++) {
        g_estrelas[i].y += (float)g_estrelas[i].vel * 0.35f;
        if (g_estrelas[i].y > GY + GH) {
            g_estrelas[i].y = GY;
            g_estrelas[i].x = GX + frand() * GW;
        }
    }
}

/* ============================================================================
   [11] MARCHA / UFO / NAVE
============================================================================ */

static void Alien_Atirar(void) {
    int max_b = 3 + onda; if (max_b > MAX_BOMBAS) max_b = MAX_BOMBAS;
    int ativas = 0;
    for (int i = 0; i < MAX_BOMBAS; i++) if (g_bombas[i].ativo) ativas++;
    if (ativas >= max_b) return;

    int tent = 4;
    while (tent-- > 0) {
        int c = rand_int(ACOLS);
        int rm = -1;
        for (int r = AROWS-1; r >= 0; r--) if (g_aliens[r][c].vivo) { rm = r; break; }
        if (rm < 0) continue;
        for (int i = 0; i < MAX_BOMBAS; i++) {
            if (g_bombas[i].ativo) continue;
            g_bombas[i].ativo = true;
            g_bombas[i].x = grid_x + c * CELL_W + AW * 0.5f;
            g_bombas[i].y = grid_y + rm * CELL_H + AH;
            g_bombas[i].dy = 3.4f + (float)onda * 0.28f;
            if (g_bombas[i].dy > 7.5f) g_bombas[i].dy = 7.5f;
            g_bombas[i].estilo = (frand() < 0.35f) ? 1 : 0;
            g_bombas[i].zig = 0;
            Tocar(S_BOMBA, 0);
            break;
        }
        return;
    }
}

static void Marchar(void) {
    march_timer++;
    if (march_timer < march_interval) return;
    march_timer = 0;
    march_frame ^= 1;

    /* avanca o tom da marcha e reinicia o cursor de audio do passo */
    march_som = (march_som + 1) & 3;
    march_cursor = 0;

    int c_min = ACOLS, c_max = -1, r_max = -1;
    for (int r = 0; r < AROWS; r++)
        for (int c = 0; c < ACOLS; c++) {
            if (!g_aliens[r][c].vivo) continue;
            if (c < c_min) c_min = c;
            if (c > c_max) c_max = c;
            if (r > r_max) r_max = r;
        }
    if (c_max < 0) return;

    float esq = grid_x + c_min * CELL_W;
    float dir = grid_x + c_max * CELL_W + AW;
    float passo = 7.0f;

    bool bateu = (grid_dir > 0 && dir + passo >= GX + GW - 8) ||
                 (grid_dir < 0 && esq - passo <= GX + 8);

    if (bateu) {
        grid_dir = -grid_dir;
        grid_y += 16.0f;
        if (grid_y + r_max * CELL_H + AH >= NAVE_Y - 6) {
            invasao = true; game_over = true;
            Tocar(S_GAMEOVER, 2);
            if (score > hiscore) { hiscore = score; Salvar_Hiscore(); }
            Msg("INVASAO CONSUMADA!");
        }
        for (int c = 0; c < ACOLS; c++)
            for (int r = AROWS-1; r >= 0; r--) {
                if (!g_aliens[r][c].vivo) continue;
                float ax = grid_x + c * CELL_W + AW * 0.5f;
                float ay = grid_y + r * CELL_H + AH;
                for (int k = 0; k < 3; k++) Bater_Barreira(ax + (k-1)*8, ay, true);
                break;
            }
    } else {
        grid_x += grid_dir * passo;
    }

    int chance = 22 + onda * 6;
    if (aliens_vivos < 6) chance += 25;
    if (rand_int(100) < chance) Alien_Atirar();
}

static void Update_UFO(void) {
    if (!ufo_ativo) {
        ufo_timer--;
        if (ufo_timer <= 0 && aliens_vivos > 3) {
            ufo_ativo = true;
            ufo_dir = (frand() < 0.5f) ? 1 : -1;
            ufo_x = (ufo_dir > 0) ? (float)(GX + 2) : (float)(GX + GW - 34);
            ufo_bonus = 100 + rand_int(6) * 50;
            Tocar(S_UFO, 1);
        }
        return;
    }
    ufo_x += ufo_dir * 2.6f;
    if (ufo_x < GX || ufo_x + 32 > GX + GW) {
        ufo_ativo = false;
        ufo_timer = 420 + rand_int(420);
        return;
    }
    if (tick % 34 == 0 && ufo_x > nave_x - 50 && ufo_x < nave_x + 50) {
        for (int i = 0; i < MAX_BOMBAS; i++) {
            if (g_bombas[i].ativo) continue;
            g_bombas[i].ativo = true;
            g_bombas[i].x = ufo_x + 16;
            g_bombas[i].y = GY + 36;
            g_bombas[i].dy = 6.0f;
            g_bombas[i].estilo = 2;
            g_bombas[i].zig = 0;
            Tocar(S_BOMBA, 0);
            break;
        }
    }
}

static void Update_Nave(void) {
    float vel = 8.5f;
    if (usa_mouse) {
        float alvo = nave_alvo - NAVE_W * 0.5f;
        if (alvo < GX + 4) alvo = GX + 4;
        if (alvo > GX + GW - 4 - NAVE_W) alvo = GX + GW - 4 - NAVE_W;
        float dif = alvo - nave_x;
        if (dif > vel) dif = vel;
        if (dif < -vel) dif = -vel;
        nave_x += dif;
    } else {
        if (key_esq) nave_x -= vel;
        if (key_dir) nave_x += vel;
    }
    if (nave_x < GX + 4) nave_x = GX + 4;
    if (nave_x + NAVE_W > GX + GW - 4) nave_x = GX + GW - 4 - NAVE_W;
}

static void Update_Game(void) {
    tick++;
    Audio_Tick();
    if (msg_timer > 0) msg_timer--;
    if (shake > 0) shake--;

    if (key_esq_hold > 0) { key_esq_hold--; if (!key_esq_hold) key_esq = false; }
    if (key_dir_hold > 0) { key_dir_hold--; if (!key_dir_hold) key_dir = false; }
    if (key_tiro_hold > 0) { key_tiro_hold--; if (!key_tiro_hold) key_tiro = false; }

    Update_Estrelas();
    Update_Parts();

    if (pausado || game_over || onda_limpa) return;

    if (tiro_cool > 0) tiro_cool--;
    if (poder_timer > 0) {
        poder_timer--;
        if (poder_timer == 0) {
            tiro_duplo = false; tiro_triplo = false; tiro_rapido = false;
            Msg("PODER EXPIROU");
        }
    }

    Update_Nave();
    if (key_tiro) Atirar();
    Colisao_Tiros();
    Colisao_Bombas();
    Update_Drops();
    Marchar();
    Update_UFO();

    if (aliens_vivos <= 0 && !onda_limpa) {
        onda_limpa = true;
        score += 800 + vidas * 250 + onda * 100;
        Tocar(S_ONDA, 2);
        if (score > hiscore) { hiscore = score; Salvar_Hiscore(); }
        Msg("ONDA REPELIDA!");
    }
}

/* ============================================================================
   [12] RENDER
============================================================================ */

static void Render_Painel(void) {
    graphics_fill_rect(PX, PY, PW, GH, 0x101828);
    Borda(PX, PY, PW, GH, 0x405070);

    int y = PY + 12;
    char b[80];

    sys_draw_string(PX + 12, y, "SPACE", 0x40FF80, 1); y += 12;
    sys_draw_string(PX + 12, y, "INVADERS", 0x40FF80, 1); y += 14;
    sys_draw_string(PX + 12, y, "LBF v2.3", 0x607090, 1); y += 22;

    sys_draw_string(PX + 12, y, "PONTOS", 0x8090A0, 1); y += 12;
    b[0]='\0'; num_cat(b, sizeof(b), score);
    sys_draw_string(PX + 12, y, b, 0xFFFFFF, 1); y += 20;

    sys_draw_string(PX + 12, y, "RECORDE", 0x8090A0, 1); y += 12;
    b[0]='\0'; num_cat(b, sizeof(b), hiscore);
    sys_draw_string(PX + 12, y, b, 0xFFD700, 1); y += 20;

    sys_draw_string(PX + 12, y, "ONDA", 0x8090A0, 1); y += 12;
    b[0]='\0'; num_cat(b, sizeof(b), onda);
    s_cat(b, sizeof(b), " / "); num_cat(b, sizeof(b), N_ONDAS);
    sys_draw_string(PX + 12, y, b, 0x40D0FF, 1); y += 20;

    sys_draw_string(PX + 12, y, "NAVES", 0x8090A0, 1); y += 14;
    for (int i = 0; i < vidas && i < 9; i++) {
        int nx = PX + 12 + i * 16;
        graphics_fill_rect(nx + 5, y, 3, 3, 0x40FF60);
        graphics_fill_rect(nx, y + 3, 13, 4, 0x40FF60);
    }
    y += 18;

    sys_draw_string(PX + 12, y, "COMBO", 0x8090A0, 1); y += 12;
    b[0]='\0'; num_cat(b, sizeof(b), combo);
    if (combo >= 6) {
        int m = 1 + combo/6; if (m > 4) m = 4;
        s_cat(b, sizeof(b), "  x"); num_cat(b, sizeof(b), m);
    }
    sys_draw_string(PX + 12, y, b, combo >= 6 ? 0xFF8000 : 0xC0C0C0, 1); y += 20;

    sys_draw_string(PX + 12, y, "ALIENS", 0x8090A0, 1); y += 12;
    b[0]='\0'; num_cat(b, sizeof(b), aliens_vivos);
    s_cat(b, sizeof(b), " / "); num_cat(b, sizeof(b), aliens_total);
    sys_draw_string(PX + 12, y, b, 0xC0C0C0, 1); y += 16;

    graphics_fill_rect(PX + 12, y, PW - 24, 6, 0x203040);
    if (aliens_total > 0) {
        int w = (PW - 24) * (aliens_total - aliens_vivos) / aliens_total;
        graphics_fill_rect(PX + 12, y, w, 6, 0x40FF80);
    }
    y += 18;

    sys_draw_string(PX + 12, y, "ARMAMENTO", 0x8090A0, 1); y += 14;
    if (tiro_triplo)     { sys_draw_string(PX + 12, y, "TRIPLO", 0xC060FF, 1); y += 12; }
    else if (tiro_duplo) { sys_draw_string(PX + 12, y, "DUPLO", 0x40C060, 1); y += 12; }
    else                 { sys_draw_string(PX + 12, y, "SIMPLES", 0x607080, 1); y += 12; }
    if (tiro_rapido)     { sys_draw_string(PX + 12, y, "RAPIDO", 0xFFD040, 1); y += 12; }
    if (escudo) {
        b[0]='\0'; s_copy(b, sizeof(b), "ESCUDO "); num_cat(b, sizeof(b), escudo_hp);
        sys_draw_string(PX + 12, y, b, 0x40A0E0, 1); y += 12;
    }
    if (poder_timer > 0) {
        graphics_fill_rect(PX + 12, y, PW - 24, 4, 0x203040);
        graphics_fill_rect(PX + 12, y, (PW-24)*poder_timer/900, 4, 0xFFD040);
        y += 10;
    }
    y += 10;

    sys_draw_string(PX + 12, y, "VALORES", 0x8090A0, 1); y += 14;
    for (int t = 0; t < 4; t++) {
        Draw_Sprite(spr_alien[t][0], 8, 11, PX + 12, y, 1, cor_tipo[t]);
        b[0]='\0'; num_cat(b, sizeof(b), pontos_tipo[t] * (1 + (onda-1)/2));
        s_cat(b, sizeof(b), " pts");
        sys_draw_string(PX + 30, y + 1, b, 0x90A0B0, 1);
        y += 12;
    }
    Draw_Sprite(spr_ufo, 7, 16, PX + 12, y, 1, 0xFF60FF);
    sys_draw_string(PX + 34, y + 1, "? pts", 0xFF60FF, 1);
    y += 18;

    sys_draw_string(PX + 12, y, "POWER-UPS", 0x8090A0, 1); y += 14;
    for (int i = 0; i < N_PU; i++) {
        graphics_fill_rect(PX + 12, y, 10, 9, pu_cor[i]);
        sys_draw_string(PX + 14, y + 1, pu_letra[i], 0x000000, 1);
        sys_draw_string(PX + 28, y + 1, pu_nome[i], 0x90A0B0, 1);
        y += 12;
    }
    y += 8;

    sys_draw_string(PX + 12, y, "A/D ou mouse", 0x607080, 1); y += 12;
    sys_draw_string(PX + 12, y, "ESPACO atira", 0x607080, 1); y += 12;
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
    Borda(GX - 2, GY - 2, GW + 4, GH + 4, 0x506890);
    Borda(GX - 1, GY - 1, GW + 2, GH + 2, 0x283848);

    for (int i = 0; i < MAX_ESTRELAS; i++) {
        int sz = g_estrelas[i].vel >= 3 ? 2 : 1;
        graphics_fill_rect((int)g_estrelas[i].x, (int)g_estrelas[i].y,
                           sz, sz, g_estrelas[i].cor);
    }

    graphics_fill_rect(GX, NAVE_Y + NAVE_H + 8, GW, 2, 0x206040);

    for (int b = 0; b < N_BARREIRAS; b++)
        for (int r = 0; r < BAR_CY; r++)
            for (int c = 0; c < BAR_CX; c++) {
                int hp = g_barreira[b][r][c];
                if (hp <= 0) continue;
                uint32_t cor = (hp >= 4) ? 0x30D0A0 : (hp == 3) ? 0x28A880 :
                               (hp == 2) ? 0x208060 : 0x186048;
                int bx = g_bar_x[b] + c*BAR_BLK + sx;
                int by = g_bar_y + r*BAR_BLK + sy;
                graphics_fill_rect(bx, by, BAR_BLK, BAR_BLK, cor);
                if (hp <= 2) {
                    graphics_fill_rect(bx+1, by+1, 1, 1, 0x040810);
                    if (hp == 1) graphics_fill_rect(bx+3, by+3, 1, 1, 0x040810);
                }
            }

    for (int r = 0; r < AROWS; r++)
        for (int c = 0; c < ACOLS; c++) {
            Alien* a = &g_aliens[r][c];
            if (!a->vivo) continue;
            int ax = (int)(grid_x + c*CELL_W) + sx;
            int ay = (int)(grid_y + r*CELL_H) + sy;
            uint32_t cor = cor_tipo[a->tipo];
            if (a->tipo == 3 && a->hp == 1) cor = Shade(cor, -50);
            if (a->especial && (tick/12)%2 == 0) cor = Shade(cor, 60);
            Draw_Sprite(spr_alien[a->tipo][march_frame], 8, 11, ax, ay, 3, cor);
        }

    if (ufo_ativo) {
        uint32_t uc = ((tick/6)%2 == 0) ? 0xFF60FF : 0xFFA0FF;
        Draw_Sprite(spr_ufo, 7, 16, (int)ufo_x + sx, GY + 22 + sy, 2, uc);
    }

    for (int i = 0; i < MAX_TIROS; i++) {
        Tiro* t = &g_tiros[i];
        if (!t->ativo) continue;
        uint32_t cor = t->tipo ? 0xFFE040 : 0x60FFA0;
        graphics_fill_rect((int)t->x - 1 + sx, (int)t->y + sy, 3, 10, cor);
        graphics_fill_rect((int)t->x + sx, (int)t->y + 2 + sy, 1, 6, 0xFFFFFF);
    }

    for (int i = 0; i < MAX_BOMBAS; i++) {
        Bomba* b = &g_bombas[i];
        if (!b->ativo) continue;
        int bx = (int)b->x + sx, by = (int)b->y + sy;
        if (b->estilo == 2) {
            graphics_fill_rect(bx-3, by, 7, 7, 0xFF60FF);
            graphics_fill_rect(bx-1, by+7, 3, 3, 0xFFA0FF);
        } else if (b->estilo == 1) {
            int z = ((tick/4)%2) ? 1 : -1;
            graphics_fill_rect(bx-1+z, by, 3, 4, 0xFF4040);
            graphics_fill_rect(bx-1-z, by+4, 3, 4, 0xFF8040);
        } else {
            graphics_fill_rect(bx-1, by, 3, 8, 0xFF4040);
        }
    }

    for (int i = 0; i < MAX_DROPS; i++) {
        Drop* d = &g_drops[i];
        if (!d->ativo) continue;
        int dx = (int)d->x - 9 + sx, dy = (int)d->y - 5 + sy;
        graphics_fill_rect(dx, dy, 18, 11, pu_cor[d->tipo]);
        graphics_fill_rect(dx, dy, 18, 2, Shade(pu_cor[d->tipo], 60));
        Borda(dx, dy, 18, 11, 0x000000);
        sys_draw_string(dx + 6, dy + 2, pu_letra[d->tipo], 0x000000, 1);
    }

    for (int i = 0; i < MAX_PARTS; i++) {
        Particula* p = &g_parts[i];
        if (p->vida <= 0) continue;
        int sz = p->vida > 10 ? 3 : 2;
        graphics_fill_rect((int)p->x + sx, (int)p->y + sy, sz, sz, p->cor);
    }

    if (!game_over || (tick/8)%2 == 0) {
        uint32_t nc = tiro_triplo ? 0xC060FF : (tiro_duplo ? 0x40C060 : 0x40FF80);
        Draw_Sprite(spr_nave, 8, 17, (int)nave_x + sx, NAVE_Y + sy, 2, nc);
        if ((tick/3)%2 == 0)
            graphics_fill_rect((int)nave_x + 14 + sx, NAVE_Y + 16 + sy, 6, 3, 0xFF8020);

        if (escudo) {
            uint32_t ec = (escudo_hp >= 3) ? 0x40A0E0 :
                          (escudo_hp == 2) ? 0x3080B0 : 0x206080;
            int nx = (int)nave_x + sx;
            Borda(nx-5, NAVE_Y-6+sy, NAVE_W+10, NAVE_H+12, ec);
            Borda(nx-6, NAVE_Y-7+sy, NAVE_W+12, NAVE_H+14, Shade(ec,-30));
        }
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
        graphics_fill_rect(GX+GW/2-160, GY+GH/2-55, 320, 110, 0x301010);
        Borda(GX+GW/2-160, GY+GH/2-55, 320, 110, 0xA03030);
        const char* tit = invasao ? "TERRA INVADIDA" : "GAME OVER";
        sys_draw_string(GX+GW/2-(int)strlen(tit)*4, GY+GH/2-40, tit, 0xFFFFFF, 1);
        char b[64];
        s_copy(b, sizeof(b), "PONTOS: "); num_cat(b, sizeof(b), score);
        sys_draw_string(GX+GW/2-60, GY+GH/2-14, b, 0xFFD700, 1);
        s_copy(b, sizeof(b), "COMBO MAX: "); num_cat(b, sizeof(b), combo_max);
        sys_draw_string(GX+GW/2-68, GY+GH/2+2, b, 0xC0C0C0, 1);
        s_copy(b, sizeof(b), "ONDA: "); num_cat(b, sizeof(b), onda);
        sys_draw_string(GX+GW/2-36, GY+GH/2+18, b, 0x40D0FF, 1);
        sys_draw_string(GX+GW/2-108, GY+GH/2+38, "ESPACO ou R para recomecar", 0xFFFF00, 1);
    } else if (onda_limpa) {
        graphics_fill_rect(GX+GW/2-170, GY+GH/2-55, 340, 110, 0x103010);
        Borda(GX+GW/2-170, GY+GH/2-55, 340, 110, 0x30A030);
        char b[64];
        if (onda >= N_ONDAS) {
            sys_draw_string(GX+GW/2-56, GY+GH/2-40, "TERRA SALVA!", 0xFFFFFF, 1);
            s_copy(b, sizeof(b), "TOTAL: "); num_cat(b, sizeof(b), score);
            sys_draw_string(GX+GW/2-56, GY+GH/2-12, b, 0xFFD700, 1);
            sys_draw_string(GX+GW/2-100, GY+GH/2+24, "ESPACO para jogar de novo", 0xFFFF00, 1);
        } else {
            sys_draw_string(GX+GW/2-56, GY+GH/2-40, "ONDA REPELIDA", 0xFFFFFF, 1);
            s_copy(b, sizeof(b), "BONUS: ");
            num_cat(b, sizeof(b), 800 + vidas*250 + onda*100);
            sys_draw_string(GX+GW/2-56, GY+GH/2-12, b, 0xFFD700, 1);
            sys_draw_string(GX+GW/2-108, GY+GH/2+24, "ESPACO para a proxima onda", 0xFFFF00, 1);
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
   [13] IPC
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
   [14] ENTRADA
============================================================================ */

static void Tratar_Tecla(unsigned char k) {
    if (k == 0) return;

    if (k == 'a' || k == 'A' || k == K_LEFT) {
        key_esq = true; key_esq_hold = 6; usa_mouse = false; return;
    }
    if (k == 'd' || k == 'D' || k == K_RIGHT) {
        key_dir = true; key_dir_hold = 6; usa_mouse = false; return;
    }
    if (k == ' ' || k == 'w' || k == 'W') {
        if (game_over) { Audio_Stop(); Novo_Jogo(); return; }
        if (onda_limpa) {
            Audio_Stop();
            if (onda >= N_ONDAS) Novo_Jogo(); else Nova_Onda(onda + 1);
            return;
        }
        key_tiro = true; key_tiro_hold = 5;
        Atirar();
        return;
    }
    if (k == 'p' || k == 'P') {
        if (!game_over && !onda_limpa) {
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
   [15] MAIN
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
            if (!focado) { key_esq = false; key_dir = false; key_tiro = false; }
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
                    if (rx != ultimo_mx) {
                        nave_alvo = (float)rx;
                        usa_mouse = true;
                        ultimo_mx = rx;
                    }
                    if (!pausado && !game_over && !onda_limpa) Atirar();
                } else {
                    usa_mouse = false;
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
