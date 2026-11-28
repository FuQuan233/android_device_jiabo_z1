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

构建 Z1 的 Android 系统前，从源码根目录应用以下 USB 补丁。

```sh
git -C frameworks/base apply ../../device/jiabo/z1/patches/frameworks-base-legacy-usb-enumeration.patch
git -C packages/apps/Settings apply ../../../device/jiabo/z1/patches/settings-legacy-usb-peripheral-role.patch
```

Z1 的 USB 控制器使用固定的设备模式。Settings 根据 USB gadget 的连接事件识别数据角色，以启用文件传输和照片传输选项。Android USB 服务会在模式切换期间等待电脑重新枚举，超时后恢复默认模式。
