# Z500 V11 维护命令

本地签名包 `z500-maintenance` 提供 `/usr/sbin/z500-maintenance`。从串口或 LAN 管理会话以 root 运行。

| 命令 | 行为 |
| --- | --- |
| `z500-maintenance status` | 检查 NAND 包区、当前代数和实际根挂载，输出状态和本代擦写计数。省略动作时也执行这项检查。 |
| `z500-maintenance seal` | 调用现有挂载与封存助手，核对本代已关闭写入口。根和包区随后保持只读，直到下一次启动。 |
| `z500-maintenance reboot` | 先封存并复核，随后通过 procd 发送一次软件重启请求。 |

装包前可先执行 `status`，本地签名 APK 更新结束后用 `reboot` 完成封存与重启。入口持有 APK 数据库锁，繁忙时返回 75。物理 UBIFS 和根 overlay 的挂载与超级块模式、MTD 写标志和页状态必须一致，遇到回退临时根、封存失败或代数不符时结束命令。1.0-r1 允许封存后的 UBI 设备继续以读写模式附着，同时要求 UBIFS 和根 overlay 均为只读并确认 MTD 写入口已关闭。手动调用 `ubus call system reboot` 会直接进入 procd。

如果重启请求回执异常，先核对启动标识和包区代数。`/tmp/z500-maintenance-reboot.requested` 仅用于限制本次启动只发一个请求，正常重启会清理它。 [验收记录](../../docs/VALIDATION.md)

`z500-upgrade-check`（`2.0-r0`，含 `usign`）提供本地镜像校验与内核载荷提取，支持 `/etc/z500/sysupgrade.pub`（Ed25519 `usign` + `fwtool` 元数据 + 纯 `ucode` 严格 USTAR 校验，支持 `--extract-kernel`）及旧版固定 SHA-256 传入模式。

`z500-sysupgrade.uc`（`/sbin/sysupgrade`）、`z500-validate-firmware-image.sh`（`/usr/libexec/validate_firmware_image`）、`z500-upgrade-stage2.uc`（`/usr/libexec/z500/upgrade-stage2`）、`upgraded` 与 `reboot-now.c`（`/usr/libexec/z500/reboot-now`）构成板端标准 `sysupgrade` 入口：

- `sysupgrade -T IMAGE`：调用 `/usr/libexec/validate_firmware_image` 校验 `/etc/z500/sysupgrade.pub`（或回退到 `/etc/z500/trusted-sysupgrade.sha256`）、板型与 USTAR 元数据。
- `sysupgrade [-n] [-v] IMAGE`（板端独立第二槽模式）：当未加载 kexec 交接且存在 `/sys/bus/spi/devices/spi0.0/slot2_commit` 时，提取并校验 `firmware.uImage`、自动运行 `z500-maintenance seal` 封存 `z500-packages`，在 tmpfs 构造暂存 `prefix`（`/sys` 挂载为 `rw`）并触发 `ubus call system sysupgrade`；暂存 `stage2` 将载荷写入 `slot2_image`、触发 `slot2_commit` 核验 `slot2_state` 后执行 `reboot-now`。
- `sysupgrade [-n] [-v] IMAGE`（kexec RAM 更新器交接模式）：当 `/sys/kernel/kexec_loaded` 为 `1` 且存在匹配的 `/tmp/z500-sysupgrade-handoff.json` 时，要求包区已封存并通过 `kexec -e` 交接暂存根中的更新器。
- `sysupgrade` 拒绝 `-F`/`--force` 与 `-f`/`-b`（Z500 原生保留 `z500-packages` UBIFS 数据卷，不使用配置备份 tar）。


