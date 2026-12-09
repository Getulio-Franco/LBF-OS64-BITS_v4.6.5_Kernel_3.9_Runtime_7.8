/* ============================================================================
   EXPLORER LBF v7.8 - Compositor e Shell do LBF-OS64
   
   [NOVO v7.8] ICONES DESENHADOS POR APLICATIVO
   Cada software tem um glifo proprio desenhado com primitivas:
     Arquivos    -> pasta amarela com aba
     Terminal    -> janela escura com prompt ">_"
     Tarefas     -> lista com barras de progresso
     Dispositivos-> chip com pinos
     MemInfo     -> grafico de linha ascendente com area
     ScanDisk    -> disco com lupa
     Serial      -> conector DB9 com ondas
     Jogos       -> controle / joystick
   
   [NOVO v7.8] MENU INICIAR COM SECOES
   Sistema | Utilitarios | Jogos, com separadores e rotulos.
   Altura ajustada para caber todos os itens sem corte.
   
   [NOVO v7.8] DUPLO CLIQUE MAIS RESPONSAVEL
   Janela de 55 ticks (~550ms) e feedback visual no primeiro clique.
   
   [NOVO v7.8] STATUS INFORMATIVO
   Mostra contagem de janelas abertas quando ocioso.
   
   MANTIDO DA v7.7
   - Launch nao-bloqueante com snapshot de PIDs
   - z_stack dos slots 5..19
   - Compositor com suporte a 24 e 32 bpp
   - Relogio UTC-3 com data completa
   - Teclado virtual roteado por slot focado
============================================================================ */

#include "../gui/gui.h"
#include "../system/graphics.h" 
#include "../system/liblib.h"
#include "../gui/wm.h"
#include "../system/string.h" 
#include "../events/cursor_engine.h"
#include "../system/utf_8.h"
#include "../system/sysutils.h"

extern void gui_draw_form(TForm* form);
extern void gui_render_form(TForm* form);
static void Explorer_Lancar(const char* caminho);
extern uint8_t* ram_buffer; 

int z_stack[MAX_EXTERNAL_APPS - 5];
int dragging_slot = -1;
int offX = 0, offY = 0;

TForm* frmTaskbar  = NULL;
TLabel* lblStatus  = NULL;
TLabel* lblClock   = NULL;
TButton* btnStart  = NULL;

/* --- Menu Iniciar --- */
TForm* frmStartMenu = NULL;
int is_start_menu_open = 0;

/* Itens do menu: tabela em vez de botoes individuais, mais facil de estender */
typedef struct {
    const char* caption;
    const char* exec_path;
    int  icon_id;
    int  eh_separador;      /* 1 = titulo de secao, nao clicavel */
    int  top;
    int  height;
} MenuItem;

#define MENU_ITEM_H     30
#define MENU_SEP_H      22
#define MENU_W          300
#define MENU_PAD        6

static MenuItem g_menu[] = {
    { "SISTEMA",              NULL,             0, 1, 0, MENU_SEP_H },
    { "Gerenciador de Arquivos", "gfileico.elf", 1, 0, 0, MENU_ITEM_H },
    { "Terminal OS",          "terminal.elf",   2, 0, 0, MENU_ITEM_H },
    { "Gerenciador de Tarefas","tarefa.elf",    3, 0, 0, MENU_ITEM_H },
    { "Dispositivos PCI",     "gpci.elf",       4, 0, 0, MENU_ITEM_H },
    { "UTILITARIOS",          NULL,             0, 1, 0, MENU_SEP_H },
    { "Monitor de Memoria",   "meminfo.elf",    5, 0, 0, MENU_ITEM_H },
    { "ScanDisk - Verificar Disco", "scandisk.elf", 6, 0, 0, MENU_ITEM_H },
    { "Monitor Serial",       "serial.elf",     7, 0, 0, MENU_ITEM_H },
    { "JOGOS",                NULL,             0, 1, 0, MENU_SEP_H },
    { "Top Gear",             "topgear.elf",    8, 0, 0, MENU_ITEM_H },
    { "Arkanoid",             "arkanoid.elf",   9, 0, 0, MENU_ITEM_H },
    { "Snake",                "snake.elf",     10, 0, 0, MENU_ITEM_H },
};
static int g_menu_n = (int)(sizeof(g_menu)/sizeof(g_menu[0]));
static int g_menu_hover = -1;

/* ============================================================================
 * LAUNCH PENDENTE
 * ============================================================================ */
#define LAUNCH_ESPERA_TICKS 100

static uint64_t g_launch_pids[MAX_EXTERNAL_APPS];
static int      g_launch_n     = 0;
static int      g_launch_ticks = -1;

/* ============================================================================
 * ICONES DA AREA DE TRABALHO
 * ============================================================================ */
#define DESK_ICON_SIZE      48
#define DESK_ICON_START_X   22
#define DESK_ICON_START_Y   22
#define DESK_ICON_SPACING_Y 86
#define DESK_ICON_LABEL_H   18
#define DESK_TASKBAR_H      40

/* IDs de icone — usados tanto no desktop quanto no menu */
#define IC_FOLDER   1
#define IC_TERMINAL 2
#define IC_TASKS    3
#define IC_CHIP     4
#define IC_MEMINFO  5
#define IC_DISK     6
#define IC_SERIAL   7
#define IC_CAR      8
#define IC_BRICK    9
#define IC_SNAKE   10

typedef struct {
    const char* label;
    const char* exec_path;
    int  icon_id;
    int  x, y, w, h;
    unsigned int last_click_tick;
    int  selected;
} DesktopIcon;

static DesktopIcon desktop_icons[] = {
    { "Arquivos",     "gfileico.elf", IC_FOLDER,  0,0,0,0, 0, 0 },
    { "Terminal",     "terminal.elf", IC_TERMINAL,0,0,0,0, 0, 0 },
    { "Tarefas",      "tarefa.elf",   IC_TASKS,   0,0,0,0, 0, 0 },
    { "Dispositivos", "gpci.elf",     IC_CHIP,    0,0,0,0, 0, 0 },
    { "MemInfo",      "meminfo.elf",  IC_MEMINFO, 0,0,0,0, 0, 0 },
    { "ScanDisk",     "scandisk.elf", IC_DISK,    0,0,0,0, 0, 0 },
    { "Serial",       "serial.elf",   IC_SERIAL,  0,0,0,0, 0, 0 },
};
static int num_desktop_icons = (int)(sizeof(desktop_icons)/sizeof(desktop_icons[0]));

static unsigned int g_desk_tick = 0;
static int g_desk_selected = -1;
#define DESK_DBLCLICK_DELAY 55      /* ~550ms */

static void Init_Desktop_Icons(void) {
    for (int i = 0; i < num_desktop_icons; i++) {
        desktop_icons[i].x = DESK_ICON_START_X;
        desktop_icons[i].y = DESK_ICON_START_Y + (i * DESK_ICON_SPACING_Y);
        desktop_icons[i].w = DESK_ICON_SIZE;
        desktop_icons[i].h = DESK_ICON_SIZE + DESK_ICON_LABEL_H;
        desktop_icons[i].last_click_tick = 0;
        desktop_icons[i].selected = 0;
    }
}

/* ----------------------------------------------------------------------------
   DESENHO DOS GLIFOS
   
   Todos usam apenas sys_draw_rect. O parametro sz permite desenhar o mesmo
   icone em 48px (desktop) ou 20px (menu iniciar).
---------------------------------------------------------------------------- */
static void Ret(int x,int y,int w,int h,uint32_t c) {
    if (w>0 && h>0) sys_draw_rect(x,y,w,h,c);
}

/* Escala proporcional: converte coordenada de 48 para o tamanho pedido */
static inline int ES(int v, int sz) { return (v * sz) / 48; }

static void Draw_Glyph(int id, int x, int y, int sz) {
    switch (id) {

    case IC_FOLDER: {
        /* pasta: aba superior + corpo com frente mais clara */
        Ret(x+ES(2,sz),  y+ES(8,sz),  ES(20,sz), ES(6,sz),  0xD9A63C);
        Ret(x+ES(2,sz),  y+ES(12,sz), ES(44,sz), ES(30,sz), 0xE0B040);
        Ret(x+ES(4,sz),  y+ES(16,sz), ES(40,sz), ES(24,sz), 0xF2C14E);
        Ret(x+ES(4,sz),  y+ES(16,sz), ES(40,sz), ES(3,sz),  0xFFD76A);
        /* linhas de conteudo */
        Ret(x+ES(9,sz),  y+ES(24,sz), ES(24,sz), ES(2,sz),  0xC89830);
        Ret(x+ES(9,sz),  y+ES(30,sz), ES(18,sz), ES(2,sz),  0xC89830);
        break;
    }

    case IC_TERMINAL: {
        /* janela de terminal: moldura + area escura + prompt */
        Ret(x+ES(3,sz),  y+ES(6,sz),  ES(42,sz), ES(36,sz), 0x505868);
        Ret(x+ES(3,sz),  y+ES(6,sz),  ES(42,sz), ES(6,sz),  0x707888);
        Ret(x+ES(5,sz),  y+ES(13,sz), ES(38,sz), ES(27,sz), 0x101820);
        /* prompt ">_" em verde */
        Ret(x+ES(9,sz),  y+ES(19,sz), ES(2,sz),  ES(2,sz),  0x40FF80);
        Ret(x+ES(11,sz), y+ES(21,sz), ES(2,sz),  ES(2,sz),  0x40FF80);
        Ret(x+ES(9,sz),  y+ES(23,sz), ES(2,sz),  ES(2,sz),  0x40FF80);
        Ret(x+ES(15,sz), y+ES(25,sz), ES(8,sz),  ES(2,sz),  0x40FF80);
        /* linhas de saida */
        Ret(x+ES(9,sz),  y+ES(31,sz), ES(20,sz), ES(2,sz),  0x308050);
        Ret(x+ES(9,sz),  y+ES(35,sz), ES(14,sz), ES(2,sz),  0x308050);
        break;
    }

    case IC_TASKS: {
        /* lista de tarefas com barras de progresso */
        Ret(x+ES(4,sz),  y+ES(4,sz),  ES(40,sz), ES(40,sz), 0xE8E8F0);
        Ret(x+ES(4,sz),  y+ES(4,sz),  ES(40,sz), ES(7,sz),  0x6B3FA0);
        for (int i = 0; i < 3; i++) {
            int yy = y + ES(16 + i*9, sz);
            Ret(x+ES(8,sz),  yy, ES(4,sz),  ES(4,sz), 0x6B3FA0);
            Ret(x+ES(15,sz), yy, ES(24,sz), ES(4,sz), 0xC0C0D0);
            int fill = ES(20 - i*6, sz);
            Ret(x+ES(15,sz), yy, fill,      ES(4,sz), 0x8A5FC0);
        }
        break;
    }

    case IC_CHIP: {
        /* chip com pinos nas laterais */
        Ret(x+ES(12,sz), y+ES(12,sz), ES(24,sz), ES(24,sz), 0x2A2A38);
        Ret(x+ES(14,sz), y+ES(14,sz), ES(20,sz), ES(20,sz), 0x404858);
        Ret(x+ES(17,sz), y+ES(17,sz), ES(14,sz), ES(14,sz), 0x607080);
        Ret(x+ES(20,sz), y+ES(20,sz), ES(8,sz),  ES(8,sz),  0x90A8C0);
        /* pinos */
        for (int i = 0; i < 4; i++) {
            int off = ES(15 + i*6, sz);
            Ret(x+ES(6,sz),  y+off, ES(6,sz), ES(3,sz), 0xC0C0C8);
            Ret(x+ES(36,sz), y+off, ES(6,sz), ES(3,sz), 0xC0C0C8);
            Ret(x+off, y+ES(6,sz),  ES(3,sz), ES(6,sz), 0xC0C0C8);
            Ret(x+off, y+ES(36,sz), ES(3,sz), ES(6,sz), 0xC0C0C8);
        }
        break;
    }

    case IC_MEMINFO: {
        /* monitor com grafico de linha ascendente */
        Ret(x+ES(3,sz),  y+ES(6,sz),  ES(42,sz), ES(34,sz), 0x303848);
        Ret(x+ES(5,sz),  y+ES(8,sz),  ES(38,sz), ES(30,sz), 0xF4F8FC);
        /* base do monitor */
        Ret(x+ES(19,sz), y+ES(40,sz), ES(10,sz), ES(4,sz),  0x303848);
        Ret(x+ES(14,sz), y+ES(43,sz), ES(20,sz), ES(3,sz),  0x404858);
        /* grade */
        Ret(x+ES(7,sz),  y+ES(20,sz), ES(34,sz), ES(1,sz),  0xD8E0E8);
        Ret(x+ES(7,sz),  y+ES(28,sz), ES(34,sz), ES(1,sz),  0xD8E0E8);
        /* area sob a curva */
        Ret(x+ES(8,sz),  y+ES(30,sz), ES(6,sz),  ES(6,sz),  0xDCE8F4);
        Ret(x+ES(14,sz), y+ES(26,sz), ES(6,sz),  ES(10,sz), 0xDCE8F4);
        Ret(x+ES(20,sz), y+ES(28,sz), ES(6,sz),  ES(8,sz),  0xDCE8F4);
        Ret(x+ES(26,sz), y+ES(20,sz), ES(6,sz),  ES(16,sz), 0xDCE8F4);
        Ret(x+ES(32,sz), y+ES(14,sz), ES(8,sz),  ES(22,sz), 0xDCE8F4);
        /* linha do grafico em degraus */
        Ret(x+ES(8,sz),  y+ES(30,sz), ES(6,sz),  ES(2,sz),  0x1B4F8A);
        Ret(x+ES(13,sz), y+ES(26,sz), ES(2,sz),  ES(6,sz),  0x1B4F8A);
        Ret(x+ES(14,sz), y+ES(26,sz), ES(6,sz),  ES(2,sz),  0x1B4F8A);
        Ret(x+ES(19,sz), y+ES(26,sz), ES(2,sz),  ES(4,sz),  0x1B4F8A);
        Ret(x+ES(20,sz), y+ES(28,sz), ES(6,sz),  ES(2,sz),  0x1B4F8A);
        Ret(x+ES(25,sz), y+ES(20,sz), ES(2,sz),  ES(10,sz), 0x1B4F8A);
        Ret(x+ES(26,sz), y+ES(20,sz), ES(6,sz),  ES(2,sz),  0x1B4F8A);
        Ret(x+ES(31,sz), y+ES(14,sz), ES(2,sz),  ES(8,sz),  0x1B4F8A);
        Ret(x+ES(32,sz), y+ES(14,sz), ES(8,sz),  ES(2,sz),  0x1B4F8A);
        /* ponto atual em verde */
        Ret(x+ES(38,sz), y+ES(13,sz), ES(3,sz),  ES(3,sz),  0x1D7A3E);
        break;
    }

    case IC_DISK: {
        /* disco rigido com lupa de verificacao */
        Ret(x+ES(4,sz),  y+ES(10,sz), ES(34,sz), ES(28,sz), 0x606878);
        Ret(x+ES(6,sz),  y+ES(12,sz), ES(30,sz), ES(24,sz), 0x808898);
        /* prato do disco */
        Ret(x+ES(10,sz), y+ES(16,sz), ES(22,sz), ES(16,sz), 0xB0B8C8);
        Ret(x+ES(18,sz), y+ES(21,sz), ES(6,sz),  ES(6,sz),  0x606878);
        /* led de atividade */
        Ret(x+ES(8,sz),  y+ES(33,sz), ES(4,sz),  ES(3,sz),  0x40FF60);
        /* lupa sobreposta no canto inferior direito */
        Ret(x+ES(28,sz), y+ES(26,sz), ES(14,sz), ES(14,sz), 0x2A2A38);
        Ret(x+ES(30,sz), y+ES(28,sz), ES(10,sz), ES(10,sz), 0xA0D8F0);
        Ret(x+ES(32,sz), y+ES(30,sz), ES(4,sz),  ES(4,sz),  0xD8F0FF);
        /* cabo da lupa */
        Ret(x+ES(40,sz), y+ES(38,sz), ES(6,sz),  ES(4,sz),  0x2A2A38);
        Ret(x+ES(43,sz), y+ES(41,sz), ES(4,sz),  ES(4,sz),  0x2A2A38);
        break;
    }

    case IC_SERIAL: {
        /* conector DB9 com ondas de dados */
        Ret(x+ES(6,sz),  y+ES(14,sz), ES(30,sz), ES(18,sz), 0x404858);
        Ret(x+ES(8,sz),  y+ES(16,sz), ES(26,sz), ES(14,sz), 0x607080);
        /* pinos em duas fileiras */
        for (int i = 0; i < 5; i++)
            Ret(x+ES(11+i*5,sz), y+ES(19,sz), ES(3,sz), ES(3,sz), 0xD0D8E0);
        for (int i = 0; i < 4; i++)
            Ret(x+ES(13+i*5,sz), y+ES(25,sz), ES(3,sz), ES(3,sz), 0xD0D8E0);
        /* ondas saindo */
        Ret(x+ES(38,sz), y+ES(18,sz), ES(3,sz),  ES(2,sz),  0x40C0E0);
        Ret(x+ES(41,sz), y+ES(16,sz), ES(3,sz),  ES(2,sz),  0x40C0E0);
        Ret(x+ES(38,sz), y+ES(26,sz), ES(3,sz),  ES(2,sz),  0x40C0E0);
        Ret(x+ES(41,sz), y+ES(28,sz), ES(3,sz),  ES(2,sz),  0x40C0E0);
        /* barra de status */
        Ret(x+ES(6,sz),  y+ES(36,sz), ES(30,sz), ES(4,sz),  0x2A2A38);
        Ret(x+ES(8,sz),  y+ES(37,sz), ES(12,sz), ES(2,sz),  0x40FF80);
        break;
    }

    case IC_CAR: {
        /* carro de corrida visto de cima */
        Ret(x+ES(14,sz), y+ES(8,sz),  ES(20,sz), ES(32,sz), 0x30A0E0);
        Ret(x+ES(16,sz), y+ES(10,sz), ES(16,sz), ES(6,sz),  0x60C0F0);
        Ret(x+ES(18,sz), y+ES(18,sz), ES(12,sz), ES(8,sz),  0x204060);
        /* rodas */
        Ret(x+ES(9,sz),  y+ES(12,sz), ES(5,sz),  ES(8,sz),  0x181820);
        Ret(x+ES(34,sz), y+ES(12,sz), ES(5,sz),  ES(8,sz),  0x181820);
        Ret(x+ES(9,sz),  y+ES(30,sz), ES(5,sz),  ES(8,sz),  0x181820);
        Ret(x+ES(34,sz), y+ES(30,sz), ES(5,sz),  ES(8,sz),  0x181820);
        /* faixa central */
        Ret(x+ES(22,sz), y+ES(28,sz), ES(4,sz),  ES(10,sz), 0xFFFFFF);
        break;
    }

    case IC_BRICK: {
        /* parede de tijolos com bola e raquete */
        for (int r = 0; r < 3; r++) {
            uint32_t cc = (r==0)?0xE04040:((r==1)?0xE0A020:0x40C040);
            for (int c = 0; c < 4; c++)
                Ret(x+ES(4+c*10,sz), y+ES(6+r*7,sz), ES(9,sz), ES(6,sz), cc);
        }
        /* bola */
        Ret(x+ES(22,sz), y+ES(30,sz), ES(5,sz),  ES(5,sz),  0xFFFFFF);
        /* raquete */
        Ret(x+ES(14,sz), y+ES(40,sz), ES(20,sz), ES(4,sz),  0x4080D0);
        break;
    }

    case IC_SNAKE: {
        /* cobra em curva com comida */
        Ret(x+ES(8,sz),  y+ES(12,sz), ES(8,sz),  ES(8,sz),  0x30CC50);
        Ret(x+ES(16,sz), y+ES(12,sz), ES(8,sz),  ES(8,sz),  0x30CC50);
        Ret(x+ES(24,sz), y+ES(12,sz), ES(8,sz),  ES(8,sz),  0x30CC50);
        Ret(x+ES(24,sz), y+ES(20,sz), ES(8,sz),  ES(8,sz),  0x30CC50);
        Ret(x+ES(24,sz), y+ES(28,sz), ES(8,sz),  ES(8,sz),  0x40FF60);
        /* olhos da cabeca */
        Ret(x+ES(26,sz), y+ES(30,sz), ES(2,sz),  ES(2,sz),  0x101010);
        Ret(x+ES(29,sz), y+ES(30,sz), ES(2,sz),  ES(2,sz),  0x101010);
        /* comida */
        Ret(x+ES(10,sz), y+ES(30,sz), ES(7,sz),  ES(7,sz),  0xE04050);
        Ret(x+ES(12,sz), y+ES(32,sz), ES(3,sz),  ES(3,sz),  0xFF8090);
        break;
    }

    default: {
        /* generico: documento com canto dobrado */
        Ret(x+ES(8,sz),  y+ES(4,sz),  ES(30,sz), ES(40,sz), 0xE8E8E8);
        Ret(x+ES(10,sz), y+ES(6,sz),  ES(26,sz), ES(36,sz), 0xFFFFFF);
        Ret(x+ES(14,sz), y+ES(14,sz), ES(18,sz), ES(2,sz),  0xA0A0A0);
        Ret(x+ES(14,sz), y+ES(20,sz), ES(18,sz), ES(2,sz),  0xA0A0A0);
        Ret(x+ES(14,sz), y+ES(26,sz), ES(12,sz), ES(2,sz),  0xA0A0A0);
        break;
    }
    }
}

static void Draw_Desktop_Icon(int icon_id, int x, int y, int selected) {
    if (!ram_buffer) return;

    if (selected) {
        Ret(x-4, y-4, DESK_ICON_SIZE+8, DESK_ICON_SIZE+8+DESK_ICON_LABEL_H, 0x000080);
    }

    /* sombra projetada suave */
    Ret(x+2, y+2, DESK_ICON_SIZE, DESK_ICON_SIZE, 0x002A52);

    Draw_Glyph(icon_id, x, y, DESK_ICON_SIZE);
}

static void Draw_Desktop_Icon_Label(const char* text, int x, int y, int selected) {
    int tw = sys_draw_string_width(text, 1);
    int tx = x + (DESK_ICON_SIZE - tw) / 2;
    int ty = y + DESK_ICON_SIZE + 4;

    if (selected) {
        sys_draw_string(tx, ty, text, 0xFFFFFF, 1);
    } else {
        sys_draw_string(tx+1, ty+1, text, 0x000000, 1);
        sys_draw_string(tx,   ty,   text, 0xFFFFFF, 1);
    }
}

static void Draw_Desktop_Icons(void) {
    for (int i = 0; i < num_desktop_icons; i++) {
        Draw_Desktop_Icon(desktop_icons[i].icon_id,
                          desktop_icons[i].x, desktop_icons[i].y,
                          desktop_icons[i].selected);
        Draw_Desktop_Icon_Label(desktop_icons[i].label,
                                desktop_icons[i].x, desktop_icons[i].y,
                                desktop_icons[i].selected);
    }
}

static void Desktop_Clear_Selection(void) {
    if (g_desk_selected >= 0 && g_desk_selected < num_desktop_icons)
        desktop_icons[g_desk_selected].selected = 0;
    g_desk_selected = -1;
}

static int Processar_Clique_Desktop(mouse_t* m) {
    int clicked_icon = -1;
    
    for (int i = 0; i < num_desktop_icons; i++) {
        if (m->x >= desktop_icons[i].x && m->x <= (desktop_icons[i].x + desktop_icons[i].w) &&
            m->y >= desktop_icons[i].y && m->y <= (desktop_icons[i].y + desktop_icons[i].h)) {
            clicked_icon = i;
            break;
        }
    }

    if (clicked_icon == -1) {
        Desktop_Clear_Selection();
        return 0;
    }

    if (g_desk_selected != clicked_icon) {
        Desktop_Clear_Selection();
        g_desk_selected = clicked_icon;
        desktop_icons[clicked_icon].selected = 1;
        desktop_icons[clicked_icon].last_click_tick = g_desk_tick;

        if (lblStatus) {
            char cap[128];
            strcpy(cap, "Selecionado: ");
            strncat(cap, desktop_icons[clicked_icon].label, sizeof(cap)-strlen(cap)-1);
            strcat(cap, "  (duplo clique para abrir)");
            strcpy(lblStatus->Graphic.Control.Caption, cap);
        }
    } else {
        unsigned int diff = g_desk_tick - desktop_icons[clicked_icon].last_click_tick;
        if (diff < DESK_DBLCLICK_DELAY) {
            Explorer_Lancar(desktop_icons[clicked_icon].exec_path);
            Desktop_Clear_Selection();
        } else {
            desktop_icons[clicked_icon].last_click_tick = g_desk_tick;
        }
    }
    return 1;
}

/* ============================================================================
 * ESTRUTURA ESTENDIDA DO IPC
 * ============================================================================ */
typedef struct {
    uint8_t dummy[sizeof(AppWindowInfo)]; 
    volatile uint8_t fila_teclado_virtual;
    volatile uint8_t tem_evento_teclado;
} __attribute__((packed)) AppWindowInfoExtended;

/* ============================================================================
 * Z-INDEX
 * ============================================================================ */
void init_z_stack() {
    for(int i = 0; i < (MAX_EXTERNAL_APPS - 5); i++) z_stack[i] = i + 5;
}

void bring_to_front(int slot_index) {
    if (slot_index < 5 || slot_index >= MAX_EXTERNAL_APPS) return;

    int current_pos = -1;
    for(int i = 0; i < (MAX_EXTERNAL_APPS - 5); i++)
        if(z_stack[i] == slot_index) { current_pos = i; break; }
    if(current_pos == -1) return;
    
    for(int i = current_pos; i < (MAX_EXTERNAL_APPS - 5) - 1; i++)
        z_stack[i] = z_stack[i+1];
    z_stack[(MAX_EXTERNAL_APPS - 5) - 1] = slot_index;
}

/* ============================================================================
 * LAUNCH
 * ============================================================================ */
static void Explorer_Lancar(const char* caminho) {
    if (!caminho || !caminho[0]) return;

    ipc_lock(&IPC_CONTROL->lock);
    g_launch_n = 0;
    for (int s = 5; s < MAX_EXTERNAL_APPS; s++) {
        if (IPC_WINDOW_LIST[s].pid != 0 && g_launch_n < MAX_EXTERNAL_APPS)
            g_launch_pids[g_launch_n++] = IPC_WINDOW_LIST[s].pid;
    }
    ipc_unlock(&IPC_CONTROL->lock);

    int rc = sys_exec((char*)caminho);

    if (rc == 0) {
        g_launch_ticks = 0;
        if (lblStatus) {
            char cap[128];
            strcpy(cap, "Abrindo: ");
            strncat(cap, caminho, sizeof(cap)-strlen(cap)-1);
            strcpy(lblStatus->Graphic.Control.Caption, cap);
        }
    } else {
        g_launch_ticks = -1;
        if (lblStatus) {
            char cap[128], num[16];
            strcpy(cap, "Falha ao abrir ");
            strncat(cap, caminho, sizeof(cap)-strlen(cap)-1);
            strcat(cap, " (rc ");
            IntToStr(rc, num);
            strncat(cap, num, sizeof(cap)-strlen(cap)-1);
            strcat(cap, ")");
            strcpy(lblStatus->Graphic.Control.Caption, cap);
        }
    }
}

static void Resolver_Launch_Pendente(void) {
    if (g_launch_ticks < 0) return;

    g_launch_ticks++;
    if (g_launch_ticks > LAUNCH_ESPERA_TICKS) { g_launch_ticks = -1; return; }

    ipc_lock(&IPC_CONTROL->lock);

    int achou = -1;
    for (int s = 5; s < MAX_EXTERNAL_APPS; s++) {
        if (IPC_WINDOW_LIST[s].pid == 0) continue;
        if (!IPC_WINDOW_LIST[s].is_active) continue;

        bool ja_existia = false;
        for (int i = 0; i < g_launch_n; i++)
            if (g_launch_pids[i] == IPC_WINDOW_LIST[s].pid) { ja_existia = true; break; }
        if (ja_existia) continue;

        achou = s;
        break;
    }

    if (achou >= 0) {
        bring_to_front(achou);
        IPC_CONTROL->active_focus_slot = achou;
        if (lblStatus) {
            char cap[128];
            strcpy(cap, "Foco: ");
            strncat(cap, (char*)IPC_WINDOW_LIST[achou].title, sizeof(cap)-strlen(cap)-1);
            strcpy(lblStatus->Graphic.Control.Caption, cap);
        }
        g_launch_ticks = -1;
    }

    ipc_unlock(&IPC_CONTROL->lock);
}

/* ============================================================================
 * FUSO HORARIO
 * ============================================================================ */
static const uint8_t days_in_month[] = { 31,28,31,30,31,30,31,31,30,31,30,31 };

static inline int is_leap_year(uint16_t y) {
    return ((y%4==0 && y%100!=0) || y%400==0);
}
static inline uint8_t get_days_in_month(uint8_t m, uint16_t y) {
    if (m==2 && is_leap_year(y)) return 29;
    if (m>=1 && m<=12) return days_in_month[m-1];
    return 31;
}

static void apply_timezone(rtc_time_t* t, int offset) {
    int hour = (int)t->hour + offset;
    if (hour < 0) {
        hour += 24;
        t->day--;
        if (t->day < 1) {
            t->month--;
            if (t->month < 1) { t->month = 12; t->year--; }
            t->day = get_days_in_month(t->month, t->year);
        }
    } else if (hour >= 24) {
        hour -= 24;
        t->day++;
        uint8_t mx = get_days_in_month(t->month, t->year);
        if (t->day > mx) {
            t->day = 1; t->month++;
            if (t->month > 12) { t->month = 1; t->year++; }
        }
    }
    t->hour = (uint8_t)hour;
}

static void Atualizar_Relogio_Taskbar(void) {
    if (!lblClock) return;
    rtc_time_t t;
    if (sys_get_rtc(&t)) {
        apply_timezone(&t, -3);
        char raw[24];
        raw[0]='0'+(t.day/10);   raw[1]='0'+(t.day%10);   raw[2]='/';
        raw[3]='0'+(t.month/10); raw[4]='0'+(t.month%10); raw[5]='/';
        raw[6]='0'+(t.year/1000);
        raw[7]='0'+((t.year/100)%10);
        raw[8]='0'+((t.year/10)%10);
        raw[9]='0'+(t.year%10);
        raw[10]=' ';
        raw[11]='0'+(t.hour/10); raw[12]='0'+(t.hour%10); raw[13]=':';
        raw[14]='0'+(t.min/10);  raw[15]='0'+(t.min%10);  raw[16]='\0';
        char cp[24];
        utf8_to_cp(raw, cp, sizeof(cp));
        strcpy(lblClock->Graphic.Control.Caption, cp);
    }
}

/* helper para o caso 24bpp — evita warning de nome nao declarado */
static inline uint32_t src_line_fix(uint32_t* base, int x) { return base[x]; }

/* ============================================================================
 * COMPOSITOR
 * ============================================================================ */
void compose_app_window(int slot) {
    int idx = IPC_WINDOW_LIST[slot].active_buffer;
    uint32_t* app_fb = (idx == 0)
        ? (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[slot].buffer_ptr_0
        : (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[slot].buffer_ptr_1;
    
    if (!app_fb || !ram_buffer) return;

    int win_x = IPC_WINDOW_LIST[slot].x;
    int win_y = IPC_WINDOW_LIST[slot].y;
    int win_w = IPC_WINDOW_LIST[slot].width;
    int win_h = IPC_WINDOW_LIST[slot].height;

    int start_y = (win_y < 0) ? -win_y : 0;
    int end_y   = (win_y + win_h > screen_h) ? (screen_h - win_y) : win_h;
    int start_x = (win_x < 0) ? -win_x : 0;
    int end_x   = (win_x + win_w > screen_w) ? (screen_w - win_x) : win_w;

    int copy_w = end_x - start_x;
    if (copy_w <= 0) return; 

    for (int y = start_y; y < end_y; y++) {
        int ty = win_y + y;
        uint8_t* dst = ram_buffer + (ty * screen_pitch) + ((win_x + start_x) * bpp_bytes);
        uint32_t* src = app_fb + (y * win_w) + start_x;

        if (bpp_bytes == 4) {
            memcpy(dst, src, copy_w * 4);
        } else if (bpp_bytes == 3) {
            for (int x = 0; x < copy_w; x++) {
                uint32_t c = src_line_fix(src, x);
                int off = x*3;
                dst[off]   = c & 0xFF;
                dst[off+1] = (c>>8) & 0xFF;
                dst[off+2] = (c>>16) & 0xFF;
            }
        }
    }
}

void Coletar_Slots_Inativos(void) {
    ipc_lock(&IPC_CONTROL->lock);

    for (int i = 5; i < MAX_EXTERNAL_APPS; i++) {
        if (IPC_WINDOW_LIST[i].pid != 0 && IPC_WINDOW_LIST[i].is_active == 0) {
            if (IPC_CONTROL->active_focus_slot == i) IPC_CONTROL->active_focus_slot = -1;
            if (dragging_slot == i) dragging_slot = -1;
            IPC_WINDOW_LIST[i].pid = 0;             
            IPC_WINDOW_LIST[i].buffer_ptr_0 = 0;    
            IPC_WINDOW_LIST[i].buffer_ptr_1 = 0;    
            IPC_WINDOW_LIST[i].width = 0;
            IPC_WINDOW_LIST[i].height = 0;
            IPC_WINDOW_LIST[i].has_click_event = 0;
            IPC_WINDOW_LIST[i].title[0] = '\0';     
        }
    }

    /* conta janelas ativas para o status */
    int n_ativas = 0;
    for (int i = 5; i < MAX_EXTERNAL_APPS; i++)
        if (IPC_WINDOW_LIST[i].pid != 0 && IPC_WINDOW_LIST[i].is_active == 1) n_ativas++;

    if (lblStatus && g_launch_ticks < 0 && g_desk_selected < 0) {
        char cap[128], num[16];
        if (n_ativas == 0) {
            strcpy(cap, "LBF-OS64 BITS RUNTIME v7.8 [ KERNEL 3.8 ]");
        } else {
            strcpy(cap, "LBF-OS64 v7.8  |  ");
            IntToStr(n_ativas, num);
            strcat(cap, num);
            strcat(cap, (n_ativas==1) ? " janela aberta" : " janelas abertas");
        }
        if (strcmp(lblStatus->Graphic.Control.Caption, cap) != 0)
            strcpy(lblStatus->Graphic.Control.Caption, cap);
    }

    ipc_unlock(&IPC_CONTROL->lock);
}

/* ============================================================================
 * CLIQUE EM JANELA
 * ============================================================================ */
int Processar_Clique_Janela(mouse_t* m) {
    int clicked_slot = -1;
    ipc_lock(&IPC_CONTROL->lock);

    for (int i = (MAX_EXTERNAL_APPS - 5) - 1; i >= 0; i--) {
        int s = z_stack[i];
        if (!IPC_WINDOW_LIST[s].is_active) continue;

        int wx = (int)IPC_WINDOW_LIST[s].x;
        int wy = (int)IPC_WINDOW_LIST[s].y;
        int ww = (int)IPC_WINDOW_LIST[s].width;
        int wh = (int)IPC_WINDOW_LIST[s].height;
        int mx = (int)m->x, my = (int)m->y;
        
        if (mx < wx || mx > wx+ww || my < wy || my > wy+wh) continue;

        clicked_slot = s;
        int lx = mx - wx, ly = my - wy;

        int eh_teclado = (strcmp((char*)IPC_WINDOW_LIST[s].title, "Teclado Virtual LBF") == 0 || 
                          strcmp((char*)IPC_WINDOW_LIST[s].title, "Teclado Virtual OS v1.0") == 0);

        if (eh_teclado) {
            if (ly >= 6 && ly <= 22 && lx >= (ww-22) && lx <= (ww-6)) {
                IPC_WINDOW_LIST[s].is_active = 0; break; 
            }
            if (ly > 25) { 
                IPC_WINDOW_LIST[s].local_click_x = lx;
                IPC_WINDOW_LIST[s].local_click_y = ly;
                IPC_WINDOW_LIST[s].has_click_event = 1; 
            } else {
                dragging_slot = s; offX = mx-wx; offY = my-wy;
            }
        } else {
            if (IPC_CONTROL->active_focus_slot != s) {
                IPC_CONTROL->active_focus_slot = s;
                bring_to_front(s);
                if (lblStatus) {
                    char cap[128];
                    strcpy(cap, "Foco: ");
                    strncat(cap, (char*)IPC_WINDOW_LIST[s].title, sizeof(cap)-strlen(cap)-1);
                    strcpy(lblStatus->Graphic.Control.Caption, cap);
                }
            }
            if (ly >= 6 && ly <= 22 && lx >= (ww-22) && lx <= (ww-6)) {
                IPC_WINDOW_LIST[s].is_active = 0; break; 
            }
            if (ly <= 25) {
                dragging_slot = s; offX = mx-wx; offY = my-wy;
            } else {
                IPC_WINDOW_LIST[s].local_click_x = lx;
                IPC_WINDOW_LIST[s].local_click_y = ly;
                IPC_WINDOW_LIST[s].has_click_event = 1; 
            }
        }
        break; 
    }
    ipc_unlock(&IPC_CONTROL->lock);
    return clicked_slot;
}

/* ============================================================================
 * MENU INICIAR — desenho manual com icones e secoes
 * ============================================================================ */
static void Menu_Layout(void) {
    int y = MENU_PAD;
    for (int i = 0; i < g_menu_n; i++) {
        g_menu[i].top = y;
        y += g_menu[i].height;
    }
    if (frmStartMenu) frmStartMenu->Win.Control.Height = y + MENU_PAD;
}

static void Menu_Draw(void) {
    if (!frmStartMenu) return;
    int bx = frmStartMenu->Win.Control.Left;
    int by = frmStartMenu->Win.Control.Top;
    int bw = frmStartMenu->Win.Control.Width;

    for (int i = 0; i < g_menu_n; i++) {
        int iy = by + g_menu[i].top;
        int ih = g_menu[i].height;

        if (g_menu[i].eh_separador) {
            /* faixa de secao */
            Ret(bx+2, iy, bw-4, ih, 0xA8A8A8);
            Ret(bx+2, iy+ih-1, bw-4, 1, 0x888888);
            sys_draw_string(bx+10, iy+7, (char*)g_menu[i].caption, 0x202020, 1);
        } else {
            int hover = (g_menu_hover == i);
            Ret(bx+2, iy, bw-4, ih, hover ? 0x000080 : 0xC0C0C0);
            Draw_Glyph(g_menu[i].icon_id, bx+8, iy+5, 20);
            sys_draw_string(bx+36, iy+11, (char*)g_menu[i].caption,
                            hover ? 0xFFFFFF : 0x000000, 1);
        }
    }
}

static int Menu_HitTest(int my_global) {
    if (!frmStartMenu) return -1;
    int local = my_global - frmStartMenu->Win.Control.Top;
    for (int i = 0; i < g_menu_n; i++) {
        if (g_menu[i].eh_separador) continue;
        if (local >= g_menu[i].top && local < g_menu[i].top + g_menu[i].height)
            return i;
    }
    return -1;
}

/* ============================================================================
 * PIPELINE DE COMPOSICAO
 * ============================================================================ */
void Executar_Pipeline_Composicao(mouse_t* m) {
    graphics_clear(0x003A6EA5); 
    Draw_Desktop_Icons();

    ipc_lock(&IPC_CONTROL->lock);
    for (int i = 0; i < (MAX_EXTERNAL_APPS - 5); i++) {
        int s = z_stack[i];
        if (IPC_WINDOW_LIST[s].is_active) compose_app_window(s);
    }
    ipc_unlock(&IPC_CONTROL->lock);

    wm_render_pipeline();     

    if (is_start_menu_open && frmStartMenu) {
        gui_draw_form(frmStartMenu);
        gui_render_form(frmStartMenu);
        Menu_Draw();
    }
    
    cursor_draw(m->x, m->y, screen_w, screen_h);
    video_flip(ram_buffer);
}

/* ============================================================================
 * SETUP DA INTERFACE
 * ============================================================================ */
void Setup_Interface_Nativa(void) {
    frmTaskbar = gui_create_form("frmTaskbar", "Taskbar", 1);
    if (frmTaskbar) {
        frmTaskbar->BorderStyle = bsNone;
        frmTaskbar->Win.Control.Left = 0;
        frmTaskbar->Win.Control.Top = screen_h - 40;
        frmTaskbar->Win.Control.Width = screen_w;
        frmTaskbar->Win.Control.Height = 40;
        frmTaskbar->Win.Control.Color = 0xC0C0C0;
        frmTaskbar->Win.Control.Visible = 1;
        
        btnStart = gui_create_button(&frmTaskbar->Win, "btnStart", "Iniciar");
        if (btnStart) {
            btnStart->Win.Control.Left = 2;
            btnStart->Win.Control.Top = 2;
            btnStart->Win.Control.Width = 80;
            btnStart->Win.Control.Height = 36;
        }
        wm_set_desktop(frmTaskbar); 
    }
    
    lblStatus = gui_create_label((TWinControl*)frmTaskbar, "lblStatus",
                                 "LBF-OS64 BITS RUNTIME v7.8 [ KERNEL 3.8 ]");
    if (lblStatus) {
        lblStatus->Graphic.Control.Left = 100;
        lblStatus->Graphic.Control.Top = 12;
    }

    lblClock = gui_create_label((TWinControl*)frmTaskbar, "lblClock", "--/--/---- --:--");
    if (lblClock) {
        lblClock->Graphic.Control.Left = screen_w - 145;
        lblClock->Graphic.Control.Top = 12;
    }

    frmStartMenu = gui_create_form("frmStartMenu", "StartMenu", 1);
    if (frmStartMenu) {
        frmStartMenu->BorderStyle = bsNone;
        frmStartMenu->Win.Control.Width = MENU_W;
        frmStartMenu->Win.Control.Left = 0;
        frmStartMenu->Win.Control.Color = 0xC0C0C0;
        frmStartMenu->Win.Control.Visible = 0;
        Menu_Layout();
        frmStartMenu->Win.Control.Top = screen_h - 40 - frmStartMenu->Win.Control.Height;
    }
}

/* ============================================================================
 * LOOP PRINCIPAL
 * ============================================================================ */
int main() {
    graphics_init();  
    if (screen_w == 0 || screen_h == 0) sys_exit();
    
    wm_init();
    init_z_stack();
    Setup_Interface_Nativa();
    Init_Desktop_Icons();

    static int was_clicked = 0;
    static int active_click_slot = -1;
    static int clock_counter = 0;

    Atualizar_Relogio_Taskbar();

    while(1) {
        g_desk_tick++;

        mouse_t m; 
        get_mouse(&m);

        clock_counter++;
        if (clock_counter >= 50) {
            clock_counter = 0;
            Atualizar_Relogio_Taskbar();
        }

        /* hover do menu iniciar */
        if (is_start_menu_open && frmStartMenu) {
            if (m.x >= frmStartMenu->Win.Control.Left &&
                m.x <  frmStartMenu->Win.Control.Left + frmStartMenu->Win.Control.Width &&
                m.y >= frmStartMenu->Win.Control.Top &&
                m.y <  frmStartMenu->Win.Control.Top + frmStartMenu->Win.Control.Height) {
                g_menu_hover = Menu_HitTest((int)m.y);
            } else {
                g_menu_hover = -1;
            }
        } else {
            g_menu_hover = -1;
        }

        /* teclado para o slot focado */
        char key = get_key();
        if (key != 0) {
            ipc_lock(&IPC_CONTROL->lock);
            int fs = IPC_CONTROL->active_focus_slot;
            if (fs != -1 && IPC_WINDOW_LIST[fs].is_active) {
                AppWindowInfoExtended* ext = (AppWindowInfoExtended*)&IPC_WINDOW_LIST[fs];
                ext->fila_teclado_virtual = (uint8_t)key;
                ext->tem_evento_teclado = 1;
            }
            ipc_unlock(&IPC_CONTROL->lock);
        }

        Coletar_Slots_Inativos();
        
        /* raise externo */
        ipc_lock(&IPC_CONTROL->lock);
        int raise = IPC_CONTROL->raise_request;
        if (raise >= 5 && raise < MAX_EXTERNAL_APPS) {
            IPC_CONTROL->raise_request = -1;
            if (IPC_WINDOW_LIST[raise].is_active) {
                bring_to_front(raise);
                IPC_CONTROL->active_focus_slot = raise;
                if (lblStatus) {
                    char cap[128];
                    strcpy(cap, "Foco: ");
                    strncat(cap, (char*)IPC_WINDOW_LIST[raise].title, sizeof(cap)-strlen(cap)-1);
                    strcpy(lblStatus->Graphic.Control.Caption, cap);
                }
            }
        }
        ipc_unlock(&IPC_CONTROL->lock);

        Resolver_Launch_Pendente();

        if (m.buttons & 1) { 
            if (!was_clicked) {
                was_clicked = 1;
                active_click_slot = -1; 
                int click_handled = 0;

                int sbx = frmTaskbar->Win.Control.Left + btnStart->Win.Control.Left;
                int sby = frmTaskbar->Win.Control.Top + btnStart->Win.Control.Top;
                
                if (m.x >= sbx && m.x <= (sbx + btnStart->Win.Control.Width) &&
                    m.y >= sby && m.y <= (sby + btnStart->Win.Control.Height)) {
                    is_start_menu_open = !is_start_menu_open;
                    frmStartMenu->Win.Control.Visible = is_start_menu_open;
                    click_handled = 1;
                }
                else if (is_start_menu_open &&
                         m.x >= frmStartMenu->Win.Control.Left &&
                         m.x <  frmStartMenu->Win.Control.Left + frmStartMenu->Win.Control.Width &&
                         m.y >= frmStartMenu->Win.Control.Top &&
                         m.y <  frmStartMenu->Win.Control.Top + frmStartMenu->Win.Control.Height) {
                    int hit = Menu_HitTest((int)m.y);
                    if (hit >= 0 && g_menu[hit].exec_path)
                        Explorer_Lancar(g_menu[hit].exec_path);
                    is_start_menu_open = 0;
                    frmStartMenu->Win.Control.Visible = 0;
                    click_handled = 1;
                }
                else if (is_start_menu_open) {
                    is_start_menu_open = 0;
                    frmStartMenu->Win.Control.Visible = 0;
                }

                if (!click_handled && dragging_slot == -1 &&
                    m.y < (screen_h - DESK_TASKBAR_H)) {
                    if (Processar_Clique_Desktop(&m)) click_handled = 1;
                }

                if (!click_handled && dragging_slot == -1) {
                    active_click_slot = Processar_Clique_Janela(&m);
                    if (active_click_slot != -1) Desktop_Clear_Selection();
                }

            } else {
                ipc_lock(&IPC_CONTROL->lock);
                if (dragging_slot != -1) {
                    IPC_WINDOW_LIST[dragging_slot].x = (int)m.x - offX;
                    IPC_WINDOW_LIST[dragging_slot].y = (int)m.y - offY;
                } else if (active_click_slot != -1) {
                    int s = active_click_slot;
                    if (IPC_WINDOW_LIST[s].is_active) {
                        IPC_WINDOW_LIST[s].local_click_x = (int)m.x - (int)IPC_WINDOW_LIST[s].x;
                        IPC_WINDOW_LIST[s].local_click_y = (int)m.y - (int)IPC_WINDOW_LIST[s].y;
                        IPC_WINDOW_LIST[s].has_click_event = 1; 
                    }
                }
                ipc_unlock(&IPC_CONTROL->lock);
            }
        } else {
            was_clicked = 0;
            dragging_slot = -1;
            active_click_slot = -1; 
        }

        Executar_Pipeline_Composicao(&m);
        sys_sleep(10);
    }
}
