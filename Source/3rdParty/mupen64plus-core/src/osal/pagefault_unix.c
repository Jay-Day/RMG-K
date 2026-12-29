/* Page protection and access faults, Linux on x86-64. See pagefault.h. */

#define _GNU_SOURCE   /* dladdr, the registers' names */

#include "pagefault.h"

#ifdef OSAL_PAGEFAULT
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <ucontext.h>

enum { FAULTS = 2 };
static const int l_signals[FAULTS] = { SIGSEGV, SIGTRAP };
static struct sigaction l_before[FAULTS];   /* what each signal did before the handler was installed */
static osal_fault_handler l_handler = NULL;
static volatile uintptr_t l_passing = 0;    /* the thread running such an earlier handler */
static pthread_mutex_t l_lock;
static pthread_t l_worker;

/* A signal that isn't the handler's does what it did before. */
static void fault_pass_on(int which, siginfo_t* info, void* context)
{
    struct sigaction before = l_before[which];
    const int number = l_signals[which];
    const int sent = info->si_code <= 0;    /* by kill() or raise(), not by an instruction */
    sigset_t block, mask;
    if (before.sa_handler == SIG_IGN && !(before.sa_flags & SA_SIGINFO) && sent)
        return;
    /* the second time around: the earlier handler passes on to this one */
    if (l_passing == osal_thread_id() ||
        (!(before.sa_flags & SA_SIGINFO) && (before.sa_handler == SIG_DFL || before.sa_handler == SIG_IGN)))
    {
        memset(&before, 0, sizeof(before));
        before.sa_handler = SIG_DFL;
        sigaction(number, &before, NULL);
        /* the instruction faults again, and the crash is reported where it happened */
        if (sent || number != SIGSEGV)
            raise(number);
        return;
    }
    block = before.sa_mask;
    if (!(before.sa_flags & SA_NODEFER))
        sigaddset(&block, number);
    if (before.sa_flags & SA_RESETHAND)
    {
        l_before[which].sa_handler = SIG_DFL;
        l_before[which].sa_flags = 0;
    }
    pthread_sigmask(SIG_BLOCK, &block, &mask);
    l_passing = osal_thread_id();
    if (before.sa_flags & SA_SIGINFO)
        before.sa_sigaction(number, info, context);
    else
        before.sa_handler(number);
    l_passing = 0;
    pthread_sigmask(SIG_SETMASK, &mask, NULL);
}

static void fault_signal(int number, siginfo_t* info, void* context)
{
    const greg_t* regs = ((const ucontext_t*)context)->uc_mcontext.gregs;
    const int which = number == SIGTRAP;
    const int saved = errno;
    struct osal_fault fault;
    int own = 0;
    fault.context = context;
    fault.address = (uintptr_t)info->si_addr;
    /* the page fault's error code: bit 1 a write, bit 4 an instruction fetch */
    fault.write = (regs[REG_ERR] & 2) != 0;
    fault.step = which;
    if (l_handler != NULL)
    {
        if (which)
            own = info->si_code == TRAP_TRACE && l_handler(&fault);
        else
            own = info->si_code > 0 && regs[REG_TRAPNO] == 14 && !(regs[REG_ERR] & 16) && l_handler(&fault);
    }
    errno = saved;
    if (!own)
        fault_pass_on(which, info, context);
}

int osal_fault_install(osal_fault_handler handler)
{
    struct sigaction now, own;
    sigset_t both;
    int i;
    l_handler = handler;
    memset(&own, 0, sizeof(own));
    own.sa_sigaction = fault_signal;
    /* SA_NODEFER: a crash inside the handler is passed on too */
    own.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&own.sa_mask);
    sigemptyset(&both);
    for (i = 0; i < FAULTS; ++i)
    {
        if (sigaction(l_signals[i], NULL, &now) != 0)
            return 0;
        if (!(now.sa_flags & SA_SIGINFO) || now.sa_sigaction != fault_signal)
        {
            l_before[i] = now;
            if (sigaction(l_signals[i], &own, NULL) != 0)
                return 0;
        }
        sigaddset(&both, l_signals[i]);
    }
    /* A fault whose signal is blocked ends the program. A handler left by longjmp() keeps its
     * signal blocked (the cxd4 RSP plugin did that). */
    return pthread_sigmask(SIG_UNBLOCK, &both, NULL) == 0;
}

void osal_fault_remove(void)
{
    struct sigaction now;
    int i;
    for (i = 0; i < FAULTS; ++i)
        if (sigaction(l_signals[i], NULL, &now) == 0 && (now.sa_flags & SA_SIGINFO) && now.sa_sigaction == fault_signal)
            sigaction(l_signals[i], &l_before[i], NULL);
    l_handler = NULL;
}

int osal_page_protect(void* start, size_t size, int access)
{
    static const int protect[] = { PROT_NONE, PROT_READ, PROT_READ | PROT_WRITE };
    return mprotect(start, size, protect[access]) == 0;
}

int osal_page_is_open(void* page)
{
    /* nothing tells a page's protection short of reading /proc: opening it again does no harm,
     * and fails if there is no memory */
    return mprotect((void*)((uintptr_t)page & ~(uintptr_t)4095), 4096, PROT_READ | PROT_WRITE) == 0;
}

uintptr_t osal_context_ip(const void* context)
{
    return (uintptr_t)((const ucontext_t*)context)->uc_mcontext.gregs[REG_RIP];
}

void osal_context_set_ip(void* context, uintptr_t ip)
{
    ((ucontext_t*)context)->uc_mcontext.gregs[REG_RIP] = (greg_t)ip;
}

uint64_t* osal_context_reg(void* context, int number)
{
    static const int regs[16] = { REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP, REG_RSI, REG_RDI,
                                  REG_R8, REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15 };
    return (uint64_t*)&((ucontext_t*)context)->uc_mcontext.gregs[regs[number]];
}

void osal_context_step(void* context, int on)
{
    greg_t* flags = &((ucontext_t*)context)->uc_mcontext.gregs[REG_EFL];
    *flags = on ? *flags | 0x100 : *flags & ~(greg_t)0x100;   /* the trap flag */
}

uintptr_t osal_code_module(uintptr_t ip)
{
    Dl_info info;
    return dladdr((void*)ip, &info) != 0 ? (uintptr_t)info.dli_fbase : 0;
}

int osal_module_name(uintptr_t module, char* name, size_t size)
{
    Dl_info info;
    return dladdr((void*)module, &info) != 0 && info.dli_fname != NULL && snprintf(name, size, "%s", info.dli_fname) > 0;
}

int osal_fault_lock_init(void)
{
    pthread_mutexattr_t recursive;
    int ok;
    if (pthread_mutexattr_init(&recursive) != 0)
        return 0;
    ok = pthread_mutexattr_settype(&recursive, PTHREAD_MUTEX_RECURSIVE) == 0 && pthread_mutex_init(&l_lock, &recursive) == 0;
    pthread_mutexattr_destroy(&recursive);
    return ok;
}

void osal_fault_lock_free(void)
{
    pthread_mutex_destroy(&l_lock);
}

void osal_fault_lock(void)
{
    pthread_mutex_lock(&l_lock);
}

void osal_fault_unlock(void)
{
    pthread_mutex_unlock(&l_lock);
}

uintptr_t osal_thread_id(void)
{
    return (uintptr_t)pthread_self();
}

struct worker
{
    void (*run)(void* arg);
    void* arg;
};
static struct worker l_work;

static void* worker_main(void* arg)
{
    const struct worker work = *(const struct worker*)arg;
    work.run(work.arg);
    return NULL;
}

int osal_worker_start(void (*run)(void* arg), void* arg)
{
    l_work.run = run;
    l_work.arg = arg;
    return pthread_create(&l_worker, NULL, worker_main, &l_work) == 0;
}

void osal_worker_join(void)
{
    pthread_join(l_worker, NULL);
}

void osal_atomic_set(volatile long* value, long now)
{
    __atomic_store_n(value, now, __ATOMIC_SEQ_CST);
}

long long osal_ticks(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000000000 + now.tv_nsec;
}

long long osal_ticks_us(long long ticks)
{
    return ticks / 1000;
}
#endif
