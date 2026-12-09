/* ============================================================================
   STUDIO ALTER v2.0 - manutencao de tabelas existentes sem perder dados

   Correcoes sobre a v1.2:
   (1) Memos com fundo BRANCO. Estavam 0x000000 e o kernel desenha texto
       preto -> esquema e log ilegiveis.
   (2) gui_set_prop recebia o ponteiro SDK (TGUIControl*) em vez do
       KernelHandle. As propriedades nao chegavam ao kernel.
   (3) Guarda do combo por estado manual (combo_popup_aberto) substituida
       pela leitura do DroppedDown real + overlay topmost. Era esse padrao
       manual que vazava clique no Studio/Serial.
   (4) Mouse com tres caminhos: combo aberto (so roteador), campo de texto
       (todo evento, p/ arrasto), botao/grade (debounce). Release por quiet
       frames, nao por timer curto.

   Novidades:
   - GRADE de campos clicavel: selecionar preenche CAMPO/TAM/TIPO
     automaticamente. Nao precisa mais digitar o nome do campo.
   - DROP exige CONFIRMAR (dois cliques). Antes removia no primeiro clique.
   - Validacoes: nome vazio, nome duplicado, campo inexistente, PK/AI
     protegidos, tamanho invalido.
   - Contador de campos e registros vivos.
   - Barra de status em Label de verdade.
   - Log com sel./copia (Ctrl+C), memo rolavel.

   Toda alteracao grava <ARQ>.OLD antes (feito pelo sys_banco_alter_*).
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

/* ============================================================================
   [1] CONFIGURACAO
============================================================================ */

#define APP_TITLE   "Studio Alter v2.0"

#define WIN_W       780
#define WIN_H       600

#define MAX_CAMPOS  32
#define NAME_CAP    24
#define MSG_LEN     224

#define K_UP        17
#define K_DOWN      18
#define K_DELETE    127
#define K_ESC       27
#define K_F5        133

#define CLICK_COOLDOWN 8
#define CLICK_QUIET    3

/* Layout */
#define FY_CFG_LBL   40
#define FY_CFG       58
#define FY_GRID_LBL  92
#define FY_GRID      110
#define FY_ED_LBL    268
#define FY_ED        284
#define FY_ACT       318
#define FY_LOG_LBL   354
#define FY_LOG       372
#define FY_STAT      570

#define COR_JANELA  0xC0C0C0
#define COR_BRANCO  0xFFFFFF

int my_app_slot = -1;
TGUIEnvironment MyApp;

/* --- Componentes --- */
static TGUIControl* EditBanco   = NULL;
static TGUIControl* EditTabela  = NULL;
static TGUIControl* BtnCarregar = NULL;
static TGUIControl* GridCampos  = NULL;
static TGUIControl* LblInfo     = NULL;

static TGUIControl* EditCampo   = NULL;
static TGUIControl* EditNovo    = NULL;
static TGUIControl* EditTam     = NULL;
static TGUIControl* ComboTipo   = NULL;

static TGUIControl* BtnAdd      = NULL;
static TGUIControl* BtnRen      = NULL;
static TGUIControl* BtnResize   = NULL;
static TGUIControl* BtnDrop     = NULL;
static TGUIControl* BtnConfirmar= NULL;
static TGUIControl* BtnLimpar   = NULL;

static TGUIControl* MemoLog     = NULL;
static TGUIControl* LblStatus   = NULL;

/* ============================================================================
   [2] ESTADO
============================================================================ */

typedef struct {
    char nome[NAME_CAP];
    char tipo[8];      /* I1/I2/I4/Cnn */
    int  tam;          /* largura em bytes */
    bool pk, ai, nu;
    char raw[96];      /* fragmento original do list_fields */
} CampoInfo;

static CampoInfo g_campos[MAX_CAMPOS];
static int  g_ncampos = 0;
static int  g_sel     = -1;
static int  g_registros = 0;

/* DROP em dois passos */
static bool drop_armado = false;
static char drop_alvo[NAME_CAP] = "";

static char status_msg[MSG_LEN] = "Pronto.";

static void Flush_Grafico_Janela(void);
static void Recarregar(void);
static void Set_Status(const char* m);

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

static void num_cat(char* out, size_t n, uint32_t v) {
    char b[16];
    itoa((uint64_t)v, b, 10);
    s_cat(out, n, b);
}

static void Label_SetText(TGUIControl* lbl, const char* text) {
    if (!lbl || !lbl->KernelHandle || !text) return;
    gui_set_prop((void*)lbl->KernelHandle, PROP_CAPTION, (uintptr_t)text);
}

static const char* edit_text(TGUIControl* e) {
    const char* t = e ? GUI_Edit_GetText(e) : NULL;
    return t ? t : "";
}

static void Set_Status(const char* m) {
    s_copy(status_msg, sizeof(status_msg), m);
    Label_SetText(LblStatus, status_msg);
}

static int dentro(TGUIControl* c, int x, int y) {
    return c && x >= c->Left && x < (c->Left + c->Width) &&
                y >= c->Top  && y < (c->Top + c->Height);
}

/* Campos de texto: recebem TODO evento para o arrasto funcionar */
static bool Clique_Em_Texto(int rx, int ry) {
    TGUIControl* alvos[] = { EditBanco, EditTabela, EditCampo, EditNovo,
                             EditTam, MemoLog };
    for (size_t i = 0; i < sizeof(alvos)/sizeof(alvos[0]); i++)
        if (dentro(alvos[i], rx, ry)) return true;
    return false;
}

/* Estado REAL do combo, nao rastreio manual */
static bool Combo_Aberto(void) {
    return ComboTipo && ComboTipo->DroppedDown;
}

static void Focus_Set(TGUIControl* c) {
    if (!c || !c->KernelHandle) return;
    MyApp.ActiveFocus = c;
    g_focused_control = (void*)c->KernelHandle;
    gui_set_prop((void*)c->KernelHandle, PROP_SET_FOCUS, 1);
}

static bool Focus_Is(TGUIControl* c) { return c && MyApp.ActiveFocus == c; }

/* ============================================================================
   [4] LOG
============================================================================ */

static void log_line(const char* m) {
    char buf[MSG_LEN + 8];
    s_copy(buf, sizeof(buf), m);
    s_cat(buf, sizeof(buf), "\n");
    if (MemoLog) GUI_Memo_AddStr(MemoLog, buf);
    sys_debug(m);
}

static void log_num(const char* label, int v) {
    char b[MSG_LEN];
    s_copy(b, sizeof(b), label);
    num_cat(b, sizeof(b), (uint32_t)v);
    log_line(b);
}

/* ============================================================================
   [5] IPC / JANELA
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

/* ============================================================================
   [6] PARSE DO ESQUEMA
   
   sys_banco_list_fields devolve fragmentos separados por '|', cada um no
   formato NOME:TIPO[:PK][:AI][:NU|:NN]. Exemplo:
       codigo:I4:PK:AI|nome:C40:NN|valor:I4:NU
============================================================================ */

static void Parse_Tipo(const char* t, CampoInfo* c) {
    s_copy(c->tipo, sizeof(c->tipo), t);
    c->tam = 0;
    if (!t || !t[0]) return;
    if (t[0] == 'I' || t[0] == 'i') {
        c->tam = atoi(t + 1);
        if (c->tam <= 0) c->tam = 4;
    } else {
        c->tam = atoi(t + 1);
        if (c->tam <= 0) c->tam = 15;
    }
}

static int Parse_Esquema(const char* raw) {
    static char work[1024];
    s_copy(work, sizeof(work), raw);

    g_ncampos = 0;
    char* p = work;
    while (p && *p && g_ncampos < MAX_CAMPOS) {
        char* bar = strchr(p, '|');
        if (bar) *bar = '\0';

        while (*p == ' ') p++;
        if (*p) {
            CampoInfo c;
            memset(&c, 0, sizeof(c));
            s_copy(c.raw, sizeof(c.raw), p);

            char* dois = strchr(p, ':');
            if (dois) {
                int ln = (int)(dois - p);
                if (ln > NAME_CAP - 1) ln = NAME_CAP - 1;
                for (int i = 0; i < ln; i++) c.nome[i] = p[i];
                c.nome[ln] = '\0';

                char* resto = dois + 1;
                char* d2 = strchr(resto, ':');
                if (d2) *d2 = '\0';
                Parse_Tipo(resto, &c);

                char* flag = d2 ? d2 + 1 : NULL;
                while (flag && *flag) {
                    char* d3 = strchr(flag, ':');
                    if (d3) *d3 = '\0';
                    if (strcmp(flag, "PK") == 0) c.pk = true;
                    else if (strcmp(flag, "AI") == 0) c.ai = true;
                    else if (strcmp(flag, "NU") == 0) c.nu = true;
                    flag = d3 ? d3 + 1 : NULL;
                }
                if (c.nome[0] && c.tipo[0]) g_campos[g_ncampos++] = c;
            }
        }
        p = bar ? bar + 1 : NULL;
    }
    if (g_sel >= g_ncampos) g_sel = g_ncampos - 1;
    return g_ncampos;
}

static int Indice_De(const char* nome) {
    if (!nome || !nome[0]) return -1;
    for (int i = 0; i < g_ncampos; i++)
        if (strcmp(g_campos[i].nome, nome) == 0) return i;
    return -1;
}

/* ============================================================================
   [7] GRADE DE CAMPOS
============================================================================ */

static void Preencher_Grade(void) {
    if (!GridCampos) return;

    int total = g_ncampos + 1;
    if (total < 2) total = 2;
    GridCampos->RowCount = total;
    if (GridCampos->KernelHandle)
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

        char tam[8];
        itoa((uint64_t)(uint32_t)g_campos[i].tam, tam, 10);
        GUI_Grid_SetCells(GridCampos, 3, i + 1, tam);

        char flags[24];
        flags[0] = '\0';
        if (g_campos[i].pk) s_cat(flags, sizeof(flags), "PK ");
        if (g_campos[i].ai) s_cat(flags, sizeof(flags), "AI ");
        if (!flags[0]) s_copy(flags, sizeof(flags), "-");
        GUI_Grid_SetCells(GridCampos, 4, i + 1, flags);

        GUI_Grid_SetCells(GridCampos, 5, i + 1, g_campos[i].nu ? "NULL" : "NOT-NULL");
    }

    if (g_sel >= 0 && g_sel < g_ncampos)
        GUI_Grid_SelectCell(GridCampos, g_sel + 1, 1);

    char info[128];
    info[0] = '\0';
    num_cat(info, sizeof(info), (uint32_t)g_ncampos);
    s_cat(info, sizeof(info), " campo(s)  |  ");
    num_cat(info, sizeof(info), (uint32_t)g_registros);
    s_cat(info, sizeof(info), " registro(s) vivo(s)");
    Label_SetText(LblInfo, info);
}

/* Seleciona um campo e preenche os edits */
static void Selecionar_Campo(int i) {
    if (i < 0 || i >= g_ncampos) return;
    g_sel = i;

    GUI_Edit_SetText(EditCampo, g_campos[i].nome);

    char tam[8];
    itoa((uint64_t)(uint32_t)g_campos[i].tam, tam, 10);
    GUI_Edit_SetText(EditTam, tam);

    bool inteiro = (g_campos[i].tipo[0] == 'I' || g_campos[i].tipo[0] == 'i');
    GUI_ComboBoxEx_SetIndex(ComboTipo, inteiro ? 1 : 0);

    GUI_Grid_SelectCell(GridCampos, i + 1, 1);
    drop_armado = false;
    Set_Status(g_campos[i].nome);
}

static void OnGridClick(void* sender, int row) {
    (void)sender;
    if (row <= 0) return;
    Selecionar_Campo(row - 1);
}

/* ============================================================================
   [8] CARREGAR ESQUEMA
============================================================================ */

static void Recarregar(void) {
    const char* b = edit_text(EditBanco);
    const char* t = edit_text(EditTabela);

    g_ncampos = 0;
    g_sel = -1;
    g_registros = 0;
    drop_armado = false;

    if (!b[0] || !t[0]) {
        Preencher_Grade();
        Set_Status("informe banco e tabela");
        return;
    }

    static char raw[1024];
    int rc = sys_banco_list_fields((char*)b, (char*)t, raw, sizeof(raw));
    if (rc != BCO_OK) {
        log_line("(tabela nao encontrada)");
        Preencher_Grade();
        Set_Status("tabela nao encontrada");
        return;
    }

    Parse_Esquema(raw);
    g_registros = sys_banco_count((char*)b, (char*)t);
    if (g_registros < 0) g_registros = 0;

    Preencher_Grade();

    if (g_ncampos > 0) Selecionar_Campo(0);
    Set_Status("esquema carregado");
}

/* ============================================================================
   [9] TIPO / SPEC
============================================================================ */

static void tipo_map(const char* tipo, int tam, char* out, size_t cap) {
    char c = (tipo && tipo[0]) ? tipo[0] : 'i';
    out[0] = '\0';
    if (c == 'i' || c == 'I') {
        if (tam == 1)      s_copy(out, cap, "I1");
        else if (tam == 2) s_copy(out, cap, "I2");
        else               s_copy(out, cap, "I4");
    } else {
        if (tam < 1) tam = 15;
        s_copy(out, cap, "C");
        num_cat(out, cap, (uint32_t)tam);
    }
}

/* Nome valido para campo: sem espaco, virgula, ':' ou '|' */
static bool Nome_Valido(const char* n) {
    if (!n || !n[0]) return false;
    for (const char* p = n; *p; p++)
        if (*p == ' ' || *p == ',' || *p == ':' || *p == '|') return false;
    return true;
}

/* ============================================================================
   [10] OPERACOES
============================================================================ */

static void Op_Add(void) {
    const char* b = edit_text(EditBanco);
    const char* t = edit_text(EditTabela);
    const char* nm = edit_text(EditCampo);

    if (!b[0] || !t[0]) { log_line("Informe banco e tabela."); return; }
    if (!Nome_Valido(nm)) {
        log_line("Nome invalido: vazio ou com espaco/,/:/|");
        Set_Status("nome invalido");
        return;
    }
    if (Indice_De(nm) >= 0) {
        log_line("Ja existe um campo com esse nome. Use RENOMEAR ou RESIZE.");
        Set_Status("campo ja existe");
        return;
    }
    if (g_ncampos >= MAX_CAMPOS) { log_line("Limite de campos atingido."); return; }

    int tam = atoi(edit_text(EditTam));
    if (tam < 0) tam = 0;

    const char* tp = GUI_ComboBoxEx_GetText(ComboTipo);
    if (!tp || !tp[0]) tp = "int";

    char tm[8];
    tipo_map(tp, tam, tm, sizeof(tm));

    char spec[80];
    s_copy(spec, sizeof(spec), nm);
    s_cat(spec, sizeof(spec), ":");
    s_cat(spec, sizeof(spec), tm);
    s_cat(spec, sizeof(spec), ":NN");

    log_line("--- ADD CAMPO ---");
    log_line(spec);

    int rc = sys_banco_alter_add((char*)b, (char*)t, spec);
    log_num("add rc=", rc);
    if (rc == BCO_OK) {
        log_line("Campo adicionado (default 0/espacos). Backup .OLD gravado.");
        Recarregar();
        int idx = Indice_De(nm);
        if (idx >= 0) Selecionar_Campo(idx);
        Set_Status("campo adicionado");
    } else {
        Set_Status("add FALHOU");
    }
}

static void Op_Rename(void) {
    const char* b = edit_text(EditBanco);
    const char* t = edit_text(EditTabela);
    const char* oldn = edit_text(EditCampo);
    const char* newn = edit_text(EditNovo);

    if (!b[0] || !t[0]) { log_line("Informe banco e tabela."); return; }
    if (Indice_De(oldn) < 0) {
        log_line("Campo atual nao existe. Selecione na grade.");
        Set_Status("campo inexistente");
        return;
    }
    if (!Nome_Valido(newn)) {
        log_line("Novo nome invalido: vazio ou com espaco/,/:/|");
        Set_Status("novo nome invalido");
        return;
    }
    if (strcmp(oldn, newn) == 0) {
        log_line("Novo nome igual ao atual - nada a fazer.");
        return;
    }
    if (Indice_De(newn) >= 0) {
        log_line("Ja existe um campo com o novo nome.");
        Set_Status("nome duplicado");
        return;
    }

    log_line("--- RENOMEAR ---");
    char m[MSG_LEN];
    s_copy(m, sizeof(m), oldn); s_cat(m, sizeof(m), " -> "); s_cat(m, sizeof(m), newn);
    log_line(m);

    int rc = sys_banco_alter_rename((char*)b, (char*)t, (char*)oldn, (char*)newn);
    log_num("rename rc=", rc);
    if (rc == BCO_OK) {
        log_line("Campo renomeado, dados preservados. Backup .OLD gravado.");
        Recarregar();
        int idx = Indice_De(newn);
        if (idx >= 0) Selecionar_Campo(idx);
        GUI_Edit_SetText(EditNovo, "");
        Set_Status("renomeado");
    } else {
        Set_Status("rename FALHOU");
    }
}

static void Op_Resize(void) {
    const char* b = edit_text(EditBanco);
    const char* t = edit_text(EditTabela);
    const char* nm = edit_text(EditCampo);

    if (!b[0] || !t[0]) { log_line("Informe banco e tabela."); return; }

    int idx = Indice_De(nm);
    if (idx < 0) {
        log_line("Campo nao existe. Selecione na grade.");
        Set_Status("campo inexistente");
        return;
    }

    int tam = atoi(edit_text(EditTam));
    if (tam <= 0) {
        log_line("Tamanho deve ser maior que zero.");
        Set_Status("tamanho invalido");
        return;
    }

    const char* tp = GUI_ComboBoxEx_GetText(ComboTipo);
    if (!tp || !tp[0]) tp = "text";

    char tm[8];
    tipo_map(tp, tam, tm, sizeof(tm));

    if (strcmp(tm, g_campos[idx].tipo) == 0) {
        log_line("Tipo/tamanho identico ao atual - nada a fazer.");
        return;
    }

    /* Aviso de perda quando reduz texto */
    bool era_texto = (g_campos[idx].tipo[0] == 'C' || g_campos[idx].tipo[0] == 'c');
    bool vai_texto = (tm[0] == 'C' || tm[0] == 'c');
    if (era_texto && vai_texto && tam < g_campos[idx].tam) {
        char w[MSG_LEN];
        s_copy(w, sizeof(w), "AVISO: reduzir de ");
        num_cat(w, sizeof(w), (uint32_t)g_campos[idx].tam);
        s_cat(w, sizeof(w), " para ");
        num_cat(w, sizeof(w), (uint32_t)tam);
        s_cat(w, sizeof(w), " bytes TRUNCA o conteudo existente.");
        log_line(w);
    }
    if (era_texto && !vai_texto) {
        log_line("AVISO: texto -> inteiro converte o conteudo (nao-numerico vira 0).");
    }

    char spec[80];
    s_copy(spec, sizeof(spec), nm);
    s_cat(spec, sizeof(spec), ":");
    s_cat(spec, sizeof(spec), tm);

    log_line("--- RESIZE ---");
    log_line(spec);

    int rc = sys_banco_alter_resize((char*)b, (char*)t, (char*)nm, spec);
    log_num("resize rc=", rc);
    if (rc == BCO_OK) {
        log_line("Largura/tipo ajustado com migracao. Backup .OLD gravado.");
        Recarregar();
        int ni = Indice_De(nm);
        if (ni >= 0) Selecionar_Campo(ni);
        Set_Status("resize OK");
    } else {
        Set_Status("resize FALHOU");
    }
}

/* DROP em dois passos */
static void Armar_Drop(void) {
    const char* nm = edit_text(EditCampo);
    int idx = Indice_De(nm);
    if (idx < 0) {
        log_line("Campo nao existe. Selecione na grade.");
        Set_Status("campo inexistente");
        return;
    }
    if (g_campos[idx].pk || g_campos[idx].ai) {
        log_line("Campo PK/AI nao pode ser removido.");
        Set_Status("PK/AI protegido");
        return;
    }
    if (g_ncampos <= 1) {
        log_line("A tabela precisa de pelo menos um campo.");
        Set_Status("ultimo campo");
        return;
    }

    s_copy(drop_alvo, sizeof(drop_alvo), nm);
    drop_armado = true;

    log_line("--- DROP ARMADO ---");
    char m[MSG_LEN];
    s_copy(m, sizeof(m), "Campo: "); s_cat(m, sizeof(m), nm);
    log_line(m);
    log_line("Isto REMOVE a coluna e os dados dela em todos os registros.");
    log_line(">>> CONFIRMAR executa, ESC cancela. <<<");
    Set_Status("CONFIRMAR p/ remover");
}

static void Cancelar_Drop(void) {
    if (!drop_armado) return;
    drop_armado = false;
    drop_alvo[0] = '\0';
    log_line("Drop cancelado.");
    Set_Status("drop cancelado");
}

static void Executar_Drop(void) {
    if (!drop_armado || !drop_alvo[0]) {
        log_line("Nada armado. Clique DROP CAMPO primeiro.");
        Set_Status("nada armado");
        return;
    }

    char nm[NAME_CAP];
    s_copy(nm, sizeof(nm), drop_alvo);
    drop_armado = false;
    drop_alvo[0] = '\0';

    const char* b = edit_text(EditBanco);
    const char* t = edit_text(EditTabela);

    log_line("--- DROP CAMPO ---");
    log_line(nm);

    int rc = sys_banco_alter_drop((char*)b, (char*)t, nm);
    log_num("drop rc=", rc);
    if (rc == BCO_OK) {
        log_line("Campo removido. Backup .OLD gravado.");
        Recarregar();
        Set_Status("campo removido");
    } else {
        log_line("Falha (PK/AI protegidos ou campo inexistente).");
        Set_Status("drop FALHOU");
    }
}

static void Op_Limpar_Log(void) {
    if (MemoLog) GUI_Memo_Clear(MemoLog);
    log_line("Log limpo.");
    Set_Status("pronto");
}

/* ============================================================================
   [11] CALLBACKS
============================================================================ */

static void OnCarregar(void* s) { (void)s; Recarregar();     Flush_Grafico_Janela(); }
static void OnAdd(void* s)      { (void)s; Op_Add();         Flush_Grafico_Janela(); }
static void OnRen(void* s)      { (void)s; Op_Rename();      Flush_Grafico_Janela(); }
static void OnResize(void* s)   { (void)s; Op_Resize();      Flush_Grafico_Janela(); }
static void OnDrop(void* s)     { (void)s; Armar_Drop();     Flush_Grafico_Janela(); }
static void OnConfirmar(void* s){ (void)s; Executar_Drop();  Flush_Grafico_Janela(); }
static void OnLimpar(void* s)   { (void)s; Op_Limpar_Log();  Flush_Grafico_Janela(); }
static void OnComboNoop(void* s){ (void)s; }

/* ============================================================================
   [12] TECLADO
============================================================================ */

static bool Handle_App_Key(char key) {
    if (key == 0) return false;
    unsigned char k = (unsigned char)key;

    if (k == K_ESC) {
        if (drop_armado) { Cancelar_Drop(); return true; }
        return false;   /* deixa a SDK fechar o popup do combo */
    }
    if (k == K_F5) { Recarregar(); return true; }

    if (k == K_DELETE) {
        /* Del nos edits apaga caractere; so arma drop com foco na grade */
        if (Focus_Is(GridCampos)) { Armar_Drop(); return true; }
        return false;
    }

    if (k == 13 || k == 10) {
        if (Focus_Is(EditBanco) || Focus_Is(EditTabela)) { Recarregar(); return true; }
        if (Focus_Is(EditNovo))  { Op_Rename(); return true; }
        if (Focus_Is(EditCampo)) { Op_Add();    return true; }
        if (Focus_Is(EditTam))   { Op_Resize(); return true; }
        if (Focus_Is(MemoLog))   return false;   /* Enter insere quebra */
    }

    if (Focus_Is(GridCampos)) {
        if (k == K_UP)   { if (g_sel > 0) Selecionar_Campo(g_sel - 1); return true; }
        if (k == K_DOWN) { if (g_sel < g_ncampos - 1) Selecionar_Campo(g_sel + 1); return true; }
    }
    return false;
}

/* ============================================================================
   [13] FEEDBACK DOS BOTOES
============================================================================ */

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
   [14] LAYOUT
============================================================================ */

static void Criar_Layout(void) {
    /* Linha 1: banco / tabela / carregar */
    GUI_CreateLabel(&MyApp, 10, FY_CFG_LBL, "Banco:");
    EditBanco = GUI_CreateEdit(&MyApp, 60, FY_CFG, 180, 25, "CADASTRO", NULL);

    GUI_CreateLabel(&MyApp, 252, FY_CFG_LBL, "Tabela:");
    EditTabela = GUI_CreateEdit(&MyApp, 305, FY_CFG, 180, 25, "CLIENTES", NULL);

    BtnCarregar = GUI_CreateButton(&MyApp, 497, FY_CFG, 110, 25, "CARREGAR", OnCarregar);
    BtnLimpar   = GUI_CreateButton(&MyApp, 617, FY_CFG, 153, 25, "LIMPAR LOG", OnLimpar);

    /* Grade de campos */
    GUI_CreateLabel(&MyApp, 10, FY_GRID_LBL, "Campos (clique para selecionar):");
    LblInfo = GUI_CreateLabel(&MyApp, 300, FY_GRID_LBL, "0 campo(s)  |  0 registro(s) vivo(s)");

    GridCampos = GUI_CreateStringGrid(&MyApp, 10, FY_GRID, 760, 150, 6, MAX_CAMPOS + 1);
    if (GridCampos) {
        GUI_Grid_SetColWidth(GridCampos, 0, 34);
        GUI_Grid_SetColWidth(GridCampos, 1, 240);
        GUI_Grid_SetColWidth(GridCampos, 2, 80);
        GUI_Grid_SetColWidth(GridCampos, 3, 70);
        GUI_Grid_SetColWidth(GridCampos, 4, 90);
        GUI_Grid_SetColWidth(GridCampos, 5, 110);
        GUI_Grid_SetCells(GridCampos, 0, 0, "#");
        GUI_Grid_SetCells(GridCampos, 1, 0, "NOME");
        GUI_Grid_SetCells(GridCampos, 2, 0, "TIPO");
        GUI_Grid_SetCells(GridCampos, 3, 0, "TAM");
        GUI_Grid_SetCells(GridCampos, 4, 0, "FLAGS");
        GUI_Grid_SetCells(GridCampos, 5, 0, "NULO");
        GridCampos->RowCount = 2;
        if (GridCampos->KernelHandle)
            gui_set_prop((void*)GridCampos->KernelHandle, PROP_STATE, (uint64_t)2);
        GUI_Grid_SetEnabled(GridCampos, true);
        GUI_Grid_SetReadOnly(GridCampos, true);
        GridCampos->OnItemClick = OnGridClick;
    }

    /* Linha de edicao. Combo em 690..770, LONGE dos botoes de baixo. */
    GUI_CreateLabel(&MyApp, 10,  FY_ED_LBL, "CAMPO ATUAL");
    GUI_CreateLabel(&MyApp, 260, FY_ED_LBL, "NOVO NOME (renomear)");
    GUI_CreateLabel(&MyApp, 560, FY_ED_LBL, "TAM");
    GUI_CreateLabel(&MyApp, 620, FY_ED_LBL, "TIPO");

    EditCampo = GUI_CreateEdit(&MyApp, 10,  FY_ED, 240, 25, "", NULL);
    EditNovo  = GUI_CreateEdit(&MyApp, 260, FY_ED, 290, 25, "", NULL);
    EditTam   = GUI_CreateEdit(&MyApp, 560, FY_ED, 50,  25, "20", NULL);
    ComboTipo = GUI_CreateComboBoxEx(&MyApp, 620, FY_ED, 150, 22, OnComboNoop);
    GUI_ComboBoxEx_AddItem(ComboTipo, "text");
    GUI_ComboBoxEx_AddItem(ComboTipo, "int");
    GUI_ComboBoxEx_SetIndex(ComboTipo, 0);

    /* Botoes: faixa 10..610. O combo abre sobre 620..770, sem botao embaixo. */
    BtnAdd       = GUI_CreateButton(&MyApp, 10,  FY_ACT, 115, 26, "ADD CAMPO",  OnAdd);
    BtnRen       = GUI_CreateButton(&MyApp, 133, FY_ACT, 115, 26, "RENOMEAR",   OnRen);
    BtnResize    = GUI_CreateButton(&MyApp, 256, FY_ACT, 115, 26, "RESIZE",     OnResize);
    BtnDrop      = GUI_CreateButton(&MyApp, 379, FY_ACT, 115, 26, "DROP CAMPO", OnDrop);
    BtnConfirmar = GUI_CreateButton(&MyApp, 502, FY_ACT, 115, 26, "CONFIRMAR",  OnConfirmar);

    GUI_CreateLabel(&MyApp, 630, FY_ACT + 6, "F5 recarrega");

    /* Log */
    GUI_CreateLabel(&MyApp, 10, FY_LOG_LBL, "Log (arraste para selecionar, Ctrl+C copia):");
    MemoLog = GUI_CreateMemo(&MyApp, 10, FY_LOG, 760, 190);
    if (MemoLog && MemoLog->KernelHandle)
        gui_set_prop((void*)MemoLog->KernelHandle, PROP_COLOR, COR_BRANCO);

    LblStatus = GUI_CreateLabel(&MyApp, 10, FY_STAT, "Pronto.");

    Reg(BtnCarregar); Reg(BtnLimpar);
    Reg(BtnAdd); Reg(BtnRen); Reg(BtnResize);
    Reg(BtnDrop); Reg(BtnConfirmar);
}

/* ============================================================================
   [15] MAIN
============================================================================ */

int main(int argc, char** argv) {
    (void)argc; (void)argv;

    static int ultimo_x = 0, ultimo_y = 0, mouse_hold_timer = 0;
    static int click_cooldown = 0, click_quiet = CLICK_QUIET, mouse_down = 0;
    bool primeiro_desenho = true;
    bool ultimo_estado_foco = false;

    graphics_init_app(WIN_W, WIN_H);
    wm_init();

    my_app_slot = OS_IPC_RegisterApp(APP_TITLE, WIN_W, WIN_H);
    if (my_app_slot == -1) return -1;

    graphics_set_slot(my_app_slot);
    GUI_InitApplication(&MyApp, my_app_slot, APP_TITLE, WIN_W, WIN_H);
    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_COLOR, COR_JANELA);

    Criar_Layout();

    log_line("Studio Alter v2.0 - manutencao sem perder dados.");
    log_line("Clique num campo da grade para preencher CAMPO/TAM/TIPO.");
    log_line("DROP CAMPO arma; CONFIRMAR executa; ESC cancela.");
    log_line("Toda alteracao grava <ARQ>.OLD antes de migrar.");
    log_line("");

    Recarregar();
    Set_Status("pronto");
    Focus_Set(EditBanco);
    Flush_Grafico_Janela();

    while (1) {
        if (IPC_WINDOW_LIST[my_app_slot].is_active == 0) {
            Tratar_Fechamento_Software();
            break;
        }

        bool focado = (IPC_CONTROL->active_focus_slot == my_app_slot);
        bool redraw = false;

        if (primeiro_desenho) { primeiro_desenho = false; redraw = true; }

        if (focado != ultimo_estado_foco) {
            ultimo_estado_foco = focado;
            if (MyApp.MainWindow) ((TForm*)MyApp.MainWindow)->ActiveFocus = focado;
            redraw = true;
        }

        /* --- TECLADO --- */
        if (focado) {
            char key = Obter_Tecla_Entrada();
            if (key != 0) {
                if (!Handle_App_Key(key)) GUI_ProcessKeyboard(&MyApp, key);
                redraw = true;
            }
        }

        /* ================================================================
           MOUSE — tres caminhos (padrao validado no Studio/Serial):
           A) Combo ABERTO -> overlay topmost. SO GUI_ProcessMouseClick.
              Nunca events_process_mouse: era ele que vazava o clique para
              o botao embaixo da aba.
           B) Campo de texto -> todo evento (arrasto de selecao).
           C) Botao / grade / combo fechado -> debounce.
           ================================================================ */
        if (click_cooldown > 0) click_cooldown--;

        if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
            IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
            click_quiet = 0;

            if (focado) {
                int rx = IPC_WINDOW_LIST[my_app_slot].local_click_x;
                int ry = IPC_WINDOW_LIST[my_app_slot].local_click_y;
                ultimo_x = rx; ultimo_y = ry;

                if (Combo_Aberto()) {
                    if (click_cooldown == 0) {
                        click_cooldown   = CLICK_COOLDOWN;
                        mouse_down       = 1;
                        mouse_hold_timer = 0;
                        if (GUI_ProcessMouseClick(&MyApp, rx, ry)) redraw = true;
                    }
                }
                else if (Clique_Em_Texto(rx, ry)) {
                    mouse_down       = 1;
                    mouse_hold_timer = 0;
                    events_process_mouse(rx, ry, 1, 0);
                    if (GUI_ProcessMouseClick(&MyApp, rx, ry)) redraw = true;
                }
                else if (click_cooldown == 0) {
                    click_cooldown   = CLICK_COOLDOWN;
                    mouse_hold_timer = 3;
                    mouse_down       = 1;

                    for (int i = 0; i < n_botoes; i++) {
                        if (dentro(Botoes[i], rx, ry)) { Button_Press(Botoes[i]); break; }
                    }

                    events_process_mouse(rx, ry, 1, 0);
                    if (GUI_ProcessMouseClick(&MyApp, rx, ry)) redraw = true;
                }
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
            redraw = true;
        }

        if (redraw) Flush_Grafico_Janela();
        sys_sleep(focado ? 16 : 32);
    }

    if (GridCampos) { GUI_DestroyStringGrid(GridCampos); GridCampos = NULL; }
    sys_exit();
    return 0;
}
