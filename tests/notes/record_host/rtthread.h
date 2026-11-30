#ifndef NOTES_RECORD_HOST_RTTHREAD_H
#define NOTES_RECORD_HOST_RTTHREAD_H
#include <stdint.h>
struct rt_thread { int unused; };
struct rt_event { int unused; };
void rt_thread_mdelay(int milliseconds);
uint32_t rt_tick_get(void);
void rt_thread_yield(void);
#endif
