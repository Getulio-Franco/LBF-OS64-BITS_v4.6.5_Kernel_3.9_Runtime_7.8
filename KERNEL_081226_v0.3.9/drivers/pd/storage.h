/**
 * ============================================================================
 * STORAGE.H - GERENCIADOR UNIFICADO DE DISCOS (v2.1)
 * ============================================================================
 *
 * Abstrai SATA (AHCI) e USB (EHCI) atras de uma interface comum por dev_id.
 *
 *   dev 0 = SATA / C:
 *   dev 1 = USB  / D:
 *   dev 2 = USB  / E:   (reservado — enumeracao de 2 pendrives pendente)
 *
 * CONVENCAO DE RETORNO das funcoes de I/O:  1 = sucesso, 0 = falha.
 * Os drivers subjacentes usam convencoes diferentes (AHCI: 0 = sucesso;
 * EHCI: 1 = sucesso). A traducao e feita em storage.c.
 *
 * Este header contem APENAS declaracoes. A implementacao esta em storage.c.
 * ============================================================================
 */

#ifndef STORAGE_H
#define STORAGE_H

#include <stdint.h>
#include <stddef.h>

#define STORAGE_MAX_DEVICES   4

#define STORAGE_DEV_SATA      0
#define STORAGE_DEV_USB       1
#define STORAGE_DEV_USB2      2

/* Assinaturas dos drivers de hardware.
   NOTA: no EHCI o primeiro parametro e o ENDERECO USB, nao o dev_id.
   Ver comentario em storage.c sobre o mapeamento dev->addr. */
typedef int (*storage_read_func_t)(uint32_t lba, uint32_t count, void* buffer);
typedef int (*storage_write_func_t)(uint32_t lba, uint32_t count, const void* buffer);

typedef struct {
    uint8_t  id;
    uint8_t  active;            /* 1 se registado e montado */
    uint32_t total_sectors;
    uint32_t block_size;
    const char* name;
    storage_read_func_t  read_sectors;
    storage_write_func_t write_sectors;
} block_device_t;

void storage_init(void);

int  storage_register_device(uint8_t id, const char* name,
                             uint32_t total_sectors, uint32_t block_size,
                             storage_read_func_t read_f, storage_write_func_t write_f);

void storage_unregister_device(uint8_t id);

/* Le count sectores a partir de lba. 1 sucesso, 0 falha. */
int storage_read_sectors(uint8_t dev_id, uint32_t lba, uint32_t count, void* buffer);

/* Escreve count sectores a partir de lba. 1 sucesso, 0 falha.
   A escrita USB pode estar desligada em tempo de compilacao — ver
   STORAGE_USB_WRITE_ENABLED em storage.c. */
int storage_write_sectors(uint8_t dev_id, uint32_t lba, uint32_t count, const void* buffer);

/* Consulta se o dispositivo esta registado e activo. */
int storage_dev_pronto(uint8_t dev_id);

/* Diagnostico: 1 se a escrita USB esta habilitada nesta build. */
int storage_usb_write_habilitada(void);

#endif /* STORAGE_H */
