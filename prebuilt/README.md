# Prebuilt Mainline Kernel Artifacts for Meizu PRO 5 (`m86`)

Place outputs from `kernel-android/` (`android17-m86` branch) here together from the same build:

- `Image` — Uncompressed ARM64 kernel Image (`text_offset = 0x80000`, `0x40080000 + image_size <= 0x42000000`)
- `exynos7420-m86.dtb` — Raw FDT for the 4 MiB DTB partition (or embedded DTB)
- `modules/*.ko` — Loadable kernel modules installed into `/vendor/lib/modules/` via `BOARD_VENDOR_KERNEL_MODULES`

Always update `Image`, `exynos7420-m86.dtb`, and `modules/*.ko` together so vermagic and symbol CRCs match.
Keep `Image + ramdisk <= 25,161,728` bytes (24 MiB PRO 5 `boot` partition limit minus 1 page).

## Currently Staged Build

- **Kernel release:** `6.6.144-m86-a17`
- **Kernel branch / commit:** `android17-m86` @ `e5fa27361` (includes `f0a288d54` ES9018K2M Hi-Fi 2.0 + WM8998 HPDET/impedance + `e5fa27361` ES705 DSP route/IRQ/DMIC)
- **Vermagic (all 38 modules):** `6.6.144-m86-a17 SMP preempt mod_unload aarch64`
- **Core artifacts:**

| Artifact | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `Image` | `20,389,896` | `995b48ede5860b7e8ff76b16f5cb87e4efb1291d4d4dbb2ac517575e8087af05` |
| `exynos7420-m86.dtb` | `75,237` | `cd3958363104966371bcabe05cc1c3bb02ca79994813c24374947bb7bb3b029d` |

- **Modules (`modules/*.ko`):** `38` active modules from `out-kernel/modules.order` (`3,112,384` bytes total)
- **Aggregate SHA256 (`LC_ALL=C shasum -a 256 *.ko | shasum -a 256`):** `60cb95f97307e036efc8d3a0cf6bb4dfef2c9f38a87d0d24a00170c816f4182f`

### Staged Module Checksums (sorted)

| Module | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `brcmfmac-bca.ko` | `5,832` | `1c9402506a63c6c0afaa3c73577b44dc0692821d4a42d56a58ab18ad95c40543` |
| `brcmfmac-cyw.ko` | `6,912` | `525fd1a49edf40b934e96166ccec88aa1f22d1bdffe7764e18bbfecb80f74a68` |
| `brcmfmac-wcc.ko` | `5,976` | `0352d628c6bf341056ac574645db50885632bdc260ed329784a9bb89fbcab51d` |
| `brcmfmac.ko` | `316,520` | `0483b89e9e11623278e14731b4090d2117fa532b081f721f41c6d53c9e9f909d` |
| `brcmutil.ko` | `15,704` | `c606de92170e7d9a8197340cc61e0de254ee6747359e9b9b8743c3bfac59edeb` |
| `cfg80211.ko` | `1,072,896` | `c9c140988dd1904c47a3d6fbb0c97052a0bb68310904464edbd992a54e0afcfc` |
| `chacha-neon.ko` | `16,640` | `1a5ee3b250c105497b2cd1153a64a6a819e236caae0f5c02b1ba18f65f745bd2` |
| `dns_resolver.ko` | `17,400` | `19459544ab82daf7bf708affadbacb249f1eb40e3de4f7efd54307747aa24634` |
| `exynos-mipi-lli-mphy.ko` | `15,984` | `3b9d175ff6583425bf075ae9ca284a80b0bef19e3a785710eec40350d482f178` |
| `fimc-bns.ko` | `24,432` | `3cb32605c09dcc647f93048934537efc7d6988fe49297197292ba077759d144a` |
| `imx-mipi-csis.ko` | `26,048` | `eff0de813bc984f556ec3f1a5c67782bb02f4dba4630708d1593df3fc270e449` |
| `imx230.ko` | `36,272` | `a5b7d022b04d8d1eadf909bf8461841c2fcab3e9db0e30b9d48e69c8bc52f775` |
| `ip6_udp_tunnel.ko` | `7,664` | `836395a7847f80d0c00fcff1d0c8bb83dfcfc3c705e0d4a61ab9422cb283a51b` |
| `libchacha20poly1305.ko` | `121,664` | `f01dd0a9957da578c7edd8478a8a9c12e6ccc98f24289b14edc78bae89b13897` |
| `libcurve25519-generic.ko` | `28,992` | `02f765a7330badf19ce0ecd5e744aa9c2e200bc1dd6732623494ddb14d20f26a` |
| `libcurve25519.ko` | `15,320` | `51a9da71011aaa31673b3c4e78ddc29316019a542bdc0e75aed5a088de708423` |
| `mc.ko` | `58,744` | `4737bf67307eb233f4366b2c89963afb6895b49de13ff7b92db06419a50eb9a4` |
| `mipi-lli.ko` | `44,768` | `421d025a8757f34f7ff48205d6fd5375a449d2760c2495d2bf6f249709ad9036` |
| `modem_if.ko` | `160,936` | `badf7844639de0bd350de662b053be4b28b37fb67f4a0cbb30587b804ddd4bc8` |
| `modem_spi_boot.ko` | `14,032` | `2e037fc623ee91fc1a890c84491425ff0b8df95d60ed6800fc5587fe6cdbf8cb` |
| `ov5670.ko` | `30,840` | `eb0c9a3181bbc4da9bda4e39d3eb01db36f7461968f6503525c739b6dfedc2ef` |
| `poly1305-neon.ko` | `14,272` | `b683d6809c70428191dc5d522d4726fdc69710a7436b489f650d26c0f153c132` |
| `s5p-mfc.ko` | `201,664` | `1789014ed6c8a25eac09d68aa37d28f1adf87e0534ec13626bb59c69fcda7b0b` |
| `snd-seq-midi-event.ko` | `12,008` | `709e88b0679c6ecd1c943803af0447777d375421bb6305651e7760872b01368a` |
| `snd-seq-midi.ko` | `14,816` | `768227a2d0b3dea28f501e803c36edfa35ada124d05e6bb48ab569547148bdcd` |
| `snd-seq.ko` | `101,248` | `f2118bdbc866365f685d8165270b70814490db6c99612c3fd0f0e978406b371e` |
| `snd-timer.ko` | `42,024` | `61abeb6f1bb37b8b0a458162be4bdbe3c40b6562ef8b97731a612a7d50849aee` |
| `udp_tunnel.ko` | `23,560` | `e5336c555e179c251c9cfb5804815634488704c819577084ba1394399cd0d6bf` |
| `v4l2-async.ko` | `20,736` | `b1b87c4e194cba9c4683e4af43e5eee3ce82edd90612a3cbf9b5b0b36da6685c` |
| `v4l2-cci.ko` | `8,072` | `552ccb20a8386bd091200b45b5e65e0184bc698916e6634202c1f2bd19a08f2b` |
| `v4l2-dv-timings.ko` | `33,584` | `1b2e2eacad60e9d2b6d71549f6d0a97bfb525304b748cd9398fbf2e7d4aea09f` |
| `v4l2-fwnode.ko` | `18,824` | `7c671f56ecde7d53fb631721b666004f448b7b4cd48f20b603173157a5b88038` |
| `videobuf2-common.ko` | `79,512` | `e723bdbfaf59ae05dedfab5bb3dc604b5a5b237f9604762e9b9474a1692b21b8` |
| `videobuf2-dma-contig.ko` | `17,280` | `3299a1be5285f40018b4feba9fd04e827d898cb4345b5843a644d59f4d62d571` |
| `videobuf2-memops.ko` | `6,544` | `3209751c56f961f2694f60a6f185bb7dfca0840a0b07ffd7c5f57ca922014a7a` |
| `videobuf2-v4l2.ko` | `33,592` | `bc570040f41acd25a1c1d3b903d3d1ee8de755f815f481204bc308cb438dbfee` |
| `videodev.ko` | `351,952` | `ec0f29b2b0bd30a732c4570e94ee03814732473afbd4b606b0e890db92ebacd1` |
| `wireguard.ko` | `89,120` | `5390097ec5e3b6a9e112f653fff9f8d9ae066bded0c6bb518f9851cc118c85ad` |
