# Z500 实机验收

以下结果来自一台 ZXHN Z500 的阶段性验收。版本 5 的内核是 Linux 6.18.55。内核区读回和编译输出一致，板卡经断电再上电从第二槽自主启动。

## NAND 与配置

- 安装第二槽时实际擦除 25 次、编程 1,504 页。版本记录最后提交，99 个受保护块的主区读回与写前一致。
- 正常固件将原 64 块主区拆出 62 块只读根区及两个配置块。只读 UBI/UBIFS 和 RAM upper 共同构成根文件系统。
- 两块配置的实际提交均使用一次擦除、两个编程页。配置 A 第三代增加了一条隔离的本地 TXT 记录，冷启动后 LAN1 的 UDP 和 TCP 查询都返回正确值。配置 B 第四代恢复了原始 DNS 配置，A 第三代完整保留。写后对每次的 123 个保护块进行完整主区核对。
- ARM 启动读取器对真实配置副本进行离线复演。61 个目标块擦除、截断或损坏的样本选择原活动块，完整目标选择新代次。

## 有线网络

- LAN1 的 UDP 和 TCP DNS 查询通过。LAN1 到 WAN 的 UDP 和 TCP 经过软件 NAT，WAN 对端分别看到路由器的 WAN 源地址。
- 连续 90 轮回显中，UDP 13,410 字节和 TCP 5,898,240 字节都逐字节一致。开始及结束的启动标识和网络服务主进程一致。
- 第二槽实机镜像对应的构建启用 ZX279128S 有线网卡驱动并链接 PPE。`NET_SCHED` 和 flowtable 选项关闭，实机 nftables 使用软件 `masquerade`。

## Wi-Fi

版本 5 实机未出现无线 PHY 或 PCIe 端点，内核关闭 PCI/WLAN，设备树无 PCIe 节点。原厂记录可见两个 PCIe 端点与 MT7603、MT7663 驱动。Linux 6.18 的 `mt76` 包含匹配的 PCI 设备 ID，板级供电、复位和校准位置有待核实。[MT7603 PCI 驱动](https://github.com/torvalds/linux/blob/v6.18/drivers/net/wireless/mediatek/mt76/mt7603/pci.c) · [MT7663 PCI 驱动](https://github.com/torvalds/linux/blob/v6.18/drivers/net/wireless/mediatek/mt76/mt7615/pci.c)
