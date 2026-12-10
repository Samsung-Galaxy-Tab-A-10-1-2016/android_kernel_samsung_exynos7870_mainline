# gtaxl / gtanotexl mainline kernel status

## Base

- Upstream base: `a3y17lte-mainline/kernel_samsung_exynos7870` @ `lineage-24.0`
- Kernel version: **6.18.33** (Linux mainline-based, Android/GKI patches included)
- This repository is a fork of that tree. Only the `lineage-24.0` branch is kept.
- Already present: `exynos7870.dtsi`, `exynos7870-pinctrl.dtsi` and 6 board DTS files
  (`a2corelte`, `a3y17lte`, `j5y17lte`, `j6lte`, `j7xelte`, `on7xelte`).

## Current status

- **No `gtaxl`/`gtanotexl` board DTS yet.** The tablet is not bootable from this tree yet.
- No device-specific vendor drivers from the old 3.18 tree have been ported yet.
- This is a starting point for experiments, not a finished ROM kernel.

## Planned work

1. Create `exynos7870-gtaxllte.dts`, `exynos7870-gtaxlwifi.dts`,
   `exynos7870-gtanotexllte.dts` and `exynos7870-gtanotexlwifi.dts` using
   `exynos7870-j7xelte.dts` / `exynos7870-on7xelte.dts` as the closest same-SoC reference.
2. Cross-check panel, battery, MUIC, Wi-Fi (QCA9377), audio and touchscreen nodes against
   the official Samsung source archived in `samsung_stock_sources` (`kernel/` branches
   `sm-t585-eur`, `sm-t580-eur`, `sm-p585m-latin`).
3. Build kernel-only first (`make ARCH=arm64 ...`) and collect logs.
4. Only after a clean build: integrate with LineageOS device trees and test.

## Reference repositories in this organisation

- `android_kernel_samsung_exynos7870` - maintained 3.18.140 LineageOS kernel
- `samsung_stock_sources` - unmodified official Samsung sources (3.18.14)
- `android_device_samsung_*` - device trees for all four variants
- `gtaxl-framework-patches` - patches that work around the missing eBPF in 3.18
  (a 6.18 kernel provides native eBPF, so those should not be needed here)

Do not replace or overwrite the maintained 3.18 kernel with this tree.