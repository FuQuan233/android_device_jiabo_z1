# 佳伯 Z1 源码补丁

从 Android 源码根目录依次应用两个 minigbm 补丁，再构建 Z1。第一个补丁与 A1260 共用，包含让分配器释放 DRM master 的修复。如果工作区已经应用了这份公共补丁，从第二条 `git apply` 开始。

```sh
shared_patch=$(mktemp)
curl -fsSL -o "$shared_patch" \
  https://raw.githubusercontent.com/FuQuan233/android_device_aic_a1260/88415692257d2aaf78f049fa9e6a6b4f73a00e77/patches/minigbm-mt6580-display-and-lima.patch &&
  git -C external/minigbm apply "$shared_patch"
rm -f "$shared_patch"

git -C external/minigbm apply ../../device/jiabo/z1/patches/minigbm-mt6572-uncached-buffers.patch
```

Z1 补丁注册 SimpleDRM 后端，并让 MT6572 的 SimpleDRM 路径从 `system-uncached` 分配共享缓冲区，通过 DMA-BUF 文件描述符做 CPU 映射。实机验证了应用图标、GPU 位图读回、截图和最近任务切换。

Z1 的最低背光档复用 A1260 的 DRM Composer 背光映射。在还未应用该映射的源码树中，从 Android 源码根目录运行以下命令。

```sh
shared_patch=$(mktemp)
curl -fsSL -o "$shared_patch" \
  https://raw.githubusercontent.com/FuQuan233/android_device_aic_a1260/34ee28b3b451b818588086605242c1ca9efb1e56/patches/drm-hwcomposer-mt6580-utgard.patch &&
  git -C external/drm_hwcomposer apply --include='utils/SysfsBacklightController.*' "$shared_patch"
rm -f "$shared_patch"
```

构建 Z1 的 Android 系统前，从源码根目录应用以下 USB 补丁。

```sh
git -C frameworks/base apply ../../device/jiabo/z1/patches/frameworks-base-legacy-usb-enumeration.patch
git -C packages/apps/Settings apply ../../../device/jiabo/z1/patches/settings-legacy-usb-peripheral-role.patch
```

Z1 的 USB 控制器使用固定的设备模式。Settings 根据 USB gadget 的连接事件识别数据角色，以启用文件传输和照片传输选项。Android USB 服务会在模式切换期间等待电脑重新枚举，超时后恢复默认模式。

SELinux 策略把 eMMC 遥测节点标为 `sysfs_devices_block`。构建系统镜像前应用以下补丁，供 `storaged` 读取 eMMC 版本及磨损指标。已应用 A1260 同类规则的共用工作区可跳过。

```sh
git -C system/sepolicy apply ../../device/jiabo/z1/patches/platform-storaged-emmc.patch
```

Z1 的 system 和 vendor 使用可写的 ext4。调试版可以用 `adb root` 和 `adb remount` 直接将两者重新挂载为可写。构建新版 boot 时应使用 Android 原生 init。

设备配置从 `kernel/aic/mt6580` 构建内核和 DTB，由 Android 构建系统打包 boot。原厂 Mali 用户态位于 `vendor/jiabo/z1-gpu`，配套兼容库的构建脚本在内核的 `tools/mt6572-bringup/mali/build.sh`。

```sh
source build/envsetup.sh
lunch lineage_z1-cp2a-userdebug
m -j24 bootimage vendorimage
```

FM 收音机使用原厂 MT6627 DSP 补丁和系数。用 `debugfs` 从原厂
`system.img` 的 `/etc/firmware/mt6627/` 提取
`mt6627_fm_v1_patch.bin` 和 `mt6627_fm_v1_coeff.bin`，保存到
`vendor/jiabo/z1-wireless/firmware/mt6627/`。这两个文件是芯片固件，适用于同款 Z1。

构建前应用音频 HAL 补丁，使带 ALSA 地址的 FM 输入使用板载声卡。实机的主音频 HAL 使用阻塞式 ALSA 读写，避免模拟器路径的跳帧和补静音。

```sh
git -C hardware/interfaces apply ../../device/jiabo/z1/patches/audio-aidl-fm-alsa.patch
```

收音机的输出键打开 Android 媒体输出选择器，通知也关联到同一个媒体会话。
保留耳机作为天线时，可以从系统选择器切换到内置扬声器。

```sh
git -C packages/apps/FMRadio apply ../../../device/jiabo/z1/patches/fmradio-system-output-switcher.patch
```
