# Prebuilt Mainline Kernel Artifacts for Meizu PRO 5 (`m86`)

Place outputs from `kernel-android/` (`android17-m86` branch) here together from the same build:

- `Image` — Uncompressed ARM64 kernel Image (`text_offset = 0x80000`, `0x40080000 + image_size <= 0x42000000`)
- `exynos7420-m86.dtb` — Raw FDT for the 4 MiB DTB partition (or embedded DTB)
- `modules/*.ko` — Loadable kernel modules installed into `/vendor/lib/modules/` via `BOARD_VENDOR_KERNEL_MODULES`

Always update `Image`, `exynos7420-m86.dtb`, and `modules/*.ko` together so vermagic and symbol CRCs match.
Keep `Image + ramdisk <= 25,161,728` bytes (24 MiB PRO 5 `boot` partition limit minus 1 page).

## Currently Staged Build

- **Kernel release:** `6.6.144-m86-a17+` (`#99`)
- **Toolchain:** `Ubuntu clang version 18.1.8 (20ubuntu8)` + `Ubuntu LLD 18.1.8` (`LLVM=1 LLVM_IAS=1`, `CONFIG_RELR=y`, `CONFIG_SHADOW_CALL_STACK=y`, `--fix-cortex-a53-843419`)
- **ELF relocations (`out-kernel/vmlinux`):** `.relr.dyn` = `34,232` B (`33.4 KiB`), `.rela.dyn` = `120` B (`0.1 KiB`)
- **Kernel branch / commits:** `android17-m86` @ `d76e57a28` (`3a56c7d6d..d76e57a28` on top of earlier Phase 1–5 bring-up):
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
- **Image & TWRP headroom:** `Image` `18,350,088` B (`17.50 MiB`); BOOT headroom `6,811,640` B (`6.50 MiB`); conservative TWRP 32 MiB headroom `2,254,431` B (`2.15 MiB`).
- **Vermagic (all 61 modules):** `6.6.144-m86-a17+ SMP preempt mod_unload aarch64`
- **Core artifacts:**

| Artifact | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `Image` | `18,350,088` | `8a06c609bc4d902fa5858a52949945b12f517af5048ee1a898d3380c8f9753fb` |
| `exynos7420-m86.dtb` | `84,888` | `0f663bbf3a40d3d47de5aff5fba1c9e18430742dd79b340d3c333f2e8dff64be` |

- **Modules (`modules/*.ko`):** `61` active modules from `out-kernel/modules.order` (`6,762,672` bytes total)
- **Aggregate SHA256 (`LC_ALL=C shasum -a 256 *.ko | shasum -a 256`):** `7bdec1e6cf02b9fd3e4b9184ca90d0bfdeb30ec9ccd49bd35ab3481b380a9dca`

### Staged Module Checksums (sorted)

| Module | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `arizona-i2c.ko` | `10,688` | `0038c009d4c66567148ca501e2b6ea9547db4b05592e20cdcac0bd0ba763e7ad` |
| `arizona-ldo1.ko` | `14,312` | `6c92aad73667b837d439446d44f2df37974527e64b3802726afd0c28d02a17e0` |
| `arizona-micsupp.ko` | `13,896` | `97ec2e2e89a4c35a58089bb7b031f3ae77024d768915b75cd59df24da975e4f8` |
| `arizona.ko` | `55,152` | `1cd1fe47fda85e28d019bc4c85c728bb8dc83ee33ec6b1110a04691b236b1ee8` |
| `bluetooth.ko` | `726,072` | `90eb40f26b55766a81458d46895260becba86befbafb4311d727fc21e40649fe` |
| `bnep.ko` | `35,856` | `7cd0171e5065ebafa57a1d21754d06e101b50546cd9b9448a063685383d420f3` |
| `brcmfmac-bca.ko` | `5,704` | `efa4e1b559b3ed87243e940c40b287a2a05c5becdc9763af3a24ddf35125af5d` |
| `brcmfmac-cyw.ko` | `6,952` | `7184f87743ef3b8ec1a3c7ee89cb328ef457314f16dd8299e6c53a70e4545cb9` |
| `brcmfmac-wcc.ko` | `5,840` | `d00bccf49c6215f400b6a4f3ee8ef7ac60a4e3c0de6dfd61b0da9420b75abcd7` |
| `brcmfmac.ko` | `359,752` | `45df6967a50084f0d2b8b43651f94bd9dc58241d82cc6c3a54fd0f4a979b4d06` |
| `brcmutil.ko` | `16,792` | `f65da748a115edfa34e17683613401718d83e672300b692e3b37c16ec4f9f8d7` |
| `btbcm.ko` | `22,616` | `3010bfab74ddee3ce1c86b89f0e4d8339e90c29f669095eb1ce806adcb44b013` |
| `cfg80211.ko` | `1,469,840` | `18b62dd9935a1ab9cb9a11a9218ac918b0d083471b64c63fec2da0abd5b9a238` |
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
| `ip6_udp_tunnel.ko` | `7,992` | `82661c0ca10a56a1b000e94c87fee8a56757ec831cd5b7054ead2ee148f98b84` |
| `libchacha20poly1305.ko` | `13,664` | `b6fb1558a5507a8508f65b58b02b21dd14efe140ed1b2fe32cfe8ccc5c016f11` |
| `libcurve25519-generic.ko` | `34,976` | `7d0d87ba9a3457860f171ceb10e8fd864b1ccd7587b041dbc09149e2ddcfa7c2` |
| `libcurve25519.ko` | `4,832` | `70c1686abd26f5aefafc8eba6fd34066f6a1ccc2ed48c3ff79b760d73e8992a7` |
| `m86-bcm47531-gps.ko` | `17,400` | `557b9f25973a3f4a2422b97b91669bf6300d4bd9bf90f728e37bfa056b550077` |
| `m86-fp-secbuf.ko` | `19,576` | `68222e28850bba661185463bda013b7c13f2b77879701b08db0aa8a2994a4dec` |
| `mc.ko` | `76,712` | `173fc041b3351933a0c67d7309974652544b7545130b6cf9d68ed9ef6eb6e192` |
| `mcDrvModule.ko` | `77,568` | `f2d87ce3096e922cfa1ed4d9ea9e74ffc669ed6a6c16b3caf4ef4c54e6a0256d` |
| `mipi-lli.ko` | `56,160` | `3685319dd69a024d99d3372d142d4d37f58011729b5fadf15be63c8b2292fd12` |
| `modem_if.ko` | `201,168` | `eaca547e4b51485a3ed2ba2b8ca1079a2b653fe56738c1e847de0da107e80960` |
| `modem_spi_boot.ko` | `16,000` | `d9166bb5f44d2f1939e50c804cddf8ce46ce04e3a36bd4b14a6edc5d28fb6d2b` |
| `ov5670.ko` | `32,384` | `c3529eb62b3fba595c114e496cde9b26379f5b75463ca5ab44273eda89f270f9` |
| `poly1305-neon.ko` | `14,224` | `615e84afe9a3e39593dc2bfa3305a8a9a1490c1b34d0884d33418ff9f69fd4f2` |
| `rfcomm.ko` | `81,160` | `1217132523ba7c15bca6aad7d2c8a1fa3ad8a44a6f808640d511c03acb7e9eb2` |
| `s5p-jpeg.ko` | `66,584` | `1212693b5759c3271b2e52a338909d89cb1da85c86bc7e3b6db7f9334344b323` |
| `s5p-mfc.ko` | `226,168` | `2bb1b5afc19c6f0a6acc845e48007f0236a226c81b0b1a89230ac0251a00d943` |
| `snd-seq-midi-event.ko` | `12,928` | `42649585b0c8ca41dddd6d6ff52cbd65042f3bf24a9325de2a1ea93cbf238d57` |
| `snd-seq-midi.ko` | `16,048` | `122873d9b87a4c020b9570ef7702cb43b90a21ce88430d8b4a540fe4feeab917` |
| `snd-seq.ko` | `123,272` | `0a3ee5b3fbfca0c80cf65ef39b9b0c87b22466711ed2d053b9cb87c2d05d196f` |
| `snd-soc-arizona.ko` | `92,720` | `53957c1ffbfae765446132d5037fca8bcc460cc67e7a29cf8c30315f6dfac1d4` |
| `snd-soc-es705.ko` | `35,528` | `7e16e80f2c9b5a67cf9345524bf8d5dea7f616f0c7be4dea837dbabe4004a1a2` |
| `snd-soc-es9018k2m.ko` | `32,968` | `3c890cdf40335bf00a4a9c43a56aa9561e01c41cb700982146e42296f6160778` |
| `snd-soc-m86-wm8998.ko` | `38,152` | `ed20bdc7b33e01a19dee7695b75da8085ca8cbd35f3648f4c966e96946156149` |
| `snd-soc-tfa989x.ko` | `18,896` | `e6656d968e18b1be9daf9cdbb86bf32cfb85ee011348d728bcd610df16eb9d29` |
| `snd-soc-wm8998.ko` | `1,582,072` | `6618115631974011e252bc8e8eb578e0ec3e63e578d53f345ad9ceadb3679f0a` |
| `udp_tunnel.ko` | `27,112` | `1154af836d073408246ff4548e6225c6dbaf21f664b270e7ee6d0d0f46995cf0` |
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
| `wireguard.ko` | `99,920` | `af0cc90e55164af5dbdfdfa1309460f25234bd9c0368540769f41e536dc43066` |
