# 配置 EnderSkull

按[快速开始](../README.md#快速开始)安装插件后，OP 即可使用 `/sk`。离线查询和头部预览分别配置，互不依赖。

## 选择服务器版本

EnderSkull 按服务器协议号判断兼容性，不检查客户端上报的小版本号。以下是已加载过插件的组合。

| Bedrock 协议 | BDS | Endstone |
| --- | --- | --- |
| 2225 | 1.26.60.6 | 0.11.15 |
| 2225 | 1.26.65.1 | 0.11.16 |
| 2259 | 1.26.71.1 | 0.11.18 |

Ubuntu 24.04 需要 `libcurl4t64`、`libpng16-16t64`、`libssl3t64` 和 `ca-certificates`。其他发行版可用 `ldd plugins/endstone_enderskull.so` 检查依赖。Windows 和 Linux 版本均已静态链接 SQLite。

## 权限

| 权限 | 默认 | 作用 |
| --- | --- | --- |
| `enderskull.use` | OP | 使用 `/sk` 及其子命令 |
| `enderskull.avatar` | OP | 使用 `/sk avatar`，同时需要 `enderskull.use` |

只开放普通头颅时，授予 `enderskull.use`。需要预览或领取 Persona 头颅时，授予两项权限。玩家可输入 `/sk help` 确认自己能用的命令。

插件根据服务端的语言环境选择提示文本。中文环境使用简体中文，其他环境使用英文。

## 离线 Bedrock 查询

默认只查询本服在线玩家。开启后，插件优先匹配在线玩家。找不到时，它会将完整 Xbox 昵称发送给 [Geyser](https://geysermc.org/wiki/api/api.geysermc.org/global-api-web-api-xbox-controller-get-xuid-v-2/) 查询 XUID，再向微软 Minecraft Persona 服务请求公开模型。本地导入的皮肤可能与公开模型不同，也可能没有可用模型。

首次启动插件后，在服务端根目录执行对应命令，然后重启服务器。

**Windows（PowerShell）**

```powershell
New-Item -ItemType File -Path .\plugins\enderskull\bedrock-offline.enabled -Force
```

**Linux**

```bash
touch plugins/enderskull/bedrock-offline.enabled
```

删除 `plugins/enderskull/bedrock-offline.enabled` 并重启即可关闭。

## Head Mask 资源包

只有 `/sk avatar head` 需要这个资源包。普通头颅、全身预览和 Persona 头颅发放均可直接使用。

1. 从[同一版本的发布页](https://github.com/Milvona/EnderSkull/releases)下载 `EnderSkullHeadMask.mcpack`，或在项目根目录用 PowerShell 7 运行 `./pack/build-head-mask.ps1`。
2. 停服，将下载的 `EnderSkullHeadMask.mcpack`（自行构建时位于 `dist/`） 作为 ZIP 解压到 `resource_packs/EnderSkullHeadMask/`。确认该目录下直接包含 `manifest.json`。
3. 打开 `worlds/<世界名>/world_resource_packs.json`。如果已有其他资源包，将下面的对象加入现有数组。新文件可直接使用以下内容。

   ```json
   [
     {
       "pack_id": "f3d11793-6342-49ce-b897-0e7d178622a7",
       "version": [0, 7, 0]
     }
   ]
   ```

4. 在 `server.properties` 中设置 `texturepack-required=true`，在 `endstone.toml` 中设置 `allow-client-packs = false`。
5. 启动服务器，重新连接并加载资源包。先用 `/sk avatar` 获取预览，再输入 `/sk avatar head` 检查效果。

升级资源包时替换旧文件，并按 [head-mask.json](../pack/head-mask.json) 更新同一条记录的版本号。

## 升级与迁移

停服后备份世界和 `plugins/enderskull/skulls.sqlite3`，再替换插件文件。两个协议和两个平台共用存档格式。旧版裁剪皮肤仍可放置，重新领取后才会保存完整皮肤。

如果菜单、脚本或命令方块还在使用 `/ensk`，请替换为 `/sk`，参数不变。`/enderskull` 仍然可用。

[玩家指南](usage.md) · [从源码构建](build.md)
