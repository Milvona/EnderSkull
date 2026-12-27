# 从源码构建

在仓库根目录选择目标平台的 Release 预设。构建目录中的 `26.60` 是目录名，同一个产物支持协议 2225 和 2259。

## Windows x64

使用 Windows x64 开发者终端，准备 MSVC 工具链、Windows SDK、CMake 3.29+、Ninja 和 LLVM（`clang-cl` / `lld-link`）。

```powershell
cmake --preset windows-release
cmake --build --preset windows-release
ctest --preset windows-release
```

DLL 位于 `build/26.60/endstone_enderskull.dll`。已有构建目录可用 `cmake --build --preset windows-release --target enderskull` 只重建 DLL。

只打包时，用 `windows-package` 替换前两条命令的 preset，跳过测试，产物位于 `build/26.60-windows-package/`。

## Linux x86-64 / WSL

WSL 构建的 `.so` 用于 Linux 版 Endstone。以 Ubuntu 24.04 为基线，使用 CMake 3.28+ 和 [Endstone 要求的 Clang / libc++](https://endstone.dev/stable/tutorials/create-your-first-plugin/#prerequisites)。在 WSL 中建议把源码和构建目录放在 Linux 文件系统（如 `~/src/`）。

```bash
sudo apt install cmake ninja-build clang-18 libc++-18-dev libc++abi-18-dev \
    libcurl4-openssl-dev libpng-dev libssl-dev ca-certificates
cmake --preset linux-release
cmake --build --preset linux-release
ctest --preset linux-release
```

产物位于 `build/26.60-linux/endstone_enderskull.so`。

## 下一步

- [安装插件](../README.md#快速开始)和[检查运行时依赖](setup.md#选择服务器版本)
- [运行核心测试和性能基准](performance.md)
- [查看 Windows 和 Linux 构建流程](../.github/workflows/build.yml)
