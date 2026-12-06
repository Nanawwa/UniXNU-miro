# AGENT BRIEF — miro Linux reader（可直接粘贴给下一个 agent）

你是接手 **K80 Pro (`miro`, SM8750, 序列号 `4a06a58a`) 的 Linux reader** 的 agent。
它已经跑通并**无人值守**：不需要按任何键。

## 连接

```bash
ssh root@100.69.85.112          # mini（设备就接在这台的 USB 上）
```

所有文件在 mini 的 `/root/k80pro-port/linux-reader/`，完整文档同目录
`HANDOFF-linux-reader-v2.md`（**先读它**）。

## 立刻可用的三条命令

```bash
# 1. 跑 N 轮无人值守：fastboot → 起 Linux → 读 oops → 拉回 → 解析 → 重启
bash /root/k80pro-port/linux-reader/auto.sh 3

# 2. 看结果（每轮一份）
ls -l /root/k80pro-port/linux-reader/out/oops-auto-r*.txt
tail -50 /root/k80pro-port/linux-reader/out/oops-auto-r1.txt

# 3. 跑 XNU 镜像再回来读日志（这就是完整调试环）
fastboot boot /path/to/unixnu-boot.img
sleep 120
bash /root/k80pro-port/linux-reader/auto.sh 1
```

`auto.sh` 每轮约 20 秒，日志写到 `auto.log`。

## 设备侧（Linux 跑起来之后）

```bash
KEY=/root/k80pro-port/linux-reader/out/reader-ssh-ed25519
ssh -i $KEY -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null root@10.42.0.2
```

- 设备 IP `10.42.0.2`，主机 `10.42.0.1/24`，网卡 `enx0266778899aa`
- oops 分区：按 `PARTNAME=oops` 在 `/sys/class/block/*/uevent` 里找（当前 `/dev/sda24`）
- 解析器：`python3 /root/k80pro-port/planC/parse-oops.py <bin> --log-out x.txt --json-out x.json`

## 五条铁律（破了就会退回"各种卡死"）

1. reader 的 DTBO 必须刷进**当前活动 slot** 的 dtbo 分区（现在固定 slot B → `dtbo_b`）。
2. `fastboot boot` 报 `Load Error` → 先 `fastboot --set-active=a` 再 `--set-active=b`。
3. `boot_a`/`boot_b` 头部**保持清零**，这是"1 秒自动回 fastboot"的唯一机制，别写回。
4. 不要写 `userdata`；不要在设备上跑 `clk_summary`（会崩）。
5. 设备彻底没反应 → 长按电源 10–15 秒 → 电源+音量减 进 fastboot → `bash rescue2.sh`。

## 图像/日志通道（内核早期崩溃时）

netconsole（需先放行 UDP 6666，mini 上已加过规则）：

```bash
tmux new -s nc 'python3 /root/k80pro-port/linux-reader/netlog.py'
# 设备侧（开机 ~4 秒后）
# /sys/kernel/config/netconsole/t1: dev_name=usb0 local_port=6666
#   remote_ip=10.42.0.1 remote_port=6666 remote_mac=02:66:77:88:99:aa enabled=1
```

## 现状（2026-11-05）

- UFS 已通，oops 可读；最近一次读到 27 轮 / 5968 行。
- 最新 panic：`launchd pid 6` SIG 1（SIGHUP）；APFS 已 mount 成功，随后 SpringBoard 等
  `Too many corpses being created` 循环。
- 关键报错见 `HANDOFF-linux-reader-v2.md` §11。
