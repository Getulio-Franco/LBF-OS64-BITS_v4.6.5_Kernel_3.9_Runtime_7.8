/**
 * ============================================================================
 * VIRTUAL MEMORY MANAGER HEADER - VERSÃO 1.3
 * ============================================================================
 *
 * [FIX v1.3] Os mapeadores navegavam tabelas do PML4 do KERNEL mas
 * dereferenciavam os ponteiros no CR3 ACTIVO. Numa syscall Ring 3 o CR3 e
 * o do processo, e as entradas 0-3 do PML4 (faixa 0-4 GB) sao privadas de
 * cada processo. Medido:
 *
 *     cr2 = 0x800018   (PDPT do kernel em 0x800000, entrada 3)
 *     cr3 = 0x22F4000  (CR3 de processo)
 *     err = 0x0        (leitura, nao presente, supervisor)
 *
 * Agora os mapeadores trocam para o CR3 do kernel durante a operacao e
 * restauram no fim, com saida unica.
 * ============================================================================
 */

#ifndef VMM_H
#define VMM_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* Endereço físico da PML4 mestre do kernel.
   Alinhado com o padrão de muitos bootloaders em 0x1000. */
#define PML4_ADDR 0x1000

/**
 * Flags de hardware x86_64 para as tabelas de páginas.
 */
#define PAGE_PRESENT  (1ULL << 0)  // Presente na RAM
#define PAGE_WRITE    (1ULL << 1)  // Leitura/Escrita permitida
#define PAGE_USER     (1ULL << 2)  // Acesso permitido ao Ring 3
#define PAGE_PWT      (1ULL << 3)  // Page-level Write-Through
#define PAGE_PCD      (1ULL << 4)  // Cache Disable - essencial para VESA/MMIO
#define PAGE_ACCESSED (1ULL << 5)  // Página foi acessada
#define PAGE_DIRTY    (1ULL << 6)  // Página foi escrita
#define PAGE_HUGE     (1ULL << 7)  // Página de 2MB (PS em PD/PDPT)
#define PAGE_GLOBAL   (1ULL << 8)  // Não limpa no CR3 reload

/* --- Mapeamento no PML4 do kernel --- */
void vmm_map_page_2mb_ext(uint64_t virt_addr, uint64_t phys_addr, uint64_t flags);
void vmm_map_page_4kb(uint64_t virt_addr, uint64_t phys_addr, uint64_t flags);
void vmm_map_area(uint64_t virt_addr, uint64_t phys_addr, size_t size, uint64_t flags);

/* --- Inicialização --- */
void vmm_init_identity(void);

/* [NOVO] Indica se o identity map já está completo. Os mapeadores usam
   isto para decidir se podem trocar de CR3 com segurança. Durante o
   bringup as tabelas ainda estão incompletas e a troca causaria fault. */
int vmm_is_ready(void);

/* --- Consulta --- */
int vmm_is_mapped(uint64_t virt_addr);

/* [FIX] Faltava o protótipo — era declaração implícita em handle_page_fault */
int vmm_is_mapped_pml4(uint64_t* pml4, uint64_t virt_addr);

/* --- Mapeamento em PML4 específico (multitarefa) --- */
void vmm_map_page_to_pml4(uint64_t* pml4, uint64_t virt_addr, uint64_t phys_addr, uint64_t flags);
bool vmm_map_user(uint64_t cr3, uint64_t virt, uint64_t phys);

/* --- CR3 --- */
uint64_t read_cr3(void);
void write_cr3(uint64_t cr3);

/* --- Page fault de Ring 3 (expansão dinâmica de pilha) --- */
int handle_page_fault(uint64_t user_cr3, uint64_t fault_address);

#endif /* VMM_H */
