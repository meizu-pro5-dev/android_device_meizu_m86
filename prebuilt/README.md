# Prebuilt Mainline Kernel Artifacts for Meizu PRO 5 (`m86`)

Place outputs from `kernel-android/` (`android17-m86` branch) here together from the same build:

- `Image` — Uncompressed ARM64 kernel Image (`text_offset = 0x80000`, `0x40080000 + image_size <= 0x42000000`)
- `exynos7420-m86.dtb` — Raw FDT for the 4 MiB DTB partition (or embedded DTB)
- `modules/*.ko` — Loadable kernel modules installed into `/vendor/lib/modules/` via `BOARD_VENDOR_KERNEL_MODULES`

Always update `Image`, `exynos7420-m86.dtb`, and `modules/*.ko` together so vermagic and symbol CRCs match.
Keep `Image + ramdisk <= 25,161,728` bytes (24 MiB PRO 5 `boot` partition limit minus 1 page).

## Currently Staged Build

- **Kernel release:** `6.6.144-m86-a17+` (`#52`)
- **Toolchain:** `Ubuntu clang version 18.1.8 (20ubuntu8)` + `Ubuntu LLD 18.1.8` (`LLVM=1 LLVM_IAS=1`, `CONFIG_RELR=y`, `CONFIG_SHADOW_CALL_STACK=y`, `--fix-cortex-a53-843419`)
- **ELF relocations (`out-kernel/vmlinux`):** `.relr.dyn` = `33,280` B (`32.5 KiB`), `.rela.dyn` = `120` B (`0.1 KiB`)
- **Kernel branch / commits:** `android17-m86` @ `13f632259` (`5265dc304..13f632259`):
  - Phase 4-Power-A/B/C + Panfrost S2R + drv260x S2R (`5265dc304`): MIF 276 MHz floor, ARMv8 PMU `exynos7420-memlat`, Exynos 7420 `SYS_SLEEP` (`deep` default), 38/38 Flyme 8 S2MPS15 `OPMODE_STANDBY`, `CONFIG_SHADOW_CALL_STACK=y`, Panfrost & drv260x S2R fixes.
  - Shannon 333 Baseband M0 (`b88624134`, `modem_v1` + `mipi-lli`, 12 files, `=m`): `vnet_xmit` `netdev_tx_t` kCFI fix, UAF/double-free/OOB fixes, `NUM_EXYNOS_MULTI_FRAME_IDS=(1<<8)`, `modem_suspend` LLI mount gating before `gpio_pda_active=0`, dual-edge wake IRQs without `IRQF_NO_SUSPEND`, SPI boot fixes, `IRQF_NO_AUTOEN` + `exynos_lli_reset()`.
  - Cellular Voice & BT-SCO Audio M2 (`990545745`, `arizona`, `es705`, `m86_wm8998`, `exynos7420-m86.dts`, `=m`): WM8998 `SR1/SR2/SR3` + `ISRC1/ISRC2`, 16 Flyme 8 `bno:65152` ES705 VoIP/Voice routes (`6..21`) + `es705-voice` DAI, hostless `hw:0,2` (`Voice Call`) & `hw:0,3` (`WM8998 BT-SCO`) with `m86_dummy_pcm_hw` and in-call-only S2R keep-alive, BCM43455 `brcm,bt-pcm-int-params = [00 01 00 00 00]`.
  - User VA39 cap (`c944e1137`): cap user VA window to 39-bit for Android GKI / GSI compatibility.
  - Exynos 7420 `mmc_2` microSD (`f528c5243`): CMU_FSYS0 `SCLK_MMC2` rate propagation, `dw_mmc-exynos` S2R clock reprogram + `HS400_DQS_EN` restore, CMD0 CTO guard, shared SIM/microSD CD polarity (`gpa1-3` `ACTIVE_HIGH`), and `gpv6-2` (`XBOOTLDO1`) sleep retention.
  - Tethering conntrack helpers & TC parity (`5db131ae0`): `NF_CONNTRACK_{AMANDA,FTP,H323,IRC,NETBIOS_NS,PPTP,SANE,TFTP}`, `NF_CT_PROTO_{DCCP,SCTP,UDPLITE}`, TC `matchall`/`ematch`/`mirred`, `IFB`, and IPv4/IPv6 GRE/VTI/MIP6 so Android `netd` `tetherAddForward` succeeds cleanly.
  - Broadcom BCM47531 hardware GPS (`07d508dbe`, `m86-bcm47531-gps.ko`, `=m`): modular GPIO/misc power-control driver (`/sys/devices/platform/bcm47531-gps/pwr`, `gpj1-2` enable, `gpa2-7` host-wake `IRQF_NO_AUTOEN`, S2R-safe `pwr=0` default) and `&serial_1` (`/dev/ttySAC1`, 256 B FIFO, RTS/CTS) with 0 B `Image` bloat.
  - VoLTE/Voice AIF1 master clock fix (`13f632259`, `snd-soc-m86-wm8998.ko`, `=m`): keep WM8998 AIF1 as `SND_SOC_DAIFMT_CBM_CFM` (16 kHz I2S master) and keep `AIF1_BCLK_FRC` / `AIF1{TX,RX}_LRCLK_FRC` asserted during voice calls so ES705 Port D receives bit/frame clocks (matches Flyme 8 `Media Back End.hw_params` `0x1001`).
- **Image & TWRP headroom:** `Image` `17,049,608` B (`16.26 MiB`); BOOT headroom `8,112,120` B (`7.74 MiB`); conservative TWRP 32 MiB headroom `3.39 MiB`.
- **Vermagic (all 59 modules):** `6.6.144-m86-a17+ SMP preempt mod_unload aarch64`
- **Core artifacts:**

| Artifact | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `Image` | `17,049,608` | `92a3e2ee4a459588572b4c4c35ed0503705b600b5ef6d1f334c344c66a8d6c5a` |
| `exynos7420-m86.dtb` | `83,861` | `9a12ec7b54e049ce49555f3585865d33891e21adb87eb63eb40c34ed8fe592a6` |

- **Modules (`modules/*.ko`):** `59` active modules from `out-kernel/modules.order` (`6,323,752` bytes total)
- **Aggregate SHA256 (`LC_ALL=C shasum -a 256 *.ko | shasum -a 256`):** `5d3cb722a4ed81c278f270941f91e0a1ba5120bf7c25fbd827fec925125eeae0`

### Staged Module Checksums (sorted)

| Module | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `arizona-i2c.ko` | `10,688` | `091317e05e1a2d47b652f926be13abfcf425135f61ec6edd34e39e7a5a7a7df5` |
| `arizona-ldo1.ko` | `14,048` | `6f1db724d77ce741b49e5674dddf14d9bd129cdc4533d473fb96a9c020368237` |
| `arizona-micsupp.ko` | `13,744` | `8f581f7e54ba829fe2dc4291be16375b20334a2f9e53313a4d99e322468013ea` |
| `arizona.ko` | `54,488` | `9588b963d6ff949307b281c4ec1e9d732322ad803a8a6e6b43c52854fe6e08c3` |
| `bluetooth.ko` | `665,616` | `c8c51b54ce2770c40a5c909795cb2f8dd14ac3edf1b9ca895ddd9f8bc8a1b555` |
| `bnep.ko` | `29,008` | `bccc6c39d4156cc2cb4145c358f11c79529295953c706f3d1a3064718089c53c` |
| `brcmfmac-bca.ko` | `5,704` | `098c48efafe7c9da4b1ee9a10c29315ebb80fbbccf4ce713bfc06d6141792ac6` |
| `brcmfmac-cyw.ko` | `6,824` | `f15c74acfb01b0ccd8be20531e35238f775e47810f0203ff0e950c9a5d60827f` |
| `brcmfmac-wcc.ko` | `5,840` | `6df347fecbdd7fe35ad8a1fc1706c009e78e418447b1933a76bf4b515e6a5d90` |
| `brcmfmac.ko` | `340,952` | `0e2d3440cbdeacd614462003b70d7ad657424ca509bc0bcba67d3df61e0c49f0` |
| `brcmutil.ko` | `16,792` | `37201390357457bd1d540710e3ff50b7a4dc7ccdb17efb5937e5188f50b462c3` |
| `btbcm.ko` | `21,976` | `6e9f04fb67e909df11772b5ee7c34a7521b017ee6e229402eb56df3eaac74824` |
| `cfg80211.ko` | `1,365,688` | `a671cb89f7a7220466e2eb19a111402661e82a98dfc319a1e3238d44bcc7375d` |
| `chacha-neon.ko` | `17,152` | `d9fc814a6c5c8941c459836cf18ceea10ae6b26ec1c3cb0f6e7859afc71700e5` |
| `cmac.ko` | `9,456` | `4665454e95399d1225dd5e105962fa3dd7402129776216bc20b6e596ccbec14a` |
| `dns_resolver.ko` | `17,704` | `4f49860fc7b302007809a6510dd6a628ff056c86a5aaaad94597876b5e85649e` |
| `ecc.ko` | `33,384` | `5165d6fe30c41837ba137f14746a445f54fe799bd5cd1f958b534e1a1ccf4f8e` |
| `ecdh_generic.ko` | `11,792` | `e68fe73f2e800e5564da1d280f277677c0b1a442094c3b0f8c42cf999d7bdb77` |
| `exynos-mipi-lli-mphy.ko` | `16,720` | `9e3f756b9ef1654f03cd14f4614a06d5bb8b32c5a5d5235c6d715ab15799a4c7` |
| `fimc-bns.ko` | `28,456` | `256f018292eec6700e43c7dd588f76300fbfa61bd3d149f29afe37499314cc30` |
| `hci_uart.ko` | `54,640` | `2659e37a4ab7b4fbb522767ae44206dbf7a2c05965b154992e2b2bfbe34df887` |
| `hidp.ko` | `32,976` | `3e071403476aa02706cf361349c5f0cf1c9fd93c139bf55c0fce245167e23979` |
| `imx-mipi-csis.ko` | `29,608` | `180fece7658114a25504fe8a40a6c75e3d23802a4f3c0e6764faba66b288b13a` |
| `imx230.ko` | `39,000` | `2db7c2e28cd27010043702ff1226392da37bd81c9fd8ad3f00c7614f04fe6f72` |
| `ip6_udp_tunnel.ko` | `7,776` | `cc28103003404578662cbbcce6e89d08de2a1425087a527bd20f201384755a5c` |
| `libchacha20poly1305.ko` | `13,176` | `1cc85d61536da0be008c6e59f488c5e3814405da74177cbe5f4b146a39aa1bf0` |
| `libcurve25519-generic.ko` | `34,400` | `4d55ac711072067284181876491ea5baebdc28286f2a39301aae46ee96c06f30` |
| `libcurve25519.ko` | `4,832` | `6327c2c0f155af8142d2eb3b890eb2a3dbe2c5748df79bf1fc6ece16e2596ded` |
| `m86-bcm47531-gps.ko` | `16,064` | `b0cc643534f9b6f4b12191bcffce1c16fc3ff7780e3ea21e932def001d62afe6` |
| `m86-fp-secbuf.ko` | `16,024` | `07f788c4d8c3acb13d00179e35ff0fa994b04358c3542db111c589ce11cbc207` |
| `mc.ko` | `65,576` | `9b7fc7ca1a743f1660b0730b6599158a6e601497d2004d59ff07b607515e4753` |
| `mcDrvModule.ko` | `73,504` | `52a9d90d54a7cbe515050591f5b749bb7051b37fb913fbe975bf6230469f832b` |
| `mipi-lli.ko` | `55,208` | `f892269915bf593977388b758fbaa45634946ce4600af9d570c419e14cb2e9f2` |
| `modem_if.ko` | `184,912` | `bba047684ea846284b087c038e5203984ffe12b3ed027efd556f873bf838a8e3` |
| `modem_spi_boot.ko` | `14,816` | `47a3505fb9197cdcf6d5b9a5858b6c7d9f7a5f657c5dafaaae200b8e069e37f9` |
| `ov5670.ko` | `32,008` | `a8f9dd76469f6f62bdab0996cde98a7e861b27fa424d15dad160a0ec94b28702` |
| `poly1305-neon.ko` | `14,224` | `8d0c72f8724a0b7f30f4b5a60be6086d371e742d641092473907cdb75f17a4cc` |
| `rfcomm.ko` | `71,320` | `b11c210dc339a57fb80190daa4943a985a75858f473517252fae0f6d2dc166c0` |
| `s5p-mfc.ko` | `224,664` | `d8bcaeb440beee9ce6ce6b45359136fa7f7ea2fbd0852c2766750f4c03f34da7` |
| `snd-seq-midi-event.ko` | `12,464` | `077b6f6a4371e224226eb7bd69b88039e08b5407ffb49d330280cd1e33f5a3bb` |
| `snd-seq-midi.ko` | `15,400` | `c19abda222cd2e8dd798c9386eb4c222adabde029d3cbeeb5a68021dac60b7b3` |
| `snd-seq.ko` | `108,432` | `26d181c2a70c84695c28b5bb195cc082e204e904db91028e826e374902df9f66` |
| `snd-soc-arizona.ko` | `90,592` | `80c3697bd9a6da833e54f8681907318a718418bc885dff6201c0d66b51cabfab` |
| `snd-soc-es705.ko` | `32,488` | `de843df2705ad5fd8396d78535a4979cee2ddafba111d0fa7ee4fcc9253c103b` |
| `snd-soc-es9018k2m.ko` | `31,496` | `4484541bce5268e9cc6175ad7288672d9d27db8cb506d951e7d7afe34028ed73` |
| `snd-soc-m86-wm8998.ko` | `33,760` | `870901d4180c3df083149da820dddd1dc7bf685f2b41df2a4edaa436802adbea` |
| `snd-soc-tfa989x.ko` | `18,832` | `becc695cff14c74a0c16c35ed96354721ac7483d78e4281ccd28103ee336157b` |
| `snd-soc-wm8998.ko` | `1,582,072` | `b725e19fd48dea20042ba5cc8c16e645b052cd7718afd1c27b86a3c9f79464c2` |
| `udp_tunnel.ko` | `26,560` | `e52fa2d6df2cf1e57ebd0bc2768a40ed18f1dd814018639261258f0a65f6a84e` |
| `v4l2-async.ko` | `22,256` | `c2818ce93efbac8c539ed69b9850d1bde1e1aaed4081b36703d231f754d028a7` |
| `v4l2-cci.ko` | `7,848` | `7587532332679f0c14517acd3f84d087775cac156f479f290f6f1a6ae3b5fac6` |
| `v4l2-dv-timings.ko` | `34,144` | `2ea3fe329e56263f4c4a329d5868ecec4fae698d26ec4549d53edfed3990254c` |
| `v4l2-fwnode.ko` | `19,872` | `bc8bbc9d3fbc602b74b834d02efe817c08a456f4a12d8549acf7223a7eb7f031` |
| `videobuf2-common.ko` | `83,560` | `1fd2b0a8165646ca3a0c4a61620e98c0e270852435ccb56a71b55217afe244ac` |
| `videobuf2-dma-contig.ko` | `18,288` | `07ddd936338d9d56b3fc805664585087926cf91224a46526c563ee584eb211c6` |
| `videobuf2-memops.ko` | `6,536` | `06c5cc90ca25aa0cb929a8139e7a55ef6e1fca8a68935ca43dd8d6eead9a6dd2` |
| `videobuf2-v4l2.ko` | `34,768` | `d88fa80fe7305f07868759a04c035407014518c8bcde1fc4a50a0d562f34c60c` |
| `videodev.ko` | `376,896` | `3c0cea1fa50f47fdc0680c3aeee06971e16f54b724aaff0827ec6b1309e15715` |
| `wireguard.ko` | `96,728` | `9dcf9343f1e527082abe2ad533a49044ba3038023ed26c516c8357efbff53cc0` |
