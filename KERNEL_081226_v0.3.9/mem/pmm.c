#include "pmm.h"
#include "util/string.h" // Para o memset, se necessário
#include "drivers/video.h" // Para vga_print_string (Debug)
#include "drivers/kernel_try.h" // Proteção K_TRY / K_EXCEPT no Kernel

static uint32_t* bitmap;
static size_t total_blocks;
static size_t bitmap_size; 
static uint32_t last_bit_index = 0; 

/**
 * @brief Inicializa o Gerenciador de Memória Física (PMM)
 */
void pmm_init(size_t mem_size, void* bitmap_addr) {
    K_TRY {
        bitmap = (uint32_t*)bitmap_addr;
        total_blocks = mem_size / PAGE_SIZE;
        
        // Calcula quantos uint32_t são necessários para cobrir todos os blocos
        bitmap_size = (total_blocks + 31) / 32;

        // Inicia tudo como ocupado (1). 
        // O mapeamento E820 deve liberar as áreas seguras via pmm_free_block.
        for (size_t i = 0; i < bitmap_size; i++) {
            bitmap[i] = 0xFFFFFFFF; 
        }
        
        last_bit_index = 0;
        vga_print_string("\n[PMM] Gerenciador de memoria fisica inicializado.", 0, 39);
    }
    K_EXCEPT {
        vga_print_string("\n[PMM Fault] Excecao fatal durante a inicializacao do PMM!", 0, 39);
    }
    K_END_TRY
}

/**
 * @brief Libera um bloco de memória (marca como 0 no bitmap)
 */
void pmm_free_block(void* addr) {
    K_TRY {
        uintptr_t phys_addr = (uintptr_t)addr;
        uint32_t block_id = (uint32_t)(phys_addr / PAGE_SIZE);

        if (block_id >= total_blocks) return;

        uint32_t word_index = block_id / 32;
        uint32_t bit_index = block_id % 32;

        // Marca como livre (0)
        bitmap[word_index] &= ~(1U << bit_index);

        /* OTIMIZAÇÃO: Se o bloco liberado estiver em um índice menor do que 
         * o atual, movemos o 'last_bit_index' para lá. Isso garante que as 
         * próximas alocações usem primeiro os "buracos" deixados no início da memória.
         */
        if (word_index < last_bit_index) {
            last_bit_index = word_index;
        }
    }
    K_EXCEPT {
        vga_print_string("\n[PMM Fault] Excecao capturada em pmm_free_block!", 0, 39);
    }
    K_END_TRY
}

/**
 * @brief Marca um bloco como ocupado (marca como 1 no bitmap)
 */
void pmm_mark_block(void* addr) {
    K_TRY {
        uintptr_t phys_addr = (uintptr_t)addr;
        uint32_t block_id = (uint32_t)(phys_addr / PAGE_SIZE);

        if (block_id >= total_blocks) return;

        bitmap[block_id / 32] |= (1U << (block_id % 32));
    }
    K_EXCEPT {
        vga_print_string("\n[PMM Fault] Excecao capturada em pmm_mark_block!", 0, 39);
    }
    K_END_TRY
}

/**
 * @brief Aloca um bloco de memória física (Busca Circular / Next-Fit)
 * @return Endereço físico da página alocada ou NULL se houver falta de memória.
 */
void* pmm_alloc_block() {
    void* allocated_block = NULL;

    K_TRY {
        if (!bitmap) {
            vga_print_string("\n[PMM ERROR] Bitmap nao inicializado!", 0, 39);
        } else {
            // Percorremos o bitmap partindo de onde paramos da última vez
            for (uint32_t i = 0; i < bitmap_size; i++) {
                uint32_t index = (last_bit_index + i) % bitmap_size;
                uint32_t word = bitmap[index];

                // Se o uint32_t não estiver todo em 1 (cheio)
                if (word != 0xFFFFFFFF) {
                    uint32_t free_bit;

                    // BSF encontra o bit 0 (livre) instantaneamente
                    __asm__ volatile(
                        "bsf %1, %0"
                        : "=r"(free_bit)
                        : "r"(~word)
                    );

                    uint32_t block_id = (index * 32) + free_bit;

                    if (block_id >= total_blocks) {
                        vga_print_string("\n[PMM ERROR] Bloco fora do limite total da RAM!", 0, 39);
                        break; // Válido pois está dentro do loop for
                    }

                    // MARCA O BLOCO COMO OCUPADO
                    bitmap[index] |= (1U << free_bit);
                    
                    // Otimização Next-Fit
                    last_bit_index = index;

                    allocated_block = (void*)((uintptr_t)block_id * PAGE_SIZE);
                    break; // Válido pois está dentro do loop for
                }
            }

            if (!allocated_block) {
                vga_print_string("\n[PMM ERROR] Out of Memory (OOM)! Nao ha blocos livres.", 0, 39);
            }
        }
    }
    K_EXCEPT {
        vga_print_string("\n[PMM Fault] Excecao capturada em pmm_alloc_block!", 0, 39);
        allocated_block = NULL;
    }
    K_END_TRY

    return allocated_block;
}

/**
 * @brief Retorna o total de blocos físicos gerenciados pelo PMM.
 */
size_t pmm_get_total_blocks(void) {
    return total_blocks;
}

size_t pmm_get_free_blocks(void) {
    size_t free_count = 0;
    for (size_t i = 0; i < bitmap_size; i++) {
        uint32_t word = bitmap[i];
        if (word == 0xFFFFFFFF) continue; // Tudo cheio
        for (int b = 0; b < 32; b++) {
            if (!(word & (1U << b))) {
                free_count++;
            }
        }
    }
    return free_count;
}
