/* ============================================================================
   GERENCIADOR DE DISPOSITIVOS v1.1 - LBF-OS64BITS
   Nativo Ring 3 - sem libc

   Correcao v1.1 (arrasto de selecao no Filtro e nos Detalhes):
   O mouse_hold_timer engolia os eventos de arrasto. Como o Explorer reenvia
   has_click_event a cada ~10ms enquanto o botao esta segurado, e o timer so
   liberava a cada 2 frames, dois de cada tres movimentos eram descartados.
   Pior: quando o timer zerava chamava o release do mouse, matando o arrasto.

   Agora:
   - FilterEdit / DetailMemo: TODO evento passa, sem timer
   - Botoes e Lista: debounce mantido
   - GUI_MouseRelease so apos 3 frames SEM evento nenhum (~48ms)

   Tambem: DetailMemo com fundo branco (o kernel desenha texto preto).

   Visual alinhado ao Gerenciador de Arquivos:
   - Fundo cinza classico (0xC0C0C0)
   - ListView com icones por classe PCI + coluna de IDs
   - Painel de detalhes do dispositivo selecionado
   - Barra de status com contagem por categoria
   - Duplo clique / Enter alternam entre lista e detalhes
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
   [1] CONFIGURACAO E ESTADO
============================================================================ */

#define APP_TITLE      "Gerenciador de Dispositivos v1.1"

#define WIN_W          780
#define WIN_H          520

#define MAX_DEVICES    256
#define NAME_LEN       64
#define MSG_LEN        256

#define KEY_UP         17
#define KEY_DOWN       18
#define KEY_ESC        27
#define KEY_F5         133

#define DBLCLICK_TICKS 45

/* [NOVO v1.1] Release por quiet frames */
#define MOUSE_QUIET_RELEASE 3

/* Estrutura identica a barramento_pci.h — byte a byte */
typedef struct {
    uint8_t  bus;
    uint8_t  slot;
    uint8_t  func;
    uint16_t vendor_id;
    uint16_t device_id;
    uint8_t  class_id;
    uint8_t  subclass_id;
    uint8_t  prog_if;
    uint8_t  encontrado;
} __attribute__((packed)) pci_device_t;

int my_app_slot = -1;
TGUIEnvironment MyApp;

static TGUIControl* BtnScan     = NULL;
static TGUIControl* BtnRescan   = NULL;
static TGUIControl* FilterEdit  = NULL;
static TGUIControl* DevList     = NULL;
static TGUIControl* DetailMemo  = NULL;
static TGUIControl* LblDetail   = NULL;
static TGUIControl* LabelStatus = NULL;

/* Copia local dos dispositivos: a ListView so guarda nome/tamanho/attr,
   entao mantemos os campos PCI aqui, indexados igual a lista. */
static pci_device_t g_dev[MAX_DEVICES];
static int  g_dev_count = 0;

static int  g_sel_idx   = -1;
static int  g_last_idx  = -1;
static int  g_last_tick = 0;
static int  g_now_tick  = 0;

static void Escanear_Barramento(void);
static void Mostrar_Detalhes(int idx);

/* ============================================================================
   [2] HELPERS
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

static char up_ascii(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

static bool has_ci(const char* hay, const char* needle) {
    if (!needle || !needle[0]) return true;
    if (!hay) return false;

    int lh = (int)strlen(hay), ln = (int)strlen(needle);
    if (ln > lh) return false;

    for (int i = 0; i <= lh - ln; i++) {
        int j = 0;
        while (j < ln && up_ascii(hay[i + j]) == up_ascii(needle[j])) j++;
        if (j == ln) return true;
    }
    return false;
}

static const char* edit_text(TGUIControl* e) {
    const char* t = e ? GUI_Edit_GetText(e) : NULL;
    return t ? t : "";
}

static void copy_edit(char* out, size_t n, TGUIControl* e) {
    s_copy(out, n, edit_text(e));
}

static void Label_SetText(TGUIControl* lbl, const char* text) {
    if (!lbl || !lbl->KernelHandle || !text) return;
    gui_set_prop((void*)lbl->KernelHandle, PROP_CAPTION, (uintptr_t)text);
}

/* Hex com zeros a esquerda, sem libc */
static void hex_pad(char* out, size_t n, uint32_t val, int digits) {
    if (!out || n == 0) return;

    char tmp[16];
    itoa(val, tmp, 16);

    int len = (int)strlen(tmp);
    out[0] = '\0';
    s_cat(out, n, "0x");

    for (int i = len; i < digits; i++) s_cat(out, n, "0");
    s_cat(out, n, tmp);
}

static void Focus_Set(TGUIControl* ctrl) {
    if (!ctrl || !ctrl->KernelHandle) return;
    MyApp.ActiveFocus = ctrl;
    g_focused_control = (void*)ctrl->KernelHandle;
    gui_set_prop((void*)ctrl->KernelHandle, PROP_SET_FOCUS, 1);
}

static bool Focus_Is(TGUIControl* ctrl) {
    return ctrl && MyApp.ActiveFocus == ctrl;
}

static void Button_Press(TGUIControl* b) {
    if (b && b->KernelHandle)
        gui_set_prop((void*)b->KernelHandle, PROP_STATE, 2);
}

static void Buttons_Release(void) {
    TGUIControl* btns[] = { BtnScan, BtnRescan };
    for (size_t i = 0; i < sizeof(btns) / sizeof(btns[0]); i++)
        if (btns[i] && btns[i]->KernelHandle)
            gui_set_prop((void*)btns[i]->KernelHandle, PROP_STATE, 0);
}

/* [NOVO v1.1] O ponto caiu num Edit ou Memo? Esses precisam de TODO evento
   para o arrasto de selecao funcionar. Botoes e Lista usam debounce. */
static bool Clique_Em_Texto(int rx, int ry) {
    TGUIControl* alvos[] = { FilterEdit, DetailMemo };
    for (size_t i = 0; i < sizeof(alvos) / sizeof(alvos[0]); i++) {
        TGUIControl* c = alvos[i];
        if (c && rx >= c->Left && rx < c->Left + c->Width &&
                 ry >= c->Top  && ry < c->Top  + c->Height) return true;
    }
    return false;
}

/* ============================================================================
   [3] DECODIFICACAO PCI
============================================================================ */

static const char* Classe_PCI(uint8_t cls) {
    switch (cls) {
        case 0x00: return "Pre-classificado";
        case 0x01: return "Armazenamento";
        case 0x02: return "Rede";
        case 0x03: return "Video";
        case 0x04: return "Multimedia";
        case 0x05: return "Memoria";
        case 0x06: return "Ponte (Bridge)";
        case 0x07: return "Comunicacao";
        case 0x08: return "Periferico de Sistema";
        case 0x09: return "Entrada (HID)";
        case 0x0A: return "Docking Station";
        case 0x0B: return "Processador";
        case 0x0C: return "Barramento Serial";
        case 0x0D: return "Sem fio";
        case 0x0E: return "I2O";
        case 0x0F: return "Satelite";
        case 0x10: return "Criptografia";
        case 0x11: return "Aquisicao de Dados";
        default:   return "Desconhecido";
    }
}

/* Subclasse: refina o nome dentro da classe */
static const char* Subclasse_PCI(uint8_t cls, uint8_t sub) {
    if (cls == 0x01) {
        switch (sub) {
            case 0x00: return "SCSI";
            case 0x01: return "IDE";
            case 0x02: return "Floppy";
            case 0x03: return "IPI";
            case 0x04: return "RAID";
            case 0x05: return "ATA";
            case 0x06: return "SATA";
            case 0x07: return "SAS";
            case 0x08: return "NVMe";
            default:   return "Generico";
        }
    }
    if (cls == 0x02) {
        switch (sub) {
            case 0x00: return "Ethernet";
            case 0x01: return "Token Ring";
            case 0x02: return "FDDI";
            case 0x03: return "ATM";
            case 0x04: return "ISDN";
            case 0x80: return "Outro";
            default:   return "Generico";
        }
    }
    if (cls == 0x03) {
        switch (sub) {
            case 0x00: return "VGA";
            case 0x01: return "XGA";
            case 0x02: return "3D";
            default:   return "Generico";
        }
    }
    if (cls == 0x04) {
        switch (sub) {
            case 0x00: return "Video";
            case 0x01: return "Audio";
            case 0x02: return "Telefonia";
            case 0x03: return "Audio HD";
            default:   return "Generico";
        }
    }
    if (cls == 0x06) {
        switch (sub) {
            case 0x00: return "Host Bridge";
            case 0x01: return "ISA Bridge";
            case 0x02: return "EISA Bridge";
            case 0x03: return "MCA Bridge";
            case 0x04: return "PCI-PCI";
            case 0x05: return "PCMCIA";
            case 0x06: return "NuBus";
            case 0x07: return "CardBus";
            default:   return "Generico";
        }
    }
    if (cls == 0x08) {
        switch (sub) {
            case 0x00: return "PIC";
            case 0x01: return "DMA";
            case 0x02: return "Timer";
            case 0x03: return "RTC";
            case 0x04: return "Hot Plug";
            default:   return "Generico";
        }
    }
    if (cls == 0x0C) {
        switch (sub) {
            case 0x00: return "FireWire";
            case 0x01: return "ACCESS.bus";
            case 0x02: return "SSA";
            case 0x03: return "USB";
            case 0x05: return "SMBus";
            default:   return "Generico";
        }
    }
    return "---";
}

/* Nome amigavel do fabricante quando conhecido */
static const char* Fabricante(uint16_t vendor) {
    switch (vendor) {
        case 0x8086: return "Intel Corporation";
        case 0x10DE: return "NVIDIA Corporation";
        case 0x1002: return "AMD / ATI";
        case 0x1022: return "AMD";
        case 0x1234: return "QEMU / Bochs";
        case 0x15AD: return "VMware";
        case 0x80EE: return "VirtualBox (InnoTek)";
        case 0x1AF4: return "Red Hat / VirtIO";
        case 0x10EC: return "Realtek Semiconductor";
        case 0x14E4: return "Broadcom";
        case 0x1B36: return "Red Hat / QEMU";
        case 0x1106: return "VIA Technologies";
        case 0x1039: return "Silicon Integrated Systems";
        case 0x104C: return "Texas Instruments";
        case 0x11AB: return "Marvell";
        case 0x106B: return "Apple Inc.";
        case 0x108E: return "Sun Microsystems";
        case 0x1013: return "Cirrus Logic";
        case 0x1274: return "Ensoniq";
        case 0x8087: return "Intel (modems)";
        default:     return "Fabricante nao catalogado";
    }
}

/* Interface USB: prog_if diz qual controladora */
static const char* ProgIF_USB(uint8_t prog) {
    switch (prog) {
        case 0x00: return "UHCI";
        case 0x10: return "OHCI";
        case 0x20: return "EHCI (USB 2.0)";
        case 0x30: return "xHCI (USB 3.x)";
        case 0x80: return "Unspecified";
        case 0xFE: return "USB Device";
        default:   return "---";
    }
}

/* Nome curto exibido na lista */
static void Nome_Dispositivo(char* out, size_t n, const pci_device_t* d) {
    if (!out || n == 0 || !d) return;

    const char* sub = Subclasse_PCI(d->class_id, d->subclass_id);

    out[0] = '\0';

    if (d->class_id == 0x0C && d->subclass_id == 0x03) {
        s_cat(out, n, "USB ");
        s_cat(out, n, ProgIF_USB(d->prog_if));
        return;
    }

    if (sub && strcmp(sub, "---") != 0 && strcmp(sub, "Generico") != 0) {
        s_cat(out, n, sub);
    } else {
        s_cat(out, n, Classe_PCI(d->class_id));
    }
}

/* ============================================================================
   [4] VARREDURA
============================================================================ */

static void Atualizar_Status(void) {
    int discos = 0, redes = 0, video = 0, usb = 0, pontes = 0;

    for (int i = 0; i < g_dev_count; i++) {
        switch (g_dev[i].class_id) {
            case 0x01: discos++; break;
            case 0x02: redes++;  break;
            case 0x03: video++;  break;
            case 0x0C: usb++;    break;
            case 0x06: pontes++; break;
            default: break;
        }
    }

    char n[16], st[MSG_LEN];
    st[0] = '\0';

    IntToStr(g_dev_count, n);
    s_cat(st, sizeof(st), n);
    s_cat(st, sizeof(st), " dispositivos | ");

    IntToStr(pontes, n); s_cat(st, sizeof(st), n); s_cat(st, sizeof(st), " pontes | ");
    IntToStr(discos, n); s_cat(st, sizeof(st), n); s_cat(st, sizeof(st), " disco | ");
    IntToStr(redes,  n); s_cat(st, sizeof(st), n); s_cat(st, sizeof(st), " rede | ");
    IntToStr(video,  n); s_cat(st, sizeof(st), n); s_cat(st, sizeof(st), " video | ");
    IntToStr(usb,    n); s_cat(st, sizeof(st), n); s_cat(st, sizeof(st), " serial");

    Label_SetText(LabelStatus, st);
}

static void Preencher_Lista(void) {
    if (!DevList) return;

    GUI_ListView_Clear(DevList);
    g_sel_idx = -1;

    char filter[NAME_LEN];
    copy_edit(filter, sizeof(filter), FilterEdit);

    for (int i = 0; i < g_dev_count; i++) {
        char nome[NAME_LEN];
        Nome_Dispositivo(nome, sizeof(nome), &g_dev[i]);

        /* O filtro procura no nome, na classe e no fabricante */
        if (filter[0]) {
            char alvo[MSG_LEN];
            alvo[0] = '\0';
            s_cat(alvo, sizeof(alvo), nome);
            s_cat(alvo, sizeof(alvo), " ");
            s_cat(alvo, sizeof(alvo), Classe_PCI(g_dev[i].class_id));
            s_cat(alvo, sizeof(alvo), " ");
            s_cat(alvo, sizeof(alvo), Fabricante(g_dev[i].vendor_id));

            if (!has_ci(alvo, filter)) continue;
        }

        /* Size carrega o par vendor:device para a coluna direita da lista.
           Attributes = class_id, usado pelo lv_icon_for_name. */
        uint32_t ids = ((uint32_t)g_dev[i].vendor_id << 16) | g_dev[i].device_id;

        GUI_ListView_AddItem(DevList, nome, ids, g_dev[i].class_id);
    }
}

static void Escanear_Barramento(void) {
    g_dev_count = 0;

    for (int index = 0; index < MAX_DEVICES; index++) {
        pci_device_t dev;
        memset(&dev, 0, sizeof(dev));

        int rc = sys_get_pci_device(index, (uintptr_t)&dev);
        if (rc == -1) break;

        g_dev[g_dev_count++] = dev;
    }

    Preencher_Lista();
    Atualizar_Status();

    if (DetailMemo) GUI_Memo_Clear(DetailMemo);
    Label_SetText(LblDetail, "Detalhes: (selecione um dispositivo)");

    if (g_dev_count == 0 && DetailMemo) {
        GUI_Memo_AddStr(DetailMemo, "Nenhum dispositivo PCI reportado.\n");
        GUI_Memo_AddStr(DetailMemo, "Verifique se sys_get_pci_device esta\n");
        GUI_Memo_AddStr(DetailMemo, "disponivel nesta versao do kernel.\n");
    }
}

static void OnScan(void* s)   { (void)s; Escanear_Barramento(); }
static void OnRescan(void* s) { (void)s; Escanear_Barramento(); }

/* ============================================================================
   [5] PAINEL DE DETALHES
============================================================================ */

static void Linha(char* buf, size_t n, const char* rotulo, const char* valor) {
    buf[0] = '\0';
    s_cat(buf, n, rotulo);
    s_cat(buf, n, valor);
    s_cat(buf, n, "\n");
}

static void Mostrar_Detalhes(int idx) {
    if (!DetailMemo) return;
    if (idx < 0 || idx >= g_dev_count) return;

    const pci_device_t* d = &g_dev[idx];

    GUI_Memo_Clear(DetailMemo);

    char linha[MSG_LEN], hx[32], num[16];

    /* --- Identificacao --- */
    GUI_Memo_AddStr(DetailMemo, "== IDENTIFICACAO ==\n");

    hex_pad(hx, sizeof(hx), d->vendor_id, 4);
    Linha(linha, sizeof(linha), "Vendor ID : ", hx);
    GUI_Memo_AddStr(DetailMemo, linha);

    hex_pad(hx, sizeof(hx), d->device_id, 4);
    Linha(linha, sizeof(linha), "Device ID : ", hx);
    GUI_Memo_AddStr(DetailMemo, linha);

    Linha(linha, sizeof(linha), "Fabricante: ", Fabricante(d->vendor_id));
    GUI_Memo_AddStr(DetailMemo, linha);

    /* --- Localizacao --- */
    GUI_Memo_AddStr(DetailMemo, "\n== LOCALIZACAO (B:S:F) ==\n");

    char bsf[32];
    bsf[0] = '\0';
    hex_pad(hx, sizeof(hx), d->bus, 2);  s_cat(bsf, sizeof(bsf), hx); s_cat(bsf, sizeof(bsf), ":");
    hex_pad(hx, sizeof(hx), d->slot, 2); s_cat(bsf, sizeof(bsf), hx); s_cat(bsf, sizeof(bsf), ":");
    hex_pad(hx, sizeof(hx), d->func, 2); s_cat(bsf, sizeof(bsf), hx);

    Linha(linha, sizeof(linha), "Endereco  : ", bsf);
    GUI_Memo_AddStr(DetailMemo, linha);

    IntToStr(d->bus, num);
    Linha(linha, sizeof(linha), "Barramento: ", num);
    GUI_Memo_AddStr(DetailMemo, linha);

    IntToStr(d->slot, num);
    Linha(linha, sizeof(linha), "Slot      : ", num);
    GUI_Memo_AddStr(DetailMemo, linha);

    IntToStr(d->func, num);
    Linha(linha, sizeof(linha), "Funcao    : ", num);
    GUI_Memo_AddStr(DetailMemo, linha);

    /* --- Classificacao --- */
    GUI_Memo_AddStr(DetailMemo, "\n== CLASSIFICACAO ==\n");

    hex_pad(hx, sizeof(hx), d->class_id, 2);
    Linha(linha, sizeof(linha), "Classe    : ", hx);
    GUI_Memo_AddStr(DetailMemo, linha);

    Linha(linha, sizeof(linha), "Categoria : ", Classe_PCI(d->class_id));
    GUI_Memo_AddStr(DetailMemo, linha);

    hex_pad(hx, sizeof(hx), d->subclass_id, 2);
    Linha(linha, sizeof(linha), "Subclasse : ", hx);
    GUI_Memo_AddStr(DetailMemo, linha);

    Linha(linha, sizeof(linha), "Tipo      : ", Subclasse_PCI(d->class_id, d->subclass_id));
    GUI_Memo_AddStr(DetailMemo, linha);

    hex_pad(hx, sizeof(hx), d->prog_if, 2);
    Linha(linha, sizeof(linha), "Prog IF   : ", hx);
    GUI_Memo_AddStr(DetailMemo, linha);

    if (d->class_id == 0x0C && d->subclass_id == 0x03) {
        Linha(linha, sizeof(linha), "Interface : ", ProgIF_USB(d->prog_if));
        GUI_Memo_AddStr(DetailMemo, linha);
    }

    /* --- Estado --- */
    GUI_Memo_AddStr(DetailMemo, "\n== ESTADO ==\n");
    Linha(linha, sizeof(linha), "Presente  : ", d->encontrado ? "sim" : "nao");
    GUI_Memo_AddStr(DetailMemo, linha);

    IntToStr(idx, num);
    Linha(linha, sizeof(linha), "Indice    : ", num);
    GUI_Memo_AddStr(DetailMemo, linha);

    /* Cabecalho do painel */
    char cap[MSG_LEN], nome[NAME_LEN];
    Nome_Dispositivo(nome, sizeof(nome), d);
    cap[0] = '\0';
    s_cat(cap, sizeof(cap), "Detalhes: ");
    s_cat(cap, sizeof(cap), nome);
    s_cat(cap, sizeof(cap), "  [");
    s_cat(cap, sizeof(cap), bsf);
    s_cat(cap, sizeof(cap), "]");
    Label_SetText(LblDetail, cap);
}

/* ============================================================================
   [6] SELECAO, DUPLO CLIQUE, TECLADO
============================================================================ */

/* A lista pode estar filtrada, entao o indice visual nao bate com g_dev[].
   Reconstruimos o mapeamento percorrendo o filtro de novo. */
static int Indice_Real(int idx_visual) {
    if (idx_visual < 0) return -1;

    char filter[NAME_LEN];
    copy_edit(filter, sizeof(filter), FilterEdit);

    int visivel = 0;

    for (int i = 0; i < g_dev_count; i++) {
        if (filter[0]) {
            char nome[NAME_LEN], alvo[MSG_LEN];
            Nome_Dispositivo(nome, sizeof(nome), &g_dev[i]);
            alvo[0] = '\0';
            s_cat(alvo, sizeof(alvo), nome);
            s_cat(alvo, sizeof(alvo), " ");
            s_cat(alvo, sizeof(alvo), Classe_PCI(g_dev[i].class_id));
            s_cat(alvo, sizeof(alvo), " ");
            s_cat(alvo, sizeof(alvo), Fabricante(g_dev[i].vendor_id));
            if (!has_ci(alvo, filter)) continue;
        }

        if (visivel == idx_visual) return i;
        visivel++;
    }
    return -1;
}

static void Apply_Selection(int idx_visual, bool allow_open) {
    if (!DevList) return;

    int count = GUI_ListView_GetCount(DevList);
    if (idx_visual < 0 || idx_visual >= count) {
        g_sel_idx = -1;
        return;
    }

    int real = Indice_Real(idx_visual);
    if (real < 0) return;

    g_sel_idx = real;

    bool dbl = allow_open &&
               idx_visual == g_last_idx &&
               (g_now_tick - g_last_tick) >= 0 &&
               (g_now_tick - g_last_tick) <= DBLCLICK_TICKS;

    g_last_idx  = idx_visual;
    g_last_tick = g_now_tick;

    Mostrar_Detalhes(real);

    /* Duplo clique leva o foco para o painel de detalhes */
    if (dbl && DetailMemo) Focus_Set(DetailMemo);
}

static void OnListClick(void* sender, int index) {
    (void)sender;
    Apply_Selection(index, true);
}

static void List_Move(int delta) {
    if (!DevList) return;
    int count = GUI_ListView_GetCount(DevList);
    if (count <= 0) return;

    int idx = DevList->LVItemIndex;
    if (idx < 0) idx = (delta > 0) ? 0 : count - 1;
    else idx += delta;

    GUI_ListView_SetIndex(DevList, idx);
    Apply_Selection(DevList->LVItemIndex, false);
}

static bool Handle_App_Key(char key) {
    if (key == 0) return false;
    unsigned char ukey = (unsigned char)key;

    if (ukey == KEY_F5) { Escanear_Barramento(); return true; }

    if (key == '\n' || key == '\r') {
        if (Focus_Is(FilterEdit)) { Preencher_Lista(); return true; }
        if (Focus_Is(DevList)) {
            if (g_sel_idx >= 0) {
                Mostrar_Detalhes(g_sel_idx);
                if (DetailMemo) Focus_Set(DetailMemo);
            }
            return true;
        }
    }

    if (Focus_Is(DevList)) {
        if (ukey == KEY_UP)   { List_Move(-1); return true; }
        if (ukey == KEY_DOWN) { List_Move(+1); return true; }
    }

    /* Esc volta dos detalhes para a lista */
    if (ukey == KEY_ESC && DevList) {
        Focus_Set(DevList);
        return true;
    }

    return false;
}

/* ============================================================================
   [7] JANELA, LAYOUT E LOOP
============================================================================ */

typedef struct {
    uint8_t dummy[sizeof(IPC_WINDOW_LIST[0])];
    volatile uint8_t fila_teclado_virtual;
    volatile uint8_t tem_evento_teclado;
} __attribute__((packed)) AppWindowInfoExtended;

static char Obter_Tecla_Entrada(void) {
    if (my_app_slot < 0) return 0;

    AppWindowInfoExtended* ext =
        (AppWindowInfoExtended*)&IPC_WINDOW_LIST[my_app_slot];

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

static void Criar_Layout(void) {
    /* --- Linha 1: acoes + filtro --- */
    BtnScan   = GUI_CreateButton(&MyApp, 10,  38, 190, 26, "Escanear PCI", OnScan);
    BtnRescan = GUI_CreateButton(&MyApp, 208, 38, 110, 26, "Reler",       OnRescan);

    GUI_CreateLabel(&MyApp, 330, 43, "Filtro:");
    FilterEdit = GUI_CreateEdit(&MyApp, 380, 38, 160, 25, "", NULL);

    GUI_CreateLabel(&MyApp, 552, 43, "F5 = reescanear");

    /* --- Lista de dispositivos (esquerda) --- */
    GUI_CreateLabel(&MyApp, 10, 72, "Dispositivos no barramento:");
    DevList = GUI_CreateListViewEx(&MyApp, 10, 90, 400, 340, OnListClick);

    /* --- Painel de detalhes (direita) --- */
    LblDetail = GUI_CreateLabel(&MyApp, 424, 72, "Detalhes: (selecione um dispositivo)");
    DetailMemo = GUI_CreateMemo(&MyApp, 424, 90, 346, 340);

    /* [FIX v1.1] Fundo branco: o kernel desenha texto preto */
    if (DetailMemo && DetailMemo->KernelHandle)
        gui_set_prop((void*)DetailMemo->KernelHandle, PROP_COLOR, 0xFFFFFF);

    /* --- Status --- */
    LabelStatus = GUI_CreateLabel(&MyApp, 10, 442, "0 dispositivos");

    GUI_CreateLabel(&MyApp, 10, 464,
        "Setas navegam | Enter abre detalhes | Esc volta | Arrastar seleciona texto");
}

int main(int argc, char* argv[]) {
    (void)argc; (void)argv;

    static int ultimo_x = 0, ultimo_y = 0, mouse_hold_timer = 0;
    static int quiet_frames = MOUSE_QUIET_RELEASE;
    static bool mouse_solto = true;
    bool primeiro_desenho = true;
    bool ultimo_estado_foco = false;

    graphics_init_app(WIN_W, WIN_H);
    wm_init();

    my_app_slot = OS_IPC_RegisterApp(APP_TITLE, WIN_W, WIN_H);
    if (my_app_slot == -1) return -1;

    graphics_set_slot(my_app_slot);
    GUI_InitApplication(&MyApp, my_app_slot, APP_TITLE, WIN_W, WIN_H);

    /* Fundo cinza classico, igual ao Gerenciador de Arquivos */
    if (MyApp.MainWindow)
        gui_set_prop(MyApp.MainWindow, PROP_COLOR, 0xC0C0C0);

    Criar_Layout();

    Focus_Set(DevList);

    /* Varredura inicial automatica */
    Escanear_Barramento();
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

        /* Foco nao e forcado de volta: evita disputa de Z-Order com outros apps */

        if (focado) {
            char key = Obter_Tecla_Entrada();
            if (key != 0) {
                if (!Handle_App_Key(key)) GUI_ProcessKeyboard(&MyApp, key);
                redraw = true;
            }
        }

        /* ================================================================
           MOUSE — dois caminhos:
           - Edit/Memo: TODO evento passa (arrasto precisa disso)
           - Botao/Lista: debounce de 2 frames
           O release so acontece apos MOUSE_QUIET_RELEASE frames sem evento.
           ================================================================ */
        if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
            IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
            quiet_frames = 0;
            mouse_solto = false;

            if (focado) {
                int rx = IPC_WINDOW_LIST[my_app_slot].local_click_x;
                int ry = IPC_WINDOW_LIST[my_app_slot].local_click_y;
                ultimo_x = rx; ultimo_y = ry;

                if (Clique_Em_Texto(rx, ry)) {
                    /* Sem timer: cada movimento alimenta o arrasto */
                    mouse_hold_timer = 0;
                    events_process_mouse(rx, ry, 1, 0);
                    if (GUI_ProcessMouseClick(&MyApp, rx, ry)) redraw = true;
                }
                else if (mouse_hold_timer == 0) {
                    mouse_hold_timer = 2;

                    TGUIControl* btns[] = { BtnScan, BtnRescan };
                    for (size_t i = 0; i < sizeof(btns) / sizeof(btns[0]); i++) {
                        TGUIControl* b = btns[i];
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
            if (quiet_frames < MOUSE_QUIET_RELEASE) quiet_frames++;
        }

        if (mouse_hold_timer > 0) {
            mouse_hold_timer--;
            if (mouse_hold_timer == 0) { Buttons_Release(); redraw = true; }
        }

        /* Release real: alguns frames SEM evento nenhum.
           Antes era no timer, o que matava o arrasto a cada 2 frames. */
        if (quiet_frames >= MOUSE_QUIET_RELEASE && !mouse_solto) {
            events_process_mouse(ultimo_x, ultimo_y, 0, 0);
            GUI_MouseRelease(&MyApp);
            mouse_solto = true;
            redraw = true;
        }

        if (redraw) Flush_Grafico_Janela();
        sys_sleep(focado ? 16 : 32);
    }

    sys_exit();
    return 0;
}
