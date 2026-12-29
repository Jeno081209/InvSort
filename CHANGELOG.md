# 更新日志

## [12.2.0] - 2026-12-30

### 新增

- 26.70 适配：新增 26.70 替代表与 `GameLayout` 布局表（Player 偏移、vtable 与函数 RVA 按构建选择）；26.70 移除 RTTI 依赖，改用 vtable + 字段自证。
- 根目录新增 `lip.toml`，加入 LeviMC 资源并支持 `lip install github.com/Jeno081209/InvSort`。

### 改进与修复

- 库存/箱子/熔炉等容器整理在 26.66 与 26.70 下共用一套事务与校验；最大堆叠槽 26.66=101 / 26.70=100。
- `build.sh` 三库验签与 `tests/planner_test.cpp` 类别数断言同步 27 类；README 更新 26.70 说明。

> 26.70 尚未真机运行，首次安装请先在一个存档试「开背包按整理键」，看 `invsort.log` 的 `[enable] ready`。
