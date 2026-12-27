# EnderSkull

EnderSkull 是一个 Endstone 插件，可把 Bedrock 皮肤、Java 皮肤和 Persona 外观做成可放置的玩家头颅。完整皮肤的普通头颅和 Persona 头颅还可以戴在头盔槽、装备到盔甲架或放进物品展示框。

**运行环境** · Windows x64 或 Linux x86-64 · Bedrock 协议 2225 或 2259，不限制客户端上报的小版本号。按 BDS 版本安装配套的 Endstone（例如 1.26.60.6 对应 0.11.15，1.26.71.1 对应 0.11.18）。两个协议共用插件和存档格式。

## 安装

1. 按下文构建 Windows 的 `endstone_enderskull.dll` 或 Linux 的 `endstone_enderskull.so`。WSL 构建的 `.so` 只用于 Linux 版 Endstone。
2. 停服，将对应平台的插件放入服务端的 `plugins` 目录，然后启动服务器。插件把头颅数据保存在 `plugins/enderskull/skulls.sqlite3`，升级时保留该文件。两端使用同一存档格式。
3. OP 进服后输入 `/sk` 获取自己的头颅，或输入 `/sk help` 查看用法。

普通头颅、Persona 发放和全身预览可以直接使用。Persona **头部预览**需要额外安装 [Head Mask 资源包](#head-mask-资源包)。

## 玩家指令

| 指令 | 用途 |
| --- | --- |
| `/sk` | 获取自己的 Bedrock 头颅 |
| `/sk bedrock [Xbox 昵称]` | 获取指定玩家的 Bedrock 头颅。省略昵称时取自己的皮肤，离线查询需由服主开启 |
| `/sk java <用户名>` | 获取 Java 玩家头颅，对方无需在线 |
| `/sk texture <哈希或 Mojang URL>` | 从 `textures.minecraft.net` 的材质获取头颅，URL 可直接粘贴，也可加双引号 |
| `/sk help` | 查看自己有权限使用的指令，也可从服务端控制台执行 |

从旧版升级时，把菜单、脚本或命令方块中的 `/ensk` 改为 `/sk`，参数照旧。长命令 `/enderskull` 仍可使用。`/sk <在线玩家名>` 是在线查询的简写，有空格的昵称请加双引号，例如 `/sk bedrock "Xbox Name"`。昵称与子命令重名时用完整的 `/sk bedrock <昵称>`。

### Persona 指令

| 指令 | 用途 |
| --- | --- |
| `/sk avatar [在线玩家名]` | 预览指定玩家的全身外观，省略时查看自己 |
| `/sk avatar head [在线玩家名]` | 查看头部，需要 Head Mask 资源包 |
| `/sk avatar full [在线玩家名]` | 切回全身预览 |
| `/sk avatar give [在线玩家名]` | 把 Persona 外观发放为可放置的头颅 |
| `/sk avatar rejoin` | 在 60 秒内重连，采集自己的当前外观 |
| `/sk avatar clear` | 清除预览并取消等待中的采集 |
| `/sk avatar original` / `/sk avatar named` | 在预览中切换原始和独立的皮肤 ID |

预览仅自己可见，持续 60 秒。省略名字时，`head`、`full` 和 `give` 优先使用当前预览的外观，否则按提示重连。指定其他玩家时，若仍在等待外观，可让对方切换皮肤，或让另一位玩家进服触发广播。

### 放置、佩戴和展示

- 像原版头颅一样把自定义头颅放在地上或墙上。外观随世界恢复，破坏后掉落的原版物品会丢失自定义外观。
- 完整皮肤的普通头颅和 Persona 头颅可放入头盔槽或装备到盔甲架。玩家佩戴时，自定义外观由旁观者看到。
- 普通和发光展示框支持完整皮肤的头颅，沿用原版插入、旋转和取出操作。旧版裁剪皮肤和离线 Bedrock 3D 模型在展示框中使用原版外观。

## 服主管理

| 权限 | 默认 | 作用 |
| --- | --- | --- |
| `enderskull.use` | OP | 使用 `/sk` 及其子命令 |
| `enderskull.avatar` | OP | 使用 `/sk avatar`，同时需要 `enderskull.use` |

给普通玩家开放基础指令时，授予 `enderskull.use`。需要开放 Persona 时，再授予 `enderskull.avatar`。插件按服务端 locale 选择语言，中文 locale 使用简体中文，其余使用英文。

### 离线 Bedrock 查询

默认只查本服在线玩家。插件首次启动后，在服务端根目录创建启用文件并重启。Windows：

```powershell
New-Item -ItemType File -Path .\plugins\enderskull\bedrock-offline.enabled -Force
```

Linux：`touch plugins/enderskull/bedrock-offline.enabled`。

在线同名玩家优先。查询离线玩家时使用完整 Xbox 昵称，包括 `#编号`。插件将昵称发给 Geyser 接口查 XUID，再从微软 Minecraft Persona 服务获取公开模型。公开模型可能与玩家当前外观不同，查不到可用模型时命令会提示失败。删除启用文件并重启即可关闭查询。[Geyser XUID 查询接口](https://geysermc.org/wiki/api/api.geysermc.org/global-api-web-api-xbox-controller-get-xuid-v-2/)

### Head Mask 资源包

在 PowerShell 7 中运行以下命令生成与插件配套的资源包。

```powershell
./pack/build-head-mask.ps1
```

将 `dist/EnderSkullHeadMask.mcpack` 部署到服务端的 `resource_packs` 并为当前世界启用。升级时同步替换旧包。将 `server.properties` 的 `texturepack-required` 设为 `true`，将 `endstone.toml` 的 `allow-client-packs` 设为 `false`。客户端重连并加载资源包后即可用 `/sk avatar head`。

## 从源码构建

### Windows x64

使用 Windows x64 开发者终端，准备 MSVC 工具链、Windows SDK、CMake 3.29+、Ninja 和 LLVM（`clang-cl` / `lld-link`）。

```powershell
cmake --preset windows-release
cmake --build --preset windows-release
ctest --preset windows-release
```

DLL 位于 `build/26.60/endstone_enderskull.dll`。正式插件的 Endstone 接入层共享预编译头，缩短增量编译。已有构建目录可用 `cmake --build --preset windows-release --target enderskull` 只重建 DLL；需要单独的发包目录时，用 `windows-package` 替换前两条命令的 preset，跳过测试，产物位于 `build/26.60-windows-package/`。

### Linux x86-64 / WSL

以 Ubuntu 24.04 为基线，使用 CMake 3.28+ 和 [Endstone 要求的 Clang / libc++](https://endstone.dev/stable/tutorials/create-your-first-plugin/#prerequisites)。在 WSL 中建议把源码和构建目录放在 Linux 文件系统（如 `~/src/`），而非 `/mnt/d/`。

```bash
sudo apt install cmake ninja-build clang-18 libc++-18-dev libc++abi-18-dev \
    libcurl4-openssl-dev libpng-dev libssl-dev ca-certificates
cmake --preset linux-release
cmake --build --preset linux-release
ctest --preset linux-release
```

产物位于 `build/26.60-linux/endstone_enderskull.so`。Ubuntu 24.04 运行时需要 `libcurl4t64`、`libpng16-16t64`、`libssl3t64` 和 `ca-certificates`。在其他发行版部署前用 `ldd` 检查依赖；不要把 Ubuntu 24.04 的产物当作旧 glibc 通用包。

SQLite 在两端均静态链接，不需要单独安装 SQLite 库或使用 Python 版插件。
仓库的 [双平台构建工作流](.github/workflows/build.yml) 会为 Windows 和 Linux 分别运行测试、上传对应产物。

## 开发文档

- [开发与审查约定](AGENTS.md)
- [格式、无 SDK 回归及性能基准](docs/performance.md)
- [外观快照、显示机制与验证记录](docs/implementation.md)
- [盔甲架诊断与校准](docs/armor-stand-lab.md)
- [Persona 本人视角转头实验](docs/persona-look-lab.md)

[MIT 许可证](LICENSE)
