/* ============================================================================
   AGENDA LBF v2.0 - Cadastro sobre o BANCO NATIVO (Runtime_Banco)
   Conecta a banco/tabela JA CRIADOS no LBF STUDIO CREATE:
       codigo (I4 PK AI) | nome (C20) | texto (C20)

   Novidades v2.0:
   (1) CLIQUE NA GRADE carrega o registro nos campos (antes so botoes)
   (2) ATALHOS: F5 recarrega, Ins adiciona, Del deleta, PgUp/PgDn navega,
       Enter no campo Texto grava, Esc limpa campos
   (3) LINHA ATIVA destacada na grade (coluna # mostra ">")
   (4) CONTADOR de registros + status de operacao no rodape
   (5) ARRASTO DE SELECAO nos Edits e no Memo (SDK reformada)

   Correcoes v2.0:
   - nav_label usava GUI_Edit_SetText num TLabel (Label nao tem Text):
     agora PROP_CAPTION no KernelHandle
   - Foco pelo KernelHandle, nao pelo ponteiro SDK
   - MemoLog branco (kernel desenha texto preto)
   - Layout: campo TEXTO cabia fora da janela (330+230=560 ok, mas o
     grid de 620 somado as colunas 50+80+240+240=610 estourava)
   - Sem restauracao agressiva de foco (disputa de Z-Order)
   - san_txt/trim mantidos intactos: ja funcionavam
   ============================================================================ */
#include "Runtime_sdk/sdk/libgui.h"
#include "../system/graphics.h"
#include "../gui/wm.h"
#include "../system/string.h"
#include "../system/liblib.h"
#include "../system/sysutils.h"
#include "Runtime_sdk/components/TOS_IPC.h"
#include "Runtime_Banco/lib_banco/libbanco.h"

/* ==== CONEXAO: ajuste SO aqui se criar com outros nomes no STUDIO CREATE == */
#define AGENDA_BANCO      "CADASTRO"
#define AGENDA_TABELA     "CLIENTES"
#define AGENDA_CAMPO_COD  "codigo"
#define AGENDA_CAMPO_NOME "nome"
/* ========================================================================== */
#define MAX_REG 100

#define WIN_W 700
#define WIN_H 560

/* Teclas */
#define K_UP      17
#define K_DOWN    18
#define K_PGUP    23
#define K_PGDN    24
#define K_DELETE  127
#define K_ESC     27
#define K_F5      133
#define K_INSERT  134

#define CLICK_COOLDOWN 8
#define CLICK_QUIET    3

void gui_draw_form(TForm* form);
void gui_render_form(TForm* form);
extern void events_process_mouse(int x, int y, int pressed, int button);
extern void* g_focused_control;

int my_app_slot = -1;
TGUIEnvironment MyApp;

TGUIControl* EditCodigo = NULL;
TGUIControl* EditNome   = NULL;
TGUIControl* EditTexto  = NULL;
TGUIControl* BtnAdd     = NULL;
TGUIControl* BtnAlt     = NULL;
TGUIControl* BtnDel     = NULL;
TGUIControl* BtnPesq    = NULL;
TGUIControl* BtnLimpar  = NULL;
TGUIControl* BtnVolta   = NULL;
TGUIControl* BtnProx    = NULL;
TGUIControl* BtnReload  = NULL;
TGUIControl* LabelNav   = NULL;
TGUIControl* LabelInfo  = NULL;
TGUIControl* GridReg    = NULL;
TGUIControl* MemoLog    = NULL;

typedef struct { char cod[16]; char nome[24]; char texto[24]; } RegAgenda;
static RegAgenda g_regs[MAX_REG];
static int g_nregs = 0;
static int g_idx   = -1;
static bool g_solicitar_redesenho = false;

/* ---------------- helpers de texto (mantidos da v1.3) ---------------- */
static void trim_pontas(char* s) {
    if (!s) return;
    int i = 0;
    while (s[i] == ' ') i++;
    int n = (int)strlen(s);
    while (n > i && s[n - 1] == ' ') n--;
    int j = 0;
    while (i < n) s[j++] = s[i++];
    s[j] = 0;
}

static void san_txt(char* dst, const char* src, int max) {
    int i = 0;
    if (src) {
        while (i < max - 1) {
            unsigned char c = (unsigned char)src[i];
            if (c == 0) break;
            bool ok = ((c >= 0x20 && c <= 0x7E && c != '|') || c >= 0x80);
            if (!ok) break;
            dst[i++] = (char)c;
        }
    }
    dst[i] = 0;
}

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

/* [FIX v2.0] Label usa PROP_CAPTION, nao GUI_Edit_SetText */
static void Label_SetText(TGUIControl* lbl, const char* text) {
    if (!lbl || !lbl->KernelHandle || !text) return;
    gui_set_prop((void*)lbl->KernelHandle, PROP_CAPTION, (uintptr_t)text);
}

static void Focus_Set(TGUIControl* c) {
    if (!c || !c->KernelHandle) return;
    MyApp.ActiveFocus = c;
    g_focused_control = (void*)c->KernelHandle;
    gui_set_prop((void*)c->KernelHandle, PROP_SET_FOCUS, 1);
}

static bool Focus_Is(TGUIControl* c) { return c && MyApp.ActiveFocus == c; }

/* [NOVO v2.0] Roteador: o ponto caiu num campo de texto editavel? */
static bool Clique_Em_Texto(int rx, int ry) {
    TGUIControl* alvos[] = { EditCodigo, EditNome, EditTexto, MemoLog };
    for (size_t i = 0; i < sizeof(alvos)/sizeof(alvos[0]); i++) {
        TGUIControl* c = alvos[i];
        if (c && rx >= c->Left && rx < c->Left + c->Width &&
                 ry >= c->Top  && ry < c->Top  + c->Height) return true;
    }
    return false;
}

/* ---------------- IPC / janela ---------------- */
typedef struct {
    uint8_t dummy[sizeof(IPC_WINDOW_LIST[0])];
    volatile uint8_t fila_teclado_virtual;
    volatile uint8_t tem_evento_teclado;
} __attribute__((packed)) AppWindowInfoExtended;

char Obter_Tecla_Entrada(void) {
    if (my_app_slot < 0) return 0;
    AppWindowInfoExtended* ext = (AppWindowInfoExtended*)&IPC_WINDOW_LIST[my_app_slot];
    if (ext->tem_evento_teclado == 1) {
        char key = (char)ext->fila_teclado_virtual;
        ext->tem_evento_teclado = 0;
        return key;
    }
    return get_key();
}

void Flush_Grafico_Janela(void) {
    gui_draw_form((TForm*)MyApp.MainWindow);
    gui_render_form((TForm*)MyApp.MainWindow);
    OS_IPC_FlipBuffers(my_app_slot, WIN_W, WIN_H);
}

void Tratar_Fechamento_Software(void) {
    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_VISIBLE, 0);
    uint32_t* b0 = (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_0;
    uint32_t* b1 = (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_1;
    if (b0) memset(b0, 0, WIN_W * WIN_H * 4);
    if (b1) memset(b1, 0, WIN_W * WIN_H * 4);
    IPC_WINDOW_LIST[my_app_slot].is_active = 0;
    sys_sleep(50);
}

static void log_line(const char* m) {
    char buf[300];
    s_copy(buf, sizeof(buf), m);
    s_cat(buf, sizeof(buf), "\n");
    if (MemoLog) GUI_Memo_AddStr(MemoLog, buf);
    sys_debug(m);
    g_solicitar_redesenho = true;
}

static int dentro(TGUIControl* c, int x, int y) {
    return c && x >= c->Left && x < (c->Left + c->Width) &&
                y >= c->Top  && y < (c->Top + c->Height);
}

/* ============================================================================
   VERIFICACAO DE ESQUEMA
   ============================================================================ */
static void verificar_schema(void) {
    static char raw[512];
    log_line("--- ESQUEMA DETECTADO NO DISCO ---");
    if (sys_banco_list_fields(AGENDA_BANCO, AGENDA_TABELA, raw, sizeof(raw)) != BCO_OK) {
        log_line("ALERTA: tabela nao encontrada! Crie-a no STUDIO CREATE.");
        log_line("----------------------------------");
        return;
    }
    char* p = raw; int idx = 0;
    while (p && *p && idx < 3) {
        char* bar = strchr(p, '|');
        if (bar) *bar = 0;
        char* q = p; while (*q == ' ') q++;
        if (*q) {
            char line[96]; char num[8];
            itoa((uint64_t)(uint32_t)(idx + 1), num, 10);
            strcpy(line, "CAMPO "); strcat(line, num); strcat(line, ": ");
            strncat(line, q, sizeof(line) - strlen(line) - 1);
            log_line(line);
            char* cc = strchr(q, ':');
            char tipo = cc ? cc[1] : '?';
            if (idx >= 1 && tipo == 'I') {
                char nm[24]; int k = 0;
                while (q[k] && q[k] != ':' && k < 23) { nm[k] = q[k]; k++; }
                nm[k] = 0;
                char alert[160];
                strcpy(alert, "ALERTA: campo "); strcat(alert, nm);
                strcat(alert, " esta como INT! Texto vira 0. Recrie com TIPO=text.");
                log_line(alert);
            }
            idx++;
        }
        p = bar ? bar + 1 : 0;
    }
    log_line("----------------------------------");
}

/* ============================================================================
   GRADE
   [NOVO v2.0] A coluna # mostra ">" na linha ativa, para voce ver onde esta.
   ============================================================================ */
static void preencher_grid(void) {
    if (!GridReg) return;
    GUI_Grid_SetScroll(GridReg, 0);
    int total = g_nregs + 1;
    if (total < 2) total = 2;
    GridReg->RowCount = total;
    gui_set_prop((void*)GridReg->KernelHandle, PROP_STATE, (uint64_t)total);

    for (int r = 1; r < total; r++) {
        GUI_Grid_SetCells(GridReg, 0, r, "");
        GUI_Grid_SetCells(GridReg, 1, r, "");
        GUI_Grid_SetCells(GridReg, 2, r, "");
        GUI_Grid_SetCells(GridReg, 3, r, "");
    }

    for (int i = 0; i < g_nregs; i++) {
        char marca[12];
        if (i == g_idx) s_copy(marca, sizeof(marca), ">");
        else { char n[8]; itoa((uint64_t)(uint32_t)(i + 1), n, 10); s_copy(marca, sizeof(marca), n); }

        GUI_Grid_SetCells(GridReg, 0, i + 1, marca);
        GUI_Grid_SetCells(GridReg, 1, i + 1, g_regs[i].cod);
        GUI_Grid_SetCells(GridReg, 2, i + 1, g_regs[i].nome);
        GUI_Grid_SetCells(GridReg, 3, i + 1, g_regs[i].texto);
    }

    /* Seleciona visualmente a linha ativa no grid */
    if (g_idx >= 0 && g_idx < g_nregs)
        GUI_Grid_SelectCell(GridReg, g_idx + 1, 1);

    g_solicitar_redesenho = true;
}

static int recarregar_regs(const char* campo, const char* valor) {
    g_nregs = 0; g_idx = -1;
    static char out[4096];
    int n = sys_banco_select(AGENDA_BANCO, AGENDA_TABELA, campo, valor, out, sizeof(out));
    if (n < 0) { preencher_grid(); return n; }

    char* p = out;
    while (p && *p && g_nregs < MAX_REG) {
        char* nl = strchr(p, '\n');
        if (nl) *nl = 0;
        RegAgenda* r = &g_regs[g_nregs];
        memset(r, 0, sizeof(*r));
        char* t = p; int idx = 0;
        while (t && *t && idx < 3) {
            char* bar = strchr(t, '|');
            if (bar) *bar = 0;
            char* eq = strchr(t, '=');
            const char* v = eq ? eq + 1 : t;
            while (*v == ' ') v++;
            char valbuf[64];
            s_copy(valbuf, sizeof(valbuf), v);
            trim_pontas(valbuf);
            {
                int k = 0;
                unsigned char uc;
                while ((uc = (unsigned char)valbuf[k]) != 0 &&
                       ((uc >= 0x20 && uc <= 0x7E) || uc >= 0x80)) k++;
                valbuf[k] = 0;
            }
            if (idx == 0)      s_copy(r->cod,   sizeof(r->cod),   valbuf);
            else if (idx == 1) s_copy(r->nome,  sizeof(r->nome),  valbuf);
            else               s_copy(r->texto, sizeof(r->texto), valbuf);
            idx++;
            t = bar ? bar + 1 : 0;
        }
        g_nregs++;
        p = nl ? nl + 1 : 0;
    }
    preencher_grid();
    return g_nregs;
}

/* ============================================================================
   NAVEGACAO
   ============================================================================ */
static void nav_label(void) {
    char b[96], n1[8], n2[8];
    itoa((uint64_t)(uint32_t)(g_idx + 1), n1, 10);
    itoa((uint64_t)(uint32_t)g_nregs, n2, 10);
    b[0] = '\0';
    s_cat(b, sizeof(b), "Registro ");
    s_cat(b, sizeof(b), n1);
    s_cat(b, sizeof(b), " de ");
    s_cat(b, sizeof(b), n2);
    Label_SetText(LabelNav, b);

    /* [NOVO v2.0] Contador separado, sempre visivel */
    char info[96];
    info[0] = '\0';
    s_cat(info, sizeof(info), n2);
    s_cat(info, sizeof(info), " registro(s) na consulta");
    Label_SetText(LabelInfo, info);
}

static void carregar_idx(int i) {
    if (i < 0 || i >= g_nregs) return;
    g_idx = i;
    GUI_Edit_SetText(EditCodigo, g_regs[i].cod);
    GUI_Edit_SetText(EditNome,   g_regs[i].nome);
    GUI_Edit_SetText(EditTexto,  g_regs[i].texto);
    nav_label();
    preencher_grid();          /* atualiza o marcador ">" */
    g_solicitar_redesenho = true;
}

static void Limpar_Campos(void) {
    GUI_Edit_SetText(EditCodigo, "");
    GUI_Edit_SetText(EditNome,   "");
    GUI_Edit_SetText(EditTexto,  "");
    g_idx = -1;
    nav_label();
    preencher_grid();
}

static void Nav_Volta(void) {
    if (g_nregs == 0) { log_line("Nenhum registro para navegar."); return; }
    int i = (g_idx < 0) ? 0 : g_idx - 1;
    if (i < 0) i = 0;
    carregar_idx(i);
}

static void Nav_Prox(void) {
    if (g_nregs == 0) { log_line("Nenhum registro para navegar."); return; }
    int i = (g_idx < 0) ? 0 : g_idx + 1;
    if (i > g_nregs - 1) i = g_nregs - 1;
    carregar_idx(i);
}

/* ============================================================================
   OPERACOES CRUD
   ============================================================================ */
static void Op_Add(void) {
    char nome_l[24], texto_l[24];
    san_txt(nome_l, GUI_Edit_GetText(EditNome),  sizeof(nome_l));
    san_txt(texto_l, GUI_Edit_GetText(EditTexto), sizeof(texto_l));
    if (!nome_l[0]) { log_line("Informe o NOME para adicionar."); return; }

    char valores[128];
    valores[0] = '\0';
    s_cat(valores, sizeof(valores), "0|");
    s_cat(valores, sizeof(valores), nome_l);
    s_cat(valores, sizeof(valores), "|");
    s_cat(valores, sizeof(valores), texto_l);

    int rc = sys_banco_insert(AGENDA_BANCO, AGENDA_TABELA, valores);
    if (rc == BCO_OK) {
        log_line("Registro cadastrado com sucesso.");
        recarregar_regs(0, 0);
        Limpar_Campos();
        Focus_Set(EditNome);
    } else if (rc == BCO_ERR_NOTFOUND) {
        log_line("Tabela nao encontrada - crie banco/tabela no STUDIO CREATE.");
    } else if (rc == BCO_ERR_FULL) {
        log_line("Tabela cheia (limite de 32KB).");
    } else {
        log_line("Erro ao cadastrar registro.");
    }
}

static void Op_Alt(void) {
    char cod[16];
    s_copy(cod, sizeof(cod), GUI_Edit_GetText(EditCodigo));
    trim_pontas(cod);
    if (!cod[0]) { log_line("Informe o CODIGO (PK) para alterar."); return; }

    char nome_l[24], texto_l[24];
    san_txt(nome_l, GUI_Edit_GetText(EditNome),  sizeof(nome_l));
    san_txt(texto_l, GUI_Edit_GetText(EditTexto), sizeof(texto_l));

    char valores[128];
    valores[0] = '\0';
    s_cat(valores, sizeof(valores), "0|");
    s_cat(valores, sizeof(valores), nome_l);
    s_cat(valores, sizeof(valores), "|");
    s_cat(valores, sizeof(valores), texto_l);

    int rc = sys_banco_update(AGENDA_BANCO, AGENDA_TABELA, cod, valores);
    if (rc == 1) {
        log_line("Registro alterado com sucesso.");
        int pos = g_idx;
        recarregar_regs(0, 0);
        if (pos >= g_nregs) pos = g_nregs - 1;
        if (pos >= 0) carregar_idx(pos);
    } else if (rc == BCO_ERR_NOTFOUND) {
        log_line("Codigo nao encontrado para alterar.");
    } else {
        log_line("Erro ao alterar registro.");
    }
}

static void Op_Del(void) {
    char cod[16];
    s_copy(cod, sizeof(cod), GUI_Edit_GetText(EditCodigo));
    trim_pontas(cod);
    if (!cod[0]) { log_line("Informe o CODIGO (PK) para deletar."); return; }

    int rc = sys_banco_delete(AGENDA_BANCO, AGENDA_TABELA, cod);
    if (rc == 1) {
        log_line("Registro deletado com sucesso.");
        recarregar_regs(0, 0);
        Limpar_Campos();
        Focus_Set(EditNome);
    } else if (rc == BCO_ERR_NOTFOUND) {
        log_line("Codigo nao encontrado para deletar.");
    } else {
        log_line("Erro ao deletar registro.");
    }
}

static void Op_Pesq(void) {
    char codt[16], nomet[24];
    s_copy(codt,  sizeof(codt),  GUI_Edit_GetText(EditCodigo));
    s_copy(nomet, sizeof(nomet), GUI_Edit_GetText(EditNome));
    trim_pontas(codt);
    trim_pontas(nomet);

    const char* fc = 0; const char* fv = 0;
    if (codt[0])       { fc = AGENDA_CAMPO_COD;  fv = codt;  }
    else if (nomet[0]) { fc = AGENDA_CAMPO_NOME; fv = nomet; }

    int n = recarregar_regs(fc, fv);
    if (n < 0)       log_line("Pesquisa falhou: tabela nao encontrada.");
    else if (n == 0) { log_line("Pesquisa concluida: nenhum registro encontrado."); nav_label(); }
    else {
        char b[64], num[8];
        itoa((uint64_t)(uint32_t)n, num, 10);
        b[0] = '\0';
        s_cat(b, sizeof(b), "Pesquisa concluida: ");
        s_cat(b, sizeof(b), num);
        s_cat(b, sizeof(b), " registro(s).");
        log_line(b);
        carregar_idx(0);
    }
}

static void Op_Reload(void) {
    int n = recarregar_regs(0, 0);
    nav_label();
    if (n < 0) log_line("Recarregar: tabela nao encontrada.");
    else {
        char b[64], num[8];
        itoa((uint64_t)(uint32_t)n, num, 10);
        b[0] = '\0';
        s_cat(b, sizeof(b), "Recarregado: ");
        s_cat(b, sizeof(b), num);
        s_cat(b, sizeof(b), " registro(s).");
        log_line(b);
        if (n > 0) carregar_idx(0);
    }
}

/* ---------------- callbacks ---------------- */
void OnBtnAddClick(void* s)    { (void)s; Op_Add(); }
void OnBtnAltClick(void* s)    { (void)s; Op_Alt(); }
void OnBtnDelClick(void* s)    { (void)s; Op_Del(); }
void OnBtnPesqClick(void* s)   { (void)s; Op_Pesq(); }
void OnBtnVoltaClick(void* s)  { (void)s; Nav_Volta(); }
void OnBtnProxClick(void* s)   { (void)s; Nav_Prox(); }
void OnBtnReloadClick(void* s) { (void)s; Op_Reload(); }

void OnBtnLimparClick(void* s) {
    (void)s;
    Limpar_Campos();
    GUI_Memo_Clear(MemoLog);
    recarregar_regs(0, 0);
    nav_label();
    log_line("Campos e log limpos.");
    Focus_Set(EditNome);
}

/* [NOVO v2.0] Clique numa linha da grade carrega o registro.
   O motor do StringGrid entrega o indice da linha (0 = cabecalho). */
static void OnGridClick(void* sender, int row) {
    (void)sender;
    if (row <= 0) return;              /* cabecalho */
    int i = row - 1;
    if (i >= 0 && i < g_nregs) {
        carregar_idx(i);
        Focus_Set(EditNome);           /* pronto para editar */
    }
}

/* ============================================================================
   TECLADO
   ============================================================================ */
static bool Handle_App_Key(char key) {
    if (key == 0) return false;
    unsigned char k = (unsigned char)key;

    if (k == K_F5) { Op_Reload(); return true; }

    /* Insert adiciona de qualquer lugar */
    if (k == K_INSERT) { Op_Add(); return true; }

    /* Del so deleta se NAO estiver editando texto (senao apaga caractere) */
    if (k == K_DELETE) {
        if (Focus_Is(EditCodigo) || Focus_Is(EditNome) ||
            Focus_Is(EditTexto)  || Focus_Is(MemoLog)) return false;
        Op_Del();
        return true;
    }

    /* PgUp/PgDn navegam os registros */
    if (k == K_PGUP) { Nav_Volta(); return true; }
    if (k == K_PGDN) { Nav_Prox();  return true; }

    /* Enter: no campo Texto grava (add ou alt conforme ter codigo) */
    if (k == 13 || k == 10) {
        if (Focus_Is(EditTexto) || Focus_Is(EditNome)) {
            char cod[16];
            s_copy(cod, sizeof(cod), GUI_Edit_GetText(EditCodigo));
            trim_pontas(cod);
            if (cod[0]) Op_Alt(); else Op_Add();
            return true;
        }
        if (Focus_Is(EditCodigo)) { Op_Pesq(); return true; }
        if (Focus_Is(GridReg)) {
            if (g_idx >= 0) Focus_Set(EditNome);
            return true;
        }
    }

    /* Esc limpa os campos (mas nao o log) */
    if (k == K_ESC) {
        if (Focus_Is(MemoLog)) return false;   /* Esc no memo: componente trata */
        Limpar_Campos();
        Focus_Set(EditNome);
        return true;
    }

    /* Setas na grade navegam registros */
    if (Focus_Is(GridReg)) {
        if (k == K_UP)   { Nav_Volta(); return true; }
        if (k == K_DOWN) { Nav_Prox();  return true; }
    }

    return false;
}

/* ---------------- feedback visual dos botoes ---------------- */
static TGUIControl* Botoes[8];
static int n_botoes = 0;

static void Reg(TGUIControl* b) { if (b && n_botoes < 8) Botoes[n_botoes++] = b; }

static void Buttons_Release(void) {
    for (int i = 0; i < n_botoes; i++)
        if (Botoes[i] && Botoes[i]->KernelHandle)
            gui_set_prop((void*)Botoes[i]->KernelHandle, PROP_STATE, 0);
}

static void Button_Press(TGUIControl* b) {
    if (b && b->KernelHandle) gui_set_prop((void*)b->KernelHandle, PROP_STATE, 2);
}

/* ============================================================================
   MAIN
   ============================================================================ */
int main(int argc, char* argv[]) {
    (void)argc; (void)argv;

    static int ultimo_x = 0, ultimo_y = 0;
    static int mouse_hold_timer = 0;
    static int click_cooldown = 0, click_quiet = CLICK_QUIET, mouse_down = 0;
    static bool primeiro_desenho = true;
    static bool ultimo_estado_foco = false;

    graphics_init_app(WIN_W, WIN_H);
    wm_init();
    my_app_slot = OS_IPC_RegisterApp("Agenda LBF", WIN_W, WIN_H);
    if (my_app_slot == -1) return -1;
    graphics_set_slot(my_app_slot);
    GUI_InitApplication(&MyApp, my_app_slot, "Agenda LBF v2.0", WIN_W, WIN_H);
    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_COLOR, 0xC0C0C0);

    /* --- Cabecalho --- */
    GUI_CreateLabel(&MyApp, 10, 40, "BANCO: CADASTRO | TABELA: CLIENTES");
    LabelInfo = GUI_CreateLabel(&MyApp, 400, 40, "0 registro(s)");

    /* --- Campos: 3 colunas que cabem em 700px --- */
    GUI_CreateLabel(&MyApp, 10,  68, "CODIGO");
    GUI_CreateLabel(&MyApp, 90,  68, "NOME");
    GUI_CreateLabel(&MyApp, 340, 68, "TEXTO");
    EditCodigo = GUI_CreateEdit(&MyApp, 10,  84, 70,  25, "", NULL);
    EditNome   = GUI_CreateEdit(&MyApp, 90,  84, 240, 25, "", NULL);
    EditTexto  = GUI_CreateEdit(&MyApp, 340, 84, 350, 25, "", NULL);

    /* --- Linha de acoes CRUD --- */
    BtnAdd    = GUI_CreateButton(&MyApp, 10,  116, 110, 25, "ADICIONAR", OnBtnAddClick);
    BtnAlt    = GUI_CreateButton(&MyApp, 128, 116, 100, 25, "ALTERAR",   OnBtnAltClick);
    BtnDel    = GUI_CreateButton(&MyApp, 236, 116, 100, 25, "DELETAR",   OnBtnDelClick);
    BtnPesq   = GUI_CreateButton(&MyApp, 344, 116, 110, 25, "PESQUISAR", OnBtnPesqClick);
    BtnLimpar = GUI_CreateButton(&MyApp, 462, 116, 100, 25, "LIMPAR",    OnBtnLimparClick);
    BtnReload = GUI_CreateButton(&MyApp, 570, 116, 120, 25, "RECARREGAR", OnBtnReloadClick);

    /* --- Navegacao --- */
    BtnVolta = GUI_CreateButton(&MyApp, 10,  146, 110, 25, "<< VOLTA",   OnBtnVoltaClick);
    LabelNav = GUI_CreateLabel(&MyApp, 132, 150, "Registro 0 de 0");
    BtnProx  = GUI_CreateButton(&MyApp, 300, 146, 120, 25, "PROXIMO >>", OnBtnProxClick);
    GUI_CreateLabel(&MyApp, 432, 150, "Clique na grade carrega o registro");

    /* --- Grade: 4 colunas somando 660, cabe em 680 --- */
    GridReg = GUI_CreateStringGrid(&MyApp, 10, 178, 680, 190, 4, MAX_REG + 1);
    if (GridReg) {
        GUI_Grid_SetColWidth(GridReg, 0, 40);    /* [#]      */
        GUI_Grid_SetColWidth(GridReg, 1, 80);    /* [CODIGO] */
        GUI_Grid_SetColWidth(GridReg, 2, 260);   /* [NOME]   */
        GUI_Grid_SetColWidth(GridReg, 3, 260);   /* [TEXTO]  */
        GUI_Grid_SetCells(GridReg, 0, 0, "#");
        GUI_Grid_SetCells(GridReg, 1, 0, "CODIGO");
        GUI_Grid_SetCells(GridReg, 2, 0, "NOME");
        GUI_Grid_SetCells(GridReg, 3, 0, "TEXTO");
        GridReg->RowCount = 2;
        gui_set_prop((void*)GridReg->KernelHandle, PROP_STATE, (uint64_t)2);
        GUI_Grid_SetEnabled(GridReg, true);
        GUI_Grid_SetReadOnly(GridReg, true);
        GridReg->OnItemClick = OnGridClick;      /* [NOVO v2.0] */
    }

    /* --- Log --- */
    GUI_CreateLabel(&MyApp, 10, 374, "Log:");
    MemoLog = GUI_CreateMemo(&MyApp, 10, 392, 680, 130);
    if (MemoLog && MemoLog->KernelHandle)
        gui_set_prop((void*)MemoLog->KernelHandle, PROP_COLOR, 0xFFFFFF);

    GUI_CreateLabel(&MyApp, 10, 530,
        "F5 recarrega | Ins adiciona | Del deleta | PgUp/PgDn navega | Enter grava | Esc limpa");

    Reg(BtnAdd); Reg(BtnAlt); Reg(BtnDel); Reg(BtnPesq);
    Reg(BtnLimpar); Reg(BtnVolta); Reg(BtnProx); Reg(BtnReload);

    GUI_Memo_AddStr(MemoLog, "Agenda LBF v2.0 - conectada ao banco nativo.\n");
    GUI_Memo_AddStr(MemoLog, "Clique numa linha da grade para carregar o registro.\n");
    GUI_Memo_AddStr(MemoLog, "ADICIONAR: nome+texto | ALTERAR/DELETAR: codigo\n\n");

    Focus_Set(EditNome);

    verificar_schema();
    recarregar_regs(0, 0);
    nav_label();
    Flush_Grafico_Janela();

    while (1) {
        if (IPC_WINDOW_LIST[my_app_slot].is_active == 0) { Tratar_Fechamento_Software(); break; }

        bool euTenhoFoco = (IPC_CONTROL->active_focus_slot == my_app_slot);
        bool precisa_redesenhar = false;

        if (primeiro_desenho) { primeiro_desenho = false; precisa_redesenhar = true; }
        if (g_solicitar_redesenho) { g_solicitar_redesenho = false; precisa_redesenhar = true; }

        if (euTenhoFoco != ultimo_estado_foco) {
            ultimo_estado_foco = euTenhoFoco;
            if (MyApp.MainWindow) ((TForm*)MyApp.MainWindow)->ActiveFocus = euTenhoFoco;
            precisa_redesenhar = true;
        }

        /* [v2.0] Sem restauracao agressiva de foco */

        /* --- TECLADO --- */
        if (euTenhoFoco) {
            char key = Obter_Tecla_Entrada();
            if (key != 0) {
                if (!Handle_App_Key(key)) GUI_ProcessKeyboard(&MyApp, key);
                precisa_redesenhar = true;
            }
        }

        /* ================================================================
           MOUSE — dois caminhos (igual ao UART Lab):
           - Edits / MemoLog: TODO evento passa (arrasto de selecao)
           - Botoes / Combos / Grade: debounce de CLICK_COOLDOWN frames
           
           [FIX] O ComboBoxEx PRECISA do cooldown. Sem ele, os eventos
           repetidos do Explorer abrem e fecham o popup no mesmo clique.
           Release apos CLICK_QUIET frames sem evento nenhum.
           ================================================================ */
        if (click_cooldown > 0) click_cooldown--;

        if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
            IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
            click_quiet = 0;

            if (euTenhoFoco) {
                int rel_x = IPC_WINDOW_LIST[my_app_slot].local_click_x;
                int rel_y = IPC_WINDOW_LIST[my_app_slot].local_click_y;
                ultimo_x = rel_x; ultimo_y = rel_y;

                if (Clique_Em_Texto(rel_x, rel_y)) {
                    /* Sem timer: cada movimento alimenta o arrasto */
                    mouse_down = 1;
                    mouse_hold_timer = 0;
                    events_process_mouse(rel_x, rel_y, 1, 0);
                    if (GUI_ProcessMouseClick(&MyApp, rel_x, rel_y)) precisa_redesenhar = true;
                }
                else if (click_cooldown == 0) {
                    click_cooldown   = CLICK_COOLDOWN;
                    mouse_hold_timer = 3;
                    mouse_down = 1;

                    for (int i = 0; i < n_botoes; i++) {
                        if (dentro(Botoes[i], rel_x, rel_y)) {
                            gui_set_prop((void*)Botoes[i]->KernelHandle, PROP_STATE, 2);
                            break;
                        }
                    }

                    events_process_mouse(rel_x, rel_y, 1, 0);
                    if (GUI_ProcessMouseClick(&MyApp, rel_x, rel_y)) precisa_redesenhar = true;
                }
            }
        } else {
            if (click_quiet < CLICK_QUIET) click_quiet++;
        }

        if (mouse_hold_timer > 0) {
            mouse_hold_timer--;
            if (mouse_hold_timer == 0) { Buttons_Release(); precisa_redesenhar = true; }
        }

        if (click_quiet >= CLICK_QUIET && mouse_down) {
            events_process_mouse(ultimo_x, ultimo_y, 0, 0);
            GUI_MouseRelease(&MyApp);
            mouse_down = 0;
            precisa_redesenhar = true;
        }

        if (precisa_redesenhar) Flush_Grafico_Janela();
        sys_sleep(euTenhoFoco ? 16 : 32);
    }

    if (GridReg) { GUI_DestroyStringGrid(GridReg); GridReg = NULL; }
    sys_exit();
    return 0;
}
