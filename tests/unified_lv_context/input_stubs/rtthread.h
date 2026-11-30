#ifndef UNIFIED_LV_CONTEXT_RTTHREAD_H
#define UNIFIED_LV_CONTEXT_RTTHREAD_H
#include <stddef.h>
#include <stdint.h>
typedef int rt_err_t;
typedef int rt_base_t;
typedef uint32_t rt_tick_t;
typedef uint32_t rt_uint32_t;
typedef uint8_t rt_uint8_t;
typedef size_t rt_size_t;
typedef void *rt_thread_t;
#define RT_EOK 0
#define RT_EBUSY 2
#define RT_TICK_PER_SECOND 1000
#define RT_NULL NULL
#define RTM_EXPORT(x)
struct rt_device;
typedef struct rt_device *rt_device_t;
struct rt_device {
    void *user_data;
    rt_err_t (*rx_indicate)(rt_device_t dev, rt_size_t size);
};
static inline rt_device_t rt_device_find(const char *name) { (void)name; return NULL; }
static inline rt_err_t rt_device_set_rx_indicate(rt_device_t dev, rt_err_t (*rx_ind)(rt_device_t, rt_size_t))
{ (void)dev; (void)rx_ind; return RT_EOK; }
#endif
