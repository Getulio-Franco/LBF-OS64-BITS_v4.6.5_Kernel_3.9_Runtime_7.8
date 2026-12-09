/**
 * ============================================================================
 * STRING & MEMORY UTILS - CABECALHO (v1.3)
 * ============================================================================
 *
 * [FIX v1.3] Documentacao dos contratos que causaram bugs:
 *   - strncpy NAO garante terminador se truncar. Quem chama deve
 *     escrever dest[n-1] = '\0' explicitamente.
 *   - strncat escreve no maximo n+1 bytes alem do fim actual de dest.
 *   - itoa exige base entre 2 e 36; bases invalidas sao normalizadas.
 *
 * memset e memcpy vivem em ASM (memset.asm / memcpy.asm), nao aqui.
 * ============================================================================
 */

#ifndef STRING_H
#define STRING_H

#include <stdint.h>
#include <stddef.h>

/* ============================================================================
   MEMORIA
   
   memset e memcpy sao implementadas em Assembly separadamente.
   ATENCAO: memset(dest, c, n) com dest em endereco fisico baixo do PMM
   gera #PF se o CR3 activo for de processo Ring 3. Usar buffers de
   kernel (pilha ou heap 0xC0000000+).
============================================================================ */
void* memset(void* s, int c, size_t n);
void* memcpy(void* dest, const void* src, size_t n);
void* memmove(void* dest, const void* src, size_t n);
int   memcmp(const void* s1, const void* s2, size_t n);

/* ============================================================================
   STRINGS
============================================================================ */

/* Devolve 0 para NULL (nao crasha). */
size_t strlen(const char* str);

/* Copia ate ao terminador inclusive. Sem limite — usar strncpy se houver risco. */
char* strcpy(char* dest, const char* src);

/* [ATENCAO] Se src >= n, o destino NAO recebe terminador.
   Padrao seguro:  strncpy(dst, src, n-1); dst[n-1] = '\0';  */
char* strncpy(char* dest, const char* src, size_t n);

/* Concatena no fim de dest. dest tem de estar terminado. */
char* strcat(char* dest, const char* src);

/* Copia no maximo n bytes de src e termina sempre.
   Escreve ate n+1 bytes alem do fim actual de dest. */
char* strncat(char* dest, const char* src, size_t n);

/* Comparacao byte a byte, sem sinal. 0 = iguais. */
int strcmp(const char* s1, const char* s2);
int strncmp(const char* s1, const char* s2, size_t n);

/* Primeira ocorrencia de c (incluindo o terminador se c == 0). NULL se ausente. */
char* strchr(const char* s, int c);

/* [NOVO] Ultima ocorrencia de c. Util para extrair o leaf de um caminho. */
char* strrchr(const char* s, int c);

/* Primeira ocorrencia de needle. needle vazio devolve haystack. */
char* strstr(const char* haystack, const char* needle);

/* Tokenizador com estado estatico. NAO reentrante: nao usar em dois
   modulos em paralelo nem dentro de handlers de interrupcao. */
char* strtok(char* str, const char* delimiters);

/* ============================================================================
   CONVERSOES
============================================================================ */

/* Aceita espacos iniciais, sinal opcional, digitos. Para no primeiro
   nao-digito. NULL devolve 0. Sem deteccao de overflow. */
int atoi(const char* str);

/* Converte n para string na base dada.
   [FIX] base fora de [2,36] e normalizada para 10 (antes: base 0 causava
   divisao por zero, base 1 causava loop infinito).
   str precisa de pelo menos 65 bytes para base 2 em uint64. */
void itoa(uint64_t n, char* str, int base);

/* Decimal com sinal. [FIX] trata INT_MIN correctamente. */
void int_to_string(int n, char* buffer);

/* Hexadecimal com prefixo "0x". buffer precisa de >= 19 bytes. */
void hex_to_string(uintptr_t n, char* buffer);

#endif /* STRING_H */
