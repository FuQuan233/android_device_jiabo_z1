# 佳伯 Z1 源码补丁

从 Android 源码根目录应用 minigbm 补丁，再构建 Z1。

```sh
git -C external/minigbm apply ../../device/jiabo/z1/patches/minigbm-mt6572-uncached-buffers.patch
```

补丁只在 MT6572 的 SimpleDRM 路径生效。minigbm 从 `system-uncached` 分配共享缓冲区，并通过 DMA-BUF 文件描述符做 CPU 映射。实机验证了应用图标、GPU 位图读回、截图和最近任务切换。
