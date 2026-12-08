---
title: "第一个动态应用"
description: "通过 epd_dev.py init 从 managed 模板创建动态应用，逐文件拆解 app.json、页面生命周期、界面缩放与状态恢复，并推送到设备验收。"
---

# 第一个动态应用

本教程基于官方受管模板 `managed`，带你完整构建、剖析并运行第一个 SiFli-EPD-Platform 动态应用。所有命令同时适用于独立便携式 `epd-app-sdk` 与平台完整源码仓库。

## 前置条件

- 已激活匹配版本的 `SiFli-SDK/export.ps1`（终端具备 `python`、`scons`、`arm-none-eabi-gcc`、`arm-none-eabi-nm`）。
- 设备已启用 Web Portal 账户并与开发机处于同一局域网或设备热点（默认 `192.168.169.1`），见 [设备连接与网页管理](../getting-started/device-management.md)。

## 第一步：初始化工程

在 `epd-app-sdk` 目录（或平台源码仓库根目录）运行：

```powershell
python tools/epd_dev.py init demo --template managed --name "演示应用" --dir "C:/work/epd-demo"
```

生成的工程目录结构如下：

```text
C:/work/epd-demo/
├── app.json           # 应用清单（ABI、ID、版本、多语言名称）
├── exports.map        # 导出符号脚本（app_main、epd_app_info、模块初始化/清理）
├── SConstruct         # 便携构建入口（支持 EPD_SDK 与仓内双模式）
├── SConscript         # 源文件与 i18n 资源收集脚本
├── rtconfig.py        # 继承固件编译配置
├── i18n/strings.json  # 中英文界面文案
├── assets/            # 应用图标与来源许可（icon.png、icon.source.json、icon.LICENSE.txt）
├── app_id.h           # 应用 ID 宏定义
├── app_main.c         # 主页面、缩放重排与受管任务交互
├── demo_state.c/.h    # 轻量状态保存（基于检查点）
└── managed_job.c/.h   # 受管异步操作与资源额度管理
```

## 第二步：理解核心文件

### 1. 应用清单（`app.json`）

```json
{
  "abi": 2,
  "id": "demo",
  "version": 1,
  "data_version": 1,
  "name": "演示应用",
  "default_locale": "zh_cn",
  "localized_names": {
    "zh_cn": "演示应用",
    "en_us": "Demo App"
  },
  "background": false
}
```

- `abi` 固定为 `2`，`id` 必须匹配 `^[a-z0-9_]{1,7}$` 且与 `EPD_APP_DEFINE("demo")` 一致。
- `version` 与 `data_version` 均为正整数；后续迭代升级递增 `version` 并保持 `data_version` 不变即可无缝原地更新。（注：`epd_dev.py init` 会沿用模板原始 `version` 并将 `localized_names` 各语言均初始化为 `--name`，初始化后建议按需把 `version` 调整为 `1` 并把 `"en_us"` 改为英文名。）

### 2. 导出表（`exports.map`）

```text
{
    global:
        app_main;
        epd_app_info;
        module_init;
        module_cleanup;
    local:
        *;
};
```

未列入 `global` 的业务符号全部隐藏为模块局部符号，避免与固件或其他动态应用发生符号冲突。若启用后台服务（`"background": true`），须额外导出 `epd_app_background`。

### 3. 页面入口与生命周期（简化骨架）

以下骨架浓缩了标准动态应用页面消息循环与入口结构（模板实际 `app_main.c` 搭配 `demo_state.c` 与 `managed_job.c`，并在启动时通过检查点恢复业务状态）：

```c
#include <stdint.h>
#include "platform/epd_app.h"
#include "platform/epd_i18n.h"
#include "services/app_service.h"

typedef struct {
    uint32_t scale_rev;
    uint32_t locale_rev;
} demo_page_t;

EPD_APP_DEFINE("demo");
MODULE_INIT_DEF(NULL)
MODULE_CLEANUP_DEF(NULL)

static void main_page_msg(gui_app_msg_type_t type, void *param)
{
    (void)param;
    switch (type) {
    case GUI_APP_MSG_ONSTART:
        /* 1. 声明页面模式（如 epd_app_header / 默认页眉）并创建受管控件 */
        /* 2. 使用 epd_ui_px() / epd_ui_touch() 与 epd_ui_content_area() 布局 */
        /* 3. 调用 epd_app_ui_listen() 监听缩放与语言变更 */
        break;
    case GUI_APP_MSG_ONRESUME:
        /* 界面重新可见：检查缩放/语言版本并刷新显示 */
        break;
    case GUI_APP_MSG_ONPAUSE:
        /* 界面退到后台：暂停页面级临时轮询或释放页面图片引用 */
        break;
    case GUI_APP_MSG_ONSTOP:
        /* 释放页面分配的业务内存，LVGL 屏幕对象由框架清理 */
        break;
    default:
        break;
    }
}

int app_main(intent_t intent)
{
    (void)intent;
    /* 若使用持久化检查点，可在此先注册并恢复状态模型 */
    return gui_app_regist_msg_handler_ext("demo", main_page_msg, NULL, sizeof(demo_page_t));
}
```

## 第三步：修改文案、编译并校验

打开 `i18n/strings.json` 修改主标题文字（注意同时维护 `zh_cn` 与 `en_us`，保持格式化参数一致），然后构建并生成 IDE 索引：

```powershell
python tools/epd_dev.py build --dir "C:/work/epd-demo" --compile-commands
```

构建器会自动完成：
1. 校验 `app.json` 与 `i18n/strings.json` 并生成翻译源码；
2. 将 `assets/icon.png` 转换为 `icon.ezip`；
3. 编译 `output/demo.so` 与 `output/demo.so.nostrip`；
4. 对照 `firmware/exports.json` 校验所有导入符号且确认无私有符号违规；
5. 打包输出 `output/demo.sap`（自动写入 `target`、`build_id`、`files_sha256` 与 `load_bytes`）。

## 第四步：推送安装与真机验收

```powershell
python tools/epd_dev.py push "C:/work/epd-demo/output/demo.sap" `
  --host 192.168.169.1 `
  --volume sd `
  --user admin
```

验收要点：
- 桌面出现 **演示应用** 图标，点击进入主页面；
- 触发受管异步任务观察状态与刷新反馈，并点击左上角返回按钮确认导航正常；
- 在“设置 → 显示与前光 → 界面缩放”调整缩放或在“设置 → 通用与时间 → 语言”切换中英文后重进应用，确认布局不重叠且文字自动切换；
- 退出并重开应用，确认状态通过检查点成功恢复（进阶检查点协议见 [受管异步操作与冷状态](managed-operations.md)）。

## 下一步

- [工程结构与开发工作流](application-development.md)：了解双轨构建、头文件地图与固件导出符号边界。
- [应用生命周期与后台服务](application-lifecycle.md)：为应用增加受管后台线程与 UI 步进任务。
- [可验证代码模式集](code-examples.md)：复制经过头文件核验的存储、网络、AI 与控件代码片段。
