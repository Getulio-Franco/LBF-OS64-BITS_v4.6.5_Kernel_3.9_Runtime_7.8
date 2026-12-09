/* ============================================================================
   CENTRAL DE BANCO DE DADOS v2.0 - LBF-OS64BITS
   Launcher dos cinco apps do Runtime_Banco + painel de janelas abertas
   
   Correcoes sobre a v1.0:
   (1) GUI_Edit_SetText num LABEL e inerte: o getter devolve "" para quem
       nao e TYPE_EDIT, entao o status nunca aparecia. Agora PROP_CAPTION
       via KernelHandle.
   (2) Faltava system/sysutils.h (sys_exec, sys_sleep, sys_fat_*).
   (3) Oferecia studioex/hexview, que foram absorvidos pelo recover.elf.
       Agora lista os CINCO apps reais do conjunto.
   (4) Mouse no padrao validado: debounce de 8 frames nos botoes, release
       por quiet frames. O timer curto de 2 frames descartava eventos.
   
   Novidades:
   - RAISE: depois do sys_exec, espera a janela nova aparecer e escreve
     em raise_request + active_focus_slot. Os dois campos sao necessarios:
     o primeiro move o z_stack do Explorer, o segundo da o teclado.
   - DETECTAR: varre a raiz e marca quais .elf existem. Botao de app
     ausente fica desabilitado em vez de falhar silenciosamente.
   - JANELAS ABERTAS: lista os apps do banco que estao rodando, com o
     slot e quem tem foco. Clique traz para frente (raise + foco).
   - Auto-refresh do painel a cada ~1s, mesmo sem foco.
   - Contador de bancos (.CAT) e tabelas (.TBL) na raiz.
   
   Os cinco apps:
     agenda.elf    -> uso normal: cria banco/tabela, insere e consulta
     studio.elf    -> design de esquema (DDL): campos, tipos, PK/AI
     bancoalt.elf  -> manutencao de esquema sem perder dados
     beckup.elf    -> snapshot / verify / restore / rollback
     recover.elf   -> recuperacao de baixo nivel (bytes do disco)
============================================================================ */

#include "Runtime_sdk/sdk/libgui.h"
#include "../system/graphics.h"
#include "../gui/wm.h"
#include "../system/string.h"
#include "../system/sysutils.h"
#include "../system/liblib.h"
#include "Runtime_sdk/components/TOS_IPC.h"

void gui_draw_form(TForm* form);
void gui_render_form(TForm* form);
extern void events_process_mouse(int x, int y, int pressed, int button);
extern void* g_focused_control;

/* ============================================================================
   [1] CONFIGURACAO
============================================================================ */

#define APP_TITLE   "Central Banco de Dados v2.0"

#define WIN_W       760
#define WIN_H       560

#define MSG_LEN     192
#define NAME_CAP    32

#define CLICK_COOLDOWN 8
#define CLICK_QUIET    3

/* Espera pela janela recem-lancada */
#define RAISE_ESPERA_FRAMES 60
#define RAISE_SLEEP_MS      16

/* Auto-refresh do painel de janelas (~1s com sleep 16) */
#define REFRESH_TICKS 62

#define K_F5   133
#define K_ESC  27
#define K_UP   17
#define K_DOWN 18

/* Layout */
#define FY_HDR_LBL   40
#define FY_BTN1      58
#define FY_BTN2      94
#define FY_BTN3      130
#define FY_ACT_LBL   176
#define FY_ACT       194
#define FY_LIST_LBL  232
#define FY_LIST      250
#define FY_INFO_LBL  232
#define FY_INFO      250
#define FY_STAT      524

#define COR_JANELA 0xC0C0C0
#define COR_BRANCO 0xFFFFFF

int my_app_slot = -1;
TGUIEnvironment MyApp;

/* ============================================================================
   [2] TABELA DE FERRAMENTAS
============================================================================ */

typedef struct {
    const char* elf;
    const char* rotulo;
    const char* desc;
    TGUIControl* btn;
    bool existe;
} Ferramenta;

static Ferramenta g_tools[] = {
    { "agenda.elf",   "AGENDA",     "uso normal: banco, tabela, registros", NULL, false },
    { "studio.elf",   "STUDIO",     "design de esquema (DDL)",              NULL, false },
    { "bancoalt.elf", "ALTER",      "manutencao de esquema sem perda",      NULL, false },
    { "beckup.elf",   "BACKUP",     "snapshot / verify / restore",          NULL, false },
    { "recover.elf",  "RECOVER",    "recuperacao de bytes do disco",        NULL, false },
};
#define N_TOOLS ((int)(sizeof(g_tools)/sizeof(g_tools[0])))

/* Apps do banco reconhecidos no painel de janelas (por prefixo de titulo) */
static const char* g_titulos_banco[] = {
    "Agenda", "Studio", "LBF Studio", "Banco", "LBF Banco",
    "Central Banco", "UART", NULL
};

/* ============================================================================
   [3] COMPONENTES
============================================================================ */

static TGUIControl* BtnDetectar = NULL;
static TGUIControl* BtnRefresh  = NULL;
static TGUIControl* BtnFront    = NULL;
static TGUIControl* BtnFechar   = NULL;

static TGUIControl* WinList     = NULL;
static TGUIControl* InfoMemo    = NULL;
static TGUIControl* LblCount    = NULL;
static TGUIControl* LblStatus   = NULL;

/* ============================================================================
   [4] ESTADO
============================================================================ */

typedef struct {
    int      slot;
    uint64_t pid;
    char     titulo[64];
    bool     focado;
} JanelaInfo;

static JanelaInfo g_jan[32];
static int  g_njan = 0;
static int  g_sel  = -1;

static int  g_n_cat = 0;
static int  g_n_tbl = 0;
static int  g_refresh_conta = 0;

static char status_msg[MSG_LEN] = "Selecione uma ferramenta.";

static void Flush_Grafico_Janela(void);
static void Set_Status(const char* m);
static void Atualizar_Painel(void);

/* ============================================================================
   [5] HELPERS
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

/* [FIX] Status era GUI_Edit_SetText num Label (inerte). Agora caption. */
static void Label_SetText(TGUIControl* lbl, const char* text) {
    if (!lbl || !lbl->KernelHandle || !text) return;
    gui_set_prop((void*)lbl->KernelHandle, PROP_CAPTION, (uintptr_t)text);
}

static void Set_Status(const char* m) {
    s_copy(status_msg, sizeof(status_msg), m);
    Label_SetText(LblStatus, status_msg);
}

static int dentro(TGUIControl* c, int x, int y) {
    return c && x >= c->Left && x < (c->Left + c->Width) &&
                y >= c->Top  && y < (c->Top + c->Height);
}

static bool Clique_Em_Texto(int rx, int ry) {
    return dentro(InfoMemo, rx, ry);
}

static int fs_root(void) {
    int r = sys_fat_chdir("/");
    if (r != 0) r = sys_fat_chdir("0:/");
    return r;
}

/* ============================================================================
   [6] IPC / JANELA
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
   [7] RAISE — trazer janela para frente COM foco
   
   O z_stack vive dentro do explorer.c. Um app nao consegue mexer nele.
   Por isso dois campos no IPC:
     active_focus_slot -> quem recebe o teclado
     raise_request     -> pedido ao Explorer para chamar bring_to_front
   Escrever so no primeiro deixa a janela com foco mas atras das outras.
============================================================================ */

static int Snapshot_Pids(uint64_t out[], int cap) {
    int n = 0;
    ipc_lock(&IPC_CONTROL->lock);
    for (int s = 5; s < MAX_EXTERNAL_APPS && n < cap; s++) {
        if (IPC_WINDOW_LIST[s].pid != 0) out[n++] = IPC_WINDOW_LIST[s].pid;
    }
    ipc_unlock(&IPC_CONTROL->lock);
    return n;
}

static bool Pid_Estava(const uint64_t lista[], int n, uint64_t pid) {
    for (int i = 0; i < n; i++) if (lista[i] == pid) return true;
    return false;
}

/* Pede raise + foco de um slot conhecido */
static void Raise_Slot(int slot) {
    if (slot < 5 || slot >= MAX_EXTERNAL_APPS) return;
    ipc_lock(&IPC_CONTROL->lock);
    if (IPC_WINDOW_LIST[slot].is_active) {
        IPC_CONTROL->raise_request     = slot;
        IPC_CONTROL->active_focus_slot = slot;
    }
    ipc_unlock(&IPC_CONTROL->lock);
}

/* Espera a janela cujo PID nao estava no snapshot e traz para frente */
static int Raise_Janela_Nova(const uint64_t antes[], int n_antes) {
    for (int t = 0; t < RAISE_ESPERA_FRAMES; t++) {
        sys_sleep(RAISE_SLEEP_MS);

        int achou = -1;
        ipc_lock(&IPC_CONTROL->lock);
        for (int s = 5; s < MAX_EXTERNAL_APPS; s++) {
            if (IPC_WINDOW_LIST[s].pid == 0) continue;
            if (!IPC_WINDOW_LIST[s].is_active) continue;
            if (Pid_Estava(antes, n_antes, IPC_WINDOW_LIST[s].pid)) continue;
            achou = s; break;
        }
        if (achou >= 0) {
            IPC_CONTROL->raise_request     = achou;
            IPC_CONTROL->active_focus_slot = achou;
            ipc_unlock(&IPC_CONTROL->lock);
            return achou;
        }
        ipc_unlock(&IPC_CONTROL->lock);
    }
    return -1;
}

/* ============================================================================
   [8] DETECTAR FERRAMENTAS E CONTAR ARQUIVOS
============================================================================ */

static void Detectar_Ferramentas(void) {
    fs_root();

    for (int i = 0; i < N_TOOLS; i++) {
        file_info_t fi;
        g_tools[i].existe = (sys_fat_stat((char*)g_tools[i].elf, &fi) == 0);

        /* Botao ausente fica com state 1 (desabilitado visualmente) */
        if (g_tools[i].btn && g_tools[i].btn->KernelHandle) {
            gui_set_prop((void*)g_tools[i].btn->KernelHandle,
                         PROP_STATE, g_tools[i].existe ? 0 : 1);
        }
    }

    /* conta .CAT e .TBL na raiz */
    g_n_cat = 0;
    g_n_tbl = 0;
    char nome[64]; file_info_t fi;
    int idx = 0;
    while (idx < 2048 && sys_fat_readdir(idx, nome, &fi) == 1) {
        idx++;
        if (fi.attributes & 0x10) continue;
        int L = (int)strlen(nome);
        if (L < 5) continue;
        if (strcmp(nome + L - 4, ".CAT") == 0) g_n_cat++;
        else if (strcmp(nome + L - 4, ".TBL") == 0) g_n_tbl++;
    }
    fs_root();

    char info[128];
    info[0] = '\0';
    num_cat(info, sizeof(info), (uint32_t)g_n_cat);
    s_cat(info, sizeof(info), " banco(s)  |  ");
    num_cat(info, sizeof(info), (uint32_t)g_n_tbl);
    s_cat(info, sizeof(info), " tabela(s)");
    Label_SetText(LblCount, info);
}

/* ============================================================================
   [9] PAINEL DE JANELAS ABERTAS
============================================================================ */

static bool Titulo_Eh_Do_Banco(const char* t) {
    if (!t || !t[0]) return false;
    for (int i = 0; g_titulos_banco[i]; i++) {
        int n = (int)strlen(g_titulos_banco[i]);
        if (strncmp(t, g_titulos_banco[i], (size_t)n) == 0) return true;
    }
    return false;
}

static void Coletar_Janelas(void) {
    g_njan = 0;
    ipc_lock(&IPC_CONTROL->lock);
    for (int s = 5; s < MAX_EXTERNAL_APPS; s++) {
        if (IPC_WINDOW_LIST[s].pid == 0) continue;
        if (!IPC_WINDOW_LIST[s].is_active) continue;
        if (g_njan >= 32) break;

        const char* t = (const char*)IPC_WINDOW_LIST[s].title;
        /* mostra so os apps do banco, mais este launcher */
        bool do_banco = Titulo_Eh_Do_Banco(t) || (s == my_app_slot);
        if (!do_banco) continue;

        JanelaInfo* ji = &g_jan[g_njan];
        ji->slot   = s;
        ji->pid    = IPC_WINDOW_LIST[s].pid;
        ji->focado = (IPC_CONTROL->active_focus_slot == s);
        s_copy(ji->titulo, sizeof(ji->titulo), t);
        if (!ji->titulo[0]) s_copy(ji->titulo, sizeof(ji->titulo), "(sem titulo)");
        g_njan++;
    }
    ipc_unlock(&IPC_CONTROL->lock);
}

static void Preencher_Lista(void) {
    if (!WinList) return;
    int idx_antigo = WinList->LVItemIndex;

    GUI_ListView_Clear(WinList);
    for (int i = 0; i < g_njan; i++) {
        char rot[80];
        s_copy(rot, sizeof(rot), g_jan[i].focado ? "* " : "  ");
        s_cat(rot, sizeof(rot), g_jan[i].titulo);
        GUI_ListView_AddItem(WinList, rot, (uint32_t)g_jan[i].slot, 0x10);
    }
    if (idx_antigo >= 0 && idx_antigo < g_njan)
        GUI_ListView_SetIndex(WinList, idx_antigo);
}

static void Mostrar_Info(void) {
    if (!InfoMemo) return;
    GUI_Memo_Clear(InfoMemo);

    char m[MSG_LEN];

    if (g_sel >= 0 && g_sel < g_njan) {
        JanelaInfo* ji = &g_jan[g_sel];
        s_copy(m, sizeof(m), "Titulo : "); s_cat(m, sizeof(m), ji->titulo);
        s_cat(m, sizeof(m), "\n"); GUI_Memo_AddStr(InfoMemo, m);
        s_copy(m, sizeof(m), "Slot   : "); num_cat(m, sizeof(m), (uint32_t)ji->slot);
        s_cat(m, sizeof(m), "\n"); GUI_Memo_AddStr(InfoMemo, m);
        s_copy(m, sizeof(m), "PID    : "); num_cat(m, sizeof(m), (uint32_t)ji->pid);
        s_cat(m, sizeof(m), "\n"); GUI_Memo_AddStr(InfoMemo, m);
        s_copy(m, sizeof(m), "Foco   : ");
        s_cat(m, sizeof(m), ji->focado ? "sim" : "nao");
        s_cat(m, sizeof(m), "\n\n"); GUI_Memo_AddStr(InfoMemo, m);
        GUI_Memo_AddStr(InfoMemo, "TRAZER FRENTE move no z_stack\n");
        GUI_Memo_AddStr(InfoMemo, "e da o teclado a esta janela.\n");
        return;
    }

    GUI_Memo_AddStr(InfoMemo, "=== AS CINCO FERRAMENTAS ===\n\n");
    for (int i = 0; i < N_TOOLS; i++) {
        s_copy(m, sizeof(m), g_tools[i].existe ? "  " : "X ");
        s_cat(m, sizeof(m), g_tools[i].rotulo);
        s_cat(m, sizeof(m), "\n     ");
        s_cat(m, sizeof(m), g_tools[i].desc);
        s_cat(m, sizeof(m), "\n");
        GUI_Memo_AddStr(InfoMemo, m);
    }
    GUI_Memo_AddStr(InfoMemo, "\nX = arquivo nao encontrado na raiz\n");
    GUI_Memo_AddStr(InfoMemo, "\nClique numa janela da lista para\n");
    GUI_Memo_AddStr(InfoMemo, "ver detalhes e trazer para frente.\n");
}

static void Atualizar_Painel(void) {
    Coletar_Janelas();
    if (g_sel >= g_njan) g_sel = -1;
    Preencher_Lista();
    Mostrar_Info();
}

static void OnWinClick(void* sender, int index) {
    (void)sender;
    if (index < 0 || index >= g_njan) { g_sel = -1; Mostrar_Info(); return; }
    g_sel = index;
    Mostrar_Info();
    Set_Status(g_jan[index].titulo);
}

/* ============================================================================
   [10] LANCAR FERRAMENTA
============================================================================ */

static void Lancar(int i) {
    if (i < 0 || i >= N_TOOLS) return;

    if (!g_tools[i].existe) {
        char m[MSG_LEN];
        s_copy(m, sizeof(m), g_tools[i].elf);
        s_cat(m, sizeof(m), " nao encontrado. Clique DETECTAR.");
        Set_Status(m);
        Flush_Grafico_Janela();
        return;
    }

    fs_root();

    /* snapshot dos PIDs antes do exec */
    uint64_t pids_antes[MAX_EXTERNAL_APPS];
    int n_antes = Snapshot_Pids(pids_antes, MAX_EXTERNAL_APPS);

    char m[MSG_LEN];
    s_copy(m, sizeof(m), "Executando ");
    s_cat(m, sizeof(m), g_tools[i].elf);
    s_cat(m, sizeof(m), "...");
    Set_Status(m);
    Flush_Grafico_Janela();   /* mostra o feedback ANTES de esperar */

    int rc = sys_exec((char*)g_tools[i].elf);
    fs_root();

    if (rc != 0) {
        s_copy(m, sizeof(m), "Falha ao executar ");
        s_cat(m, sizeof(m), g_tools[i].elf);
        s_cat(m, sizeof(m), " (rc ");
        num_cat(m, sizeof(m), (uint32_t)rc);
        s_cat(m, sizeof(m), ")");
        Set_Status(m);
        Flush_Grafico_Janela();
        return;
    }

    int slot = Raise_Janela_Nova(pids_antes, n_antes);

    if (slot >= 0) {
        s_copy(m, sizeof(m), g_tools[i].rotulo);
        s_cat(m, sizeof(m), " na frente (slot ");
        num_cat(m, sizeof(m), (uint32_t)slot);
        s_cat(m, sizeof(m), ").");
    } else {
        s_copy(m, sizeof(m), g_tools[i].rotulo);
        s_cat(m, sizeof(m), " executado, mas a janela nao apareceu no prazo.");
    }
    Set_Status(m);

    Atualizar_Painel();
    Flush_Grafico_Janela();
}

/* ============================================================================
   [11] ACOES DO PAINEL
============================================================================ */

static void Trazer_Frente(void) {
    if (g_sel < 0 || g_sel >= g_njan) {
        Set_Status("Selecione uma janela na lista.");
        Flush_Grafico_Janela();
        return;
    }
    int slot = g_jan[g_sel].slot;
    Raise_Slot(slot);

    char m[MSG_LEN];
    s_copy(m, sizeof(m), g_jan[g_sel].titulo);
    s_cat(m, sizeof(m), " trazido para frente.");
    Set_Status(m);

    Atualizar_Painel();
    Flush_Grafico_Janela();
}

static void Fechar_Janela(void) {
    if (g_sel < 0 || g_sel >= g_njan) {
        Set_Status("Selecione uma janela na lista.");
        Flush_Grafico_Janela();
        return;
    }
    int slot = g_jan[g_sel].slot;
    if (slot == my_app_slot) {
        Set_Status("Nao posso fechar a mim mesmo.");
        Flush_Grafico_Janela();
        return;
    }

    char titulo[64];
    s_copy(titulo, sizeof(titulo), g_jan[g_sel].titulo);

    ipc_lock(&IPC_CONTROL->lock);
    IPC_WINDOW_LIST[slot].is_active = 0;
    if (IPC_CONTROL->active_focus_slot == slot)
        IPC_CONTROL->active_focus_slot = -1;
    ipc_unlock(&IPC_CONTROL->lock);

    char m[MSG_LEN];
    s_copy(m, sizeof(m), titulo);
    s_cat(m, sizeof(m), " fechada (processo continua vivo).");
    Set_Status(m);

    g_sel = -1;
    Atualizar_Painel();
    Flush_Grafico_Janela();
}

/* ============================================================================
   [12] CALLBACKS
============================================================================ */

static void OnTool0(void* s) { (void)s; Lancar(0); }
static void OnTool1(void* s) { (void)s; Lancar(1); }
static void OnTool2(void* s) { (void)s; Lancar(2); }
static void OnTool3(void* s) { (void)s; Lancar(3); }
static void OnTool4(void* s) { (void)s; Lancar(4); }

static void OnDetectar(void* s) {
    (void)s;
    Detectar_Ferramentas();
    Mostrar_Info();
    Set_Status("ferramentas detectadas");
    Flush_Grafico_Janela();
}

static void OnRefresh(void* s) {
    (void)s;
    Atualizar_Painel();
    Set_Status("painel atualizado");
    Flush_Grafico_Janela();
}

static void OnFront(void* s)  { (void)s; Trazer_Frente(); }
static void OnClose(void* s)  { (void)s; Fechar_Janela(); }

/* ============================================================================
   [13] TECLADO
============================================================================ */

static bool Handle_App_Key(char key) {
    if (key == 0) return false;
    unsigned char k = (unsigned char)key;

    if (k == K_F5) { Atualizar_Painel(); Set_Status("painel atualizado"); return true; }
    if (k == K_ESC) { g_sel = -1; Mostrar_Info(); Set_Status("selecao limpa"); return true; }

    if (k == 13 || k == 10) {
        if (MyApp.ActiveFocus == InfoMemo) return false;  /* Enter insere quebra */
        if (g_sel >= 0) { Trazer_Frente(); return true; }
    }

    if (MyApp.ActiveFocus == WinList && g_njan > 0) {
        if (k == K_UP) {
            int i = (g_sel > 0) ? g_sel - 1 : 0;
            GUI_ListView_SetIndex(WinList, i);
            OnWinClick(NULL, i);
            return true;
        }
        if (k == K_DOWN) {
            int i = (g_sel < g_njan - 1) ? g_sel + 1 : g_njan - 1;
            GUI_ListView_SetIndex(WinList, i);
            OnWinClick(NULL, i);
            return true;
        }
    }
    return false;
}

/* ============================================================================
   [14] FEEDBACK DOS BOTOES
============================================================================ */

static TGUIControl* Botoes[16];
static int n_botoes = 0;

static void Reg(TGUIControl* b) { if (b && n_botoes < 16) Botoes[n_botoes++] = b; }

static void Button_Press(TGUIControl* b) {
    if (b && b->KernelHandle)
        gui_set_prop((void*)b->KernelHandle, PROP_STATE, 2);
}

static void Buttons_Release(void) {
    for (int i = 0; i < n_botoes; i++) {
        TGUIControl* b = Botoes[i];
        if (!b || !b->KernelHandle) continue;
        /* nao sobrescreve o state 1 dos apps ausentes */
        int st = 0;
        for (int j = 0; j < N_TOOLS; j++)
            if (g_tools[j].btn == b && !g_tools[j].existe) st = 1;
        gui_set_prop((void*)b->KernelHandle, PROP_STATE, st);
    }
}

/* ============================================================================
   [15] LAYOUT
============================================================================ */

static void Criar_Layout(void) {
    GUI_CreateLabel(&MyApp, 10, FY_HDR_LBL, "Ferramentas do Runtime_Banco:");
    LblCount = GUI_CreateLabel(&MyApp, 400, FY_HDR_LBL, "0 banco(s)  |  0 tabela(s)");

    /* Cinco botoes: tres na primeira linha, dois na segunda.
       Largura 145, gap 10 -> 10..155, 165..310, 320..465 */
    g_tools[0].btn = GUI_CreateButton(&MyApp, 10,  FY_BTN1, 145, 30, "AGENDA",  OnTool0);
    g_tools[1].btn = GUI_CreateButton(&MyApp, 165, FY_BTN1, 145, 30, "STUDIO",  OnTool1);
    g_tools[2].btn = GUI_CreateButton(&MyApp, 320, FY_BTN1, 145, 30, "ALTER",   OnTool2);
    g_tools[3].btn = GUI_CreateButton(&MyApp, 475, FY_BTN1, 145, 30, "BACKUP",  OnTool3);
    g_tools[4].btn = GUI_CreateButton(&MyApp, 630, FY_BTN1, 120, 30, "RECOVER", OnTool4);

    /* Linha de acoes do painel */
    GUI_CreateLabel(&MyApp, 10, FY_ACT_LBL, "Janelas do banco abertas (* = com foco):");

    BtnDetectar = GUI_CreateButton(&MyApp, 10,  FY_ACT, 130, 26, "DETECTAR",     OnDetectar);
    BtnRefresh  = GUI_CreateButton(&MyApp, 150, FY_ACT, 130, 26, "ATUALIZAR",    OnRefresh);
    BtnFront    = GUI_CreateButton(&MyApp, 290, FY_ACT, 160, 26, "TRAZER FRENTE", OnFront);
    BtnFechar   = GUI_CreateButton(&MyApp, 460, FY_ACT, 160, 26, "FECHAR JANELA", OnClose);

    GUI_CreateLabel(&MyApp, 635, FY_ACT + 6, "F5 atualiza");

    /* Lista + info lado a lado */
    GUI_CreateLabel(&MyApp, 10, FY_LIST_LBL, "Janelas:");
    WinList = GUI_CreateListViewEx(&MyApp, 10, FY_LIST, 340, 260, OnWinClick);

    GUI_CreateLabel(&MyApp, 364, FY_INFO_LBL, "Detalhes / ajuda:");
    InfoMemo = GUI_CreateMemo(&MyApp, 364, FY_INFO, 386, 260);
    if (InfoMemo && InfoMemo->KernelHandle)
        gui_set_prop((void*)InfoMemo->KernelHandle, PROP_COLOR, COR_BRANCO);

    LblStatus = GUI_CreateLabel(&MyApp, 10, FY_STAT, "Selecione uma ferramenta.");

    Reg(BtnDetectar); Reg(BtnRefresh); Reg(BtnFront); Reg(BtnFechar);
    for (int i = 0; i < N_TOOLS; i++) Reg(g_tools[i].btn);
}

/* ============================================================================
   [16] MAIN
============================================================================ */

int main(int argc, char* argv[]) {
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
    Detectar_Ferramentas();
    Atualizar_Painel();
    Set_Status("Selecione uma ferramenta.");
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

        /* Auto-refresh do painel: roda mesmo sem foco, e um monitor */
        g_refresh_conta++;
        if (g_refresh_conta >= REFRESH_TICKS) {
            g_refresh_conta = 0;
            int antes = g_njan;
            Coletar_Janelas();
            if (g_njan != antes) {
                if (g_sel >= g_njan) g_sel = -1;
                Preencher_Lista();
                Mostrar_Info();
                if (focado) redraw = true;
            } else {
                /* so o marcador de foco pode ter mudado */
                Preencher_Lista();
                if (focado) redraw = true;
            }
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
           MOUSE — dois caminhos:
           - InfoMemo: TODO evento passa (arrasto de selecao)
           - Botoes / Lista: debounce de CLICK_COOLDOWN frames
           Release apos CLICK_QUIET frames sem evento nenhum.
           ================================================================ */
        if (click_cooldown > 0) click_cooldown--;

        if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
            IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
            click_quiet = 0;

            if (focado) {
                int rx = IPC_WINDOW_LIST[my_app_slot].local_click_x;
                int ry = IPC_WINDOW_LIST[my_app_slot].local_click_y;
                ultimo_x = rx; ultimo_y = ry;

                if (Clique_Em_Texto(rx, ry)) {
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

    sys_exit();
    return 0;
}
