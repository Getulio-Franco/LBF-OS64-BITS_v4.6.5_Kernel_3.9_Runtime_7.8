/* ============================================================================
   LBF BANCO FIX v1.1 - Recuperacao e manutencao de baixo nivel
   
   O QUINTO APP do Runtime_Banco. Complementa os quatro funcionais:
     agenda.elf        -> uso normal (cria banco/tabela, insere registros)
     studio_create.elf -> design de esquema (DDL)
     studio_alter.elf  -> manutencao de esquema sem perder dados
     backup.elf        -> snapshot / verify / restore / rollback
     recover.elf       -> ESTE: quando o arquivo esta corrompido e as
                          syscalls nao conseguem nem ler
   
   DIFERENCA DE CAMADA: os outros falam com o banco via sys_banco_*.
   Este le os BYTES do disco e interpreta o formato diretamente.
   
   NOVIDADE DA v1.1: JANELA DESLIZANTE + GRAVAR DIRETO
   
   Antes, arquivo maior que HV_MAX (32 KB) zerava g_size e o app ficava
   inutil. Agora o buffer e uma JANELA que desliza pelo arquivo via
   sys_fat_read_at, entao da para navegar e diagnosticar qualquer tamanho.
   
   Dois caminhos de edicao, conforme o modo:
   
   NORMAL (arquivo <= 32 KB, cabe inteiro no buffer)
     ALTERAR BYTE / FIX MAGIC / FIX HEADER / UNDELETE mexem no BUFFER.
     Nada vai ao disco ate SALVAR ARQ, que exige BACKUP .BAK antes.
     Da para conferir tudo (DECODE, INTEGRIDADE) antes de gravar.
   
   PARCIAL (arquivo > 32 KB)
     A janela cobre so um trecho. SALVAR ARQ fica bloqueado porque
     gravaria apenas a janela e truncaria o resto.
     GRAVAR DIRETO escreve UM byte no disco via sys_fat_write_at, em
     qualquer offset, sem reescrever o arquivo. Veio do HEXVIEW, que
     fazia exatamente isso. Exige .BAK e confirmacao em dois cliques.
   
   GRAVAR DIRETO tambem funciona em modo normal, para quem quer gravar
   na hora sem passar pelo buffer.
   
   CAPACIDADES
   - Hex paginado com janela deslizante (arquivo de qualquer tamanho)
   - Busca por texto ou padrao hex (h:4C4246), circular pelo arquivo
   - DIAGNOSTICO byte a byte do magic + header vs evidencia dos descritores
   - FIX MAGIC / FIX HEADER (reconstroi pelos descritores reais)
   - DECODE: registros vivos E deletados, campo por campo
   - INTEGRIDADE: flag invalida, PK duplicada, PK zero em AI, texto sem
     NUL, registro truncado
   - UNDELETE: reativa registro removido (flag 0 -> 1)
   - CRUZADO: disco vs sys_banco_list_fields (prova a ABI)
   - GERAR TESTE: valores pelo esquema, para copiar no agenda/banco_studio
   - BACKUP .BAK / RESTAURAR .BAK por arquivo
   
   FORMATO DO .TBL
     off 0  : magic "LBFTBL1" + NUL          (8 bytes)
     off 8  : tbl_id      u32
     off 12 : num_campos  u32
     off 16 : num_regs    u32
     off 20 : next_pk     u32
     off 24 : rec_size    u32
     off 28 : reservado                      (4 bytes)
     off 32 : descritores[num_campos], 32 bytes cada:
                0..15  nome (NUL-padded)
                16     tipo (1=I1 2=I2 3=I4 4=texto)
                17     tamanho em bytes
                18     flags (bit0=PK bit1=AI bit2=NU)
                19..31 reservado
     off 32+32*ncam : registros[rec_size], cada um:
                0      flag (1=vivo 0=deletado)
                1      reservado
                2..    campos em sequencia
   
   FORMATO DO .CAT
     off 0 : magic "LBFCAT1" + NUL
     off 8 : num_entradas u32
============================================================================ */

#include "Runtime_sdk/sdk/libgui.h"
#include "../system/graphics.h"
#include "../gui/wm.h"
#include "../system/string.h"
#include "../system/liblib.h"
#include "../system/sysutils.h"
#include "../system/utf_8.h"
#include "Runtime_sdk/components/TOS_IPC.h"
#include "Runtime_Banco/lib_banco/libbanco.h"

void gui_draw_form(TForm* form);
void gui_render_form(TForm* form);
extern void events_process_mouse(int x, int y, int pressed, int button);
extern void* g_focused_control;

/* ============================================================================
   [1] CONFIGURACAO
============================================================================ */

#define APP_TITLE   "LBF Banco Fix v1.1"

#define WIN_W       900
#define WIN_H       640

#define HV_MAX      32768u      /* tamanho da JANELA de leitura */
#define PAGE_BYTES  256u        /* bytes por pagina do hex */
#define MAX_DESC    64
#define MSG_LEN     224

#define BTN_W(c)    ((int)(sizeof(c) - 1) * 10 + 15)

#define K_ESC       27
#define K_F5        133
#define K_LEFT      19
#define K_RIGHT     20
#define K_PGUP      23
#define K_PGDN      24

#define CLICK_COOLDOWN 8
#define CLICK_QUIET    3

/* Layout */
#define FY_FILE_LBL  40
#define FY_FILE      58
#define FY_ACT1      90
#define FY_ACT2      122
#define FY_EDIT_LBL  156
#define FY_EDIT      174
#define FY_INFO      208
#define FY_VIEW      228
#define FY_STAT      608

#define COR_JANELA  0xC0C0C0
#define COR_BRANCO  0xFFFFFF

#define MODE_HEX     0
#define MODE_DECODE  1
#define MODE_DIAG    2
#define MODE_INTEG   3
#define MODE_CRUZ    4

int my_app_slot = -1;
TGUIEnvironment MyApp;

/* --- Componentes --- */
static TGUIControl* EditArq     = NULL;
static TGUIControl* BtnAbrir    = NULL;
static TGUIControl* BtnReler    = NULL;
static TGUIControl* BtnSalvar   = NULL;
static TGUIControl* BtnBackup   = NULL;
static TGUIControl* BtnRestaurar= NULL;

static TGUIControl* BtnHex      = NULL;
static TGUIControl* BtnDecode   = NULL;
static TGUIControl* BtnDiag     = NULL;
static TGUIControl* BtnInteg    = NULL;
static TGUIControl* BtnCruzado  = NULL;
static TGUIControl* BtnFixMag   = NULL;
static TGUIControl* BtnFixHdr   = NULL;
static TGUIControl* BtnLimpar   = NULL;

static TGUIControl* EditOff     = NULL;
static TGUIControl* EditByte    = NULL;
static TGUIControl* BtnAlterar  = NULL;
static TGUIControl* BtnDireto   = NULL;
static TGUIControl* BtnIr       = NULL;
static TGUIControl* BtnVolta    = NULL;
static TGUIControl* BtnAvanca   = NULL;
static TGUIControl* EditBusca   = NULL;
static TGUIControl* BtnBusca    = NULL;

static TGUIControl* EditReg     = NULL;
static TGUIControl* BtnUndelete = NULL;
static TGUIControl* BtnGerar    = NULL;

static TGUIControl* ComboBanco  = NULL;
static TGUIControl* EditTabela  = NULL;

static TGUIControl* LblInfo     = NULL;
static TGUIControl* ViewMemo    = NULL;
static TGUIControl* LblStatus   = NULL;

/* ============================================================================
   [2] ESTADO
============================================================================ */

static uint8_t  g_buf[HV_MAX];      /* JANELA: cobre [win_off, win_off+size) */
static uint32_t g_size      = 0;    /* bytes validos dentro da janela */
static uint32_t g_file_size = 0;    /* tamanho REAL no disco */
static uint32_t g_win_off   = 0;    /* onde a janela comeca no arquivo */
static bool     g_parcial   = false;/* arquivo nao cabe inteiro no buffer */

static uint32_t g_page  = 0;        /* offset absoluto da pagina hex */
static char     g_fname[64] = "";
static int      g_mode  = MODE_HEX;
static bool     g_dirty = false;    /* buffer tem alteracao nao gravada */
static bool     g_backup_feito = false;

/* Confirmacao do GRAVAR DIRETO */
static bool     direto_armado = false;
static uint32_t direto_off    = 0;
static uint8_t  direto_val    = 0;

typedef struct {
    char     nome[17];
    uint8_t  tipo;      /* 1=I1 2=I2 3=I4 4=texto */
    uint8_t  tam;
    uint8_t  flags;     /* bit0 PK, bit1 AI, bit2 NU */
    uint32_t off;       /* offset dentro do registro */
} Desc;

static Desc     g_desc[MAX_DESC];
static uint32_t g_ndesc    = 0;
static uint32_t g_hdr_size = 0;
static uint32_t g_rec_size = 0;
static uint32_t g_num_regs = 0;

static char status_msg[MSG_LEN] = "Pronto.";

static void Flush_Grafico_Janela(void);
static void Set_Status(const char* m);
static void Render_View(void);
static void add_line(const char* l);
static void view_clear(void);
static void Nome_Backup(char* out, size_t cap);
static void Atualizar_Info(void);
static bool Carregar_Janela(uint32_t off);
static bool Garantir_Faixa(uint32_t abs, uint32_t len);
static void Abrir(const char* name);

/* ============================================================================
   [3] HELPERS DE TEXTO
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

/* Anel de buffers para conversao UTF-8: cada chamada usa um slot proprio */
#define UTF8_SLOTS 8
static char g_utf8_ring[UTF8_SLOTS][192];
static int  g_utf8_idx = 0;

static const char* CP(const char* s) {
    int i = g_utf8_idx;
    g_utf8_idx = (g_utf8_idx + 1) % UTF8_SLOTS;
    utf8_to_cp(s, g_utf8_ring[i], sizeof(g_utf8_ring[i]));
    return g_utf8_ring[i];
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
    char b[MSG_LEN];
    s_copy(b, sizeof(b), m);
    if (g_dirty) s_cat(b, sizeof(b), "  [BUFFER MODIFICADO - SALVAR]");
    s_copy(status_msg, sizeof(status_msg), b);
    Label_SetText(LblStatus, status_msg);
    sys_debug(m);
}

static int dentro(TGUIControl* c, int x, int y) {
    return c && x >= c->Left && x < (c->Left + c->Width) &&
                y >= c->Top  && y < (c->Top + c->Height);
}

static bool Clique_Em_Texto(int rx, int ry) {
    TGUIControl* alvos[] = { EditArq, EditOff, EditByte, EditBusca,
                             EditReg, EditTabela, ViewMemo };
    for (size_t i = 0; i < sizeof(alvos)/sizeof(alvos[0]); i++)
        if (dentro(alvos[i], rx, ry)) return true;
    return false;
}

static bool Combo_Aberto(void) {
    return ComboBanco && ComboBanco->DroppedDown;
}

/* ============================================================================
   [4] LOG / VIEW
============================================================================ */

static void add_line(const char* l) {
    char b[512];
    s_copy(b, sizeof(b), l);
    s_cat(b, sizeof(b), "\n");
    if (ViewMemo) GUI_Memo_AddStr(ViewMemo, b);
}

static void view_clear(void) {
    if (ViewMemo) GUI_Memo_Clear(ViewMemo);
}

/* ============================================================================
   [5] HEX / FORMATACAO
============================================================================ */

static void hex2(uint8_t v, char* out) {
    static const char hx[] = "0123456789ABCDEF";
    out[0] = hx[(v >> 4) & 0xF];
    out[1] = hx[v & 0xF];
    out[2] = '\0';
}

static void hex6(uint32_t v, char* out) {
    static const char hx[] = "0123456789ABCDEF";
    for (int i = 5; i >= 0; i--) { out[i] = hx[v & 0xF]; v >>= 4; }
    out[6] = '\0';
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static uint32_t parse_off(const char* s) {
    if (!s || !s[0]) return 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        uint32_t v = 0;
        for (const char* p = s + 2; *p; p++) {
            int d = hexval(*p);
            if (d < 0) break;
            v = v * 16u + (uint32_t)d;
        }
        return v;
    }
    int a = atoi(s);
    return (a < 0) ? 0u : (uint32_t)a;
}

static bool ext_is(const char* e) {
    int L = (int)strlen(g_fname);
    return (L >= 4 && strcmp(g_fname + L - 4, e) == 0);
}

/* ============================================================================
   [6] JANELA DE LEITURA
   
   Toda leitura de byte do arquivo passa por estes helpers. Se o endereco
   pedido esta fora da janela, Garantir_Faixa recentraliza e rele do disco.
   E isso que permite navegar arquivo de qualquer tamanho.
============================================================================ */

static bool Carregar_Janela(uint32_t off) {
    if (!g_fname[0] || g_file_size == 0) return false;

    off &= ~15u;
    if (off >= g_file_size) {
        off = (g_file_size > 16) ? ((g_file_size - 1) & ~15u) : 0;
    }

    uint32_t want = g_file_size - off;
    if (want > HV_MAX) want = HV_MAX;
    if (want == 0) return false;

    memset(g_buf, 0, sizeof(g_buf));
    int n = sys_fat_read_at(g_fname, g_buf, want, off);

    /* [FIX] FS_SUCCESS = 0. O driver preenche o buffer e devolve 0.
       Aceita tambem a convencao de bytes lidos, por robustez. */
    if (n != 0 && n != (int)want) return false;

    g_win_off = off;
    g_size = want;
    return true;
}

static bool Garantir_Faixa(uint32_t abs, uint32_t len) {
    if (g_file_size == 0 || len == 0) return false;
    if (abs >= g_file_size) return false;

    /* ja esta coberta? */
    if (abs >= g_win_off && (abs + len) <= (g_win_off + g_size)) return true;

    /* centraliza a faixa pedida */
    uint32_t base = (abs > HV_MAX / 2) ? (abs - HV_MAX / 2) : 0;
    return Carregar_Janela(base);
}

static bool Byte_Abs(uint32_t abs, uint8_t* out) {
    if (abs < g_win_off) return false;
    uint32_t rel = abs - g_win_off;
    if (rel >= g_size) return false;
    *out = g_buf[rel];
    return true;
}

static uint32_t U32_Abs(uint32_t abs) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        uint8_t b = 0;
        if (!Byte_Abs(abs + (uint32_t)i, &b)) return 0;
        v |= ((uint32_t)b) << (8 * i);
    }
    return v;
}

/* rd32/wr32: leitura por offset absoluto; escrita so dentro da janela */
static uint32_t rd32(uint32_t off) {
    if (!Garantir_Faixa(off, 4)) return 0;
    return U32_Abs(off);
}

static void wr32(uint32_t off, uint32_t v) {
    if (off < g_win_off) return;
    uint32_t rel = off - g_win_off;
    if (rel + 4 > g_size) return;
    memcpy(g_buf + rel, &v, 4);
}

static bool magic_is(const char* m) {
    if (g_file_size < 8) return false;
    if (!Garantir_Faixa(0, 8)) return false;
    for (int i = 0; i < 7; i++) {
        uint8_t c = 0;
        if (!Byte_Abs((uint32_t)i, &c)) return false;
        if (c != (uint8_t)m[i]) return false;
    }
    return true;
}

/* ============================================================================
   [7] PARSE DOS DESCRITORES
   
   Varre os descritores reais, independente do num_campos do header.
   Essa e a EVIDENCIA que o FIX HEADER usa para reconstruir.
============================================================================ */

static uint32_t Parse_Descritores(void) {
    g_ndesc = 0;
    g_hdr_size = 32;
    g_rec_size = 2;
    g_num_regs = 0;

    if (g_file_size < 32) return 0;

    uint32_t foff = 2;   /* registro: byte0=flag, byte1=reservado */

    for (uint32_t i = 0; i < MAX_DESC; i++) {
        uint32_t d = 32 + i * 32;
        if (d + 32 > g_file_size) break;
        if (!Garantir_Faixa(d, 32)) break;

        uint8_t c0 = 0;
        if (!Byte_Abs(d, &c0)) break;
        if (c0 == 0x00 || c0 == 0xE5) break;

        uint8_t tipo = 0, tam = 0, flags = 0;
        if (!Byte_Abs(d + 16, &tipo)) break;
        if (!Byte_Abs(d + 17, &tam))  break;
        if (tipo < 1 || tipo > 4 || tam < 1) break;
        Byte_Abs(d + 18, &flags);

        Desc* ds = &g_desc[g_ndesc];
        for (int k = 0; k < 16; k++) {
            uint8_t c = 0;
            Byte_Abs(d + (uint32_t)k, &c);
            ds->nome[k] = (char)c;
        }
        ds->nome[16] = '\0';
        int L = 0;
        while (L < 16 && ds->nome[L]) L++;
        ds->nome[L] = '\0';

        ds->tipo  = tipo;
        ds->tam   = tam;
        ds->flags = flags;
        ds->off   = foff;
        foff += tam;
        g_ndesc++;
    }

    g_hdr_size = 32 + 32 * g_ndesc;
    g_rec_size = foff;
    g_num_regs = (g_file_size > g_hdr_size && g_rec_size > 0)
                 ? (g_file_size - g_hdr_size) / g_rec_size : 0;
    return g_ndesc;
}

static const char* Tipo_Nome(uint8_t t) {
    switch (t) {
        case 1: return "I1";
        case 2: return "I2";
        case 3: return "I4";
        case 4: return "TEXT";
        default: return "?";
    }
}

static void Ler_Campo(uint32_t r, const Desc* ds, char* out, size_t cap) {
    out[0] = '\0';
    uint32_t base = g_hdr_size + r * g_rec_size;
    uint32_t p = base + ds->off;

    if (p + ds->tam > g_file_size) { s_copy(out, cap, "(fora do arquivo)"); return; }
    if (!Garantir_Faixa(p, ds->tam)) { s_copy(out, cap, "(falha de leitura)"); return; }

    if (ds->tipo == 4) {
        int k = 0;
        while (k < ds->tam) {
            uint8_t c = 0;
            if (!Byte_Abs(p + (uint32_t)k, &c) || c == 0) break;
            k++;
        }
        while (k > 0) {
            uint8_t last = 0;
            Byte_Abs(p + (uint32_t)(k - 1), &last);
            if (last != ' ') break;
            k--;
        }
        if ((size_t)k > cap - 1) k = (int)cap - 1;
        for (int i = 0; i < k; i++) {
            uint8_t ch = 0;
            Byte_Abs(p + (uint32_t)i, &ch);
            out[i] = (ch >= 0x20) ? (char)ch : '.';
        }
        out[k] = '\0';
    } else {
        uint32_t v = 0;
        for (int b = 0; b < ds->tam && b < 4; b++) {
            uint8_t byte = 0;
            Byte_Abs(p + (uint32_t)b, &byte);
            v |= ((uint32_t)byte) << (8 * b);
        }
        num_cat(out, cap, v);
    }
}

/* ============================================================================
   [8] RENDER: HEX
============================================================================ */

static void Render_Hex(void) {
    view_clear();
    if (g_file_size == 0) { Set_Status("Nenhum arquivo carregado."); return; }
    if (g_page >= g_file_size) g_page = 0;

    if (!Garantir_Faixa(g_page, 16)) {
        if (!Carregar_Janela(g_page)) { Set_Status("Falha ao ler a pagina."); return; }
    }

    char line[160];
    for (uint32_t off = g_page; off < g_page + PAGE_BYTES && off < g_file_size; off += 16) {
        /* garante a linha inteira na janela */
        if (!Garantir_Faixa(off, 16)) Carregar_Janela(off);

        hex6(off, line);
        s_cat(line, sizeof(line), "   ");

        char h2[4];
        for (int i = 0; i < 16; i++) {
            uint8_t c = 0;
            if ((off + (uint32_t)i < g_file_size) && Byte_Abs(off + (uint32_t)i, &c)) {
                hex2(c, h2);
                s_cat(line, sizeof(line), h2);
                s_cat(line, sizeof(line), " ");
            } else {
                s_cat(line, sizeof(line), "   ");
            }
        }
        s_cat(line, sizeof(line), " |");
        for (int i = 0; i < 16; i++) {
            uint8_t c = 0;
            bool ok = (off + (uint32_t)i < g_file_size) && Byte_Abs(off + (uint32_t)i, &c);
            char ch[2];
            ch[0] = ok ? ((c >= 0x20 && c <= 0x7E) ? (char)c : '.') : ' ';
            ch[1] = '\0';
            s_cat(line, sizeof(line), ch);
        }
        s_cat(line, sizeof(line), "|");
        add_line(line);
    }

    char st[160];
    s_copy(st, sizeof(st), "hex offset ");
    num_cat(st, sizeof(st), g_page);
    s_cat(st, sizeof(st), " de ");
    num_cat(st, sizeof(st), g_file_size);
    s_cat(st, sizeof(st), " B");
    if (g_parcial) {
        s_cat(st, sizeof(st), "  [PARCIAL: janela ");
        num_cat(st, sizeof(st), g_win_off);
        s_cat(st, sizeof(st), "+");
        num_cat(st, sizeof(st), g_size);
        s_cat(st, sizeof(st), "]");
    }
    Set_Status(st);
}

/* ============================================================================
   [9] RENDER: DECODE
============================================================================ */

static void Render_Decode(void) {
    view_clear();
    if (g_file_size < 32) { Set_Status("Arquivo pequeno demais para .TBL"); return; }

    Parse_Descritores();

    char line[256];
    add_line("=== DECODE ===");

    if (!magic_is("LBFTBL1")) {
        add_line("Magic divergente - o decode usa a evidencia dos descritores.");
        add_line("Use DIAGNOSTICO para ver byte a byte, e FIX MAGIC para corrigir.");
    }

    s_copy(line, sizeof(line), "header: campos=");
    num_cat(line, sizeof(line), rd32(12));
    s_cat(line, sizeof(line), " regs=");
    num_cat(line, sizeof(line), rd32(16));
    s_cat(line, sizeof(line), " rec_size=");
    num_cat(line, sizeof(line), rd32(24));
    s_cat(line, sizeof(line), " next_pk=");
    num_cat(line, sizeof(line), rd32(20));
    add_line(line);

    s_copy(line, sizeof(line), "evidencia: campos=");
    num_cat(line, sizeof(line), g_ndesc);
    s_cat(line, sizeof(line), " regs=");
    num_cat(line, sizeof(line), g_num_regs);
    s_cat(line, sizeof(line), " rec_size=");
    num_cat(line, sizeof(line), g_rec_size);
    add_line(line);
    add_line("");

    if (g_ndesc == 0) { add_line("(nenhum descritor valido)"); return; }

    uint32_t vivos = 0, mortos = 0;
    for (uint32_t r = 0; r < g_num_regs; r++) {
        uint32_t base = g_hdr_size + r * g_rec_size;
        if (base + g_rec_size > g_file_size) break;
        if (!Garantir_Faixa(base, g_rec_size)) break;

        uint8_t flag = 0;
        Byte_Abs(base, &flag);
        bool vivo = (flag == 1);
        if (vivo) vivos++; else mortos++;

        s_copy(line, sizeof(line), "--- REG ");
        num_cat(line, sizeof(line), r);
        s_cat(line, sizeof(line), vivo ? " (vivo) @ " : " (DELETADO) @ ");
        num_cat(line, sizeof(line), base);
        s_cat(line, sizeof(line), " ---");
        add_line(line);

        for (uint32_t i = 0; i < g_ndesc; i++) {
            char val[80];
            Ler_Campo(r, &g_desc[i], val, sizeof(val));
            s_copy(line, sizeof(line), "    ");
            s_cat(line, sizeof(line), g_desc[i].nome);
            s_cat(line, sizeof(line), " = ");
            s_cat(line, sizeof(line), val);
            if (g_desc[i].flags & 1) s_cat(line, sizeof(line), " [PK]");
            if (g_desc[i].flags & 2) s_cat(line, sizeof(line), " [AI]");
            if (g_desc[i].flags & 4) s_cat(line, sizeof(line), " [NU]");
            add_line(line);
        }
    }

    add_line("");
    s_copy(line, sizeof(line), "vivos=");
    num_cat(line, sizeof(line), vivos);
    s_cat(line, sizeof(line), "  deletados=");
    num_cat(line, sizeof(line), mortos);
    s_cat(line, sizeof(line), "  (UNDELETE reativa um deletado)");
    add_line(line);

    char st[96];
    s_copy(st, sizeof(st), "decode: ");
    num_cat(st, sizeof(st), vivos);
    s_cat(st, sizeof(st), " vivos, ");
    num_cat(st, sizeof(st), mortos);
    s_cat(st, sizeof(st), " deletados");
    Set_Status(st);
}

/* ============================================================================
   [10] RENDER: DIAGNOSTICO
============================================================================ */

static void Render_Diag(void) {
    view_clear();
    if (g_file_size == 0) { Set_Status("Abra um .TBL ou .CAT"); return; }

    char line[256];
    s_copy(line, sizeof(line), "=== DIAGNOSTICO: ");
    s_cat(line, sizeof(line), g_fname);
    s_cat(line, sizeof(line), " (");
    num_cat(line, sizeof(line), g_file_size);
    s_cat(line, sizeof(line), " B) ===");
    add_line(line);

    if (g_parcial) {
        add_line("Modo PARCIAL: a janela desliza; a analise cobre o arquivo todo.");
        add_line("Para editar use GRAVAR DIRETO (SALVAR ARQ fica bloqueado).");
    }

    const char* esp = ext_is(".TBL") ? "LBFTBL1" : ext_is(".CAT") ? "LBFCAT1" : NULL;
    int nbad = 0;

    if (esp) {
        add_line("");
        add_line("[MAGIC] byte a byte:");
        Garantir_Faixa(0, 8);
        for (int i = 0; i < 7; i++) {
            uint8_t got = 0;
            Byte_Abs((uint32_t)i, &got);
            bool ok = (got == (uint8_t)esp[i]);

            s_copy(line, sizeof(line), "  byte ");
            num_cat(line, sizeof(line), (uint32_t)i);
            s_cat(line, sizeof(line), ": '");
            char c[2];
            c[0] = (got >= 0x20 && got <= 0x7E) ? (char)got : '.';
            c[1] = '\0';
            s_cat(line, sizeof(line), c);
            s_cat(line, sizeof(line), "' (");
            char h[4]; hex2(got, h);
            s_cat(line, sizeof(line), h);
            s_cat(line, sizeof(line), ") ");
            if (ok) {
                s_cat(line, sizeof(line), "OK");
            } else {
                nbad++;
                s_cat(line, sizeof(line), "ERRO - esperado '");
                char e[2]; e[0] = esp[i]; e[1] = '\0';
                s_cat(line, sizeof(line), e);
                s_cat(line, sizeof(line), "' (");
                hex2((uint8_t)esp[i], h);
                s_cat(line, sizeof(line), h);
                s_cat(line, sizeof(line), ")");
            }
            add_line(line);
        }
    } else {
        add_line("[MAGIC] extensao nao e .TBL nem .CAT - sem magic esperado.");
    }

    int header_ruim = 0;

    if (ext_is(".TBL") && g_file_size >= 32) {
        Parse_Descritores();

        uint32_t tid = rd32(8), ncam = rd32(12), nreg = rd32(16);
        uint32_t npk = rd32(20), rsz = rd32(24);

        add_line("");
        s_copy(line, sizeof(line), "[HEADER] tbl_id=");
        num_cat(line, sizeof(line), tid);
        s_cat(line, sizeof(line), " campos=");
        num_cat(line, sizeof(line), ncam);
        s_cat(line, sizeof(line), " regs=");
        num_cat(line, sizeof(line), nreg);
        s_cat(line, sizeof(line), " next_pk=");
        num_cat(line, sizeof(line), npk);
        s_cat(line, sizeof(line), " rec_size=");
        num_cat(line, sizeof(line), rsz);
        add_line(line);

        s_copy(line, sizeof(line), "[EVIDENCIA] campos validos=");
        num_cat(line, sizeof(line), g_ndesc);
        s_cat(line, sizeof(line), " rec_size calculado=");
        num_cat(line, sizeof(line), g_rec_size);
        s_cat(line, sizeof(line), " regs calculados=");
        num_cat(line, sizeof(line), g_num_regs);
        add_line(line);

        add_line("");
        add_line("[DESCRITORES]");
        for (uint32_t i = 0; i < g_ndesc; i++) {
            s_copy(line, sizeof(line), "  ");
            num_cat(line, sizeof(line), i);
            s_cat(line, sizeof(line), ": ");
            s_cat(line, sizeof(line), g_desc[i].nome);
            s_cat(line, sizeof(line), "  tipo=");
            s_cat(line, sizeof(line), Tipo_Nome(g_desc[i].tipo));
            s_cat(line, sizeof(line), " tam=");
            num_cat(line, sizeof(line), g_desc[i].tam);
            s_cat(line, sizeof(line), " off_reg=");
            num_cat(line, sizeof(line), g_desc[i].off);
            s_cat(line, sizeof(line), " flags=");
            if (g_desc[i].flags & 1) s_cat(line, sizeof(line), "PK ");
            if (g_desc[i].flags & 2) s_cat(line, sizeof(line), "AI ");
            if (g_desc[i].flags & 4) s_cat(line, sizeof(line), "NU ");
            if (!g_desc[i].flags) s_cat(line, sizeof(line), "-");
            add_line(line);
        }

        add_line("");
        if (ncam != g_ndesc) {
            add_line("[DIVERGENCIA] num_campos do header != descritores validos");
            header_ruim = 1;
        }
        if (rsz != g_rec_size) {
            add_line("[DIVERGENCIA] rec_size do header != soma dos tamanhos");
            header_ruim = 1;
        }
        if (nreg != g_num_regs) {
            add_line("[DIVERGENCIA] num_regs do header != capacidade calculada");
            header_ruim = 1;
        }
        if (npk < g_num_regs + 1) {
            add_line("[AVISO] next_pk menor que num_regs+1 (pode gerar PK repetida)");
        }
    } else if (ext_is(".CAT") && g_file_size >= 12) {
        add_line("");
        s_copy(line, sizeof(line), "[HEADER] entradas=");
        num_cat(line, sizeof(line), rd32(8));
        add_line(line);
    }

    add_line("");
    add_line("=== VEREDITO ===");
    if (nbad) {
        s_copy(line, sizeof(line), "magic corrompido em ");
        num_cat(line, sizeof(line), (uint32_t)nbad);
        s_cat(line, sizeof(line), " byte(s) -> use FIX MAGIC");
        add_line(line);
    }
    if (header_ruim) {
        add_line("header diverge da evidencia -> use FIX HEADER");
    }
    if (!nbad && !header_ruim) {
        add_line("estrutura coerente - nada a corrigir no header/magic.");
        add_line("Rode INTEGRIDADE para checar o conteudo dos registros.");
    }
    if (g_parcial && (nbad || header_ruim)) {
        add_line("");
        add_line("Em modo PARCIAL os FIX ficam bloqueados. Corrija byte a byte");
        add_line("com GRAVAR DIRETO nos offsets indicados acima.");
    }

    char st[96];
    s_copy(st, sizeof(st), "diag: ");
    num_cat(st, sizeof(st), (uint32_t)nbad);
    s_cat(st, sizeof(st), " byte(s) de magic ruim");
    if (header_ruim) s_cat(st, sizeof(st), ", header divergente");
    Set_Status(st);
}

/* ============================================================================
   [11] RENDER: INTEGRIDADE
============================================================================ */

static void Render_Integridade(void) {
    view_clear();
    if (g_file_size < 32 || !ext_is(".TBL")) {
        Set_Status("INTEGRIDADE so para .TBL");
        return;
    }

    Parse_Descritores();
    if (g_ndesc == 0) { add_line("(nenhum descritor valido)"); return; }

    add_line("=== INTEGRIDADE DOS REGISTROS ===");

    int pk_idx = -1;
    bool pk_ai = false;
    for (uint32_t i = 0; i < g_ndesc; i++) {
        if (g_desc[i].flags & 1) {
            pk_idx = (int)i;
            pk_ai = (g_desc[i].flags & 2) != 0;
            break;
        }
    }

    char line[256];
    if (pk_idx < 0) {
        add_line("[AVISO] nenhum campo PK - nao da para checar duplicidade.");
    } else {
        s_copy(line, sizeof(line), "campo PK: ");
        s_cat(line, sizeof(line), g_desc[pk_idx].nome);
        if (pk_ai) s_cat(line, sizeof(line), " (AUTOINCREMENT)");
        add_line(line);
    }
    add_line("");

    uint32_t vivos = 0, mortos = 0;
    int n_flag_ruim = 0, n_pk_dup = 0, n_pk_zero = 0, n_txt_ruim = 0, n_truncado = 0;

    #define PK_SEEN_MAX 512
    static char pks[PK_SEEN_MAX][40];
    int n_pks = 0;

    for (uint32_t r = 0; r < g_num_regs; r++) {
        uint32_t base = g_hdr_size + r * g_rec_size;
        if (base + g_rec_size > g_file_size) {
            s_copy(line, sizeof(line), "REG ");
            num_cat(line, sizeof(line), r);
            s_cat(line, sizeof(line), ": TRUNCADO (registro incompleto no arquivo)");
            add_line(line);
            n_truncado++;
            break;
        }
        if (!Garantir_Faixa(base, g_rec_size)) break;

        uint8_t flag = 0;
        Byte_Abs(base, &flag);

        if (flag == 1) vivos++;
        else if (flag == 0) mortos++;
        else {
            s_copy(line, sizeof(line), "REG ");
            num_cat(line, sizeof(line), r);
            s_cat(line, sizeof(line), ": FLAG INVALIDA = 0x");
            char h[4]; hex2(flag, h);
            s_cat(line, sizeof(line), h);
            s_cat(line, sizeof(line), " (esperado 0 ou 1) @ off ");
            num_cat(line, sizeof(line), base);
            add_line(line);
            n_flag_ruim++;
            continue;
        }

        if (flag != 1) continue;

        if (pk_idx >= 0) {
            char val[40];
            Ler_Campo(r, &g_desc[pk_idx], val, sizeof(val));

            if (pk_ai && strcmp(val, "0") == 0) {
                s_copy(line, sizeof(line), "REG ");
                num_cat(line, sizeof(line), r);
                s_cat(line, sizeof(line), ": PK AUTOINCREMENT = 0 (nao preenchida)");
                add_line(line);
                n_pk_zero++;
            }

            bool dup = false;
            for (int i = 0; i < n_pks; i++)
                if (strcmp(pks[i], val) == 0) { dup = true; break; }

            if (dup) {
                s_copy(line, sizeof(line), "REG ");
                num_cat(line, sizeof(line), r);
                s_cat(line, sizeof(line), ": PK DUPLICADA = ");
                s_cat(line, sizeof(line), val);
                add_line(line);
                n_pk_dup++;
            } else if (n_pks < PK_SEEN_MAX) {
                s_copy(pks[n_pks], sizeof(pks[0]), val);
                n_pks++;
            }
        }

        for (uint32_t i = 0; i < g_ndesc; i++) {
            if (g_desc[i].tipo != 4) continue;
            uint32_t p = base + g_desc[i].off;
            bool tem_zero = false;
            for (int k = 0; k < g_desc[i].tam; k++) {
                uint8_t c = 1;
                Byte_Abs(p + (uint32_t)k, &c);
                if (c == 0) { tem_zero = true; break; }
            }
            if (!tem_zero) {
                s_copy(line, sizeof(line), "REG ");
                num_cat(line, sizeof(line), r);
                s_cat(line, sizeof(line), ": campo ");
                s_cat(line, sizeof(line), g_desc[i].nome);
                s_cat(line, sizeof(line), " sem NUL nos ");
                num_cat(line, sizeof(line), g_desc[i].tam);
                s_cat(line, sizeof(line), " bytes (cheio ate a borda)");
                add_line(line);
                n_txt_ruim++;
            }
        }
    }

    add_line("");
    add_line("=== RESUMO ===");
    s_copy(line, sizeof(line), "vivos=");
    num_cat(line, sizeof(line), vivos);
    s_cat(line, sizeof(line), "  deletados=");
    num_cat(line, sizeof(line), mortos);
    add_line(line);

    s_copy(line, sizeof(line), "flags invalidas=");
    num_cat(line, sizeof(line), (uint32_t)n_flag_ruim);
    s_cat(line, sizeof(line), "  PK duplicadas=");
    num_cat(line, sizeof(line), (uint32_t)n_pk_dup);
    s_cat(line, sizeof(line), "  PK zero em AI=");
    num_cat(line, sizeof(line), (uint32_t)n_pk_zero);
    add_line(line);

    s_copy(line, sizeof(line), "texto sem NUL=");
    num_cat(line, sizeof(line), (uint32_t)n_txt_ruim);
    s_cat(line, sizeof(line), "  registros truncados=");
    num_cat(line, sizeof(line), (uint32_t)n_truncado);
    add_line(line);

    int problemas = n_flag_ruim + n_pk_dup + n_pk_zero + n_truncado;
    add_line("");
    if (problemas == 0 && n_txt_ruim == 0) {
        add_line("VEREDITO: conteudo INTEGRO.");
    } else if (problemas == 0) {
        add_line("VEREDITO: sem corrupcao estrutural. Texto cheio ate a borda");
        add_line("e normal se o valor ocupa exatamente o tamanho do campo.");
    } else {
        add_line("VEREDITO: ha problemas de conteudo. Corrija com ALTERAR BYTE");
        add_line("(ou GRAVAR DIRETO em modo parcial) no offset indicado.");
    }

    char st[96];
    s_copy(st, sizeof(st), "integridade: ");
    num_cat(st, sizeof(st), (uint32_t)problemas);
    s_cat(st, sizeof(st), " problema(s)");
    Set_Status(st);
}

/* ============================================================================
   [12] RENDER: CRUZADO disco <-> syscall
============================================================================ */

static void Render_Cruzado(void) {
    view_clear();
    if (g_file_size == 0 || !g_fname[0]) { Set_Status("Abra um arquivo primeiro."); return; }

    add_line("=== VALIDACAO CRUZADA: DISCO vs SYSCALL ===");
    add_line("");

    char banco[64], tabela[64];
    s_copy(banco, sizeof(banco), ComboBanco ? GUI_ComboBoxEx_GetText(ComboBanco) : "");
    s_copy(tabela, sizeof(tabela), edit_text(EditTabela));

    if (!banco[0] || !tabela[0]) {
        add_line("Informe BANCO (combo) e TABELA (edit) para comparar.");
        add_line("");
        add_line("O nome do arquivo sozinho nao diz a qual banco ele pertence:");
        add_line("CADA0001.TBL pode estar em CADASTRO, CADEIA, etc.");
        Set_Status("cruzado: informe banco e tabela");
        return;
    }

    char line[256];
    s_copy(line, sizeof(line), "arquivo: ");
    s_cat(line, sizeof(line), g_fname);
    add_line(line);
    s_copy(line, sizeof(line), "banco: ");
    s_cat(line, sizeof(line), banco);
    s_cat(line, sizeof(line), "  tabela: ");
    s_cat(line, sizeof(line), tabela);
    add_line(line);
    add_line("");

    add_line("[A] LIDO DOS BYTES (sys_fat_read_at):");
    if (!ext_is(".TBL")) {
        add_line("  (nao e .TBL - comparacao de esquema nao se aplica)");
    } else {
        Parse_Descritores();
        s_copy(line, sizeof(line), "  magic=");
        s_cat(line, sizeof(line), magic_is("LBFTBL1") ? "LBFTBL1 OK" : "CORROMPIDO");
        add_line(line);
        s_copy(line, sizeof(line), "  campos=");
        num_cat(line, sizeof(line), g_ndesc);
        s_cat(line, sizeof(line), " rec_size=");
        num_cat(line, sizeof(line), g_rec_size);
        s_cat(line, sizeof(line), " regs=");
        num_cat(line, sizeof(line), g_num_regs);
        add_line(line);
        for (uint32_t i = 0; i < g_ndesc; i++) {
            s_copy(line, sizeof(line), "    ");
            s_cat(line, sizeof(line), g_desc[i].nome);
            s_cat(line, sizeof(line), ":");
            s_cat(line, sizeof(line), Tipo_Nome(g_desc[i].tipo));
            if (g_desc[i].tipo == 4) {
                s_cat(line, sizeof(line), "(");
                num_cat(line, sizeof(line), g_desc[i].tam);
                s_cat(line, sizeof(line), ")");
            }
            if (g_desc[i].flags & 1) s_cat(line, sizeof(line), ":PK");
            if (g_desc[i].flags & 2) s_cat(line, sizeof(line), ":AI");
            s_cat(line, sizeof(line), (g_desc[i].flags & 4) ? ":NU" : ":NN");
            add_line(line);
        }
    }

    add_line("");
    add_line("[B] LIDO PELA SYSCALL (sys_banco_list_fields):");
    static char raw[1024];
    int rc = sys_banco_list_fields(banco, tabela, raw, sizeof(raw));
    if (rc != BCO_OK) {
        s_copy(line, sizeof(line), "  FALHOU rc=");
        num_cat(line, sizeof(line), (uint32_t)rc);
        add_line(line);
        add_line("");
        add_line("VEREDITO: a syscall nao consegue ler este banco/tabela.");
        add_line("Se o lado A mostra estrutura coerente, o problema esta");
        add_line("no catalogo (.CAT) ou no caminho da syscall, nao no .TBL.");
        Set_Status("cruzado: syscall falhou");
        return;
    }

    static char work[1024];
    s_copy(work, sizeof(work), raw);
    int n_sys = 0;
    char sys_nome[MAX_DESC][17];

    char* p = work;
    while (p && *p && n_sys < MAX_DESC) {
        char* bar = strchr(p, '|');
        if (bar) *bar = '\0';
        while (*p == ' ') p++;
        if (*p) {
            char* dois = strchr(p, ':');
            if (dois) {
                int ln = (int)(dois - p);
                if (ln > 16) ln = 16;
                for (int i = 0; i < ln; i++) sys_nome[n_sys][i] = p[i];
                sys_nome[n_sys][ln] = '\0';
                n_sys++;
            }
            s_copy(line, sizeof(line), "    ");
            s_cat(line, sizeof(line), p);
            add_line(line);
        }
        p = bar ? bar + 1 : NULL;
    }

    s_copy(line, sizeof(line), "  campos reportados=");
    num_cat(line, sizeof(line), (uint32_t)n_sys);
    add_line(line);

    int vivos_sys = sys_banco_count(banco, tabela);
    s_copy(line, sizeof(line), "  registros vivos (sys_banco_count)=");
    num_cat(line, sizeof(line), (uint32_t)(vivos_sys > 0 ? vivos_sys : 0));
    add_line(line);

    add_line("");
    add_line("=== COMPARACAO ===");
    int divergencias = 0;

    if (ext_is(".TBL")) {
        if ((int)g_ndesc != n_sys) {
            add_line("[DIVERGE] numero de campos: disco != syscall");
            divergencias++;
        }
        int n_min = (int)g_ndesc < n_sys ? (int)g_ndesc : n_sys;
        for (int i = 0; i < n_min; i++) {
            if (strcmp(g_desc[i].nome, sys_nome[i]) != 0) {
                s_copy(line, sizeof(line), "[DIVERGE] campo ");
                num_cat(line, sizeof(line), (uint32_t)i);
                s_cat(line, sizeof(line), ": disco='");
                s_cat(line, sizeof(line), g_desc[i].nome);
                s_cat(line, sizeof(line), "' syscall='");
                s_cat(line, sizeof(line), sys_nome[i]);
                s_cat(line, sizeof(line), "'");
                add_line(line);
                divergencias++;
            }
        }

        uint32_t vivos_disco = 0;
        for (uint32_t r = 0; r < g_num_regs; r++) {
            uint32_t base = g_hdr_size + r * g_rec_size;
            if (base + g_rec_size > g_file_size) break;
            if (!Garantir_Faixa(base, 1)) break;
            uint8_t flag = 0;
            Byte_Abs(base, &flag);
            if (flag == 1) vivos_disco++;
        }
        if (vivos_sys >= 0 && vivos_disco != (uint32_t)vivos_sys) {
            s_copy(line, sizeof(line), "[DIVERGE] vivos: disco=");
            num_cat(line, sizeof(line), vivos_disco);
            s_cat(line, sizeof(line), " syscall=");
            num_cat(line, sizeof(line), (uint32_t)vivos_sys);
            add_line(line);
            divergencias++;
        }
    }

    add_line("");
    if (divergencias == 0) {
        add_line("VEREDITO: DISCO e SYSCALL concordam. ABI coerente.");
        add_line("Dois caminhos independentes de leitura chegaram ao mesmo");
        add_line("resultado - o formato e compartilhado de verdade.");
    } else {
        s_copy(line, sizeof(line), "VEREDITO: ");
        num_cat(line, sizeof(line), (uint32_t)divergencias);
        s_cat(line, sizeof(line), " divergencia(s).");
        add_line(line);
        add_line("Se o arquivo esta integro (DIAGNOSTICO + INTEGRIDADE limpos),");
        add_line("a suspeita recai sobre o catalogo ou o cache do kernel.");
        add_line("Se esta corrompido, corrija-o primeiro (FIX).");
    }

    char st[96];
    s_copy(st, sizeof(st), "cruzado: ");
    num_cat(st, sizeof(st), (uint32_t)divergencias);
    s_cat(st, sizeof(st), " divergencia(s)");
    Set_Status(st);
}

static void Render_View(void) {
    switch (g_mode) {
        case MODE_DECODE: Render_Decode();      break;
        case MODE_DIAG:   Render_Diag();        break;
        case MODE_INTEG:  Render_Integridade(); break;
        case MODE_CRUZ:   Render_Cruzado();     break;
        default:          Render_Hex();         break;
    }
    Flush_Grafico_Janela();
}

/* ============================================================================
   [13] IPC / JANELA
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
   [14] ABRIR / INFO / BACKUP
============================================================================ */

static void Nome_Backup(char* out, size_t cap) {
    out[0] = '\0';
    if (!g_fname[0]) return;
    s_copy(out, cap, g_fname);
    int L = (int)strlen(out);
    if (L >= 4 && out[L - 4] == '.') {
        out[L - 3] = 'B';
        out[L - 2] = 'A';
        out[L - 1] = 'K';
        out[L] = '\0';
    } else {
        s_cat(out, cap, ".BAK");
    }
}

static void Atualizar_Info(void) {
    char info[192];
    info[0] = '\0';

    if (g_file_size == 0) {
        s_copy(info, sizeof(info), "(nenhum arquivo aberto)");
        Label_SetText(LblInfo, info);
        return;
    }

    if (ext_is(".TBL")) {
        s_copy(info, sizeof(info), ".TBL | magic ");
        s_cat(info, sizeof(info), magic_is("LBFTBL1") ? "OK" : "RUIM");
        s_cat(info, sizeof(info), " | campos=");
        num_cat(info, sizeof(info), rd32(12));
        s_cat(info, sizeof(info), " regs=");
        num_cat(info, sizeof(info), rd32(16));
        s_cat(info, sizeof(info), " rec=");
        num_cat(info, sizeof(info), rd32(24));
    } else if (ext_is(".CAT")) {
        s_copy(info, sizeof(info), ".CAT | magic ");
        s_cat(info, sizeof(info), magic_is("LBFCAT1") ? "OK" : "RUIM");
        s_cat(info, sizeof(info), " | entradas=");
        num_cat(info, sizeof(info), rd32(8));
    } else {
        s_copy(info, sizeof(info), "binario generico");
    }
    s_cat(info, sizeof(info), " | ");
    num_cat(info, sizeof(info), g_file_size);
    s_cat(info, sizeof(info), " B");
    if (g_parcial) s_cat(info, sizeof(info), " | PARCIAL");
    if (g_backup_feito) s_cat(info, sizeof(info), " | .BAK ok");
    Label_SetText(LblInfo, info);
}

static void Abrir(const char* name) {
    if (!name || !name[0]) { Set_Status("Digite o nome do arquivo."); return; }

    file_info_t st;
    if (sys_fat_stat((char*)name, &st) != 0) {
        g_size = 0; g_file_size = 0; g_win_off = 0; g_parcial = false;
        g_fname[0] = '\0';
        g_dirty = false;
        g_backup_feito = false;
        direto_armado = false;
        view_clear();
        Atualizar_Info();
        Set_Status("Arquivo nao encontrado.");
        Flush_Grafico_Janela();
        return;
    }

    s_copy(g_fname, sizeof(g_fname), name);
    g_file_size = st.size;
    g_page = 0;
    g_dirty = false;
    direto_armado = false;
    g_parcial = (st.size > HV_MAX);

    if (!Carregar_Janela(0)) {
        g_size = 0; g_file_size = 0;
        Set_Status("Falha na leitura.");
        Flush_Grafico_Janela();
        return;
    }

    char bak[80];
    Nome_Backup(bak, sizeof(bak));
    file_info_t fb;
    g_backup_feito = (sys_fat_stat(bak, &fb) == 0);

    Atualizar_Info();

    if (g_parcial) {
        view_clear();
        add_line("=== ARQUIVO MAIOR QUE A JANELA ===");
        add_line("");
        char m[MSG_LEN];
        s_copy(m, sizeof(m), "Tamanho real: ");
        num_cat(m, sizeof(m), g_file_size);
        s_cat(m, sizeof(m), " B.  Janela: ");
        num_cat(m, sizeof(m), HV_MAX);
        s_cat(m, sizeof(m), " B.");
        add_line(m);
        add_line("");
        add_line("Modo PARCIAL. A janela desliza pelo arquivo conforme voce");
        add_line("navega, entao da para ver e diagnosticar tudo:");
        add_line("  HEX / DECODE / DIAGNOSTICO / INTEGRIDADE / CRUZADO");
        add_line("");
        add_line("SALVAR ARQ e os FIX ficam BLOQUEADOS: gravariam so a janela");
        add_line("e truncariam o resto do arquivo.");
        add_line("");
        add_line("Para editar use GRAVAR DIRETO: escreve UM byte no disco na");
        add_line("hora, em qualquer offset, sem reescrever o arquivo inteiro.");
        add_line("Exige BACKUP .BAK e confirmacao em dois cliques.");
        add_line("");
        Set_Status("modo PARCIAL - edite com GRAVAR DIRETO");
        Flush_Grafico_Janela();
        return;
    }

    g_mode = (ext_is(".TBL") || ext_is(".CAT")) ? MODE_DIAG : MODE_HEX;
    Render_View();
}

/* ============================================================================
   [15] EDICAO NO BUFFER (modo normal)
============================================================================ */

/* Guarda comum: em modo parcial o buffer nao cobre o arquivo */
static bool Bloqueia_Parcial(const char* op) {
    if (!g_parcial) return false;
    char m[MSG_LEN];
    s_copy(m, sizeof(m), op);
    s_cat(m, sizeof(m), " bloqueado em modo PARCIAL - use GRAVAR DIRETO.");
    Set_Status(m);
    return true;
}

static void Op_Alterar_Byte(void) {
    if (Bloqueia_Parcial("ALTERAR BYTE")) return;
    if (!g_size) { Set_Status("Abra um arquivo antes."); return; }

    uint32_t off = parse_off(edit_text(EditOff));
    if (off >= g_file_size) { Set_Status("Offset fora do arquivo."); return; }

    const char* vb = edit_text(EditByte);
    if (!vb[0]) { Set_Status("Digite o valor hex (ex: 42)."); return; }
    int a = hexval(vb[0]);
    int b = vb[1] ? hexval(vb[1]) : -1;
    if (a < 0 || (vb[1] && b < 0)) { Set_Status("Valor hex invalido."); return; }
    uint8_t val = (uint8_t)(vb[1] ? ((a << 4) | b) : a);

    if (!Garantir_Faixa(off, 1)) { Set_Status("Falha ao ler o offset."); return; }
    uint8_t antigo = 0;
    Byte_Abs(off, &antigo);
    g_buf[off - g_win_off] = val;
    g_dirty = true;

    char m[MSG_LEN], h[8], h2[4];
    hex6(off, h);
    s_copy(m, sizeof(m), "buffer[0x");
    s_cat(m, sizeof(m), h);
    s_cat(m, sizeof(m), "] ");
    hex2(antigo, h2); s_cat(m, sizeof(m), h2);
    s_cat(m, sizeof(m), " -> ");
    hex2(val, h2);    s_cat(m, sizeof(m), h2);
    Set_Status(m);

    Atualizar_Info();
    Render_View();
}

static void Op_Fix_Magic(void) {
    if (Bloqueia_Parcial("FIX MAGIC")) return;
    if (!g_size) { Set_Status("Abra um arquivo antes."); return; }

    const char* esp = ext_is(".TBL") ? "LBFTBL1" : ext_is(".CAT") ? "LBFCAT1" : NULL;
    if (!esp) { Set_Status("FIX MAGIC so para .TBL ou .CAT"); return; }
    if (magic_is(esp)) { Set_Status("Magic ja esta correto."); return; }

    if (!Garantir_Faixa(0, 8)) { Set_Status("Falha ao ler o inicio."); return; }
    memcpy(g_buf + (0 - g_win_off), esp, 7);
    g_buf[(0 - g_win_off) + 7] = 0;
    g_dirty = true;

    Atualizar_Info();
    Set_Status("Magic corrigido no buffer. Confira e SALVAR.");
    g_mode = MODE_DIAG;
    Render_View();
}

static void Op_Fix_Header(void) {
    if (Bloqueia_Parcial("FIX HEADER")) return;
    if (!g_size || !ext_is(".TBL")) { Set_Status("FIX HEADER so para .TBL"); return; }

    Parse_Descritores();
    if (g_ndesc == 0) { Set_Status("Nenhum descritor valido encontrado."); return; }

    uint32_t id = 0;
    const char* dot = NULL;
    for (const char* p = g_fname; *p; p++) if (*p == '.') dot = p;
    if (dot) {
        const char* q = dot - 1;
        uint32_t mul = 1;
        int dig = 0;
        while (q >= g_fname && *q >= '0' && *q <= '9' && dig < 4) {
            id += (uint32_t)(*q - '0') * mul;
            mul *= 10; dig++; q--;
        }
    }

    uint32_t npk = rd32(20);
    if (npk < g_num_regs + 1) npk = g_num_regs + 1;

    if (!Garantir_Faixa(0, 32)) { Set_Status("Falha ao ler o header."); return; }
    memcpy(g_buf + (0 - g_win_off), "LBFTBL1", 7);
    g_buf[(0 - g_win_off) + 7] = 0;
    wr32(8,  id);
    wr32(12, g_ndesc);
    wr32(16, g_num_regs);
    wr32(20, npk);
    wr32(24, g_rec_size);
    g_dirty = true;

    char m[MSG_LEN];
    s_copy(m, sizeof(m), "header reconstruido: id=");
    num_cat(m, sizeof(m), id);
    s_cat(m, sizeof(m), " campos=");
    num_cat(m, sizeof(m), g_ndesc);
    s_cat(m, sizeof(m), " regs=");
    num_cat(m, sizeof(m), g_num_regs);
    s_cat(m, sizeof(m), " rec=");
    num_cat(m, sizeof(m), g_rec_size);
    s_cat(m, sizeof(m), " next_pk=");
    num_cat(m, sizeof(m), npk);
    Set_Status(m);

    Atualizar_Info();
    g_mode = MODE_DIAG;
    Render_View();
}

static void Op_Undelete(void) {
    if (Bloqueia_Parcial("UNDELETE")) return;
    if (!g_size || !ext_is(".TBL")) { Set_Status("UNDELETE so para .TBL"); return; }

    Parse_Descritores();
    if (g_ndesc == 0) { Set_Status("Sem descritores validos."); return; }

    int r = atoi(edit_text(EditReg));
    if (r < 0 || (uint32_t)r >= g_num_regs) {
        Set_Status("Indice de registro fora da faixa.");
        return;
    }

    uint32_t base = g_hdr_size + (uint32_t)r * g_rec_size;
    if (base + g_rec_size > g_file_size) { Set_Status("Registro truncado."); return; }
    if (!Garantir_Faixa(base, 1)) { Set_Status("Falha ao ler o registro."); return; }

    uint8_t flag = 0;
    Byte_Abs(base, &flag);
    if (flag == 1) { Set_Status("Este registro ja esta vivo."); return; }
    if (flag != 0) { Set_Status("Flag invalida - corrija o byte antes."); return; }

    g_buf[base - g_win_off] = 1;
    g_dirty = true;

    char m[MSG_LEN];
    s_copy(m, sizeof(m), "REG ");
    num_cat(m, sizeof(m), (uint32_t)r);
    s_cat(m, sizeof(m), " reativado (flag 0 -> 1) @ offset ");
    num_cat(m, sizeof(m), base);
    s_cat(m, sizeof(m), ". Confira no DECODE e SALVAR.");
    Set_Status(m);

    g_mode = MODE_DECODE;
    Render_View();
}

/* ============================================================================
   [16] GRAVAR DIRETO — write-through (do HEXVIEW)
   
   Escreve UM byte no disco via sys_fat_write_at. E o unico caminho de
   edicao em modo PARCIAL, e serve tambem em modo normal para quem quer
   gravar na hora sem passar pelo buffer.
   
   Guardas: exige .BAK, exige dois cliques, mostra o valor antigo antes.
   Nao ha desfazer alem do RESTAURAR .BAK.
============================================================================ */

static void Op_Gravar_Direto(void) {
    if (!g_fname[0] || g_file_size == 0) { Set_Status("Abra um arquivo antes."); return; }

    uint32_t off = parse_off(edit_text(EditOff));
    if (off >= g_file_size) { Set_Status("Offset fora do arquivo."); return; }

    const char* vb = edit_text(EditByte);
    if (!vb[0]) { Set_Status("Digite o valor hex (ex: 42)."); return; }
    int a = hexval(vb[0]);
    int b = vb[1] ? hexval(vb[1]) : -1;
    if (a < 0 || (vb[1] && b < 0)) { Set_Status("Valor hex invalido."); return; }
    uint8_t val = (uint8_t)(vb[1] ? ((a << 4) | b) : a);

    if (!g_backup_feito) {
        Set_Status("BLOQUEADO: clique BACKUP .BAK antes de GRAVAR DIRETO.");
        view_clear();
        add_line("=== GRAVAR DIRETO BLOQUEADO ===");
        add_line("");
        add_line("GRAVAR DIRETO escreve no disco NA HORA. Nao ha buffer");
        add_line("intermediario nem desfazer: o unico caminho de volta e");
        add_line("RESTAURAR .BAK.");
        add_line("");
        add_line("Clique BACKUP .BAK e depois GRAVAR DIRETO.");
        Flush_Grafico_Janela();
        return;
    }

    /* le o valor atual para mostrar na confirmacao */
    uint8_t antigo = 0;
    bool tem_antigo = false;
    if (Garantir_Faixa(off, 1)) {
        tem_antigo = Byte_Abs(off, &antigo);
    } else {
        uint8_t tmp = 0;
        int rc = sys_fat_read_at(g_fname, &tmp, 1, off);
        if (rc == 0 || rc == 1) { antigo = tmp; tem_antigo = true; }
    }

    /* segundo clique no MESMO alvo confirma */
    if (direto_armado && direto_off == off && direto_val == val) {
        direto_armado = false;

        if (sys_fat_write_at(g_fname, &val, 1, off) != 0) {
            Set_Status("ERRO: falha ao gravar o byte no disco.");
            Flush_Grafico_Janela();
            return;
        }

        /* sincroniza o buffer se o byte estiver na janela */
        if (off >= g_win_off && (off - g_win_off) < g_size) {
            g_buf[off - g_win_off] = val;
        } else {
            Carregar_Janela(g_win_off);
        }

        char m[MSG_LEN], h[8], h2[4];
        hex6(off, h);
        s_copy(m, sizeof(m), "GRAVADO no disco: 0x");
        s_cat(m, sizeof(m), h);
        s_cat(m, sizeof(m), " = ");
        hex2(val, h2); s_cat(m, sizeof(m), h2);
        if (tem_antigo) {
            s_cat(m, sizeof(m), " (era ");
            hex2(antigo, h2); s_cat(m, sizeof(m), h2);
            s_cat(m, sizeof(m), ")");
        }
        Set_Status(m);
        Atualizar_Info();
        g_mode = MODE_HEX;
        g_page = off & ~15u;
        Render_View();
        return;
    }

    /* primeiro clique: arma */
    direto_armado = true;
    direto_off = off;
    direto_val = val;

    view_clear();
    add_line("=== GRAVAR DIRETO ARMADO ===");
    add_line("");
    char m[MSG_LEN], h[8], h2[4];
    hex6(off, h);
    s_copy(m, sizeof(m), "arquivo: ");
    s_cat(m, sizeof(m), g_fname);
    add_line(m);
    s_copy(m, sizeof(m), "offset:  0x");
    s_cat(m, sizeof(m), h);
    s_cat(m, sizeof(m), "  (decimal ");
    num_cat(m, sizeof(m), off);
    s_cat(m, sizeof(m), ")");
    add_line(m);
    s_copy(m, sizeof(m), "valor:   ");
    hex2(val, h2); s_cat(m, sizeof(m), h2);
    if (tem_antigo) {
        s_cat(m, sizeof(m), "  (atual: ");
        hex2(antigo, h2); s_cat(m, sizeof(m), h2);
        s_cat(m, sizeof(m), ")");
    }
    add_line(m);
    add_line("");
    add_line("Escreve NO DISCO imediatamente, sem buffer intermediario.");
    add_line("Nao ha desfazer: a volta e RESTAURAR .BAK.");
    add_line("");
    add_line(">>> Clique GRAVAR DIRETO de novo para CONFIRMAR, ou ESC. <<<");
    Set_Status("CONFIRMAR gravacao direta");
    Flush_Grafico_Janela();
}

static void Cancelar_Direto(void) {
    if (!direto_armado) return;
    direto_armado = false;
    Set_Status("gravacao direta cancelada");
    Render_View();
}

/* ============================================================================
   [17] ARQUIVO: SALVAR / BACKUP / RESTAURAR
============================================================================ */

static void Op_Salvar(void) {
    if (Bloqueia_Parcial("SALVAR ARQ")) return;
    if (!g_size || !g_fname[0]) { Set_Status("Nada para salvar."); return; }
    if (!g_dirty) { Set_Status("Buffer sem alteracoes."); return; }

    if (!g_backup_feito) {
        Set_Status("BLOQUEADO: clique BACKUP .BAK antes de SALVAR.");
        view_clear();
        add_line("=== SALVAR BLOQUEADO ===");
        add_line("");
        add_line("Este app grava SOBRE o arquivo original. Se a correcao");
        add_line("estiver errada, sem backup nao ha como voltar.");
        add_line("");
        add_line("Clique BACKUP .BAK (cria uma copia) e depois SALVAR.");
        add_line("O backup tambem libera o RESTAURAR .BAK.");
        Flush_Grafico_Janela();
        return;
    }

    /* em modo normal a janela cobre o arquivo inteiro: pode gravar tudo */
    if (g_win_off != 0 || g_size != g_file_size) {
        Set_Status("Janela nao cobre o arquivo inteiro - use GRAVAR DIRETO.");
        return;
    }

    if (sys_fat_write(g_fname, g_buf, g_size) == 0) {
        g_dirty = false;
        Atualizar_Info();
        Set_Status("Arquivo SALVO com as correcoes.");
    } else {
        Set_Status("ERRO: falha ao gravar no disco.");
    }
    Render_View();
}

static void Op_Backup(void) {
    if (!g_fname[0]) { Set_Status("Abra um arquivo antes."); return; }

    char bak[80];
    Nome_Backup(bak, sizeof(bak));
    if (!bak[0]) { Set_Status("Nome de backup invalido."); return; }

    if (sys_fat_copy(g_fname, bak) == 0) {
        g_backup_feito = true;
        Atualizar_Info();
        char m[MSG_LEN];
        s_copy(m, sizeof(m), "Backup criado: ");
        s_cat(m, sizeof(m), bak);
        s_cat(m, sizeof(m), " - gravacao liberada.");
        Set_Status(m);
    } else {
        Set_Status("Falha ao criar o backup.");
    }
    Flush_Grafico_Janela();
}

static void Op_Restaurar(void) {
    if (!g_fname[0]) { Set_Status("Abra um arquivo antes."); return; }

    char bak[80];
    Nome_Backup(bak, sizeof(bak));

    file_info_t fi;
    if (sys_fat_stat(bak, &fi) != 0) { Set_Status("Backup .BAK nao encontrado."); return; }
    if (sys_fat_copy(bak, g_fname) != 0) { Set_Status("ERRO: falha ao restaurar."); return; }

    uint32_t pg = g_page;
    int modo = g_mode;
    Abrir(g_fname);
    g_page = pg;
    g_mode = modo;
    Render_View();

    char m[MSG_LEN];
    s_copy(m, sizeof(m), "RESTAURADO a partir de ");
    s_cat(m, sizeof(m), bak);
    Set_Status(m);
}

/* ============================================================================
   [18] NAVEGACAO / BUSCA
============================================================================ */

static void Op_Ir(void) {
    if (!g_file_size) { Set_Status("Abra um arquivo antes."); return; }
    uint32_t o = parse_off(edit_text(EditOff));
    if (o >= g_file_size) o = 0;
    g_page = o & ~15u;
    g_mode = MODE_HEX;
    Render_View();
}

static void Op_Volta(void) {
    if (!g_file_size) return;
    g_mode = MODE_HEX;
    g_page = (g_page >= PAGE_BYTES) ? (g_page - PAGE_BYTES) : 0;
    Render_View();
}

static void Op_Avanca(void) {
    if (!g_file_size) return;
    g_mode = MODE_HEX;
    if (g_page + PAGE_BYTES < g_file_size) {
        g_page += PAGE_BYTES;
        Render_View();
    } else {
        Set_Status("Fim do arquivo.");
    }
}

static void Op_Busca(void) {
    if (!g_file_size) { Set_Status("Abra um arquivo antes."); return; }

    const char* q = edit_text(EditBusca);
    if (!q[0]) { Set_Status("Digite texto ou h:4C4246."); return; }

    uint8_t nd[64];
    int nlen = 0;

    if ((q[0] == 'h' || q[0] == 'H') && q[1] == ':') {
        const char* p = q + 2;
        while (p[0] && p[1] && nlen < 64) {
            int a = hexval(p[0]), b = hexval(p[1]);
            if (a < 0 || b < 0) break;
            nd[nlen++] = (uint8_t)((a << 4) | b);
            p += 2;
        }
        if (!nlen) { Set_Status("Padrao hex invalido."); return; }
    } else {
        while (q[nlen] && nlen < 64) { nd[nlen] = (uint8_t)q[nlen]; nlen++; }
    }

    /* varre o arquivo por janelas, com sobreposicao para nao perder
       ocorrencia que atravesse a borda */
    uint32_t step = HV_MAX - (uint32_t)nlen;
    if (step == 0) step = 1;

    for (int volta = 0; volta < 2; volta++) {
        uint32_t ini = (volta == 0) ? g_page : 0;
        uint32_t fim = (volta == 0) ? g_file_size : g_page;

        for (uint32_t base = ini; base < fim; base += step) {
            if (!Carregar_Janela(base)) break;
            uint32_t limite = g_size;
            if ((uint32_t)nlen > limite) break;
            uint32_t ate = limite - (uint32_t)nlen;
            /* nao passar do fim pedido nesta volta */
            if (g_win_off + ate > fim) {
                if (fim <= g_win_off) break;
                uint32_t cap = fim - g_win_off;
                if ((uint32_t)nlen > cap) break;
                ate = cap - (uint32_t)nlen;
            }
            for (uint32_t i = 0; i <= ate; i++) {
                if (memcmp(g_buf + i, nd, (uint32_t)nlen) == 0) {
                    uint32_t abs = g_win_off + i;
                    g_mode = MODE_HEX;
                    g_page = abs & ~15u;
                    char m[MSG_LEN], h[8];
                    hex6(abs, h);
                    s_copy(m, sizeof(m), "achado em 0x");
                    s_cat(m, sizeof(m), h);
                    s_cat(m, sizeof(m), " (decimal ");
                    num_cat(m, sizeof(m), abs);
                    s_cat(m, sizeof(m), ")");
                    Set_Status(m);
                    Render_View();
                    return;
                }
            }
            if (g_win_off + g_size >= g_file_size) break;
        }
    }
    Set_Status("Padrao nao encontrado no arquivo.");
}

/* ============================================================================
   [19] GERAR VALORES DE TESTE
============================================================================ */

static int g_teste_n = 0;

static void Op_Gerar_Teste(void) {
    const char* banco = ComboBanco ? GUI_ComboBoxEx_GetText(ComboBanco) : "";
    const char* tabela = edit_text(EditTabela);

    if (!banco || !banco[0] || !tabela[0]) {
        Set_Status("Informe banco (combo) e tabela.");
        return;
    }

    static char raw[1024];
    if (sys_banco_list_fields((char*)banco, (char*)tabela, raw, sizeof(raw)) != BCO_OK) {
        Set_Status("Tabela nao encontrada pela syscall.");
        return;
    }

    g_teste_n++;
    char valores[512];
    valores[0] = '\0';

    static char work[1024];
    s_copy(work, sizeof(work), raw);

    char* p = work;
    while (p && *p) {
        char* bar = strchr(p, '|');
        if (bar) *bar = '\0';
        while (*p == ' ') p++;

        if (*p) {
            char* dois = strchr(p, ':');
            if (dois) {
                char* tipo = dois + 1;
                char* d2 = strchr(tipo, ':');
                if (d2) *d2 = '\0';

                bool pk = false, ai = false;
                char* flag = d2 ? d2 + 1 : NULL;
                while (flag && *flag) {
                    char* d3 = strchr(flag, ':');
                    if (d3) *d3 = '\0';
                    if (strcmp(flag, "PK") == 0) pk = true;
                    else if (strcmp(flag, "AI") == 0) ai = true;
                    flag = d3 ? d3 + 1 : NULL;
                }

                char val[40];
                if (pk && ai) {
                    s_copy(val, sizeof(val), "0");
                } else if (tipo[0] == 'I' || tipo[0] == 'i') {
                    val[0] = '\0';
                    num_cat(val, sizeof(val), (uint32_t)(100 + g_teste_n));
                } else {
                    s_copy(val, sizeof(val), "TESTE");
                    num_cat(val, sizeof(val), (uint32_t)g_teste_n);
                }

                if (valores[0]) s_cat(valores, sizeof(valores), "|");
                s_cat(valores, sizeof(valores), val);
            }
        }
        p = bar ? bar + 1 : NULL;
    }

    view_clear();
    add_line("=== VALORES DE TESTE GERADOS ===");
    add_line("");
    add_line("Copie a linha abaixo (arraste + Ctrl+C) e cole no campo");
    add_line("Valores do agenda.elf ou banco_studio.elf, depois INSERT.");
    add_line("");
    add_line(valores);
    add_line("");
    char m[MSG_LEN];
    s_copy(m, sizeof(m), "gerado #");
    num_cat(m, sizeof(m), (uint32_t)g_teste_n);
    s_cat(m, sizeof(m), " pelo esquema de ");
    s_cat(m, sizeof(m), banco);
    s_cat(m, sizeof(m), ".");
    s_cat(m, sizeof(m), tabela);
    add_line(m);

    Set_Status("valores de teste gerados - copie do painel");
    Flush_Grafico_Janela();
}

/* ============================================================================
   [20] DETECTAR BANCOS
============================================================================ */

static void Detectar_Bancos(void) {
    if (!ComboBanco) return;
    sys_fat_chdir("/");

    char nome[64]; file_info_t fi;
    int idx = 0, achados = 0;
    while (idx < 2048 && sys_fat_readdir(idx, nome, &fi) == 1) {
        idx++;
        if (fi.attributes & 0x10) continue;
        int L = (int)strlen(nome);
        if (L < 5 || strcmp(nome + L - 4, ".CAT") != 0) continue;
        if (achados >= 8) break;

        char base[16];
        int nb = L - 4;
        if (nb > 15) nb = 15;
        for (int i = 0; i < nb; i++) base[i] = nome[i];
        base[nb] = '\0';
        GUI_ComboBoxEx_AddItem(ComboBanco, base);
        achados++;
    }
    sys_fat_chdir("/");
    if (achados > 0) GUI_ComboBoxEx_SetIndex(ComboBanco, 0);
}

/* ============================================================================
   [21] CALLBACKS
============================================================================ */

static void OnAbrir(void* s)     { (void)s; Abrir(edit_text(EditArq)); }
static void OnReler(void* s)     { (void)s; if (g_fname[0]) Abrir(g_fname); else Set_Status("Nada para reler."); }
static void OnSalvar(void* s)    { (void)s; Op_Salvar(); }
static void OnBackup(void* s)    { (void)s; Op_Backup(); }
static void OnRestaurar(void* s) { (void)s; Op_Restaurar(); }

static void OnHex(void* s)     { (void)s; g_mode = MODE_HEX;    Render_View(); }
static void OnDecode(void* s)  { (void)s; g_mode = MODE_DECODE; Render_View(); }
static void OnDiag(void* s)    { (void)s; g_mode = MODE_DIAG;   Render_View(); }
static void OnInteg(void* s)   { (void)s; g_mode = MODE_INTEG;  Render_View(); }
static void OnCruzado(void* s) { (void)s; g_mode = MODE_CRUZ;   Render_View(); }
static void OnFixMag(void* s)  { (void)s; Op_Fix_Magic(); }
static void OnFixHdr(void* s)  { (void)s; Op_Fix_Header(); }
static void OnLimpar(void* s)  { (void)s; view_clear(); Set_Status("painel limpo"); Flush_Grafico_Janela(); }

static void OnAlterar(void* s) { (void)s; Op_Alterar_Byte(); }
static void OnDireto(void* s)  { (void)s; Op_Gravar_Direto(); }
static void OnIr(void* s)      { (void)s; Op_Ir(); }
static void OnVolta(void* s)   { (void)s; Op_Volta(); }
static void OnAvanca(void* s)  { (void)s; Op_Avanca(); }
static void OnBusca(void* s)   { (void)s; Op_Busca(); }

static void OnUndelete(void* s){ (void)s; Op_Undelete(); }
static void OnGerar(void* s)   { (void)s; Op_Gerar_Teste(); }
static void OnComboNoop(void* s) { (void)s; }

/* ============================================================================
   [22] TECLADO
============================================================================ */

static bool Handle_App_Key(char key) {
    if (key == 0) return false;
    unsigned char k = (unsigned char)key;

    if (k == K_ESC) {
        if (direto_armado) { Cancelar_Direto(); return true; }
        return false;   /* deixa a SDK fechar popup de combo */
    }
    if (k == K_F5) { if (g_fname[0]) Abrir(g_fname); return true; }

    bool no_texto = (MyApp.ActiveFocus == EditArq   || MyApp.ActiveFocus == EditOff ||
                     MyApp.ActiveFocus == EditByte  || MyApp.ActiveFocus == EditBusca ||
                     MyApp.ActiveFocus == EditReg   || MyApp.ActiveFocus == EditTabela ||
                     MyApp.ActiveFocus == ViewMemo);
    if (!no_texto) {
        if (k == K_PGUP || k == K_LEFT)  { Op_Volta();  return true; }
        if (k == K_PGDN || k == K_RIGHT) { Op_Avanca(); return true; }
    }

    if (k == 13 || k == 10) {
        if (MyApp.ActiveFocus == EditArq)   { Abrir(edit_text(EditArq)); return true; }
        if (MyApp.ActiveFocus == EditBusca) { Op_Busca();   return true; }
        if (MyApp.ActiveFocus == EditOff)   { Op_Ir();      return true; }
        if (MyApp.ActiveFocus == EditByte)  { Op_Alterar_Byte(); return true; }
        if (MyApp.ActiveFocus == EditReg)   { Op_Undelete(); return true; }
        if (MyApp.ActiveFocus == ViewMemo)  return false;
    }
    return false;
}

/* ============================================================================
   [23] FEEDBACK DOS BOTOES
============================================================================ */

static TGUIControl* Botoes[24];
static int n_botoes = 0;

static void Reg(TGUIControl* b) { if (b && n_botoes < 24) Botoes[n_botoes++] = b; }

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
   [24] LAYOUT
============================================================================ */

static void Criar_Layout(void) {
    char t[64];

    /* Linha 1: arquivo */
    s_copy(t, sizeof(t), CP("Arquivo:"));
    GUI_CreateLabel(&MyApp, 10, FY_FILE_LBL, t);
    EditArq = GUI_CreateEdit(&MyApp, 75, FY_FILE, 230, 25, "CADA0001.TBL", NULL);

    s_copy(t, sizeof(t), CP("ABRIR"));
    BtnAbrir = GUI_CreateButton(&MyApp, 315, FY_FILE, BTN_W("ABRIR"), 25, t, OnAbrir);
    s_copy(t, sizeof(t), CP("RELER"));
    BtnReler = GUI_CreateButton(&MyApp, 380, FY_FILE, BTN_W("RELER"), 25, t, OnReler);
    s_copy(t, sizeof(t), CP("BACKUP .BAK"));
    BtnBackup = GUI_CreateButton(&MyApp, 445, FY_FILE, BTN_W("BACKUP .BAK"), 25, t, OnBackup);
    s_copy(t, sizeof(t), CP("SALVAR ARQ"));
    BtnSalvar = GUI_CreateButton(&MyApp, 570, FY_FILE, BTN_W("SALVAR ARQ"), 25, t, OnSalvar);
    s_copy(t, sizeof(t), CP("RESTAURAR .BAK"));
    BtnRestaurar = GUI_CreateButton(&MyApp, 695, FY_FILE, BTN_W("RESTAURAR .BAK"), 25, t, OnRestaurar);

    /* Linha 2: modos + correcoes */
    s_copy(t, sizeof(t), CP("HEX"));
    BtnHex = GUI_CreateButton(&MyApp, 10, FY_ACT1, BTN_W("HEX"), 25, t, OnHex);
    s_copy(t, sizeof(t), CP("DECODE"));
    BtnDecode = GUI_CreateButton(&MyApp, 55, FY_ACT1, BTN_W("DECODE"), 25, t, OnDecode);
    s_copy(t, sizeof(t), CP("DIAGNOSTICO"));
    BtnDiag = GUI_CreateButton(&MyApp, 130, FY_ACT1, BTN_W("DIAGNOSTICO"), 25, t, OnDiag);
    s_copy(t, sizeof(t), CP("INTEGRIDADE"));
    BtnInteg = GUI_CreateButton(&MyApp, 255, FY_ACT1, BTN_W("INTEGRIDADE"), 25, t, OnInteg);
    s_copy(t, sizeof(t), CP("CRUZADO"));
    BtnCruzado = GUI_CreateButton(&MyApp, 380, FY_ACT1, BTN_W("CRUZADO"), 25, t, OnCruzado);
    s_copy(t, sizeof(t), CP("FIX MAGIC"));
    BtnFixMag = GUI_CreateButton(&MyApp, 465, FY_ACT1, BTN_W("FIX MAGIC"), 25, t, OnFixMag);
    s_copy(t, sizeof(t), CP("FIX HEADER"));
    BtnFixHdr = GUI_CreateButton(&MyApp, 570, FY_ACT1, BTN_W("FIX HEADER"), 25, t, OnFixHdr);
    s_copy(t, sizeof(t), CP("LIMPAR"));
    BtnLimpar = GUI_CreateButton(&MyApp, 685, FY_ACT1, BTN_W("LIMPAR"), 25, t, OnLimpar);

    /* Linha 3: navegacao + busca + undelete + gerar */
    s_copy(t, sizeof(t), CP("<< VOLTAR"));
    BtnVolta = GUI_CreateButton(&MyApp, 10, FY_ACT2, BTN_W("<< VOLTAR"), 25, t, OnVolta);
    s_copy(t, sizeof(t), CP("AVANCAR >>"));
    BtnAvanca = GUI_CreateButton(&MyApp, 115, FY_ACT2, BTN_W("AVANCAR >>"), 25, t, OnAvanca);
    EditBusca = GUI_CreateEdit(&MyApp, 230, FY_ACT2, 170, 25, "", NULL);
    s_copy(t, sizeof(t), CP("ACHAR"));
    BtnBusca = GUI_CreateButton(&MyApp, 410, FY_ACT2, BTN_W("ACHAR"), 25, t, OnBusca);

    s_copy(t, sizeof(t), CP("REG:"));
    GUI_CreateLabel(&MyApp, 485, FY_ACT2 + 4, t);
    EditReg = GUI_CreateEdit(&MyApp, 525, FY_ACT2, 50, 25, "0", NULL);
    s_copy(t, sizeof(t), CP("UNDELETE"));
    BtnUndelete = GUI_CreateButton(&MyApp, 585, FY_ACT2, BTN_W("UNDELETE"), 25, t, OnUndelete);
    s_copy(t, sizeof(t), CP("GERAR TESTE"));
    BtnGerar = GUI_CreateButton(&MyApp, 685, FY_ACT2, BTN_W("GERAR TESTE"), 25, t, OnGerar);

    /* Linha 4: cirurgia de byte.
       ALTERAR BYTE = buffer (modo normal)
       GRAVAR DIRETO = disco na hora (funciona em qualquer modo) */
    s_copy(t, sizeof(t), CP("Offset:"));
    GUI_CreateLabel(&MyApp, 10, FY_EDIT_LBL, t);
    EditOff = GUI_CreateEdit(&MyApp, 70, FY_EDIT, 80, 25, "0", NULL);
    s_copy(t, sizeof(t), CP("IR"));
    BtnIr = GUI_CreateButton(&MyApp, 160, FY_EDIT, BTN_W("IR"), 25, t, OnIr);

    s_copy(t, sizeof(t), CP("Valor hex:"));
    GUI_CreateLabel(&MyApp, 200, FY_EDIT_LBL, t);
    EditByte = GUI_CreateEdit(&MyApp, 290, FY_EDIT, 60, 25, "42", NULL);
    s_copy(t, sizeof(t), CP("ALTERAR BYTE"));
    BtnAlterar = GUI_CreateButton(&MyApp, 360, FY_EDIT, BTN_W("ALTERAR BYTE"), 25, t, OnAlterar);
    s_copy(t, sizeof(t), CP("GRAVAR DIRETO"));
    BtnDireto = GUI_CreateButton(&MyApp, 500, FY_EDIT, BTN_W("GRAVAR DIRETO"), 25, t, OnDireto);

    /* Banco/tabela para o CRUZADO e o GERAR TESTE.
       Deslocados para a direita e um pouco abaixo, para o combo nao
       abrir sobre nenhum botao. */
    s_copy(t, sizeof(t), CP("Banco:"));
    GUI_CreateLabel(&MyApp, 650, FY_EDIT_LBL, t);
    ComboBanco = GUI_CreateComboBoxEx(&MyApp, 705, FY_EDIT, 90, 22, OnComboNoop);
    s_copy(t, sizeof(t), CP("Tabela:"));
    GUI_CreateLabel(&MyApp, 800, FY_EDIT_LBL, t);
    EditTabela = GUI_CreateEdit(&MyApp, 800, FY_EDIT, 90, 25, "CLIENTES", NULL);
    // EditTabela = GUI_CreateEdit(&MyApp, 800, FY_EDIT + 26, 90, 25, "CLIENTES", NULL);

    /* Info + painel + status */
    s_copy(t, sizeof(t), CP("(nenhum arquivo aberto)"));
    LblInfo = GUI_CreateLabel(&MyApp, 10, FY_INFO, t);

    ViewMemo = GUI_CreateMemo(&MyApp, 10, FY_VIEW, 880, 372);
    if (ViewMemo && ViewMemo->KernelHandle)
        gui_set_prop((void*)ViewMemo->KernelHandle, PROP_COLOR, COR_BRANCO);

    s_copy(t, sizeof(t), CP("Pronto."));
    LblStatus = GUI_CreateLabel(&MyApp, 10, FY_STAT, t);

    Reg(BtnAbrir); Reg(BtnReler); Reg(BtnBackup); Reg(BtnSalvar); Reg(BtnRestaurar);
    Reg(BtnHex); Reg(BtnDecode); Reg(BtnDiag); Reg(BtnInteg); Reg(BtnCruzado);
    Reg(BtnFixMag); Reg(BtnFixHdr); Reg(BtnLimpar);
    Reg(BtnVolta); Reg(BtnAvanca); Reg(BtnBusca); Reg(BtnUndelete); Reg(BtnGerar);
    Reg(BtnIr); Reg(BtnAlterar); Reg(BtnDireto);
}

/* ============================================================================
   [25] MAIN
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
    Detectar_Bancos();

    add_line("LBF Banco Fix v1.1 - recuperacao de baixo nivel.");
    add_line("");
    add_line("FLUXO (arquivo ate 32 KB, modo NORMAL):");
    add_line("  1. ABRIR o arquivo (.TBL ou .CAT)");
    add_line("  2. DIAGNOSTICO -> veja o que esta errado");
    add_line("  3. BACKUP .BAK -> obrigatorio antes de gravar");
    add_line("  4. FIX MAGIC / FIX HEADER / ALTERAR BYTE (mexem no buffer)");
    add_line("  5. INTEGRIDADE -> confira o conteudo");
    add_line("  6. SALVAR ARQ");
    add_line("  7. Se piorou: RESTAURAR .BAK");
    add_line("");
    add_line("ARQUIVO MAIOR (modo PARCIAL):");
    add_line("  A janela desliza: HEX/DECODE/DIAG/INTEGRIDADE cobrem tudo.");
    add_line("  SALVAR e FIX bloqueados. Edite com GRAVAR DIRETO, que");
    add_line("  escreve um byte no disco na hora, em qualquer offset.");
    add_line("");
    add_line("OUTRAS FERRAMENTAS:");
    add_line("  DECODE      -> registros vivos E deletados");
    add_line("  UNDELETE    -> reativa registro removido (informe o REG)");
    add_line("  CRUZADO     -> disco vs syscall (prova a ABI)");
    add_line("  GERAR TESTE -> valores pelo esquema, para copiar");
    add_line("");

    Set_Status("pronto - abra um arquivo");
    Atualizar_Info();

    if (EditArq && EditArq->KernelHandle) {
        MyApp.ActiveFocus = EditArq;
        g_focused_control = (void*)EditArq->KernelHandle;
        gui_set_prop((void*)EditArq->KernelHandle, PROP_SET_FOCUS, 1);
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

    sys_exit();
    return 0;
}
