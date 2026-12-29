/* Keeping memory pages inaccessible and catching the accesses to them (main/fblock.c).
 * OSAL_PAGEFAULT is defined where this exists: Windows, and Linux on x86-64. */

#if !defined(OSAL_PAGEFAULT_H)
#define OSAL_PAGEFAULT_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) || (defined(__linux__) && defined(__x86_64__))
#define OSAL_PAGEFAULT

enum { OSAL_PAGE_NONE, OSAL_PAGE_READ, OSAL_PAGE_READWRITE };

struct osal_fault
{
    void* context;       /* the thread's registers (osal_context_*) */
    uintptr_t address;   /* the address accessed */
    int write;
    int step;            /* not a fault: the instruction run with osal_context_step is done */
};
/* Runs on the thread that faulted, at the access itself: it may do what code there may do,
 * locks and allocations included, as long as only faults it recognizes get that far.
 * Returns 1 to go on with the context, 0 if the fault isn't its own. */
typedef int (*osal_fault_handler)(struct osal_fault* fault);

/* Puts the handler in front of the ones there are. Again on the thread that will fault,
 * now and then: it is put back if something took its place. Returns 0 on failure. */
int osal_fault_install(osal_fault_handler handler);
void osal_fault_remove(void);

/* Returns 0 if any page may have kept its old access. */
int osal_page_protect(void* start, size_t size, int access);
/* Whether a page that isn't protected (any more) can be read and written */
int osal_page_is_open(void* page);

uintptr_t osal_context_ip(const void* context);
void osal_context_set_ip(void* context, uintptr_t ip);
/* A general register by its x86-64 number (rax rcx rdx rbx rsp rbp rsi rdi r8-r15) */
uint64_t* osal_context_reg(void* context, int number);
/* Run one instruction only, then report a step (on), or go on normally */
void osal_context_step(void* context, int on);

/* The library that holds the code at ip: its base address (0 unknown) and name */
uintptr_t osal_code_module(uintptr_t ip);
int osal_module_name(uintptr_t module, char* name, size_t size);

/* One recursive lock, for the handler and the code that changes protections */
int osal_fault_lock_init(void);
void osal_fault_lock_free(void);
void osal_fault_lock(void);
void osal_fault_unlock(void);

uintptr_t osal_thread_id(void);
/* A worker thread (one at a time). Returns 0 on failure. */
int osal_worker_start(void (*run)(void* arg), void* arg);
void osal_worker_join(void);
void osal_atomic_set(volatile long* value, long now);

long long osal_ticks(void);
long long osal_ticks_us(long long ticks);
#endif

#endif /* OSAL_PAGEFAULT_H */
