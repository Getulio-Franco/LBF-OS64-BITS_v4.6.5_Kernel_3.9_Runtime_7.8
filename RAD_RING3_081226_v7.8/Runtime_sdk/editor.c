/* ============================================================================
   EDITOR DE TEXTO v2.3 - LBF-OS64BITS
   Nativo Ring 3 - sem libc

   Correcoes v2.3:
   (1) CLAMP DE LEITURA: sys_fat_read podia retornar n > MAX_DOC, e o laco
       de copia estourava doc[] corrompendo doc_len/cur no .bss. Era a causa
       de "documento cheio" com poucos caracteres e de nao poder editar
       alem do tamanho salvo. Agora n e limitado e todos os indices tem
       guarda explicita.
   (2) SCROLL: top_line agora tem clamp superior (total - VIEW_ROWS) e e
       resetado em todas as operacoes de documento. Barra sempre coerente.
   (3) LAYOUT: status em duas linhas separadas, sem sobreposicao.
   (4) SANIDADE: Doc_Sanear() valida invariantes a cada operacao.

   Recursos: cursor real, insercao no meio, selecao (mouse/shift),
   clipboard, scroll, Ln/Col, [MOD], undo 1 nivel, overlay de desenho.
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
void GUI_Edit_MousePos(TGUIControl* edit, int local_x, bool arrasto);

/* ============================================================================
   [1] CONFIGURACAO
============================================================================ */

#define APP_TITLE   "Editor de Texto v2.3"

#define WIN_W       700
#define WIN_H       560

#define MAX_DOC     16384
#define CLIP_CAP    4096
#define PATH_CAP    128

/* Area de texto */
#define TXT_X       12
#define TXT_Y       76
#define TXT_W       676
#define TXT_H       380
#define SB_W        14
#define PAD_X       4
#define PAD_Y       4

#define CH_W        8
#define CH_H        10

#define VIEW_COLS   ((TXT_W - SB_W - PAD_X * 2) / CH_W)
#define VIEW_ROWS   ((TXT_H - PAD_Y * 2) / CH_H)

/* Cores */
#define COR_JANELA  0xC0C0C0
#define COR_PAPEL   0xFFFFFF
#define COR_TEXTO   0x000000
#define COR_SEL     0x000080
#define COR_SEL_TX  0xFFFFFF
#define COR_CURSOR  0x000000
#define COR_BORDA   0x808080
#define COR_SB_FUN  0xE0E0E0
#define COR_SB_THB  0xA0A0A0

/* Teclas */
#define K_UP        17
#define K_DOWN      18
#define K_LEFT      19
#define K_RIGHT     20
#define K_HOME      21
#define K_END       22
#define K_PGUP      23
#define K_PGDN      24
#define K_DELETE    127
#define K_ESC       27
#define K_SHIFT_ON  28
#define K_SHIFT_OFF 29
#define K_CTRL_ON   30
#define K_CTRL_OFF  31

#define CLICK_COOLDOWN  8
#define CLICK_QUIET     3

int my_app_slot = -1;
TGUIEnvironment MyApp;

/* --- Componentes SDK --- */
static TGUIControl* EditArquivo = NULL;
static TGUIControl* BtnNovo     = NULL;
static TGUIControl* BtnAbrir    = NULL;
static TGUIControl* BtnSalvar   = NULL;
static TGUIControl* BtnCancelar = NULL;
static TGUIControl* BtnRecortar = NULL;
static TGUIControl* BtnCopiar   = NULL;
static TGUIControl* BtnColar    = NULL;
static TGUIControl* BtnTudo     = NULL;
static TGUIControl* LabelLnCol  = NULL;
static TGUIControl* LabelInfo   = NULL;
static TGUIControl* LabelStatus = NULL;
static TGUIControl* PainelTexto = NULL;

/* ============================================================================
   [2] ESTADO
   Ordem importa: doc[] primeiro, com guardas depois, para que um eventual
   estouro nao destrua as variaveis de controle silenciosamente.
============================================================================ */

static char doc[MAX_DOC + 8];      /* folga de seguranca */
static int  doc_len   = 0;
static int  cur       = 0;
static int  anchor    = -1;
static int  top_line  = 0;
static bool modificado= false;
static bool shift_on  = false;
static bool ctrl_on   = false;
static bool editando_caminho = false;
static bool campo_mouse_down = false; 

static char clip[CLIP_CAP + 8];
static int  clip_len = 0;

static char status_msg[80] = "Pronto";
static char caminho_atual[PATH_CAP] = "";

static char undo_buf[MAX_DOC + 8];
static int  undo_len = -1;
static int  undo_cur = 0;

static void Atualizar_Labels(void);
static void Clamp_Scroll(void);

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

/* [NOVO v2.3] Valida invariantes. Se algo saiu da faixa, corrige em vez
   de deixar o editor travar. Chamada apos toda operacao de documento. */
static void Doc_Sanear(void) {
    if (doc_len < 0) doc_len = 0;
    if (doc_len > MAX_DOC) doc_len = MAX_DOC;
    doc[doc_len] = '\0';

    if (cur < 0) cur = 0;
    if (cur > doc_len) cur = doc_len;

    if (anchor < -1) anchor = -1;
    if (anchor > doc_len) anchor = doc_len;

    if (clip_len < 0) clip_len = 0;
    if (clip_len > CLIP_CAP) clip_len = CLIP_CAP;

    Clamp_Scroll();
}

/* ============================================================================
   [4] GEOMETRIA
============================================================================ */

static int Linha_Inicio(int p) {
    if (p < 0) p = 0;
    if (p > doc_len) p = doc_len;
    while (p > 0 && doc[p - 1] != '\n') p--;
    return p;
}

static int Linha_Fim(int p) {
    if (p < 0) p = 0;
    if (p > doc_len) p = doc_len;
    while (p < doc_len && doc[p] != '\n') p++;
    return p;
}

static int Linha_De_Pos(int p) {
    int ln = 0;
    if (p < 0) p = 0;
    if (p > doc_len) p = doc_len;
    for (int i = 0; i < p; i++) if (doc[i] == '\n') ln++;
    return ln;
}

static int Pos_De_Linha(int n) {
    if (n <= 0) return 0;
    int ln = 0;
    for (int i = 0; i < doc_len; i++) {
        if (doc[i] == '\n') {
            ln++;
            if (ln == n) return i + 1;
        }
    }
    return doc_len;
}

static int Total_Linhas(void) {
    int ln = 1;
    for (int i = 0; i < doc_len; i++) if (doc[i] == '\n') ln++;
    return ln;
}

/* [CORRECAO v2.3] Clamp superior do scroll: antes top_line podia ficar
   maior que (total - VIEW_ROWS), deixando a area vazia e a barra errada. */
static void Clamp_Scroll(void) {
    int total = Total_Linhas();
    int max_top = total - VIEW_ROWS;
    if (max_top < 0) max_top = 0;
    if (top_line > max_top) top_line = max_top;
    if (top_line < 0) top_line = 0;
}

static int Pos_Do_Clique(int px, int py) {
    int row = (py - TXT_Y - PAD_Y) / CH_H;
    if (row < 0) row = 0;
    if (row >= VIEW_ROWS) row = VIEW_ROWS - 1;

    int col = (px - TXT_X - PAD_X + CH_W / 2) / CH_W;
    if (col < 0) col = 0;
    if (col > VIEW_COLS) col = VIEW_COLS;

    int base = Pos_De_Linha(top_line + row);
    int fim  = Linha_Fim(base);

    if (base + col > fim) return fim;
    return base + col;
}

/* ============================================================================
   [5] SELECAO
============================================================================ */

static bool Tem_Selecao(void) { return anchor >= 0 && anchor != cur; }
static int Sel_Ini(void) { return (!Tem_Selecao()) ? cur : ((anchor < cur) ? anchor : cur); }
static int Sel_Fim(void) { return (!Tem_Selecao()) ? cur : ((anchor > cur) ? anchor : cur); }
static void Sel_Limpar(void) { anchor = -1; }
static void Sel_Iniciar_Se_Preciso(void) { if (anchor < 0) anchor = cur; }

/* ============================================================================
   [6] EDICAO
============================================================================ */

static void Guardar_Undo(void) {
    if (doc_len < 0 || doc_len > MAX_DOC) return;
    for (int i = 0; i < doc_len; i++) undo_buf[i] = doc[i];
    undo_buf[doc_len] = '\0';
    undo_len = doc_len;
    undo_cur = cur;
}

static void Restaurar_Undo(void) {
    if (undo_len < 0 || undo_len > MAX_DOC) { Set_Status("Nada para desfazer."); return; }
    for (int i = 0; i < undo_len; i++) doc[i] = undo_buf[i];
    doc_len = undo_len;
    doc[doc_len] = '\0';
    cur = undo_cur;
    undo_len = -1;
    Sel_Limpar();
    modificado = true;
    Doc_Sanear();
    Set_Status("Desfeito.");
}

static void Doc_Apagar(int a, int b) {
    if (a < 0) a = 0;
    if (b > doc_len) b = doc_len;
    if (a >= b) return;
    int n = b - a;
    for (int i = a; i + n <= doc_len; i++) doc[i] = doc[i + n];
    doc_len -= n;
    if (doc_len < 0) doc_len = 0;
    doc[doc_len] = '\0';
}

static int Doc_Inserir(int p, const char* s, int n) {
    if (!s || n <= 0) return 0;
    if (p < 0) p = 0;
    if (p > doc_len) p = doc_len;

    int livre = MAX_DOC - doc_len;
    if (livre < 0) livre = 0;
    if (n > livre) n = livre;
    if (n <= 0) return 0;

    for (int i = doc_len - 1; i >= p; i--) doc[i + n] = doc[i];
    for (int i = 0; i < n; i++) doc[p + i] = s[i];
    doc_len += n;
    doc[doc_len] = '\0';
    return n;
}

static void Apagar_Selecao(void) {
    if (!Tem_Selecao()) return;
    int a = Sel_Ini(), b = Sel_Fim();
    Doc_Apagar(a, b);
    cur = a;
    Sel_Limpar();
    modificado = true;
    Doc_Sanear();
}

static void Inserir_Char(char c) {
    if (Tem_Selecao()) Apagar_Selecao();

    if (doc_len >= MAX_DOC) { Set_Status("Limite de 16 KB atingido."); return; }

    char tmp[2] = { c, '\0' };
    if (Doc_Inserir(cur, tmp, 1) == 1) {
        cur++;
        modificado = true;
    }
    Sel_Limpar();
    Doc_Sanear();
}

static void Backspace(void) {
    if (Tem_Selecao()) { Apagar_Selecao(); return; }
    if (cur <= 0) return;
    Doc_Apagar(cur - 1, cur);
    cur--;
    modificado = true;
    Doc_Sanear();
}

static void Delete(void) {
    if (Tem_Selecao()) { Apagar_Selecao(); return; }
    if (cur >= doc_len) return;
    Doc_Apagar(cur, cur + 1);
    modificado = true;
    Doc_Sanear();
}

/* ============================================================================
   [7] CLIPBOARD
============================================================================ */

static void Copiar(void) {
    if (!Tem_Selecao()) { Set_Status("Nada selecionado."); return; }
    int a = Sel_Ini(), b = Sel_Fim();
    int n = b - a;
    if (n > CLIP_CAP) n = CLIP_CAP;
    if (n <= 0) return;

    for (int i = 0; i < n; i++) clip[i] = doc[a + i];
    clip[n] = '\0';
    clip_len = n;

    char msg[64], num[16];
    IntToStr(n, num);
    msg[0] = '\0';
    s_cat(msg, sizeof(msg), num);
    s_cat(msg, sizeof(msg), " bytes copiados.");
    Set_Status(msg);
}

static void Recortar(void) {
    if (!Tem_Selecao()) { Set_Status("Nada selecionado."); return; }
    Copiar();
    Guardar_Undo();
    Apagar_Selecao();
    Set_Status("Recortado.");
}

static void Colar(void) {
    if (clip_len <= 0) { Set_Status("Clipboard vazio."); return; }
    Guardar_Undo();
    if (Tem_Selecao()) Apagar_Selecao();

    int n = Doc_Inserir(cur, clip, clip_len);
    cur += n;
    modificado = true;
    Doc_Sanear();

    char msg[64], num[16];
    IntToStr(n, num);
    msg[0] = '\0';
    s_cat(msg, sizeof(msg), num);
    s_cat(msg, sizeof(msg), " bytes colados.");
    Set_Status(msg);
}

static void Selecionar_Tudo(void) {
    anchor = 0;
    cur = doc_len;
    Set_Status("Tudo selecionado.");
}

/* ============================================================================
   [8] MOVIMENTO
============================================================================ */

static void Mover(int novo, bool estender) {
    if (novo < 0) novo = 0;
    if (novo > doc_len) novo = doc_len;
    if (estender || shift_on) Sel_Iniciar_Se_Preciso();
    else Sel_Limpar();
    cur = novo;
}

static void Esquerda(bool est) {
    if (!est && !shift_on && Tem_Selecao()) { cur = Sel_Ini(); Sel_Limpar(); return; }
    Mover(cur - 1, est);
}
static void Direita(bool est) {
    if (!est && !shift_on && Tem_Selecao()) { cur = Sel_Fim(); Sel_Limpar(); return; }
    Mover(cur + 1, est);
}
static void Cima(bool est) {
    int ini = Linha_Inicio(cur);
    int col = cur - ini;
    if (ini == 0) { Mover(0, est); return; }
    int ini_ant = Linha_Inicio(ini - 1);
    int fim_ant = Linha_Fim(ini_ant);
    int alvo = ini_ant + col;
    if (alvo > fim_ant) alvo = fim_ant;
    Mover(alvo, est);
}
static void Baixo(bool est) {
    int ini = Linha_Inicio(cur);
    int col = cur - ini;
    int fim = Linha_Fim(cur);
    if (fim >= doc_len) { Mover(doc_len, est); return; }
    int ini_prox = fim + 1;
    int fim_prox = Linha_Fim(ini_prox);
    int alvo = ini_prox + col;
    if (alvo > fim_prox) alvo = fim_prox;
    Mover(alvo, est);
}
static void Home(bool est) { Mover(Linha_Inicio(cur), est); }
static void End (bool est) { Mover(Linha_Fim(cur), est); }

static void Pagina(int delta_linhas, bool est) {
    int ln = Linha_De_Pos(cur);
    int ini = Linha_Inicio(cur);
    int col = cur - ini;
    ln += delta_linhas;
    if (ln < 0) ln = 0;
    int base = Pos_De_Linha(ln);
    int fim  = Linha_Fim(base);
    int alvo = base + col;
    if (alvo > fim) alvo = fim;
    Mover(alvo, est);
}

static void Scroll_Para_Cursor(void) {
    int ln = Linha_De_Pos(cur);
    if (ln < top_line) top_line = ln;
    if (ln >= top_line + VIEW_ROWS) top_line = ln - VIEW_ROWS + 1;
    Clamp_Scroll();
}

/* ============================================================================
   [9] ARQUIVO
============================================================================ */

static void Doc_Limpar(void) {
    doc_len = 0;
    doc[0] = '\0';
    cur = 0;
    anchor = -1;
    top_line = 0;
    undo_len = -1;
    Doc_Sanear();
}

static void Entrar_Modo_Edicao(void) {
    editando_caminho = false;
    campo_mouse_down = false; 
    MyApp.ActiveFocus = NULL;
}

static void Novo(void) {
    Guardar_Undo();
    Doc_Limpar();
    modificado = false;
    caminho_atual[0] = '\0';
    GUI_Edit_SetText(EditArquivo, "0:/nota.txt");
    Set_Status("Novo documento.");
    Entrar_Modo_Edicao();
}

static void Carregar(void) {
    char caminho[PATH_CAP];
    s_copy(caminho, sizeof(caminho), edit_text(EditArquivo));
    if (!caminho[0]) { Set_Status("Informe o caminho."); return; }

    file_info_t fi;
    uint32_t tam_real = 0;
    if (sys_fat_stat(caminho, &fi) == 0) tam_real = fi.size;

    static char buf[MAX_DOC + 8];
    int n = sys_fat_read(caminho, (void*)buf, MAX_DOC);

    /* [CORRECAO v2.3 - CRITICA] Clamp rigoroso do retorno.
       Sem isto, n > MAX_DOC fazia o laco abaixo escrever fora de doc[],
       corrompendo doc_len e cur no .bss. Era a causa de "documento cheio"
       com poucos caracteres e de nao conseguir editar alem do tamanho salvo. */
    if (n < 0) n = 0;
    if (n > MAX_DOC) n = MAX_DOC;

    Doc_Limpar();

    /* Copia com normalizacao CRLF e limite explicito no destino */
    int w = 0;
    for (int i = 0; i < n && w < MAX_DOC; i++) {
        char c = buf[i];
        if (c == '\r') continue;
        if (c == '\0') continue;      /* ignora NUL no meio do arquivo */
        doc[w++] = c;
    }
    doc_len = w;
    doc[doc_len] = '\0';

    s_copy(caminho_atual, sizeof(caminho_atual), caminho);
    modificado = false;
    cur = 0;
    anchor = -1;
    top_line = 0;

    Doc_Sanear();

    char msg[80], num[16];
    msg[0] = '\0';
    if (tam_real > (uint32_t)MAX_DOC) {
        IntToStr((int)tam_real, num);
        s_cat(msg, sizeof(msg), "Truncado 16KB de ");
        s_cat(msg, sizeof(msg), num);
        s_cat(msg, sizeof(msg), " B");
    } else if (doc_len == 0) {
        s_cat(msg, sizeof(msg), "Vazio ou nao encontrado.");
    } else {
        IntToStr(doc_len, num);
        s_cat(msg, sizeof(msg), "Carregado ");
        s_cat(msg, sizeof(msg), num);
        s_cat(msg, sizeof(msg), " bytes.");
    }
    Set_Status(msg);
    Entrar_Modo_Edicao();
}

static void Salvar(void) {
    char caminho[PATH_CAP];
    s_copy(caminho, sizeof(caminho), edit_text(EditArquivo));
    if (!caminho[0]) { Set_Status("Informe o caminho."); return; }

    Doc_Sanear();

    int rc = sys_fat_write(caminho, (void*)doc, (uint32_t)doc_len);

    char msg[80], num[16];
    msg[0] = '\0';
    if (rc == 0) {
        IntToStr(doc_len, num);
        s_cat(msg, sizeof(msg), "Salvo ");
        s_cat(msg, sizeof(msg), num);
        s_cat(msg, sizeof(msg), " bytes.");
        modificado = false;
        s_copy(caminho_atual, sizeof(caminho_atual), caminho);
    } else {
        s_cat(msg, sizeof(msg), "ERRO ao gravar.");
    }
    Set_Status(msg);
    Entrar_Modo_Edicao();
}

static void Cancelar_Alteracoes(void) {
    if (!caminho_atual[0]) {
        Guardar_Undo();
        Doc_Limpar();
        modificado = false;
        Set_Status("Documento limpo.");
        Entrar_Modo_Edicao();
        return;
    }
    GUI_Edit_SetText(EditArquivo, caminho_atual);
    Carregar();
    Set_Status("Alteracoes descartadas.");
}

/* ============================================================================
   [10] LABELS
   [CORRECAO v2.3] Duas linhas separadas para nao sobrepor.
============================================================================ */

static void Atualizar_Labels(void) {
    if (doc_len < 0 || doc_len > MAX_DOC) Doc_Sanear();

    int ini = Linha_Inicio(cur);
    int ln  = Linha_De_Pos(cur) + 1;
    int col = cur - ini + 1;

    char buf[64], num[16];

    /* Linha 1 esquerda: posicao */
    buf[0] = '\0';
    s_cat(buf, sizeof(buf), "Ln ");
    IntToStr(ln, num);  s_cat(buf, sizeof(buf), num);
    s_cat(buf, sizeof(buf), " Col ");
    IntToStr(col, num); s_cat(buf, sizeof(buf), num);
    Label_SetText(LabelLnCol, buf);

    /* Linha 1 meio: tamanho e linhas (curto, cabe em 200px) */
    buf[0] = '\0';
    IntToStr(doc_len, num); s_cat(buf, sizeof(buf), num);
    s_cat(buf, sizeof(buf), " B / ");
    IntToStr(Total_Linhas(), num); s_cat(buf, sizeof(buf), num);
    s_cat(buf, sizeof(buf), " ln");
    if (Tem_Selecao()) {
        s_cat(buf, sizeof(buf), " sel ");
        IntToStr(Sel_Fim() - Sel_Ini(), num);
        s_cat(buf, sizeof(buf), num);
    }
    Label_SetText(LabelInfo, buf);

    /* Linha 2: status sozinho, largura total */
    buf[0] = '\0';
    s_cat(buf, sizeof(buf), status_msg);
    if (modificado) s_cat(buf, sizeof(buf), "  [MOD]");
    Label_SetText(LabelStatus, buf);
}

/* ============================================================================
   [11] RENDERIZACAO
============================================================================ */

static void Desenhar_Borda(int x, int y, int w, int h) {
    sys_draw_rect(x,         y,         w, 1, COR_BORDA);
    sys_draw_rect(x,         y + h - 1, w, 1, COR_BORDA);
    sys_draw_rect(x,         y,         1, h, COR_BORDA);
    sys_draw_rect(x + w - 1, y,         1, h, COR_BORDA);
}

static void Desenhar_Texto(void) {
    int area_w = TXT_W - SB_W;

    sys_draw_rect(TXT_X + 1, TXT_Y + 1, area_w - 2, TXT_H - 2, COR_PAPEL);

    int sel_a = Sel_Ini(), sel_b = Sel_Fim();
    bool tem_sel = Tem_Selecao();

    int p = Pos_De_Linha(top_line);

    for (int row = 0; row < VIEW_ROWS; row++) {
        int py = TXT_Y + PAD_Y + row * CH_H;
        int fim = Linha_Fim(p);

        if (tem_sel) {
            int a = (sel_a > p)   ? sel_a : p;
            int b = (sel_b < fim) ? sel_b : fim;
            if (b > a) {
                int cx = TXT_X + PAD_X + (a - p) * CH_W;
                int cw = (b - a) * CH_W;
                if (cw > area_w - PAD_X * 2) cw = area_w - PAD_X * 2;
                sys_draw_rect(cx, py - 1, cw, CH_H, COR_SEL);
            }
            if (sel_a <= fim && sel_b > fim && fim < doc_len) {
                int cx = TXT_X + PAD_X + (fim - p) * CH_W;
                if (cx < TXT_X + area_w - CH_W)
                    sys_draw_rect(cx, py - 1, CH_W, CH_H, COR_SEL);
            }
        }

        int col = 0;
        for (int i = p; i < fim && col < VIEW_COLS; i++, col++) {
            unsigned char c = (unsigned char)doc[i];
            if (c < 32) c = ' ';
            bool dentro = tem_sel && i >= sel_a && i < sel_b;
            sys_draw_char(TXT_X + PAD_X + col * CH_W, py, c,
                          dentro ? COR_SEL_TX : COR_TEXTO, 1);
        }

        if (cur >= p && cur <= fim) {
            int cx = TXT_X + PAD_X + (cur - p) * CH_W;
            if (cx < TXT_X + area_w - 2)
                sys_draw_rect(cx, py - 1, 2, CH_H, COR_CURSOR);
        }

        if (fim >= doc_len) break;
        p = fim + 1;
    }

    /* Barra de rolagem: sempre coerente com top_line clamped */
    int sb_x = TXT_X + area_w;
    sys_draw_rect(sb_x, TXT_Y + 1, SB_W - 1, TXT_H - 2, COR_SB_FUN);

    int total = Total_Linhas();
    if (total > VIEW_ROWS) {
        int track = TXT_H - 4;
        int th = track * VIEW_ROWS / total;
        if (th < 12) th = 12;
        if (th > track) th = track;
        int max_top = total - VIEW_ROWS;
        int ty = (max_top > 0) ? (track - th) * top_line / max_top : 0;
        if (ty < 0) ty = 0;
        if (ty > track - th) ty = track - th;
        sys_draw_rect(sb_x + 2, TXT_Y + 2 + ty, SB_W - 5, th, COR_SB_THB);
    }

    Desenhar_Borda(TXT_X, TXT_Y, TXT_W, TXT_H);
}

static void Flush_Grafico_Janela(void) {
    if (my_app_slot < 0 || !MyApp.MainWindow) return;

    gui_draw_form((TForm*)MyApp.MainWindow);
    gui_render_form((TForm*)MyApp.MainWindow);

    /* Overlay depois do render da SDK */
    Desenhar_Texto();

    OS_IPC_FlipBuffers(my_app_slot, WIN_W, WIN_H);
}

static void Renderizar(void) {
    Doc_Sanear();
    Scroll_Para_Cursor();
    Atualizar_Labels();
    Flush_Grafico_Janela();
}

/* ============================================================================
   [12] TECLADO
============================================================================ */

static bool Handle_Key(char key) {
    if (key == 0) return false;
    unsigned char k = (unsigned char)key;

    if (k == K_SHIFT_ON)  { shift_on = true;  return true; }
    if (k == K_SHIFT_OFF) { shift_on = false; return true; }
    if (k == K_CTRL_ON)   { ctrl_on = true;   return true; }
    if (k == K_CTRL_OFF)  { ctrl_on = false;  return true; }

        /* [FIX v2.4] Atalhos SO com ctrl_on explicito.
       Antes, qualquer byte 1..26 virava atalho, e bytes comuns podiam
       cair em 'a'/'c'/'x'/'v' por coincidencia. Com ctrl_on travado
       (app perdeu o foco entre ON e OFF), toda tecla era engolida. */
    if (ctrl_on) {
        unsigned char base = k;
        if (base >= 'a' && base <= 'z') base -= 32;

        if (base >= 'A' && base <= 'Z') {
            switch (base) {
                case 'A': Selecionar_Tudo(); return true;
                case 'C': Copiar();          return true;
                case 'X': Recortar();        return true;
                case 'V': Colar();           return true;
                case 'S': Salvar();          return true;
                case 'O': Carregar();        return true;
                case 'Z': Restaurar_Undo();  return true;
                default: break;
            }
        }
        /* Driver que manda o codigo 1..26 em vez da letra */
        else if (k >= 1 && k <= 26 && k != 8 && k != 9 && k != 10 && k != 13) {
            switch (k) {
                case 1:  Selecionar_Tudo(); return true;
                case 3:  Copiar();          return true;
                case 24: Recortar();        return true;
                case 22: Colar();           return true;
                case 19: Salvar();          return true;
                case 15: Carregar();        return true;
                case 26: Restaurar_Undo();  return true;
                default: break;
            }
        }
        return true;   /* com Ctrl ligado, consome */
    }

    switch (k) {
        case K_LEFT:  Esquerda(false); return true;
        case K_RIGHT: Direita(false);  return true;
        case K_UP:    Cima(false);     return true;
        case K_DOWN:  Baixo(false);    return true;
        case K_HOME:  Home(false);     return true;
        case K_END:   End(false);      return true;
        case K_PGUP:  Pagina(-VIEW_ROWS, false); return true;
        case K_PGDN:  Pagina(+VIEW_ROWS, false); return true;
        case K_DELETE: Delete();       return true;
        case 8:       Backspace();     return true;
        case K_ESC:   Sel_Limpar();    return true;
        case 13: case 10: Inserir_Char('\n'); return true;
        case 9:
            for (int i = 0; i < 4; i++) Inserir_Char(' ');
            return true;
        default: break;
    }

    /* [FIX v2.4] TODA a faixa alta da codepage, nao so >= 0xA0.
       ç=0x87  Ç=0x80  é=0x82  É=0x90  ê=0x88  Ê=0xCA  è=0x8A
       A maioria fica ABAIXO de 0xA0 e era descartada. A fonte 8x8 tem
       glifos de 0x80 a 0xFF. */
    if ((k >= 32 && k <= 126) || k >= 0x80) {
        Inserir_Char((char)k);
        return true;
    }
    return false;
}

/* ============================================================================
   [13] CALLBACKS
============================================================================ */

static void OnNovo(void* s)     { (void)s; Novo();              Renderizar(); }
static void OnAbrir(void* s)    { (void)s; Carregar();          Renderizar(); }
static void OnSalvar(void* s)   { (void)s; Salvar();            Renderizar(); }
static void OnCancelar(void* s) { (void)s; Cancelar_Alteracoes();Renderizar(); }
static void OnRecortar(void* s) { (void)s; Recortar();          Renderizar(); }
static void OnCopiar(void* s)   { (void)s; Copiar();            Renderizar(); }
static void OnColar(void* s)    { (void)s; Colar();             Renderizar(); }
static void OnTudo(void* s)     { (void)s; Selecionar_Tudo();   Renderizar(); }

/* ============================================================================
   [14] IPC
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

static TGUIControl* Botoes[8];
static int n_botoes = 0;

static void Reg_Botao(TGUIControl* b) {
    if (b && n_botoes < 8) Botoes[n_botoes++] = b;
}

static void Button_Press(TGUIControl* b) {
    if (b && b->KernelHandle)
        gui_set_prop((void*)b->KernelHandle, PROP_STATE, 2);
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
    GUI_CreateLabel(&MyApp, 12, 42, "Arquivo:");
    EditArquivo = GUI_CreateEdit(&MyApp, 72, 38, 250, 25, "0:/nota.txt", NULL);

    BtnNovo     = GUI_CreateButton(&MyApp, 330, 38, 60,  25, "NOVO",     OnNovo);
    BtnAbrir    = GUI_CreateButton(&MyApp, 396, 38, 70,  25, "ABRIR",    OnAbrir);
    BtnSalvar   = GUI_CreateButton(&MyApp, 472, 38, 80,  25, "SALVAR",   OnSalvar);
    BtnCancelar = GUI_CreateButton(&MyApp, 558, 38, 130, 25, "CANCELAR", OnCancelar);

    /* Placeholder: garante fundo branco na area */
    PainelTexto = GUI_CreateMemo(&MyApp, TXT_X, TXT_Y, TXT_W, TXT_H);
    if (PainelTexto && PainelTexto->KernelHandle)
        gui_set_prop((void*)PainelTexto->KernelHandle, PROP_COLOR, 0xFFFFFF);

    /* Botoes de edicao: y = 76 + 380 + 8 = 464 */
    BtnRecortar = GUI_CreateButton(&MyApp, 12,  464, 90, 25, "RECORTAR", OnRecortar);
    BtnCopiar   = GUI_CreateButton(&MyApp, 108, 464, 80, 25, "COPIAR",   OnCopiar);
    BtnColar    = GUI_CreateButton(&MyApp, 194, 464, 70, 25, "COLAR",    OnColar);
    BtnTudo     = GUI_CreateButton(&MyApp, 270, 464, 110, 25, "SEL. TUDO", OnTudo);

    /* [CORRECAO v2.3] Status em DUAS linhas, sem sobreposicao:
       linha 1 (y=498): LnCol em x=12 (120px) | Info em x=150 (200px)
       linha 2 (y=518): Status sozinho, largura total */
    LabelLnCol  = GUI_CreateLabel(&MyApp, 12,  498, "Ln 1 Col 1");
    LabelInfo   = GUI_CreateLabel(&MyApp, 150, 498, "0 B / 1 ln");
    LabelStatus = GUI_CreateLabel(&MyApp, 12,  518, "Pronto");

    Reg_Botao(BtnNovo); Reg_Botao(BtnAbrir); Reg_Botao(BtnSalvar);
    Reg_Botao(BtnCancelar); Reg_Botao(BtnRecortar); Reg_Botao(BtnCopiar);
    Reg_Botao(BtnColar); Reg_Botao(BtnTudo);
}

/* ============================================================================
   [16] MAIN
============================================================================ */

int main(int argc, char* argv[]) {
    static int ultimo_x = 0, ultimo_y = 0, mouse_hold_timer = 0;
    static int click_cooldown = 0, click_quiet = 0, mouse_down = 0;
    static bool arrastando_texto = false;
    bool primeiro_desenho = true;
    bool ultimo_estado_foco = false;

    graphics_init_app(WIN_W, WIN_H);
    wm_init();

    my_app_slot = OS_IPC_RegisterApp(APP_TITLE, WIN_W, WIN_H);
    if (my_app_slot == -1) return -1;

    graphics_set_slot(my_app_slot);
    GUI_InitApplication(&MyApp, my_app_slot, APP_TITLE, WIN_W, WIN_H);

    if (MyApp.MainWindow)
        gui_set_prop(MyApp.MainWindow, PROP_COLOR, COR_JANELA);

    Criar_Layout();

    if (argc >= 2 && argv[1] && argv[1][0]) {
        GUI_Edit_SetText(EditArquivo, argv[1]);
        Carregar();
    } else {
        Doc_Limpar();
        Set_Status("Pronto. Digite ou abra um arquivo.");
        Entrar_Modo_Edicao();
    }

    Atualizar_Labels();
    Flush_Grafico_Janela();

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

        /* --- TECLADO --- */
        if (focado) {
            char key = Obter_Tecla_Entrada();
            if (key != 0) {
                if (editando_caminho) {
                    unsigned char k = (unsigned char)key;
                    if (k == 13 || k == 10) Carregar();
                    else if (k == K_ESC)    Entrar_Modo_Edicao();
                    else                    GUI_ProcessKeyboard(&MyApp, key);
                } else {
                    Handle_Key(key);
                }
                Doc_Sanear();
                Scroll_Para_Cursor();
                Atualizar_Labels();
                redraw = true;
            }
        }

        /* --- MOUSE --- */
        if (click_cooldown > 0) click_cooldown--;

        if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
            IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
            click_quiet = 0;

            int rx = IPC_WINDOW_LIST[my_app_slot].local_click_x;
            int ry = IPC_WINDOW_LIST[my_app_slot].local_click_y;

            bool na_area_texto = (rx >= TXT_X && rx < TXT_X + TXT_W &&
                                  ry >= TXT_Y && ry < TXT_Y + TXT_H);

            bool no_campo = (EditArquivo &&
                             rx >= EditArquivo->Left && rx < EditArquivo->Left + EditArquivo->Width &&
                             ry >= EditArquivo->Top  && ry < EditArquivo->Top  + EditArquivo->Height);

            if (focado && na_area_texto) {
                ultimo_x = rx; ultimo_y = ry;
                mouse_down = 1;

                /* Barra de rolagem: pagina, nao move cursor */
                if (rx >= TXT_X + TXT_W - SB_W) {
                    int rel = ry - TXT_Y;
                    int total = Total_Linhas();
                    if (total > VIEW_ROWS) {
                        int alvo = rel * total / TXT_H - VIEW_ROWS / 2;
                        int max_top = total - VIEW_ROWS;
                        if (alvo < 0) alvo = 0;
                        if (alvo > max_top) alvo = max_top;
                        top_line = alvo;
                    }
                    arrastando_texto = false;
                    Entrar_Modo_Edicao();
                } else {
                    int nova = Pos_Do_Clique(rx, ry);
                    if (!arrastando_texto) {
                        cur = nova;
                        anchor = nova;
                        arrastando_texto = true;
                        Entrar_Modo_Edicao();
                    } else {
                        cur = nova;
                    }
                    Scroll_Para_Cursor();
                }

                Doc_Sanear();
                Atualizar_Labels();
                redraw = true;
            }
            else if (focado && no_campo) {
                /* [FIX] "Primeiro" = botao estava SOLTO. Antes usava
                   !editando_caminho, que continua true depois do release,
                   entao o segundo clique nao era primeiro e nenhum ramo
                   executava (campo_mouse_down ja tinha sido zerado). */
                bool primeiro = !campo_mouse_down;

                editando_caminho = true;
                MyApp.ActiveFocus = EditArquivo;
                g_focused_control = (void*)EditArquivo->KernelHandle;

                ultimo_x = rx; ultimo_y = ry;
                mouse_down = 1;
                campo_mouse_down = true;

                events_process_mouse(rx, ry, 1, 0);

                if (primeiro) {
                    /* Clique novo: posiciona o cursor, sem selecionar */
                    GUI_Edit_MousePos(EditArquivo, rx - EditArquivo->Left, false);
                } else {
                    /* Botao continua segurado: alimenta o arrasto */
                    GUI_ProcessMouseClick(&MyApp, rx, ry);
                }
                redraw = true;
            }
            else if (focado && click_cooldown == 0) {
                click_cooldown   = CLICK_COOLDOWN;
                mouse_hold_timer = 3;
                ultimo_x = rx; ultimo_y = ry;
                arrastando_texto = false;

                bool no_painel = (PainelTexto &&
                                  rx >= PainelTexto->Left && rx < PainelTexto->Left + PainelTexto->Width &&
                                  ry >= PainelTexto->Top  && ry < PainelTexto->Top  + PainelTexto->Height);

                for (int i = 0; i < n_botoes; i++) {
                    TGUIControl* b = Botoes[i];
                    if (b && rx >= b->Left && rx < b->Left + b->Width &&
                             ry >= b->Top  && ry < b->Top  + b->Height) {
                        Button_Press(b);
                        break;
                    }
                }

                events_process_mouse(rx, ry, 1, 0);
                mouse_down = 1;
                if (!no_painel && GUI_ProcessMouseClick(&MyApp, rx, ry)) redraw = true;
            }
        } else {
            if (click_quiet < CLICK_QUIET) click_quiet++;
        }

        if (mouse_hold_timer > 0) {
            mouse_hold_timer--;
            if (mouse_hold_timer == 0) { Buttons_Release(); redraw = true; }
        }

        if (click_quiet >= CLICK_QUIET && mouse_down) {
            events_process_mouse(ultimo_x, ultimo_y, 0, 0);
            GUI_MouseRelease(&MyApp);
            mouse_down = 0;
            campo_mouse_down = false;
            arrastando_texto = false;
            if (anchor == cur) anchor = -1;
            Atualizar_Labels();
            redraw = true;
        }

        if (redraw) Flush_Grafico_Janela();
        sys_sleep(focado ? 16 : 32);
    }

    sys_exit();
    return 0;
}
