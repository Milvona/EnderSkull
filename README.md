<div align="center">

# EnderSkull

在 [Endstone](https://github.com/EndstoneMC/endstone) 服务器上制作、佩戴和展示玩家头颅。

[![Build](https://github.com/Milvona/EnderSkull/actions/workflows/build.yml/badge.svg)](https://github.com/Milvona/EnderSkull/actions/workflows/build.yml)
[![License](https://img.shields.io/github/license/Milvona/EnderSkull)](LICENSE)

[玩家指南](docs/usage.md) · [服务器配置](docs/setup.md) · [从源码构建](docs/build.md)

</div>

## 快速开始

1. 在 [GitHub Actions](https://github.com/Milvona/EnderSkull/actions/workflows/build.yml) 中打开一次成功的 `main` 构建，从 **Artifacts** 下载对应平台的压缩包并解压。
2. 停止服务器，将下表中的插件文件放入服务端的 `plugins/` 目录，然后启动服务器。
3. 以 OP 身份进入游戏，使用经典皮肤，输入 `/sk`。选中收到的头颅，把它放在地面或墙上即可查看外观。

| 平台 | 下载项 | 插件文件 |
| --- | --- | --- |
| Windows x64 | `enderskull-windows-x64` | `endstone_enderskull.dll` |
| Linux x86-64 | `enderskull-linux-x86_64` | `endstone_enderskull.so` |

同一平台的插件支持 Bedrock 协议 **2225 和 2259**。请按 BDS 版本选择 [配套的 Endstone](docs/setup.md)。升级时保留 `plugins/enderskull/skulls.sqlite3`。

## 获取头颅

| 想获取的外观 | 在游戏中输入 |
| --- | --- |
| 自己的经典皮肤 | `/sk` |
| 在线玩家的经典皮肤 | `/sk bedrock "Xbox Name"` |
| Java 版玩家的皮肤 | `/sk java Notch` |
| 角色创建器（Persona）外观 | 先用 `/sk avatar` 预览，确认后输入 `/sk avatar give` |

头颅可以放在方块上、戴在头上、装备到盔甲架，或放进普通和发光物品展示框。只有**单独预览头部**需要安装 [Head Mask 资源包](docs/setup.md#head-mask-资源包)。

输入 `/sk help` 查看可用命令。遇到默认史蒂夫头或外观类型提示时，请查看[常见问题](docs/usage.md#常见问题)。

## 开发

- [构建与测试](docs/build.md) · [性能基准](docs/performance.md) · [贡献约定](AGENTS.md)
- [外观与存档](docs/implementation.md) · [盔甲架校准](docs/armor-stand-lab.md) · [Persona 转头实验](docs/persona-look-lab.md)

[MIT 许可证](LICENSE)
