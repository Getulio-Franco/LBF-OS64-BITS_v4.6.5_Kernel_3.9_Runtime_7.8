/* ============================================================================
   PAINT v3.2 - LBF-OS64BITS
   Editor de imagens nativo Ring 3 - sem libc

   Correcao v3.2 (arrasto de selecao no EditPath):
   O campo de caminho estava no caminho com click_cooldown, que descartava
   os eventos de arrasto. Agora Edit/Memo recebem TODO evento, e o
   GUI_MouseRelease so acontece apos CLICK_QUIET frames sem evento nenhum.

   ATENCAO: PainelArea e um TMemo usado como PLACEHOLDER visual do canvas.
   Ele NAO entra na lista de alvos de texto — senao o canvas inteiro cairia
   no caminho de texto e o desenho pararia de funcionar. O clique nele
   continua sendo tratado pelo ramo do canvas (No_Canvas).

   Mantido da v3.1:
   - ZOOM REAL (1x a 4x) com Viewport e Scrollbars automaticas
   - Ferramenta MAO (Pan): arrasta a imagem ampliada (Tecla H)
   - Auto-scroll ao desenhar perto da borda
   - Setas rolam, Z alterna zoom, +/- espessura

   Formato BMP: 24-bit BI_RGB bottom-up, padding de 4 bytes por linha.
============================================================================ */

#include "sdk/libgui.h"
#include "../system/graphics.h"
#include "../gui/wm.h"
#include "../system/string.h"
#include "../system/sysutils.h"
#include "../system/liblib.h"
#include "components/TOS_IPC.h"

void gui_draw_form(TForm* form);
void gui_render_form(TForm* form);
extern void  events_process_mouse(int x, int y, int pressed, int button);
extern void* g_focused_control;

/* ============================================================================
   [1] CONFIGURACAO E MAPA DE FAIXAS
============================================================================ */

#define APP_TITLE   "Paint v3.2"

#define WIN_W       800
#define WIN_H       600

#define IMG_W       320
#define IMG_H       240

/* --- Painel esquerdo: faixas verticais --- */
#define PAINEL_X    10
#define PAINEL_W    168

#define FY_TOOL_LBL   68
#define FY_TOOL_INI   84
#define FY_ESP_LBL    246
#define FY_ESP_BTN    262
#define FY_COR_LBL    292
#define FY_PALETA     308
#define FY_AMOSTRA    450
#define FY_IMG_LBL    482
#define FY_IMG_B1     498
#define FY_IMG_B2     526
#define FY_IMG_B3     554

/* --- Area util do canvas --- */
#define AREA_X      186
#define AREA_Y      68
#define AREA_W      604
#define AREA_H      456

/* Rodape */
#define FY_STATUS1  532
#define FY_STATUS2  552
#define FY_HELP1    572
#define FY_HELP2    586

#define PATH_CAP    128

/* Paleta */
#define PAL_CEL     30
#define PAL_GAP     4
#define PAL_COLS    4

enum {
    T_LAPIS = 0, T_PINCEL, T_BORRACHA, T_LINHA,
    T_RET, T_RET_FULL, T_ELIPSE, T_ELIP_FULL,
    T_BALDE, T_GOTAS, T_MAO, T_COUNT
};

static const char* TOOL_NAME[T_COUNT] = {
    "Lapis", "Pincel", "Borracha", "Linha",
    "Retangulo", "Ret cheio", "Elipse", "Elipse cheia",
    "Balde", "Conta-gotas", "Mao (arrastar)"
};

static const char* TOOL_LBL[T_COUNT] = {
    "LAPIS", "PINCEL", "BORRACHA", "LINHA", "RETANG",
    "RET FULL", "ELIPSE", "ELI FULL", "BALDE", "GOTAS", "MAO"
};

/* Teclas */
#define K_UP        17
#define K_DOWN      18
#define K_LEFT      19
#define K_RIGHT     20
#define K_DELETE    127
#define K_ESC       27
#define K_CTRL_ON   30
#define K_CTRL_OFF  31

#define CLICK_COOLDOWN  6
#define CLICK_QUIET     3
#define ZOOM_MAX        4
#define PAN_STEP        24

int my_app_slot = -1;
TGUIEnvironment MyApp;

static TGUIControl* EditPath   = NULL;
static TGUIControl* BtnNovo    = NULL;
static TGUIControl* BtnAbrir   = NULL;
static TGUIControl* BtnSalvar  = NULL;
static TGUIControl* BtnUndo    = NULL;
static TGUIControl* BtnLimpar  = NULL;
static TGUIControl* BtnZoom    = NULL;
static TGUIControl* BtnFlipH   = NULL;
static TGUIControl* BtnFlipV   = NULL;
static TGUIControl* BtnInvert  = NULL;
static TGUIControl* BtnTrocar  = NULL;
static TGUIControl* ToolBtn[T_COUNT];
static TGUIControl* BtnMenos   = NULL;
static TGUIControl* BtnMais    = NULL;
static TGUIControl* LblTool    = NULL;
static TGUIControl* LblPos     = NULL;
static TGUIControl* LblStatus  = NULL;
static TGUIControl* PainelArea = NULL;

/* ============================================================================
   [2] ESTADO
============================================================================ */

static uint32_t img[IMG_W * IMG_H];
static uint32_t undo_img[IMG_W * IMG_H];
static bool     undo_valid = false;

static uint32_t pal[16] = {
    0xFF000000, 0xFF808080, 0xFFC0C0C0, 0xFFFFFFFF,
    0xFF800000, 0xFFFF0000, 0xFF808000, 0xFFFFFF00,
    0xFF008000, 0xFF00FF00, 0xFF008080, 0xFF00FFFF,
    0xFF000080, 0xFF0000FF, 0xFF800080, 0xFFFF00FF
};

static uint32_t cor_pri = 0xFF000000;
static uint32_t cor_sec = 0xFFFFFFFF;
static int      pal_sel = 0;

static int  tool      = T_LAPIS;
static int  espessura = 2;
static int  zoom      = 1;
static bool modificado= false;
static bool ctrl_on   = false;

static char status_msg[80] = "Pronto.";
static char caminho_atual[PATH_CAP] = "";

/* Arrasto de desenho */
static bool desenhando = false;
static int  drag_x0 = 0, drag_y0 = 0;
static int  drag_x1 = 0, drag_y1 = 0;
static int  last_x  = -1, last_y = -1;
static uint32_t drag_cor = 0xFF000000;
static uint32_t shape_backup[IMG_W * IMG_H];
static bool shape_active = false;

/* Viewport / Zoom */
static int cv_x = AREA_X;
static int cv_y = AREA_Y;
static int view_x = 0, view_y = 0;
static bool tool_pan = false;
static bool panning = false;
static int pan_ref_x = 0, pan_ref_y = 0;
static int pan_vx0 = 0, pan_vy0 = 0;

static void Renderizar(void);
static void Atualizar_Labels(void);
static void Recalcular_Canvas(void);

/* ============================================================================
   [3] HELPERS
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

static void Label_SetText(TGUIControl* lbl, const char* text) {
    if (!lbl || !lbl->KernelHandle || !text) return;
    gui_set_prop((void*)lbl->KernelHandle, PROP_CAPTION, (uintptr_t)text);
}

static const char* edit_text(TGUIControl* e) {
    const char* t = e ? GUI_Edit_GetText(e) : NULL;
    return t ? t : "";
}

static void Set_Status(const char* msg) {
    s_copy(status_msg, sizeof(status_msg), msg);
    Atualizar_Labels();
}

static int BW(const char* cap) {
    return (int)strlen(cap) * 8 + 18;
}

/* [NOVO v3.2] O ponto caiu num campo de texto editavel?
   IMPORTANTE: PainelArea NAO entra aqui. Ele e um TMemo placeholder do
   canvas; se entrasse, o canvas todo iria para o caminho de texto e o
   desenho pararia. So o EditPath e texto de verdade neste app. */
static bool Clique_Em_Texto(int rx, int ry) {
    TGUIControl* alvos[] = { EditPath };
    for (size_t i = 0; i < sizeof(alvos) / sizeof(alvos[0]); i++) {
        TGUIControl* c = alvos[i];
        if (c && rx >= c->Left && rx < c->Left + c->Width &&
                 ry >= c->Top  && ry < c->Top  + c->Height) return true;
    }
    return false;
}

/* ============================================================================
   [4] PIXEL / PRIMITIVAS
============================================================================ */

static inline bool Dentro(int x, int y) {
    return x >= 0 && x < IMG_W && y >= 0 && y < IMG_H;
}

static inline void Put(int x, int y, uint32_t c) {
    if (Dentro(x, y)) img[y * IMG_W + x] = c;
}

static inline uint32_t Get(int x, int y) {
    return Dentro(x, y) ? img[y * IMG_W + x] : 0xFFFFFFFF;
}

static void Blob(int x, int y, int n, uint32_t c) {
    int r = n / 2;
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++)
            Put(x + dx, y + dy, c);
}

static void Linha(int x0, int y0, int x1, int y1, int n, uint32_t c) {
    int dx = (x1 > x0) ? (x1 - x0) : (x0 - x1);
    int dy = (y1 > y0) ? (y1 - y0) : (y0 - y1);
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx - dy;
    int guarda = IMG_W * IMG_H * 2;

    while (guarda-- > 0) {
        Blob(x0, y0, n, c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = err * 2;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 <  dx) { err += dx; y0 += sy; }
    }
}

static void Retangulo(int x0, int y0, int x1, int y1, bool cheio, int n, uint32_t c) {
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
    if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }

    if (cheio) {
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) Put(x, y, c);
    } else {
        Linha(x0, y0, x1, y0, n, c);
        Linha(x0, y1, x1, y1, n, c);
        Linha(x0, y0, x0, y1, n, c);
        Linha(x1, y0, x1, y1, n, c);
    }
}

static void Elipse(int x0, int y0, int x1, int y1, bool cheia, int n, uint32_t c) {
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
    if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }

    int cx = (x0 + x1) / 2;
    int cy = (y0 + y1) / 2;
    int rx = (x1 - x0) / 2;
    int ry = (y1 - y0) / 2;

    if (rx < 1 || ry < 1) { Linha(x0, y0, x1, y1, n, c); return; }

    if (cheia) {
        int64_t rx2 = (int64_t)rx * rx;
        int64_t ry2 = (int64_t)ry * ry;
        for (int dy = -ry; dy <= ry; dy++) {
            int64_t alvo = rx2 * (ry2 - (int64_t)dy * dy);
            int mx = 0;
            while (mx < rx && (int64_t)(mx + 1) * (mx + 1) * ry2 <= alvo) mx++;
            for (int x = cx - mx; x <= cx + mx; x++) Put(x, cy + dy, c);
        }
        return;
    }

    int64_t rx2 = (int64_t)rx * rx;
    int64_t ry2 = (int64_t)ry * ry;
    int x = 0, y = ry;
    int64_t px = 0, py = 2 * rx2 * y;

    int64_t p1 = ry2 - rx2 * ry + rx2 / 4;
    while (px < py) {
        Blob(cx + x, cy + y, n, c);
        Blob(cx - x, cy + y, n, c);
        Blob(cx + x, cy - y, n, c);
        Blob(cx - x, cy - y, n, c);
        x++;
        px += 2 * ry2;
        if (p1 < 0) {
            p1 += ry2 + px;
        } else {
            y--;
            py -= 2 * rx2;
            p1 += ry2 + px - py;
        }
    }

    int64_t p2 = ry2 * (int64_t)(x * 2 + 1) * (x * 2 + 1) / 4
               + rx2 * (int64_t)(y - 1) * (y - 1) - rx2 * ry2;
    while (y >= 0) {
        Blob(cx + x, cy + y, n, c);
        Blob(cx - x, cy + y, n, c);
        Blob(cx + x, cy - y, n, c);
        Blob(cx - x, cy - y, n, c);
        y--;
        py -= 2 * rx2;
        if (p2 > 0) {
            p2 += rx2 - py;
        } else {
            x++;
            px += 2 * ry2;
            p2 += rx2 - py + px;
        }
    }
}

#define FILL_STACK 8192
static int fill_sx[FILL_STACK];
static int fill_sy[FILL_STACK];

static void Balde(int x, int y, uint32_t nova) {
    if (!Dentro(x, y)) return;
    uint32_t alvo = Get(x, y);
    if (alvo == nova) return;

    int sp = 0;
    fill_sx[sp] = x; fill_sy[sp] = y; sp++;
    int guarda = IMG_W * IMG_H * 2;

    while (sp > 0 && guarda-- > 0) {
        sp--;
        int px = fill_sx[sp], py = fill_sy[sp];
        if (!Dentro(px, py)) continue;
        if (img[py * IMG_W + px] != alvo) continue;

        int xa = px;
        while (xa > 0 && img[py * IMG_W + xa - 1] == alvo) xa--;
        int xb = px;
        while (xb < IMG_W - 1 && img[py * IMG_W + xb + 1] == alvo) xb++;

        for (int i = xa; i <= xb; i++) img[py * IMG_W + i] = nova;

        for (int i = xa; i <= xb; i++) {
            if (py > 0 && img[(py - 1) * IMG_W + i] == alvo && sp < FILL_STACK) {
                fill_sx[sp] = i; fill_sy[sp] = py - 1; sp++;
            }
            if (py < IMG_H - 1 && img[(py + 1) * IMG_W + i] == alvo && sp < FILL_STACK) {
                fill_sx[sp] = i; fill_sy[sp] = py + 1; sp++;
            }
        }
    }
}

/* ============================================================================
   [5] OPERACOES
============================================================================ */

static void Guardar_Undo(void) {
    for (int i = 0; i < IMG_W * IMG_H; i++) undo_img[i] = img[i];
    undo_valid = true;
}

static void Desfazer(void) {
    if (!undo_valid) { Set_Status("Nada para desfazer."); return; }
    for (int i = 0; i < IMG_W * IMG_H; i++) {
        uint32_t t = img[i];
        img[i] = undo_img[i];
        undo_img[i] = t;
    }
    modificado = true;
    Set_Status("Desfeito (de novo refaz).");
}

static void Preencher(uint32_t c) {
    for (int i = 0; i < IMG_W * IMG_H; i++) img[i] = c;
}

static void Limpar(void) {
    Guardar_Undo();
    Preencher(cor_sec);
    modificado = true;
    Set_Status("Canvas limpo.");
}

static void Novo(void) {
    Guardar_Undo();
    Preencher(0xFFFFFFFF);
    modificado = false;
    caminho_atual[0] = '\0';
    GUI_Edit_SetText(EditPath, "0:/desenho.bmp");
    view_x = 0; view_y = 0; zoom = 1;
    Set_Status("Nova imagem 320x240.");
}

static void Espelhar_H(void) {
    Guardar_Undo();
    for (int y = 0; y < IMG_H; y++)
        for (int x = 0; x < IMG_W / 2; x++) {
            uint32_t t = img[y * IMG_W + x];
            img[y * IMG_W + x] = img[y * IMG_W + (IMG_W - 1 - x)];
            img[y * IMG_W + (IMG_W - 1 - x)] = t;
        }
    modificado = true;
    Set_Status("Espelhado horizontal.");
}

static void Espelhar_V(void) {
    Guardar_Undo();
    for (int y = 0; y < IMG_H / 2; y++)
        for (int x = 0; x < IMG_W; x++) {
            uint32_t t = img[y * IMG_W + x];
            img[y * IMG_W + x] = img[(IMG_H - 1 - y) * IMG_W + x];
            img[(IMG_H - 1 - y) * IMG_W + x] = t;
        }
    modificado = true;
    Set_Status("Espelhado vertical.");
}

static void Inverter(void) {
    Guardar_Undo();
    for (int i = 0; i < IMG_W * IMG_H; i++)
        img[i] = 0xFF000000u | (~img[i] & 0x00FFFFFFu);
    modificado = true;
    Set_Status("Cores invertidas.");
}

static void Trocar_Cores(void) {
    uint32_t t = cor_pri;
    cor_pri = cor_sec;
    cor_sec = t;
    Set_Status("Primaria/secundaria trocadas.");
}

/* ============================================================================
   [6] BMP
============================================================================ */

static void wr16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void wr32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int32_t rd32s(const uint8_t* p) { return (int32_t)rd32(p); }

static uint16_t rd16(const uint8_t* p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

#define BMP_BUF_CAP (IMG_W * IMG_H * 4 + 4096)
static uint8_t bmp_buf[BMP_BUF_CAP];

static void Salvar(void) {
    char caminho[PATH_CAP];
    s_copy(caminho, sizeof(caminho), edit_text(EditPath));
    if (!caminho[0]) { Set_Status("Informe o caminho."); return; }

    int row_size  = ((IMG_W * 3 + 3) / 4) * 4;
    int pix_size  = row_size * IMG_H;
    int file_size = 54 + pix_size;

    if (file_size > BMP_BUF_CAP) { Set_Status("Buffer insuficiente."); return; }

    for (int i = 0; i < file_size; i++) bmp_buf[i] = 0;

    bmp_buf[0] = 'B'; bmp_buf[1] = 'M';
    wr32(bmp_buf + 2,  (uint32_t)file_size);
    wr32(bmp_buf + 6,  0);
    wr32(bmp_buf + 10, 54);

    wr32(bmp_buf + 14, 40);
    wr32(bmp_buf + 18, (uint32_t)IMG_W);
    wr32(bmp_buf + 22, (uint32_t)IMG_H);
    wr16(bmp_buf + 26, 1);
    wr16(bmp_buf + 28, 24);
    wr32(bmp_buf + 30, 0);
    wr32(bmp_buf + 34, (uint32_t)pix_size);
    wr32(bmp_buf + 38, 2835);
    wr32(bmp_buf + 42, 2835);
    wr32(bmp_buf + 46, 0);
    wr32(bmp_buf + 50, 0);

    for (int y = 0; y < IMG_H; y++) {
        int src_y = IMG_H - 1 - y;
        uint8_t* row = bmp_buf + 54 + y * row_size;
        for (int x = 0; x < IMG_W; x++) {
            uint32_t c = img[src_y * IMG_W + x];
            row[x * 3 + 0] = (uint8_t)(c & 0xFF);
            row[x * 3 + 1] = (uint8_t)((c >> 8) & 0xFF);
            row[x * 3 + 2] = (uint8_t)((c >> 16) & 0xFF);
        }
    }

    int rc = sys_fat_write(caminho, (void*)bmp_buf, (uint32_t)file_size);

    char msg[80], num[16];
    msg[0] = '\0';
    if (rc == 0) {
        IntToStr(file_size, num);
        s_cat(msg, sizeof(msg), "Salvo ");
        s_cat(msg, sizeof(msg), num);
        s_cat(msg, sizeof(msg), " bytes BMP.");
        modificado = false;
        s_copy(caminho_atual, sizeof(caminho_atual), caminho);
    } else {
        s_cat(msg, sizeof(msg), "ERRO ao gravar.");
    }
    Set_Status(msg);
}

static void Abrir(void) {
    char caminho[PATH_CAP];
    s_copy(caminho, sizeof(caminho), edit_text(EditPath));
    if (!caminho[0]) { Set_Status("Informe o caminho."); return; }

    int n = sys_fat_read(caminho, (void*)bmp_buf, BMP_BUF_CAP);
    if (n < 0) n = 0;
    if (n > BMP_BUF_CAP) n = BMP_BUF_CAP;

    if (n < 54) { Set_Status("Vazio ou nao encontrado."); return; }
    if (bmp_buf[0] != 'B' || bmp_buf[1] != 'M') { Set_Status("Nao e BMP."); return; }

    uint32_t off  = rd32(bmp_buf + 10);
    int32_t  w    = rd32s(bmp_buf + 18);
    int32_t  h    = rd32s(bmp_buf + 22);
    uint16_t bpp  = rd16(bmp_buf + 28);
    uint32_t comp = rd32(bmp_buf + 30);

    if (bpp != 24 && bpp != 32) { Set_Status("So BMP 24 ou 32 bits."); return; }
    if (comp != 0 && comp != 3) { Set_Status("Comprimido nao suportado."); return; }
    if (w <= 0 || h == 0)       { Set_Status("Dimensao invalida."); return; }

    int height = (h > 0) ? h : -h;
    int bpx = bpp / 8;
    int row_size = ((w * bpx + 3) / 4) * 4;

    if (off >= (uint32_t)n) { Set_Status("Offset invalido."); return; }

    Guardar_Undo();
    Preencher(0xFFFFFFFF);

    int cw = (w < IMG_W) ? w : IMG_W;
    int ch = (height < IMG_H) ? height : IMG_H;
    int ox = (IMG_W - cw) / 2;
    int oy = (IMG_H - ch) / 2;

    for (int y = 0; y < ch; y++) {
        int src_row = (h > 0) ? (height - 1 - y) : y;
        const uint8_t* row = bmp_buf + off + (uint32_t)src_row * row_size;
        if ((long)(row - bmp_buf) + cw * bpx > n) break;

        for (int x = 0; x < cw; x++) {
            uint8_t b = row[x * bpx + 0];
            uint8_t g = row[x * bpx + 1];
            uint8_t r = row[x * bpx + 2];
            img[(oy + y) * IMG_W + (ox + x)] =
                0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
        }
    }

    s_copy(caminho_atual, sizeof(caminho_atual), caminho);
    modificado = false;
    view_x = 0; view_y = 0; zoom = 1;

    char msg[80], num[16];
    msg[0] = '\0';
    s_cat(msg, sizeof(msg), "Aberto ");
    IntToStr(w, num);      s_cat(msg, sizeof(msg), num);
    s_cat(msg, sizeof(msg), "x");
    IntToStr(height, num); s_cat(msg, sizeof(msg), num);
    if (w > IMG_W || height > IMG_H)      s_cat(msg, sizeof(msg), " recortado");
    else if (w < IMG_W || height < IMG_H) s_cat(msg, sizeof(msg), " centralizado");
    Set_Status(msg);
}

/* ============================================================================
   [7] VIEWPORT, ZOOM E COORDENADAS
============================================================================ */

static int View_Cols(void) { return AREA_W / zoom; }
static int View_Rows(void) { return AREA_H / zoom; }

static void Clamp_View(void) {
    int max_x = IMG_W - View_Cols();
    int max_y = IMG_H - View_Rows();
    if (max_x < 0) max_x = 0;
    if (max_y < 0) max_y = 0;
    if (view_x > max_x) view_x = max_x;
    if (view_y > max_y) view_y = max_y;
    if (view_x < 0) view_x = 0;
    if (view_y < 0) view_y = 0;
}

static int Canvas_W(void) {
    int c = View_Cols();
    if (c > IMG_W) c = IMG_W;
    return c * zoom;
}
static int Canvas_H(void) {
    int r = View_Rows();
    if (r > IMG_H) r = IMG_H;
    return r * zoom;
}

static void Recalcular_Canvas(void) {
    Clamp_View();
    cv_x = AREA_X + (AREA_W - Canvas_W()) / 2;
    cv_y = AREA_Y + (AREA_H - Canvas_H()) / 2;
    if (cv_x < AREA_X) cv_x = AREA_X;
    if (cv_y < AREA_Y) cv_y = AREA_Y;
}

static bool No_Canvas(int px, int py) {
    return px >= cv_x && px < cv_x + Canvas_W() &&
           py >= cv_y && py < cv_y + Canvas_H();
}

static void Tela_Para_Img(int px, int py, int* ix, int* iy) {
    int x = view_x + (px - cv_x) / zoom;
    int y = view_y + (py - cv_y) / zoom;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= IMG_W) x = IMG_W - 1;
    if (y >= IMG_H) y = IMG_H - 1;
    *ix = x; *iy = y;
}

static void Set_Zoom(int novo) {
    if (novo < 1) novo = 1;
    if (novo > ZOOM_MAX) novo = ZOOM_MAX;
    if (novo == zoom) return;

    int cx = view_x + View_Cols() / 2;
    int cy = view_y + View_Rows() / 2;

    zoom = novo;

    view_x = cx - View_Cols() / 2;
    view_y = cy - View_Rows() / 2;
    Clamp_View();
    Recalcular_Canvas();
}

static void Scroll_View(int dx, int dy) {
    view_x += dx;
    view_y += dy;
    Clamp_View();
    Recalcular_Canvas();
}

static void Revelar_Ponto(int ix, int iy) {
    int vc = View_Cols(), vr = View_Rows();
    if (vc >= IMG_W && vr >= IMG_H) return;

    if (ix < view_x) view_x = ix;
    if (ix >= view_x + vc) view_x = ix - vc + 1;
    if (iy < view_y) view_y = iy;
    if (iy >= view_y + vr) view_y = iy - vr + 1;
    Clamp_View();
    Recalcular_Canvas();
}

static int Pal_Hit(int px, int py) {
    if (px < PAINEL_X || py < FY_PALETA) return -1;
    int rel_x = px - PAINEL_X;
    int rel_y = py - FY_PALETA;
    int passo = PAL_CEL + PAL_GAP;
    int col = rel_x / passo;
    int lin = rel_y / passo;
    if (col >= PAL_COLS || lin >= 4) return -1;
    if (rel_x % passo >= PAL_CEL) return -1;
    if (rel_y % passo >= PAL_CEL) return -1;
    int idx = lin * PAL_COLS + col;
    return (idx < 16) ? idx : -1;
}

/* ============================================================================
   [8] DESENHO
============================================================================ */

#define SB_T 10

static void Desenhar_Paleta(void) {
    int passo = PAL_CEL + PAL_GAP;

    for (int i = 0; i < 16; i++) {
        int col = i % PAL_COLS;
        int lin = i / PAL_COLS;
        int x = PAINEL_X + col * passo;
        int y = FY_PALETA + lin * passo;

        uint32_t borda = (i == pal_sel) ? 0xFFFFFF : 0x404040;
        sys_draw_rect(x - 2, y - 2, PAL_CEL + 4, PAL_CEL + 4, borda);
        sys_draw_rect(x, y, PAL_CEL, PAL_CEL, pal[i] & 0x00FFFFFFu);
    }

    sys_draw_rect(PAINEL_X,      FY_AMOSTRA, 36, 22, 0x404040);
    sys_draw_rect(PAINEL_X + 2,  FY_AMOSTRA + 2, 32, 18, cor_pri & 0x00FFFFFFu);
    sys_draw_rect(PAINEL_X + 44, FY_AMOSTRA, 36, 22, 0x404040);
    sys_draw_rect(PAINEL_X + 46, FY_AMOSTRA + 2, 32, 18, cor_sec & 0x00FFFFFFu);
    sys_draw_string(PAINEL_X + 88, FY_AMOSTRA + 7, "1a 2a", 0x000000, 1);
}

static void Desenhar_Canvas(void) {
    int cw = Canvas_W(), ch = Canvas_H();
    int vc = View_Cols(), vr = View_Rows();
    if (vc > IMG_W) vc = IMG_W;
    if (vr > IMG_H) vr = IMG_H;

    sys_draw_rect(AREA_X, AREA_Y, AREA_W, AREA_H, 0x707070);

    sys_draw_rect(cv_x - 2, cv_y - 2, cw + 4, ch + 4, 0x303030);
    sys_draw_rect(cv_x - 1, cv_y - 1, cw + 2, ch + 2, 0xFFFFFF);

    if (!ram_buffer || bpp_bytes != 4) return;

    for (int ry = 0; ry < vr; ry++) {
        int iy = view_y + ry;
        if (iy >= IMG_H) break;

        int sy = cv_y + ry * zoom;
        if (sy < 0 || sy + zoom > screen_h) continue;

        const uint32_t* src = &img[iy * IMG_W + view_x];

        for (int zy = 0; zy < zoom; zy++) {
            uint32_t* dst = (uint32_t*)(ram_buffer +
                            (size_t)(sy + zy) * (size_t)screen_pitch);

            for (int rx = 0; rx < vc; rx++) {
                int sx = cv_x + rx * zoom;
                if (sx < 0 || sx + zoom > screen_w) continue;

                uint32_t c = src[rx] & 0x00FFFFFFu;
                for (int zx = 0; zx < zoom; zx++) dst[sx + zx] = c;
            }
        }
    }

    if (IMG_W > View_Cols()) {
        int bx = AREA_X, by = AREA_Y + AREA_H - SB_T;
        sys_draw_rect(bx, by, AREA_W, SB_T, 0xB0B0B0);
        int th = AREA_W * View_Cols() / IMG_W;
        if (th < 16) th = 16;
        int mx = IMG_W - View_Cols();
        int tx = (mx > 0) ? (AREA_W - th) * view_x / mx : 0;
        sys_draw_rect(bx + tx, by + 1, th, SB_T - 2, 0x606060);
    }

    if (IMG_H > View_Rows()) {
        int bx = AREA_X + AREA_W - SB_T, by = AREA_Y;
        sys_draw_rect(bx, by, SB_T, AREA_H, 0xB0B0B0);
        int th = AREA_H * View_Rows() / IMG_H;
        if (th < 16) th = 16;
        int my = IMG_H - View_Rows();
        int ty = (my > 0) ? (AREA_H - th) * view_y / my : 0;
        sys_draw_rect(bx + 1, by + ty, SB_T - 2, th, 0x606060);
    }

    if (!desenhando && !tool_pan && last_x >= 0 && last_y >= 0 &&
        last_x >= view_x && last_x < view_x + vc &&
        last_y >= view_y && last_y < view_y + vr) {
        int sx = cv_x + (last_x - view_x) * zoom;
        int sy = cv_y + (last_y - view_y) * zoom;
        sys_draw_rect(sx - 4, sy, 9, 1, 0xFF00FF);
        sys_draw_rect(sx, sy - 4, 1, 9, 0xFF00FF);
    }
}

static void Flush_Grafico_Janela(void) {
    if (my_app_slot < 0 || !MyApp.MainWindow) return;

    gui_draw_form((TForm*)MyApp.MainWindow);
    gui_render_form((TForm*)MyApp.MainWindow);

    Desenhar_Canvas();
    Desenhar_Paleta();

    OS_IPC_FlipBuffers(my_app_slot, WIN_W, WIN_H);
}

static void Atualizar_Labels(void) {
    char buf[96], num[16];

    buf[0] = '\0';
    s_cat(buf, sizeof(buf), TOOL_NAME[tool]);
    s_cat(buf, sizeof(buf), " esp");
    IntToStr(espessura, num); s_cat(buf, sizeof(buf), num);
    s_cat(buf, sizeof(buf), " zoom");
    IntToStr(zoom, num); s_cat(buf, sizeof(buf), num);
    s_cat(buf, sizeof(buf), "x");
    Label_SetText(LblTool, buf);

    buf[0] = '\0';
    if (last_x >= 0) {
        IntToStr(last_x, num); s_cat(buf, sizeof(buf), num);
        s_cat(buf, sizeof(buf), ",");
        IntToStr(last_y, num); s_cat(buf, sizeof(buf), num);
    } else {
        s_cat(buf, sizeof(buf), "-,-");
    }
    s_cat(buf, sizeof(buf), "  320x240");
    if (IMG_W > View_Cols() || IMG_H > View_Rows()) {
        s_cat(buf, sizeof(buf), "  vista ");
        IntToStr(view_x, num); s_cat(buf, sizeof(buf), num);
        s_cat(buf, sizeof(buf), ",");
        IntToStr(view_y, num); s_cat(buf, sizeof(buf), num);
    }
    Label_SetText(LblPos, buf);

    buf[0] = '\0';
    s_cat(buf, sizeof(buf), status_msg);
    if (modificado) s_cat(buf, sizeof(buf), " [MOD]");
    Label_SetText(LblStatus, buf);
}

static void Renderizar(void) {
    Recalcular_Canvas();
    Atualizar_Labels();
    Flush_Grafico_Janela();
}

/* ============================================================================
   [9] FERRAMENTAS
============================================================================ */

static bool Tool_Eh_Forma(int t) {
    return t == T_LINHA || t == T_RET || t == T_RET_FULL ||
           t == T_ELIPSE || t == T_ELIP_FULL;
}

static bool Tool_Eh_Traco(int t) {
    return t == T_LAPIS || t == T_PINCEL || t == T_BORRACHA;
}

static void Aplicar_Forma(int x0, int y0, int x1, int y1, uint32_t c) {
    switch (tool) {
        case T_LINHA:     Linha(x0, y0, x1, y1, espessura, c); break;
        case T_RET:       Retangulo(x0, y0, x1, y1, false, espessura, c); break;
        case T_RET_FULL:  Retangulo(x0, y0, x1, y1, true,  espessura, c); break;
        case T_ELIPSE:    Elipse(x0, y0, x1, y1, false, espessura, c); break;
        case T_ELIP_FULL: Elipse(x0, y0, x1, y1, true,  espessura, c); break;
        default: break;
    }
}

static void Traco_Ponto(int x, int y, uint32_t c) {
    int n = (tool == T_LAPIS) ? 1 : espessura;
    if (tool == T_BORRACHA) c = cor_sec;

    if (last_x >= 0 && last_y >= 0) Linha(last_x, last_y, x, y, n, c);
    else Blob(x, y, n, c);

    last_x = x; last_y = y;
}

static void Canvas_Down(int ix, int iy, uint32_t c) {
    drag_cor = c;
    drag_x0 = ix; drag_y0 = iy;
    drag_x1 = ix; drag_y1 = iy;
    desenhando = true;
    last_x = -1; last_y = -1;

    if (tool == T_BALDE) {
        Guardar_Undo();
        Balde(ix, iy, c);
        modificado = true;
        desenhando = false;
        Set_Status("Balde aplicado.");
        return;
    }

    if (tool == T_GOTAS) {
        cor_pri = Get(ix, iy);
        desenhando = false;
        Set_Status("Cor capturada.");
        return;
    }

    if (Tool_Eh_Forma(tool)) {
        Guardar_Undo();
        for (int i = 0; i < IMG_W * IMG_H; i++) shape_backup[i] = img[i];
        shape_active = true;
        return;
    }

    if (Tool_Eh_Traco(tool)) {
        Guardar_Undo();
        Traco_Ponto(ix, iy, c);
        modificado = true;
    }
}

static void Canvas_Move(int ix, int iy) {
    if (!desenhando) { last_x = ix; last_y = iy; return; }

    drag_x1 = ix; drag_y1 = iy;

    if (shape_active) {
        for (int i = 0; i < IMG_W * IMG_H; i++) img[i] = shape_backup[i];
        Aplicar_Forma(drag_x0, drag_y0, ix, iy, drag_cor);
        return;
    }

    if (Tool_Eh_Traco(tool)) {
        Traco_Ponto(ix, iy, drag_cor);
        modificado = true;
    }
}

static void Canvas_Up(int ix, int iy) {
    if (!desenhando) return;

    if (shape_active) {
        for (int i = 0; i < IMG_W * IMG_H; i++) img[i] = shape_backup[i];
        Aplicar_Forma(drag_x0, drag_y0, ix, iy, drag_cor);
        shape_active = false;
        modificado = true;
        Set_Status("Forma aplicada.");
    }

    desenhando = false;
    last_x = ix; last_y = iy;
}

/* ============================================================================
   [10] CALLBACKS
============================================================================ */

static void OnNovo(void* s)   { (void)s; Novo();       Renderizar(); }
static void OnAbrir(void* s)  { (void)s; Abrir();      Renderizar(); }
static void OnSalvar(void* s) { (void)s; Salvar();     Renderizar(); }
static void OnUndo(void* s)   { (void)s; Desfazer();   Renderizar(); }
static void OnLimpar(void* s) { (void)s; Limpar();     Renderizar(); }
static void OnFlipH(void* s)  { (void)s; Espelhar_H(); Renderizar(); }
static void OnFlipV(void* s)  { (void)s; Espelhar_V(); Renderizar(); }
static void OnInvert(void* s) { (void)s; Inverter();   Renderizar(); }
static void OnTrocar(void* s) { (void)s; Trocar_Cores();Renderizar(); }

static void OnZoom(void* s) {
    (void)s;
    int novo = (zoom >= ZOOM_MAX) ? 1 : zoom + 1;
    Set_Zoom(novo);

    char msg[64], num[16];
    msg[0] = '\0';
    s_cat(msg, sizeof(msg), "Zoom ");
    IntToStr(zoom, num); s_cat(msg, sizeof(msg), num);
    s_cat(msg, sizeof(msg), "x");
    if (IMG_W > View_Cols() || IMG_H > View_Rows())
        s_cat(msg, sizeof(msg), " - setas rolam");
    Set_Status(msg);
    Renderizar();
}

static void OnMenos(void* s) { (void)s; if (espessura > 1) espessura--; Renderizar(); }
static void OnMais(void* s)  { (void)s; if (espessura < 8) espessura++; Renderizar(); }

static void Sel_Tool(int t) {
    tool = t;
    tool_pan = (t == T_MAO);
    Set_Status(TOOL_NAME[t]);
    Renderizar();
}

static void OnT0(void* s){(void)s;Sel_Tool(T_LAPIS);}
static void OnT1(void* s){(void)s;Sel_Tool(T_PINCEL);}
static void OnT2(void* s){(void)s;Sel_Tool(T_BORRACHA);}
static void OnT3(void* s){(void)s;Sel_Tool(T_LINHA);}
static void OnT4(void* s){(void)s;Sel_Tool(T_RET);}
static void OnT5(void* s){(void)s;Sel_Tool(T_RET_FULL);}
static void OnT6(void* s){(void)s;Sel_Tool(T_ELIPSE);}
static void OnT7(void* s){(void)s;Sel_Tool(T_ELIP_FULL);}
static void OnT8(void* s){(void)s;Sel_Tool(T_BALDE);}
static void OnT9(void* s){(void)s;Sel_Tool(T_GOTAS);}
static void OnT10(void* s){(void)s;Sel_Tool(T_MAO);}

/* ============================================================================
   [11] TECLADO
============================================================================ */

static bool Handle_Key(char key) {
    if (key == 0) return false;
    unsigned char k = (unsigned char)key;

    if (k == K_CTRL_ON)  { ctrl_on = true;  return true; }
    if (k == K_CTRL_OFF) { ctrl_on = false; return true; }

    /* [FIX] Ctrl+atalho SO com ctrl_on explicito, para nao engolir letras
       comuns cujo byte caia na faixa 1..26 por coincidencia. */
    if (ctrl_on) {
        unsigned char base = k;
        if (base >= 'a' && base <= 'z') base -= 32;

        if (base >= 'A' && base <= 'Z') {
            switch (base) {
                case 'S': Salvar();   return true;
                case 'O': Abrir();    return true;
                case 'N': Novo();     return true;
                case 'Z': Desfazer(); return true;
                default: break;
            }
        }
        else if (k >= 1 && k <= 26 && k != 8 && k != 9 && k != 10 && k != 13) {
            switch (k) {
                case 19: Salvar();   return true;   /* Ctrl+S */
                case 15: Abrir();    return true;   /* Ctrl+O */
                case 14: Novo();     return true;   /* Ctrl+N */
                case 26: Desfazer(); return true;   /* Ctrl+Z */
                default: break;
            }
        }
        return true;
    }

    if (k >= '1' && k <= '8') { espessura = k - '0'; return true; }

    if (k == 'z' || k == 'Z') { OnZoom(NULL); return true; }
    if (k == 'h' || k == 'H') { Sel_Tool(T_MAO); return true; }

    if (k == K_UP)    { Scroll_View(0, -PAN_STEP); return true; }
    if (k == K_DOWN)  { Scroll_View(0,  PAN_STEP); return true; }
    if (k == K_LEFT)  { Scroll_View(-PAN_STEP, 0); return true; }
    if (k == K_RIGHT) { Scroll_View( PAN_STEP, 0); return true; }

    switch (k) {
        case 'b': case 'B': Sel_Tool(T_LAPIS);    return true;
        case 'p': case 'P': Sel_Tool(T_PINCEL);   return true;
        case 'e': case 'E': Sel_Tool(T_BORRACHA); return true;
        case 'l': case 'L': Sel_Tool(T_LINHA);    return true;
        case 'r': case 'R': Sel_Tool(T_RET);      return true;
        case 'f': case 'F': Sel_Tool(T_BALDE);    return true;
        case 'g': case 'G': Sel_Tool(T_GOTAS);    return true;
        case 'i': case 'I': Sel_Tool(T_ELIPSE);   return true;
        case 't': case 'T': Trocar_Cores();       return true;
        case '+': case '=': if (espessura < 8) espessura++; return true;
        case '-':           if (espessura > 1) espessura--; return true;
        case K_DELETE:      Limpar();             return true;
        case K_ESC:
            if (desenhando && shape_active) {
                for (int i = 0; i < IMG_W * IMG_H; i++) img[i] = shape_backup[i];
                shape_active = false;
                desenhando = false;
                Set_Status("Forma cancelada.");
            }
            return true;
        default: break;
    }
    return false;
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
    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_VISIBLE, 0);
    uint32_t* b0 = (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_0;
    uint32_t* b1 = (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_1;
    if (b0) memset(b0, 0, WIN_W * WIN_H * 4);
    if (b1) memset(b1, 0, WIN_W * WIN_H * 4);
    IPC_WINDOW_LIST[my_app_slot].is_active = 0;
    sys_sleep(50);
}

static TGUIControl* Todos[32];
static int n_todos = 0;

static void Reg(TGUIControl* b) { if (b && n_todos < 32) Todos[n_todos++] = b; }

static void Buttons_Release(void) {
    for (int i = 0; i < n_todos; i++)
        if (Todos[i] && Todos[i]->KernelHandle)
            gui_set_prop((void*)Todos[i]->KernelHandle, PROP_STATE, 0);
}

static void Button_Press(TGUIControl* b) {
    if (b && b->KernelHandle)
        gui_set_prop((void*)b->KernelHandle, PROP_STATE, 2);
}

/* ============================================================================
   [13] LAYOUT
============================================================================ */

static void Criar_Layout(void) {
    GUI_CreateLabel(&MyApp, 10, 42, "Arquivo:");
    EditPath = GUI_CreateEdit(&MyApp, 68, 38, 190, 25, "0:/desenho.bmp", NULL);

    int bx = 266;
    BtnNovo   = GUI_CreateButton(&MyApp, bx, 38, BW("NOVO"),   25, "NOVO",   OnNovo);   bx += BW("NOVO") + 6;
    BtnAbrir  = GUI_CreateButton(&MyApp, bx, 38, BW("ABRIR"),  25, "ABRIR",  OnAbrir);  bx += BW("ABRIR") + 6;
    BtnSalvar = GUI_CreateButton(&MyApp, bx, 38, BW("SALVAR"), 25, "SALVAR", OnSalvar); bx += BW("SALVAR") + 6;
    BtnUndo   = GUI_CreateButton(&MyApp, bx, 38, BW("UNDO"),   25, "UNDO",   OnUndo);   bx += BW("UNDO") + 6;
    BtnLimpar = GUI_CreateButton(&MyApp, bx, 38, BW("LIMPAR"), 25, "LIMPAR", OnLimpar); bx += BW("LIMPAR") + 6;
    BtnZoom   = GUI_CreateButton(&MyApp, bx, 38, BW("ZOOM"),   25, "ZOOM",   OnZoom);

    GUI_CreateLabel(&MyApp, PAINEL_X, FY_TOOL_LBL, "Ferramentas:");

    TEventClick tool_cb[T_COUNT] = {
        OnT0, OnT1, OnT2, OnT3, OnT4, OnT5, OnT6, OnT7, OnT8, OnT9, OnT10
    };

    for (int i = 0; i < T_COUNT; i++) {
        int col = i % 2;
        int lin = i / 2;
        ToolBtn[i] = GUI_CreateButton(&MyApp,
                                      PAINEL_X + col * 84, FY_TOOL_INI + lin * 26,
                                      80, 23, TOOL_LBL[i], tool_cb[i]);
        Reg(ToolBtn[i]);
    }

    GUI_CreateLabel(&MyApp, PAINEL_X, FY_ESP_LBL, "Espessura:");
    BtnMenos = GUI_CreateButton(&MyApp, PAINEL_X,       FY_ESP_BTN, 36, 23, "-", OnMenos);
    BtnMais  = GUI_CreateButton(&MyApp, PAINEL_X + 130, FY_ESP_BTN, 36, 23, "+", OnMais);

    GUI_CreateLabel(&MyApp, PAINEL_X, FY_COR_LBL, "Cores:");

    GUI_CreateLabel(&MyApp, PAINEL_X, FY_IMG_LBL, "Imagem:");
    BtnFlipH  = GUI_CreateButton(&MyApp, PAINEL_X,      FY_IMG_B1, 80, 23, "FLIP H", OnFlipH);
    BtnFlipV  = GUI_CreateButton(&MyApp, PAINEL_X + 86, FY_IMG_B1, 80, 23, "FLIP V", OnFlipV);
    BtnInvert = GUI_CreateButton(&MyApp, PAINEL_X,      FY_IMG_B2, 166, 23, "INVERTER CORES", OnInvert);
    BtnTrocar = GUI_CreateButton(&MyApp, PAINEL_X,      FY_IMG_B3, 166, 23, "TROCAR COR", OnTrocar);

    /* Placeholder visual do canvas. NAO e texto editavel para o roteador. */
    PainelArea = GUI_CreateMemo(&MyApp, AREA_X, AREA_Y, AREA_W, AREA_H);
    if (PainelArea && PainelArea->KernelHandle)
        gui_set_prop((void*)PainelArea->KernelHandle, PROP_COLOR, 0x707070);

    LblTool   = GUI_CreateLabel(&MyApp, AREA_X,       FY_STATUS1, "Lapis esp2 zoom1x");
    LblPos    = GUI_CreateLabel(&MyApp, AREA_X + 320, FY_STATUS1, "-,-  320x240");
    LblStatus = GUI_CreateLabel(&MyApp, AREA_X,       FY_STATUS2, "Pronto.");

    GUI_CreateLabel(&MyApp, AREA_X, FY_HELP1, "B P E L R F G I H(Mao) | 1-8 esp | Z zoom | T troca | Setas rolam");
    GUI_CreateLabel(&MyApp, AREA_X, FY_HELP2, "Ctrl S O N Z | Del limpa | Esc cancela forma");

    Reg(BtnNovo); Reg(BtnAbrir); Reg(BtnSalvar); Reg(BtnUndo);
    Reg(BtnLimpar); Reg(BtnZoom); Reg(BtnMenos); Reg(BtnMais);
    Reg(BtnFlipH); Reg(BtnFlipV); Reg(BtnInvert); Reg(BtnTrocar);
}

/* ============================================================================
   [14] MAIN
============================================================================ */

int main(int argc, char* argv[]) {
    static int mouse_hold_timer = 0;
    static int click_cooldown = 0, click_quiet = CLICK_QUIET, mouse_down = 0;
    static int ultimo_x = 0, ultimo_y = 0;
    bool primeiro_desenho = true;
    bool ultimo_estado_foco = false;

    graphics_init_app(WIN_W, WIN_H);
    wm_init();

    my_app_slot = OS_IPC_RegisterApp(APP_TITLE, WIN_W, WIN_H);
    if (my_app_slot == -1) return -1;

    graphics_set_slot(my_app_slot);
    GUI_InitApplication(&MyApp, my_app_slot, APP_TITLE, WIN_W, WIN_H);

    if (MyApp.MainWindow)
        gui_set_prop(MyApp.MainWindow, PROP_COLOR, 0xC0C0C0);

    Criar_Layout();
    Recalcular_Canvas();
    Preencher(0xFFFFFFFF);

    if (argc >= 2 && argv[1] && argv[1][0]) {
        GUI_Edit_SetText(EditPath, argv[1]);
        Abrir();
    } else {
        Set_Status("Pronto. Desenhe no canvas.");
    }

    Renderizar();

    while (1) {
        if (IPC_WINDOW_LIST[my_app_slot].is_active == 0) {
            Tratar_Fechamento_Software();
            break;
        }

        bool redraw = false;
        if (primeiro_desenho) { primeiro_desenho = false; redraw = true; }

        bool focado = (IPC_CONTROL->active_focus_slot == my_app_slot);
        if (focado != ultimo_estado_foco) {
            ultimo_estado_foco = focado;
            if (MyApp.MainWindow)
                ((TForm*)MyApp.MainWindow)->ActiveFocus = focado;
            redraw = true;
        }

        if (focado) {
            char key = Obter_Tecla_Entrada();
            if (key != 0) {
                bool no_campo = (MyApp.ActiveFocus == EditPath);
                if (no_campo) {
                    unsigned char k = (unsigned char)key;
                    if (k == 13 || k == 10) { Abrir(); MyApp.ActiveFocus = NULL; }
                    else if (k == K_ESC)    { MyApp.ActiveFocus = NULL; }
                    else GUI_ProcessKeyboard(&MyApp, key);
                } else {
                    Handle_Key(key);
                }
                Atualizar_Labels();
                redraw = true;
            }
        }

        /* ================================================================
           MOUSE — tres caminhos:
           1) Canvas: sem cooldown (desenho precisa de todo evento)
           2) EditPath: sem cooldown (arrasto de selecao)  [NOVO v3.2]
           3) Paleta/Botoes: com cooldown
           Release unificado apos CLICK_QUIET frames sem evento.
           ================================================================ */
        if (click_cooldown > 0) click_cooldown--;

        if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
            IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
            click_quiet = 0;

            int rx = IPC_WINDOW_LIST[my_app_slot].local_click_x;
            int ry = IPC_WINDOW_LIST[my_app_slot].local_click_y;
            ultimo_x = rx; ultimo_y = ry;

            int hit_pal = Pal_Hit(rx, ry);

            /* --- 1) CANVAS --- */
            if (focado && No_Canvas(rx, ry)) {
                mouse_down = 1;
                int ix, iy;
                Tela_Para_Img(rx, ry, &ix, &iy);

                if (tool_pan) {
                    if (!panning) {
                        panning = true;
                        pan_ref_x = rx; pan_ref_y = ry;
                        pan_vx0 = view_x; pan_vy0 = view_y;
                    } else {
                        view_x = pan_vx0 - (rx - pan_ref_x) / zoom;
                        view_y = pan_vy0 - (ry - pan_ref_y) / zoom;
                        Clamp_View();
                        Recalcular_Canvas();
                    }
                    MyApp.ActiveFocus = NULL;
                    Atualizar_Labels();
                    redraw = true;
                }
                else if (!desenhando) {
                    Canvas_Down(ix, iy, cor_pri);
                    MyApp.ActiveFocus = NULL;
                    Atualizar_Labels();
                    redraw = true;
                }
                else {
                    Canvas_Move(ix, iy);
                    Revelar_Ponto(ix, iy);
                    Atualizar_Labels();
                    redraw = true;
                }
            }
            /* --- 2) CAMPO DE CAMINHO: sem cooldown [NOVO v3.2] --- */
            else if (focado && Clique_Em_Texto(rx, ry)) {
                mouse_down = 1;
                mouse_hold_timer = 0;
                events_process_mouse(rx, ry, 1, 0);
                if (GUI_ProcessMouseClick(&MyApp, rx, ry)) redraw = true;
                MyApp.ActiveFocus = EditPath;
            }
            /* --- 3) PALETA --- */
            else if (focado && hit_pal >= 0 && click_cooldown == 0) {
                click_cooldown   = CLICK_COOLDOWN;
                mouse_hold_timer = 3;
                mouse_down = 1;
                pal_sel = hit_pal;
                cor_pri = pal[hit_pal];
                Set_Status("Cor primaria selecionada.");
                redraw = true;
            }
            /* --- 4) BOTOES --- */
            else if (focado && click_cooldown == 0) {
                click_cooldown   = CLICK_COOLDOWN;
                mouse_hold_timer = 3;
                mouse_down = 1;

                bool no_painel = (PainelArea &&
                                  rx >= PainelArea->Left && rx < PainelArea->Left + PainelArea->Width &&
                                  ry >= PainelArea->Top  && ry < PainelArea->Top  + PainelArea->Height);

                for (int i = 0; i < n_todos; i++) {
                    TGUIControl* b = Todos[i];
                    if (b && rx >= b->Left && rx < b->Left + b->Width &&
                             ry >= b->Top  && ry < b->Top  + b->Height) {
                        Button_Press(b);
                        break;
                    }
                }

                events_process_mouse(rx, ry, 1, 0);
                if (!no_painel && GUI_ProcessMouseClick(&MyApp, rx, ry)) redraw = true;
            }
        } else {
            if (click_quiet < CLICK_QUIET) click_quiet++;
        }

        if (mouse_hold_timer > 0) {
            mouse_hold_timer--;
            if (mouse_hold_timer == 0) { Buttons_Release(); redraw = true; }
        }

        /* Release real: alguns frames SEM evento nenhum */
        if (click_quiet >= CLICK_QUIET && mouse_down) {
            if (panning) panning = false;
            if (desenhando) {
                int ix = last_x, iy = last_y;
                if (shape_active) { ix = drag_x1; iy = drag_y1; }
                Canvas_Up(ix, iy);
            }
            events_process_mouse(ultimo_x, ultimo_y, 0, 0);
            GUI_MouseRelease(&MyApp);      /* [NOVO v3.2] encerra arrasto do Edit */
            mouse_down = 0;
            Atualizar_Labels();
            redraw = true;
        }

        if (redraw) Flush_Grafico_Janela();
        sys_sleep(focado ? 16 : 32);
    }

    sys_exit();
    return 0;
}
