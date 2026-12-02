---
title: "Network Status & Event API"
description: "Default network route arbitration snapshots, per-interface state queries, and thread-safe network change subscription APIs in services/net/network.h."
---

# Network Status & Event API

Header: `#include "services/net/network.h"` (source: [network.h](../../../src/services/net/network.h)).

Dynamic Apps do not manipulate low-level Wi-Fi or Bluetooth PAN connections directly; instead, they query the platform-arbitrated default egress state via `network.h` or subscribe to network transition events through a Managed Background Service.

## Enums & Data Structures

```c
typedef enum {
    NETWORK_AUTO    = 0,
    NETWORK_PAN     = 1,
    NETWORK_WIFI    = 2,
    NETWORK_WIFI_AP = 3
} network_source_t;

typedef struct {
    bool             ready;      /* Link and IP are ready (does not guarantee public internet reachability) */
    network_source_t source;     /* Currently selected default egress source */
    uint32_t         generation; /* Incremented on every route or link switch to detect mid-flight handoffs */
    uint32_t         address;    /* IPv4 address (network byte order) */
} network_snapshot_t;

typedef struct {
    bool     registered;
    bool     present;
    bool     up;
    bool     link_up;
    bool     ready;
    bool     dns_valid;  /* Interface is ready and has at least one non-zero IPv4 DNS server */
    char     name[3];    /* Two-character SDK netdev name */
    uint8_t  mac[6];
    uint16_t mtu;
    uint32_t address;    /* IPv4 network byte order */
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns[2];
} network_interface_snapshot_t;
```

::: tip Default Route Arbitration Rules
The platform selects the default network egress automatically by priority: **ready WLAN (`NETWORK_WIFI`) is preferred first, falling back to connected Bluetooth tethering (`NETWORK_PAN`)**. Local SoftAP (`NETWORK_WIFI_AP`) serves LAN / Device Web Portal traffic only and does not inherit public DNS servers.
:::

## Function Signatures

```c
void     network_snapshot(network_snapshot_t *out);
bool     network_ready(void);
rt_err_t network_interface_snapshot(network_source_t source,
                                    network_interface_snapshot_t *out);

uint32_t network_subscribe(rt_event_t event, uint32_t bits);
void     network_unsubscribe(uint32_t subscription);
```

| Function | Behavior & Notes |
| --- | --- |
| `network_ready()` | Returns whether the default egress route is currently ready (requires link up, assigned IP, and configured gateway; does not guarantee remote internet reachability); ideal for fast pre-checks before starting a request. |
| `network_snapshot(out)` | Copies the default egress snapshot into the caller's struct; comparing `generation` before and after a request detects mid-flight network switches or reconnections. |
| `network_interface_snapshot(source, out)` | Reads the most recent sample for a specific interface (`NETWORK_WIFI` / `NETWORK_PAN` / `NETWORK_WIFI_AP`). Returning `RT_EOK` only means the snapshot was retrieved; note that per-interface `out->ready` checks `up && link_up && address != 0` only (without requiring a gateway, so SoftAP `w1` also reports `ready == true`) — verify `out->gateway` and `out->dns_valid` as well when checking internet connectivity. |
| `network_subscribe(event, bits)` | Registers an RT-Thread event object and bitmask with the network service, returning a non-zero subscription handle (`0` on failure) and **immediately posting an initial event notification** so subscribers read the current state right away. The network thread **never executes application callbacks**. |
| `network_unsubscribe(subscription)` | Unsubscribes and waits for any in-flight event delivery to complete. **You must wait for `network_unsubscribe()` to return before detaching or deleting the `event` object.** |

## Recommended Integration Pattern

For a Dynamic App's Managed Background Service, **prefer setting `.network = true` directly on `epd_app_background`** instead of manually wiring `network_subscribe()`:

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
            /* Perform HTTPS requests while holding epd_service_sleep_acquire(service) */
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

If you need to subscribe to network changes explicitly inside a custom managed thread, create the thread with `epd_thread_create_psram()` (never call raw `rt_thread_create()` and consume scarce SRAM stack space), and tear down strictly in the order: stop waiting -> `network_unsubscribe(sub)` -> `rt_event_detach(&ev)`.

## Related Documentation

- [Network Service & Status Subscription](../services/wifi.md)
- [HTTPS Client API](api-http.md)
- [App Lifecycle & Background Services](../development/application-lifecycle.md)
