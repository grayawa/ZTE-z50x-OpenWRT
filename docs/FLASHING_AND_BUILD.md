# Z500 构建、签名打包与刷机说明

本指南面向希望基于本仓库净室源码自行构建或定制 ZTE ZXHN Z500（ZX279128S）OpenWrt `25.12.6`（Linux `6.18.55`）固件的开发者。本仓库不包含任何专有校准数据、私钥、原厂镜像或无线二进制固件（`mt7663_n9_v3.bin`、`mt7603_e2.bin` 等），需在构建前自行从所属设备备份并提取。

## 1. 闪存分区边界（SPI-NAND）

- **第二槽内核区（`slot2`）**：主内核块 `256–283`、版本头块 `383`；总槽容量限制由 `tools/z500_nand_slot_layout.py` 强制约束，提交升级包前需严格保持镜像小于上限并先写保护校验，最后写入版本块 `383` 页 0。
- **只读根下层与恢复基准**：块 `384–445`（只读根）与块 `446–447`（早期配置区）。
- **持久化用户数据卷（`z500-data`）**：`mtd3`（块 `520–999`，`60 MiB`）挂载为可写 UBIFS；正常软重启时先经 `z500-data-quiesce` / `z500-maintenance reboot` 将挂载只读封存再复位。

## 2. 内核与模块构建步骤

1. **准备 Linux `6.18.55` 源码树**：
   - 将 [`kernel/platform/`](../kernel/platform/) 中的板级（`arch/arm/mach-zte/`）、时钟、MDIO、PPE 以太网、交换机、GPIO、PCIe/PHY 与片上温度源码复制到 Linux `6.18.55` 源码树，并在对应 `Kconfig`/`Makefile` 中接入编译。
   - 按顺序应用两个核心修复补丁：

```sh
patch -p1 < kernel/patches/001-arm-l2c310-io-read-lock.patch
patch -p1 < kernel/patches/002-mt76-outer-io-lock.patch
```

   - 将 [`kernel/spi-mem-v11/`](../kernel/spi-mem-v11/) 的 SPI-MEM 只读保护、数据卷闸门与第二槽更新器接入内核构建，确保通过设备树 `/chosen/zte,package-rw-boot-token` 与块范围闸门限制写入区。
2. **构建设备树与内核**：
   - 以 [`kernel/zx279128s-z500-v11-periph.dts`](../kernel/zx279128s-z500-v11-periph.dts) 编译 `kernel.dtb`（按实际设备或局部管理规划设定 MAC 与引导令牌；注意设备树中的 `usb@9100000` 为 ZX279128S SoC 片上 DWC3 控制器节点，Z500 外壳未引出物理 USB 接口），将 [`kernel/z500-v11-periph.config`](../kernel/z500-v11-periph.config) 复制为 `.config`，在填入自建 `initramfs`（打包 [`kernel/early-init-v11/`](../kernel/early-init-v11/)、BusyBox、OpenWrt `25.12.6` 基础用户态与 [`userspace/maintenance/`](../userspace/maintenance/)）后使用 `ARCH=arm CROSS_COMPILE=arm-linux-gnueabi-` 编译 `zImage` + 追加 `uImage` 头与随内核编译模块（`mt76`、`ppp`、`usb/dwc3`、`gpio`/`leds`/`thermal`）。

## 3. 生成个人 `usign` 密钥并打包升级镜像

```sh
# 1) 在构建机生成个人 Ed25519 sysupgrade 密钥对（私钥严禁写入镜像或推送仓库）
usign -G -p sysupgrade.pub -s sysupgrade.key

# 将 sysupgrade.pub 放入设备端 /etc/z500/sysupgrade.pub 随系统打包
# 2) 使用离线工具打包并生成带 fwtool + usign 签名的升级包
python -B tools/z500_pack_sysupgrade.py --help
```

## 4. 设备端校验、升级与安全恢复

- **无害预检**（仅校验签名、板型、`usign` 与保护区布局，不擦写任何闪存块）：

```sh
sysupgrade -T /tmp/firmware.bin
```

- **板端自主升级**（自动封存 `z500-data`、在 `stage2` chroot 中写入 `spi0.0/slot2_image`、校验 `161` 个保护块后触发 `slot2_commit` 与 `reboot-now`）：

```sh
sysupgrade -v /tmp/firmware.bin
```

- **日常软重启与恢复出厂配置**：
  - 软重启前请使用 `z500-maintenance reboot`（先静默封存 `z500-data`，避免未封存掉电带来多余页回放）。
  - 如需清空用户叠加层配置，使用 `z500-firstboot -y && z500-maintenance reboot`；长按复位按键 5 秒以上亦会触发同一链路。
  - 若串口调试或测试修改了内核镜像，务必保留可回滚的第二槽原始读回备份与 UART / U-Boot 加载应急镜像的恢复路径。
