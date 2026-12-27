# 头颅的保存与显示

头颅物品通过 `EnderSkull` 标签引用外观快照。放置时，插件记录快照与世界坐标的对应关系。显示时，插件按每位观察者可见的方块和实体发送外观。

[存档](#快照与存档) · [放置](#放置与-persona-预览) · [佩戴与展示](#佩戴与展示) · [验证范围](#验证范围)

## 快照与存档

- 普通 Bedrock、Java 和 Persona 头颅共用 SQLite 放置记录。放置记录保存维度、位置、朝向和快照键。区块重新加载、玩家重连或服务器重启时，从已有快照恢复外观。
- 新发放的普通头颅保存完整 RGBA 贴图，使用原版玩家几何及幼马动画。Java 接受 64×32 和 64×64 PNG，Bedrock 还接受使用标准 UV 的 128×128 皮肤。旧式 Java 64×32 贴图按旧版规则处理不透明的占位帽层。Java 采用官方细臂标记。在线 Bedrock 在广播和当前像素吻合时保留实际臂型，缺少标记时使用宽臂。旧版裁剪快照仍走原有的头部几何，重新获取才会保存完整皮肤。
- 离线 Bedrock 模型保存为 `model_v1` 快照，保留头部及配件的几何、贴图和染色。下载的 GLB 和 XUID 无需写入存档。旋转节点、非矩形网格和部分混合材质会导致模型不可用。本机导入的皮肤未必会出现在公开模型中。
- Persona 在发放物品时保存为 `persona_v1` 快照，按外观内容去重。插件从协议 2225 和 2259 的 `PlayerList ADD` 和 `PlayerSkin` 采集外观。假玩家使用独立 UUID，包中省略来源玩家的 XUID、PlayFab ID 和 ProfileHash，外观继续受客户端皮肤设置约束。[Mojang SerializedSkin 定义](https://github.com/Mojang/bedrock-protocol-docs/blob/v1.26.60/json/SerializedSkin.json)

### 远程查询

Java 皮肤先按用户名查 UUID，再读取会话资料的 `textures` 属性并从官方 CDN 下载材质。网络请求使用 HTTPS，不跟随重定向。下载、PNG 解码及快照生成在后台执行（Windows：WinHTTP / WIC；Linux：libcurl / libpng）。同一请求合并并短期缓存，发放和写库回到主线程，掉线后不补发。参考 [Geyser SkinProvider](https://github.com/GeyserMC/Geyser/blob/1db6e739cbd958285ab96d0f35782de767c2612e/core/src/main/java/org/geysermc/geyser/skin/SkinProvider.java) 和 [SkinHelper NetworkSkin](https://github.com/Milvona/SkinHelper/blob/main/src/utils/NetworkSkin.cpp)。

远程 Java、材质和离线 Bedrock 查询的完成结果是只读快照。主线程按查询键匹配仍在线且仍等待的玩家；没有收件人时不写库，同一份结果仅在首个匹配时保存一次。物品、背包判定和消息仍逐人处理，离线 Bedrock 的显示名沿用各自请求的拼写。保存异常只记录一次，本批其他等待者收到失败消息，不会拿到未保存的键。

## 放置与 Persona 预览

插件在 `BlockPlaceEvent` 的 Monitor 阶段读取主手 NBT、候选位置及朝向。随后在主线程刷新时检查真实方块，再写入或删除放置记录。区块卸载会释放缓存和可见性状态。每位观察者最多渲染 24 格内最近的 16 个已放置头颅。世界端时序参考 [SkinHelper 的头颅实现](https://github.com/Milvona/SkinHelper/blob/main/src/skull/GeyserCustomSkull.cpp)。

同一刷新周期确认的放置与移除合用一个 SQLite 事务，提交后按维度和区块各失效一次。事务失败不发布新缓存；已排队的修改留到下一轮重新确认。未加载的区块不能作为拆除证据。多人刷新时，同一轮按维度和坐标复用值快照，离开作用域后不再使用该轮结果。

生成外观时先用 `PlayerList ADD` 预载，再用 `AddPlayer` 隐藏生成，延迟后显形。清理时先移除实体，再移除列表条目。放置实体从方块原点定位，无需叠加移动包的眼高补偿。[Mojang 协议定义](https://github.com/Mojang/bedrock-protocol-docs/tree/v1.26.60/json)

Persona 预览与放置默认以同一套独立皮肤 ID 缓存外观。头部预览用 `MarkVariant` 触发资源包的 `part_visibility` 来隐藏身体，披风由动画隐藏，非标准骨骼名的头饰可能显示不完整。带遮罩包的 Persona 放置沿用此路径，其他客户端用原版动画显示。用于匹配资源包的 ID、版本与标记由 [pack/head-mask.json](../pack/head-mask.json) 提供。参考 [Mojang 渲染控制器](https://learn.microsoft.com/en-us/minecraft/creator/reference/content/visualreference/render_controller.v1.8.0?view=minecraft-bedrock-stable) 和 [Geyser SkullSkinManager](https://github.com/GeyserMC/Geyser/blob/1db6e739cbd958285ab96d0f35782de767c2612e/core/src/main/java/org/geysermc/geyser/skin/SkullSkinManager.java)。

## 佩戴与展示

玩家佩戴时，`MobArmorEquipment` 广播触发重新读取真实头盔槽。进服、重生、切维度及每 20 tick 的补查也会同步变化。外观未变时复用已加载的快照。假头只发给已收到佩戴者 `AddPlayer` 的近距离同维度旁观者，本人和同连接分屏看见原版物品。站立姿态使用 `MovePlayer Normal` 跟随，潜行、滑翔、游泳等姿态暂时隐藏。参考 [SkinHelper 穿戴实现](https://github.com/Milvona/SkinHelper/blob/6543b4467beb744a3fbd50e9b262276b603a9884/src/skull/GeyserSkullWear.cpp#L153-L239)。

### 盔甲架

盔甲架头部跟随原版 13 个姿势、移动及受击晃动。旧版裁剪皮肤、缺失快照、非直立或非标准比例盔甲架使用原版显示。[盔甲架诊断与校准](armor-stand-lab.md)

### 物品展示框

插件从方块实体更新和区块快照读取每名观察者收到的物品与旋转状态；Endstone 的公开 API 用于验证原位方块类型和安装面，不能读取框内物品本身。头颅覆盖普通和发光框的六个安装面及八档旋转。假实体固定在框中央，原版龙头动画用一个绝对方向标记同时更新角度和枢轴补偿。只有假头准备好且框型、安装面有效时才隐藏原物品外观；展示框存档仍由原版处理。[Mojang 区块快照格式](https://github.com/Mojang/bedrock-protocol-docs/blob/main/additional_docs/SubChunk%20Request%20System%20v1.18.10.md)

穿戴、盔甲架和展示框在同一调度轮共享经验证的动画皮肤数据，不合并各观察者的协议包。恢复原版物品和移除假实体是独立的清理步骤。性能对照见[基准说明](performance.md)。

## 调度与回退

- 穿戴、盔甲架和展示框按需共用本 tick 的在线玩家列表。穿戴目标最多八个，借用本轮固定不再修改的候选列表，保留按运行时 ID 排序和同连接排除。
- 盔甲架按连接保存状态。进服预热 20 tick；预载后第 4、20、30、34 tick 分别添加实体、显形、挂接和替换头部显示。稳定后不轮询姿势，朝向和姿势变更仍在原版包前同步，受击计时中断时第 3 tick 复位。早到装备和未进服连接有独立到期时间。
- 展示框按观察者保留最多 128 个位置，精确选出 32 格内最近的 16 个，等距按坐标裁决。静止时复用排序；距离上次全量排序不超过 1 格时筛选可能进榜的位置，仍按当前位置精排。框增删、区块卸载、重试到期等会重建索引。已显示的框每 5 tick 核验，遮盖与区块重发后的重新遮盖仍须先确认原生方块。显式卸载不等待；若包先于区块加载到达，在 40 tick 宽限期内可间隔 4 tick 重试。
- 每轮最多缓存四个不超过 256 KiB 的皮肤包体和一个更大的 Persona 包体。仅在同一份只读皮肤、身份字段长度相同且无发送方仍持有包时复用，重写 UUID 和实体 ID。各观察者仍单独接收完整包。预览、放置、穿戴在整组包发送成功后才发布；盔甲架和展示框的分阶段发送失败时独立清理，缺失皮肤或失败后间隔 200 tick 再试。

## 验证范围

### 协议 2225 和 2259

[56ce133](https://github.com/Milvona/EnderSkull/commit/56ce133d1ccfabd732aa774fd467cb6bc22681c4) 的 [Windows 和 Linux 构建](https://github.com/Milvona/EnderSkull/actions/runs/52029082341) 各通过 35 项 CTest。以下测试使用同一份 Linux 插件，每台 BDS 连接两个 EndPilot 客户端。

| 环境 | 观察结果 |
| --- | --- |
| BDS 1.26.65.1 与 Endstone 0.11.16、BDS 1.26.71.1 与 Endstone 0.11.18 | 客户端收到 Head Mask。头部和全身预览只向请求者生成实体。两端观察到头颅放置、穿脱和盔甲架装备更新。普通及发光展示框的旋转值均从 0° 变为 45°。 |
| BDS 1.26.71.1 与 Endstone 0.11.18 | 重启后原坐标仍为 `minecraft:player_head`。切换隐藏盔甲时，客户端的隐藏标志随之变化，旁观者未收到对应的展示实体增删包。 |

这些记录只覆盖协议和服务端行为。隐藏盔甲时的自定义外观、Persona 和特殊模型仍需用原版客户端检查。隔离网络中的 Mojang 请求未成功，未验证在线材质下载。

### 早期原版客户端与构建记录

- 调度重构前，Windows x64 和 Ubuntu 24.04（WSL）Release 曾各通过 26 项自动测试，实际下载同一 Java 皮肤得到相同快照键。Linux 隔离服以 Endstone 0.11.15 / BDS 1.26.60.6 加载插件并执行 `sk help`；这不包含客户端画面验收。
- 原版 Windows 1.26.60.05 单客户端验证了 Persona 地面、墙面放置和重启恢复，以及旧存档普通头颅显示。
- 同一客户端在无资源包下，用重新导入的 Notch 皮肤验证了普通与发光展示框、六个安装面、旋转、取出和重启恢复。墙面、地板、天花板各做过 32 次连续右键，地板另做过约 9 秒 80 次右键，抽帧未见原先的偏移。
- 玩家穿戴的双端显示，以及普通 Bedrock 和 Persona 的展示框表现，仍需对应的实机回归。
