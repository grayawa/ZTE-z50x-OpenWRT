# Linux 6.18.55 源码参考

`zx279128s-z500-v5.dts` 和 `z500-v5.config` 对应已经验收的设备树和内核选项。DTS 中的 `02:5a:50:00:00:*` 是实验用本地分配 MAC。配置中的 initramfs 绝对路径已清空，以便选择本地构建材料。

| 目录 | 内容 |
| --- | --- |
| `platform/` | 当前候选使用的设备入口、时钟、以太网及 MDIO 参考源码，按 Linux 树中的路径组织。 |
| `spi-mem-ro/` | SPI-MEM 控制器和分区只读 MTD，覆盖 62 个根区块及两个配置块。 |
| `early-init/` | ARM 早期启动程序，在 `procd` 前选择配置副本并挂载只读下层和 tmpfs。 |
| `config-writer/` | 单块 RAM 配置更新器参考源码，编译时需要由实机来源生成的 `target_private.h`。 |

平台和以太网源码源自 Sanechips 的 OpenWrt 移植参考，并包含 Z500 实验所用的适配。基础 Linux 版本和 OpenWrt 参考见下方链接。此目录保存相关源文件和配置，整机镜像的构建还需要对应的完整内核树、确切的 Kbuild 集成和自备的 OpenWrt initramfs。[Linux 6.18.55](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/tag/?h=v6.18.55) · [Sanechips OpenWrt 固定参考](https://github.com/ghahramani/openwrt/tree/af14d28cf89f3925c8378f6bfcc13065ce8ac77c/target/linux/sanechips)

可以单独复现早期 init，使用 ARM GCC、GNU `as` 和 GNU `ld`。默认工具链前缀为 `arm-none-eabi-`。

```sh
make -C kernel/early-init
```

离线文件位于 `kernel/early-init/.build/init`。该目标不打包或安装整机固件。
