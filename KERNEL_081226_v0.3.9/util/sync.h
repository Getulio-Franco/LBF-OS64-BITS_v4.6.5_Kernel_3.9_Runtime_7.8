/**
 * ============================================================================
 * SYNC.H - Primitivas de sincronizacao (v1.1)
 * ============================================================================
 *
 * [FIX v1.1] Include guard adicionado. Sem ele, dois caminhos de inclusao
 * no mesmo translation unit (ex: fat32_file.c -> fat32_file.h -> sync.h e
 * fat32_file.c -> sync.h) redefiniam as funcoes static inline.
 *
 * NOTA: estas primitivas giram sem ceder CPU. Usar apenas em seccoes
 * curtas e nao-preemptiveis. Para I/O de disco usar fat32_vol_lock(),
 * que cede CPU apos algumas tentativas — com o cli da syscall, girar
 * sem ceder pode travar se o dono for preemptado.
 * ============================================================================
 */

#ifndef UTIL_SYNC_H
#define UTIL_SYNC_H

#include <stdint.h>

typedef volatile int spinlock_t;

#define SPINLOCK_UNLOCKED  0
#define SPINLOCK_LOCKED    1

static inline void spin_lock(spinlock_t* lock) {
    if (!lock) return;
    while (__sync_lock_test_and_set(lock, SPINLOCK_LOCKED)) {
        __asm__ volatile("pause");
    }
}

static inline void spin_unlock(spinlock_t* lock) {
    if (!lock) return;
    __sync_lock_release(lock);
}

/* Tenta tomar sem esperar. Devolve 1 se conseguiu, 0 se estava ocupado. */
static inline int spin_trylock(spinlock_t* lock) {
    if (!lock) return 0;
    return (__sync_lock_test_and_set(lock, SPINLOCK_LOCKED) == 0) ? 1 : 0;
}

#endif /* UTIL_SYNC_H */
