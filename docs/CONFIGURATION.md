# 配置记录与离线更新包

当前格式使用配置 A（物理块 446）和 B（物理块 447）。开机时从带有效提交记录的副本中选取最新代次。同代记录内容冲突时使用内置默认配置。配置区的只读 MTD 视图在校验通过的版本 5 上为 `/dev/mtd1`，主区快照恰好是 262,144 字节。

```sh
python tools/z500_config_plan.py inspect config-main.bin
python tools/z500_config_plan.py export config-main.bin config-files --bank active
```

导出的文件为 `etc/z5netifd-config/network`、`etc/z5dnsmasq.conf` 和 `etc/z5nat.nft`。指定 `--bank a` 或 `--bank b` 可取回对应副本。准备更新时，使用刚读回的完整快照并在导出目录准备三份目标文件。

```sh
python tools/z500_config_plan.py prepare config-main.bin config-update --files config-files
python tools/z500_config_plan.py verify config-main.bin config-update
```

更新包包含目标块主区、两页载荷和绑定源摘要的 JSON。实测写入路径限制为一个 2,048 字节记录页。页 2 保存记录，页 27 保存带 SHA-256 的提交标记。提交前设备检查完整的目标来源及其余保护块；只有数据页读回通过后才编程提交页。设备端更新器使用独立生成的目标摘要与提交令牌。
