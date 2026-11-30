---
title: "网络服务与状态订阅"
description: "通过 services/net/network.h 接入平台统一网络仲裁、订阅网络状态变化，并了解 WLAN 与蓝牙 PAN 切换及热点的应用边界。"
---

# 网络服务与状态订阅

动态应用通过 `services/net/network.h` 访问平台统一仲裁后的网络出口，无需直接操作底层 Wi-Fi（AIC8800D40-N）或蓝牙 PAN 驱动。完整数据结构与函数定义见 [网络状态与事件 API](../reference/api-network.md)。

## 一、默认网络仲裁规则

- **优先级**：平台自动优先选择已就绪的 **WLAN（`NETWORK_WIFI`，网卡 `w0`）**；WLAN 不可用时自动回退至已连接的 **蓝牙个人区域网络（`NETWORK_PAN`，网卡 `b0`）**；两者均不可用时报告离线。
- **热点（SoftAP）隔离**：设备热点使用 `w1`（默认地址 `192.168.169.1/24`），专供浏览器和 `tools/epd_dev.py` 访问设备 Portal，**不参与公网上行路由，也不提供 NAT 转发**；当 STA 网段与热点冲突时自动停止 AP 保留 STA。
- **`ready` 语义**：默认路由 `network_ready()` / `network_snapshot_t.ready` 要求链路在线且已配置 IP 与网关（**不保证远端云服务必然可达**）；而单接口 `network_interface_snapshot_t.ready` 仅检查 `up && link_up && address != 0`（不要求网关，因此热点 `w1` 也会报告 `ready == true`）。具体 DNS、TLS 与 HTTP 失败须由请求层自行处理。

## 二、动态应用接入网络（两种推荐方式）

### 方式 A：受管后台服务自动唤醒（首选）

在 `epd_app_background` 中将 `.network = true`，网络状态每次变化时平台会自动投递 `EPD_SERVICE_NETWORK` 事件唤醒工作线程，无需手动管理事件对象：

```c
#define LOG_TAG "nettask"
#include <rtdbg.h>
#include "services/app_service.h"
#include "services/net/network.h"

static void net_worker(epd_service_t *service)
{
    while (!epd_service_cancelled(service)) {
        uint32_t ev = epd_service_wait(service, RT_TICK_PER_SECOND * 10);
        if (ev & EPD_SERVICE_STOP) {
            break;
        }
        if (ev & (EPD_SERVICE_WAKE | EPD_SERVICE_NETWORK)) {
            network_snapshot_t snap;
            network_snapshot(&snap);
            if (!snap.ready) {
                continue;
            }
            /* 保存开始时的 snap.generation，长请求期间如发现切网可提前中止 */
            LOG_I("online via source=%d gen=%lu", (int)snap.source, (unsigned long)snap.generation);
        }
    }
}

const epd_background_t epd_app_background = {
    .run = net_worker,
    .stack_size = 8192u,
    .priority = 24u,
    .network = true,
};
```

### 方式 B：显式订阅 `rt_event`（自定义受管线程）

若在独立受管工作线程中监听网络变化，可调用 `network_subscribe()`：

```c
struct rt_event net_ev;
rt_event_init(&net_ev, "appnet", RT_IPC_FLAG_FIFO);
uint32_t sub = network_subscribe(&net_ev, 0x1u);
if (sub != 0u) {
    while (!stopping) {
        rt_uint32_t recved = 0;
        if (rt_event_recv(&net_ev, 0x1u,
                          RT_EVENT_FLAG_OR | RT_EVENT_FLAG_CLEAR,
                          RT_TICK_PER_SECOND, &recved) == RT_EOK) {
            /* 调用 network_snapshot() 检查最新状态 */
        }
    }
    /* 必须先等 network_unsubscribe 返回（排空在途发送），再销毁事件对象 */
    network_unsubscribe(sub);
}
rt_event_detach(&net_ev);
```

## 三、查询指定接口详情

需要区分 WLAN、PAN 或热点的本地 IP、网关与 DNS 有效性时，使用 `network_interface_snapshot()`：

```c
network_interface_snapshot_t wifi_if;
if (network_interface_snapshot(NETWORK_WIFI, &wifi_if) == RT_EOK && wifi_if.ready) {
    /* wifi_if.address、wifi_if.dns[0] 均为网络字节序 IPv4；wifi_if.dns_valid 标记 DNS 可用 */
}
```

## 四、WLAN 自动连接与休眠恢复行为（应用侧需知）

- **自动连接**：WLAN 开启且未连接时，平台按 `15 s → 30 s → 60 s` 阶梯扫描并连接已保存信号较强的网络；自动连接失败一次后暂停对该网络的自动重连，直至用户手动操作或网络消失两次完整扫描后重现。
- **休眠与唤醒**：系统进入墙纸休眠时平台自动关闭 WLAN（拉低模块使能），唤醒后自动重上电并恢复先前连接；应用无需感知硬件上下电细节，在唤醒后继续依赖 `EPD_SERVICE_NETWORK` 与 `network_ready()` 即可。
- 平台内部 WLAN 管理接口（`src/services/net/wlan_service.h`，含 `wlan_service_set_band`、`wlan_service_radio_state/status`、`wlan_service_hotspot_*`）及网络/TLS 架构说明详见 [网络、Portal 与音频](../architecture/network-audio.md)。

## 相关文档

- [网络状态与事件 API](../reference/api-network.md)
- [HTTPS 网络请求](../development/http-client.md)
- [设备连接与网页管理](../getting-started/device-management.md)
