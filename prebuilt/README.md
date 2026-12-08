# Prebuilt Mainline Kernel Artifacts for Meizu PRO 5 (`m86`)

Place outputs from `kernel-android/` (`android17-m86` branch) here together from the same build:

- `Image` — Uncompressed ARM64 kernel Image (`text_offset = 0x80000`, `0x40080000 + image_size <= 0x42000000`)
- `exynos7420-m86.dtb` — Raw FDT for the 4 MiB DTB partition (or embedded DTB)
- `modules/*.ko` — Loadable kernel modules installed into `/vendor/lib/modules/` via `BOARD_VENDOR_KERNEL_MODULES`

Always update `Image`, `exynos7420-m86.dtb`, and `modules/*.ko` together so vermagic and symbol CRCs match.
Keep `Image + ramdisk <= 25,161,728` bytes (24 MiB PRO 5 `boot` partition limit minus 1 page).

## Currently Staged Build

- **Kernel release:** `6.6.144-m86-a17`
- **Kernel branch / commit:** `android17-m86` @ `593bc8830`
- **Vermagic (all 38 modules):** `6.6.144-m86-a17 SMP preempt mod_unload aarch64`
- **Core artifacts:**

| Artifact | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `Image` | `17,899,528` | `1c6cae2098ac2b5f4dee4f834b6a805faf74dc043fdd0cca18b4c222c5d350a6` |
| `exynos7420-m86.dtb` | `75,014` | `59422265f583cffe08efcd8692c5ec9a8013ed10d5559529bb1fa809e1445125` |

- **Modules (`modules/*.ko`):** `38` active modules from `out-kernel/modules.order` (`2,368,840` bytes total)
- **Aggregate SHA256 (`LC_ALL=C shasum -a 256 *.ko | shasum -a 256`):** `f163d0f521fe9cf0c62aa4e78ef9d5c151935831f0eb0095ed404e7b73485219`

### Staged Module Checksums (sorted)

| Module | Size (bytes) | SHA256 |
| :--- | ---: | :--- |
| `brcmfmac-bca.ko` | `5,256` | `82a651c26e4e5ddcb5175e9ca43beb48f67c5b44ea563e7da514428c8b3a4b00` |
| `brcmfmac-cyw.ko` | `6,336` | `1ef532070f3ac0f310ef9909f949130cf525cb426caf1e500fd523cc8404d4d9` |
| `brcmfmac-wcc.ko` | `5,400` | `890b0193c8852b04d19579e9b0de2bbc4ec66d3a2b51246ac2643d6096617a0d` |
| `brcmfmac.ko` | `315,744` | `0e68fcce7504d4ca1d612fa56508abae6dde281be97abb2d01103988cbb45f13` |
| `brcmutil.ko` | `15,128` | `9a1d3990526a7ae4552740d15aa0d842b7046d96ae61509dc2de9dcce6219005` |
| `cfg80211.ko` | `400,040` | `2d33166351353bf42a136552448774aa2557f0ac4701e7c99245d23a66e5c095` |
| `chacha-neon.ko` | `16,064` | `50fe6cf90716d95eacc6dc48c5433955d6b0b8f424ceb6949da9a02b7234af24` |
| `dns_resolver.ko` | `16,824` | `2ec898d236e2d663be115b91cabf0c0235ce41a7cbf3d93601d5df949b458196` |
| `exynos-mipi-lli-mphy.ko` | `15,408` | `2f64c9639249c813dd7b4d3155aba88a7af95aa27325e18d49a9dbf0a85cbf36` |
| `fimc-bns.ko` | `23,856` | `ba3342ca892d051c43c461cc3290a4ff85165c0d7b37e462d8ce946ce1bd5b54` |
| `imx-mipi-csis.ko` | `25,472` | `05c92a2c404f15ec058d5ae9655240969b1b6311d5b5b98f12b3b47ca4762be7` |
| `imx230.ko` | `35,696` | `778a35f3fa005b8934ebe2083795319746a5b7028375f4571255bc01164949ae` |
| `ip6_udp_tunnel.ko` | `7,088` | `43c0e818b49bf216330e3da57b8122de96ca48e5dffed9f0d674c68c7ca6a3e5` |
| `libchacha20poly1305.ko` | `121,088` | `fd5e7f5800eea727f3bbab2c109705c43dd3653bb97fda817254b0ccdf8d67c7` |
| `libcurve25519-generic.ko` | `28,416` | `dd875361f1b472655ebc78fc68120dc9e8dd6b3a6a912c4f48ef008cc3a11969` |
| `libcurve25519.ko` | `14,744` | `67070aea67ca03ec2ff61856bebca90a1ee3b25d03dbee84b0ba3b29804447ef` |
| `mc.ko` | `58,168` | `1d61223efdcfbf7a904e118d51b5f240e321da2b4d06ab5ff1b37895a0b885af` |
| `mipi-lli.ko` | `44,192` | `a641fa62255c7f0099628d8b5e31b1e142a4b462e15500307a5a1b6243bdffda` |
| `modem_if.ko` | `160,360` | `bf7f8749556bae0a84e1b543e8acd56e295bb8557cd82ebeda75fde064d3a5ae` |
| `modem_spi_boot.ko` | `13,456` | `419345d0c3df628a224da971b2e6790b88b970d6ddfab528e8a521b2adff30f0` |
| `ov5670.ko` | `30,264` | `b1be8179d3f00e1223e1eb67757cf97d002d30c9d946b45c69467464f4080a11` |
| `poly1305-neon.ko` | `13,696` | `e86247ff69f636b6646d07678498ce00b9ae5953d82c346f1b2245195c574721` |
| `s5p-mfc.ko` | `201,088` | `8fbdba30fff9712487276e372b696b579180111c9fbe6df111c6bcf468294aed` |
| `snd-seq-midi-event.ko` | `11,432` | `edf6142277a7dc978d80b553688fc9d2bbb57ffa20422ee80ff252960c50bb85` |
| `snd-seq-midi.ko` | `14,240` | `21fe7d68f98d18b8e9259019fe93244c2530aa9f46a1408d8abfecce10c10c37` |
| `snd-seq.ko` | `100,672` | `d5a9e875290941aa8941cf32f0e722052bdd26eb1bb5a8d2a3558a1ffb853a9f` |
| `snd-timer.ko` | `41,448` | `985b679c500262547d9383be28576a6b0901f1d752b9b6dd9fdf96e99172a6db` |
| `udp_tunnel.ko` | `22,984` | `0033096e48e196541438a1882709a74d942ee88f6f3be909d8d1e1711cf02651` |
| `v4l2-async.ko` | `20,160` | `f819dd5c6574db25533ab3aea8eaa493e7b28243fd68dd58a87cc34453cad487` |
| `v4l2-cci.ko` | `7,496` | `1142561db6762d576e069efaee65b3cc614b113496fa2f3dd068eeac3a4ad803` |
| `v4l2-dv-timings.ko` | `33,008` | `f00b00bb048b4a0da3c48ce4c91a14fa8d2e87db940e73948050332a8eff5236` |
| `v4l2-fwnode.ko` | `18,248` | `24bba09227b469c58e9791414aebfae6ed359e7763c04199c0c004e71f878880` |
| `videobuf2-common.ko` | `65,016` | `0f1c268bd850b4b4420df139dc1ffc2df511a627905a85815f0614d07159ab53` |
| `videobuf2-dma-contig.ko` | `16,704` | `20cb41c47bb472a22146a9739227bbb214ce1e7d74eb3fab0bc32a4dcd3ea8c4` |
| `videobuf2-memops.ko` | `5,968` | `f3c64ecf97bc2ed68f7c09bf056aef3ff22ce959491a6b18960bc40e314dfed5` |
| `videobuf2-v4l2.ko` | `33,016` | `939831222826db1c6f2be8d492d6be30d58db70fe7bedba76a13f5dbc7d9a261` |
| `videodev.ko` | `316,160` | `465b330041b99f6fd91bdeb68d45fa437541e32ff7a8073c1a146e35904aa5c7` |
| `wireguard.ko` | `88,504` | `1aa6a05f54bf69162d4689d411b9d92e7d02c9e68636741e7f5b661c6fc697d1` |
