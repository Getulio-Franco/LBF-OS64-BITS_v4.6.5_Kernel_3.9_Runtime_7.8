/* ============================================================================
   LBF STUDIO CREATE v2.3 - Designer DDL do BANCO NATIVO (Runtime_Banco)

   Correcao v2.3 (ComboBoxEx — clique nao vaza mais):
   O rastreio manual combo_popup_aberto desincronizava do estado real e o
   clique vazava para o botao embaixo da aba. Agora lemos o DroppedDown REAL
   dos combos e tratamos a aba aberta como overlay topmost:
     - Algum combo aberto? O clique e DELE. Chamamos so GUI_ProcessMouseClick
       (a Fase 0 do motor resolve: dentro seleciona, fora fecha). NAO chamamos
       events_process_mouse nem damos feedback de botao — era esse segundo
       caminho (motor do kernel) que acionava o botao embaixo.
     - Nenhum aberto: Edits/Memo recebem todo evento (arrasto); botoes e
       combos fechados usam debounce.
   O cooldown evita o abre-fecha no mesmo clique (Explorer reenvia o evento).

   Mantido da v2.2: loop com Flush+sleep, Handle_App_Key chamada, feedback
   via array Botoes[], uma so definicao de Clique_Em_Texto.

   Recursos: SPEC editavel, grade de campos, REMOVER/SOBE/DESCE, presets,
   PESQ./IMPORTAR, contador + aviso de PK, arrasto de selecao nos Edits/Memo.
============================================================================ */
#include "Runtime_sdk/sdk/libgui.h"
#include "../system/graphics.h"
#include "../gui/wm.h"
#include "../system/string.h"
#include "../system/liblib.h"
#include "../system/sysutils.h"
#include "Runtime_sdk/components/TOS_IPC.h"
#include "Runtime_Banco/lib_banco/libbanco.h"

void gui_draw_form(TForm* form);
void gui_render_form(TForm* form);
extern void events_process_mouse(int x, int y, int pressed, int button);
extern void* g_focused_control;

#define WIN_W 780
#define WIN_H 600

#define MAX_CAMPOS 24
#define SPEC_CAP   1024

#define K_UP      17
#define K_DOWN    18
#define K_DELETE  127
#define K_ESC     27
#define K_F5      133
#define K_INSERT  134

#define CLICK_COOLDOWN 8
#define CLICK_QUIET    3

int my_app_slot = -1;
TGUIEnvironment MyApp;

/* --- conexao --- */
static TGUIControl* EditBanco   = NULL;
static TGUIControl* EditTabela  = NULL;
static TGUIControl* BtnCriarDb  = NULL;
static TGUIControl* BtnCriarTab = NULL;

/* --- designer de campo --- */
static TGUIControl* EditCampo  = NULL;
static TGUIControl* EditTam    = NULL;
static TGUIControl* ComboTipo  = NULL;
static TGUIControl* ComboPK    = NULL;
static TGUIControl* ComboAI    = NULL;
static TGUIControl* ComboNU    = NULL;
static TGUIControl* BtnAddCampo = NULL;
static TGUIControl* BtnRemCampo = NULL;
static TGUIControl* BtnSobe     = NULL;
static TGUIControl* BtnDesce    = NULL;
static TGUIControl* BtnLimpaC   = NULL;

/* --- spec crua editavel --- */
static TGUIControl* EditSpec   = NULL;
static TGUIControl* BtnAplicar = NULL;

/* --- grade de campos --- */
static TGUIControl* GridCampos = NULL;
static TGUIControl* LblCount   = NULL;

/* --- consultas --- */
static TGUIControl* BtnPesqBanco  = NULL;
static TGUIControl* BtnPesqTab    = NULL;
static TGUIControl* BtnPesqCampos = NULL;
static TGUIControl* BtnPreset1    = NULL;
static TGUIControl* BtnPreset2    = NULL;

/* --- log --- */
static TGUIControl* MemoLog = NULL;

/* ============================================================================
   MODELO
   ============================================================================ */
typedef struct {
    char nome[24];
    char tipo[8];
    int  pk, ai, nu;
} CampoDef;

static CampoDef g_campos[MAX_CAMPOS];
static int  g_ncampos = 0;
static int  g_sel     = -1;
static char g_spec[SPEC_CAP];
static bool g_redraw  = false;

/* ---------------- helpers ---------------- */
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

static void Focus_Set(TGUIControl* c) {
    if (!c || !c->KernelHandle) return;
    MyApp.ActiveFocus = c;
    g_focused_control = (void*)c->KernelHandle;
    gui_set_prop((void*)c->KernelHandle, PROP_SET_FOCUS, 1);
}

static bool Focus_Is(TGUIControl* c) { return c && MyApp.ActiveFocus == c; }

static int dentro(TGUIControl* c, int x, int y) {
    return c && x >= c->Left && x < (c->Left + c->Width) &&
                y >= c->Top  && y < (c->Top + c->Height);
}

/* Campos de texto: recebem TODO evento (arrasto). Combos NAO entram aqui. */
static bool Clique_Em_Texto(int rx, int ry) {
    TGUIControl* alvos[] = { EditBanco, EditTabela, EditCampo, EditTam,
                             EditSpec, MemoLog };
    for (size_t i = 0; i < sizeof(alvos)/sizeof(alvos[0]); i++)
        if (dentro(alvos[i], rx, ry)) return true;
    return false;
}

/* [v2.3] Le o estado REAL: algum ComboBoxEx esta com a aba aberta? */
static bool Algum_Combo_Aberto(void) {
    if (ComboTipo && ComboTipo->DroppedDown) return true;
    if (ComboPK   && ComboPK->DroppedDown)   return true;
    if (ComboAI   && ComboAI->DroppedDown)   return true;
    if (ComboNU   && ComboNU->DroppedDown)   return true;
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
    g_redraw = true;
}

static void log_num(const char* label, int v) {
    char b[96], n[16];
    itoa((uint64_t)(uint32_t)v, n, 10);
    b[0] = '\0';
    s_cat(b, sizeof(b), label);
    s_cat(b, sizeof(b), n);
    log_line(b);
}

/* ============================================================================
   SPEC <-> LISTA
   ============================================================================ */
static void Montar_Spec(void) {
    g_spec[0] = '\0';
    for (int i = 0; i < g_ncampos; i++) {
        if (i > 0) s_cat(g_spec, sizeof(g_spec), ",");
        s_cat(g_spec, sizeof(g_spec), g_campos[i].nome);
        s_cat(g_spec, sizeof(g_spec), ":");
        s_cat(g_spec, sizeof(g_spec), g_campos[i].tipo);
        if (g_campos[i].pk) s_cat(g_spec, sizeof(g_spec), ":PK");
        if (g_campos[i].ai) s_cat(g_spec, sizeof(g_spec), ":AI");
        s_cat(g_spec, sizeof(g_spec), g_campos[i].nu ? ":NU" : ":NN");
    }
    if (EditSpec) GUI_Edit_SetText(EditSpec, g_spec);
}

static int Parse_Spec(const char* spec) {
    static char work[SPEC_CAP];
    s_copy(work, sizeof(work), spec);

    int n = 0;
    char* p = work;
    while (p && *p && n < MAX_CAMPOS) {
        char* virg = strchr(p, ',');
        if (virg) *virg = '\0';

        while (*p == ' ') p++;
        if (*p) {
            CampoDef c;
            memset(&c, 0, sizeof(c));
            c.nu = 0;

            char* dois = strchr(p, ':');
            if (dois) {
                int ln = (int)(dois - p);
                if (ln > 23) ln = 23;
                for (int i = 0; i < ln; i++) c.nome[i] = p[i];
                c.nome[ln] = '\0';

                char* resto = dois + 1;
                char* d2 = strchr(resto, ':');
                if (d2) *d2 = '\0';
                s_copy(c.tipo, sizeof(c.tipo), resto);

                char* flag = d2 ? d2 + 1 : NULL;
                while (flag && *flag) {
                    char* d3 = strchr(flag, ':');
                    if (d3) *d3 = '\0';
                    if (strcmp(flag, "PK") == 0) c.pk = 1;
                    else if (strcmp(flag, "AI") == 0) c.ai = 1;
                    else if (strcmp(flag, "NU") == 0) c.nu = 1;
                    else if (strcmp(flag, "NN") == 0) c.nu = 0;
                    flag = d3 ? d3 + 1 : NULL;
                }

                if (c.nome[0] && c.tipo[0]) g_campos[n++] = c;
            }
        }
        p = virg ? virg + 1 : NULL;
    }
    g_ncampos = n;
    if (g_sel >= n) g_sel = n - 1;
    return n;
}

static void Atualizar_Grade(void) {
    if (!GridCampos) return;

    int total = g_ncampos + 1;
    if (total < 2) total = 2;
    GridCampos->RowCount = total;
    gui_set_prop((void*)GridCampos->KernelHandle, PROP_STATE, (uint64_t)total);

    for (int r = 1; r < total; r++)
        for (int c = 0; c < 6; c++)
            GUI_Grid_SetCells(GridCampos, c, r, "");

    for (int i = 0; i < g_ncampos; i++) {
        char num[8];
        itoa((uint64_t)(uint32_t)(i + 1), num, 10);
        GUI_Grid_SetCells(GridCampos, 0, i + 1, num);
        GUI_Grid_SetCells(GridCampos, 1, i + 1, g_campos[i].nome);
        GUI_Grid_SetCells(GridCampos, 2, i + 1, g_campos[i].tipo);
        GUI_Grid_SetCells(GridCampos, 3, i + 1, g_campos[i].pk ? "PK" : "-");
        GUI_Grid_SetCells(GridCampos, 4, i + 1, g_campos[i].ai ? "SIM" : "-");
        GUI_Grid_SetCells(GridCampos, 5, i + 1, g_campos[i].nu ? "NULL" : "NOT-NULL");
    }

    if (g_sel >= 0 && g_sel < g_ncampos)
        GUI_Grid_SelectCell(GridCampos, g_sel + 1, 1);

    int tem_pk = 0;
    for (int i = 0; i < g_ncampos; i++) if (g_campos[i].pk) tem_pk = 1;

    char info[96], n1[8];
    itoa((uint64_t)(uint32_t)g_ncampos, n1, 10);
    info[0] = '\0';
    s_cat(info, sizeof(info), n1);
    s_cat(info, sizeof(info), " campo(s)");
    if (g_ncampos > 0 && !tem_pk) s_cat(info, sizeof(info), "  [SEM PK!]");
    Label_SetText(LblCount, info);

    g_redraw = true;
}

static void Refresh_Tudo(void) {
    Montar_Spec();
    Atualizar_Grade();
}

/* ============================================================================
   DESIGNER
   ============================================================================ */
static void tipo_map(const char* tipo, int tam, char* out, int cap) {
    char c = tipo ? tipo[0] : 'i';
    if (c == 'i' || c == 'I') {
        if (tam == 1)      s_copy(out, cap, "I1");
        else if (tam == 2) s_copy(out, cap, "I2");
        else               s_copy(out, cap, "I4");
    } else {
        if (tam < 1) tam = 15;
        char n[8];
        itoa((uint64_t)(uint32_t)tam, n, 10);
        out[0] = '\0';
        s_cat(out, cap, "C");
        s_cat(out, cap, n);
    }
}

static int combo1(TGUIControl* c) {
    const char* t = GUI_ComboBoxEx_GetText(c);
    return (t && t[0] == '1') ? 1 : 0;
}

static void Op_AddCampo(void) {
    if (g_ncampos >= MAX_CAMPOS) { log_line("Limite de 24 campos atingido."); return; }

    char nome[24];
    s_copy(nome, sizeof(nome), edit_text(EditCampo));
    while (nome[0] == ' ') { char* p = nome; while (*p) { *p = *(p+1); p++; } }
    if (!nome[0]) { log_line("Nome do campo vazio!"); return; }

    for (int i = 0; i < g_ncampos; i++) {
        if (strcmp(g_campos[i].nome, nome) == 0) {
            log_line("Ja existe um campo com esse nome.");
            return;
        }
    }

    for (char* p = nome; *p; p++) {
        if (*p == '|' || *p == ',' || *p == ':' || *p == ' ') {
            log_line("Nome nao pode ter espaco, virgula, ':' ou '|'.");
            return;
        }
    }

    int tam = atoi(edit_text(EditTam));
    if (tam < 0) tam = 0;

    CampoDef c;
    memset(&c, 0, sizeof(c));
    s_copy(c.nome, sizeof(c.nome), nome);
    tipo_map(GUI_ComboBoxEx_GetText(ComboTipo), tam, c.tipo, sizeof(c.tipo));
    c.pk = combo1(ComboPK);
    c.ai = combo1(ComboAI);
    c.nu = combo1(ComboNU);

    if (c.ai && (c.tipo[0] != 'I')) {
        log_line("AUTOINCREMENT so em campo inteiro. Ignorando AI.");
        c.ai = 0;
    }

    g_campos[g_ncampos] = c;
    g_ncampos++;
    g_sel = g_ncampos - 1;

    char l[128];
    l[0] = '\0';
    s_cat(l, sizeof(l), "campo adicionado: ");
    s_cat(l, sizeof(l), c.nome);
    s_cat(l, sizeof(l), " : ");
    s_cat(l, sizeof(l), c.tipo);
    log_line(l);

    Refresh_Tudo();
    GUI_Edit_SetText(EditCampo, "");
    Focus_Set(EditCampo);
}

static void Op_RemCampo(void) {
    if (g_sel < 0 || g_sel >= g_ncampos) { log_line("Selecione um campo na grade."); return; }

    char l[96];
    l[0] = '\0';
    s_cat(l, sizeof(l), "removido: ");
    s_cat(l, sizeof(l), g_campos[g_sel].nome);
    log_line(l);

    for (int i = g_sel; i < g_ncampos - 1; i++) g_campos[i] = g_campos[i + 1];
    g_ncampos--;
    if (g_sel >= g_ncampos) g_sel = g_ncampos - 1;
    Refresh_Tudo();
}

static void Op_Mover(int delta) {
    if (g_sel < 0 || g_sel >= g_ncampos) { log_line("Selecione um campo na grade."); return; }
    int novo = g_sel + delta;
    if (novo < 0 || novo >= g_ncampos) return;
    CampoDef t = g_campos[g_sel];
    g_campos[g_sel] = g_campos[novo];
    g_campos[novo] = t;
    g_sel = novo;
    Refresh_Tudo();
}

static void Op_LimparCampos(void) {
    g_ncampos = 0;
    g_sel = -1;
    Refresh_Tudo();
    log_line("Designer limpo.");
}

static void Op_AplicarSpec(void) {
    char buf[SPEC_CAP];
    s_copy(buf, sizeof(buf), edit_text(EditSpec));
    if (!buf[0]) { Op_LimparCampos(); return; }
    int n = Parse_Spec(buf);
    Refresh_Tudo();
    char l[80], num[8];
    itoa((uint64_t)(uint32_t)n, num, 10);
    l[0] = '\0';
    s_cat(l, sizeof(l), "spec aplicada: ");
    s_cat(l, sizeof(l), num);
    s_cat(l, sizeof(l), " campo(s) reconhecidos.");
    log_line(l);
}

static void Carregar_Campo(int i) {
    if (i < 0 || i >= g_ncampos) return;
    g_sel = i;
    GUI_Edit_SetText(EditCampo, g_campos[i].nome);

    char tam[8];
    if (g_campos[i].tipo[0] == 'I') {
        tam[0] = g_campos[i].tipo[1]; tam[1] = '\0';
    } else {
        s_copy(tam, sizeof(tam), g_campos[i].tipo + 1);
    }
    GUI_Edit_SetText(EditTam, tam);

    GUI_ComboBoxEx_SetIndex(ComboTipo, (g_campos[i].tipo[0] == 'I') ? 0 : 1);
    GUI_ComboBoxEx_SetIndex(ComboPK, g_campos[i].pk ? 1 : 0);
    GUI_ComboBoxEx_SetIndex(ComboAI, g_campos[i].ai ? 1 : 0);
    GUI_ComboBoxEx_SetIndex(ComboNU, g_campos[i].nu ? 1 : 0);

    Atualizar_Grade();
}

/* ============================================================================
   DDL
   ============================================================================ */
static void Op_CriarDb(void) {
    char banco[64];
    s_copy(banco, sizeof(banco), edit_text(EditBanco));
    if (!banco[0]) { log_line("Nome do banco vazio!"); return; }

    int rc = sys_banco_create_db(banco);
    log_num("create_db rc = ", rc);
    if (rc == BCO_OK) log_line("BANCO criado no disco (.CAT).");
    else if (rc == BCO_ERR_EXISTS) log_line("Banco ja existe - pode prosseguir.");
    else log_line("Erro ao criar banco.");
}

static void Op_CriarTab(void) {
    char banco[64], tabela[64];
    s_copy(banco,  sizeof(banco),  edit_text(EditBanco));
    s_copy(tabela, sizeof(tabela), edit_text(EditTabela));
    if (!banco[0] || !tabela[0]) { log_line("Banco/tabela vazios!"); return; }
    if (g_ncampos == 0) { log_line("Adicione campos antes (+ CAMPO)!"); return; }

    int tem_pk = 0;
    for (int i = 0; i < g_ncampos; i++) if (g_campos[i].pk) tem_pk = 1;
    if (!tem_pk) log_line("AVISO: nenhum campo marcado PK. Marque um antes de criar.");

    Montar_Spec();
    int rc = sys_banco_create_table(banco, tabela, g_spec);
    log_num("create_table rc = ", rc);
    if (rc == BCO_OK) {
        log_line("TABELA criada com os campos do designer.");
        log_line("spec gravada:");
        log_line(g_spec);
        Op_LimparCampos();
    } else if (rc == BCO_ERR_EXISTS) log_line("Tabela ja existe - nada foi alterado.");
    else if (rc == BCO_ERR_PARSE) log_line("Spec invalida - revise os campos.");
    else log_line("Erro ao criar tabela.");
}

/* ============================================================================
   CONSULTAS
   ============================================================================ */
static void Op_PesqBanco(void) {
    char banco[64];
    s_copy(banco, sizeof(banco), edit_text(EditBanco));
    if (!banco[0]) { log_line("Nome do banco vazio!"); return; }
    static char out[1024];
    int rc = sys_banco_list_tables(banco, out, sizeof(out));
    log_num("list_tables rc = ", rc);
    if (rc == BCO_OK) { log_line("Tabelas do banco:"); log_line(out[0] ? out : "(nenhuma tabela)"); }
    else log_line("Banco nao encontrado.");
}

static void Op_PesqTab(void) {
    char banco[64], tabela[64];
    s_copy(banco,  sizeof(banco),  edit_text(EditBanco));
    s_copy(tabela, sizeof(tabela), edit_text(EditTabela));
    if (!banco[0] || !tabela[0]) { log_line("Banco/tabela vazios!"); return; }
    static char out[1024];
    int rc = sys_banco_list_fields(banco, tabela, out, sizeof(out));
    log_num("list_fields rc = ", rc);
    if (rc == BCO_OK) { log_line("Campos da tabela:"); log_line(out[0] ? out : "(sem campos)"); }
    else log_line("Tabela nao encontrada.");
}

static void Op_PesqCampos(void) {
    char banco[64], tabela[64];
    s_copy(banco,  sizeof(banco),  edit_text(EditBanco));
    s_copy(tabela, sizeof(tabela), edit_text(EditTabela));
    if (!banco[0] || !tabela[0]) { log_line("Banco/tabela vazios!"); return; }

    char hdr[160];
    hdr[0] = '\0';
    s_cat(hdr, sizeof(hdr), "BANCO: ");
    s_cat(hdr, sizeof(hdr), banco);
    s_cat(hdr, sizeof(hdr), " | TABELA: ");
    s_cat(hdr, sizeof(hdr), tabela);
    log_line("--- CAMPOS DA TABELA ---");
    log_line(hdr);

    static char raw[1024];
    int rc = sys_banco_list_fields(banco, tabela, raw, sizeof(raw));
    if (rc != BCO_OK) { log_line("Tabela nao encontrada neste banco."); return; }

    int n = 0;
    char* p = raw;
    while (*p) {
        char* bar = p;
        while (*bar && *bar != '|') bar++;
        if (bar > p) {
            char frag[96];
            int len = (int)(bar - p);
            if (len > 95) len = 95;
            memcpy(frag, p, len); frag[len] = 0;
            char* q = frag; while (*q == ' ') q++;
            if (*q) {
                char line[128], num[8];
                itoa((uint64_t)(uint32_t)(n + 1), num, 10);
                strcpy(line, "CAMPO "); strcat(line, num); strcat(line, ": ");
                strncat(line, q, sizeof(line) - strlen(line) - 1);
                log_line(line);
                n++;
            }
        }
        if (*bar == 0) break;
        p = bar + 1;
    }

    char cnt[64], num2[8];
    itoa((uint64_t)(uint32_t)n, num2, 10);
    strcpy(cnt, "total de campos: "); strcat(cnt, num2);
    log_line(cnt);
    log_num("registros vivos = ", sys_banco_count(banco, tabela));

    static char csv[1024];
    s_copy(csv, sizeof(csv), raw);
    for (char* q = csv; *q; q++) if (*q == '|') *q = ',';
    int imp = Parse_Spec(csv);
    if (imp > 0) {
        Refresh_Tudo();
        log_line("(esquema importado para o designer - edite e recrie se quiser)");
    }
}

static void Op_Preset(const char* spec, const char* nome_tabela) {
    Parse_Spec(spec);
    GUI_Edit_SetText(EditTabela, nome_tabela);
    g_sel = (g_ncampos > 0) ? 0 : -1;
    Refresh_Tudo();
    char l[96];
    l[0] = '\0';
    s_cat(l, sizeof(l), "preset carregado: ");
    s_cat(l, sizeof(l), nome_tabela);
    log_line(l);
}

/* ---------------- callbacks ---------------- */
static void OnCriarDb(void* s)   { (void)s; Op_CriarDb(); }
static void OnCriarTab(void* s)  { (void)s; Op_CriarTab(); }
static void OnAddCampo(void* s)  { (void)s; Op_AddCampo(); }
static void OnRemCampo(void* s)  { (void)s; Op_RemCampo(); }
static void OnSobe(void* s)      { (void)s; Op_Mover(-1); }
static void OnDesce(void* s)     { (void)s; Op_Mover(+1); }
static void OnLimpaC(void* s)    { (void)s; Op_LimparCampos(); }
static void OnAplicar(void* s)   { (void)s; Op_AplicarSpec(); }
static void OnPesqBanco(void* s) { (void)s; Op_PesqBanco(); }
static void OnPesqTab(void* s)   { (void)s; Op_PesqTab(); }
static void OnPesqCampos(void* s){ (void)s; Op_PesqCampos(); }
static void OnComboNoop(void* s) { (void)s; }

static void OnPreset1(void* s) {
    (void)s;
    Op_Preset("codigo:I4:PK:AI,nome:C40:NN,valor:I4:NU", "PRODUTOS");
}
static void OnPreset2(void* s) {
    (void)s;
    Op_Preset("id:I4:PK:AI,data:C10:NN,descricao:C60:NN,pago:I1:NU", "CONTAS");
}

static void OnGridClick(void* sender, int row) {
    (void)sender;
    if (row <= 0) return;
    int i = row - 1;
    if (i >= 0 && i < g_ncampos) Carregar_Campo(i);
}

/* ============================================================================
   TECLADO
   ============================================================================ */
static bool Handle_App_Key(char key) {
    if (key == 0) return false;
    unsigned char k = (unsigned char)key;

    /* Esc: deixa o GUI_ProcessKeyboard fechar a aba do combo */
    if (k == K_ESC) return false;

    if (k == K_F5) { Op_PesqCampos(); return true; }
    if (k == K_INSERT) { Op_AddCampo(); return true; }

    if (k == K_DELETE) {
        if (Focus_Is(EditCampo) || Focus_Is(EditTam) || Focus_Is(EditSpec) ||
            Focus_Is(EditBanco) || Focus_Is(EditTabela) || Focus_Is(MemoLog)) return false;
        Op_RemCampo();
        return true;
    }

    if (k == 13 || k == 10) {
        if (Focus_Is(EditCampo) || Focus_Is(EditTam)) { Op_AddCampo(); return true; }
        if (Focus_Is(EditSpec))  { Op_AplicarSpec(); return true; }
        if (Focus_Is(EditBanco)) { Op_CriarDb(); return true; }
        if (Focus_Is(EditTabela)){ Op_CriarTab(); return true; }
        if (Focus_Is(GridCampos)) {
            if (g_sel >= 0) Focus_Set(EditCampo);
            return true;
        }
        if (Focus_Is(MemoLog)) return false;
    }

    if (Focus_Is(GridCampos)) {
        if (k == K_UP)   { if (g_sel > 0) Carregar_Campo(g_sel - 1); return true; }
        if (k == K_DOWN) { if (g_sel < g_ncampos - 1) Carregar_Campo(g_sel + 1); return true; }
    }

    return false;
}

/* ---------------- feedback dos botoes ---------------- */
static TGUIControl* Botoes[16];
static int n_botoes = 0;

static void Reg(TGUIControl* b) { if (b && n_botoes < 16) Botoes[n_botoes++] = b; }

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
   MAIN
   ============================================================================ */
int main(int argc, char* argv[]) {
    (void)argc; (void)argv;

    static int ultimo_x = 0, ultimo_y = 0;
    static int mouse_hold_timer = 0;
    static int click_cooldown = 0, click_quiet = CLICK_QUIET, mouse_down = 0;
    static bool combo_consumiu = false;   /* clique atual foi da aba */
    static bool primeiro_desenho = true;
    static bool ultimo_estado_foco = false;

    g_ncampos = 0; g_sel = -1; g_spec[0] = '\0';

    graphics_init_app(WIN_W, WIN_H);
    wm_init();
    my_app_slot = OS_IPC_RegisterApp("LBF Studio Create", WIN_W, WIN_H);
    if (my_app_slot == -1) return -1;
    graphics_set_slot(my_app_slot);
    GUI_InitApplication(&MyApp, my_app_slot, "LBF Studio Create v2.3", WIN_W, WIN_H);
    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_COLOR, 0xC0C0C0);

    /* --- Linha 1: banco + tabela (y=38) --- */
    GUI_CreateLabel(&MyApp, 10, 42, "Banco:");
    EditBanco  = GUI_CreateEdit(&MyApp, 60, 38, 130, 25, "MERCADO", NULL);
    BtnCriarDb = GUI_CreateButton(&MyApp, 198, 38, 125, 25, "CRIAR BANCO", OnCriarDb);
    GUI_CreateLabel(&MyApp, 336, 42, "Tabela:");
    EditTabela  = GUI_CreateEdit(&MyApp, 390, 38, 140, 25, "CLIENTES", NULL);
    BtnCriarTab = GUI_CreateButton(&MyApp, 538, 38, 135, 25, "CRIAR TABELA", OnCriarTab);

    /* --- Linha 2: designer (labels y=72, campos y=88) --- */
    GUI_CreateLabel(&MyApp, 10,  72, "CAMPO");
    GUI_CreateLabel(&MyApp, 150, 72, "TAM");
    GUI_CreateLabel(&MyApp, 200, 72, "TIPO");
    GUI_CreateLabel(&MyApp, 288, 72, "PK");
    GUI_CreateLabel(&MyApp, 348, 72, "AI");
    GUI_CreateLabel(&MyApp, 408, 72, "NULO");

    EditCampo = GUI_CreateEdit(&MyApp, 10,  88, 132, 25, "codigo", NULL);
    EditTam   = GUI_CreateEdit(&MyApp, 150, 88, 42,  25, "4", NULL);

    ComboTipo = GUI_CreateComboBoxEx(&MyApp, 200, 88, 76, 22, OnComboNoop);
    GUI_ComboBoxEx_AddItem(ComboTipo, "int");
    GUI_ComboBoxEx_AddItem(ComboTipo, "text");
    GUI_ComboBoxEx_SetIndex(ComboTipo, 0);

    ComboPK = GUI_CreateComboBoxEx(&MyApp, 288, 88, 48, 22, OnComboNoop);
    GUI_ComboBoxEx_AddItem(ComboPK, "0");
    GUI_ComboBoxEx_AddItem(ComboPK, "1");
    GUI_ComboBoxEx_SetIndex(ComboPK, 1);

    ComboAI = GUI_CreateComboBoxEx(&MyApp, 348, 88, 48, 22, OnComboNoop);
    GUI_ComboBoxEx_AddItem(ComboAI, "0");
    GUI_ComboBoxEx_AddItem(ComboAI, "1");
    GUI_ComboBoxEx_SetIndex(ComboAI, 1);

    ComboNU = GUI_CreateComboBoxEx(&MyApp, 408, 88, 48, 22, OnComboNoop);
    GUI_ComboBoxEx_AddItem(ComboNU, "0");
    GUI_ComboBoxEx_AddItem(ComboNU, "1");
    GUI_ComboBoxEx_SetIndex(ComboNU, 0);

    BtnAddCampo = GUI_CreateButton(&MyApp, 480, 88, 94, 25, "+ CAMPO", OnAddCampo);
    BtnRemCampo = GUI_CreateButton(&MyApp, 582, 88, 94, 25, "- CAMPO", OnRemCampo);
    BtnLimpaC   = GUI_CreateButton(&MyApp, 684, 88, 86, 25, "LIMPAR",  OnLimpaC);

    /* --- Linha 3: reorder + presets (y=126) --- */
    BtnSobe    = GUI_CreateButton(&MyApp, 10,  126, 90, 24, "SOBE",     OnSobe);
    BtnDesce   = GUI_CreateButton(&MyApp, 108, 126, 90, 24, "DESCE",    OnDesce);
    BtnPreset1 = GUI_CreateButton(&MyApp, 214, 126, 120, 24, "PRODUTOS", OnPreset1);
    BtnPreset2 = GUI_CreateButton(&MyApp, 342, 126, 110, 24, "CONTAS",   OnPreset2);
    LblCount   = GUI_CreateLabel(&MyApp, 470, 130, "0 campo(s)");

    /* --- Grade (y=156, altura 122) --- */
    GridCampos = GUI_CreateStringGrid(&MyApp, 10, 156, 760, 122, 6, MAX_CAMPOS + 1);
    if (GridCampos) {
        GUI_Grid_SetColWidth(GridCampos, 0, 34);
        GUI_Grid_SetColWidth(GridCampos, 1, 200);
        GUI_Grid_SetColWidth(GridCampos, 2, 80);
        GUI_Grid_SetColWidth(GridCampos, 3, 60);
        GUI_Grid_SetColWidth(GridCampos, 4, 70);
        GUI_Grid_SetColWidth(GridCampos, 5, 110);
        GUI_Grid_SetCells(GridCampos, 0, 0, "#");
        GUI_Grid_SetCells(GridCampos, 1, 0, "NOME");
        GUI_Grid_SetCells(GridCampos, 2, 0, "TIPO");
        GUI_Grid_SetCells(GridCampos, 3, 0, "PK");
        GUI_Grid_SetCells(GridCampos, 4, 0, "AUTO");
        GUI_Grid_SetCells(GridCampos, 5, 0, "NULO");
        GridCampos->RowCount = 2;
        gui_set_prop((void*)GridCampos->KernelHandle, PROP_STATE, (uint64_t)2);
        GUI_Grid_SetEnabled(GridCampos, true);
        GUI_Grid_SetReadOnly(GridCampos, true);
        GridCampos->OnItemClick = OnGridClick;
    }

    /* --- Spec editavel (y=286) --- */
    GUI_CreateLabel(&MyApp, 10, 290, "SPEC (editavel):");
    EditSpec   = GUI_CreateEdit(&MyApp, 120, 286, 540, 25, "", NULL);
    BtnAplicar = GUI_CreateButton(&MyApp, 668, 286, 102, 25, "APLICAR", OnAplicar);

    /* --- Consultas (y=318) --- */
    BtnPesqBanco  = GUI_CreateButton(&MyApp, 10,  318, 150, 25, "PESQ. BANCO",   OnPesqBanco);
    BtnPesqTab    = GUI_CreateButton(&MyApp, 168, 318, 160, 25, "PESQ. TABELAS", OnPesqTab);
    BtnPesqCampos = GUI_CreateButton(&MyApp, 336, 318, 190, 25, "PESQ./IMPORTAR", OnPesqCampos);
    GUI_CreateLabel(&MyApp, 540, 322, "F5 = pesquisar/importar esquema");

    /* --- Log (y=372, altura 190) --- */
    GUI_CreateLabel(&MyApp, 10, 354, "Log:");
    MemoLog = GUI_CreateMemo(&MyApp, 10, 372, 760, 190);
    if (MemoLog && MemoLog->KernelHandle)
        gui_set_prop((void*)MemoLog->KernelHandle, PROP_COLOR, 0xFFFFFF);

    GUI_CreateLabel(&MyApp, 10, 570,
        "Enter no campo adiciona | Ins adiciona | Del remove | Setas na grade navegam | Clique carrega");

    Reg(BtnCriarDb); Reg(BtnCriarTab); Reg(BtnAddCampo); Reg(BtnRemCampo);
    Reg(BtnLimpaC); Reg(BtnSobe); Reg(BtnDesce); Reg(BtnAplicar);
    Reg(BtnPesqBanco); Reg(BtnPesqTab); Reg(BtnPesqCampos);
    Reg(BtnPreset1); Reg(BtnPreset2);

    GUI_Memo_AddStr(MemoLog, "LBF Studio Create v2.3 pronto.\n");
    GUI_Memo_AddStr(MemoLog, "1) CRIAR BANCO  2) desenhe campos  3) CRIAR TABELA\n");
    GUI_Memo_AddStr(MemoLog, "A SPEC abaixo da grade e editavel: corrija e clique APLICAR.\n");
    GUI_Memo_AddStr(MemoLog, "PESQ./IMPORTAR traz o esquema de uma tabela existente.\n\n");

    Focus_Set(EditCampo);
    Refresh_Tudo();
    Flush_Grafico_Janela();

    while (1) {
        if (IPC_WINDOW_LIST[my_app_slot].is_active == 0) { Tratar_Fechamento_Software(); break; }

        bool euTenhoFoco = (IPC_CONTROL->active_focus_slot == my_app_slot);
        bool precisa_redesenhar = false;

        if (primeiro_desenho) { primeiro_desenho = false; precisa_redesenhar = true; }
        if (g_redraw) { g_redraw = false; precisa_redesenhar = true; }

        if (euTenhoFoco != ultimo_estado_foco) {
            ultimo_estado_foco = euTenhoFoco;
            if (MyApp.MainWindow) ((TForm*)MyApp.MainWindow)->ActiveFocus = euTenhoFoco;
            precisa_redesenhar = true;
        }

        /* --- TECLADO --- */
        if (euTenhoFoco) {
            char key = Obter_Tecla_Entrada();
            if (key != 0) {
                if (!Handle_App_Key(key)) GUI_ProcessKeyboard(&MyApp, key);
                precisa_redesenhar = true;
            }
        }

        /* ================================================================
           MOUSE — decisao por ESTADO REAL do combo:
           A) Algum combo ABERTO -> overlay topmost. So GUI_ProcessMouseClick
              (Fase 0 do motor: dentro seleciona, fora fecha). SEM
              events_process_mouse, SEM feedback de botao. Cooldown curto
              para o repeat do Explorer nao reabrir/fechar.
           B) Nenhum aberto + campo de texto -> todo evento (arrasto).
           C) Nenhum aberto + botao/combo fechado -> debounce normal.
           ================================================================ */
        if (click_cooldown > 0) click_cooldown--;

        if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
            IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
            click_quiet = 0;

            if (euTenhoFoco) {
                int rel_x = IPC_WINDOW_LIST[my_app_slot].local_click_x;
                int rel_y = IPC_WINDOW_LIST[my_app_slot].local_click_y;
                ultimo_x = rel_x; ultimo_y = rel_y;

                /* --- A: combo aberto consome o clique --- */
                if (Algum_Combo_Aberto()) {
                    if (click_cooldown == 0) {
                        click_cooldown   = CLICK_COOLDOWN;
                        combo_consumiu   = true;
                        mouse_down       = 1;
                        mouse_hold_timer = 0;
                        /* SO o roteador. Nada de events_process_mouse. */
                        if (GUI_ProcessMouseClick(&MyApp, rel_x, rel_y))
                            precisa_redesenhar = true;
                    }
                    /* durante o cooldown: ignora o repeat, aba continua dona */
                }
                /* --- B: campo de texto, arrasto --- */
                else if (Clique_Em_Texto(rel_x, rel_y)) {
                    combo_consumiu   = false;
                    mouse_down       = 1;
                    mouse_hold_timer = 0;
                    events_process_mouse(rel_x, rel_y, 1, 0);
                    if (GUI_ProcessMouseClick(&MyApp, rel_x, rel_y))
                        precisa_redesenhar = true;
                }
                /* --- C: botao ou combo fechado, debounce --- */
                else if (click_cooldown == 0) {
                    click_cooldown   = CLICK_COOLDOWN;
                    combo_consumiu   = false;
                    mouse_hold_timer = 3;
                    mouse_down       = 1;

                    for (int i = 0; i < n_botoes; i++) {
                        TGUIControl* b = Botoes[i];
                        if (dentro(b, rel_x, rel_y)) { Button_Press(b); break; }
                    }

                    events_process_mouse(rel_x, rel_y, 1, 0);
                    if (GUI_ProcessMouseClick(&MyApp, rel_x, rel_y))
                        precisa_redesenhar = true;
                }
            }
        } else {
            if (click_quiet < CLICK_QUIET) click_quiet++;
        }

        if (mouse_hold_timer > 0) {
            mouse_hold_timer--;
            if (mouse_hold_timer == 0) { Buttons_Release(); precisa_redesenhar = true; }
        }

        /* Release real: alguns frames SEM evento nenhum */
        if (click_quiet >= CLICK_QUIET && mouse_down) {
            if (!combo_consumiu)
                events_process_mouse(ultimo_x, ultimo_y, 0, 0);
            GUI_MouseRelease(&MyApp);
            mouse_down = 0;
            combo_consumiu = false;
            precisa_redesenhar = true;
        }

        if (precisa_redesenhar) Flush_Grafico_Janela();
        sys_sleep(euTenhoFoco ? 16 : 32);
    }

    if (GridCampos) { GUI_DestroyStringGrid(GridCampos); GridCampos = NULL; }
    sys_exit();
    return 0;
}
