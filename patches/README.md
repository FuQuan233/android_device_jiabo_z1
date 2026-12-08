# 佳伯 Z1 的 Android 源码补丁

`series` 每行记录 Android 子仓库、已核对的上游提交和补丁文件。同一个仓库的补丁按文件中的顺序应用。内核和设备配置仍由各自的 Git 仓库管理。

## 从干净源码构建

当前产品配置包含 TWRP 的 Soong 配置。在首次同步源码前，将 `twrp-local-manifest.xml` 放到 `.repo/local_manifests/`，然后用 `repo sync` 获取清单固定的 Recovery 和 TWRP vendor 仓库。如果已有另一份清单替换同两个项目，使用其中一份。其余子仓库的补丁基线见 `series`。

在 Android 源码根目录运行以下命令。第一遍检查所有子仓库的版本，再按顺序应用补丁。

```sh
(
    set -eu
    patch_dir="$PWD/device/jiabo/z1/patches"

    while read -r project base patch; do
        if [ "$(git -C "$project" rev-parse HEAD)" != "$base" ]; then
            printf '%s 的补丁基线应为 %s\n' "$project" "$base" >&2
            exit 1
        fi
    done < "$patch_dir/series"

    while read -r project base patch; do
        git -C "$project" apply "$patch_dir/$patch"
    done < "$patch_dir/series"
)
```

设备配置从 `kernel/aic/mt6580` 构建内核和 DTB，由 Android 构建系统打包 boot。原厂 Mali 用户态位于 `vendor/jiabo/z1-gpu`，配套兼容库的构建脚本在内核的 `tools/mt6572-bringup/mali/build.sh`。

```sh
source build/envsetup.sh
lunch lineage_z1-cp2a-userdebug
m -j24 bootimage vendorimage systemimage
```

Z1 的 system 和 vendor 使用 ext4。调试版可以用 `adb root` 和 `adb remount` 直接重新挂载为可写。新版 boot 使用 Android 原生 init。

同一产品用 `m -j24 recoveryimage` 构建 TWRP，产物为 `out/target/product/z1/recovery.img`。该镜像使用 Z1 的 32 MiB GPT recovery 分区和当前 Android 内核，支持未加密的 ext4 userdata。

在 Android 源码根目录运行 `device/jiabo/z1/build.sh otapackage` 构建完整 OTA。OTA 沿用设备构建生成的 boot.img，保留 LK 所需的 MediaTek KERNEL 和 ROOTFS 子头。

## 补丁覆盖的功能

- minigbm 的公共补丁沿用 A1260 设备树的 `88415692257d2aaf78f049fa9e6a6b4f73a00e77` 版本。Z1 在此基础上注册 SimpleDRM 后端并使用 `system-uncached` DMA-BUF，以修复 Mali 共享缓冲区的渲染问题。DRM Composer 的最低背光档沿用 A1260 的实现。
- USB 框架等待 USB gadget 重新枚举并处理超时。Settings 根据固定设备模式下的 USB 连接状态启用文件传输和照片传输。
- Connectivity 为 Z1 的 MT6572 原生 ARM32 构建和 MT6580 的调试构建选用内联 BPF 程序，保留实际加载校验。共用源码树使用这一份 Connectivity 补丁即可。
- Health 事件循环先读取到期事件，再重设定时器。Z1 的 AIDL Health 服务替代旧 Health 服务和 charger 构建项。
- 音频 HAL 从板载 ALSA 读取 FM 调谐器数据，并使用阻塞式 ALSA 读写。收音机使用系统媒体输出选择器，在耳机继续作为天线时可以切换到内置扬声器。
- SELinux 补丁给 `storaged` 提供只读 eMMC 遥测访问，并允许编解码器列表服务读取媒体配置属性。
- TWRP 补丁包括 Android 17 构建适配、软件渲染和 Recovery 权限配置。
- 独立 Recovery 提供无需主机密钥的 USB root ADB。TWRP 与 ADB 共用 permissive 的 `recovery` 域，Android 系统使用自己的策略和 ADB 配置。
- OTA 构建支持用 XZ 提取内核配置，通过开关选择 TWRP 的 updater。系统安装 OTA 时，uncrypt 以 root 身份在 /cache 生成块映射，由 TWRP 读取并安装。

FM 使用原厂 MT6627 DSP 补丁和系数。从原厂 `system.img` 的 `/etc/firmware/mt6627/` 提取 `mt6627_fm_v1_patch.bin` 和 `mt6627_fm_v1_coeff.bin`，放入 `vendor/jiabo/z1-wireless/firmware/mt6627/`。这两个文件是同款 Z1 共用的芯片固件。

## 后续更新

验证涉及 Android 子仓库的改动后，把对应补丁和 `series` 的更新及时提交并推送到设备树。更新前在记录的基线上检查补丁能按序应用，并保留同一子仓库里已有的补丁顺序。
