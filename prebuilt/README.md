# Prebuilt Mainline Kernel Artifacts for Meizu PRO 5 (`m86`)

Place outputs from `kernel-android/` (`android17-m86` branch) here together from the same build:

- `Image` — Uncompressed ARM64 kernel Image (`text_offset = 0x80000`, `0x40080000 + image_size <= 0x42000000`)
- `exynos7420-m86.dtb` — Raw FDT for the 4 MiB DTB partition (or embedded DTB)
- `modules/*.ko` — Loadable kernel modules installed into `/vendor/lib/modules/` via `BOARD_VENDOR_KERNEL_MODULES`

Always update `Image`, `exynos7420-m86.dtb`, and `modules/*.ko` together so vermagic and symbol CRCs match.
Keep `Image + ramdisk <= 25,161,728` bytes (24 MiB PRO 5 `boot` partition limit minus 1 page).

## Currently Staged Build

- **Kernel release:** `6.6.144-m86-a17+`
- **Toolchain:** `Ubuntu clang version 18.1.8 (20ubuntu8)` + `Ubuntu LLD 18.1.8` (`LLVM=1 LLVM_IAS=1`, `CONFIG_RELR=y`, `--fix-cortex-a53-843419`)
- **ELF relocations (`out-kernel/vmlinux`):** `.relr.dyn` = `47,576` B (`46.5 KiB`, `100,509` packed relocations), `.rela.dyn` = `120` B (`0.1 KiB`) — down from `2,910,696` B (`2.78 MiB`) under GCC 9.4 / `ld.bfd` 2.34
- **Kernel branch / base commit:** `android17-m86` @ `cea5a5c15` + Post-Phase 2.1 UX/hardware fixes uncommitted tree (Issue #1: `exynos7420-m86.dts` LP5562 front white LED `led@3` `reg = <3>` W-channel without `heartbeat` default-trigger + `leds-lp5562.c` Engine 1 hardware breathing `blink_set` -> W channel; Issue #2: `exynos7420-m86.dts` root `m86_battery` `simple-battery` `3050 mAh` / `3.4..4.352 V` + `monitored-battery` on `gauge@55` & `bq27532_battery.c` read-only `state_of_health` cmd `0x1c`; Issue #3: `isl29125.c` Low/High auto-range ALS starting in 375 lux Low Range with `0xCCCC`/`0x0500`/`64` hysteresis thresholds & mutex safety; Issue #5: `panel-samsung-s6e3fa3.c` extended backlight `0..300` with flicker-free native Android 17 auto-HBM at `256..300` and effective `hbm` sysfs visibility; Wi-Fi STA link speed fix: `brcmfmac/cfg80211.c` `brcmf_cfg80211_get_station()` `rspec` + `BRCMF_C_GET_RATE` link bitrate reporting)
- **Vermagic (all 37 modules):** `6.6.144-m86-a17+ SMP preempt mod_unload aarch64`
- **Core artifacts:**

| Artifact | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `Image` | `18,089,992` | `1b16b5e3381ef24823b03c825fe619ec4207cbfd45d505ecda6180371cfeb3a4` |
| `exynos7420-m86.dtb` | `76,080` | `8c96fe46002233e150ad87efa116b654cdf0bbf51870108595e97842cf376bab` |

- **Modules (`modules/*.ko`):** `37` active modules from `out-kernel/modules.order` (`3,365,832` bytes total)
- **Aggregate SHA256 (`LC_ALL=C shasum -a 256 *.ko | shasum -a 256`):** `2eacd78329242dbe584d57d15c3eb3fdf6bbbe09992a7f2c604e4eb0dc5074ea`

### Staged Module Checksums (sorted)

| Module | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `brcmfmac-bca.ko` | `5,640` | `a45f979a8c26340baa30922d872991bfba67fbb5b13656e6a6055725b583872b` |
| `brcmfmac-cyw.ko` | `6,824` | `33d9b0a0253ecb9a00c52f3be60d4bb34f8d1aee723edf6dfec3e1bb7eb0ef45` |
| `brcmfmac-wcc.ko` | `5,840` | `e2c8a9c707ebede7505585f9dc5b0557cf031e770a08a3e4395544038a77b27e` |
| `brcmfmac.ko` | `338,752` | `0ad80deb95aacd12d991e8e6654a9cb4b63121e30d7dace3900ab61d774533e3` |
| `brcmutil.ko` | `16,664` | `499e92d71271087b7b8ea05b3dc71a6280917c8838a121ced2b8c245dddc00d3` |
| `cfg80211.ko` | `1,354,360` | `c7f3d32dec9421968bace5f25851357f6466fb2b2c32ee54d9910a88c4bf0428` |
| `chacha-neon.ko` | `17,024` | `fc0761c9b5d557d6908dedcecc6951335dd701c70d010ac8f9b387c6997c0df4` |
| `dns_resolver.ko` | `17,640` | `a3260c8acbc12c2938e0b07d6e02d3ab7e96952eabd63525c1bc405aa56e5ac1` |
| `exynos-mipi-lli-mphy.ko` | `16,656` | `b73a3a75dea6b06c16388de2c03b009c5738f067a6f3d7a05da781a6e519864c` |
| `fimc-bns.ko` | `26,920` | `2d05b52797631fa7a8414d64bf34de86c460480fc3d568b8bcce1f7e56562f0f` |
| `imx-mipi-csis.ko` | `28,984` | `18a035b9f758093eb00b7fe8161baa73fd21a9905ae9c86d7aa05f2cb289c22e` |
| `imx230.ko` | `38,568` | `802717aa2bc81dbb33973ceef965a559f0dc25081b94b165405f32ecf1fb0a3c` |
| `ip6_udp_tunnel.ko` | `7,776` | `31004b8da824ae73a81ef91a1e5dd42efd08f889582c44772e8b40d1e446dade` |
| `libchacha20poly1305.ko` | `13,112` | `e4f511842c8a708a59ab7c44a646e22090e3e323ed449df9a88916e6d28c3abe` |
| `libcurve25519-generic.ko` | `33,760` | `01c73ff7833c8dd413d6c2c06185db45404440f502b8a270791238a8a4a89745` |
| `libcurve25519.ko` | `4,832` | `6327c2c0f155af8142d2eb3b890eb2a3dbe2c5748df79bf1fc6ece16e2596ded` |
| `mc.ko` | `64,936` | `710e435264158946208bab845f8a444112a8b4c3c01614af33e753ab367585e5` |
| `mipi-lli.ko` | `53,856` | `dd501d58a62862a9a2185e0f3f98acfd012ee8559a0678b35c5060eb9746b9cc` |
| `modem_if.ko` | `180,648` | `0e220c40a2e458e5e0d08a8699ee57d8ee622206c1ce6d9bbf5b06f162d656e0` |
| `modem_spi_boot.ko` | `14,840` | `5cd541c4ad99e1968b280d98aeab17a2e7b5145342cf0a770383b217424b25cf` |
| `ov5670.ko` | `31,816` | `9a2825d11be3bf0ae753094a4bc852ce2cf7eec204b4320ea998e52f7d136cfc` |
| `poly1305-neon.ko` | `14,160` | `bc64c7ae0b900e1b07bc0e5ff63077891ed2cb0aeca51006f7d5d3e1377d4e82` |
| `s5p-mfc.ko` | `215,640` | `0ab5855e7d10aba690bbad11ae26df082c55709cc54a432ac6c45e04d438a555` |
| `snd-seq-midi-event.ko` | `12,400` | `65f0d059c0658dd98f8663822a95c3102ab54cbb241f036eb25ae8ef0b0d7486` |
| `snd-seq-midi.ko` | `15,272` | `5781c92548b73fe74f1782c76d8960a02ab2d48220b2abf105805db7406334e7` |
| `snd-seq.ko` | `107,024` | `57e92830398c6562a8a4157215c9d5c7f67630e428b3357047717e3227061870` |
| `udp_tunnel.ko` | `26,368` | `e35c15d8d1478bb0023f8b9b179a68ea451c25f76762326b6021a03f38c32d31` |
| `v4l2-async.ko` | `22,064` | `dc99dea61d24be5f3bedf820c779849c505ed6a8f93e38609d3807d5f4cd7e78` |
| `v4l2-cci.ko` | `7,848` | `9616b306ddbf9acafb905445248052dc9e3d9a3b5d6f9a87866e64dea686dea3` |
| `v4l2-dv-timings.ko` | `34,080` | `381bd321eacc988d60a72e70f1b7bee6c23a8d4a2c709fa9420a3359a3273af1` |
| `v4l2-fwnode.ko` | `19,808` | `b76206f66dc5ca5236ec2391d92feef6ffc4a421b40b5b8ec12c5b5ece12fcf3` |
| `videobuf2-common.ko` | `83,048` | `c5bbd193b27b3e6d0d8f14be36cbe2002e853ecf97d94339f4a1d52d02491c03` |
| `videobuf2-dma-contig.ko` | `18,160` | `a4dab70c190c2fca21f81aebc8dbf9bbf56b1053983dd5d4c2b3291261ac8b10` |
| `videobuf2-memops.ko` | `6,536` | `a7f99c084f4a9426b587cac1a1e2285e880e694ddb0c953b436383c92ad86dcb` |
| `videobuf2-v4l2.ko` | `34,448` | `1e63a8602fd08491a47c653046e63fc75341c6aabf6b70b08a9cc573be0b35be` |
| `videodev.ko` | `374,016` | `4087182f9204c76823aa1f2a9d7eb6556ab7e800c779d95136fb28e666ef407c` |
| `wireguard.ko` | `95,512` | `15b4b1856378e17bcbb1668e315d673c9c549e36756cabf3586a7974228fa4fc` |
