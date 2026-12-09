/* ============================================================================
   SUPER MARIO LBF v1.0 - platformer com scroll, fisica e power-ups
   
   ARQUITETURA HERDADA DOS JOGOS ANTERIORES
   - Mixer de audio em SOFTWARE (AC97 tem UM canal): Tocar() registra em
     slot, Audio_Tick mixa 4 eventos num buffer stereo e toca uma vez.
     Pulo + moeda + inimigo no mesmo frame saem JUNTOS.
   - Logica por FRAME, sem delta de tempo: velocidade identica com o PIT
     a 100, 250 ou 1000 Hz (padrao do Arkanoid v2.4 / Pac-Man v1.0).
   - Fundo em 8 FAIXAS, bordas via Borda(), nunca pintar (0,0,WIN_W,WIN_H).
   - Particulas, shake, flash, mensagens, high score persistente.
   
   NOVO NESTE JOGO
   - MUNDO largo (212 colunas) com CAMERA que segue o jogador
   - Fisica de plataforma: gravidade, coyote time, jump buffer,
     altura de pulo variavel conforme o tempo que segura o botao
   - Colisao por EIXOS separados (X depois Y), varrendo as celulas do corpo
   - Power-up de crescimento: pequeno -> grande -> fogo
   - Blocos interrogacao, blocos quebraveis, moedas, canos
   - Inimigos: goomba (anda), koopa (vira casco), planta de cano
   - Casco chutavel que destroi outros inimigos em cadeia
   - Bandeira final com bonus por altura
   
   CONTROLES
     A/D ou setas    mover
     W / seta cima / ESPACO   pular (segure para pular mais alto)
     S / seta baixo  entrar em cano (quando parado sobre um)
     F ou ENTER      atirar (com power-up de fogo)
     SHIFT           correr (segure)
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
static void Novo_Jogo(void);

/* ============================================================================
   [1] CONFIGURACAO
============================================================================ */

#define APP_TITLE   "Super Mario LBF v1.0"

#define WIN_W       900
#define WIN_H       680

#define GX          20
#define GY          60
#define GW          640
#define GH          560

#define PX          (GX + GW + 20)
#define PY          GY
#define PW          (WIN_W - PX - 20)

#define TILE        32
#define ROWS        15
#define WORLD_COLS  212
#define VIEW_COLS   (GW / TILE)          /* 20 colunas visiveis */

#define GROUND_ROW  13                   /* primeira linha de chao */

#define MAX_INIM    40
#define MAX_ITENS   32
#define MAX_TIROS   8
#define MAX_PARTS   200
#define MAX_MOEDAS_FX 24

#define HS_FILE     "MARIO.DAT"

#define K_UP        17
#define K_DOWN      18
#define K_LEFT      19
#define K_RIGHT     20
#define K_ESC       27
#define K_ENTER     13

#define M_PI_F      3.14159265358979f

/* --- FISICA (pixels por frame, ~60 fps) ---
   Alcance do pulo = forca^2 / (2 * gravidade):
     fraco: 12.2^2 / 1.16 = 128 px = 4 tiles
     forte: 13.6^2 / 1.16 = 160 px = 5 tiles
   O cano mais alto tem 4 tiles (128 px), portanto o pulo forte
   passa com folga e o fraco alcanca o topo. */
#define GRAV        0.58f
#define VEL_ANDAR   3.4f
#define VEL_CORRER  5.2f
#define ACEL        0.46f
#define ATRITO      0.32f
#define PULO_FORTE  -13.6f
#define PULO_FRACO  -12.2f
#define PULO_CORTE  0.45f     /* multiplicador ao soltar o botao */
#define QUEDA_MAX   14.0f
#define COYOTE      6         /* frames de tolerancia apos sair da borda */
#define JUMP_BUF    7         /* frames que o pedido de pulo fica guardado */
#define PULO_HOLD   26        /* frames que o toque sustenta a subida */

#define INVENC_FRAMES 110
#define MORTE_FRAMES  90

int my_app_slot = -1;
TGUIEnvironment MyApp;

/* ============================================================================
   [2] TIPOS DE CELULA
============================================================================ */

#define T_VAZIO     0
#define T_CHAO      1
#define T_TIJOLO    2
#define T_BLOCO_Q   3     /* interrogacao: solta item */
#define T_BLOCO_USADO 4
#define T_PEDRA     5
#define T_CANO_TL   6
#define T_CANO_TR   7
#define T_CANO_BL   8
#define T_CANO_BR   9
#define T_MOEDA     10
#define T_MASTRO    11
#define T_TOPO      12

static uint8_t g_mapa[ROWS][WORLD_COLS];
static uint8_t g_bloco_item[ROWS][WORLD_COLS];   /* o que o '?' solta */

#define BI_MOEDA    0
#define BI_COGUMELO 1
#define BI_FLOR     2
#define BI_VIDA     3

/* ============================================================================
   [3] ESTADO DO JOGADOR
============================================================================ */

#define M_PEQUENO   0
#define M_GRANDE    1
#define M_FOGO      2

typedef struct {
    float x, y;
    float vx, vy;
    int   w, h;
    bool  no_chao;
    int   coyote;
    int   jump_buf;
    bool  pulando;
    int   face;              /* 1 direita, -1 esquerda */
    int   modo;
    int   invenc;
    int   anim;
    int   agachado;
    int   tiro_cool;
    bool  vivo;
} Jogador;

typedef struct {
    float x, y, vx, vy;
    int   tipo;
    int   estado;            /* 0 anda, 1 casco, 2 casco girando */
    bool  ativo;
    int   anim;
    int   timer;
    int   dir;
} Inimigo;

#define I_GOOMBA    0
#define I_KOOPA     1
#define I_PLANTA    2

typedef struct {
    float x, y, vx, vy;
    int   tipo;
    bool  ativo;
    int   saindo;            /* frames subindo do bloco */
    int   anim;
} Item;

#define IT_COGUMELO 0
#define IT_FLOR     1
#define IT_VIDA     2
#define IT_MOEDA    3

typedef struct { float x,y,vx,vy; int vida; } Tiro;
typedef struct { float x,y,dx,dy; int vida; uint32_t cor; } Particula;
typedef struct { float x,y,vy; int vida; int valor; } MoedaFX;

static Jogador g_p;
static Inimigo g_inim[MAX_INIM];
static Item    g_itens[MAX_ITENS];
static Tiro    g_tiros[MAX_TIROS];
static Particula g_parts[MAX_PARTS];
static MoedaFX g_mfx[MAX_MOEDAS_FX];

static float cam_x;
static int   vidas, score, moedas, hiscore;
static int   tempo_restante;
static int   tempo_cont;
static int   combo_casco;
static int   combo_max;

static int   bandeira_x;
static bool  fase_limpa, game_over, pausado, mudo, esperando;
static int   fim_timer;
static int   morte_timer;
static int   tick, msg_timer, shake, flash;
static char  msg[64];

static bool k_esq, k_dir, k_pulo, k_corre, k_baixo;
static int  h_esq, h_dir, h_corre;
static bool pulo_borda;

static uint32_t rng_state = 0x5A17C0DEu;

/* ============================================================================
   [4] HELPERS
============================================================================ */

static void s_copy(char* o,size_t n,const char* i){
    if(!o||n==0) return;
    if(!i) i="";
    strncpy(o,i,n-1); o[n-1]='\0';
}
static void s_cat(char* o,size_t n,const char* i){
    if(!o||n==0||!i) return;
    size_t u=strlen(o);
    if(u>=n-1) return;
    strncat(o,i,n-u-1); o[n-1]='\0';
}
static void num_cat(char* o,size_t n,int v){
    char b[16]; itoa((uint64_t)(uint32_t)v,b,10); s_cat(o,n,b);
}
static void Msg(const char* m){ s_copy(msg,sizeof(msg),m); msg_timer=110; }

static float frand(void){
    rng_state=rng_state*1103515245u+12345u;
    return (float)((rng_state>>16)&0x7FFF)/32767.0f;
}
static int rand_int(int n){ return n<=0?0:(int)(frand()*(float)n)%n; }
static float msin(float x){
    while(x> M_PI_F) x-=2.0f*M_PI_F;
    while(x<-M_PI_F) x+=2.0f*M_PI_F;
    float x2=x*x,x3=x*x2,x5=x3*x2,x7=x5*x2;
    return x-x3/6.0f+x5/120.0f-x7/5040.0f;
}
static float mcos(float x){ return msin(x+M_PI_F*0.5f); }
static float fabsf_(float a){ return a<0?-a:a; }
static float fminf_(float a,float b){ return a<b?a:b; }
static float fmaxf_(float a,float b){ return a>b?a:b; }

static uint32_t Shade(uint32_t c,int d){
    int r=(int)((c>>16)&0xFF)+d;
    int g=(int)((c>>8)&0xFF)+d;
    int b=(int)(c&0xFF)+d;
    if(r<0)r=0; if(r>255)r=255;
    if(g<0)g=0; if(g>255)g=255;
    if(b<0)b=0; if(b>255)b=255;
    return ((uint32_t)r<<16)|((uint32_t)g<<8)|(uint32_t)b;
}

static void Borda(int x,int y,int w,int h,uint32_t cor){
    if(w<=0||h<=0) return;
    graphics_fill_rect(x,y,w,1,cor);
    graphics_fill_rect(x,y+h-1,w,1,cor);
    graphics_fill_rect(x,y,1,h,cor);
    graphics_fill_rect(x+w-1,y,1,h,cor);
}

static void Spawn_Parts(float cx,float cy,uint32_t cor,int n){
    for(int k=0;k<n;k++)
        for(int i=0;i<MAX_PARTS;i++){
            if(g_parts[i].vida>0) continue;
            g_parts[i].x=cx; g_parts[i].y=cy;
            float ang=frand()*2.0f*M_PI_F;
            float spd=1.0f+frand()*3.6f;
            g_parts[i].dx=mcos(ang)*spd;
            g_parts[i].dy=msin(ang)*spd-1.6f;
            g_parts[i].vida=12+rand_int(16);
            g_parts[i].cor=cor;
            break;
        }
}

static void Moeda_Pop(float x,float y,int valor){
    for(int i=0;i<MAX_MOEDAS_FX;i++){
        if(g_mfx[i].vida>0) continue;
        g_mfx[i].x=x; g_mfx[i].y=y;
        g_mfx[i].vy=-6.2f;
        g_mfx[i].vida=32;
        g_mfx[i].valor=valor;
        return;
    }
}

/* ============================================================================
   [5] AUDIO — MIXER EM SOFTWARE
============================================================================ */

#define MIX_FRAMES  24000
#define MIX_TICKS   30
#define SFX_MAX     15000
#define EV_SLOTS    4

enum {
    S_PULO=0,S_MOEDA,S_QUEBRA,S_BATE,S_COGUMELO,S_CRESCER,S_FLOR,
    S_TIRO,S_PISAO,S_CASCO,S_CHUTE,S_MORTE,S_FASE,S_GAMEOVER,
    S_VIDA,S_BANDEIRA,S_CANO,S_INICIO,S_COMBO,
    N_SFX
};

static int16_t sfx[N_SFX][SFX_MAX] __attribute__((aligned(4096)));
static uint32_t sfx_frames[N_SFX];
static int16_t g_mix[MIX_FRAMES*2] __attribute__((aligned(4096)));

typedef struct { int id; uint32_t pos; int prio; } EvSlot;
static EvSlot ev[EV_SLOTS];
static int ev_cool=0;
static int mix_tick_count=MIX_TICKS;
static bool audio_rodando=false;

static void Gerar_SFX(void){
    const float sr=48000.0f;
    for(int s=0;s<N_SFX;s++){
        int n;
        switch(s){
            case S_PULO: case S_BATE: case S_TIRO: case S_CHUTE:
                n=6500; break;
            case S_MOEDA: case S_PISAO: case S_CASCO: case S_COMBO:
            case S_COGUMELO: case S_CANO:
                n=9000; break;
            default: n=15000; break;
        }
        sfx_frames[s]=(uint32_t)n;

        float acc=0.0f;
        for(int i=0;i<n;i++){
            float t=(float)i/(float)n;
            float env=1.0f-t;
            float freq,val;
            switch(s){
                case S_PULO:
                    freq=380.0f+520.0f*t;
                    val=msin(acc)*13000.0f*(1.0f-t*0.55f); break;
                case S_MOEDA:{
                    int d=(int)(t*2.0f);
                    freq=(d==0)?988.0f:1319.0f;
                    float loc=(t*2.0f)-(float)d;
                    val=msin(acc)*13000.0f*(1.0f-loc*0.35f);
                    break;}
                case S_QUEBRA:
                    freq=520.0f-380.0f*t;
                    val=(msin(acc)*0.4f+(frand()-0.5f)*0.6f)*13000.0f*env*env; break;
                case S_BATE:
                    freq=200.0f-90.0f*t;
                    val=msin(acc)*11000.0f*env*env; break;
                case S_COGUMELO:
                    freq=420.0f+680.0f*t;
                    val=(msin(acc)*0.7f+msin(acc*2.0f)*0.3f)*13000.0f*(1.0f-t*0.4f); break;
                case S_CRESCER:{
                    int d=(int)(t*6.0f);
                    float m[]={1.0f,1.2f,1.4f,1.6f,1.8f,2.0f};
                    freq=440.0f*m[d>5?5:d];
                    float loc=(t*6.0f)-(float)d;
                    val=msin(acc)*13000.0f*(1.0f-loc*0.3f);
                    break;}
                case S_FLOR:{
                    int d=(int)(t*4.0f);
                    float m[]={1.0f,1.5f,2.0f,2.5f};
                    freq=520.0f*m[d>3?3:d];
                    float loc=(t*4.0f)-(float)d;
                    val=(msin(acc)*0.6f+msin(acc*2.0f)*0.4f)*13000.0f*(1.0f-loc*0.35f);
                    break;}
                case S_TIRO:
                    freq=1400.0f-900.0f*t;
                    val=(msin(acc)*0.5f+(frand()-0.5f)*0.5f)*11000.0f*env; break;
                case S_PISAO:
                    freq=300.0f-180.0f*t;
                    val=(msin(acc)*0.5f+(frand()-0.5f)*0.5f)*13000.0f*env*env; break;
                case S_CASCO:
                    freq=680.0f-420.0f*t;
                    val=(msin(acc)*0.6f+msin(acc*1.6f)*0.4f)*13000.0f*env; break;
                case S_CHUTE:
                    freq=240.0f+420.0f*t;
                    val=(msin(acc)*0.5f+(frand()-0.5f)*0.5f)*12000.0f*env; break;
                case S_MORTE:
                    freq=760.0f-700.0f*t;
                    if(freq<40.0f) freq=40.0f;
                    val=(msin(acc)*0.7f+msin(acc*0.5f)*0.3f)*17000.0f*env; break;
                case S_FASE:{
                    int d=(int)(t*7.0f);
                    float m[]={1.0f,1.25f,1.5f,2.0f,1.5f,2.0f,2.5f};
                    freq=440.0f*m[d>6?6:d];
                    float loc=(t*7.0f)-(float)d;
                    val=msin(acc)*15000.0f*(1.0f-loc*0.35f);
                    break;}
                case S_GAMEOVER:{
                    int d=(int)(t*4.0f);
                    float m[]={1.0f,0.8f,0.63f,0.5f};
                    freq=380.0f*m[d>3?3:d];
                    float loc=(t*4.0f)-(float)d;
                    val=(msin(acc)*0.7f+msin(acc*0.5f)*0.3f)*16000.0f*(1.0f-loc*0.4f);
                    break;}
                case S_VIDA:{
                    int d=(int)(t*4.0f);
                    float m[]={1.0f,1.25f,1.5f,2.0f};
                    freq=660.0f*m[d>3?3:d];
                    float loc=(t*4.0f)-(float)d;
                    val=(msin(acc)+msin(acc*1.5f)*0.4f)*12000.0f*(1.0f-loc*0.3f);
                    break;}
                case S_BANDEIRA:{
                    int d=(int)(t*8.0f);
                    float m[]={1.0f,1.125f,1.25f,1.5f,1.667f,2.0f,2.25f,2.5f};
                    freq=440.0f*m[d>7?7:d];
                    float loc=(t*8.0f)-(float)d;
                    val=msin(acc)*14000.0f*(1.0f-loc*0.3f);
                    break;}
                case S_CANO:
                    freq=300.0f-200.0f*t;
                    val=(msin(acc)*0.6f+(frand()-0.5f)*0.4f)*12000.0f*env; break;
                case S_COMBO:
                    freq=800.0f+480.0f*msin(t*24.0f);
                    val=(msin(acc)*0.6f+msin(acc*1.5f)*0.4f)*12000.0f*env; break;
                default:{   /* S_INICIO */
                    int d=(int)(t*5.0f);
                    float m[]={1.0f,1.25f,1.5f,2.0f,2.5f};
                    freq=440.0f*m[d>4?4:d];
                    float loc=(t*5.0f)-(float)d;
                    val=(msin(acc)*0.7f+msin(acc*2.0f)*0.3f)*14000.0f*(1.0f-loc*0.4f);
                    break;}
            }
            acc+=(2.0f*M_PI_F*freq)/sr;
            if(acc>2.0f*M_PI_F) acc-=2.0f*M_PI_F;
            sfx[s][i]=(int16_t)val;
        }
    }
    for(int i=0;i<EV_SLOTS;i++){ ev[i].id=-1; ev[i].pos=0; ev[i].prio=0; }
}

static void Tocar(int id,int prio){
    if(mudo||id<0||id>=N_SFX) return;
    if(prio==0 && ev_cool>0) return;
    int livre=-1;
    for(int i=0;i<EV_SLOTS;i++) if(ev[i].id<0){ livre=i; break; }
    if(livre<0){
        int pior=0;
        for(int i=1;i<EV_SLOTS;i++) if(ev[i].prio<ev[pior].prio) pior=i;
        if(prio<=ev[pior].prio) return;
        livre=pior;
    }
    ev[livre].id=id; ev[livre].pos=0; ev[livre].prio=prio;
    if(prio==0) ev_cool=2;
    mix_tick_count=MIX_TICKS;
}

static void Audio_Stop(void){
    sys_audio_stop(); audio_rodando=false;
    for(int i=0;i<EV_SLOTS;i++){ ev[i].id=-1; ev[i].pos=0; ev[i].prio=0; }
    mix_tick_count=MIX_TICKS;
}

static void Mixar_E_Tocar(void){
    bool tem=false;
    for(int s=0;s<EV_SLOTS;s++) if(ev[s].id>=0){ tem=true; break; }
    if(!tem){ if(audio_rodando){ sys_audio_stop(); audio_rodando=false; } return; }

    for(int i=0;i<MIX_FRAMES;i++){
        float v=0.0f;
        for(int s=0;s<EV_SLOTS;s++){
            if(ev[s].id<0) continue;
            uint32_t idx=ev[s].pos+(uint32_t)i;
            if(idx<sfx_frames[ev[s].id]) v+=(float)sfx[ev[s].id][idx]*0.90f;
        }
        if(v> 32000.0f) v= 32000.0f;
        if(v<-32000.0f) v=-32000.0f;
        int16_t sv=(int16_t)v;
        g_mix[i*2]=sv; g_mix[i*2+1]=sv;
    }
    for(int s=0;s<EV_SLOTS;s++){
        if(ev[s].id<0) continue;
        ev[s].pos+=MIX_FRAMES;
        if(ev[s].pos>=sfx_frames[ev[s].id]){ ev[s].id=-1; ev[s].pos=0; ev[s].prio=0; }
    }
    sys_audio_stop();
    sys_audio_play(g_mix,(uint32_t)(MIX_FRAMES*4),false);
    audio_rodando=true;
    mix_tick_count=0;
}

static void Audio_Tick(void){
    if(ev_cool>0) ev_cool--;
    if(mudo){ if(audio_rodando){ sys_audio_stop(); audio_rodando=false; } return; }
    mix_tick_count++;
    if(mix_tick_count>=MIX_TICKS) Mixar_E_Tocar();
}

/* ============================================================================
   [6] HIGH SCORE
============================================================================ */

static void Carregar_Hiscore(void){
    hiscore=0;
    file_info_t fi;
    if(sys_fat_stat(HS_FILE,&fi)!=0) return;
    if(fi.size<1||fi.size>64) return;
    char buf[64];
    int n=sys_fat_read(HS_FILE,buf,fi.size);
    if(n<1) return;
    buf[n]='\0';
    hiscore=atoi(buf);
    if(hiscore<0) hiscore=0;
}
static void Salvar_Hiscore(void){
    char buf[32]; buf[0]='\0';
    num_cat(buf,sizeof(buf),hiscore);
    s_cat(buf,sizeof(buf),"\n");
    sys_fat_write(HS_FILE,buf,(uint32_t)strlen(buf));
}

/* ============================================================================
   [7] CONSTRUCAO DO MUNDO
============================================================================ */

static void Set(int c,int r,int t){
    if(c<0||c>=WORLD_COLS||r<0||r>=ROWS) return;
    g_mapa[r][c]=(uint8_t)t;
}
static void Q(int c,int r,int item){
    Set(c,r,T_BLOCO_Q);
    if(c>=0&&c<WORLD_COLS&&r>=0&&r<ROWS) g_bloco_item[r][c]=(uint8_t)item;
}
static void Chao(int c0,int c1){
    for(int c=c0;c<=c1;c++){ Set(c,GROUND_ROW,T_CHAO); Set(c,GROUND_ROW+1,T_CHAO); }
}
static void Cano(int c,int altura){
    int topo=GROUND_ROW-altura;
    Set(c,topo,T_CANO_TL); Set(c+1,topo,T_CANO_TR);
    for(int r=topo+1;r<GROUND_ROW;r++){ Set(c,r,T_CANO_BL); Set(c+1,r,T_CANO_BR); }
}
static void Escada(int c0,int alt,int dir){
    for(int k=0;k<alt;k++){
        int c=c0+k*dir;
        for(int r=GROUND_ROW-1-k;r<GROUND_ROW;r++) Set(c,r,T_PEDRA);
    }
}
static void Moedas_Linha(int c0,int c1,int r){
    for(int c=c0;c<=c1;c++) Set(c,r,T_MOEDA);
}

static void Montar_Mundo(void){
    for(int r=0;r<ROWS;r++)
        for(int c=0;c<WORLD_COLS;c++){
            g_mapa[r][c]=T_VAZIO;
            g_bloco_item[r][c]=BI_MOEDA;
        }

    /* chao com pocos */
    Chao(0,68);
    Chao(71,85);
    Chao(89,152);
    Chao(155,211);

    /* --- trecho inicial: apresentacao --- */
    Q(16,9,BI_MOEDA);
    Set(20,9,T_TIJOLO);
    Q(21,9,BI_COGUMELO);
    Set(22,9,T_TIJOLO);
    Q(23,9,BI_MOEDA);
    Set(24,9,T_TIJOLO);
    Q(22,5,BI_MOEDA);

    Cano(28,2);
    Cano(38,3);
    Cano(46,4);
    Cano(57,4);

    /* pocos com moedas em cima */
    Moedas_Linha(69,70,8);
    Moedas_Linha(86,88,8);

    /* --- secao de tijolos e cogumelo escondido --- */
    Set(77,9,T_TIJOLO);
    Q(78,9,BI_COGUMELO);
    Set(79,9,T_TIJOLO);
    Moedas_Linha(80,83,5);
    Set(80,5,T_TIJOLO); Set(81,5,T_TIJOLO);
    Set(82,5,T_TIJOLO); Set(83,5,T_TIJOLO);

    Set(91,9,T_TIJOLO);
    Set(92,9,T_TIJOLO);
    Q(93,9,BI_FLOR);
    Set(94,9,T_TIJOLO);

    Set(94,5,T_TIJOLO); Set(95,5,T_TIJOLO); Set(96,5,T_TIJOLO);
    Q(97,5,BI_MOEDA);
    Set(98,5,T_TIJOLO);

    /* --- plataforma suspensa --- */
    for(int c=100;c<=106;c++) Set(c,7,T_PEDRA);
    Moedas_Linha(101,105,6);

    Cano(109,2);
    Set(112,9,T_TIJOLO);
    Q(113,9,BI_VIDA);
    Set(114,9,T_TIJOLO);

    /* --- escadaria e buraco --- */
    Escada(118,4,1);
    Escada(125,4,-1);
    Moedas_Linha(122,124,7);

    Cano(130,3);
    Set(134,9,T_TIJOLO);
    Q(135,9,BI_MOEDA);
    Q(136,9,BI_COGUMELO);
    Set(137,9,T_TIJOLO);

    for(int c=140;c<=146;c++) Set(c,6,T_PEDRA);
    Moedas_Linha(141,145,5);

    Cano(148,2);

    /* --- reta final --- */
    Set(158,9,T_TIJOLO);
    Q(159,9,BI_FLOR);
    Set(160,9,T_TIJOLO);
    Moedas_Linha(163,167,8);

    Escada(170,4,1);
    Escada(177,4,-1);

    Cano(182,3);
    Q(186,9,BI_MOEDA);
    Set(187,9,T_TIJOLO);
    Q(188,9,BI_MOEDA);

    /* escada final ate a bandeira */
    for(int k=0;k<8;k++)
        for(int r=GROUND_ROW-1-k;r<GROUND_ROW;r++)
            Set(192+k,r,T_PEDRA);

    bandeira_x=203;
    Set(203,GROUND_ROW-1,T_PEDRA);
    for(int r=3;r<GROUND_ROW-1;r++) Set(203,r,T_MASTRO);
    Set(203,2,T_TOPO);
}

/* ============================================================================
   [8] SPAWN DE INIMIGOS
============================================================================ */

static void Add_Inimigo(int tipo,float px,float py){
    for(int i=0;i<MAX_INIM;i++){
        if(g_inim[i].ativo) continue;
        g_inim[i].tipo=tipo;
        g_inim[i].x=px; g_inim[i].y=py;
        g_inim[i].vx=(tipo==I_PLANTA)?0:-1.15f;
        g_inim[i].vy=0;
        g_inim[i].estado=0;
        g_inim[i].ativo=true;
        g_inim[i].anim=rand_int(30);
        g_inim[i].timer=0;
        g_inim[i].dir=-1;
        return;
    }
}

static void Popular_Inimigos(void){
    for(int i=0;i<MAX_INIM;i++) g_inim[i].ativo=false;

    static const int goombas[]={22,32,41,52,60,63,80,82,96,99,104,
                                114,116,133,138,143,160,165,185,190};
    for(unsigned k=0;k<sizeof(goombas)/sizeof(goombas[0]);k++)
        Add_Inimigo(I_GOOMBA,(float)(goombas[k]*TILE),(float)((GROUND_ROW-1)*TILE));

    static const int koopas[]={48,74,107,127,151,175,196};
    for(unsigned k=0;k<sizeof(koopas)/sizeof(koopas[0]);k++)
        Add_Inimigo(I_KOOPA,(float)(koopas[k]*TILE),(float)((GROUND_ROW-2)*TILE));

    /* plantas nos canos altos */
    static const int canos[]={46,57,130,182};
    for(unsigned k=0;k<sizeof(canos)/sizeof(canos[0]);k++){
        int c=canos[k];
        int topo=0;
        for(int r=0;r<GROUND_ROW;r++)
            if(g_mapa[r][c]==T_CANO_TL){ topo=r; break; }
        Add_Inimigo(I_PLANTA,(float)(c*TILE),(float)(topo*TILE));
    }
}

/* ============================================================================
   [9] COLISAO
============================================================================ */

static bool Solida(int t){
    return (t==T_CHAO||t==T_TIJOLO||t==T_BLOCO_Q||t==T_BLOCO_USADO||
            t==T_PEDRA||t==T_CANO_TL||t==T_CANO_TR||t==T_CANO_BL||t==T_CANO_BR);
}

static int Cel(int c,int r){
    if(c<0||c>=WORLD_COLS) return T_VAZIO;
    if(r<0) return T_VAZIO;
    if(r>=ROWS) return T_VAZIO;
    return g_mapa[r][c];
}

/* Varre as celulas cobertas pelo retangulo e retorna a primeira solida */
static bool Ret_Solido(float x,float y,int w,int h,int* cc,int* cr){
    int c0=(int)(x/TILE);
    int c1=(int)((x+w-1)/TILE);
    int r0=(int)(y/TILE);
    int r1=(int)((y+h-1)/TILE);
    for(int r=r0;r<=r1;r++)
        for(int c=c0;c<=c1;c++)
            if(Solida(Cel(c,r))){ if(cc)*cc=c; if(cr)*cr=r; return true; }
    return false;
}

/* ============================================================================
   [10] BLOCOS E ITENS
============================================================================ */

static void Spawn_Item(int tipo,float x,float y){
    for(int i=0;i<MAX_ITENS;i++){
        if(g_itens[i].ativo) continue;
        g_itens[i].tipo=tipo;
        g_itens[i].x=x; g_itens[i].y=y;
        g_itens[i].vx=(tipo==IT_FLOR)?0:1.6f;
        g_itens[i].vy=0;
        g_itens[i].ativo=true;
        g_itens[i].saindo=(tipo==IT_FLOR)?24:20;
        g_itens[i].anim=0;
        return;
    }
}

static void Bater_Bloco(int c,int r){
    int t=Cel(c,r);
    if(t==T_BLOCO_Q){
        int item=g_bloco_item[r][c];
        g_mapa[r][c]=T_BLOCO_USADO;
        float bx=(float)(c*TILE), by=(float)(r*TILE);
        if(item==BI_MOEDA){
            moedas++; score+=200;
            Moeda_Pop(bx+TILE*0.5f,by-TILE*0.5f,200);
            Tocar(S_MOEDA,0);
        } else if(item==BI_COGUMELO){
            Spawn_Item(IT_COGUMELO,bx,by);
            Tocar(S_COGUMELO,1);
        } else if(item==BI_FLOR){
            Spawn_Item(IT_FLOR,bx,by);
            Tocar(S_COGUMELO,1);
        } else {
            Spawn_Item(IT_VIDA,bx,by);
            Tocar(S_COGUMELO,1);
        }
        Spawn_Parts(GX+bx-cam_x+TILE*0.5f,GY+by+TILE*0.5f,0xFFD040,5);
    }
    else if(t==T_TIJOLO){
        if(g_p.modo>M_PEQUENO){
            g_mapa[r][c]=T_VAZIO;
            score+=50;
            Tocar(S_QUEBRA,0);
            float bx=(float)(c*TILE), by=(float)(r*TILE);
            Spawn_Parts(GX+bx-cam_x+TILE*0.5f,GY+by+TILE*0.5f,0xC06030,12);
            shake=3;
        } else {
            Tocar(S_BATE,0);
        }
    }
    else if(t==T_BLOCO_USADO||t==T_PEDRA||t==T_CHAO){
        Tocar(S_BATE,0);
    }

    /* inimigos em cima do bloco sao derrubados */
    for(int i=0;i<MAX_INIM;i++){
        if(!g_inim[i].ativo) continue;
        int ic=(int)((g_inim[i].x+TILE*0.5f)/TILE);
        int ir=(int)((g_inim[i].y+TILE)/TILE);
        if(ic==c && ir==r){
            g_inim[i].ativo=false;
            score+=100;
            Spawn_Parts(GX+g_inim[i].x-cam_x+TILE*0.5f,
                        GY+g_inim[i].y+TILE*0.5f,0xA06030,10);
            Tocar(S_PISAO,0);
        }
    }
}

static void Coletar_Moedas(void){
    int c0=(int)(g_p.x/TILE);
    int c1=(int)((g_p.x+g_p.w-1)/TILE);
    int r0=(int)(g_p.y/TILE);
    int r1=(int)((g_p.y+g_p.h-1)/TILE);
    for(int r=r0;r<=r1;r++)
        for(int c=c0;c<=c1;c++)
            if(Cel(c,r)==T_MOEDA){
                g_mapa[r][c]=T_VAZIO;
                moedas++; score+=200;
                Tocar(S_MOEDA,0);
                Moeda_Pop((float)(c*TILE+TILE*0.5f),(float)(r*TILE),200);
            }
}

/* ============================================================================
   [11] DANO E MORTE
============================================================================ */

static void Perder_Vida(void);

static void Machucar(void){
    if(g_p.invenc>0 || morte_timer>0) return;
    if(g_p.modo==M_FOGO){ g_p.modo=M_GRANDE; g_p.invenc=INVENC_FRAMES; Tocar(S_CANO,1); Msg("PERDEU O FOGO"); return; }
    if(g_p.modo==M_GRANDE){
        g_p.modo=M_PEQUENO;
        g_p.h=TILE-4;
        g_p.y += TILE;
        g_p.invenc=INVENC_FRAMES;
        Tocar(S_CANO,1);
        Msg("ENCOLHEU!");
        return;
    }
    Perder_Vida();
}

static void Perder_Vida(void){
    if(morte_timer>0) return;
    vidas--;
    morte_timer=MORTE_FRAMES;
    g_p.vy=-10.0f;
    g_p.vx=0;
    shake=12; flash=8;
    Tocar(S_MORTE,2);
}

static void Reiniciar_Posicao(void){
    g_p.x=3.0f*TILE;
    g_p.y=(float)((GROUND_ROW-1)*TILE);
    g_p.vx=0; g_p.vy=0;
    g_p.modo=M_PEQUENO;
    g_p.w=TILE-10; g_p.h=TILE-4;
    g_p.face=1;
    g_p.no_chao=false;
    g_p.invenc=60;
    g_p.vivo=true;
    cam_x=0;
    tempo_restante=400;
    tempo_cont=0;
    for(int i=0;i<MAX_ITENS;i++) g_itens[i].ativo=false;
    for(int i=0;i<MAX_TIROS;i++) g_tiros[i].vida=0;
    Popular_Inimigos();
}

static void Apos_Morte(void){
    if(vidas<=0){
        game_over=true;
        Tocar(S_GAMEOVER,2);
        if(score>hiscore){ hiscore=score; Salvar_Hiscore(); Msg("NOVO RECORDE!"); }
        return;
    }
    Reiniciar_Posicao();
    Msg("VIDA PERDIDA");
}

/* ============================================================================
   [12] MOVIMENTO DO JOGADOR
============================================================================ */

static void Aplicar_Dimensoes(void){
    int novo_h = (g_p.modo==M_PEQUENO) ? (TILE-4) : (TILE*2-6);
    if(novo_h!=g_p.h){
        float dif=(float)(novo_h-g_p.h);
        g_p.y -= dif;
        g_p.h=novo_h;
    }
    g_p.w=TILE-10;
}

static void Mover_Jogador(void){
    /* ------------------------------------------------------------------
       CONTROLE POR ESTADO FISICO
       
       As variaveis k_esq / k_dir / k_corre agora vem do bitmask do
       kernel, atualizado a cada frame no loop principal. Elas refletem
       o estado REAL da tecla: ligada enquanto pressionada, desligada no
       instante em que solta. Nao ha mais holds que decaem.
    ------------------------------------------------------------------ */
    float alvo=0;
    if(k_esq) alvo-=1;
    if(k_dir) alvo+=1;

    float vmax = k_corre ? VEL_CORRER : VEL_ANDAR;

    bool no_ar = !g_p.no_chao;
    float acel = no_ar ? ACEL*0.90f : ACEL;

    if(alvo!=0){
        g_p.vx += alvo*acel;
        if(g_p.vx> vmax) g_p.vx= vmax;
        if(g_p.vx<-vmax) g_p.vx=-vmax;
        g_p.face=(alvo>0)?1:-1;
        g_p.anim++;
    } else {
        /* sem tecla: para rapido no chao, conserva impulso no ar */
        float at = no_ar ? (ATRITO*0.35f) : (ATRITO*2.4f);
        if(g_p.vx>0){ g_p.vx-=at; if(g_p.vx<0) g_p.vx=0; }
        if(g_p.vx<0){ g_p.vx+=at; if(g_p.vx>0) g_p.vx=0; }
    }

    /* --- coyote e buffer de pulo --- */
    if(g_p.no_chao) g_p.coyote=COYOTE;
    else if(g_p.coyote>0) g_p.coyote--;

    if(g_p.jump_buf>0) g_p.jump_buf--;

    if(g_p.jump_buf>0 && g_p.coyote>0){
        float forca = (fabsf_(g_p.vx)>VEL_ANDAR*0.9f) ? PULO_FORTE : PULO_FRACO;
        g_p.vy=forca;
        g_p.no_chao=false;
        g_p.pulando=true;
        g_p.coyote=0;
        g_p.jump_buf=0;
        Tocar(S_PULO,0);
    }

    /* soltar o botao corta a subida: altura variavel de verdade */
    if(g_p.pulando && !k_pulo && g_p.vy<0){
        g_p.vy*=PULO_CORTE;
        g_p.pulando=false;
    }
    if(g_p.vy>=0) g_p.pulando=false;

    /* --- gravidade --- */
    g_p.vy+=GRAV;
    if(g_p.vy>QUEDA_MAX) g_p.vy=QUEDA_MAX;

    /* --- eixo X --- */
    float nx=g_p.x+g_p.vx;
    if(nx<0) nx=0;
    if(nx>WORLD_COLS*TILE-g_p.w) nx=(float)(WORLD_COLS*TILE-g_p.w);

    int cc,cr;
    if(Ret_Solido(nx,g_p.y,g_p.w,g_p.h,&cc,&cr)){
        if(g_p.vx>0) nx=(float)(cc*TILE-g_p.w);
        else if(g_p.vx<0) nx=(float)((cc+1)*TILE);
        g_p.vx=0;
    }
    g_p.x=nx;

    /* --- eixo Y --- */
    float ny=g_p.y+g_p.vy;
    g_p.no_chao=false;
    if(Ret_Solido(g_p.x,ny,g_p.w,g_p.h,&cc,&cr)){
        if(g_p.vy>0){
            ny=(float)(cr*TILE-g_p.h);
            g_p.no_chao=true;
            g_p.vy=0;
        } else if(g_p.vy<0){
            ny=(float)((cr+1)*TILE);
            g_p.vy=0;
            Bater_Bloco(cc,cr);
        }
    }
    g_p.y=ny;

    if(g_p.y>ROWS*TILE+40) Perder_Vida();

    Coletar_Moedas();

    /* --- camera --- */
    float alvo_cam=g_p.x-GW*0.38f;
    if(alvo_cam<cam_x) alvo_cam=cam_x;
    float max_cam=(float)(WORLD_COLS*TILE-GW);
    if(alvo_cam>max_cam) alvo_cam=max_cam;
    cam_x += (alvo_cam-cam_x)*0.22f;
    if(cam_x<0) cam_x=0;
    if(cam_x>max_cam) cam_x=max_cam;
}

/* ============================================================================
   [13] TIROS
============================================================================ */

static void Atirar(void){
    if(g_p.modo!=M_FOGO || g_p.tiro_cool>0) return;
    int ativos=0;
    for(int i=0;i<MAX_TIROS;i++) if(g_tiros[i].vida>0) ativos++;
    if(ativos>=2) return;

    for(int i=0;i<MAX_TIROS;i++){
        if(g_tiros[i].vida>0) continue;
        g_tiros[i].x=g_p.x+((g_p.face>0)?g_p.w:-6);
        g_tiros[i].y=g_p.y+g_p.h*0.35f;
        g_tiros[i].vx=g_p.face*6.4f;
        g_tiros[i].vy=-2.0f;
        g_tiros[i].vida=140;
        g_p.tiro_cool=16;
        Tocar(S_TIRO,0);
        return;
    }
}

static void Update_Tiros(void){
    if(g_p.tiro_cool>0) g_p.tiro_cool--;

    for(int i=0;i<MAX_TIROS;i++){
        if(g_tiros[i].vida<=0) continue;
        Tiro* t=&g_tiros[i];
        t->vida--;
        t->vy+=0.45f;
        if(t->vy>7.0f) t->vy=7.0f;

        float nx=t->x+t->vx;
        int cc,cr;
        if(Ret_Solido(nx,t->y,8,8,&cc,&cr)){ t->vida=0; continue; }
        t->x=nx;

        float ny=t->y+t->vy;
        if(Ret_Solido(t->x,ny,8,8,&cc,&cr)){
            if(t->vy>0){ t->y=(float)(cr*TILE-8); t->vy=-4.6f; }
            else { t->vida=0; continue; }
        } else t->y=ny;

        if(t->x<cam_x-40 || t->x>cam_x+GW+40) t->vida=0;

        for(int k=0;k<MAX_INIM;k++){
            Inimigo* e=&g_inim[k];
            if(!e->ativo || e->tipo==I_PLANTA) continue;
            if(fabsf_(e->x-t->x)<TILE*0.7f && fabsf_(e->y-t->y)<TILE*0.8f){
                e->ativo=false;
                t->vida=0;
                score+=200;
                Spawn_Parts(GX+e->x-cam_x+TILE*0.5f,GY+e->y+TILE*0.5f,0xFF8030,12);
                Tocar(S_PISAO,0);
                break;
            }
        }
    }
}

/* ============================================================================
   [14] INIMIGOS
============================================================================ */

static void Update_Inimigos(void){
    for(int i=0;i<MAX_INIM;i++){
        Inimigo* e=&g_inim[i];
        if(!e->ativo) continue;

        /* so atualiza quem esta perto da tela */
        if(e->x<cam_x-TILE*3 || e->x>cam_x+GW+TILE*6) continue;

        e->anim++;

        /* ------------------------------------------------------------------
           PLANTA DE CANO
           Oscila em torno do topo do cano. Nao emerge se o jogador
           estiver sobre a boca. Todo o tratamento dela termina aqui.
        ------------------------------------------------------------------ */
        if(e->tipo==I_PLANTA){
            e->timer++;

            int c=(int)(e->x/TILE);
            int topo=0;
            for(int r=0;r<GROUND_ROW;r++)
                if(g_mapa[r][c]==T_CANO_TL){ topo=r; break; }

            float y_base=(float)(topo*TILE);
            float fase=(float)(e->timer%200);
            float off;
            if(fase<60)       off=-(fase/60.0f)*TILE;
            else if(fase<110) off=-TILE;
            else if(fase<170) off=-TILE+((fase-110)/60.0f)*TILE;
            else              off=0;

            if(fabsf_(g_p.x-e->x)<TILE*1.2f && off>-TILE*0.4f) off=0;
            e->y=y_base+off;

            /* dano por contato: a planta nao pode ser pisada */
            if(morte_timer==0 && g_p.invenc==0){
                if(fabsf_((e->x+TILE*0.5f)-(g_p.x+g_p.w*0.5f)) < TILE*0.75f &&
                   fabsf_((e->y+TILE*0.5f)-(g_p.y+g_p.h*0.5f)) < (TILE+g_p.h)*0.45f){
                    Machucar();
                }
            }
            continue;
        }

        /* ------------------------------------------------------------------
           GOOMBA E KOOPA
        ------------------------------------------------------------------ */

        /* --- gravidade --- */
        e->vy+=GRAV;
        if(e->vy>QUEDA_MAX) e->vy=QUEDA_MAX;

        int eh=(e->tipo==I_KOOPA && e->estado>0)?(TILE-6):(TILE-2);
        int ew=TILE-6;

        /* --- eixo X --- */
        float nx=e->x+e->vx;
        int cc,cr;
        if(Ret_Solido(nx,e->y,ew,eh,&cc,&cr)){
            if(e->vx>0) nx=(float)(cc*TILE-ew);
            else        nx=(float)((cc+1)*TILE);
            e->vx=-e->vx;
            e->dir=-e->dir;
            if(e->estado==2){ Tocar(S_BATE,0); shake=2; }
        }
        e->x=nx;

        /* --- eixo Y --- */
        float ny=e->y+e->vy;
        if(Ret_Solido(e->x,ny,ew,eh,&cc,&cr)){
            if(e->vy>0){ ny=(float)(cr*TILE-eh); e->vy=0; }
            else       { ny=(float)((cr+1)*TILE); e->vy=0; }
        }
        e->y=ny;

        if(e->y>ROWS*TILE+40){ e->ativo=false; continue; }

        /* --- casco girando destroi outros inimigos em cadeia --- */
        if(e->estado==2){
            for(int k=0;k<MAX_INIM;k++){
                if(k==i||!g_inim[k].ativo) continue;
                Inimigo* o=&g_inim[k];
                if(o->tipo==I_PLANTA) continue;
                if(fabsf_(o->x-e->x)<TILE*0.7f && fabsf_(o->y-e->y)<TILE*0.8f){
                    o->ativo=false;
                    combo_casco++;
                    if(combo_casco>combo_max) combo_max=combo_casco;
                    int mult=combo_casco>4?4:combo_casco;
                    int pts=100*(1<<mult);
                    score+=pts;
                    Spawn_Parts(GX+o->x-cam_x+TILE*0.5f,GY+o->y+TILE*0.5f,0x40C060,12);
                    Tocar(S_CASCO,1);
                    if(combo_casco>1) Tocar(S_COMBO,1);
                }
            }
        }

        /* --- colisao com o jogador --- */
        if(morte_timer>0 || g_p.invenc>0) continue;

        if(fabsf_((e->x+ew*0.5f)-(g_p.x+g_p.w*0.5f)) < (ew+g_p.w)*0.45f &&
           fabsf_((e->y+eh*0.5f)-(g_p.y+g_p.h*0.5f)) < (eh+g_p.h)*0.45f){

            bool pisando = (g_p.vy>0.8f) &&
                           ((g_p.y+g_p.h) - e->y < TILE*0.55f);

            if(pisando){
                /* quica ao pisar: mais alto se estiver segurando o pulo */
                g_p.vy = k_pulo ? -10.6f : -7.6f;

                if(e->tipo==I_GOOMBA){
                    e->ativo=false;
                    score+=100;
                    Spawn_Parts(GX+e->x-cam_x+TILE*0.5f,GY+e->y+TILE*0.5f,0xA06030,10);
                    Tocar(S_PISAO,0);
                } else {
                    if(e->estado==0){
                        /* koopa andando -> vira casco parado */
                        e->estado=1; e->vx=0; e->timer=0;
                        e->y += TILE*0.5f;
                        Tocar(S_CASCO,0);
                        score+=100;
                    } else if(e->estado==2){
                        /* casco girando -> para */
                        e->estado=1; e->vx=0; e->timer=0;
                        Tocar(S_CASCO,0);
                    } else {
                        /* casco parado pisado -> chuta */
                        e->estado=2;
                        combo_casco=0;
                        e->vx=(g_p.x+g_p.w*0.5f < e->x+ew*0.5f)?5.4f:-5.4f;
                        Tocar(S_CHUTE,0);
                        score+=50;
                    }
                }
            }
            else if(e->estado==1){
                /* encostou no casco parado: chuta na direcao oposta */
                e->estado=2;
                combo_casco=0;
                e->vx=(g_p.x+g_p.w*0.5f < e->x+ew*0.5f)?5.4f:-5.4f;
                Tocar(S_CHUTE,0);
            }
            else {
                Machucar();
            }
        }

        /* casco parado volta a andar depois de um tempo */
        if(e->estado==1){
            e->timer++;
            if(e->timer>360){
                e->estado=0;
                e->vx=-1.15f;
                e->dir=-1;
                e->y -= TILE*0.5f;
            }
        }
    }
}

/* ============================================================================
   [15] ITENS
============================================================================ */

static void Update_Itens(void){
    for(int i=0;i<MAX_ITENS;i++){
        Item* it=&g_itens[i];
        if(!it->ativo) continue;
        it->anim++;

        if(it->saindo>0){
            it->saindo--;
            it->y -= (float)TILE/20.0f;
            continue;
        }

        if(it->tipo!=IT_FLOR){
            it->vy+=GRAV;
            if(it->vy>QUEDA_MAX) it->vy=QUEDA_MAX;

            int cc,cr;
            float nx=it->x+it->vx;
            if(Ret_Solido(nx,it->y,TILE-8,TILE-6,&cc,&cr)){
                if(it->vx>0) nx=(float)(cc*TILE-(TILE-8));
                else         nx=(float)((cc+1)*TILE);
                it->vx=-it->vx;
            }
            it->x=nx;

            float ny=it->y+it->vy;
            if(Ret_Solido(it->x,ny,TILE-8,TILE-6,&cc,&cr)){
                if(it->vy>0){ ny=(float)(cr*TILE-(TILE-6)); it->vy=0; }
                else        { ny=(float)((cr+1)*TILE); it->vy=0; }
            }
            it->y=ny;

            if(it->y>ROWS*TILE+40){ it->ativo=false; continue; }
        }

        /* coleta */
        if(fabsf_((it->x+TILE*0.5f)-(g_p.x+g_p.w*0.5f))<(TILE+g_p.w)*0.45f &&
           fabsf_((it->y+TILE*0.5f)-(g_p.y+g_p.h*0.5f))<(TILE+g_p.h)*0.45f){
            it->ativo=false;
            if(it->tipo==IT_COGUMELO){
                if(g_p.modo==M_PEQUENO){ g_p.modo=M_GRANDE; Aplicar_Dimensoes(); Tocar(S_CRESCER,1); Msg("CRESCEU!"); }
                else { score+=1000; Tocar(S_MOEDA,1); }
                score+=1000;
            } else if(it->tipo==IT_FLOR){
                g_p.modo=M_FOGO; Aplicar_Dimensoes();
                score+=1000;
                Tocar(S_FLOR,1);
                Msg("PODER DE FOGO!");
            } else {
                vidas++;
                if(vidas>9) vidas=9;
                Tocar(S_VIDA,2);
                Msg("VIDA EXTRA!");
            }
            Spawn_Parts(GX+it->x-cam_x+TILE*0.5f,GY+it->y+TILE*0.5f,0xFFFFFF,12);
            if(score>hiscore){ hiscore=score; Salvar_Hiscore(); }
        }
    }
}

/* ============================================================================
   [16] UPDATE GERAL
============================================================================ */

static void Update_Parts(void){
    for(int i=0;i<MAX_PARTS;i++){
        Particula* p=&g_parts[i];
        if(p->vida<=0) continue;
        p->x+=p->dx; p->y+=p->dy;
        p->dy+=0.22f; p->dx*=0.98f;
        p->vida--;
    }
    for(int i=0;i<MAX_MOEDAS_FX;i++){
        MoedaFX* m=&g_mfx[i];
        if(m->vida<=0) continue;
        m->y+=m->vy; m->vy+=0.42f;
        m->vida--;
    }
}

/* Holds de direcao decaem por frame: enquanto a tecla e segurada o
   teclado repete e renova o valor; ao soltar, expira e o personagem para.
   Valor baixo = resposta rapida ao soltar. */
static void Decair_Holds(void){
    if(h_esq>0){ h_esq--; if(!h_esq) k_esq=false; }
    if(h_dir>0){ h_dir--; if(!h_dir) k_dir=false; }
    if(h_corre>0){ h_corre--; if(!h_corre) k_corre=false; }
}

static void Checar_Bandeira(void){
    float bx=(float)(bandeira_x*TILE);
    if(g_p.x+g_p.w > bx && g_p.x < bx+TILE){
        fase_limpa=true;
        int altura_bonus = (int)((GROUND_ROW*TILE - g_p.y)/TILE)*100;
        if(altura_bonus<100) altura_bonus=100;
        if(altura_bonus>2000) altura_bonus=2000;
        score += altura_bonus + tempo_restante*50;
        fim_timer=180;
        Tocar(S_BANDEIRA,2);
        if(score>hiscore){ hiscore=score; Salvar_Hiscore(); }
        Msg("BANDEIRA!");
    }
}

static void Update_Game(void){
    tick++;
    Audio_Tick();
    if(msg_timer>0) msg_timer--;
    if(shake>0) shake--;
    if(flash>0) flash--;
    Update_Parts();
    Decair_Holds();

    if(game_over||esperando||pausado) return;

    if(fase_limpa){
        if(fim_timer>0) fim_timer--;
        /* desliza ate o castelo */
        g_p.x += 2.0f;
        g_p.vy += GRAV;
        float ny=g_p.y+g_p.vy;
        int cc,cr;
        if(Ret_Solido(g_p.x,ny,g_p.w,g_p.h,&cc,&cr)){
            g_p.y=(float)(cr*TILE-g_p.h); g_p.vy=0;
        } else g_p.y=ny;
        float alvo=g_p.x-GW*0.38f;
        float mx=(float)(WORLD_COLS*TILE-GW);
        if(alvo>mx) alvo=mx;
        if(alvo>cam_x) cam_x+=(alvo-cam_x)*0.2f;
        return;
    }

    if(morte_timer>0){
        morte_timer--;
        g_p.vy+=GRAV*0.7f;
        g_p.y+=g_p.vy;
        if(morte_timer==0) Apos_Morte();
        return;
    }

    if(g_p.invenc>0) g_p.invenc--;

    /* relogio do jogo */
    tempo_cont++;
    if(tempo_cont>=24){
        tempo_cont=0;
        tempo_restante--;
        if(tempo_restante<=0){ tempo_restante=0; Perder_Vida(); }
        else if(tempo_restante==100) Msg("TEMPO ACABANDO!");
    }

    Mover_Jogador();
    Update_Tiros();
    Update_Inimigos();
    Update_Itens();
    Checar_Bandeira();

    if(moedas>=100){
        moedas-=100;
        vidas++;
        if(vidas>9) vidas=9;
        Tocar(S_VIDA,2);
        Msg("100 MOEDAS: VIDA EXTRA!");
    }
}

/* ============================================================================
   [17] RENDER
============================================================================ */

static void Draw_Ceu(void){
    /* 8 faixas de azul, mais claro embaixo */
    for(int i=0;i<8;i++){
        int fh=GH/8;
        int fy=GY+i*fh;
        if(i==7) fh=GH-7*(GH/8);
        uint32_t c=0x2060C0 + (uint32_t)i*0x040604;
        graphics_fill_rect(GX,fy,GW,fh,c);
    }

    /* nuvens com parallax lento */
    int off=(int)(cam_x*0.25f);
    for(int k=0;k<10;k++){
        int bx=GX+((k*230 - off)%(GW+260));
        if(bx<GX-90) bx+=GW+260;
        int by=GY+30+((k*37)%90);
        uint32_t nc=0xF0F8FF;
        graphics_fill_rect(bx+10,by+8,54,14,nc);
        graphics_fill_rect(bx+18,by+2,34,10,nc);
        graphics_fill_rect(bx+4,by+12,66,8,nc);
        graphics_fill_rect(bx+24,by-2,20,8,nc);
    }

    /* montanhas ao fundo */
    int off2=(int)(cam_x*0.45f);
    for(int k=0;k<8;k++){
        int bx=GX+((k*300 - off2)%(GW+320));
        if(bx<GX-140) bx+=GW+320;
        int by=GY+GH-140;
        for(int s=0;s<7;s++){
            int w=120-s*16;
            graphics_fill_rect(bx+s*8,by+s*10,w,10,Shade(0x30A050,-s*6));
        }
    }
}

static void Draw_Tile(int t,int px,int py,int c,int r){
    switch(t){
        case T_CHAO:
            graphics_fill_rect(px,py,TILE,TILE,0xC07030);
            graphics_fill_rect(px,py,TILE,4,0xE09050);
            graphics_fill_rect(px,py+TILE-4,TILE,4,0x804020);
            graphics_fill_rect(px+2,py+6,12,10,0xA06028);
            graphics_fill_rect(px+18,py+6,12,10,0xA06028);
            graphics_fill_rect(px+2,py+20,12,8,0xA06028);
            graphics_fill_rect(px+18,py+20,12,8,0xA06028);
            break;
        case T_TIJOLO:
            graphics_fill_rect(px,py,TILE,TILE,0xC05828);
            graphics_fill_rect(px,py,TILE,3,0xE07848);
            graphics_fill_rect(px,py+14,TILE,2,0x803818);
            graphics_fill_rect(px+15,py+2,2,12,0x803818);
            graphics_fill_rect(px+7,py+17,2,13,0x803818);
            graphics_fill_rect(px+23,py+17,2,13,0x803818);
            break;
        case T_BLOCO_Q:{
            int pulso=(tick/12)%3;
            uint32_t base=(pulso==0)?0xE0A020:((pulso==1)?0xF0B830:0xD09018);
            graphics_fill_rect(px,py,TILE,TILE,base);
            graphics_fill_rect(px,py,TILE,3,Shade(base,50));
            graphics_fill_rect(px,py+TILE-3,TILE,3,Shade(base,-50));
            Borda(px,py,TILE,TILE,0x603010);
            /* ponto de interrogacao */
            graphics_fill_rect(px+12,py+8,8,3,0x603010);
            graphics_fill_rect(px+18,py+11,3,5,0x603010);
            graphics_fill_rect(px+14,py+15,5,3,0x603010);
            graphics_fill_rect(px+14,py+21,4,4,0x603010);
            break;}
        case T_BLOCO_USADO:
            graphics_fill_rect(px,py,TILE,TILE,0x906030);
            graphics_fill_rect(px,py,TILE,3,0xB08050);
            graphics_fill_rect(px,py+TILE-3,TILE,3,0x604020);
            Borda(px,py,TILE,TILE,0x503010);
            break;
        case T_PEDRA:
            graphics_fill_rect(px,py,TILE,TILE,0xA0A0B0);
            graphics_fill_rect(px,py,TILE,3,0xC8C8D8);
            graphics_fill_rect(px,py+TILE-3,TILE,3,0x606070);
            graphics_fill_rect(px+4,py+6,8,8,0x8888A0);
            graphics_fill_rect(px+20,py+18,8,8,0x8888A0);
            break;
        case T_CANO_TL:
            graphics_fill_rect(px,py,TILE,TILE,0x20A030);
            graphics_fill_rect(px,py,TILE,6,0x40D050);
            graphics_fill_rect(px,py,4,TILE,0x60E070);
            graphics_fill_rect(px,py+6,TILE,2,0x106020);
            break;
        case T_CANO_TR:
            graphics_fill_rect(px,py,TILE,TILE,0x20A030);
            graphics_fill_rect(px,py,TILE,6,0x40D050);
            graphics_fill_rect(px+TILE-4,py,4,TILE,0x106020);
            graphics_fill_rect(px,py+6,TILE,2,0x106020);
            break;
        case T_CANO_BL:
            graphics_fill_rect(px+3,py,TILE-3,TILE,0x20A030);
            graphics_fill_rect(px+3,py,4,TILE,0x60E070);
            break;
        case T_CANO_BR:
            graphics_fill_rect(px,py,TILE-3,TILE,0x20A030);
            graphics_fill_rect(px+TILE-7,py,4,TILE,0x106020);
            break;
        case T_MOEDA:{
            int f=(tick/8)%4;
            int w=(f==0)?10:((f==2)?4:7);
            int ox=(TILE-w)/2;
            graphics_fill_rect(px+ox,py+8,w,16,0xFFD020);
            graphics_fill_rect(px+ox,py+8,w,3,0xFFF080);
            if(w>5) graphics_fill_rect(px+ox+2,py+12,w-4,8,0xC09010);
            break;}
        case T_MASTRO:
            graphics_fill_rect(px+TILE/2-2,py,4,TILE,0xC0C0C8);
            graphics_fill_rect(px+TILE/2-2,py,2,TILE,0xE8E8F0);
            break;
        case T_TOPO:
            graphics_fill_rect(px+TILE/2-5,py+8,10,10,0x40E040);
            graphics_fill_rect(px+TILE/2-2,py+18,4,TILE-18,0xC0C0C8);
            break;
        default: break;
    }
    (void)c; (void)r;
}

static void Draw_Mario(int px,int py){
    if(g_p.invenc>0 && (tick/3)%2==0) return;

    bool grande=(g_p.modo!=M_PEQUENO);
    uint32_t roupa=(g_p.modo==M_FOGO)?0xF0F0F0:0xE02020;
    uint32_t macacao=(g_p.modo==M_FOGO)?0xE02020:0x2050D0;
    uint32_t pele=0xFFC090;
    uint32_t sapato=0x603010;

    int passo=(g_p.anim/5)%2;
    bool andando=(fabsf_(g_p.vx)>0.4f && g_p.no_chao);
    bool no_ar=!g_p.no_chao;

    if(!grande){
        /* --- pequeno: 22x28 --- */
        int bx=px+4, by=py;
        graphics_fill_rect(bx+2,by+2,16,6,roupa);
        graphics_fill_rect(bx,by+5,20,3,roupa);
        graphics_fill_rect(bx+3,by+8,14,7,pele);
        int ex=(g_p.face>0)?bx+11:bx+5;
        graphics_fill_rect(ex,by+10,3,3,0x201010);
        graphics_fill_rect(bx+4,by+13,12,2,0x603010);
        graphics_fill_rect(bx+2,by+15,16,7,roupa);
        graphics_fill_rect(bx+4,by+18,12,5,macacao);
        graphics_fill_rect(bx+6,by+17,2,2,0xFFD020);
        graphics_fill_rect(bx+12,by+17,2,2,0xFFD020);
        if(no_ar){
            graphics_fill_rect(bx-1,by+14,4,5,pele);
            graphics_fill_rect(bx+17,by+14,4,5,pele);
            graphics_fill_rect(bx+2,by+22,7,4,sapato);
            graphics_fill_rect(bx+11,by+22,7,4,sapato);
        } else if(andando&&passo){
            graphics_fill_rect(bx,by+22,8,4,sapato);
            graphics_fill_rect(bx+12,by+21,7,4,sapato);
        } else {
            graphics_fill_rect(bx+2,by+22,7,4,sapato);
            graphics_fill_rect(bx+11,by+22,7,4,sapato);
        }
    } else {
        /* --- grande: 22x58 --- */
        int bx=px+4, by=py;
        graphics_fill_rect(bx+2,by+2,16,7,roupa);
        graphics_fill_rect(bx,by+6,20,4,roupa);
        graphics_fill_rect(bx+3,by+10,14,10,pele);
        int ex=(g_p.face>0)?bx+11:bx+5;
        graphics_fill_rect(ex,by+13,3,4,0x201010);
        graphics_fill_rect(bx+4,by+18,12,2,0x603010);
        graphics_fill_rect(bx+2,by+21,16,14,roupa);
        graphics_fill_rect(bx+4,by+26,12,12,macacao);
        graphics_fill_rect(bx+5,by+24,3,3,0xFFD020);
        graphics_fill_rect(bx+12,by+24,3,3,0xFFD020);
        graphics_fill_rect(bx+4,by+38,12,10,macacao);
        if(no_ar){
            graphics_fill_rect(bx-2,by+22,5,9,pele);
            graphics_fill_rect(bx+17,by+22,5,9,pele);
            graphics_fill_rect(bx+1,by+48,8,6,sapato);
            graphics_fill_rect(bx+11,by+46,8,6,sapato);
        } else if(andando&&passo){
            graphics_fill_rect(bx-1,by+24,5,9,pele);
            graphics_fill_rect(bx+16,by+26,5,9,pele);
            graphics_fill_rect(bx,by+48,9,6,sapato);
            graphics_fill_rect(bx+12,by+46,8,6,sapato);
        } else {
            graphics_fill_rect(bx-1,by+26,5,9,pele);
            graphics_fill_rect(bx+16,by+26,5,9,pele);
            graphics_fill_rect(bx+1,by+48,8,6,sapato);
            graphics_fill_rect(bx+11,by+48,8,6,sapato);
        }
    }
}

static void Draw_Inimigo(Inimigo* e,int px,int py){
    if(e->tipo==I_GOOMBA){
        int bal=(e->anim/8)%2;
        graphics_fill_rect(px+3,py+6,26,18,0x905020);
        graphics_fill_rect(px+6,py+3,20,6,0xA06030);
        graphics_fill_rect(px+3,py+6,26,3,0xB07040);
        graphics_fill_rect(px+7,py+11,6,6,0xFFFFFF);
        graphics_fill_rect(px+19,py+11,6,6,0xFFFFFF);
        graphics_fill_rect(px+9,py+13,3,4,0x101010);
        graphics_fill_rect(px+21,py+13,3,4,0x101010);
        graphics_fill_rect(px+8,py+20,16,2,0x402010);
        if(bal){
            graphics_fill_rect(px+2,py+24,10,6,0x402010);
            graphics_fill_rect(px+20,py+24,10,6,0x402010);
        } else {
            graphics_fill_rect(px+4,py+24,10,6,0x402010);
            graphics_fill_rect(px+18,py+24,10,6,0x402010);
        }
    }
    else if(e->tipo==I_KOOPA){
        if(e->estado>0){
            /* casco */
            uint32_t cc=0x30B040;
            int giro=(e->estado==2)?((e->anim/3)%4):0;
            graphics_fill_rect(px+3,py+8,26,18,cc);
            graphics_fill_rect(px+6,py+5,20,6,cc);
            graphics_fill_rect(px+3,py+8,26,3,Shade(cc,50));
            graphics_fill_rect(px+5,py+22,22,4,0xE0E0A0);
            for(int k=0;k<3;k++){
                int ox=6+((k+giro)%3)*8;
                graphics_fill_rect(px+ox,py+12,5,6,Shade(cc,-45));
            }
        } else {
            int bal=(e->anim/8)%2;
            uint32_t cc=0x30B040;
            uint32_t pele=0xF0E060;
            int fx=(e->dir>0)?1:-1;
            graphics_fill_rect(px+8+(fx>0?6:0),py+1,12,10,pele);
            graphics_fill_rect(px+10+(fx>0?6:0),py+4,3,3,0x101010);
            graphics_fill_rect(px+4,py+10,24,16,cc);
            graphics_fill_rect(px+4,py+10,24,3,Shade(cc,50));
            graphics_fill_rect(px+7,py+14,18,9,Shade(cc,-35));
            graphics_fill_rect(px+6,py+26,8,5,pele);
            graphics_fill_rect(px+18,py+26,8,5,pele);
            if(bal) graphics_fill_rect(px+16,py+27,8,4,pele);
        }
    }
    else {
        /* planta de cano */
        uint32_t cc=0xE03050;
        graphics_fill_rect(px+6,py+2,20,14,cc);
        graphics_fill_rect(px+6,py+2,20,3,Shade(cc,50));
        graphics_fill_rect(px+8,py+6,5,4,0xFFFFFF);
        graphics_fill_rect(px+19,py+6,5,4,0xFFFFFF);
        graphics_fill_rect(px+9,py+12,14,3,0xFFFFFF);
        graphics_fill_rect(px+12,py+16,8,14,0x30A030);
        graphics_fill_rect(px+4,py+20,8,4,0x40C050);
        graphics_fill_rect(px+20,py+24,8,4,0x40C050);
    }
}

static void Draw_Item(Item* it,int px,int py){
    if(it->tipo==IT_COGUMELO||it->tipo==IT_VIDA){
        uint32_t cc=(it->tipo==IT_VIDA)?0x30C040:0xE03020;
        graphics_fill_rect(px+3,py+4,22,12,cc);
        graphics_fill_rect(px+6,py+1,16,6,cc);
        graphics_fill_rect(px+6,py+5,5,5,0xFFFFFF);
        graphics_fill_rect(px+17,py+5,5,5,0xFFFFFF);
        graphics_fill_rect(px+11,py+2,6,4,0xFFFFFF);
        graphics_fill_rect(px+6,py+16,16,10,0xF0E0B0);
        graphics_fill_rect(px+9,py+19,3,4,0x402010);
        graphics_fill_rect(px+16,py+19,3,4,0x402010);
    } else {
        int f=(it->anim/8)%2;
        uint32_t pc=f?0xFF6020:0xFFA030;
        graphics_fill_rect(px+6,py+3,16,12,pc);
        graphics_fill_rect(px+9,py+6,10,6,0xFFE060);
        graphics_fill_rect(px+11,py+15,6,10,0x30A030);
        graphics_fill_rect(px+4,py+18,7,4,0x40C050);
        graphics_fill_rect(px+17,py+21,7,4,0x40C050);
    }
}

static void Render_Painel(void){
    graphics_fill_rect(PX,PY,PW,GH,0x101828);
    Borda(PX,PY,PW,GH,0x405070);

    int y=PY+12;
    char b[80];

    sys_draw_string(PX+12,y,"SUPER MARIO",0xE02020,1); y+=14;
    sys_draw_string(PX+12,y,"LBF v1.0",0x607090,1); y+=22;

    sys_draw_string(PX+12,y,"PONTOS",0x8090A0,1); y+=12;
    b[0]='\0'; num_cat(b,sizeof(b),score);
    sys_draw_string(PX+12,y,b,0xFFFFFF,1); y+=18;

    sys_draw_string(PX+12,y,"RECORDE",0x8090A0,1); y+=12;
    b[0]='\0'; num_cat(b,sizeof(b),hiscore);
    sys_draw_string(PX+12,y,b,0xFFD700,1); y+=18;

    sys_draw_string(PX+12,y,"MOEDAS",0x8090A0,1); y+=12;
    graphics_fill_rect(PX+12,y+1,8,10,0xFFD020);
    b[0]='\0'; s_copy(b,sizeof(b),"x "); num_cat(b,sizeof(b),moedas);
    sys_draw_string(PX+26,y,b,0xFFD020,1); y+=18;

    sys_draw_string(PX+12,y,"VIDAS",0x8090A0,1); y+=14;
    for(int i=0;i<vidas&&i<6;i++){
        int nx=PX+12+i*16;
        graphics_fill_rect(nx+2,y,10,4,0xE02020);
        graphics_fill_rect(nx+3,y+4,8,5,0xFFC090);
        graphics_fill_rect(nx+2,y+9,10,4,0x2050D0);
    }
    y+=18;

    sys_draw_string(PX+12,y,"TEMPO",0x8090A0,1); y+=12;
    b[0]='\0'; num_cat(b,sizeof(b),tempo_restante);
    sys_draw_string(PX+12,y,b,tempo_restante<100?0xE04040:0xFFFFFF,1); y+=18;

    sys_draw_string(PX+12,y,"ESTADO",0x8090A0,1); y+=14;
    const char* mn[]={"PEQUENO","GRANDE","FOGO"};
    uint32_t mc[]={0xE0A040,0x40C060,0xFF6020};
    sys_draw_string(PX+12,y,mn[g_p.modo],mc[g_p.modo],1); y+=16;

    /* progresso do mundo */
    sys_draw_string(PX+12,y,"PERCURSO",0x8090A0,1); y+=12;
    graphics_fill_rect(PX+12,y,PW-24,6,0x203040);
    {
        int total=WORLD_COLS*TILE;
        int w=(int)((PW-24)*(g_p.x/(float)total));
        if(w>PW-24) w=PW-24;
        graphics_fill_rect(PX+12,y,w,6,0x40C0E0);
    }
    y+=14;
    b[0]='\0';
    num_cat(b,sizeof(b),(int)(g_p.x/(float)(WORLD_COLS*TILE)*100.0f));
    s_cat(b,sizeof(b),"%");
    sys_draw_string(PX+12,y,b,0x8090A0,1); y+=20;

    if(combo_casco>1){
        b[0]='\0'; s_copy(b,sizeof(b),"CASCO x"); num_cat(b,sizeof(b),combo_casco);
        sys_draw_string(PX+12,y,b,0xFF8000,1); y+=14;
    }
    y+=6;

    sys_draw_string(PX+12,y,"CONTROLES",0x8090A0,1); y+=14;
    sys_draw_string(PX+12,y,"A/D  mover",0x607080,1); y+=11;
    sys_draw_string(PX+12,y,"W/ESP pular",0x607080,1); y+=11;
    sys_draw_string(PX+12,y,"SHIFT correr",0x607080,1); y+=11;
    sys_draw_string(PX+12,y,"F    atirar",0x607080,1); y+=11;
    sys_draw_string(PX+12,y,"P pause M som",0x607080,1); y+=11;
    sys_draw_string(PX+12,y,"R    reiniciar",0x607080,1); y+=16;

    sys_draw_string(PX+12,y,mudo?"SOM: OFF":"SOM: ON",
                    mudo?0x804040:0x40A060,1);
}

static void Render_Game(void){
    int sx=0,sy=0;
    if(shake>0){
        sx=(int)((frand()-0.5f)*(float)shake*0.6f);
        sy=(int)((frand()-0.5f)*(float)shake*0.6f);
    }

    Draw_Ceu();

    int c0=(int)(cam_x/TILE)-1;
    int c1=c0+VIEW_COLS+3;
    if(c0<0) c0=0;
    if(c1>WORLD_COLS) c1=WORLD_COLS;

    /* tiles */
    for(int r=0;r<ROWS;r++)
        for(int c=c0;c<c1;c++){
            int t=g_mapa[r][c];
            if(t==T_VAZIO) continue;
            int px=GX+(int)(c*TILE-cam_x)+sx;
            int py=GY+r*TILE+sy;
            if(px<GX-TILE||px>GX+GW) continue;
            Draw_Tile(t,px,py,c,r);
        }

    /* bandeira hasteada */
    {
        int bx=GX+(int)(bandeira_x*TILE-cam_x)+sx;
        if(bx>GX-40&&bx<GX+GW){
            int fy=GY+3*TILE;
            if(fase_limpa&&fim_timer>0){
                int desc=(180-fim_timer)*2;
                if(desc>TILE*8) desc=TILE*8;
                fy+=desc;
            }
            graphics_fill_rect(bx+TILE/2-16,fy,14,12,0xF0F0F0);
            graphics_fill_rect(bx+TILE/2-14,fy+3,10,6,0xE02020);
        }
    }

    /* itens */
    for(int i=0;i<MAX_ITENS;i++){
        if(!g_itens[i].ativo) continue;
        int px=GX+(int)(g_itens[i].x-cam_x)+sx;
        int py=GY+(int)g_itens[i].y+sy;
        if(px<GX-TILE||px>GX+GW) continue;
        Draw_Item(&g_itens[i],px,py);
    }

    /* inimigos */
    for(int i=0;i<MAX_INIM;i++){
        if(!g_inim[i].ativo) continue;
        int px=GX+(int)(g_inim[i].x-cam_x)+sx;
        int py=GY+(int)g_inim[i].y+sy;
        if(px<GX-TILE*2||px>GX+GW+TILE) continue;
        Draw_Inimigo(&g_inim[i],px,py);
    }

    /* tiros */
    for(int i=0;i<MAX_TIROS;i++){
        if(g_tiros[i].vida<=0) continue;
        int px=GX+(int)(g_tiros[i].x-cam_x)+sx;
        int py=GY+(int)g_tiros[i].y+sy;
        int f=(tick/3)%2;
        graphics_fill_rect(px,py,8,8,f?0xFF6020:0xFFC040);
        graphics_fill_rect(px+2,py+2,4,4,0xFFFFC0);
    }

    /* jogador */
    if(!game_over)
        Draw_Mario(GX+(int)(g_p.x-cam_x)+sx, GY+(int)g_p.y+sy);

    /* moedas saltando */
    for(int i=0;i<MAX_MOEDAS_FX;i++){
        if(g_mfx[i].vida<=0) continue;
        int px=GX+(int)(g_mfx[i].x-cam_x)+sx;
        int py=GY+(int)g_mfx[i].y+sy;
        int w=((g_mfx[i].vida/4)%2)?8:4;
        graphics_fill_rect(px-w/2,py,w,12,0xFFD020);
    }

    /* particulas */
    for(int i=0;i<MAX_PARTS;i++){
        Particula* p=&g_parts[i];
        if(p->vida<=0) continue;
        int sz=p->vida>10?3:2;
        graphics_fill_rect((int)p->x+sx,(int)p->y+sy,sz,sz,p->cor);
    }

    Borda(GX-2,GY-2,GW+4,GH+4,0x506890);
    Borda(GX-1,GY-1,GW+2,GH+2,0x283848);

    if(msg_timer>0){
        int tw=(int)strlen(msg)*8;
        int mx=GX+(GW-tw)/2;
        graphics_fill_rect(mx-8,GY+8,tw+16,16,0x000000);
        sys_draw_string(mx,GY+12,msg,0xFFD700,1);
    }

    int cx=GX+GW/2, cy=GY+GH/2;
    if(esperando&&!game_over){
        graphics_fill_rect(cx-160,cy-64,320,128,0x101830);
        Borda(cx-160,cy-64,320,128,0x4080D0);
        sys_draw_string(cx-64,cy-46,"SUPER MARIO LBF",0xE02020,1);
        sys_draw_string(cx-108,cy-18,"Chegue a bandeira no final",0x90A0B0,1);
        sys_draw_string(cx-100,cy-2,"Cogumelo cresce, flor da fogo",0x6080C0,1);
        sys_draw_string(cx-76,cy+34,"ESPACO para comecar",0xFFFF00,1);
    } else if(pausado){
        graphics_fill_rect(cx-110,cy-30,220,60,0x101830);
        Borda(cx-110,cy-30,220,60,0x4080D0);
        sys_draw_string(cx-28,cy-16,"PAUSADO",0xFFFFFF,1);
        sys_draw_string(cx-64,cy+6,"P para continuar",0xFFD700,1);
    } else if(game_over){
        graphics_fill_rect(cx-150,cy-62,300,124,0x301010);
        Borda(cx-150,cy-62,300,124,0xA03030);
        sys_draw_string(cx-36,cy-46,"GAME OVER",0xFFFFFF,1);
        char b[64];
        s_copy(b,sizeof(b),"PONTOS: "); num_cat(b,sizeof(b),score);
        sys_draw_string(cx-60,cy-20,b,0xFFD700,1);
        s_copy(b,sizeof(b),"MOEDAS: "); num_cat(b,sizeof(b),moedas);
        sys_draw_string(cx-56,cy-4,b,0xFFD020,1);
        s_copy(b,sizeof(b),"COMBO CASCO: x"); num_cat(b,sizeof(b),combo_max);
        sys_draw_string(cx-76,cy+12,b,0xFF8000,1);
        sys_draw_string(cx-88,cy+38,"ESPACO ou R recomecar",0xFFFF00,1);
    } else if(fase_limpa&&fim_timer<=0){
        graphics_fill_rect(cx-150,cy-56,300,112,0x103010);
        Borda(cx-150,cy-56,300,112,0x30A030);
        sys_draw_string(cx-56,cy-40,"FASE CONCLUIDA",0xFFFFFF,1);
        char b[64];
        s_copy(b,sizeof(b),"PONTOS: "); num_cat(b,sizeof(b),score);
        sys_draw_string(cx-60,cy-12,b,0xFFD700,1);
        sys_draw_string(cx-100,cy+26,"ESPACO para jogar de novo",0xFFFF00,1);
    }

    Render_Painel();
}

static void Flush_Grafico_Janela(void){
    if(my_app_slot<0||!MyApp.MainWindow) return;
    gui_draw_form((TForm*)MyApp.MainWindow);
    gui_render_form((TForm*)MyApp.MainWindow);
    Render_Game();
    OS_IPC_FlipBuffers(my_app_slot,WIN_W,WIN_H);
}

/* ============================================================================
   [18] IPC
============================================================================ */

typedef struct {
    uint8_t dummy[sizeof(IPC_WINDOW_LIST[0])];
    volatile uint8_t fila_teclado_virtual;
    volatile uint8_t tem_evento_teclado;
} __attribute__((packed)) AppWindowInfoExtended;

static char Obter_Tecla_Entrada(void){
    if(my_app_slot<0) return 0;
    AppWindowInfoExtended* ext=(AppWindowInfoExtended*)&IPC_WINDOW_LIST[my_app_slot];
    if(ext->tem_evento_teclado==1){
        char key=(char)ext->fila_teclado_virtual;
        ext->tem_evento_teclado=0;
        return key;
    }
    return get_key();
}

static void Tratar_Fechamento_Software(void){
    if(my_app_slot<0) return;
    Audio_Stop();
    if(score>hiscore){ hiscore=score; Salvar_Hiscore(); }
    if(MyApp.MainWindow) gui_set_prop(MyApp.MainWindow,PROP_VISIBLE,0);
    uint32_t* b0=(uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_0;
    uint32_t* b1=(uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_1;
    if(b0) memset(b0,0,WIN_W*WIN_H*4);
    if(b1) memset(b1,0,WIN_W*WIN_H*4);
    IPC_WINDOW_LIST[my_app_slot].is_active=0;
    sys_sleep(50);
}

/* ============================================================================
   [19] ENTRADA
============================================================================ */

static void Tratar_Tecla(unsigned char k){
    if(k==0) return;

    /* ------------------------------------------------------------------
       Apenas comandos de um disparo ficam aqui.
       Movimento, pulo e correr vem do bitmask no loop principal.
    ------------------------------------------------------------------ */

    if(k=='r'||k=='R'){ Audio_Stop(); Novo_Jogo(); return; }
    if(k=='m'||k=='M'){
        mudo=!mudo;
        if(mudo) Audio_Stop();
        Msg(mudo?"SOM DESLIGADO":"SOM LIGADO");
        return;
    }
    if(k=='p'||k=='P'){
        if(!game_over&&!esperando&&!fase_limpa){
            pausado=!pausado;
            if(pausado) Audio_Stop();
            Msg(pausado?"PAUSADO":"CONTINUANDO");
        }
        return;
    }
    if(k==' '){
        if(game_over){ Audio_Stop(); Novo_Jogo(); return; }
        if(fase_limpa&&fim_timer<=0){ Audio_Stop(); Novo_Jogo(); return; }
        if(esperando){ esperando=false; Tocar(S_INICIO,1); Msg("VAI!"); return; }
        return;
    }
    if(k=='f'||k=='F'||k==K_ENTER){ Atirar(); return; }
}

/* ============================================================================
   [20] INIT E MAIN
============================================================================ */

static void Novo_Jogo(void){
    Montar_Mundo();
    for(int i=0;i<MAX_ITENS;i++) g_itens[i].ativo=false;
    for(int i=0;i<MAX_TIROS;i++) g_tiros[i].vida=0;
    for(int i=0;i<MAX_PARTS;i++) g_parts[i].vida=0;
    for(int i=0;i<MAX_MOEDAS_FX;i++) g_mfx[i].vida=0;

    vidas=3; score=0; moedas=0;
    combo_casco=0; combo_max=0;
    game_over=false; pausado=false; fase_limpa=false;
    fim_timer=0; morte_timer=0;
    shake=0; flash=0; msg_timer=0;
    k_esq=k_dir=k_pulo=k_corre=k_baixo=false;
    h_esq=h_dir=h_corre=0;

    g_p.modo=M_PEQUENO;
    g_p.w=TILE-10; g_p.h=TILE-4;
    Reiniciar_Posicao();

    esperando=true;
    Msg("ESPACO PARA COMECAR");
}

int main(int argc,char** argv){
    (void)argc; (void)argv;

    graphics_init_app(WIN_W,WIN_H);
    wm_init();

    my_app_slot=OS_IPC_RegisterApp(APP_TITLE,WIN_W,WIN_H);
    if(my_app_slot==-1) return -1;

    graphics_set_slot(my_app_slot);
    GUI_InitApplication(&MyApp,my_app_slot,APP_TITLE,WIN_W,WIN_H);
    if(MyApp.MainWindow) gui_set_prop(MyApp.MainWindow,PROP_COLOR,0x0A0E18);

    Gerar_SFX();
    Carregar_Hiscore();
    Novo_Jogo();
    Flush_Grafico_Janela();

    bool ultimo_foco=false;
    static int mouse_down=0,click_quiet=3;
    static int ultimo_x=0,ultimo_y=0;

    /* estado anterior do bitmask, para detectar bordas de subida */
    uint64_t kb_ant = 0;

    while(1){
        if(IPC_WINDOW_LIST[my_app_slot].is_active==0){
            Tratar_Fechamento_Software();
            break;
        }

        bool focado=(IPC_CONTROL->active_focus_slot==my_app_slot);
        if(focado!=ultimo_foco){
            ultimo_foco=focado;
            if(MyApp.MainWindow) ((TForm*)MyApp.MainWindow)->ActiveFocus=focado;
            if(!focado){
                k_esq=k_dir=k_pulo=k_corre=false;
                kb_ant=0;
            }
        }

        /* ==============================================================
           INPUT POR ESTADO FISICO
           
           Uma syscall por frame resolve todo o movimento. As teclas
           refletem o hardware: liga ao pressionar, desliga ao soltar.
        ============================================================== */
        if(focado){
            uint64_t kb = sys_key_state();

            /* --- direcao: estado direto, sem hold --- */
            k_esq = (kb & KB_LEFT)  != 0;
            k_dir = (kb & KB_RIGHT) != 0;

            /* --- correr: SHIFT ou J --- */
            k_corre = (kb & KB_SHIFT) != 0 || (kb & KB_J) != 0;

            /* --- pulo: detecta borda para o buffer, mantem para altura --- */
            bool pulo_agora = (kb & KB_SPACE) != 0 || (kb & KB_UP) != 0;
            bool pulo_borda = pulo_agora && !(kb_ant & (KB_SPACE|KB_UP));
            if(pulo_borda && !game_over && !esperando && !pausado && !fase_limpa)
                g_p.jump_buf = JUMP_BUF;
            k_pulo = pulo_agora;

            /* --- atirar: borda de subida, com cooldown interno --- */
            bool tiro_agora = (kb & KB_F) != 0 || (kb & KB_ENTER) != 0;
            if(tiro_agora && !(kb_ant & (KB_F|KB_ENTER))) Atirar();

            /* --- comandos de um disparo: pausa, mute, restart --- */
            if((kb & KB_ESC) && !(kb_ant & KB_ESC)){
                if(!game_over&&!esperando&&!fase_limpa){
                    pausado=!pausado;
                    if(pausado) Audio_Stop();
                    Msg(pausado?"PAUSADO":"CONTINUANDO");
                }
            }

            kb_ant = kb;

            /* caracteres ainda sao lidos para R / M / P / ESPACO-iniciar */
            char key=Obter_Tecla_Entrada();
            if(key!=0){
                unsigned char kk=(unsigned char)key;
                rng_state ^= (uint32_t)kk*2654435761u;
                Tratar_Tecla(kk);
            }
        }

        /* --- mouse: guia por clique, complementa o teclado --- */
        if(IPC_WINDOW_LIST[my_app_slot].has_click_event==1){
            IPC_WINDOW_LIST[my_app_slot].has_click_event=0;
            click_quiet=0;
            if(focado){
                int rx=IPC_WINDOW_LIST[my_app_slot].local_click_x;
                int ry=IPC_WINDOW_LIST[my_app_slot].local_click_y;
                ultimo_x=rx; ultimo_y=ry;
                mouse_down=1;
                if(rx>=GX&&rx<GX+GW&&ry>=GY&&ry<GY+GH){
                    if(esperando){ esperando=false; Tocar(S_INICIO,1); Msg("VAI!"); }
                    else if(!game_over&&!pausado&&!fase_limpa){
                        int pcx=GX+(int)(g_p.x-cam_x)+g_p.w/2;
                        if(rx<pcx-30){ k_esq=true; k_dir=false; }
                        else if(rx>pcx+30){ k_dir=true; k_esq=false; }
                        else { g_p.jump_buf=JUMP_BUF; k_pulo=true; }
                    }
                }
                events_process_mouse(rx,ry,1,0);
                GUI_ProcessMouseClick(&MyApp,rx,ry);
            }
        } else {
            if(click_quiet<3) click_quiet++;
        }

        if(click_quiet>=3&&mouse_down){
            events_process_mouse(ultimo_x,ultimo_y,0,0);
            GUI_MouseRelease(&MyApp);
            mouse_down=0;
        }

        Update_Game();
        Flush_Grafico_Janela();
        sys_sleep(focado?16:32);
    }

    sys_exit();
    return 0;
}
