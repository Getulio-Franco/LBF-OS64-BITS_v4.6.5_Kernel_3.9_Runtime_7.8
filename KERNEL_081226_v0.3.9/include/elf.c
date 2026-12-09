#include "elf.h"
#include "fs/fat32_file.h"
#include "mem/vmm.h"
#include "mem/pmm.h"
#include "mem/heap.h"
#include "util/string.h"
#include "drivers/video.h"
#include "drivers/proc.h"
#include "drivers/kernel_try.h" // Proteção K_TRY / K_EXCEPT no Ring 0
#include <stdbool.h> 

/* ============================================================================
   LIBERACAO DE ESPACO DE ENDERECO DE PROCESSO
   
   [FIX] O loop das entradas 1..255 liberava apenas o PDPT, abandonando
   PD, PT e as paginas de dados abaixo. O heap do Ring 3 (0x700000000000,
   entrada 224 do PML4) caia nesse caso e vazava inteiro a cada processo.
   
   Agora percorre os quatro niveis e devolve tudo ao PMM.
============================================================================ */

/* Libera uma PT: as 512 paginas de dados e a propria tabela */
/*static void liberar_pt(uint64_t* pt) {
    for (int k = 0; k < 512; k++) {
        if (pt[k] & PAGE_PRESENT) {
            uint64_t phys = pt[k] & 0x000FFFFFFFFFF000ULL;
            if (phys >= 0x800000) pmm_free_block((void*)phys);
        }
    }
    pmm_free_block(pt);
}*/

/* Libera uma PT: as 512 paginas de dados e a propria tabela */
static void liberar_pt(uint64_t* pt) {
    for (int k = 0; k < 512; k++) {
        if (pt[k] & PAGE_PRESENT) {
            uint64_t phys = pt[k] & 0x000FFFFFFFFFF000ULL;
            // Altera de 0x800000 (8MB) para 0x100000 (1MB), permitindo liberar 
            // as paginas do usuario que ficam nas faixas acima de 1MB.
            if (phys >= 0x100000) {
                pmm_free_block((void*)phys);
            }
        }
    }
    pmm_free_block(pt);
}

/* Libera uma PD: as PTs abaixo (ou a huge page) e a propria tabela */
static void liberar_pd(uint64_t* pd) {
    for (int j = 0; j < 512; j++) {
        if (!(pd[j] & PAGE_PRESENT)) continue;
        if (pd[j] & PAGE_HUGE) {
            /* pagina de 2MB: nao temos allocator de 2MB, ignora */
            continue;
        }
        uint64_t* pt = (uint64_t*)(pd[j] & 0x000FFFFFFFFFF000ULL);
        liberar_pt(pt);
    }
    pmm_free_block(pd);
}

/* Libera uma PDPT: as PDs abaixo e a propria tabela */
static void liberar_pdpt(uint64_t* pdpt) {
    for (int i = 0; i < 512; i++) {
        if (!(pdpt[i] & PAGE_PRESENT)) continue;
        if (pdpt[i] & PAGE_HUGE) continue;   /* 1GB, nao usado */
        uint64_t* pd = (uint64_t*)(pdpt[i] & 0x000FFFFFFFFFF000ULL);
        liberar_pd(pd);
    }
    pmm_free_block(pdpt);
}

void elf_unload_failed_pml4(uint64_t* pml4_phys) {
    if (!pml4_phys) return;

    uint64_t kernel_cr3 = read_cr3() & ~0xFFFULL;
    if ((uint64_t)pml4_phys == kernel_cr3) return;   /* nunca libera o ativo */

    K_TRY {
        uint64_t* pml4 = (uint64_t*)pml4_phys;

        /* entrada 0: area de usuario legada, codigo+dados+stack.
           O indice j comeca em 2 porque 0 e 1 sao do kernel/boot. */
        if (pml4[0] & PAGE_PRESENT) {
            uint64_t* pdpt = (uint64_t*)(pml4[0] & 0x000FFFFFFFFFF000ULL);
            if (pdpt[0] & PAGE_PRESENT) {
                uint64_t* pd = (uint64_t*)(pdpt[0] & 0x000FFFFFFFFFF000ULL);
                for (int j = 2; j <= 15; j++) {
                    if (!(pd[j] & PAGE_PRESENT)) continue;
                    if (pd[j] & PAGE_HUGE) continue;
                    uint64_t* pt = (uint64_t*)(pd[j] & 0x000FFFFFFFFFF000ULL);
                    liberar_pt(pt);
                }
                pmm_free_block(pd);
            }
            pmm_free_block(pdpt);
        }

        /* entradas 1..255: heap do Ring 3, pilha expansiva, outras areas.
           [FIX] agora desce ate as paginas de dados em vez de so o PDPT. */
        for (int i = 1; i < 256; i++) {
            if (!(pml4[i] & PAGE_PRESENT)) continue;
            uint64_t* pdpt = (uint64_t*)(pml4[i] & 0x000FFFFFFFFFF000ULL);
            liberar_pdpt(pdpt);
        }

        /* a raiz do processo */
        pmm_free_block(pml4_phys);
    }
    K_EXCEPT {
        vga_print_string("\n[ELF Fault] excecao ao liberar espaco do processo!", 0, 39);
    }
    K_END_TRY
}

uint64_t elf_load_file(const char* path, uint64_t* pml4_dest) {
    uint64_t entry_point = 0;

    K_TRY {
        Elf64_Ehdr elf_header;
        
        // 1. Lê o cabeçalho principal
        if (fat32_read_file_at_offset(path, (uint8_t*)&elf_header, sizeof(Elf64_Ehdr), 0) != FS_SUCCESS) {
            vga_print_string("\n[ELF v9_v3] ERRO: Falha ao ler cabecalho no FAT32.", 0, 39);
            return 0;
        }

        if (!elf_is_valid(&elf_header)) {
            vga_print_string("\n[ELF v9_v3] ERRO: Arquivo ELF invalido!", 0, 39);
            return 0;
        }

        // 2. Leitura dos Program Headers
        uint32_t phdr_size = elf_header.e_phnum * elf_header.e_phentsize;
        Elf64_Phdr* phdr = (Elf64_Phdr*)kmalloc(phdr_size); 
        if (!phdr) {
            vga_print_string("\n[ELF v9_v3] ERRO: Falha de memoria ao alocar Phdr.", 0, 39);
            return 0;
        }

        if (fat32_read_file_at_offset(path, (uint8_t*)phdr, phdr_size, elf_header.e_phoff) != FS_SUCCESS) {
            vga_print_string("\n[ELF v9_v3] ERRO: Falha ao ler Program Headers.", 0, 39);
            kfree(phdr);
            return 0;
        }

        // 3. Mapeamento dos Segmentos
        for (int i = 0; i < elf_header.e_phnum; i++) {
            if (phdr[i].p_type == PT_LOAD) {
                uint64_t page_start = phdr[i].p_vaddr & ~0xFFFULL;
                uint64_t page_end = (phdr[i].p_vaddr + phdr[i].p_memsz + 0xFFF) & ~0xFFFULL;
                for (uint64_t curr = page_start; curr < page_end; curr += 4096) {
                    if (curr < 0x100000) continue; 
                    void* phys = pmm_alloc_block();
                    if (!phys) {
                        kfree(phdr);
                        return 0;
                    }
                    memset(phys, 0, 4096);
                    vmm_map_page_to_pml4(pml4_dest, curr, (uint64_t)phys, PAGE_PRESENT | PAGE_USER | PAGE_WRITE);
                }
            }
        }
        
        // 4. Mapeamento Inicial da Pilha do Usuário (24KB Dinâmica)
        for (uint64_t i = 0; i < USER_STACK_INIT_PAGES; i++) {
            uint64_t vaddr = (USER_STACK_TOP - USER_STACK_INIT_BYTES) + (i * 4096);
            void* phys_stack = pmm_alloc_block();
            if (phys_stack) {
                memset(phys_stack, 0, 4096);
                vmm_map_page_to_pml4(pml4_dest, vaddr, (uint64_t)phys_stack, PAGE_PRESENT | PAGE_USER | PAGE_WRITE);
            }
        }

        // --- BLOCO DE ESCRITA CRÍTICA ---
        __asm__ volatile("cli");

        for (int i = 0; i < elf_header.e_phnum; i++) {
            if (phdr[i].p_type == PT_LOAD) {
                
                if (phdr[i].p_filesz > 0) {
                    uint8_t* bounce_buffer = (uint8_t*)kmalloc(4096); 
                    if (bounce_buffer) {
                        uint32_t remaining = phdr[i].p_filesz;
                        uint32_t offset = phdr[i].p_offset;
                        uint64_t dest_vaddr = phdr[i].p_vaddr;

                        while (remaining > 0) {
                            uint32_t to_read = (remaining > 4096) ? 4096 : remaining;
                            
                            fat32_read_file_at_offset(path, bounce_buffer, to_read, offset);

                            uint64_t old_cr3 = read_cr3();
                            write_cr3((uint64_t)pml4_dest);
                            
                            memcpy((void*)dest_vaddr, bounce_buffer, to_read);
                            
                            write_cr3(old_cr3);

                            remaining -= to_read;
                            offset += to_read;
                            dest_vaddr += to_read;
                        }
                        kfree(bounce_buffer);
                    } else {
                        __asm__ volatile("sti");
                        kfree(phdr);
                        return 0;
                    }
                }

                if (phdr[i].p_memsz > phdr[i].p_filesz) {
                    elf_clear_bss(pml4_dest, phdr[i].p_vaddr, phdr[i].p_filesz, phdr[i].p_memsz);
                }
            }
        }
        
        __asm__ volatile("sti");
        
        kfree(phdr); 
        entry_point = elf_header.e_entry;
    }
    K_EXCEPT {
        vga_print_string("\n[ELF Fault] Exceção capturada durante carregamento do ELF!", 0, 39);
        __asm__ volatile("sti");
        entry_point = 0;
    }
    K_END_TRY

    return entry_point;
}

uint64_t create_elf_process(const char* filename) {
    if (!filename || filename[0] == '\0') {
        return 0;
    }

    uint64_t created_pid = 0;

    K_TRY {
        // Cache local fixo para o nome do arquivo
        char safe_filename[64];
        for (int k = 0; k < 63; k++) {
            safe_filename[k] = filename[k];
            if (filename[k] == '\0') break;
        }
        safe_filename[63] = '\0';

        // Alocação e Inicialização Isolada das Páginas
        uint64_t* new_pml4 = (uint64_t*)pmm_alloc_block();
        if (!new_pml4) {
            vga_print_string("\n[ELF v9_v3] ERRO: Falha PML4!", 0, 39);
            return 0;
        }
        memset(new_pml4, 0, 4096);

        uint64_t* kernel_pml4 = (uint64_t*)(read_cr3() & ~0xFFFULL);

        // Mapear o Kernel (High Half)
        for(int i = 256; i < 512; i++) {
            new_pml4[i] = kernel_pml4[i];
        }

        // Isolamento do Identity Mapping (0 a 512GB)
        uint64_t* kernel_pdpt = (uint64_t*)(kernel_pml4[0] & ~0xFFFULL);
        
        uint64_t* new_pdpt = (uint64_t*)pmm_alloc_block();
        if (!new_pdpt) {
            pmm_free_block(new_pml4);
            return 0;
        }
        
        memset(new_pdpt, 0, 4096);
        new_pml4[0] = ((uint64_t)new_pdpt) | PAGE_PRESENT | PAGE_USER | PAGE_WRITE; 

        for (int i = 0; i < 512; i++) {
            if (kernel_pdpt[i] & PAGE_PRESENT) {
                if (i == 0) {
                    uint64_t* new_pd = (uint64_t*)pmm_alloc_block();
                    if (!new_pd) {
                        pmm_free_block(new_pdpt);
                        pmm_free_block(new_pml4);
                        return 0;
                    }
                    memset(new_pd, 0, 4096);
                    new_pdpt[0] = ((uint64_t)new_pd) | PAGE_PRESENT | PAGE_USER | PAGE_WRITE;

                    uint64_t* kernel_pd = (uint64_t*)(kernel_pdpt[0] & ~0xFFFULL);
                    
                    for (int j = 0; j < 512; j++) {
                        if (j >= 2 && j <= 15) {
                            new_pd[j] = 0;
                        } else if (kernel_pd[j] & PAGE_PRESENT) {
                            new_pd[j] = kernel_pd[j] | PAGE_USER; 
                        }
                    }
                } else {
                    new_pdpt[i] = kernel_pdpt[i] | PAGE_USER;
                }
            }
        }

        // Carregamento do ELF
        uint64_t entry = elf_load_file(safe_filename, new_pml4);
        
        if (entry > 0) {
            vga_print_string("\n[ELF v9_v3] ELF carregado com sucesso. Chamando create_process...", 0, 39);
            uint64_t pid = create_process((void(*)())entry, 3, safe_filename, (uint64_t)new_pml4);
            
            if (pid == 0) {
                elf_unload_failed_pml4(new_pml4);
                return 0;
            }
            
            created_pid = pid;
        } else {
            vga_print_string("\n[ELF v9_v3] ERRO: Falha em elf_load_file!", 0, 39);
            elf_unload_failed_pml4(new_pml4);
            created_pid = 0; 
        }
    }
    K_EXCEPT {
        vga_print_string("\n[ELF Fault] Exceção capturada em create_elf_process!", 0, 39);
        created_pid = 0;
    }
    K_END_TRY

    return created_pid;
}

bool elf_is_valid(Elf64_Ehdr* header) {
    bool valid = false;

    K_TRY {
        if (header->e_ident[EI_MAG0] == 0x7F &&
            header->e_ident[EI_MAG1] == 'E'  &&
            header->e_ident[EI_MAG2] == 'L'  &&
            header->e_ident[EI_MAG3] == 'F'  &&
            header->e_ident[EI_CLASS] == ELFCLASS64 &&
            header->e_ident[EI_DATA] == ELFDATA2LSB &&
            (header->e_type == ET_EXEC || header->e_type == ET_DYN)) {
            valid = true;
        }
    }
    K_EXCEPT {
        valid = false;
    }
    K_END_TRY

    return valid;
}

void elf_clear_bss(uint64_t* pml4_dest, uint64_t vaddr, uint64_t file_size, uint64_t mem_size) {
    if (mem_size <= file_size) return;

    K_TRY {
        uint64_t bss_start = vaddr + file_size;
        uint64_t bss_size = mem_size - file_size;

        uint64_t old_cr3 = read_cr3();
        write_cr3((uint64_t)pml4_dest);

        memset((void*)bss_start, 0, bss_size);

        write_cr3(old_cr3);
    }
    K_EXCEPT {
        vga_print_string("\n[ELF Fault] Exceção em elf_clear_bss ao limpar memória BSS!", 0, 39);
    }
    K_END_TRY
}
