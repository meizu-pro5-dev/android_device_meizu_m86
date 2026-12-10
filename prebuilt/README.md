# Prebuilt Mainline Kernel Artifacts for Meizu PRO 5 (`m86`)

Place outputs from `kernel-android/` (`android17-m86` branch) here together from the same build:

- `Image` — Uncompressed ARM64 kernel Image (`text_offset = 0x80000`, `0x40080000 + image_size <= 0x42000000`)
- `exynos7420-m86.dtb` — Raw FDT for the 4 MiB DTB partition (or embedded DTB)
- `modules/*.ko` — Loadable kernel modules installed into `/vendor/lib/modules/` via `BOARD_VENDOR_KERNEL_MODULES`

Always update `Image`, `exynos7420-m86.dtb`, and `modules/*.ko` together so vermagic and symbol CRCs match.
Keep `Image + ramdisk <= 25,161,728` bytes (24 MiB PRO 5 `boot` partition limit minus 1 page).

## Currently Staged Build

- **Kernel release:** `6.6.144-m86-a17`
- **Kernel branch / commit:** `android17-m86` @ `7982d57e5` (includes `881ab34e6` `s3c2410_wdt` suspend/resume PMU ordering, `f8bb0d42c` S2MPS15 `REGCACHE_MAPLE` + `s2mps15_volatile`, `7982d57e5` Panfrost `trace_gpu_mem_total()`, plus `K2` Kconfig perf/autosleep/FBE-crypto & ~802 KiB trim)
- **Vermagic (all 38 modules):** `6.6.144-m86-a17 SMP preempt mod_unload aarch64`
- **Core artifacts:**

| Artifact | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `Image` | `19,568,648` | `a886157cc9cf2ce46deee60baba727c97b20ec288cc80760d93b13f22aa57a5c` |
| `exynos7420-m86.dtb` | `75,237` | `cd3958363104966371bcabe05cc1c3bb02ca79994813c24374947bb7bb3b029d` |

- **Modules (`modules/*.ko`):** `38` active modules from `out-kernel/modules.order` (`3,000,400` bytes total)
- **Aggregate SHA256 (`LC_ALL=C shasum -a 256 *.ko | shasum -a 256`):** `c513db23db7e697bbe7a521b89c1b745a64c831b303176e8eb4e7964bd47544b`

### Staged Module Checksums (sorted)

| Module | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `brcmfmac-bca.ko` | `5,832` | `3eb3df93facb0e3281c5f5e9a91abea65925d8f38da5e52124bf86de3902e04c` |
| `brcmfmac-cyw.ko` | `6,912` | `0e5ac877ce9a94026c86f44e72e43b45ec2599b8550553b273e8a76aef8badf1` |
| `brcmfmac-wcc.ko` | `5,976` | `27b495d853766a75fe73ff092189fac5c9714e32b7b821e7bc5281520ef0cd03` |
| `brcmfmac.ko` | `316,520` | `16d12361e9059e967736c1803862c7c5658d83fcbb7dc8989584003abcc2167e` |
| `brcmutil.ko` | `15,704` | `48eb1fb3d542532e49d7a376242f7d87fa7f1b1c5e45a14e57555c32b50d6794` |
| `cfg80211.ko` | `1,081,080` | `0c7050a4c2651d5772c0477f5c546896c7d692ef7ccc82fe196f92922ff4d0a5` |
| `chacha-neon.ko` | `16,136` | `5004ec8a9d74b44a70fe407a4b4f23836d0692d414f7c39ce28b8c0dc823ecb2` |
| `dns_resolver.ko` | `17,400` | `c673153c4c538210be0d96ca4ab949b86125aa29c94be89d1d68b26ce844c528` |
| `exynos-mipi-lli-mphy.ko` | `15,984` | `0287fecbc5587baaffa58e64d878b3b86627ba94a109c67cb97ebca6ae6cd201` |
| `fimc-bns.ko` | `24,432` | `30835d2fbb8ffdae220f208337e213f8025466c430a26660add50c587d490f09` |
| `imx-mipi-csis.ko` | `26,048` | `54defd19da661e263e6db78e7e8fe7779ff837911934942e9383835f61e7c290` |
| `imx230.ko` | `36,272` | `af0374674ddb6a21d402b05307fc12c65253e58e331b639886b2d14dcc86b153` |
| `ip6_udp_tunnel.ko` | `7,664` | `55e72c5d33bd79b1cb22e27d8354323a90d097dbd13578d926a50cf2799f2249` |
| `libchacha20poly1305.ko` | `12,712` | `28a3e2e892b6f3994be3bd8c5e28b1458bf12a8aaa5a75cc089f4589e3d5f3bd` |
| `libcurve25519-generic.ko` | `28,992` | `cf17d36fd8aef69a58e874810be383f25ce02367dae7ecf3a7ccd824776cb41a` |
| `libcurve25519.ko` | `5,000` | `0563ed829f9a94d00975af0e044a44381ea953d66b646b2dd9b1cd7f5c983ccc` |
| `mc.ko` | `58,744` | `44b48a992761c8763f702ee68f3361ec15ec60e89be7899c72f3b0af0f0bcf25` |
| `mipi-lli.ko` | `44,768` | `3d78fa4d200b64fb8c9ef2b0d6be11917aa7ab13daa7b9b2843bf10d9c33ba78` |
| `modem_if.ko` | `160,936` | `cbb24ac5a7ab25b9ee88294e99b8a0da4453eba943589b6f974894e4f4ed661d` |
| `modem_spi_boot.ko` | `14,032` | `7265ec840a12b3bb9846297c7c1f9b2265eb24e7b8a182d908cbff8825ed63a3` |
| `ov5670.ko` | `30,840` | `3ff16e275d831dea956a21a40b21d990813cc7eccb495d2348a6c76d5ddbe9fb` |
| `poly1305-neon.ko` | `13,720` | `3bc6c0daec2099ba56e9166459c216453c463bbbd0105d6a045d4cd3a158aaf7` |
| `s5p-mfc.ko` | `201,664` | `d50544404b385c3d2699a8a7f7f7ff48dabc84c7c4447aac9b28db1639686a35` |
| `snd-seq-midi-event.ko` | `12,008` | `ca754dc99d39032f9d89c1a611f16601432efbb388081350bbc5ad5c53cd6b87` |
| `snd-seq-midi.ko` | `14,816` | `47f71825644cce08debec0750d287606a5fba74cb1b1ae088ca30f7f6fb3ae79` |
| `snd-seq.ko` | `101,248` | `918ce2e8590ec15a0d6a5a06f7be269417867965b832e4ce1c5c0fb20edebb7d` |
| `snd-timer.ko` | `42,024` | `3a3742f2d90546dcba770491b136d34036357f122887ef6a6e178497acca7118` |
| `udp_tunnel.ko` | `23,560` | `7877f7ab931048a7b149c9b0cac98a41bf9f769f01384a8a12c282c744bc9c7e` |
| `v4l2-async.ko` | `20,736` | `e5e2172defda44cc8175f8ce8e8e3e8719c9bd2eea73b9685513cafdb3cfc12f` |
| `v4l2-cci.ko` | `8,072` | `4685e81fcd96e8a588fb2dc931bc22093e180347975aae2b349dcbe795def479` |
| `v4l2-dv-timings.ko` | `33,584` | `609837b0debf2ff29b44a632458a67fc4b8c90e2129b6f31dab2d18142ab1d8a` |
| `v4l2-fwnode.ko` | `18,824` | `81a17310d4f848e7a4f62f40d91d093cc3506f9cd6dc2b5557eb3dd83515e826` |
| `videobuf2-common.ko` | `79,824` | `42d2772e23a853a078aea8fea74ac5bcc45ce7451233a2b7bdf55dc102224c01` |
| `videobuf2-dma-contig.ko` | `17,280` | `6d7eb5941babdb3a3709ac44375f94b9b81c7e2efdd2207dadc67cfecbc18a85` |
| `videobuf2-memops.ko` | `6,544` | `8784a9ed9512fa91a9bce522310200667033fecde643b9d8c78bc7cf44a7619d` |
| `videobuf2-v4l2.ko` | `33,592` | `7da85e75d08c123b24fbd6673e63b81479eb4788ce08d294b7360c77ef74eb3e` |
| `videodev.ko` | `352,256` | `3070690f67d254e9c750dbf58f479a818906dcb97ae13a1ef06636c7e559dccd` |
| `wireguard.ko` | `88,664` | `e8b1143db3dbe061b7aa43891f56a6abea60d396f98ec1ba939a9a659f8354ed` |
