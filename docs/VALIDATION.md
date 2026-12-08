# Z500 实机验收记录

本页记录一台 ZTE ZXHN Z500 在 Linux `6.18.55` + OpenWrt `25.12.6` 上从早期 V5 最小基线演进至 V11 序号 28（`v11-npu-smp-periph-r1`）并完成日常化及标准 `netifd` 接管后的实际验证结果与已知硬件边界。

## V11 序号 28（当前完整可用状态）

### 1. 板端独立 `sysupgrade` 与 `60 MiB` 断电自愈存储

- `/sbin/sysupgrade -v IMAGE` 已实现全板端闭环：OpenWrt Ed25519 `usign` 公钥验签 → 自动封存活动卷 → `procd` / `upgraded` / `stage2` chroot（含 `/lib/libgcc_s.so.1`）流式写入内核 `spi0.0/slot2_image` → `slot2_commit` 校验 `161` 个保护块 SHA-256 并写入块 `256–283` 与版本块 `383` → `reboot-now` 自主硬件重启。
- `mtd3`（块 `520–999`，`60 MiB`）作为 `z500-data` 可写持久 UBIFS（当前已装 `85` 个 APK，可用约 `44,728,320 / 52,727,808 B`，`data_state.error=0`、`uncorrectable=0`），并已实测 `/sbin/sysupgrade -b/-r`、`z500-firstboot` 及未封存冷断电自愈（256 KiB 测试文件及原配置文件逐字节保真）。

### 2. 双核 SMP、L2C-310 互连锁与 NPU PPE 烤机

- 启用双核 Cortex-A9（`cpu/online=0-1`、`scu@800000`、`twd` 与 CPU1 在线热插拔），并在 `cache-controller@c00000` 启用 `zte,l2c-io-read-lock;`（启动日志：`L2C: serializing device reads with maintenance operations`）与 `mt76` `outer_io_lock()`，根除 SMP 下访问 PCIe/MMIO 的总线互连死锁（对应补丁见 [`kernel/patches/`](../kernel/patches/)）。
- 搭配 OpenWrt `25.12.6` `firewall4`（`table inet fw4` 硬件 `flowtable ft { "lan1", "lan2", "wan"; flags offload; }`）与 `S90z5tune` IRQ 绑核（`92000000.ethernet` / `mt7603e` → CPU0，`mt7615e` / `xhci-hcd` → CPU1，全网口 `rps_cpus=3`，`nf_conntrack_max=16384`）：
  - **120 秒 4 并发流烤机（M6）**：下行 `931.05 Mbps`（`99.9694%` 旁路、`softirq=0.4%`）、上行 `785.61 Mbps`（`99.9998%` 旁路、`softirq=0.34%`）、最高芯片温度 `61.5 °C`（`61527 m°C`）、结束 `MemAvailable=79,740 KiB`，零 `bmu_alloc_fail` / `ppe_add_fail`。
  - **标准 `netifd` 接管后穿透 `fw4` 复核**：下行 `923.18 Mbps`（`softirq=0.33%`）、上行 `676.73 Mbps`（`softirq=0.0%`）、`sw_members=0x14`、`ppe_active=1`。

### 3. 标准 `netifd` 控制面、硬件交换机与外设

- **标准 `netifd`（WAN / PPPoE / IPv6-PD / LuCI 联动）**：补充 OpenWrt `25.12.6` `jsonfilter`、`netifd` 辅助脚本（`dhcp.sh`、`dhcpv6.sh`、`ppp.sh`、`ifup`/`ifdown`/`ifstatus`/`devstatus`）、`bin/ipcalc`、`etc/config/ucitrack` 及动态重载 `fw4` 的 `25-z5fw4`。`ubus call network get_proto_handlers` 注册齐备 `["dhcp", "dhcpv6", "ppp", "pppoe", "static"]`；`wan` 自动由 `udhcpc` + `/lib/netifd/dhcp.script` 获取地址并写入 `/tmp/resolv.conf.d/resolv.conf.auto`，`wan6` 运行 `odhcp6c` 并保持 `disable_ipv6=0`，`lan` 在 `br-z5lan` 自动分配 IPv4 与 `fd50:5000::1/60` ULA。
- **硬件 L2 交换机**：`zx279128s-switch`（`CONFIG_NET_SWITCHDEV=y`，`sw_members=0x14`）。
- **GPIO / LED / 按键**：6 组 `gpio@94407000..94407140`、`red:status` / `green:status` / `blue:status`（配置 `green:status`=`netdev wan link`、`blue:status`=`netdev wan tx rx`、`red:status`=`none/off`）、轮询按键 `reset` / `wps` 与 `etc/hotplug.json` `/etc/rc.button/{reset,wps}`。
- **片上温度与 LuCI 卡片**：`zx279128s_thermal.c` + `hwmon0`，并通过 `26_thermal.js` 与授予 `/sys/devices/virtual/thermal/thermal_zone0/*` 规范路径权限的 `rpcd` ACL 在 LuCI 简体中文界面读取 `thermal_zone0/temp`（实测 `60.0 °C`–`64.6 °C`）。
- **SoC 控制器驱动验证与网络协议**：SoC 片上 DWC3 USB xHCI 控制器（`usb@9100000`）已完成 `usb1`（480 Mbps）/ `usb2`（5000 Mbps SuperSpeed）根集线器与 `usb-storage`/`vfat` 加载验证（**说明：ZTE ZXHN Z500 整机外壳无物理 USB 接口**，相关驱动作为 ZX279128S SoC 参考保留给带物理口板型）；IPv6 ULA/PD（`odhcpd`）及模块化 PPP / PPPoE 链（`pppd 2.5.2` + `pppoe.so` + `/dev/ppp`）均已就绪。

### 4. 双频无线与日常易用性（已测边界）

- `z500-uci-wireless` 配合官方 `wpad-basic-mbedtls`（无线接口已切换至标准 `lan` 网桥，并通过 `luci-rpc.getWirelessDevices` 与 LuCI 网页联动）：
  - **5 GHz（`radio1` / MT7613BE）**：信道 149 `VHT80`（中心 `5775 MHz`）与 `WPA3-SAE` 混合加密（`wpa_key_mgmt=WPA-PSK SAE`、`ieee80211w=1`、`sae_require_mfp=1`、`sae_pwe=2`）。实测边界：`mt7663_n9_v3.bin` N9 固件在 `mt76_connac_mcu_uni_add_dev` 上仅允许单 AP VIF（`max_ap=1`），请求第 2 个 AP VIF 会返回 MCU 错误 `2`。
  - **2.4 GHz（`radio0` / MT7603E）**：信道 1 `HT40+`（中心 `2422 MHz`）、`WPA3-SAE` 混合加密，并支持多 SSID（`max_ap=3`，仅由 `iw` 创建主接口，次级 `bss=` 由 `hostapd` 创建）、`ap_isolate=1` 与 802.11r 快速漫游（`FT-PSK` / `FT-SAE`），已通过临时双 SSID（`z5ap2g` + `z5ap2g-1`）热拉起并清理复核。
- **系统日常化**：冷启自 `1970` 纪元后通过 `S14z5system` / `S91z5syslate` 自动完成主机名（`Z500`）、`CST-8` / `CST`（`/tmp/localtime` + `/etc/profile`）、`/etc/resolv.conf -> /tmp/resolv.conf.d/resolv.conf.auto` 与 `procd` `ntpd` 自动校时；安装官方 OpenWrt `25.12.6` 简体中文语言包（`base` / `firewall` / `package-manager`）。

---

## 通用 Telnet 一键刷机实机验证（Universal V11）

面向任意原厂 Telnet Z500 的通用构建与验证结果（动态 `z500-wifi-ro` 校准 EEPROM、`z500-tag-ro` 出厂 MAC、标准 `192.168.1.1` 配网与 `z500-restore-stock` 一键回退）详见 [Telnet 一键刷机与回退指南](TELNET_ONECLICK_FLASH.md#5-验证矩阵实测证据边界)：**OBSERVED** 真机已完整走通 `原厂 Linux 4.1.25 Telnet (/dev/mtd0)`（8 切片 SHA-256 备份 + Stage 1 `seq=3, pages=1409` + `wipe-data-hdr`）→ `Stage 2 配网`（`br-lan` `192.168.1.1:8855`、`0x7603`/`0x7663` 动态校准及 MT76 固件与 rootfs 落盘）→ 冷启 `v11-universal-r1`（LuCI HTTP 200、`cpu/online=0-1`、`data_state` `writable=1, active=1, error=0`、5 个合法出厂 MAC、`/sbin/sysupgrade -T` exit `0`）→ `/usr/sbin/z500-restore-stock -y` 干净回退原厂 Linux `4.1.25` Slot 1；测试完成后设备已恢复回 V11 序号 28 常驻状态（`v11-npu-smp-periph-r1`、`85` 个 APK、`data_state.error=0`）。

---

## 早期 V5 最小冷启历史记录

此前版本 5 已完成 SPI-MEM 只读根（62 块）+ A/B 双块配置切换、软件 NAT 90 轮连续 UDP/TCP 校验与第二槽 25 块 / 1,504 页冷启提交，对应配置工具与离线测试用例仍保留于 [配置更新说明](CONFIGURATION.md) 与 `tests/test_config_plan.py`。
