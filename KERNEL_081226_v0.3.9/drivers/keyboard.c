/**
 * ============================================================================
 * PS/2 KEYBOARD DRIVER - V3.6
 * ============================================================================
 * Localizacao: drivers/keyboard.c
 *
 * ORGANIZACAO DESTE ARQUIVO
 *   [1] Constantes de hardware e codigos da fonte
 *   [2] Estado interno
 *   [3] Mapas de layout ABNT2
 *   [4] Mapas de teclas especiais (estendidas e keypad)
 *   [5] Buffer circular
 *   [6] Integracao com VFS
 *   [7] Estado fisico e bitmask
 *   [8] Caps Lock e dead keys
 *   [9] Inicializacao e consultas
 *  [10] Handler da IRQ1
 *
 * FLUXO DO HANDLER
 *   1. Prefixo E0? guarda flag e espera o proximo byte
 *   2. Bit 0x80 (release)? limpa o estado fisico e sai
 *   3. Marca o estado fisico no mapa
 *   4. Modificador (shift/ctrl/alt/caps/num)? atualiza e sai
 *   5. Tecla de funcao? gera codigo KEY_Fn e sai
 *   6. Estendida (E0)? gera codigo de navegacao e sai
 *   7. Keypad? gera digito ou navegacao conforme Num Lock e sai
 *   8. Caractere normal: aplica dead key / caps e enfila
 *   9. Envia EOI ao PIC
 * ============================================================================
 */

#include "drivers/keyboard.h"
#include "drivers/vfs.h"
#include "drivers/proc.h"
#include "io.h"
#include <stdint.h>
#include <stddef.h>

/* ============================================================================
   [1] CONSTANTES DE HARDWARE E CODIGOS DA FONTE
============================================================================ */

#define PS2_DATA_PORT           0x60
#define PIC_MASTER_CMD          0x20
#define PIC_EOI                 0x20

#define SCANCODE_RELEASE_MASK   0x80
#define SCANCODE_E0_PREFIX      0xE0

/* Codigos internos: slots da fonte fonts.c */
#define CHAR_ACUTE        0xB4  /* simbolo agudo isolado */
#define CHAR_C_CEDILLA_L  0x87  /* cedilha minuscula */
#define CHAR_C_CEDILLA_U  0x80  /* cedilha maiuscula */

#define CHAR_a_ACUTE      0xA0
#define CHAR_e_ACUTE      0x82
#define CHAR_i_ACUTE      0xA1
#define CHAR_o_ACUTE      0xA2
#define CHAR_u_ACUTE      0xA3
#define CHAR_A_ACUTE      0xC1
#define CHAR_E_ACUTE      0x90
#define CHAR_I_ACUTE      0xCD
#define CHAR_O_ACUTE      0xD3
#define CHAR_U_ACUTE      0xDA

#define CHAR_a_TILDE      0xE3
#define CHAR_o_TILDE      0xF5
#define CHAR_A_TILDE      0xC3
#define CHAR_O_TILDE      0xD5
#define CHAR_n_TILDE      0xA4
#define CHAR_N_TILDE      0xA5

#define CHAR_a_CIRC       0x83
#define CHAR_e_CIRC       0x88
#define CHAR_i_CIRC       0x8C
#define CHAR_o_CIRC       0x93
#define CHAR_u_CIRC       0x96

#define CHAR_a_GRAVE      0x85
#define CHAR_e_GRAVE      0x8A
#define CHAR_i_GRAVE      0x8D
#define CHAR_o_GRAVE      0x95
#define CHAR_u_GRAVE      0x97

/* Tipos de acento morto */
#define ACC_NONE  0
#define ACC_ACUTE 1
#define ACC_TILDE 2
#define ACC_CIRC  3
#define ACC_GRAVE 4

/* ============================================================================
   [2] ESTADO INTERNO
============================================================================ */

/* Buffer circular de caracteres. volatile: escrito na IRQ1, lido fora dela. */
static volatile char circular_buffer[KEYBOARD_BUFFER_SIZE];
static volatile int  buffer_head = 0;
static volatile int  buffer_tail = 0;

/* Modificadores de momento (ligados enquanto a tecla esta pressionada) */
static int shift_pressed = 0;

/* Modificadores de estado (alternam a cada toque) */
static int caps_lock_active = 0;
static int num_lock_active  = 1;   /* comeca LIGADO: keypad gera digitos */

/* Acento morto armado, aguardando a vogal */
static int dead_key_pending = ACC_NONE;

/* Prefixo E0 pendente: o proximo byte e scancode estendido */
static int g_e0_prefix = 0;

/* Mapa de estado fisico por scancode. Escrito na IRQ1, lido pelos processos. */
static volatile uint8_t g_key_state[128];

/* ============================================================================
   [3] MAPAS DE LAYOUT ABNT2
============================================================================ */

static unsigned char abnt2_map[128] = {
    [0x00] = 0,    [0x01] = 27,   [0x02] = '1',  [0x03] = '2',  [0x04] = '3',
    [0x05] = '4',  [0x06] = '5',  [0x07] = '6',  [0x08] = '7',  [0x09] = '8',
    [0x0A] = '9',  [0x0B] = '0',  [0x0C] = '-',  [0x0D] = '=',  [0x0E] = '\b',
    [0x0F] = '\t', [0x10] = 'q',  [0x11] = 'w',  [0x12] = 'e',  [0x13] = 'r',
    [0x14] = 't',  [0x15] = 'y',  [0x16] = 'u',  [0x17] = 'i',  [0x18] = 'o',
    [0x19] = 'p',
    [0x1A] = CHAR_ACUTE,            /* dead key: agudo */
    [0x1B] = '[',  [0x1C] = '\n',
    [0x1E] = 'a',  [0x1F] = 's',  [0x20] = 'd',  [0x21] = 'f',  [0x22] = 'g',
    [0x23] = 'h',  [0x24] = 'j',  [0x25] = 'k',  [0x26] = 'l',
    [0x27] = CHAR_C_CEDILLA_L,
    [0x28] = '~',                   /* dead key: til */
    [0x29] = '\'',
    [0x2B] = ']',
    [0x2C] = 'z',  [0x2D] = 'x',  [0x2E] = 'c',  [0x2F] = 'v',  [0x30] = 'b',
    [0x31] = 'n',  [0x32] = 'm',  [0x33] = ',',  [0x34] = '.',  [0x35] = ';',
    [0x39] = ' ',
    [0x56] = '\\',
    [0x73] = '/'
    /* 0x37, 0x4A, 0x4E ficam fora: sao tratados como keypad */
};

static unsigned char abnt2_shift_map[128] = {
    [0x00] = 0,    [0x01] = 27,   [0x02] = '!',  [0x03] = '@',  [0x04] = '#',
    [0x05] = '$',  [0x06] = '%',  [0x07] = '^',  [0x08] = '&',  [0x09] = '*',
    [0x0A] = '(',  [0x0B] = ')',  [0x0C] = '_',  [0x0D] = '+',  [0x0E] = '\b',
    [0x0F] = '\t', [0x10] = 'Q',  [0x11] = 'W',  [0x12] = 'E',  [0x13] = 'R',
    [0x14] = 'T',  [0x15] = 'Y',  [0x16] = 'U',  [0x17] = 'I',  [0x18] = 'O',
    [0x19] = 'P',
    [0x1A] = '`',                   /* Shift+agudo = dead key crase */
    [0x1B] = '{',  [0x1C] = '\n',
    [0x1E] = 'A',  [0x1F] = 'S',  [0x20] = 'D',  [0x21] = 'F',  [0x22] = 'G',
    [0x23] = 'H',  [0x24] = 'J',  [0x25] = 'K',  [0x26] = 'L',
    [0x27] = CHAR_C_CEDILLA_U,
    [0x28] = '^',                   /* Shift+til = dead key circunflexo */
    [0x29] = '"',
    [0x2B] = '}',
    [0x2C] = 'Z',  [0x2D] = 'X',  [0x2E] = 'C',  [0x2F] = 'V',  [0x30] = 'B',
    [0x31] = 'N',  [0x32] = 'M',  [0x33] = '<',  [0x34] = '>',  [0x35] = ':',
    [0x39] = ' ',
    [0x56] = '|',
    [0x73] = '?'
};

/* ============================================================================
   [4] MAPAS DE TECLAS ESPECIAIS
============================================================================ */

/* Teclas que chegam com prefixo E0: navegacao e keypad estendido.
   Nao existem no mapa ABNT2 base. */
static unsigned char extended_map(uint8_t sc) {
    switch (sc) {
        case SCANCODE_UP:       return KEY_UP;
        case SCANCODE_DOWN:     return KEY_DOWN;
        case SCANCODE_LEFT:     return KEY_LEFT;
        case SCANCODE_RIGHT:    return KEY_RIGHT;
        case SCANCODE_HOME:     return KEY_HOME;
        case SCANCODE_END:      return KEY_END;
        case SCANCODE_PGUP:     return KEY_PGUP;
        case SCANCODE_PGDN:     return KEY_PGDN;
        case SCANCODE_INSERT:   return KEY_INSERT;
        case SCANCODE_DELETE:   return KEY_DELETE;
        case SCANCODE_ENTER:    return '\n';    /* Enter do keypad */
        case 0x35:              return '/';     /* divisao do keypad */
        default:                return 0;
    }
}

/* Keypad numerico, sem prefixo E0.
   Num Lock LIGADO: digitos e operadores.
   Num Lock DESLIGADO: navegacao.
   Shift inverte temporariamente o comportamento. */
static unsigned char keypad_map(uint8_t sc, int shift) {
    int numerico = num_lock_active;
    if (shift) numerico = !numerico;

    if (numerico) {
        switch (sc) {
            case SCANCODE_KP_7:     return '7';
            case SCANCODE_KP_8:     return '8';
            case SCANCODE_KP_9:     return '9';
            case SCANCODE_KP_4:     return '4';
            case SCANCODE_KP_5:     return '5';
            case SCANCODE_KP_6:     return '6';
            case SCANCODE_KP_1:     return '1';
            case SCANCODE_KP_2:     return '2';
            case SCANCODE_KP_3:     return '3';
            case SCANCODE_KP_0:     return '0';
            case SCANCODE_KP_DOT:   return '.';
            case SCANCODE_KP_MULT:  return '*';
            case SCANCODE_KP_MINUS: return '-';
            case SCANCODE_KP_PLUS:  return '+';
            default:                return 0;
        }
    }

    switch (sc) {
        case SCANCODE_KP_7:     return KEY_HOME;
        case SCANCODE_KP_8:     return KEY_UP;
        case SCANCODE_KP_9:     return KEY_PGUP;
        case SCANCODE_KP_4:     return KEY_LEFT;
        case SCANCODE_KP_5:     return '5';       /* centro nao navega */
        case SCANCODE_KP_6:     return KEY_RIGHT;
        case SCANCODE_KP_1:     return KEY_END;
        case SCANCODE_KP_2:     return KEY_DOWN;
        case SCANCODE_KP_3:     return KEY_PGDN;
        case SCANCODE_KP_0:     return KEY_INSERT;
        case SCANCODE_KP_DOT:   return KEY_DELETE;
        default:                return 0;
    }
}

/* Teclas de funcao F1..F10 */
static unsigned char function_map(uint8_t sc) {
    switch (sc) {
        case SCANCODE_F1:  return KEY_F1;
        case SCANCODE_F2:  return KEY_F2;
        case SCANCODE_F3:  return KEY_F3;
        case SCANCODE_F4:  return KEY_F4;
        case SCANCODE_F5:  return KEY_F5;
        case SCANCODE_F6:  return KEY_F6;
        case SCANCODE_F7:  return KEY_F7;
        case SCANCODE_F8:  return KEY_F8;
        case SCANCODE_F9:  return KEY_F9;
        case SCANCODE_F10: return KEY_F10;
        default:           return 0;
    }
}

/* ============================================================================
   [5] BUFFER CIRCULAR
============================================================================ */

static void keyboard_push_char(char c) {
    int next_pos = (buffer_head + 1) % KEYBOARD_BUFFER_SIZE;
    if (next_pos != buffer_tail) {
        circular_buffer[buffer_head] = c;
        buffer_head = next_pos;
    }
    /* buffer cheio: descarta o caractere mais recente */
}

char keyboard_pop_char(void) {
    uint64_t flags = cli_save();

    if (buffer_head == buffer_tail) {
        sti_restore(flags);
        return 0;
    }

    char c = circular_buffer[buffer_tail];
    buffer_tail = (buffer_tail + 1) % KEYBOARD_BUFFER_SIZE;

    sti_restore(flags);
    return c;
}

int keyboard_available(void) {
    return (buffer_head != buffer_tail) ? 1 : 0;
}

/* Enfileira apenas se houver processo em foreground para receber */
static void push_to_foreground(char c) {
    if (foreground_process != NULL) keyboard_push_char(c);
}

/* ============================================================================
   [6] INTEGRACAO COM VFS
============================================================================ */

uint32_t keyboard_vfs_read(vfs_node_t *node, uint32_t offset,
                           uint32_t size, uint8_t *buffer) {
    (void)node; (void)offset;
    if (!buffer || size == 0) return 0;

    uint32_t bytes_read = 0;
    while (bytes_read < size) {
        char c = keyboard_pop_char();
        if (c != 0) {
            buffer[bytes_read++] = (uint8_t)c;
            if (c == '\n' || c == '\r') return bytes_read;
        } else {
            force_reschedule();
        }
    }
    return bytes_read;
}

static vfs_ops_t keyboard_ops = { .read = keyboard_vfs_read };

vfs_node_t keyboard_device_node = {
    .name = "stdin",
    .type = VFS_TYPE_CHAR_DEVICE,
    .ops  = &keyboard_ops
};

/* ============================================================================
   [7] ESTADO FISICO E BITMASK
============================================================================ */

int keyboard_key_down(uint8_t scancode) {
    if (scancode >= 128) return 0;
    return g_key_state[scancode] ? 1 : 0;
}

void keyboard_clear_state(void) {
    for (int i = 0; i < 128; i++) g_key_state[i] = 0;
    shift_pressed = 0;
    g_e0_prefix = 0;
}

uint64_t keyboard_get_mask(void) {
    uint64_t m = 0;

    /* --- direcoes: WASD ou setas (ambos acionam o mesmo bit) --- */
    if (g_key_state[SCANCODE_W] || g_key_state[SCANCODE_UP])    m |= KB_UP;
    if (g_key_state[SCANCODE_S] || g_key_state[SCANCODE_DOWN])  m |= KB_DOWN;
    if (g_key_state[SCANCODE_A] || g_key_state[SCANCODE_LEFT])  m |= KB_LEFT;
    if (g_key_state[SCANCODE_D] || g_key_state[SCANCODE_RIGHT]) m |= KB_RIGHT;

    /* --- setas isoladas, para apps que distinguem de WASD --- */
    if (g_key_state[SCANCODE_UP])                               m |= KB_ARROW_UP;
    if (g_key_state[SCANCODE_DOWN])                             m |= KB_ARROW_DOWN;
    if (g_key_state[SCANCODE_LEFT])                             m |= KB_ARROW_LEFT;
    if (g_key_state[SCANCODE_RIGHT])                            m |= KB_ARROW_RIGHT;

    /* --- acao e modificadores --- */
    if (g_key_state[SCANCODE_SPACE])                            m |= KB_SPACE;
    if (g_key_state[SCANCODE_ENTER])                            m |= KB_ENTER;
    if (g_key_state[SCANCODE_LSHIFT] ||
        g_key_state[SCANCODE_RSHIFT])                           m |= KB_SHIFT;
    if (g_key_state[SCANCODE_LCTRL])                            m |= KB_CTRL;
    if (g_key_state[SCANCODE_LALT])                             m |= KB_ALT;
    if (g_key_state[SCANCODE_ESC])                              m |= KB_ESC;
    if (g_key_state[SCANCODE_TAB])                              m |= KB_TAB;

    /* --- letras restantes --- */
    if (g_key_state[SCANCODE_F])                                m |= KB_F;
    if (g_key_state[SCANCODE_J])                                m |= KB_J;
    if (g_key_state[SCANCODE_Q])                                m |= KB_Q;
    if (g_key_state[SCANCODE_E])                                m |= KB_E;
    if (g_key_state[SCANCODE_R])                                m |= KB_R;
    if (g_key_state[SCANCODE_Z])                                m |= KB_Z;
    if (g_key_state[SCANCODE_X])                                m |= KB_X;
    if (g_key_state[SCANCODE_C])                                m |= KB_C;
    if (g_key_state[SCANCODE_V])                                m |= KB_V;
    if (g_key_state[SCANCODE_G])                                m |= KB_G;
    if (g_key_state[SCANCODE_T])                                m |= KB_T;
    if (g_key_state[SCANCODE_Y])                                m |= KB_Y;
    if (g_key_state[SCANCODE_U])                                m |= KB_U;
    if (g_key_state[SCANCODE_I])                                m |= KB_I;
    if (g_key_state[SCANCODE_O])                                m |= KB_O;
    if (g_key_state[SCANCODE_P])                                m |= KB_P;
    if (g_key_state[SCANCODE_H])                                m |= KB_H;
    if (g_key_state[SCANCODE_K])                                m |= KB_K;
    if (g_key_state[SCANCODE_L])                                m |= KB_L;
    if (g_key_state[SCANCODE_B])                                m |= KB_B;
    if (g_key_state[SCANCODE_N])                                m |= KB_N;
    if (g_key_state[SCANCODE_M])                                m |= KB_M;

    /* --- keypad --- */
    if (g_key_state[SCANCODE_KP_5])                             m |= KB_KP_5;
    if (g_key_state[SCANCODE_KP_MULT])                          m |= KB_KP_MULT;
    if (g_key_state[SCANCODE_KP_MINUS])                         m |= KB_KP_MINUS;
    if (g_key_state[SCANCODE_KP_PLUS])                          m |= KB_KP_PLUS;

    /* --- teclas de funcao --- */
    if (g_key_state[SCANCODE_F1])                               m |= KB_F1;
    if (g_key_state[SCANCODE_F2])                               m |= KB_F2;
    if (g_key_state[SCANCODE_F3])                               m |= KB_F3;
    if (g_key_state[SCANCODE_F4])                               m |= KB_F4;
    if (g_key_state[SCANCODE_F5])                               m |= KB_F5;
    if (g_key_state[SCANCODE_F6])                               m |= KB_F6;
    if (g_key_state[SCANCODE_F7])                               m |= KB_F7;
    if (g_key_state[SCANCODE_F8])                               m |= KB_F8;
    if (g_key_state[SCANCODE_F9])                               m |= KB_F9;
    if (g_key_state[SCANCODE_F10])                              m |= KB_F10;

    /* --- navegacao estendida --- */
    if (g_key_state[SCANCODE_HOME])                             m |= KB_HOME;
    if (g_key_state[SCANCODE_END])                              m |= KB_END;
    if (g_key_state[SCANCODE_PGUP])                             m |= KB_PGUP;
    if (g_key_state[SCANCODE_PGDN])                             m |= KB_PGDN;
    if (g_key_state[SCANCODE_INSERT])                           m |= KB_INSERT;
    if (g_key_state[SCANCODE_DELETE])                           m |= KB_DELETE;

    return m;
}

/* ============================================================================
   [8] CAPS LOCK E DEAD KEYS
============================================================================ */

static unsigned char apply_caps_lock(unsigned char key_char) {
    /* cedilha: Caps inverte o caso */
    if (key_char == CHAR_C_CEDILLA_L)
        return caps_lock_active ? CHAR_C_CEDILLA_U : CHAR_C_CEDILLA_L;
    if (key_char == CHAR_C_CEDILLA_U)
        return caps_lock_active ? CHAR_C_CEDILLA_L : CHAR_C_CEDILLA_U;

    if (caps_lock_active) {
        if (key_char >= 'a' && key_char <= 'z') return key_char - 32;
        if (key_char >= 'A' && key_char <= 'Z') return key_char + 32;
    }
    return key_char;
}

static int accent_of(unsigned char c) {
    if (c == CHAR_ACUTE) return ACC_ACUTE;
    if (c == '~')        return ACC_TILDE;
    if (c == '^')        return ACC_CIRC;
    if (c == '`')        return ACC_GRAVE;
    return ACC_NONE;
}

static unsigned char accent_symbol(int a) {
    switch (a) {
        case ACC_ACUTE: return CHAR_ACUTE;
        case ACC_TILDE: return '~';
        case ACC_CIRC:  return '^';
        case ACC_GRAVE: return '`';
        default:        return 0;
    }
}

/* Combina acento + base nos slots da fonte. Retorna 0 se nao compoe. */
static unsigned char compose_accent(int a, unsigned char base) {
    switch (a) {

    case ACC_ACUTE:
        switch (base) {
            case 'a': return CHAR_a_ACUTE;
            case 'e': return CHAR_e_ACUTE;
            case 'i': return CHAR_i_ACUTE;
            case 'o': return CHAR_o_ACUTE;
            case 'u': return CHAR_u_ACUTE;
            case 'A': return CHAR_A_ACUTE;
            case 'E': return CHAR_E_ACUTE;
            case 'I': return CHAR_I_ACUTE;
            case 'O': return CHAR_O_ACUTE;
            case 'U': return CHAR_U_ACUTE;
        }
        break;

    case ACC_TILDE:
        switch (base) {
            case 'a': return CHAR_a_TILDE;
            case 'o': return CHAR_o_TILDE;
            case 'A': return CHAR_A_TILDE;
            case 'O': return CHAR_O_TILDE;
            case 'n': return CHAR_n_TILDE;
            case 'N': return CHAR_N_TILDE;
        }
        break;

    case ACC_CIRC:
        switch (base) {
            case 'a': return CHAR_a_CIRC;
            case 'e': return CHAR_e_CIRC;
            case 'i': return CHAR_i_CIRC;
            case 'o': return CHAR_o_CIRC;
            case 'u': return CHAR_u_CIRC;
            /* maiusculas sem slot na fonte: caem no ASCII puro */
            case 'A': return 'A';
            case 'E': return 'E';
            case 'I': return 'I';
            case 'O': return 'O';
            case 'U': return 'U';
        }
        break;

    case ACC_GRAVE:
        switch (base) {
            case 'a': return CHAR_a_GRAVE;
            case 'e': return CHAR_e_GRAVE;
            case 'i': return CHAR_i_GRAVE;
            case 'o': return CHAR_o_GRAVE;
            case 'u': return CHAR_u_GRAVE;
            case 'A': return 'A';
            case 'E': return 'E';
            case 'I': return 'I';
            case 'O': return 'O';
            case 'U': return 'U';
        }
        break;
    }
    return 0;
}

/* ============================================================================
   [9] INICIALIZACAO E CONSULTAS
============================================================================ */

void keyboard_init(void) {
    buffer_head = 0;
    buffer_tail = 0;

    shift_pressed    = 0;
    caps_lock_active = 0;
    num_lock_active  = 1;
    dead_key_pending = ACC_NONE;
    g_e0_prefix      = 0;

    for (int i = 0; i < 128; i++) g_key_state[i] = 0;
}

int keyboard_numlock_active(void)  { return num_lock_active; }
int keyboard_capslock_active(void) { return caps_lock_active; }

/* ============================================================================
   [10] HANDLER DA IRQ1
============================================================================ */

void keyboard_handler(void) {
    uint8_t scancode = inb(PS2_DATA_PORT);

    /* ------------------------------------------------------------------
       1. PREFIXO E0
       Teclas estendidas chegam em dois bytes. Guarda o flag e espera.
    ------------------------------------------------------------------ */
    if (scancode == SCANCODE_E0_PREFIX) {
        g_e0_prefix = 1;
        outb(PIC_MASTER_CMD, PIC_EOI);
        return;
    }

    int estendida = g_e0_prefix;
    g_e0_prefix = 0;

    /* ------------------------------------------------------------------
       2. RELEASE (bit 0x80)
       Limpa o estado fisico. E o que permite aos jogos saberem que a
       tecla foi solta, sem precisar de holds artificiais.
    ------------------------------------------------------------------ */
    if (scancode & SCANCODE_RELEASE_MASK) {
        uint8_t released = scancode & 0x7F;

        if (released < 128) g_key_state[released] = 0;

        if (released == SCANCODE_LSHIFT || released == SCANCODE_RSHIFT)
            shift_pressed = 0;

        outb(PIC_MASTER_CMD, PIC_EOI);
        return;
    }

    /* ------------------------------------------------------------------
       3. PRESS: marca o estado fisico
    ------------------------------------------------------------------ */
    if (scancode < 128) g_key_state[scancode] = 1;

    /* ------------------------------------------------------------------
       4. MODIFICADORES: nao geram caractere
    ------------------------------------------------------------------ */
    if (scancode == SCANCODE_LSHIFT || scancode == SCANCODE_RSHIFT) {
        shift_pressed = 1;
        outb(PIC_MASTER_CMD, PIC_EOI);
        return;
    }
    if (scancode == SCANCODE_LCTRL || scancode == SCANCODE_LALT) {
        outb(PIC_MASTER_CMD, PIC_EOI);
        return;
    }
    if (scancode == SCANCODE_CAPS_LOCK) {
        caps_lock_active = !caps_lock_active;
        outb(PIC_MASTER_CMD, PIC_EOI);
        return;
    }
    if (scancode == SCANCODE_NUM_LOCK) {
        num_lock_active = !num_lock_active;
        outb(PIC_MASTER_CMD, PIC_EOI);
        return;
    }

    /* ------------------------------------------------------------------
       5. TECLAS DE FUNCAO F1..F10
       Geram codigo proprio. O estado fisico ja foi marcado, entao
       jogos podem usar KB_F1..KB_F10 em vez do caractere.
    ------------------------------------------------------------------ */
    if (scancode >= SCANCODE_F1 && scancode <= SCANCODE_F10) {
        unsigned char fk = function_map(scancode);
        if (fk) push_to_foreground((char)fk);
        outb(PIC_MASTER_CMD, PIC_EOI);
        return;
    }

    /* ------------------------------------------------------------------
       6. TECLAS ESTENDIDAS (prefixo E0)
       Setas, Home/End, PgUp/PgDn, Insert/Delete, Enter e '/' do keypad.
    ------------------------------------------------------------------ */
    if (estendida) {
        unsigned char ext = extended_map(scancode);
        if (ext) push_to_foreground((char)ext);
        outb(PIC_MASTER_CMD, PIC_EOI);
        return;
    }

    /* ------------------------------------------------------------------
       7. KEYPAD NUMERICO (sem prefixo E0)
       Digito ou navegacao, conforme Num Lock e Shift.
    ------------------------------------------------------------------ */
    if ((scancode >= SCANCODE_KP_7 && scancode <= SCANCODE_KP_DOT) ||
        scancode == SCANCODE_KP_MULT ||
        scancode == SCANCODE_KP_MINUS ||
        scancode == SCANCODE_KP_PLUS) {
        unsigned char kp = keypad_map(scancode, shift_pressed);
        if (kp) push_to_foreground((char)kp);
        outb(PIC_MASTER_CMD, PIC_EOI);
        return;
    }

    /* ------------------------------------------------------------------
       8. CARACTERE NORMAL: dead keys, caps lock, enfileiramento
    ------------------------------------------------------------------ */
    if (scancode < 128) {
        unsigned char key_char = shift_pressed ? abnt2_shift_map[scancode]
                                               : abnt2_map[scancode];
        if (key_char == 0) {
            outb(PIC_MASTER_CMD, PIC_EOI);
            return;
        }

        /* 8a. Tecla de acento: arma, ou solta o simbolo no duplo toque */
        int acc = accent_of(key_char);
        if (acc != ACC_NONE) {
            if (dead_key_pending == acc) {
                dead_key_pending = ACC_NONE;
                push_to_foreground((char)key_char);
            } else {
                dead_key_pending = acc;
            }
            outb(PIC_MASTER_CMD, PIC_EOI);
            return;
        }

        /* 8b. Havia acento armado: tenta compor */
        if (dead_key_pending != ACC_NONE) {
            int a = dead_key_pending;
            dead_key_pending = ACC_NONE;

            unsigned char base = key_char;

            /* Caps ANTES de compor: Caps + agudo + a = A com agudo */
            if (caps_lock_active) {
                if (base >= 'a' && base <= 'z') base -= 32;
                else if (base == CHAR_C_CEDILLA_L) base = CHAR_C_CEDILLA_U;
            }

            unsigned char comp = compose_accent(a, base);
            if (comp) {
                push_to_foreground((char)comp);
            } else {
                /* sem composicao valida: solta o acento e a tecla */
                push_to_foreground((char)accent_symbol(a));
                push_to_foreground((char)base);
            }
            outb(PIC_MASTER_CMD, PIC_EOI);
            return;
        }

        /* 8c. Caminho normal */
        key_char = apply_caps_lock(key_char);
        push_to_foreground((char)key_char);
    }

    /* ------------------------------------------------------------------
       9. EOI
    ------------------------------------------------------------------ */
    outb(PIC_MASTER_CMD, PIC_EOI);
}
