# 开发检查与性能基准

## 检查

1. 参照 [AGENTS.md](../AGENTS.md) 检查依赖方向和改动范围；C++ 用仓库的 `.clang-format` 检查，提交前运行 `git diff --check`。
2. 按 [README](../README.md#从源码构建) 用 `windows-release`、`linux-release` 完成真实 Endstone SDK 编译和 CTest。默认不启动服务器。
3. 只测 C++ 核心时，可在独立构建目录加 `-DENDERSKULL_BUILD_PLUGIN=OFF`，保持两个实验插件开关关闭。这会跳过下载 Endstone，现有协议 golden 夹具仍须通过。

## Release 基准

以 Windows 为例，使用 x64 开发者终端：

```powershell
cmake --preset windows-release -DENDERSKULL_BUILD_BENCHMARKS=ON
cmake --build --preset windows-release --target enderskull_bench
./build/26.60/enderskull_bench.exe
```

Linux / WSL 用 `linux-release`，运行 `./build/26.60-linux/enderskull_bench`。程序交替跑单独处理和共享/批量处理五次，报告中位数，并核对两条路径的结果。不会打开插件的实际存档或连接 BDS。

| 场景 | 原路径 | 优化路径 |
| --- | ---: | ---: |
| 64 位观察者、32 个共同位置、100 轮：模拟世界读取 | 204,800 | 3,200 |
| 64 位观察者、4 个皮肤键、10 轮：SQLite 内存读、哈希检查和皮肤序列化 | 2,560 | 40 |
| 128 条混合增删：真实临时 SQLite 文件提交次数 | 128 | 1 |

本机 Release 中位数：皮肤准备在 Windows 为 **36.15 → 0.98 ms**，在 WSL 为 **39.44 → 0.70 ms**；临时库的 128 条修改在 Windows 为 **1,248.79 → 11.53 ms**，在 WSL 为 **2,639.77 → 13.60 ms**。这些是上表整组负载的耗时，不是每 tick 的耗时。

- 方块测试使用廉价内存容器模拟世界读取，**不能把它的耗时当作 Endstone 读方块耗时**；短小 mock 查表中，共享缓存本身反而有额外耗时。运行时只有可能跨观察者共享才启用，单观察者或轮外直接读取。
- 皮肤测试包含真实 SQLite 读取、哈希检查和序列化，但使用内存 DB，不包含磁盘、网络和发包。事务测试使用临时文件和 SQLite 默认持久性，耗时取决于磁盘及系统缓存。
- 本轮未连接游戏客户端。服务端实际 TPS、多人快速旋转展示框的观感和冷客户端渲染时序需在受控环境验证，不能由这些基准推断。
