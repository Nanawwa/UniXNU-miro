# SM8750 USB debug console: hardware resource record

Input for porting `QcomXnuUsbDebug` (the CDC-ACM console alioth uses) to this
board. Upstream's `docs/porting-other-socs.md` requires this record before any
config is written: every value needs a source, and unconfirmed values stay
marked as such.

Source of every value below: the phone's own firmware device tree,
`k80pro-vendor.dtb` (519372 bytes, extracted from the stock firmware), nodes
`/soc/ssusb@a600000`, `/soc/apps-smmu@15000000` and
`/soc/clock-controller@100000`. Android's driver binding for the same nodes is
the `qcom,dwc-usb3-msm` + `snps,dwc3` + `qcom,qsmmu-v500` triple, which matches
the upstream backend's expectations (Kalama-style GCC, QSCRATCH, non-secure
QSMMUv500, SMMUv2).

## USB controller (DWC3)

| Item | Value | Notes |
| --- | --- | --- |
| Wrapper | `ssusb@a600000`, `qcom,dwc-usb3-msm` | base `0xa600000`, size `0x100000` |
| TCSR dyn_en_dis | `0x1fc6000`, 4 bytes | `reg-names = "core_base", "tcsr_dyn_en_dis"` |
| DWC3 core | `dwc3@a600000`, `snps,dwc3` | core register window `0xa600000` + `0xd93c` |
| DWC3 IRQ | GIC SPI 133 (`<0 0x85 4>`) | wrapper also has pwr_event + 3 PHY IRQs |
| PWR event IRQ | `<1 0 0x82 4>` | PDC interrupt |
| PHY IRQs | dp_hs `0x26 0x0e`, dm_hs `0x26 0x0f`, ss `0x26 0x11` | `<4>` each |
| **`dr_mode`** | **`"otg"`** | **not `device`** -- see the risk note below |
| `maximum-speed` | `super-speed-plus` | |
| core clk rate | `0xbebc200` (200 MHz), hs `0x3f940ab`, disconnected `0x7f28155` | |
| GSI event buffers | 3 | `qcom,num-gsi-evt-buffs`; GSI offsets `0xfc 0x110 0x120 0x130 0x144 0x1a4` |

## Clocks and power (GCC)

| Item | Value |
| --- | --- |
| GCC base | `0x100000`, size `0x1f4200` (`qcom,sun-gcc` + `syscon`) |
| USB clocks | phandle `0x35`: `core_clk 0x9c`, `iface_clk 0x0b`, `bus_aggr_clk 0x03`, `utmi_clk 0x9e`, `sleep_clk 0xa1` |
| USB reset | phandle `0x35`, index `0x18` (`core_reset`) |
| USB3 GDSC | phandle `0x65` (`USB3_GDSC-supply`) |
| PM QoS latency | 2 |
| Interconnects | `usb-ddr`, `usb-ipa`, `ddr-usb` (three paths, see the node for the phandle tuples) |

## PHY

| Item | Value |
| --- | --- |
| eUSB2 PHY | `hsphy@88e3000`, `qcom,usb-m31-eusb2-phy`, size `0x29c` |
| EUD enable reg | `0x88e2000`, 4 bytes |
| EUD detect reg | `0xc278000`, 4 bytes |
| PHY clocks | `<0x36 0x1b>` (`ref_clk_src`), `<0x5d 0x02>` (`ref_clk`) |
| PHY reset | phandle `0x35`, index `0x13` (`phy_reset`) |
| PHY supplies | `vdd` (`0xd6d80`), `vdda12`, `vdd_refgen` |
| USB2/3 PHYs | `usb-phy = <0x346 0x347>` (eUSB2 + SS) |

## DMA / SMMU

| Item | Value |
| --- | --- |
| apps SMMU | `apps-smmu@15000000`, `qcom,qsmmu-v500`, size `0x100000` |
| IOMMU cells | **2** (`#iommu-cells = <0x02>`) |
| Page tables | `qcom,use-3-lvl-tables` |
| **USB SID** | **`0x40`** (`iommus = <0x7c 0x40 0x00>`) |
| SID owner | `anoc_1_qtb@16f2000`, `stream-id-range = <0x00 0x400>` |
| **IOVA width** | **36 bit** (`qcom,iova-width = <0x24>`) |
| handoff smrs | `0x800`, `0x02` |
| DWC3 DMA mode | `qcom,iommu-dma = "atomic"`, `dma-coherent` |
| Reserved DMA IOVA | `dwc3_mem_region`: `0x0-0x90000000`, `0xf0000000-0xffffffff+0x10000000` |

## Reset

PSCI conduit and SMC SYSTEM_RESET: **already verified on this board** -- the
timed-reset thread issues `0x84000009` via `smc #0` and ABL returns to fastboot
in ~112 s, repeatedly. So `QUD_PSCI_SMC_RESET` can be 1 rather than 0, but start
with 0 per the upstream guide and enable it after the log path is proven.

## Open questions / risks

1. **`dr_mode = "otg"`.** The upstream backend assumes the firmware has already
   put the controller in DEVICE mode. On this phone the stock DT says OTG, so
   either the UEFI DXE switches roles, or the kernel config must force device
   mode. **Unconfirmed**: whether `uefi-miro`'s DXE touches DWC3 at all.
2. **UEFI precondition.** If no DXE initialises DWC3 (power, clocks, PHY) before
   `ExitBootServices`, the kernel side has to do a cold start, which upstream
   explicitly says its "branch clock recovery helper" does not cover.
3. **IOVA 36-bit + upstream's 3-page table builder** assumes 2 MiB-aligned 32-bit
   IOVA and maps eight pages. Needs checking against the 36-bit width above.
4. GCC window is `0x1f4200`, larger than the `0x1f4200` we already declare? Our
   `sm8750.dtsi` says `0x1f4200` -- matches. (Earlier note said otherwise; this
   line records the correct value.)
