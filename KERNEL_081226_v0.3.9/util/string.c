/**
 * ============================================================================
 * LBF OS KERNEL (RING0) - STRING & MEMORY UTILS (v1.3)
 * ============================================================================
 *
 * CORRECOES v1.3
 * [FIX 1] itoa: base validada. base 0 causava divisao por zero, base 1
 *         causava loop infinito e escrita fora de temp[65].
 * [FIX 2] int_to_string: INT_MIN tratado via conversao para unsigned
 *         antes da negacao. Antes imprimia lixo.
 * [FIX 3] Guards de NULL uniformes nas funcoes que ja tinham proteccao
 *         parcial (strlen tinha, strcpy/strcat nao).
 * [FIX 4] strrchr adicionada — extrai o leaf de caminhos sem varrimento
 *         manual.
 *
 * memset e memcpy estao em ASM. As versoes C comentadas foram removidas
 * para nao confundir: a implementacao activa e a de memset.asm/memcpy.asm.
 * ============================================================================
 */

#include "string.h"

/* ============================================================================
   MEMORIA
============================================================================ */

void* memmove(void* dest, const void* src, size_t n) {
    if (!dest || !src || n == 0) return dest;

    unsigned char* d = (unsigned char*)dest;
    const unsigned char* s = (const unsigned char*)src;

    if (d == s) return dest;

    if (d < s) {
        while (n--) *d++ = *s++;
    } else {
        d += n;
        s += n;
        while (n--) *--d = *--s;
    }
    return dest;
}

int memcmp(const void* s1, const void* s2, size_t n) {
    if (n == 0) return 0;
    if (!s1 || !s2) return (s1 == s2) ? 0 : (s1 ? 1 : -1);

    const unsigned char* p1 = (const unsigned char*)s1;
    const unsigned char* p2 = (const unsigned char*)s2;

    for (size_t i = 0; i < n; i++) {
        if (p1[i] != p2[i]) return (int)p1[i] - (int)p2[i];
    }
    return 0;
}

/* ============================================================================
   STRINGS
============================================================================ */

size_t strlen(const char* str) {
    size_t len = 0;
    if (!str) return 0;
    while (str[len]) len++;
    return len;
}

char* strcpy(char* dest, const char* src) {
    if (!dest) return NULL;
    if (!src) { dest[0] = '\0'; return dest; }

    char* d = dest;
    while ((*d++ = *src++));
    return dest;
}

/* [ATENCAO] NAO termina se src >= n. Contrato do padrao C.
   Padrao seguro no chamador:
       strncpy(dst, src, sizeof(dst)-1);
       dst[sizeof(dst)-1] = '\0';
*/
char* strncpy(char* dest, const char* src, size_t n) {
    if (!dest || n == 0) return dest;
    if (!src) { dest[0] = '\0'; return dest; }

    size_t i;
    for (i = 0; i < n && src[i] != '\0'; i++)
        dest[i] = src[i];
    for ( ; i < n; i++)
        dest[i] = '\0';
    return dest;
}

char* strcat(char* dest, const char* src) {
    if (!dest || !src) return dest;

    char* d = dest;
    while (*d) d++;
    while ((*d++ = *src++));
    return dest;
}

char* strncat(char* dest, const char* src, size_t n) {
    if (!dest) return NULL;
    if (!src || n == 0) return dest;

    size_t dest_len = strlen(dest);
    size_t i;
    for (i = 0; i < n && src[i] != '\0'; i++)
        dest[dest_len + i] = src[i];
    dest[dest_len + i] = '\0';
    return dest;
}

int strcmp(const char* s1, const char* s2) {
    if (!s1 || !s2) return (s1 == s2) ? 0 : (s1 ? 1 : -1);

    while (*s1 && (*s1 == *s2)) { s1++; s2++; }
    return (int)(*(const unsigned char*)s1) - (int)(*(const unsigned char*)s2);
}

int strncmp(const char* s1, const char* s2, size_t n) {
    if (n == 0) return 0;
    if (!s1 || !s2) return (s1 == s2) ? 0 : (s1 ? 1 : -1);

    while (n > 1 && *s1 && (*s1 == *s2)) { s1++; s2++; n--; }
    return (int)(*(const unsigned char*)s1) - (int)(*(const unsigned char*)s2);
}

char* strchr(const char* s, int c) {
    if (!s) return NULL;
    char alvo = (char)c;
    while (*s != alvo) {
        if (!*s) return NULL;
        s++;
    }
    return (char*)s;
}

/* [NOVO] Ultima ocorrencia. Util para leaf_of e path_parent. */
char* strrchr(const char* s, int c) {
    if (!s) return NULL;
    char alvo = (char)c;
    const char* ultima = NULL;

    do {
        if (*s == alvo) ultima = s;
    } while (*s++);

    return (char*)ultima;
}

char* strstr(const char* haystack, const char* needle) {
    if (!haystack || !needle) return NULL;
    if (!*needle) return (char*)haystack;

    while (*haystack) {
        const char* h = haystack;
        const char* n = needle;

        while (*h && *n && *h == *n) { h++; n++; }
        if (!*n) return (char*)haystack;
        haystack++;
    }
    return NULL;
}

/* ============================================================================
   CONVERSOES
============================================================================ */

int atoi(const char* str) {
    if (!str) return 0;

    int res = 0;
    int sign = 1;

    while (*str == ' ' || *str == '\t' || *str == '\n' || *str == '\r') str++;

    if (*str == '-')      { sign = -1; str++; }
    else if (*str == '+') { str++; }

    while (*str >= '0' && *str <= '9') {
        res = res * 10 + (*str - '0');
        str++;
    }
    return sign * res;
}

void itoa(uint64_t n, char* str, int base) {
    if (!str) return;

    /* [FIX] base 0 -> divisao por zero; base 1 -> loop infinito e
       escrita fora de temp[65]. Normaliza para 10. */
    if (base < 2 || base > 36) base = 10;

    if (n == 0) {
        str[0] = '0';
        str[1] = '\0';
        return;
    }

    char temp[65];
    int j = 0;

    while (n > 0 && j < 64) {
        uint64_t rem = n % (uint64_t)base;
        temp[j++] = (rem < 10) ? (char)(rem + '0')
                               : (char)(rem - 10 + 'A');
        n /= (uint64_t)base;
    }

    int i = 0;
    while (j > 0) str[i++] = temp[--j];
    str[i] = '\0';
}

void int_to_string(int n, char* buffer) {
    if (!buffer) return;

    if (n == 0) {
        buffer[0] = '0';
        buffer[1] = '\0';
        return;
    }

    /* [FIX] -INT_MIN nao e representavel em int. Convertemos para
       unsigned ANTES de negar, o que e bem definido em C. */
    if (n < 0) {
        buffer[0] = '-';
        uint64_t mag = (uint64_t)(-(int64_t)n);
        itoa(mag, buffer + 1, 10);
    } else {
        itoa((uint64_t)n, buffer, 10);
    }
}

void hex_to_string(uintptr_t n, char* buffer) {
    if (!buffer) return;
    buffer[0] = '0';
    buffer[1] = 'x';
    itoa((uint64_t)n, buffer + 2, 16);
}

/* ============================================================================
   TOKENIZADOR
   
   Estado estatico: NAO reentrante. Nao usar em dois modulos em paralelo
   nem dentro de handler de interrupcao que possa preemptar outro uso.
============================================================================ */

static int is_delimiter(char c, const char* delimiters) {
    if (!delimiters) return 0;
    while (*delimiters) {
        if (c == *delimiters) return 1;
        delimiters++;
    }
    return 0;
}

char* strtok(char* str, const char* delimiters) {
    static char* pos = NULL;

    if (str) pos = str;
    if (!pos || !*pos) return NULL;

    while (*pos && is_delimiter(*pos, delimiters)) pos++;
    if (!*pos) { pos = NULL; return NULL; }

    char* inicio = pos;
    while (*pos && !is_delimiter(*pos, delimiters)) pos++;

    if (*pos) { *pos = '\0'; pos++; }
    else      { pos = NULL; }

    return inicio;
}
