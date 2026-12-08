/* SPDX-License-Identifier: Apache-2.0 */
#include "epd_hw_crc.h"

#include <rtthread.h>
#include <rtdevice.h>
#include <rthw.h>
#include "bf0_hal.h"

#ifdef HAL_CRC_MODULE_ENABLED
static struct rt_mutex s_hw_crc_lock;
static volatile uint8_t s_hw_crc_lock_ready;

uint32_t epd_hw_crc32_raw(uint32_t raw_crc, const void *data, size_t size)
{
    if (!data || size == 0)
        return raw_crc;

    rt_base_t level = rt_hw_interrupt_disable();
    if (!s_hw_crc_lock_ready)
    {
        if (rt_mutex_init(&s_hw_crc_lock, "hwcrc", RT_IPC_FLAG_PRIO) == RT_EOK)
            s_hw_crc_lock_ready = 1;
    }
    uint8_t ready = s_hw_crc_lock_ready;
    rt_hw_interrupt_enable(level);

    if (ready && rt_thread_self() != RT_NULL && rt_interrupt_get_nest() == 0)
        rt_mutex_take(&s_hw_crc_lock, RT_WAITING_FOREVER);

#ifdef RT_USING_PM
    rt_pm_request(PM_SLEEP_MODE_IDLE);
    rt_pm_hw_device_start();
#endif
#ifdef RCC_MOD_CRC1
    HAL_RCC_EnableModule(RCC_MOD_CRC1);
#elif defined(RCC_MOD_CRC)
    HAL_RCC_EnableModule(RCC_MOD_CRC);
#endif

    CRC_HandleTypeDef hcrc;
    hcrc.Instance = hwp_crc;
    hcrc.Lock = HAL_UNLOCKED;
    hcrc.State = HAL_CRC_STATE_READY;
    hcrc.Mode = CRC_32;

    HAL_CRC_Setmode_Customized(&hcrc, __RBIT(raw_crc), 0x04C11DB7U, CRC_32);
    uint32_t res = ~HAL_CRC_Accumulate(&hcrc, (uint8_t *)data, (uint32_t)size);

#ifdef RT_USING_PM
    rt_pm_hw_device_stop();
    rt_pm_release(PM_SLEEP_MODE_IDLE);
#endif

    if (ready && rt_thread_self() != RT_NULL && rt_interrupt_get_nest() == 0)
        rt_mutex_release(&s_hw_crc_lock);

    return res;
}

uint32_t epd_hw_crc32(uint32_t crc, const void *data, size_t size)
{
    return ~epd_hw_crc32_raw(~crc, data, size);
}
#else
static uint32_t sw_crc32_raw(uint32_t raw_crc, const void *data, size_t size)
{
    static const uint32_t rtable[16] = {
        0x00000000U, 0x1db71064U, 0x3b6e20c8U, 0x26d930acU,
        0x76dc4190U, 0x6b6b51f4U, 0x4db26158U, 0x5005713cU,
        0xedb88320U, 0xf00f9344U, 0xd6d6a3e8U, 0xcb61b38cU,
        0x9b64c2b0U, 0x86d3d2d4U, 0xa00ae278U, 0xbdbdf21cU,
    };
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = raw_crc;
    for (size_t i = 0; i < size; ++i)
    {
        crc = (crc >> 4) ^ rtable[(crc ^ (p[i] >> 0)) & 0x0FU];
        crc = (crc >> 4) ^ rtable[(crc ^ (p[i] >> 4)) & 0x0FU];
    }
    return crc;
}

uint32_t epd_hw_crc32_raw(uint32_t raw_crc, const void *data, size_t size)
{
    return (!data || size == 0) ? raw_crc : sw_crc32_raw(raw_crc, data, size);
}

uint32_t epd_hw_crc32(uint32_t crc, const void *data, size_t size)
{
    return ~epd_hw_crc32_raw(~crc, data, size);
}
#endif
