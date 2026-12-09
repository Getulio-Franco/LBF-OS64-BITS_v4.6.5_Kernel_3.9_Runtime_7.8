/* ============================================================================
   GERENCIADOR DE TAREFAS v2.1 - LBF-OS64BITS
   Nativo Ring 3 - sem libc

   Correcoes v2.1 (arrasto de selecao no EditPath e no DetailMemo):
   - Edit/Memo recebem TODO evento de mouse, sem click_cooldown. Antes o
     cooldown descartava os movimentos do arrasto e a ancora era resetada
     a cada passo, entao nada ficava selecionado.
   - GUI_MouseRelease so apos CLICK_QUIET frames SEM evento nenhum.
   - [ESPECIFICO DESTE APP] O auto-refresh chamava Mostrar_Detalhes(), que
     faz GUI_Memo_Clear + AddStr e destruia a selecao em curso no painel.
     Agora o refresh dos detalhes fica suspenso enquanto houver selecao
     ativa no DetailMemo, ou enquanto o mouse estiver pressionado nele.

   Duas visoes lado a lado:
   - PROCESSOS: sys_get_ps_data (pid, nome, estado)
   - JANELAS:   IPC_WINDOW_LIST (slot, titulo, foco, buffers)

   Recursos:
   - Auto-refresh configuravel (1s / 2s / 5s / off)
   - Selecao por clique, duplo clique abre detalhes
   - Finalizar processo (com guarda de PIDs de sistema)
   - Fechar janela / Trazer para frente (via IPC)
   - Executar .elf com caminho digitado ou presets
   - Painel de detalhes com texto selecionavel/copiavel
   - Barra de status com contadores e uptime
   - F5 atualiza, Del finaliza, Enter detalhes, setas navegam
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
   [1] CONFIGURACAO
============================================================================ */

#define APP_TITLE   "Gerenciador de Tarefas v2.1"

#define WIN_W       800
#define WIN_H       580

#define MAX_PROC    64
#define NAME_LEN    64
#define MSG_LEN     192
#define PATH_CAP    128

/* PIDs abaixo disso sao do kernel/shell: nao deixa matar */
#define PID_PROTEGIDO 5

#define K_UP        17
#define K_DOWN      18
#define K_DELETE    127
#define K_ESC       27
#define K_F5        133

#define DBLCLICK_TICKS 45
#define CLICK_COOLDOWN 8
#define CLICK_QUIET    3

/* Faixas verticais do layout, sem sobreposicao */
#define FY_TOP_LBL   40
#define FY_TOP_BTN   38
#define FY_LIST_LBL  74
#define FY_LIST      92
#define FY_DET_LBL   350
#define FY_DET       368
#define FY_ACT_LBL   472
#define FY_ACT_BTN   490
#define FY_EXEC_LBL  524
#define FY_EXEC      540

int my_app_slot = -1;
TGUIEnvironment MyApp;

/* --- Componentes --- */
static TGUIControl* BtnRefresh  = NULL;
static TGUIControl* BtnAuto     = NULL;
static TGUIControl* ProcList    = NULL;
static TGUIControl* WinList     = NULL;
static TGUIControl* DetailMemo  = NULL;
static TGUIControl* LblDetail   = NULL;
static TGUIControl* BtnKill     = NULL;
static TGUIControl* BtnClose    = NULL;
static TGUIControl* BtnFront    = NULL;
static TGUIControl* BtnExec     = NULL;
static TGUIControl* EditPath    = NULL;
static TGUIControl* LblCount    = NULL;
static TGUIControl* LblStatus   = NULL;
static TGUIControl* LblUptime   = NULL;

/* ============================================================================
   [2] ESTADO
============================================================================ */

static TProcessInfo g_proc[MAX_PROC];
static int  g_proc_count = 0;

typedef struct {
    int      slot;
    uint64_t pid;
    char     title[NAME_LEN];
    int      w, h;
    bool     ativo;
    bool     focado;
} WinInfo;

static WinInfo g_win[MAX_EXTERNAL_APPS];
static int  g_win_count = 0;

static int  sel_origem = 0;
static int  sel_proc   = -1;
static int  sel_win    = -1;

static int  g_last_idx  = -1;
static int  g_last_tick = 0;
static int  g_now_tick  = 0;

static const int AUTO_OPCOES[4] = { 0, 62, 125, 312 };
static const char* AUTO_NOME[4] = { "AUTO: OFF", "AUTO: 1s", "AUTO: 2s", "AUTO: 5s" };
static int  auto_modo = 1;
static int  auto_conta = 0;

static char status_msg[MSG_LEN] = "Pronto.";

/* [NOVO v2.1] Protecao da selecao no painel contra o auto-refresh */
static bool detalhes_sujos = false;   /* precisa reescrever quando liberar */
static bool mouse_no_texto = false;   /* botao pressionado sobre Edit/Memo */

static void Atualizar_Tudo(void);
static void Mostrar_Detalhes(void);
static void Set_Status(const char* msg);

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
    Label_SetText(LblStatus, status_msg);
}

static void Focus_Set(TGUIControl* c) {
    if (!c || !c->KernelHandle) return;
    MyApp.ActiveFocus = c;
    g_focused_control = (void*)c->KernelHandle;
    gui_set_prop((void*)c->KernelHandle, PROP_SET_FOCUS, 1);
}

static bool Focus_Is(TGUIControl* c) { return c && MyApp.ActiveFocus == c; }

static void Formata_Uptime(uint64_t ticks, char* out, size_t n) {
    uint64_t seg = ticks / 62;
    uint32_t h = (uint32_t)(seg / 3600);
    uint32_t m = (uint32_t)((seg % 3600) / 60);
    uint32_t s = (uint32_t)(seg % 60);

    char num[16];
    out[0] = '\0';
    if (h < 10) s_cat(out, n, "0");
    IntToStr((int)h, num); s_cat(out, n, num); s_cat(out, n, ":");
    if (m < 10) s_cat(out, n, "0");
    IntToStr((int)m, num); s_cat(out, n, num); s_cat(out, n, ":");
    if (s < 10) s_cat(out, n, "0");
    IntToStr((int)s, num); s_cat(out, n, num);
}

/* [NOVO v2.1] O ponto caiu num campo de texto editavel? */
static bool Clique_Em_Texto(int rx, int ry) {
    TGUIControl* alvos[] = { EditPath, DetailMemo };
    for (size_t i = 0; i < sizeof(alvos) / sizeof(alvos[0]); i++) {
        TGUIControl* c = alvos[i];
        if (c && rx >= c->Left && rx < c->Left + c->Width &&
                 ry >= c->Top  && ry < c->Top  + c->Height) return true;
    }
    return false;
}

/* [NOVO v2.1] Ha selecao viva no painel de detalhes? Se sim, o auto-refresh
   nao pode reescrever o memo, senao a selecao morre no meio do arrasto. */
static bool Detalhes_Ocupados(void) {
    if (mouse_no_texto) return true;
    if (DetailMemo && GUI_Memo_HasSelection(DetailMemo)) return true;
    return false;
}

/* ============================================================================
   [4] COLETA DE DADOS
============================================================================ */

static void Coletar_Processos(void) {
    for (int i = 0; i < MAX_PROC; i++) {
        g_proc[i].pid = 0;
        g_proc[i].name[0] = '\0';
        g_proc[i].state = 0;
    }

    int n = sys_get_ps_data(g_proc, MAX_PROC);
    if (n < 0) n = 0;
    if (n > MAX_PROC) n = MAX_PROC;

    int w = 0;
    for (int i = 0; i < n; i++) {
        if (g_proc[i].pid == 0) continue;
        if (w != i) g_proc[w] = g_proc[i];
        w++;
    }
    g_proc_count = w;
}

static void Coletar_Janelas(void) {
    g_win_count = 0;

    ipc_lock(&IPC_CONTROL->lock);

    for (int s = 5; s < MAX_EXTERNAL_APPS; s++) {
        if (IPC_WINDOW_LIST[s].pid == 0) continue;

        WinInfo* wi = &g_win[g_win_count];
        wi->slot   = s;
        wi->pid    = IPC_WINDOW_LIST[s].pid;
        wi->w      = IPC_WINDOW_LIST[s].width;
        wi->h      = IPC_WINDOW_LIST[s].height;
        wi->ativo  = (IPC_WINDOW_LIST[s].is_active != 0);
        wi->focado = (IPC_CONTROL->active_focus_slot == s);
        s_copy(wi->title, sizeof(wi->title), (const char*)IPC_WINDOW_LIST[s].title);

        if (!wi->title[0]) s_copy(wi->title, sizeof(wi->title), "(sem titulo)");

        g_win_count++;
        if (g_win_count >= MAX_EXTERNAL_APPS) break;
    }

    ipc_unlock(&IPC_CONTROL->lock);
}

/* ============================================================================
   [5] PREENCHER LISTAS
============================================================================ */

static const char* Nome_Estado(int st) {
    switch (st) {
        case 1:  return "RUNNING";
        case 0:  return "READY";
        case 2:  return "BLOCKED";
        case 3:  return "ZOMBIE";
        default: return "OUTRO";
    }
}

static void Preencher_Listas(void) {
    if (ProcList) {
        int idx_antigo = ProcList->LVItemIndex;

        GUI_ListView_Clear(ProcList);

        for (int i = 0; i < g_proc_count; i++) {
            char nome[NAME_LEN];
            s_copy(nome, sizeof(nome), g_proc[i].name);
            if (!nome[0]) s_copy(nome, sizeof(nome), "(sem nome)");

            GUI_ListView_AddItem(ProcList, nome,
                                 (uint32_t)g_proc[i].pid,
                                 (uint8_t)g_proc[i].state);
        }

        if (idx_antigo >= 0 && idx_antigo < g_proc_count)
            GUI_ListView_SetIndex(ProcList, idx_antigo);
    }

    if (WinList) {
        int idx_antigo = WinList->LVItemIndex;

        GUI_ListView_Clear(WinList);

        for (int i = 0; i < g_win_count; i++) {
            char nome[NAME_LEN];
            nome[0] = '\0';
            if (g_win[i].focado) s_cat(nome, sizeof(nome), "* ");
            s_cat(nome, sizeof(nome), g_win[i].title);

            GUI_ListView_AddItem(WinList, nome,
                                 (uint32_t)g_win[i].slot,
                                 g_win[i].ativo ? 0x10 : 0x00);
        }

        if (idx_antigo >= 0 && idx_antigo < g_win_count)
            GUI_ListView_SetIndex(WinList, idx_antigo);
    }
}

static void Atualizar_Contadores(void) {
    char buf[MSG_LEN], num[16];

    buf[0] = '\0';
    IntToStr(g_proc_count, num); s_cat(buf, sizeof(buf), num);
    s_cat(buf, sizeof(buf), " processos | ");
    IntToStr(g_win_count, num);  s_cat(buf, sizeof(buf), num);
    s_cat(buf, sizeof(buf), " janelas | foco slot ");
    IntToStr(IPC_CONTROL->active_focus_slot, num);
    s_cat(buf, sizeof(buf), num);
    Label_SetText(LblCount, buf);

    char up[32];
    Formata_Uptime(get_system_ticks(), up, sizeof(up));
    buf[0] = '\0';
    s_cat(buf, sizeof(buf), "uptime ");
    s_cat(buf, sizeof(buf), up);
    Label_SetText(LblUptime, buf);
}

static void Atualizar_Tudo(void) {
    Coletar_Processos();
    Coletar_Janelas();
    Preencher_Listas();
    Atualizar_Contadores();

    if (sel_origem == 0 && sel_proc >= g_proc_count) sel_proc = -1;
    if (sel_origem == 1 && sel_win  >= g_win_count)  sel_win  = -1;

    /* [FIX v2.1] Nao reescreve o painel se o usuario esta selecionando la.
       Marca como sujo para atualizar assim que liberar. */
    if (Detalhes_Ocupados()) {
        detalhes_sujos = true;
        return;
    }

    Mostrar_Detalhes();
    detalhes_sujos = false;
}

/* ============================================================================
   [6] PAINEL DE DETALHES
============================================================================ */

static void Linha(TGUIControl* memo, const char* rotulo, const char* valor) {
    char buf[MSG_LEN];
    buf[0] = '\0';
    s_cat(buf, sizeof(buf), rotulo);
    s_cat(buf, sizeof(buf), valor);
    s_cat(buf, sizeof(buf), "\n");
    GUI_Memo_AddStr(memo, buf);
}

static void Mostrar_Detalhes(void) {
    if (!DetailMemo) return;

    GUI_Memo_Clear(DetailMemo);

    char num[24];

    if (sel_origem == 0 && sel_proc >= 0 && sel_proc < g_proc_count) {
        TProcessInfo* p = &g_proc[sel_proc];

        Label_SetText(LblDetail, "Detalhes do processo:");

        IntToStr((int)p->pid, num);
        Linha(DetailMemo, "PID        : ", num);
        Linha(DetailMemo, "Nome       : ", p->name[0] ? p->name : "(sem nome)");
        Linha(DetailMemo, "Estado     : ", Nome_Estado(p->state));

        int achou = -1;
        for (int i = 0; i < g_win_count; i++)
            if (g_win[i].pid == p->pid) { achou = i; break; }

        if (achou >= 0) {
            IntToStr(g_win[achou].slot, num);
            Linha(DetailMemo, "Janela slot: ", num);
            Linha(DetailMemo, "Titulo     : ", g_win[achou].title);

            char dim[48];
            dim[0] = '\0';
            IntToStr(g_win[achou].w, num); s_cat(dim, sizeof(dim), num);
            s_cat(dim, sizeof(dim), " x ");
            IntToStr(g_win[achou].h, num); s_cat(dim, sizeof(dim), num);
            Linha(DetailMemo, "Dimensao   : ", dim);
        } else {
            Linha(DetailMemo, "Janela     : ", "nenhuma (sem GUI)");
        }

        if (p->pid < PID_PROTEGIDO)
            Linha(DetailMemo, "Protegido  : ", "sim (kernel/shell)");

        return;
    }

    if (sel_origem == 1 && sel_win >= 0 && sel_win < g_win_count) {
        WinInfo* wi = &g_win[sel_win];

        Label_SetText(LblDetail, "Detalhes da janela:");

        IntToStr(wi->slot, num);
        Linha(DetailMemo, "Slot IPC   : ", num);
        Linha(DetailMemo, "Titulo     : ", wi->title);
        IntToStr((int)wi->pid, num);
        Linha(DetailMemo, "PID dono   : ", num);

        char dim[48];
        dim[0] = '\0';
        IntToStr(wi->w, num); s_cat(dim, sizeof(dim), num);
        s_cat(dim, sizeof(dim), " x ");
        IntToStr(wi->h, num); s_cat(dim, sizeof(dim), num);
        Linha(DetailMemo, "Dimensao   : ", dim);

        Linha(DetailMemo, "Ativa      : ", wi->ativo  ? "sim" : "nao");
        Linha(DetailMemo, "Com foco   : ", wi->focado ? "sim" : "nao");

        ipc_lock(&IPC_CONTROL->lock);
        uint64_t b0 = IPC_WINDOW_LIST[wi->slot].buffer_ptr_0;
        uint64_t b1 = IPC_WINDOW_LIST[wi->slot].buffer_ptr_1;
        int ab = IPC_WINDOW_LIST[wi->slot].active_buffer;
        int px = (int)IPC_WINDOW_LIST[wi->slot].x;
        int py = (int)IPC_WINDOW_LIST[wi->slot].y;
        ipc_unlock(&IPC_CONTROL->lock);

        Linha(DetailMemo, "Buffer ativo: ", ab == 0 ? "0" : "1");
        Linha(DetailMemo, "Buffers     : ",
              (b0 && b1) ? "ambos ok" :
              (b0 || b1) ? "UM NULO (falha de aloc)" : "AMBOS NULOS");

        char pos[48];
        pos[0] = '\0';
        IntToStr(px, num); s_cat(pos, sizeof(pos), num);
        s_cat(pos, sizeof(pos), ", ");
        IntToStr(py, num); s_cat(pos, sizeof(pos), num);
        Linha(DetailMemo, "Posicao    : ", pos);

        return;
    }

    Label_SetText(LblDetail, "Detalhes: (selecione um item)");
    GUI_Memo_AddStr(DetailMemo, "Clique num processo ou numa janela\n");
    GUI_Memo_AddStr(DetailMemo, "para ver os detalhes aqui.\n\n");
    GUI_Memo_AddStr(DetailMemo, "Arraste para selecionar, Ctrl+C copia.\n");
    GUI_Memo_AddStr(DetailMemo, "A lista de janelas mostra o estado real\n");
    GUI_Memo_AddStr(DetailMemo, "do compositor IPC: slot, buffers, foco.\n");
}

/* ============================================================================
   [7] ACOES
============================================================================ */

static uint64_t PID_Alvo(void) {
    if (sel_origem == 0 && sel_proc >= 0 && sel_proc < g_proc_count)
        return g_proc[sel_proc].pid;
    if (sel_origem == 1 && sel_win >= 0 && sel_win < g_win_count)
        return g_win[sel_win].pid;
    return 0;
}

static void Finalizar_Processo(void) {
    uint64_t pid = PID_Alvo();

    if (pid == 0) { Set_Status("Selecione um processo ou janela."); return; }

    if (pid < PID_PROTEGIDO) {
        Set_Status("PID protegido (kernel/shell): nao pode finalizar.");
        return;
    }

    if (pid == (uint64_t)sys_get_pid()) {
        Set_Status("Nao posso finalizar a mim mesmo.");
        return;
    }

    ipc_lock(&IPC_CONTROL->lock);
    for (int s = 5; s < MAX_EXTERNAL_APPS; s++) {
        if (IPC_WINDOW_LIST[s].pid == pid) {
            IPC_WINDOW_LIST[s].is_active = 0;
            if (IPC_CONTROL->active_focus_slot == s)
                IPC_CONTROL->active_focus_slot = -1;
        }
    }
    ipc_unlock(&IPC_CONTROL->lock);

    sys_sleep(20);

    int rc = sys_kill(pid);

    char msg[MSG_LEN], num[16];
    IntToStr((int)pid, num);
    msg[0] = '\0';
    if (rc == 0) {
        s_cat(msg, sizeof(msg), "PID ");
        s_cat(msg, sizeof(msg), num);
        s_cat(msg, sizeof(msg), " finalizado.");
    } else {
        s_cat(msg, sizeof(msg), "Falha ao finalizar PID ");
        s_cat(msg, sizeof(msg), num);
        s_cat(msg, sizeof(msg), " (rc ");
        IntToStr(rc, num); s_cat(msg, sizeof(msg), num);
        s_cat(msg, sizeof(msg), ")");
    }
    Set_Status(msg);

    sel_proc = -1; sel_win = -1;
    Atualizar_Tudo();
}

static void Fechar_Janela(void) {
    if (sel_origem != 1 || sel_win < 0 || sel_win >= g_win_count) {
        Set_Status("Selecione uma janela na lista da direita.");
        return;
    }

    int slot = g_win[sel_win].slot;

    ipc_lock(&IPC_CONTROL->lock);
    IPC_WINDOW_LIST[slot].is_active = 0;
    if (IPC_CONTROL->active_focus_slot == slot)
        IPC_CONTROL->active_focus_slot = -1;
    ipc_unlock(&IPC_CONTROL->lock);

    char msg[MSG_LEN], num[16];
    IntToStr(slot, num);
    msg[0] = '\0';
    s_cat(msg, sizeof(msg), "Janela slot ");
    s_cat(msg, sizeof(msg), num);
    s_cat(msg, sizeof(msg), " fechada (processo continua vivo).");
    Set_Status(msg);

    Atualizar_Tudo();
}

static void Trazer_Para_Frente(void) {
    if (sel_origem != 1 || sel_win < 0 || sel_win >= g_win_count) {
        Set_Status("Selecione uma janela na lista da direita.");
        return;
    }

    int slot = g_win[sel_win].slot;

    ipc_lock(&IPC_CONTROL->lock);
    if (IPC_WINDOW_LIST[slot].is_active) {
        /* Pede ao Explorer para mover no z_stack E dar foco.
           So mexer no active_focus_slot nao muda a ordem de desenho. */
        IPC_CONTROL->raise_request = slot;
        IPC_CONTROL->active_focus_slot = slot;
    }
    ipc_unlock(&IPC_CONTROL->lock);

    char msg[MSG_LEN], num[16];
    IntToStr(slot, num);
    msg[0] = '\0';
    s_cat(msg, sizeof(msg), "Slot ");
    s_cat(msg, sizeof(msg), num);
    s_cat(msg, sizeof(msg), " trazido para frente.");
    Set_Status(msg);

    Atualizar_Tudo();
}

/* ============================================================================
   Executar_Path — mesmo padrao do Trazer_Para_Frente que funciona:
   escreve DIRETO em raise_request + active_focus_slot, sem helper.
   
   Diferenca: a janela ainda nao existe quando o sys_exec retorna, entao
   esperamos o slot aparecer. Identificamos a janela nova pelo PID que nao
   estava na lista de antes.
============================================================================ */
static void Executar_Path(void) {
    char caminho[PATH_CAP];
    s_copy(caminho, sizeof(caminho), edit_text(EditPath));

    if (!caminho[0]) { Set_Status("Digite o caminho do .elf."); return; }

    /* --- 1. Lista dos PIDs que JA existiam antes do exec --- */
    uint64_t pids_antes[MAX_EXTERNAL_APPS];
    int n_antes = 0;

    ipc_lock(&IPC_CONTROL->lock);
    for (int s = 5; s < MAX_EXTERNAL_APPS; s++) {
        if (IPC_WINDOW_LIST[s].pid != 0 && n_antes < MAX_EXTERNAL_APPS) {
            pids_antes[n_antes++] = IPC_WINDOW_LIST[s].pid;
        }
    }
    ipc_unlock(&IPC_CONTROL->lock);

    /* --- 2. Executa --- */
    int rc = sys_exec(caminho);

    char msg[MSG_LEN], num[16];
    msg[0] = '\0';
    if (rc == 0) {
        s_cat(msg, sizeof(msg), "Executando ");
        s_cat(msg, sizeof(msg), caminho);
        GUI_Edit_SetText(EditPath, "");
    } else if (rc == -1) {
        s_cat(msg, sizeof(msg), "Caminho invalido: ");
        s_cat(msg, sizeof(msg), caminho);
    } else if (rc == -2) {
        s_cat(msg, sizeof(msg), "Sistema ocupado (sem slot livre). Tente de novo.");
    } else {
        s_cat(msg, sizeof(msg), "Falha ao executar (rc ");
        IntToStr(rc, num); s_cat(msg, sizeof(msg), num);
        s_cat(msg, sizeof(msg), ")");
    }
    Set_Status(msg);

    if (rc != 0) { Atualizar_Tudo(); return; }

    /* --- 3. Espera a janela nova e escreve nos DOIS campos, igual ao
              Trazer_Para_Frente. Sem helper, sem intermediario. --- */
    int slot_novo = -1;

    for (int tentativa = 0; tentativa < 60; tentativa++) {
        sys_sleep(16);

        ipc_lock(&IPC_CONTROL->lock);

        for (int s = 5; s < MAX_EXTERNAL_APPS; s++) {
            if (IPC_WINDOW_LIST[s].pid == 0) continue;
            if (!IPC_WINDOW_LIST[s].is_active) continue;

            /* Este PID ja existia antes? Entao nao e o novo. */
            bool ja_existia = false;
            for (int i = 0; i < n_antes; i++) {
                if (pids_antes[i] == IPC_WINDOW_LIST[s].pid) { ja_existia = true; break; }
            }
            if (ja_existia) continue;

            slot_novo = s;
            break;
        }

        if (slot_novo >= 0) {
            /* >>> EXATAMENTE o que o Trazer_Para_Frente faz <<< */
            IPC_CONTROL->raise_request     = slot_novo;
            IPC_CONTROL->active_focus_slot = slot_novo;
            ipc_unlock(&IPC_CONTROL->lock);
            break;
        }

        ipc_unlock(&IPC_CONTROL->lock);
    }

    if (slot_novo >= 0) {
        msg[0] = '\0';
        s_cat(msg, sizeof(msg), caminho);
        s_cat(msg, sizeof(msg), " na frente (slot ");
        IntToStr(slot_novo, num); s_cat(msg, sizeof(msg), num);
        s_cat(msg, sizeof(msg), ").");
        Set_Status(msg);
    } else {
        Set_Status("Executado, mas a janela nao apareceu no prazo.");
    }

    Atualizar_Tudo();
}

static void Ciclar_Auto(void) {
    auto_modo = (auto_modo + 1) % 4;
    auto_conta = 0;
    Set_Status(AUTO_NOME[auto_modo]);

    if (BtnAuto && BtnAuto->KernelHandle)
        gui_set_prop((void*)BtnAuto->KernelHandle, PROP_CAPTION,
                     (uintptr_t)AUTO_NOME[auto_modo]);
}

/* ============================================================================
   [8] CALLBACKS
============================================================================ */

static void OnRefresh(void* s) { (void)s; Atualizar_Tudo(); Set_Status("Lista atualizada."); }
static void OnAuto(void* s)    { (void)s; Ciclar_Auto(); }
static void OnKill(void* s)    { (void)s; Finalizar_Processo(); }
static void OnClose(void* s)   { (void)s; Fechar_Janela(); }
static void OnFront(void* s)   { (void)s; Trazer_Para_Frente(); }
static void OnExec(void* s)    { (void)s; Executar_Path(); }

static void Exe_Preset(const char* path) {
    GUI_Edit_SetText(EditPath, path);
    Executar_Path();
}
static void OnExeGfile(void* s)  { (void)s; Exe_Preset("gfileico.elf"); }
static void OnExeEditor(void* s) { (void)s; Exe_Preset("editor.elf"); }
static void OnExePaint(void* s)  { (void)s; Exe_Preset("paint.elf"); }
static void OnExeTerm(void* s)   { (void)s; Exe_Preset("terminal.elf"); }

/* ============================================================================
   [9] SELECAO NAS LISTAS
============================================================================ */

static void Sel_Proc(int idx, bool allow_open) {
    if (!ProcList) return;
    if (idx < 0 || idx >= g_proc_count) { sel_proc = -1; return; }

    bool dbl = allow_open && idx == g_last_idx &&
               (g_now_tick - g_last_tick) >= 0 &&
               (g_now_tick - g_last_tick) <= DBLCLICK_TICKS;

    g_last_idx = idx; g_last_tick = g_now_tick;

    sel_origem = 0;
    sel_proc = idx;
    sel_win = -1;

    if (WinList) GUI_ListView_SetIndex(WinList, -1);

    /* Trocar de item na lista e intencao explicita: reescreve o painel
       mesmo que houvesse selecao lá. */
    Mostrar_Detalhes();
    detalhes_sujos = false;

    if (dbl && DetailMemo) Focus_Set(DetailMemo);
}

static void Sel_Win(int idx, bool allow_open) {
    if (!WinList) return;
    if (idx < 0 || idx >= g_win_count) { sel_win = -1; return; }

    bool dbl = allow_open && idx == g_last_idx &&
               (g_now_tick - g_last_tick) >= 0 &&
               (g_now_tick - g_last_tick) <= DBLCLICK_TICKS;

    g_last_idx = idx; g_last_tick = g_now_tick;

    sel_origem = 1;
    sel_win = idx;
    sel_proc = -1;

    if (ProcList) GUI_ListView_SetIndex(ProcList, -1);

    Mostrar_Detalhes();
    detalhes_sujos = false;

    if (dbl && DetailMemo) Focus_Set(DetailMemo);
}

static void OnProcClick(void* sender, int index) { (void)sender; Sel_Proc(index, true); }
static void OnWinClick(void* sender, int index)  { (void)sender; Sel_Win(index, true); }

static void List_Move(int delta) {
    TGUIControl* lv = (sel_origem == 1) ? WinList : ProcList;
    int count = (sel_origem == 1) ? g_win_count : g_proc_count;
    if (!lv || count <= 0) return;

    int idx = lv->LVItemIndex;
    if (idx < 0) idx = (delta > 0) ? 0 : count - 1;
    else idx += delta;

    GUI_ListView_SetIndex(lv, idx);

    if (sel_origem == 1) Sel_Win(lv->LVItemIndex, false);
    else                 Sel_Proc(lv->LVItemIndex, false);
}

/* ============================================================================
   [10] TECLADO
============================================================================ */

static bool Handle_Key(char key) {
    if (key == 0) return false;
    unsigned char k = (unsigned char)key;

    if (k == K_F5) { Atualizar_Tudo(); Set_Status("Lista atualizada."); return true; }

    /* [FIX v2.1] Del so finaliza se o foco NAO esta num campo de texto.
       Senao o Delete do editor apagaria caractere E mataria processo. */
    if (k == K_DELETE) {
        if (Focus_Is(EditPath) || Focus_Is(DetailMemo)) return false;
        Finalizar_Processo();
        return true;
    }

    if (k == '\n' || k == '\r') {
        if (Focus_Is(EditPath)) { Executar_Path(); return true; }
        /* No Memo, Enter deve inserir quebra de linha: deixa passar */
        if (Focus_Is(DetailMemo)) return false;
        if (DetailMemo) { Focus_Set(DetailMemo); return true; }
    }

    if (Focus_Is(ProcList) || Focus_Is(WinList)) {
        if (k == K_UP)   { List_Move(-1); return true; }
        if (k == K_DOWN) { List_Move(+1); return true; }
    }

    if (k == K_ESC) {
        if (Focus_Is(DetailMemo) || Focus_Is(EditPath)) {
            /* Esc sai do texto e volta para a lista */
            if (sel_origem == 1 && WinList) Focus_Set(WinList);
            else if (ProcList)              Focus_Set(ProcList);
            return true;
        }
        if (sel_origem == 1 && WinList) Focus_Set(WinList);
        else if (ProcList)              Focus_Set(ProcList);
        return true;
    }

    return false;
}

/* ============================================================================
   [11] IPC / JANELA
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
   [12] LAYOUT
============================================================================ */

static void Criar_Layout(void) {
    /* --- Topo --- */
    BtnRefresh = GUI_CreateButton(&MyApp, 10,  FY_TOP_BTN, 110, 26, "ATUALIZAR", OnRefresh);
    BtnAuto    = GUI_CreateButton(&MyApp, 128, FY_TOP_BTN, 110, 26, AUTO_NOME[auto_modo], OnAuto);

    LblCount  = GUI_CreateLabel(&MyApp, 250, FY_TOP_LBL, "0 processos | 0 janelas");
    LblUptime = GUI_CreateLabel(&MyApp, 640, FY_TOP_LBL, "uptime 00:00:00");

    /* --- Duas listas lado a lado --- */
    GUI_CreateLabel(&MyApp, 10,  FY_LIST_LBL, "Processos (PID a direita):");
    ProcList = GUI_CreateListViewEx(&MyApp, 10, FY_LIST, 380, 250, OnProcClick);

    GUI_CreateLabel(&MyApp, 402, FY_LIST_LBL, "Janelas IPC (* = com foco):");
    WinList = GUI_CreateListViewEx(&MyApp, 402, FY_LIST, 388, 250, OnWinClick);

    /* --- Detalhes --- */
    LblDetail = GUI_CreateLabel(&MyApp, 10, FY_DET_LBL, "Detalhes: (selecione um item)");
    DetailMemo = GUI_CreateMemo(&MyApp, 10, FY_DET, 780, 96);
    if (DetailMemo && DetailMemo->KernelHandle)
        gui_set_prop((void*)DetailMemo->KernelHandle, PROP_COLOR, 0xFFFFFF);

    /* --- Acoes --- */
    GUI_CreateLabel(&MyApp, 10, FY_ACT_LBL, "Acoes:");
    BtnKill  = GUI_CreateButton(&MyApp, 10,  FY_ACT_BTN, 150, 26, "FINALIZAR PROC", OnKill);
    BtnClose = GUI_CreateButton(&MyApp, 168, FY_ACT_BTN, 150, 26, "FECHAR JANELA",  OnClose);
    BtnFront = GUI_CreateButton(&MyApp, 326, FY_ACT_BTN, 150, 26, "TRAZER FRENTE",  OnFront);

    TGUIControl* p1 = GUI_CreateButton(&MyApp, 492, FY_ACT_BTN, 72, 26, "ARQ",   OnExeGfile);
    TGUIControl* p2 = GUI_CreateButton(&MyApp, 570, FY_ACT_BTN, 72, 26, "EDIT",  OnExeEditor);
    TGUIControl* p3 = GUI_CreateButton(&MyApp, 648, FY_ACT_BTN, 72, 26, "PAINT", OnExePaint);
    TGUIControl* p4 = GUI_CreateButton(&MyApp, 726, FY_ACT_BTN, 64, 26, "TERM",  OnExeTerm);

    /* --- Executar --- */
    GUI_CreateLabel(&MyApp, 10, FY_EXEC_LBL, "Executar:");
    EditPath = GUI_CreateEdit(&MyApp, 80, FY_EXEC, 590, 25, "", NULL);
    BtnExec  = GUI_CreateButton(&MyApp, 678, FY_EXEC, 112, 25, "EXECUTAR", OnExec);

    LblStatus = GUI_CreateLabel(&MyApp, 300, FY_DET_LBL, "Pronto.");

    Reg(BtnRefresh); Reg(BtnAuto); Reg(BtnKill); Reg(BtnClose);
    Reg(BtnFront); Reg(BtnExec);
    Reg(p1); Reg(p2); Reg(p3); Reg(p4);
}

/* ============================================================================
   [13] MAIN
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

    if (MyApp.MainWindow)
        gui_set_prop(MyApp.MainWindow, PROP_COLOR, 0xC0C0C0);

    Criar_Layout();

    Atualizar_Tudo();
    Set_Status("F5 atualiza | Del finaliza | Arrastar seleciona nos detalhes");

    if (ProcList) Focus_Set(ProcList);

    Flush_Grafico_Janela();

    while (1) {
        g_now_tick++;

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

        /* --- AUTO-REFRESH ---
           Roda mesmo sem foco: e um monitor. Mas Atualizar_Tudo protege
           o painel de detalhes quando ha selecao em curso la. */
        if (AUTO_OPCOES[auto_modo] > 0) {
            auto_conta++;
            if (auto_conta >= AUTO_OPCOES[auto_modo]) {
                auto_conta = 0;
                Atualizar_Tudo();
                if (focado) redraw = true;
            }
        }

        /* --- TECLADO --- */
        if (focado) {
            char key = Obter_Tecla_Entrada();
            if (key != 0) {
                if (!Handle_Key(key)) GUI_ProcessKeyboard(&MyApp, key);
                redraw = true;
            }
        }

        /* ================================================================
           MOUSE — dois caminhos:
           - EditPath / DetailMemo: TODO evento passa (arrasto)
           - Botoes / Listas: com click_cooldown
           Release apos CLICK_QUIET frames sem evento.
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
                    /* Sem cooldown: cada movimento alimenta o arrasto */
                    mouse_down = 1;
                    mouse_no_texto = true;
                    mouse_hold_timer = 0;
                    events_process_mouse(rx, ry, 1, 0);
                    if (GUI_ProcessMouseClick(&MyApp, rx, ry)) redraw = true;
                }
                else if (click_cooldown == 0) {
                    click_cooldown   = CLICK_COOLDOWN;
                    mouse_hold_timer = 3;
                    mouse_down = 1;
                    mouse_no_texto = false;

                    for (int i = 0; i < n_botoes; i++) {
                        TGUIControl* b = Botoes[i];
                        if (b && rx >= b->Left && rx < b->Left + b->Width &&
                                 ry >= b->Top  && ry < b->Top  + b->Height) {
                            Button_Press(b);
                            break;
                        }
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

        /* Release real: alguns frames SEM evento nenhum */
        if (click_quiet >= CLICK_QUIET && mouse_down) {
            events_process_mouse(ultimo_x, ultimo_y, 0, 0);
            GUI_MouseRelease(&MyApp);
            mouse_down = 0;
            mouse_no_texto = false;

            /* [NOVO v2.1] Se o refresh ficou pendente enquanto o usuario
               selecionava, aplica agora — mas so se nao sobrou selecao. */
            if (detalhes_sujos && !Detalhes_Ocupados()) {
                Mostrar_Detalhes();
                detalhes_sujos = false;
            }
            redraw = true;
        }

        if (redraw) Flush_Grafico_Janela();
        sys_sleep(focado ? 16 : 32);
    }

    sys_exit();
    return 0;
}
