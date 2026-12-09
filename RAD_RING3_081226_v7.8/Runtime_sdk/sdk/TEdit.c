/* ============================================================================
   TEdit v2.1 - LBF-OS64BITS

   Cursor real, insercao/delete no meio, selecao (shift+setas ou mouse),
   clipboard compartilhado com o TMemo, Home/End, scroll horizontal.

   Correcoes v2.1 (acentuacao):
   (1) Faixa de imprimiveis: k >= 0x80, nao 0xA0. Na codepage da fonte,
       ç=0x87 e é=0x82 ficam ABAIXO de 0xA0 e eram descartados. So o
       ã=0xE3 passava — dai "so o a funciona".
   (2) Ctrl+letra SO com CtrlDown explicito. Antes, qualquer byte 1..26
       era tratado como atalho, e o (k|0x20) fazia bytes comuns cairem em
       'a'/'c'/'x'/'v', engolindo a tecla quando CtrlDown ficava travado.

   Nota: o scroll horizontal chama-se EditScrollX porque ScrollX ja
   pertence ao StringGrid na struct unificada TGUIControl.
============================================================================ */

#include "libgui.h"

#define EDIT_CH_W    8      /* fonte 8x8, escala 1 */
#define EDIT_PAD     5      /* margem interna esquerda */

/* Codigos estendidos (mesmos do driver / libgui.c) */
#define EK_LEFT     19
#define EK_RIGHT    20
#define EK_HOME     21
#define EK_END      22
#define EK_DELETE   127
#define EK_ESC      27
#define EK_SHIFT_ON  28
#define EK_SHIFT_OFF 29
#define EK_CTRL_ON   30
#define EK_CTRL_OFF  31

/* ============================================================================
   HELPERS
============================================================================ */

static int ed_len(TGUIControl* e) {
    return e ? (int)strlen(e->Text) : 0;
}

static int ed_max(TGUIControl* e) {
    int m = (e->MaxLength > 0 && e->MaxLength < 256) ? e->MaxLength : 255;
    return m - 1;   /* reserva o NUL */
}

static void ed_clamp(TGUIControl* e) {
    int n = ed_len(e);
    if (e->CursorPos < 0) e->CursorPos = 0;
    if (e->CursorPos > n) e->CursorPos = n;
    if (e->SelStart < -1) e->SelStart = -1;
    if (e->SelStart > n)  e->SelStart = n;
    if (e->EditScrollX < 0) e->EditScrollX = 0;
    if (e->EditScrollX > n) e->EditScrollX = n;
}

/* Sincroniza o espelho do kernel e avisa o app */
static void ed_sync(TGUIControl* e) {
    if (!e || !e->KernelHandle) return;

    ed_clamp(e);

    TEdit* k = (TEdit*)e->KernelHandle;
    k->Text      = e->Text;      /* ponteiro: o draw le direto do nosso buffer */
    k->CursorPos = e->CursorPos;
    k->SelStart  = e->SelStart;
    k->ScrollX   = e->EditScrollX;
    k->MaxLength = e->MaxLength;

    gui_set_prop((void*)e->KernelHandle, PROP_CAPTION, (uintptr_t)e->Text);

    if (e->OnChange) e->OnChange(e);
}

static int ed_visiveis(TGUIControl* e) {
    int util = e->Width - EDIT_PAD * 2 - 2;
    int n = util / EDIT_CH_W;
    return (n < 1) ? 1 : n;
}

static void ed_revelar(TGUIControl* e) {
    int vis = ed_visiveis(e);
    if (e->CursorPos < e->EditScrollX) e->EditScrollX = e->CursorPos;
    if (e->CursorPos >= e->EditScrollX + vis) e->EditScrollX = e->CursorPos - vis + 1;
    if (e->EditScrollX < 0) e->EditScrollX = 0;
}

/* ============================================================================
   SELECAO
============================================================================ */

bool GUI_Edit_HasSelection(TGUIControl* e) {
    return e && e->SelStart >= 0 && e->SelStart != e->CursorPos;
}

static int sel_ini(TGUIControl* e) {
    if (!GUI_Edit_HasSelection(e)) return e->CursorPos;
    return (e->SelStart < e->CursorPos) ? e->SelStart : e->CursorPos;
}

static int sel_fim(TGUIControl* e) {
    if (!GUI_Edit_HasSelection(e)) return e->CursorPos;
    return (e->SelStart > e->CursorPos) ? e->SelStart : e->CursorPos;
}

static void sel_limpar(TGUIControl* e) { e->SelStart = -1; }

static void sel_ancorar(TGUIControl* e) {
    if (e->SelStart < 0) e->SelStart = e->CursorPos;
}

void GUI_Edit_SetSelection(TGUIControl* e, int start, int end) {
    if (!e) return;
    int n = ed_len(e);
    if (start < 0) start = 0;
    if (end > n) end = n;
    if (start > end) { int t = start; start = end; end = t; }
    e->SelStart = start;
    e->CursorPos = end;
    ed_revelar(e);
    ed_sync(e);
}

void GUI_Edit_SelectAll(TGUIControl* e) {
    if (!e) return;
    e->SelStart = 0;
    e->CursorPos = ed_len(e);
    e->EditScrollX = 0;
    ed_sync(e);
}

char* GUI_Edit_GetSelText(TGUIControl* e) {
    static char buf[256];
    buf[0] = '\0';
    if (!GUI_Edit_HasSelection(e)) return buf;

    int a = sel_ini(e), b = sel_fim(e);
    int n = b - a;
    if (n > 255) n = 255;
    for (int i = 0; i < n; i++) buf[i] = e->Text[a + i];
    buf[n] = '\0';
    return buf;
}

/* ============================================================================
   EDICAO NO BUFFER
============================================================================ */

static void ed_apagar(TGUIControl* e, int a, int b) {
    int n = ed_len(e);
    if (a < 0) a = 0;
    if (b > n) b = n;
    if (a >= b) return;
    int q = b - a;
    for (int i = a; i + q <= n; i++) e->Text[i] = e->Text[i + q];
    e->Text[n - q] = '\0';
}

static int ed_inserir(TGUIControl* e, int p, const char* s, int q) {
    int n = ed_len(e);
    if (p < 0) p = 0;
    if (p > n) p = n;

    int livre = ed_max(e) - n;
    if (livre < 0) livre = 0;
    if (q > livre) q = livre;
    if (q <= 0) return 0;

    for (int i = n - 1; i >= p; i--) e->Text[i + q] = e->Text[i];
    for (int i = 0; i < q; i++) e->Text[p + i] = s[i];
    e->Text[n + q] = '\0';
    return q;
}

static void ed_apagar_sel(TGUIControl* e) {
    if (!GUI_Edit_HasSelection(e)) return;
    int a = sel_ini(e), b = sel_fim(e);
    ed_apagar(e, a, b);
    e->CursorPos = a;
    sel_limpar(e);
}

/* ============================================================================
   CLIPBOARD (compartilhado com o TMemo via TClipboard.o)
============================================================================ */

void GUI_Edit_Copy(TGUIControl* e) {
    if (!GUI_Edit_HasSelection(e)) return;
    int a = sel_ini(e), b = sel_fim(e);
    GUI_Clip_Set(e->Text + a, b - a);
}

void GUI_Edit_Cut(TGUIControl* e) {
    if (!GUI_Edit_HasSelection(e)) return;
    GUI_Edit_Copy(e);
    ed_apagar_sel(e);
    ed_revelar(e);
    ed_sync(e);
}

void GUI_Edit_Paste(TGUIControl* e) {
    if (!e || GUI_Clip_Vazio()) return;
    if (GUI_Edit_HasSelection(e)) ed_apagar_sel(e);
    int q = ed_inserir(e, e->CursorPos, GUI_Clip_Get(), GUI_Clip_Len());
    e->CursorPos += q;
    sel_limpar(e);
    ed_revelar(e);
    ed_sync(e);
}

void GUI_Edit_Delete(TGUIControl* e) {
    if (!e) return;
    if (GUI_Edit_HasSelection(e)) { ed_apagar_sel(e); }
    else if (e->CursorPos < ed_len(e)) { ed_apagar(e, e->CursorPos, e->CursorPos + 1); }
    ed_revelar(e);
    ed_sync(e);
}

void GUI_Edit_Clear(TGUIControl* e) {
    if (!e) return;
    e->Text[0] = '\0';
    e->CursorPos = 0;
    e->SelStart = -1;
    e->EditScrollX = 0;
    ed_sync(e);
}

/* ============================================================================
   MOVIMENTO
============================================================================ */

static void ed_mover(TGUIControl* e, int novo, bool estender) {
    int n = ed_len(e);
    if (novo < 0) novo = 0;
    if (novo > n) novo = n;

    if (estender || e->ShiftDown) sel_ancorar(e);
    else sel_limpar(e);

    e->CursorPos = novo;
    ed_revelar(e);
    ed_sync(e);
}

void GUI_Edit_SetCursor(TGUIControl* e, int pos) {
    if (!e) return;
    sel_limpar(e);
    ed_mover(e, pos, false);
}

int GUI_Edit_GetCursor(TGUIControl* e) {
    return e ? e->CursorPos : 0;
}

/* ============================================================================
   MOTOR CENTRAL DE TECLADO
============================================================================ */

bool GUI_Edit_HandleKey(TGUIControl* e, char key) {
    if (!e || key == 0) return false;
    unsigned char k = (unsigned char)key;

    /* Modificadores */
    if (k == EK_SHIFT_ON)  { e->ShiftDown = true;  return true; }
    if (k == EK_SHIFT_OFF) { e->ShiftDown = false; return true; }
    if (k == EK_CTRL_ON)   { e->CtrlDown = true;   return true; }
    if (k == EK_CTRL_OFF)  { e->CtrlDown = false;  return true; }

    /* [FIX v2.1] Ctrl+letra SO com CtrlDown explicito.
       Antes, qualquer byte 1..26 virava atalho e o (k|0x20) fazia bytes
       comuns cairem em 'a'/'c'/'x'/'v'. Com CtrlDown travado (app perdeu
       o foco entre ON e OFF), toda tecla era engolida. */
    if (e->CtrlDown) {
        unsigned char base = k;
        if (base >= 'a' && base <= 'z') base -= 32;

        if (base >= 'A' && base <= 'Z') {
            switch (base) {
                case 'A': GUI_Edit_SelectAll(e); return true;
                case 'C': GUI_Edit_Copy(e);      return true;
                case 'X': GUI_Edit_Cut(e);       return true;
                case 'V': GUI_Edit_Paste(e);     return true;
                default: break;
            }
        }
        /* Driver que manda o codigo 1..26 em vez da letra */
        else if (k >= 1 && k <= 26 && k != 8 && k != 9 && k != 10 && k != 13) {
            switch (k) {
                case 1:  GUI_Edit_SelectAll(e); return true;
                case 3:  GUI_Edit_Copy(e);      return true;
                case 24: GUI_Edit_Cut(e);       return true;
                case 22: GUI_Edit_Paste(e);     return true;
                default: break;
            }
        }
        return true;   /* com Ctrl ligado, consome */
    }

    int n = ed_len(e);

    switch (k) {
        case EK_LEFT:
            if (!e->ShiftDown && GUI_Edit_HasSelection(e)) {
                int a = sel_ini(e); sel_limpar(e); ed_mover(e, a, false);
            } else ed_mover(e, e->CursorPos - 1, false);
            return true;

        case EK_RIGHT:
            if (!e->ShiftDown && GUI_Edit_HasSelection(e)) {
                int b = sel_fim(e); sel_limpar(e); ed_mover(e, b, false);
            } else ed_mover(e, e->CursorPos + 1, false);
            return true;

        case EK_HOME: ed_mover(e, 0, false); return true;
        case EK_END:  ed_mover(e, n, false); return true;

        case EK_DELETE: GUI_Edit_Delete(e); return true;

        case 8:   /* backspace: '\b' e o mesmo valor 8 */
            if (GUI_Edit_HasSelection(e)) ed_apagar_sel(e);
            else if (e->CursorPos > 0) {
                ed_apagar(e, e->CursorPos - 1, e->CursorPos);
                e->CursorPos--;
            }
            ed_revelar(e);
            ed_sync(e);
            return true;

        case EK_ESC:
            sel_limpar(e);
            ed_sync(e);
            return true;

        default: break;
    }

    /* [FIX v2.1] Imprimiveis: ASCII + TODA a faixa alta da codepage.
       Era k >= 0xA0, que descartava ç=0x87, é=0x82, â=0x83, à=0x85...
       A fonte 8x8 tem glifos de 0x80 a 0xFF. */
    if ((k >= 32 && k <= 126) || k >= 0x80) {
        if (GUI_Edit_HasSelection(e)) ed_apagar_sel(e);
        char tmp[2] = { (char)k, '\0' };
        if (ed_inserir(e, e->CursorPos, tmp, 1) == 1) e->CursorPos++;
        sel_limpar(e);
        ed_revelar(e);
        ed_sync(e);
        return true;
    }

    return false;
}

/* Wrapper antigo */
void GUI_Edit_AddChar(TGUIControl* edit, char key) {
    GUI_Edit_HandleKey(edit, key);
}

/* ============================================================================
   CLIQUE
   [FIX] O criterio de arrasto agora e a flag MouseArrastando, nao "ja tinha
   o foco". Antes, o 2o clique num Edit focado era tratado como arrasto e
   estendia a selecao em vez de mover o cursor.
============================================================================ */
void GUI_Edit_MousePos(TGUIControl* e, int local_x, bool arrasto) {
    if (!e) return;

    int col = (local_x - EDIT_PAD + EDIT_CH_W / 2) / EDIT_CH_W;
    if (col < 0) col = 0;

    int alvo = e->EditScrollX + col;
    int n = ed_len(e);
    if (alvo > n) alvo = n;

    if (arrasto && e->MouseArrastando) {
        /* Continuação do MESMO pressionamento: estende a selecao */
        sel_ancorar(e);
        e->CursorPos = alvo;
    } else {
        /* Pressionamento NOVO: move o cursor e ancora para um possivel arrasto */
        sel_limpar(e);
        e->CursorPos = alvo;
        e->SelStart = alvo;
        e->MouseArrastando = true;
    }
    ed_revelar(e);
    ed_sync(e);
}

/* [NOVO] Chamada pelo motor quando o botao do mouse solta */
void GUI_Edit_MouseRelease(TGUIControl* e) {
    if (!e) return;
    e->MouseArrastando = false;
    /* Clique simples sem arrasto nao deixa selecao vazia marcada */
    if (e->SelStart == e->CursorPos) e->SelStart = -1;
    ed_sync(e);
}

/* ============================================================================
   CRIACAO E METODOS BASICOS
============================================================================ */

TGUIControl* GUI_CreateEdit(TGUIEnvironment* app, int x, int y, int w, int h,
                            const char* initialText, TEventChange onChange) {
    if (!app) return NULL;

    TGUIControl* edit = (TGUIControl*)malloc(sizeof(TGUIControl));
    if (!edit) return NULL;
    memset(edit, 0, sizeof(TGUIControl));

    edit->Type = TYPE_EDIT;
    edit->Left = x;
    edit->Top = y;
    edit->Width = w;
    edit->Height = h;
    edit->MaxLength = 255;
    edit->OnChange = onChange;

    edit->SelStart = -1;
    edit->EditScrollX = 0;
    edit->ShiftDown = false;
    edit->CtrlDown = false;
    edit->MouseArrastando = false;

    if (initialText) {
        strncpy(edit->Text, initialText, sizeof(edit->Text) - 1);
        edit->Text[sizeof(edit->Text) - 1] = '\0';
        edit->CursorPos = (int)strlen(edit->Text);
    } else {
        edit->Text[0] = '\0';
        edit->CursorPos = 0;
    }

    GUI_RegisterControl(app, edit, "Edit");

    edit->KernelHandle = (uint64_t)gui_create_edit((TWinControl*)app->MainWindow, edit->Name);
    if (edit->KernelHandle == 0) { free(edit); return NULL; }

    gui_set_prop((void*)edit->KernelHandle, PROP_LEFT,   (uint64_t)edit->Left);
    gui_set_prop((void*)edit->KernelHandle, PROP_TOP,    (uint64_t)edit->Top);
    gui_set_prop((void*)edit->KernelHandle, PROP_WIDTH,  (uint64_t)edit->Width);
    gui_set_prop((void*)edit->KernelHandle, PROP_HEIGHT, (uint64_t)edit->Height);
    gui_set_prop((void*)edit->KernelHandle, PROP_COLOR,  0xFFFFFF);

    ed_sync(edit);
    return edit;
}

char* GUI_Edit_GetText(TGUIControl* edit) {
    if (!edit) return "";
    return edit->Text;
}

void GUI_Edit_SetText(TGUIControl* edit, const char* text) {
    if (!edit) return;
    if (text) {
        strncpy(edit->Text, text, sizeof(edit->Text) - 1);
        edit->Text[sizeof(edit->Text) - 1] = '\0';
        edit->CursorPos = (int)strlen(edit->Text);
    } else {
        edit->Text[0] = '\0';
        edit->CursorPos = 0;
    }
    edit->SelStart = -1;
    edit->EditScrollX = 0;
    ed_revelar(edit);
    ed_sync(edit);
}

void GUI_Edit_SetFocus(TGUIControl* edit) {
    if (!edit || !edit->KernelHandle) return;
    gui_set_prop((void*)edit->KernelHandle, PROP_SET_FOCUS, 1);
}
