# ZTE Z50x OpenWrt 移植

面向中兴 ZXHN Z500（ZX279128S 双核 Cortex-A9 + NPU PPE + 硬件 L2 交换机 + MT7603E 2.4 GHz + MT7613BE 5 GHz）的 OpenWrt `25.12.6`（Linux `6.18.55`）实用化移植与源码快照。

> [!TIP]
> **快速开始刷机**：已开启原厂 root Telnet 的 Z500 用户，请直接查看 **[新手向一键刷机指南](docs/FLASHING_GUIDE.md)** 并前往 **[Releases `v1.0-rc1`](https://github.com/grayawa/ZTE-z50x-OpenWRT/releases/tag/v1.0-rc1)** 下载一键刷机包；原厂 Slot 1 全程只读保留，支持随时 `z500-restore-stock` 一键回退原厂。

当前实机常驻运行 **V11 `v11-npu-smp-periph-r1`（NAND 第二槽启动序号 28）**，核心能力与实测进展如下：

| 模块 | 已验证能力 |
| --- | --- |
| 启动与双核 SMP | 双核 Cortex-A9（SCU / TWD / 热插拔）+ L2C-310 `zte,l2c-io-read-lock` 与 `mt76` `outer_io_lock()` 消除 SMP/PCIe 互连死锁 |
| 持久化存储 | `60 MiB` 断电自愈 `z500-data` UBIFS 数据卷（`mtd3` 块 `520–999`）+ `z500-firstboot` + `sysupgrade -b/-r` 备份恢复 + 未封存冷断电自愈 |
| 板端独立升级 | Ed25519 `usign` 公钥验签 + `procd`/`upgraded`/`stage2` chroot + 内核 `slot2_image`/`slot2_commit` 原子写回及 161 块保护区核验 |
| 用户态与标准 `netifd` | OpenWrt `25.12.6` (`arm_cortex-a9`, `85` 个已装 APK) + 标准 `netifd` 控制面（`dhcp`/`dhcpv6`/`ppp`/`pppoe`/`static`、`odhcp6c`、`jsonfilter`、`ucitrack`、`ipcalc`）+ 简体中文 LuCI + `firewall4` (`table inet fw4`) |
| NPU 硬件流卸载 | PPE + `flowtable ft`（`lan1`, `lan2`, `wan`），在标准 `netifd` + `fw4` 下实测下行 **923.18 Mbps** / 上行 **676.73 Mbps**（M6 120 s 烤机达 **931.05 / 785.61 Mbps**，`>99.96%` 硬件旁路、`softirq <= 0.4%`） |
| 硬件交换机与板载外设 | `zx279128s-switch`（`sw_members=0x14`）、6 组 GPIO、三色状态 LED（`netdev` `wan` 触发）、`reset`/`wps` 按键 + `hotplug.json`、片上温度/hwmon（LuCI `/ubus` 首页温度卡片）；SoC DWC3 USB 控制器（`usb@9100000`）亦已完成驱动枚举验证（**Z500 外壳无物理 USB 接口**，供同 SoC 其他带 USB 口板型参考） |
| 双频无线 | 5 GHz `MT7613BE` (`VHT80` / `WPA3-SAE` 混合加密，`max_ap=1`)；2.4 GHz `MT7603E` (`HT40+` / `WPA3-SAE` / 多 SSID `max_ap=3` / 802.11r FT / `ap_isolate`)，均经 LuCI `luci-rpc` 联动标准 `lan` 网桥 |
| 系统日常化配置 | `CST-8` / `/tmp/localtime`（`TZif2`）、`/etc/resolv.conf` 自动联动上游 DNS、`procd` `ntpd` 自动校时、`S90z5tune` IRQ 绑核与 RPS |

## 硬件规格与板级边界

- **SoC 与闪存**：Sanechips / 中兴微 ZX279128S 双核 ARMv7 Cortex-A9 + SPI-NAND `128 MiB`（`slot2` 内核块 `256–283`/头块 `383`、只读根块 `384–445`、`60 MiB` `z500-data` `mtd3` 块 `520–999`）。
- **有线与无线**：3 个千兆网口（`WAN` + `LAN1` + `LAN2`）+ 硬件 L2 交换机 + NPU PPE；PCIe0 连接 `MT7613BE`（5 GHz）、PCIe1 连接 `MT7603E`（2.4 GHz）。
- **GPIO / 按键 / 指示灯**：`red:status`=`gpio2:8`、`green:status`=`gpio0:8`、`blue:status`=`gpio0:12`（均低电平有效）；`reset`=`gpio0:6`、`wps`=`gpio0:10`。
- **已知硬件边界与后续可选方向**：
  - **无物理 USB 口**：ZX279128S 片上含 DWC3 xHCI（`usb@9100000`），但 ZTE ZXHN Z500 整机外壳未引出 USB 物理接口。
  - **5 GHz 单 AP 限制**：实测 `MT7613BE` 所用 `mt7663_n9_v3.bin` 固件在 `mt76_connac_mcu_uni_add_dev` 上仅允许 `1` 个 AP VIF（`max_ap=1`），多 SSID 能力目前聚焦于 2.4 GHz `MT7603E`（`max_ap=3`）。
  - **可选后续工作**：真实无线客户端多终端穿墙与 802.11r 漫游实测、片上硬件看门狗（Watchdog）接入 `procd`。

## 仓库结构

- [`kernel/platform/`](kernel/platform/) Linux `6.18.55` ZX279128S 平台入口、SMP、时钟、PPE 以太网、交换机、GPIO、PCIe/PHY 及片上温度驱动源码。
- [`kernel/patches/`](kernel/patches/) 独立可复现的 [`001-arm-l2c310-io-read-lock.patch`](kernel/patches/001-arm-l2c310-io-read-lock.patch)（L2C-310 互连锁）与 [`002-mt76-outer-io-lock.patch`](kernel/patches/002-mt76-outer-io-lock.patch)（DesignWare PCIe / `mt76` 读锁与 MT7663 校验）补丁。
- [`kernel/spi-mem-v11/`](kernel/spi-mem-v11/) 与 [`kernel/early-init-v11/`](kernel/early-init-v11/) V11 SPI-MEM 控制器、包区日志闸门、`60 MiB` `z500-data`、`slot2` 在线更新器及早期 `init` 启动源码；[`kernel/spi-mem-universal/`](kernel/spi-mem-universal/) 与 [`kernel/early-init-universal/`](kernel/early-init-universal/) 为通用 Telnet 一键刷机包使用的动态校准/RO 布局实现。
- [`kernel/zx279128s-z500-v11-periph.dts`](kernel/zx279128s-z500-v11-periph.dts) 与 [`kernel/z500-v11-periph.config`](kernel/z500-v11-periph.config) 序号 28 实机候选设备树与内核配置；[`kernel/zx279128s-z500-universal.dts`](kernel/zx279128s-z500-universal.dts) 与 [`kernel/z500-universal.config`](kernel/z500-universal.config) 为通用一机一卡配置。
- [`userspace/`](userspace/) 板端独立 `sysupgrade`、`z500-maintenance`、`z500-firstboot`、`z500-netifd-control`（`S20network`/`ucitrack`/`25-z5fw4`/`ipcalc`）、`z500-mac80211.sh`、`hotplug.json`、`S90z5tune`、`S14z5system`/`S91z5syslate`、LuCI 温度组件，以及通用刷写脚本（[`userspace/universal/`](userspace/universal/)）。
- [`tools/`](tools/) 与 [`tests/`](tests/) 离线配置计划、布局模型、Telnet 一键刷写工具（[`tools/z500_telnet_flash.py`](tools/z500_telnet_flash.py) / [`tools/stage1/z500-mtd-stage1.c`](tools/stage1/z500-mtd-stage1.c)）与 `sysupgrade` 打包工具及单元测试；另保留早期 [`kernel/zx279128s-z500-v5.dts`](kernel/zx279128s-z500-v5.dts) 与 [`docs/CONFIGURATION.md`](docs/CONFIGURATION.md) 作为 V5 最小基线参考。
- [新手向刷机指南](docs/FLASHING_GUIDE.md)、[验收记录](docs/VALIDATION.md)、[Telnet 一键刷机技术说明](docs/TELNET_ONECLICK_FLASH.md)、[构建与打包指南](docs/FLASHING_AND_BUILD.md) 与 [内核说明](kernel/README.md) 提供上手、复核与复现入口。

运行离线单元测试：

```sh
python -B -m unittest discover -s tests -v
python -B tools/z500_config_plan.py --help
```

源码许可参见各文件 SPDX 标识及 [`LICENSES/`](LICENSES/)。整机镜像组装需要自行准备目标板卡的 `openwrt-25.12.6` 用户态文件系统、无线校准/EEPROM 数据与 `usign` 密钥对。
