# ZTE Z50x OpenWrt 移植

面向中兴 ZXHN Z500（ZX279128S）的最小 OpenWrt 移植。当前实机从 NAND 第二槽自主启动 Linux 6.18.55，支持有线 DNS、LAN 到 WAN 的软件 NAT，以及断电后自动加载配置的 A/B 存储。

| 功能 | 实机进度 |
| --- | --- |
| 冷启动 | 第二槽版本 5 已通过断电再上电。 |
| 有线网络 | LAN1、LAN2 和 WAN 已建模。LAN1 的 UDP/TCP DNS、LAN1 到 WAN 的软件 NAT 已验收，连续回显通过 90 轮。 |
| 根文件系统 | SPI-MEM NAND 提供只读 UBIFS 下层，运行时写入落在 tmpfs。 |
| 配置持久化 | A/B 两块都已实测提交与选择。实机运行 B 第四代，A 第三代保留供回退。 |
| Wi-Fi | 原厂材料指向 MediaTek MT7603 与 MT7663。版本 5 尚未启用 PCIe 枚举及无线驱动。 |
| 硬件流卸载 | PPE 代码已经链接，现场验收使用软件 NAT。 |

## 仓库内容

- [`kernel/`](kernel/) 保存 Linux 6.18.55 的板级、SPI-MEM、早期 init 和网络参考源码，以及实机候选设备树和配置。
- [`tools/z500_config_plan.py`](tools/z500_config_plan.py) 支持检查、导出、生成及核验配置更新包，无需连接设备。
- [`experiments/`](experiments/) 保存配置记录格式、固定写入策略及第二槽更新器的参考实现。
- [验收记录](docs/VALIDATION.md)、[配置更新说明](docs/CONFIGURATION.md)和[源码与构建说明](kernel/README.md)提供复核入口。

运行离线测试需要 Python 3.10 或更新版本。

```sh
python -B -m unittest discover -s tests -v
python -B tools/z500_config_plan.py --help
```

这版发布为源码和验收快照。组装并上机需要自己的设备备份、构建输入和恢复通路。源码许可见各文件的 SPDX 标识及 [`LICENSES/`](LICENSES/)。
