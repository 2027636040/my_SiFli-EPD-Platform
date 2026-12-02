#ifndef FONT_CACHE_HOST_RTTHREAD_H
#define FONT_CACHE_HOST_RTTHREAD_H

#include <assert.h>
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

#define RT_TICK_PER_SECOND 1000
#define RT_WAITING_FOREVER (-1)
#define RT_IPC_FLAG_PRIO 1
#define RT_ALIGN(n, a) (((n) + (a) - 1) & ~((uintptr_t)(a) - 1))

typedef intptr_t rt_base_t;
typedef uint8_t rt_uint8_t;
typedef uint32_t rt_uint32_t;
typedef uint32_t rt_tick_t;
typedef struct rt_thread *rt_thread_t;
struct rt_mutex {
#ifdef _WIN32
    CRITICAL_SECTION native;
#else
    pthread_mutex_t native;
#endif
    unsigned depth, max_depth;
};

static inline int rt_mutex_init(struct rt_mutex *m, const char *name, rt_uint8_t policy)
{
    (void)name; (void)policy;
#ifdef _WIN32
    InitializeCriticalSection(&m->native);
#else
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&m->native, &attr);
    pthread_mutexattr_destroy(&attr);
#endif
    m->depth = m->max_depth = 0;
    return 0;
}

static inline int rt_mutex_take(struct rt_mutex *m, int32_t timeout)
{
    assert(timeout == RT_WAITING_FOREVER);
#ifdef _WIN32
    EnterCriticalSection(&m->native);
#else
    pthread_mutex_lock(&m->native);
#endif
    if (++m->depth > m->max_depth) m->max_depth = m->depth;
    return 0;
}

static inline int rt_mutex_release(struct rt_mutex *m)
{
    assert(m->depth != 0);
    --m->depth;
#ifdef _WIN32
    LeaveCriticalSection(&m->native);
#else
    pthread_mutex_unlock(&m->native);
#endif
    return 0;
}

static inline rt_thread_t rt_thread_self(void)
{
#ifdef _WIN32
    return (rt_thread_t)(uintptr_t)GetCurrentThreadId();
#else
    return (rt_thread_t)(uintptr_t)pthread_self();
#endif
}

static inline rt_tick_t rt_tick_get(void)
{
#ifdef _WIN32
    static volatile LONG ticks;
    return (rt_tick_t)InterlockedIncrement(&ticks);
#else
    static uint32_t ticks;
    return (rt_tick_t)__atomic_add_fetch(&ticks, 1u, __ATOMIC_SEQ_CST);
#endif
}

#endif
