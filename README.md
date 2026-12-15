# Meizu PRO 5 (`m86` / Exynos 7420) — LineageOS 24.0 (Android 17) Device Tree

Meizu PRO 5（`m86` / Samsung Exynos 7420）的 **Android 17（LineageOS 24.0）** 设备树，基于主线化 **Linux 6.6.144 ACK** 内核构建（不使用原厂 3.10 闭源内核或专有 GPU/HWC 驱动）。

## 关联仓库 / Related Repositories

| Repository | Branch | Description |
| :--- | :--- | :--- |
| `meizu-pro5-dev/android_device_meizu_m86` | `lineage-24.0` | PRO 5 设备树、开源 AIDL HAL、SELinux 策略、Overlay、`M86Parts` 与最小平台补丁 |
| `meizu-pro5-dev/android_vendor_meizu_m86` | `lineage-24.0` | 硬件固件（Wi-Fi/BT/MFC/ES705/Shannon 333 Modem）、Trustonic/FPC TEE、SIT RIL、`gpsd` 与预编译开源 Mesa Panfrost |
| `meizu-pro5-dev/linux` | `android17-m86` | Linux 6.6.144 ACK 主线化内核（内嵌 DTB、`m86_android17_defconfig`） |
| `meizu-pro5-dev/android_device_meizu_m86-twrp` | `twrp-12.1` | 适配主线 DECON7 DRM/KMS 与 32 MiB 分区预算的 TWRP 12.1 设备树 |

---

## 当前适配状态 / Current Status

### 已完成并实机验证（Working）

| 模块 / Subsystem | 状态与实现要点 |
| :--- | :--- |
| **内核与安全** | Linux `6.6.144` ACK（`#52`、Clang 18 + LLD、`CONFIG_RELR=y`、`CONFIG_SHADOW_CALL_STACK=y`、39-bit 用户态 VA 兼容 GKI/GSI、内嵌 DTB、59 个模块化驱动） |
| **CPU / 功耗 / 内存** | Atlas + Apollo DVFS + EAS + 4 路 TMU 温控 + C2/CPD；`bus-mif` 下探至 `276 MHz` + ARMv8 PMU `exynos7420-memlat` 动态内存调频；Android 17 `mmd` ZRAM（LZ4 + Zstd 重压缩）、MGLRU、LMKD、分层 `powerhint.json` |
| **真 Suspend-to-RAM 深睡** | Exynos 7420 `SYS_SLEEP`（默认 `mem_sleep=deep`）、38 路 S2MPS15 `OPMODE_STANDBY` 电源轨门控、PCIe1 Wi-Fi / UFS `spm_lvl=5` / microSD / DECON7 / USB DWC3 / Panfrost GPU / Shannon 333 基带 / DRV2605 全链路深睡唤醒恢复 |
| **蜂窝基带与 VoLTE / IMS** | Shannon 333 基带（`m86-cpboot` + `m86-rfsd` 保护 `/efs/nv_data`）；纯 AIDL V5 `IRadio` HAL（DSDS 双卡双待、4G/LTE 数据、热点转发 conntrack/TC 完整支持）；原生 Android 17 **VoLTE / IMS** 协议栈（CP 原生 AIMS、`rmnet2` IPv6 + P-CSCF） |
| **音频、通话与 Hi-Fi 2.0** | 独立开源 Audio & Effect AIDL HAL；WM8998 + TFA9890 扬声器；**ES9018K2M + OPA1612 Hi-Fi 2.0**（24-bit/192 kHz 直出、阻抗检测、增益/滤波器经 `M86Parts` 控制）；ES705 机身 3 麦克风；**蜂窝通话（含 VoLTE HD / AMR-WB、听筒/免提/耳机路由）与独立 BT-SCO 音频** |
| **硬件 GPS / 多星定位** | Broadcom BCM47531 硬件 GNSS（模块化 `m86-bcm47531-gps.ko` + 纯 AIDL V4 `IGnss` HAL + `gpsd`），支持 GPS / GLONASS / **北斗（BeiDou）**、v5 多星 PSDS/LTO 与千寻 SUPL 辅助定位 |
| **显示与图形** | 主线 `exynos-drm` DECON7 60 Hz OLED（S6E3FA3）、硬件 TE 同步、自动亮度与 LiveDisplay；开源 Mesa **Panfrost** Mali-T760 MP8 OpenGL ES 3.1 |
| **无线与连接** | BCM43455 PCIe Wi-Fi（2.4 GHz / 5 GHz STA + 瞬开 2.4/5 GHz SoftAP、标准 nl80211 与 `regulatory.db`）；BCM4345C0 蓝牙（A2DP/AVRCP/HID/SCO）；NFC（NXP PN544） |
| **存储与相机 / 硬编解码** | UFS 2.0 + **microSD 卡槽**（`dw_mmc-exynos` `mmc_2`、热插拔检测与 S2R 恢复）；前后双摄（IMX230 21MP + OV5670 5MP）预览/拍照/录像 + 双色温闪光灯（LM3644）；`s5p-mfc` v9 V4L2 Codec2 AIDL 硬件编解码（H.264/HEVC/VP9） |
| **TEE 与生物识别** | Trustonic `t-base` TEE + KeyMint / Gatekeeper + FPC1155 指纹识别（Class 3 STRONG） |
| **交互与外设** | ST FTS 触控（含 ESD 自动恢复与双击亮屏 DT2W）；Flyme 风格 **mBack**（轻触返回、按压主页、导航栏实时切换，经 `M86Parts` 控制）；全传感器（CWMCU）、LP5562 硬件引擎呼吸灯、DRV2605 震动马达、双 BQ25892 + FUSB302 USB-C 充电/OTG、整机唯一硬件身份读取（`m86-identity`） |

### 待适配项（Roadmap / Not Yet Implemented）

- **SELinux Enforcing 与 FBE 加密**：全硬件模块已基本就绪，下一步计划收口 SELinux 策略切换 Enforcing，并结合 TWRP 加密套件启用 FBE。

---

## 编译指南 / Build Instructions

### 1. 编译内核（Clang / LLVM）

```bash
git clone -b android17-m86 --depth 1 https://github.com/meizu-pro5-dev/linux.git kernel-android
KERNEL_DIR="$PWD/kernel-android" bash device/meizu/m86/configs/kernel/build-kernel.sh
```

脚本会使用 `m86_android17_defconfig` 构建未压缩 ARM64 `Image`（内嵌 DTB）、`exynos7420-m86.dtb` 与全部 `.ko` 模块，执行 Kconfig 与分区体积校验，并自动同步至 `device/meizu/m86/prebuilt/`。

### 2. 同步 LineageOS 24.0 源码

```bash
mkdir -p lineage-24.0 && cd lineage-24.0
repo init -u https://github.com/LineageOS/android.git -b lineage-24.0 --git-lfs --depth=1

mkdir -p .repo/local_manifests
curl -fsSL https://raw.githubusercontent.com/meizu-pro5-dev/android_device_meizu_m86/lineage-24.0/local_manifests/m86-lineage-24.0.xml \
  -o .repo/local_manifests/m86.xml

repo sync -c --no-clone-bundle --no-tags -j$(nproc)
```

### 3. 应用平台最小补丁并编译

```bash
# 应用 minigbm、v4l2_codec2 及导航栏实时切换等最小补丁集
bash device/meizu/m86/patches/apply.sh "$PWD"

# 将第 1 步生成的内核产物放入 device/meizu/m86/prebuilt/ 后开始编译
source build/envsetup.sh
lunch lineage_m86-cp2a-userdebug
m -j$(nproc) bacon
```

---

## 刷机须知与硬件安全红线 / Flashing & Safety Warnings

> **重要警告 / CRITICAL WARNINGS**
> 1. **严禁覆写 `sda25`（`dtb` 分区）**：本移植采用 `CONFIG_M86_BUILTIN_DTB=y` 将主线 DTB 嵌入内核，原厂 `sda25` 必须保持原样以便回退与兼容 S-Boot。
> 2. **分区体积硬上限**：`boot.img <= 24 MiB`（`25,161,728 B`），`recovery.img <= 32 MiB`（`33,554,432 B`）。
> 3. **推荐使用 TWRP 本地安装（避免 `adb sideload`）**：刷机前请先备份重要数据与关键分区。

```bash
# 进入配套 TWRP 12.1 后：
adb push lineage-24.0-*-UNOFFICIAL-m86.zip /sdcard/
adb shell twrp install /sdcard/lineage-24.0-*-UNOFFICIAL-m86.zip
adb reboot
```

首次从官方 Flyme 或旧版本跨大版本刷入时，请在 TWRP 中执行 `Format Data`（注意保存个人数据）。

---

## 许可证 / License

除各子目录另有声明外，本设备树源码按 [Apache License 2.0](LICENSE) 发布。内核遵循 GPL-2.0；闭源固件与 TEE 组件版权归原厂及芯片供应商所有（存放于独立的 `android_vendor_meizu_m86` 仓库）。
