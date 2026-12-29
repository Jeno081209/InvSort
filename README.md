# InvSort v12.2.0（26.66 / 26.70）

Minecraft Bedrock 1.26.66 / 1.26.70 / arm64-v8a 的 LeviLauncher preload-native 整理模组。
免标定：直接读写玩家背包与当前打开的容器，不需要拖动标定。

> 上机状态：`11.6.4-ring` 为 26.66 上最后完整验收版（背包/箱子/熔炉界面整理、药水分组、
> 服务器免拖动合并）。`12.2.0` 新增 26.70 适配（RTTI 剥离构建：按构建选择布局表、
> 控制器改用 vtable+字段自证），**26.70 尚未真机运行**；26.66 路径行为与 12.0.0 一致。

## 功能

- 主背包整理：固定 9–35 格。
- 箱子整理：27/54 格；自动识别当前打开的箱子，先合并同类，再排序。
- **任意容器界面**（箱子/熔炉/高炉/烟熏炉/铁砧/工作台等）：背包键可整理玩家背包 9–35；
  用当前界面的容器控制器发事务，不要求单独打开物品栏。
- 非容器界面（战斗/走路）：按键不响应、不消费，音量键保持系统职责；菜单按钮提示先开界面。
- 三种排序模式（菜单开关）：
  - 默认：游戏 Item 大类（方块 → 工具 → 武器 → 盔甲 → 食物 → 其它）；
  - 按自定义规则：`config/rules.json`，不存在时用 `config/rules.default.json`；
  - 按 ID：纯 ID 字典序；优先级 ID > 自定义规则 > 默认。
- 类别内顺序：同种物品栈数降序 → 同种总数降序 → 材质 → 盔甲部位 → 名称 → **变体** → 单格数量。
  变体取自 `ItemStackBase::getName()`（26.66 rva `0x107765C8`，内部 `+0x2F0(item,stack)`），
  药水/附魔书等同名不同 NBT 的物品会按类型聚堆。
- 背包合并可选（`merge`，默认实验/关）；箱子合并始终执行。
- 满箱：箱子走两栈交换，不需要空格；非满箱走置换环跟进。
- 整理步进可调：菜单「整理步进」1–4 步/tick，背包与箱子共用。每步带计划前置状态，
  末尾统一校验布局；失败自动走一轮保守修复（逐交换读回），不会丢物品。
- 详细 before/after dump 默认关；需要排查时开菜单「调试日志」（cfg `debug`）。

## 快捷键（原生按键回调，不走启动器 Keybind）

- 背包键默认音量+（cfg `keyInvCode`，当前记录 24）；箱子键默认音量-（25）；
- 两个功能各有独立开关：`背包整理快捷键控制` / `箱子整理快捷键控制`；
- 菜单「录制…快捷键」：点一下 → 关菜单 → 按要绑的键 → Toast「已记录 N」，自动写 cfg；
- 按下沿触发，长按不重复；无对应界面时不消费按键；
- 两个键绑成同一个时，按当前界面自动选目标（箱子优先）。

## 服务器合并（免拖动）

服务器会拒绝 legacy 的“改数量”合并。当前路径：

1. Mod Menu：`服务器合并` 开（`driverwrite`）；
2. 打开任意容器界面（物品栏或箱子/熔炉等）；
3. 按背包键；
4. 日志：`[inv] controller=...` 或 `[inv] ring controller=...` →
   `[sort] server merge=1 (screen controller (no drag))` → `[sort] driver ...` → `layout verify OK`。

实现：
- 背包界面下的控制器 `CraftingContainerManagerController`（vtable `0x13D35910`）由构造钩子
  `0x10141E00` 记录；箱子界面用 `ChestContainerManagerController`；其他容器用
  **基类构造钩子** `0x1012A1A0` 记录的控制器环形表，按 `+0x18 == player+0x578` 反查。
- 注册表（`controller+0x28`）解析 `inventory_items`，合成两个 `0x200` 视图
  （libc++ 短串 + `+0x18` 槽键 = 背包格 - 9），直调移动驱动 `0x1012D448`。
- 拿不到可用控制器时不退回 legacy，直接拒绝（避免第三方服务器回滚）。

## 26.70 适配（12.2.0）

26.70 是 RTTI 类名被剥离的构建（`ContainerManagerController` 等类名 0 命中），且 Player
字段整体 +0x18。适配方式：

- **签名整表切换**：`src/engine/Sig.cpp` 增加 26.70 替代表 `kAlt2670`
  （`UpdateTransactions`、`CopyItemStackBase` 两条；与自动补货 3.13.0 同源，在 26.70 唯一、
  在 26.62/26.66 上 0 命中）。`resolveAll()` 先用两条 alt 做指纹，全中才整表用 26.70，
  不做逐条 fallback。
- **构建布局表** `src/engine/GameLayout.hpp`：`kLayoutLegacy`（26.62/26.66）与 `kLayout2670`
  （26.70）按 `sig::isBuild2670()` 选择；Player 偏移 0x578→0x590、0x590→0x5A8、
  0x9E0→0x9F8、0xA20→0xA38。
- **去 RTTI 的功能判据**：
  - 背包/箱子控制器：`ChestContainerManagerController` vtable `0x139CFC60`，
    Crafting 控制器 `0x13E2D9D8`，Hud 控制器 `0x13E2DB10`；容器管理器模型
    `0x139CDCE8`，LevelContainerModel `0x13E2C778`，Crafting 模型 `0x13E2DF90`。
  - 箱子控制器扫堆：`findObjectByVtableAndField(vtable, +0xA0 == 当前模型)`，
    不再用 `rttiNameOf` 过滤。
  - LocalPlayer 识别：actor 的 `vptr == base + 0x13BA10B8`（NormalTick 槽 25）。
  - 物品大类：RTTI 为空时用 `ItemStack+0x18` 的 `Block*` 判方块，盔甲/工具/武器/食物
    走名字兜底。
  - 最大堆叠：Item vtable 槽 26.66 是 101、26.70 是 100（26.70 Item 虚表少一槽，
    两者都是 `ldrb w0,[x0,#0x88]; ret`）。
- 26.70 关键函数：move driver `0xFA487B0`、registry lookup `0x8076544`、
  基类构造 `0xFA458B0`、Crafting 构造 `0xFA5DF88`、`ItemStackBase::getName` `0xFFEA0B8`、
  NormalTick `0xA4D327C`（均由 26.70 构造函数写入的 vtable / 函数头字节自证）。

## i18n

- 跟随启动器/系统语言：`java.util.Locale`，`zh*` → 中文，其它 → 英文；
- Mod Menu、Toast 中英双语；日志保留中文技术行。

## 规则文件

- 默认规则：`config/rules.default.json`，27 个类别，2080+ 物品键名，全部精确键名。
- 全量键名清单：`tools/item_ids_1.26.66.txt`（2081 行）。
- 用户覆盖：`config/rules.json`（优先级更高）。改完保存后重进世界生效。

## 构建 / 测试

```sh
bash build.sh --package     # 对 26.66 / 26.62 / 26.70 三库验签 → 编译 → 自检 → levipack
bash tests/run.sh           # 离线规划器测试（无需游戏）
```

产物：`dist/libinvsort.so`、`dist/InvSort_<version>.levipack`。
发布见 GitHub Releases 与 LeviMC 资源页（见「发布到 LeviMC 资源」）。

## 已知边界
- 26.70 只做了静态证据 + 离线校验 + 产物反汇编核对，未做真机运行；首次安装请先在一个
  存档试「开背包按整理键」，看 `invsort.log` 出现 `[enable] ready` 与
  `[sort] server merge=1 (screen controller (no drag))`。
- 26.70 上 `rttiNameOf` 返回空串，日志里的 `cls=` 字段为空，属预期。
- 26.70 物品大类分类：方块用 `Block*`，其余靠名字兜底；与 26.66 RTTI 分类可能有极少数
  物品归类差异（默认模式排序用）。

- 服务器合并依赖当前界面控制器的注册表；极端情况下（界面控制器尚未创建/已销毁）会拒绝整理并写日志。
- 批量步进越高，服务器越容易出现个别移动延迟；末尾校验会触发修复 pass（多走几步，但顺序最终正确）。
- 只做整栈移动；不拆分已有堆叠（合并超上限时拆成“上限 + 余量”两栈）。
- 音量键是否送达取决于系统/其它模组；不生效时用菜单录制改键盘键。

## 发布到 LeviMC 资源（lip）

仓库根目录的 `lip.toml` 声明包 ID、版本与安卓客户端变体；推送 `v*` tag 后由 `Build and Release`
工作流产出 `InvSort_<版本>.levipack`。发布后可用 `lip install github.com/Jeno081209/InvSort` 安装，
资源页：<https://levimc.org/zh-Hans/mods/github.com/Jeno081209/InvSort/>。

## 26.70 关键事实

- 签名（26.70）：`UpdateTransactions 0xfc05e8c`、`CopyItemStackBase 0xffbc388`、
  `BeginLegacyRequest 0xf97a0c8`、`AddInventoryAction 0x100763e0`、
  `CopyItemStack 0xffe483c`；`DestroyInventoryAction` 旧模式会命中 `0xef6c36c`（未被使用）。
- Player：`Inventory 0x5A8`、`OpenContainerModel 0x590`、`PendingTransaction 0x9F8`、
  `NetManager 0xA38`；`Inventory+0xB8 → Container+0x140` 与 ItemStack `0x98` 不变。
- 箱子控制器 vtable `0x139CFC60`；Crafting 控制器 `0x13E2D9D8`；Base `0x13E2D870`。
- 管理器模型：Chest `0x139CDCE8`、Crafting `0x13E2DF90`；LevelContainerModel `0x13E2C778`
  （向量仍在 `+0xD8/+0xE0`，步长 0x98）。
- LocalPlayer vtable `0x13BA10B8`（槽 25 = NormalTick）。

## 26.66 关键事实

- `ItemStack`：stride 0x98；`+0x08` 共享引用块（`Item* = *(*(stack+0x08))`）；`+0x10` NBT；`+0x18` Block；`+0x22` count(u8)；`+0x88` 最大堆叠数。
- 背包链：`LocalPlayer+0x590 → PlayerInventory+0xB8 → Inventory+0x140 → ItemStack[36]`。
- 箱子链：`ChestContainerManagerController+0x28 → registry("container_items") → entry+0x28 → cc+0x8 → LevelContainerModel`（vtable `0x13D34E28`）；`model+0xD8/+0xE0` = ItemStack 向量。
- 背包界面：`Player+0x578` = `CraftingContainerManagerModel`（vtable `0x13D35EC8`，关界面为 0）；控制器 vtable `0x13D35910`，注册表含 `inventory_items`。
- 箱子界面：`Player+0x578` = `ChestContainerManagerModel`（vtable `0x137E9A90`）；控制器 vtable `0x137EBA60`。
- 容器控制器基类构造 `0x1012A1A0`：`+0x18/+0x20` = 模型 shared_ptr；`+0x28` = 名字→容器注册表。
- 显示名：`ItemStackBase::getName()` rva `0x107765C8`（sret std::string）。
- HUD 控制器 `HudContainerManagerController`（vtable `0x13D35A48`）注册表只有 `hotbar_items`，不能用于背包格。
