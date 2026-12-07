# Linux 6.18.55 源码、补丁与设备树说明

本目录保存当前 **V11 实用化基线（序号 28，`v11-npu-smp-periph-r1`）** 与早期 **V5 最小冷启基线** 的净室参考源码及内核补丁。

## 当前 V11 基线文件

- `zx279128s-z500-v11-periph.dts` / `z500-v11-periph.config`：序号 28 实机使用的设备树与内核选项。设备树中 `02:5a:50:00:00:*` 为局部管理测试 MAC，`zte,package-rw-boot-token` 已清零为 `"00000000000000000000000000000000"`，内核配置中 `CONFIG_INITRAMFS_SOURCE` 已清空。`usb@9100000` 为 ZX279128S SoC 片上 DWC3 控制器节点（Z500 整机外壳无物理 USB 口）。
- `patches/`：可直接应用到 Linux `6.18.55` 的标准统一补丁：
  - [`001-arm-l2c310-io-read-lock.patch`](patches/001-arm-l2c310-io-read-lock.patch)：为 L2C-310 增加 `CONFIG_CACHE_L2X0_IO_LOCK`、`outer_io_lock()` / `outer_io_unlock()` 与设备树属性 `zte,l2c-io-read-lock`。
  - [`002-mt76-outer-io-lock.patch`](patches/002-mt76-outer-io-lock.patch)：序列化 DesignWare PCIe 配置读与 MediaTek `mt76` MMIO / DMA 读操作，并为 `mt7615e` 增加 Z500 MT7663 芯片 ID 核验护栏。
- `platform/`：按 Linux `6.18.55` 内核树路径组织的平台源码：
  - `arch/arm/mach-zte/`（`zx279128s.c`、`platsmp-zx279128s.c`）
  - `drivers/clk/zte/clk-zx279128s.c`
  - `drivers/net/ethernet/zte/`（已含 PPE `NETIF_F_HW_TC`、双 RX 队列及命中/失败计数扩展的 `zx279128s-eth.h`、`zx279128s-main.c`、`zx279128s-ppe.c` 与交换机驱动 `zx279128s-switch.c`）
  - `drivers/net/mdio/mdio-zx279128s.c`
  - `drivers/gpio/gpio-zx279128s.c`
  - `drivers/pci/controller/pcie-zx279128s.c` 与 `drivers/phy/zte/phy-zx279128s-pcie.c`
  - `drivers/thermal/zx279128s_thermal.c`（通过 `zte,crm2` syscon `0x34..0x3c` 采样片上温度并注册 `hwmon`）
  - `include/dt-bindings/{clock,reset}/`
- `spi-mem-v11/`：SPI-MEM 控制器（`controller.c`、`mtd_reader.c`）、保护区与第二槽在线写入器（`z500_slot2_*.h`）、包日志闸门与 `60 MiB` `z500-data` 分区逻辑（`z500_data_partition.h`）。
- `early-init-v11/`：`root.c`、`package-shutdown.c`、`z500-data-quiesce.c`、`z500-data-format.c`（挂载 `z500-data` UBIFS/Overlay、停机封存 `remount,ro` 及首次初始化数据分区）。

## 早期 V5 基线与独立编译目标

- `zx279128s-z500-v5.dts`、`z500-v5.config`、`spi-mem-ro/`、`config-writer/`、`early-init/` 保留供早期 V5 只读基线对照。
- 可单独使用 `arm-none-eabi-`（或交叉 GCC/binutils）编译早期 `early-init`：

```sh
make -C kernel/early-init
```

平台、时钟与以太网骨架源自 Sanechips OpenWrt 参考并在其基础上适配 Z500；GPIO、PCIe/PHY、温度传感器、SPI-MEM 保护区/数据卷网关及系统脚本为本移植净室编写。 [Linux 6.18.55](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/tag/?h=v6.18.55) · [Sanechips OpenWrt 参考](https://github.com/ghahramani/openwrt/tree/af14d28cf89f3925c879f6bfcc13065ce8ac77c/target/linux/sanechips) · [构建与刷机指南](../docs/FLASHING_AND_BUILD.md)
