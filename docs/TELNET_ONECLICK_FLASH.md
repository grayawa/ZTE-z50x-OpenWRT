# ZTE ZXHN Z500 Telnet 一键刷机与回退指南（Universal V11）

> [!TIP]
> **普通用户步骤式教程**请直接阅读 **[新手向一键刷机指南](FLASHING_GUIDE.md)**（含 Windows/Linux 命令、MT76 固件准备、首次配网及 FAQ）。本页侧重两阶段安全架构、原厂兼容性细节、产物清单与实测矩阵。

本指南说明如何在已获取 **原厂 Linux 4.1.25 root Telnet** 的任意一台 ZTE ZXHN Z500 上，使用 [`tools/z500_telnet_flash.py`](../tools/z500_telnet_flash.py) 安全刷入 OpenWrt `25.12.6`（Linux `6.18.55`），并保留原厂 Slot 1 随时一键回退。

> [!IMPORTANT]
> **每台设备独立的校准与 MAC**：通用内核通过只读分区 `z500-wifi-ro`（块 `16–23`、`mediatek,mtd-eeprom`）动态加载目标机本身的 MT7603E / MT7663 校准 EEPROM 与无线 MAC，通过 `z500-tag-ro`（块 `8–15`）与 `z500-firstboot` 读取出厂有线 MAC；发布包内不包含任何实机 EEPROM、私钥、预置 SSH 密钥或专有 MT76 固件二进制。

## 1. 准备条件

- **路由器**：ZTE ZXHN Z500，运行原厂固件且已开启 **root Telnet**（原厂路由模式默认管理地址通常为 `192.168.5.1`；若处于 Bridge / AP 模式或其他网段，可传 `--telnet-host <实际IP>`）。
- **连接**：电脑网线直连路由器 **LAN1**（建议同时为有线网卡配置 `192.168.5.2/24` 与 `192.168.1.2/24` 双静态 IP，或 Stage 1 完成后切至 `192.168.1.2/24` 接管 Stage 2 `192.168.1.1:8855`；若使用已发布的 `v1.0-rc1.zip` 请显式传 `--telnet-host 192.168.5.1 --stage1 z500-mtd-stage1.arm`）。
- **主机环境**：Python `3.10+`（[`tools/z500_telnet_flash.py`](../tools/z500_telnet_flash.py) 仅使用 Python 标准库，无第三方依赖）。
- **Release 载荷**：下载发布归档 `z500-universal-telnet-flasher-v1.0-rc1.zip` 并解压，校验 `SHA256SUMS.txt`，内含：
  - `z500_telnet_flash.py`（`28,585 B`，`cbc188542187f16242e28297ae72dc501972b8d6e06cc2c9d63eeebd134732c5`）
  - `z500-mtd-stage1.arm`（`17,004 B`，`96b85e7b091ba95f41c152c5b50825d44d5ebc48e353146661cc2c31c64cb830`，免 libc 静态 ARMv7 ELF，运行于原厂 Linux 4.1.25 `/dev/mtd0`）
  - `kernel.uImage`（`2,884,361 B`，`489de213eb76dd498495890af9481ea2ef060e50a357b4610892eb0c76774738`，`Z500 OPENWRT UNIVERSAL`，含 Linux `6.18.55` 内核与 Stage-2 initramfs）
  - `z500-universal-r1-signed.bin`（`2,888,087 B`，`3db188cf46ac639a2d0858142d30ca75ba2e8ad14cf9c0d8676abbc94a5185d9`，Ed25519 签名包，供后续 OpenWrt 内 `sysupgrade` 使用）
  - `z500-rootfs-bundle.tar.gz`（`3,938,162 B`，`737ef0f5a197fd52655ba32657e403a5ca9c09ec30c1c0c4ae771b8765ef05b1`，OpenWrt `25.12.6` 用户态 rootfs 与 `192.168.1.1` 标准配置）
  - `sysupgrade.pub`（`104 B`，`0a6bdc7e3d8f3f95a4d7a4c538f9d9e8017b7eed76c4dc0276d9bdda735f5a23`，Ed25519 公钥）
  - 完整归档 `z500-universal-telnet-flasher-v1.0-rc1.zip`：`9,690,311 B`，`931932fb071dcebc3736a1a91d60c1715cf482252f33174fb1d7f129f3e545ef`
- **MT76 无线固件**：
  - 主机可联网时附加 `--download-mt76-fw` 自动从上游拉取；
  - 离线场景可通过 `--mt76-fw-dir <目录>` 提供 `mt7603_e2.bin`、`mt7663_n9_v3.bin` 与 `mt7663pr2h.bin`。

## 2. 两阶段安全刷写架构

1. **只读备份与预检（Stage 1 预检）**
   - 停用原厂 `syn_version` 守护进程以防止写过程冲突；
   - 自动转储 `mtd1`（Bootloader）、`mtd2`（tag）、`mtd3`（wifi）、`mtd4`（usercfg）、`mtd5`（defcfg）、Slot 1 版本块 `183`、原 Slot 2 内核 `256–283` 及版本块 `383` 并做 SHA-256 校验，生成 `backup-manifest.json`；
   - 检查关键坏块、Slot 1 uImage + 164B 版本头完整性及块 `520–999` 清洁度。
2. **仅刷写 Slot 2，保持原厂 Slot 1 不动（Stage 1）**
   - 先擦除 Slot 2 版本块 `383`（确保任何中途掉电均回退原厂 Slot 1），再写入核验后的 `kernel.uImage` 至块 `256–283`，逐字节回读校验无误后最后写入块 `383`（`seq = max(seq1, seq2) + 1`）。
   - **通用分区隔离**：Universal 仅使用 Slot 2（块 `256–283`、`383`）与 `z500-data`（块 `520–999`），完全避开块 `384–519`（与原厂 `mtd7` `256–455` / `syn_version` 覆盖区零冲突）。
   - 若指定 `--allow-existing-data`，Stage 1 在重启前通过 `wipe-data-hdr` 擦除块 `520–535` 旧数据头。
3. **初次引导配网与持久化挂载（Stage 2）**
   - U-Boot 选定 Slot 2 冷启动通用内核。当检测到 `z500-data`（块 `520–999`，`60 MiB`）尚未建立通用 UBIFS 卷时，Stage-2 进入最小配网模式（通过 `/sbin/ip` 创建 `br-lan` 绑定 `lan1`/`lan2` 并配置 `192.168.1.1/24`，启动 HTTP `/status`、`/mt76-fw`、`/provision` 在端口 `8855`）；
   - 主机上传 MT76 固件（写入 `/lib/firmware/mt7603_e2.bin` 与 `/lib/firmware/mediatek/{mt7663_n9_v3.bin,mt7663pr2h.bin}`）和 `z500-rootfs-bundle.tar.gz`，路由器格式化 UBIFS、提取根叠加层、封存卷并硬件重启进入完整 OpenWrt `25.12.6`（`http://192.168.1.1/`，默认 `root` 空密码）。

### 原厂 Linux 4.1.25 实机兼容性要点（已验证）

- **BusyBox 1.17.2 无 `nc`/`dd`/`base64`/`sha256sum`**：备份切片回传按 RFC 1350 UDP `tftp -p` 优先、TCP `nc` 次选、纯 `hexdump -s -n` 兜底三级自动切换；文件校验由静态 `z500-mtd-stage1` 完成。
- **Linux 4.1 `mtdchar` `fsync(-EINVAL)`**：原厂内核字符设备 `/dev/mtd0` 对 `fsync()` 返回 `-EINVAL`，Stage 1 对版本页提交改为全页/全块回读逐字节核验而非依赖 `fsync` 返回值。
- **原厂默认地址与 Bridge / AP 模式**：原厂路由模式默认地址为 `192.168.5.1`，而 OpenWrt Stage 2 配网与默认后台固定在 `lan1`/`lan2` 的 `192.168.1.1`（端口 `8855`/`80`）；原厂若为非默认网段或桥接模式，传 `--telnet-host <实际IP>` 完成 Stage 1 后切换/保留 `192.168.1.2/24` 即可接入 Stage 2。

## 3. 使用命令

```sh
# 1) 仅做几何、坏块与 Slot 1 完整性预检（不写入）
python3 z500_telnet_flash.py --telnet-user <USER> --telnet-pass <PASS> check

# 2) 仅导出完整原厂分区与双版本头备份
python3 z500_telnet_flash.py --telnet-user <USER> --telnet-pass <PASS> backup --backup-dir ./z500-backup

# 3) 一键完整刷写 OpenWrt 25.12.6（会自动先做 backup）
python3 z500_telnet_flash.py --telnet-user <USER> --telnet-pass <PASS> flash \
  --kernel kernel.uImage \
  --bundle z500-rootfs-bundle.tar.gz \
  --download-mt76-fw
```

若目标机此前写入过块 `520–999` 数据，确认无需保留后可额外附加 `--allow-existing-data`；若已有校验通过的备份目录，可传 `--use-existing-backup <目录>`。

## 4. 一键回退原厂与后续升级

- **在 OpenWrt 内回退原厂 Slot 1**：SSH 或串口执行 [`z500-restore-stock`](../userspace/universal/z500-restore-stock.uc)（通过内核 `spi0.0/slot2_invalidate` 接口校验合法后擦除块 `383` 并重启回原厂 Slot 1）。
- **在原厂 Telnet 下擦除 Slot 2**：执行 `python3 z500_telnet_flash.py --telnet-user <USER> --telnet-pass <PASS> restore-stock`。
- **OpenWrt 日常版本升级**：直接在 LuCI 或 SSH 运行 `/sbin/sysupgrade -v z500-universal-r1-signed.bin`（验签公钥 [`etc/z500-universal-sysupgrade.pub`](../etc/z500-universal-sysupgrade.pub)）。

## 5. 验证矩阵（实测证据边界）

| 验证项 | 级别 | 结论与要点 |
| --- | --- | --- |
| `v11-universal-r1` 内核实机 RAM `kexec`（UART 串口，`NAND_writes=0`） | **OBSERVED**（真机实测） | 双核 `cpu/online=0-1`、`L2C: serializing device reads`、3 个只读 MTD（`z500-tag-ro`、`z500-wifi-ro`、`z500-data` `flags=0x0`）、片上热传感器、`mt7603e` + `mt7615e` 从 `z500-wifi-ro` 动态读取校准与合法单播 `phy0`/`phy1` MAC、零 `Oops`/`WARNING` 并干净重启回 NAND Seq 28 |
| `z500-mtd-stage1.arm` 与 `provision-httpd.arm` Cortex-A9 ABI 实机验证 | **OBSERVED**（真机实测） | 在真机 `/tmp` 验证免 libc ARM `svc 0` 文件读写/SHA-256 自校验及 `127.0.0.1:8855` HTTP `/status` 200 JSON 响应（`NAND_writes=0`） |
| Stage-1 `z500-mtd-stage1-mock` 128 MiB NAND 写入/坏块/回退模型 | **OFFLINE-MODEL**（离线模型） | 覆盖 `info`/`dump`/`flash-slot2`（先清 383 后写 `256–283` 最后提交 383）、坏块 `260`/`383` 拒绝、Slot 1 损坏与 SHA 错配拒绝、`restore-stock` 擦 383 后按 `ver1` 重建 `ver2` 重刷 |
| `tools/z500_telnet_flash.py` 与 Stage-2/Transfer 测试 | **OFFLINE-MODEL**（离线模拟） | [`tests/test_z500_telnet_flash.py`](../tests/test_z500_telnet_flash.py) 对接本地 RFC 854 Telnet + Stage-2 HTTP (`8855`) + LuCI HTTP 服务器验证 `check`/`backup`/`flash`/`--mt76-fw-dir`/`--use-existing-backup`/`--allow-existing-data`/`restore-stock` 与 `tftp -p`/`nc`/`hexdump` 传输 |
| `v11-universal-r1` initramfs QEMU 启动与根文件审计 | **OFFLINE-MODEL**（QEMU / 静态检查） | 验证 `init.universal` `overlayfs` + `procd` PID 1、零 `missing_libs`、`z500-mac80211.sh` 绑定 `br-lan`、零残留密钥/开发 IP/专有二进制 |
| 原厂 Linux 4.1.25 实机全链路 `/dev/mtd0` → Stage 2 → 回退冷启动闭环 | **OBSERVED**（真机实测） | 真机从原厂 Linux `4.1.25` 启动：`z500_telnet_flash.py flash` 完成 `mtd1..mtd5` + 双版本块 8 切片 SHA-256 备份、`[stage1] OK seq=3 pages=1409`、`wipe-data-hdr`（`520–535`）、Stage-2 `/status`（`wifi_2g_chip=0x7603`、`wifi_5g_chip=0x7663`、双有效工厂 MAC）+ `/mt76-fw` + `/provision` → 冷启 OpenWrt `25.12.6`（`v11-universal-r1`、LuCI HTTP 200、`cpu/online=0-1`、`data_state` `writable=1, active=1, error=0`、5 个合法动态出厂 MAC、片上温度有效、`L2C: serializing device reads`、`/sbin/sysupgrade -T` exit 0）→ `/usr/sbin/z500-restore-stock -y`（`Z500_RESTORE_STOCK_OK`）干净回退原厂 Linux `4.1.25` Slot 1 |
