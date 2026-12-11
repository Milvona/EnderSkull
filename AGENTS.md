# EnderSkull 开发与审查约定

## 范围

- 原生 C++20，Windows x64 DLL / Linux x86-64 SO。Endstone、Bedrock 协议、构建依赖与插件版本以 `CMakeLists.txt`、`src/protocol/Packets.h` 和插件声明为准；不在重构时顺手升级。
- 保留 `/sk`、`/enderskull`、`EnderSkull` 物品标签、现有外观键和 `skulls.sqlite3` 兼容性。旧裁剪皮肤的原版回退不是死代码。
- 不制作旧源码副本，不覆盖用户改动。未经明确要求，不启动或进入服务器、不部署、不提交、不推送。

## 模块与代码

| 路径 | 职责 |
| --- | --- |
| `src/appearance`、`src/lookup` | 皮肤与外观、Java 和 Bedrock 查询 |
| `src/world`、`src/storage` | 坐标、放置批次、区块与方块快照、SQLite |
| `src/display`、`src/protocol` | SDK 无关的显示状态、姿态、2225 编解码 |
| `src/commands`、`src/platform` | 双语文本、Windows/Linux I/O 和加密原语 |
| `src/server` | 唯一正式 Endstone 接入层：生命周期、命令与各显示场景 |
| `tests`、`tools`、`pack` | 无 SDK 回归与 Release 微基准、隔离诊断插件、资源包 |

- 新文件和类型用 `PascalCase`，新函数、参数和局部用 `camelCase`，新私有成员用 `mMember`，常量用 `kName`。上游 API、持久化及协议名称不变。遵循 `.clang-format` 和 LF，先包含对应头，跨模块直接引用 `模块/头文件.h`，不加兼容转发头。
- 按职责分离值类型、状态机和 SDK 转换；不为单纯转发加抽象。用 RAII 表达连接、事务和刷新作用域；借用不越过所依赖的所有者、失效或卸载。
- SQLite、原生世界读取、展示状态和发包限主线程。后台查询只产出拥有所有权的结果。Endstone 0.11.15 的同步 `PacketSendEvent` 可操作同线程状态；升级时重新验证。不要在跨观察者或跨轮次缓存中存 SDK 世界对象或 NBT 视图。

## 必查项

- **校验与失效**：未加载不等于被拆除；同坐标不同维度隔离。现有放置、破坏与区块监听不得复用旧方块快照。展示框的物品键来自对应观察者的 2225 包，不能代替公开 API 对框类型和安装面的实际检查；包不能填充方块快照。Endstone 的公开接口不读取展示框的 BlockActor 物品，不引入私有符号绕过。
- **顺序与回退**：保留协议、材质校验、观察者隔离和原版物品/世界状态。核查重复通知、重入、换维度、断开和停服。恢复原版外观失败不应阻断假实体清理；不让本插件异常越过原生回调，错误在外层记录一次。
- **存档与性能**：先确认实时方块，再原子提交这一批修改；存档成功后按区块失效，失败能重试，未成功不发布新缓存状态。减少查询、拷贝或锁时要有同场景对照；区分模拟世界调用次数、真实 SQLite 测量和实机 TPS。
- **验证**：保留 wire golden 夹具。缓存回归覆盖多观察者、维度、轮次、同轮变更和未加载；批次回归覆盖混合增删、回滚和重试。用 Windows/Linux Release 构建和 CTest，维护 `enderskull_bench`；未做客户端验收不能声称画面通过。
- 编译、日志、DB、发布包仅入忽略目录，不提交产物；交付前检查 `git diff --check` 和暂存范围。仅在授权后按 Conventional Commits 提交，推送前核对远端。
