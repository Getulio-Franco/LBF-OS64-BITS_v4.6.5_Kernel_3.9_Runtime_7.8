/* ============================================================================
   LBF BROWSER v7.1 - Navegador experimental do LBF-OS64BITS
   Ring 3 nativo, sem libc. Pilha de rede propria + TLS 1.3 via syscall.

   Correcoes v7.1 (compilacao):
   - case 0xA0 duplicado no pack_cp: removida a segunda ocorrencia.
   - Maiusculos acentuados (Á Í Ó Ú Â Ê Î Ô Û À È Ì Ò Ù) mapeavam para bytes
     que na codepage da fonte sao simbolos de caixa/linha. Agora caem para
     a letra sem acento, que e legivel. A fonte 8x8 nao tem esses glifos.

   Correcoes v7.0 (bugs reais da v6.6):
   (1) BUFFER OVERFLOW em resolve_url(): href[160] + g_host[128] em out[256].
   (2) Content-Length buscado no buffer INTEIRO: podia achar no body.
   (3) find_http_body pegava "\n\n" dentro de "\r\n\r\n" e cortava 1 byte cedo.
   (4) Faltava Accept: text/html — servidores mandavam JSON/erro.
   (5) <pre>, <textarea>, <head>, <noscript>, <iframe> nao eram filtrados.
   (6) Links relativos resolvidos so contra o host, quebrando subdiretorios.

   Recursos:
   - Historico com VOLTAR e AVANCAR
   - Cache de 4 paginas: voltar nao re-baixa
   - Favoritos persistentes em 0:/browser.bmk (HOME = primeiro favorito)
   - Progresso em KB/% durante download, botao PARAR cancela
   - Log retratil: mais espaco para a pagina
   - Enter=IR, F5=reler, Esc=parar, Backspace=voltar, PgUp/PgDn rola
   - Arrasto de selecao no EditURL e no Log
============================================================================ */
#include "Runtime_sdk/sdk/libgui.h"
#include "../system/graphics.h"
#include "../gui/wm.h"
#include "../system/string.h"
#include "../system/liblib.h"
#include "../system/sysutils.h"
#include "Runtime_sdk/components/TOS_IPC.h"

#include "net_user/net_utils.h"
#include "net_user/net_interface.h"
#include "net_user/net_poll.h"
#include "net_user/arp.h"
#include "net_user/ip.h"
#include "net_user/dhcp.h"
#include "net_user/dns.h"
#include "net_user/socket.h"
#include "Runtime_Net/sys_tls13/sys_tls13.h"

extern void events_process_mouse(int x, int y, int pressed, int button);
extern void* g_focused_control;

extern WebDoc* webdoc_create(void);
extern void    webdoc_destroy(WebDoc* doc);
extern void    webdoc_add_line(WebDoc* doc, const char* text, uint8_t style, int link_id, int img_slot);
extern int     webdoc_add_link(WebDoc* doc, const char* url);
extern int     webdoc_add_image(WebDoc* doc, const char* src);
extern void    webdoc_finalize(WebDoc* doc);
extern int     webimg_decode(const uint8_t* data, int len, uint32_t** out_px, int* out_w, int* out_h);

void gui_draw_form(TForm* form);
void gui_render_form(TForm* form);
void Flush_Grafico_Janela(void);
void Tratar_Fechamento_Software(void);
char Obter_Tecla_Entrada(void);

/* ============================================================================
   [1] CONFIGURACAO
============================================================================ */

#define APP_TITLE   "LBF Browser v7.1"

#define WIN_W       820
#define WIN_H       640

#define RX_CAP      (256 * 1024)
#define CHUNK_CAP   2048
#define URL_CAP     256
#define HOST_CAP    128
#define PATH_CAP    192

#define MAX_HISTORY  24
#define MAX_CACHE    4
#define MAX_BOOKMARK 12

#define K_UP        17
#define K_DOWN      18
#define K_LEFT      19
#define K_RIGHT     20
#define K_PGUP      23
#define K_PGDN      24
#define K_HOME      21
#define K_END       22
#define K_DELETE    127
#define K_ESC       27
#define K_F5        133

#define CLICK_COOLDOWN 8
#define CLICK_QUIET    3

/* Faixas verticais */
#define FY_URL      36
#define FY_NAV      70
#define FY_PAGE     104
#define PAGE_H_FULL 400
#define PAGE_H_LOG  280
#define FY_STATUS   510
#define FY_LOG      530
#define LOG_H       96

int my_app_slot = -1;
TGUIEnvironment MyApp;

/* --- Componentes --- */
static TGUIControl* EditURL    = NULL;
static TGUIControl* BtnGo      = NULL;
static TGUIControl* BtnBack    = NULL;
static TGUIControl* BtnFwd     = NULL;
static TGUIControl* BtnRefresh = NULL;
static TGUIControl* BtnStop    = NULL;
static TGUIControl* BtnSave    = NULL;
static TGUIControl* BtnBook    = NULL;
static TGUIControl* BtnLog     = NULL;
static TGUIControl* BtnHome    = NULL;
static TGUIControl* LblStatus  = NULL;
static TGUIControl* LblProg    = NULL;
static TGUIControl* WebPage    = NULL;
static TGUIControl* LogMemo    = NULL;

/* --- Buffers de rede --- */
static char g_rx[RX_CAP];
static char g_chunk[CHUNK_CAP];
static char g_host[HOST_CAP];
static char g_current_url[URL_CAP];

/* --- Documento atual --- */
static WebDoc* g_doc = NULL;
static char* g_body = NULL;
static int   g_body_len = 0;

/* --- Historico com posicao --- */
static char g_hist[MAX_HISTORY][URL_CAP];
static int  g_hist_count = 0;
static int  g_hist_pos   = -1;

/* --- Cache --- */
typedef struct {
    char  url[URL_CAP];
    char* body;
    int   len;
    int   status;
    bool  tls;
    char  host[HOST_CAP];
} CacheEntry;
static CacheEntry g_cache[MAX_CACHE];
static int g_cache_next = 0;

/* --- Favoritos --- */
static char g_book[MAX_BOOKMARK][URL_CAP];
static int  g_book_count = 0;

/* --- Rede --- */
static bool g_net_ready = false;
static uint32_t g_dns_server = 0x0302000A;

/* --- UI --- */
static bool g_log_visivel = true;
static bool g_cancelar = false;
static bool g_baixando = false;
static int  g_bytes_rx = 0;
static int  g_expected = 0;

static void Log_Str(const char* s);
static void Set_Status(const char* s);
static void load_url(const char* url_in, bool usar_cache);

/* ============================================================================
   [2] HELPERS BOUNDED
============================================================================ */

static void s_copy(char* out, size_t n, const char* in) {
    if (!out || n == 0) return;
    if (!in) in = "";
    size_t i = 0;
    while (in[i] && i < n - 1) { out[i] = in[i]; i++; }
    out[i] = '\0';
}

static void s_cat(char* out, size_t n, const char* in) {
    if (!out || n == 0 || !in) return;
    size_t used = strlen(out);
    if (used >= n - 1) return;
    size_t i = 0;
    while (in[i] && used < n - 1) out[used++] = in[i++];
    out[used] = '\0';
}

static const char* s_find(const char* hay, const char* needle) {
    if (!hay || !needle) return NULL;
    if (!*needle) return hay;
    for (; *hay; hay++) {
        const char* h = hay;
        const char* n = needle;
        while (*n && *h == *n) { h++; n++; }
        if (!*n) return hay;
    }
    return NULL;
}

static const char* s_find_ci_n(const char* hay, int limit, const char* needle) {
    if (!hay || !needle || limit <= 0) return NULL;
    int nl = (int)strlen(needle);
    if (nl == 0 || nl > limit) return hay;
    for (int i = 0; i <= limit - nl; i++) {
        int j = 0;
        while (j < nl) {
            char a = hay[i + j], b = needle[j];
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != b) break;
            j++;
        }
        if (j == nl) return hay + i;
    }
    return NULL;
}

static bool starts_ci(const char* s, const char* pre) {
    if (!s || !pre) return false;
    while (*pre) {
        char a = *s, b = *pre;
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b) return false;
        s++; pre++;
    }
    return true;
}

static void Label_SetText(TGUIControl* lbl, const char* text) {
    if (!lbl || !lbl->KernelHandle || !text) return;
    gui_set_prop((void*)lbl->KernelHandle, PROP_CAPTION, (uintptr_t)text);
}

static void Set_Status(const char* s) { Label_SetText(LblStatus, s); }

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

/* WebPage NAO entra: tem scroll proprio por clique */
static bool Clique_Em_Texto(int rx, int ry) {
    return dentro(EditURL, rx, ry) || dentro(LogMemo, rx, ry);
}

/* ============================================================================
   [3] LOG
============================================================================ */

static void Log_Str(const char* s) {
    if (!LogMemo || !s) return;
    GUI_Memo_AddStr(LogMemo, s);
}

static void Log_Line(const char* s) { Log_Str(s); Log_Str("\n"); }

static void Log_Num(const char* label, int v) {
    char b[128], n[16];
    IntToStr(v, n);
    b[0] = '\0';
    s_cat(b, sizeof(b), label);
    s_cat(b, sizeof(b), n);
    Log_Line(b);
}

/* ============================================================================
   [4] HTTP
============================================================================ */

/* [FIX] Prioriza CRLFCRLF: "\n\n" existe dentro dele e cortava 1 byte cedo */
static const char* find_body(const char* buf, int total) {
    if (!buf || total < 4) return NULL;
    for (int i = 0; i < total - 3; i++) {
        if (buf[i] == '\r' && buf[i+1] == '\n' &&
            buf[i+2] == '\r' && buf[i+3] == '\n') return buf + i + 4;
    }
    for (int i = 0; i < total - 1; i++) {
        if (buf[i] == '\n' && buf[i+1] == '\n') return buf + i + 2;
    }
    return NULL;
}

static int http_status(const char* buf, int total) {
    if (!buf || total < 12) return -1;
    if (!(buf[0]=='H' && buf[1]=='T' && buf[2]=='T' && buf[3]=='P')) return -1;
    int i = 0;
    while (i < total && buf[i] != ' ') i++;
    while (i < total && buf[i] == ' ') i++;
    int st = 0, dig = 0;
    while (i < total && buf[i] >= '0' && buf[i] <= '9' && dig < 3) {
        st = st * 10 + (buf[i] - '0'); i++; dig++;
    }
    return (dig == 3) ? st : -1;
}

/* [FIX] Busca SO na regiao de headers, com limite explicito */
static int header_int(const char* buf, int hdr_len, const char* nome, int defval) {
    const char* p = s_find_ci_n(buf, hdr_len, nome);
    if (!p) return defval;
    p += strlen(nome);
    while (*p == ' ' || *p == ':') p++;
    int v = 0, dig = 0;
    while (*p >= '0' && *p <= '9' && dig < 9) { v = v * 10 + (*p - '0'); p++; dig++; }
    return dig ? v : defval;
}

static bool header_has(const char* buf, int hdr_len, const char* nome) {
    return s_find_ci_n(buf, hdr_len, nome) != NULL;
}

static bool header_str(const char* buf, int hdr_len, const char* nome,
                       char* out, size_t out_n) {
    const char* p = s_find_ci_n(buf, hdr_len, nome);
    if (!p) return false;
    p += strlen(nome);
    while (*p == ' ' || *p == ':') p++;
    size_t i = 0;
    while (*p && *p != '\r' && *p != '\n' && i < out_n - 1) out[i++] = *p++;
    out[i] = '\0';
    return i > 0;
}

static uint32_t parse_ip(const char* s) {
    if (!s) return 0;
    uint32_t b[4] = {0};
    int idx = 0, val = 0;
    bool digit = false;
    while (*s) {
        if (*s >= '0' && *s <= '9') {
            val = val * 10 + (*s - '0');
            if (val > 255) return 0;
            digit = true;
        } else if (*s == '.') {
            if (!digit || idx >= 3) return 0;
            b[idx++] = val; val = 0; digit = false;
        } else return 0;
        s++;
    }
    if (!digit || idx != 3) return 0;
    b[3] = val;
    return b[0] | (b[1] << 8) | (b[2] << 16) | (b[3] << 24);
}

static bool parse_url(const char* url, char* host, size_t host_n,
                      char* path, size_t path_n, bool* tls, int* porta) {
    if (!url || !host || !path || !tls) return false;
    const char* p = url;
    *tls = false;
    if (porta) *porta = 0;

    if (starts_ci(p, "https://")) { p += 8; *tls = true; }
    else if (starts_ci(p, "http://")) { p += 7; }

    size_t hi = 0;
    while (*p && *p != '/' && *p != ':' && hi < host_n - 1) host[hi++] = *p++;
    host[hi] = '\0';

    if (*p == ':' && porta) {
        p++;
        int v = 0;
        while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; }
        *porta = v;
    }

    size_t pi = 0;
    if (*p == '/') { while (*p && pi < path_n - 1) path[pi++] = *p++; }
    else path[pi++] = '/';
    path[pi] = '\0';

    return hi > 0;
}

/* [FIX] Totalmente bounded + resolve relativo ao DIRETORIO da URL atual */
static void resolve_url(const char* href, char* out, size_t out_n) {
    if (!out || out_n == 0) return;
    out[0] = '\0';
    if (!href || !href[0]) { s_copy(out, out_n, g_current_url); return; }

    if (starts_ci(href, "http://") || starts_ci(href, "https://")) {
        s_copy(out, out_n, href);
        return;
    }

    if (href[0] == '/' && href[1] == '/') {
        s_copy(out, out_n, starts_ci(g_current_url, "https://") ? "https:" : "http:");
        s_cat(out, out_n, href);
        return;
    }

    if (href[0] == '#') { s_copy(out, out_n, g_current_url); return; }

    if (s_find(href, "mailto:") == href || s_find(href, "javascript:") == href ||
        s_find(href, "data:") == href || s_find(href, "tel:") == href) {
        out[0] = '\0';
        return;
    }

    if (href[0] == '/') {
        s_copy(out, out_n, g_host);
        s_cat(out, out_n, href);
        return;
    }

    char base[URL_CAP];
    s_copy(base, sizeof(base), g_current_url);
    char* ultima = NULL;
    for (char* q = base; *q; q++) if (*q == '/') ultima = q;
    if (ultima && ultima > base + 8) *(ultima + 1) = '\0';
    else { s_copy(base, sizeof(base), g_host); s_cat(base, sizeof(base), "/"); }

    s_copy(out, out_n, base);
    s_cat(out, out_n, href);
}

/* ============================================================================
   [5] DECHUNK & CODEPAGE
============================================================================ */

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static int dechunk(char* body, int len) {
    if (!body || len <= 0) return 0;
    int r = 0, w = 0;
    int guarda = 100000;
    while (r < len && guarda-- > 0) {
        int sz = 0;
        bool ok = false;
        while (r < len) {
            char c = body[r++];
            if (c == '\r') { if (r < len && body[r] == '\n') r++; ok = true; break; }
            if (c == '\n') { ok = true; break; }
            if (c == ';') { while (r < len && body[r] != '\n') r++; if (r < len) r++; ok = true; break; }
            int hv = hex_val(c);
            if (hv < 0) return w;
            sz = (sz << 4) | hv;
            if (sz > len) return w;
        }
        if (!ok || sz == 0) break;
        if (r + sz > len) sz = len - r;
        for (int i = 0; i < sz; i++) body[w++] = body[r++];
        if (r < len && body[r] == '\r') r++;
        if (r < len && body[r] == '\n') r++;
    }
    return w;
}

/* Unicode -> codepage da fonte 8x8.
   [FIX v7.1] Sem case duplicado. Maiusculos acentuados sem glifo na fonte
   caem para a letra ASCII, em vez de virar simbolo de caixa. */
static uint8_t pack_cp(uint32_t cp) {
    switch (cp) {
        /* --- cedilha --- */
        case 0xE7: return 0x87;
        case 0xC7: return 0x80;

        /* --- minusculos acentuados (existem na fonte) --- */
        case 0xE1: return 0xA0;   /* á */
        case 0xE9: return 0x82;   /* é */
        case 0xED: return 0xA1;   /* í */
        case 0xF3: return 0xA2;   /* ó */
        case 0xFA: return 0xA3;   /* ú */
        case 0xE2: return 0x83;   /* â */
        case 0xEA: return 0x88;   /* ê */
        case 0xEE: return 0x8C;   /* î */
        case 0xF4: return 0x93;   /* ô */
        case 0xFB: return 0x96;   /* û */
        case 0xE0: return 0x85;   /* à */
        case 0xE8: return 0x8A;   /* è */
        case 0xEC: return 0x8D;   /* ì */
        case 0xF2: return 0x95;   /* ò */
        case 0xF9: return 0x97;   /* ù */
        case 0xE3: return 0xE3;   /* ã */
        case 0xF5: return 0xF5;   /* õ */
        case 0xE4: return 0x84;   /* ä */
        case 0xEB: return 0x89;   /* ë */
        case 0xEF: return 0x8B;   /* ï */
        case 0xF6: return 0x94;   /* ö */
        case 0xFC: return 0x81;   /* ü */
        case 0xE5: return 0x86;   /* å */
        case 0xE6: return 0x91;   /* æ */
        case 0xF1: return 0xA4;   /* ñ */
        case 0xFF: return 0x98;   /* ÿ */

        /* --- maiusculos: so os que existem na fonte --- */
        case 0xC9: return 0x90;   /* É */
        case 0xC4: return 0x8E;   /* Ä */
        case 0xC5: return 0x8F;   /* Å */
        case 0xC6: return 0x92;   /* Æ */
        case 0xD6: return 0x99;   /* Ö */
        case 0xDC: return 0x9A;   /* Ü */
        case 0xD1: return 0xA5;   /* Ñ */
       // case 0xC7: return 0x80;   /* Ç (ja acima, mantido por clareza) */

        /* --- maiusculos SEM glifo: fallback ASCII legivel --- */
        case 0xC1: return 'A';    /* Á */
        case 0xCD: return 'I';    /* Í */
        case 0xD3: return 'O';    /* Ó */
        case 0xDA: return 'U';    /* Ú */
        case 0xC2: return 'A';    /* Â */
        case 0xCA: return 'E';    /* Ê */
        case 0xCE: return 'I';    /* Î */
        case 0xD4: return 'O';    /* Ô */
        case 0xDB: return 'U';    /* Û */
        case 0xC0: return 'A';    /* À */
        case 0xC8: return 'E';    /* È */
        case 0xCC: return 'I';    /* Ì */
        case 0xD2: return 'O';    /* Ò */
        case 0xD9: return 'U';    /* Ù */
        case 0xC3: return 'A';    /* Ã */
        case 0xD5: return 'O';    /* Õ */

        /* --- pontuacao e simbolos --- */
        case 0xBA: return 0xA7;   /* º */
        case 0xAA: return 0xA6;   /* ª */
        case 0xB0: return 0xF8;   /* ° */
        case 0xB1: return 0xF1;   /* ± */
        case 0xB2: return 0xFD;   /* ² */
        case 0xB3: return 0xFC;   /* ³ */
        case 0xB5: return 0xE6;   /* µ */
        case 0xB7: return 0xFA;   /* · */
        case 0xA7: return 0xF5;   /* § */
        case 0xAB: return 0xAE;   /* « */
        case 0xBB: return 0xAF;   /* » */
        case 0xAC: return 0xAA;   /* ¬ */
        case 0xA1: return 0xAD;   /* ¡ */
        case 0xBF: return 0xA8;   /* ¿ */
        case 0xA9: return 0xB8;   /* © */
        case 0xAE: return 0xA9;   /* ® */
        case 0xA0: return ' ';    /* NBSP -> espaco (UNICO case 0xA0) */

        /* --- Unicode alem de Latin-1 --- */
        case 0x2013: return '-';  /* en dash */
        case 0x2014: return '-';  /* em dash */
        case 0x2018: return '\'';
        case 0x2019: return '\'';
        case 0x201C: return '"';
        case 0x201D: return '"';
        case 0x2022: return 0x07; /* bullet */
        case 0x2026: return '.';  /* ellipsis */
        case 0x20AC: return 0xEE; /* euro */
        case 0x2122: return 'T';  /* trademark */

        default:
            if (cp < 0x80) return (uint8_t)cp;
            return '?';
    }
}

/* ============================================================================
   [6] BOOTSTRAP DE REDE
============================================================================ */

static bool net_bootstrap(void) {
    Log_Line("[NET] Bootstrap (ARP + DHCP)...");
    Flush_Grafico_Janela();

    uint8_t mac[6] = {0};
    if (sys_net_get_mac(mac) != 0) { Log_Line("[NET] ERRO: MAC indisponivel."); return false; }

    ip_set_config(MAKE_IP(10,0,2,15), MAKE_IP(255,255,255,0), MAKE_IP(10,0,2,2));
    arp_send_request(MAKE_IP(10,0,2,2));

    uint8_t gw_mac[6];
    for (int i = 0; i < 50; i++) {
        net_poll();
        if (arp_lookup(MAKE_IP(10,0,2,2), gw_mac)) break;
        sys_sleep(20);
    }

    dhcp_config_t cfg;
    if (dhcp_request_ip(mac, &cfg) == 0) {
        ip_set_config(cfg.ip, cfg.netmask, cfg.gateway);
        if (cfg.dns_server != 0) g_dns_server = cfg.dns_server;
        Log_Line("[NET] DHCP OK.");
    } else {
        Log_Line("[NET] DHCP falhou, usando IP fixo 10.0.2.15.");
    }
    return true;
}

/* ============================================================================
   [7] FETCH
============================================================================ */

static void Mostrar_Progresso(int bytes, int esperado) {
    char b[96], n[16];
    b[0] = '\0';
    s_cat(b, sizeof(b), "RX ");
    IntToStr(bytes / 1024, n); s_cat(b, sizeof(b), n);
    s_cat(b, sizeof(b), " KB");
    if (esperado > 0) {
        s_cat(b, sizeof(b), "/");
        IntToStr(esperado / 1024, n); s_cat(b, sizeof(b), n);
        s_cat(b, sizeof(b), "KB ");
        int pct = (int)((int64_t)bytes * 100 / esperado);
        if (pct > 100) pct = 100;
        IntToStr(pct, n); s_cat(b, sizeof(b), n);
        s_cat(b, sizeof(b), "%");
    }
    Label_SetText(LblProg, b);
}

static int net_fetch(const char* host, const char* path, bool is_tls, int porta) {
    g_bytes_rx = 0;
    g_expected = 0;
    g_cancelar = false;

    uint32_t ip = parse_ip(host);
    if (ip == 0) {
        Set_Status("Resolvendo DNS...");
        Flush_Grafico_Janela();
        ip = dns_resolve(host, g_dns_server);
        if (ip == 0) { Log_Line("[DNS] Falha ao resolver."); return -1; }
    }

    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) { Log_Line("[TCP] Sem socket."); return -2; }

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(porta > 0 ? porta : (is_tls ? 443 : 80));
    sa.sin_addr.s_addr = ip;

    Set_Status("Conectando...");
    Flush_Grafico_Janela();

    if (connect(fd, (struct sockaddr*)&sa, sizeof(sa)) < 0) {
        close(fd);
        Log_Line("[TCP] Connect falhou.");
        return -3;
    }

    int tls = 0;
    if (is_tls) {
        Set_Status("Handshake TLS 1.3...");
        Log_Line("[TLS] Iniciando handshake...");
        Flush_Grafico_Janela();
        tls = (int)tls13_syscall(SYS_TLS13_CONNECT, (uint64_t)fd, (uint64_t)host, 0, 0, 0, 0, 0);
        if (tls <= 0) {
            close(fd);
            Log_Line("[TLS] Handshake falhou.");
            return -4;
        }
        Log_Line("[TLS] Conexao segura estabelecida.");
    }

    /* [FIX] Accept: text/html — sem isso muitos servicos mandam JSON/erro */
    char req[768];
    req[0] = '\0';
    s_cat(req, sizeof(req), "GET ");
    s_cat(req, sizeof(req), path);
    s_cat(req, sizeof(req), " HTTP/1.1\r\nHost: ");
    s_cat(req, sizeof(req), host);
    s_cat(req, sizeof(req), "\r\nUser-Agent: LBF-Browser/7.1 (LBF-OS64)\r\n"
                            "Accept: text/html,text/plain,*/*;q=0.8\r\n"
                            "Accept-Language: pt-BR,pt;q=0.9,en;q=0.5\r\n"
                            "Accept-Encoding: identity\r\n"
                            "Connection: close\r\n\r\n");

    int rl = (int)strlen(req);
    if (is_tls) tls13_syscall(SYS_TLS13_WRITE, (uint64_t)tls, (uint64_t)req, rl, 0, 0, 0, 0);
    else send(fd, req, rl, 0);

    Set_Status("Baixando...");
    Flush_Grafico_Janela();

    int total = 0;
    int timeout = 400;
    int hdr_len = 0;
    bool hdr_ok = false;
    int prog_tick = 0;

    while (timeout > 0 && total < RX_CAP - 1) {
        if (g_cancelar) { Log_Line("[NET] Cancelado pelo usuario."); break; }

        int n;
        if (is_tls) n = (int)tls13_syscall(SYS_TLS13_READ, (uint64_t)tls, (uint64_t)g_chunk, CHUNK_CAP - 1, 0, 0, 0, 0);
        else n = recv(fd, g_chunk, CHUNK_CAP - 1, 0);

        if (n > 0) {
            if (total + n > RX_CAP - 1) n = RX_CAP - 1 - total;
            for (int i = 0; i < n; i++) g_rx[total + i] = g_chunk[i];
            total += n;
            g_rx[total] = '\0';
            g_bytes_rx = total;

            if (!hdr_ok) {
                const char* b = find_body(g_rx, total);
                if (b) {
                    hdr_ok = true;
                    hdr_len = (int)(b - g_rx);
                    int cl = header_int(g_rx, hdr_len, "Content-Length", -1);
                    if (cl > 0) g_expected = hdr_len + cl;
                }
            }

            if (++prog_tick >= 8) {
                prog_tick = 0;
                Mostrar_Progresso(total, g_expected);
                Flush_Grafico_Janela();
            }

            if (hdr_ok && g_expected > 0 && total >= g_expected) break;
            timeout = 200;
        } else if (n == 0) {
            break;   /* EOF: Connection: close */
        } else {
            sys_sleep(10);
            timeout--;
            if ((timeout % 20) == 0) {
                if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
                    IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
                    int rx = IPC_WINDOW_LIST[my_app_slot].local_click_x;
                    int ry = IPC_WINDOW_LIST[my_app_slot].local_click_y;
                    if (dentro(BtnStop, rx, ry)) g_cancelar = true;
                }
            }
        }
    }

    if (is_tls) tls13_syscall(SYS_TLS13_CLOSE, (uint64_t)tls, 0, 0, 0, 0, 0, 0);
    close(fd);

    g_rx[total] = '\0';
    Mostrar_Progresso(total, g_expected);
    return total;
}

static int fetch_any(const char* url, char* out_host, size_t host_n,
                     bool* out_tls, char* out_url, size_t url_n) {
    char cur[URL_CAP];
    s_copy(cur, sizeof(cur), url);

    for (int hop = 0; hop < 5; hop++) {
        char host[HOST_CAP], path[PATH_CAP];
        bool tls = false;
        int porta = 0;
        if (!parse_url(cur, host, sizeof(host), path, sizeof(path), &tls, &porta)) return -1;

        int total = net_fetch(host, path, tls, porta);
        if (total <= 0) return total;

        const char* b = find_body(g_rx, total);
        int hdr_len = b ? (int)(b - g_rx) : total;
        int st = http_status(g_rx, total);

        if (st == 301 || st == 302 || st == 303 || st == 307 || st == 308) {
            char loc[URL_CAP];
            if (header_str(g_rx, hdr_len, "Location", loc, sizeof(loc))) {
                char nova[URL_CAP];
                if (starts_ci(loc, "http://") || starts_ci(loc, "https://")) {
                    s_copy(nova, sizeof(nova), loc);
                } else {
                    char base[URL_CAP];
                    s_copy(base, sizeof(base), tls ? "https://" : "http://");
                    s_cat(base, sizeof(base), host);
                    if (loc[0] != '/') s_cat(base, sizeof(base), "/");
                    s_cat(base, sizeof(base), loc);
                    s_copy(nova, sizeof(nova), base);
                }
                Log_Str("[HTTP] Redirect -> ");
                Log_Line(nova);
                Flush_Grafico_Janela();
                s_copy(cur, sizeof(cur), nova);
                continue;
            }
        }

        if (out_host) {
            out_host[0] = '\0';
            s_cat(out_host, host_n, tls ? "https://" : "http://");
            s_cat(out_host, host_n, host);
        }
        if (out_tls) *out_tls = tls;
        if (out_url) s_copy(out_url, url_n, cur);
        return total;
    }
    Log_Line("[HTTP] Muitos redirects.");
    return -1;
}

/* ============================================================================
   [8] PARSER HTML
============================================================================ */

static void flush_cur(WebDoc* doc, char* cur, int* len, uint8_t style, int link_id) {
    while (*len > 0 && cur[*len - 1] == ' ') (*len)--;
    if (*len > 0) {
        cur[*len] = '\0';
        webdoc_add_line(doc, cur, style, link_id, -1);
    }
    *len = 0;
    cur[0] = '\0';
}

static bool tag_attr(const char* tag_start, const char* tag_end,
                     const char* attr, char* out, size_t out_n) {
    const char* p = s_find_ci_n(tag_start, (int)(tag_end - tag_start), attr);
    if (!p) return false;
    p += strlen(attr);
    while (*p == ' ' || *p == '=') p++;
    char q = 0;
    if (*p == '"' || *p == '\'') { q = *p; p++; }
    size_t i = 0;
    while (p < tag_end && *p && i < out_n - 1) {
        if (q && *p == q) break;
        if (!q && (*p == ' ' || *p == '\t' || *p == '>')) break;
        out[i++] = *p++;
    }
    out[i] = '\0';
    return i > 0;
}

static void html_to_webdoc(const char* html, int html_len, WebDoc* doc) {
    static char cur[192];
    int len = 0;
    const char* p = html;
    const char* fim = html + html_len;

    int skip_depth = 0;
    bool in_title = false;
    bool in_link = false, in_heading = false;
    int link_id = -1;

    char pend[8]; int npend = 0;

    while ((p < fim || npend > 0) && doc->lc < 512) {
        if (npend > 0) {
            char cb = pend[0];
            for (int i = 0; i < npend - 1; i++) pend[i] = pend[i + 1];
            npend--;
            if (len < (int)sizeof(cur) - 2) cur[len++] = cb;
            else flush_cur(doc, cur, &len,
                 in_link ? WEB_STYLE_LINK : (in_heading ? WEB_STYLE_TITLE : WEB_STYLE_TEXT), link_id);
            continue;
        }

        if (*p == '<') {
            if (p + 3 < fim && p[1]=='!' && p[2]=='-' && p[3]=='-') {
                const char* e = s_find(p, "-->");
                p = e ? (e + 3) : fim;
                continue;
            }
            if (p + 1 < fim && p[1] == '!') {
                while (p < fim && *p != '>') p++;
                if (p < fim) p++;
                continue;
            }

            const char* gt = p;
            while (gt < fim && *gt != '>') gt++;
            if (gt >= fim) break;

            if (starts_ci(p, "<script") || starts_ci(p, "<style") ||
                starts_ci(p, "<svg")    || starts_ci(p, "<head") ||
                starts_ci(p, "<noscript") || starts_ci(p, "<iframe") ||
                starts_ci(p, "<textarea") || starts_ci(p, "<pre")) {
                skip_depth++;
            }
            else if (starts_ci(p, "</script") || starts_ci(p, "</style") ||
                     starts_ci(p, "</svg")    || starts_ci(p, "</head") ||
                     starts_ci(p, "</noscript") || starts_ci(p, "</iframe") ||
                     starts_ci(p, "</textarea") || starts_ci(p, "</pre")) {
                if (skip_depth > 0) skip_depth--;
            }
            else if (starts_ci(p, "<title"))  in_title = true;
            else if (starts_ci(p, "</title")) in_title = false;
            else if (skip_depth == 0 && !in_title) {
                uint8_t st = in_link ? WEB_STYLE_LINK :
                             (in_heading ? WEB_STYLE_TITLE : WEB_STYLE_TEXT);

                if (starts_ci(p, "<br") || starts_ci(p, "<p") ||
                    starts_ci(p, "</p") || starts_ci(p, "</div") ||
                    starts_ci(p, "<div") || starts_ci(p, "<li") ||
                    starts_ci(p, "<tr") || starts_ci(p, "</tr") ||
                    starts_ci(p, "<hr") || starts_ci(p, "</li") ||
                    starts_ci(p, "<table") || starts_ci(p, "</table")) {
                    flush_cur(doc, cur, &len, st, link_id);
                }
                else if (starts_ci(p, "<h1") || starts_ci(p, "<h2") ||
                         starts_ci(p, "<h3") || starts_ci(p, "<h4")) {
                    flush_cur(doc, cur, &len, st, link_id);
                    in_heading = true;
                }
                else if (starts_ci(p, "</h1") || starts_ci(p, "</h2") ||
                         starts_ci(p, "</h3") || starts_ci(p, "</h4")) {
                    flush_cur(doc, cur, &len, WEB_STYLE_TITLE, -1);
                    in_heading = false;
                }
                else if (starts_ci(p, "<a")) {
                    flush_cur(doc, cur, &len, st, link_id);
                    char href[URL_CAP];
                    if (tag_attr(p, gt, "href", href, sizeof(href)) && doc->kc < 64) {
                        char full[URL_CAP];
                        resolve_url(href, full, sizeof(full));
                        if (full[0]) {
                            link_id = webdoc_add_link(doc, full);
                            in_link = (link_id >= 0);
                        }
                    }
                }
                else if (starts_ci(p, "</a")) {
                    flush_cur(doc, cur, &len, WEB_STYLE_LINK, link_id);
                    in_link = false; link_id = -1;
                }
                else if (starts_ci(p, "<img")) {
                    flush_cur(doc, cur, &len, st, link_id);
                    char src[URL_CAP];
                    if (tag_attr(p, gt, "src", src, sizeof(src)) && doc->ic < 8) {
                        int slot = webdoc_add_image(doc, src);
                        if (slot >= 0) {
                            char alt[96];
                            if (!tag_attr(p, gt, "alt", alt, sizeof(alt))) s_copy(alt, sizeof(alt), src);
                            char tmp[128];
                            tmp[0] = '\0';
                            s_cat(tmp, sizeof(tmp), "[IMG] ");
                            s_cat(tmp, sizeof(tmp), alt);
                            webdoc_add_line(doc, tmp, WEB_STYLE_IMG, -1, slot);
                        }
                    }
                }
            }

            p = gt + 1;
            continue;
        }

        if (skip_depth > 0 || in_title) { p++; continue; }

        char c = 0;
        if (*p == '&') {
            if      (starts_ci(p, "&amp;"))   { c = '&';  p += 5; }
            else if (starts_ci(p, "&lt;"))    { c = '<';  p += 4; }
            else if (starts_ci(p, "&gt;"))    { c = '>';  p += 4; }
            else if (starts_ci(p, "&quot;"))  { c = '"';  p += 6; }
            else if (starts_ci(p, "&apos;"))  { c = '\''; p += 6; }
            else if (starts_ci(p, "&#39;"))   { c = '\''; p += 5; }
            else if (starts_ci(p, "&nbsp;"))  { c = ' ';  p += 6; }
            else if (starts_ci(p, "&ccedil;")){ c = (char)0x87; p += 8; }
            else if (starts_ci(p, "&Ccedil;")){ c = (char)0x80; p += 8; }
            else if (starts_ci(p, "&aacute;")){ c = (char)0xA0; p += 8; }
            else if (starts_ci(p, "&eacute;")){ c = (char)0x82; p += 8; }
            else if (starts_ci(p, "&iacute;")){ c = (char)0xA1; p += 8; }
            else if (starts_ci(p, "&oacute;")){ c = (char)0xA2; p += 8; }
            else if (starts_ci(p, "&uacute;")){ c = (char)0xA3; p += 8; }
            else if (starts_ci(p, "&Aacute;")){ c = 'A'; p += 8; }
            else if (starts_ci(p, "&Eacute;")){ c = (char)0x90; p += 8; }
            else if (starts_ci(p, "&Iacute;")){ c = 'I'; p += 8; }
            else if (starts_ci(p, "&Oacute;")){ c = 'O'; p += 8; }
            else if (starts_ci(p, "&Uacute;")){ c = 'U'; p += 8; }
            else if (starts_ci(p, "&atilde;")){ c = (char)0xE3; p += 8; }
            else if (starts_ci(p, "&otilde;")){ c = (char)0xF5; p += 8; }
            else if (starts_ci(p, "&Atilde;")){ c = 'A'; p += 8; }
            else if (starts_ci(p, "&Otilde;")){ c = 'O'; p += 8; }
            else if (starts_ci(p, "&acirc;")) { c = (char)0x83; p += 7; }
            else if (starts_ci(p, "&ecirc;")) { c = (char)0x88; p += 7; }
            else if (starts_ci(p, "&ocirc;")) { c = (char)0x93; p += 7; }
            else if (starts_ci(p, "&Acirc;")) { c = 'A'; p += 7; }
            else if (starts_ci(p, "&Ecirc;")) { c = 'E'; p += 7; }
            else if (starts_ci(p, "&Ocirc;")) { c = 'O'; p += 7; }
            else if (starts_ci(p, "&agrave;")){ c = (char)0x85; p += 8; }
            else if (starts_ci(p, "&Agrave;")){ c = 'A'; p += 8; }
            else if (starts_ci(p, "&uuml;"))  { c = (char)0x81; p += 6; }
            else if (starts_ci(p, "&Uuml;"))  { c = (char)0x9A; p += 6; }
            else if (starts_ci(p, "&ntilde;")){ c = (char)0xA4; p += 8; }
            else if (starts_ci(p, "&Ntilde;")){ c = (char)0xA5; p += 8; }
            else if (starts_ci(p, "&auml;"))  { c = (char)0x84; p += 6; }
            else if (starts_ci(p, "&euml;"))  { c = (char)0x89; p += 6; }
            else if (starts_ci(p, "&iuml;"))  { c = (char)0x8B; p += 6; }
            else if (starts_ci(p, "&ouml;"))  { c = (char)0x94; p += 6; }
            else if (starts_ci(p, "&copy;"))  { c = (char)0xB8; p += 6; }
            else if (starts_ci(p, "&reg;"))   { pend[0]='R'; pend[1]=')'; npend=2; c='('; p += 5; }
            else if (starts_ci(p, "&deg;"))   { c = (char)0xF8; p += 5; }
            else if (starts_ci(p, "&plusmn;")){ pend[0]='-'; pend[1]='/'; npend=2; c='+'; p += 8; }
            else if (starts_ci(p, "&sup2;"))  { c = '2'; p += 6; }
            else if (starts_ci(p, "&sup3;"))  { c = '3'; p += 6; }
            else if (starts_ci(p, "&micro;")) { c = (char)0xE6; p += 7; }
            else if (starts_ci(p, "&mdash;")) { c = '-'; p += 7; }
            else if (starts_ci(p, "&ndash;")) { c = '-'; p += 7; }
            else if (starts_ci(p, "&hellip;")){ pend[0]='.'; pend[1]='.'; npend=2; c='.'; p += 8; }
            else if (starts_ci(p, "&ldquo;")) { c = '"'; p += 7; }
            else if (starts_ci(p, "&rdquo;")) { c = '"'; p += 7; }
            else if (starts_ci(p, "&lsquo;")) { c = '\''; p += 7; }
            else if (starts_ci(p, "&rsquo;")) { c = '\''; p += 7; }
            else if (starts_ci(p, "&bull;"))  { c = (char)0x07; p += 6; }
            else if (starts_ci(p, "&trade;")) { c = 'T'; p += 7; }
            else if (starts_ci(p, "&euro;"))  { c = (char)0xEE; p += 6; }
            else if (starts_ci(p, "&middot;")){ c = (char)0xFA; p += 8; }
            else if (starts_ci(p, "&laquo;")) { c = (char)0xAE; p += 7; }
            else if (starts_ci(p, "&raquo;")) { c = (char)0xAF; p += 7; }
            else if (p + 1 < fim && p[1] == '#') {
                int hex = (p[2] == 'x' || p[2] == 'X');
                const char* q = p + 2 + (hex ? 1 : 0);
                int v = 0, dig = 0;
                while (q < fim && *q && *q != ';' && dig < 8) {
                    int d;
                    if (*q >= '0' && *q <= '9') d = *q - '0';
                    else if (hex && *q >= 'a' && *q <= 'f') d = 10 + *q - 'a';
                    else if (hex && *q >= 'A' && *q <= 'F') d = 10 + *q - 'A';
                    else break;
                    v = v * (hex ? 16 : 10) + d;
                    q++; dig++;
                }
                if (q < fim && *q == ';') q++;
                p = q;
                c = (char)pack_cp((uint32_t)v);
            }
            else { c = '&'; p++; }
        } else {
            unsigned char ub = (unsigned char)*p;
            if (ub < 0x80) { c = *p++; }
            else {
                uint32_t cp;
                if (ub >= 0xC2 && ub <= 0xDF && p + 1 < fim &&
                    ((unsigned char)p[1] & 0xC0) == 0x80) {
                    cp = ((uint32_t)(ub & 0x1F) << 6) | (p[1] & 0x3F);
                    p += 2;
                } else if (ub >= 0xE0 && ub <= 0xEF && p + 2 < fim &&
                           ((unsigned char)p[1] & 0xC0) == 0x80 &&
                           ((unsigned char)p[2] & 0xC0) == 0x80) {
                    cp = ((uint32_t)(ub & 0x0F) << 12) |
                         ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
                    p += 3;
                } else if (ub >= 0xF0 && ub <= 0xF4 && p + 3 < fim) {
                    p += 4; cp = '?';
                } else {
                    cp = ub; p += 1;
                }
                c = (char)pack_cp(cp);
            }
        }

        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        if (c == ' ' && (len == 0 || cur[len - 1] == ' ')) continue;
        if (c == 0) continue;

        cur[len++] = c;
        if (len >= (int)sizeof(cur) - 2) {
            flush_cur(doc, cur, &len,
                in_link ? WEB_STYLE_LINK : (in_heading ? WEB_STYLE_TITLE : WEB_STYLE_TEXT), link_id);
        }
    }

    flush_cur(doc, cur, &len,
        in_link ? WEB_STYLE_LINK : (in_heading ? WEB_STYLE_TITLE : WEB_STYLE_TEXT), link_id);
    webdoc_finalize(doc);
}

/* ============================================================================
   [9] IMAGENS
============================================================================ */

static bool ext_suportada(const char* url) {
    if (s_find(url, ".svg") || s_find(url, ".webp") || s_find(url, ".ico") ||
        s_find(url, ".jpg") || s_find(url, ".jpeg") || s_find(url, ".png") ||
        s_find(url, ".gif") || s_find(url, ".avif")) return false;
    return true;
}

static int try_load_images(WebDoc* doc) {
    int loaded = 0;
    for (int i = 0; i < doc->ic && loaded < 3; i++) {
        WebImgSlot* sl = &doc->imgs[i];
        if (!ext_suportada(sl->url)) continue;

        char full[URL_CAP];
        resolve_url(sl->url, full, sizeof(full));
        if (!full[0]) continue;

        Log_Str("[IMG] ");
        Log_Line(full);
        Flush_Grafico_Janela();

        char ihost[HOST_CAP], iurl[URL_CAP];
        bool itls = false;
        int total = fetch_any(full, ihost, sizeof(ihost), &itls, iurl, sizeof(iurl));
        if (total <= 0) continue;

        const char* b = find_body(g_rx, total);
        char* body = b ? (char*)b : g_rx;
        int blen = total - (int)(body - g_rx);
        if (blen < 8) continue;

        int hdr_len = b ? (int)(b - g_rx) : total;
        if (header_has(g_rx, hdr_len, "chunked")) blen = dechunk(body, blen);
        if (blen < 8) continue;

        uint32_t* px = NULL; int w = 0, h = 0;
        int rc = webimg_decode((uint8_t*)body, blen, &px, &w, &h);
        if (rc != 0 || !px || w <= 0 || h <= 0 || w * h > 512 * 512) {
            if (px) free(px);
            continue;
        }
        sl->px = px; sl->w = w; sl->h = h; sl->loaded = true;
        loaded++;
    }

    for (int i = 0; i < doc->lc; i++) {
        WebLine* ln = &doc->lines[i];
        if (ln->style == WEB_STYLE_IMG &&
            ln->img_slot >= 0 && ln->img_slot < doc->ic &&
            !doc->imgs[ln->img_slot].loaded) ln->style = WEB_STYLE_TEXT;
    }
    return loaded;
}

/* ============================================================================
   [10] CACHE
============================================================================ */

static CacheEntry* cache_buscar(const char* url) {
    for (int i = 0; i < MAX_CACHE; i++)
        if (g_cache[i].body && strcmp(g_cache[i].url, url) == 0) return &g_cache[i];
    return NULL;
}

static void cache_guardar(const char* url, const char* body, int len,
                          int status, bool tls, const char* host) {
    if (len <= 0 || len > 128 * 1024) return;
    CacheEntry* e = &g_cache[g_cache_next];
    if (e->body) { free(e->body); e->body = NULL; }
    s_copy(e->url, sizeof(e->url), url);
    e->body = (char*)malloc(len + 1);
    if (!e->body) return;
    for (int i = 0; i < len; i++) e->body[i] = body[i];
    e->body[len] = '\0';
    e->len = len;
    e->status = status;
    e->tls = tls;
    s_copy(e->host, sizeof(e->host), host);
    g_cache_next = (g_cache_next + 1) % MAX_CACHE;
}

static void cache_limpar(void) {
    for (int i = 0; i < MAX_CACHE; i++) {
        if (g_cache[i].body) { free(g_cache[i].body); g_cache[i].body = NULL; }
        g_cache[i].url[0] = '\0';
    }
    g_cache_next = 0;
}

/* ============================================================================
   [11] HISTORICO
============================================================================ */

static void hist_push(const char* url) {
    if (g_hist_pos >= 0 && g_hist_pos < g_hist_count - 1)
        g_hist_count = g_hist_pos + 1;

    if (g_hist_count > 0 && strcmp(g_hist[g_hist_count - 1], url) == 0) {
        g_hist_pos = g_hist_count - 1;
        return;
    }

    if (g_hist_count < MAX_HISTORY) {
        s_copy(g_hist[g_hist_count], URL_CAP, url);
        g_hist_count++;
    } else {
        for (int i = 0; i < MAX_HISTORY - 1; i++)
            s_copy(g_hist[i], URL_CAP, g_hist[i + 1]);
        s_copy(g_hist[MAX_HISTORY - 1], URL_CAP, url);
    }
    g_hist_pos = g_hist_count - 1;
}

static bool hist_pode_voltar(void)  { return g_hist_pos > 0; }
static bool hist_pode_avancar(void) { return g_hist_pos >= 0 && g_hist_pos < g_hist_count - 1; }

/* ============================================================================
   [12] FAVORITOS
============================================================================ */

static void book_carregar(void) {
    static char buf[2048];
    int n = sys_fat_read("0:/browser.bmk", buf, sizeof(buf) - 1);
    if (n <= 0) return;
    if (n > (int)sizeof(buf) - 1) n = sizeof(buf) - 1;
    buf[n] = '\0';

    g_book_count = 0;
    char* p = buf;
    while (p && *p && g_book_count < MAX_BOOKMARK) {
        char* nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        int l = (int)strlen(p);
        if (l && p[l-1] == '\r') p[l-1] = '\0';
        if (p[0]) { s_copy(g_book[g_book_count], URL_CAP, p); g_book_count++; }
        p = nl ? nl + 1 : NULL;
    }
}

static void book_salvar(void) {
    static char buf[2048];
    buf[0] = '\0';
    for (int i = 0; i < g_book_count; i++) {
        s_cat(buf, sizeof(buf), g_book[i]);
        s_cat(buf, sizeof(buf), "\n");
    }
    sys_fat_write("0:/browser.bmk", buf, (uint32_t)strlen(buf));
}

static void book_add(const char* url) {
    if (!url || !url[0]) return;
    for (int i = 0; i < g_book_count; i++)
        if (strcmp(g_book[i], url) == 0) { Set_Status("Ja esta nos favoritos."); return; }

    if (g_book_count < MAX_BOOKMARK) {
        s_copy(g_book[g_book_count], URL_CAP, url);
        g_book_count++;
    } else {
        for (int i = 0; i < MAX_BOOKMARK - 1; i++)
            s_copy(g_book[i], URL_CAP, g_book[i + 1]);
        s_copy(g_book[MAX_BOOKMARK - 1], URL_CAP, url);
    }
    book_salvar();
    Log_Str("[BOOK] Salvo: ");
    Log_Line(url);
    Set_Status("Favorito salvo.");
}

/* ============================================================================
   [13] PAGINA
============================================================================ */

static void free_doc(void) {
    if (!g_doc) return;
    for (int i = 0; i < g_doc->ic; i++)
        if (g_doc->imgs[i].px) free(g_doc->imgs[i].px);
    webdoc_destroy(g_doc);
    g_doc = NULL;
}

static void load_url(const char* url_in, bool usar_cache) {
    if (!url_in || !url_in[0]) return;

    char target[URL_CAP];
    if (!starts_ci(url_in, "http://") && !starts_ci(url_in, "https://")) {
        s_copy(target, sizeof(target), "http://");
        s_cat(target, sizeof(target), url_in);
    } else {
        s_copy(target, sizeof(target), url_in);
    }

    GUI_Edit_SetText(EditURL, target);
    GUI_WebPage_Clear(WebPage);
    Label_SetText(LblProg, "");
    g_baixando = true;
    g_cancelar = false;

    /* Cache hit */
    if (usar_cache) {
        CacheEntry* ce = cache_buscar(target);
        if (ce) {
            s_copy(g_host, sizeof(g_host), ce->host);
            s_copy(g_current_url, sizeof(g_current_url), target);
            if (g_body) { free(g_body); g_body = NULL; }
            g_body = (char*)malloc(ce->len + 1);
            if (g_body) {
                for (int i = 0; i < ce->len; i++) g_body[i] = ce->body[i];
                g_body[ce->len] = '\0';
                g_body_len = ce->len;
            }
            free_doc();
            g_doc = webdoc_create();
            if (g_doc) {
                html_to_webdoc(ce->body, ce->len, g_doc);
                GUI_WebPage_SetDoc(WebPage, g_doc);
                char st[160], n[16];
                st[0] = '\0';
                IntToStr(ce->status, n); s_cat(st, sizeof(st), n);
                s_cat(st, sizeof(st), ce->tls ? " HTTPS (cache) | " : " HTTP (cache) | ");
                IntToStr(g_doc->lc, n); s_cat(st, sizeof(st), n); s_cat(st, sizeof(st), " linhas | ");
                IntToStr(g_doc->kc, n); s_cat(st, sizeof(st), n); s_cat(st, sizeof(st), " links");
                Set_Status(st);
            }
            Log_Line("[CACHE] Servido da memoria.");
            g_baixando = false;
            Flush_Grafico_Janela();
            return;
        }
    }

    Set_Status("Conectando...");
    Flush_Grafico_Janela();

    if (!g_net_ready) {
        g_net_ready = net_bootstrap();
        if (!g_net_ready) {
            Set_Status("Erro de rede");
            g_baixando = false;
            return;
        }
    }

    Log_Str("[GET] ");
    Log_Line(target);
    Flush_Grafico_Janela();

    char host[HOST_CAP], final_url[URL_CAP];
    bool tls = false;
    int total = fetch_any(target, host, sizeof(host), &tls, final_url, sizeof(final_url));

    if (total <= 0) {
        char err[96], n[16];
        err[0] = '\0';
        s_cat(err, sizeof(err), "Falha (rc ");
        IntToStr(total, n);
        s_cat(err, sizeof(err), n);
        s_cat(err, sizeof(err), ")");
        Set_Status(err);
        Log_Line("[ERRO] Download falhou.");
        g_baixando = false;
        Flush_Grafico_Janela();
        return;
    }

    int status = http_status(g_rx, total);
    s_copy(g_host, sizeof(g_host), host);
    s_copy(g_current_url, sizeof(g_current_url), final_url);
    GUI_Edit_SetText(EditURL, final_url);

    const char* b = find_body(g_rx, total);
    char* body = b ? (char*)b : g_rx;
    int body_len = total - (int)(body - g_rx);
    if (body_len < 0) body_len = 0;

    int hdr_len = b ? (int)(b - g_rx) : total;
    if (header_has(g_rx, hdr_len, "chunked")) body_len = dechunk(body, body_len);

    if (g_body) { free(g_body); g_body = NULL; }
    g_body = (char*)malloc(body_len + 1);
    if (g_body) {
        for (int i = 0; i < body_len; i++) g_body[i] = body[i];
        g_body[body_len] = '\0';
        g_body_len = body_len;
    } else {
        g_body_len = 0;
        Set_Status("Sem memoria para o body.");
        g_baixando = false;
        return;
    }

    cache_guardar(final_url, g_body, g_body_len, status, tls, host);

    free_doc();
    g_doc = webdoc_create();
    if (g_doc) {
        html_to_webdoc(g_body, g_body_len, g_doc);
        int imgs = try_load_images(g_doc);
        GUI_WebPage_SetDoc(WebPage, g_doc);

        char st[160], n[16];
        st[0] = '\0';
        IntToStr(status, n); s_cat(st, sizeof(st), n);
        s_cat(st, sizeof(st), tls ? " HTTPS | " : " HTTP | ");
        IntToStr(g_doc->lc, n); s_cat(st, sizeof(st), n); s_cat(st, sizeof(st), " linhas | ");
        IntToStr(g_doc->kc, n); s_cat(st, sizeof(st), n); s_cat(st, sizeof(st), " links | ");
        IntToStr(imgs, n);      s_cat(st, sizeof(st), n); s_cat(st, sizeof(st), " imgs");
        Set_Status(st);
        Log_Num("[OK] Body: ", g_body_len);
    }

    g_baixando = false;
    Flush_Grafico_Janela();
}

/* ============================================================================
   [14] CALLBACKS
============================================================================ */

static void OnPageNavigate(void* sender, const char* url) {
    (void)sender;
    if (!url || !url[0]) return;
    char full[URL_CAP];
    resolve_url(url, full, sizeof(full));
    if (!full[0]) { Set_Status("Link nao suportado."); return; }
    hist_push(full);
    load_url(full, true);
}

static void OnGo(void* s) {
    (void)s;
    char url[URL_CAP];
    s_copy(url, sizeof(url), GUI_Edit_GetText(EditURL));
    if (!url[0]) s_copy(url, sizeof(url), "http://example.com/");
    hist_push(url);
    load_url(url, false);
}

static void OnBack(void* s) {
    (void)s;
    if (!hist_pode_voltar()) { Set_Status("Inicio do historico."); return; }
    g_hist_pos--;
    load_url(g_hist[g_hist_pos], true);
}

static void OnFwd(void* s) {
    (void)s;
    if (!hist_pode_avancar()) { Set_Status("Fim do historico."); return; }
    g_hist_pos++;
    load_url(g_hist[g_hist_pos], true);
}

static void OnRefresh(void* s) {
    (void)s;
    char url[URL_CAP];
    s_copy(url, sizeof(url), GUI_Edit_GetText(EditURL));
    if (url[0]) load_url(url, false);
}

static void OnStop(void* s) {
    (void)s;
    if (g_baixando) { g_cancelar = true; Set_Status("Cancelando..."); }
}

static void OnSave(void* s) {
    (void)s;
    if (!g_body || g_body_len <= 0) { Set_Status("Nada para salvar."); return; }
    int rc = sys_fat_write("0:/pagina.html", g_body, (uint32_t)g_body_len);
    if (rc == 0) { Log_Num("[SAVE] pagina.html: ", g_body_len); Set_Status("Salvo em 0:/pagina.html"); }
    else Set_Status("Erro ao salvar.");
}

static void OnBook(void* s) {
    (void)s;
    book_add(g_current_url[0] ? g_current_url : GUI_Edit_GetText(EditURL));
}

static void OnHome(void* s) {
    (void)s;
    if (g_book_count > 0) {
        hist_push(g_book[0]);
        load_url(g_book[0], true);
    } else {
        hist_push("http://example.com/");
        load_url("http://example.com/", false);
    }
}

static void OnToggleLog(void* s) {
    (void)s;
    g_log_visivel = !g_log_visivel;
    if (WebPage && WebPage->KernelHandle) {
        int h = g_log_visivel ? PAGE_H_LOG : PAGE_H_FULL;
        gui_set_prop((void*)WebPage->KernelHandle, PROP_HEIGHT, (uint64_t)h);
        WebPage->Height = h;
    }
    if (LogMemo && LogMemo->KernelHandle)
        gui_set_prop((void*)LogMemo->KernelHandle, PROP_VISIBLE, g_log_visivel ? 1 : 0);
    if (BtnLog && BtnLog->KernelHandle)
        gui_set_prop((void*)BtnLog->KernelHandle, PROP_CAPTION,
                     (uintptr_t)(g_log_visivel ? "LOG ON" : "LOG OFF"));
    Flush_Grafico_Janela();
}

/* ============================================================================
   [15] TECLADO
============================================================================ */

static bool Handle_App_Key(char key) {
    if (key == 0) return false;
    unsigned char k = (unsigned char)key;

    if (k == K_F5) { OnRefresh(NULL); return true; }

    if (k == K_ESC) {
        if (g_baixando) { OnStop(NULL); return true; }
        return false;
    }

    if ((k == 13 || k == 10) && Focus_Is(EditURL)) { OnGo(NULL); return true; }

    if (k == K_PGUP || k == K_PGDN) {
        if (WebPage) {
            int delta = (k == K_PGUP) ? -8 : 8;
            int novo = WebPage->ScrollY + delta;
            if (novo < 0) novo = 0;
            WebPage->ScrollY = novo;
            gui_set_prop((void*)WebPage->KernelHandle, PROP_SCROLL_Y, (uint64_t)novo);
        }
        return true;
    }

    if (k == 8 && !Focus_Is(EditURL) && !Focus_Is(LogMemo)) { OnBack(NULL); return true; }

    return false;
}

/* ============================================================================
   [16] JANELA / IPC
============================================================================ */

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
    OS_IPC_FlipBuffers(my_app_slot, WIN_W, WIN_H);
}

void Tratar_Fechamento_Software(void) {
    if (my_app_slot < 0) return;
    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_VISIBLE, 0);
    uint32_t* b0 = (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_0;
    uint32_t* b1 = (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_1;
    if (b0) memset(b0, 0, WIN_W * WIN_H * 4);
    if (b1) memset(b1, 0, WIN_W * WIN_H * 4);
    IPC_WINDOW_LIST[my_app_slot].is_active = 0;
    sys_sleep(50);
}

static TGUIControl* Botoes[12];
static int n_botoes = 0;

static void Reg(TGUIControl* b) { if (b && n_botoes < 12) Botoes[n_botoes++] = b; }

static void Buttons_Release(void) {
    for (int i = 0; i < n_botoes; i++)
        if (Botoes[i] && Botoes[i]->KernelHandle)
            gui_set_prop((void*)Botoes[i]->KernelHandle, PROP_STATE, 0);
}

/* ============================================================================
   [17] MAIN
============================================================================ */

int main(int argc, char* argv[]) {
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
    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_COLOR, 0xC0C0C0);

    /* --- Barra de URL --- */
    GUI_CreateLabel(&MyApp, 10, FY_URL + 4, "URL:");
    EditURL = GUI_CreateEdit(&MyApp, 44, FY_URL, 640, 26, "http://example.com/", NULL);
    BtnGo   = GUI_CreateButton(&MyApp, 692, FY_URL, 118, 26, "IR", OnGo);

    /* --- Navegacao --- */
    BtnBack    = GUI_CreateButton(&MyApp, 10,  FY_NAV, 80, 24, "VOLTAR",  OnBack);
    BtnFwd     = GUI_CreateButton(&MyApp, 96,  FY_NAV, 80, 24, "AVANCAR", OnFwd);
    BtnRefresh = GUI_CreateButton(&MyApp, 182, FY_NAV, 90, 24, "RELER",   OnRefresh);
    BtnStop    = GUI_CreateButton(&MyApp, 278, FY_NAV, 80, 24, "PARAR",   OnStop);
    BtnHome    = GUI_CreateButton(&MyApp, 364, FY_NAV, 70, 24, "HOME",    OnHome);
    BtnBook    = GUI_CreateButton(&MyApp, 440, FY_NAV, 90, 24, "FAVORITO", OnBook);
    BtnSave    = GUI_CreateButton(&MyApp, 536, FY_NAV, 80, 24, "SALVAR",  OnSave);
    BtnLog     = GUI_CreateButton(&MyApp, 622, FY_NAV, 90, 24, "LOG ON",  OnToggleLog);
    LblProg    = GUI_CreateLabel(&MyApp, 720, FY_NAV + 4, "");

    /* --- Pagina --- */
    WebPage = GUI_CreateWebPage(&MyApp, 10, FY_PAGE, 800, PAGE_H_LOG, OnPageNavigate);

    /* --- Status --- */
    LblStatus = GUI_CreateLabel(&MyApp, 10, FY_STATUS, "Pronto. Digite uma URL e clique IR.");

    /* --- Log --- */
    LogMemo = GUI_CreateMemo(&MyApp, 10, FY_LOG, 800, LOG_H);
    if (LogMemo && LogMemo->KernelHandle)
        gui_set_prop((void*)LogMemo->KernelHandle, PROP_COLOR, 0xFFFFFF);

    GUI_CreateLabel(&MyApp, 10, FY_LOG + LOG_H + 4,
        "Enter=IR | F5=reler | Esc=parar | Backspace=voltar | PgUp/PgDn rola | Clique num link navega");

    Reg(BtnGo); Reg(BtnBack); Reg(BtnFwd); Reg(BtnRefresh);
    Reg(BtnStop); Reg(BtnHome); Reg(BtnBook); Reg(BtnSave); Reg(BtnLog);

    book_carregar();

    Log_Line("LBF Browser v7.1 - navegador experimental.");
    Log_Line("HTTP e HTTPS (TLS 1.3), redirects, chunked, imagens BMP.");
    if (g_book_count > 0) {
        Log_Num("[BOOK] Favoritos: ", g_book_count);
        Log_Str("[BOOK] HOME -> ");
        Log_Line(g_book[0]);
    }

    Focus_Set(EditURL);
    Flush_Grafico_Janela();

    if (argc >= 2 && argv[1] && argv[1][0]) {
        hist_push(argv[1]);
        load_url(argv[1], false);
    }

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

        /* MOUSE: texto sem cooldown (arrasto), botoes/WebPage com cooldown */
        if (click_cooldown > 0) click_cooldown--;

        if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
            IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
            click_quiet = 0;

            if (focado) {
                int rx = IPC_WINDOW_LIST[my_app_slot].local_click_x;
                int ry = IPC_WINDOW_LIST[my_app_slot].local_click_y;
                ultimo_x = rx; ultimo_y = ry;

                if (Clique_Em_Texto(rx, ry)) {
                    mouse_down = 1;
                    mouse_hold_timer = 0;
                    events_process_mouse(rx, ry, 1, 0);
                    if (GUI_ProcessMouseClick(&MyApp, rx, ry)) redraw = true;
                }
                else if (click_cooldown == 0) {
                    click_cooldown   = CLICK_COOLDOWN;
                    mouse_hold_timer = 3;
                    mouse_down = 1;

                    for (int i = 0; i < n_botoes; i++) {
                        if (dentro(Botoes[i], rx, ry)) {
                            gui_set_prop((void*)Botoes[i]->KernelHandle, PROP_STATE, 2);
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

        if (click_quiet >= CLICK_QUIET && mouse_down) {
            events_process_mouse(ultimo_x, ultimo_y, 0, 0);
            GUI_MouseRelease(&MyApp);
            mouse_down = 0;
            redraw = true;
        }

        if (redraw) Flush_Grafico_Janela();
        sys_sleep(focado ? 16 : 32);
    }

    free_doc();
    cache_limpar();
    if (g_body) free(g_body);
    sys_exit();
    return 0;
}
