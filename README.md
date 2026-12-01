# EnderSkull

原生 C++20 插件，产物为 Windows x64 的 `endstone_enderskull.dll`。目标为 **Endstone 0.11.15 / Bedrock 1.26.60.6（协议 2225）**。SQLite 静态链接，不需要 Python 插件或独立的 SQLite DLL。普通头颅和全身预览不需要资源包；旧遮罩包仍可用于 Persona 头部预览和放置；未加载包的 26.60 客户端也能用原版动画显示已放置的 Persona。

## 语言 / Language

跟随 Endstone 报告的**服务端语言**：`zh`、`zh_CN`、`zh_TW` 等中文 locale 使用简体中文，英语和其他 locale 使用英语。不读取客户端语言，也不需要插件语言配置。`/ensk help`、反馈和插件日志随服务端语言显示。头颅名称在发放时写入物品；不会重命名已发出的物品。

EnderSkull uses the **server locale** reported by Endstone, not the player's client language. Chinese locales use Simplified Chinese; all other locales use English. This applies to `/ensk help`, feedback, plugin logs, and newly issued item names. There is no language setting in EnderSkull.

## 指令

`/enderskull` 和 `/ensk` 等价。默认仅 OP 可用（`enderskull.use`）。

| 指令 | 结果 |
| --- | --- |
| `/ensk` | 生成自己的 Bedrock 头颅 |
| `/ensk bedrock [Xbox 昵称]` | 在线直接取服内皮肤；启用离线查询后也可查公开外观；省略时为自己 |
| `/ensk java <用户名>` | 生成 Java 玩家头颅；该 Java 玩家无需在线 |
| `/ensk texture <哈希或 Mojang URL>` | 从官方 CDN 的材质生成头颅；例如 `/ensk texture 292009a4925b58f02c77dadc3ecef07ea4c7472f64e0fdc32ce5522489362680` |
| `/ensk avatar [在线玩家名]` | 实验：仅向发令者预览该玩家的完整外观；缺省为自己 |
| `/ensk avatar head [在线玩家名]` | 实验：隐藏身体，只保留头部。可复用当前快照；没有快照且省略名字时提示重连采集自己 |
| `/ensk avatar give [在线玩家名]` | 发放可以放置的 Persona 头颅；省略名字时优先用当前预览，没有预览则按提示重连采集自己 |
| `/ensk avatar full` | 用同一快照在原位置还原全身；没有快照时提示重连采集自己 |
| `/ensk avatar original` / `/ensk avatar named` | 用同一外观快照切换原 ID / 独立 ID，不改当前头部或全身模式 |
| `/ensk avatar rejoin` | 60 秒内重进服务器，采集自己的当前全身外观 |
| `/ensk avatar clear` | 取消等待或清除自己的预览 |
| `/ensk help` | 查看帮助 |

旧用法 `/ensk <在线玩家名>` 仍可使用。Bedrock 名字有空格时加双引号；如果名字与子命令同名，使用 `/ensk bedrock <名字>`。传入材质 URL 时建议加双引号。Java 仅接受官方 `textures.minecraft.net/texture/…` 材质，实际请求统一用 HTTPS，不跟随跳转。账号可查但没有可用公开皮肤时，不会用默认皮肤替代。

普通 Bedrock、Java 和 Persona 头颅共用 `EnderSkull` 物品 NBT 键及同一套 SQLite 放置记录。新取得的普通皮肤保存完整 RGBA，使用原版玩家几何及幼马动画，只放大头部，不需要资源包。Java 支持 64×32、64×64 PNG；Bedrock 另支持标准 UV 的 128×128 皮肤。Java 账号保留官方细臂标记，在线 Bedrock 在原始外观广播与当前像素吻合时保留实际臂型；缺少标记时使用宽臂。已有数据库可直接保留；旧头颅只存了头部贴图，原样兼容，重新获取才会保存完整皮肤。

旧式 Java 64×32 贴图若带不透明的占位帽层，会在导入时按旧版规则处理；真实的透明帽层像素以及 64×64 皮肤不受影响。

## 离线 Bedrock 头颅

默认只查本服在线玩家。要启用同一指令的离线查询，先让插件创建数据目录，再在服务端根目录执行：

    New-Item -ItemType File -Path .\plugins\enderskull\bedrock-offline.enabled -Force

重启后使用 `/ensk bedrock "Xbox Name"`。用完整 Xbox 昵称；有 `#编号` 时不要省略。在线同名玩家仍优先使用服内皮肤；只有离线查询才会将昵称发给 [Geyser 的 XUID 查询接口](https://geysermc.org/wiki/api/api.geysermc.org/global-api-web-api-xbox-controller-get-xuid-v-2/)，再用 XUID 从微软 Minecraft Persona 服务取 GLB。无需登录 Xbox、填写 PlayFab ID 或使用新命令。删除启用文件并重启即可停用外部查询；已经保存的头颅不受影响。

对支持的公开模型，只用头部和配件的几何、贴图及染色，剔除身体和披风；可放地面或墙面。使用同一套放置记录和独立的 `model_v1` 外观快照，重启不重新联网，存档不写 XUID 或 GLB。该渲染路径不要求额外资源包，不接入原有 Persona 穿戴。微软发布的外观快照可能不同于玩家当前装备，也不保证包括本机导入的皮肤。遇到没有公开模型、GLB 不兼容（如非矩形网格、旋转节点或半透明混合材质）时会明确报错，不退回平面头像或默认头颅。

## Persona：预览与放置

需要 `enderskull.avatar`（默认仅 OP）。用已选好的 Persona 进服，站在空地，面向约 3 格无遮挡的位置，执行 `/ensk avatar head`。已有快照会直接切换；首次使用时在 60 秒内退出并重连，不用换肤或另开客户端。用 `/ensk avatar full` 和 `/ensk avatar head` 在原来的位置对照，用 `/ensk avatar clear` 清除。预览持续 60 秒，仅发令者可见，本身不写入存档。预览期间执行 `/ensk avatar give` 可把同一外观发成物品；直接执行 `give` 没有快照时会提示重连，指定其他在线玩家时要等待该玩家的有效外观广播。

拿到物品后像原版头颅一样放在地上或墙面。头颅的维度、位置、朝向和快照键仍写入 `heads`；`skins` 用 `persona_v1` 保存 Persona 快照，按外观内容去重，不重写已有 Bedrock/Java 贴图。区块重载、观察者重新进服和服务端重启均使用存档快照重建，不要求来源玩家在线或重新发令。

客户端按假玩家独有的 `MarkVariant` 使用 [Mojang 渲染控制器的 `part_visibility`](https://learn.microsoft.com/en-us/minecraft/creator/reference/content/visualreference/render_controller.v1.8.0?view=minecraft-bedrock-stable) 隐藏非头部骨骼，同时在披风动画中将该假玩家的披风缩为零。没有缩放整个躯干：基岩版玩家模型的头是躯干的子骨骼。地面和墙面头颅继续使用同一遮罩；另给放置实体一个标记，由[客户端骨骼动画](https://learn.microsoft.com/en-us/minecraft/creator/reference/content/visualreference/actor_animation.v1.8.0?view=minecraft-bedrock-stable)对齐实际方块，不把实体原点埋进地面，保持正常光照。头、帽和常见头部配件沿用原版可见性与动画；没有替换几何、剪裁贴图或重写 Persona 部件/染色。用非标准骨骼名的其他 4D 皮肤尚未覆盖，不保证其所有头饰可见。

默认命名参考 [Geyser 的 SkullSkinManager](https://github.com/GeyserMC/Geyser/blob/1db6e739cbd958285ab96d0f35782de767c2612e/core/src/main/java/org/geysermc/geyser/skin/SkullSkinManager.java)：`SkinId` 与 `FullSkinId` 使用同一个专用缓存键，由完整外观决定；Persona 保留 `persona-` 前缀。头部预览、全身预览和放置默认共用相同的皮肤数据与缓存 ID，遮罩只由实体标记决定；`original` 仍可在预览中对照源 ID，放置始终使用独立缓存键。

按 [2225 SerializedSkin](https://github.com/Mojang/bedrock-protocol-docs/blob/v1.26.60/json/SerializedSkin.json) 读取 Endstone 对外广播的 `PlayerList ADD` / `PlayerSkin`。只有发放物品时才持久化外观，不保存源玩家的身份资料。假玩家使用独立 UUID，不包含源玩家的 XUID、PlayFab ID 或 ProfileHash，也不将外观标为可信。客户端的皮肤设置和资源可用性仍生效。

时序：`PlayerList ADD` 预载 → `AddPlayer` 以隐藏状态出生（资源包头部模式同时设置遮罩标记）→ 刷新时显形；额外留出时间供客户端加载外观，这不是加载确认。预览清除、超时和世界头颅退出视野时都先移除实体，再移除对应列表条目。

## 玩家装备槽穿戴

将完整皮肤的普通头颅或 `/ensk avatar give` 发放的 Persona 头颅放入**头盔槽**即可装备，取出或换成普通盔甲即结束；只拿在手上不生效。不需要穿戴指令，也不需要资源包。物品、库存同步和玩家原皮肤保持原版；重连、重生或切维度后按真实头盔槽重新建立显示，不为穿戴另外写存档。

参考 [SkinHelper 的 setArmor 与进服初始化 Hook](https://github.com/Milvona/SkinHelper/blob/6543b4467beb744a3fbd50e9b262276b603a9884/src/skull/GeyserSkullWear.cpp#L153-L239)，按装备变化和已初始化会话驱动。Endstone 0.11.15 的公开 API 未提供 `setArmor` 事件：用 `PacketSendEvent` 监听 2225 `MobArmorEquipment`，仅提取包体中的佩戴者运行时 ID，合并通知；主线程读取 `PlayerInventory::getHelmet()`，以真实装备槽中的 `EnderSkull` NBT 和有效完整皮肤快照为准。进服/重生/切维度主动排队读一次，20 tick 低频补查缺少广播的变更。快照没有变更时不重读 SQLite、不重生实体。

原版幼马动画保留 `0.002` 假玩家的头饰和染色。同维度、24 格内且已收到真人 `AddPlayer` 的旁观者才收假实体；其位置和角度变化经 `MovePlayer Normal` 同步，不发骑乘 Link。本人及同连接分屏始终排除，不依赖 F5 状态，不会被自己的假头遮挡；本人在第三人称也只看到原版头颅。潜行、滑翔、飞行、入水或岩浆等非站立姿势暂不显示假头。未改写真实护甲的渲染包，旁观者最终对齐、叠画和快速跟随仍需双端实测。

## Hook 与时序

| 阶段 | 原生实现 |
| --- | --- |
| 放置前 | 在 `BlockPlaceEvent` 的 Monitor 阶段读取主手 NBT、候选位置与朝向。不提前修改方块或发包。 |
| 放置后 | 由主线程刷新确认目标区块已加载、真实方块与预期一致，再提交记录。破坏也在确认后删除记录；区块卸载只清可见性。 |
| 客户端初始化 | 等待 `PlayerJoinEvent` 后才建立观察者场景；切维度、重生时清掉旧场景，再进入下一轮刷新。 |
| 旧版头部贴图 | 继续由旧版头部几何渲染，不尝试补全原本没存下来的身体贴图。 |
| 完整皮肤与显形 | 先下发保存的完整外观 → 隐藏状态生成实体 → 稳定后显形并播放原版动画；有旧遮罩包的 Persona 放置仍保留遮罩模式。 |

[SkinHelper 的头颅 Hook](https://github.com/Milvona/SkinHelper/blob/main/src/skull/GeyserCustomSkull.cpp) 是世界端顺序的参考；[Geyser 的贴图逻辑](https://github.com/GeyserMC/Geyser/blob/1db6e739cbd958285ab96d0f35782de767c2612e/core/src/main/java/org/geysermc/geyser/skin/SkullSkinManager.java) 是新版 PlayerList 流程的参考。

按 [Mojang 2225 协议定义](https://github.com/Mojang/bedrock-protocol-docs/tree/v1.26.60/json)，`AddPlayer` 增加可选的乘坐方块数据，PlayFab ID 从 `SerializedSkin` 移到 `PlayerList` 条目。实机确认 `AddPlayer` 的头颅模型从方块原点定位，不能叠加移动包的眼高补偿。

`java_skin.cpp` 参考 [Geyser 的 Java 皮肤请求](https://github.com/GeyserMC/Geyser/blob/1db6e739cbd958285ab96d0f35782de767c2612e/core/src/main/java/org/geysermc/geyser/skin/SkinProvider.java) 与 [SkinHelper 的网络查询](https://github.com/Milvona/SkinHelper/blob/main/src/utils/NetworkSkin.cpp)：按用户名查 UUID，读取会话资料中的 `textures` 属性，再下载材质。WinHTTP、PNG 解码与快照生成在后台运行；同一请求合并并短期缓存，发放物品和写库回到主线程，掉线不会补发。

`chunk_cache.h` 对已加载区块按需读库；放置、破坏确认后只使对应区块的缓存失效，卸载时释放。每位观察者仍只渲染 24 格内最近的最多 16 个有效头颅，发送前仍检查真实方块。同一轮刷新中，相同皮肤只读库一次。

`plugin.cpp` 负责 Endstone 事件与命令，`view.h` 维护观察者渲染状态，`packets.cpp` 编码版本相关的包，`store.cpp` 管理 SQLite。全程只用 Endstone 公开接口，不移植旧 BDS 符号、偏移或 Hook。

## 构建与部署

在装有 MSVC x64 工具链和 Windows SDK 的开发者终端中使用 CMake 3.29+、Ninja、`clang-cl` / `lld-link`。构建脚本锁定并校验依赖版本。

```powershell
cmake --preset windows-release
cmake --build --preset windows-release
ctest --preset windows-release
```

停服，将 `build/26.60/endstone_enderskull.dll` 放进 `plugins`，替换旧 DLL。不要把此 DLL 混用到 26.51。

**部署 Persona 头部模式时**，同时用与 DLL 配套的 **0.7.0** `dist/EnderSkullHeadMask.mcpack` 替换服务器根目录 `resource_packs` 下的旧包（文件名保持不变）。保持 `server.properties` 的 `texturepack-required=true` 和 `endstone.toml` 的 `allow-client-packs = false`。不安装包时可直接用 /ensk avatar give 采集并发放，或读取已有的 Persona 头颅。保留原版方块的放置、朝向和命中范围，身体缩放为 0.002，使用原版幼马动画覆盖方块外观。预览指令 /ensk avatar head 仍是资源包模式。动画和头饰只在 Bedrock 26.60 单客户端、当前样本上实机校准。避免和改写同一玩家渲染控制器或披风动画的资源包叠用。

如需自行构建资源包，在 PowerShell 7 运行 `./pack/build-head-mask.ps1`。脚本只从固定版本的 [Mojang Bedrock Samples](https://github.com/Mojang/bedrock-samples/tree/v1.26.60.5) 读取并校验源文件；用于渲染的 ID 和版本与 DLL 使用同一份 `pack/head-mask.json`。回滚时停服换回之前配套的 DLL 和资源包，不要删除数据库或原版方块；旧 DLL 对 Persona 方块只显示原版外观。

## 验收状态

- `0.8.0-equip.1` 候选：Windows x64 Release 编译及 14 项自动测试通过。正式穿戴逻辑默认仅向旁观者同步；尚未完成双端实机验收。
- 已在原版 Windows 1.26.60.05 单客户端验证 Persona 地面及贴墙放置、重启恢复，以及旧存档普通头颅显示。

库存图标和破坏掉落仍按原版处理；掉落不保留皮肤标签。

## Persona：转头实验

本人视角的转头仍是[独立的 C++ 实验](docs/persona-look-lab.md)，默认不构建、不接入正式装备槽。实验复用原版 `Passenger` 做位置跟随，并使用只旋转头骨的原版犰狳动画；不为假头发送移动包。

## 盔甲架佩戴

把保存了完整皮肤的普通或 Persona 头颅右键装备到盔甲架即可，不需要资源包或实验插件。头部沿用该皮肤的原始模型，跟随原版 13 个姿势、整架移动和受击晃动；取下方式与原版相同。物品和姿势由基岩版存档。

只替换 26.60 客户端看到的头部外观，不修改盔甲架的装备或掉落。原版装备、旧版裁剪皮肤、缺失快照，以及非直立或非标准比例的架子保留原版显示。动态细节与回归见[盔甲架诊断与校准](docs/armor-stand-lab.md)。

## 物品展示框

完整皮肤的普通和 Persona 头颅可放入普通或发光展示框。动画头颅宽约 3/8 格，按框的六个安装面及八档原版旋转居中显示；插入、旋转、取出和存档由原版游戏处理，无需资源包。

插件从 26.60 方块实体更新以及 [Mojang 区块快照](https://github.com/Mojang/bedrock-protocol-docs/blob/main/additional_docs/SubChunk%20Request%20System%20v1.18.10.md) 读取真实展示框。仅在对应客户端的假头准备好后隐藏原物品外观，不写世界、方块实体或库存。旧版裁剪皮肤、离线 3D 模型和未识别的数据走原版显示。

展示框里的假玩家始终固定在框中央。每次旋转只发一个绝对方向标记，原版龙头动画在同一次求值中更新头骨角度和枢轴补偿。这样连点时不会用新角度配上仍在插值的旧位置；不限制原版旋转速度。

原版 Windows 1.26.60.05 单客户端、无资源包：已用重新导入的 Notch 皮肤验证六面、普通框与发光框、墙面八档、地板与天花板的 45° 转动、取出和重启恢复。墙面、地板、天花板各发送 32 次连续右键，另在地板以约 9 秒发送 80 次，抽帧未见原先的偏移。普通 Bedrock 与 Persona 展示框仍需分别做实机回归。
