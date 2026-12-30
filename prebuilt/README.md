# Prebuilt Mainline Kernel Artifacts for Meizu PRO 5 (`m86`)

Place outputs from `kernel-android/` (`android17-m86` branch) here together from the same build:

- `Image` — Uncompressed ARM64 kernel Image (`text_offset = 0x80000`, `0x40080000 + image_size <= 0x42000000`)
- `exynos7420-m86.dtb` — Raw FDT for the 4 MiB DTB partition (or embedded DTB)
- `modules/*.ko` — Loadable kernel modules installed into `/vendor/lib/modules/` via `BOARD_VENDOR_KERNEL_MODULES`

Always update `Image`, `exynos7420-m86.dtb`, and `modules/*.ko` together so vermagic and symbol CRCs match.
Keep `Image + ramdisk <= 25,161,728` bytes (24 MiB PRO 5 `boot` partition limit minus 1 page).

## Currently Staged Build

- **Kernel release:** `6.6.144-m86-a17` (`#1`)
- **Toolchain:** `Ubuntu clang version 18.1.3 (1ubuntu1)` + `Ubuntu LLD 18.1.3` (`LLVM=-18 LLVM_IAS=1`, `CONFIG_RELR=y`, `CONFIG_SHADOW_CALL_STACK=y`, `--fix-cortex-a53-843419`)
- **ELF relocations (`vmlinux`):** `.relr.dyn` = `34,240` B (`33.4 KiB`), `.rela.dyn` = `120` B (`0.1 KiB`)
- **Kernel branch / commits:** `android17-m86` @ `6d3562841` (`3a56c7d6d..6d3562841` on top of earlier Phase 1–5 bring-up):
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
  - `19a1704c9`: fixes `s5p-mfc` capture DPB deadlock (video playback), `pl330` cyclic DMA residue race, and pins ADMA IRQ to CPU2 / PCIe IRQ away from audio.
  - `6d3562841`: `es9018k2m` writes full `mode_reg` (`Reg 0x0A`) so POR low bits `[4:0]` clear to `0x00` matching stock 3.10 (leaving `Reg 0x01` untouched).
- **Image & TWRP headroom:** `Image` `18,350,088` B (`17.50 MiB`); BOOT headroom `6,811,640` B (`6.50 MiB`).
- **Vermagic (all 61 modules):** `6.6.144-m86-a17 SMP preempt mod_unload aarch64`
- **Core artifacts:**

| Artifact | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `Image` | `18,350,088` | `b6bb29d456e642b55ae064c4b1db47551e60c0c3e0850ae829f31abd258ce425` |
| `exynos7420-m86.dtb` | `84,888` | `b3ec7c8ecfbf00b2838d8d6bf9798c5f739e36999f9474e8abd7d8ac20125cf6` |

- **Modules (`modules/*.ko`):** `61` active modules from `modules.order` (`6,707,376` bytes total)
- **Aggregate SHA256 (`LC_ALL=C shasum -a 256 *.ko | shasum -a 256`):** `234443ec0c8d2a67bde9adde205984a6df5fa88d2b4a7b888e688600a8e927ef`

### Staged Module Checksums (sorted)

| Module | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `arizona-i2c.ko` | `10,520` | `622a76208759c9fd56aff75c63a0434e314a4dd4344689c92aa82899e2b40f61` |
| `arizona-ldo1.ko` | `14,128` | `08a5e3ee70d3cb0271a26e523f9673c25e4bcce5ae9f50fa3c957d8addebc470` |
| `arizona-micsupp.ko` | `13,712` | `e20ecc8d60d3ca11fef450bf5ad94d3177fe712e367023b960ac228c71233262` |
| `arizona.ko` | `54,680` | `c4cca1bed531949f0ae3ed390e422d1457a6076eef02f7f366bcd735ec0cd97b` |
| `bluetooth.ko` | `719,272` | `4fe49971dd867009a47035cf41d74d0ec36ba354e77d21191741fa2a84d3d4d1` |
| `bnep.ko` | `35,184` | `5912a9e1740acbac4921cd4d6275c2892a0b63ed6de60dd1b08f3a975003dfb8` |
| `brcmfmac-bca.ko` | `5,480` | `4dbcb29f3a4d92b94ce50f5b9e66b2706d72457543839f2fa215edf1468a4ead` |
| `brcmfmac-cyw.ko` | `6,728` | `f3f039e28612af1f5d6a933361cb95cb6b3d9e897e0e96e50b4c25e33678628f` |
| `brcmfmac-wcc.ko` | `5,624` | `199f361761252942f2d13173bdce3eb53ac03677512552cc6890d99ac158cf99` |
| `brcmfmac.ko` | `357,464` | `62ba6f97a63259ac152b31fde53139164e0a3c47e0eb1feb545efb79484446d1` |
| `brcmutil.ko` | `16,272` | `f95f47fe58da1f0342f67ec1e2533a8c1d9d3796cebf26c09daae4a470dc5213` |
| `btbcm.ko` | `22,312` | `e301539e61ac1e698b8724c20ba4c8fc430094fa7be8b93c06090cfb9e962031` |
| `cfg80211.ko` | `1,449,568` | `00d5f9fe69b5c392a414d7751c2de69938974d0e4005e4bff12e870d30138b62` |
| `chacha-neon.ko` | `17,072` | `3cf04e9bef7454169505c9a3a252ad577e07055f83cc2507ead3238247419212` |
| `cmac.ko` | `9,368` | `ebb056b341cab481d787be71910615f114534d2586950ced0acef6dd576ab5bb` |
| `dns_resolver.ko` | `17,808` | `ce1da728a748e1df0be3abcbf395fb9b56270d3afd610a7956f44a65ea39c5d0` |
| `ecc.ko` | `33,952` | `5fcd44cea7359c3a23576d2d9a51a93db6308055f598861bc1f00d44395f1aff` |
| `ecdh_generic.ko` | `12,528` | `caad3f46c7566c2af2993f744c34fae99d63173dfc72e5b5382caa0fdf5e77cc` |
| `exynos-mipi-lli-mphy.ko` | `16,448` | `10e7928df19555d921ed5b408e9564d3fbe836494ebf5edf1cea910cb201c030` |
| `fimc-bns.ko` | `28,912` | `b71793508a0f8dafd2d0e2197be586626c066e12c8d57120d3ca0db12b2527d3` |
| `hci_uart.ko` | `54,208` | `b9818aec541bbac7826321b1c954e19224a094d38da00d15115130cfa9c9e939` |
| `hidp.ko` | `39,136` | `429894d2b89ba617145d27097c7f7c533cedbb0b9131fd0c9cb31e8f3d59b996` |
| `imx-mipi-csis.ko` | `29,608` | `01d06e259576e7c3a0c52765a0b8bd94cba79d1f5e0457c84d7ef3b9cb025cea` |
| `imx230.ko` | `39,688` | `753e197eacdf020c64945b48aeb04c556e297bff58c1c8bff9148419acbd1f7d` |
| `ip6_udp_tunnel.ko` | `7,728` | `faba9036439a516c65e81caf59c21f0482e7b00f6e61478af745396e0cd356ca` |
| `libchacha20poly1305.ko` | `13,288` | `fecce0bf0bd4ede1880243ad105c3c06176f4471bf4d624f8a638e7a0bb80c2d` |
| `libcurve25519-generic.ko` | `34,728` | `2311f911562b9f378f9a0d6269bfde08275e096078538f02fa102aebc5501958` |
| `libcurve25519.ko` | `4,680` | `48b7aaeb232ac1045290af1e25a97011b7c93733a861011a42fa71f6d03a6a21` |
| `m86-bcm47531-gps.ko` | `17,208` | `fafa2e90d414b81b338714e78d678ed3fd03fd58a6ce92971998fa065e067590` |
| `m86-fp-secbuf.ko` | `19,344` | `b99a2f8d6873034e44745049f02867ffe2f43019074212ad0c7068d910f93b69` |
| `mc.ko` | `74,160` | `1da25fb13b84ca57a06d0f72610b01854b1c1859d5c23735be246a362ac7ab08` |
| `mcDrvModule.ko` | `76,688` | `83cffcfe1f86b23e1afff3f58b915d7aceec87115e163a1cb27eeb58f8a6aa57` |
| `mipi-lli.ko` | `55,272` | `d35708adbe52f42939dea2633381a951748a0d602fd7fb6f8ce073bf35d7e1c3` |
| `modem_if.ko` | `199,720` | `6bf664edc8f0ab910f126e8152fd7ba2b67185df846c3053e4499300b7d5598a` |
| `modem_spi_boot.ko` | `15,776` | `4f009d0851e33c186e2fceb320b3d2f6d5b17e0d877ed3f3252d257a86a96ca9` |
| `ov5670.ko` | `32,200` | `0c6a0ac904f7370e5c673a3ce4368fae9fc976134236c60e2508f3a3a942ff68` |
| `poly1305-neon.ko` | `13,928` | `a17fd44ec7babf92c2898bb2313db79dee4bd146318be91f21f29a750afeb10b` |
| `rfcomm.ko` | `80,424` | `e2ddde4bd2546deb3b0b61dc0570872dffc4f46b82810a969b2413dfbcdcd1f7` |
| `s5p-jpeg.ko` | `65,664` | `2858271aa734a3f0410774020f98763c910db1a371202a350c70edab2d2596eb` |
| `s5p-mfc.ko` | `224,320` | `b3b0c5d4c7da56769a148c64beb57aaa6362b700ebf2abac50cf61e690d3ef24` |
| `snd-seq-midi-event.ko` | `12,616` | `48136ae3d2a777ae21fecc2ddf9924c7ee67d5aea88fc1690e15635e1f004100` |
| `snd-seq-midi.ko` | `15,824` | `bf0279dc29f95868e57d430e0bd19534fefb92166f2eb8e1fc7e923669539ed8` |
| `snd-seq.ko` | `121,344` | `e93dc168ed6699203d5037dcaba48d9f03d848e53dad673f81fbfd8130c8fae4` |
| `snd-soc-arizona.ko` | `91,320` | `b2d510660bcee5f4e756159982c6d9c27fc7c4b27dde7fff0ac4bcd20796dc07` |
| `snd-soc-es705.ko` | `35,336` | `0dd973dd5779e0b07ffeb538ca8cfcfc6938e69fabb27e213d66286defdf12ad` |
| `snd-soc-es9018k2m.ko` | `32,680` | `b415388d98c455f7a70e95e98abde03e63769bba1f95866417b7a8cd971231be` |
| `snd-soc-m86-wm8998.ko` | `37,960` | `a1ce55f392a30664475af593c091ee0a5f6685651d10fd437c1c0cd5e9fad9bf` |
| `snd-soc-tfa989x.ko` | `32,424` | `262b78a91c08acaf8f07cbc18b82dc0d55999aea8a434d350566624473608842` |
| `snd-soc-wm8998.ko` | `1,581,896` | `14db6db334ec0960ada3d1dba8350ddcb4a121d9e21222152f3949bdf76308ca` |
| `udp_tunnel.ko` | `26,480` | `2216a6e3ebbbe7f7699e4be944eec6232eb8c466b9884ee65ac1a8176252eaa1` |
| `v4l2-async.ko` | `21,752` | `4ec9ce649f5d620ecd7215a52491375e8dc7dc9fc431306a06fd8a6bcea02ddb` |
| `v4l2-cci.ko` | `7,984` | `1e5209d4ecb4b2959184edec3ea6b764477f0e2da4ca341fe001060e8a00d374` |
| `v4l2-dv-timings.ko` | `33,928` | `ac0b57e47d9869f276da8bed76ec44e3af69b36685a72a9d7c24705aa98b9261` |
| `v4l2-fwnode.ko` | `19,992` | `1b24993bf25cd7085a6a75649acf29230ad6024d046d6f315d09c2948063fbee` |
| `v4l2-mem2mem.ko` | `43,016` | `63181d6058a7714ba7db1492a4b0cab147cd8348efda3ba5c8bb2be1ffe97220` |
| `videobuf2-common.ko` | `84,352` | `434c42b1898e74b5b94515409284a1b3be312d060f51b4dd0d418bbf495ddd88` |
| `videobuf2-dma-contig.ko` | `18,312` | `9945510cb9a043f97cd2eb6313d8fef68a90606405e6e720667f0d8e4152b584` |
| `videobuf2-memops.ko` | `6,328` | `b7426f3a0fbc1dd2a60b5a9adbd51397ad51f2e48e6a59581315ef8967b316e5` |
| `videobuf2-v4l2.ko` | `34,448` | `c8be061d1e146bbdcb7245d7b155a2005aa01dcd84a0458e4c0ae857bc284c70` |
| `videodev.ko` | `406,056` | `aecc6dd21c3d566e1735d59a3d38131666d0c86225fac8b767303417229289c6` |
| `wireguard.ko` | `98,528` | `63c89dbbdb1dba53b3e690fa584d8473b730b23d2db229ec6977ac12988a8e9b` |
