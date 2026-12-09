/* ============================================================================
CONVERSOR ELF PARA BINÁRIO E ASSEMBLY v0.4.1 - LBF OS (Nativo Ring 3 - Sem libc)
Correção: Ajuste milimétrico nas coordenadas X dos botões da linha 2 
(Assembly, Binário Hex, Limpar e Salvar Saída) para eliminar sobreposição.
============================================================================ */
#include "sdk/libgui.h"
#include "../system/graphics.h"
#include "../gui/wm.h"
#include "../system/string.h"
#include "../system/liblib.h"
#include "components/TOS_IPC.h"
#include "../system/sysutils.h"
#include "../system/utf_8.h"

void gui_draw_form(TForm* form);
void gui_render_form(TForm* form);
extern void events_process_mouse(int x, int y, int pressed, int button);
extern void* g_focused_control;
extern void GUI_Memo_AddStr(TGUIControl* memo, const char* str);
extern void GUI_Memo_Clear(TGUIControl* memo);

int my_app_slot = -1;
TGUIEnvironment MyApp;
const int winWidth  = 600;
const int winHeight = 560;

TGUIControl* InputPathEdit = NULL;
TGUIControl* BtnProcess    = NULL;
TGUIControl* BtnAsm        = NULL;
TGUIControl* BtnBin        = NULL;
TGUIControl* BtnClear      = NULL;
TGUIControl* BtnSave       = NULL;
TGUIControl* OutputMemo    = NULL;
TGUIControl* LabelStatus   = NULL;

/* REGRA DE OURO PARA BOTOES: largura = strlen(caption)*10 + 15 */
#define BTN_W(caption) ((int)(sizeof(caption) - 1) * 10 + 15)

/* Buffer estático para conversão de strings UTF-8 / acentuação */
static char _utf8_buf[256];
static const char* UTF8(const char* s) {
    utf8_to_cp(s, _utf8_buf, sizeof(_utf8_buf));
    return _utf8_buf;
}

static uint8_t  file_buffer[65536];
static uint8_t  code_buffer[32768];
static size_t   code_size = 0;
static uint64_t entry_point = 0;

/* ---------------- Estruturas ELF64 ---------------- */
#define EI_NIDENT 16

typedef struct {
    unsigned char e_ident[EI_NIDENT];
    uint16_t      e_type;
    uint16_t      e_machine;
    uint32_t      e_version;
    uint64_t      e_entry;
    uint64_t      e_phoff;
    uint64_t      e_shoff;
    uint32_t      e_flags;
    uint16_t      e_ehsize;
    uint16_t      e_phentsize;
    uint16_t      e_phnum;
    uint16_t      e_shentsize;
    uint16_t      e_shnum;
    uint16_t      e_shstrndx;
} __attribute__((packed)) Elf64_Ehdr;

typedef struct {
    uint32_t      p_type;
    uint32_t      p_flags;
    uint64_t      p_offset;
    uint64_t      p_vaddr;
    uint64_t      p_paddr;
    uint64_t      p_filesz;
    uint64_t      p_memsz;
    uint64_t      p_align;
} __attribute__((packed)) Elf64_Phdr;

/* ---------------- IPC / Janela / Teclado ---------------- */
typedef struct {
    uint8_t dummy[sizeof(IPC_WINDOW_LIST[0])];
    volatile uint8_t fila_teclado_virtual;
    volatile uint8_t tem_evento_teclado;
} __attribute__((packed)) AppWindowInfoExtended;

char Obter_Tecla_Entrada(void) {
    AppWindowInfoExtended* ext_slot = (AppWindowInfoExtended*)&IPC_WINDOW_LIST[my_app_slot];
    if (ext_slot->tem_evento_teclado == 1) {
        char key = (char)ext_slot->fila_teclado_virtual;
        ext_slot->tem_evento_teclado = 0;
        return key;
    }
    return get_key();
}

void Flush_Grafico_Janela(void) {
    gui_draw_form((TForm*)MyApp.MainWindow);
    gui_render_form((TForm*)MyApp.MainWindow);
    OS_IPC_FlipBuffers(my_app_slot, winWidth, winHeight);
}

void Tratar_Fechamento_Software(void) {
    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_VISIBLE, 0);
    uint32_t* b0 = (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_0;
    uint32_t* b1 = (uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_1;
    if (b0) memset(b0, 0, winWidth * winHeight * 4);
    if (b1) memset(b1, 0, winWidth * winHeight * 4);
    IPC_WINDOW_LIST[my_app_slot].is_active = 0;
    sys_sleep(50);
}

static const char* edit_text(TGUIControl* e) {
    const char* t = e ? GUI_Edit_GetText(e) : NULL;
    return t ? t : "";
}

static void Set_Status(const char* msg) {
    if (LabelStatus) {
        char b[160];
        utf8_to_cp(msg, b, sizeof(b));
        GUI_Edit_SetText(LabelStatus, b);
    }
}

static int dentro(TGUIControl* c, int x, int y) {
    return c && x >= c->Left && x < (c->Left + c->Width) && y >= c->Top && y < (c->Top + c->Height);
}

/* ---------------- Conversões auxiliares ---------------- */
static void byte_to_hex(uint8_t b, char* out) {
    const char* hex = "0123456789ABCDEF";
    out[0] = hex[(b >> 4) & 0x0F];
    out[1] = hex[b & 0x0F];
    out[2] = '\0';
}

/* ---------------- Disassembler x86_64 ---------------- */
static void Gerar_Assembly(void) {
    GUI_Memo_Clear(OutputMemo);
    if (code_size == 0) {
        GUI_Memo_AddStr(OutputMemo, "; Nenhum codigo ELF processado ou arquivo vazio.\n");
        return;
    }

    GUI_Memo_AddStr(OutputMemo, "; ========================================\n");
    GUI_Memo_AddStr(OutputMemo, "; DUMP ASSEMBLY (x86_64) - LBF OS\n");
    GUI_Memo_AddStr(OutputMemo, "; ========================================\n");

    size_t i = 0;
    while (i < code_size) {
        char line[128];
        uint8_t op = code_buffer[i];

        if (op == 0xC3) {
            GUI_Memo_AddStr(OutputMemo, "  ret\n");
            i++;
        } else if (op == 0x90) {
            GUI_Memo_AddStr(OutputMemo, "  nop\n");
            i++;
        } else if (op == 0x55) {
            GUI_Memo_AddStr(OutputMemo, "  push rbp\n");
            i++;
        } else if (op == 0x48 && i + 2 < code_size && code_buffer[i+1] == 0x89 && code_buffer[i+2] == 0xE5) {
            GUI_Memo_AddStr(OutputMemo, "  mov rbp, rsp\n");
            i += 3;
        } else if (op == 0x48 && i + 3 < code_size && code_buffer[i+1] == 0x83 && code_buffer[i+2] == 0xEC) {
            GUI_Memo_AddStr(OutputMemo, "  sub rsp, imm8\n");
            i += 4;
        } else if (op == 0x48 && i + 3 < code_size && code_buffer[i+1] == 0x83 && code_buffer[i+2] == 0xC4) {
            GUI_Memo_AddStr(OutputMemo, "  add rsp, imm8\n");
            i += 4;
        } else if (op == 0xE8) {
            GUI_Memo_AddStr(OutputMemo, "  call rel32\n");
            i += 5;
        } else if (op == 0xE9) {
            GUI_Memo_AddStr(OutputMemo, "  jmp rel32\n");
            i += 5;
        } else {
            char hex_byte[4];
            byte_to_hex(op, hex_byte);
            strcpy(line, "  db 0x");
            strcat(line, hex_byte);
            strcat(line, "\n");
            GUI_Memo_AddStr(OutputMemo, line);
            i++;
        }

        if (i > 1024) {
            GUI_Memo_AddStr(OutputMemo, "... [Disassembly truncado para exibicao]\n");
            break;
        }
    }
    Set_Status("Status: Exibindo código Assembly.");
}

/* ---------------- Binário Hex Dump ---------------- */
static void Gerar_Binario_Hex(void) {
    GUI_Memo_Clear(OutputMemo);
    if (code_size == 0) {
        GUI_Memo_AddStr(OutputMemo, "Nenhum binario disponivel.\n");
        return;
    }

    GUI_Memo_AddStr(OutputMemo, "========================================\n");
    GUI_Memo_AddStr(OutputMemo, " BINARIO PURO - HEX DUMP (.bin)\n");
    GUI_Memo_AddStr(OutputMemo, "========================================\n");

    size_t i = 0;
    while (i < code_size) {
        char line[80] = {0};
        char hex[4];
        for (int j = 0; j < 16 && (i + j) < code_size; j++) {
            byte_to_hex(code_buffer[i + j], hex);
            strcat(line, hex);
            strcat(line, " ");
        }
        strcat(line, "\n");
        GUI_Memo_AddStr(OutputMemo, line);
        i += 16;
        if (i > 1024) {
            GUI_Memo_AddStr(OutputMemo, "... [Hex dump truncado]\n");
            break;
        }
    }
    Set_Status("Status: Exibindo Hex Dump do Binário.");
}

/* ---------------- Processamento do ELF ---------------- */
void OnBtnProcessClick(void* sender) {
    (void)sender;
    const char* caminho = edit_text(InputPathEdit);
    if (!caminho || caminho[0] == '\0') {
        Set_Status("Erro: Informe o arquivo ELF!");
        return;
    }

    GUI_Memo_Clear(OutputMemo);
    Set_Status("Status: Lendo arquivo do disco...");

    file_info_t fi;
    uint32_t tam_arquivo = 0;
    if (sys_fat_stat(caminho, &fi) == 0) tam_arquivo = fi.size;

    memset(file_buffer, 0, sizeof(file_buffer));
    int bytes_lidos = sys_fat_read(caminho, (void*)file_buffer, sizeof(file_buffer) - 1);
    
    if (bytes_lidos <= 0) {
        Set_Status("Erro: Falha ao ler o arquivo ELF.");
        GUI_Memo_AddStr(OutputMemo, "Erro ao abrir o arquivo especificado.\n");
        return;
    }

    Elf64_Ehdr* ehdr = (Elf64_Ehdr*)file_buffer;
    if (ehdr->e_ident[0] != 0x7F || ehdr->e_ident[1] != 'E' ||
        ehdr->e_ident[2] != 'L'  || ehdr->e_ident[3] != 'F') {
        Set_Status("Erro: O arquivo não é um ELF válido!");
        GUI_Memo_AddStr(OutputMemo, "Erro: Assinatura \\x7FELF não encontrada.\n");
        return;
    }

    entry_point = ehdr->e_entry;

    code_size = 0;
    if (ehdr->e_phoff > 0 && ehdr->e_phnum > 0) {
        for (int i = 0; i < ehdr->e_phnum; i++) {
            Elf64_Phdr* phdr = (Elf64_Phdr*)(file_buffer + ehdr->e_phoff + (i * ehdr->e_phentsize));
            if (phdr->p_type == 1 && phdr->p_filesz > 0) {
                size_t to_copy = phdr->p_filesz;
                if (to_copy > sizeof(code_buffer)) to_copy = sizeof(code_buffer);
                if (phdr->p_offset + to_copy <= (size_t)bytes_lidos) {
                    memcpy(code_buffer, file_buffer + phdr->p_offset, to_copy);
                    code_size = to_copy;
                    break;
                }
            }
        }
    }

    if (code_size == 0 && bytes_lidos > 64) {
        code_size = bytes_lidos - 64;
        if (code_size > sizeof(code_buffer)) code_size = sizeof(code_buffer);
        memcpy(code_buffer, file_buffer + 64, code_size);
    }

    char msg[128];
    strcpy(msg, "Processado com sucesso! Código extraído: ");
    char num[16];
    IntToStr((int)code_size, num);
    strcat(msg, num);
    strcat(msg, " bytes.");
    Set_Status(msg);

    Gerar_Assembly();
}

/* ---------------- Outros Eventos de Botão ---------------- */
void OnBtnAsmClick(void* sender) { (void)sender; Gerar_Assembly(); }
void OnBtnBinClick(void* sender) { (void)sender; Gerar_Binario_Hex(); }
void OnBtnClearClick(void* sender) { (void)sender; GUI_Memo_Clear(OutputMemo); Set_Status("Status: Memo limpo."); }

void OnBtnSaveClick(void* sender) {
    (void)sender;
    if (code_size == 0) {
        Set_Status("Erro: Nada para salvar. Processe um ELF primeiro.");
        return;
    }
    int status = sys_fat_write("output.bin", (void*)code_buffer, (uint32_t)code_size);
    if (status == 0) {
        Set_Status("Status: Binário salvo com sucesso como output.bin!");
    } else {
        Set_Status("Erro ao gravar output.bin no disco.");
    }
}

/* ---------------- Main ---------------- */
int main(int argc, char* argv[]) {
    (void)argc; (void)argv;
    static int ultimo_x = 0, ultimo_y = 0;
    static int mouse_hold_timer = 0;
    static bool primeiro_desenho = true;
    static bool ultimo_estado_foco = false;
    void* ultimo_controle_focado = NULL;

    graphics_init_app(winWidth, winHeight);
    wm_init();
    my_app_slot = OS_IPC_RegisterApp("BinHex - ELF Converter", winWidth, winHeight);
    if (my_app_slot == -1) return -1;
    graphics_set_slot(my_app_slot);
    GUI_InitApplication(&MyApp, my_app_slot, "BinHex v0.4.1 - ELF Converter", winWidth, winHeight);
    if (MyApp.MainWindow) gui_set_prop(MyApp.MainWindow, PROP_COLOR, 0xC0C0C0);

    /* Linha 1 (y=38): Caminho do ELF + Botão Processar */
    GUI_CreateLabel(&MyApp, 10, 42, UTF8("ELF:"));
    InputPathEdit = GUI_CreateEdit(&MyApp, 45, 38, 365, 25, "gfile.elf", NULL);
    BtnProcess    = GUI_CreateButton(&MyApp, 420, 38, BTN_W("PROCESSAR"), 25, UTF8("PROCESSAR"), OnBtnProcessClick);

    /* Linha 2 (y=72): Botões com espaçamentos corrigidos horizontalmente sem encostar */
    /* ASSEMBLY: x=10, w=95 -> termina em 105 */
    BtnAsm   = GUI_CreateButton(&MyApp, 10,  72, BTN_W("ASSEMBLY"),     25, UTF8("ASSEMBLY"),    OnBtnAsmClick);
    /* BINÁRIO HEX: x=115, w=125 -> termina em 240 */
    BtnBin   = GUI_CreateButton(&MyApp, 115, 72, BTN_W("BINÁRIO HEX"),  25, UTF8("BINÁRIO HEX"), OnBtnBinClick);
    /* LIMPAR: x=250, w=75 -> termina em 325 */
    BtnClear = GUI_CreateButton(&MyApp, 250, 72, BTN_W("LIMPAR"),      25, UTF8("LIMPAR"),      OnBtnClearClick);
    /* SALVAR SAÍDA: x=335, w=135 -> termina em 470 */
    BtnSave  = GUI_CreateButton(&MyApp, 335, 72, BTN_W("SALVAR SAÍDA"), 25, UTF8("SALVAR SAÍDA"), OnBtnSaveClick);

    /* Status e Memo */
    LabelStatus = GUI_CreateLabel(&MyApp, 10, 105, UTF8("Status: Pronto para carregar ELF."));
    OutputMemo  = GUI_CreateMemo(&MyApp, 10, 135, 580, 410);
    gui_set_prop(OutputMemo, PROP_COLOR, 0x000000);

    g_focused_control = (void*)InputPathEdit;
    ultimo_controle_focado = (void*)InputPathEdit;
    gui_set_prop(InputPathEdit, PROP_SET_FOCUS, 1);
    Flush_Grafico_Janela();

    while (1) {
        if (IPC_WINDOW_LIST[my_app_slot].is_active == 0) { Tratar_Fechamento_Software(); break; }
        bool precisa_redesenhar = false;
        if (primeiro_desenho) { primeiro_desenho = false; precisa_redesenhar = true; }

        bool euTenhoFoco = (IPC_CONTROL->active_focus_slot == my_app_slot);
        if (euTenhoFoco != ultimo_estado_foco) {
            ultimo_estado_foco = euTenhoFoco;
            if (MyApp.MainWindow) ((TForm*)MyApp.MainWindow)->ActiveFocus = euTenhoFoco;
            precisa_redesenhar = true;
        }

        if (euTenhoFoco) {
            char key = Obter_Tecla_Entrada();
            if (key != 0) { 
                GUI_ProcessKeyboard(&MyApp, key); 
                precisa_redesenhar = true; 
            }
        }

        if (IPC_WINDOW_LIST[my_app_slot].has_click_event == 1) {
            IPC_WINDOW_LIST[my_app_slot].has_click_event = 0;
            if (euTenhoFoco && mouse_hold_timer == 0) {
                int rel_x = IPC_WINDOW_LIST[my_app_slot].local_click_x;
                int rel_y = IPC_WINDOW_LIST[my_app_slot].local_click_y;
                ultimo_x = rel_x; ultimo_y = rel_y; mouse_hold_timer = 2;
                
                if      (dentro(BtnProcess, rel_x, rel_y)) gui_set_prop(BtnProcess, PROP_STATE, 2);
                else if (dentro(BtnAsm,     rel_x, rel_y)) gui_set_prop(BtnAsm,     PROP_STATE, 2);
                else if (dentro(BtnBin,     rel_x, rel_y)) gui_set_prop(BtnBin,     PROP_STATE, 2);
                else if (dentro(BtnClear,   rel_x, rel_y)) gui_set_prop(BtnClear,   PROP_STATE, 2);
                else if (dentro(BtnSave,    rel_x, rel_y)) gui_set_prop(BtnSave,    PROP_STATE, 2);

                events_process_mouse(rel_x, rel_y, 1, 0);
                if (GUI_ProcessMouseClick(&MyApp, rel_x, rel_y)) {
                    precisa_redesenhar = true;
                }
            }
        }
        if (mouse_hold_timer > 0) {
            mouse_hold_timer--;
            if (mouse_hold_timer == 0) {
                if (BtnProcess) gui_set_prop(BtnProcess, PROP_STATE, 0);
                if (BtnAsm)     gui_set_prop(BtnAsm,     PROP_STATE, 0);
                if (BtnBin)     gui_set_prop(BtnBin,     PROP_STATE, 0);
                if (BtnClear)   gui_set_prop(BtnClear,   PROP_STATE, 0);
                if (BtnSave)    gui_set_prop(BtnSave,    PROP_STATE, 0);
                events_process_mouse(ultimo_x, ultimo_y, 0, 0);
                precisa_redesenhar = true;
            }
        }

        if (precisa_redesenhar) Flush_Grafico_Janela();
        sys_sleep(euTenhoFoco ? 16 : 32);
    }
    sys_exit();
    return 0;
}
