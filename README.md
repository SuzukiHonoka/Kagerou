# Kagerou — AQUOS R5G (SH-51A / S3290) 临时 Root（Bootless Magisk）

在 **Sharp AQUOS R5G (SH-51A, S3290 / 03.00.06)** 上获取**纯内存态**的临时 root，
并以**无刷机、无内核模块**的方式在 RAM 中拉起 **Magisk v31.1** 作为用户态 Superuser
权限管理器——**不解锁 bootloader、不刷 `boot_a`、不写任何分区**，重启即恢复原厂状态。

- 设备：Sharp AQUOS R5G (SH-51A, docomo)，Android 12 (API 31)，构建 `S3290 / 03.00.06`
- 内核：`4.19.125-perf`（arm64，`CONFIG_MODULE_SIG_FORCE=y`，`CONFIG_MODVERSIONS=y`）
- Root 管理器：**Magisk v31.1**（纯 RAM 态 `magiskd` + 官方 Magisk Manager APK，仅用于 `su` 授权控制）

> ⚠️ 仅供自有设备的安全研究与学习使用。此机型**没有可用的 EDL 救砖手段**，
> 分区损坏只能换 U / 9008 刷写。**切勿在 Magisk 管理器中执行「直接安装」或「修补 boot」**！

## 为什么不用 KernelSU LKM

本构建启用了 `CONFIG_MODULE_SIG_FORCE=y`（私钥 `verity.pk8` 未公开）与 `CONFIG_MODVERSIONS=y`
（且未开启 `CONFIG_MODULE_FORCE_LOAD`，所有导出符号 CRC 依赖未公开的 Sharp Clang 10.0.7），
原 908SH 的 `kernelsu.ko` 在本机初始化即触发空指针 panic。改用纯用户态 RAM 挂载的
`magiskd` 完全绕开了内核模块签名与 CRC 限制，只依赖已验证的内核数据段写原语。

## 工作原理

1. **获取本周期临时 root**（`poc/`）：
   - `--fit` 拟合当前启动周期的 KASLR slide（每次重启都会变化）。
   - 向 `selinux_state` 写入 64K 对齐的内核镜像地址（使 `enforcing=0` 且 `initialized!=0`，避免 binder 崩溃）。
   - 将当前进程 `cred` 替换为 `init_cred` 获取 `uid=0` 与完整 capabilities，并通过 `--status-page` 同步 `/sys/fs/selinux/status` 映射页。
2. **注入实时 SELinux 策略并切换域**：
   - 运行 `magiskpolicy --live --magisk` 将 `u:r:magisk:s0`（permissive 域）及 `magisk_file` 规则写入 `/sys/fs/selinux/load`。
   - 通过 `ctxrun u:r:magisk:s0` 切换进 `magisk` 域再执行后续挂载，确保 `overlayfs` 捕获的 `creator_cred` 为 `u:r:magisk:s0`。
3. **纯 RAM 挂载 `MAGISKTMP` 与 `/system/bin/su`**：
   - 在 PID 1 的 `shared:1` 挂载命名空间中把 `tmpfs` 挂到 `/debug_ramdisk`、把私有 `devpts` 挂到 `/debug_ramdisk/.magisk/pts`（支持 Termux 等交互式 PTY），并将 RAM 态 `overlayfs` 挂到 `/system/bin` 暴露 `su` 与 `magisk`。
   - 由于 `zygote64` 与所有 Android 应用的 `/` 均为 `master:1`，挂载会**自动同步到所有已运行和新建的应用**，无需重启 zygote。
4. **启动 `magiskd`（仅 Root 控制）**：
   - 以 `u:r:magisk:s0` 启动 `/debug_ramdisk/magisk --daemon` 并触发 boot 状态完成（不加载任何模块/Zygisk）。
   - `/data/adb/magisk/{magiskboot,magiskinit,boot_patch.sh}` 均替换为阻断脚本，防止误触刷写分区；`/data/adb/magisk.db` 在 `/data` 上持久化保存 Superuser 授权列表，重启后再次拉起即可自动恢复已授权应用。

## 仓库结构

```
app/       Kagerou Android 应用（Shizuku 一键拉起临时 Magisk）
  app/src/main/java/r5gk/boot/   引导编排、Shizuku、root 通道、界面
  app/src/main/assets/           运行期释放的二进制与脚本

poc/       S3290 原生工具与脚本
  src/                           ghostlock 源码（aquos_r5g / S3290）
  scripts/root.sh                ADB 侧一键临时 root + sud 守护进程
  scripts/start-magisk.sh        ADB / Shizuku 侧一键拉起 RAM 态 Magisk v31.1
  scripts/ctxrun.c               单进程写入 /proc/self/attr/current 并 exec 的辅助工具
  scripts/sud.c, su.c            轻量级命令行 root 守护进程与客户端
```

`app/app/src/main/assets/` 里的运行期文件：

| 文件 | 来源 / 作用 |
| --- | --- |
| `r5g.bin` | 由 `poc/` 编译的 S3290 `ghostlock`（含 `--status-page`） |
| `ctxrun` | 由 `poc/scripts/ctxrun.c` 编译，用于切换至 `u:r:magisk:s0` |
| `magisk` | Magisk v31.1 官方 APK 内 `lib/arm64-v8a/libmagisk.so` |
| `magiskpolicy` | Magisk v31.1 官方 APK 内 `lib/arm64-v8a/libmagiskpolicy.so` |
| `busybox` | Magisk v31.1 官方 APK 内 `lib/arm64-v8a/libbusybox.so` |
| `util_functions.sh` | Magisk v31.1 官方 APK 内 `assets/util_functions.sh` |
| `magisk_load.sh` | Root 侧 RAM 挂载与 `magiskd` 拉起脚本 |
| `manager.apk` | Magisk v31.1 官方管理器 APK（`com.topjohnwu.magisk`） |

## 使用

### 方式一：通过 Kagerou App（Shizuku）

1. 安装 Kagerou APK，启动 Shizuku 并授权本应用。
2. 点击「获取临时 Root」，等待完成并自动安装/连接 Magisk v31.1 管理器。
3. 打开 **Magisk → 超级用户（Superuser）** 手动开启需要 Root 权限的应用（Magisk v31.1 采用显式授权模式，未开启前默认拒绝）。

### 方式二：通过 ADB Shell

```sh
adb shell '/data/local/tmp/start-magisk.sh'
```

## 已知限制

- **重启失效**：RAM 挂载、实时 SELinux 策略与 `magiskd` 重启即消失，需要重新运行；`/data/adb/magisk.db` 中的授权列表会保留。
- **每个启动周期只执行一次内核写链**：已检测到 `magiskd` 运行时会自动跳过重复执行。
- **仅提供 Root 权限控制**：不启用 Magisk 模块 / Zygisk / 早期启动脚本。

## 许可

[GNU General Public License v3.0](LICENSE.txt)。

## 致谢

- [GhostLock](https://github.com/XiaoBaiLovesStirring/ghostlock-k419-adapter)：多机型框架与原始 PoC。
- [Magisk](https://github.com/topjohnwu/Magisk)：`magisk`、`magiskpolicy`、`busybox` 与管理器 APK（GPL-3.0）。
- [Shizuku](https://github.com/RikkaApps/Shizuku)：借 shell 权限在设备端一键引导。
