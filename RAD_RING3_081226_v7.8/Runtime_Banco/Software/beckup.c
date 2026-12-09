/* ============================================================================
   LBF BANCO BACKUP v3.1 - Snapshot / Verify / Restore / Rollback
   
   MUDANCA CENTRAL DA v3.1: QUARENTENA SEM MKDIR
   
   Sintoma observado: mkdir("BAK0001") funciona no snapshot, mas qualquer
   mkdir seguinte falha (QUAR0001, Q0001, nomes curtos tambem). O Gerenciador
   de Arquivos cria pasta na mesma raiz sem problema. Diferenca: entre os
   dois mkdir o backup ESCREVE arquivos. Suspeita: alocacao de cluster do
   FAT nao marca fim-de-cadeia, entao o proximo mkdir nao acha cluster livre
   dentro do mesmo processo.
   
   Solucao: a quarentena passa a ser um CONJUNTO DE ARQUIVOS dentro da
   pasta do snapshot, com prefixo Q_. Nenhum mkdir novo:
       BAK0001/Q_CADASTRO.CAT
       BAK0001/Q_CADA0001.TBL
   Usa apenas sys_fat_write("DIR/nome"), caminho comprovado em campo.
   Bonus: a quarentena fica junto do snapshot que a gerou, e sobrevive ao
   fechamento do app (o rollback le do disco, nao de variavel global).
   
   SEGURANCA (mantido da v3.0):
   - cmp_file com buffer DINAMICO do tamanho real e comparacao COMPLETA.
     A v2.4 usava buffers fixos de 4096 e lia fs.size inteiro -> estouro
     acima de 4 KB, e "IDENTICO" falso em arquivo maior (o restore pula
     a gravacao nesse caso -> perda silenciosa).
   - copy_file VERIFICA apos gravar (readback comparado), nao confia so
     no rc da syscall.
   - Teto por arquivo (BACKUP_MAX_FILE) com aviso, em vez de malloc cego.
   - Restore em dois passos: RESTAURAR arma, CONFIRMAR executa, ESC cancela.
   - Aborta se a quarentena ficar incompleta.
   
   INTERFACE:
   - ListView de snapshots, painel de detalhes com MANIFEST
   - ComboBoxEx de bancos detectados (.CAT na raiz)
   - Barra de progresso em overlay, contadores, status em Label de verdade
   - Memos brancos, arrasto de selecao, mouse no padrao validado
     (combo aberto = so GUI_ProcessMouseClick, nunca events_process_mouse)
   
   MANTIDO (comprovado):
   - Leitura INTEIRA via sys_fat_read. NUNCA sys_fat_read_at p/ conteudo.
   - Escrita fatiada: 1a fatia sys_fat_write("DIR/arq"), demais
     sys_fat_write_at com cwd no dir (nome puro).
   - Sondas R0/R1 de entradas da raiz.
   - cwd="/" em todo handler.
============================================================================ */

#include "Runtime_sdk/sdk/libgui.h"
#include "../system/graphics.h"
#include "../gui/wm.h"
#include "../system/string.h"
#include "../system/liblib.h"
#include "../system/sysutils.h"
#include "Runtime_sdk/components/TOS_IPC.h"

void gui_draw_form(TForm* form);
void gui_render_form(TForm* form);
extern void events_process_mouse(int x, int y, int pressed, int button);
extern void* g_focused_control;

/* ============================================================================
   [1] CONFIGURACAO
============================================================================ */

#define APP_TITLE   "LBF Banco Backup v3.1"

#define WIN_W       780
#define WIN_H       600

#define MAX_ARQ         32
#define MAX_SNAPS       48
#define MAX_BANCOS      8
#define NAME_CAP        16
#define PATH_CAP        48
#define MSG_LEN         224

/* Prefixo dos arquivos de quarentena dentro do snapshot.
   Q_ + nome de ate 12 chars = 14, cabe no 8.3? NAO: o kernel aceita nomes
   longos nos seus testes (CADASTRO.CAT tem 12). Mantemos Q_ + nome original
   e deixamos o FS resolver, como ja faz com CADASTRO.CAT. */
#define QPREFIX         "Q_"

#define BACKUP_MAX_FILE (256u * 1024u)
#define WRITE_SLICE     4096u

#define K_ESC       27
#define K_F5        133
#define K_DELETE    127

#define CLICK_COOLDOWN  8
#define CLICK_QUIET     3

/* Faixas verticais do layout */
#define FY_CFG_LBL   40
#define FY_CFG       58
#define FY_ACT       90
#define FY_LIST_LBL  126
#define FY_LIST      144
#define FY_DET_LBL   126
#define FY_DET       144
#define FY_BAR_LBL   300
#define FY_BAR       318
#define FY_LOG_LBL   348
#define FY_LOG       366
#define FY_STAT      566

/* Cores */
#define COR_JANELA  0xC0C0C0
#define COR_BRANCO  0xFFFFFF
#define COR_BAR_FUN 0xE0E0E0
#define COR_BAR_OK  0x2E8B57
#define COR_BAR_ERR 0xB03030
#define COR_BAR_RUN 0x2D6CDF
#define COR_BORDA   0x808080

int my_app_slot = -1;
TGUIEnvironment MyApp;

/* --- Componentes --- */
static TGUIControl* CbBanco     = NULL;
static TGUIControl* EditBanco   = NULL;
static TGUIControl* BtnDetectar = NULL;
static TGUIControl* EditSnap    = NULL;
static TGUIControl* BtnListar   = NULL;

static TGUIControl* BtnSnapshot = NULL;
static TGUIControl* BtnVerify   = NULL;
static TGUIControl* BtnRestaurar= NULL;
static TGUIControl* BtnConfirmar= NULL;
static TGUIControl* BtnRollback = NULL;
static TGUIControl* BtnLimpar   = NULL;
static TGUIControl* BtnSalvarLog= NULL;
static TGUIControl* BtnDiag     = NULL;

static TGUIControl* SnapList    = NULL;
static TGUIControl* DetailMemo  = NULL;
static TGUIControl* LogMemo     = NULL;

static TGUIControl* LblStatus   = NULL;
static TGUIControl* LblContador = NULL;

/* ============================================================================
   [2] ESTADO
============================================================================ */

static char g_arq[MAX_ARQ][NAME_CAP];
static int  g_narq = 0;

typedef struct {
    char nome[NAME_CAP];
    int  nfiles;      /* arquivos do banco (sem MANIFEST nem Q_) */
    int  nquar;       /* arquivos de quarentena (Q_) */
    uint32_t bytes;
} SnapInfo;

static SnapInfo g_snaps[MAX_SNAPS];
static int  g_nsnap = 0;

static char g_bancos[MAX_BANCOS][NAME_CAP];
static int  g_nbancos = 0;

/* Confirmacao de restore em dois passos */
static bool restore_armado = false;
static char restore_alvo[NAME_CAP] = "";

/* Progresso (overlay) */
static bool prog_ativo = false;
static int  prog_total = 0;
static int  prog_feito = 0;
static int  prog_erros = 0;
static char prog_label[64] = "";

/* Contadores da ultima operacao */
static int      last_files = 0;
static uint32_t last_bytes = 0;
static int      last_ok    = 0;
static int      last_bad   = 0;

static char status_msg[MSG_LEN] = "Pronto.";

static void Flush_Grafico_Janela(void);
static void Atualizar_Status(void);
static void log_line(const char* m);
static void Op_Diag(void);

/* ============================================================================
   [3] HELPERS DE TEXTO / STATUS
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
    Atualizar_Status();
}

static void format_bytes(char* out, size_t n, uint32_t bytes) {
    out[0] = '\0';
    if (bytes >= 1048576u) { num_cat(out, n, bytes / 1048576u); s_cat(out, n, " MB"); }
    else if (bytes >= 1024u) { num_cat(out, n, bytes / 1024u); s_cat(out, n, " KB"); }
    else { num_cat(out, n, bytes); s_cat(out, n, " B"); }
}

static void upper_copy(char* dst, size_t cap, const char* src, int max) {
    size_t i = 0;
    if (!dst || cap == 0) return;
    while (src && src[i] && (int)i < max && i < cap - 1) {
        char c = src[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        dst[i] = c;
        i++;
    }
    dst[i] = '\0';
}

static void seq_name(char* out, size_t cap, const char* prefix, int n) {
    s_copy(out, cap, prefix);
    char d[5];
    d[0] = (char)('0' + (n / 1000) % 10);
    d[1] = (char)('0' + (n / 100) % 10);
    d[2] = (char)('0' + (n / 10) % 10);
    d[3] = (char)('0' + n % 10);
    d[4] = '\0';
    s_cat(out, cap, d);
}

static int dentro(TGUIControl* c, int x, int y) {
    return c && x >= c->Left && x < (c->Left + c->Width) &&
                y >= c->Top  && y < (c->Top + c->Height);
}

static bool Clique_Em_Texto(int rx, int ry) {
    TGUIControl* alvos[] = { EditBanco, EditSnap, DetailMemo, LogMemo };
    for (size_t i = 0; i < sizeof(alvos)/sizeof(alvos[0]); i++)
        if (dentro(alvos[i], rx, ry)) return true;
    return false;
}

/* Nomes de quarentena: Q0, Q1, ... Q31 (curtos, cabem no 8.3).
   O mapa indice -> nome original fica em QMAP.TXT no snapshot. */
#define QMAP_FILE "QMAP.TXT"

static void quar_idx_name(char* out, size_t cap, int idx) {
    char n[8];
    itoa((uint64_t)(uint32_t)idx, n, 10);
    s_copy(out, cap, "Q");
    s_cat(out, cap, n);
}

static bool eh_quar(const char* nome) {
    if (!nome || nome[0] != 'Q') return false;
    if (strcmp(nome, QMAP_FILE) == 0) return false;
    /* Q seguido só de dígitos */
    for (const char* p = nome + 1; *p; p++)
        if (*p < '0' || *p > '9') return false;
    return nome[1] != '\0';
}

/* ============================================================================
   [4] LOG
============================================================================ */

static void log_line(const char* m) {
    char buf[MSG_LEN + 8];
    s_copy(buf, sizeof(buf), m);
    s_cat(buf, sizeof(buf), "\n");
    if (LogMemo) GUI_Memo_AddStr(LogMemo, buf);
    sys_debug(m);
}

static void log_num(const char* label, uint32_t v) {
    char b[MSG_LEN];
    s_copy(b, sizeof(b), label);
    num_cat(b, sizeof(b), v);
    log_line(b);
}

/* ============================================================================
   [5] PROGRESSO (overlay)
============================================================================ */

#define BAR_X 12
#define BAR_Y FY_BAR
#define BAR_W (WIN_W - 24)
#define BAR_H 18

static void Prog_Iniciar(const char* label, int total) {
    prog_ativo = true;
    prog_total = total > 0 ? total : 1;
    prog_feito = 0;
    prog_erros = 0;
    s_copy(prog_label, sizeof(prog_label), label);
    Flush_Grafico_Janela();
}

static void Prog_Avanca(bool ok) {
    prog_feito++;
    if (!ok) prog_erros++;
    Flush_Grafico_Janela();
}

static void Prog_Fim(void) {
    prog_ativo = false;
    Flush_Grafico_Janela();
}

static void Desenhar_Progresso(void) {
    sys_draw_rect(BAR_X, BAR_Y, BAR_W, BAR_H, COR_BAR_FUN);
    sys_draw_rect(BAR_X,             BAR_Y,             BAR_W, 1, COR_BORDA);
    sys_draw_rect(BAR_X,             BAR_Y + BAR_H - 1, BAR_W, 1, COR_BORDA);
    sys_draw_rect(BAR_X,             BAR_Y,             1, BAR_H, COR_BORDA);
    sys_draw_rect(BAR_X + BAR_W - 1, BAR_Y,             1, BAR_H, COR_BORDA);

    int util = BAR_W - 4;
    if (prog_total <= 0) return;

    int w = (int)((uint64_t)util * (uint64_t)prog_feito / (uint64_t)prog_total);
    if (w < 0) w = 0;
    if (w > util) w = util;

    uint32_t cor = prog_ativo ? COR_BAR_RUN
                              : (prog_erros ? COR_BAR_ERR : COR_BAR_OK);
    if (w > 0) sys_draw_rect(BAR_X + 2, BAR_Y + 2, w, BAR_H - 4, cor);

    char txt[96];
    s_copy(txt, sizeof(txt), prog_label);
    if (prog_total > 1) {
        s_cat(txt, sizeof(txt), "  ");
        num_cat(txt, sizeof(txt), (uint32_t)prog_feito);
        s_cat(txt, sizeof(txt), "/");
        num_cat(txt, sizeof(txt), (uint32_t)prog_total);
    }
    int tw = (int)strlen(txt) * 8;
    int tx = BAR_X + (BAR_W - tw) / 2;
    if (tx < BAR_X + 4) tx = BAR_X + 4;
    sys_draw_string(tx, BAR_Y + 5, txt, 0x000000, 1);
}

/* ============================================================================
   [6] STATUS / CONTADORES
============================================================================ */

static void Atualizar_Status(void) {
    Label_SetText(LblStatus, status_msg);

    char buf[128], sz[24];
    buf[0] = '\0';
    s_cat(buf, sizeof(buf), "arquivos ");
    num_cat(buf, sizeof(buf), (uint32_t)last_files);
    s_cat(buf, sizeof(buf), "  |  ");
    format_bytes(sz, sizeof(sz), last_bytes);
    s_cat(buf, sizeof(buf), sz);
    s_cat(buf, sizeof(buf), "  |  ok ");
    num_cat(buf, sizeof(buf), (uint32_t)last_ok);
    s_cat(buf, sizeof(buf), "  falhas ");
    num_cat(buf, sizeof(buf), (uint32_t)last_bad);
    Label_SetText(LblContador, buf);
}

static void Zerar_Contadores(void) {
    last_files = 0; last_bytes = 0; last_ok = 0; last_bad = 0;
    Atualizar_Status();
}

/* ============================================================================
   [7] IPC / JANELA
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
    Desenhar_Progresso();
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
   [8] FILESYSTEM HELPERS
============================================================================ */

static int fs_root(void) {
    int r = sys_fat_chdir("/");
    if (r != 0) r = sys_fat_chdir("0:/");
    return r;
}

static int fs_contar_raiz(void) {
    fs_root();
    char nome[64]; file_info_t fi;
    int idx = 0, n = 0;
    while (idx < 2048 && sys_fat_readdir(idx, nome, &fi) == 1) {
        idx++;
        if (strcmp(nome, ".") == 0 || strcmp(nome, "..") == 0) continue;
        n++;
    }
    fs_root();
    return n;
}

static int max_seq(const char* prefix) {
    fs_root();
    char nome[64]; file_info_t fi;
    int idx = 0, maxv = 0;
    int plen = (int)strlen(prefix);
    while (idx < 2048 && sys_fat_readdir(idx, nome, &fi) == 1) {
        idx++;
        if (!(fi.attributes & 0x10)) continue;
        if (strncmp(nome, prefix, plen) != 0) continue;
        int v = 0, digits = 0;
        for (const char* p = nome + plen; *p; p++) {
            if (*p < '0' || *p > '9') { digits = -1; break; }
            v = v * 10 + (*p - '0'); digits++;
        }
        if (digits > 0 && v > maxv) maxv = v;
    }
    fs_root();
    return maxv;
}

static void Detectar_Bancos(void) {
    g_nbancos = 0;
    fs_root();
    char nome[64]; file_info_t fi;
    int idx = 0;
    while (idx < 2048 && sys_fat_readdir(idx, nome, &fi) == 1) {
        idx++;
        if (fi.attributes & 0x10) continue;
        int L = (int)strlen(nome);
        if (L < 5 || strcmp(nome + L - 4, ".CAT") != 0) continue;
        if (g_nbancos >= MAX_BANCOS) break;

        char base[NAME_CAP];
        int nb = L - 4;
        if (nb > NAME_CAP - 1) nb = NAME_CAP - 1;
        for (int i = 0; i < nb; i++) base[i] = nome[i];
        base[nb] = '\0';
        s_copy(g_bancos[g_nbancos], NAME_CAP, base);
        g_nbancos++;
    }
    fs_root();
}

static int descobrir_arquivos(const char* banco) {
    g_narq = 0;
    if (!banco || !banco[0]) return 0;

    fs_root();
    char cat[NAME_CAP];
    upper_copy(cat, sizeof(cat), banco, 8);
    s_cat(cat, sizeof(cat), ".CAT");

    file_info_t fi;
    if (sys_fat_stat(cat, &fi) == 0) {
        s_copy(g_arq[g_narq], NAME_CAP, cat);
        g_narq++;
    }

    char base4[5];
    upper_copy(base4, sizeof(base4), banco, 4);

    char nome[64];
    int idx = 0;
    while (idx < 2048 && sys_fat_readdir(idx, nome, &fi) == 1) {
        idx++;
        if (fi.attributes & 0x10) continue;
        if (strncmp(nome, base4, 4) != 0) continue;
        int L = (int)strlen(nome);
        if (L < 5 || strcmp(nome + L - 4, ".TBL") != 0) continue;
        if (g_narq >= MAX_ARQ) break;
        s_copy(g_arq[g_narq], NAME_CAP, nome);
        g_narq++;
    }
    fs_root();
    return g_narq;
}

static void Banco_Atual(char* out, size_t cap) {
    const char* t = edit_text(EditBanco);
    if (t && t[0]) { s_copy(out, cap, t); return; }
    if (CbBanco) {
        const char* c = GUI_ComboBoxEx_GetText(CbBanco);
        if (c && c[0]) { s_copy(out, cap, c); return; }
    }
    out[0] = '\0';
}

static void Snap_Atual(char* out, size_t cap) {
    const char* t = edit_text(EditSnap);
    if (t && t[0]) { s_copy(out, cap, t); return; }
    int m = max_seq("BAK");
    if (m == 0) { out[0] = '\0'; return; }
    seq_name(out, cap, "BAK", m);
}

/* ============================================================================
   [9] COMPARADOR — buffer dinamico, comparacao COMPLETA
============================================================================ */

static int cmp_file(const char* dir_a, const char* name_a,
                    const char* dir_b, const char* name_b,
                    uint32_t* sa, uint32_t* sb, uint32_t* diff_off) {
    if (sa) *sa = 0;
    if (sb) *sb = 0;
    if (diff_off) *diff_off = 0xFFFFFFFFu;

    file_info_t fa, fb;

    if (dir_a && dir_a[0]) { if (sys_fat_chdir(dir_a) != 0) { fs_root(); return 0; } }
    else fs_root();
    if (sys_fat_stat(name_a, &fa) != 0) { fs_root(); return 0; }
    if (sa) *sa = fa.size;

    if (dir_b && dir_b[0]) { if (sys_fat_chdir(dir_b) != 0) { fs_root(); return 0; } }
    else fs_root();
    if (sys_fat_stat(name_b, &fb) != 0) { fs_root(); return 0; }
    if (sb) *sb = fb.size;

    if (fa.size != fb.size) { fs_root(); return 0; }
    if (fa.size == 0) { fs_root(); return 1; }

    if (fa.size > BACKUP_MAX_FILE) {
        log_line("cmp: arquivo acima do teto, comparacao abortada");
        fs_root();
        return 0;
    }

    uint8_t* ba = (uint8_t*)malloc(fa.size);
    uint8_t* bb = (uint8_t*)malloc(fb.size);
    if (!ba || !bb) {
        if (ba) free(ba);
        if (bb) free(bb);
        log_line("cmp: sem memoria para comparar");
        fs_root();
        return 0;
    }

    if (dir_a && dir_a[0]) sys_fat_chdir(dir_a); else fs_root();
    int ra = sys_fat_read(name_a, ba, fa.size);

    if (dir_b && dir_b[0]) sys_fat_chdir(dir_b); else fs_root();
    int rb = sys_fat_read(name_b, bb, fb.size);

    int resultado = 0;
    if (ra == (int)fa.size && rb == (int)fb.size) {
        if (memcmp(ba, bb, fa.size) == 0) resultado = 1;
        else if (diff_off) {
            uint32_t d = 0;
            while (d < fa.size && ba[d] == bb[d]) d++;
            *diff_off = d;
        }
    }

    free(ba);
    free(bb);
    fs_root();
    return resultado;
}

static int cmp_snap(const char* snap, const char* name,
                    uint32_t* sa, uint32_t* sb, uint32_t* off) {
    return cmp_file(NULL, name, snap, name, sa, sb, off);
}

/* ============================================================================
   [10] COPIA — leitura inteira, escrita fatiada, VERIFY apos gravar
   
   Permite nome de DESTINO diferente do de origem (usado na quarentena).
============================================================================ */

static int copy_named(const char* src_dir, const char* src_name,
                      const char* dst_dir, const char* dst_name,
                      uint32_t* bytes_out) {
    if (bytes_out) *bytes_out = 0;

    if (src_dir && src_dir[0]) { if (sys_fat_chdir(src_dir) != 0) { fs_root(); return 0; } }
    else fs_root();

    file_info_t fs;
    if (sys_fat_stat(src_name, &fs) != 0) { fs_root(); return 0; }

    if (fs.size > BACKUP_MAX_FILE) {
        char m[MSG_LEN];
        s_copy(m, sizeof(m), "  PULADO (acima do teto): ");
        s_cat(m, sizeof(m), src_name);
        log_line(m);
        fs_root();
        return 0;
    }

    uint8_t* buf = (uint8_t*)malloc(fs.size ? fs.size : 1);
    if (!buf) { log_line("  sem memoria para copiar"); fs_root(); return 0; }

    int rd = sys_fat_read(src_name, buf, fs.size);
    if (rd != (int)fs.size) {
        char m[MSG_LEN];
        s_copy(m, sizeof(m), "  leitura falhou: ");
        s_cat(m, sizeof(m), src_name);
        s_cat(m, sizeof(m), " (");
        num_cat(m, sizeof(m), (uint32_t)(rd > 0 ? rd : 0));
        s_cat(m, sizeof(m), "/");
        num_cat(m, sizeof(m), fs.size);
        s_cat(m, sizeof(m), ")");
        log_line(m);
        free(buf); fs_root();
        return 0;
    }

    char dest[PATH_CAP];
    if (dst_dir && dst_dir[0]) {
        s_copy(dest, sizeof(dest), dst_dir);
        s_cat(dest, sizeof(dest), "/");
        s_cat(dest, sizeof(dest), dst_name);
    } else {
        s_copy(dest, sizeof(dest), dst_name);
    }

    uint32_t off = 0;
    int first = 1, ok = 1;

    do {
        uint32_t n = fs.size - off;
        if (n > WRITE_SLICE) n = WRITE_SLICE;

        if (first) {
            fs_root();
            if (sys_fat_write(dest, buf, n) != 0) { ok = 0; break; }
            first = 0;
        } else {
            if (dst_dir && dst_dir[0]) sys_fat_chdir(dst_dir); else fs_root();
            if (sys_fat_write_at(dst_name, buf + off, n, off) != 0) { ok = 0; break; }
        }
        off += n;
    } while (off < fs.size);

    free(buf);
    fs_root();

    if (!ok) { log_line("  escrita falhou"); return 0; }

    /* VERIFY: readback do destino comparado com a origem */
    uint32_t sa = 0, sb = 0, dif = 0;
    if (!cmp_file(src_dir, src_name, dst_dir, dst_name, &sa, &sb, &dif)) {
        char m[MSG_LEN];
        s_copy(m, sizeof(m), "  VERIFY falhou: ");
        s_cat(m, sizeof(m), dst_name);
        if (sa != sb) {
            s_cat(m, sizeof(m), " (orig=");
            num_cat(m, sizeof(m), sa);
            s_cat(m, sizeof(m), " dest=");
            num_cat(m, sizeof(m), sb);
            s_cat(m, sizeof(m), ")");
        } else if (dif != 0xFFFFFFFFu) {
            s_cat(m, sizeof(m), " (offset ");
            num_cat(m, sizeof(m), dif);
            s_cat(m, sizeof(m), ")");
        }
        log_line(m);
        return 0;
    }

    if (bytes_out) *bytes_out = fs.size;
    return 1;
}

static int copy_root_to_dir(const char* name, const char* dir, uint32_t* b) {
    return copy_named(NULL, name, dir, name, b);
}

static int copy_snap_to_root(const char* snap, const char* name, uint32_t* b) {
    return copy_named(snap, name, NULL, name, b);
}

/* ============================================================================
   [11] LISTAGEM DE SNAPSHOTS
============================================================================ */

static void Coletar_Snaps(void) {
    g_nsnap = 0;
    fs_root();

    char nome[64]; file_info_t fi;
    int idx = 0;
    while (idx < 2048 && sys_fat_readdir(idx, nome, &fi) == 1) {
        idx++;
        if (!(fi.attributes & 0x10)) continue;
        if (strncmp(nome, "BAK", 3) != 0) continue;
        if (g_nsnap >= MAX_SNAPS) break;

        SnapInfo* si = &g_snaps[g_nsnap];
        s_copy(si->nome, NAME_CAP, nome);
        si->nfiles = 0;
        si->nquar  = 0;
        si->bytes  = 0;

        if (sys_fat_chdir(nome) == 0) {
            char n2[64]; file_info_t f2;
            int j = 0;
            while (j < 2048 && sys_fat_readdir(j, n2, &f2) == 1) {
                j++;
                if (f2.attributes & 0x10) continue;
                if (strcmp(n2, "MANIFEST.TXT") == 0) continue;
                if (strcmp(n2, QMAP_FILE) == 0) continue;
                if (eh_quar(n2)) { si->nquar++; continue; }
                si->nfiles++;
                si->bytes += f2.size;
            }
            fs_root();
        }
        g_nsnap++;
    }
    fs_root();
}

static void Preencher_SnapList(void) {
    if (!SnapList) return;
    GUI_ListView_Clear(SnapList);

    for (int i = 0; i < g_nsnap; i++) {
        char rot[NAME_CAP + 8];
        s_copy(rot, sizeof(rot), g_snaps[i].nquar > 0 ? "[R] " : "[S] ");
        s_cat(rot, sizeof(rot), g_snaps[i].nome);
        GUI_ListView_AddItem(SnapList, rot, g_snaps[i].bytes, 0x10);
    }
    GUI_ListView_SetIndex(SnapList, -1);
}

static void Mostrar_Detalhe(int i) {
    if (!DetailMemo) return;
    GUI_Memo_Clear(DetailMemo);

    if (i < 0 || i >= g_nsnap) {
        GUI_Memo_AddStr(DetailMemo, "Selecione um snapshot na lista.\n\n");
        GUI_Memo_AddStr(DetailMemo, "[S] = snapshot limpo\n");
        GUI_Memo_AddStr(DetailMemo, "[R] = tem quarentena (rollback)\n\n");
        GUI_Memo_AddStr(DetailMemo, "SNAPSHOT copia o banco e verifica.\n");
        GUI_Memo_AddStr(DetailMemo, "RESTAURAR arma; CONFIRMAR executa.\n");
        GUI_Memo_AddStr(DetailMemo, "ROLLBACK desfaz o ultimo restore.\n");
        return;
    }

    SnapInfo* si = &g_snaps[i];
    char m[MSG_LEN], sz[24];

    s_copy(m, sizeof(m), "Nome      : "); s_cat(m, sizeof(m), si->nome);
    s_cat(m, sizeof(m), "\n"); GUI_Memo_AddStr(DetailMemo, m);

    s_copy(m, sizeof(m), "Arquivos  : "); num_cat(m, sizeof(m), (uint32_t)si->nfiles);
    s_cat(m, sizeof(m), "\n"); GUI_Memo_AddStr(DetailMemo, m);

    s_copy(m, sizeof(m), "Tamanho   : "); format_bytes(sz, sizeof(sz), si->bytes);
    s_cat(m, sizeof(m), sz); s_cat(m, sizeof(m), "\n"); GUI_Memo_AddStr(DetailMemo, m);

    s_copy(m, sizeof(m), "Quarentena: ");
    if (si->nquar > 0) {
        num_cat(m, sizeof(m), (uint32_t)si->nquar);
        s_cat(m, sizeof(m), " arquivo(s) - ROLLBACK disponivel");
    } else {
        s_cat(m, sizeof(m), "nenhuma");
    }
    s_cat(m, sizeof(m), "\n"); GUI_Memo_AddStr(DetailMemo, m);

    GUI_Memo_AddStr(DetailMemo, "\n--- conteudo ---\n");

    if (sys_fat_chdir(si->nome) == 0) {
        char n2[64]; file_info_t f2;
        int j = 0;
        while (j < 2048 && sys_fat_readdir(j, n2, &f2) == 1) {
            j++;
            if (f2.attributes & 0x10) continue;
            s_copy(m, sizeof(m), n2);
            s_cat(m, sizeof(m), "  ");
            format_bytes(sz, sizeof(sz), f2.size);
            s_cat(m, sizeof(m), sz);
            s_cat(m, sizeof(m), "\n");
            GUI_Memo_AddStr(DetailMemo, m);
        }
        fs_root();
    }

    if (sys_fat_chdir(si->nome) == 0) {
        file_info_t fm;
        if (sys_fat_stat("MANIFEST.TXT", &fm) == 0 && fm.size > 0 && fm.size < 2048) {
            static char man[2048];
            int r = sys_fat_read("MANIFEST.TXT", man, fm.size);
            if (r > 0) {
                man[r] = '\0';
                GUI_Memo_AddStr(DetailMemo, "\n--- MANIFEST ---\n");
                GUI_Memo_AddStr(DetailMemo, man);
            }
        }
        fs_root();
    }
}

static void OnSnapClick(void* sender, int index) {
    (void)sender;
    if (index < 0 || index >= g_nsnap) return;
    GUI_Edit_SetText(EditSnap, g_snaps[index].nome);
    Mostrar_Detalhe(index);
    restore_armado = false;
    Set_Status(g_snaps[index].nome);
}

static void Atualizar_Lista(void) {
    Coletar_Snaps();
    Preencher_SnapList();
    Mostrar_Detalhe(-1);
}

/* ============================================================================
   [12] SNAPSHOT
============================================================================ */

static void Op_Snapshot(void) {
    fs_root();
    Zerar_Contadores();
    restore_armado = false;

    char banco[NAME_CAP];
    Banco_Atual(banco, sizeof(banco));
    if (!banco[0]) { log_line("Nome do banco vazio!"); Set_Status("informe o banco"); return; }

    int R0 = fs_contar_raiz();
    if (R0 == 0) {
        log_line("ALERTA: raiz sem entradas legiveis - abortando.");
        Set_Status("raiz ilegivel");
        return;
    }

    int n = descobrir_arquivos(banco);
    if (n == 0) {
        log_line("Nenhum .CAT/.TBL encontrado para este banco.");
        Set_Status("banco nao encontrado");
        return;
    }

    last_files = n;
    log_line("=== SNAPSHOT ===");
    log_num("Arquivos do banco: ", (uint32_t)n);

    int seq = max_seq("BAK") + 1;
    char snap[NAME_CAP];
    seq_name(snap, sizeof(snap), "BAK", seq);

    if (sys_fat_mkdir(snap) != 0) {
        log_line("Falha ao criar o diretorio do snapshot.");
        log_line("Use DIAG para investigar o mkdir.");
        Set_Status("mkdir falhou");
        fs_root();
        return;
    }
    fs_root();

    char m[MSG_LEN], lbl[64];
    s_copy(m, sizeof(m), "Criando "); s_cat(m, sizeof(m), snap);
    log_line(m);

    s_copy(lbl, sizeof(lbl), "Copiando para "); s_cat(lbl, sizeof(lbl), snap);
    Prog_Iniciar(lbl, n);

    int ok = 0;
    for (int i = 0; i < n; i++) {
        uint32_t b = 0;
        int rc = copy_root_to_dir(g_arq[i], snap, &b);
        s_copy(m, sizeof(m), "  copy "); s_cat(m, sizeof(m), g_arq[i]);
        s_cat(m, sizeof(m), rc ? " OK" : " FALHOU");
        log_line(m);
        if (rc) { ok++; last_bytes += b; }
        Prog_Avanca(rc != 0);
    }
    last_ok = ok;
    last_bad = n - ok;
    Prog_Fim();

    /* MANIFEST */
    static char man[2048];
    man[0] = '\0';
    s_cat(man, sizeof(man), "BANCO: "); s_cat(man, sizeof(man), banco);
    s_cat(man, sizeof(man), "\nSNAP: "); s_cat(man, sizeof(man), snap);
    s_cat(man, sizeof(man), "\nVERSAO: 3.1\n");
    for (int i = 0; i < n; i++) {
        file_info_t fi;
        fs_root();
        if (sys_fat_stat(g_arq[i], &fi) == 0) {
            s_cat(man, sizeof(man), g_arq[i]);
            s_cat(man, sizeof(man), "  ");
            num_cat(man, sizeof(man), fi.size);
            s_cat(man, sizeof(man), " B\n");
        }
    }
    if (sys_fat_chdir(snap) == 0) {
        sys_fat_write("MANIFEST.TXT", man, (uint32_t)strlen(man));
        fs_root();
    }

    log_line("--- VERIFY ---");
    s_copy(lbl, sizeof(lbl), "Verificando "); s_cat(lbl, sizeof(lbl), snap);
    Prog_Iniciar(lbl, n);

    int vok = 0;
    for (int i = 0; i < n; i++) {
        uint32_t sa = 0, sb = 0, off = 0;
        int ig = cmp_snap(snap, g_arq[i], &sa, &sb, &off);
        s_copy(m, sizeof(m), "  "); s_cat(m, sizeof(m), g_arq[i]);
        if (ig) s_cat(m, sizeof(m), " IDENTICO");
        else {
            s_cat(m, sizeof(m), " DIVERGE (raiz=");
            num_cat(m, sizeof(m), sa);
            s_cat(m, sizeof(m), " snap=");
            num_cat(m, sizeof(m), sb);
            if (off != 0xFFFFFFFFu) { s_cat(m, sizeof(m), " @"); num_cat(m, sizeof(m), off); }
            s_cat(m, sizeof(m), ")");
        }
        log_line(m);
        if (ig) vok++;
        Prog_Avanca(ig != 0);
    }
    Prog_Fim();

    log_num("Verificados: ", (uint32_t)vok);

    int R1 = fs_contar_raiz();
    if (R1 < R0) {
        log_line("!!! ALERTA FAT: a raiz PERDEU entradas durante o snapshot !!!");
    }

    if (vok == n && ok == n && R1 >= R0) {
        s_copy(m, sizeof(m), "SNAPSHOT "); s_cat(m, sizeof(m), snap);
        s_cat(m, sizeof(m), " COMPLETO E VERIFICADO.");
        log_line(m);
        GUI_Edit_SetText(EditSnap, snap);
        Set_Status("snapshot OK");
    } else {
        log_line("SNAPSHOT INCOMPLETO - NAO use para restore!");
        Set_Status("snapshot FALHOU");
    }

    Atualizar_Lista();
    Atualizar_Status();
    fs_root();
}

/* ============================================================================
   [13] VERIFY
============================================================================ */

static void Op_Verify(void) {
    fs_root();
    Zerar_Contadores();
    restore_armado = false;

    char snap[NAME_CAP];
    Snap_Atual(snap, sizeof(snap));
    if (!snap[0]) { log_line("Nenhum snapshot disponivel."); Set_Status("sem snapshot"); return; }

    char banco[NAME_CAP];
    Banco_Atual(banco, sizeof(banco));
    int n = descobrir_arquivos(banco);
    if (n == 0) { log_line("Banco nao encontrado na raiz."); Set_Status("banco ausente"); return; }

    char m[MSG_LEN], lbl[64];
    s_copy(m, sizeof(m), "=== VERIFY vs "); s_cat(m, sizeof(m), snap);
    s_cat(m, sizeof(m), " ===");
    log_line(m);

    last_files = n;
    s_copy(lbl, sizeof(lbl), "Verificando "); s_cat(lbl, sizeof(lbl), snap);
    Prog_Iniciar(lbl, n);

    int vok = 0;
    for (int i = 0; i < n; i++) {
        uint32_t sa = 0, sb = 0, off = 0;
        int ig = cmp_snap(snap, g_arq[i], &sa, &sb, &off);
        last_bytes += sa;

        s_copy(m, sizeof(m), "  "); s_cat(m, sizeof(m), g_arq[i]);
        if (ig) s_cat(m, sizeof(m), " IDENTICO");
        else {
            s_cat(m, sizeof(m), " DIVERGE (raiz=");
            num_cat(m, sizeof(m), sa);
            s_cat(m, sizeof(m), " snap=");
            num_cat(m, sizeof(m), sb);
            if (off != 0xFFFFFFFFu) { s_cat(m, sizeof(m), " @"); num_cat(m, sizeof(m), off); }
            s_cat(m, sizeof(m), ")");
        }
        log_line(m);
        if (ig) vok++;
        Prog_Avanca(ig != 0);
    }
    Prog_Fim();

    last_ok = vok;
    last_bad = n - vok;
    log_num("Identicos: ", (uint32_t)vok);
    Set_Status((vok == n) ? "verify OK" : "verify DIVERGE");
    Atualizar_Status();
    fs_root();
}

/* ============================================================================
   [14] RESTORE — quarentena como ARQUIVOS Q_ dentro do snapshot
   
   NENHUM mkdir aqui. So sys_fat_write("BAKnnnn/Q_nome"), que e o caminho
   comprovado (o mesmo usado para copiar os arquivos do banco no snapshot).
============================================================================ */

static void Armar_Restore(void) {
    char snap[NAME_CAP];
    Snap_Atual(snap, sizeof(snap));
    if (!snap[0]) { log_line("Nenhum snapshot disponivel."); Set_Status("sem snapshot"); return; }

    if (sys_fat_chdir(snap) != 0) {
        log_line("Snapshot nao encontrado.");
        Set_Status("snapshot ausente");
        fs_root();
        return;
    }
    fs_root();

    s_copy(restore_alvo, sizeof(restore_alvo), snap);
    restore_armado = true;

    char m[MSG_LEN];
    log_line("=== RESTORE ARMADO ===");
    s_copy(m, sizeof(m), "Alvo: "); s_cat(m, sizeof(m), snap);
    log_line(m);
    log_line("Isto SOBRESCREVE os arquivos do banco na raiz.");
    s_copy(m, sizeof(m), "Estado atual vai para ");
    s_cat(m, sizeof(m), snap); s_cat(m, sizeof(m), "/Q_*");
    log_line(m);
    log_line(">>> CONFIRMAR executa, ESC cancela. <<<");
    Set_Status("CONFIRMAR p/ restaurar");
}

static void Cancelar_Restore(void) {
    if (!restore_armado) return;
    restore_armado = false;
    restore_alvo[0] = '\0';
    log_line("Restore cancelado.");
    Set_Status("restore cancelado");
}

static void Executar_Restore(void) {
    if (!restore_armado || !restore_alvo[0]) {
        log_line("Nada armado. Clique RESTAURAR primeiro.");
        Set_Status("nada armado");
        return;
    }

    char snap[NAME_CAP];
    s_copy(snap, sizeof(snap), restore_alvo);
    restore_armado = false;
    restore_alvo[0] = '\0';

    fs_root();
    Zerar_Contadores();

    char banco[NAME_CAP];
    Banco_Atual(banco, sizeof(banco));

    char m[MSG_LEN], lbl[64];
    log_line("=== RESTORE ===");

    /* --- 1) QUARENTENA: arquivos Q_ dentro do snap, SEM mkdir --- */
        /* --- 1) QUARENTENA: Q0..Qn + QMAP.TXT, SEM mkdir e SEM nome longo --- */
    int n = descobrir_arquivos(banco);
    if (n > 0) {
        s_copy(m, sizeof(m), "QUARENTENA: "); s_cat(m, sizeof(m), snap);
        s_cat(m, sizeof(m), "/Q0..Q"); num_cat(m, sizeof(m), (uint32_t)(n - 1));
        log_line(m);

        s_copy(lbl, sizeof(lbl), "Quarentena em "); s_cat(lbl, sizeof(lbl), snap);
        Prog_Iniciar(lbl, n);

        int qok = 0;
        for (int i = 0; i < n; i++) {
            char qn[8];
            quar_idx_name(qn, sizeof(qn), i);
            uint32_t b = 0;
            int rc = copy_named(NULL, g_arq[i], snap, qn, &b);
            s_copy(m, sizeof(m), "  "); s_cat(m, sizeof(m), qn);
            s_cat(m, sizeof(m), " <- "); s_cat(m, sizeof(m), g_arq[i]);
            s_cat(m, sizeof(m), rc ? " OK" : " FALHOU");
            log_line(m);
            if (rc) qok++;
            Prog_Avanca(rc != 0);
        }
        Prog_Fim();

        if (qok != n) {
            log_line("AVISO: quarentena incompleta - restore ABORTADO.");
            Set_Status("quarentena incompleta");
            Atualizar_Lista();
            fs_root();
            return;
        }

        /* mapa indice -> nome original */
        static char qmap[1024];
        qmap[0] = '\0';
        for (int i = 0; i < n; i++) {
            char qn[8];
            quar_idx_name(qn, sizeof(qn), i);
            s_cat(qmap, sizeof(qmap), qn);
            s_cat(qmap, sizeof(qmap), "=");
            s_cat(qmap, sizeof(qmap), g_arq[i]);
            s_cat(qmap, sizeof(qmap), "\n");
        }
        if (sys_fat_chdir(snap) == 0) {
            int rc = sys_fat_write(QMAP_FILE, qmap, (uint32_t)strlen(qmap));
            fs_root();
            if (rc != 0) {
                log_line("AVISO: falha ao gravar QMAP.TXT - restore ABORTADO.");
                log_line("Sem o mapa o rollback nao sabe os nomes originais.");
                Set_Status("qmap falhou");
                Atualizar_Lista();
                fs_root();
                return;
            }
        }
        log_line("Quarentena completa, verificada e mapeada.");
    }

    /* --- 2) nomes do banco dentro do snap (ignora MANIFEST e Q_) --- */
    if (sys_fat_chdir(snap) != 0) {
        log_line("Snapshot nao encontrado.");
        Set_Status("snapshot ausente");
        fs_root();
        return;
    }

    char nomes[MAX_ARQ][NAME_CAP];
    int qtd = 0;
    char nome[64]; file_info_t fi;
    int idx = 0;
    while (idx < 2048 && sys_fat_readdir(idx, nome, &fi) == 1) {
        idx++;
        if (fi.attributes & 0x10) continue;
        if (strcmp(nome, "MANIFEST.TXT") == 0) continue;
        if (strcmp(nome, QMAP_FILE) == 0) continue;
        if (eh_quar(nome)) continue;
        if (qtd < MAX_ARQ) { s_copy(nomes[qtd], NAME_CAP, nome); qtd++; }
    }
    fs_root();

    if (qtd == 0) {
        log_line("Snapshot vazio - nada a restaurar.");
        Set_Status("snapshot vazio");
        return;
    }

    last_files = qtd;

    /* --- 3) restore com atalho JA IDENTICO --- */
    s_copy(lbl, sizeof(lbl), "Restaurando "); s_cat(lbl, sizeof(lbl), snap);
    Prog_Iniciar(lbl, qtd);

    int rok = 0;
    for (int i = 0; i < qtd; i++) {
        uint32_t sa = 0, sb = 0, off = 0;
        if (cmp_snap(snap, nomes[i], &sa, &sb, &off)) {
            s_copy(m, sizeof(m), "  restore "); s_cat(m, sizeof(m), nomes[i]);
            s_cat(m, sizeof(m), " JA IDENTICO (nada a gravar)");
            log_line(m);
            rok++;
            last_bytes += sa;
            Prog_Avanca(true);
            continue;
        }
        uint32_t b = 0;
        int rc = copy_snap_to_root(snap, nomes[i], &b);
        s_copy(m, sizeof(m), "  restore "); s_cat(m, sizeof(m), nomes[i]);
        s_cat(m, sizeof(m), rc ? " OK" : " FALHOU");
        log_line(m);
        if (rc) { rok++; last_bytes += b; }
        Prog_Avanca(rc != 0);
    }
    Prog_Fim();

    /* --- 4) verify pos-restore --- */
    log_line("--- VERIFY POS-RESTORE ---");
    s_copy(lbl, sizeof(lbl), "Verificando pos-restore");
    Prog_Iniciar(lbl, qtd);

    int vok = 0;
    for (int i = 0; i < qtd; i++) {
        uint32_t sa = 0, sb = 0, off = 0;
        int ig = cmp_snap(snap, nomes[i], &sa, &sb, &off);
        s_copy(m, sizeof(m), "  "); s_cat(m, sizeof(m), nomes[i]);
        s_cat(m, sizeof(m), ig ? " IDENTICO" : " DIVERGE!");
        log_line(m);
        if (ig) vok++;
        Prog_Avanca(ig != 0);
    }
    Prog_Fim();

    last_ok = vok;
    last_bad = qtd - vok;

    if (vok == qtd && rok == qtd) {
        log_line("RESTORE CONCLUIDO E VERIFICADO.");
        s_copy(m, sizeof(m), "ROLLBACK disponivel (Q_* em ");
        s_cat(m, sizeof(m), snap); s_cat(m, sizeof(m), ").");
        log_line(m);
        Set_Status("restore OK");
    } else {
        log_line("!!! RESTORE DIVERGENTE !!!");
        log_line("Use ROLLBACK para voltar ao estado anterior.");
        Set_Status("restore DIVERGE - rollback?");
    }

    Atualizar_Lista();
    Atualizar_Status();
    fs_root();
}

/* ============================================================================
   [15] ROLLBACK — le os Q_ do snapshot selecionado
   
   Nao depende de variavel global: funciona mesmo depois de fechar e abrir
   o app, porque a quarentena esta no disco junto do snapshot.
============================================================================ */

static void Op_Rollback(void) {
    fs_root();

    char snap[NAME_CAP];
    Snap_Atual(snap, sizeof(snap));
    if (!snap[0]) { log_line("Selecione um snapshot."); Set_Status("sem snapshot"); return; }

    if (sys_fat_chdir(snap) != 0) {
        log_line("Snapshot nao encontrado.");
        Set_Status("snapshot ausente");
        fs_root();
        return;
    }

    /* le o QMAP.TXT: linhas "Q0=CADASTRO.CAT" */
    file_info_t fm;
    if (sys_fat_stat(QMAP_FILE, &fm) != 0 || fm.size == 0 || fm.size >= 1024) {
        fs_root();
        log_line("Este snapshot nao tem QMAP.TXT.");
        log_line("ROLLBACK so existe depois de um RESTORE desta versao.");
        Set_Status("sem mapa de quarentena");
        return;
    }

    static char mapbuf[1024];
    int r = sys_fat_read(QMAP_FILE, mapbuf, fm.size);
    fs_root();
    if (r <= 0) { log_line("Falha ao ler QMAP.TXT."); return; }
    mapbuf[r] = '\0';

    char qnomes[MAX_ARQ][8];
    char origens[MAX_ARQ][NAME_CAP];
    int qtd = 0;

    char* p = mapbuf;
    while (p && *p && qtd < MAX_ARQ) {
        char* nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        char* eq = strchr(p, '=');
        if (eq) {
            *eq = '\0';
            const char* qn = p;
            const char* on = eq + 1;
            if (qn[0] && on[0]) {
                s_copy(qnomes[qtd], sizeof(qnomes[0]), qn);
                s_copy(origens[qtd], NAME_CAP, on);
                qtd++;
            }
        }
        p = nl ? nl + 1 : NULL;
    }

    if (qtd == 0) { log_line("QMAP.TXT vazio ou invalido."); Set_Status("mapa invalido"); return; }

    char m[MSG_LEN], lbl[64];
    log_line("=== ROLLBACK ===");
    s_copy(m, sizeof(m), "Desfazendo restore de "); s_cat(m, sizeof(m), snap);
    log_line(m);

    Zerar_Contadores();
    last_files = qtd;

    s_copy(lbl, sizeof(lbl), "Rollback "); s_cat(lbl, sizeof(lbl), snap);
    Prog_Iniciar(lbl, qtd);

    int rok = 0;
    for (int i = 0; i < qtd; i++) {
        uint32_t b = 0;
        int rc = copy_named(snap, qnomes[i], NULL, origens[i], &b);
        s_copy(m, sizeof(m), "  "); s_cat(m, sizeof(m), origens[i]);
        s_cat(m, sizeof(m), " <- "); s_cat(m, sizeof(m), qnomes[i]);
        s_cat(m, sizeof(m), rc ? " OK" : " FALHOU");
        log_line(m);
        if (rc) { rok++; last_bytes += b; }
        Prog_Avanca(rc != 0);
    }
    Prog_Fim();

    /* verify: o arquivo da raiz voltou a ser igual ao Qn? */
    log_line("--- VERIFY POS-ROLLBACK ---");
    Prog_Iniciar("Verificando rollback", qtd);
    int vok = 0;
    for (int i = 0; i < qtd; i++) {
        uint32_t sa = 0, sb = 0, off = 0;
        int ig = cmp_file(NULL, origens[i], snap, qnomes[i], &sa, &sb, &off);
        s_copy(m, sizeof(m), "  "); s_cat(m, sizeof(m), origens[i]);
        s_cat(m, sizeof(m), ig ? " IDENTICO" : " DIVERGE!");
        log_line(m);
        if (ig) vok++;
        Prog_Avanca(ig != 0);
    }
    Prog_Fim();

    last_ok = vok;
    last_bad = qtd - vok;

    log_num("Revertidos: ", (uint32_t)rok);
    Set_Status((rok == qtd && vok == qtd) ? "rollback OK" : "rollback DIVERGE");
    Atualizar_Status();
    fs_root();
}

/* ============================================================================
   [16] DIAGNOSTICO
============================================================================ */

static void Op_Diag(void) {
    char m[MSG_LEN];
    log_line("=== DIAGNOSTICO ===");

    int total = fs_contar_raiz();
    log_num("entradas na raiz: ", (uint32_t)total);

    fs_root();
    char nome[64]; file_info_t fi;
    int idx = 0, ndir = 0;
    while (idx < 2048 && sys_fat_readdir(idx, nome, &fi) == 1) {
        idx++;
        if (!(fi.attributes & 0x10)) continue;
        if (strcmp(nome, ".") == 0 || strcmp(nome, "..") == 0) continue;
        s_copy(m, sizeof(m), "  [DIR] "); s_cat(m, sizeof(m), nome);
        log_line(m);
        ndir++;
    }
    fs_root();
    log_num("diretorios reais: ", (uint32_t)ndir);
    Flush_Grafico_Janela();

    /* A: mkdir nome curto */
    fs_root();
    int rcA = sys_fat_mkdir("T1");
    log_num("mkdir T1 rc= ", (uint32_t)(rcA == 0 ? 0 : 1));
    if (rcA == 0) { sys_fat_rm("T1"); log_line("  T1 removido"); }
    fs_root();
    Flush_Grafico_Janela();

    /* B: mkdir nome medio */
    int rcB = sys_fat_mkdir("TSTB001");
    log_num("mkdir TSTB001 rc= ", (uint32_t)(rcB == 0 ? 0 : 1));
    if (rcB == 0) { sys_fat_rm("TSTB001"); log_line("  TSTB001 removido"); }
    fs_root();
    Flush_Grafico_Janela();

    /* C: write simples na raiz (sem mkdir) */
    static const char probe[] = "probe";
    int rcC = sys_fat_write("DIAGPROBE.TXT", (void*)probe, 5);
    log_num("write DIAGPROBE.TXT rc= ", (uint32_t)(rcC == 0 ? 0 : 1));
    if (rcC == 0) { sys_fat_rm("DIAGPROBE.TXT"); log_line("  probe removido"); }
    fs_root();
    Flush_Grafico_Janela();

    /* D: write dentro do snapshot (caminho composto) */
    char snap[NAME_CAP];
    Snap_Atual(snap, sizeof(snap));
    int rcD = -1;
    if (snap[0]) {
        char dest[PATH_CAP];
        s_copy(dest, sizeof(dest), snap);
        s_cat(dest, sizeof(dest), "/DIAGPROBE.TXT");
        rcD = sys_fat_write(dest, (void*)probe, 5);
        log_num("write SNAP/DIAGPROBE.TXT rc= ", (uint32_t)(rcD == 0 ? 0 : 1));
        if (rcD == 0) {
            if (sys_fat_chdir(snap) == 0) { sys_fat_rm("DIAGPROBE.TXT"); log_line("  probe removido"); }
        }
    } else {
        log_line("teste D pulado: sem snapshot");
    }
    fs_root();
    Flush_Grafico_Janela();

    /* E: mkdir dentro do snapshot */
    int rcE = -1;
    if (snap[0] && sys_fat_chdir(snap) == 0) {
        rcE = sys_fat_mkdir("SUBTEST");
        log_num("mkdir SUBTEST (no snap) rc= ", (uint32_t)(rcE == 0 ? 0 : 1));
        if (rcE == 0) { sys_fat_rm("SUBTEST"); log_line("  SUBTEST removido"); }
    }
    fs_root();

    log_line("--- interpretacao ---");
    if (rcA != 0 && rcB != 0) {
        log_line("mkdir na raiz falha sempre: limite de entradas/clusters.");
    } else if (rcA == 0 && rcB != 0) {
        log_line("nome curto passa, longo falha: limite de nome.");
    } else if (rcA == 0 && rcB == 0) {
        log_line("mkdir funciona agora: falha era estado/momento.");
    }
    if (rcD == 0) {
        log_line("write em subpasta OK: a quarentena Q_* desta versao funciona.");
    } else if (rcD != -1) {
        log_line("write em subpasta FALHA: investigar sys_fat_write com path.");
    }
    log_line("=== FIM DIAG ===");
    Set_Status("diag concluido");
    Flush_Grafico_Janela();
}

/* ============================================================================
   [17] OUTRAS ACOES
============================================================================ */

static void Op_Detectar(void) {
    Detectar_Bancos();
    log_line("=== BANCOS DETECTADOS (.CAT na raiz) ===");

    if (g_nbancos == 0) {
        log_line("(nenhum banco encontrado)");
        Set_Status("nenhum banco");
        return;
    }

    for (int i = 0; i < g_nbancos; i++) {
        char m[MSG_LEN];
        s_copy(m, sizeof(m), "  "); s_cat(m, sizeof(m), g_bancos[i]);
        int n = descobrir_arquivos(g_bancos[i]);
        s_cat(m, sizeof(m), "  (");
        num_cat(m, sizeof(m), (uint32_t)n);
        s_cat(m, sizeof(m), " arquivo(s))");
        log_line(m);
    }

    if (CbBanco) {
        for (int i = 0; i < g_nbancos && i < 8; i++)
            GUI_ComboBoxEx_AddItem(CbBanco, g_bancos[i]);
        GUI_ComboBoxEx_SetIndex(CbBanco, 0);
        GUI_Edit_SetText(EditBanco, g_bancos[0]);
    }
    Set_Status("bancos detectados");
}

static void Op_Listar(void) {
    Atualizar_Lista();
    log_line("=== SNAPSHOTS ===");
    if (g_nsnap == 0) {
        log_line("(nenhum ainda)");
        Set_Status("sem snapshots");
        return;
    }
    for (int i = 0; i < g_nsnap; i++) {
        char m[MSG_LEN], sz[24];
        s_copy(m, sizeof(m), g_snaps[i].nquar > 0 ? "  [R] " : "  [S] ");
        s_cat(m, sizeof(m), g_snaps[i].nome);
        s_cat(m, sizeof(m), "  ");
        num_cat(m, sizeof(m), (uint32_t)g_snaps[i].nfiles);
        s_cat(m, sizeof(m), " arq  ");
        format_bytes(sz, sizeof(sz), g_snaps[i].bytes);
        s_cat(m, sizeof(m), sz);
        if (g_snaps[i].nquar > 0) {
            s_cat(m, sizeof(m), "  +Q");
            num_cat(m, sizeof(m), (uint32_t)g_snaps[i].nquar);
        }
        log_line(m);
    }
    char st[64];
    s_copy(st, sizeof(st), "snapshots: ");
    num_cat(st, sizeof(st), (uint32_t)g_nsnap);
    Set_Status(st);
}

static void Op_Limpar_Log(void) {
    if (LogMemo) GUI_Memo_Clear(LogMemo);
    log_line("Log limpo.");
    Set_Status("pronto");
}

static void Op_Salvar_Log(void) {
    const char* txt = GUI_Memo_GetText(LogMemo);
    if (!txt || !txt[0]) { log_line("Log vazio."); return; }
    fs_root();
    int rc = sys_fat_write("BACKUP_LOG.TXT", (void*)txt, (uint32_t)strlen(txt));
    log_num("salvar BACKUP_LOG.TXT rc=", (uint32_t)(rc == 0 ? 0 : 1));
    Set_Status(rc == 0 ? "log salvo" : "falha ao salvar log");
    fs_root();
}

/* ============================================================================
   [18] CALLBACKS
============================================================================ */

static void OnDetectar(void* s)  { (void)s; Op_Detectar();      Flush_Grafico_Janela(); }
static void OnListar(void* s)    { (void)s; Op_Listar();        Flush_Grafico_Janela(); }
static void OnSnapshot(void* s)  { (void)s; Op_Snapshot();      Flush_Grafico_Janela(); }
static void OnVerify(void* s)    { (void)s; Op_Verify();        Flush_Grafico_Janela(); }
static void OnRestaurar(void* s) { (void)s; Armar_Restore();    Flush_Grafico_Janela(); }
static void OnConfirmar(void* s) { (void)s; Executar_Restore(); Flush_Grafico_Janela(); }
static void OnRollback(void* s)  { (void)s; Op_Rollback();      Flush_Grafico_Janela(); }
static void OnLimpar(void* s)    { (void)s; Op_Limpar_Log();    Flush_Grafico_Janela(); }
static void OnSalvarLog(void* s) { (void)s; Op_Salvar_Log();    Flush_Grafico_Janela(); }
static void OnDiagBtn(void* s)   { (void)s; Op_Diag();          Flush_Grafico_Janela(); }

static void OnComboBanco(void* sender) {
    (void)sender;
    if (!CbBanco) return;
    const char* t = GUI_ComboBoxEx_GetText(CbBanco);
    if (t && t[0]) {
        GUI_Edit_SetText(EditBanco, t);
        restore_armado = false;
        Set_Status(t);
    }
}

/* ============================================================================
   [19] TECLADO
============================================================================ */

static bool Handle_App_Key(char key) {
    if (key == 0) return false;
    unsigned char k = (unsigned char)key;

    if (k == K_ESC) {
        if (restore_armado) { Cancelar_Restore(); return true; }
        return false;
    }
    if (k == K_F5) { Op_Listar(); return true; }

    if (k == 13 || k == 10) {
        if (MyApp.ActiveFocus == EditBanco) { Op_Detectar(); return true; }
        if (MyApp.ActiveFocus == EditSnap)  { Op_Verify();   return true; }
    }
    return false;
}

/* ============================================================================
   [20] FEEDBACK DOS BOTOES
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
   [21] LAYOUT
============================================================================ */

static void Criar_Layout(void) {
    /* Linha 1 */
    GUI_CreateLabel(&MyApp, 10, FY_CFG_LBL, "Banco:");
    CbBanco = GUI_CreateComboBoxEx(&MyApp, 58, FY_CFG, 110, 22, OnComboBanco);
    GUI_ComboBoxEx_AddItem(CbBanco, "CADASTRO");
    GUI_ComboBoxEx_SetIndex(CbBanco, 0);

    EditBanco = GUI_CreateEdit(&MyApp, 176, FY_CFG, 120, 25, "CADASTRO", NULL);
    BtnDetectar = GUI_CreateButton(&MyApp, 304, FY_CFG, 100, 25, "DETECTAR", OnDetectar);

    GUI_CreateLabel(&MyApp, 418, FY_CFG_LBL, "Snap:");
    EditSnap = GUI_CreateEdit(&MyApp, 462, FY_CFG, 110, 25, "", NULL);
    BtnListar = GUI_CreateButton(&MyApp, 580, FY_CFG, 90, 25, "LISTAR", OnListar);
    BtnSalvarLog = GUI_CreateButton(&MyApp, 678, FY_CFG, 92, 25, "SALVAR LOG", OnSalvarLog);

    /* Linha 2 */
    BtnSnapshot  = GUI_CreateButton(&MyApp, 10,  FY_ACT, 110, 26, "SNAPSHOT",   OnSnapshot);
    BtnVerify    = GUI_CreateButton(&MyApp, 128, FY_ACT, 90,  26, "VERIFY",     OnVerify);
    BtnRestaurar = GUI_CreateButton(&MyApp, 226, FY_ACT, 110, 26, "RESTAURAR",  OnRestaurar);
    BtnConfirmar = GUI_CreateButton(&MyApp, 344, FY_ACT, 110, 26, "CONFIRMAR",  OnConfirmar);
    BtnRollback  = GUI_CreateButton(&MyApp, 462, FY_ACT, 100, 26, "ROLLBACK",   OnRollback);
    BtnLimpar    = GUI_CreateButton(&MyApp, 570, FY_ACT, 100, 26, "LIMPAR LOG", OnLimpar);
    BtnDiag      = GUI_CreateButton(&MyApp, 678, FY_ACT, 92,  26, "DIAG",       OnDiagBtn);

    /* Listas */
    GUI_CreateLabel(&MyApp, 10, FY_LIST_LBL, "Snapshots ([R] = tem quarentena):");
    SnapList = GUI_CreateListViewEx(&MyApp, 10, FY_LIST, 300, 150, OnSnapClick);

    GUI_CreateLabel(&MyApp, 324, FY_DET_LBL, "Detalhes do snapshot:");
    DetailMemo = GUI_CreateMemo(&MyApp, 324, FY_DET, 446, 150);
    if (DetailMemo && DetailMemo->KernelHandle)
        gui_set_prop((void*)DetailMemo->KernelHandle, PROP_COLOR, COR_BRANCO);

    /* Progresso */
    GUI_CreateLabel(&MyApp, 10, FY_BAR_LBL, "Progresso:");
    LblContador = GUI_CreateLabel(&MyApp, 120, FY_BAR_LBL, "arquivos 0  |  0 B  |  ok 0  falhas 0");

    /* Log */
    GUI_CreateLabel(&MyApp, 10, FY_LOG_LBL, "Log (arraste para selecionar, Ctrl+C copia):");
    LogMemo = GUI_CreateMemo(&MyApp, 10, FY_LOG, 760, 190);
    if (LogMemo && LogMemo->KernelHandle)
        gui_set_prop((void*)LogMemo->KernelHandle, PROP_COLOR, COR_BRANCO);

    LblStatus = GUI_CreateLabel(&MyApp, 10, FY_STAT, "Pronto.");

    Reg(BtnDetectar); Reg(BtnListar); Reg(BtnSalvarLog);
    Reg(BtnSnapshot); Reg(BtnVerify); Reg(BtnRestaurar);
    Reg(BtnConfirmar); Reg(BtnRollback); Reg(BtnLimpar); Reg(BtnDiag);
}

/* ============================================================================
   [22] MAIN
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

    log_line("LBF Banco Backup v3.1 pronto.");
    log_line("Quarentena agora sao ARQUIVOS Q_ dentro do snapshot (sem mkdir).");
    log_line("RESTAURAR arma; CONFIRMAR executa; ESC cancela.");
    log_line("ROLLBACK le os Q_ do snapshot selecionado (sobrevive a restart).");
    log_line("");

    Op_Detectar();
    Atualizar_Lista();
    Zerar_Contadores();
    Set_Status("pronto");

    if (EditBanco && EditBanco->KernelHandle) {
        MyApp.ActiveFocus = EditBanco;
        g_focused_control = (void*)EditBanco->KernelHandle;
        gui_set_prop((void*)EditBanco->KernelHandle, PROP_SET_FOCUS, 1);
    }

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

        if (focado) {
            char key = Obter_Tecla_Entrada();
            if (key != 0) {
                if (!Handle_App_Key(key)) GUI_ProcessKeyboard(&MyApp, key);
                redraw = true;
            }
        }

        /* MOUSE — tres caminhos, padrao validado */
        if (click_cooldown > 0) click_cooldown--;

        if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
            IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
            click_quiet = 0;

            if (focado) {
                int rx = IPC_WINDOW_LIST[my_app_slot].local_click_x;
                int ry = IPC_WINDOW_LIST[my_app_slot].local_click_y;
                ultimo_x = rx; ultimo_y = ry;

                bool combo_aberto = (CbBanco && CbBanco->DroppedDown);

                if (combo_aberto) {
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

    sys_exit();
    return 0;
}
