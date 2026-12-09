/**
 * ============================================================================
 * VIRTUAL MEMORY MANAGER - VERSÃO 1.3
 * ============================================================================
 *
 * ---------------------------------------------------------------------------
 * O QUE OS LOGS PROVARAM
 * ---------------------------------------------------------------------------
 * 1) cr2=0x800018 com cr3=0x22F4000 (processo):
 *    o get_next_table recebe table=(uint64_t*)PML4_ADDR e desce pelos
 *    ponteiros fisicos. Esses enderecos so sao acessiveis se o CR3 activo
 *    os mapeia. Os processos herdam as entradas 256+ do PML4 do kernel;
 *    as entradas 0-3 (faixa 0-4 GB) sao PRIVADAS. Logo 0x800000 existe no
 *    kernel e nao existe no processo -> #PF de leitura.
 *
 * 2) sp inicial=29, sp=31 no panic:
 *    os "return" no meio do K_TRY saem sem passar pelo K_EXCEPT, deixando
 *    slots empilhados. Com sp=31 o k_try_push devolve -1 e o corpo do
 *    K_TRY e INTEIRAMENTE PULADO — codigo sem proteccao nenhuma.
 *
 * ---------------------------------------------------------------------------
 * CORRECOES
 * ---------------------------------------------------------------------------
 * [FIX 1] vmm_kernel_begin / vmm_kernel_end: troca para PML4_ADDR apenas
 *         quando g_vmm_ready, restaurando sempre no fim. Aplicado nos
 *         MAPEADORES (nivel externo), nao no get_next_table — assim todo
 *         o percurso acontece num unico contexto.
 *
 * [FIX 2] get_next_table PURO: sem troca de CR3 e SEM return no meio.
 *
 * [FIX 3] vmm_map_user com saida unica: os returns antecipados quando
 *         pmm_alloc_block falhava vazavam slot e deixavam o CR3 errado.
 *
 * [FIX 4] Diagnostico com endereco, indice e CR3 — o log antigo dizia
 *         apenas "Excecao capturada em get_next_table!", sem dados.
 *
 * [FIX 5] Reset de g_k_exception_sp apos o bringup.
 *
 * ---------------------------------------------------------------------------
 * NAO MEXIDO
 * ---------------------------------------------------------------------------
 * Layout do identity map (4 GB em huge pages de 2 MB), framebuffer de
 * 32 MB com PCD lido de 0x508, limites de pilha do DSG, flags das paginas.
 * ============================================================================
 */

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "vmm.h"
#include "pmm.h"
#include "util/string.h"
#include "drivers/proc.h"
#include "drivers/video.h"
#include "drivers/kernel_try.h"

/* ============================================================================
   [1] ESTADO
============================================================================ */

/* Indica que o identity map esta completo e PML4_ADDR ja foi carregado.
   Antes disso nenhum mapeador pode trocar CR3: as tabelas ainda estao
   sendo construidas e a troca geraria fault imediato no bringup. */
static int g_vmm_ready = 0;

int vmm_is_ready(void) { return g_vmm_ready; }

/* ============================================================================
   [2] HELPERS DE CONTEXTO
   
   Envolvem a operacao inteira num unico contexto de CR3. Usados nos
   mapeadores, nao no get_next_table.
   
   Devolvem o CR3 a restaurar, ou 0 se nada precisa ser feito.
   Usar SEMPRE em par, com saida unica da funcao.
============================================================================ */

static inline uint64_t vmm_kernel_begin(void) {
    if (!g_vmm_ready) return 0;
    uint64_t antes = read_cr3() & ~0xFFFULL;
    if (antes != (uint64_t)PML4_ADDR) {
        write_cr3((uint64_t)PML4_ADDR);
        return antes;
    }
    return 0;
}

static inline void vmm_kernel_end(uint64_t antes) {
    if (antes) write_cr3(antes);
}

/* ============================================================================
   [3] NAVEGACAO DE TABELAS
   
   PURO: nao troca CR3, nao faz return no meio do K_TRY. Quem chama ja
   garantiu o contexto correcto via vmm_kernel_begin.
   
   Devolve 0 se: entrada e huge page (nao pode ter sub-tabela), falha de
   alocacao, ou excecao capturada.
============================================================================ */

uint64_t* get_next_table(uint64_t* table, uint64_t index) {
    uint64_t* result = 0;

    K_TRY {
        if (table[index] & PAGE_PRESENT) {
            /* SEGURANCA: se for Huge Page nao podemos criar sub-tabelas.
               O identity map ja cobre a faixa com 2 MB — nada a fazer. */
            if (table[index] & PAGE_HUGE) {
                result = 0;
            } else {
                table[index] |= PAGE_USER | PAGE_WRITE;
                /* [FIX] SEM return aqui: precisa fluir ate ao fim do bloco
                   para o K_EXCEPT desempilhar correctamente. */
                result = (uint64_t*)(table[index] & 0x000FFFFFFFFFF000ULL);
            }
        } else {
            /* Aloca nova pagina para a tabela via PMM */
            void* new_table_phys = pmm_alloc_block();
            if (!new_table_phys) {
                vga_print_string("\n[VMM ERROR] PMM sem pagina para nova tabela!", 0, 39);
                result = 0;
            } else {
                uint64_t* new_table_ptr = (uint64_t*)new_table_phys;
                memset(new_table_ptr, 0, 4096);
                table[index] = ((uint64_t)new_table_phys)
                             | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
                result = new_table_ptr;
            }
        }
    }
    K_EXCEPT {
        /* [FIX] Diagnostico com dados: o log antigo nao dizia qual tabela
           nem em que contexto, o que tornou o bug invisivel por horas. */
        char n[24];
        vga_print_string("\n[VMM Fault] get_next_table table=", 0, 39);
        hex_to_string((uint64_t)table, n); vga_print_string(n, 0, 39);
        vga_print_string(" idx=", 0, 39);
        int_to_string(index, n); vga_print_string(n, 0, 39);
        vga_print_string(" cr3=", 0, 39);
        hex_to_string(read_cr3() & ~0xFFFULL, n); vga_print_string(n, 0, 39);
        vga_print_string("\n", 0, 39);
        result = 0;
    }
    K_END_TRY

    return result;
}

/* ============================================================================
   [4] MAPEAMENTO DE 2 MB
============================================================================ */

void vmm_map_page_2mb_ext(uint64_t virt_addr, uint64_t phys_addr, uint64_t flags) {
    uint64_t cr3_antes = vmm_kernel_begin();

    K_TRY {
        uint64_t pml4_idx = (virt_addr >> 39) & 0x1FF;
        uint64_t pdpt_idx = (virt_addr >> 30) & 0x1FF;
        uint64_t pd_idx   = (virt_addr >> 21) & 0x1FF;

        uint64_t* pml4 = (uint64_t*)PML4_ADDR;

        uint64_t* pdpt = get_next_table(pml4, pml4_idx);
        if (pdpt) {
            uint64_t* pd = get_next_table(pdpt, pdpt_idx);
            if (pd) {
                pd[pd_idx] = (phys_addr & ~0x1FFFFFULL) | flags | PAGE_HUGE;
                __asm__ volatile("invlpg (%0)" :: "r"(virt_addr) : "memory");
            }
        }
    }
    K_EXCEPT {
        vga_print_string("\n[VMM Fault] vmm_map_page_2mb_ext!", 0, 39);
    }
    K_END_TRY

    vmm_kernel_end(cr3_antes);
}

/* ============================================================================
   [5] MAPEAMENTO DE 4 KB
   
   Se o caminho estiver coberto por huge page de 2 MB (identity map), o
   get_next_table devolve 0 e nada e feito. Isso e CORRECTO — a faixa ja
   esta acessivel. Nao tentamos quebrar a huge page.
============================================================================ */

void vmm_map_page_4kb(uint64_t virt_addr, uint64_t phys_addr, uint64_t flags) {
    virt_addr &= ~0xFFFULL;
    phys_addr &= ~0xFFFULL;

    uint64_t cr3_antes = vmm_kernel_begin();

    K_TRY {
        uint64_t pml4_idx = (virt_addr >> 39) & 0x1FF;
        uint64_t pdpt_idx = (virt_addr >> 30) & 0x1FF;
        uint64_t pd_idx   = (virt_addr >> 21) & 0x1FF;
        uint64_t pt_idx   = (virt_addr >> 12) & 0x1FF;

        uint64_t* pml4 = (uint64_t*)PML4_ADDR;

        uint64_t* pdpt = get_next_table(pml4, pml4_idx);
        if (pdpt) {
            uint64_t* pd = get_next_table(pdpt, pdpt_idx);
            if (pd) {
                uint64_t* pt = get_next_table(pd, pd_idx);
                if (pt) {
                    pt[pt_idx] = phys_addr | flags;
                    __asm__ volatile("invlpg (%0)" :: "r"(virt_addr) : "memory");
                }
                /* pt == 0: huge page cobre a faixa, ja acessivel. Silencioso. */
            }
        }
    }
    K_EXCEPT {
        vga_print_string("\n[VMM Fault] vmm_map_page_4kb!", 0, 39);
    }
    K_END_TRY

    vmm_kernel_end(cr3_antes);
}

void vmm_map_area(uint64_t virt_addr, uint64_t phys_addr, size_t size, uint64_t flags) {
    size_t aligned_size = (size + 0xFFF) & ~0xFFFULL;

    /* Uma unica troca de CR3 para a area inteira, em vez de uma por pagina.
       Os vmm_map_page_4kb internos verao o CR3 ja do kernel e farao no-op. */
    uint64_t cr3_antes = vmm_kernel_begin();

    for (size_t i = 0; i < aligned_size; i += 4096) {
        vmm_map_page_4kb(virt_addr + i, phys_addr + i, flags);
    }

    vmm_kernel_end(cr3_antes);
}

/* ============================================================================
   [6] INICIALIZACAO DO IDENTITY MAP
   
   Durante esta funcao g_vmm_ready e 0, portanto nenhum mapeador troca CR3.
   Trabalhamos no CR3 que o kernel.asm deixou, escrevendo directamente nas
   tabelas fisicas. So no fim carregamos PML4_ADDR e libertamos as trocas.
============================================================================ */

void vmm_init_identity(void) {
    g_vmm_ready = 0;

    K_TRY {
        uint64_t* pml4 = (uint64_t*)PML4_ADDR;
        for (int i = 0; i < 512; i++) pml4[i] = 0;

        /* Primeiros 4 GB em huge pages de 2 MB */
        for (uint64_t addr = 0; addr < 0x100000000ULL; addr += 0x200000) {
            vmm_map_page_2mb_ext(addr, addr, PAGE_PRESENT | PAGE_WRITE | PAGE_USER);
        }

        /* Framebuffer: 32 MB com cache disable */
        uint32_t fb_address = *((uint32_t*)0x508);
        uint64_t fb_aligned = (uint64_t)fb_address & ~0x1FFFFFULL;

        for (uint64_t i = 0; i < 0x2000000; i += 0x200000) {
            uint64_t v_addr = fb_aligned + i;
            vmm_map_page_2mb_ext(v_addr, v_addr,
                                 PAGE_PRESENT | PAGE_WRITE | PAGE_PCD | PAGE_USER);
        }

        __asm__ volatile("mov %0, %%cr3" :: "r"((uint64_t)PML4_ADDR) : "memory");

        /* [FIX] So agora os mapeadores podem trocar CR3 com seguranca. */
        g_vmm_ready = 1;

        vga_print_string("\n[VMM] Paginacao Identity e Framebuffer inicializados.", 0, 39);
    }
    K_EXCEPT {
        vga_print_string("\n[VMM CRITICAL] vmm_init_identity!", 0, 39);
    }
    K_END_TRY
}

/* ============================================================================
   [7] CR3
============================================================================ */

uint64_t read_cr3(void) {
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    return cr3;
}

void write_cr3(uint64_t cr3) {
    __asm__ volatile("mov %0, %%cr3" :: "r"(cr3) : "memory");
}

/* ============================================================================
   [8] CONSULTA DE MAPEAMENTO
============================================================================ */

/* Consulta no CR3 ACTIVO: e o que o chamador quer saber ("este endereco
   esta acessivel para mim agora?"). Nao troca CR3 de proposito. */
int vmm_is_mapped(uint64_t virt_addr) {
    int status = 0;

    K_TRY {
        uint64_t* pml4 = (uint64_t*)(read_cr3() & ~0xFFFULL);

        uint64_t pml4_idx = (virt_addr >> 39) & 0x1FF;
        uint64_t pdpt_idx = (virt_addr >> 30) & 0x1FF;
        uint64_t pd_idx   = (virt_addr >> 21) & 0x1FF;
        uint64_t pt_idx   = (virt_addr >> 12) & 0x1FF;

        if (pml4[pml4_idx] & PAGE_PRESENT) {
            uint64_t* pdpt = (uint64_t*)(pml4[pml4_idx] & ~0xFFFULL);
            if (pdpt[pdpt_idx] & PAGE_PRESENT) {
                uint64_t* pd = (uint64_t*)(pdpt[pdpt_idx] & ~0xFFFULL);
                if (pd[pd_idx] & PAGE_PRESENT) {
                    if (pd[pd_idx] & PAGE_HUGE) {
                        status = 1;
                    } else {
                        uint64_t* pt = (uint64_t*)(pd[pd_idx] & ~0xFFFULL);
                        if (pt[pt_idx] & PAGE_PRESENT) status = 1;
                    }
                }
            }
        }
    }
    K_EXCEPT {
        status = 0;
    }
    K_END_TRY

    return status;
}

/* Consulta num PML4 ARBITRARIO: pode nao estar visivel no CR3 activo,
   por isso trocamos para o kernel durante a leitura. */
int vmm_is_mapped_pml4(uint64_t* pml4, uint64_t virt_addr) {
    int status = 0;
    uint64_t cr3_antes = vmm_kernel_begin();

    K_TRY {
        uint64_t pml4_idx = (virt_addr >> 39) & 0x1FF;
        uint64_t pdpt_idx = (virt_addr >> 30) & 0x1FF;
        uint64_t pd_idx   = (virt_addr >> 21) & 0x1FF;
        uint64_t pt_idx   = (virt_addr >> 12) & 0x1FF;

        if (pml4[pml4_idx] & PAGE_PRESENT) {
            uint64_t* pdpt = (uint64_t*)(pml4[pml4_idx] & ~0xFFFULL);
            if (pdpt[pdpt_idx] & PAGE_PRESENT) {
                uint64_t* pd = (uint64_t*)(pdpt[pdpt_idx] & ~0xFFFULL);
                if (pd[pd_idx] & PAGE_PRESENT) {
                    if (pd[pd_idx] & PAGE_HUGE) {
                        status = 1;   /* Huge page de 2 MB */
                    } else {
                        uint64_t* pt = (uint64_t*)(pd[pd_idx] & ~0xFFFULL);
                        if (pt[pt_idx] & PAGE_PRESENT) status = 1;
                    }
                }
            }
        }
    }
    K_EXCEPT {
        status = 0;
    }
    K_END_TRY

    vmm_kernel_end(cr3_antes);
    return status;
}

/* ============================================================================
   [9] MAPEAMENTO EM PML4 ESPECIFICO
============================================================================ */

void vmm_map_page_to_pml4(uint64_t* pml4, uint64_t virt_addr,
                          uint64_t phys_addr, uint64_t flags) {
    virt_addr &= ~0xFFFULL;
    phys_addr &= ~0xFFFULL;

    uint64_t cr3_antes = vmm_kernel_begin();

    K_TRY {
        uint64_t pml4_idx = (virt_addr >> 39) & 0x1FF;
        uint64_t pdpt_idx = (virt_addr >> 30) & 0x1FF;
        uint64_t pd_idx   = (virt_addr >> 21) & 0x1FF;
        uint64_t pt_idx   = (virt_addr >> 12) & 0x1FF;

        uint64_t* pdpt = get_next_table(pml4, pml4_idx);
        if (pdpt) {
            uint64_t* pd = get_next_table(pdpt, pdpt_idx);
            if (pd) {
                uint64_t* pt = get_next_table(pd, pd_idx);
                if (pt) {
                    pt[pt_idx] = phys_addr | flags;
                    if ((uint64_t)pml4 == (read_cr3() & ~0xFFFULL)) {
                        __asm__ volatile("invlpg (%0)" :: "r"(virt_addr) : "memory");
                    }
                }
            }
        }
    }
    K_EXCEPT {
        vga_print_string("\n[VMM Fault] vmm_map_page_to_pml4!", 0, 39);
    }
    K_END_TRY

    vmm_kernel_end(cr3_antes);
}

/* ============================================================================
   [10] MAPEAMENTO USER
   
   [FIX] Sem return no meio do K_TRY. Os returns antecipados quando
   pmm_alloc_block falhava vazavam slot da pilha E deixavam o CR3 do
   kernel activo ao voltar ao processo.
   
   Agora um unico ponto de saida, com CR3 sempre restaurado.
============================================================================ */

bool vmm_map_user(uint64_t cr3, uint64_t virt, uint64_t phys) {
    bool result = false;
    uint64_t old_cr3 = read_cr3() & ~0xFFFULL;
    int trocou = 0;

    /* Precisamos ver as tabelas do processo destino E as do kernel. Como o
       identity map do kernel cobre os primeiros 4 GB, trabalhar no CR3 do
       kernel da acesso a ambos. */
    if (old_cr3 != (uint64_t)PML4_ADDR) {
        write_cr3((uint64_t)PML4_ADDR);
        trocou = 1;
    }

    K_TRY {
        uint64_t pml4_idx = (virt >> 39) & 0x1FF;
        uint64_t pdpt_idx = (virt >> 30) & 0x1FF;
        uint64_t pd_idx   = (virt >> 21) & 0x1FF;
        uint64_t pt_idx   = (virt >> 12) & 0x1FF;

        uint64_t* pml4 = (uint64_t*)(cr3 & ~0xFFFULL);
        int ok = 1;

        /* --- Nivel 1: PML4 -> PDPT --- */
        if (!(pml4[pml4_idx] & PAGE_PRESENT)) {
            void* new_tab = pmm_alloc_block();
            if (!new_tab) {
                vga_print_string("\n[VMM ERROR] sem PDPT em vmm_map_user!", 0, 39);
                ok = 0;
            } else {
                memset(new_tab, 0, 4096);
                pml4[pml4_idx] = (uint64_t)new_tab | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
            }
        }

        if (ok) {
            uint64_t* pdpt = (uint64_t*)(pml4[pml4_idx] & ~0xFFFULL);

            /* --- Nivel 2: PDPT -> PD --- */
            if (!(pdpt[pdpt_idx] & PAGE_PRESENT)) {
                void* new_tab = pmm_alloc_block();
                if (!new_tab) {
                    vga_print_string("\n[VMM ERROR] sem PD em vmm_map_user!", 0, 39);
                    ok = 0;
                } else {
                    memset(new_tab, 0, 4096);
                    pdpt[pdpt_idx] = (uint64_t)new_tab | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
                }
            }

            if (ok) {
                uint64_t* pd = (uint64_t*)(pdpt[pdpt_idx] & ~0xFFFULL);

                /* --- Nivel 3: PD -> PT --- */
                if (!(pd[pd_idx] & PAGE_PRESENT)) {
                    void* new_tab = pmm_alloc_block();
                    if (!new_tab) {
                        vga_print_string("\n[VMM ERROR] sem PT em vmm_map_user!", 0, 39);
                        ok = 0;
                    } else {
                        memset(new_tab, 0, 4096);
                        pd[pd_idx] = (uint64_t)new_tab | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
                    }
                }

                if (ok) {
                    uint64_t* pt = (uint64_t*)(pd[pd_idx] & ~0xFFFULL);
                    /* --- Nivel 4: PT -> frame fisico --- */
                    pt[pt_idx] = (phys & ~0xFFFULL) | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
                    result = true;
                }
            }
        }
    }
    K_EXCEPT {
        vga_print_string("\n[VMM Fault] vmm_map_user!", 0, 39);
        result = false;
    }
    K_END_TRY

    /* Unico ponto de restauracao do CR3 */
    if (trocou) write_cr3(old_cr3);

    if (result) {
        __asm__ volatile("invlpg (%0)" :: "r"(virt) : "memory");
    }

    return result;
}

/* ============================================================================
   [11] PAGE FAULT DE RING 3 — EXPANSAO DINAMICA DA PILHA (DSG)
============================================================================ */

int handle_page_fault(uint64_t user_cr3, uint64_t fault_address) {
    int result = 0;

    K_TRY {
        process_t* current = get_current_process();
        if (current) {
            /* Faixa reservada para expansao da pilha (8 MB) */
            if (fault_address >= USER_STACK_BOTTOM_LIMIT &&
                fault_address <  USER_STACK_TOP) {

                uint64_t page_to_alloc = fault_address & ~0xFFFULL;
                uint64_t* process_pml4 = (uint64_t*)(user_cr3 & ~0xFFFULL);

                if (!vmm_is_mapped_pml4(process_pml4, page_to_alloc)) {
                    void* phys_frame = pmm_alloc_block();
                    if (phys_frame) {
                        /* Zera no contexto do kernel: o identity map cobre
                           os primeiros 4 GB, entao o fisico e acessivel. */
                        uint64_t cr3_antes = vmm_kernel_begin();
                        memset(phys_frame, 0, 4096);
                        vmm_kernel_end(cr3_antes);

                        if (vmm_map_user(user_cr3, page_to_alloc, (uint64_t)phys_frame)) {
                            result = 1;   /* pilha expandida */
                        }
                    }
                }
            }
        }
    }
    K_EXCEPT {
        vga_print_string("\n[VMM Fault] handle_page_fault!", 0, 39);
        result = 0;
    }
    K_END_TRY

    return result;
}
