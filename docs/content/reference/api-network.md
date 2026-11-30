---
title: "网络状态与事件 API"
description: "services/net/network.h 提供的默认网络仲裁快照、单接口状态查询与线程安全网络变化订阅接口。"
---

# 网络状态与事件 API

头文件：`#include "services/net/network.h"`（源码：[network.h](../../../src/services/net/network.h)）。

动态应用不直接操作 Wi-Fi 或蓝牙 PAN 底层连接，而是通过 `network.h` 查询平台仲裁后的默认出口状态，或通过受管后台服务订阅网络变化事件。

## 枚举与数据结构

```c
typedef enum {
    NETWORK_AUTO    = 0,
    NETWORK_PAN     = 1,
    NETWORK_WIFI    = 2,
    NETWORK_WIFI_AP = 3
} network_source_t;

typedef struct {
    bool             ready;      /* 链路与 IP 就绪（不代表公网服务必然可达） */
    network_source_t source;     /* 当前选中的默认出口来源 */
    uint32_t         generation; /* 每次路由或链路切换递增，用于检测中途切网 */
    uint32_t         address;    /* IPv4 地址（网络字节序） */
} network_snapshot_t;

typedef struct {
    bool     registered;
    bool     present;
    bool     up;
    bool     link_up;
    bool     ready;
    bool     dns_valid;  /* 接口就绪且至少存在一个非零 IPv4 DNS */
    char     name[3];    /* SDK 两字符网卡设备名 */
    uint8_t  mac[6];
    uint16_t mtu;
    uint32_t address;    /* IPv4 网络字节序 */
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns[2];
} network_interface_snapshot_t;
```

::: tip 默认路由仲裁规则
平台自动按优先级选择默认网络出口：**优先使用已就绪的 WLAN（`NETWORK_WIFI`），其次回退到已连接的蓝牙网络共享（`NETWORK_PAN`）**。本地热点（`NETWORK_WIFI_AP`）仅服务局域网/Portal，不继承公网 DNS。
:::

## 函数签名

```c
void     network_snapshot(network_snapshot_t *out);
bool     network_ready(void);
rt_err_t network_interface_snapshot(network_source_t source,
                                    network_interface_snapshot_t *out);

uint32_t network_subscribe(rt_event_t event, uint32_t bits);
void     network_unsubscribe(uint32_t subscription);
```

| 函数 | 行为与注意事项 |
| --- | --- |
| `network_ready()` | 返回当前默认出口是否就绪（要求链路在线、已获取 IP 且配置网关；不保证公网远端必达）；适合在发起请求前做快速预检。 |
| `network_snapshot(out)` | 将默认出口快照复制到调用方结构体；检查 `generation` 变化可发现请求期间发生的切网或重连。 |
| `network_interface_snapshot(source, out)` | 读取指定接口（`NETWORK_WIFI` / `NETWORK_PAN` / `NETWORK_WIFI_AP`）的最近一次采样。返回 `RT_EOK` 仅表示成功拿到快照；注意单接口 `out->ready` 仅检查 `up && link_up && address != 0`（不要求网关，故热点 `w1` 也会报告 `ready == true`），公网连通性还需检查 `out->gateway` 与 `out->dns_valid`。 |
| `network_subscribe(event, bits)` | 向网络服务注册 RT-Thread 事件对象与事件位，返回非零订阅句柄（失败返回 `0`），并**立即投递一次初始事件通知**便于订阅方读取当前状态。网络线程**绝不执行应用回调函数**。 |
| `network_unsubscribe(subscription)` | 退订并等待在途事件发送完成。**必须等 `network_unsubscribe()` 返回后，才可销毁 `event` 对象。** |

## 推荐接入方式

对于动态应用的受管后台服务，**优先直接在 `epd_app_background` 中设置 `.network = true`**，无需手写 `network_subscribe()`：

```c
#define LOG_TAG "netapp"
#include <rtdbg.h>
#include "services/app_service.h"
#include "services/net/network.h"

static void worker_run(epd_service_t *service)
{
    while (!epd_service_cancelled(service)) {
        uint32_t ev = epd_service_wait(service, RT_TICK_PER_SECOND * 5);
        if (ev & EPD_SERVICE_STOP) {
            break;
        }
        if (ev & (EPD_SERVICE_WAKE | EPD_SERVICE_NETWORK)) {
            network_snapshot_t snap;
            network_snapshot(&snap);
            if (!snap.ready) {
                continue;
            }
            LOG_I("network ready source=%d gen=%lu", (int)snap.source, (unsigned long)snap.generation);
            /* 在持有 epd_service_sleep_acquire(service) 后执行 HTTPS 请求 */
        }
    }
}

const epd_background_t epd_app_background = {
    .run = worker_run,
    .stack_size = 8192u,
    .priority = 24u,
    .network = true,
};
```

如果需要在自定义受管线程内显式监听网络变化，请使用 `epd_thread_create_psram()`（不要裸用 `rt_thread_create()` 占用稀缺 SRAM 栈），并在退出前按“停止等待 → `network_unsubscribe(sub)` → `rt_event_detach(&ev)`”顺序释放。

## 相关文档

- [网络服务与状态订阅](../services/wifi.md)
- [HTTPS 客户端 API](api-http.md)
- [应用生命周期与后台服务](../development/application-lifecycle.md)
