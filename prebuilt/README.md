# Prebuilt Mainline Kernel Artifacts for Meizu PRO 5 (`m86`)

Place outputs from `kernel-android/` (`android17-m86` branch) here together from the same build:

- `Image` — Uncompressed ARM64 kernel Image (`text_offset = 0x80000`, `0x40080000 + image_size <= 0x42000000`)
- `exynos7420-m86.dtb` — Raw FDT for the 4 MiB DTB partition (or embedded DTB)
- `modules/*.ko` — Loadable kernel modules installed into `/vendor/lib/modules/` via `BOARD_VENDOR_KERNEL_MODULES`

Always update `Image`, `exynos7420-m86.dtb`, and `modules/*.ko` together so vermagic and symbol CRCs match.
Keep `Image + ramdisk <= 25,161,728` bytes (24 MiB PRO 5 `boot` partition limit minus 1 page).

## Currently Staged Build

- **Kernel release:** `6.6.144-m86-a17` (`#9`)
- **Toolchain:** `Ubuntu clang version 18.1.8 (20ubuntu8)` + `Ubuntu LLD 18.1.8` (`LLVM=1 LLVM_IAS=1`, `CONFIG_RELR=y`, `CONFIG_SHADOW_CALL_STACK=y`, `--fix-cortex-a53-843419`)
- **ELF relocations (`vmlinux`):** `.relr.dyn` = `34,240` B (`33.4 KiB`), `.rela.dyn` = `120` B (`0.1 KiB`)
- **Kernel branch / commits:** `android17-m86` @ `0d4ad78b5` (`3a56c7d6d..0d4ad78b5` on top of earlier Phase 1–5 bring-up):
  - `aed76172f`: `gpio_keys` S2R short-press wake key drop fix (`debounce-interval=10ms`, `EV_ACT_ASSERTED`, atomic `wakeup_pending`, immediate sync + 500 ms wakeup event).
  - `f194efe75`: UFS `ufshcd_force_reset_auto_bkops()` error propagation retry + `exynos_ufs_dev_hw_reset()` readback barriers and `tRST_R` settle delay.
  - `8be57f076`: `sec-core` S2MPS15 `resume_early()` maple regcache drop, `s2mps11` post-sleep LDO10/BUCK6/LDODSCH4 restore, and `panfrost_job_timedout()` register diagnostics.
  - `049ea85c8`: `exynos7420_g3d_restore_ema()` reads `>=700mV` ASV eFuse MCS setting instead of hardcoded `0x31`.
  - `a39c7ac9a`: `brcmfmac` propagates fatal resume dcmd errors (`-EIO`/`-ETIMEDOUT`/`-ENODEV`) to `brcmf_fw_crashed()` recovery.
  - `a1e83fced`: `m86_android17_defconfig` enables `TIME_NS`, `BINFMT_MISC`, `DEVTMPFS` (keeping `DEVTMPFS_MOUNT=n`), `MACVLAN`, `IPVLAN`, and raises `DPM_WATCHDOG_TIMEOUT=12`.
  - `5513995a5`: `bq25890` & `bq27532` skip redundant S2R resume `power_supply_changed()`/polling wakelocks when unplugged and unchanged.
  - `5a4e3633c`: `cwmcu` wires FW 3.0 hardware `SIGNIFICANT_MOTION` (`id=16`, `NonWakeUpHandle`, `IRQ_GESTURE` `0x24`/`0x25`) as `events/in_activity_thresh_rising_en`.
  - `fbe74460a`: `exynos7420-cpufreq` avoids S2R resume TMU `-EAGAIN` spam and 800 MHz clamp via cached suspend temp and `PM_POST_SUSPEND` refresh.
  - `d76e57a28`: `es9018k2m` deferred power-down avoids 300 ms synchronous discharge + Custom FIR reload stalls; `m86_wm8998` adds `bus-int` 200 MHz audio PM QoS floor.
  - `5ca7a354f`: `bq25890` & `bq27532` fix 0% deep-discharge charging, shutdown POR reset matching Flyme `bq2589x_shutdown()`, and aged-cell `SOC=0` lockup guard.
  - `a39be4a6d`: `panfrost` exposes read-only `panfrost_meminfo` sysfs node for pure-AIDL `IMemtrack` per-process GPU memory stats.
  - `87b18be45`: `tfa989x` adds RAM-only TFA9890 CoolFlux DSP loader/profiles (`Bypass`/`Music`/`Speech`), MTP/OTP write-blocks, active-HIGH `UVDS` check, and warm resume.
  - `ee43b8fe7`: `fpc1155_mback` aligns SPI4 clock to 10 MHz, adds 4-way 500 ms CPU/MIF/INT PM QoS boost, and switches to rising-edge IRQ.
  - `725546a61`: `panfrost` grants SystemUI `DRM_SCHED_PRIORITY_HIGH` regardless of UID and guards both JS0/JS1 `HEAD_NEXT` preemption.
  - `d777f267d`: `exynos7420-cpufreq` & DTS calibrate thermal backstop thresholds (`72/78/84/88°C`) and cap CPU/ISP-to-GPU cross-throttling at 544 MHz.
  - `0d4ad78b5`: `bq25890` fixes PRO 5 PMID-cascade `IINLIM` split (`MAIN` gets full total budget, `AUX` `<= budget/2`), enables 5V/3A PD dual charging, and adds dual-only `60 mOhm / 96 mV` IR compensation.
- **Image & TWRP headroom:** `Image` `18,350,088` B (`17.50 MiB`); BOOT headroom `6,811,640` B (`6.50 MiB`).
- **Vermagic (all 61 modules):** `6.6.144-m86-a17 SMP preempt mod_unload aarch64`
- **Core artifacts:**

| Artifact | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `Image` | `18,350,088` | `0ebb17267ad4983e62d37811c46d6beea291eccca4541f278caa533ef1b8e360` |
| `exynos7420-m86.dtb` | `84,888` | `b3ec7c8ecfbf00b2838d8d6bf9798c5f739e36999f9474e8abd7d8ac20125cf6` |

- **Modules (`modules/*.ko`):** `61` active modules from `modules.order` (`6,775,248` bytes total)
- **Aggregate SHA256 (`LC_ALL=C shasum -a 256 *.ko | shasum -a 256`):** `bfc07862b3b7651895d1557a10bc1cfc7fdb1e6fc32e6ac671ff6bd660d3e0b9`

### Staged Module Checksums (sorted)

| Module | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `arizona-i2c.ko` | `10,688` | `be5579cf9bd017b44e23d1bfacff0c3c87574b03f6a7f6c14f9b47fd2c9cfc33` |
| `arizona-ldo1.ko` | `14,304` | `40dc125213a15e9f4f667668cb42351dcf3a917af512025d64f61d81496ac8b8` |
| `arizona-micsupp.ko` | `13,896` | `afa92650aba592548562d25480dced6c859d7d81c4a2c9c1a97365f04057cb30` |
| `arizona.ko` | `55,152` | `36e721b9cd9a9f55eebc06675fe6fd729f4504959de67ac6555c0875beba2cca` |
| `bluetooth.ko` | `725,880` | `f490797e607a551c32d57ba5e567aab2b012d6b9770efa19309882a9c7a66fc5` |
| `bnep.ko` | `35,856` | `ff5a34ddf5c3451f3a83b605acfe6b16bbed94ca0f1b2164ac9e421e9eb42618` |
| `brcmfmac-bca.ko` | `5,704` | `c1bad8bdcfed5a9309737abf83e555ec3a1069d7e443dcc208c75e4d64afa712` |
| `brcmfmac-cyw.ko` | `6,952` | `fa5af59bdbc4b89e04f19049f36bdaff0c4a54baa7b6d2b843067fb392e20801` |
| `brcmfmac-wcc.ko` | `5,840` | `d665e479d764764c7b072ce3e6afa62ea0659b5ab41bfdbc7c57b9e38801c1ab` |
| `brcmfmac.ko` | `359,624` | `b47750ddf76ca5b6aafb4f87e091bf91009366be8bd14887c590088f8a91faf5` |
| `brcmutil.ko` | `16,792` | `e47ceab8f68b1b3485814ccb6ec92bb1c6bc2bebdcda15c65febbe338eea1f08` |
| `btbcm.ko` | `22,616` | `1d0546483aae5e58b5fb3e5a0c05f007705314edfecc62e69739112560c4e6c2` |
| `cfg80211.ko` | `1,469,392` | `21af7829ccc91d1f7272601fc51cc361e692599d8e85547135d8e4f72bd334f9` |
| `chacha-neon.ko` | `17,368` | `b91508d592e38842b00ff42ec7a514c11202cf9ba5e7aa2200a77f2ea384f52a` |
| `cmac.ko` | `9,528` | `1243b1a0a43c12fe65ad78b7f3ea018f33cfb36297b8d87aeb500eb827290e1c` |
| `dns_resolver.ko` | `18,080` | `f5d76f234ccca8e07f1898762a67c88a5812e3c10ffdd047c21bde0e04fd2ce8` |
| `ecc.ko` | `34,448` | `5b3f71da36a3e34eb299249f2bb0184171fa08ddc671130b380ffb4b6663a71a` |
| `ecdh_generic.ko` | `12,848` | `60b37a7a94440e1ee5ed8d4ca6a6b8c329202428b6ada4d1f97e23b8f5090660` |
| `exynos-mipi-lli-mphy.ko` | `16,720` | `80bb03e6dec9d9735497676435ad46987013a9f0d15d00fea95354197d94b6b4` |
| `fimc-bns.ko` | `29,104` | `feaff3e7d64d1c4c0b959d880d322089cdd0071eca02dbf98a415955ba245153` |
| `hci_uart.ko` | `54,904` | `dde280c91e7a8fa72b44e65660094892bc39958ed15a9aff90b1c404068c5bc7` |
| `hidp.ko` | `39,528` | `b3a3cbffd58bfb52828e4658642c3aa7fb1353e6b17b282eabef06254285ebb8` |
| `imx-mipi-csis.ko` | `29,824` | `61b910e5b31ebcf68f07e0b7c87e36aee8e83fc39a010b8e102226bc2486b638` |
| `imx230.ko` | `39,864` | `5a06621fbce1f1ab4f65d180dcdc9e63aba97c445c78888e9b1a79da129af467` |
| `ip6_udp_tunnel.ko` | `7,928` | `1a74e222087caa4b1abd7fc4f53058c807a1c953644254b2702ccc1dbdd6fbf6` |
| `libchacha20poly1305.ko` | `13,664` | `7811010362ff3cd66a3d9c86f464adee7109ed194b53e3b8d2266a1ccf5285e6` |
| `libcurve25519-generic.ko` | `34,976` | `0cab8ab1bdbe3c393166627ce36f84bec927677b8546ce55262ce05db3f73e17` |
| `libcurve25519.ko` | `4,832` | `f2755027bff9b3f5ff9536a2f54801007c7322bcad3cd94303a230670107cd59` |
| `m86-bcm47531-gps.ko` | `17,400` | `e54a5b56a816f2cf47fc32f01bb763f0c79d4920eda62c0efebd84c7d94e2f3f` |
| `m86-fp-secbuf.ko` | `19,576` | `e7685fd3ddf7048e32f8a8ccac31867a1807443f789473e19f02fbb0ed36647e` |
| `mc.ko` | `76,704` | `83bc955af8a457940f0a12647739d2a6af7eb49c2944a0a2a94dd52f1c0341c8` |
| `mcDrvModule.ko` | `77,568` | `7043d3fa6606d083efecb92f4613e8377bfb2c1fa2c3c305de0a0b898149ca77` |
| `mipi-lli.ko` | `56,160` | `4974606cacb6283a12b3c79c69891c7c1c84fe3e021f5e256bf4aabff787f506` |
| `modem_if.ko` | `201,168` | `fbf8488121eb0c52dbb664c40b5ea22bc1070723805ef087f135b8cfcf9ba6f9` |
| `modem_spi_boot.ko` | `16,000` | `fbf91fe9c2ac805d118f5160a8484f5006acdbe3fe7cdd5815e01a7104be6ba4` |
| `ov5670.ko` | `32,384` | `94cf757ba47286e79d18306175a236e8e90cc64b9236972b031ac967357c08c5` |
| `poly1305-neon.ko` | `14,224` | `7e20c139a1a33152e797acf0f4329cec1552fad6ef79fd407cead73acb747841` |
| `rfcomm.ko` | `81,160` | `d97f48b9f96684952bc98cface7df18f21eb44ed077ef0a487c5bc786e5e2f51` |
| `s5p-jpeg.ko` | `66,584` | `5c5670bdb26a1aa75590739a9ebf2d76c299a51cc32999c81259144ebad8af92` |
| `s5p-mfc.ko` | `226,104` | `cfb1628e18682b26742f8603bf7d22b777aa7e110d65152a51fcbb32e3367c21` |
| `snd-seq-midi-event.ko` | `12,928` | `96f7f8453220d53475a9ec4ab5321481d862c6505e347baa7455f48184b724d7` |
| `snd-seq-midi.ko` | `16,048` | `ea8e88536d7db50ae69c49a97a5ca6c6c428453aef2fd1513473f19af87dbb6e` |
| `snd-seq.ko` | `123,208` | `403b38e8125a4508633d6d5fb33ac06e16bb2621ad3de7b7879098d6f6480ceb` |
| `snd-soc-arizona.ko` | `92,720` | `10e9f14cb7bbb54045a01d47a5ac5a4b3797b3228f6ef3bc44147b734d328293` |
| `snd-soc-es705.ko` | `35,528` | `191ac1c205465899a34c96535e50e8f4dc20f7eb7073f6e4770759e9b7394655` |
| `snd-soc-es9018k2m.ko` | `32,968` | `13c7e0e5a43682729ee38d8beab5a0b2d6291218ab8f5c5381d3373c309cac9b` |
| `snd-soc-m86-wm8998.ko` | `38,152` | `eff500dcc669f6ca9d1d68f4ae49f1aeef58b117d58be91af9754196cc6b896d` |
| `snd-soc-tfa989x.ko` | `32,616` | `881dcde4fe718a8f7bd452c26be1450e4feab05eacf64c05770244fb3674e655` |
| `snd-soc-wm8998.ko` | `1,582,072` | `3c6ddf1651db31aa5d26d3bf8b5695298a34f7b7f3304b5739267676c0328c0d` |
| `udp_tunnel.ko` | `27,112` | `fd5f3f1c8d3d01336680fb28506ef67decab4b49a0dd3484abba432a15698690` |
| `v4l2-async.ko` | `22,320` | `5852de619a10ede819bebacf070b0671127c8e3c781a6f5d20beb9bd109827d5` |
| `v4l2-cci.ko` | `8,176` | `3ad042c572272b566f52760c36d5f7c1616672bd28d0df44ae29b71bb7677785` |
| `v4l2-dv-timings.ko` | `34,480` | `ef3e3dbf8a4e2bb5ef4b05c361359151904254862adf0974741006d2da34b94c` |
| `v4l2-fwnode.ko` | `20,416` | `20b2c48d9ece7bda123814eba642dda1a6c3b0529f44cfae752ea51f538c4fd0` |
| `v4l2-mem2mem.ko` | `44,520` | `32d69a03c8c361ce8a65a31f486425e7b0aa0ba82d33075a5ea9b34e6c4952d4` |
| `videobuf2-common.ko` | `85,928` | `a432ef69c9d538ecee21fa766ef53f64cf202401fd2f698f710029b75bcdb981` |
| `videobuf2-dma-contig.ko` | `18,528` | `4037be6af52a0c723bc303ec4d301e79e628de9bf017212f53ab60cb6c140e29` |
| `videobuf2-memops.ko` | `6,536` | `1ad6a26519f88223fff4a30333b827adcd9bb82c6efb8bbda9a038ce5ece9548` |
| `videobuf2-v4l2.ko` | `35,288` | `03b1240a4c65b3dac36ab7a8061f8ef2d2164182471ef24f9b595a26c93efea0` |
| `videodev.ko` | `414,512` | `86466677dc1033c34901b6e0779e369db796016b4759c29e1de7e505745c9163` |
| `wireguard.ko` | `99,848` | `2c0f5ba6a9a910479b80dc5e9cbfb0189ec99b60f3f621d01a881dd034f25590` |
