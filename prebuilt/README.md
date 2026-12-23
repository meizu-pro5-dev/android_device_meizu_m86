# Prebuilt Mainline Kernel Artifacts for Meizu PRO 5 (`m86`)

Place outputs from `kernel-android/` (`android17-m86` branch) here together from the same build:

- `Image` — Uncompressed ARM64 kernel Image (`text_offset = 0x80000`, `0x40080000 + image_size <= 0x42000000`)
- `exynos7420-m86.dtb` — Raw FDT for the 4 MiB DTB partition (or embedded DTB)
- `modules/*.ko` — Loadable kernel modules installed into `/vendor/lib/modules/` via `BOARD_VENDOR_KERNEL_MODULES`

Always update `Image`, `exynos7420-m86.dtb`, and `modules/*.ko` together so vermagic and symbol CRCs match.
Keep `Image + ramdisk <= 25,161,728` bytes (24 MiB PRO 5 `boot` partition limit minus 1 page).

## Currently Staged Build

- **Kernel release:** `6.6.144-m86-a17+` (`#94`)
- **Toolchain:** `Ubuntu clang version 18.1.8 (20ubuntu8)` + `Ubuntu LLD 18.1.8` (`LLVM=1 LLVM_IAS=1`, `CONFIG_RELR=y`, `CONFIG_SHADOW_CALL_STACK=y`, `--fix-cortex-a53-843419`)
- **ELF relocations (`out-kernel/vmlinux`):** `.relr.dyn` = `34,128` B (`33.3 KiB`), `.rela.dyn` = `120` B (`0.1 KiB`)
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
  - Phase 4-Sec-A (`PRO5-INITRD-r3` + K15): dynamic `PARTLABEL=private` slot-0 `androidboot.serialno=` injection in `kernel_init_freeable()`, `STACKPROTECTOR_STRONG`, `ARM64_SW_TTBR0_PAN`, `FORTIFY_SOURCE`, `HARDENED_USERCOPY`, `SLAB_FREELIST_HARDENED/RANDOM`, `INIT_ON_ALLOC_DEFAULT_ON`, deferrable `KFENCE` (500ms/63), `DEVTMPFS=n`, `DEVTMPFS_MOUNT=n`, `UNICODE`, `TRANSPARENT_HUGEPAGE_MADVISE`, `BLK_WBT`, `SCSI_UFS_BSG`, `IO_URING`.
- **Image & TWRP headroom:** `Image` `18,282,504` B (`17.44 MiB`); BOOT headroom `6,879,224` B (`6.56 MiB`); conservative TWRP 32 MiB headroom `2.21 MiB`.
- **Vermagic (all 61 modules):** `6.6.144-m86-a17+ SMP preempt mod_unload aarch64`
- **Core artifacts:**

| Artifact | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `Image` | `18,282,504` | `a69e1e6e3f2895dc7857905aec7f963e9ca1e3c4553d53f0b5c129551a16eec5` |
| `exynos7420-m86.dtb` | `84,856` | `1def69e8ae2b141c0e34251ef587dfe99876f761cd20ff5f1924d55f61380d89` |

- **Modules (`modules/*.ko`):** `61` active modules from `out-kernel/modules.order` (`6,760,296` bytes total)
- **Aggregate SHA256 (`LC_ALL=C shasum -a 256 *.ko | shasum -a 256`):** `f65f391521acbf300cd647d9b08e84167c1c72a5dc6f97c0f2080ac950c88c1b`

### Staged Module Checksums (sorted)

| Module | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `arizona-i2c.ko` | `10,688` | `0038c009d4c66567148ca501e2b6ea9547db4b05592e20cdcac0bd0ba763e7ad` |
| `arizona-ldo1.ko` | `14,312` | `6c92aad73667b837d439446d44f2df37974527e64b3802726afd0c28d02a17e0` |
| `arizona-micsupp.ko` | `13,896` | `97ec2e2e89a4c35a58089bb7b031f3ae77024d768915b75cd59df24da975e4f8` |
| `arizona.ko` | `55,152` | `1cd1fe47fda85e28d019bc4c85c728bb8dc83ee33ec6b1110a04691b236b1ee8` |
| `bluetooth.ko` | `726,072` | `90eb40f26b55766a81458d46895260becba86befbafb4311d727fc21e40649fe` |
| `bnep.ko` | `35,856` | `502d2e280a7edd2e43df704e5a565e767e9bad7bbfab9f4c0efe23750785a1be` |
| `brcmfmac-bca.ko` | `5,704` | `efa4e1b559b3ed87243e940c40b287a2a05c5becdc9763af3a24ddf35125af5d` |
| `brcmfmac-cyw.ko` | `6,952` | `7184f87743ef3b8ec1a3c7ee89cb328ef457314f16dd8299e6c53a70e4545cb9` |
| `brcmfmac-wcc.ko` | `5,840` | `d00bccf49c6215f400b6a4f3ee8ef7ac60a4e3c0de6dfd61b0da9420b75abcd7` |
| `brcmfmac.ko` | `359,016` | `5fe3affe98f5a96f30f162ad3ba026a1823bd56be56eb080ba3e0a6a9429d43a` |
| `brcmutil.ko` | `16,792` | `f65da748a115edfa34e17683613401718d83e672300b692e3b37c16ec4f9f8d7` |
| `btbcm.ko` | `22,616` | `3010bfab74ddee3ce1c86b89f0e4d8339e90c29f669095eb1ce806adcb44b013` |
| `cfg80211.ko` | `1,469,840` | `0f9422e43df055f8d1d56b75e10ffef7859d0e6175bc78a59162fff3a7c8295a` |
| `chacha-neon.ko` | `17,368` | `64fe24050de820c322d5528eb9ceebfc48e8ae85efb0b853244e47a3cbf3c120` |
| `cmac.ko` | `9,528` | `50b27f7c6dd97c7ee4f95909fd6e931c1dd051d14f9b5a141d5c2e42254cdde7` |
| `dns_resolver.ko` | `18,080` | `52bc8b2cb57ed1e27f04552840f9e31aa7dad69dc23462a4083dd6b44df5e06d` |
| `ecc.ko` | `34,448` | `5d1cc5b63e12e18d2a1f842f711f510c3381057d4c1fd93be1a521dcb7f62e64` |
| `ecdh_generic.ko` | `12,920` | `f8a9b9bab322f175902de7e99d5f023c4f26bdded4058a145d9b7f2d4faa1820` |
| `exynos-mipi-lli-mphy.ko` | `16,720` | `7599ee806b0164b00dfb8bcfa2b1c0414616b4f25ea2e2af499e4e8c62408b8b` |
| `fimc-bns.ko` | `29,104` | `f098535927b857e65df85c59189fafa842cdd1d27ede8bf81101b3e2d354eba8` |
| `hci_uart.ko` | `54,904` | `1b8dc9f5bda5d8b9dc6731de45bd9464b41de74ddf57b5149a7c330414b5fa67` |
| `hidp.ko` | `39,528` | `d631ae7ffef6d4f760f09ba2ee256cf0c445a2766cda3b141b3a40bf35c1b05b` |
| `imx-mipi-csis.ko` | `29,824` | `925800d51be1f004860dd5bef27d6b9d16279cbadce983b33aa39fc6a0eb2075` |
| `imx230.ko` | `39,864` | `dc2b7d131aa503a80ac5551d79dda77d0095514d9d683ff7ea258e7fbb4fe88f` |
| `ip6_udp_tunnel.ko` | `7,992` | `415583f9844b8a78a96c30f111c045caf76b2312732264d8c802642aaee086b7` |
| `libchacha20poly1305.ko` | `13,664` | `b6fb1558a5507a8508f65b58b02b21dd14efe140ed1b2fe32cfe8ccc5c016f11` |
| `libcurve25519-generic.ko` | `34,976` | `7d0d87ba9a3457860f171ceb10e8fd864b1ccd7587b041dbc09149e2ddcfa7c2` |
| `libcurve25519.ko` | `4,832` | `70c1686abd26f5aefafc8eba6fd34066f6a1ccc2ed48c3ff79b760d73e8992a7` |
| `m86-bcm47531-gps.ko` | `17,400` | `557b9f25973a3f4a2422b97b91669bf6300d4bd9bf90f728e37bfa056b550077` |
| `m86-fp-secbuf.ko` | `19,576` | `68222e28850bba661185463bda013b7c13f2b77879701b08db0aa8a2994a4dec` |
| `mc.ko` | `76,712` | `173fc041b3351933a0c67d7309974652544b7545130b6cf9d68ed9ef6eb6e192` |
| `mcDrvModule.ko` | `77,568` | `f2d87ce3096e922cfa1ed4d9ea9e74ffc669ed6a6c16b3caf4ef4c54e6a0256d` |
| `mipi-lli.ko` | `56,160` | `3685319dd69a024d99d3372d142d4d37f58011729b5fadf15be63c8b2292fd12` |
| `modem_if.ko` | `201,168` | `a2cdb324bf035407f4c64e497a2ee22f8ba1c7ea664e0fac1c1f94723ce474d1` |
| `modem_spi_boot.ko` | `16,000` | `d9166bb5f44d2f1939e50c804cddf8ce46ce04e3a36bd4b14a6edc5d28fb6d2b` |
| `ov5670.ko` | `32,384` | `c3529eb62b3fba595c114e496cde9b26379f5b75463ca5ab44273eda89f270f9` |
| `poly1305-neon.ko` | `14,224` | `615e84afe9a3e39593dc2bfa3305a8a9a1490c1b34d0884d33418ff9f69fd4f2` |
| `rfcomm.ko` | `81,160` | `348bb46be53c633d8c3a13747c9a94927bd664a70cee76802d4779ade8e593e4` |
| `s5p-jpeg.ko` | `66,584` | `1212693b5759c3271b2e52a338909d89cb1da85c86bc7e3b6db7f9334344b323` |
| `s5p-mfc.ko` | `226,168` | `2bb1b5afc19c6f0a6acc845e48007f0236a226c81b0b1a89230ac0251a00d943` |
| `snd-seq-midi-event.ko` | `12,928` | `42649585b0c8ca41dddd6d6ff52cbd65042f3bf24a9325de2a1ea93cbf238d57` |
| `snd-seq-midi.ko` | `16,048` | `122873d9b87a4c020b9570ef7702cb43b90a21ce88430d8b4a540fe4feeab917` |
| `snd-seq.ko` | `123,272` | `0a3ee5b3fbfca0c80cf65ef39b9b0c87b22466711ed2d053b9cb87c2d05d196f` |
| `snd-soc-arizona.ko` | `92,720` | `53957c1ffbfae765446132d5037fca8bcc460cc67e7a29cf8c30315f6dfac1d4` |
| `snd-soc-es705.ko` | `35,528` | `7e16e80f2c9b5a67cf9345524bf8d5dea7f616f0c7be4dea837dbabe4004a1a2` |
| `snd-soc-es9018k2m.ko` | `31,648` | `d9f9da3d2ad4cbbd8feda379ad40100fc1c4883deed1658d678820599c31cedd` |
| `snd-soc-m86-wm8998.ko` | `37,832` | `249872848ec7cabb40ae4ba24beb186c31e59075e44188901964308dad2578d9` |
| `snd-soc-tfa989x.ko` | `18,896` | `e6656d968e18b1be9daf9cdbb86bf32cfb85ee011348d728bcd610df16eb9d29` |
| `snd-soc-wm8998.ko` | `1,582,072` | `6618115631974011e252bc8e8eb578e0ec3e63e578d53f345ad9ceadb3679f0a` |
| `udp_tunnel.ko` | `27,112` | `695af3d2e77f81bb616ecabb3ddeed1cb76c602fcef41bad78ebf2fbd2c13b4d` |
| `v4l2-async.ko` | `22,320` | `f070d58b1737988bfcf798006019532a6e91482a035766f2011b10d3a983ff8a` |
| `v4l2-cci.ko` | `8,176` | `2723043db189ac07fc83fb780080f4ee51e995742cea87c12492f935969d44cc` |
| `v4l2-dv-timings.ko` | `34,480` | `7934326f06b4023e0f3cb8311a5bdd54e15220f0c1a154322faec6f779b524f2` |
| `v4l2-fwnode.ko` | `20,424` | `27644e95ada669e4c53187fd2eb47ba0cb45cf4f6a5b02d11adeb4797242da2a` |
| `v4l2-mem2mem.ko` | `44,528` | `7d461cb23497c47615105550c39e2dfb2506fc9e8ce0bffe0c0e96e0612b483d` |
| `videobuf2-common.ko` | `85,928` | `2d310c999c528598febd5de89f61b2513924cfa3e26eca95471eaa6c2633fc01` |
| `videobuf2-dma-contig.ko` | `18,528` | `7714d95fc3b4f5bf738c230f9fcafb3df5208abba6c326e55b3898a5eebdfedb` |
| `videobuf2-memops.ko` | `6,536` | `de28e4612d29b4bf1fb6324fc88c0d75643e1ba3b0460ce7ee03f127cfd2ab04` |
| `videobuf2-v4l2.ko` | `35,288` | `ba24c1bc64fa3030e14cd357d7545d03fe1f16234a62e4c26e2c192546e41d21` |
| `videodev.ko` | `414,520` | `827c9df5b56f4736ae58a6d9c533eb25d77cb67b240455bc9cddb66c66e7c5bb` |
| `wireguard.ko` | `99,920` | `71248bc5fa6bb06736a2f2f5542c994601dbfd59bce30a4882f4207df4a4acf8` |
