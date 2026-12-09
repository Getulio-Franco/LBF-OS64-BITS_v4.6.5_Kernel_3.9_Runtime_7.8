/* ============================================================================
   CALCULADORA v2.1 - LBF-OS64BITS
   Nativo Ring 3 - sem libc

   Melhorias v2.1:
   - DEBOUNCE REFORCADO: O Explorer reenvia has_click_event a cada ~10ms 
     enquanto o botao esta segurado. Adicionado cooldown de ~224ms e deteccao
     de "silencio" para garantir que 1 clique fisico = 1 digito.
   
   Mantido da v2.0:
   - Display duplo (expressao + resultado)
   - Memoria (MC/MR/M+/M-)
   - Funcoes (1/x, x2, raiz, %, +/-)
   - Teclado completo
============================================================================ */

#include "sdk/libgui.h"
#include "../system/graphics.h"
#include "../gui/wm.h"
#include "../system/string.h"
#include "../system/liblib.h"
#include "components/TOS_IPC.h"

void gui_draw_form(TForm* form);
void gui_render_form(TForm* form);
extern void  events_process_mouse(int x, int y, int pressed, int button);
extern void* g_focused_control;

/* ============================================================================
   [1] CONFIGURACAO
============================================================================ */

#define APP_TITLE   "Calculadora v2.1"

#define WIN_W       300
#define WIN_H       430

#define DISP_LEN    32      /* digitos maximos no visor */
#define EXPR_LEN    96

/* Teclas estendidas do driver (mesmos codigos do libgui.c) */
#define KEY_ESC     27
#define KEY_DELETE  127

/* [NOVO v2.1] Debounce do mouse */
#define CLICK_COOLDOWN   14   /* ~224ms: ignora cliques repetidos do Explorer */
#define CLICK_QUIET      4    /* ~64ms sem evento = botao realmente solto    */

int my_app_slot = -1;
TGUIEnvironment MyApp;

/* --- Controles --- */
static TGUIControl* LblExpr    = NULL;   /* expressao acumulada */
static TGUIControl* CalcDisplay= NULL;   /* numero atual */
static TGUIControl* LblMem     = NULL;   /* indicador de memoria */

static TGUIControl* BtnMC = NULL, *BtnMR = NULL, *BtnMP = NULL, *BtnMM = NULL;
static TGUIControl* BtnBack = NULL, *BtnCE = NULL, *BtnC = NULL, *BtnNeg = NULL;
static TGUIControl* BtnInv = NULL, *BtnSqr = NULL, *BtnRoot = NULL, *BtnPct = NULL;
static TGUIControl* Btn[10];
static TGUIControl* BtnAdd = NULL, *BtnSub = NULL, *BtnMul = NULL, *BtnDiv = NULL;
static TGUIControl* BtnDot = NULL, *BtnEq = NULL;

/* ============================================================================
   [2] ESTADO DA CALCULADORA
============================================================================ */

static char  display_buffer[DISP_LEN] = "0";
static char  expr_buffer[EXPR_LEN]    = "";

static float acc        = 0.0f;   /* operando acumulado */
static char  pending_op = 0;      /* operador esperando o 2o operando */
static bool  new_number = true;   /* proximo digito comeca numero novo */
static bool  has_dot    = false;
static bool  error_state= false;

/* Para repetir "=" */
static float last_operand = 0.0f;
static char  last_op      = 0;

/* Memoria */
static float memory     = 0.0f;
static bool  mem_active = false;

static void AtualizarVisor(void);

/* ============================================================================
   [3] HELPERS DE STRING / NUMERO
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

static float string_to_float(const char* str) {
    if (!str) return 0.0f;

    float result = 0.0f;
    float fraction = 0.1f;
    bool in_fraction = false;
    bool negative = false;

    if (*str == '-') { negative = true; str++; }
    else if (*str == '+') { str++; }

    while (*str) {
        if (*str == '.' || *str == ',') {
            in_fraction = true;
        } else if (*str >= '0' && *str <= '9') {
            if (!in_fraction) result = (result * 10.0f) + (*str - '0');
            else { result += (*str - '0') * fraction; fraction *= 0.1f; }
        }
        str++;
    }
    return negative ? -result : result;
}

/* Formata com ate 6 decimais, removendo zeros a direita. */
static void float_to_string(float val, char* buf, size_t n) {
    if (!buf || n == 0) return;
    buf[0] = '\0';

    if (val > 1e15f || val < -1e15f) { s_copy(buf, n, "Overflow"); return; }

    bool neg = (val < 0.0f);
    if (neg) val = -val;

    val += 0.0000005f;

    uint32_t ip = (uint32_t)val;
    float frac = val - (float)ip;
    uint32_t dp = (uint32_t)(frac * 1000000.0f);

    if (dp >= 1000000u) { ip++; dp -= 1000000u; }

    char num[24];
    itoa(ip, num, 10);

    if (neg && (ip != 0 || dp != 0)) s_cat(buf, n, "-");
    s_cat(buf, n, num);

    if (dp != 0) {
        char dbuf[8];
        itoa(dp, dbuf, 10);

        s_cat(buf, n, ".");

        int len = (int)strlen(dbuf);
        for (int i = len; i < 6; i++) s_cat(buf, n, "0");
        s_cat(buf, n, dbuf);

        int l = (int)strlen(buf);
        while (l > 0 && buf[l - 1] == '0') buf[--l] = '\0';
        if (l > 0 && buf[l - 1] == '.') buf[--l] = '\0';
    }
}

static float ValorAtual(void) { return string_to_float(display_buffer); }

static void MostrarValor(float v) {
    float_to_string(v, display_buffer, sizeof(display_buffer));
    if (strcmp(display_buffer, "Overflow") == 0) error_state = true;
    has_dot = (strchr(display_buffer, '.') != NULL);
}

/* ============================================================================
   [4] VISOR
============================================================================ */

static void Label_SetText(TGUIControl* lbl, const char* text) {
    if (!lbl || !lbl->KernelHandle || !text) return;
    gui_set_prop((void*)lbl->KernelHandle, PROP_CAPTION, (uintptr_t)text);
}

static void AtualizarVisor(void) {
    if (CalcDisplay) GUI_Edit_SetText(CalcDisplay, display_buffer);
    Label_SetText(LblExpr, expr_buffer);
    Label_SetText(LblMem, mem_active ? "M" : " ");
}

static void MostrarErro(const char* msg) {
    s_copy(display_buffer, sizeof(display_buffer), msg);
    error_state = true;
    pending_op = 0;
    last_op = 0;
    acc = 0.0f;
    new_number = true;
    has_dot = false;
    expr_buffer[0] = '\0';
    AtualizarVisor();
}

/* ============================================================================
   [5] ENTRADA DE DIGITOS
============================================================================ */

static void ProcessarDigito(int d) {
    if (error_state) {
        error_state = false;
        expr_buffer[0] = '\0';
        new_number = true;
    }

    if (new_number) {
        display_buffer[0] = (char)('0' + d);
        display_buffer[1] = '\0';
        new_number = false;
        has_dot = false;
    } else {
        int len = (int)strlen(display_buffer);
        if (len < DISP_LEN - 2) {
            display_buffer[len]     = (char)('0' + d);
            display_buffer[len + 1] = '\0';
        }
    }
    AtualizarVisor();
}

static void ProcessarPonto(void) {
    if (error_state) {
        error_state = false;
        expr_buffer[0] = '\0';
        new_number = true;
    }

    if (new_number) {
        s_copy(display_buffer, sizeof(display_buffer), "0.");
        new_number = false;
        has_dot = true;
    } else if (!has_dot) {
        int len = (int)strlen(display_buffer);
        if (len < DISP_LEN - 2) {
            display_buffer[len]     = '.';
            display_buffer[len + 1] = '\0';
            has_dot = true;
        }
    }
    AtualizarVisor();
}

static void ProcessarBackspace(void) {
    if (error_state) { MostrarErro("0"); error_state = false; return; }
    if (new_number) return;

    int len = (int)strlen(display_buffer);
    if (len > 0) {
        if (display_buffer[len - 1] == '.') has_dot = false;
        display_buffer[len - 1] = '\0';
    }

    len = (int)strlen(display_buffer);
    if (len == 0 || (len == 1 && display_buffer[0] == '-')) {
        s_copy(display_buffer, sizeof(display_buffer), "0");
        new_number = true;
        has_dot = false;
    }
    AtualizarVisor();
}

static void InverterSinal(void) {
    if (error_state) return;

    if (display_buffer[0] == '-') {
        int i = 0;
        while (display_buffer[i + 1]) {
            display_buffer[i] = display_buffer[i + 1];
            i++;
        }
        display_buffer[i] = '\0';
    } else if (strcmp(display_buffer, "0") != 0) {
        char tmp[DISP_LEN];
        tmp[0] = '-';
        tmp[1] = '\0';
        s_cat(tmp, sizeof(tmp), display_buffer);
        s_copy(display_buffer, sizeof(display_buffer), tmp);
    }
    AtualizarVisor();
}

/* ============================================================================
   [6] OPERACOES
============================================================================ */

static float Aplicar(float a, char op, float b, bool* ok) {
    *ok = true;
    switch (op) {
        case '+': return a + b;
        case '-': return a - b;
        case '*': return a * b;
        case '/':
            if (b == 0.0f) { *ok = false; return 0.0f; }
            return a / b;
    }
    return b;
}

static void ProcessarOperador(char op) {
    if (error_state) return;

    float atual = ValorAtual();

    if (pending_op != 0 && !new_number) {
        bool ok;
        float r = Aplicar(acc, pending_op, atual, &ok);
        if (!ok) { MostrarErro("Div por zero"); return; }
        acc = r;
        MostrarValor(acc);
    } else {
        acc = atual;
    }

    pending_op = op;
    new_number = true;
    has_dot = false;

    char tmp[EXPR_LEN];
    float_to_string(acc, tmp, sizeof(tmp));
    s_copy(expr_buffer, sizeof(expr_buffer), tmp);
    s_cat(expr_buffer, sizeof(expr_buffer), " ");

    char ops[3] = { op, ' ', '\0' };
    s_cat(expr_buffer, sizeof(expr_buffer), ops);

    AtualizarVisor();
}

static void CalcularResultado(void) {
    if (error_state) return;

    float atual = ValorAtual();
    bool ok;

    if (pending_op != 0) {
        float r = Aplicar(acc, pending_op, atual, &ok);
        if (!ok) { MostrarErro("Div por zero"); return; }

        last_op = pending_op;
        last_operand = atual;

        char bstr[DISP_LEN];
        float_to_string(atual, bstr, sizeof(bstr));
        s_cat(expr_buffer, sizeof(expr_buffer), bstr);
        s_cat(expr_buffer, sizeof(expr_buffer), " =");

        acc = r;
        pending_op = 0;
        MostrarValor(r);
        new_number = true;
    }
    else if (last_op != 0) {
        float r = Aplicar(atual, last_op, last_operand, &ok);
        if (!ok) { MostrarErro("Div por zero"); return; }

        char bstr[DISP_LEN];
        float_to_string(last_operand, bstr, sizeof(bstr));

        expr_buffer[0] = '\0';
        s_cat(expr_buffer, sizeof(expr_buffer), display_buffer);
        s_cat(expr_buffer, sizeof(expr_buffer), " ");
        char ops[3] = { last_op, ' ', '\0' };
        s_cat(expr_buffer, sizeof(expr_buffer), ops);
        s_cat(expr_buffer, sizeof(expr_buffer), bstr);
        s_cat(expr_buffer, sizeof(expr_buffer), " =");

        MostrarValor(r);
        new_number = true;
    }

    AtualizarVisor();
}

/* ============================================================================
   [7] FUNCOES CIENTIFICAS SIMPLES
============================================================================ */

static void Funcao_Inverso(void) {
    if (error_state) return;
    float v = ValorAtual();
    if (v == 0.0f) { MostrarErro("Div por zero"); return; }

    char antes[DISP_LEN];
    s_copy(antes, sizeof(antes), display_buffer);

    expr_buffer[0] = '\0';
    s_cat(expr_buffer, sizeof(expr_buffer), "1/(");
    s_cat(expr_buffer, sizeof(expr_buffer), antes);
    s_cat(expr_buffer, sizeof(expr_buffer), ")");

    MostrarValor(1.0f / v);
    new_number = true;
    AtualizarVisor();
}

static void Funcao_Quadrado(void) {
    if (error_state) return;
    float v = ValorAtual();

    char antes[DISP_LEN];
    s_copy(antes, sizeof(antes), display_buffer);

    expr_buffer[0] = '\0';
    s_cat(expr_buffer, sizeof(expr_buffer), "(");
    s_cat(expr_buffer, sizeof(expr_buffer), antes);
    s_cat(expr_buffer, sizeof(expr_buffer), ")^2");

    MostrarValor(v * v);
    new_number = true;
    AtualizarVisor();
}

static float raiz_quadrada(float v) {
    if (v <= 0.0f) return 0.0f;

    float x = v;
    if (x > 1.0f) x = v * 0.5f;
    if (x < 1.0f) x = 1.0f;

    for (int i = 0; i < 24; i++) {
        float nx = 0.5f * (x + v / x);
        float d = nx - x;
        if (d < 0.0f) d = -d;
        x = nx;
        if (d < 0.0000001f) break;
    }
    return x;
}

static void Funcao_Raiz(void) {
    if (error_state) return;
    float v = ValorAtual();
    if (v < 0.0f) { MostrarErro("Raiz negativa"); return; }

    char antes[DISP_LEN];
    s_copy(antes, sizeof(antes), display_buffer);

    expr_buffer[0] = '\0';
    s_cat(expr_buffer, sizeof(expr_buffer), "raiz(");
    s_cat(expr_buffer, sizeof(expr_buffer), antes);
    s_cat(expr_buffer, sizeof(expr_buffer), ")");

    MostrarValor(raiz_quadrada(v));
    new_number = true;
    AtualizarVisor();
}

static void Funcao_Percent(void) {
    if (error_state) return;
    float v = ValorAtual();
    float r;

    if (pending_op == '+' || pending_op == '-') r = acc * v / 100.0f;
    else if (pending_op == '*' || pending_op == '/') r = v / 100.0f;
    else r = v / 100.0f;

    MostrarValor(r);
    new_number = false;
    AtualizarVisor();
}

/* ============================================================================
   [8] MEMORIA
============================================================================ */

static void Mem_Clear(void)  { memory = 0.0f; mem_active = false; AtualizarVisor(); }

static void Mem_Recall(void) {
    if (error_state) { error_state = false; expr_buffer[0] = '\0'; }
    MostrarValor(memory);
    new_number = true;
    AtualizarVisor();
}

static void Mem_Add(void) {
    if (error_state) return;
    memory += ValorAtual();
    mem_active = true;
    new_number = true;
    AtualizarVisor();
}

static void Mem_Sub(void) {
    if (error_state) return;
    memory -= ValorAtual();
    mem_active = true;
    new_number = true;
    AtualizarVisor();
}

/* ============================================================================
   [9] LIMPEZA
============================================================================ */

static void LimparEntrada(void) {
    error_state = false;
    s_copy(display_buffer, sizeof(display_buffer), "0");
    new_number = true;
    has_dot = false;
    AtualizarVisor();
}

static void LimparTudo(void) {
    error_state = false;
    s_copy(display_buffer, sizeof(display_buffer), "0");
    expr_buffer[0] = '\0';
    acc = 0.0f;
    pending_op = 0;
    last_op = 0;
    last_operand = 0.0f;
    new_number = true;
    has_dot = false;
    AtualizarVisor();
}

/* ============================================================================
   [10] CALLBACKS
============================================================================ */

static void OnD0(void* s){(void)s;ProcessarDigito(0);}
static void OnD1(void* s){(void)s;ProcessarDigito(1);}
static void OnD2(void* s){(void)s;ProcessarDigito(2);}
static void OnD3(void* s){(void)s;ProcessarDigito(3);}
static void OnD4(void* s){(void)s;ProcessarDigito(4);}
static void OnD5(void* s){(void)s;ProcessarDigito(5);}
static void OnD6(void* s){(void)s;ProcessarDigito(6);}
static void OnD7(void* s){(void)s;ProcessarDigito(7);}
static void OnD8(void* s){(void)s;ProcessarDigito(8);}
static void OnD9(void* s){(void)s;ProcessarDigito(9);}

static void OnAdd(void* s){(void)s;ProcessarOperador('+');}
static void OnSub(void* s){(void)s;ProcessarOperador('-');}
static void OnMul(void* s){(void)s;ProcessarOperador('*');}
static void OnDiv(void* s){(void)s;ProcessarOperador('/');}
static void OnEq (void* s){(void)s;CalcularResultado();}
static void OnDot(void* s){(void)s;ProcessarPonto();}

static void OnBack(void* s){(void)s;ProcessarBackspace();}
static void OnCE  (void* s){(void)s;LimparEntrada();}
static void OnC   (void* s){(void)s;LimparTudo();}
static void OnNeg (void* s){(void)s;InverterSinal();}

static void OnInv (void* s){(void)s;Funcao_Inverso();}
static void OnSqr (void* s){(void)s;Funcao_Quadrado();}
static void OnRoot(void* s){(void)s;Funcao_Raiz();}
static void OnPct (void* s){(void)s;Funcao_Percent();}

static void OnMC(void* s){(void)s;Mem_Clear();}
static void OnMR(void* s){(void)s;Mem_Recall();}
static void OnMP(void* s){(void)s;Mem_Add();}
static void OnMM(void* s){(void)s;Mem_Sub();}

/* ============================================================================
   [11] TECLADO
============================================================================ */

static bool Handle_Key(char key) {
    if (key == 0) return false;
    unsigned char k = (unsigned char)key;

    if (k >= '0' && k <= '9') { ProcessarDigito(k - '0'); return true; }

    switch (k) {
        case '+': ProcessarOperador('+'); return true;
        case '-': ProcessarOperador('-'); return true;
        case '*': case 'x': case 'X': ProcessarOperador('*'); return true;
        case '/': ProcessarOperador('/'); return true;
        case '=': case '\n': case '\r': CalcularResultado(); return true;
        case '.': case ',': ProcessarPonto(); return true;
        case 8:   ProcessarBackspace(); return true;
        case KEY_DELETE: LimparEntrada(); return true;
        case KEY_ESC:    LimparTudo(); return true;
        case 'c': case 'C': LimparTudo(); return true;
        case 'n': case 'N': InverterSinal(); return true;
        case 'p': case 'P': case '%': Funcao_Percent(); return true;
        case 'r': case 'R': Funcao_Inverso(); return true;
        case 'q': case 'Q': Funcao_Quadrado(); return true;
        case 's': case 'S': Funcao_Raiz(); return true;
        case 'm': case 'M': Mem_Add(); return true;
        default: break;
    }
    return false;
}

/* ============================================================================
   [12] JANELA / IPC
============================================================================ */

typedef struct {
    uint8_t dummy[sizeof(IPC_WINDOW_LIST[0])];
    volatile uint8_t fila_teclado_virtual;
    volatile uint8_t tem_evento_teclado;
} __attribute__((packed)) AppWindowInfoExtended;

static char Obter_Tecla_Entrada(void) {
    if (my_app_slot < 0) return 0;
    AppWindowInfoExtended* ext =
        (AppWindowInfoExtended*)&IPC_WINDOW_LIST[my_app_slot];
    if (ext->tem_evento_teclado == 1) {
        char key = (char)ext->fila_teclado_virtual;
        ext->tem_evento_teclado = 0;
        return key;
    }
    return get_key();
}

static void Flush_Grafico_Janela(void) {
    if (my_app_slot < 0 || !MyApp.MainWindow) return;
    gui_draw_form((TForm*)MyApp.MainWindow);
    gui_render_form((TForm*)MyApp.MainWindow);
    OS_IPC_FlipBuffers(my_app_slot, WIN_W, WIN_H);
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

static void Button_Press(TGUIControl* b) {
    if (b && b->KernelHandle)
        gui_set_prop((void*)b->KernelHandle, PROP_STATE, 2);
}

static TGUIControl* Todos_Botoes[] = {
    NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL, 
    NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL,
    NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL
};
static int n_botoes = 0;

static void RegistrarBotao(TGUIControl* b) {
    if (!b) return;
    if (n_botoes < (int)(sizeof(Todos_Botoes)/sizeof(Todos_Botoes[0])))
        Todos_Botoes[n_botoes++] = b;
}

static void Buttons_Release(void) {
    for (int i = 0; i < n_botoes; i++)
        if (Todos_Botoes[i] && Todos_Botoes[i]->KernelHandle)
            gui_set_prop((void*)Todos_Botoes[i]->KernelHandle, PROP_STATE, 0);
}

/* ============================================================================
   [13] LAYOUT
============================================================================ */

static void Criar_Layout(void) {
    LblMem  = GUI_CreateLabel(&MyApp, 12, 38, " ");
    LblExpr = GUI_CreateLabel(&MyApp, 30, 38, "");

    CalcDisplay = GUI_CreateEdit(&MyApp, 12, 54, 276, 30, "0", NULL);

    const int bw = 63, bh = 34, sp = 6;
    const int x0 = 12, y0 = 94;

    int c[4];
    for (int i = 0; i < 4; i++) c[i] = x0 + i * (bw + sp);

    int r[6];
    for (int i = 0; i < 6; i++) r[i] = y0 + i * (bh + sp);

    BtnMC = GUI_CreateButton(&MyApp, c[0], r[0], bw, bh, "MC", OnMC);
    BtnMR = GUI_CreateButton(&MyApp, c[1], r[0], bw, bh, "MR", OnMR);
    BtnMP = GUI_CreateButton(&MyApp, c[2], r[0], bw, bh, "M+", OnMP);
    BtnMM = GUI_CreateButton(&MyApp, c[3], r[0], bw, bh, "M-", OnMM);

    BtnBack = GUI_CreateButton(&MyApp, c[0], r[1], bw, bh, "<-",  OnBack);
    BtnCE   = GUI_CreateButton(&MyApp, c[1], r[1], bw, bh, "CE",  OnCE);
    BtnC    = GUI_CreateButton(&MyApp, c[2], r[1], bw, bh, "C",   OnC);
    BtnNeg  = GUI_CreateButton(&MyApp, c[3], r[1], bw, bh, "+/-", OnNeg);

    BtnInv  = GUI_CreateButton(&MyApp, c[0], r[2], bw, bh, "1/x", OnInv);
    BtnSqr  = GUI_CreateButton(&MyApp, c[1], r[2], bw, bh, "x2",  OnSqr);
    BtnRoot = GUI_CreateButton(&MyApp, c[2], r[2], bw, bh, "raiz",OnRoot);
    BtnPct  = GUI_CreateButton(&MyApp, c[3], r[2], bw, bh, "%",   OnPct);

    Btn[7] = GUI_CreateButton(&MyApp, c[0], r[3], bw, bh, "7", OnD7);
    Btn[8] = GUI_CreateButton(&MyApp, c[1], r[3], bw, bh, "8", OnD8);
    Btn[9] = GUI_CreateButton(&MyApp, c[2], r[3], bw, bh, "9", OnD9);
    BtnDiv = GUI_CreateButton(&MyApp, c[3], r[3], bw, bh, "/", OnDiv);

    Btn[4] = GUI_CreateButton(&MyApp, c[0], r[4], bw, bh, "4", OnD4);
    Btn[5] = GUI_CreateButton(&MyApp, c[1], r[4], bw, bh, "5", OnD5);
    Btn[6] = GUI_CreateButton(&MyApp, c[2], r[4], bw, bh, "6", OnD6);
    BtnMul = GUI_CreateButton(&MyApp, c[3], r[4], bw, bh, "*", OnMul);

    Btn[1] = GUI_CreateButton(&MyApp, c[0], r[5], bw, bh, "1", OnD1);
    Btn[2] = GUI_CreateButton(&MyApp, c[1], r[5], bw, bh, "2", OnD2);
    Btn[3] = GUI_CreateButton(&MyApp, c[2], r[5], bw, bh, "3", OnD3);
    BtnSub = GUI_CreateButton(&MyApp, c[3], r[5], bw, bh, "-", OnSub);

    int r6 = r[5] + bh + sp;
    Btn[0] = GUI_CreateButton(&MyApp, c[0], r6, bw, bh, "0", OnD0);
    BtnDot = GUI_CreateButton(&MyApp, c[1], r6, bw, bh, ".", OnDot);
    BtnEq  = GUI_CreateButton(&MyApp, c[2], r6, bw, bh, "=", OnEq);
    BtnAdd = GUI_CreateButton(&MyApp, c[3], r6, bw, bh, "+", OnAdd);

    for (int i = 0; i < 10; i++) RegistrarBotao(Btn[i]);
    RegistrarBotao(BtnMC); RegistrarBotao(BtnMR);
    RegistrarBotao(BtnMP); RegistrarBotao(BtnMM);
    RegistrarBotao(BtnBack); RegistrarBotao(BtnCE);
    RegistrarBotao(BtnC);  RegistrarBotao(BtnNeg);
    RegistrarBotao(BtnInv); RegistrarBotao(BtnSqr);
    RegistrarBotao(BtnRoot); RegistrarBotao(BtnPct);
    RegistrarBotao(BtnDiv); RegistrarBotao(BtnMul);
    RegistrarBotao(BtnSub); RegistrarBotao(BtnAdd);
    RegistrarBotao(BtnDot); RegistrarBotao(BtnEq);
}

/* ============================================================================
   [14] MAIN
============================================================================ */

int main(int argc, char* argv[]) {
    (void)argc; (void)argv;

    static int ultimo_x = 0, ultimo_y = 0, mouse_hold_timer = 0;
    static int click_cooldown = 0;   /* [NOVO v2.1] trava anti-repeticao */
    static int click_quiet    = 0;   /* [NOVO v2.1] contador de "sem evento" */
    static int mouse_down     = 0;   /* [NOVO v2.1] estado logico do botao */
    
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

    if (CalcDisplay && CalcDisplay->KernelHandle) {
        MyApp.ActiveFocus = CalcDisplay;
        g_focused_control = (void*)CalcDisplay->KernelHandle;
        gui_set_prop((void*)CalcDisplay->KernelHandle, PROP_SET_FOCUS, 1);
    }

    AtualizarVisor();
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

        if (focado) {
            char key = Obter_Tecla_Entrada();
            if (key != 0) {
                Handle_Key(key);
                redraw = true;
            }
        }

        /* ================================================================
           [NOVO v2.1] MOUSE COM DEBOUNCE REFORCADO
           O Explorer reenvia has_click_event a cada ~10ms enquanto o botao
           esta segurado. Sem cooldown longo, um clique fisico virava 2-3
           digitos. Agora:
             - click_cooldown: janela em que novos eventos sao IGNORADOS
             - click_quiet: so considera "solto" apos alguns frames sem evento
           ================================================================ */
        if (click_cooldown > 0) click_cooldown--;

        if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
            IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
            click_quiet = 0;                    /* ainda esta segurando */

            if (focado && click_cooldown == 0) {
                int rx = IPC_WINDOW_LIST[my_app_slot].local_click_x;
                int ry = IPC_WINDOW_LIST[my_app_slot].local_click_y;
                ultimo_x = rx; ultimo_y = ry;

                click_cooldown   = CLICK_COOLDOWN;
                mouse_hold_timer = 3;           /* feedback visual do botao */

                for (int i = 0; i < n_botoes; i++) {
                    TGUIControl* b = Todos_Botoes[i];
                    if (b && rx >= b->Left && rx < b->Left + b->Width &&
                             ry >= b->Top  && ry < b->Top  + b->Height) {
                        Button_Press(b);
                        break;
                    }
                }

                events_process_mouse(rx, ry, 1, 0);
                mouse_down = 1;
                if (GUI_ProcessMouseClick(&MyApp, rx, ry)) redraw = true;
            }
        } else {
            /* Nenhum evento neste frame: conta para detectar o release real */
            if (click_quiet < CLICK_QUIET) click_quiet++;
        }

        if (mouse_hold_timer > 0) {
            mouse_hold_timer--;
            if (mouse_hold_timer == 0) {
                Buttons_Release();
                redraw = true;
            }
        }

        /* Solta o estado do mouse so depois de alguns frames silenciosos,
           e nunca antes do cooldown terminar */
        if (click_quiet >= CLICK_QUIET && click_cooldown == 0 && mouse_down) {
            events_process_mouse(ultimo_x, ultimo_y, 0, 0);
            mouse_down = 0;
            redraw = true;
        }

        if (redraw) Flush_Grafico_Janela();
        sys_sleep(focado ? 16 : 32);
    }

    sys_exit();
    return 0;
}
