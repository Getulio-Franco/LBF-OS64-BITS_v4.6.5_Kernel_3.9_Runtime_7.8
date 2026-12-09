/* ============================================================================
   TMemo v2.1 - LBF-OS64BITS

   Cursor real, insercao/delete no meio, selecao, clipboard compartilhado
   com o TEdit, navegacao por linhas visuais (o draw faz word-wrap).

   Correcoes v2.1:
   (1) Faixa de imprimiveis: k >= 0x80, nao 0xA0. Na codepage da fonte,
       ç=0x87 e é=0x82 ficam ABAIXO de 0xA0 e eram descartados. So o
       ã=0xE3 passava — dai "so o a funciona".
   (2) Ctrl+letra SO com CtrlDown explicito. Antes, qualquer byte 1..26
       virava atalho e o (k|0x20) fazia bytes comuns cairem em
       'a'/'c'/'x'/'v', engolindo a tecla com CtrlDown travado.
   (3) AddStr: o teste de "cursor estava no fim" usava o tamanho da string
       original, mas o buffer crescia menos por causa dos \r removidos.
       Agora guarda o comprimento ANTES do laco.
============================================================================ */

#include "libgui.h"

#define MM_CH_W      8
#define MM_CH_H      16
#define MM_PAD_X     5
#define MM_PAD_Y     5
#define MM_SB_W      16

#define MK_UP        17
#define MK_DOWN      18
#define MK_LEFT      19
#define MK_RIGHT     20
#define MK_HOME      21
#define MK_END       22
#define MK_PGUP      23
#define MK_PGDN      24
#define MK_DELETE    127
#define MK_ESC       27
#define MK_SHIFT_ON  28
#define MK_SHIFT_OFF 29
#define MK_CTRL_ON   30
#define MK_CTRL_OFF  31

/* ============================================================================
   HELPERS DE BUFFER
============================================================================ */

static int mm_len(TGUIControl* m) { return m ? m->TextLength : 0; }

static bool mm_garantir(TGUIControl* m, int precisa) {
    if (precisa < m->AllocatedSize) return true;
    int novo = m->AllocatedSize ? m->AllocatedSize : 2048;
    while (novo <= precisa) novo *= 2;
    char* nb = (char*)realloc(m->Buffer, novo);
    if (!nb) return false;
    m->Buffer = nb;
    m->AllocatedSize = novo;
    return true;
}

static void mm_clamp(TGUIControl* m) {
    int n = mm_len(m);
    if (m->CursorPos < 0) m->CursorPos = 0;
    if (m->CursorPos > n) m->CursorPos = n;
    if (m->SelStart < -1) m->SelStart = -1;
    if (m->SelStart > n)  m->SelStart = n;
    if (m->ScrollY < 0)   m->ScrollY = 0;
}

static void mm_sync(TGUIControl* m) {
    if (!m || !m->KernelHandle) return;
    mm_clamp(m);

    TMemo* k = (TMemo*)m->KernelHandle;
    k->TextPointer = m->Buffer;
    k->CursorPos   = m->CursorPos;
    k->SelStart    = m->SelStart;
    k->ScrollY     = m->ScrollY;

    gui_set_prop((void*)m->KernelHandle, PROP_CAPTION, (uintptr_t)m->Buffer);
    gui_set_prop((void*)m->KernelHandle, PROP_SCROLL_Y, (uint64_t)m->ScrollY);

    if (m->OnChange) m->OnChange(m);
}

/* ============================================================================
   GEOMETRIA VISUAL (espelha o gui_draw_memo do kernel)
============================================================================ */

static int mm_cols(TGUIControl* m) {
    int c = (m->Width - MM_SB_W - 15) / MM_CH_W;
    return (c < 1) ? 1 : c;
}

static int mm_rows(TGUIControl* m) {
    int r = (m->Height - 10) / MM_CH_H;
    return (r < 1) ? 1 : r;
}

static int mm_linha_inicio(TGUIControl* m, int p) {
    int cols = mm_cols(m);
    int n = mm_len(m);
    if (p < 0) p = 0;
    if (p > n) p = n;

    int ini = 0, col = 0;
    for (int i = 0; i < p; i++) {
        if (m->Buffer[i] == '\n') { ini = i + 1; col = 0; }
        else {
            col++;
            if (col >= cols) { ini = i + 1; col = 0; }
        }
    }
    return ini;
}

static int mm_linha_fim(TGUIControl* m, int ini) {
    int cols = mm_cols(m);
    int n = mm_len(m);
    int i = ini, col = 0;
    while (i < n && m->Buffer[i] != '\n' && col < cols) { i++; col++; }
    return i;
}

static int mm_linha_num(TGUIControl* m, int p) {
    int cols = mm_cols(m);
    int n = mm_len(m);
    if (p > n) p = n;
    int ln = 0, col = 0;
    for (int i = 0; i < p; i++) {
        if (m->Buffer[i] == '\n') { ln++; col = 0; }
        else { col++; if (col >= cols) { ln++; col = 0; } }
    }
    return ln;
}

static int mm_total_linhas(TGUIControl* m) {
    int n = mm_len(m);
    if (n == 0) return 1;
    int ln = mm_linha_num(m, n);
    int ini = mm_linha_inicio(m, n);
    if (n > ini || m->Buffer[n-1] == '\n') ln++;
    return (ln < 1) ? 1 : ln;
}

static int mm_pos_linha(TGUIControl* m, int alvo) {
    if (alvo <= 0) return 0;
    int cols = mm_cols(m);
    int n = mm_len(m);
    int ln = 0, col = 0;
    for (int i = 0; i < n; i++) {
        if (m->Buffer[i] == '\n') { ln++; col = 0; }
        else { col++; if (col >= cols) { ln++; col = 0; } }
        if (ln == alvo) return i + 1;
    }
    return n;
}

static void mm_scroll_clamp(TGUIControl* m) {
    int total = mm_total_linhas(m);
    int rows = mm_rows(m);
    int max = total - rows;
    if (max < 0) max = 0;
    if (m->ScrollY > max) m->ScrollY = max;
    if (m->ScrollY < 0) m->ScrollY = 0;
}

static void mm_revelar(TGUIControl* m) {
    int ln = mm_linha_num(m, m->CursorPos);
    int rows = mm_rows(m);
    if (ln < m->ScrollY) m->ScrollY = ln;
    if (ln >= m->ScrollY + rows) m->ScrollY = ln - rows + 1;
    mm_scroll_clamp(m);
}

/* ============================================================================
   SELECAO
============================================================================ */

bool GUI_Memo_HasSelection(TGUIControl* m) {
    return m && m->SelStart >= 0 && m->SelStart != m->CursorPos;
}

static int msel_ini(TGUIControl* m) {
    if (!GUI_Memo_HasSelection(m)) return m->CursorPos;
    return (m->SelStart < m->CursorPos) ? m->SelStart : m->CursorPos;
}

static int msel_fim(TGUIControl* m) {
    if (!GUI_Memo_HasSelection(m)) return m->CursorPos;
    return (m->SelStart > m->CursorPos) ? m->SelStart : m->CursorPos;
}

static void msel_limpar(TGUIControl* m) { m->SelStart = -1; }
static void msel_ancorar(TGUIControl* m) { if (m->SelStart < 0) m->SelStart = m->CursorPos; }

void GUI_Memo_SelectAll(TGUIControl* m) {
    if (!m) return;
    m->SelStart = 0;
    m->CursorPos = mm_len(m);
    m->ScrollY = 0;
    mm_sync(m);
}

/* ============================================================================
   EDICAO
============================================================================ */

static void mm_apagar(TGUIControl* m, int a, int b) {
    int n = mm_len(m);
    if (a < 0) a = 0;
    if (b > n) b = n;
    if (a >= b) return;
    int q = b - a;
    for (int i = a; i + q <= n; i++) m->Buffer[i] = m->Buffer[i + q];
    m->TextLength = n - q;
    m->Buffer[m->TextLength] = '\0';
}

static int mm_inserir(TGUIControl* m, int p, const char* s, int q) {
    int n = mm_len(m);
    if (p < 0) p = 0;
    if (p > n) p = n;
    if (q <= 0) return 0;
    if (!mm_garantir(m, n + q + 1)) return 0;

    for (int i = n - 1; i >= p; i--) m->Buffer[i + q] = m->Buffer[i];
    for (int i = 0; i < q; i++) m->Buffer[p + i] = s[i];
    m->TextLength = n + q;
    m->Buffer[m->TextLength] = '\0';
    return q;
}

static void mm_apagar_sel(TGUIControl* m) {
    if (!GUI_Memo_HasSelection(m)) return;
    int a = msel_ini(m), b = msel_fim(m);
    mm_apagar(m, a, b);
    m->CursorPos = a;
    msel_limpar(m);
}

void GUI_Memo_Copy(TGUIControl* m) {
    if (!GUI_Memo_HasSelection(m)) return;
    int a = msel_ini(m), b = msel_fim(m);
    GUI_Clip_Set(m->Buffer + a, b - a);
}

void GUI_Memo_Cut(TGUIControl* m) {
    if (!GUI_Memo_HasSelection(m)) return;
    GUI_Memo_Copy(m);
    mm_apagar_sel(m);
    mm_revelar(m);
    mm_sync(m);
}

void GUI_Memo_Paste(TGUIControl* m) {
    if (!m || GUI_Clip_Vazio()) return;
    if (GUI_Memo_HasSelection(m)) mm_apagar_sel(m);
    int q = mm_inserir(m, m->CursorPos, GUI_Clip_Get(), GUI_Clip_Len());
    m->CursorPos += q;
    msel_limpar(m);
    mm_revelar(m);
    mm_sync(m);
}

void GUI_Memo_Delete(TGUIControl* m) {
    if (!m) return;
    if (GUI_Memo_HasSelection(m)) mm_apagar_sel(m);
    else if (m->CursorPos < mm_len(m)) mm_apagar(m, m->CursorPos, m->CursorPos + 1);
    mm_revelar(m);
    mm_sync(m);
}

/* ============================================================================
   MOVIMENTO
============================================================================ */

static void mm_mover(TGUIControl* m, int novo, bool estender) {
    int n = mm_len(m);
    if (novo < 0) novo = 0;
    if (novo > n) novo = n;
    if (estender || m->ShiftDown) msel_ancorar(m);
    else msel_limpar(m);
    m->CursorPos = novo;
    mm_revelar(m);
    mm_sync(m);
}

void GUI_Memo_SetCursor(TGUIControl* m, int pos) {
    if (!m) return;
    msel_limpar(m);
    mm_mover(m, pos, false);
}

int GUI_Memo_GetCursor(TGUIControl* m) { return m ? m->CursorPos : 0; }

static void mm_cima(TGUIControl* m) {
    int ini = mm_linha_inicio(m, m->CursorPos);
    int col = m->CursorPos - ini;
    if (ini == 0) { mm_mover(m, 0, false); return; }

    int ini_ant = mm_linha_inicio(m, ini - 1);
    int fim_ant = mm_linha_fim(m, ini_ant);
    int alvo = ini_ant + col;
    if (alvo > fim_ant) alvo = fim_ant;
    mm_mover(m, alvo, false);
}

static void mm_baixo(TGUIControl* m) {
    int ini = mm_linha_inicio(m, m->CursorPos);
    int col = m->CursorPos - ini;
    int fim = mm_linha_fim(m, ini);
    int n = mm_len(m);

    if (fim >= n) { mm_mover(m, n, false); return; }

    int ini_prox = (m->Buffer[fim] == '\n') ? fim + 1 : fim;
    int fim_prox = mm_linha_fim(m, ini_prox);
    int alvo = ini_prox + col;
    if (alvo > fim_prox) alvo = fim_prox;
    mm_mover(m, alvo, false);
}

static void mm_home(TGUIControl* m) { mm_mover(m, mm_linha_inicio(m, m->CursorPos), false); }
static void mm_end (TGUIControl* m) { mm_mover(m, mm_linha_fim(m, mm_linha_inicio(m, m->CursorPos)), false); }

static void mm_pagina(TGUIControl* m, int delta) {
    int ln = mm_linha_num(m, m->CursorPos);
    int ini = mm_linha_inicio(m, m->CursorPos);
    int col = m->CursorPos - ini;
    ln += delta;
    if (ln < 0) ln = 0;
    int base = mm_pos_linha(m, ln);
    int fim = mm_linha_fim(m, base);
    int alvo = base + col;
    if (alvo > fim) alvo = fim;
    mm_mover(m, alvo, false);
}

/* ============================================================================
   MOTOR DE TECLADO
============================================================================ */

bool GUI_Memo_HandleKey(TGUIControl* m, char key) {
    if (!m || !m->Buffer || key == 0) return false;
    unsigned char k = (unsigned char)key;

    if (k == MK_SHIFT_ON)  { m->ShiftDown = true;  return true; }
    if (k == MK_SHIFT_OFF) { m->ShiftDown = false; return true; }
    if (k == MK_CTRL_ON)   { m->CtrlDown = true;   return true; }
    if (k == MK_CTRL_OFF)  { m->CtrlDown = false;  return true; }

    /* [FIX v2.1] Ctrl+letra SO com CtrlDown explicito.
       Antes, qualquer byte 1..26 virava atalho e o (k|0x20) fazia bytes
       comuns cairem em 'a'/'c'/'x'/'v'. Com CtrlDown travado (app perdeu
       o foco entre ON e OFF), toda tecla era engolida. */
    if (m->CtrlDown) {
        unsigned char base = k;
        if (base >= 'a' && base <= 'z') base -= 32;

        if (base >= 'A' && base <= 'Z') {
            switch (base) {
                case 'A': GUI_Memo_SelectAll(m); return true;
                case 'C': GUI_Memo_Copy(m);      return true;
                case 'X': GUI_Memo_Cut(m);       return true;
                case 'V': GUI_Memo_Paste(m);     return true;
                default: break;
            }
        }
        /* Driver que manda o codigo 1..26 em vez da letra */
        else if (k >= 1 && k <= 26 && k != 8 && k != 9 && k != 10 && k != 13) {
            switch (k) {
                case 1:  GUI_Memo_SelectAll(m); return true;
                case 3:  GUI_Memo_Copy(m);      return true;
                case 24: GUI_Memo_Cut(m);       return true;
                case 22: GUI_Memo_Paste(m);     return true;
                default: break;
            }
        }
        return true;   /* com Ctrl ligado, consome */
    }

    switch (k) {
        case MK_LEFT:
            if (!m->ShiftDown && GUI_Memo_HasSelection(m)) {
                int a = msel_ini(m); msel_limpar(m); mm_mover(m, a, false);
            } else mm_mover(m, m->CursorPos - 1, false);
            return true;

        case MK_RIGHT:
            if (!m->ShiftDown && GUI_Memo_HasSelection(m)) {
                int b = msel_fim(m); msel_limpar(m); mm_mover(m, b, false);
            } else mm_mover(m, m->CursorPos + 1, false);
            return true;

        case MK_UP:   mm_cima(m);  return true;
        case MK_DOWN: mm_baixo(m); return true;
        case MK_HOME: mm_home(m);  return true;
        case MK_END:  mm_end(m);   return true;
        case MK_PGUP: mm_pagina(m, -mm_rows(m)); return true;
        case MK_PGDN: mm_pagina(m, +mm_rows(m)); return true;

        case MK_DELETE: GUI_Memo_Delete(m); return true;

        case 8:   /* backspace: '\b' e o mesmo valor 8 */
            if (GUI_Memo_HasSelection(m)) mm_apagar_sel(m);
            else if (m->CursorPos > 0) {
                mm_apagar(m, m->CursorPos - 1, m->CursorPos);
                m->CursorPos--;
            }
            mm_revelar(m);
            mm_sync(m);
            return true;

        case 13: case 10: {   /* Enter: insere \n */
            if (GUI_Memo_HasSelection(m)) mm_apagar_sel(m);
            char nl = '\n';
            if (mm_inserir(m, m->CursorPos, &nl, 1) == 1) m->CursorPos++;
            msel_limpar(m);
            mm_revelar(m);
            mm_sync(m);
            return true;
        }

        case 9: {   /* Tab: 4 espacos */
            if (GUI_Memo_HasSelection(m)) mm_apagar_sel(m);
            int q = mm_inserir(m, m->CursorPos, "    ", 4);
            m->CursorPos += q;
            msel_limpar(m);
            mm_revelar(m);
            mm_sync(m);
            return true;
        }

        case MK_ESC:
            msel_limpar(m);
            mm_sync(m);
            return true;

        default: break;
    }

    /* [FIX v2.1] Imprimiveis: ASCII + TODA a faixa alta da codepage.
       Era k >= 0xA0, que descartava ç=0x87, é=0x82, â=0x83, à=0x85...
       A fonte 8x8 tem glifos de 0x80 a 0xFF. */
    if ((k >= 32 && k <= 126) || k >= 0x80) {
        if (GUI_Memo_HasSelection(m)) mm_apagar_sel(m);
        char c = (char)k;
        if (mm_inserir(m, m->CursorPos, &c, 1) == 1) m->CursorPos++;
        msel_limpar(m);
        mm_revelar(m);
        mm_sync(m);
        return true;
    }

    return false;
}

/* Wrapper antigo */
void GUI_Memo_AddChar(TGUIControl* memo, char key) {
    GUI_Memo_HandleKey(memo, key);
}

void GUI_Memo_MousePos(TGUIControl* m, int local_x, int local_y, bool arrasto) {
    if (!m || !m->Buffer) return;

    int row = (local_y - MM_PAD_Y) / MM_CH_H;
    if (row < 0) row = 0;
    int col = (local_x - MM_PAD_X + MM_CH_W / 2) / MM_CH_W;
    if (col < 0) col = 0;

    int base = mm_pos_linha(m, m->ScrollY + row);
    int fim  = mm_linha_fim(m, base);
    int alvo = base + col;
    if (alvo > fim) alvo = fim;

    if (arrasto && m->MouseArrastando) {
        msel_ancorar(m);
        m->CursorPos = alvo;
    } else {
        msel_limpar(m);
        m->CursorPos = alvo;
        m->SelStart = alvo;
        m->MouseArrastando = true;
    }
    mm_revelar(m);
    mm_sync(m);
}

void GUI_Memo_MouseRelease(TGUIControl* m) {
    if (!m) return;
    m->MouseArrastando = false;
    if (m->SelStart == m->CursorPos) m->SelStart = -1;
    mm_sync(m);
}

/* ============================================================================
   API BASICA
============================================================================ */

TGUIControl* GUI_CreateMemo(TGUIEnvironment* app, int x, int y, int w, int h) {
    if (!app) return NULL;

    TGUIControl* memo = (TGUIControl*)malloc(sizeof(TGUIControl));
    if (!memo) return NULL;
    memset(memo, 0, sizeof(TGUIControl));

    memo->Type = TYPE_MEMO;
    memo->Left = x; memo->Top = y;
    memo->Width = w; memo->Height = h;
    memo->IsSelected = false;

    memo->AllocatedSize = 2048;
    memo->Buffer = (char*)malloc(memo->AllocatedSize);
    if (!memo->Buffer) { free(memo); return NULL; }

    memo->Buffer[0] = '\0';
    memo->TextLength = 0;
    memo->CursorPos = 0;
    memo->SelStart = -1;
    memo->ScrollY = 0;
    memo->ShiftDown = false;
    memo->CtrlDown = false;
    memo->MouseArrastando = false;
    
    GUI_RegisterControl(app, memo, "Memo");

    memo->KernelHandle = (uint64_t)gui_create_memo((TWinControl*)app->MainWindow, memo->Name);
    if (memo->KernelHandle == 0) { free(memo->Buffer); free(memo); return NULL; }

    gui_set_prop((void*)memo->KernelHandle, PROP_LEFT,   (uint64_t)memo->Left);
    gui_set_prop((void*)memo->KernelHandle, PROP_TOP,    (uint64_t)memo->Top);
    gui_set_prop((void*)memo->KernelHandle, PROP_WIDTH,  (uint64_t)memo->Width);
    gui_set_prop((void*)memo->KernelHandle, PROP_HEIGHT, (uint64_t)memo->Height);
    gui_set_prop((void*)memo->KernelHandle, PROP_COLOR,  0xFFFFFF);

    mm_sync(memo);
    return memo;
}

/* AddStr: acrescenta NO FIM (comportamento de log).
   [FIX v2.1] Guarda o comprimento ANTES do laco: os \r removidos faziam
   o teste "cursor estava no fim" errar a conta. */
void GUI_Memo_AddStr(TGUIControl* memo, const char* str) {
    if (!memo || !memo->Buffer || !str) return;

    int n = (int)strlen(str);
    if (n <= 0) return;

    int antes = memo->TextLength;              /* comprimento antes de acrescentar */
    bool cursor_no_fim = (memo->CursorPos >= antes);

    int fim = antes;
    if (!mm_garantir(memo, fim + n + 1)) return;

    for (int i = 0; i < n; i++) {
        char c = str[i];
        if (c == '\r') continue;               /* normaliza CRLF -> LF */
        memo->Buffer[fim++] = c;
    }
    memo->TextLength = fim;
    memo->Buffer[fim] = '\0';

    /* Se o cursor estava no fim, acompanha (auto-scroll de log).
       Se o usuario esta editando no meio, nao rouba o cursor dele. */
    if (cursor_no_fim) memo->CursorPos = fim;

    mm_revelar(memo);
    mm_sync(memo);
}

char* GUI_Memo_GetText(TGUIControl* memo) {
    if (!memo || !memo->Buffer) return "";
    return memo->Buffer;
}

void GUI_Memo_SetText(TGUIControl* memo, const char* text) {
    if (!memo || !memo->Buffer) return;
    int n = text ? (int)strlen(text) : 0;
    if (!mm_garantir(memo, n + 1)) return;
    if (text) for (int i = 0; i < n; i++) memo->Buffer[i] = text[i];
    memo->TextLength = n;
    memo->Buffer[n] = '\0';
    memo->CursorPos = n;
    memo->SelStart = -1;
    memo->ScrollY = 0;
    mm_sync(memo);
}

void GUI_Memo_SetFocus(TGUIControl* memo) {
    if (!memo || !memo->KernelHandle) return;
    gui_set_prop((void*)memo->KernelHandle, PROP_SET_FOCUS, 1);
}

void GUI_Memo_SetScroll(TGUIControl* memo, int value) {
    if (!memo || !memo->KernelHandle) return;
    memo->ScrollY = value;
    mm_scroll_clamp(memo);
    gui_set_prop((void*)memo->KernelHandle, PROP_SCROLL_Y, (uint64_t)memo->ScrollY);
}

void GUI_Memo_Clear(TGUIControl* memo) {
    if (!memo) return;
    if (memo->Buffer) memo->Buffer[0] = '\0';
    memo->TextLength = 0;
    memo->CursorPos = 0;
    memo->SelStart = -1;
    memo->ScrollY = 0;
    mm_sync(memo);
}
