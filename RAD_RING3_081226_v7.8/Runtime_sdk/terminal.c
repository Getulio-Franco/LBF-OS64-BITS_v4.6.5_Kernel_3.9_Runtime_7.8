/* ============================================================================
   TERMINAL LBF v6.0 - CONSOLE GRAFICO PARA O FAT32 COM CONTEXTO POR PROCESSO
   
   ---------------------------------------------------------------------------
   O QUE MUDOU EM RELACAO A v5.0
   ---------------------------------------------------------------------------
   
   [FIX 1] CAMINHOS COM PREFIXO DE UNIDADE
   
   A v5.0 chamava nome_no_drive(), que removia "D:" e trocava a unidade
   global do kernel antes de operar. Com o novo FAT32 (contexto por
   processo + lock por volume) isso deixou de ser necessario e passou a
   ser prejudicial: o kernel perde a informacao de qual unidade usar.
   
   Agora path_full() monta o caminho COMPLETO com a letra e envia-o cru.
   O handler resolve o prefixo, activa a unidade, executa e restaura o
   contexto anterior. Cada operacao e auto-contida.
   
   [FIX 2] SEM RESERVA MANUAL
   
   fs_begin/fs_end foram removidos. O kernel toma o lock por volume
   dentro de cada operacao. Reservar aqui era redundante e criava
   conflito com o bind interno do proprio handler.
   
   [FIX 3] CD ATOMICO
   
   A v5.0 navegava componente a componente com varios sys_fat_chdir. Se
   falhasse a meio, o cwd ficava num estado intermedio. Agora um unico
   sys_fat_chdir(caminho_completo) resolve tudo no kernel, sob o mesmo
   lock, e so publica o cwd se chegar ao fim.
   
   [FIX 4] COPIA ENTRE UNIDADES
   
   cp e mv passam os dois caminhos com as respectivas letras. O
   SYS_FATCP compara as unidades ANTES de remover os prefixos e usa o
   caminho cross-volume quando sao diferentes. C: -> D: funciona sem
   comando novo nem API nova.
   
   [FIX 5] DIAGNOSTICO DE ERRO
   
   As falhas mostram o rc devolvido. Os codigos FS_* e XC_ERR_* estao
   no liblib.h, o que permite saber em que fase falhou.
   
   MANTIDO: dispatch table, tokenizer com aspas, historico com setas,
            edicao real da linha via API do Memo, redirecao, AUTOEXEC.
============================================================================ */

#include "sdk/libgui.h"
#include "../system/graphics.h"
#include "../gui/wm.h"
#include "../system/string.h"
#include "../system/liblib.h"
#include "components/TOS_IPC.h"

void gui_draw_form(TForm* form);
void gui_render_form(TForm* form);
extern void events_process_mouse(int x, int y, int pressed, int button);
extern void* g_focused_control;
void Flush_Grafico_Janela(void);

static void Escrever_Prompt(void);
static void cmd_cd_h(int argc, char** argv);
static void cmd_drive_show(void);

#define CMD_BUFFER_SIZE 256
#define HIST_MAX        8
#define REDIR_CAP       8192
#define MAX_ARGS        16
#define SCROLLBACK_CAP  32768
#define PATH_CAP        192

#define KEY_UP          17
#define KEY_DOWN        18
#define KEY_LEFT        19
#define KEY_RIGHT       20
#define KEY_HOME        21
#define KEY_END         22
#define KEY_DELETE      127

int my_app_slot = -1;
TGUIEnvironment MyApp;
const int winWidth  = 720;
const int winHeight = 480;

TGUIControl* TerminalMemo = NULL;
char cmd_buffer[CMD_BUFFER_SIZE];
int cmd_idx = 0;

static int g_line_start = 0;

static char g_hist[HIST_MAX][128];
static int  g_hist_count = 0;
static int  g_hist_pos   = -1;

static int  g_redir = 0;
static char g_redir_file[PATH_CAP];
static char g_redir_buf[REDIR_CAP];
static int  g_redir_len = 0;

/* Estado local: espelho do contexto do kernel, apenas para o prompt.
   A fonte de verdade e proc->fs no kernel. */
static char g_drive = 'C';
static char g_path[128] = "/";

static uint8_t fbuf[8192 + 1];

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
    if (my_app_slot < 0 || !MyApp.MainWindow) return;
    gui_draw_form((TForm*)MyApp.MainWindow);
    gui_render_form((TForm*)MyApp.MainWindow);
    OS_IPC_FlipBuffers(my_app_slot, winWidth, winHeight);
}

void Tratar_Fechamento_Software(void) {
    if (my_app_slot < 0) return;

    /* liberta qualquer reserva pendente antes de sair */
    sys_fs_release();

    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_VISIBLE, 0);
    uint32_t* b0 = (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_0;
    uint32_t* b1 = (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_1;
    if (b0) memset(b0, 0, winWidth * winHeight * 4);
    if (b1) memset(b1, 0, winWidth * winHeight * 4);
    IPC_WINDOW_LIST[my_app_slot].is_active = 0;
    sys_sleep(50);
}

/* ============================================================================
   EDICAO DA LINHA VIA API DO MEMO
   O memo tem: [scrollback][prompt][linha editavel]
============================================================================ */

static void Linha_Reescrever(const char* texto, int novo_cur) {
    if (!TerminalMemo || !TerminalMemo->Buffer) return;

    static char novo[SCROLLBACK_CAP + CMD_BUFFER_SIZE];

    int base = g_line_start;
    if (base > TerminalMemo->TextLength) base = TerminalMemo->TextLength;
    if (base > SCROLLBACK_CAP) base = SCROLLBACK_CAP;

    for (int i = 0; i < base; i++) novo[i] = TerminalMemo->Buffer[i];

    int tl = (int)strlen(texto);
    if (tl > CMD_BUFFER_SIZE - 1) tl = CMD_BUFFER_SIZE - 1;
    for (int i = 0; i < tl; i++) novo[base + i] = texto[i];
    novo[base + tl] = '\0';

    GUI_Memo_SetText(TerminalMemo, novo);

    if (novo_cur < 0) novo_cur = 0;
    if (novo_cur > tl) novo_cur = tl;
    GUI_Memo_SetCursor(TerminalMemo, base + novo_cur);

    cmd_idx = novo_cur;
}

static void Linha_Sincronizar(void) {
    if (!TerminalMemo || !TerminalMemo->Buffer) return;

    int total = TerminalMemo->TextLength;
    if (g_line_start > total) g_line_start = total;

    int n = total - g_line_start;
    if (n > CMD_BUFFER_SIZE - 1) n = CMD_BUFFER_SIZE - 1;
    for (int i = 0; i < n; i++) cmd_buffer[i] = TerminalMemo->Buffer[g_line_start + i];
    cmd_buffer[n] = '\0';

    int c = GUI_Memo_GetCursor(TerminalMemo) - g_line_start;
    if (c < 0) c = 0;
    if (c > n) c = n;
    cmd_idx = c;
}

static void t_line(const char* s) {
    if (g_redir) {
        int l = (int)strlen(s);
        if (g_redir_len + l + 1 < REDIR_CAP) {
            memcpy(g_redir_buf + g_redir_len, s, (uint32_t)l);
            g_redir_len += l;
            g_redir_buf[g_redir_len++] = '\n';
        }
        return;
    }

    /* [FIX] Limita o scrollback. Sem isto o Memo cresce indefinidamente
       e o AddStr pode escrever fora do buffer. */
    if (TerminalMemo && TerminalMemo->TextLength > SCROLLBACK_CAP - 512) {
        /* preserva so a linha editavel actual e recomeca o historico */
        char linha[CMD_BUFFER_SIZE];
        int n = TerminalMemo->TextLength - g_line_start;
        if (n < 0) n = 0;
        if (n > CMD_BUFFER_SIZE - 1) n = CMD_BUFFER_SIZE - 1;
        for (int i = 0; i < n; i++)
            linha[i] = TerminalMemo->Buffer[g_line_start + i];
        linha[n] = '\0';

        GUI_Memo_Clear(TerminalMemo);
        GUI_Memo_AddStr(TerminalMemo, "(scrollback truncado)\n");
        GUI_Memo_AddStr(TerminalMemo, linha);
        g_line_start = TerminalMemo->TextLength - n;
    }

    GUI_Memo_AddStr(TerminalMemo, s);
    GUI_Memo_AddStr(TerminalMemo, "\n");
    g_line_start = TerminalMemo->TextLength;
}

static void t_num(const char* label, uint64_t v) {
    char b[96]; char n[24];
    itoa(v, n, 10);
    strcpy(b, label); strcat(b, n);
    t_line(b);
}

/* Imprime "prefixo: falha (rc=N)" — o codigo diz em que fase falhou. */
static void t_rc(const char* prefixo, int rc) {
    char m[128], n[16];
    strcpy(m, prefixo);
    strcat(m, ": falha (rc=");
    itoa((uint64_t)(int64_t)rc, n, 10);
    strcat(m, n);
    strcat(m, ")");
    t_line(m);
}

static void prompt_path(char* out) {
    out[0] = g_drive; out[1] = ':'; out[2] = 0;
    strcat(out, g_path);
}

static void Escrever_Prompt(void) {
    char pr[160];
    prompt_path(pr);
    strcat(pr, "> ");
    GUI_Memo_AddStr(TerminalMemo, pr);
    g_line_start = TerminalMemo->TextLength;
    cmd_idx = 0;
    cmd_buffer[0] = '\0';
}

/* ============================================================================
   UNIDADES E CAMINHOS
   
   [FIX v6.0] Nao removemos mais a letra. O kernel precisa dela para
   saber em que unidade operar. path_full() monta o caminho completo.
============================================================================ */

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

static int is_sep(char c) { return c == '/' || c == '\\'; }

/**
 * @brief Monta caminho COMPLETO com prefixo de unidade.
 *
 *   "D:/arq"     -> "D:/arq"          (preserva a letra)
 *   "/arq"       -> "C:/arq"          (absoluto na unidade actual)
 *   "arq"        -> "C:/pasta/arq"    (relativo ao cwd)
 *   ".."         -> "C:/pasta/.."     (o kernel resolve)
 *
 * O kernel recebe a letra e resolve a unidade sozinho. Nao trocar de
 * unidade aqui — isso era o que causava a corrupcao de contexto.
 */
static void path_full(char* out, size_t n, const char* in) {
    if (!out || n == 0) return;
    out[0] = '\0';
    if (!in) return;

    /* ja tem letra: normaliza maiuscula e copia */
    if (in[0] && in[1] == ':') {
        int d = letra_para_drive(in[0]);
        if (d < 0) { out[0] = '\0'; return; }

        out[0] = drive_para_letra(d);
        out[1] = ':';
        out[2] = '\0';

        const char* r = in + 2;
        /* garante barra apos os dois pontos */
        if (*r && !is_sep(*r)) {
            out[2] = '/'; out[3] = '\0';
        } else if (!*r) {
            out[2] = '/'; out[3] = '\0';
            return;
        } else {
            out[2] = '/'; out[3] = '\0';
            while (*r && is_sep(*r)) r++;
        }
        strncat(out, r, n - strlen(out) - 1);
        return;
    }

    /* absoluto sem letra: usa a unidade actual, raiz */
    if (is_sep(in[0])) {
        out[0] = g_drive; out[1] = ':'; out[2] = '/'; out[3] = '\0';
        while (*in && is_sep(*in)) in++;
        strncat(out, in, n - strlen(out) - 1);
        return;
    }

    /* relativo: unidade + cwd actuais */
    prompt_path(out);                       /* "C:/pasta" */
    size_t l = strlen(out);
    if (l > 0 && !is_sep(out[l-1]) && l < n - 1) {
        out[l] = '/'; out[l+1] = '\0';
    }
    strncat(out, in, n - strlen(out) - 1);
}

/**
 * @brief Troca a unidade activa. Chamado pelos comandos C: D: E:
 *
 * O auto-init do kernel cuida do EHCI, SCSI e mount. Se falhar por
 * hardware, pedimos o bringup blindado e repetimos uma vez.
 */
static int trocar_unidade(int drv) {
    if (drv < 0 || drv > 2) { t_line("unidade invalida"); return 0; }

    int rc = sys_set_drive((uint8_t)drv);

    if (rc == DRIVE_ABSENT && (drv == DEV_USB1 || drv == DEV_USB2)) {
        sys_ehci_bus_retry();
        if (sys_ehci_bus_ready() == 1)
            rc = sys_set_drive((uint8_t)drv);
    }

    if (rc == DRIVE_OK) {
        g_drive = drive_para_letra(drv);
        strcpy(g_path, "/");
        return 1;
    }

    if (rc == DRIVE_BUSY)        t_line("unidade ocupada por outro processo.");
    else if (rc == DRIVE_ABSENT) t_line("pendrive ausente ou formato nao-FAT32.");
    else                         t_rc("trocar unidade", rc);
    return 0;
}

/* ---------------- TOKENIZER ---------------- */
static int tokenize_line(char* line, char* argv[]) {
    int argc = 0;
    char* p = line;
    while (*p && argc < MAX_ARGS - 1) {
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0') break;

        if (*p == '"') {
            p++;
            argv[argc++] = p;
            while (*p && *p != '"') p++;
            if (*p == '"') { *p = '\0'; p++; }
        } else {
            argv[argc++] = p;
            while (*p && *p != ' ' && *p != '\t') p++;
            if (*p) { *p = '\0'; p++; }
        }
    }
    argv[argc] = NULL;
    return argc;
}

static void hex_line(uint32_t off, const uint8_t* b, uint32_t n) {
    static const char hx[] = "0123456789ABCDEF";
    char l[80]; char o[8]; char h[3];
    for (int j = 5; j >= 0; j--) { o[j] = hx[off & 0xF]; off >>= 4; }
    o[6] = 0;
    strcpy(l, o); strcat(l, "  ");
    for (uint32_t i = 0; i < 16; i++) {
        if (i < n) { h[0] = hx[b[i] >> 4]; h[1] = hx[b[i] & 0xF]; h[2] = 0; strcat(l, h); strcat(l, " "); }
        else strcat(l, "   ");
    }
    strcat(l, " |");
    for (uint32_t i = 0; i < 16; i++) {
        char c = (i < n) ? (char)b[i] : 0;
        char ch[2]; ch[0] = (c >= 0x20 && c <= 0x7E) ? c : '.'; ch[1] = 0;
        strcat(l, ch);
    }
    strcat(l, "|");
    t_line(l);
}

/* ---------------- historico ---------------- */
static void hist_record(const char* cmd) {
    if (g_hist_count < HIST_MAX) {
        strncpy(g_hist[g_hist_count], cmd, 127);
        g_hist[g_hist_count][127] = 0;
        g_hist_count++;
    } else {
        for (int i = 0; i < HIST_MAX - 1; i++) strcpy(g_hist[i], g_hist[i + 1]);
        strncpy(g_hist[HIST_MAX - 1], cmd, 127);
        g_hist[HIST_MAX - 1][127] = 0;
    }
    g_hist_pos = -1;
}

static void substituir_linha(const char* novo) {
    strncpy(cmd_buffer, novo, CMD_BUFFER_SIZE - 1);
    cmd_buffer[CMD_BUFFER_SIZE - 1] = 0;
    Linha_Reescrever(cmd_buffer, (int)strlen(cmd_buffer));
}

static void hist_navegar(int delta) {
    if (g_hist_count == 0) return;

    if (g_hist_pos < 0) {
        if (delta > 0) return;
        g_hist_pos = g_hist_count - 1;
    } else {
        g_hist_pos += delta;
        if (g_hist_pos >= g_hist_count) {
            g_hist_pos = -1;
            substituir_linha("");
            return;
        }
        if (g_hist_pos < 0) g_hist_pos = 0;
    }
    substituir_linha(g_hist[g_hist_pos]);
}

/* ---------------- COMANDOS ---------------- */
typedef void (*cmd_handler_t)(int argc, char** argv);

static void cmd_help_h(int argc, char** argv) {
    if (argc < 2) {
        t_line("=== TERMINAL LBF v6.0 - COMANDOS ===");
        t_line("ARQUIVOS: ls cd pwd cat hex stat rm cp mv mkdir touch write append grep");
        t_line("DISCO: chk | UNIDADES: C: D: E: | PROC: ps kill run pid");
        t_line("SYS: clear ver ticks klog dbg | HW: pci vesa mouse net ser beep");
        t_line("HIST: history !N !! (setas) | EDICAO: Backspace Del <- -> Home End");
        t_line("REDIRECAO: <cmd> > ARQ.TXT | <cmd> >> ARQ.TXT | BOOT: AUTOEXEC.TXT");
        t_line("CAMINHOS: aceite C:/arq D:/pasta/arq — cp/mv entre unidades!");
        t_line("digite help <cmd> para a descricao de um comando.");
        return;
    }
    static const struct { const char* nome; const char* desc; } g_help[] = {
        {"ls",      "lista arquivos/pastas do diretorio atual (alias: dir)"},
        {"cd",      "cd <dir> | cd .. | cd / | cd D:/pasta | cd sozinho mostra o caminho"},
        {"pwd",     "mostra unidade + caminho atual"},
        {"cat",     "cat <arq> - imprime conteudo. aceite D:/arq"},
        {"hex",     "hex <arq> [n] - dump hex+ascii dos primeiros n bytes (padrao 128)"},
        {"stat",    "stat <arq> - tamanho e atributos"},
        {"rm",      "rm <arq> - deleta"},
        {"cp",      "cp <orig> <dest> - copia, INCLUSIVE entre unidades (C:/a D:/a)"},
        {"mv",      "mv <orig> <dest> - renomeia ou move entre unidades"},
        {"mkdir",   "mkdir <dir> - cria pasta"},
        {"touch",   "touch <arq> - cria arquivo vazio"},
        {"write",   "write <arq> <texto> - grava texto (sobrescreve)"},
        {"append",  "append <arq> <texto> - acrescenta texto no fim"},
        {"grep",    "grep <texto> - procura nos arquivos <=8KB do dir atual"},
        {"chk",     "consistencia de leitura: 2x inteiro + fatias read_at com clamp"},
        {"c:",      "C: / D: / E: troca a unidade (SATA / USB). auto-init do EHCI"},
        {"ps",      "lista processos (pid/status/nome)"},
        {"kill",    "kill <pid> - termina processo"},
        {"run",     "run <app.elf> - executa um programa. aceite D:/app.elf"},
        {"pid",     "mostra o pid deste terminal"},
        {"ticks",   "ticks do sistema desde o boot"},
        {"klog",    "mostra logs novos do kernel"},
        {"dbg",     "dbg <msg> - envia msg ao debug do kernel"},
        {"pci",     "varre o barramento PCI com classes decodificadas"},
        {"vesa",    "informacoes de video (resolucao/bpp)"},
        {"mouse",   "posicao e botoes do mouse"},
        {"net",     "MAC da placa de rede"},
        {"ser",     "ser <texto> - envia p/ COM1 9600"},
        {"beep",    "tom 440Hz de 0,1s no audio"},
        {"history", "lista os ultimos comandos (!N repete, !! = ultimo, setas navegam)"},
        {"clear",   "limpa a tela (alias: cls)"},
        {"ver",     "versao do terminal"},
        {NULL, NULL}
    };
    for (int i = 0; g_help[i].nome; i++) {
        if (strcmp(g_help[i].nome, argv[1]) == 0) {
            char l[192];
            strcpy(l, g_help[i].nome); strcat(l, ": "); strcat(l, g_help[i].desc);
            t_line(l);
            return;
        }
    }
    char m[80]; strcpy(m, "sem ajuda para: "); strcat(m, argv[1]); t_line(m);
}

static void cmd_clear_h(int argc, char** argv) {
    (void)argc; (void)argv;
    if (!g_redir) {
        GUI_Memo_Clear(TerminalMemo);
        g_line_start = 0;
        cmd_idx = 0;
        cmd_buffer[0] = '\0';
    }
}

static void cmd_ver_h(int argc, char** argv) {
    (void)argc; (void)argv;
    t_line("Terminal LBF v6.0 | LBF-VESA | C: SATA + D:/E: USB");
    t_line("FAT32 com contexto por processo e lock por volume");
    t_line("caminhos com prefixo de unidade; cp/mv entre unidades");
}

static void cmd_ticks_h(int argc, char** argv) { (void)argc; (void)argv; t_num("ticks do sistema: ", get_system_ticks()); }
static void cmd_pid_h(int argc, char** argv)   { (void)argc; (void)argv; t_num("pid deste terminal: ", sys_get_pid()); }

static void cmd_history_h(int argc, char** argv) {
    (void)argc; (void)argv;
    if (g_hist_count == 0) { t_line("history vazio."); return; }
    for (int i = 0; i < g_hist_count; i++) {
        char l[160]; char n[8];
        itoa((uint64_t)(i + 1), n, 10);
        strcpy(l, " "); strcat(l, n); strcat(l, ": "); strcat(l, g_hist[i]);
        t_line(l);
    }
    t_line("(!N repete o N-esimo | !! repete o ultimo | setas navegam)");
}

static void cmd_drive_show(void) {
    char m[160];
    strcpy(m, "Unidade ativa: ");
    char u[4]; u[0] = g_drive; u[1] = ':'; u[2] = '/'; u[3] = 0;
    strcat(m, u);

    if (g_drive == 'C') strcat(m, "  (HD SATA)");
    else                strcat(m, "  (USB pendrive)");
    t_line(m);

    char p[160]; prompt_path(p);
    char m2[192]; strcpy(m2, "caminho: "); strcat(m2, p);
    t_line(m2);

    t_line("unidades: C: SATA | D: USB 1 | E: USB 2");
    t_line("o kernel inicializa o EHCI automaticamente no primeiro acesso");
}

static void cmd_drive_h(int argc, char** argv) {
    /* "D:/pasta" => trata como cd */
    if (argc >= 1 && argv[0][2] != 0) {
        cmd_cd_h(argc, argv);
        return;
    }

    int drv = letra_para_drive(argv[0][0]);
    if (drv < 0) { t_line("unidade invalida"); return; }

    int atual = letra_para_drive(g_drive);
    if (drv == atual) { cmd_drive_show(); return; }

    if (trocar_unidade(drv)) {
        char m[96];
        strcpy(m, "unidade alterada para ");
        char u[3]; u[0] = g_drive; u[1] = ':'; u[2] = 0;
        strcat(m, u);
        t_line(m);
        char p[160]; prompt_path(p); t_line(p);
    }
}

static void cmd_ls_h(int argc, char** argv) {
    (void)argc; (void)argv;

    char nome[64]; file_info_t fi;
    int idx = 0, n = 0;
    char hdr[192]; char p[160];
    strcpy(hdr, "Diretorio: "); prompt_path(p); strcat(hdr, p);
    t_line(hdr);

    /* [FIX] sem fs_begin: o handler toma o lock por volume internamente */
    while (idx < 2048 && sys_fat_readdir(idx, nome, &fi) == 1) {
        if (strcmp(nome, ".") != 0 && strcmp(nome, "..") != 0) {
            char l[96]; char sz[16];
            if (fi.attributes & ATTR_DIR) {
                strcpy(l, " [DIR]  "); strcat(l, nome);
            } else {
                itoa(fi.size, sz, 10);
                strcpy(l, " [ARQ]  "); strcat(l, nome);
                strcat(l, "  "); strcat(l, sz); strcat(l, " B");
            }
            t_line(l); n++;
        }
        idx++;
    }
    t_num("itens: ", (uint64_t)(uint32_t)n);
}

/**
 * @brief CD atomico.
 *
 * [FIX v6.0] Um unico sys_fat_chdir com o caminho completo. O kernel
 * resolve tudo sob o mesmo lock e so publica o cwd se chegar ao fim.
 * Antes navegavamos componente a componente: uma falha a meio deixava
 * o cwd num estado intermedio.
 */
static void cmd_cd_h(int argc, char** argv) {
    if (argc < 2) { char p[160]; prompt_path(p); t_line(p); return; }

    const char* arg = argv[1];

    /* caso especial: "D:" sozinho => troca de unidade */
    if (arg[0] && arg[1] == ':' && arg[2] == '\0') {
        int drv = letra_para_drive(arg[0]);
        if (drv < 0) { t_line("cd: unidade invalida (C:, D: ou E:)"); return; }
        if (drv == letra_para_drive(g_drive)) {
            char p[160]; prompt_path(p); t_line(p);
            return;
        }
        if (trocar_unidade(drv)) {
            char p[160]; prompt_path(p); t_line(p);
        }
        return;
    }

    char full[PATH_CAP];
    path_full(full, sizeof(full), arg);
    if (!full[0]) { t_line("cd: caminho ou unidade invalida"); return; }

    /* guarda o estado para o caso de falha (so para o prompt) */
    char saved_drive = g_drive;
    char saved_path[128]; strcpy(saved_path, g_path);

    int rc = sys_fat_chdir(full);
    if (rc != 0) {
        if (rc == -2)      t_line("cd: nao eh um diretorio.");
        else if (rc == -3) t_line("cd: erro de disco ou unidade indisponivel.");
        else               t_line("cd: caminho nao encontrado.");
        return;
    }

    /* sucesso: actualiza o espelho local a partir do caminho pedido.
       Normalizamos "." e ".." para o prompt ficar limpo. */
    g_drive = full[0];

    const char* rel = full + 2;
    while (*rel && is_sep(*rel)) rel++;

    if (!*rel) {
        strcpy(g_path, "/");
    } else {
        /* resolve "." e ".." textualmente para o prompt */
        char tmp[128]; strcpy(tmp, "/");
        const char* p = rel;
        while (*p) {
            char comp[64]; int i = 0;
            while (*p && !is_sep(*p) && i < 63) comp[i++] = *p++;
            comp[i] = '\0';
            while (*p && is_sep(*p)) p++;

            if (!comp[0] || strcmp(comp, ".") == 0) continue;
            if (strcmp(comp, "..") == 0) {
                int l = (int)strlen(tmp);
                if (l > 1) {
                    while (l > 0 && tmp[l-1] == '/') l--;
                    while (l > 0 && tmp[l-1] != '/') l--;
                    if (l == 0) l = 1;
                    tmp[l] = '\0';
                }
                continue;
            }
            if (strcmp(tmp, "/") != 0) strcat(tmp, "/");
            strcat(tmp, comp);
        }
        strncpy(g_path, tmp, sizeof(g_path) - 1);
        g_path[sizeof(g_path) - 1] = '\0';
    }

    char p2[160]; prompt_path(p2); t_line(p2);
    (void)saved_drive; (void)saved_path;
}

static void cmd_pwd_h(int argc, char** argv) {
    (void)argc; (void)argv;
    char p[160]; prompt_path(p); t_line(p);
}

static void cmd_cat_h(int argc, char** argv) {
    if (argc < 2) { t_line("uso: cat <arquivo>"); return; }

    char full[PATH_CAP];
    path_full(full, sizeof(full), argv[1]);
    if (!full[0]) { t_line("cat: caminho invalido"); return; }

    file_info_t fi;
    int rc = sys_fat_stat(full, &fi);
    if (rc != 0) { t_line("cat: arquivo nao encontrado."); return; }

    uint32_t want = (fi.size > 8192) ? 8192 : fi.size;
    if (want == 0) { t_line("(arquivo vazio)"); return; }

    int n = sys_fat_read(full, fbuf, want);
    if (n <= 0) { t_rc("cat: leitura", n); return; }

    for (int i = 0; i < n; i++)
        if (fbuf[i] != '\n' && fbuf[i] != '\t' && (fbuf[i] < 0x20 || fbuf[i] > 0x7E))
            fbuf[i] = '.';
    fbuf[n] = 0;
    t_line((char*)fbuf);
    if (fi.size > 8192) t_line("(truncado em 8192 B)");
}

static void cmd_hex_h(int argc, char** argv) {
    if (argc < 2) { t_line("uso: hex <arquivo> [bytes]"); return; }

    char full[PATH_CAP];
    path_full(full, sizeof(full), argv[1]);
    if (!full[0]) { t_line("hex: caminho invalido"); return; }

    uint32_t want = (argc >= 3) ? (uint32_t)atoi(argv[2]) : 128;
    if (want == 0 || want > 8192) want = 128;

    file_info_t fi;
    if (sys_fat_stat(full, &fi) != 0) { t_line("hex: arquivo nao encontrado."); return; }
    if (want > fi.size) want = fi.size;
    if (want == 0) { t_line("(arquivo vazio)"); return; }

    int n = sys_fat_read(full, fbuf, want);
    if (n <= 0) { t_rc("hex: leitura", n); return; }

    for (int off = 0; off < n; off += 16)
        hex_line((uint32_t)off, fbuf + off, (uint32_t)((n - off > 16) ? 16 : n - off));
}

static void cmd_stat_h(int argc, char** argv) {
    if (argc < 2) { t_line("uso: stat <arquivo>"); return; }

    char full[PATH_CAP];
    path_full(full, sizeof(full), argv[1]);
    if (!full[0]) { t_line("stat: caminho invalido"); return; }

    file_info_t fi;
    int rc = sys_fat_stat(full, &fi);
    if (rc != 0) { t_line("stat: arquivo nao encontrado."); return; }

    char l[256]; char sz[16];
    strcpy(l, full); strcat(l, ": ");
    itoa(fi.size, sz, 10); strcat(l, sz); strcat(l, " B, attr=0x");
    char a[8]; itoa(fi.attributes, a, 16); strcat(l, a);
    if (fi.attributes & ATTR_DIR) strcat(l, " (DIR)");
    t_line(l);
}

static void cmd_rm_h(int argc, char** argv) {
    if (argc < 2) { t_line("uso: rm <arquivo>"); return; }

    char full[PATH_CAP];
    path_full(full, sizeof(full), argv[1]);
    if (!full[0]) { t_line("rm: caminho invalido"); return; }

    int rc = sys_fat_rm(full);
    if (rc == FS_SUCCESS) t_line("rm: ok.");
    else t_rc("rm", rc);
}

/**
 * @brief CP com suporte a unidades diferentes.
 *
 * [FIX v6.0] Passa os dois caminhos COM as letras. O SYS_FATCP compara
 * as unidades antes de remover os prefixos e usa o caminho cross-volume
 * quando sao diferentes. Nao trocamos de unidade aqui.
 */
static void cmd_cp_h(int argc, char** argv) {
    if (argc < 3) { t_line("uso: cp <origem> <destino>"); return; }

    char a[PATH_CAP], b[PATH_CAP];
    path_full(a, sizeof(a), argv[1]);
    path_full(b, sizeof(b), argv[2]);
    if (!a[0] || !b[0]) { t_line("cp: caminho ou unidade invalida"); return; }

    /* informa se e entre unidades, para o utilizador saber */
    if (a[0] != b[0]) {
        char m[96];
        strcpy(m, "cp: copiando de ");
        char u[3]; u[0] = a[0]; u[1] = ':'; u[2] = 0;
        strcat(m, u);
        strcat(m, " para ");
        u[0] = b[0];
        strcat(m, u);
        strcat(m, "...");
        t_line(m);
    }

    int rc = sys_fat_copy(a, b);
    if (rc == FS_SUCCESS) t_line("cp: ok.");
    else {
        t_rc("cp", rc);
        if (rc == XC_ERR_ORIG_DIR) t_line("  origem eh diretorio (nao suportado).");
        if (rc == XC_ERR_MESMO)    t_line("  origem e destino sao o mesmo arquivo.");
        if (rc == XC_ERR_DEV)      t_line("  unidade nao montada. aceda-a primeiro (ex: d:).");
    }
}

static void cmd_mv_h(int argc, char** argv) {
    if (argc < 3) { t_line("uso: mv <origem> <destino>"); return; }

    char a[PATH_CAP], b[PATH_CAP];
    path_full(a, sizeof(a), argv[1]);
    path_full(b, sizeof(b), argv[2]);
    if (!a[0] || !b[0]) { t_line("mv: caminho ou unidade invalida"); return; }

    if (a[0] != b[0]) {
        char m[96];
        strcpy(m, "mv: movendo de ");
        char u[3]; u[0] = a[0]; u[1] = ':'; u[2] = 0;
        strcat(m, u); strcat(m, " para "); u[0] = b[0]; strcat(m, u);
        strcat(m, "...");
        t_line(m);
    }

    int rc = sys_fat_rename(a, b);
    if (rc == 0) t_line("mv: ok.");
    else {
        t_rc("mv", rc);
        if (rc == -2)           t_line("  destino ja existe.");
        if (rc == XC_ERR_DELETE) t_line("  copia ok, mas delete da origem falhou.");
    }
}

static void cmd_mkdir_h(int argc, char** argv) {
    if (argc < 2) { t_line("uso: mkdir <dir>"); return; }

    char full[PATH_CAP];
    path_full(full, sizeof(full), argv[1]);
    if (!full[0]) { t_line("mkdir: caminho invalido"); return; }

    int rc = sys_fat_mkdir(full);
    if (rc == FS_SUCCESS) t_line("mkdir: ok.");
    else {
        t_rc("mkdir", rc);
        if (rc == FS_ALREADY_EXISTS) t_line("  ja existe.");
    }
}

static void cmd_touch_h(int argc, char** argv) {
    if (argc < 2) { t_line("uso: touch <arquivo>"); return; }

    char full[PATH_CAP];
    path_full(full, sizeof(full), argv[1]);
    if (!full[0]) { t_line("touch: caminho invalido"); return; }

    int rc = sys_fat_write(full, fbuf, 0);
    if (rc == FS_SUCCESS) t_line("touch: ok.");
    else t_rc("touch", rc);
}

static void cmd_write_h(int argc, char** argv) {
    if (argc < 3) { t_line("uso: write <arquivo> <texto>"); return; }

    char full[PATH_CAP];
    path_full(full, sizeof(full), argv[1]);
    if (!full[0]) { t_line("write: caminho invalido"); return; }

    int rc = sys_fat_write(full, argv[2], (uint32_t)strlen(argv[2]));
    if (rc == FS_SUCCESS) t_line("write: ok.");
    else t_rc("write", rc);
}

static void cmd_append_h(int argc, char** argv) {
    if (argc < 3) { t_line("uso: append <arquivo> <texto>"); return; }

    char full[PATH_CAP];
    path_full(full, sizeof(full), argv[1]);
    if (!full[0]) { t_line("append: caminho invalido"); return; }

    int rc = sys_fat_append(full, argv[2], (uint32_t)strlen(argv[2]));
    if (rc == FS_SUCCESS) t_line("append: ok.");
    else t_rc("append", rc);
}

static void cmd_grep_h(int argc, char** argv) {
    if (argc < 2) { t_line("uso: grep <texto>"); return; }

    char nome[64]; file_info_t fi;
    int idx = 0, ach = 0;

    /* readdir opera no cwd; o read precisa do caminho completo */
    while (idx < 2048 && sys_fat_readdir(idx, nome, &fi) == 1) {
        idx++;
        if ((fi.attributes & ATTR_DIR) || fi.size == 0 || fi.size > 8192) continue;

        char full[PATH_CAP];
        path_full(full, sizeof(full), nome);

        int n = sys_fat_read(full, fbuf, fi.size);
        if (n <= 0) continue;
        fbuf[n] = 0;

        char* hit = strstr((char*)fbuf, argv[1]);
        if (hit) {
            char l[96]; char off[16];
            itoa((uint64_t)(uint32_t)(hit - (char*)fbuf), off, 10);
            strcpy(l, "achado em "); strcat(l, nome); strcat(l, " @"); strcat(l, off);
            t_line(l); ach++;
        }
    }
    t_num("arquivos com ocorrencia: ", (uint64_t)(uint32_t)ach);
}

static void cmd_chk_h(int argc, char** argv) {
    (void)argc; (void)argv;

    char nome[64]; file_info_t fi;
    int idx = 0, ok = 0, bad = 0, skip = 0;
    static uint8_t a[4096], b[4096], sl[64];

    t_line("--- chk: consistencia de leitura (2x + fatias) ---");

    while (idx < 2048 && sys_fat_readdir(idx, nome, &fi) == 1) {
        idx++;
        if ((fi.attributes & ATTR_DIR) || fi.size == 0 || fi.size > 4096) { skip++; continue; }

        char full[PATH_CAP];
        path_full(full, sizeof(full), nome);

        uint32_t sz = fi.size;
        memset(a, 0, sizeof(a));
        memset(b, 0, sizeof(b));

        int n1 = sys_fat_read(full, a, sz);
        int n2 = sys_fat_read(full, b, sz);

        int bom = (n1 == (int)sz) && (n2 == (int)sz) && (memcmp(a, b, sz) == 0);
        uint32_t dif_off = 0xFFFFFFFFu;

        if (!bom && n1 == (int)sz && n2 == (int)sz) {
            uint32_t d = 0;
            while (d < sz && a[d] == b[d]) d++;
            dif_off = d;
        }

        if (bom) {
            uint32_t offs[3];
            offs[0] = 0;
            offs[1] = sz / 2;
            offs[2] = (sz > 16) ? sz - 16 : 0;

            for (int k = 0; k < 3 && bom; k++) {
                uint32_t o = offs[k];
                if (o >= sz) continue;

                uint32_t len = sz - o;
                if (len > 64) len = 64;
                if (len == 0) continue;

                memset(sl, 0, sizeof(sl));
                int rc = sys_fat_read_at(full, sl, len, o);

                /* read_at devolve FS_SUCCESS (0), nao contagem */
                if (rc != FS_SUCCESS) { bom = 0; dif_off = o; break; }
                if (memcmp(sl, a + o, len) != 0) {
                    uint32_t d = 0;
                    while (d < len && sl[d] == a[o + d]) d++;
                    bom = 0; dif_off = o + d; break;
                }
            }
        }

        char l[128];
        strcpy(l, " "); strcat(l, nome);
        if (bom) strcat(l, "  OK");
        else {
            strcat(l, "  DIVERGENTE!");
            if (dif_off != 0xFFFFFFFFu) {
                char num[16];
                strcat(l, " @");
                itoa((uint64_t)dif_off, num, 10);
                strcat(l, num);
            }
        }
        t_line(l);

        if (bom) ok++; else bad++;
    }

    char s[96]; char x[12], y[12], z[12];
    itoa((uint64_t)(uint32_t)ok, x, 10);
    itoa((uint64_t)(uint32_t)bad, y, 10);
    itoa((uint64_t)(uint32_t)skip, z, 10);
    strcpy(s, "chk: "); strcat(s, x); strcat(s, " ok, "); strcat(s, y);
    strcat(s, " divergentes, "); strcat(s, z); strcat(s, " pulados");
    t_line(s);
}

static void cmd_klog_h(int argc, char** argv) {
    (void)argc; (void)argv;
    static char kb[2048];
    int n = sys_read_kernel_log(kb, sizeof(kb) - 1);
    if (n <= 0) { t_line("(sem logs novos do kernel)"); return; }
    kb[n] = 0;
    if (g_redir) { t_line(kb); return; }
    GUI_Memo_AddStr(TerminalMemo, kb);
    GUI_Memo_AddStr(TerminalMemo, "\n");
    g_line_start = TerminalMemo->TextLength;
}

static void cmd_dbg_h(int argc, char** argv) {
    if (argc < 2) { t_line("uso: dbg <mensagem>"); return; }
    sys_debug(argv[1]);
    t_line("dbg: enviado ao debug do kernel.");
}

static void cmd_ps_h(int argc, char** argv) {
    (void)argc; (void)argv;
    TProcessInfo p_info[32];
    int total = sys_get_ps_data(p_info, 32);
    if (total <= 0) { t_line("Nenhum processo retornado."); return; }
    t_line("PID     STATUS      NOME");
    for (int i = 0; i < total; i++) {
        char pid_str[16]; char l[128];
        itoa((uint64_t)p_info[i].pid, pid_str, 10);
        strcpy(l, pid_str);
        while (strlen(l) < 8) strcat(l, " ");
        strcat(l, p_info[i].state == 1 ? "RUNNING     " : "READY       ");
        strcat(l, p_info[i].name);
        t_line(l);
    }
}

static void cmd_kill_h(int argc, char** argv) {
    if (argc < 2) { t_line("uso: kill <pid>"); return; }
    t_num("kill rc=", (uint64_t)(uint32_t)sys_kill((uint64_t)atoi(argv[1])));
}

static void cmd_run_h(int argc, char** argv) {
    if (argc < 2) { t_line("uso: run <arquivo.elf>"); return; }

    /* [FIX] passa o caminho COMPLETO. O SYS_EXEC le o prefixo e reserva
       a unidade certa para o carregamento do ELF. */
    char full[PATH_CAP];
    path_full(full, sizeof(full), argv[1]);
    if (!full[0]) { t_line("run: caminho invalido"); return; }

    char l[224];
    strcpy(l, "exec: ");
    strncat(l, full, sizeof(l) - strlen(l) - 1);
    t_line(l);

    /* PIDs que ja existiam antes do exec */
    uint64_t pids_antes[MAX_EXTERNAL_APPS];
    int n_antes = 0;

    ipc_lock(&IPC_CONTROL->lock);
    for (int s = 5; s < MAX_EXTERNAL_APPS; s++) {
        if (IPC_WINDOW_LIST[s].pid != 0 && n_antes < MAX_EXTERNAL_APPS) {
            pids_antes[n_antes++] = IPC_WINDOW_LIST[s].pid;
        }
    }
    ipc_unlock(&IPC_CONTROL->lock);

    int rc = sys_exec(full);

    if (rc != 0) {
        t_rc("run", rc);
        if (rc == -2) t_line("  ja ha um exec em andamento. aguarde.");
        if (rc == -3) t_line("  unidade ocupada ou indisponivel.");
        return;
    }

    t_line("run: ok, aguardando janela...");
    Flush_Grafico_Janela();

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
            strcpy(m, "run: janela na frente, slot ");
            itoa((uint64_t)(uint32_t)slot_novo, num, 10);
            strncat(m, num, sizeof(m) - strlen(m) - 1);
        } else {
            strcpy(m, "run: janela nao apareceu no prazo (app sem GUI?)");
        }
        t_line(m);
    }
}

static const char* classe_pci(uint8_t c) {
    switch (c) {
        case 0x00: return "Pre-Classificado";
        case 0x01: return "Armazenamento (SATA/IDE)";
        case 0x02: return "Rede (Ethernet)";
        case 0x03: return "Video (VGA/VESA)";
        case 0x04: return "Multimedia (Audio)";
        case 0x05: return "Controladora de Memoria";
        case 0x06: return "Ponte de Barramento";
        case 0x07: return "Comunicacao Simples (Serial)";
        case 0x08: return "Periferico de Sistema (PIC/DMA)";
        case 0x09: return "Dispositivo de Entrada";
        case 0x0C: return "Serial Bus (USB)";
        default:   return "Desconhecido";
    }
}

static void cmd_pci_h(int argc, char** argv) {
    (void)argc; (void)argv;
    typedef struct {
        uint8_t bus, slot, func;
        uint16_t vendor_id, device_id;
        uint8_t class_id, subclass_id, prog_if, encontrado;
    } __attribute__((packed)) pci_device_t;

    pci_device_t dev;
    int index = 0, n = 0;
    while (1) {
        if (sys_get_pci_device(index, (uintptr_t)&dev) == -1) break;
        char l[128]; char h[12];
        strcpy(l, "B:S:F "); itoa(dev.bus, h, 10); strcat(l, h); strcat(l, ":");
        itoa(dev.slot, h, 10); strcat(l, h); strcat(l, ":");
        itoa(dev.func, h, 10); strcat(l, h);
        strcat(l, "  vendor=0x"); itoa(dev.vendor_id, h, 16); strcat(l, h);
        strcat(l, " dev=0x"); itoa(dev.device_id, h, 16); strcat(l, h);
        t_line(l);
        char l2[96];
        strcpy(l2, "   -> "); strcat(l2, classe_pci(dev.class_id));
        t_line(l2);
        index++; n++;
    }
    t_num("dispositivos PCI: ", (uint64_t)(uint32_t)n);
}

static void cmd_vesa_h(int argc, char** argv) {
    (void)argc; (void)argv;
    vesa_info_t v;
    if (get_video_info(&v) != 0) { t_line("vesa: falha."); return; }
    char l[96]; char n[12];
    strcpy(l, "video: "); itoa(v.width, n, 10); strcat(l, n); strcat(l, "x");
    itoa(v.height, n, 10); strcat(l, n); strcat(l, " bpp=");
    itoa(v.bpp, n, 10); strcat(l, n);
    t_line(l);
}

static void cmd_mouse_h(int argc, char** argv) {
    (void)argc; (void)argv;
    mouse_t m;
    get_mouse(&m);
    char l[96]; char n[12];
    strcpy(l, "mouse: x="); itoa(m.x, n, 10); strcat(l, n); strcat(l, " y=");
    itoa(m.y, n, 10); strcat(l, n); strcat(l, " botoes=");
    itoa(m.buttons, n, 10); strcat(l, n);
    t_line(l);
}

static void cmd_net_h(int argc, char** argv) {
    (void)argc; (void)argv;
    uint8_t mac[6];
    if (sys_net_get_mac(mac) != 0) { t_line("net: falha ao ler MAC."); return; }
    static const char hx[] = "0123456789ABCDEF";
    char l[64] = "MAC: ";
    for (int i = 0; i < 6; i++) {
        char h[3]; h[0] = hx[mac[i] >> 4]; h[1] = hx[mac[i] & 0xF]; h[2] = 0;
        strcat(l, h); if (i < 5) strcat(l, ":");
    }
    t_line(l);
}

static void cmd_ser_h(int argc, char** argv) {
    if (argc < 2) { t_line("uso: ser <texto>"); return; }
    static int ser_id = -1;
    if (ser_id < 0) ser_id = sys_serial_open(1, 9600);
    if (ser_id < 0) { t_line("ser: falha ao abrir COM1."); return; }
    sys_serial_write(ser_id, argv[1], (uint32_t)strlen(argv[1]));
    t_line("ser: enviado p/ COM1 (9600).");
}

static void cmd_beep_h(int argc, char** argv) {
    (void)argc; (void)argv;
    static int16_t bb[9600 * 2];
    int frames = 4800, period = 54;
    for (int i = 0; i < frames; i++) {
        int16_t v = ((i % period) < period / 2) ? 8000 : -8000;
        bb[i * 2] = v; bb[i * 2 + 1] = v;
    }
    t_num("beep rc=", (uint64_t)(uint32_t)sys_audio_play(bb, (uint32_t)(frames * 4), false));
}

/* ---------------- DISPATCH TABLE ---------------- */
typedef struct { const char* name; cmd_handler_t handler; } CommandMap;

static const CommandMap g_cmd_table[] = {
    {"help", cmd_help_h}, {"?", cmd_help_h},
    {"clear", cmd_clear_h}, {"cls", cmd_clear_h},
    {"ver", cmd_ver_h}, {"ticks", cmd_ticks_h}, {"pid", cmd_pid_h},
    {"klog", cmd_klog_h}, {"dbg", cmd_dbg_h}, {"history", cmd_history_h},
    {"c:", cmd_drive_h}, {"C:", cmd_drive_h},
    {"d:", cmd_drive_h}, {"D:", cmd_drive_h},
    {"e:", cmd_drive_h}, {"E:", cmd_drive_h},
    {"0:", cmd_drive_h}, {"1:", cmd_drive_h}, {"2:", cmd_drive_h},
    {"ls", cmd_ls_h}, {"dir", cmd_ls_h}, {"cd", cmd_cd_h}, {"pwd", cmd_pwd_h},
    {"cat", cmd_cat_h}, {"hex", cmd_hex_h}, {"stat", cmd_stat_h},
    {"rm", cmd_rm_h}, {"cp", cmd_cp_h}, {"mv", cmd_mv_h},
    {"mkdir", cmd_mkdir_h}, {"touch", cmd_touch_h},
    {"write", cmd_write_h}, {"append", cmd_append_h},
    {"grep", cmd_grep_h}, {"chk", cmd_chk_h},
    {"ps", cmd_ps_h}, {"kill", cmd_kill_h}, {"run", cmd_run_h},
    {"pci", cmd_pci_h}, {"vesa", cmd_vesa_h}, {"mouse", cmd_mouse_h},
    {"net", cmd_net_h}, {"ser", cmd_ser_h}, {"beep", cmd_beep_h},
    {NULL, NULL}
};

void Processar_Comando_Terminal(char* input) {
    /* "cdpasta" => "cd pasta" */
    if (strncmp(input, "cd", 2) == 0 && input[2] != ' ' && input[2] != 0) {
        int len = (int)strlen(input);
        if (len + 1 < CMD_BUFFER_SIZE) {
            for (int k = len + 1; k > 2; k--) input[k] = input[k - 1];
            input[2] = ' ';
        }
    }

    char* argv[MAX_ARGS];
    int argc = tokenize_line(input, argv);
    if (argc == 0) return;

    for (int i = 0; g_cmd_table[i].name != NULL; i++) {
        if (strcmp(argv[0], g_cmd_table[i].name) == 0) {
            g_cmd_table[i].handler(argc, argv);
            return;
        }
    }

    char m[96];
    strcpy(m, "comando desconhecido: ");
    strncat(m, argv[0], sizeof(m) - strlen(m) - 1);
    strcat(m, "  (digite help)");
    t_line(m);
}

/* ---------------- redirecao ---------------- */
static void parse_and_run(char* line) {
    g_redir = 0; g_redir_len = 0;
    g_redir_file[0] = '\0';

    char* p = strstr(line, ">>");
    int mode = 2;
    if (!p) { p = strchr(line, '>'); mode = 1; }
    if (p) {
        *p = 0;
        char* f = p + (mode == 2 ? 2 : 1);
        while (*f == ' ') f++;
        int lt = (int)strlen(line);
        while (lt > 0 && line[lt - 1] == ' ') line[--lt] = 0;
        if (f[0] && line[0]) {
            g_redir = mode;
            /* [FIX] guarda o caminho COMPLETO com a letra */
            path_full(g_redir_file, sizeof(g_redir_file), f);
            if (!g_redir_file[0]) g_redir = 0;
        }
    }
    if (!line[0]) { g_redir = 0; return; }

    Processar_Comando_Terminal(line);

    if (g_redir) {
        int rc;
        if (g_redir == 1) rc = sys_fat_write(g_redir_file, g_redir_buf, (uint32_t)g_redir_len);
        else              rc = sys_fat_append(g_redir_file, g_redir_buf, (uint32_t)g_redir_len);

        g_redir = 0;
        char m[256]; char nn[12];
        itoa((uint64_t)(uint32_t)g_redir_len, nn, 10);
        strcpy(m, (rc == 0) ? "redirect ok: " : "redirect FALHOU: ");
        strcat(m, nn); strcat(m, " bytes -> ");
        strncat(m, g_redir_file, sizeof(m) - strlen(m) - 1);
        t_line(m);
        if (rc != 0) t_rc("  redirect", rc);
    }
}

/* ---------------- AUTOEXEC ---------------- */
static void rodar_autoexec(void) {
    file_info_t fi;
    if (sys_fat_stat("AUTOEXEC.TXT", &fi) != 0 || fi.size == 0) return;

    static char buf[4096];
    uint32_t want = (fi.size > 4094) ? 4094 : fi.size;
    int n = sys_fat_read("AUTOEXEC.TXT", buf, want);
    if (n <= 0) return;
    buf[n] = 0;

    t_line("--- AUTOEXEC.TXT encontrado: executando ---");
    char* p = buf;
    while (p && *p) {
        char* nl = strchr(p, '\n');
        if (nl) *nl = 0;
        int l = (int)strlen(p);
        if (l && p[l - 1] == '\r') p[l - 1] = 0;
        char* q = p; while (*q == ' ' || *q == '\t') q++;
        if (*q && *q != '#' && *q != ';') { t_line(q); parse_and_run(q); }
        p = nl ? nl + 1 : 0;
    }
    t_line("--- fim do AUTOEXEC ---");
}

/* ---------------- TECLADO DA LINHA ---------------- */
static void Tecla_Linha(unsigned char k) {
    int n = (int)strlen(cmd_buffer);

    if (k == '\n' || k == '\r') {
        char line[CMD_BUFFER_SIZE];
        strcpy(line, cmd_buffer);

        char* lp = line;
        while (*lp == ' ') lp++;
        int ll = (int)strlen(lp);
        while (ll > 0 && lp[ll - 1] == ' ') lp[--ll] = 0;

        GUI_Memo_SetCursor(TerminalMemo, g_line_start + n);
        GUI_Memo_AddStr(TerminalMemo, "\n");
        g_line_start = TerminalMemo->TextLength;

        if (ll > 0) {
            char expanded[CMD_BUFFER_SIZE];
            expanded[0] = 0;
            if (strcmp(lp, "!!") == 0) {
                if (g_hist_count > 0) strcpy(expanded, g_hist[g_hist_count - 1]);
                else t_line("history vazio.");
            } else if (lp[0] == '!' && lp[1] >= '1' && lp[1] <= '9') {
                int idxh = lp[1] - '1';
                if (idxh < g_hist_count) strcpy(expanded, g_hist[idxh]);
                else t_line("indice de history invalido.");
            } else strcpy(expanded, lp);

            if (expanded[0]) {
                if (strcmp(expanded, lp) != 0) {
                    GUI_Memo_AddStr(TerminalMemo, expanded);
                    GUI_Memo_AddStr(TerminalMemo, "\n");
                    g_line_start = TerminalMemo->TextLength;
                }
                hist_record(expanded);
                parse_and_run(expanded);
            }
        }

        Escrever_Prompt();
        g_hist_pos = -1;
        return;
    }

    if (k == 8) {
        if (cmd_idx <= 0) return;
        for (int i = cmd_idx - 1; i < n - 1; i++) cmd_buffer[i] = cmd_buffer[i + 1];
        cmd_buffer[n - 1] = '\0';
        Linha_Reescrever(cmd_buffer, cmd_idx - 1);
        return;
    }

    if (k == KEY_DELETE) {
        if (cmd_idx >= n) return;
        for (int i = cmd_idx; i < n - 1; i++) cmd_buffer[i] = cmd_buffer[i + 1];
        cmd_buffer[n - 1] = '\0';
        Linha_Reescrever(cmd_buffer, cmd_idx);
        return;
    }

    if (k == KEY_LEFT) {
        if (cmd_idx > 0) {
            cmd_idx--;
            GUI_Memo_SetCursor(TerminalMemo, g_line_start + cmd_idx);
        }
        return;
    }
    if (k == KEY_RIGHT) {
        if (cmd_idx < n) {
            cmd_idx++;
            GUI_Memo_SetCursor(TerminalMemo, g_line_start + cmd_idx);
        }
        return;
    }

    if (k == KEY_HOME) {
        cmd_idx = 0;
        GUI_Memo_SetCursor(TerminalMemo, g_line_start);
        return;
    }
    if (k == KEY_END) {
        cmd_idx = n;
        GUI_Memo_SetCursor(TerminalMemo, g_line_start + n);
        return;
    }

    if (k == KEY_UP)   { hist_navegar(-1); return; }
    if (k == KEY_DOWN) { hist_navegar(+1); return; }

    if ((k >= 32 && k <= 126) || k >= 0x80) {
        if (n >= CMD_BUFFER_SIZE - 1) return;
        for (int i = n; i > cmd_idx; i--) cmd_buffer[i] = cmd_buffer[i - 1];
        cmd_buffer[cmd_idx] = (char)k;
        cmd_buffer[n + 1] = '\0';
        Linha_Reescrever(cmd_buffer, cmd_idx + 1);
        return;
    }
}

/* ---------------- main ---------------- */
int main(int argc, char* argv[]) {
    (void)argc; (void)argv;
    static int ultimo_x = 0, ultimo_y = 0;
    static int mouse_hold_timer = 0;
    static int click_quiet = 3, mouse_down = 0;
    static bool primeiro_desenho = true;
    static bool ultimo_estado_foco = false;

    graphics_init_app(winWidth, winHeight);
    wm_init();
    my_app_slot = OS_IPC_RegisterApp("Terminal LBF", winWidth, winHeight);
    if (my_app_slot == -1) return -1;
    graphics_set_slot(my_app_slot);
    GUI_InitApplication(&MyApp, my_app_slot, "Terminal LBF v6.0", winWidth, winHeight);

    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_COLOR, 0xC0C0C0);

    GUI_CreateLabel(&MyApp, 10, 42, "LBF Console v6.0 - C:/ | help | C: D: E: | > ARQ | AUTOEXEC");
    TerminalMemo = GUI_CreateMemo(&MyApp, 10, 68, 700, 390);

    if (TerminalMemo && TerminalMemo->KernelHandle)
        gui_set_prop((void*)TerminalMemo->KernelHandle, PROP_COLOR, 0xFFFFFF);

    t_line("Terminal LBF v6.0 [console nativo - Dispatch Table + Parser]");
    t_line("digite help para a lista; help <cmd> para detalhe.");
    t_line("unidades: C: SATA | D: USB 1 | E: USB 2 (auto-init do EHCI)");
    t_line("caminhos com letra: cat D:/arq.txt | cp C:/a.txt D:/a.txt");
    t_line("Backspace Del <- -> Home End editam; setas cima/baixo = historico.");

    /* estabelece o contexto do processo na unidade C: */
    g_drive = 'C';
    strcpy(g_path, "/");
    sys_set_drive(DEV_SATA);

    rodar_autoexec();
    Escrever_Prompt();

    MyApp.ActiveFocus = TerminalMemo;
    g_focused_control = (void*)TerminalMemo->KernelHandle;
    gui_set_prop((void*)TerminalMemo->KernelHandle, PROP_SET_FOCUS, 1);

    memset(cmd_buffer, 0, CMD_BUFFER_SIZE);
    Flush_Grafico_Janela();

    while (1) {
        if (IPC_WINDOW_LIST[my_app_slot].is_active == 0) {
            Tratar_Fechamento_Software();
            break;
        }

        bool euTenhoFoco = (IPC_CONTROL->active_focus_slot == my_app_slot);
        bool precisa_redesenhar = false;

        if (primeiro_desenho) { primeiro_desenho = false; precisa_redesenhar = true; }

        if (euTenhoFoco != ultimo_estado_foco) {
            ultimo_estado_foco = euTenhoFoco;
            if (MyApp.MainWindow) ((TForm*)MyApp.MainWindow)->ActiveFocus = euTenhoFoco;
            precisa_redesenhar = true;
        }

        if (euTenhoFoco) {
            char key = Obter_Tecla_Entrada();
            if (key != 0) {
                int cur = GUI_Memo_GetCursor(TerminalMemo);
                if (cur < g_line_start) {
                    GUI_Memo_SetCursor(TerminalMemo, TerminalMemo->TextLength);
                }
                Linha_Sincronizar();
                Tecla_Linha((unsigned char)key);
                precisa_redesenhar = true;
            }
        }

        if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
            IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
            click_quiet = 0;

            if (euTenhoFoco) {
                int rel_x = IPC_WINDOW_LIST[my_app_slot].local_click_x;
                int rel_y = IPC_WINDOW_LIST[my_app_slot].local_click_y;
                ultimo_x = rel_x; ultimo_y = rel_y;
                mouse_down = 1;
                mouse_hold_timer = 0;
                events_process_mouse(rel_x, rel_y, 1, 0);
                if (GUI_ProcessMouseClick(&MyApp, rel_x, rel_y)) precisa_redesenhar = true;
            }
        } else {
            if (click_quiet < 3) click_quiet++;
        }

        if (mouse_hold_timer > 0) mouse_hold_timer--;

        if (click_quiet >= 3 && mouse_down) {
            events_process_mouse(ultimo_x, ultimo_y, 0, 0);
            GUI_MouseRelease(&MyApp);
            mouse_down = 0;
            precisa_redesenhar = true;
        }

        if (precisa_redesenhar) Flush_Grafico_Janela();
        sys_sleep(euTenhoFoco ? 16 : 32);
    }
    sys_exit();
    return 0;
}
