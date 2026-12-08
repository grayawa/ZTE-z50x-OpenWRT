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
- **Stage 2 配网监听地址**：`v1.0-rc2` 同时监听 **`192.168.5.1:8855`** 和 **`192.168.1.1:8855`**，刷机全程无需中途改电脑 IP。
- **配网完成后 OpenWrt 后台地址**：`http://192.168.1.1/`

因此推荐按下面两种方式之一配置电脑有线网卡：

- **方式 1（简单常用：配静态 `192.168.5.2/24` 或双 IP）**：
  - 将电脑有线网卡静态 IP 设为 **`192.168.5.2 / 255.255.255.0`** 即可直接完成 Stage 1 备份刷写和 Stage 2 自动配网；配网完成重启进入 OpenWrt 后，再把电脑网卡改回 **自动获取 IP（DHCP）**（或添加 `192.168.1.2/24`）访问 `http://192.168.1.1/`。
  - 如果一开始就同时给有线网卡添加 **`192.168.5.2/24`** 与 **`192.168.1.2/24`** 两个静态 IP（Windows 在 IPv4“高级”里添加；Linux 用 `sudo ip addr add 192.168.5.2/24 dev <网卡> && sudo ip addr add 192.168.1.2/24 dev <网卡>`），则连最后一步 LuCI 检查也可以自动通过。
- **方式 2（原厂处于 Bridge / AP 模式）**：
  1. 先把电脑有线网卡设为与当前原厂管理 IP 同网段的静态地址，命令里附加 `--telnet-host <原厂IP>` 完成 Stage 1 备份与刷写。
  2. 当路由器重启进入 Stage 2（`192.168.1.1:8855` + `192.168.5.1:8855`）时，确保电脑有线网卡上有 `192.168.1.2/24` 或 `192.168.5.2/24`，脚本会自动发现并完成配网。

### 3. 安装 Python 环境

在主机电脑安装 **Python 3.10 或更高版本**（`tools/z500_telnet_flash.py` 仅使用 Python 标准库，无需安装任何额外 `pip` 依赖）。

- Windows：确保 `python --version` 可用，且关闭或放行本地防火墙（Stage 1 备份需要路由器主动连接电脑的 UDP/TCP/HTTP 临时端口）。
- Linux / macOS：确保 `python3 --version` 可用。

### 4. 下载发布包与准备 MT76 无线固件

1. 前往 GitHub Releases 下载最新 **`v1.0-rc2`**：
   - <https://github.com/grayawa/ZTE-z50x-OpenWRT/releases/tag/v1.0-rc2>
   - 下载其中的 `z500-universal-telnet-flasher-v1.0-rc2.zip` 与 `SHA256SUMS.txt`。

2. 准备 3 个开源上游的 **MT76 无线芯片固件**（任选其一即可）：
   - **方案一（电脑同时有 Wi-Fi 或旁路可上外网）**：无需提前下载，刷机命令直接加 `--download-mt76-fw`，脚本会在连接 Telnet 之前自动从上游下载进内存。
   - **方案二（直连路由器后电脑完全断网）**：请提前在有网环境下下载以下 3 个文件，放入同一个本地文件夹（例如 `./mt76-fw/`），刷机时用 `--mt76-fw-dir ./mt76-fw`：
     - `mt7603_e2.bin`：<https://raw.githubusercontent.com/openwrt/mt76/master/firmware/mt7603_e2.bin>
     - `mt7663_n9_v3.bin`：<https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/mediatek/mt7663_n9_v3.bin>
     - `mt7663pr2h.bin`：<https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/mediatek/mt7663pr2h.bin>

---

## 三、四步完整刷机流程

> [!TIP]
> **`v1.0-rc2` 开箱即用改进**：默认 `--telnet-host` 已是 `192.168.5.1`、自动识别同目录 `z500-mtd-stage1.arm`、Stage 2 双监听 `192.168.1.1:8855` + `192.168.5.1:8855`，且已修复持久化 `/rom` 挂载（无误报 `initramfs` 警告）及 `/lib/upgrade/platform.sh`（LuCI 原生启用“刷写固件”按钮）。如果原厂是 Bridge/AP 模式或自定义 IP，额外传 `--telnet-host <实际IP>` 即可。

### 第一步：解压并校验文件完整性

#### Linux / macOS

```sh
unzip z500-universal-telnet-flasher-v1.0-rc2.zip
cd z500-universal-telnet-flasher-v1.0-rc2
sha256sum -c SHA256SUMS.txt
```

#### Windows（PowerShell）

```powershell
Expand-Archive .\z500-universal-telnet-flasher-v1.0-rc2.zip -DestinationPath .
Set-Location .\z500-universal-telnet-flasher-v1.0-rc2
Get-Content .\SHA256SUMS.txt
Get-FileHash * -Algorithm SHA256 | Format-Table Hash, @{N='Name';E={Split-Path $_.Path -Leaf}} -AutoSize
```

确认以下关键文件大小与 SHA-256 一致再继续：

| 文件名 | 大小 | SHA-256 |
| --- | --- | --- |
| `z500-universal-telnet-flasher-v1.0-rc2.zip` | `9,691,043 B` | `325ac2057f8b171a3a8dff2aca063fb5f0c9cdda4d766e6c1dab2f61510a9f6f` |
| `kernel.uImage` | `2,884,577 B` | `f5156edaaa1cb3b5b9a989201525e21392339042bae277c40f09554583cd4647` |
| `z500-rootfs-bundle.tar.gz` | `3,938,319 B` | `8c1b2debdebac720d6112dc6322a0a2675c6f0b1eb1ef193dc728e9dd3f6779c` |
| `z500-universal-r1-signed.bin` | `2,888,087 B` | `836ba75620df12ad955999685e9073c20a0f947fa9b821da71dffbd7be834943` |
| `z500-mtd-stage1.arm` | `17,004 B` | `96b85e7b091ba95f41c152c5b50825d44d5ebc48e353146661cc2c31c64cb830` |
| `z500_telnet_flash.py` | `29,021 B` | `348138b10cf5b69ea87cb6d9455ea39a5a38c99bf2e80dd0c5405d5f49bc8f04` |
| `sysupgrade.pub` | `104 B` | `0a6bdc7e3d8f3f95a4d7a4c538f9d9e8017b7eed76c4dc0276d9bdda735f5a23` |

---

### 第二步：无害预检（不擦写任何闪存）

先运行一次 `check`，检查目标机的闪存坏块、原厂 Slot 1 完整性以及块 `520–999` 状态（将 `<USER>` 和 `<PASS>` 替换为你的原厂 Telnet 账号密码；如果原厂管理地址不是 `192.168.5.1`，附加 `--telnet-host <原厂IP>`）：

```sh
# Linux / macOS
python3 z500_telnet_flash.py --telnet-user <USER> --telnet-pass <PASS> check

# Windows PowerShell
python .\z500_telnet_flash.py --telnet-user <USER> --telnet-pass <PASS> check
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
python3 z500_telnet_flash.py --telnet-user <USER> --telnet-pass <PASS> flash \
  --kernel kernel.uImage \
  --bundle z500-rootfs-bundle.tar.gz \
  --download-mt76-fw

# Windows PowerShell
python .\z500_telnet_flash.py --telnet-user <USER> --telnet-pass <PASS> flash `
  --kernel .\kernel.uImage `
  --bundle .\z500-rootfs-bundle.tar.gz `
  --download-mt76-fw
```

#### 场景 B：直连路由器无外网，使用提前下载好的 MT76 固件目录

```sh
# Linux / macOS
python3 z500_telnet_flash.py --telnet-user <USER> --telnet-pass <PASS> flash \
  --kernel kernel.uImage \
  --bundle z500-rootfs-bundle.tar.gz \
  --mt76-fw-dir ./mt76-fw

# Windows PowerShell
python .\z500_telnet_flash.py --telnet-user <USER> --telnet-pass <PASS> flash `
  --kernel .\kernel.uImage `
  --bundle .\z500-rootfs-bundle.tar.gz `
  --mt76-fw-dir .\mt76-fw
```

常用补充参数（按需组合添加到上面命令末尾）：
- `--allow-existing-data`：当预检返回 `"data_blank": false`，且你确认不需要保留块 `520–999` 旧数据时必须加上；脚本会调用 `wipe-data-hdr` 清除旧数据头并重格式化 `z500-data`。
- `--telnet-host <原厂IP>`：原厂管理地址不是 `192.168.5.1`（如 Bridge/AP 模式）时替换为此项（Stage 2 自动探测 `192.168.1.1:8855` 与 `192.168.5.1:8855`）。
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
   → `[stage2] Ready on 192.168.5.1: {'ready': True, ..., 'wifi_2g_chip': '0x7603', 'wifi_2g_mac_valid': True, 'wifi_5g_chip': '0x7663', 'wifi_5g_mac_valid': True}`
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
python3 z500_telnet_flash.py --telnet-user <USER> --telnet-pass <PASS> restore-stock
```

---

## 五、常见问题排查（FAQ）

1. **提示找不到 `z500-mtd-stage1.arm`**
   - 确保当前终端工作目录已 `cd` 到解压后的 `z500-universal-telnet-flasher-v1.0-rc2` 目录内（或显式传 `--stage1 z500-mtd-stage1.arm`）。
2. **Windows 下备份阶段卡在传输切片或超时**
   - 原厂 Linux `4.1.25` 需要反向连接主机电脑的 UDP（`tftp -p`）或 TCP（`nc`）端口，若被 Windows Defender 防火墙拦截会超时并退化到较慢的 `hexdump` 通道。请允许 Python 通过防火墙（专用/公用网络）或暂时关闭对应网卡防火墙后再运行。
3. **提示 `Failed to download ... mt7603_e2.bin` 等固件下载失败**
   - 当电脑只接了 Z500 LAN1 且没有其他上网出口时，无法使用 `--download-mt76-fw`。请改用前文“准备步骤”中的方案二，提前下好 3 个 `.bin` 放入目录并使用 `--mt76-fw-dir <目录>`。
4. **提示 `Blocks 520..999 are not blank; pass --allow-existing-data to overwrite`**
   - 目标机此前写入过 `520–999` 块区间数据（例如原厂残留或之前曾测试刷写过）。确认这些旧数据无需保留后，在 `flash` 命令末尾加上 `--allow-existing-data` 即可。
5. **Stage 1 重启后一直卡在 `Waiting for OpenWrt Stage-2 provisioner`**
   - 若你从非默认网段（如 Bridge/AP 模式）发起 Stage 1，请确保电脑有线网卡配置有 `192.168.1.2/24` 或 `192.168.5.2/24` 以接管 Stage 2（不要依赖主路由 DHCP）。若不小心错过等待超时，无需重传 backup，只需要配好对应静态 IP 直连 LAN1、重启路由（仍停留在 Stage 2）或携带 `--use-existing-backup` 重试即可。
6. **刷写中途万一断电怎么办？**
   - 只要处于 **Stage 1** 写 `kernel.uImage` 期间断电（尚未提交块 `383`），重启会自动回到原厂 Slot 1；若在 **Stage 2** 写入根文件期间断电，因为 `z500-data` 未封存且首次建卷未完成，重启后会重新停留在 Stage 2 配网状态（`192.168.1.1:8855`），使用 `--use-existing-backup` 重新配网或直接上电恢复即可。
