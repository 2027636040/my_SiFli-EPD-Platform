# 标准受管应用示例（`memdemo`）

这个独立动态应用示例展示公共图片加载、自定义受管异步任务、容量申请与动态扩容、取消结算，以及基于冷状态的计数检查点恢复。默认 ID 为 `memdemo`，不依赖内置应用名单或预装身份。安装后点击 **Start calculation**，任务先申请 1 KiB 缓冲再扩容至 4 KiB，成功校验和为 **522240**；点击 **Cancel calculation** 或离开页面可安全取消并结清资源。

## 快速开始（推荐：`epd_dev.py`）

激活匹配版本的 `SiFli-SDK/export.ps1` 后，既可在独立 `epd-app-sdk` 中也可在平台仓库根目录直接使用 `epd_dev.py`：

```powershell
# 1. 从 managed 模板创建应用副本（支持含空格目录）
python tools/epd_dev.py init memdemo --template managed --dir "C:/work/memdemo"

# 2. 静态检查清单、多语言表与符号
python tools/epd_dev.py check --dir "C:/work/memdemo"

# 3. 编译、核验导入并打包 .sap
python tools/epd_dev.py build --dir "C:/work/memdemo" --compile-commands

# 4. 推送至设备安装（热点默认 IP 为 192.168.169.1）
python tools/epd_dev.py push "C:/work/memdemo/output/memdemo.sap" --host 192.168.169.1 --volume sd --user admin
```

## 仓内构建与外仓隔离验证

如果需要在平台源码仓库中直接编译或一次性验证两个独立 ID 的隔离构建：

```powershell
# 外仓隔离验证（无需复制到 modules/）
python docs/examples/managed_app/build.py --output C:/temp/managed-example-build --id memdemo --id mx731

# 仓内按普通动态应用编译
Copy-Item docs/examples/managed_app modules/memdemo -Recurse
scons -C modules APPS=memdemo -j4
```

`build.py` 会基于现有固件产物在隔离目录内完成 `BuildLibrary`、RTM 导出表核验与 `.sap` 打包，并输出包含源码与包哈希的 `result.json`。核心受管生命周期与结算回归由仓库内 `tests/unified_operation/run.py` 覆盖。

## 代码与生命周期要点

| 文件 | 职责 |
| --- | --- |
| `app_main.c` | 页面入口、公共图片显示与释放、任务启动/取消，以及页面关闭后的结算维护定时器。 |
| `managed_job.c/.h` | `accepted TASK`、受管 `epd_operation`、容量准入/扩容/释放、失败与取消结算。 |
| `demo_state.c/.h` | 基于 `epd_checkpoint_*` 的计数检查点保存与恢复。 |

- **公共图片**：在 `ONRESUME` 调用 `epd_app_image_set()`，在 `ONPAUSE` / `ONSTOP` 调用 `epd_app_image_release()`，由平台公共图片组件统一管理缓存和引用计数。
- **容量准入与动态扩容**：任务通过 `epd_app_task_group_create()` 与 `epd_app_task_begin()` 登记工作，由 `epd_resource_context_begin()` 申请额度；仅在状态达到 `ADMITTED` 且生效修订号匹配时提交计算 `operation`。扩容通过 `epd_resource_context_update()` 申请新旧缓冲共存峰值，先分配新缓冲成功后再释放旧缓冲，保证准入拒绝或分配失败时不破坏既有数据。
- **取消与结算**：取消时只请求 `operation` 停止，不提前释放缓冲；维护定时器等到 `FINISHED` 后再释放缓冲、结束活动、关闭操作作用域并结束 `TASK` 与任务组，结算完成后自动销毁定时器。
