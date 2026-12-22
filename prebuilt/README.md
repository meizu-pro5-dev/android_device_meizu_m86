# Prebuilt Mainline Kernel Artifacts for Meizu PRO 5 (`m86`)

Place outputs from `kernel-android/` (`android17-m86` branch) here together from the same build:

- `Image` — Uncompressed ARM64 kernel Image (`text_offset = 0x80000`, `0x40080000 + image_size <= 0x42000000`)
- `exynos7420-m86.dtb` — Raw FDT for the 4 MiB DTB partition (or embedded DTB)
- `modules/*.ko` — Loadable kernel modules installed into `/vendor/lib/modules/` via `BOARD_VENDOR_KERNEL_MODULES`

Always update `Image`, `exynos7420-m86.dtb`, and `modules/*.ko` together so vermagic and symbol CRCs match.
Keep `Image + ramdisk <= 25,161,728` bytes (24 MiB PRO 5 `boot` partition limit minus 1 page).

## Currently Staged Build

- **Kernel release:** `6.6.144-m86-a17+` (`#93`)
- **Toolchain:** `Ubuntu clang version 18.1.8 (20ubuntu8)` + `Ubuntu LLD 18.1.8` (`LLVM=1 LLVM_IAS=1`, `CONFIG_RELR=y`, `CONFIG_SHADOW_CALL_STACK=y`, `--fix-cortex-a53-843419`)
- **ELF relocations (`out-kernel/vmlinux`):** `.relr.dyn` = `33,312` B (`32.5 KiB`), `.rela.dyn` = `120` B (`0.1 KiB`)
- **Kernel branch / commits:** `android17-m86` @ `f1e7113bc` (`5719a2695..f1e7113bc` on top of earlier Phase 1–5 bring-up):
  - `457930bcd`: Panfrost priority scheduler (`js0_slots=2`, `smart_next=1`, RT FIFO `pan_js`, `SurfaceFlinger` KERNEL / `SystemUI`/`Trebuchet`/`Launcher3`/`MiuiHome`/`1.raster` HIGH), explicit-sync Vulkan `JS1 || JS0` overlap, `panfrost_mmu` subslot bound fix, `panfrost_reset()` orphaned `done_fence` `-ECANCELED` signaling & `JS_*_NEXT` MMIO serialization.
  - `79c60fcae`: DTS `opp-544MHz` MIF `11648000 kBps` & `opp-700/772MHz` INT `3304000 kBps`, `panfrost_devfreq` `16 ms` polling + clean `pd_g3d` autosuspend (`bus-mif` idle `543 MHz` under `powersave`), `SYSTEM_SLEEP_PM_OPS` S2R ICC/OPP release, `panfrost_gem_shrinker` `seeks * 4`.
  - `412014008`: Shrinker-backed pre-zeroed & PoC-cleaned page pools in `system_heap` (`48 MiB` cap) and `drm_gem_shmem_helper` (`64 MiB` cap, `32 MiB` prewarm).
  - `cf9a279aa`: Bounded `1500 ms` `drm_atomic_helper` non-blocking fence wait, `M86_PANEL_EVENT_EARLY_PREPARE` parallel early touch wake (`~10 ms`, `0 ms` touch deadzone) + atomic `st_fts` IRQ balance, and `bq25890` 100% charge stability (`F_TERM_EN=1`, zero 5s charge/discharge oscillation).
  - `8eaa7f806`: DRV260x haptics aligned with stock Flyme 3.10 Immersion TouchSense `init.seq` (`vib-rated-mv=1779`/0x51, `vib-overdrive-mv=3602`/0xA4, exit standby after `DEV_RESET` before programming 0x16/0x17, `CAL_COMP=0x06`, `CAL_BACK_EMF=0xFF`, `CTRL4=0x30`, `1000 us` LDO wake delay).
  - `dddaa1c7c`: PCIe ASPM L1/L1.2 (L1SS), LTR, and CLKPM on `15660000.pcie` (`l1ss_enable`/`link_debug` sysfs; `-35.4 mA` measured battery idle savings).
  - `9cc1eb22c`: `brcmfmac` `pm2_sleep_ret` negative-timeout `u32` cast fix (default `100 ms`, clamped `10..2000 ms`, synced on dongle init & post-join) + RO `pm_debug` wiphy sysfs (`-221.5..-223.6 mA` connected idle, `-196 mA` quiet tail).
  - `4a059f296`: Drop stale `CLK_IS_CRITICAL` on `top_aclk_vpp0_400`/`top_aclk_vpp1_400` and `CLK_IGNORE_UNUSED` on `aclk_axius_usbdrd30x_fsys0x`.
  - `8dda155ab`: Enable 50 ms runtime autosuspend on `dw_mmc-exynos` with S2R `resume_noirq` MMIO guard and `runtime_resume` restore.
  - `dd17ac93b`: Safe Exynos 7420 USBDRD PHY `power_count` isolation + DWC3 exit/init ordering + `dwc3-exynos` runtime PM + remove `dis_u2_susphy_quirk`/`dis_enblslpm_quirk`.
  - `f1e7113bc`: UFS 2.0 active-mode Hibern8 + 50 ms clock gating (`UFSHCD_QUIRK_BROKEN_AUTO_HIBERN8`), clock-only `samsung_ufs_phy_clks_ctrl()` (all 4 PHY clocks), `dev_req_params` fix, ICC `800000 <-> 0 kBps` release, and `ufshcd_hold()` `current_work()` self-deadlock fix (`-58.5 mA` measured battery idle savings).
- **Image & TWRP headroom:** `Image` `17,117,192` B (`16.32 MiB`); BOOT headroom `8,044,536` B (`7.67 MiB`); conservative TWRP 32 MiB headroom `3.33 MiB`.
- **Vermagic (all 61 modules):** `6.6.144-m86-a17+ SMP preempt mod_unload aarch64`
- **Core artifacts:**

| Artifact | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `Image` | `17,117,192` | `15dd7ebf851df848d459f1fe48569842e95db52f208639cf1407393154ef9cb5` |
| `exynos7420-m86.dtb` | `84,856` | `1def69e8ae2b141c0e34251ef587dfe99876f761cd20ff5f1924d55f61380d89` |

- **Modules (`modules/*.ko`):** `61` active modules from `out-kernel/modules.order` (`6,450,992` bytes total)
- **Aggregate SHA256 (`LC_ALL=C shasum -a 256 *.ko | shasum -a 256`):** `a73f1d1a80449f9ab511dceb2e7f9ac64814fa4c150efac9796d3b7a4515d31b`

### Staged Module Checksums (sorted)

| Module | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `arizona-i2c.ko` | `10,688` | `091317e05e1a2d47b652f926be13abfcf425135f61ec6edd34e39e7a5a7a7df5` |
| `arizona-ldo1.ko` | `14,048` | `6f1db724d77ce741b49e5674dddf14d9bd129cdc4533d473fb96a9c020368237` |
| `arizona-micsupp.ko` | `13,744` | `8f581f7e54ba829fe2dc4291be16375b20334a2f9e53313a4d99e322468013ea` |
| `arizona.ko` | `54,488` | `9588b963d6ff949307b281c4ec1e9d732322ad803a8a6e6b43c52854fe6e08c3` |
| `bluetooth.ko` | `665,616` | `f2c2b4af27ae3bee0469373dfce4dbc7f78cddcbd9dade155eea9eb9b3528db3` |
| `bnep.ko` | `29,008` | `e3b7abecbee4d1955e0ed42a0af8b9d3a12a5da199d52f7ab41eefc784d25c16` |
| `brcmfmac-bca.ko` | `5,704` | `550365a5106066fe623305b0694ee0d4f70d31cddf6c415de5c211ec894a8721` |
| `brcmfmac-cyw.ko` | `6,824` | `4e3aeacd21ba39ab1f014c0bcc02c1a95f1465ed749bb68aa06211bbf1dbdf47` |
| `brcmfmac-wcc.ko` | `5,840` | `327f11a19bd6b284e8232ce74dcd34fb15fd0d889b705962363392f19f43c9af` |
| `brcmfmac.ko` | `345,792` | `f571c2f3b5e586d7611c32b4441168f34f009c732d6f8d29996afa9115cb6e51` |
| `brcmutil.ko` | `16,792` | `a34b2c0f9a0f6e7012b987213a0579b65c9b6022c93901f5e72aead02b8494d4` |
| `btbcm.ko` | `21,976` | `2f0b241c92ce834f8e3845732ffda1b6e37e209f3ab4e0b8e7abadc50395e0be` |
| `cfg80211.ko` | `1,365,688` | `c7c32dfd9bca4ae8ef54d3b841141a61baedf60bba775ccd594fcd786742b0c8` |
| `chacha-neon.ko` | `17,152` | `d9fc814a6c5c8941c459836cf18ceea10ae6b26ec1c3cb0f6e7859afc71700e5` |
| `cmac.ko` | `9,456` | `4665454e95399d1225dd5e105962fa3dd7402129776216bc20b6e596ccbec14a` |
| `dns_resolver.ko` | `17,704` | `4f49860fc7b302007809a6510dd6a628ff056c86a5aaaad94597876b5e85649e` |
| `ecc.ko` | `33,384` | `5165d6fe30c41837ba137f14746a445f54fe799bd5cd1f958b534e1a1ccf4f8e` |
| `ecdh_generic.ko` | `11,792` | `e68fe73f2e800e5564da1d280f277677c0b1a442094c3b0f8c42cf999d7bdb77` |
| `exynos-mipi-lli-mphy.ko` | `16,720` | `9e3f756b9ef1654f03cd14f4614a06d5bb8b32c5a5d5235c6d715ab15799a4c7` |
| `fimc-bns.ko` | `28,936` | `6483ae5fafc0dd3bc776dfdc04ed750bdb39888c8c59c780e3f95c7bb0b5f446` |
| `hci_uart.ko` | `54,640` | `56bb0e68924375c79aa2b0ca53da2eb2cdb1d9401371432849ffa551469b8f31` |
| `hidp.ko` | `32,976` | `799d4931649bc13dd2bae3ebd85b5df970897651be7755b3c9501c39dc83dfaa` |
| `imx-mipi-csis.ko` | `29,608` | `180fece7658114a25504fe8a40a6c75e3d23802a4f3c0e6764faba66b288b13a` |
| `imx230.ko` | `39,000` | `2db7c2e28cd27010043702ff1226392da37bd81c9fd8ad3f00c7614f04fe6f72` |
| `ip6_udp_tunnel.ko` | `7,776` | `041a5609e09791a595b468df3d442fa82db013f483bf0978144d08cb9a63326a` |
| `libchacha20poly1305.ko` | `13,176` | `1cc85d61536da0be008c6e59f488c5e3814405da74177cbe5f4b146a39aa1bf0` |
| `libcurve25519-generic.ko` | `34,400` | `4d55ac711072067284181876491ea5baebdc28286f2a39301aae46ee96c06f30` |
| `libcurve25519.ko` | `4,832` | `6327c2c0f155af8142d2eb3b890eb2a3dbe2c5748df79bf1fc6ece16e2596ded` |
| `m86-bcm47531-gps.ko` | `17,272` | `506c76f365d17457a0dbb04cd417559726d7c7a2ed65c70a03ecdf2efee65587` |
| `m86-fp-secbuf.ko` | `16,024` | `07f788c4d8c3acb13d00179e35ff0fa994b04358c3542db111c589ce11cbc207` |
| `mc.ko` | `65,576` | `9b7fc7ca1a743f1660b0730b6599158a6e601497d2004d59ff07b607515e4753` |
| `mcDrvModule.ko` | `73,504` | `3efb97d28a789062a81d122a3598e8433c631cc7c55cfc823c21703d1e8124da` |
| `mipi-lli.ko` | `56,008` | `25c11d91dcd12ef3df0b44db71b046703349af19ead3d1f40c9da4dd67c99664` |
| `modem_if.ko` | `187,120` | `d93dac9c2534229f615ca523d02620693997db8d21c882fec379c1a1cfec570e` |
| `modem_spi_boot.ko` | `14,816` | `47a3505fb9197cdcf6d5b9a5858b6c7d9f7a5f657c5dafaaae200b8e069e37f9` |
| `ov5670.ko` | `32,008` | `a8f9dd76469f6f62bdab0996cde98a7e861b27fa424d15dad160a0ec94b28702` |
| `poly1305-neon.ko` | `14,224` | `8d0c72f8724a0b7f30f4b5a60be6086d371e742d641092473907cdb75f17a4cc` |
| `rfcomm.ko` | `71,320` | `a530b7d9ad13e3a5aef2fead097e1a2e5987449dd26c147f8e18b2c5e30d9b47` |
| `s5p-jpeg.ko` | `66,392` | `fa52e01a2aa9e732b4786c3a67fd134a03125531a4ef93309f429968f08720c3` |
| `s5p-mfc.ko` | `224,600` | `648b781ed5c986376c9503f822ae0b8daa731fb3a033223f845443a13dbe1ccf` |
| `snd-seq-midi-event.ko` | `12,464` | `077b6f6a4371e224226eb7bd69b88039e08b5407ffb49d330280cd1e33f5a3bb` |
| `snd-seq-midi.ko` | `15,400` | `c19abda222cd2e8dd798c9386eb4c222adabde029d3cbeeb5a68021dac60b7b3` |
| `snd-seq.ko` | `108,432` | `26d181c2a70c84695c28b5bb195cc082e204e904db91028e826e374902df9f66` |
| `snd-soc-arizona.ko` | `91,408` | `43ed99575feff0f41772383492ca903c215e0573228b966cc71da0dcb77f59ae` |
| `snd-soc-es705.ko` | `35,080` | `8e5254eb8f56a2d799f294aef9f105977c0d07cb37e2e0b2aaa7dadb29f94ff4` |
| `snd-soc-es9018k2m.ko` | `31,496` | `4484541bce5268e9cc6175ad7288672d9d27db8cb506d951e7d7afe34028ed73` |
| `snd-soc-m86-wm8998.ko` | `37,696` | `0f01e18e2a3a88ba51128e3d5042b723fe7ad7eb7995fcb040935ac2522d3385` |
| `snd-soc-tfa989x.ko` | `18,832` | `becc695cff14c74a0c16c35ed96354721ac7483d78e4281ccd28103ee336157b` |
| `snd-soc-wm8998.ko` | `1,582,072` | `b725e19fd48dea20042ba5cc8c16e645b052cd7718afd1c27b86a3c9f79464c2` |
| `udp_tunnel.ko` | `26,560` | `4935185bef169c7cffa6fe202803ec7fd9992343047dde710e21cc37b97609b4` |
| `v4l2-async.ko` | `22,256` | `c2818ce93efbac8c539ed69b9850d1bde1e1aaed4081b36703d231f754d028a7` |
| `v4l2-cci.ko` | `7,848` | `7587532332679f0c14517acd3f84d087775cac156f479f290f6f1a6ae3b5fac6` |
| `v4l2-dv-timings.ko` | `34,144` | `2ea3fe329e56263f4c4a329d5868ecec4fae698d26ec4549d53edfed3990254c` |
| `v4l2-fwnode.ko` | `19,872` | `bc8bbc9d3fbc602b74b834d02efe817c08a456f4a12d8549acf7223a7eb7f031` |
| `v4l2-mem2mem.ko` | `44,032` | `2eeafdbb32d47f7e7fd8a548670aa09ea02c71aa28e9c01339a90fa3aea221e9` |
| `videobuf2-common.ko` | `83,560` | `1fd2b0a8165646ca3a0c4a61620e98c0e270852435ccb56a71b55217afe244ac` |
| `videobuf2-dma-contig.ko` | `18,288` | `07ddd936338d9d56b3fc805664585087926cf91224a46526c563ee584eb211c6` |
| `videobuf2-memops.ko` | `6,536` | `06c5cc90ca25aa0cb929a8139e7a55ef6e1fca8a68935ca43dd8d6eead9a6dd2` |
| `videobuf2-v4l2.ko` | `34,768` | `d88fa80fe7305f07868759a04c035407014518c8bcde1fc4a50a0d562f34c60c` |
| `videodev.ko` | `376,896` | `3c0cea1fa50f47fdc0680c3aeee06971e16f54b724aaff0827ec6b1309e15715` |
| `wireguard.ko` | `96,728` | `e323d35433e9b4b0e47a76e86ad01a5bb2a97f2fb90df0afd17aa7168c874187` |
