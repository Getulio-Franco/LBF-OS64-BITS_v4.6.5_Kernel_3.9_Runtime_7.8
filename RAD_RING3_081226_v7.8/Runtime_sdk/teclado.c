/* ============================================================================
   TECLADO VIRTUAL v3.0 - LBF-OS64BITS
   Nativo Ring 3 - sem libc

   PRINCIPIO: esta janela NUNCA tem o foco. Ela envia teclas para quem tem.
   - Nao chama GUI_ProcessMouseClick (roubaria o foco via g_focused_control)
   - Hit-test proprio nos botoes
   - Devolve active_focus_slot se o Explorer apontar para nos
   - Fila de teclas com espera de consumo (o slot IPC guarda 1 tecla por vez)

   Correcoes v3.0:
   (1) ACENTOS MORTOS de verdade: primeiro clique ARMA (borda amarela),
       segundo clique na vogal COMBINA num byte unico da codepage.
       Espaco concretiza o acento puro. Clique repetido cancela.
       Antes a tabela existia mas as teclas tinham acao AC_NENHUMA.
   (2) CLR isolado: zera o visor e retorna, sem passar por Visor_Add
       (que escrevia "<-" para o valor 8).
   (3) ROTULOS DINAMICOS via PROP_CAPTION no TButton: Shift mostra os
       simbolos, CapsLock/Shift mostram maiusculas ou minusculas.
   (4) Tema escuro de volta: fundo 0x1A1A1A, visor preto.

   Acentuacao: mesmo caminho do gfile.c — byte unico >= 0xA0 vai direto
   para o Text[] do Edit pelo GUI_ProcessKeyboard, e a fonte 8x8 desenha.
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

#define APP_TITLE   "Teclado Virtual LBF"

#define WIN_W       700
#define WIN_H       430

/* Codigos estendidos (mesmos do libgui.c / driver) */
#define K_UP        17
#define K_DOWN      18
#define K_LEFT      19
#define K_RIGHT     20
#define K_HOME      21
#define K_END       22
#define K_PGUP      23
#define K_PGDN      24
#define K_DELETE    127
#define K_ESC       27
#define K_TAB       9
#define K_ENTER     13
#define K_BACK      8

#define K_CTRL_ON   30
#define K_CTRL_OFF  31

/* Acoes internas: nao sao enviadas como tecla */
#define AC_NENHUMA  0
#define AC_SHIFT    1
#define AC_CAPS     2
#define AC_CTRL     3
#define AC_LIMPAR   4
#define AC_ACENTO   5

/* Geometria */
#define KEY_H       28
#define KEY_GAP     4
#define KEY_X0      10
#define KEY_Y0      112
#define ROW_STEP    (KEY_H + KEY_GAP)
#define UNIDADE     40

#define VISOR_X     10
#define VISOR_Y     46
#define VISOR_W     680
#define VISOR_H     52

/* Tema escuro */
#define COR_JANELA  0x1A1A1A
#define COR_VISOR   0xFFFFFF      /* [FIX] branco: o memo desenha texto preto */
#define COR_TEXTO   0xE0E0E0      /* texto dos labels (overlay) */
#define COR_TEXTO2  0x909090      /* texto secundario */
#define COR_ACENTO  0xFFD700      /* borda amarela: acento armado */
#define COR_MODO    0x00A0FF      /* borda azul: shift/caps/ctrl */

int my_app_slot = -1;
TGUIEnvironment MyApp;

static TGUIControl* Visor      = NULL;
static TGUIControl* LblDestino = NULL;
static TGUIControl* LblModo    = NULL;
static TGUIControl* LblStatus  = NULL;

/* Textos do rodape: desenhados como overlay, nao como TLabel.
   Motivo: o kernel desenha label em preto, invisivel no fundo escuro. */
static char txt_destino[160] = "Enviando para: nenhum";
static char txt_modo[128]    = "shift caps ctrl";
static char txt_status[96]   = "Pronto.";

#define ROD_Y1  340
#define ROD_Y2  362
#define ROD_Y3  384
#define ROD_X2  400

/* ============================================================================
   [2] TABELA DE TECLAS
============================================================================ */

typedef struct {
    const char* lbl;        /* rotulo sem shift */
    const char* lbl_sh;     /* rotulo com shift (NULL = igual) */
    uint8_t     cod;        /* codigo sem shift */
    uint8_t     cod_sh;     /* codigo com shift */
    uint8_t     w;          /* largura em unidades */
    uint8_t     acao;       /* AC_* */
    uint8_t     acento;     /* indice em ACENTOS[], se AC_ACENTO */
} KeyDef;

/* Bytes conforme utf8_pack_cp do utf_8.c: a,e,i,o,u */
static const struct {
    const char* nome;
    uint8_t minus[5];
    uint8_t maius[5];
} ACENTOS[5] = {
    { "'",  {0xA0, 0x82, 0xA1, 0xA2, 0xA3}, {0xC1, 0x90, 0xCD, 0xD3, 0xDA} }, /* agudo */
    { "`",  {0x85, 0x8A, 0x8D, 0x95, 0x97}, {0xC0, 0xC8, 0xCC, 0xD2, 0xD9} }, /* crase */
    { "^",  {0x83, 0x88, 0x8C, 0x93, 0x96}, {0xC2, 0xCA, 0xCE, 0xD4, 0xDB} }, /* circunflexo */
    { "~",  {0xE3, 0xEB, 0xEF, 0xF5, 0xFC}, {0xC3, 0xCB, 0xCF, 0xD5, 0xDC} }, /* til */
    { "\"", {0x84, 0x89, 0x8B, 0x94, 0x81}, {0x8E, 0x89, 0x8B, 0x99, 0x9A} }  /* trema */
};

/* Linha 0: acentos mortos dedicados */
static const KeyDef ROW0[] = {
    { "' AGUDO",  NULL, 0, 0, 2, AC_ACENTO, 0 },
    { "` CRASE",  NULL, 0, 0, 2, AC_ACENTO, 1 },
    { "^ CIRCUN", NULL, 0, 0, 2, AC_ACENTO, 2 },
    { "~ TIL",    NULL, 0, 0, 2, AC_ACENTO, 3 },
    { "\" TREMA", NULL, 0, 0, 2, AC_ACENTO, 4 },
    { "C-ced", NULL, 0x87, 0x80, 1, AC_NENHUMA, 0 },
    { "CLR",   NULL, 0, 0, 1, AC_LIMPAR, 0 },
    { "ESPACO",NULL, ' ', ' ', 3, AC_NENHUMA, 0 }
};

/* Linha 1: numeros */
static const KeyDef ROW1[] = {
    { "1", "!", '1', '!', 1, AC_NENHUMA, 0 },
    { "2", "@", '2', '@', 1, AC_NENHUMA, 0 },
    { "3", "#", '3', '#', 1, AC_NENHUMA, 0 },
    { "4", "$", '4', '$', 1, AC_NENHUMA, 0 },
    { "5", "%", '5', '%', 1, AC_NENHUMA, 0 },
    { "6", "^", '6', '^', 1, AC_NENHUMA, 0 },
    { "7", "&", '7', '&', 1, AC_NENHUMA, 0 },
    { "8", "*", '8', '*', 1, AC_NENHUMA, 0 },
    { "9", "(", '9', '(', 1, AC_NENHUMA, 0 },
    { "0", ")", '0', ')', 1, AC_NENHUMA, 0 },
    { "-", "_", '-', '_', 1, AC_NENHUMA, 0 },
    { "=", "+", '=', '+', 1, AC_NENHUMA, 0 },
    { "BACK", NULL, K_BACK, K_BACK, 2, AC_NENHUMA, 0 }
};

/* Linha 2: QWERTY */
static const KeyDef ROW2[] = {
    { "TAB", NULL, K_TAB, K_TAB, 2, AC_NENHUMA, 0 },
    { "q", "Q", 'q', 'Q', 1, AC_NENHUMA, 0 },
    { "w", "W", 'w', 'W', 1, AC_NENHUMA, 0 },
    { "e", "E", 'e', 'E', 1, AC_NENHUMA, 0 },
    { "r", "R", 'r', 'R', 1, AC_NENHUMA, 0 },
    { "t", "T", 't', 'T', 1, AC_NENHUMA, 0 },
    { "y", "Y", 'y', 'Y', 1, AC_NENHUMA, 0 },
    { "u", "U", 'u', 'U', 1, AC_NENHUMA, 0 },
    { "i", "I", 'i', 'I', 1, AC_NENHUMA, 0 },
    { "o", "O", 'o', 'O', 1, AC_NENHUMA, 0 },
    { "p", "P", 'p', 'P', 1, AC_NENHUMA, 0 },
    { "[", "{", '[', '{', 1, AC_NENHUMA, 0 },
    { "]", "}", ']', '}', 1, AC_NENHUMA, 0 },
    { "\\", "|", '\\', '|', 1, AC_NENHUMA, 0 }
};

/* Linha 3: ASDF */
static const KeyDef ROW3[] = {
    { "CAPS", NULL, 0, 0, 2, AC_CAPS, 0 },
    { "a", "A", 'a', 'A', 1, AC_NENHUMA, 0 },
    { "s", "S", 's', 'S', 1, AC_NENHUMA, 0 },
    { "d", "D", 'd', 'D', 1, AC_NENHUMA, 0 },
    { "f", "F", 'f', 'F', 1, AC_NENHUMA, 0 },
    { "g", "G", 'g', 'G', 1, AC_NENHUMA, 0 },
    { "h", "H", 'h', 'H', 1, AC_NENHUMA, 0 },
    { "j", "J", 'j', 'J', 1, AC_NENHUMA, 0 },
    { "k", "K", 'k', 'K', 1, AC_NENHUMA, 0 },
    { "l", "L", 'l', 'L', 1, AC_NENHUMA, 0 },
    { ";", ":", ';', ':', 1, AC_NENHUMA, 0 },
    { "'", "\"", '\'', '\"', 1, AC_NENHUMA, 0 },
    { "ENTER", NULL, K_ENTER, K_ENTER, 2, AC_NENHUMA, 0 }
};

/* Linha 4: ZXCV */
static const KeyDef ROW4[] = {
    { "SHIFT", NULL, 0, 0, 2, AC_SHIFT, 0 },
    { "z", "Z", 'z', 'Z', 1, AC_NENHUMA, 0 },
    { "x", "X", 'x', 'X', 1, AC_NENHUMA, 0 },
    { "c", "C", 'c', 'C', 1, AC_NENHUMA, 0 },
    { "v", "V", 'v', 'V', 1, AC_NENHUMA, 0 },
    { "b", "B", 'b', 'B', 1, AC_NENHUMA, 0 },
    { "n", "N", 'n', 'N', 1, AC_NENHUMA, 0 },
    { "m", "M", 'm', 'M', 1, AC_NENHUMA, 0 },
    { ",", "<", ',', '<', 1, AC_NENHUMA, 0 },
    { ".", ">", '.', '>', 1, AC_NENHUMA, 0 },
    { "/", "?", '/', '?', 1, AC_NENHUMA, 0 },
    { "CTRL", NULL, 0, 0, 1, AC_CTRL, 0 },
    { "UP",  NULL, K_UP, K_UP, 1, AC_NENHUMA, 0 },
    { "DEL", NULL, K_DELETE, K_DELETE, 1, AC_NENHUMA, 0 }
};

/* Linha 5: navegacao */
static const KeyDef ROW5[] = {
    { "ESC",  NULL, K_ESC,  K_ESC,  1, AC_NENHUMA, 0 },
    { "HOME", NULL, K_HOME, K_HOME, 1, AC_NENHUMA, 0 },
    { "END",  NULL, K_END,  K_END,  1, AC_NENHUMA, 0 },
    { "ESPACO", NULL, ' ', ' ', 4, AC_NENHUMA, 0 },
    { "LEFT", NULL, K_LEFT, K_LEFT, 1, AC_NENHUMA, 0 },
    { "DOWN", NULL, K_DOWN, K_DOWN, 1, AC_NENHUMA, 0 },
    { "RIGHT",NULL, K_RIGHT,K_RIGHT,1, AC_NENHUMA, 0 },
    { "PGUP", NULL, K_PGUP, K_PGUP, 1, AC_NENHUMA, 0 },
    { "PGDN", NULL, K_PGDN, K_PGDN, 1, AC_NENHUMA, 0 }
};

#define NROW0 ((int)(sizeof(ROW0)/sizeof(ROW0[0])))
#define NROW1 ((int)(sizeof(ROW1)/sizeof(ROW1[0])))
#define NROW2 ((int)(sizeof(ROW2)/sizeof(ROW2[0])))
#define NROW3 ((int)(sizeof(ROW3)/sizeof(ROW3[0])))
#define NROW4 ((int)(sizeof(ROW4)/sizeof(ROW4[0])))
#define NROW5 ((int)(sizeof(ROW5)/sizeof(ROW5[0])))

#define MAX_KEYS 96

typedef struct {
    int x, y, w, h;
    const KeyDef* def;
    TGUIControl* ctrl;
} KeySlot;

static KeySlot keys[MAX_KEYS];
static int n_keys = 0;

/* Buffers de rotulo: o ponteiro enviado ao kernel precisa continuar vivo */
static char rotulos[MAX_KEYS][16];

/* ============================================================================
   [3] ESTADO
============================================================================ */

static bool shift_on = false;
static bool caps_on  = false;
static bool ctrl_on  = false;
static int  acento_pendente = -1;

static int  ultimo_foco_real = -1;

static char visor_buf[512] = "";
static char status_msg[96] = "Pronto.";

#define FILA_CAP 32
static uint8_t fila[FILA_CAP];
static int fila_ini = 0, fila_fim = 0, fila_qtd = 0;
static int espera_timeout = 0;

static void Atualizar_Labels(void);
static void Atualizar_Rotulos(void);
static void Flush_Grafico_Janela(void);

/* ============================================================================
   [4] HELPERS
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

static void Set_Status(const char* msg) {
    s_copy(status_msg, sizeof(status_msg), msg);
    Atualizar_Labels();
}

/* ============================================================================
   [5] FILA DE TECLAS
   O AppWindowInfoExtended tem 1 byte + 1 flag. Duas teclas rapidas se
   sobrescreveriam. So enviamos a proxima quando o flag virar 0.
============================================================================ */

typedef struct {
    uint8_t dummy[sizeof(IPC_WINDOW_LIST[0])];
    volatile uint8_t fila_teclado_virtual;
    volatile uint8_t tem_evento_teclado;
} __attribute__((packed)) AppWindowInfoExtended;

static void Fila_Push(uint8_t c) {
    if (fila_qtd >= FILA_CAP) return;
    fila[fila_fim] = c;
    fila_fim = (fila_fim + 1) % FILA_CAP;
    fila_qtd++;
}

static bool Fila_Vazia(void) { return fila_qtd == 0; }

static uint8_t Fila_Pop(void) {
    uint8_t c = fila[fila_ini];
    fila_ini = (fila_ini + 1) % FILA_CAP;
    fila_qtd--;
    return c;
}

static void Fila_Bombear(void) {
    if (Fila_Vazia()) return;

    int alvo = ultimo_foco_real;
    if (alvo < 0 || alvo >= MAX_EXTERNAL_APPS) return;
    if (alvo == my_app_slot) return;
    if (IPC_WINDOW_LIST[alvo].is_active == 0) return;

    AppWindowInfoExtended* ext = (AppWindowInfoExtended*)&IPC_WINDOW_LIST[alvo];

    if (ext->tem_evento_teclado != 0) {
        espera_timeout++;
        if (espera_timeout < 60) return;      /* ~1s */
        espera_timeout = 0;
        Fila_Pop();                            /* app travado: descarta */
        return;
    }

    espera_timeout = 0;
    uint8_t c = Fila_Pop();
    ext->fila_teclado_virtual = c;
    ext->tem_evento_teclado = 1;
}

/* ============================================================================
   [6] VISOR E ENVIO
============================================================================ */

/* Redesenha o visor a partir do buffer */
static void Visor_Refresh(void) {
    if (!Visor) return;
    GUI_Memo_Clear(Visor);
    GUI_Memo_AddStr(Visor, visor_buf);
}

static void Visor_Add(uint8_t c) {
    /* [FIX] BACKSPACE apaga o ultimo caractere, nao escreve "<-".
       Era o bug: s_cat(visor_buf, "<-") acrescentava em vez de remover. */
    if (c == K_BACK) {
        int len = (int)strlen(visor_buf);
        if (len > 0) visor_buf[len - 1] = '\0';
        Visor_Refresh();
        return;
    }

    /* Enter e Tab: representacao visivel, mas o byte enviado e o real */
    if (c == '\n') {
        s_cat(visor_buf, sizeof(visor_buf), "\\n");
        Visor_Refresh();
        return;
    }
    if (c == K_TAB) {
        s_cat(visor_buf, sizeof(visor_buf), "    ");
        Visor_Refresh();
        return;
    }

    /* Outros controles (setas, Esc, Home...): nao aparecem no visor.
       Eles vao para o app, mas nao sao texto. */
    if (c < 32) return;

    char tmp[2] = { (char)c, '\0' };
    s_cat(visor_buf, sizeof(visor_buf), tmp);

    /* Mantem o visor legivel */
    int len = (int)strlen(visor_buf);
    if (len > 400) {
        int corte = len - 300;
        for (int i = 0; i <= len - corte; i++) visor_buf[i] = visor_buf[i + corte];
    }

    Visor_Refresh();
}

static int Indice_Vogal(uint8_t c) {
    switch (c) {
        case 'a': case 'A': return 0;
        case 'e': case 'E': return 1;
        case 'i': case 'I': return 2;
        case 'o': case 'O': return 3;
        case 'u': case 'U': return 4;
        default: return -1;
    }
}

static void Enviar_Tecla(uint8_t c) {
    /* Acento armado: combina com a vogal num byte unico da codepage */
    if (acento_pendente >= 0) {
        int a = acento_pendente;
        int v = Indice_Vogal(c);

        if (v >= 0) {
            acento_pendente = -1;
            bool maius = (c >= 'A' && c <= 'Z');
            uint8_t combinado = maius ? ACENTOS[a].maius[v] : ACENTOS[a].minus[v];
            Fila_Push(combinado);
            Visor_Add(combinado);
            return;
        }

        /* Nao era vogal: solta o acento puro */
        acento_pendente = -1;
        uint8_t puro = (uint8_t)ACENTOS[a].nome[0];
        Fila_Push(puro);
        Visor_Add(puro);

        if (c == ' ') return;    /* espaco consumido pelo acento */
    }

    /* Ctrl: manda ON + codigo 1..26 + OFF */
    if (ctrl_on) {
        uint8_t base = c;
        if (base >= 'a' && base <= 'z') base -= 32;
        if (base >= 'A' && base <= 'Z') {
            Fila_Push(K_CTRL_ON);
            Fila_Push((uint8_t)(base - 'A' + 1));
            Fila_Push(K_CTRL_OFF);
            Visor_Add(base);
            ctrl_on = false;
            return;
        }
        ctrl_on = false;
    }

    Fila_Push(c);
    Visor_Add(c);
}

/* ============================================================================
   [7] PRESSIONAR
============================================================================ */

static void Pressionar(const KeyDef* k) {
    if (!k) return;

    switch (k->acao) {
        case AC_SHIFT:
            shift_on = !shift_on;
            Set_Status(shift_on ? "Shift ligado." : "Shift desligado.");
            Atualizar_Rotulos();
            return;

        case AC_CAPS:
            caps_on = !caps_on;
            Set_Status(caps_on ? "CapsLock ligado." : "CapsLock desligado.");
            Atualizar_Rotulos();
            return;

        case AC_CTRL:
            ctrl_on = !ctrl_on;
            Set_Status(ctrl_on ? "Ctrl armado (proxima letra)." : "Ctrl cancelado.");
            return;
           
        case AC_LIMPAR:
            /* Zera o visor local. NAO envia tecla nenhuma. */
            visor_buf[0] = '\0';
            Visor_Refresh();
            acento_pendente = -1;
            Set_Status("Visor limpo.");
            return;

        case AC_ACENTO:
            /* Primeiro clique ARMA. Repetir cancela. Outro acento troca. */
            if (acento_pendente == (int)k->acento) {
                acento_pendente = -1;
                Set_Status("Acento cancelado.");
            } else {
                acento_pendente = (int)k->acento;
                char msg[80];
                msg[0] = '\0';
                s_cat(msg, sizeof(msg), "Acento ");
                s_cat(msg, sizeof(msg), ACENTOS[k->acento].nome);
                s_cat(msg, sizeof(msg), " armado: clique na vogal.");
                Set_Status(msg);
            }
            Atualizar_Labels();
            return;

        default: break;
    }

    bool upper = shift_on ^ caps_on;
    uint8_t c = upper ? k->cod_sh : k->cod;

    if (shift_on) shift_on = false;    /* momentaneo */

    Enviar_Tecla(c);
    Atualizar_Rotulos();
    Atualizar_Labels();
}

/* ============================================================================
   [8] ROTULOS DINAMICOS
   TButton.Caption e um char* que o kernel le no draw. PROP_CAPTION troca
   o ponteiro, entao o rotulo muda em execucao.
============================================================================ */

static void Atualizar_Rotulos(void) {
    bool upper = shift_on ^ caps_on;

    for (int i = 0; i < n_keys; i++) {
        const KeyDef* k = keys[i].def;
        if (!keys[i].ctrl || !keys[i].ctrl->KernelHandle) continue;
        if (k->acao != AC_NENHUMA) continue;   /* controle nao muda */

        const char* txt = (upper && k->lbl_sh) ? k->lbl_sh : k->lbl;
        s_copy(rotulos[i], sizeof(rotulos[i]), txt);

        gui_set_prop((void*)keys[i].ctrl->KernelHandle, PROP_CAPTION,
                     (uintptr_t)rotulos[i]);
    }
}

/* ============================================================================
   [9] LABELS
============================================================================ */

static void Atualizar_Labels(void) {
    char num[16];

    /* Destino */
    txt_destino[0] = '\0';
    s_cat(txt_destino, sizeof(txt_destino), "Enviando para: ");
    if (ultimo_foco_real >= 0 && ultimo_foco_real < MAX_EXTERNAL_APPS &&
        IPC_WINDOW_LIST[ultimo_foco_real].is_active) {
        s_cat(txt_destino, sizeof(txt_destino),
              (const char*)IPC_WINDOW_LIST[ultimo_foco_real].title);
        s_cat(txt_destino, sizeof(txt_destino), " (slot ");
        IntToStr(ultimo_foco_real, num); s_cat(txt_destino, sizeof(txt_destino), num);
        s_cat(txt_destino, sizeof(txt_destino), ")");
    } else {
        s_cat(txt_destino, sizeof(txt_destino), "nenhum app com foco");
    }

    /* Modo */
    txt_modo[0] = '\0';
    s_cat(txt_modo, sizeof(txt_modo), shift_on ? "SHIFT " : "shift ");
    s_cat(txt_modo, sizeof(txt_modo), caps_on  ? "CAPS "  : "caps ");
    s_cat(txt_modo, sizeof(txt_modo), ctrl_on  ? "CTRL "  : "ctrl ");
    if (acento_pendente >= 0) {
        s_cat(txt_modo, sizeof(txt_modo), " ACENTO ");
        s_cat(txt_modo, sizeof(txt_modo), ACENTOS[acento_pendente].nome);
    }
    if (fila_qtd > 0) {
        s_cat(txt_modo, sizeof(txt_modo), "  fila ");
        IntToStr(fila_qtd, num); s_cat(txt_modo, sizeof(txt_modo), num);
    }

    s_copy(txt_status, sizeof(txt_status), status_msg);
}

/* ============================================================================
   [10] RENDER
============================================================================ */

static void Flush_Grafico_Janela(void) {
    if (my_app_slot < 0 || !MyApp.MainWindow) return;

    gui_draw_form((TForm*)MyApp.MainWindow);
    gui_render_form((TForm*)MyApp.MainWindow);

    /* --- Realce das teclas armadas --- */
    for (int i = 0; i < n_keys; i++) {
        const KeyDef* k = keys[i].def;
        uint32_t cor = 0;

        if (k->acao == AC_SHIFT && shift_on) cor = COR_MODO;
        if (k->acao == AC_CAPS  && caps_on)  cor = COR_MODO;
        if (k->acao == AC_CTRL  && ctrl_on)  cor = COR_MODO;
        if (k->acao == AC_ACENTO && acento_pendente == (int)k->acento) cor = COR_ACENTO;

        if (cor) {
            sys_draw_rect(keys[i].x, keys[i].y, keys[i].w, 2, cor);
            sys_draw_rect(keys[i].x, keys[i].y + keys[i].h - 2, keys[i].w, 2, cor);
            sys_draw_rect(keys[i].x, keys[i].y, 2, keys[i].h, cor);
            sys_draw_rect(keys[i].x + keys[i].w - 2, keys[i].y, 2, keys[i].h, cor);
        }
    }

    /* --- Rodape: texto branco sobre o fundo escuro ---
       Desenhado aqui porque o kernel pinta TLabel em preto. */
    sys_draw_string(10,     30,     "Ultimas teclas enviadas:", COR_TEXTO2, 1);

    sys_draw_string(10,     ROD_Y1, txt_destino, COR_TEXTO,  1);
    sys_draw_string(10,     ROD_Y2, txt_modo,    COR_TEXTO,  1);
    sys_draw_string(10,     ROD_Y3, txt_status,  COR_TEXTO2, 1);

    sys_draw_string(ROD_X2, ROD_Y2, "Acento: clique e depois a vogal", COR_TEXTO2, 1);
    sys_draw_string(ROD_X2, ROD_Y3, "Espaco solta o acento puro",       COR_TEXTO2, 1);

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
   [11] CRIACAO DAS TECLAS
   Callback NULL: o clique e tratado pelo hit-test proprio, nunca pela SDK.
============================================================================ */

static void Adicionar_Linha(const KeyDef* row, int n, int y) {
    int x = KEY_X0;

    for (int i = 0; i < n && n_keys < MAX_KEYS; i++) {
        int w = row[i].w * UNIDADE + (row[i].w - 1) * KEY_GAP;

        TGUIControl* b = GUI_CreateButton(&MyApp, x, y, w, KEY_H, row[i].lbl, NULL);

        keys[n_keys].x = x;
        keys[n_keys].y = y;
        keys[n_keys].w = w;
        keys[n_keys].h = KEY_H;
        keys[n_keys].def = &row[i];
        keys[n_keys].ctrl = b;
        n_keys++;

        x += w + KEY_GAP;
    }
}

static void Criar_Teclado(void) {
    int y = KEY_Y0;
    Adicionar_Linha(ROW0, NROW0, y); y += ROW_STEP;
    Adicionar_Linha(ROW1, NROW1, y); y += ROW_STEP;
    Adicionar_Linha(ROW2, NROW2, y); y += ROW_STEP;
    Adicionar_Linha(ROW3, NROW3, y); y += ROW_STEP;
    Adicionar_Linha(ROW4, NROW4, y); y += ROW_STEP;
    Adicionar_Linha(ROW5, NROW5, y);
}

static int Key_Em(int px, int py) {
    for (int i = 0; i < n_keys; i++) {
        if (px >= keys[i].x && px < keys[i].x + keys[i].w &&
            py >= keys[i].y && py < keys[i].y + keys[i].h)
            return i;
    }
    return -1;
}

/* ============================================================================
   [12] MAIN
============================================================================ */

int main(int argc, char* argv[]) {
    (void)argc; (void)argv;

    static int mouse_hold_timer = 0;
    static int click_cooldown = 0, click_quiet = 0, mouse_down = 0;
    static int key_press_idx = -1;
    bool primeiro_desenho = true;

    graphics_init_app(WIN_W, WIN_H);
    wm_init();

    my_app_slot = OS_IPC_RegisterApp(APP_TITLE, WIN_W, WIN_H);
    if (my_app_slot == -1) return -1;

    graphics_set_slot(my_app_slot);
    GUI_InitApplication(&MyApp, my_app_slot, "Teclado Virtual OS v3.0", WIN_W, WIN_H);

    if (MyApp.MainWindow)
        gui_set_prop(MyApp.MainWindow, PROP_COLOR, COR_JANELA);

    //GUI_CreateLabel(&MyApp, 10, 30, "Ultimas teclas enviadas:");
    Visor = GUI_CreateMemo(&MyApp, VISOR_X, VISOR_Y, VISOR_W, VISOR_H);
    if (Visor && Visor->KernelHandle)
        gui_set_prop((void*)Visor->KernelHandle, PROP_COLOR, COR_VISOR);

   /* LblDestino = GUI_CreateLabel(&MyApp, 10,  340, "Enviando para: nenhum");
    LblModo    = GUI_CreateLabel(&MyApp, 10,  362, "shift caps ctrl");
    LblStatus  = GUI_CreateLabel(&MyApp, 10,  384, "Pronto.");

    GUI_CreateLabel(&MyApp, 400, 362, "Acento: clique e depois a vogal");
    GUI_CreateLabel(&MyApp, 400, 384, "Espaco solta o acento puro");*/

    Criar_Teclado();
    Atualizar_Rotulos();

    ultimo_foco_real = IPC_CONTROL->active_focus_slot;
    if (ultimo_foco_real == my_app_slot) ultimo_foco_real = -1;

    Set_Status("Clique nas teclas. O app com foco recebe.");
    Atualizar_Labels();
    Flush_Grafico_Janela();

    while (1) {
        if (IPC_WINDOW_LIST[my_app_slot].is_active == 0) {
            Tratar_Fechamento_Software();
            break;
        }

        bool redraw = false;
        if (primeiro_desenho) { primeiro_desenho = false; redraw = true; }

        /* ================================================================
           NUNCA reter o foco. Se o Explorer apontou para nos, devolvemos.
           ================================================================ */
        int foco_agora = IPC_CONTROL->active_focus_slot;

        if (foco_agora != my_app_slot && foco_agora >= 0 &&
            foco_agora < MAX_EXTERNAL_APPS &&
            IPC_WINDOW_LIST[foco_agora].is_active) {
            if (foco_agora != ultimo_foco_real) {
                ultimo_foco_real = foco_agora;
                Atualizar_Labels();
                redraw = true;
            }
        }
        else if (foco_agora == my_app_slot) {
            ipc_lock(&IPC_CONTROL->lock);
            if (ultimo_foco_real >= 0 && ultimo_foco_real < MAX_EXTERNAL_APPS &&
                IPC_WINDOW_LIST[ultimo_foco_real].is_active) {
                IPC_CONTROL->active_focus_slot = ultimo_foco_real;
            } else {
                IPC_CONTROL->active_focus_slot = -1;
            }
            ipc_unlock(&IPC_CONTROL->lock);
            redraw = true;
        }

        if (MyApp.MainWindow)
            ((TForm*)MyApp.MainWindow)->ActiveFocus = false;

        Fila_Bombear();

        /* ================================================================
           MOUSE: hit-test proprio. GUI_ProcessMouseClick roubaria o foco.
           ================================================================ */
        if (click_cooldown > 0) click_cooldown--;

        if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
            IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
            click_quiet = 0;

            int rx = IPC_WINDOW_LIST[my_app_slot].local_click_x;
            int ry = IPC_WINDOW_LIST[my_app_slot].local_click_y;

            int idx = Key_Em(rx, ry);

            if (idx >= 0 && click_cooldown == 0) {
                click_cooldown   = 5;
                mouse_hold_timer = 2;
                mouse_down = 1;
                key_press_idx = idx;

                if (keys[idx].ctrl && keys[idx].ctrl->KernelHandle)
                    gui_set_prop((void*)keys[idx].ctrl->KernelHandle, PROP_STATE, 2);

                Pressionar(keys[idx].def);
                redraw = true;
            }
        } else {
            if (click_quiet < 3) click_quiet++;
        }

        if (mouse_hold_timer > 0) {
            mouse_hold_timer--;
            if (mouse_hold_timer == 0) {
                if (key_press_idx >= 0 && keys[key_press_idx].ctrl &&
                    keys[key_press_idx].ctrl->KernelHandle) {
                    gui_set_prop((void*)keys[key_press_idx].ctrl->KernelHandle,
                                 PROP_STATE, 0);
                }
                key_press_idx = -1;
                redraw = true;
            }
        }

        if (click_quiet >= 3 && mouse_down) {
            mouse_down = 0;
            redraw = true;
        }

        if (redraw) Flush_Grafico_Janela();
        sys_sleep(16);
    }

    sys_exit();
    return 0;
}
