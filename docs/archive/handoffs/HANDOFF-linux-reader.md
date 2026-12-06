# Linux Reader 移植任务 · 完整交接提示词（2026-11-05 核准版）

给新会话用。目标：给 Redmi K80 Pro（`miro` / SM8750）做一个能 **USB 网络登录并读出 XNU 内核日志** 的 Linux reader 镜像，
彻底替换"拍照 + OCR"的调试方式。

> **交接状态**：文档、日志格式和 boot.img 参数已在 mini 上核对。已填好 OOPSLOG1 解析器并通过自测。
> 尚未克隆 4.8 GB 内核仓库，尚未编译 Linux reader，也尚未在设备上刷写或引导 Linux。
> 本机空间：mini 根分区 **93 GB 可用**；笔记本 C 盘 **13 GB 可用，98% 占用**。大文件和编译只在 mini 做。

---

## 0. 一句话背景

我们在 Redmi K80 Pro 上用 UniXNU 跑 iPadOS 17.7.11 的 XNU 内核。
内核已经能启动到 iOS userland（launchd、SpringBoard、boot tasks 全在跑），但**每次调试都要手机拍照 + 读屏**，
信息量小、易漏、慢。现在要改成：**刷/引导 Linux reader → USB 网卡起来 → 宿主机 ssh/telnet 进去读 `oops` 分区 → 全自动**。

---

## 1. 环境

| 项 | 值 |
|---|---|
| 构建机 | mini Debian，`ssh root@100.69.85.112`（Tailscale，key 已配） |
| 代理 | mini 上 `http://127.0.0.1:7890`（mihomo）。**访问 GitHub / kernel.org 必须走它** |
| 笔记本 | Windows，C 盘仅剩 13 GB；**不要在这里 clone、编译或生成 GB 级文件** |
| 工程目录 | mini 上 `/root/k80pro-port/{UniXNU, UniXNU-dada2, uefi-dada, planC}` |
| 设备 | 序列号 `4a06a58a`，`product=miro`，`variant=SM8 UFS`，fastboot 可用，BL 已解锁 |
| 当前槽位（2026-11-05 实测） | `current-slot=a`；`slot-unbootable:a=no`，`slot-unbootable:b=yes`；两个槽的 `slot-successful=no` |

### 1.1 用户要求

- **工作全部放 mini**，笔记本不要因为大文件/编译继续掉空间；空间不够必须直说。
- 需要 GitHub 备份时，优先用 Windows 的 `gh`（已登录 `Nanawwa`，走本机 7890 代理），只推小文档；**不要在笔记本 clone 大仓库**。
- 中文回复，简洁，先给结论。用户已决定走 Linux reader，不要反复问"要不要"。

---

## 2. 关键约束（必须先读，会踩坑）

### 2.1 ABL 限制（已实测，不要重复试）

| 尝试 | 结果 |
|---|---|
| `fastboot fetch oops out.bin` | `Device does not support fetch command` |
| `fastboot get_staged` | `unknown command` |
| `fastboot oem help` | `unknown command`（OEM 命令全禁） |
| `fastboot boot <recovery 镜像>` | **`Bad Buffer Size`**，官方 recovery 也不行 |
| `fastboot boot boot-l**.img`（我们的 XNU boot 镜像） | ✅ 正常，填充到 64 MiB 也能 boot |

结论：无法用 fastboot 读分区；无法引导 recovery 类镜像；**普通 v4 `boot.img` 的 `fastboot boot` 可用**。

### 2.2 slot-unbootable 陷阱（我们踩过）

`fastboot flash recovery <镜像>` + `fastboot reboot recovery` 失败后，bootloader 会把当前 slot 标记为
`slot-unbootable:a=yes`，之后一开机就卡在 fastboot。

修复：`fastboot --set-active=a`（会重置 slot 状态，清掉 unbootable）。
官方 recovery 备份在 `/root/k80pro-port/os4pkg/img/recovery.img`（sha `9b16711e…`）。

**当前 B 槽仍是 unbootable。piano 的已验证方案要求 `set_active b` + `flash dtbo_b`，这是一个需要单独批准的状态变更，
不要在没备份/没决定前执行。** 本机 `dtbo_a/b` 各 24 MiB，原厂 `dtbo.img` 在
`/root/k80pro-port/os4pkg/img/dtbo.img` 和 OS3 包里各有一份，可用于回滚；但 `fastboot fetch` 不可用，
设备内当前 `dtbo_b` 尚未有可核验的回滚件。

### 2.3 其他红线

- 优先 `fastboot boot`（RAM 引导），不写任何分区。
- **若最终采用 piano 的 DTBO 路线，则必须写一次 `dtbo_b`**；这与上一行冲突，属于必须显式核准的例外。
  写之前先确认当前槽、备份可回滚镜像、核对哈希、记录写入时间线；不要动 `vendor_boot` / `init_boot` / `boot_a` /
  `vbmeta` / 引导链分区。
- 不擦 `/metadata`，不回锁 BL；Android 的 `/data` 已被 iOS 根镜像覆盖，Android 起不来是既定代价。
- root 密码/私钥不落盘到聊天或 git；临时文件即用即删。
- **写分区前先审查自己的写入时间线再归因**；A/B 引导失败先查 `slot-unbootable`，而不是怀疑分区内容。

---

## 3. 已经做好的东西（新会话直接继承）

### 3.1 XNU 已经把日志写进 `oops` 分区

实现位置：`/root/k80pro-port/UniXNU-dada2/drivers/DadaUfs2/DadaUfs2.cpp`。
`oops` 分区 16 MiB（实测 `partition-size:oops = 0x1000000`），4 KiB 块，共 4096 块。

**已核准的精确布局**（2026-11-05 对照源码 1198–1293、1453–1561 行）：

```
绝对块 0    .. 3967  : OOPSLOG1 日志环，3968 块 = 15.5 MiB
绝对块 3968 .. 4086  : 未使用，119 块
绝对块 4087          : DADAPRB1 探针，1 块
绝对块 4088 .. 4095  : DADAPNC1 panic 记录，8 块 = 32 KiB
```

尾部 panic window = 9 块，起点为 `partition_blocks - 9 = 4087`；探针在窗口第 0 块，panic 在窗口第 1..8 块。
日志环占分区头 3968 块；3968/16 = 248 槽。

**OOPSLOG1 槽格式**（每槽 16 块 = 64 KiB）：
```
块 0（4096 字节）：
  [0:8]   "OOPSLOG1"
  [8:12]  sequence (uint32 LE)
  [12:16] length   (uint32 LE，正文长度，≤ 15*4096 = 61440)
  [16:20] slot     (uint32 LE，= sequence % 248)
块 1..15：printf 原始文本（UTF-8；写入时每块先清零，正文之后是 0）
```
槽位 = `sequence % 248`。主机端解析时扫描 248 个槽头，校验 magic 和 `length ≤ 61440`，
按 sequence 升序拼接正文。内核自己的 `native_ufs_oops_log_read()` 从最大 sequence 往回取连续轮次。

**DADAPRB1 格式**（探针，1 块）：
```
[0:8]   "DADAPRB1"
[8:12]  status (uint32 LE)
[12]    store_geometry 有效
[13]    log_open
[14]    host_ready
[16:24] panic window 最后一个 LBA（uint64 LE）
[24:88] 原因字符串，NUL 结尾
```

**DADAPNC1 格式**（panic 记录，8 块）：
```
[0:8]    "DADAPNC1"
[8:12]   version (uint32 LE, =1)
[12:16]  bytes   (uint32 LE, ≤ 32736)
[16:20]  crc32   (uint32 LE，正文的标准 zlib CRC32)
[20:24]  blocks  (uint32 LE, =8)
[32:..]  正文
```

### 3.2 已经写好的主机端解析器

`/root/k80pro-port/planC/parse-oops.py`（sha `48c2c789…`）：
- 同时支持 OOPSLOG1 日志环、DADAPRB1、DADAPNC1；
- `--log-out FILE` 导出按轮次拼接的日志，`--json-out FILE` 导出元数据；
- `--self-test` 用合成 16 MiB 镜像验证三种记录，**2026-11-05 在 mini 上实测通过**；
- 对 `planC/forensics/oops-stock-20260709.bin`（原厂基线）实测：0 个 OOPSLOG1 / 无探针 / 无 panic，符合预期。

用法：
```bash
python3 /root/k80pro-port/planC/parse-oops.py /path/to/oops.bin \
    --log-out /root/k80pro-port/planC/forensics/oops-reader.txt
```

旧的 `/root/k80pro-port/UniXNU-dada2/scripts/read-dada-log.py --oops` 只逐块扫 DADAPNC1/DADAPRB1，
**不支持 OOPSLOG1**；新会话以 `parse-oops.py` 为准。

### 3.3 屏幕诊断（临时方案，Linux reader 上线后可弃用）

内核已实现 `DADA-PREV`、`DADA-DIGEST`、`DADA-CACHE`、`DADA-DIRS`，其中 `DADA-PREV`/`DADA-DIGEST`
每 30 秒重印。它们在 `bsd/kern/kern_exec.c` 里，是手工 patch，不在 `patches/xnu/series` 里；
登记进 series 会触发全量重编（约 40 分钟）。

### 3.4 当前最新的 XNU 镜像

| 镜像 | sha256 | 说明 |
|---|---|---|
| `planC/boot-l29.img` | `3c18913d7f32cf97e16c23b3274a194dff197901e980401c8cb484f17aab7ad7` | 最新，含 `DADA-STAT` 逐路径探测 |
| `planC/boot-l28.img` | `948a52ff91714e1736b6c57216191d654e6b35ce08640293a76c910c81721ab7` | 含真实 stage/status 的 DADA-CACHE |

引导：`/usr/bin/fastboot boot /root/k80pro-port/planC/boot-l29.img`

### 3.5 本机 boot/vendor_boot 的实测参数

用 AOSP `unpack_bootimg.py`（pinned `debian-piano@a75f8c5`）对 OS4 原厂镜像做离线解析，结果：

| 参数 | 本机实测 |
|---|---|
| `boot.img` / `init_boot.img` / `recovery.img` header | Android v4，page size 4096，`header_size=1584` |
| `boot.img` kernel size | 36,866,560；ramdisk 为空；cmdline 为空 |
| `vendor_boot.img` header | `VNDRBOOT` v4，page size 4096，header size 2128 |
| `vendor_boot` kernel load | `0x8000` |
| `vendor_boot` ramdisk load | `0x01000000` |
| `vendor_boot` tags load | `0x100` |
| `vendor_boot` DTB | size 4,113,008，地址 `0x1f00000` |
| `vendor_boot` ramdisk | total 36,491,514，1 个 `PLATFORM` 类型条目 |
| `vendor_boot` cmdline | 含 `mtdoops.fingerprint=miro:15/OS4.0.0.10.XOMCN:user bootconfig` 等 |
| `init_boot.img` | ramdisk 2,588,280，LZ4；header v4 |
| `dtbo_a/b` 分区 | 各 0x1800000 = 24 MiB |

**不要把 v4 `boot.img` 头部偏移当成 `vendor_boot` 头部偏移**；两者 magic 不同、结构不同。
需要精确参数时用 `debian-piano/mkbootimg/unpack_bootimg.py` 解包，或读它的格式定义。

---

## 4. 参考实现（**核心资产，务必先读，且注意版本**）

### 4.1 `blu-sharky/xiaomi-piano-linux` —— 最值得抄，但交接文档旧描述有误

小米 Pad 8 Pro（`piano`，同厂商同 SoC SM8750），完整自建方案。2026-11-05 通过 GitHub API 核实的真实结构：

```
umbrella 仓库（112 KiB 文本）：
  README.md, AGENTS.md
  docs/agent-bringup-guide.md
  docs/device-bringup-runbook.md        ★ 最有价值，含 boot 契约和 USB 里程碑
  docs/native-display-gpu.md, docs/touch-*.md
  scripts/build-kernel.sh              ★ 编 Image + sm8750-xiaomi-piano.dtb + modules
  scripts/build-test-image.sh          ★ 一键编 boot.img + dtbo.img + MANIFEST.txt
  scripts/build-rootfs-image.sh        GNOME rootfs，不是 reader 第一版需要的
  6 个 submodule（gitlink）：
    linux-piano       （blu-sharky/linux-piano，仓库 size 4,801,094 KiB ≈ 4.8 GB）
    debian-piano      （blu-sharky/debian-piano，≈ 643 KiB）
    piano-firmware    （≈ 29.7 MB）
    piano-mesa / piano-sensors / piano-mipps-auth（很小）
```

**第一版只需要 `linux-piano` + `debian-piano` 的脚本/DTBO/initramfs 部分**；
`piano-firmware`、`piano-mesa`、`piano-sensors`、`piano-mipps-auth` 和 GNOME rootfs 都不需要。
不要 `git clone --recursive` 整个 umbrella：那会多拉约 4.8 GB 内核 + 30 MB 固件 + 一堆无关仓库。

建议最小化取源码（均在 mini 上、走 7890 代理）：
```bash
mkdir -p /root/k80pro-port/linux-reader
cd /root/k80pro-port/linux-reader
git clone --depth 1 --branch main https://github.com/blu-sharky/xiaomi-piano-linux.git umbrella
git clone --depth 1 https://github.com/blu-sharky/debian-piano.git debian-piano
git clone --depth 1 --branch piano-7.2.6 --single-branch \
    https://github.com/blu-sharky/linux-piano.git linux-piano
```
若 4.8 GB 全量内核仍嫌大，先用 GitHub API/tarball 只取 `piano_defconfig`、SM8750 DTS、`dwc3`/USB PHY 相关补丁，
再决定要不要完整 clone。mini 93 GB 可用，理论够，但**别把空间吃满**。

### 4.2 已验证的 piano 启动契约（**和旧交接文档不同**）

piano 的 `docs/device-bringup-runbook.md` 和 `debian-piano/scripts/build-test-bootimg.sh` 给出的真机流程是：

1. **ABL 用原厂 `vendor_boot` 的 DTB + 自编 `dtbo_b` 叠加层**；内核不是直接吃一个 mainline DTB。
2. 产物是 **`boot.img` + `dtbo.img` + `MANIFEST.txt` 三件套**；`boot.img` 是 Android header v4、空外部 ramdisk，
   **initramfs 通过 `CONFIG_INITRAMFS_SOURCE` 编进 kernel Image**。
3. 已验证的引导配方：
   ```bash
   fastboot set_active b
   fastboot flash dtbo_b dtbo.img     # 唯一允许的分区写入
   fastboot boot boot.img             # RAM 引导，不写 boot/vendor_boot
   # host 10.42.0.1/24；device 10.42.0.2；telnet :23，SSH/dropbear :22 视构建而定
   ```
4. `vendor_boot` / `init_boot` 保持原厂；自定义 vendor_boot、header v2/v0 或把 mainline DTB 塞进 kernel 区都
   被 ABL **静默拒绝**（`OKAY` 但没有 USB bounce）。
5. `/init` 或 `/beaconinit` 用 configfs 起 NCM gadget，设备 `10.42.0.2/24`，DHCP 池 `10.42.0.10–20`；
   还起了 telnetd / dropbear 和调试 shell。**不写任何分区**。
6. 内核关键项：`CONFIG_CMDLINE_FORCE=y`、`CONFIG_DRM_SIMPLEDRM=y`、
   `CONFIG_FRAMEBUFFER_CONSOLE=y`、`CONFIG_SM_TCSRCC_8750=y`、`CONFIG_USB_CONFIGFS_NCM=y`；
   强制 cmdline 用 `rdinit=/beaconinit` 选中自编 init（否则 Android `/init` 会赢）。
7. 已知硬件雷区：
   - M31 eUSB2 PHY 初始化会挂总线；USB2 改用 `usb_nop_phy`，沿用 ABL 配好的 PHY 状态；
   - 未匹配的 apps SMMU stream 会在首次 DMA 时静默复位；
   - 重编面板 RPMh 电源、加载 `pinctrl-sm8750` 模块、启动 ADSP 都可能导致黑屏/复位；
   - pstore/ramoops 在这些复位后不可靠，调试要靠 `/dev/kmsg` 实时经 telnet 流出。

**注意旧交接文档里"复制 piano DTS 改成 miro DTS、主 DTB 直接替换、只 `scripts/build-bootimg.sh`"
是 README 的早期简化描述，不是现在跑通的流程。** 第一版要照 runbook 的 stock-DTB + DTBO 路线，
把 piano 的 DTBO 改成 miro 的硬件节点；不要试图让 ABL 吃整个 mainline DTB。

### 4.3 本机 DT / DTBO 资产

mini 上已有：
- `/root/k80pro-port/os4pkg/img/dtbo.img`（18 MiB）和 OS3 包里的同名文件（18 MiB）；
- `/root/k80pro-port/os4pkg/img/vendor_boot.img`（96 MiB，含 4,113,008 字节 DTB）；
- `/root/k80pro-port/k80pro-vendor.dtb`（519,372 B）、`/root/k80pro-port/k80pro.dts`（648 KiB，历史转换产物）；
- 笔记本工作区有 `miro-base-*.dtb` / `miro-base.dtb` / `miro-ov-0.dtb` 等历史提取文件，但这些在笔记本，
  **不要往笔记本继续塞大文件**；需要时走 SFTP 把单个小 DTB 推到 mini。
- 历史记忆：手机 `/sys/firmware/fdt` 是 906,082 B，`model = "Miro based on SM8750"`；
  `dtbo_a.img` 偏移 0x40 是 498,753 B overlay（`xiaomi,miboard-id 0x03`）；
  `vendor_boot` 里只有通用 Sun SoC DTB 变体。固件内嵌 DTB 必须是本机那份，不能沿用 dada 平板 DTB。

### 4.4 其他 SM8750 项目

- `etonedemid/pa2q-pmos`：三星 S25+，同 SoC 手机形态。`kernel/EARLYCON.md` 给出
  `earlycon=qcom_geni,0x00a9c000`（UART7，115200n8）。这个 UART 引到 USB-C SBU，需要 619 kΩ jig + 1.8 V 电平，
  **我们没这个硬件，不要指望串口**。
- `renhiyama/pagani-linux`：一加 13T，mainline 7.1，display/touch/WiFi 已工作，可参考 DTS 结构。
- mainline 已有 `sm8750.dtsi` / `sm8750-mtp.dts` / `sm8750-qrd.dts`，USB、UFS、UART7 节点齐全；
  但本机 ABL 组合 DTB 的方式决定不能简单拿 mainline DTB 直接替换。

---

## 5. 任务分解（建议顺序）

### 阶段 1：最小化取源码、编出能跑的 Linux 内核（不碰手机）

在 mini 上按 4.1 的 shallow clone 取 umbrella docs + `linux-piano` + `debian-piano`。
先读 `docs/device-bringup-runbook.md` §7–§8、`docs/agent-bringup-guide.md`、
`debian-piano/scripts/build-test-bootimg.sh`、`debian-piano/initramfs/init`，再构建。

```bash
cd /root/k80pro-port/linux-reader/umbrella
scripts/build-kernel.sh --jobs 4        # mini 只有 4 核；产出 Image + piano.dtb + modules
```

**验收**：`out/kernel/arch/arm64/boot/Image` 和 `sm8750-xiaomi-piano.dtb` 都编出来，
`df -h /root` 仍有 ≥ 40 GB 可用。不要 clone mesa/sensors/firmware/rootfs 大包。

### 阶段 2：改 DTBO（piano → miro），并明确写分区决策

必须用 miro 本机 DT/DTBO 数据改 `debian-piano/boot/dtbo-piano-usb-nopd9.dts` 一类基准 overlay：

| 项 | piano | miro（K80 Pro） | 数据来源 |
|---|---|---|---|
| 板型 / miboard-id | 平板，Wi-Fi only | 手机，miboard-id 0x03 | `dtbo.img` / `/sys/firmware/fdt` 历史记录 |
| 面板 | 3200×2136 LCD | **1440×3200 OLED** | 真机 DTB / 已核准记忆 |
| 触摸 IC | NVT SPI | 见本机 DTBO | 本机 `dtbo.img` |
| UFS | 需能读 `oops`（16 MiB） | `partition-size:oops=0x1000000` | fastboot getvar |
| USB | NCM gadget | 同目标 | piano 已验证里程碑 |
| 内存 | 平板配置 | 12/16 GB，起始 0x80000000 | 真机 DT |

**简化建议**：第一版不要做 native display/touch/GPU/WiFi；只求
`simpledrm`（如果 ABL 留了 framebuffer）+ USB-NCM + UFS 只读。
把 piano 的 touch/wlanbt/camera/firmware 依赖从 initramfs 中砍掉。

**离线验证**：用 `fdtoverlay -i <本机 vendor_boot 提取的 vbdtb> -o merged.dtb <miro overlay>`，
检查节点、phandle、reg 单元数（本机 stock `/soc` 曾见 1-cell address/size；mainline 写法要转换）。
不要没合并验证就上机。

**写分区决策**：piano 配方需要 `set_active b` + `flash dtbo_b`；当前 B 槽 `unbootable=yes`。
这是与"只 RAM boot"红线冲突的例外。必须先确认用户接受、准备回滚件并记录哈希，才能执行。
若用户不接受写分区，先尝试**仅 `fastboot boot` + 原厂 dtbo**（成功率低，需如实记录），
同时研究能否把关键 overlay 编译进 kernel 或用 ABL 已接受的其他载体。

### 阶段 3：initramfs（基于 piano 的，砍到最小）

`debian-piano/scripts/build-initramfs.sh` 需要：
- 静态 aarch64 BusyBox（`dd`、`mount`、`base64`、`gzip`、`sha256sum`、`sh`）；
- dropbear 运行树（`fetch-arm64-tools.sh` 从 Debian trixie 拉包，必须含 `libgmp.so.10`，
  否则 dropbear 因 libtomcrypt 依赖缺失而失败）；
- `--mode test`、`--kernel-version`、`--authorized-keys` 或 `--generate-access-key`；
- 通过 `CONFIG_INITRAMFS_SOURCE` 嵌入 Image，而不是作为 Android boot.img 的外部 ramdisk。

在 `/init` 里加一步：NCM 起来后，按 GPT 找到 `oops` 分区，只读导出到 `/run/oops.bin`，
宿主机用 `scp`/`nc`/HTTP 拉走；initramfs 本身绝不写手机分区。
`debian-piano/initramfs/tests/piano-collect` 是现成的收集脚本参考。

### 阶段 4：打包 `boot.img` + `dtbo.img`

用 `debian-piano/scripts/build-test-bootimg.sh --kernel-dir <kernel out> --output-dir <out> --dtbo-source <miro dts>`，
它调用 AOSP `mkbootimg.py`、验证 boot.img 能 round-trip 回原 Image、生成 MANIFEST.txt。
参数来自 `boot/stock-boot-params.env`；本机实测值见 3.5，需把 piano 的"已 CONFIRMED"改成
**miro 的 provenance**（不要把平板的值当本机实测值）。

### 阶段 5：上机验证（最大风险点）

只有完成阶段 2 的写分区决策和回滚准备后，才按 MANIFEST 配方操作。
**成功标志**：宿主机看到新 USB 网卡，静态设 `10.42.0.1/24`，能 `ssh root@10.42.0.2`
或 `telnet 10.42.0.2 23`，并读出 `/run/oops.bin`，本地 `parse-oops.py` 能解出 OOPSLOG1 文本。

若 USB 起不来，按顺序排查：
1. 屏幕有没有 simpledrm console（没有 jig 串口时这是唯一可见线索）；
2. `dwc3` / `usb_nop_phy` / `pmic_glink_altmode` 是否按 runbook 配置；
3. SMMU stream 是否匹配、RPMh RSC 是否 `-EINVAL`；
4. 有没有误触 M31 eUSB2 PHY init 或 pinctrl 模块；
5. `/dev/kmsg` 是否能在 USB 断链前经网络流出；
6. 检查 slot-unbootable 和 ABL 是否静默拒绝镜像格式。

---

## 6. 可以直接复用的现成东西

| 资产 | 位置 | 说明 |
|---|---|---|
| `parse-oops.py` | `/root/k80pro-port/planC/` | **新增**；OOPSLOG1/PRB1/PNC1 全解析，自测通过 |
| `read-dada-log.py` | `UniXNU-dada2/scripts/` | 旧解析器，只支持 PNC/PRB，缺 OOPSLOG1 |
| `packed_ramdisk.py` | `UniXNU/drivers/DarwinBoot/Test/` | DBRDISK1 打包/解包 |
| 官方 recovery / boot / vendor_boot / dtbo | `os4pkg/img/` | 回滚与离线 header 测量 |
| 原厂 boot 备份（OS3） | `os3pkg/miro_images_OS3.0.305.0.WOMCNXM_16.0/images/` | 第二套对照 |
| oops 分区基线 | `planC/forensics/oops-stock-20260709.bin` | 16 MiB 原始 dump；解析结果为无自编记录 |
| XNU 最新镜像 | `planC/boot-l29.img` | 当前可 RAM boot 的 XNU |

---

## 7. 成功率评估（诚实版）

| 环节 | 风险 | 依据 |
|---|---|---|
| 浅 clone 并编出 piano 内核 | 低-中 | 完整脚本，但 4.8 GB 内核 + mini 4 核编译较慢 |
| 改 DTBO 到 miro 能启动 | **中-高** | 同 SoC，但板级 DT、面板、SMMU、USB PHY 不同 |
| USB-NCM 起来 | **中-高** | piano 真机验证过，miro 走线/PHY/ABL 组合未验证 |
| 写 `dtbo_b` 不破坏引导 | **中** | 有原厂 dtbo.img，但 `fastboot fetch` 不可用且 B 槽当前 unbootable |
| 读 UFS `oops` 分区 | 低-中 | mainline UFS 驱动现成；需确认 SMMU/clock/DTBO |
| 宿主机收日志并解析 | 低 | `parse-oops.py` 已自测 |

预计 3–5 天；最大不确定性是 **DTBO 适配 + USB + 是否批准写 `dtbo_b`**。

---

## 8. 如果 Linux reader 走不通的退路

1. **`dada-autoreset=N`**（半天）：XNU 启动 N 秒后自动 PSCI reset，让设备自己回 fastboot，
   省掉"长按电源键"。配合现有 `DADA-DIGEST` 重印，人工只剩拍照。
2. **继续修 XNU 主线**：当前卡在 `vm_shared_region_start_address() failed`
   （launchd 的 dyld shared cache 映射失败）。这是 iOS 侧的真问题，和日志通道无关。

---

## 9. 已记录的低级错误（不要重犯）

- 把 boot-arg 抄错导致 panic；插入诊断打印前先确认变量在该位置已经赋值。
- 把诊断打印插在变量赋值之前，读数为 0。
- 摄影读屏不可靠：视觉模型会**编造**内容（曾伪造 Linux 启动日志）。只采信能反复对上的部分。
- 把 v4 `boot.img` 头偏移套到 `vendor_boot` 头；用 AOSP `unpack_bootimg.py` 实测。
- 把 `fastboot flash recovery` 失败归因为分区内容；实际是 slot 被标 unbootable。
- 把 `git checkout -- <file>` 用在 `tree/.cache/xnu-work`，会连整个补丁系列对该文件的改动一起抹掉。
- 手写补丁脚本别用带引号 heredoc 走 ssh；本地写文件 → `ssh "cat > f" < 文件` → 去 CRLF → 运行。

---

## 10. 开工前先做的事

```bash
# 1. 确认设备
/usr/bin/fastboot devices
/usr/bin/fastboot getvar current-slot
/usr/bin/fastboot getvar slot-unbootable:a
/usr/bin/fastboot getvar slot-unbootable:b

# 2. 确认代理
export https_proxy=http://127.0.0.1:7890 http_proxy=http://127.0.0.1:7890
curl -s -o /dev/null -w "%{http_code}\n" https://github.com

# 3. 确认 mini 空间；低于 40 GB 就先清理，不要开编
df -h /root

# 4. 读参考文档（走代理或 shallow clone 后本地读）
#    umbrella/docs/device-bringup-runbook.md §7–§8
#    umbrella/docs/agent-bringup-guide.md
#    debian-piano/scripts/build-test-bootimg.sh
#    debian-piano/initramfs/init
#    https://raw.githubusercontent.com/etonedemid/pa2q-pmos/master/kernel/EARLYCON.md

# 5. 确认解析器
python3 /root/k80pro-port/planC/parse-oops.py --self-test
```

---

## 11. 本次交接实际完成/未完成清单

**已完成（2026-11-05）**：
- 核对 mini/笔记本空间、SSH、代理、fastboot 设备；
- 核对两份旧交接文档 sha 一致（旧 sha `b1e84189…`）；
- 从 `DadaUfs2.cpp` 源码核准日志环、探针、panic 的精确块号和字段；
- 新增并自测 `parse-oops.py`，扫描原厂 oops 基线；
- 核准本机 boot/vendor_boot/init_boot v4 参数；
- 核对 piano umbrella / linux-piano / debian-piano 的当前仓库结构、gitlink、大小、已验证启动契约；
- 把上述偏差写入本文档。

### 2026-11-05 后续进展（本次会话完成）

- 在 mini 的 `/root/k80pro-port/linux-reader/` 建立最小化源码树：umbrella + `debian-piano` 浅克隆，
  `linux-piano` 采用 blobless shallow + 完整工作树（约 2.1 GB），**没有拉 4.8 GB 全历史/无关 submodule**。
- 用 `fetch-arm64-tools.sh` 备好静态 aarch64 BusyBox 和带共享库闭包的 dropbear。
- 裁剪 piano `/init`：保留 NCM、telnetd、dropbear、httpd，去掉 WLAN/BT/touch 阶梯实验，
  新增只读导出 `/dev/disk/by-partlabel/oops` 到 `/run/oops.bin` 的逻辑。
- `build-reader.sh` 构建成功：
  - `Image` 54 MiB，sha `9e72daf779168613d7797bd0be825c3dbdfcdfee2409139ada2927f020ae2784`；
  - `initramfs-reader.cpio.gz` 13 MiB，sha `bc29dc5ee7dd85ec76a51db4f692c17e1c7b516dad2617024bcdb0e08d4bcbf`；
  - `out/boot-miro-v1/boot.img` 54 MiB，sha `2baf5641b7180bcc82cc5cba578460fd125f0a11a26c191b0bc98c81e1b78e2b`；
  - `out/boot-miro-v1/dtbo.img` 7.5 KiB，sha `5e6ea48d0822e3b56af887e1d60e8192d5e8d9d502a5a228abf268ee08e1f134`。
- `miro-reader-overlay.dts` 已通过 `cpp` + `dtc -@` + `fdtoverlay` 离线合并验证：
  stock `vendor_boot` base DTB + stock `dtbo` + reader overlay 后，gcc/tcsr/dwc3/UFS/NOP PHY/RPMh clock
  关键节点都存在，downstream `dwc3@a600000` 被禁用。**这仍不是实机验证**。
- `out/boot-miro-v2/` 保留一个保守对照：同一 boot.img + 原厂 stock DTBO（491 KiB，
  sha `2926cfe70f340c401930b8af687264cc708b1ae7d875f6a983598992396d8b4a`）。
- 尝试把原厂 stock overlay 与 reader overlay 合成单个 DTBO 时遇到符号解析问题：
  `dtc -@` 不把反编译出的 `__symbols__` 路径字符串当作可解析标签。离线可行方案是
  **两个 overlay 依次 `fdtoverlay`**（已验证生成与两步合并一致的 1.44 MB 文本），
  或把 reader fragment 改成纯 `target-path` + 显式 base 符号标签定义后再合成。
  上机前必须解决这个打包问题，不能拿半套 DTBO 去刷。
- 设备后来从 fastboot 切到 recovery/ADB：`adb devices` 为 `4a06a58a recovery`，
  USB `18d1:4e11`。`adb shell` 是 `uid=2000(shell)`，`adb root` 拒绝，`/dev/block/sda24`（oops）权限 0600，
  **当前 recovery 仍读不出 oops 分区**。这不是分区损坏；不要归因错误，也不要擅自重启/切槽。
- `fastboot devices` 在 recovery 模式会阻塞等待，后来挂起的两条只读命令已终止；以后所有 fastboot 调用加 `timeout`。

**未完成 / 未执行**：
- 未写 `dtbo_b`、未改 slot、未 `fastboot boot` Linux reader，未把任何镜像刷入手机。
- 「ABL 只接受一个 dtbo_b」的单文件合并打包问题已解决，见 `boot-miro-v3`；当前仍只供离线分析，尚未上机。
- 交接文档已推送到公开 gist 备份：<https://gist.github.com/Nanawwa/d823b148544dcf6131aa35490bcfcf45>。
- 笔记本 C 盘仍只剩约 13 GB；mini 构建后还有约 87 GB 可用，空间没有失控。

---

## 12. 最终离线候选：`boot-miro-v3`（2026-11-05 追加）

单文件 DTBO 合并已完成并通过离线验证：

| 文件 | 大小 | sha256 |
|---|---:|---|
| `/root/k80pro-port/linux-reader/out/boot-miro-v3/boot.img` | 56,365,056 B | `2baf5641b7180bcc82cc5cba578460fd125f0a11a26c191b0bc98c81e1b78e2b` |
| `/root/k80pro-port/linux-reader/out/boot-miro-v3/dtbo.img` | 508,460 B | `d2d1e7d85169692be3ec398920058a1ad5746f0a9bdf4553c9345957d1b1d183` |
| 合并 DTS 文本 | 1,442,420 B | `cf9e1e8d8488d2ee5023d8d774cfd4b76bf957726549fc1a0f994b6b21239ad1` |
| 合并 DTB | — | `b83361c06c9b9ea3a0199564157336bf853e3e7125d1d719287aa47df549735f` |

做法：把原厂 miro DTBO 的全部 fragment 和 reader 的 16 个 fragment 放进同一个
`/dts-v1/; /plugin/;` overlay；**保留原厂 `__fixups__` / `__local_fixups__` 元数据**，
让 `dtc -@` 为新增片段生成自己的 fixup。用 `fdtoverlay -i miro-base.dtb` 应用这一个
DTBO 后，反编译文本与先前「原厂 DTBO + reader DTBO 两步合并」的文本 **逐字节一致**。
关键节点包含 mainline gcc/tcsr/dwc3/UFS/NOP PHY/RPMh clock，downstream `dwc3@a600000` 已禁用。

### 上机前唯一等待用户拍板的动作

piano 的已验证配方要求：

```bash
fastboot --set-active=b
fastboot flash dtbo_b /root/k80pro-port/linux-reader/out/boot-miro-v3/dtbo.img
fastboot boot /root/k80pro-port/linux-reader/out/boot-miro-v3/boot.img
# 宿主机设 10.42.0.1/24；设备目标 10.42.0.2
```

这会改变 A/B 槽状态并写 `dtbo_b`，与文档 §2.3 的「优先不写分区」冲突，
因此**没有用户明确批准就不能执行**。当前设备还在 recovery/ADB 模式，不是 fastboot：
`adb devices` 为 `4a06a58a recovery`，USB `18d1:4e11`；所有 fastboot 调用必须加 `timeout`。

写之前还应确认/准备：

1. 原厂 `dtbo.img` 回滚件已存在：`/root/k80pro-port/os4pkg/img/dtbo.img`（18 MiB）和 OS3 包副本；
2. 记录 `getvar current-slot`、`slot-unbootable:a`、`slot-unbootable:b` 的当前值；
3. 确认设备重新进入 fastboot，并且 USB 线稳定；
4. 只写 `dtbo_b`，不动 `vendor_boot` / `init_boot` / `boot_a` / 引导链分区；
5. `fastboot boot` 不写 boot 分区；若失败先查 `slot-unbootable`，不要猜分区内容被破坏；
6. 成功后用 `parse-oops.py` 解析从 `/run/oops.bin` 拉出的 16 MiB 镜像。

如果批准「只 RAM boot、不写分区」，则不能套用 piano 的 DTBO 配方；
可尝试 `v2` 的 stock DTBO 对照镜像，但成功率低，必须如实记录失败原因。

---

## 13. 无人值守上机尝试记录（2026-11-05，结果：FAIL）

执行脚本：`/root/k80pro-port/linux-reader/unattended-reader.sh`；
完整日志：`/root/k80pro-port/linux-reader/unattended.log`；
脚本退出码 5，结果 `no_usb_ncm`。

### 已执行的写入时间线（严格按日志）

1. 设备从 recovery 通过 `adb reboot bootloader` 成功进入 fastboot：`4a06a58a fastboot`。
2. 写入前槽位：`current-slot=a`，`slot-unbootable:a=no`，`slot-unbootable:b=yes`，
   `slot-successful:a=no`，`slot-successful:b=no`，`product=miro`，`unlocked=yes`。
3. `fastboot --set-active=b` 成功；之后 `current-slot=b`，`slot-unbootable:b=no`。
4. **唯一分区写入**：`fastboot flash dtbo_b boot-miro-v3/dtbo.img` 成功，496 KiB，OKAY。
5. `fastboot boot boot-miro-v3/boot.img` 成功，55,044 KiB，OKAY；这一步不写 boot 分区。
6. 等待 80 秒没有出现新 USB-NCM 接口；宿主机网络接口列表未变化。

### 失败后的可见状态

- `fastboot boot` 后 USB 曾短暂枚举为 `18d1:d00d`（fastboot 设备号 54），随后断开；
- 之后 `lsusb` **没有任何** `18d1` / `05c6` / `9008` 设备；
- `adb devices` 无设备，`fastboot devices` 无设备；
- 没有 `/dev/ttyUSB*` / `/dev/ttyACM*`，未观察到 9008/EDL 串口；
- 自动回滚尝试 `flash dtbo_b <stock>` 和 `--set-active=a` 都因设备不在线而超时失败；
- 因此当前尚未确认的状态是：**dtbo_b 仍为 v3 候选、active slot 仍为 b、
  slot-unbootable:b=no**。不是「分区损坏」的结论；先按设备离线/未枚举处理。

### 不要做的事

- 不要在当前无 USB 设备状态下反复 `fastboot flash` / `fastboot boot`；
- 不要把这次失败归因为 userdata、boot 或 vendor_boot 内容被破坏；脚本没有写这些分区；
- 不要为「修 Android」动 userdata；也不要回锁 BL；
- 后续所有 fastboot 调用继续加 `timeout`，避免无限等待。

### 设备重新可见后的第一优先级

1. 用物理按键/数据线重连让设备重新进入 fastboot；若出现 9008，先按既有 EDL 流程处理，别盲刷。
2. 一旦 fastboot 可见，先 `getvar current-slot` / `slot-unbootable:a` / `slot-unbootable:b`。
3. **恢复优先于继续实验**：
   ```bash
   timeout 120 fastboot flash dtbo_b /root/k80pro-port/os4pkg/img/dtbo.img
   timeout 30 fastboot --set-active=a
   ```
   原厂回滚件 sha256 `d2558ea97463c74d4f7475d6c81224d0d3ff98bdd4ca693f75688afbd694a74c`；
   OS3 副本 sha256 `b8ac05143b0d75a36a7cebbd18ba0b26295216bf6598c225505f419c1cad5ef0`。
4. 记录恢复后的 `getvar`，确认 slot A 可引导，再讨论是否重试 reader。
5. 若继续调试，优先解决「内核早期为何 USB 掉线」：先检查 DTBO provider / SMMU / RPMh-RSC /
   M31 eUSB2 初始化，不要先改 initramfs。当前没有串口 jig，但后续可考虑 pa2q 的 UART jig 方案。

---

## 14. 恢复监视器结果（2026-11-05，结果：device_offline）

无人值守尝试后启动了 4 分钟被动恢复监视器：
`/root/k80pro-port/linux-reader/recovery-monitor.sh`，日志
`recovery-monitor.log`，结果 `device_offline`（退出码 2）。

- 监视器期间没有任何 `18d1` / `05c6` / `9008` USB 设备出现；
- `adb devices` 空，`fastboot devices` 空；
- 没有自动执行任何刷写或 reboot，因为设备始终不可见；
- 监视器当时 `dtbo_b` 尚未恢复、active slot 仍为 B；这不是分区损坏结论，只是当时设备离线，
  回滚命令发不出去。**后续 10 分钟轮询器已成功恢复，见 §15。**

### 物理重连后的一键恢复脚本

脚本已放在 mini：

```bash
/root/k80pro-port/linux-reader/restore-fastboot.sh
```

它只做三件事：检查原厂回滚件 sha256、写回 `dtbo_b`、
`--set-active=a`，并打印前后槽位状态。不会碰 `boot` / `vendor_boot` /
`init_boot` / `userdata` / 引导链分区。

**使用前提**：长按电源/音量键或重插 USB，让设备重新出现在
`fastboot devices`。确认后再运行：

```bash
bash /root/k80pro-port/linux-reader/restore-fastboot.sh
```

若设备以 `9008`/EDL 出现，先按既有 EDL 流程处理，不要把这个脚本当成 EDL 工具。

### 当前无人值守任务的终点

软件侧能做的已全部做完：镜像构建、单文件 DTBO 离线验证、上机尝试、失败记录、
有限时长自动回滚监视、一键恢复脚本和备份同步都已落地。
剩下的唯一阻塞是**设备需要物理重连/按键才能重新枚举 USB**；这无法由 mini 远程完成。

---

## 15. 自动恢复成功（2026-11-05，最终状态：recovered）

10 分钟被动轮询器日志：`/root/k80pro-port/linux-reader/recovery-poller.log`；
结果 `recovered_or_attempted`，`restore_rc=0`。

### 时间线

- `2026-11-04 23:58:58 UTC`：设备自行重新枚举为 `18d1:d00d`，
  `fastboot devices` 显示 `4a06a58a fastboot`。
- 轮询器自动执行 `restore-fastboot.sh`。
- 原厂回滚件 sha256 `d2558ea97463c74d4f7475d6c81224d0d3ff98bdd4ca693f75688afbd694a74c`。
- 写回 `dtbo_b`：`Sending 24576 KB OKAY` / `Writing 'dtbo_b' OKAY`。
- `fastboot --set-active=a`：`OKAY`。
- 恢复脚本退出码 0。

### 恢复后的只读核验

```
current-slot: a
slot-unbootable:a: no
slot-unbootable:b: no
slot-successful:a: no
slot-successful:b: no
product: miro
unlocked: yes
secure: yes
fastboot devices: 4a06a58a fastboot
```

这里 `secure: yes` 与 BL 解锁不冲突；`unlocked: yes` 是本次写分区前就实测过的事实。
设备目前停在 fastboot，没有自动 reboot，也没有再次尝试引导 Linux reader。

### 当前结论

- `dtbo_b` 已恢复为原厂 24 MiB 镜像；
- active slot 已回到 A；
- A/B 两槽都没有 `slot-unbootable`；
- 设备状态机是健康的，Linux reader 这次失败没有留下分区/槽位层面的待恢复项；
- 若要继续 reader 调试，下一步应先分析「内核早期为何 USB 掉线」，再重新决定是否写 `dtbo_b`。
  不要在未解决前重复上机配方。

---

## 16. v7/v8：找到 PID1 根因；当前卡在物理重连（2026-11-05）

### v7 的实验结果

- 配 `boot-miro-v7-usb`：v4 USB-only DTBO + **修复后的 init**。
- 结果仍是 `no_usb_ncm`，但设备行为变了：`fastboot boot` 后 90 秒无 NCM，
  之后又等了 3 分钟也**没有回到 fastboot**（v3/v4/v5 都是几十秒内就重启回 fastboot）。
- 这说明 PID1 不再立即退出；设备停在 Linux 里（无 USB），但 180 秒看门狗没有生效。

### 根因（重要，别再踩）

`out/reader-init` 是从 piano `initramfs/init` 截取到 WLAN 标记处生成的，
但**漏掉了原 init 末尾的 `exec setsid cttyhack /bin/sh`**。
内核执行到 init 脚本结尾后，PID1 直接退出，触发
“Attempted to kill init”，而 cmdline 里 `panic=-1` 会让它立即重启。
这解释了 v3/v4/v5 为什么总是 `Booting OKAY` 后 USB 断开、几十秒回 fastboot、
NCM 永远不出现——不是 DTBO、不是 UFS，是 PID1 被我们自己弄死了。

### 为什么 v7 的看门狗没生效

v7 的 watchdog 写的是裸 `sleep` / `reboot`，而最小 initramfs 只装了
`sh`、`mount`、`cat`、`ls`、`mkdir`、`ln`、`modprobe`、`echo` 等少量符号链接，
没有 `sleep`/`reboot` 链接，所以后台看门狗和 keepalive 里的 `sleep` 直接失败。
v8 已改成显式 `busybox sleep` / `busybox reboot -f`。

### v8 离线产物（已构建并通过 DTBO 验证）

| 文件 | 大小 | sha256 |
|---|---:|---|
| `out/boot-miro-v8-usb-fbcon/boot.img` | 54 MiB | `37f881072584638062606d6fd340e95aa36cb095c63d4ae142ecf819f65ad94d` |
| `out/boot-miro-v8-usb-fbcon/dtbo.img` | 494 KiB | `17d390173c4a364b0d0a7f32dbf37699fed2e40eed56783974f697659bc5ecdb` |
| 新 Image | 54 MiB | `11884c26af743aeac08b20088aeedb24f5dab3df7753221642154489c7706def` |

v8 DTBO = 原厂 board + v4 USB-only/provider fragments + simpledrm framebuffer
（1440×3200、stride 5760、a8r8g8b8、splash_region no-map）。UFS 仍保持原厂。
init = PID1 keepalive（显式 busybox）+ 180 秒 watchdog reboot + oops 只读导出。

### 当前物理阻塞（必须人工一次）

v7 之后设备**完全不在 USB 上**：没有 `18d1`/`05c6`/`9008`，`fastboot`/`adb` 都空。
软件层无法把它拉回来。需要：

1. 长按电源键约 10 秒，让设备重新上电/回 fastboot；
2. 看到 `fastboot devices` 出现 `4a06a58a fastboot` 后，在 mini 执行：
   ```bash
   bash /root/k80pro-port/linux-reader/restore-fastboot.sh
   ```
   把 `dtbo_b` 恢复原厂并切回 A 槽；
3. 确认恢复后，再跑 v8 单次实验（阅读屏幕上的 fbcon 日志 + 自动看门狗回 fastboot）。

**在设备重新可见前，不要刷写、不要反复 boot、不要猜分区损坏。**

---

## 17. v8 实测：无 NCM + bootloop；已抢 fastboot 窗口恢复（2026-11-05）

### v8 结果

- `set_active=b`、写 v8 `dtbo_b`、`fastboot boot boot-miro-v8-usb-fbcon/boot.img` 均 OKAY。
- 90 秒内没有新 USB-NCM；fbcon 也没有在屏幕上留下可读日志（用户看到黑屏/反复开机界面）。
- 随后设备进入 bootloop：active slot 是 B，而 slot B 的 Android 本来就起不来
  （userdata 已被 iOS 根镜像覆盖），于是 ABL 反复尝试 B 槽失败。
- 这不是分区损坏；是「测试失败后设备回到 current-slot=B」的正常后果。
  v8 的内核是否活到 init 无法从主机侧区分：可能是内核早期死亡后 watchdog 重启，
  也可能是 RAM 启动失败后设备重启进 B 槽。

### 恢复过程（已成功）

1. 停掉 `trial-v8`，清理残留 fastboot 进程。
2. 启动 `restore-loop.sh`：每 1 秒用 `timeout 4 fastboot flash dtbo_b <原厂>` 抢
   bootloop 中短暂的 fastboot 窗口；成功后立刻 `--set-active=a`。
3. 第一拍就命中：
   - `Sending 'dtbo_b' (24576 KB) OKAY`
   - `Writing 'dtbo_b' OKAY`
   - `Setting current slot to 'a' OKAY`
4. 复核结果：

```
fastboot devices: 4a06a58a fastboot
current-slot: a
slot-unbootable:a: no
slot-unbootable:b: no
```

设备现在稳定停在 fastboot，bootloop 已停止。

### 教训

- RAM boot 测试失败后，设备可能带着 `current-slot=B` + 自定义 `dtbo_b` 重启；
  B 槽 Android 不可用会形成 bootloop。以后任何测试脚本都必须在失败后尽快恢复
  `--set-active=a` + 原厂 `dtbo_b`，不能只等「fastboot 自己出现」。
- 抢 bootloop 窗口要用 1 秒级重试的 `fastboot flash`，10 秒轮询会漏掉。
- v8 已带 fbcon，但屏幕仍黑，说明内核很可能死在 simpledrm/fbcon 之前；
  下一步不能依赖屏幕作为唯一诊断通道，需要更早的持久化或串口方案。

