/**
 * ============================================================================
 * STRING & MEMORY UTILS - CABEÇALHO (V1.2) data 22/06/26
 * ============================================================================
 */

#ifndef STRING_H
#define STRING_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

void* memset(void* s, int c, size_t n);
void* memcpy(void* dest, const void* src, size_t n);
void* memmove(void* dest, const void* src, size_t n);
int   memcmp(const void* s1, const void* s2, size_t n);

size_t strlen(const char* str);
char*  strcpy(char* dest, const char* src);
char*  strncpy(char* dest, const char* src, size_t n);
char*  strcat(char* dest, const char* src);
char*  strncat(char* dest, const char* src, size_t n);
int    strcmp(const char* s1, const char* s2);
int    strncmp(const char* s1, const char* s2, size_t n);
char*  strchr(const char* s, int c);
char*  strstr(const char* haystack, const char* needle);
char*  strrchr(const char* s, int c);
char*  strtok(char* str, const char* delimiters);

int   atoi(const char* str);
void  itoa(uint64_t n, char* str, int base);
void  int_to_string(int n, char* buffer);
void  hex_to_string(uintptr_t n, char* buffer);

/* Novos utilitários seguros */
bool  str_ends_ci(const char* s, const char* suffix);
int   lv_icon_for_name(const char* name, uint8_t attributes);

#endif
