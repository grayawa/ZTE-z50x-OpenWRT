# ZTE Z50x OpenWrt 移植

面向中兴 ZXHN Z500（ZX279128S 双核 Cortex-A9 + NPU PPE + 硬件 L2 交换机 + MT7603E 2.4 GHz + MT7613BE 5 GHz）的 OpenWrt `25.12.6`（Linux `6.18.55`）实用化移植与源码快照。

当前实机常驻运行 **V11 `v11-npu-smp-periph-r1`（NAND 第二槽启动序号 28）**，核心能力与实测进展如下：

| 模块 | 已验证能力 |
| --- | --- |
| 启动与双核 SMP | 双核 Cortex-A9（SCU / TWD / 热插拔）+ L2C-310 `zte,l2c-io-read-lock` 与 `mt76` `outer_io_lock()` 消除 SMP/PCIe 互连死锁 |
| 持久化存储 | `60 MiB` 断电自愈 `z500-data` UBIFS 数据卷（`mtd3` 块 `520–999`）+ `z500-firstboot` + `sysupgrade -b/-r` 备份恢复 + 未封存冷断电自愈 |
| 板端独立升级 | Ed25519 `usign` 公钥验签 + `procd`/`upgraded`/`stage2` chroot + 内核 `slot2_image`/`slot2_commit` 原子写回及 161 块保护区核验 |
| 用户态与标准 `netifd` | OpenWrt `25.12.6` (`arm_cortex-a9`, `85` 个已装 APK) + 标准 `netifd` 控制面（`dhcp`/`dhcpv6`/`ppp`/`pppoe`/`static`、`odhcp6c`、`jsonfilter`、`ucitrack`、`ipcalc`）+ 简体中文 LuCI + `firewall4` (`table inet fw4`) |
| NPU 硬件流卸载 | PPE + `flowtable ft`（`lan1`, `lan2`, `wan`），在标准 `netifd` + `fw4` 下实测下行 **923.18 Mbps** / 上行 **676.73 Mbps**（M6 120 s 烤机达 **931.05 / 785.61 Mbps**，`>99.96%` 硬件旁路、`softirq <= 0.4%`） |
| 硬件交换机与外设 | `zx279128s-switch`（`sw_members=0x14`）、6 组 GPIO、三色状态 LED（`netdev` `wan` 触发）、`reset`/`wps` 按键 + `hotplug.json`、片上温度/hwmon（LuCI `/ubus` 首页温度卡片）、DWC3 USB 3.0 + `vfat` |
| 双频无线 | 5 GHz `MT7613BE` (`VHT80` / `WPA3-SAE` 混合加密，`max_ap=1`)；2.4 GHz `MT7603E` (`HT40+` / `WPA3-SAE` / 多 SSID `max_ap=3` / 802.11r FT / `ap_isolate`)，均经 LuCI `luci-rpc` 联动标准 `lan` 网桥 |
| 系统日常化配置 | `CST-8` / `/tmp/localtime`（`TZif2`）、`/etc/resolv.conf` 自动联动上游 DNS、`procd` `ntpd` 自动校时、`S90z5tune` IRQ 绑核与 RPS |

## 仓库结构

- [`kernel/platform/`](kernel/platform/) Linux `6.18.55` ZX279128S 平台入口、SMP、时钟、PPE 以太网、交换机、GPIO、PCIe/PHY 及片上温度驱动源码。
- [`kernel/patches/`](kernel/patches/) 独立可复现的 [`001-arm-l2c310-io-read-lock.patch`](kernel/patches/001-arm-l2c310-io-read-lock.patch)（L2C-310 互连锁）与 [`002-mt76-outer-io-lock.patch`](kernel/patches/002-mt76-outer-io-lock.patch)（DesignWare PCIe / `mt76` 读锁与 MT7663 校验）补丁。
- [`kernel/spi-mem-v11/`](kernel/spi-mem-v11/) 与 [`kernel/early-init-v11/`](kernel/early-init-v11/) V11 SPI-MEM 控制器、包区日志闸门、`60 MiB` `z500-data`、`slot2` 在线更新器及早期 `init` 启动源码。
- [`kernel/zx279128s-z500-v11-periph.dts`](kernel/zx279128s-z500-v11-periph.dts) 与 [`kernel/z500-v11-periph.config`](kernel/z500-v11-periph.config) 序号 28 实机候选设备树（演示 MAC 与清零令牌）与内核配置。
- [`userspace/`](userspace/) 板端独立 `sysupgrade`、`z500-maintenance`、`z500-firstboot`、`z500-netifd-control`（`S20network`/`ucitrack`/`25-z5fw4`/`ipcalc`）、`z500-mac80211.sh`、`hotplug.json`、`S90z5tune`、`S14z5system`/`S91z5syslate` 与 LuCI 温度组件源码。
- [`tools/`](tools/) 与 [`tests/`](tests/) 离线配置计划、布局模型与 `sysupgrade` 打包工具及单元测试；另保留早期 [`kernel/zx279128s-z500-v5.dts`](kernel/zx279128s-z500-v5.dts) 与 [`docs/CONFIGURATION.md`](docs/CONFIGURATION.md) 作为 V5 最小基线参考。
- [验收记录](docs/VALIDATION.md)、[构建与刷机指南](docs/FLASHING_AND_BUILD.md) 与 [内核说明](kernel/README.md) 提供复核与复现入口。

运行离线单元测试：

```sh
python -B -m unittest discover -s tests -v
python -B tools/z500_config_plan.py --help
```

源码许可参见各文件 SPDX 标识及 [`LICENSES/`](LICENSES/)。整机镜像组装需要自行准备目标板卡的 `openwrt-25.12.6` 用户态文件系统、无线校准/EEPROM 数据与 `usign` 密钥对。
