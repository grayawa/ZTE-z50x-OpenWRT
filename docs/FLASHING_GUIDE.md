# 中兴 ZTE ZXHN Z500 新手向 OpenWrt 25.12.6 刷机指南

本指南面向普通用户，手把手带你在 **不拆机、不焊接** 的前提下，通过原厂 **root Telnet** 一键将 ZTE ZXHN Z500 刷入 **OpenWrt 25.12.6（Linux 6.18.55）**，并全程保留原厂 Slot 1 与完整分区备份，随时可一键无损退回原厂固件。

> [!NOTE]
> 如果你更关心底层分区原理、Stage-1/Stage-2 机制或真机实测证据链，请参阅架构向说明 [Telnet 一键刷机与回退指南（Universal V11）](TELNET_ONECLICK_FLASH.md)；如果你希望自行从源码构建内核，请参阅 [构建、签名打包与刷机说明](FLASHING_AND_BUILD.md)。

---

## 一、安全机制与适用前提

- **适用设备**：ZTE ZXHN Z500（ZX279128S 双核 ARMv7 + MT7603E 2.4 GHz + MT7613BE 5 GHz）。
- **必须具备的前提**：路由器当前运行原厂系统（Linux `4.1.25`），且已开启 **root Telnet** 权限。
- **双槽安全隔离（刷机过程几乎零变砖风险）**：
  - 刷写脚本仅操作 **Slot 2**，**原厂 Slot 1 及其版本头全程只读不改**。
  - Stage 1 写入新内核前，会先擦除 Slot 2 激活标记块 `383`，写完主内核并逐字节回读校验无误后最后提交块 `383`；若中间发生任何断电或校验失败，断电重启仍会自动回到原厂 Slot 1。
- **强制先备份原厂全部分区**：`flash` 模式默认在任何擦写操作前自动导出原厂 `mtd1..mtd5` 与 Slot 1/2 内核及版本头（共 8 个切片）并做 SHA-256 校验，保存为 `backup-manifest.json`。
- **一机一密动态校准**：发布包内不含任何实机校准数据、私钥、MAC 或闭源 Wi-Fi 固件二进制。OpenWrt 启动后会直接从本机只读分区动态读取你这台路由器的出厂有线 MAC（`z500-tag-ro`）及 2.4G/5G 无线校准 EEPROM 与无线 MAC（`z500-wifi-ro`）。

---

## 二、刷机前准备

### 1. 硬件连接与注意事项

1. 用一根网线直连电脑网口和 Z500 背面的 **LAN1** 口；其余网口（包括 WAN 口）建议暂时拔掉，避免多网段或主路由 DHCP 干扰。
2. 刷机全程（约 3~5 分钟）请保持路由器与电脑供电稳定，**切勿手动断电**。

### 2. 电脑网卡 IP 配置

ZTE ZXHN Z500 在 **刷机前（原厂系统）** 与 **刷机后（OpenWrt）** 的默认网段不同：
- **原厂路由模式默认管理地址**：`192.168.5.1`
- **OpenWrt Stage 2 配网与默认 LuCI 后台地址**：`192.168.1.1`

因此推荐按下面两种方式之一配置电脑有线网卡：

- **方式 1（最省心：给电脑有线网卡同时绑定双网段静态 IP）**：
  - 同时添加 **`192.168.5.2 / 255.255.255.0`**（用于 Stage 1 连原厂 Telnet `192.168.5.1`）和 **`192.168.1.2 / 255.255.255.0`**（用于 Stage 2 自动连接 `192.168.1.1:8855`），全程无需中途改 IP：
    - Windows：控制面板 → 网络和共享中心 → 以太网属性 → IPv4 → 使用下面的 IP（填 `192.168.5.2` / `255.255.255.0`）→ 点“高级” → IP 地址栏“添加” `192.168.1.2` / `255.255.255.0`。
    - Linux：`sudo ip addr add 192.168.5.2/24 dev <网卡> && sudo ip addr add 192.168.1.2/24 dev <网卡>`
- **方式 2（单 IP 途中切换 / 或原厂处于 Bridge/AP 模式）**：
  1. 先把电脑有线网卡设为与原厂管理 IP 同网段的静态地址（默认原厂为 `192.168.5.2 / 255.255.255.0`；若处于 Bridge/AP 模式则设为与对应原厂 IP 同网段，并传 `--telnet-host <原厂IP>`）执行 Stage 1 备份与刷写。
  2. 当 Stage 1 刷写完成、路由器重启进入 **Stage 2 配网模式** 时，路由器会在 `lan1`/`lan2`（`br-lan`）固定监听 **`192.168.1.1:8855`**。此时在脚本等待 Stage 2 期间立即把电脑静态 IP 改设（或保留为）**`192.168.1.2 / 255.255.255.0`**，脚本即可自动连接 `192.168.1.1:8855` 完成后续配网。

### 3. 安装 Python 环境

在主机电脑安装 **Python 3.10 或更高版本**（`tools/z500_telnet_flash.py` 仅使用 Python 标准库，无需安装任何额外 `pip` 依赖）。

- Windows：确保 `python --version` 可用，且关闭或放行本地防火墙（Stage 1 备份需要路由器主动连接电脑的 UDP/TCP/HTTP 临时端口）。
- Linux / macOS：确保 `python3 --version` 可用。

### 4. 下载发布包与准备 MT76 无线固件

1. 前往 GitHub Releases 下载 **`v1.0-rc1`**：
   - <https://github.com/grayawa/ZTE-z50x-OpenWRT/releases/tag/v1.0-rc1>
   - 下载其中的 `z500-universal-telnet-flasher-v1.0-rc1.zip` 与 `SHA256SUMS.txt`。

2. 准备 3 个开源上游的 **MT76 无线芯片固件**（任选其一即可）：
   - **方案一（电脑同时有 Wi-Fi 或旁路可上外网）**：无需提前下载，刷机命令直接加 `--download-mt76-fw`，脚本会在连接 Telnet 之前自动从上游下载进内存。
   - **方案二（直连路由器后电脑完全断网）**：请提前在有网环境下下载以下 3 个文件，放入同一个本地文件夹（例如 `./mt76-fw/`），刷机时用 `--mt76-fw-dir ./mt76-fw`：
     - `mt7603_e2.bin`：<https://raw.githubusercontent.com/openwrt/mt76/master/firmware/mt7603_e2.bin>
     - `mt7663_n9_v3.bin`：<https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/mediatek/mt7663_n9_v3.bin>
     - `mt7663pr2h.bin`：<https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/mediatek/mt7663pr2h.bin>

---

## 三、四步完整刷机流程

> [!IMPORTANT]
> 已发布的 `z500-universal-telnet-flasher-v1.0-rc1.zip` 内，脚本默认 `--telnet-host` 为 `192.168.1.1` 且默认寻找上级目录的 `z500-mtd-stage1.arm`。**因此使用 `v1.0-rc1.zip` 时，以下所有命令请保留 `--telnet-host 192.168.5.1 --stage1 z500-mtd-stage1.arm`**（仓库最新 `tools/z500_telnet_flash.py` 已将默认地址改为 `192.168.5.1` 并优先查找同目录 `z500-mtd-stage1.arm`）。如果你的原厂是 Bridge/AP 模式或其他 IP，请将 `192.168.5.1` 替换为实际 IP。

### 第一步：解压并校验文件完整性

#### Linux / macOS

```sh
unzip z500-universal-telnet-flasher-v1.0-rc1.zip
cd z500-universal-telnet-flasher-v1.0-rc1
sha256sum -c SHA256SUMS.txt
```

#### Windows（PowerShell）

```powershell
Expand-Archive .\z500-universal-telnet-flasher-v1.0-rc1.zip -DestinationPath .
Set-Location .\z500-universal-telnet-flasher-v1.0-rc1
Get-Content .\SHA256SUMS.txt
Get-FileHash * -Algorithm SHA256 | Format-Table Hash, @{N='Name';E={Split-Path $_.Path -Leaf}} -AutoSize
```

确认以下关键文件大小与 SHA-256 一致再继续：

| 文件名 | 大小 | SHA-256 |
| --- | --- | --- |
| `z500-universal-telnet-flasher-v1.0-rc1.zip` | `9,690,311 B` | `931932fb071dcebc3736a1a91d60c1715cf482252f33174fb1d7f129f3e545ef` |
| `kernel.uImage` | `2,884,361 B` | `489de213eb76dd498495890af9481ea2ef060e50a357b4610892eb0c76774738` |
| `z500-rootfs-bundle.tar.gz` | `3,938,162 B` | `737ef0f5a197fd52655ba32657e403a5ca9c09ec30c1c0c4ae771b8765ef05b1` |
| `z500-universal-r1-signed.bin` | `2,888,087 B` | `3db188cf46ac639a2d0858142d30ca75ba2e8ad14cf9c0d8676abbc94a5185d9` |
| `z500-mtd-stage1.arm` | `17,004 B` | `96b85e7b091ba95f41c152c5b50825d44d5ebc48e353146661cc2c31c64cb830` |
| `z500_telnet_flash.py` | `28,585 B` | `cbc188542187f16242e28297ae72dc501972b8d6e06cc2c9d63eeebd134732c5` |
| `sysupgrade.pub` | `104 B` | `0a6bdc7e3d8f3f95a4d7a4c538f9d9e8017b7eed76c4dc0276d9bdda735f5a23` |

---

### 第二步：无害预检（不擦写任何闪存）

先运行一次 `check`，检查目标机的闪存坏块、原厂 Slot 1 完整性以及块 `520–999` 状态（将 `<USER>` 和 `<PASS>` 替换为你的原厂 Telnet 账号密码；如果原厂管理地址不是 `192.168.5.1`，修改 `--telnet-host`）：

```sh
# Linux / macOS
python3 z500_telnet_flash.py --telnet-host 192.168.5.1 --stage1 z500-mtd-stage1.arm --telnet-user <USER> --telnet-pass <PASS> check

# Windows PowerShell
python .\z500_telnet_flash.py --telnet-host 192.168.5.1 --stage1 .\z500-mtd-stage1.arm --telnet-user <USER> --telnet-pass <PASS> check
```

正常会打印类似如下 JSON：

```json
{
  "geometry": { "size": 134217728, "erasesize": 131072, "writesize": 2048, "oobsize": 64 },
  "total_bad": 0,
  "crit_bad": 0,
  "slot1_bad": 0,
  "slot2_bad": 0,
  "data_bad": 0,
  "slot1": { "valid": true, "seq": 2 },
  "slot2": { "valid": false, "blank": true, "seq": 0 },
  "data_blank": true
}
```

请重点核对 3 项结果：
1. `crit_bad == 0`、`slot1_bad == 0`、`slot2_bad == 0`（关键引导区和双槽无坏块）。
2. `"slot1": { "valid": true, ... }`（原厂 Slot 1 完整可退，脚本才会允许继续）。
3. 观察 `data_blank`：
   - 若为 `true`，说明块 `520–999` 为空白区，正常刷写即可；
   - 若为 `false`（部分机器原厂残留了数据或之前刷过），后续 `flash` 命令需要额外附加 `--allow-existing-data` 才允许清零并初始化 OpenWrt 的 `60 MiB` `z500-data` 分区。

---

### 第三步：一键备份并刷写 OpenWrt 25.12.6

确认预检无误后，执行一键刷写（以下命令任选其一，请根据自己网络条件选择在线或离线 MT76 固件方式）：

#### 场景 A：电脑可联网，自动下载 MT76 固件（推荐）

```sh
# Linux / macOS
python3 z500_telnet_flash.py --telnet-host 192.168.5.1 --stage1 z500-mtd-stage1.arm --telnet-user <USER> --telnet-pass <PASS> flash \
  --kernel kernel.uImage \
  --bundle z500-rootfs-bundle.tar.gz \
  --download-mt76-fw

# Windows PowerShell
python .\z500_telnet_flash.py --telnet-host 192.168.5.1 --stage1 .\z500-mtd-stage1.arm --telnet-user <USER> --telnet-pass <PASS> flash `
  --kernel .\kernel.uImage `
  --bundle .\z500-rootfs-bundle.tar.gz `
  --download-mt76-fw
```

#### 场景 B：直连路由器无外网，使用提前下载好的 MT76 固件目录

```sh
# Linux / macOS
python3 z500_telnet_flash.py --telnet-host 192.168.5.1 --stage1 z500-mtd-stage1.arm --telnet-user <USER> --telnet-pass <PASS> flash \
  --kernel kernel.uImage \
  --bundle z500-rootfs-bundle.tar.gz \
  --mt76-fw-dir ./mt76-fw

# Windows PowerShell
python .\z500_telnet_flash.py --telnet-host 192.168.5.1 --stage1 .\z500-mtd-stage1.arm --telnet-user <USER> --telnet-pass <PASS> flash `
  --kernel .\kernel.uImage `
  --bundle .\z500-rootfs-bundle.tar.gz `
  --mt76-fw-dir .\mt76-fw
```

常用补充参数（按需组合添加到上面命令末尾）：
- `--allow-existing-data`：当预检返回 `"data_blank": false`，且你确认不需要保留块 `520–999` 旧数据时必须加上；脚本会调用 `wipe-data-hdr` 清除旧数据头并重格式化 `z500-data`。
- `--telnet-host <原厂IP>`：原厂管理地址不是 `192.168.5.1`（如 Bridge/AP 模式）时替换为此项（Stage 2 仍默认连接 `192.168.1.1:8855`）。
- `--backup-dir ./my-z500-backup`：指定原厂全部分区备份保存目录（默认自动生成 `z500-backup-<时间戳>`）。
- `--use-existing-backup ./my-z500-backup`：若前一步已完整跑过备份，想跳过重复传输直接重刷时可传入该目录，脚本会重新逐片校验 SHA-256 后继续刷写。

#### 刷机过程预期输出示例

脚本全自动执行，依次会出现以下关键阶段输出，请耐心等待约 2~4 分钟不要中断：

1. **自动全量备份原厂 8 个切片**：
   `[backup] mtd1_bootloader.bin: 1048576 B sha256=...` 直到 `slot2_ver_blk383.bin`，并生成 `backup-manifest.json`。
2. **Stage 1 写入内核并重启**：
   `[stage1] Uploading kernel.uImage...` → `[stage1] Flashing Slot 2 (256..283 + 383 last)...` → `[stage1] OK seq=3 pages=1409`（如带 `--allow-existing-data` 会看到 `Wiping stale z500-data UBI probe header`）→ 路由器自动重启。
3. **Stage 2 配网落盘并再次重启**：
   `[stage2] Waiting for OpenWrt Stage-2 provisioner on http://192.168.1.1:8855...`
   → `[stage2] Ready: {'ready': True, ..., 'wifi_2g_chip': '0x7603', 'wifi_2g_mac_valid': True, 'wifi_5g_chip': '0x7663', 'wifi_5g_mac_valid': True}`
   → `[stage2] MT76 firmware staged.`
   → `[stage2] Provisioned & rebooting: {'ok': True}`
4. **刷机完成**：
   `[done] OpenWrt LuCI HTTP 200 ready at http://192.168.1.1/`

---

### 第四步：首次进入 OpenWrt 并基础配置

1. **登录 LuCI 管理后台**：
   - 将电脑有线网卡改回 **自动获取 IP（DHCP）**，或继续保持 `192.168.1.2/24`。
   - 浏览器打开 `http://192.168.1.1/`（也可通过 `ssh root@192.168.1.1` 登录），默认用户名 `root`，**密码为空**。
2. **首要安全配置**：进入 **系统 → 管理权（System → Administration）** 立即设置 `root` 管理员与 SSH 登录密码。
3. **配置上网（WAN / PPPoE）**：
   - 将光猫网线插入 Z500 背面 **WAN** 口。
   - 在 **网络 → 接口（Network → Interfaces）** 中按实际宽带类型将 `wan` 设为 DHCP 客户端或 PPPoE 拨号。
4. **配置双频无线 Wi-Fi（硬件边界提醒）**：
   - 在 **网络 → 无线（Network → Wireless）** 中为 `radio0`（2.4 GHz MT7603E）与 `radio1`（5 GHz MT7613BE）设置 SSID、加密方式（支持 WPA2/WPA3-SAE 混合）及国家代码 `CN`，然后启用无线接口。
   - **已知硬件边界**：实测 `radio1`（5 GHz / `mt7663_n9_v3.bin`）受限于固件上限仅支持 **1 个 AP VIF（`max_ap=1`）**，请勿在 5 GHz 上同时开启多个访客/多 SSID；如需多 SSID 或终端隔离，请在 2.4 GHz `radio0` 上配置（实测支持 `max_ap=3`）。

> [!TIP]
> **请务必妥善离线保存好第三步生成的原厂备份目录**（内含 `mtd1..mtd5`、`slot1/slot2` 与 `backup-manifest.json`），其中 `mtd2_tag.bin` 与 `mtd3_wifi.bin` 包含你这台设备唯一的出厂 MAC 与无线校准 EEPROM。

---

## 四、日常运维、固件升级与一键回退原厂

### 1. 日常软重启

在需要通过命令重启路由器时，推荐执行：

```sh
z500-maintenance reboot
```

该命令会先通过 `z500-data-quiesce` 静默封存 `z500-data` UBIFS 数据卷再复位，减少异常页回放（正常直接断电亦有未封存冷断电自愈机制）。

### 2. 日后升级 OpenWrt 版本（`sysupgrade`）

后续更新同类 OpenWrt 固件（例如官方发布包内的 `z500-universal-r1-signed.bin`），不需要再连接 Telnet，直接在 OpenWrt 内完成全部校验与写盘：

- **图形界面**：在 LuCI **系统 → 备份与升级** 页面上传签名固件包。
- **命令行预检与升级**（先 `sysupgrade -T` 只读校验 Ed25519 签名、板型与布局，确认 exit `0` 后再正式刷写）：

```sh
sysupgrade -T /tmp/z500-universal-r1-signed.bin
sysupgrade -v /tmp/z500-universal-r1-signed.bin
```

### 3. 恢复 OpenWrt 出厂配置

- **命令行清空叠加层配置**：`z500-firstboot -y && z500-maintenance reboot`
- **物理按键**：通电启动完成后，长按机身背面 **Reset** 按键 **5 秒以上**，系统会自动清空用户配置并重启。

### 4. 一键回退原厂固件

因为原厂 Slot 1 始终保留且未被覆盖，随时可通过任一方式切回原厂系统：

- **在 OpenWrt SSH 或串口下（推荐）**：

```sh
z500-restore-stock
```

脚本会通过内核安全接口验证 Slot 1 与目标块范围后擦除 Slot 2 版本头块 `383` 并自动重启回到原厂 Linux `4.1.25`。

- **在原厂 Telnet 下（如果曾切回原厂但想清理 Slot 2 标记）**：

```sh
python3 z500_telnet_flash.py --telnet-host 192.168.5.1 --stage1 z500-mtd-stage1.arm --telnet-user <USER> --telnet-pass <PASS> restore-stock
```

---

## 五、常见问题排查（FAQ）

1. **提示找不到 `z500-mtd-stage1.arm`**
   - 检查是否漏掉了参数 `--stage1 z500-mtd-stage1.arm`，以及当前终端工作目录是否已 `cd` 到解压后的 `z500-universal-telnet-flasher-v1.0-rc1` 目录内。
2. **Windows 下备份阶段卡在传输切片或超时**
   - 原厂 Linux `4.1.25` 需要反向连接主机电脑的 UDP（`tftp -p`）或 TCP（`nc`）端口，若被 Windows Defender 防火墙拦截会超时并退化到较慢的 `hexdump` 通道。请允许 Python 通过防火墙（专用/公用网络）或暂时关闭对应网卡防火墙后再运行。
3. **提示 `Failed to download ... mt7603_e2.bin` 等固件下载失败**
   - 当电脑只接了 Z500 LAN1 且没有其他上网出口时，无法使用 `--download-mt76-fw`。请改用前文“准备步骤”中的方案二，提前下好 3 个 `.bin` 放入目录并使用 `--mt76-fw-dir <目录>`。
4. **提示 `Blocks 520..999 are not blank; pass --allow-existing-data to overwrite`**
   - 目标机此前写入过 `520–999` 块区间数据（例如原厂残留或之前曾测试刷写过）。确认这些旧数据无需保留后，在 `flash` 命令末尾加上 `--allow-existing-data` 即可。
5. **Stage 1 重启后一直卡在 `Waiting for OpenWrt Stage-2 provisioner on http://192.168.1.1:8855`**
   - 原厂管理 IP 默认是 `192.168.5.1`（或 Bridge/AP 网段），而 **Stage 2 初始化配网强制把路由器 `lan1`/`lan2` 设在 `192.168.1.1/24`**。如果电脑只配置了 `192.168.5.2/24`（未同时加 `192.168.1.2/24`），重启后就会跨网段连不上 `192.168.1.1:8855`。请给电脑有线网卡添加 `192.168.1.2/24`（不要依赖主路由 DHCP）。若不小心错过等待超时，无需重传 backup，只需要配好 `192.168.1.2/24` 直连 LAN1、重启路由（仍停留在 Stage 2）或携带 `--use-existing-backup` 重试即可。
6. **刷写中途万一断电怎么办？**
   - 只要处于 **Stage 1** 写 `kernel.uImage` 期间断电（尚未提交块 `383`），重启会自动回到原厂 Slot 1；若在 **Stage 2** 写入根文件期间断电，因为 `z500-data` 未封存且首次建卷未完成，重启后会重新停留在 Stage 2 配网状态（`192.168.1.1:8855`），使用 `--use-existing-backup` 重新配网或直接上电恢复即可。
