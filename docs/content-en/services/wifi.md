---
title: "Network Service & Event Subscription"
description: "Connect to unified platform network arbitration via services/net/network.h, subscribe to connectivity state changes, and understand WLAN, Bluetooth PAN failover, and SoftAP hotspot boundaries."
---

# Network Service & Event Subscription

Dynamic Apps (`.sap`, ABI v2) access the platform's unified arbitrated network egress through `services/net/network.h` without directly touching low-level Wi-Fi (`AIC8800D40-N`) or Bluetooth PAN drivers. For complete data structures and function prototypes, see the [Network State & Event API](../reference/api-network.md).

## 1. Default Network Arbitration Rules

- **Priority**: The platform automatically prefers a ready **WLAN (`NETWORK_WIFI`, interface `w0`)**; when WLAN is unavailable, it automatically falls back to a connected **Bluetooth Personal Area Network (`NETWORK_PAN`, interface `b0`)**; when neither is available, it reports offline.
- **Hotspot (SoftAP) Isolation**: The device hotspot uses interface `w1` (default subnet `192.168.169.1/24`), dedicated exclusively to browser and `tools/epd_dev.py` access to the Device Web Portal. **It never participates in public upstream routing and provides no NAT forwarding**; if the STA subnet conflicts with the hotspot subnet, the platform automatically stops SoftAP to preserve the STA connection.
- **`ready` Semantics**: Default-route `network_ready()` / `network_snapshot_t.ready` requires an active link with both an IPv4 address and a gateway configured (**this does not guarantee reachability of remote cloud endpoints**). By contrast, per-interface `network_interface_snapshot_t.ready` checks only `up && link_up && address != 0` (no gateway required, so hotspot `w1` also reports `ready == true`). Applications must always handle DNS, TLS, and HTTP failures at the request layer.

## 2. Connecting Dynamic Apps to the Network (Two Recommended Patterns)

### Pattern A: Automatic Wakeup in a Managed Background Service (Preferred)

Set `.network = true` on `epd_app_background`; whenever connectivity changes, the platform automatically posts `EPD_SERVICE_NETWORK` to wake the worker thread without manual event-object management:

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
            /* Record snap.generation at request start so long transfers can abort early on network handoff */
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

### Pattern B: Explicit `rt_event` Subscription (Custom Managed Thread)

When monitoring connectivity changes inside a dedicated managed worker thread, call `network_subscribe()`:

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
            /* Call network_snapshot() to inspect the latest connectivity state */
        }
    }
    /* Wait for network_unsubscribe to return (draining in-flight deliveries) before detaching the event */
    network_unsubscribe(sub);
}
rt_event_detach(&net_ev);
```

## 3. Querying Per-Interface Details

When you need to inspect local IPv4 addresses, gateways, or DNS validity separately across WLAN, Bluetooth PAN, or SoftAP hotspot interfaces, call `network_interface_snapshot()`:

```c
network_interface_snapshot_t wifi_if;
if (network_interface_snapshot(NETWORK_WIFI, &wifi_if) == RT_EOK && wifi_if.ready) {
    /* wifi_if.address and wifi_if.dns[0] are network-byte-order IPv4 addresses; wifi_if.dns_valid indicates usable DNS */
}
```

## 4. WLAN Auto-Connect & Sleep Recovery Behavior (Application Notes)

- **Auto-Connect**: When WLAN is enabled and disconnected, the platform scans on a `15 s → 30 s → 60 s` stepped schedule and connects to the strongest saved network; after a single auto-connect failure on a network, automatic retries to that network pause until the user intervenes manually or the network disappears across two full scans and reappears.
- **Sleep & Wakeup**: Entering Wallpaper System Sleep (`POWER_ASLEEP`) automatically powers down WLAN (pulling the module enable pin low), and waking up automatically re-powers the radio and restores the prior connection. Dynamic Apps do not need to manage radio power sequencing—simply continue relying on `EPD_SERVICE_NETWORK` and `network_ready()` after wakeup.
- For internal platform WLAN management interfaces (`src/services/net/wlan_service.h`, including `wlan_service_set_band`, `wlan_service_radio_state/status`, and `wlan_service_hotspot_*`) as well as network/TLS architecture details, see [Network, Portal & Audio](../architecture/network-audio.md).

## Related Documentation

- [Network State & Event API](../reference/api-network.md)
- [HTTPS Network Requests](../development/http-client.md)
- [Device Connection & Web Portal Management](../getting-started/device-management.md)
