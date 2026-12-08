#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <intrin.h>
static unsigned host_ctz(uint32_t value) { unsigned long bit; _BitScanForward(&bit,value); return bit; }
#define __builtin_ctz host_ctz
#include "rtthread.h"
#include "rthw.h"
#include "mem_section.h"
#include "epd_gray_pixels.h"
#include "epd_waveform.h"
#include "reference_waveform.h"
#include "epd_waveform_bin_reader.h"
#include "epd_display_chunks.h"
#define CHECK(x) do{if(!(x)){fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x);exit(2);}}while(0)
#include "wave_reader.h"
typedef int LCDC_InitTypeDef;
typedef int HAL_LCDC_PixelFormat;
typedef struct LCDC {int Init;volatile uint32_t ErrorCode;struct {int data_format;} Layer[1];void(*XferCpltCallback)(struct LCDC*);void(*XferErrorCallback)(struct LCDC*);} LCDC_HandleTypeDef;
typedef struct {int Pin,Mode,Pull;} GPIO_InitTypeDef;
typedef void *rt_thread_t;
typedef void *rt_device_t;
struct rt_semaphore {unsigned count;};
struct rt_device_graphic_ops {void(*set_window)(int,int,int,int);void(*draw_rect_async)(const char*,int,int,int,int);};
#define L2_NON_RET_BSS_SECT_BEGIN(x)
#define L2_NON_RET_BSS_SECT_END
#define L2_NON_RET_BSS_SECT(x,y) y
#define ALIGN(n) __declspec(align(n))
#define DBG_ERROR 1
#define LOG_E(...) ((void)0)
#define RT_NULL NULL
#define RT_EOK 0
#define RT_WAITING_FOREVER -1
#define RT_IPC_FLAG_FIFO 0
#define RT_TIMER_CTRL_SET_TIME 0
#define RT_TIMER_FLAG_ONE_SHOT 0
#define RT_TIMER_FLAG_SOFT_TIMER 2
#define RT_THREAD_PRIORITY_HIGH 5
#define HAL_LCDC_LOOKUP_TABLE_SIZE 1024
#define HAL_LCDC_LAYER_DEFAULT 0
#define HAL_OK 0
#define HAL_LCDC_ERROR_NONE 0x00000000U
#define HAL_LCDC_ERROR_OVERFLOW 0x00000002U
#define LCDC_PIXEL_FORMAT_RGB565 1
#define LCDC_PIXEL_FORMAT_A4 2
#define LCDC_PIXEL_FORMAT_L8 3
#define PAD_PA26 26
#define GPIO_A26 26
#define PIN_NOPULL 0
#define GPIO_MODE_INPUT 0
#define GPIO_NOPULL 0
#define LCDC1_TCON_SDOE 1
#define hwp_gpio1 0
#define EPD_APP_PSRAM 1
#define EPD_VCOM_MV 1
#define EPD_RENDER_SETTLE 1
#define EPD_RENDER_COPY 2
#define RT_USING_FINSH 1
#define MSH_CMD_EXPORT(...)
#define RT_TICK_PER_SECOND 1000
typedef uint32_t rt_tick_t;
static rt_tick_t host_tick;
static rt_tick_t rt_tick_get(void){return host_tick;}
static rt_tick_t rt_tick_from_millisecond(uint32_t ms) { return ms; }
static void (*delay_hook)(void);
static void rt_thread_mdelay(int ms)
{
    host_tick += (rt_tick_t)ms;
    if (delay_hook) delay_hook();
}
typedef struct {
    void (*callback)(void *);
    void *parameter;
    rt_tick_t period, deadline;
    bool armed;
} host_timer_t;
typedef host_timer_t *rt_timer_t;
static rt_timer_t rt_timer_create(const char *name, void (*callback)(void *),
                                  void *parameter, rt_tick_t period, unsigned flags)
{
    static host_timer_t timer;
    (void)name;
    CHECK(flags == (RT_TIMER_FLAG_ONE_SHOT | RT_TIMER_FLAG_SOFT_TIMER));
    timer = (host_timer_t){.callback = callback, .parameter = parameter, .period = period};
    return &timer;
}
static void rt_timer_control(rt_timer_t timer, int command, const rt_tick_t *period)
{
    CHECK(command == RT_TIMER_CTRL_SET_TIME);
    timer->period = *period;
}
static void rt_timer_start(rt_timer_t timer)
{
    timer->deadline = host_tick + timer->period;
    timer->armed = true;
}
static void rt_timer_stop(rt_timer_t timer) { timer->armed = false; }
static unsigned clean_bytes;
static const int epd_e0470a03_gyd7n6_config=1;
static unsigned sends,completions,fail_send_at,fail_complete_at,callbacks,power_ons,power_offs;
static unsigned overflow_complete_at;
static unsigned power_good_waits, vcom_resumes, standby_offs, standby_drops;
static bool fail_power, mock_tps_standby;
static rt_tick_t rail_start;
static int modes_seen[1024];
static void BSP_LCD_PowerUp(void){++power_ons;}
static void BSP_LCD_GMODE_Set(int x){(void)x;}
static void BSP_GPIO_Set(int x,int y,int z){(void)x;(void)y;(void)z;}
void BSP_EPD_BusIdle(void){}
static void HAL_PIN_Set(int a,int b,int c,int d){(void)a;(void)b;(void)c;(void)d;}
static void HAL_Delay_us(int n){(void)n;}
static void HAL_GPIO_Init(int x,GPIO_InitTypeDef*y){(void)x;(void)y;}
static int HAL_LCDC_Resume(LCDC_HandleTypeDef*l){(void)l;return HAL_OK;}
static void HAL_LCDC_Init(LCDC_HandleTypeDef*l){(void)l;}
static void HAL_LCDC_SetROIArea(LCDC_HandleTypeDef*l,int a,int b,int c,int d){(void)l;(void)a;(void)b;(void)c;(void)d;}
static void HAL_LCDC_LayerSetFormat(LCDC_HandleTypeDef*l,int n,int f){l->Layer[n].data_format=f;}
static void HAL_LCDC_LayerSetData(LCDC_HandleTypeDef*l,int n,void*p,int a,int b,int c,int d){(void)l;(void)n;(void)p;(void)a;(void)b;(void)c;(void)d;}
typedef uint32_t LCDC_AColorDef;
static void HAL_LCDC_LayerSetLTab(LCDC_HandleTypeDef*l,int n,LCDC_AColorDef*p){(void)l;(void)n;(void)p;}
static uint8_t lels_seen[1024];
static uint8_t current_lel = 20u;
static int HAL_LCDC_SendLayerData_IT(LCDC_HandleTypeDef*l){CHECK(sends<1024);lels_seen[sends]=current_lel;modes_seen[sends++]=ref57_wave_get_selected_mode();if(sends==fail_send_at){if(l->XferErrorCallback)l->XferErrorCallback(l);return -1;}return HAL_OK;}
static void epd_e0470a03_timing_stop(void){}
static void epd_e0470a03_timing_release(void){}
static bool epd_e0470a03_timing_prepare(LCDC_HandleTypeDef*l){(void)l;return true;}
static bool epd_e0470a03_timing_arm(void){return true;}
static bool epd_e0470a03_timing_complete(void){return ++completions!=fail_complete_at;}
static void epd_e0470a03_timing_set_lel(LCDC_HandleTypeDef*l, uint8_t lel){(void)l;current_lel=lel;}
static uint16_t mock_vcom_mv = 2100;
static int tps_init(int v){mock_vcom_mv=(uint16_t)v;return RT_EOK;}
static int tps_set_vcom(uint16_t v){if(v<1200||v>2800)return -RT_ERROR;mock_vcom_mv=v;return RT_EOK;}
static uint16_t tps_get_vcom(void){return mock_vcom_mv;}
static rt_tick_t tps_disable_vcom(void){return host_tick;}
static void tps_finish_powerdown(rt_tick_t vcom_at){
    rt_tick_t elapsed=host_tick-vcom_at;
    if(elapsed<5)host_tick+=5-elapsed;
    host_tick+=155;
    mock_tps_standby=false;
    ++power_offs;
}
static void tps_finish_standby(rt_tick_t vcom_at){
    rt_tick_t elapsed=host_tick-vcom_at;
    if(elapsed<5)host_tick+=5-elapsed;
    host_tick+=155;
    mock_tps_standby=true;
    ++standby_offs;
    ++power_offs;
}
static void tps_drop_standby(void){
    if(mock_tps_standby){mock_tps_standby=false;++standby_drops;}
}
static bool tps_in_standby(void){return mock_tps_standby;}
static void tps_enter_sleep(void){tps_finish_powerdown(tps_disable_vcom());}
static int tps_start_powerup(void){rail_start=host_tick;if(!mock_tps_standby)host_tick+=3;return RT_EOK;}
static int tps_wait_powerup(void){++power_good_waits;rt_tick_t elapsed=host_tick-rail_start;if(elapsed<17)host_tick+=17-elapsed;return fail_power?-1:RT_EOK;}
static bool tps_rails_good(void){return !fail_power;}
static void tps_enable_vcom(void){++vcom_resumes;host_tick+=2;}
static int rt_sem_init(struct rt_semaphore*s,const char*n,int v,int f){(void)n;(void)f;s->count=v;return 0;}
static int rt_sem_release(struct rt_semaphore*s){++s->count;return 0;}
static int rt_sem_take(struct rt_semaphore*s,int t){(void)t;CHECK(s->count);--s->count;return 0;}
static rt_thread_t rt_thread_create(const char*n,void(*f)(void*),void*p,int stack,int prio,int tick){(void)n;(void)f;(void)p;(void)stack;(void)prio;(void)tick;return (void*)1;}
static int rt_thread_startup(rt_thread_t t){(void)t;return 0;}
static void *epd_app_alloc(size_t n,int place){(void)place;return malloc(n);}
static void epd_app_free(void *p){free(p);}
static rt_device_t rt_device_find(const char*n){(void)n;return (void*)1;}
static void rt_device_set_tx_complete(rt_device_t d,rt_err_t(*f)(rt_device_t,void*)){(void)d;(void)f;}
static struct rt_device_graphic_ops *rt_graphix_ops(rt_device_t d){(void)d;return NULL;}
static uint32_t epd_render_profile_begin(int p){(void)p;return 0;}
static void epd_render_profile_end(int p,uint32_t t){(void)p;(void)t;}
static void mpu_dcache_clean(void*p,unsigned n){(void)p;clean_bytes+=n;host_tick+=3;}
#include "driver.inc"
static LCDC_HandleTypeDef lcd;
static void complete_callback(LCDC_HandleTypeDef*l){(void)l;++callbacks;}
static void reset(void){
 fail_power=false;fail_send_at=fail_complete_at=overflow_complete_at=0;sends=completions=callbacks=power_ons=0;
 delay_hook=NULL;power_good_waits=vcom_resumes=standby_offs=standby_drops=0;mock_tps_standby=false;
 memset(&lcd,0,sizeof(lcd));lcd.Layer[0].data_format=LCDC_PIXEL_FORMAT_A4;lcd.XferCpltCallback=complete_callback;
 LCD_Init(&lcd);epd_display_set_rail_keepalive_ms(0);power_offs=0;standby_offs=0;standby_drops=0;memset(mixed,0x77,sizeof(mixed));shadow_known=true;
 epd_wave_submit_frame(EPD_DRAW_MODE_FULL);CHECK(epd_wave_table_get_frames(28,EPD_DRAW_MODE_AUTO)==58);epd_wave_finish_frame(NULL,0,true);
}
static unsigned at(unsigned y){return (PANEL_HEIGHT-1)*PANEL_WIDTH+y;}
static void request(unsigned y,unsigned gray,EpdDrawMode mode){uint8_t pixel=gray;epd_wave_submit_frame(mode);LCD_WriteMultiplePixels(&lcd,&pixel,0,y,0,y);}
/* The real HAL records overflow, then calls the ordinary EOF callback. */
static void eof(void){host_tick+=7;if(completions+1==overflow_complete_at)lcd.ErrorCode|=HAL_LCDC_ERROR_OVERFLOW;CHECK(lcd.XferCpltCallback);lcd.XferCpltCallback(&lcd);}
static void pump_finish(void)
{
    CHECK(finished.count);
    --finished.count;
    host_tick += 5;
    finish_pending();
}
static void drain(void)
{
    unsigned guard = 0;
    while (drawing || finished.count) {
        CHECK(++guard < 500);
        if (finished.count) pump_finish();
        else eof();
    }
}
static void expire_rail_timer(void)
{
    CHECK(rail_idle_timer->armed);
    host_tick = rail_idle_timer->deadline;
    rail_idle_timer->armed = false;
    rail_idle_timer->callback(rail_idle_timer->parameter);
}
static void complete_peer_powerdown(void)
{
    CHECK(powering_off && powered);
    finish_power_off(last_vcom_off_at, standby_hot_enabled);
    powering_off = false;
    delay_hook = NULL;
}
static unsigned ingest_barrier_spins;
static uint32_t ingest_barrier_idx;
static void complete_inflight_ingest(void)
{
    ++ingest_barrier_spins;
    /* Must NOT free pipe_tiles or retire mixed[] while an ingest is in flight! */
    CHECK(pipe_closing && pipe_tiles != NULL && mixed[ingest_barrier_idx] != 0x00u);
    /* New ingest/commit callers must be rejected immediately once pipe_closing is set. */
    uint8_t px = 0x00u;
    uint8_t before = mixed[0];
    epd_display_pipe_l8_landscape(&px, 1, 0, 0, 0, 0);
    epd_display_pipe_l8_portrait(&px, 1, 0, 0, 0, 0);
    epd_display_pipe_commit();
    CHECK(mixed[0] == before);
    if (ingest_barrier_spins >= 2u)
    {
        pipe_ingest_busy = 0u;
        delay_hook = NULL;
    }
}

static void driver_p0_checks(void)
{
    /* 1. Default partial mode is GL16_FAST (Mode 4, 29f with anti-stiction 4B+22W
     * pre-shake by default: 27 scanned, 2 skipped; preshake=0 skips 9 leading HOLDs:
     * 19 scanned, 10 skipped), while explicit Mode 5 keeps full 44f GL16 + gray_repaint. */
    reset();
    memset(mixed, 0xff, sizeof(mixed));
    mixed[at(0)] = 0x00; /* black pixel to erase -> 0x0F */
    request(0, 15, EPD_DRAW_MODE_AUTO);
    drain();
    CHECK(frame_succeeded && ref57_wave_get_selected_mode() == EPD_WAVE_GL16_FAST);
    CHECK(panel_stats.frame_count == 27 && panel_stats.skipped_frames == 2);

    ref57_wave_set_fast_profile(10, 14, 2, 4, 7, 0, false);
    mixed[at(0)] = 0x00;
    request(0, 15, EPD_DRAW_MODE_AUTO);
    drain();
    CHECK(frame_succeeded && ref57_wave_get_selected_mode() == EPD_WAVE_GL16_FAST);
    CHECK(panel_stats.frame_count == 19 && panel_stats.skipped_frames == 10);
    ref57_wave_set_fast_profile(12, 14, 2, 4, 7, 3, true);

    epd_wave_set_mode(WAVE_MODE_PARTIAL);
    memset(mixed, 0x77, sizeof(mixed));
    request(0, 0, EPD_DRAW_MODE_AUTO);
    CHECK(mixed[at(0)] == 0x60 && !frame_succeeded);
    drain();
    CHECK(frame_succeeded && ref57_wave_get_selected_mode() == WAVE_MODE_PARTIAL);
    CHECK(panel_stats.frame_count + panel_stats.skipped_frames == 44);
    epd_wave_set_mode(-1);

    /* 1c. Split-speed 55 Hz / 85.38 Hz full refresh verification:
     * Verify INIT runs active phases at 55 Hz (LEL=245), GC16 keeps all 14 intermediate
     * gray levels (dst=1..14, e.g. #222222) bit-identical to 85.38 Hz vendor calibration
     * with 0 extra DC, while pure white (dst=15) & jet black (dst=0) get exact zero-DC
     * 55 Hz leading/trailing rail saturation phases across all temperature zones. */
    {
        uint32_t lut_buf[256], raw_buf[256];
        const int gc_temps[] = {10, 16, 19, 25, 28, 35, 40};
        for (unsigned ti = 0; ti < sizeof(gc_temps) / sizeof(gc_temps[0]); ++ti) {
            int tc = gc_temps[ti];
            epd_wave_set_temperature(tc);
            CHECK(ref57_wave_prepare_mode(3) == 0);
            uint32_t init_nf = ref57_wave_get_frames();
            for (uint32_t f = 0; f < init_nf; ++f)
                CHECK(ref57_wave_frame_lel(f) == (f + 2u < init_nf ? EPD_WAVE_LEL_FULL_DEFAULT : EPD_WAVE_LEL_FAST));

            CHECK(ref57_wave_prepare_mode(0) == 0);
            uint32_t gc_nf = ref57_wave_get_frames();
            uint32_t base_nf = waveform_bin_reader_get_frames(tc, (WAVE_TABLE_MODE_T)0);
            CHECK(gc_nf > base_nf && ((gc_nf - base_nf) % 2u) == 0u);
            uint32_t rail = (gc_nf - base_nf) / 2u;
            uint32_t body_end = base_nf - 2u;
            if (tc == 28) CHECK(rail == 7u && gc_nf == 58u);
            int dc_ms_x10[256] = {0};
            for (uint32_t f = 0; f < gc_nf; ++f) {
                uint8_t lel = ref57_wave_frame_lel(f);
                bool expect_slow = (f < rail) || (f >= rail + body_end && f < rail + body_end + rail);
                CHECK(lel == (expect_slow ? EPD_WAVE_LEL_FULL_DEFAULT : EPD_WAVE_LEL_FAST));
                ref57_wave_fill_lut(lut_buf, f);
                int w_clks = (int)(388u + lel);
                for (unsigned i = 0; i < 256u; ++i) {
                    unsigned c = lut_buf[i] & 3u;
                    unsigned dst = i & 15u;
                    if (expect_slow && dst >= 1u && dst <= 14u) CHECK(c == 0u);
                    if (f >= gc_nf - 2u) CHECK(c == 0u);
                    if (c == 1u) dc_ms_x10[i] -= w_clks;
                    else if (c == 2u) dc_ms_x10[i] += w_clks;
                }
                if (f >= rail && f < rail + body_end) {
                    waveform_bin_reader_fill_lut(raw_buf, f - rail);
                    for (unsigned i = 0; i < 256u; ++i) {
                        unsigned dst = i & 15u;
                        if (dst >= 1u && dst <= 14u)
                            CHECK((lut_buf[i] & 3u) == ((raw_buf[i] >> 3) & 3u));
                    }
                }
            }
            CHECK(dc_ms_x10[0xff] == 0 && dc_ms_x10[0x00] == 0);
            CHECK(dc_ms_x10[0x0f] + dc_ms_x10[0xf0] == 0);
        }
        epd_wave_set_temperature(28);
    }

    /* 1b. Multi-temperature dynamic calibration for GL16 (Mode 5) & GL16_FAST (Mode 4):
     * verify balanced bipolar stiction-breaking erase, exact zero-DC closure across all
     * gray cycles, 2-frame trailing discharge, gray_repaint >= 6 C, and runtime VCOM CLI. */
    {
        uint32_t lut_buf[256], raw_buf[256];
        const int gl16_temps[] = {7, 10, 16, 19, 22, 25, 28, 31, 35, 40};
        for (unsigned ti = 0; ti < sizeof(gl16_temps) / sizeof(gl16_temps[0]); ++ti) {
            int tc = gl16_temps[ti];
            epd_wave_set_temperature(tc);
            CHECK(ref57_wave_prepare_mode(WAVE_MODE_PARTIAL) == 0);
            uint32_t nf = ref57_wave_get_frames();
            CHECK(nf >= 33u);
            CHECK(epd_wave_gray_repaint_indices() != NULL);
            int e_b[15] = {0}, e_w[15] = {0}, d_dc[15] = {0}, raw_e_dc[15] = {0};
            for (uint32_t f = 0; f < nf; ++f) {
                ref57_wave_fill_lut(lut_buf, f);
                for (unsigned g = 0; g < 15u; ++g) {
                    uint32_t ce = lut_buf[(g << 4) | 15u] & 3u;
                    uint32_t cd = lut_buf[0xf0u | g] & 3u;
                    if (f >= nf - 2u) CHECK(ce == 0u);
                    if (ce == 1u) ++e_b[g]; else if (ce == 2u) ++e_w[g];
                    if (cd == 1u) ++d_dc[g]; else if (cd == 2u) --d_dc[g];
                }
            }
            CHECK(waveform_bin_reader_get_frames(tc, WAVE_MODE_PARTIAL) == nf);
            for (uint32_t f = 0; f < nf; ++f) {
                waveform_bin_reader_fill_lut(raw_buf, f);
                for (unsigned g = 0; g < 15u; ++g) {
                    uint32_t ce = (raw_buf[(g << 4) | 15u] >> 3) & 3u;
                    if (ce == 1u) ++raw_e_dc[g]; else if (ce == 2u) --raw_e_dc[g];
                }
            }
            /* Every zone gets strong bipolar 0->F pre-shake (>= 8B) and exact vendor DC! */
            CHECK(e_b[0] >= 8 && e_w[0] > e_b[0]);
            if (tc >= 24 && tc < 38) {
                CHECK(e_b[0] == 12 && e_w[0] == 30); /* Full 42-frame window utilized */
                CHECK(e_b[12] == 12 && e_w[12] == 22); /* Bloom #CCCCCC card stronger erase */
                CHECK(e_b[14] == 14 && e_w[14] == 21); /* Bloom #EEEEEE gentle +3W boost */
            }
            for (unsigned g = 0; g < 15u; ++g)
                CHECK((e_b[g] - e_w[g]) == raw_e_dc[g]);
        }

        const int gl29_temps[] = {10, 13, 16, 19, 22, 25, 28, 31, 35, 40};
        for (unsigned ti = 0; ti < sizeof(gl29_temps) / sizeof(gl29_temps[0]); ++ti) {
            int tc = gl29_temps[ti];
            epd_wave_set_temperature(tc);
            CHECK(ref57_wave_prepare_mode(EPD_WAVE_GL16_FAST) == 0);
            uint32_t nf = ref57_wave_get_frames();
            CHECK(nf >= 29u && nf <= 56u);
            int e_b[15] = {0}, e_w[15] = {0}, d_dc[15] = {0};
            for (uint32_t f = 0; f < nf; ++f) {
                ref57_wave_fill_lut(lut_buf, f);
                for (unsigned g = 0; g < 15u; ++g) {
                    uint32_t ce = lut_buf[(g << 4) | 15u] & 3u;
                    uint32_t cd = lut_buf[0xf0u | g] & 3u;
                    if (ce == 1u) ++e_b[g]; else if (ce == 2u) ++e_w[g];
                    if (cd == 1u) ++d_dc[g]; else if (cd == 2u) --d_dc[g];
                }
            }
            CHECK(e_b[0] >= 3);
            for (unsigned g = 0; g < 15u; ++g)
                CHECK((e_b[g] - e_w[g]) + d_dc[g] == 0);
        }
        epd_wave_set_temperature(28);
        /* Verify epd_wave_tune vcom command updates mock PMIC safely when idle. */
        char *vcom_set[] = {"epd_wave_tune", "vcom", "1950"};
        epd_wave_tune(3, vcom_set);
        CHECK(tps_get_vcom() == 1950);
        char *vcom_bad[] = {"epd_wave_tune", "vcom", "999"};
        epd_wave_tune(3, vcom_bad);
        CHECK(tps_get_vcom() == 1950);
    }

    /* 2. Strict zero-DC bipolar DU_FAST (12B / 2B+14W = 17 ph) and A2_ULTRA (4B / 3B+7W = 11 ph):
     * verify Sigma-DC == 0 across 14 C / 28 C / 40 C, trailing HOLD trim, mandatory all-HOLD
     * discharge, <10 C cold fallback, >=36 C warm scaling, zero-DC bipolar landing polish,
     * and cumulative depolarization GC16 auto-promotion. */
    reset();
    memset(mixed, 0xff, sizeof(mixed));
    uint32_t check_lut[256];
    const int test_temps[] = {14, 28, 40};
    for (unsigned ti = 0; ti < 3u; ++ti) {
        epd_wave_set_temperature(test_temps[ti]);
        for (int m = EPD_WAVE_DU_FAST; m <= EPD_WAVE_A2_ULTRA; ++m) {
            CHECK(ref57_wave_prepare_mode(m) == 0);
            uint32_t nf = ref57_wave_get_frames();
            CHECK(nf >= 6u);
            int dc_wb = 0, dc_bw = 0;
            for (uint32_t f = 0; f < nf; ++f) {
                ref57_wave_fill_lut(check_lut, f);
                uint32_t c_wb = check_lut[0xf0] & 3u, c_bw = check_lut[0x0f] & 3u;
                if (f + 1u == nf) {
                    for (unsigned i = 0; i < 256u; ++i) CHECK((check_lut[i] & 3u) == 0u);
                }
                if (c_wb == 1u) ++dc_wb; else if (c_wb == 2u) --dc_wb;
                if (c_bw == 1u) ++dc_bw; else if (c_bw == 2u) --dc_bw;
            }
            CHECK(dc_wb > 0 && dc_bw < 0 && dc_wb + dc_bw == 0); /* Strict Sigma-DC == 0! */
        }
    }
    epd_wave_set_temperature(28);
    request(0, 0, EPD_DRAW_MODE_FAST);
    drain();
    CHECK(frame_succeeded && ref57_wave_get_selected_mode() == EPD_WAVE_DU_FAST);
    /* W->B only takes 12B + 1 HOLD = 13 phases (4 trailing HOLDs trimmed automatically). */
    CHECK(panel_stats.frame_count == 13 && panel_stats.skipped_frames == 4);
    int bw_b = 0, bw_w = 0, wb_b = 0;
    for (uint32_t f = 0; f < 17u; ++f) {
        ref57_wave_fill_lut(check_lut, f);
        uint32_t c_bw = check_lut[0x0f] & 3u, c_wb = check_lut[0xf0] & 3u;
        if (f == 16u) {
            for (unsigned i = 0; i < 256u; ++i) CHECK((check_lut[i] & 3u) == 0u);
        }
        if (c_bw == 1u) ++bw_b; else if (c_bw == 2u) ++bw_w;
        if (c_wb == 1u) ++wb_b;
    }
    CHECK(bw_b == 2 && bw_w == 14 && wb_b == 12 && wb_b + bw_b - bw_w == 0);

    /* B->W via A2_ULTRA runs bipolar 3B + 7W + 1 HOLD = 11 phases (net -4 == -(4B)) and records polish. */
    if (!fast_erased_mask) CHECK(epd_display_prepare_init());
    request(0, 15, EPD_DRAW_MODE_A2);
    drain();
    CHECK(frame_succeeded && ref57_wave_get_selected_mode() == EPD_WAVE_A2_ULTRA);
    CHECK(panel_stats.frame_count == 11 && panel_stats.skipped_frames == 0);
    CHECK(fast_polish_pending && mixed[at(0)] == 0xff);
    ref57_wave_fill_lut(check_lut, 10u);
    for (unsigned i = 0; i < 256u; ++i) CHECK((check_lut[i] & 3u) == 0u);

    /* Subsequent pure settle frame promotes to GL16 (zero full-screen flash) and runs
     * vendor-calibrated strict zero-DC bipolar polish (+18B/-18W + 1 HOLD = 37 phases @ 28C). */
    unsigned before_completed = panel_stats.completed;
    request(0, 15, EPD_DRAW_MODE_AUTO);
    CHECK(mixed[at(0)] == 0x0f && polish_slot == 0x0f && !fast_polish_pending);
    int pol_dc = 0;
    unsigned pol_b = 0, pol_w = 0;
    uint32_t pol_total = ref57_wave_get_frames();
    for (uint32_t f = 0; f < pol_total; ++f) {
        epd_wave_table_fill_lut(check_lut, f);
        apply_polish_lut_override(check_lut, f);
        uint32_t c = check_lut[polish_slot] & 3u;
        if (c == 1u) { ++pol_b; ++pol_dc; } else if (c == 2u) { ++pol_w; --pol_dc; }
    }
    CHECK(pol_b == 18 && pol_w == 18 && pol_dc == 0); /* Strict Sigma-DC == 0 vendor 18B/18W polish! */
    drain();
    CHECK(frame_succeeded && panel_stats.completed == before_completed + 1 &&
          ref57_wave_get_selected_mode() == 5 &&
          panel_stats.frame_count == 37 && mixed[at(0)] == 0xff && polish_slot == 0);

    /* Mixed settle (real pixel change + fast-erased polish) picks a free polish slot (0xEF)
     * without disturbing real transitions, and still enforces strict Sigma-DC == 0 on polish. */
    request(1, 0, EPD_DRAW_MODE_A2); drain();
    request(1, 15, EPD_DRAW_MODE_A2); drain();
    CHECK(fast_polish_pending && mixed[at(1)] == 0xff);
    request(2, 0, EPD_DRAW_MODE_AUTO); /* Real W->B on pixel 2 + polish on pixel 1! */
    CHECK(polish_slot == 0xef && mixed[at(1)] == 0xef && mixed[at(2)] == 0xf0);
    drain();
    CHECK(frame_succeeded && mixed[at(1)] == 0xff && mixed[at(2)] == 0x00 && polish_slot == 0);

    /* Cold (<10 C) auto-fallback from A2_ULTRA to vendor DU (Mode 1). */
    epd_wave_set_temperature(5);
    request(0, 0, EPD_DRAW_MODE_A2);
    drain();
    CHECK(frame_succeeded && ref57_wave_get_selected_mode() == 1);
    CHECK(panel_stats.frame_count + panel_stats.skipped_frames == 58);

    /* Warm (>=36 C) scaling keeps strict zero-DC: 4B vs 2B+6W -> 2+6+1=9 phases. */
    epd_wave_set_temperature(38);
    request(0, 15, EPD_DRAW_MODE_A2);
    drain();
    CHECK(frame_succeeded && ref57_wave_get_selected_mode() == EPD_WAVE_A2_ULTRA);
    CHECK(panel_stats.frame_count == 9 && ref57_wave_polish_half_phases() == 12);
    epd_wave_set_temperature(28);
    CHECK(ref57_wave_polish_half_phases() == 18);
    clear_fast_polish();

    /* Cumulative depolarization guard: reaching threshold promotes next calm settle to GC16. */
    fast_depol_budget = 0;
    fast_depol_threshold = 3;
    request(0, 0, EPD_DRAW_MODE_A2); drain();
    request(0, 15, EPD_DRAW_MODE_A2); drain();
    request(0, 0, EPD_DRAW_MODE_A2); drain();
    CHECK(fast_depol_budget == 3);
    request(0, 15, EPD_DRAW_MODE_AUTO);
    drain();
    CHECK(frame_succeeded && ref57_wave_get_selected_mode() == 0 && fast_depol_budget == 0);
    fast_depol_threshold = EPD_DEPOL_THRESHOLD_DEFAULT;

    /* 3. ACTIVE_VCOM short keepalive + STANDBY_HOT + epd_panel_sleep(). */
    reset();
    epd_display_set_rail_keepalive_ms(1250);
    epd_display_set_vcom_keepalive_ms(150);
    request(0, 0, EPD_DRAW_MODE_A2);
    drain();
    CHECK(frame_succeeded && powered && vcom_active && rail_idle_timer->armed && rail_idle_timer->period == 150);
    request(1, 0, EPD_DRAW_MODE_A2);
    CHECK(vcom_resumes == 0 && power_ons == 1 && power_good_waits == 1);
    drain();
    /* First timer expiry drops VCOM and re-arms remaining rail keepalive (1100 ms). */
    expire_rail_timer();
    CHECK(vcom_timeout_req && powered && vcom_active);
    pump_finish();
    CHECK(powered && !vcom_active && rail_idle_timer->armed && rail_idle_timer->period == 1100);
    /* Second timer expiry enters STANDBY_HOT (rails off, WAKEUP stays high). */
    expire_rail_timer();
    CHECK(idle_poweroff_req && powered);
    pump_finish();
    CHECK(!powered && epd_panel_idle() && standby_offs == 1 && mock_tps_standby);
    /* Deep sleep hook drops STANDBY_HOT to COLD_SLEEP immediately. */
    epd_panel_sleep();
    CHECK(!mock_tps_standby && standby_drops == 1);
    puts("PASS: P0.5 GL16_FAST preshake default, asymmetric DU_FAST/A2_ULTRA, automatic settle polish, ACTIVE_VCOM and STANDBY_HOT");

    /* 4. 85.4 Hz Pipelined Ring-LUT engine (30-42+ Hz animation):
     * verify 240-state bijection, diagonal 16-gray preservation, overlapping
     * multi-epoch drives, mid-flight reversal, wraparound retirement, and polish. */
    reset();
    if (!fast_erased_mask) CHECK(epd_display_prepare_init());
    /* Verify bijection: every non-diagonal index 0..239 produces a unique non-diagonal byte. */
    uint8_t seen[256] = {0};
    for (uint32_t i = 0; i < 240u; ++i) {
        uint8_t code = pipe_encode_idx(i);
        CHECK((code >> 4) != (code & 15u));
        CHECK(!seen[code]);
        seen[code] = 1;
    }
    /* Set up screen: white everywhere, mid-gray 0x55 at (2, 0) untouched, black at (1, 0). */
    memset(mixed, 0xff, sizeof(mixed));
    mixed[0] = 0xff; /* landscape (0,0) white */
    mixed[1] = 0x00; /* landscape (1,0) black */
    mixed[2] = 0x55; /* landscape (2,0) untouched mid-gray */
    epd_display_set_rail_keepalive_ms(1250);
    epd_display_set_vcom_keepalive_ms(150);
    CHECK(epd_display_pipe_begin(4, 7, 0));
    CHECK(epd_display_pipe_active() && pipe_subframe == 0);
    /* Inject pixel (0,0) -> BLACK at birth_sf=1 (landscape). */
    uint8_t black_px = 0x00, white_px = 0xff;
    epd_display_pipe_l8_landscape(&black_px, 1, 0, 0, 0, 0);
    epd_display_pipe_commit();
    CHECK(mixed[0] == pipe_encode_b(1) && (lut[mixed[0]] & 3u) == 0u); /* HOLD during sf=0! */
    /* Advance to sf=1 -> pixel (0,0) starts BLACK drive (age 0 < 4). */
    eof(); CHECK(pipe_subframe == 1 && (lut[mixed[0]] & 3u) == 1u);
    /* Advance to sf=2 -> inject pixel (1,0) -> WHITE at birth_sf=3 while (0,0) is STILL driving BLACK! */
    eof(); CHECK(pipe_subframe == 2 && (lut[mixed[0]] & 3u) == 1u);
    epd_display_pipe_l8_landscape(&white_px, 1, 1, 0, 1, 0);
    epd_display_pipe_commit();
    CHECK(mixed[1] == pipe_encode_w(3) && fast_polish_pending);
    /* sf=3: BOTH pixels active simultaneously! (0,0) is BLACK (age 2), (1,0) is WHITE (age 0), (2,0) is HOLD! */
    eof(); CHECK(pipe_subframe == 3 && (lut[mixed[0]] & 3u) == 1u &&
                 (lut[mixed[1]] & 3u) == 2u && (lut[mixed[2]] & 3u) == 0u);
    /* Mid-flight reversal on (0,0): flip to WHITE at birth_sf=4 (after 3 of 4 BLACK phases). */
    epd_display_pipe_l8_landscape(&white_px, 1, 0, 0, 0, 0);
    epd_display_pipe_commit();
    eof(); CHECK(pipe_subframe == 4 && (lut[mixed[0]] & 3u) == 2u && (lut[mixed[1]] & 3u) == 2u);
    /* Request clean stop and drain tail until pipeline exits. */
    epd_display_pipe_request_stop(true);
    unsigned guard = 0;
    while (epd_display_pipe_active()) {
        CHECK(++guard < 40);
        if (!finishing) eof();
        else pump_finish();
    }
    CHECK(frame_succeeded && !pipe_active && mixed[0] == 0xff && mixed[1] == 0xff && mixed[2] == 0x55);
    CHECK(fast_polish_pending && panel_stats.last_mode == EPD_STATS_PIPE);
    /* Next GL16_FAST settle frame automatically polishes the erased pixels (0,0) & (1,0)
     * with strict zero-DC bipolar +6B/-6W (0xEF slot, leaving (2,0) = 0x55)! */
    request(3, 15, EPD_DRAW_MODE_AUTO);
    CHECK(polish_slot == 0x0f && mixed[0] == 0x0f && mixed[1] == 0x0f && mixed[2] == 0x55 && !fast_polish_pending);
    drain();
    CHECK(frame_succeeded && ref57_wave_get_selected_mode() == 5 && panel_stats.frame_count == 37 &&
          mixed[0] == 0xff && mixed[1] == 0xff && mixed[2] == 0x55);
    /* Verify strict zero-DC default pipeline (4B vs 3B+7W -> Sigma-DC == 0), tear-free
     * mid-flight W->B->W reversal (never back-dated into currently scanning subframe cur_sf),
     * eager retirement across > PIPE_EPOCHS (140 subframes) with zero wraparound re-fire,
     * and auto-idle watchdog (< PIPE_EPOCHS)! */
    memset(mixed, 0xff, sizeof(mixed));
    CHECK(epd_display_pipe_begin(0, 0, 0));
    CHECK(pipe_drive_b == 4 && pipe_drive_w == 7 && pipe_pre_b == 3 &&
          (int)pipe_drive_b + (int)pipe_pre_b - (int)pipe_drive_w == 0);
    epd_display_pipe_l8_landscape(&black_px, 1, 0, 0, 0, 0); /* birth=1 */
    epd_display_pipe_commit();
    eof(); CHECK(pipe_subframe == 1 && (lut[mixed[0]] & 3u) == 1u); /* +1B */
    eof(); CHECK(pipe_subframe == 2 && (lut[mixed[0]] & 3u) == 1u); /* +2B */
    /* Reverse to WHITE at sf=2: MUST NOT be active in cur_sf=2 (zero mid-scan tearing),
     * then launches cleanly at birth_sf=3 with full +3B pre-shake + -7W crisp erase! */
    epd_display_pipe_l8_landscape(&white_px, 1, 0, 0, 0, 0);
    epd_display_pipe_commit();
    CHECK((lut[mixed[0]] & 3u) == 0u); /* Tear-free: HOLD during currently scanning sf=2! */
    unsigned rev_b = 0, rev_w = 0;
    for (unsigned s = 3; s <= 14; ++s) {
        eof();
        uint32_t c = lut[mixed[0]] & 3u;
        if (c == 1u) ++rev_b; else if (c == 2u) ++rev_w;
    }
    CHECK(rev_b == pipe_pre_b && rev_w == pipe_drive_w);
    /* Reverse back to BLACK, then continue committing past PIPE_EPOCHS (140 subframes):
     * pixel (0,0) must retire cleanly to 0xff and NEVER wrap around to re-fire at sf=123! */
    epd_display_pipe_l8_landscape(&black_px, 1, 1, 0, 1, 0);
    epd_display_pipe_commit();
    for (unsigned s = 15; s <= 140; ++s) {
        eof();
        if ((s % 10u) == 0u) {
            uint8_t toggle = ((s / 10u) & 1u) ? 0x00u : 0xffu;
            epd_display_pipe_l8_landscape(&toggle, 1, 2, 0, 2, 0);
            epd_display_pipe_commit();
        }
        if (s >= 20) CHECK(mixed[0] == 0xffu && (lut[mixed[0]] & 3u) == 0u); /* Eagerly retired; never re-fires after wrap! */
    }
    /* Do NOT call pipe_request_stop: verify auto-idle watchdog shuts pipeline down cleanly (< PIPE_EPOCHS)! */
    uint32_t last_commit = pipe_last_commit_sf;
    unsigned idle_guard = 0;
    while (epd_display_pipe_active()) {
        CHECK(++idle_guard < 140);
        if (!finishing) eof();
        else pump_finish();
    }
    CHECK(frame_succeeded && !pipe_active && pipe_subframe <= last_commit + PIPE_IDLE_SUBFRAMES + 4u);
    /* Verify 1-bpp portrait shadow XOR fast-path (unaligned + multi-word + skip + flip). */
    memset(mixed, 0xff, sizeof(mixed));
    CHECK(epd_display_pipe_begin(4, 7, 0));
    uint8_t prow[70];
    memset(prow, 0xff, sizeof(prow));
    prow[0] = 0x00; prow[33] = 0x00; prow[69] = 0x00;
    epd_display_pipe_l8_portrait(prow, 70, 5, 10, 74, 10);
    epd_display_pipe_commit();
    CHECK(mixed[(PANEL_HEIGHT - 1u - 5u) * PANEL_WIDTH + 10u] == pipe_encode_b(1));
    CHECK(mixed[(PANEL_HEIGHT - 1u - 38u) * PANEL_WIDTH + 10u] == pipe_encode_b(1));
    CHECK(mixed[(PANEL_HEIGHT - 1u - 74u) * PANEL_WIDTH + 10u] == pipe_encode_b(1));
    CHECK(mixed[(PANEL_HEIGHT - 1u - 6u) * PANEL_WIDTH + 10u] == 0xff);
    eof();
    /* Flip x=38 back to white while leaving x=5,74 black -> only x=38 updates! */
    prow[33] = 0xff;
    epd_display_pipe_l8_portrait(prow, 70, 5, 10, 74, 10);
    epd_display_pipe_commit();
    CHECK(mixed[(PANEL_HEIGHT - 1u - 5u) * PANEL_WIDTH + 10u] == pipe_encode_b(1));
    CHECK(mixed[(PANEL_HEIGHT - 1u - 38u) * PANEL_WIDTH + 10u] != pipe_encode_b(1));
    CHECK((mixed[(PANEL_HEIGHT - 1u - 38u) * PANEL_WIDTH + 10u] & 0x80u) != 0u);
    /* Verify clean stop & retirement sets final black/white pixels and polish mask. */
    prow[33] = 0x00;
    epd_display_pipe_l8_portrait(prow, 70, 5, 10, 74, 10);
    epd_display_pipe_commit();
    epd_display_pipe_request_stop(false);
    guard = 0;
    while (epd_display_pipe_active()) {
        CHECK(++guard < 40);
        if (!finishing) eof();
        else pump_finish();
    }
    CHECK(frame_succeeded && mixed[(PANEL_HEIGHT - 1u - 5u) * PANEL_WIDTH + 10u] == 0x00 &&
          mixed[(PANEL_HEIGHT - 1u - 38u) * PANEL_WIDTH + 10u] == 0x00 &&
          mixed[(PANEL_HEIGHT - 1u - 74u) * PANEL_WIDTH + 10u] == 0x00);
    /* Verify pipe_request_stop(false) preserves fast_polish_pending for later GL16 settle! */
    clear_fast_polish();
    mixed[0] = 0x00u;
    CHECK(epd_display_pipe_begin(0, 0, 0));
    epd_display_pipe_l8_landscape(&white_px, 1, 0, 0, 0, 0);
    epd_display_pipe_commit();
    epd_display_pipe_request_stop(false);
    guard = 0;
    while (epd_display_pipe_active()) {
        CHECK(++guard < 40);
        if (!finishing) eof();
        else pump_finish();
    }
    CHECK(frame_succeeded && fast_polish_pending);
    if (!prepared_pixels) CHECK(epd_display_prepare_init());
    /* Non-white gray target (#EEEEEE -> gray 14) on a fast-erased pixel must
     * re-seed source to 0 (0x0e full W->B->gray reset), not stay 0xfe! */
    fast_depol_budget = 0u;
    uint8_t surface_low = 0xeeu;
    epd_display_prepare_l8_landscape(&surface_low, 1, 0, 0, 0, 0);
    prepared_mode = EPD_DRAW_MODE_AUTO;
    prepared_busy = prepared_in_flight = true;
    LCD_WriteMultiplePixels(&lcd, (const uint8_t *)&prepared_token, 0, 0, 0, 0);
    CHECK(mixed[0] == 0x0eu && !fast_polish_pending);
    drain();
    CHECK(prepared_complete(prepared_lcd, &prepared_token) == RT_EOK);
    CHECK(frame_succeeded && mixed[0] == 0xeeu);
    /* Mid-flight W->B reversal during pre_b must launch full black drive (not retire to 0x00). */
    memset(mixed, 0xff, sizeof(mixed));
    CHECK(epd_display_pipe_begin(12, 14, 2));
    CHECK(pipe_drive_b == 12 && pipe_drive_w == 14 && pipe_pre_b == 2);
    epd_display_pipe_l8_landscape(&black_px, 1, 0, 0, 0, 0);
    epd_display_pipe_commit();
    eof(); /* sf=1: 1 subframe of +B */
    epd_display_pipe_l8_landscape(&white_px, 1, 0, 0, 0, 0); /* birth=2 */
    epd_display_pipe_commit();
    eof(); /* sf=2: inside pre_b */
    eof(); /* sf=3: elapsed=1 < pre_b=2 */
    epd_display_pipe_l8_landscape(&black_px, 1, 0, 0, 0, 0);
    epd_display_pipe_commit();
    CHECK(mixed[0] != 0x00u && (mixed[0] >> 4) != (mixed[0] & 15u));
    CHECK(!epd_display_can_prepare() && !epd_display_can_direct());
    epd_display_pipe_abort();
    /* Aborting pipe allows overlapping next-screen preparation into prepared_pixels
     * while direct_ready stays false until pipe_active clears. */
    CHECK(epd_display_can_prepare() && !epd_display_can_direct());
    uint8_t prep_px = 0x00u;
    epd_display_prepare_l8_landscape(&prep_px, 1, 2, 0, 2, 0);
    while (epd_display_pipe_active()) {
        if (!finishing) eof();
        else pump_finish();
    }
    CHECK(frame_succeeded && mixed[0] == 0x88u);
    prepared_mode = EPD_DRAW_MODE_FAST;
    prepared_busy = prepared_in_flight = true;
    LCD_WriteMultiplePixels(&lcd, (const uint8_t *)&prepared_token, 0, 0, 0, 0);
    drain();
    CHECK(prepared_complete(prepared_lcd, &prepared_token) == RT_EOK);
    CHECK(frame_succeeded && mixed[2] == 0x00u);
    clear_fast_polish();
    /* Verify P0-2 (can_prepare/panel_idle false while pipe_active) and P0-3 (cross-thread
     * ingest barrier waits for pipe_ingest_busy==0 before retiring mixed[] or freeing pipe_tiles). */
    if (!prepared_pixels) CHECK(epd_display_prepare_init());
    CHECK(epd_display_can_prepare());
    memset(mixed, 0xff, sizeof(mixed));
    CHECK(epd_display_pipe_begin(0, 0, 0));
    CHECK(!epd_display_can_prepare() && !epd_display_can_direct() && !epd_panel_idle());
    CHECK(pipe_tiles != NULL && !pipe_closing && pipe_ingest_busy == 0u);
    epd_display_pipe_l8_landscape(&black_px, 1, 1, 0, 1, 0);
    epd_display_pipe_commit();
    ingest_barrier_idx = 1u;
    CHECK(mixed[ingest_barrier_idx] != 0x00u);
    epd_display_pipe_request_stop(false);
    while (!finishing) eof();
    ingest_barrier_spins = 0u;
    pipe_ingest_busy = 1u;
    delay_hook = complete_inflight_ingest;
    pump_finish();
    CHECK(!delay_hook && ingest_barrier_spins == 2u && !pipe_active && !pipe_closing &&
          pipe_tiles == NULL && pipe_ingest_busy == 0u && mixed[ingest_barrier_idx] == 0x00u);
    CHECK(epd_display_can_prepare());
    /* Verify epd_display_clear_fast_polish() suppresses drag-trail black polish on
     * the upcoming GL16_FAST settle frame without breaking subsequent pipe polish. */
    fast_depol_budget = 0u;
    memset(mixed, 0x00, sizeof(mixed));
    mixed[0] = 0x00u; mixed[at(1)] = 0xffu;
    CHECK(epd_display_pipe_begin(0, 0, 0));
    epd_display_pipe_l8_landscape(&white_px, 1, 0, 0, 0, 0);
    epd_display_pipe_commit();
    epd_display_pipe_request_stop(true);
    while (epd_display_pipe_active()) {
        if (!finishing) eof();
        else pump_finish();
    }
    CHECK(frame_succeeded && fast_polish_pending && mixed[0] == 0xffu);
    epd_display_clear_fast_polish();
    request(1, 0, EPD_DRAW_MODE_AUTO);
    CHECK(ref57_wave_get_selected_mode() == EPD_WAVE_GL16_FAST &&
          polish_slot == 0u && !fast_polish_pending && !clear_polish_req);
    drain();
    CHECK(frame_succeeded && mixed[at(1)] == 0x00u);
    /* Verify clear_polish_req does not leak into a subsequent pipe animation session. */
    mixed[0] = 0x00u;
    epd_display_clear_fast_polish();
    CHECK(epd_display_pipe_begin(0, 0, 0));
    CHECK(!clear_polish_req && !fast_polish_pending);
    epd_display_pipe_l8_landscape(&white_px, 1, 0, 0, 0, 0);
    epd_display_pipe_commit();
    epd_display_pipe_request_stop(true);
    while (epd_display_pipe_active()) {
        if (!finishing) eof();
        else pump_finish();
    }
    CHECK(frame_succeeded && fast_polish_pending && mixed[0] == 0xffu);
    clear_fast_polish();
    puts("PASS: 85.4 Hz Ring-LUT pipeline bijection, 16-gray preservation, concurrent overlap, mid-flight reversal, auto-polish and ingest barrier");
}
static void driver_rail_checks(void)
{
    reset();
    epd_display_set_rail_keepalive_ms(250);
    request(0, 0, EPD_DRAW_MODE_AUTO);
    drain();
    CHECK(frame_succeeded && powered && !epd_panel_idle());
    CHECK(power_ons == 1 && power_good_waits == 1 && power_offs == 0 && rail_idle_timer->armed);

    request(1, 0, EPD_DRAW_MODE_AUTO);
    CHECK(power_ons == 1 && power_good_waits == 1 && vcom_resumes == 1);
    drain();
    expire_rail_timer();
    CHECK(idle_poweroff_req && powered && !epd_panel_idle());
    pump_finish();
    CHECK(!powered && epd_panel_idle() && power_offs == 1);

    request(2, 0, EPD_DRAW_MODE_AUTO);
    drain();
    expire_rail_timer();
    /* Model the finish thread sleeping during PMIC discharge. The SDK LCD
     * worker can request a new scan while the old rails still read powered. */
    CHECK(finished.count == 1);
    --finished.count;
    idle_poweroff_req = false;
    powering_off = true;
    delay_hook = complete_peer_powerdown;
    request(3, 0, EPD_DRAW_MODE_AUTO);
    CHECK(!delay_hook && !powering_off && power_ons == 3 && power_good_waits == 3 && vcom_resumes == 1);
    drain();
    CHECK(frame_succeeded && callbacks == 4);
    puts("PASS: delayed rail shutdown, warm scan and power-good after waiting on power-down");
}
static void drive_to_finish(void){unsigned guard=0;while(!finishing){CHECK(++guard<100);eof();}}
#include "driver_stats_checks.inc"
#include "driver_gray_checks.inc"
int main(int argc,char**argv){
 CHECK(argc==2);FILE*f=fopen(argv[1],"rb");CHECK(f);bin_size=fread(bin,1,sizeof(bin),f);fclose(f);
 reset();request(0,0,EPD_DRAW_MODE_AUTO);CHECK(mixed[at(0)]==0x70&&!frame_succeeded);drain();CHECK(mixed[at(0)]==0&&shadow_known&&frame_succeeded&&callbacks==1&&sends+request_skipped==29);
 // An untouched panel keeps its old gray and retries pending targets outside the next dirty rectangle.
 reset();fail_power=true;request(0,0,EPD_DRAW_MODE_AUTO);drain();CHECK(!frame_succeeded&&shadow_known&&mixed[at(0)]==0x70&&callbacks==1&&!sends);
 fail_power=false;request(1,15,EPD_DRAW_MODE_INPUT);CHECK(mixed[at(0)]==0x70&&mixed[at(1)]==0x7f);drain();CHECK(frame_succeeded&&shadow_known&&mixed[at(0)]==0&&mixed[at(1)]==0xff&&callbacks==2&&sends+request_skipped==58&&modes_seen[0]==0);
 // Any attempted scan may have moved ink. INIT must finish before claiming a white source.
 reset();fail_complete_at=1;request(0,0,EPD_DRAW_MODE_AUTO);drain();CHECK(!frame_succeeded&&!shadow_known&&mixed[at(0)]==0x70&&callbacks==1);
 fail_complete_at=0;unsigned first=sends;request(1,15,EPD_DRAW_MODE_INPUT);CHECK(recovery_init&&modes_seen[first]==3&&mixed[at(0)]==0x70);
 drive_to_finish();CHECK(!shadow_known&&callbacks==1);--finished.count;finish_request();CHECK(shadow_known&&!recovery_init&&drawing&&mixed[at(0)]==0xf0&&mixed[at(1)]==0xff&&callbacks==1);
 drain();CHECK(frame_succeeded&&shadow_known&&mixed[at(0)]==0&&mixed[at(1)]==0xff&&mixed[at(2)]==0x77&&callbacks==2&&modes_seen[sends-1]==0);
 // Failure inside recovery INIT never creates a trustworthy white state.
 reset();fail_send_at=1;request(0,0,EPD_DRAW_MODE_AUTO);drain();CHECK(!shadow_known);fail_send_at=sends+1;request(1,15,EPD_DRAW_MODE_AUTO);drain();CHECK(!shadow_known&&!frame_succeeded&&mixed[at(0)]==0x70&&callbacks==2);
 fail_send_at=0;request(2,3,EPD_DRAW_MODE_AUTO);CHECK(recovery_init);drain();CHECK(frame_succeeded&&mixed[at(0)]==0&&mixed[at(1)]==0xff&&mixed[at(2)]==0x33&&callbacks==3);
 // If power-good is lost between a successful INIT and GC16, retain white
 // as the physical source and retry the desired pixels without another INIT.
 reset();fail_send_at=1;request(0,0,EPD_DRAW_MODE_AUTO);drain();fail_send_at=0;request(1,15,EPD_DRAW_MODE_AUTO);drive_to_finish();fail_power=true;--finished.count;finish_request();drain();CHECK(shadow_known&&!frame_succeeded&&mixed[at(0)]==0xf0&&mixed[at(2)]==0xf7);
 fail_power=false;first=sends;request(2,3,EPD_DRAW_MODE_AUTO);CHECK(!recovery_init&&modes_seen[first]==0);drain();CHECK(frame_succeeded&&mixed[at(0)]==0&&mixed[at(2)]==0x33);
 // Failure during the reconstruction scan returns to unknown, even after a good INIT.
 reset();fail_send_at=1;request(0,0,EPD_DRAW_MODE_AUTO);drain();fail_send_at=0;request(1,15,EPD_DRAW_MODE_AUTO);drive_to_finish();fail_send_at=sends+1;--finished.count;finish_request();drain();CHECK(!shadow_known&&!frame_succeeded);fail_send_at=0;request(2,3,EPD_DRAW_MODE_AUTO);CHECK(recovery_init);drain();CHECK(frame_succeeded&&callbacks==3);
 // Initial hardware state and explicit INIT both establish a real baseline.
 reset();shadow_known=false;request(0,0,EPD_DRAW_MODE_INPUT);CHECK(recovery_init);drain();CHECK(frame_succeeded&&shadow_known&&mixed[at(0)]==0);
 reset();epd_wave_set_mode(3);request(0,0,EPD_DRAW_MODE_AUTO);drain();CHECK(frame_succeeded&&shadow_known&&mixed[at(0)]==0xff&&mixed[at(1)]==0xff);
 // Overflow at either boundary must not commit even with valid PTM completion.
 for(unsigned last=0;last<=1;++last){
  reset();request(0,0,EPD_DRAW_MODE_AUTO);unsigned end=last?request_frames:1;overflow_complete_at=end;drain();
  CHECK(!frame_succeeded&&!shadow_known&&mixed[at(0)]==0x70&&callbacks==1&&sends==end);
  CHECK(lcd.ErrorCode==HAL_LCDC_ERROR_OVERFLOW);
  overflow_complete_at=0;first=sends;request(1,15,EPD_DRAW_MODE_INPUT);
  CHECK(lcd.ErrorCode==HAL_LCDC_ERROR_NONE&&recovery_init&&modes_seen[first]==3);
  drain();CHECK(frame_succeeded&&shadow_known&&callbacks==2&&sends+request_skipped==first+41+58);
  CHECK(mixed[at(0)]==0&&mixed[at(1)]==0xff&&mixed[at(2)]==0x77);
 }
 // An overflow in INIT or its following GC16 leaves recovery uncommitted.
 for(unsigned end=1;end<=42;end+=41){
  reset();shadow_known=false;overflow_complete_at=end;request(0,0,EPD_DRAW_MODE_AUTO);drain();
  CHECK(!frame_succeeded&&!shadow_known&&callbacks==1&&sends==end);
  CHECK((mixed[at(0)]&15)==0&&(mixed[at(0)]>>4)==(end==1?7:15));
  overflow_complete_at=0;first=sends;request(1,15,EPD_DRAW_MODE_INPUT);
  CHECK(recovery_init&&lcd.ErrorCode==HAL_LCDC_ERROR_NONE);drain();
  CHECK(frame_succeeded&&callbacks==2&&sends+request_skipped==first+41+58&&mixed[at(0)]==0);
 }
 driver_stats_checks();
 driver_gray_checks();
 driver_rail_checks();
 driver_p0_checks();
 puts("PASS: production driver commit, pre-scan/scan/INIT/reconstruction failures, overflow at first/final EOF and both recovery stages, sticky ErrorCode reset, retained targets and single completion");return 0;
}
