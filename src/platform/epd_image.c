#include "epd_image.h"
#include <rtthread.h>
#include <rtm.h>
#include <rthw.h>
#include <limits.h>
#include <string.h>
#include "drv_epic.h"

bool epd_image_jpeg_layout(unsigned width, unsigned height, epd_jpeg_layout_t *layout)
{
#if defined(HAL_JPEGD_MODULE_ENABLED)
    if (!layout || !width || !height || width > INT16_MAX || height > INT16_MAX)
        return false;
    unsigned stride = RT_ALIGN(width, 16);
    if ((uint64_t)stride * RT_ALIGN(height, 16) > INT_MAX) return false;
    JPEGD_DecodeConfigTypeDef config = {0};
    config.output_mode = HAL_JPEGD_OUTPUT_AHB;
    config.width = width;
    config.height = height;
    /* These HAL queries only inspect config and do not touch hardware. */
    int work_size = HAL_JPEGD_GetBufferSize(NULL, &config);
    int y_size, u_size, v_size;
    if (work_size <= 0 || HAL_OK != HAL_JPEGD_GetOutputSize(NULL, &config, &y_size, &u_size, &v_size) ||
        y_size <= 0 || u_size <= 0 || v_size <= 0) return false;
    layout->width = width;
    layout->height = height;
    layout->stride = stride;
    layout->work_size = RT_ALIGN((size_t)work_size, 64);
    layout->y_size = RT_ALIGN((size_t)y_size, 64);
    layout->u_size = RT_ALIGN((size_t)u_size, 64);
    layout->v_size = RT_ALIGN((size_t)v_size, 64);
    uint64_t total = (uint64_t)layout->work_size + layout->y_size + layout->u_size + layout->v_size;
    if (total > UINT32_MAX - 63u) return false;
    layout->buffer_size = (size_t)total;
    return true;
#else
    (void)width; (void)height; (void)layout;
    return false;
#endif
}
RTM_EXPORT(epd_image_jpeg_layout);

#if defined(HAL_JPEGD_MODULE_ENABLED)
static void jpeg_complete(JPEGD_HandleTypeDef *jpegd, void *context)
{
    (void)jpegd;
    rt_sem_release(context);
}

/* The HAL has no abort API. Reset both shared decode blocks while still
 * owning the GPU lock, before the caller can release DMA buffers. */
static void jpeg_stop(JPEGD_HandleTypeDef *jpegd)
{
    HAL_RCC_EnableModule(RCC_MOD_JPEGD);
    HAL_RCC_EnableModule(RCC_MOD_EZIP);
    jpegd->Instance->INT_EN = 0;
    HAL_RCC_ResetModule(RCC_MOD_JPEGD);
    HAL_RCC_ResetModule(RCC_MOD_EZIP);
    HAL_NVIC_ClearPendingIRQ(JPEGD_IRQn);
    HAL_NVIC_ClearPendingIRQ(EZIP_IRQn);
    jpegd->State = HAL_JPEGD_STATE_READY;
    jpegd->ErrorCode = 0;
    HAL_RCC_DisableModule(RCC_MOD_JPEGD);
    HAL_RCC_DisableModule(RCC_MOD_EZIP);
}
#endif

bool epd_image_jpeg_decode(const uint8_t *input, size_t length,
                           const epd_jpeg_layout_t *layout, void *buffer,
                           bool (*cancel)(void *context), void *context)
{
#if defined(HAL_JPEGD_MODULE_ENABLED)
    if (!input || !layout || !buffer || !length || length > UINT32_MAX ||
        ((uintptr_t)input & 31) || ((uintptr_t)buffer & 63)) return false;
    int width, height;
    if (HAL_OK != HAL_JPEGD_GetDim((uint8_t *)input, length, &width, &height) ||
        width != (int)layout->width || height != (int)layout->height) return false;
    if (cancel && cancel(context)) return false;

    struct rt_semaphore done;
    if (rt_sem_init(&done, "imgjpg", 0, RT_IPC_FLAG_FIFO) != RT_EOK) return false;
    /* Wait briefly for an in-flight UI Render-List frame to finish instead of
     * immediately falling back to software decoding. */
    if (drv_gpu_take(500) != RT_EOK)
    {
        rt_sem_detach(&done);
        return false;
    }
    JPEGD_HandleTypeDef *jpegd = drv_get_jpegd_handle();
    if (!jpegd || HAL_JPEGD_CheckReady(jpegd) != HAL_OK ||
        jpegd->Instance != jpegd->HwInstance || (cancel && cancel(context)))
    {
        drv_gpu_release();
        rt_sem_detach(&done);
        return false;
    }

    JPEGD_DecodeConfigTypeDef config = {0};
    config.input = (uint8_t *)input;
    config.input_data_size = length;
    config.output_mode = HAL_JPEGD_OUTPUT_AHB;
    config.width = width;
    config.height = height;
    config.work_buffer = buffer;
    config.output_y = (uint8_t *)buffer + layout->work_size;
    config.output_u = config.output_y + layout->y_size;
    config.output_v = config.output_u + layout->u_size;
#ifdef PSRAM_CACHE_WB
    mpu_dcache_clean((void *)input, length);
    mpu_dcache_invalidate(buffer, layout->buffer_size);
#endif
#ifdef BSP_USING_PM
    rt_pm_request(PM_SLEEP_MODE_IDLE);
    rt_pm_hw_device_start();
#endif
    JPEGD_CpltCallback previous_callback = jpegd->CpltCallback;
    void *previous_user = jpegd->UserData;
    jpegd->CpltCallback = jpeg_complete;
    jpegd->UserData = &done;
    jpegd->ErrorCode = 0;
    rt_tick_t start = rt_tick_get();
    bool ok = false;
    if (HAL_JPEGD_Decode_IT(jpegd, &config) == HAL_OK)
    {
        while (!(cancel && cancel(context)) && jpegd->State != HAL_JPEGD_STATE_ERROR &&
               rt_tick_get() - start < rt_tick_from_millisecond(500))
        {
            if (rt_sem_take(&done, rt_tick_from_millisecond(20)) == RT_EOK)
            {
                ok = jpegd->State == HAL_JPEGD_STATE_READY && jpegd->ErrorCode == 0;
                break;
            }
        }
    }
    uint32_t error = jpegd->ErrorCode;
    rt_base_t level = rt_hw_interrupt_disable();
    if (!ok) jpeg_stop(jpegd);
    jpegd->CpltCallback = previous_callback;
    jpegd->UserData = previous_user;
    rt_hw_interrupt_enable(level);
#ifdef BSP_USING_PM
    rt_pm_hw_device_stop();
    rt_pm_release(PM_SLEEP_MODE_IDLE);
#endif
    drv_gpu_release();
    rt_sem_detach(&done);
#ifdef PSRAM_CACHE_WB
    mpu_dcache_invalidate(config.output_y, layout->y_size);
#endif
    if (error)
        rt_kprintf("[image] JPEGD failed: error=0x%x\n", (unsigned)error);
    return ok;
#else
    (void)input; (void)length; (void)layout; (void)buffer; (void)cancel; (void)context;
    return false;
#endif
}
RTM_EXPORT(epd_image_jpeg_decode);

#if defined(HAL_EPIC_MODULE_ENABLED) && defined(EPIC_SUPPORT_L8) && defined(EPIC_SUPPORT_GREYSCALE)
#ifndef EPD_EPIC_GRAY4_OUT_MODE
/* Even pixel in high nibble [7:4], odd pixel in low nibble [3:0] (verified on 57x silicon). */
#define EPD_EPIC_GRAY4_OUT_MODE EPIC_OUTPUT_GRAY4_SWAP
#endif

static void epic_gray_complete(EPIC_HandleTypeDef *epic)
{
    if (epic && epic->user_data)
        rt_sem_release((rt_sem_t)epic->user_data);
}

static void epic_gray_abort(EPIC_HandleTypeDef *epic)
{
    HAL_RCC_EnableModule(RCC_MOD_EPIC);
    epic->HwInstance->SETTING &= ~EPIC_SETTING_EOF_IRQ_MASK;
    HAL_RCC_ResetModule(RCC_MOD_EPIC);
    HAL_NVIC_ClearPendingIRQ(EPIC_IRQn);
    epic->IntXferCpltCallback = NULL;
    epic->Instance = epic->HwInstance;
    HAL_EPIC_Init(epic);
}
#endif

bool epd_image_epic_gray_transform(const uint8_t *src, unsigned src_stride,
                                   unsigned crop_x, unsigned crop_y,
                                   unsigned crop_w, unsigned crop_h,
                                   uint8_t *dst, unsigned dst_w, unsigned dst_h,
                                   unsigned dst_stride_bytes, size_t dst_capacity,
                                   bool out_gray4, bool fsd_dither,
                                   bool (*cancel)(void *context), void *context)
{
#if defined(HAL_EPIC_MODULE_ENABLED) && defined(EPIC_SUPPORT_L8) && defined(EPIC_SUPPORT_GREYSCALE)
    if (!src || !dst || !crop_w || !crop_h || !dst_w || !dst_h) return false;
    if (crop_x + crop_w > src_stride || src_stride > 8191u) return false;
    if (crop_w > 4096u || crop_h > 4096u || dst_w > 4096u || dst_h > 4096u) return false;
    if (out_gray4)
    {
        if ((dst_w & 1u) != 0 || dst_stride_bytes > 4095u || dst_stride_bytes * 2u < dst_w)
            return false;
    }
    else
    {
        if (dst_stride_bytes < dst_w || dst_stride_bytes > 8191u)
            return false;
    }

    size_t dst_bytes = (size_t)dst_h * dst_stride_bytes;
    size_t dst_aligned = RT_ALIGN(dst_bytes, 32);
    if (((uintptr_t)dst & 31u) != 0 || dst_capacity < dst_aligned)
        return false;

    uint32_t scale_x = EPIC_INPUT_SCALE_NONE;
    uint32_t scale_y = EPIC_INPUT_SCALE_NONE;
    if (crop_w != dst_w)
    {
        if (crop_w < 2u || dst_w < 2u) return false;
        uint64_t sx = ((uint64_t)(crop_w - 1u) * EPIC_INPUT_SCALE_NONE) / (dst_w - 1u);
        if (sx == 0 || sx > 65536u) return false;
        scale_x = (uint32_t)sx;
    }
    if (crop_h != dst_h)
    {
        if (crop_h < 2u || dst_h < 2u) return false;
        uint64_t sy = ((uint64_t)(crop_h - 1u) * EPIC_INPUT_SCALE_NONE) / (dst_h - 1u);
        if (sy == 0 || sy > 65536u) return false;
        scale_y = (uint32_t)sy;
    }

    if (cancel && cancel(context)) return false;

    struct rt_semaphore done;
    if (rt_sem_init(&done, "imgepic", 0, RT_IPC_FLAG_FIFO) != RT_EOK) return false;
    if (drv_gpu_take(500) != RT_EOK)
    {
        rt_sem_detach(&done);
        return false;
    }

    EPIC_HandleTypeDef *epic = drv_get_epic_handle();
    if (!epic || epic->State != HAL_EPIC_STATE_READY ||
        epic->Instance != epic->HwInstance || epic->IntXferCpltCallback != NULL ||
        (cancel && cancel(context)))
    {
        drv_gpu_release();
        rt_sem_detach(&done);
        return false;
    }

    EPIC_LayerConfigTypeDef input_layer;
    EPIC_LayerConfigTypeDef output_layer;
    HAL_EPIC_LayerConfigInit(&input_layer);
    HAL_EPIC_LayerConfigInit(&output_layer);

    input_layer.data = (uint8_t *)(src + (size_t)crop_y * src_stride + crop_x);
    input_layer.color_mode = EPIC_INPUT_L8;
    input_layer.lookup_table = (uint8_t *)HAL_EPIC_GetLinearGrayCLUT();
    input_layer.lookup_table_size = EPIC_MAX_LOOKUP_TABLE_CNT;
    input_layer.width = (uint16_t)crop_w;
    input_layer.height = (uint16_t)crop_h;
    input_layer.total_width = (uint16_t)src_stride;
    input_layer.x_offset = 0;
    input_layer.y_offset = 0;
    input_layer.alpha = EPIC_LAYER_OPAQUE;
    input_layer.dither_level = (out_gray4 && fsd_dither) ? EPIC_DITHER_LEVEL_MAX : EPIC_DITHER_LEVEL_DISABLE;
    input_layer.transform_cfg.pivot_x = 0;
    input_layer.transform_cfg.pivot_y = 0;
    input_layer.transform_cfg.scale_x = scale_x;
    input_layer.transform_cfg.scale_y = scale_y;

    output_layer.data = dst;
    output_layer.color_mode = out_gray4 ? EPD_EPIC_GRAY4_OUT_MODE : EPIC_OUTPUT_GRAY8;
    output_layer.width = (uint16_t)dst_w;
    output_layer.height = (uint16_t)dst_h;
    output_layer.total_width = out_gray4 ? (uint16_t)(dst_stride_bytes * 2u) : (uint16_t)dst_stride_bytes;
    output_layer.x_offset = 0;
    output_layer.y_offset = 0;
    output_layer.color_en = true;
    output_layer.color_r = 0xFF;
    output_layer.color_g = 0xFF;
    output_layer.color_b = 0xFF;

#ifdef PSRAM_CACHE_WB
    mpu_dcache_clean((void *)(src + (size_t)crop_y * src_stride), (size_t)crop_h * src_stride);
    mpu_dcache_invalidate(dst, dst_aligned);
#endif
#ifdef BSP_USING_PM
    rt_pm_request(PM_SLEEP_MODE_IDLE);
    rt_pm_hw_device_start();
#endif

    EPIC_CpltCallback prev_cb = epic->XferCpltCallback;
    void *prev_user = epic->user_data;

    rt_tick_t start = rt_tick_get();
    /* SF32LB57x EPIC VL vertical scaler (and FSD) uses an internal 512-pixel
     * line buffer that wraps output columns >= 512 modulo 512. Stripe wide
     * outputs into <= 448 px columns (even, 32B-aligned for both GRAY4/GRAY8,
     * well below 512 even after HAL_EPIC_BlendStartEx_IT's ext_x=1 clip pad). */
    const unsigned strip_max = 448u;
    bool ok = true;
    for (unsigned strip_x = 0; strip_x < dst_w; strip_x += strip_max)
    {
        unsigned strip_w = dst_w - strip_x;
        if (strip_w > strip_max) strip_w = strip_max;

        output_layer.data = dst + (out_gray4 ? (strip_x >> 1) : strip_x);
        output_layer.width = (uint16_t)strip_w;
        output_layer.x_offset = (int16_t)strip_x;

        bool strip_ok = false;
        /* EPIC_CommonCbk clears XferCpltCallback after every transfer; re-arm per strip. */
        epic->XferCpltCallback = epic_gray_complete;
        epic->user_data = &done;
        epic->ErrorCode = 0;
        if (HAL_EPIC_BlendStartEx_IT(epic, &input_layer, 1, &output_layer) == HAL_OK)
        {
            while (!(cancel && cancel(context)) && epic->State != HAL_EPIC_STATE_ERROR &&
                   rt_tick_get() - start < rt_tick_from_millisecond(500))
            {
                if (rt_sem_take(&done, rt_tick_from_millisecond(20)) == RT_EOK)
                {
                    strip_ok = (epic->State == HAL_EPIC_STATE_READY && epic->ErrorCode == 0);
                    break;
                }
            }
        }
        if (!strip_ok)
        {
            ok = false;
            break;
        }
    }

    rt_base_t level = rt_hw_interrupt_disable();
    if (!ok) epic_gray_abort(epic);
    epic->XferCpltCallback = prev_cb;
    epic->user_data = prev_user;
    rt_hw_interrupt_enable(level);

#ifdef BSP_USING_PM
    rt_pm_hw_device_stop();
    rt_pm_release(PM_SLEEP_MODE_IDLE);
#endif
    drv_gpu_release();
    rt_sem_detach(&done);

#ifdef PSRAM_CACHE_WB
    if (ok) mpu_dcache_invalidate(dst, dst_aligned);
#endif
    return ok;
#else
    (void)src; (void)src_stride; (void)crop_x; (void)crop_y; (void)crop_w; (void)crop_h;
    (void)dst; (void)dst_w; (void)dst_h; (void)dst_stride_bytes; (void)dst_capacity;
    (void)out_gray4; (void)fsd_dither; (void)cancel; (void)context;
    return false;
#endif
}
RTM_EXPORT(epd_image_epic_gray_transform);

#if defined(HAL_EZIP_MODULE_ENABLED)
static void ezip_lz4_complete(EZIP_HandleTypeDef *ezip)
{
    if (ezip && ezip->user_data)
        rt_sem_release((rt_sem_t)ezip->user_data);
}

static void ezip_lz4_abort(EZIP_HandleTypeDef *ezip)
{
    HAL_RCC_EnableModule(RCC_MOD_EZIP);
    ezip->Instance->INT_EN = 0;
    HAL_RCC_ResetModule(RCC_MOD_EZIP);
    HAL_NVIC_ClearPendingIRQ(EZIP_IRQn);
    ezip->State = HAL_EZIP_STATE_READY;
    ezip->ErrorCode = 0;
    HAL_RCC_DisableModule(RCC_MOD_EZIP);
}
#endif

bool epd_image_ezip_lz4_decompress(const uint8_t *input, size_t input_size,
                                   uint8_t *output, size_t output_size,
                                   size_t output_capacity)
{
#if defined(HAL_EZIP_MODULE_ENABLED)
    if (!input || !output || input_size <= 8 || input_size > UINT32_MAX || output_size == 0)
        return false;
    if (((uintptr_t)input & 3u) != 0 || ((uintptr_t)output & 31u) != 0)
        return false;
    size_t out_aligned = RT_ALIGN(output_size, 32);
    if (output_capacity < out_aligned)
        return false;
    uint32_t lz4_len = 0;
    memcpy(&lz4_len, input, sizeof(lz4_len));
    if ((size_t)lz4_len + 4u != input_size)
        return false;

    struct rt_semaphore done;
    if (rt_sem_init(&done, "imgezip", 0, RT_IPC_FLAG_FIFO) != RT_EOK)
        return false;
    if (drv_gpu_take(500) != RT_EOK)
    {
        rt_sem_detach(&done);
        return false;
    }

    EZIP_HandleTypeDef *ezip = drv_get_ezip_handle();
    if (!ezip || HAL_EZIP_CheckReady(ezip) != HAL_OK || ezip->Instance != ezip->HwInstance)
    {
        drv_gpu_release();
        rt_sem_detach(&done);
        return false;
    }

    EZIP_DecodeConfigTypeDef config = {0};
    config.input = (uint8_t *)input;
    config.output = output;
    config.work_mode = HAL_EZIP_MODE_LZ4;
    config.output_mode = HAL_EZIP_OUTPUT_AHB;
    config.input_data_size = (uint32_t)input_size;
#ifdef HAL_EZIP_MULTI_BLOCK_DECODING_SUPPORTED
    config.is_last_block = true;
#endif

#ifdef PSRAM_CACHE_WB
    mpu_dcache_clean((void *)input, input_size);
    mpu_dcache_invalidate(output, out_aligned);
#endif
#ifdef BSP_USING_PM
    rt_pm_request(PM_SLEEP_MODE_IDLE);
    rt_pm_hw_device_start();
#endif

    void (*prev_cb)(EZIP_HandleTypeDef *) = ezip->CpltCallback;
    void *prev_user = ezip->user_data;
    ezip->CpltCallback = ezip_lz4_complete;
    ezip->user_data = &done;
    ezip->ErrorCode = 0;

    rt_tick_t start = rt_tick_get();
    bool ok = false;
    if (HAL_EZIP_Decode_IT(ezip, &config) == HAL_OK)
    {
        while (ezip->State != HAL_EZIP_STATE_ERROR &&
               rt_tick_get() - start < rt_tick_from_millisecond(500))
        {
            if (rt_sem_take(&done, rt_tick_from_millisecond(20)) == RT_EOK)
            {
                ok = (ezip->State == HAL_EZIP_STATE_READY && ezip->ErrorCode == 0);
                break;
            }
        }
    }

    rt_base_t level = rt_hw_interrupt_disable();
    if (!ok) ezip_lz4_abort(ezip);
    ezip->CpltCallback = prev_cb;
    ezip->user_data = prev_user;
    rt_hw_interrupt_enable(level);

#ifdef BSP_USING_PM
    rt_pm_hw_device_stop();
    rt_pm_release(PM_SLEEP_MODE_IDLE);
#endif
    drv_gpu_release();
    rt_sem_detach(&done);

#ifdef PSRAM_CACHE_WB
    if (ok) mpu_dcache_invalidate(output, out_aligned);
#endif
    return ok;
#else
    (void)input; (void)input_size; (void)output; (void)output_size; (void)output_capacity;
    return false;
#endif
}
RTM_EXPORT(epd_image_ezip_lz4_decompress);
