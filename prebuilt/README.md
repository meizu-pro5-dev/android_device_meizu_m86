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
- **ELF relocations (`out-kernel/vmlinux`):** `.relr.dyn` = `32,712` B (`31.9 KiB`), `.rela.dyn` = `120` B (`0.1 KiB`)
- **Kernel branch / commit:** `android17-m86` @ `d09c9a3fb` (`clk/pmdomain: exynos7420: run CMU_AUD off AUD_PLL (196.608 MHz) while pd_aud is active`):
  - `drivers/clk/samsung/clk-exynos7.c`: convert `FOUT_AUD_PLL` to `PLL_SEL(pll_1460x_signed, ..., MUX_SEL_TOPC1, MUX_STAT_TOPC1, 0)` with `196.608032 MHz` rate entry (`m=33, p=1, s=2, k=-15204`), save `AUD_PLL_CON1` across sleep, restore `DIV_AUD0`/`DIV_AUD1` before `MUX_SEL_AUD`, and run `PCLK_I2S`/`ACLK_ADMA`/`SCLK_UART` at `98.304 MHz` and `SCLK_I2S` at `49.152 MHz` while `pd_aud` is active.
  - `arch/arm64/boot/dts/exynos/exynos7.dtsi` + `drivers/pmdomain/samsung/exynos-pm-domains.c`: bind `FOUT_AUD_PLL` to `pd_aud` and `cmu_aud` so `AUD_PLL` locks on `pd_aud` power-on and gates off on `pd_aud` power-off.
- **Image & TWRP headroom:** `Image` `16,568,328` B (`15.80 MiB`); BOOT headroom `8,593,400` B (`8.20 MiB`); TWRP 12.1 estimate (`12.35 MiB` LZMA ramdisk budget) `29,518,241` B (`28.15 MiB`) → `4,036,191` B (`3.85 MiB`) before `32 MiB`.
- **Vermagic (all 58 modules):** `6.6.144-m86-a17+ SMP preempt mod_unload aarch64`
- **Core artifacts:**

| Artifact | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `Image` | `16,568,328` | `4f029f5a20085b115df0c935c5b9d42466133bb08f9421f4b3d3342dfb5ff25d` |
| `exynos7420-m86.dtb` | `76,557` | `abc080c3f7703b4d703600414eba7868252fcda2399ac2be4fc92dda4bb67620` |

- **Modules (`modules/*.ko`):** `58` active modules from `out-kernel/modules.order` (`6,249,120` bytes total)
- **Aggregate SHA256 (`LC_ALL=C shasum -a 256 *.ko | shasum -a 256`):** `2568a791069f364d2b0111e6bd4ffa6d803107162f598e51fad3e427711f4bcc`

### Staged Module Checksums (sorted)

| Module | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `arizona-i2c.ko` | `10,624` | `7ea525b8faf48e97efe617c4d11680c74e2f467cbe3dbfb8dc7c4b24b1611e92` |
| `arizona-ldo1.ko` | `13,984` | `1e03d32f69a8513c1263d9792dfa96617dc3d7733179dca2bd366307539793d0` |
| `arizona-micsupp.ko` | `13,616` | `c62568d2529de161146c6fc7109068eb5f3d1ee3708baf15d0c2558638f53ed3` |
| `arizona.ko` | `54,232` | `e65c0c7e931a2cdf8590d59ce9fd9acf02c95e4cf46f2d893a34694c923c5de8` |
| `bluetooth.ko` | `657,168` | `956d0691c2b856143054e41af9cedc73aca5d16c4cf2290064865a8ebbc353be` |
| `bnep.ko` | `28,880` | `6a9fc98df01cabd028d95821aa9bb9f4e35b6987a387710398f82c36bd854679` |
| `brcmfmac-bca.ko` | `5,640` | `a45f979a8c26340baa30922d872991bfba67fbb5b13656e6a6055725b583872b` |
| `brcmfmac-cyw.ko` | `6,824` | `33d9b0a0253ecb9a00c52f3be60d4bb34f8d1aee723edf6dfec3e1bb7eb0ef45` |
| `brcmfmac-wcc.ko` | `5,840` | `e2c8a9c707ebede7505585f9dc5b0557cf031e770a08a3e4395544038a77b27e` |
| `brcmfmac.ko` | `338,264` | `e1d32af96ba32f50e7d13e763ee918c88a43b7755eb1aea918b4de5b3730aec6` |
| `brcmutil.ko` | `16,664` | `499e92d71271087b7b8ea05b3dc71a6280917c8838a121ced2b8c245dddc00d3` |
| `btbcm.ko` | `21,848` | `c00bdaee7a2ba8f1a354ab735e31648f7ecdd29a51fe454becdc641e4a77956c` |
| `cfg80211.ko` | `1,354,360` | `c7f3d32dec9421968bace5f25851357f6466fb2b2c32ee54d9910a88c4bf0428` |
| `chacha-neon.ko` | `17,024` | `fc0761c9b5d557d6908dedcecc6951335dd701c70d010ac8f9b387c6997c0df4` |
| `cmac.ko` | `9,392` | `d55b55308ab4a42baa428c998221e43a21bc9ccf72d6003feab9c8fb9480cb10` |
| `dns_resolver.ko` | `17,640` | `a3260c8acbc12c2938e0b07d6e02d3ab7e96952eabd63525c1bc405aa56e5ac1` |
| `ecc.ko` | `33,192` | `7f5f2426e4145b0b700f37bc2c425c83ed101460d09355a27fdddaa8cda2e6cb` |
| `ecdh_generic.ko` | `11,728` | `a2dfa510dfcf9f38b705d65ab42c3f033b29abe93aee76a59492ccbca1732170` |
| `exynos-mipi-lli-mphy.ko` | `16,656` | `b73a3a75dea6b06c16388de2c03b009c5738f067a6f3d7a05da781a6e519864c` |
| `fimc-bns.ko` | `28,264` | `5d2a28b51b571e9ee46c60cdd8f1684305ceb091f0f228f887d4a03ce64806d3` |
| `hci_uart.ko` | `54,128` | `32ab1ff978e1bb51450b157209522fe3563ec3ccaa52979bd020c36a1565043a` |
| `hidp.ko` | `32,720` | `5f7f80dfa8f018b5565eda0b5799491ecc5c6735fe8dc0c27f2b8287700aa1ad` |
| `imx-mipi-csis.ko` | `29,480` | `c006b84f148df35a78633b284e35a3ad5ea6d5342362f266fa6d45ba0f98753e` |
| `imx230.ko` | `38,808` | `c4608060ca1b042a9dcfa4b479d5f74b22816db18120509a652d9475cd815bd0` |
| `ip6_udp_tunnel.ko` | `7,776` | `31004b8da824ae73a81ef91a1e5dd42efd08f889582c44772e8b40d1e446dade` |
| `libchacha20poly1305.ko` | `13,112` | `e4f511842c8a708a59ab7c44a646e22090e3e323ed449df9a88916e6d28c3abe` |
| `libcurve25519-generic.ko` | `33,760` | `01c73ff7833c8dd413d6c2c06185db45404440f502b8a270791238a8a4a89745` |
| `libcurve25519.ko` | `4,832` | `6327c2c0f155af8142d2eb3b890eb2a3dbe2c5748df79bf1fc6ece16e2596ded` |
| `m86-fp-secbuf.ko` | `15,960` | `c58435493bf26442556b40781cd389a509ba85b91c07866111f75427c2154673` |
| `mc.ko` | `64,936` | `710e435264158946208bab845f8a444112a8b4c3c01614af33e753ab367585e5` |
| `mcDrvModule.ko` | `72,992` | `787d94b2b5f56b1bfbe9916f4358969c8247e0079f0fd861070db693cc3fe574` |
| `mipi-lli.ko` | `53,856` | `dd501d58a62862a9a2185e0f3f98acfd012ee8559a0678b35c5060eb9746b9cc` |
| `modem_if.ko` | `180,648` | `0e220c40a2e458e5e0d08a8699ee57d8ee622206c1ce6d9bbf5b06f162d656e0` |
| `modem_spi_boot.ko` | `14,840` | `5cd541c4ad99e1968b280d98aeab17a2e7b5145342cf0a770383b217424b25cf` |
| `ov5670.ko` | `31,816` | `9a2825d11be3bf0ae753094a4bc852ce2cf7eec204b4320ea998e52f7d136cfc` |
| `poly1305-neon.ko` | `14,160` | `bc64c7ae0b900e1b07bc0e5ff63077891ed2cb0aeca51006f7d5d3e1377d4e82` |
| `rfcomm.ko` | `70,552` | `23344081a37b02b1d7f96175cbecb574c895e570a491348523e5f124bbf19154` |
| `s5p-mfc.ko` | `223,320` | `88668ab3859c7167b177efbfb7650350c16a68f364b474db52f0689f82484a27` |
| `snd-seq-midi-event.ko` | `12,400` | `65f0d059c0658dd98f8663822a95c3102ab54cbb241f036eb25ae8ef0b0d7486` |
| `snd-seq-midi.ko` | `15,272` | `5781c92548b73fe74f1782c76d8960a02ab2d48220b2abf105805db7406334e7` |
| `snd-seq.ko` | `107,024` | `57e92830398c6562a8a4157215c9d5c7f67630e428b3357047717e3227061870` |
| `snd-soc-arizona.ko` | `89,768` | `be1cba7f4c89b19e0ee3ef76dcd2178e11b362c0fa9cb3bb32abba13b0fa525a` |
| `snd-soc-es705.ko` | `26,048` | `7cfa11b1ebab43dc69f13105bb160d1f54d7bc76470fc418eb2e8ec5a1069228` |
| `snd-soc-es9018k2m.ko` | `31,304` | `86c1ff5aa2bf27cad40c86a3062a8d82d584a5c8764ae8594d9822b87b6322fb` |
| `snd-soc-m86-wm8998.ko` | `25,168` | `e5594e8a1a324f0eeb2e329d89f41f915c82c360192c23748041c08e4d3ad2ff` |
| `snd-soc-tfa989x.ko` | `18,704` | `144e3b3ca598c34a5535848259ee68464c166ee9cb463361656a14beac5e7435` |
| `snd-soc-wm8998.ko` | `1,582,008` | `eee14d7ca8f978c8f3c44274ac1515f855403a650af799f2dc3d9d33f8d322d3` |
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
