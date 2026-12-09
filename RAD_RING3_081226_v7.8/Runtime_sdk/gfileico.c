/* ============================================================================
   GERENCIADOR DE ARQUIVOS v5.0 - LBF-OS64BITS
   Nativo Ring 3 - sem libc

   ---------------------------------------------------------------------------
   v5.0: NAVEGACAO DA v2.1 (COMPROVADA) + COPIA ENTRE UNIDADES
   
   A v4.0 tentou navegar com sys_fat_chdir("D:/pasta") — caminho completo
   com prefixo. Nao funcionou: a troca de unidade nao acontecia e o reload
   listava a unidade errada.
   
   A v2.1 navegava assim, e FUNCIONAVA:
       sys_fs_bind(dev)        reserva e activa a unidade
       trocar_unidade(dev)     sys_set_drive -> escreve proc->fs.dev_id
       sys_fat_chdir("/")      raiz DA UNIDADE ACTIVA
       sys_fat_chdir("pasta")  relativo, componente a componente
   
   Nunca enviava prefixo ao chdir. Esta versao volta a esse modelo.
   
   ---------------------------------------------------------------------------
   O QUE MUDA EM RELACAO A v2.1
   
   [NOVO] COPIA/MOVE ENTRE UNIDADES
   
   A v2.1 bloqueava: "entre unidades diferentes ainda nao suportado".
   Agora as OPERACOES DE ARQUIVO (copy, rename, rm, mkdir, stat) recebem
   o caminho COMPLETO com prefixo, como o terminal v6.0 faz — e o kernel
   resolve a unidade, opera e restaura. O terminal ja provou que isto
   funciona, incluindo C: <-> D:.
   
   Portanto temos dois caminhos distintos, cada um onde funciona:
     NAVEGAR  -> bind + set_drive + chdir relativo (modelo v2.1)
     OPERAR   -> syscall com caminho completo    (modelo terminal v6.0)
   
   [FIX] O bind da navegacao e SEMPRE libertado no fim (fs_close), para
   nao deixar reserva pendurada a bloquear outros processos.
   
   ---------------------------------------------------------------------------
   MANTIDO da v2.1
   ---------------------------------------------------------------------------
   Duplo clique por relogio real: mesmo indice + release do botao entre
   cliques + intervalo <= DBLCLICK_MS. O release impede o arrasto de
   selecao de contar como duplo.
   
   Sessao de filesystem atomica: bind -> troca -> navega, tudo sob a
   mesma reserva. fs_close em todos os caminhos de saida.
   
   path_canon / path_join / path_parent preservam a letra da unidade.
   Teste de raiz por unidade. Reserva libertada no fechamento.
   
   Arrasto nos Edits/Memo: TODO evento passa. Botoes com debounce.
   GUI_MouseRelease so apos 3 frames sem evento. DebugMemo fundo branco.
   Op_Exec traz a janela nova para frente com foco.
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
extern void events_process_mouse(int x, int y, int pressed, int button);
extern void* g_focused_control;

#define WIN_W 760
#define WIN_H 600
#define ATTR_DIR 0x10
#define PATH_CAP 256
#define KEY_UP 17
#define KEY_DOWN 18
#define KEY_F5 133
#define KEY_DEL 127
#define MOUSE_QUIET_RELEASE 3

#define DBLCLICK_MS      600
#define TICKS_PARA_MS(t) (t)
/* #define DIAG_DBLCLICK 1 */

int my_app_slot = -1;
TGUIEnvironment MyApp;

TGUIControl *PathEdit, *FilterEdit, *GoButton, *BtnRefresh, *BtnUp;
TGUIControl *FileList, *ActionEdit, *BtnNewDir, *BtnRename, *BtnCopy, *BtnDel;
TGUIControl *ExecEdit, *BtnExecutar, *PreviewBox, *LblPreview, *LabelStatus, *DebugMemo;

static char     g_sel_name[64] = {0};
static uint8_t  g_sel_attr = 0;
static int      g_last_idx = -1;
static uint64_t g_last_click_ms = 0;
static bool     g_click_liberado = true;
static bool     g_preview_on = false;

static void Carregar_Diretorio(const char* path);
void Log_Debug(const char* msg);
static void Flush_Grafico_Janela(void);

/* ============================================================================
   HELPERS BASICOS
============================================================================ */

static bool is_sep(char c) { return c == '/' || c == '\\'; }

static void Label_SetText(TGUIControl* lbl, const char* text) {
    if (lbl && lbl->KernelHandle && text)
        gui_set_prop((void*)lbl->KernelHandle, PROP_CAPTION, (uintptr_t)text);
}

static const char* edit_text(TGUIControl* e) {
    const char* t = e ? GUI_Edit_GetText(e) : NULL;
    return t ? t : "";
}

static void copy_edit(char* out, size_t n, TGUIControl* e) {
    if (!out || n == 0) return;
    strncpy(out, edit_text(e), n - 1);
    out[n - 1] = '\0';
}

void Log_Debug(const char* msg) {
    if (DebugMemo && msg) {
        GUI_Memo_AddStr(DebugMemo, msg);
        GUI_Memo_AddStr(DebugMemo, "\n");
        GUI_Memo_SetScroll(DebugMemo, 9999);
    }
}

static void Log_Rc(const char* prefixo, int rc) {
    char m[160], n[16];
    strcpy(m, prefixo);
    strcat(m, ": falha (rc=");
    IntToStr(rc, n);
    strcat(m, n);
    strcat(m, ")");
    Log_Debug(m);
}

static bool ends_ci(const char* s, const char* suf) {
    if (!s || !suf) return false;
    size_t ls = strlen(s), lf = strlen(suf);
    if (lf > ls) return false;
    const char* t = s + ls - lf;
    for (size_t i = 0; i < lf; i++) {
        char c1 = t[i], c2 = suf[i];
        if (c1 >= 'a' && c1 <= 'z') c1 -= 32;
        if (c2 >= 'a' && c2 <= 'z') c2 -= 32;
        if (c1 != c2) return false;
    }
    return true;
}

static bool has_ci(const char* hay, const char* needle) {
    if (!needle || !needle[0]) return true;
    if (!hay) return false;
    int lh = strlen(hay), ln = strlen(needle);
    if (ln > lh) return false;
    for (int i = 0; i <= lh - ln; i++) {
        bool ok = true;
        for (int j = 0; j < ln; j++) {
            char c1 = hay[i+j], c2 = needle[j];
            if (c1 >= 'a' && c1 <= 'z') c1 -= 32;
            if (c2 >= 'a' && c2 <= 'z') c2 -= 32;
            if (c1 != c2) { ok = false; break; }
        }
        if (ok) return true;
    }
    return false;
}

static void format_bytes(char* out, size_t n, uint32_t bytes) {
    char num[32]; const char* unit = " B";
    if (bytes >= 1048576) { UIntToStr(bytes / 1048576, num); unit = " MB"; }
    else if (bytes >= 1024) { UIntToStr(bytes / 1024, num); unit = " KB"; }
    else { UIntToStr(bytes, num); }
    strncpy(out, num, n - 1); out[n - 1] = '\0';
    strncat(out, unit, n - strlen(out) - 1);
}

static uint64_t agora_ms(void) { return TICKS_PARA_MS(get_system_ticks()); }

/* ============================================================================
   UNIDADES — C: SATA (0) | D: USB 1 (1) | E: USB 2
============================================================================ */

static char g_drive = 'C';
static int  g_ultimo_rc_drive = 0;

static int letra_para_drive(char L) {
    if (L == 'c' || L == 'C' || L == '0') return 0;
    if (L == 'd' || L == 'D' || L == '1') return 1;
    if (L == 'e' || L == 'E' || L == '2') return 2;
    return -1;
}

static char drive_para_letra(int d) {
    if (d == 0) return 'C';
    if (d == 1) return 'D';
    if (d == 2) return 'E';
    return '?';
}

static void drive_root_str(char* out, size_t n, char letra) {
    if (!out || n < 4) return;
    out[0] = letra; out[1] = ':'; out[2] = '/'; out[3] = '\0';
}

static const char* drive_motivo(void) {
    switch (g_ultimo_rc_drive) {
        case DRIVE_BUSY:   return "unidade ocupada por outro processo";
        case DRIVE_ABSENT: return "pendrive ausente ou formato nao-FAT32";
        case  0:           return "unidade invalida";
        default:           return "falha ao aceder a unidade";
    }
}

/* Troca a unidade activa. Identico a v2.1, que funcionava. */
static bool trocar_unidade(int drv) {
    if (drv < 0 || drv > 2) { g_ultimo_rc_drive = 0; return false; }

    int rc = sys_set_drive((uint8_t)drv);

    if (rc == DRIVE_ABSENT && (drv == DEV_USB1 || drv == DEV_USB2)) {
        sys_ehci_bus_retry();
        if (sys_ehci_bus_ready() == 1)
            rc = sys_set_drive((uint8_t)drv);
    }

    g_ultimo_rc_drive = rc;
    if (rc != DRIVE_OK) return false;
    sys_fs_release(); 
    g_drive = drive_para_letra(drv);
    return true;
}

static char letra_do_caminho(const char* s) {
    if (s && s[0] && s[1] == ':') {
        int d = letra_para_drive(s[0]);
        if (d >= 0) return drive_para_letra(d);
    }
    return g_drive;
}

/* ============================================================================
   MANIPULACAO DE CAMINHOS — identicas a v2.1
============================================================================ */

static void path_join(char* out, size_t n, const char* base, const char* name) {
    char raiz[8];
    drive_root_str(raiz, sizeof(raiz), letra_do_caminho(base));
    strncpy(out, base ? base : raiz, n - 1);
    out[n - 1] = '\0';
    size_t len = strlen(out);
    if (len > 0 && !is_sep(out[len - 1])) strncat(out, "/", n - len - 1);
    if (name) {
        while (*name && is_sep(*name)) name++;
        strncat(out, name, n - strlen(out) - 1);
    }
}

static void path_parent(char* out, size_t n, const char* cur) {
    char letra = letra_do_caminho(cur);
    char raiz[8];
    drive_root_str(raiz, sizeof(raiz), letra);

    strncpy(out, cur ? cur : raiz, n - 1);
    out[n - 1] = '\0';
    int len = strlen(out);
    while (len > 0 && is_sep(out[len - 1])) out[--len] = '\0';
    while (len > 0 && !is_sep(out[len - 1])) len--;

    if (len <= 2) { strncpy(out, raiz, n - 1); out[n - 1] = '\0'; }
    else out[len] = '\0';
    out[n - 1] = '\0';
}

static void path_canon(char* out, size_t n, const char* in) {
    char raiz[8];
    drive_root_str(raiz, sizeof(raiz), g_drive);

    if (!in || !in[0]) {
        strncpy(out, raiz, n - 1); out[n - 1] = '\0'; return;
    }

    char tmp[PATH_CAP];

    if (in[0] && in[1] == ':') {
        strncpy(tmp, in, PATH_CAP - 1);
        tmp[PATH_CAP - 1] = '\0';
        int d = letra_para_drive(tmp[0]);
        tmp[0] = (d >= 0) ? drive_para_letra(d) : g_drive;

        if (tmp[2] && !is_sep(tmp[2])) {
            size_t l = strlen(tmp);
            if (l < PATH_CAP - 2) {
                for (size_t k = l + 1; k > 2; k--) tmp[k] = tmp[k - 1];
                tmp[2] = '/';
            }
        } else if (!tmp[2]) {
            tmp[2] = '/'; tmp[3] = '\0';
        }
    }
    else if (is_sep(in[0])) {
        strncpy(tmp, raiz, PATH_CAP - 1);
        tmp[PATH_CAP - 1] = '\0';
        strncat(tmp, in + 1, PATH_CAP - 1 - strlen(tmp));
    }
    else {
        strncpy(tmp, raiz, PATH_CAP - 1);
        tmp[PATH_CAP - 1] = '\0';
        strncat(tmp, in, PATH_CAP - 1 - strlen(tmp));
    }

    tmp[PATH_CAP - 1] = '\0';
    for (char* p = tmp; *p; p++) if (*p == '\\') *p = '/';
    size_t len = strlen(tmp);
    while (len > 3 && tmp[len - 1] == '/') tmp[--len] = '\0';
    strncpy(out, tmp, n - 1);
    out[n - 1] = '\0';
}

static void resolve_path(char* out, size_t n, const char* cur, const char* input) {
    if (!input || !input[0]) { path_canon(out, n, cur); return; }
    if ((input[0] && input[1] == ':') || is_sep(input[0])) {
        path_canon(out, n, input); return;
    }
    char tmp[PATH_CAP];
    path_join(tmp, sizeof(tmp), cur, input);
    path_canon(out, n, tmp);
}

static const char* leaf_of(const char* path) {
    const char* last = NULL;
    for (const char* p = path; *p; p++) if (is_sep(*p)) last = p;
    return last ? last + 1 : path;
}

static const char* sem_prefixo(const char* s) {
    if (!s) return "";
    if (s[0] && s[1] == ':') s += 2;
    while (*s && is_sep(*s)) s++;
    return s;
}

/* ============================================================================
   SESSAO DE FILESYSTEM — MODELO v2.1 (COMPROVADO)
   
   ORDEM:
     1. descobre a unidade do caminho
     2. sys_fs_bind nessa unidade  <- reserva primeiro
     3. sys_set_drive se diferente <- troca so depois de reservado
     4. chdir "/" (raiz da unidade activa) + componentes RELATIVOS
     5. ... operacao ...
     6. sys_fs_release
   
   [IMPORTANTE] Nunca enviamos caminho com prefixo ao sys_fat_chdir aqui.
   A v4.0 tentou isso e a troca de unidade nao acontecia. Este modelo
   navega sempre por componentes relativos apos activar a unidade.
============================================================================ */

static bool g_fs_sessao_aberta = false;

static void fs_close(void) {
    if (g_fs_sessao_aberta) {
        sys_fs_release();
        g_fs_sessao_aberta = false;
    }
}

static bool fs_open(const char* clean) {
    if (!clean) return false;

    fs_close();

    int drv = letra_para_drive(clean[0]);
    if (clean[1] != ':' || drv < 0) {
        drv = letra_para_drive(g_drive);
        if (drv < 0) return false;
    }

    /* ==========================================================
       PASSO 1: ACTIVAR A UNIDADE *ANTES* DE RESERVAR
       
       [FIX] A ordem estava invertida. O sys_fs_bind reservava a
       unidade e depois o trocar_unidade via essa reserva e recusava
       com "ocupada". Alem disso, se o EHCI ainda nao tinha subido,
       o bind falhava e marcavamos BUSY sem tentar o bringup.
       
       O sys_set_drive faz o auto-init do EHCI + SCSI + mount e
       escreve proc->fs.dev_id. E o que o terminal usa, e funciona.
    ========================================================== */
    if (drv != letra_para_drive(g_drive)) {
        if (!trocar_unidade(drv)) return false;   /* ja fez retry do EHCI */
    } else {
        /* mesma unidade: garante que esta montada (caso do arranque,
           onde g_drive='C' mas o kernel ainda nao tem contexto) */
        int rc = sys_set_drive((uint8_t)drv);
        if (rc != DRIVE_OK) {
            if (rc == DRIVE_ABSENT && (drv == DEV_USB1 || drv == DEV_USB2)) {
                sys_ehci_bus_retry();
                if (sys_ehci_bus_ready() == 1) rc = sys_set_drive((uint8_t)drv);
            }
            if (rc != DRIVE_OK) { g_ultimo_rc_drive = rc; return false; }
        }
    }

    /* ==========================================================
       PASSO 2: reservar so agora, para a navegacao ser atomica
       
       Se outro processo estiver a operar nesta unidade, seguimos
       SEM reserva: a navegacao e leitura de metadados, o lock por
       volume dentro de cada syscall ja protege. Reservar aqui era
       o que causava o conflito.
    ========================================================== */
    if (sys_fs_bind((uint8_t)drv)) {
        g_fs_sessao_aberta = true;
    }
    /* nao falhamos se o bind recusar — apenas nao temos exclusividade */

    /* PASSO 3: raiz da unidade activa */
    if (sys_fat_chdir("/") != 0) {
        if (sys_fat_chdir("0:/") != 0) {
            fs_close();
            return false;
        }
    }

    /* PASSO 4: componentes RELATIVOS, um de cada vez */
    const char* p = clean;
    if (p[0] && p[1] == ':') p += 2;
    while (*p && is_sep(*p)) p++;

    while (*p) {
        char comp[64]; int i = 0;
        while (*p && !is_sep(*p) && i < 63) comp[i++] = *p++;
        comp[i] = '\0';
        while (*p && is_sep(*p)) p++;
        if (!comp[0] || strcmp(comp, ".") == 0) continue;
        if (strcmp(comp, "..") == 0) { fs_close(); return false; }
        if (sys_fat_chdir(comp) != 0) { fs_close(); return false; }
    }

    return true;
}

static bool fs_open_parent(const char* full) {
    if (!full) return false;

    char dir[PATH_CAP];
    strncpy(dir, full, PATH_CAP - 1);
    dir[PATH_CAP - 1] = '\0';

    char* last = NULL;
    for (char* p = dir; *p; p++) if (is_sep(*p)) last = p;

    char raiz[8];
    drive_root_str(raiz, sizeof(raiz), letra_do_caminho(full));

    if (!last) return fs_open(raiz);

    *last = '\0';
    if (strlen(dir) <= 2) return fs_open(raiz);
    return fs_open(dir);
}

static void Clear_Selection(void) {
    g_sel_name[0] = '\0'; g_sel_attr = 0;
    if (FileList) GUI_ListView_SetIndex(FileList, -1);
}

/* ============================================================================
   CARREGAMENTO DO DIRETORIO — modelo v2.1 intacto
   
   Uma sessao cobre troca de unidade + navegacao + listagem. No fim
   fs_close liberta a reserva, mas o contexto (dev_id + cwd) fica no
   processo — e o que queremos, para o readdir seguinte funcionar.
============================================================================ */
static void Carregar_Diretorio(const char* path) {
    if (!FileList) return;

    char canon[PATH_CAP];
    path_canon(canon, sizeof(canon), path);

    GUI_ListView_Clear(FileList);
    Clear_Selection();

        if (!fs_open(canon)) {
        char err[320];
        strcpy(err, "Erro: ");
        strncat(err, drive_motivo(), sizeof(err) - strlen(err) - 1);
        strncat(err, " - ", sizeof(err) - strlen(err) - 1);
        strncat(err, canon, sizeof(err) - strlen(err) - 1);
        Label_SetText(LabelStatus, err);
        Log_Debug(err);

        /* [FIX] repoe o PathEdit com o contexto REAL, nao sempre a raiz.
           Antes perdiamos o caminho onde estavamos. */
        char real[PATH_CAP];
        copy_edit(real, sizeof(real), PathEdit);
        GUI_Edit_SetText(PathEdit, real);

        Flush_Grafico_Janela();
        return;
    }

    g_drive = letra_do_caminho(canon);
    g_ultimo_rc_drive = DRIVE_OK;

    char raiz[8];
    drive_root_str(raiz, sizeof(raiz), g_drive);
    bool is_root = (strcmp(canon, raiz) == 0);

    if (!is_root) GUI_ListView_AddItem(FileList, "..", 0, ATTR_DIR);

    char filter[64];
    copy_edit(filter, sizeof(filter), FilterEdit);
    while (filter[0] == ' ') {
        char* p = filter;
        while (*p) { *p = *(p + 1); p++; }
    }

    char nome[64];
    file_info_t md;
    int idx = 0, itens = 0, pastas = 0;
    uint32_t total = 0;

    while (idx < 2048 && sys_fat_readdir(idx, nome, &md) == 1) {
        if (strcmp(nome, ".") != 0 && strcmp(nome, "..") != 0) {
            if (filter[0] == '\0' || has_ci(nome, filter)) {
                GUI_ListView_AddItem(FileList, nome, md.size, md.attributes);
                itens++;
                if (md.attributes & ATTR_DIR) pastas++;
                else total += md.size;
            }
        }
        idx++;
    }

    fs_close();

    char sz[32], ni[16], np[16], st[320];
    format_bytes(sz, sizeof(sz), total);
    IntToStr(itens, ni);
    IntToStr(pastas, np);

    st[0] = '\0';
    strcat(st, ni);   strcat(st, " itens | ");
    strcat(st, np);   strcat(st, " pastas | ");
    strcat(st, sz);   strcat(st, " | ");
    strncat(st, canon, sizeof(st) - strlen(st) - 1);

    Label_SetText(LabelStatus, st);
    GUI_Edit_SetText(PathEdit, canon);
}

static void Go_Up(void) {
    char novo[PATH_CAP];
    path_parent(novo, sizeof(novo), edit_text(PathEdit));
    Carregar_Diretorio(novo);
}
static void OnGo(void* s)      { (void)s; Carregar_Diretorio(edit_text(PathEdit)); }
static void OnRefresh(void* s) { (void)s; Carregar_Diretorio(edit_text(PathEdit)); }
static void OnUp(void* s)      { (void)s; Go_Up(); }

/* ============================================================================
   OPERACOES DE ARQUIVO
   
   [NOVO v5.0] Recebem o caminho COMPLETO com prefixo, como o terminal
   v6.0. O kernel resolve a unidade, opera sob o lock desse volume e
   restaura o contexto. Sem sessao, sem bind manual.
   
   Depois chamamos Carregar_Diretorio(cur) para refrescar — o cur foi
   lido ANTES da operacao, portanto voltamos ao mesmo sitio.
============================================================================ */

static void Op_NewDir(void) {
    char input[PATH_CAP]; copy_edit(input, sizeof(input), ActionEdit);
    while (input[0] == ' ') { char* p = input; while(*p) { *p = *(p+1); p++; } }
    if (!input[0]) return;

    char cur[PATH_CAP], full[PATH_CAP];
    copy_edit(cur, sizeof(cur), PathEdit);
    resolve_path(full, sizeof(full), cur, input);

    int res = sys_fat_mkdir(full);

    Carregar_Diretorio(cur);
    if (res == FS_SUCCESS) GUI_Edit_SetText(ActionEdit, "");
    else {
        Log_Rc("MKDIR", res);
        if (res == FS_ALREADY_EXISTS) Log_Debug("  ja existe.");
        if (res == FS_NOT_FOUND)      Log_Debug("  directorio pai nao existe.");
    }
    Flush_Grafico_Janela();
}
static void OnNewDir(void* s) { (void)s; Op_NewDir(); }

static void Op_Delete(void) {
    char target[PATH_CAP]; copy_edit(target, sizeof(target), ActionEdit);
    if (!target[0]) {
        if (!g_sel_name[0]) return;
        strncpy(target, g_sel_name, PATH_CAP - 1); target[PATH_CAP - 1] = '\0';
    }
    if (strcmp(target, "..") == 0) return;

    char cur[PATH_CAP], full[PATH_CAP];
    copy_edit(cur, sizeof(cur), PathEdit);
    resolve_path(full, sizeof(full), cur, target);

    int res = sys_fat_rm(full);

    Carregar_Diretorio(cur);
    if (res == FS_SUCCESS) { GUI_Edit_SetText(ActionEdit, ""); Clear_Selection(); }
    else Log_Rc("DEL", res);
    Flush_Grafico_Janela();
}
static void OnDelete(void* s) { (void)s; Op_Delete(); }

/* ============================================================================
   COPIAR / MOVER — COM SUPORTE A UNIDADES DIFERENTES
   
   [NOVO v5.0] O bloqueio da v2.1 foi removido. Passamos os dois caminhos
   COMPLETOS e o SYS_FATCP compara as unidades antes de remover os
   prefixos, escolhendo o caminho local ou cross-volume.
   
   NAO fazemos bind manual para "garantir o mount" — era isso que sujava
   o contexto na v3.0. Se o destino nao estiver montado, o kernel devolve
   XC_ERR_DEV (-10) e informamos o utilizador.
============================================================================ */

static void split_args(const char* in, char* a1, char* a2, size_t n) {
    a1[0] = a2[0] = '\0'; if (!in) return;
    while (*in == ' ' || *in == '\t') in++;
    size_t i = 0;
    while (*in && *in != ' ' && *in != '\t' && i < n - 1) a1[i++] = *in++;
    a1[i] = '\0';
    while (*in == ' ' || *in == '\t') in++;
    strncpy(a2, in, n - 1); a2[n - 1] = '\0';
}

static void Op_CopyOrRename(bool is_rename) {
    char input[PATH_CAP]; copy_edit(input, sizeof(input), ActionEdit);
    if (!input[0]) return;

    if (strncmp(input, "cp ", 3) == 0) strncpy(input, input + 3, PATH_CAP - 1);
    else if (strncmp(input, "mv ", 3) == 0) strncpy(input, input + 3, PATH_CAP - 1);
    else if (strncmp(input, "copy ", 5) == 0) strncpy(input, input + 5, PATH_CAP - 1);
    else if (strncmp(input, "ren ", 4) == 0) strncpy(input, input + 4, PATH_CAP - 1);
    input[PATH_CAP - 1] = '\0';

    char arg1[PATH_CAP], arg2[PATH_CAP];
    split_args(input, arg1, arg2, sizeof(arg1));
    if (!arg2[0]) {
        if (!g_sel_name[0]) {
            Log_Debug("seleccione um ficheiro ou indique origem e destino.");
            Flush_Grafico_Janela();
            return;
        }
        strncpy(arg2, arg1, PATH_CAP - 1); arg2[PATH_CAP - 1] = '\0';
        strncpy(arg1, g_sel_name, PATH_CAP - 1); arg1[PATH_CAP - 1] = '\0';
    }
    if (!arg1[0] || !arg2[0]) return;

    char cur[PATH_CAP], f1[PATH_CAP], f2[PATH_CAP];
    copy_edit(cur, sizeof(cur), PathEdit);
    resolve_path(f1, sizeof(f1), cur, arg1);

    size_t l2 = strlen(arg2);
    if (l2 > 0 && is_sep(arg2[l2 - 1])) {
        char base[PATH_CAP];
        resolve_path(base, sizeof(base), cur, arg2);
        path_join(f2, sizeof(f2), base, leaf_of(arg1));
    } else {
        resolve_path(f2, sizeof(f2), cur, arg2);
    }

    if (strcmp(f1, f2) == 0) { GUI_Edit_SetText(ActionEdit, ""); return; }

    int cross = (letra_do_caminho(f1) != letra_do_caminho(f2));

    if (cross) {
        char m[128];
        strcpy(m, is_rename ? "Movendo " : "Copiando ");
        char u[3]; u[0] = letra_do_caminho(f1); u[1] = ':'; u[2] = 0;
        strcat(m, u); strcat(m, " -> ");
        u[0] = letra_do_caminho(f2); strcat(m, u);
        strcat(m, "...");
        Log_Debug(m);
        Flush_Grafico_Janela();
    }

    /* caminhos COMPLETOS. O kernel resolve as duas unidades. */
    int res;
    if (is_rename) {
        res = sys_fat_rename(f1, f2);
        /* fallback copy+rm so na MESMA unidade */
        if (res != 0 && !cross) {
            if (sys_fat_copy(f1, f2) == FS_SUCCESS) {
                if (sys_fat_rm(f1) == FS_SUCCESS) res = 0;
            }
        }
    } else {
        res = sys_fat_copy(f1, f2);
    }

    Carregar_Diretorio(cur);

    if (res == FS_SUCCESS) {
        GUI_Edit_SetText(ActionEdit, "");
        if (cross) Log_Debug("  concluido entre unidades.");
    } else {
        Log_Rc(is_rename ? "Renomear/mover" : "Copiar", res);
        if (res == XC_ERR_ORIG_DIR) Log_Debug("  origem eh diretorio.");
        if (res == XC_ERR_MESMO)    Log_Debug("  origem e destino iguais.");
        if (res == XC_ERR_DEV)      Log_Debug("  unidade nao montada. abra-a no Caminho primeiro.");
        if (res == XC_ERR_DELETE)   Log_Debug("  copia ok, delete da origem falhou.");
        if (res == -2 && !cross)    Log_Debug("  destino ja existe.");
    }
    Flush_Grafico_Janela();
}
static void OnRename(void* s) { (void)s; Op_CopyOrRename(true); }
static void OnCopy(void* s)   { (void)s; Op_CopyOrRename(false); }

/* ============================================================================
   EXECUTAR
   
   [NOVO v5.0] Passa o caminho COMPLETO. O SYS_EXEC le o prefixo e
   reserva a unidade certa para o carregamento do ELF. Sem sessao
   manual, sem navegar ate ao pai.
============================================================================ */
static void Op_Exec(void) {
    char input[PATH_CAP]; copy_edit(input, sizeof(input), ExecEdit);
    if (!input[0]) return;

    char cur[PATH_CAP], full[PATH_CAP];
    copy_edit(cur, sizeof(cur), PathEdit);
    resolve_path(full, sizeof(full), cur, input);

    uint64_t pids_antes[MAX_EXTERNAL_APPS];
    int n_antes = 0;

    ipc_lock(&IPC_CONTROL->lock);
    for (int s = 5; s < MAX_EXTERNAL_APPS; s++) {
        if (IPC_WINDOW_LIST[s].pid != 0 && n_antes < MAX_EXTERNAL_APPS) {
            pids_antes[n_antes++] = IPC_WINDOW_LIST[s].pid;
        }
    }
    ipc_unlock(&IPC_CONTROL->lock);

    int res = sys_exec(full);

    if (res != 0) {
        Log_Rc("EXEC", res);
        if (res == -2) Log_Debug("  ja ha um exec em andamento. aguarde.");
        if (res == -3) Log_Debug("  unidade ocupada ou indisponivel.");
        Flush_Grafico_Janela();
        return;
    }

    GUI_Edit_SetText(ExecEdit, "");

    {
        char m[288];
        strcpy(m, "EXEC ok: ");
        strncat(m, full, sizeof(m) - strlen(m) - 1);
        strcat(m, " - aguardando janela...");
        Log_Debug(m);
        Flush_Grafico_Janela();
    }

    int slot_novo = -1;

    for (int tentativa = 0; tentativa < 60; tentativa++) {
        sys_sleep(16);

        ipc_lock(&IPC_CONTROL->lock);

        for (int s = 5; s < MAX_EXTERNAL_APPS; s++) {
            if (IPC_WINDOW_LIST[s].pid == 0) continue;
            if (!IPC_WINDOW_LIST[s].is_active) continue;

            bool ja_existia = false;
            for (int i = 0; i < n_antes; i++) {
                if (pids_antes[i] == IPC_WINDOW_LIST[s].pid) { ja_existia = true; break; }
            }
            if (ja_existia) continue;

            slot_novo = s;
            break;
        }

        if (slot_novo >= 0) {
            IPC_CONTROL->raise_request     = slot_novo;
            IPC_CONTROL->active_focus_slot = slot_novo;
            ipc_unlock(&IPC_CONTROL->lock);
            break;
        }

        ipc_unlock(&IPC_CONTROL->lock);
    }

    {
        char m[128], num[16];
        if (slot_novo >= 0) {
            strcpy(m, "Janela na frente, slot ");
            IntToStr(slot_novo, num);
            strncat(m, num, sizeof(m) - strlen(m) - 1);
        } else {
            strcpy(m, "Janela nao apareceu no prazo (app sem GUI?)");
        }
        Log_Debug(m);
        Flush_Grafico_Janela();
    }
}
static void OnExec(void* s) { (void)s; Op_Exec(); }

/* ============================================================================
   PREVIEW BMP — modelo v2.1: sessao no pai + nome simples
============================================================================ */

static void Preview_Clear(const char* motivo) {
    if (!PreviewBox) return;
    GUI_Image_Clear(PreviewBox);
    Label_SetText(LblPreview, motivo ? motivo : "Preview: (nenhum)");
    g_preview_on = false;
}

static void Preview_Try(const char* nome) {
    if (!PreviewBox || !ends_ci(nome, ".BMP")) {
        Preview_Clear("Preview: nao e BMP");
        return;
    }
    char cur[PATH_CAP], full[PATH_CAP];
    copy_edit(cur, sizeof(cur), PathEdit);
    resolve_path(full, sizeof(full), cur, nome);

    if (!fs_open_parent(full)) {
        Preview_Clear("Preview: unidade indisponivel ou ocupada");
        return;
    }

    int rc = GUI_Image_SetFromFile(PreviewBox, sem_prefixo(full));
    fs_close();

    if (rc == 0) {
        char cap[256];
        strcpy(cap, "Preview: ");
        strncat(cap, nome, sizeof(cap) - strlen(cap) - 1);
        Label_SetText(LblPreview, cap);
        g_preview_on = true;
    } else {
        Preview_Clear("Preview: erro ao abrir");
    }
}

/* ============================================================================
   SELECAO E DUPLO CLIQUE — mantido da v2.1
============================================================================ */

static void Apply_Selection(int idx, bool allow_open) {
    if (!FileList) return;
    if (idx < 0 || idx >= GUI_ListView_GetCount(FileList)) { Clear_Selection(); return; }

    char nome[64]; uint32_t tam = 0; uint8_t attr = 0;
    GUI_ListView_GetItem(FileList, idx, nome, &tam, &attr);
    strncpy(g_sel_name, nome, 63); g_sel_name[63] = '\0';
    g_sel_attr = attr;

    uint64_t agora = agora_ms();
    uint64_t delta = agora - g_last_click_ms;
    bool dbl = false;

    if (allow_open && idx == g_last_idx && g_click_liberado) {
        if (delta > 0 && delta <= DBLCLICK_MS) dbl = true;
    }

#ifdef DIAG_DBLCLICK
    {
        char m[128], n[24];
        strcpy(m, "click idx=");
        IntToStr(idx, n); strcat(m, n);
        strcat(m, " delta_ms=");
        UIntToStr(delta, n); strcat(m, n);
        strcat(m, g_click_liberado ? " liberado" : " SEM release");
        strcat(m, dbl ? " -> DUPLO" : "");
        Log_Debug(m);
    }
#endif

    g_last_idx = idx;
    g_last_click_ms = agora;
    g_click_liberado = false;

    if (attr & ATTR_DIR) {
        GUI_Edit_SetText(ActionEdit, nome);
        Preview_Clear("Preview: pasta");
        if (dbl) {
            if (strcmp(nome, "..") == 0) Go_Up();
            else {
                char novo[PATH_CAP];
                path_join(novo, sizeof(novo), edit_text(PathEdit), nome);
                Carregar_Diretorio(novo);
            }
        }
        return;
    }

    GUI_Edit_SetText(ActionEdit, nome);
    if (ends_ci(nome, ".ELF")) GUI_Edit_SetText(ExecEdit, nome);
    Preview_Try(nome);
    if (dbl && ends_ci(nome, ".ELF")) Op_Exec();
}

static void OnListClick(void* sender, int index) { (void)sender; Apply_Selection(index, true); }

static void Open_Selected(void) {
    if (!g_sel_name[0]) return;
    if (g_sel_attr & ATTR_DIR) {
        if (strcmp(g_sel_name, "..") == 0) Go_Up();
        else {
            char novo[PATH_CAP];
            path_join(novo, sizeof(novo), edit_text(PathEdit), g_sel_name);
            Carregar_Diretorio(novo);
        }
        return;
    }
    if (ends_ci(g_sel_name, ".ELF")) {
        GUI_Edit_SetText(ExecEdit, g_sel_name);
        Op_Exec();
    }
}

static void List_Move(int delta) {
    if (!FileList) return;
    int count = GUI_ListView_GetCount(FileList);
    if (count <= 0) return;
    int idx = FileList->LVItemIndex;
    if (idx < 0) idx = (delta > 0) ? 0 : count - 1;
    else idx += delta;
    GUI_ListView_SetIndex(FileList, idx);
    Apply_Selection(FileList->LVItemIndex, false);
}

static bool Handle_App_Key(char key) {
    if (key == 0) return false;
    unsigned char ukey = (unsigned char)key;

    if (ukey == KEY_F5) { Carregar_Diretorio(edit_text(PathEdit)); return true; }

    if (key == '\n' || key == '\r') {
        if (MyApp.ActiveFocus == PathEdit)   { Carregar_Diretorio(edit_text(PathEdit)); return true; }
        if (MyApp.ActiveFocus == FilterEdit) { Carregar_Diretorio(edit_text(PathEdit)); return true; }
        if (MyApp.ActiveFocus == ExecEdit)   { Op_Exec(); return true; }
        if (MyApp.ActiveFocus == ActionEdit) { Op_NewDir(); return true; }
        if (MyApp.ActiveFocus == FileList)   { Open_Selected(); return true; }
    }

    if (MyApp.ActiveFocus == FileList) {
        if (ukey == KEY_UP)   { List_Move(-1); return true; }
        if (ukey == KEY_DOWN) { List_Move(+1); return true; }
        if (ukey == KEY_DEL)  { Op_Delete(); return true; }
        if (key == '\b')      { Go_Up(); return true; }
    }

    if (ukey == 27 && g_preview_on) { Preview_Clear("Preview: (fechado)"); return true; }
    return false;
}

/* ============================================================================
   IPC / JANELA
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

    fs_close();
    sys_fs_release();

    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_VISIBLE, 0);
    uint32_t* b0 = (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_0;
    uint32_t* b1 = (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_1;
    if (b0) memset(b0, 0, WIN_W * WIN_H * 4);
    if (b1) memset(b1, 0, WIN_W * WIN_H * 4);
    IPC_WINDOW_LIST[my_app_slot].is_active = 0;
    sys_sleep(50);
}

static void Button_Press(TGUIControl* b) {
    if (b && b->KernelHandle) gui_set_prop((void*)b->KernelHandle, PROP_STATE, 2);
}

static void Buttons_Release(void) {
    TGUIControl* btns[] = { GoButton, BtnRefresh, BtnUp, BtnNewDir,
                            BtnRename, BtnCopy, BtnDel, BtnExecutar };
    for (size_t i = 0; i < sizeof(btns)/sizeof(btns[0]); i++)
        if (btns[i] && btns[i]->KernelHandle)
            gui_set_prop((void*)btns[i]->KernelHandle, PROP_STATE, 0);
}

static bool Clique_Em_Texto(int rx, int ry) {
    TGUIControl* alvos[] = { PathEdit, FilterEdit, ActionEdit, ExecEdit, DebugMemo };
    for (size_t i = 0; i < sizeof(alvos)/sizeof(alvos[0]); i++) {
        TGUIControl* c = alvos[i];
        if (c && rx >= c->Left && rx < c->Left + c->Width &&
                 ry >= c->Top  && ry < c->Top  + c->Height) return true;
    }
    return false;
}

/* ============================================================================
   ARRANQUE — copia exacta do modelo v3.0, que funcionava
   
   [FIX] O fs_open da v5.x faz set_drive + bind, e ambos podem devolver
   -2 se outro processo (o terminal, lancado antes no boot) tiver a
   unidade reservada. No arranque isso deixava a lista vazia.
   
   A v3.0 nao usava bind nenhum e ignorava o retorno do set_drive:
   chamava sys_fat_chdir(caminho_completo) e listava. O contexto do
   processo ja nasce em dev_id=0 (SATA), portanto o chdir resolve
   mesmo sem o set_drive ter sucesso.
   
   Esta funcao reproduz esse comportamento SO para o arranque. A
   navegacao normal continua a usar o fs_open da v5.x, que ja funciona.
============================================================================ */
static void Arranque_Listar_C(void) {
    if (!FileList) return;

    g_drive = 'C';
    g_ultimo_rc_drive = DRIVE_OK;

    /* tenta activar, mas NAO falha se recusar (como a v3.0) */
    sys_set_drive(DEV_SATA);
    sys_fs_release();               /* liberta o que o set_drive reservou */

    GUI_ListView_Clear(FileList);
    Clear_Selection();

    /* chdir com caminho completo, directo — modelo v3.0 */
    int rc = sys_fat_chdir("C:/");
    if (rc != 0) {
        /* fallback: raiz relativa, que resolve no contexto por omissao */
        sys_fat_chdir("/");
    }
    sys_fs_release();

    /* lista o cwd actual */
    char nome[64];
    file_info_t md;
    int idx = 0, itens = 0, pastas = 0;
    uint32_t total = 0;

    while (idx < 2048 && sys_fat_readdir(idx, nome, &md) == 1) {
        if (strcmp(nome, ".") != 0 && strcmp(nome, "..") != 0) {
            GUI_ListView_AddItem(FileList, nome, md.size, md.attributes);
            itens++;
            if (md.attributes & ATTR_DIR) pastas++;
            else total += md.size;
        }
        idx++;
    }
    sys_fs_release();

    char sz[32], ni[16], np[16], st[320];
    format_bytes(sz, sizeof(sz), total);
    IntToStr(itens, ni);
    IntToStr(pastas, np);

    st[0] = '\0';
    strcat(st, ni);  strcat(st, " itens | ");
    strcat(st, np);  strcat(st, " pastas | ");
    strcat(st, sz);  strcat(st, " | C:/");

    Label_SetText(LabelStatus, st);
    GUI_Edit_SetText(PathEdit, "C:/");

    {
        char m[96], n[16];
        strcpy(m, "arranque: ");
        IntToStr(itens, n); strcat(m, n);
        strcat(m, " itens em C:/");
        Log_Debug(m);
    }
}

/* ============================================================================
   MAIN
============================================================================ */

int main(int argc, char* argv[]) {
    (void)argc; (void)argv;
    static int ultimo_x = 0, ultimo_y = 0, mouse_hold_timer = 0;
    static int quiet_frames = MOUSE_QUIET_RELEASE;
    static bool mouse_solto = true;
    bool primeiro_desenho = true, ultimo_estado_foco = false;

    graphics_init_app(WIN_W, WIN_H);
    wm_init();
    my_app_slot = OS_IPC_RegisterApp("Gerenciador de Arquivos v5.0", WIN_W, WIN_H);
    if (my_app_slot == -1) return -1;
    graphics_set_slot(my_app_slot);
    GUI_InitApplication(&MyApp, my_app_slot, "Gerenciador de Arquivos v5.0", WIN_W, WIN_H);
    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_COLOR, 0xC0C0C0);

    GUI_CreateLabel(&MyApp, 10, 42, "Caminho:");
    PathEdit = GUI_CreateEdit(&MyApp, 75, 38, 200, 25, "C:/", NULL);
    GUI_CreateLabel(&MyApp, 283, 42, "Filtro:");
    FilterEdit = GUI_CreateEdit(&MyApp, 330, 38, 90, 25, "", NULL);
    GoButton   = GUI_CreateButton(&MyApp, 428, 38, 78, 25, "Navegar", OnGo);
    BtnRefresh = GUI_CreateButton(&MyApp, 512, 38, 62, 25, "Reler", OnRefresh);
    BtnUp      = GUI_CreateButton(&MyApp, 580, 38, 62, 25, "Subir", OnUp);

    FileList = GUI_CreateListViewEx(&MyApp, 10, 75, 440, 250, OnListClick);

    GUI_CreateLabel(&MyApp, 462, 75, "Preview BMP:");
    PreviewBox = GUI_CreateImage(&MyApp, 462, 92, 286, 210, NULL);
    LblPreview = GUI_CreateLabel(&MyApp, 462, 308, "Preview: (nenhum)");

    GUI_CreateLabel(&MyApp, 10, 340, "Acao:");
    ActionEdit = GUI_CreateEdit(&MyApp, 60, 336, 688, 25, "", NULL);
    BtnNewDir  = GUI_CreateButton(&MyApp, 10,  368, 165, 26, "Nova Pasta", OnNewDir);
    BtnRename  = GUI_CreateButton(&MyApp, 185, 368, 165, 26, "Renomear/Mover", OnRename);
    BtnCopy    = GUI_CreateButton(&MyApp, 360, 368, 165, 26, "Copiar", OnCopy);
    BtnDel     = GUI_CreateButton(&MyApp, 535, 368, 213, 26, "Deletar", OnDelete);

    GUI_CreateLabel(&MyApp, 10, 406, "Executar:");
    ExecEdit    = GUI_CreateEdit(&MyApp, 85, 402, 535, 25, "", NULL);
    BtnExecutar = GUI_CreateButton(&MyApp, 628, 402, 120, 25, "Executar", OnExec);

    LabelStatus = GUI_CreateLabel(&MyApp, 10, 434, "0 itens | C:/");
    GUI_CreateLabel(&MyApp, 10, 452, "Log:");
    DebugMemo = GUI_CreateMemo(&MyApp, 10, 470, 738, 118);

    if (DebugMemo && DebugMemo->KernelHandle)
        gui_set_prop((void*)DebugMemo->KernelHandle, PROP_COLOR, 0xFFFFFF);

    MyApp.ActiveFocus = PathEdit;
    g_focused_control = (void*)PathEdit->KernelHandle;
    GUI_Edit_SetFocus(PathEdit);

    Log_Debug("LOG DE DEBUG:");
    Log_Debug("Gerenciador de Arquivos v3.0 iniciado.");
    Log_Debug("Unidades: C: SATA | D: USB 1 | E: USB 2");
    Log_Debug("Copiar/mover entre unidades: cp C:/a.txt D:/a.txt");
    Log_Debug("Duplo clique: 600 ms com release obrigatorio entre cliques.");

    /* [FIX] Arranque pelo modelo v3.0: sem bind, sem falhar no -2.
       O fs_open da v5.x fica para a navegacao normal, onde funciona. */
    Arranque_Listar_C();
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
            if (MyApp.MainWindow) ((TForm*)MyApp.MainWindow)->ActiveFocus = focado;
            redraw = true;
        }

        if (focado) {
            char key = Obter_Tecla_Entrada();
            if (key != 0) {
                if (!Handle_App_Key(key)) GUI_ProcessKeyboard(&MyApp, key);
                redraw = true;
            }
        }

        if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
            IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
            quiet_frames = 0;
            mouse_solto = false;

            if (focado) {
                int rx = IPC_WINDOW_LIST[my_app_slot].local_click_x;
                int ry = IPC_WINDOW_LIST[my_app_slot].local_click_y;
                ultimo_x = rx; ultimo_y = ry;

                if (Clique_Em_Texto(rx, ry)) {
                    mouse_hold_timer = 0;
                    events_process_mouse(rx, ry, 1, 0);
                    if (GUI_ProcessMouseClick(&MyApp, rx, ry)) redraw = true;
                }
                else if (mouse_hold_timer == 0) {
                    mouse_hold_timer = 3;
                    TGUIControl* btns[] = { GoButton, BtnRefresh, BtnUp, BtnNewDir,
                                            BtnRename, BtnCopy, BtnDel, BtnExecutar };
                    for (size_t i = 0; i < sizeof(btns)/sizeof(btns[0]); i++) {
                        TGUIControl* b = btns[i];
                        if (b && rx >= b->Left && rx < b->Left + b->Width &&
                                 ry >= b->Top  && ry < b->Top  + b->Height) {
                            Button_Press(b); break;
                        }
                    }
                    events_process_mouse(rx, ry, 1, 0);
                    if (GUI_ProcessMouseClick(&MyApp, rx, ry)) redraw = true;
                }
            }
        } else {
            if (quiet_frames < MOUSE_QUIET_RELEASE) quiet_frames++;
        }

        if (mouse_hold_timer > 0) {
            mouse_hold_timer--;
            if (mouse_hold_timer == 0) { Buttons_Release(); redraw = true; }
        }

        if (quiet_frames >= MOUSE_QUIET_RELEASE && !mouse_solto) {
            events_process_mouse(ultimo_x, ultimo_y, 0, 0);
            GUI_MouseRelease(&MyApp);
            mouse_solto = true;
            redraw = true;
            g_click_liberado = true;
        }

        if (redraw) Flush_Grafico_Janela();
        sys_sleep(focado ? 16 : 32);
    }

    sys_exit();
    return 0;
}
