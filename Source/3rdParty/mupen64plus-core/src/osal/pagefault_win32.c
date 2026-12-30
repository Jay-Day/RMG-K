/* Page protection and access faults, Windows. See pagefault.h. */

#include "pagefault.h"

#include <windows.h>

static osal_fault_handler l_handler = NULL;
static PVOID l_veh = NULL;
static CRITICAL_SECTION l_lock;
static HANDLE l_worker = NULL;

static LONG CALLBACK fault_veh(PEXCEPTION_POINTERS info)
{
    const EXCEPTION_RECORD* rec = info->ExceptionRecord;
    struct osal_fault fault;
    fault.context = info->ContextRecord;
    fault.address = 0;
    fault.write = 0;
    fault.step = rec->ExceptionCode == EXCEPTION_SINGLE_STEP;
    if (!fault.step)
    {
        if (rec->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || rec->NumberParameters < 2 || rec->ExceptionInformation[0] > 1)
            return EXCEPTION_CONTINUE_SEARCH;
        fault.address = (uintptr_t)rec->ExceptionInformation[1];
        fault.write = rec->ExceptionInformation[0] == 1;
    }
    return l_handler(&fault) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}

int osal_fault_install(osal_fault_handler handler)
{
    if (l_veh != NULL)
        return 1;
    l_handler = handler;
    l_veh = AddVectoredExceptionHandler(1, fault_veh);
    return l_veh != NULL;
}

void osal_fault_remove(void)
{
    if (l_veh != NULL)
        RemoveVectoredExceptionHandler(l_veh);
    l_veh = NULL;
}

int osal_page_protect(void* start, size_t size, int access)
{
    static const DWORD protect[] = { PAGE_NOACCESS, PAGE_READONLY, PAGE_READWRITE };
    DWORD old;
    return VirtualProtect(start, size, protect[access], &old) != 0;
}

int osal_page_is_open(void* page)
{
    MEMORY_BASIC_INFORMATION m;
    return VirtualQuery(page, &m, sizeof(m)) != 0 && m.State == MEM_COMMIT && m.Protect == PAGE_READWRITE;
}

#if defined(_WIN64)
uintptr_t osal_context_ip(const void* context)
{
    return (uintptr_t)((const CONTEXT*)context)->Rip;
}

void osal_context_set_ip(void* context, uintptr_t ip)
{
    ((CONTEXT*)context)->Rip = (DWORD64)ip;
}

uint64_t* osal_context_reg(void* context, int number)
{
    return (uint64_t*)&((CONTEXT*)context)->Rax + number;   /* in the order of their numbers */
}
#else
uintptr_t osal_context_ip(const void* context)
{
    return (uintptr_t)((const CONTEXT*)context)->Eip;
}
#endif

void osal_context_step(void* context, int on)
{
    if (on)
        ((CONTEXT*)context)->EFlags |= 0x100;   /* the trap flag */
    else
        ((CONTEXT*)context)->EFlags &= ~(DWORD)0x100;
}

uintptr_t osal_code_module(uintptr_t ip)
{
    HMODULE module = NULL;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)ip, &module))
        return 0;
    return (uintptr_t)module;
}

int osal_module_name(uintptr_t module, char* name, size_t size)
{
    return GetModuleFileNameA((HMODULE)module, name, (DWORD)size) > 0;
}

int osal_fault_lock_init(void)
{
    InitializeCriticalSection(&l_lock);
    return 1;
}

void osal_fault_lock_free(void)
{
    DeleteCriticalSection(&l_lock);
}

void osal_fault_lock(void)
{
    EnterCriticalSection(&l_lock);
}

void osal_fault_unlock(void)
{
    LeaveCriticalSection(&l_lock);
}

uintptr_t osal_thread_id(void)
{
    return GetCurrentThreadId();
}

struct worker
{
    void (*run)(void* arg);
    void* arg;
};
static struct worker l_work;

static DWORD WINAPI worker_main(LPVOID arg)
{
    const struct worker work = *(const struct worker*)arg;
    work.run(work.arg);
    return 0;
}

int osal_worker_start(void (*run)(void* arg), void* arg)
{
    l_work.run = run;
    l_work.arg = arg;
    l_worker = CreateThread(NULL, 64 * 1024, worker_main, &l_work, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    return l_worker != NULL;
}

void osal_worker_join(void)
{
    WaitForSingleObject(l_worker, INFINITE);
    CloseHandle(l_worker);
    l_worker = NULL;
}

void osal_atomic_set(volatile long* value, long now)
{
    InterlockedExchange(value, now);
}

long long osal_ticks(void)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}

long long osal_ticks_us(long long ticks)
{
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    return ticks * 1000000 / frequency.QuadPart;
}
