# 翻译 / Translation

Spark ORG 客户端使用 gettext `.po` 文件作为翻译格式，可直接在 Weblate 中协作翻译，无需修改代码即可增加语言。

## 目录结构

```text
po/spark-client.pot   # 源字符串模板（由 scripts/i18n_extract.py 生成）
po/zh_Hans.po         # 简体中文（初始种子，Weblate 后续维护）
po/<lang>.po          # 其他语言，由 Weblate 创建并推送
```

- 源语言是 **English**，即 `msgid`；中文是初始翻译和缺失目录时的回退文本。
- 运行时由 `src/i18n.cpp` 直接读取 `.po` 文件，不依赖系统 gettext 库，也不需要构建时运行 `msgfmt`。
- 查找顺序：`$SPARK_LOCALE_DIR` → 可执行文件旁的 `po/` 或 `locale/` → 安装目录 `share/spark-client/locale/`。
- 语言标签按 BCP 47 处理：`zh-cn` / `zh-hans` 对应 `zh_Hans.po`，`zh-tw` / `zh-hant` 对应 `zh_Hant.po`，其他语言如 `de`、`pt_BR`、`fr` 直接对应同名 `.po`。

## 在代码里写可翻译文本

现有调用风格保持不变，英文是 Weblate 的 `msgid`，中文是源码回退：

```cpp
Tr("设置", "Settings", lang);          // 核心 / TUI，显式语言
T(ctx, "设置", "Settings");             // GTK / Qt 页面（ctx.lang）
App::T("设置", "Settings");             // TUI App 成员
ExtensionView::Tr("设置", "Settings");  // 扩展视图成员
Tr("设置", "Settings");                 // 核心代码，使用 SetTranslationLanguage()
```

约定：

1. 每个完整的界面句子使用一个 `msgid`，不要把句子拆成两段再拼接（词序在不同语言里会变）。
2. 动态值使用 `printf` 风格占位符，例如 `Tr("版本 %s", "Version %s", lang)`，不要直接把宏或变量拼进字符串字面量。
3. 需要给译者补充上下文时，在调用上一行写 `// i18n: ...`，提取脚本会写入 POT 的 `#.` 注释。
4. 同一个英文 `msgid` 只能对应一个中文翻译；如果不同语境中文不同，请使用不同的英文原文（例如 `Code` 和 `Verification code`），或在后续引入 `msgctxt`。
5. 不要在 `Tr`/`T` 的参数里写运行时变量作为 `msgid`；提取脚本无法静态识别，CI 会报告 `skipped dynamic translation call`。

## 本地更新模板

```sh
python3 scripts/i18n_extract.py --write-pot
# 可选：把新条目合并进已有 .po（需要 gettext 的 msgmerge）
scripts/i18n_update.sh
# 校验模板是否最新
python3 scripts/i18n_extract.py --check
msgfmt --check --statistics -o /dev/null po/*.po
```

CI 会运行同样的 `--check` 和 `msgfmt --check`。

## Weblate 组件配置

在 Weblate 中新建 **Gettext PO file** 组件，推荐设置：

| 设置 | 值 |
| --- | --- |
| 源语言 | English |
| 文件掩码（File mask） | `po/*.po` |
| 文件格式 | gettext PO 文件（不要选单语变体） |
| 单语基础语言文件（Monolingual base language file） | **留空** |
| 新翻译的模板文件（Template for new translations） | `po/spark-client.pot` |
| 新语言 | 创建新语言文件 |
| 许可证 | MIT |
| 仓库分支 | `translate`（Weblate 拉取/推送分支） |

> 如果 Weblate 提示「您不能使用带有双语翻译的译文模版文件」，通常是把
> `po/spark-client.pot` 填到了「单语基础语言文件」字段。双语 gettext PO 的
> 该字段必须留空，POT 应填在「新翻译的模板文件 / 新翻译的基础文件」中。

工作流：

1. `main` 修复/合并后，把 `main` 同步到 `translate`（fast-forward 或 merge）。
2. Weblate 从 `translate` 拉取 `po/spark-client.pot` 和已有 `.po`，译者提交后由 Weblate 推回 `translate`。
3. 维护者把 `translate` 的翻译提交合回 `main`（或通过 PR 合并），并在发布时一起打包。

新增语言时直接在 Weblate 添加语言即可，Weblate 会创建 `po/<code>.po`；客户端启动后语言选择器会自动发现新语言（TUI 会与站点 `languages` 合并展示）。

## 手动拉取 / 推送（Weblate REST API）

`translate` 分支提供 `scripts/weblate_sync.py`，也支持本地使用：

```sh
export WEBLATE_URL=https://weblate.example.org
export WEBLATE_TOKEN=...
export WEBLATE_PROJECT=spark-client
export WEBLATE_COMPONENT=client

# 拉取 Weblate 上的所有翻译到本地 po/
python3 scripts/weblate_sync.py pull

# 把本地 POT 推送到 Weblate 的源语言（更新源字符串）
python3 scripts/weblate_sync.py push
```

`push` 默认只上传 `po/spark-client.pot` 到 Weblate 源语言翻译；`--method translate|replace|add|fuzzy|approve|suggest` 可调整 Weblate 导入策略。`pull` 会用 Weblate 返回的文件覆盖本地 `po/*.po`（跳过源语言文件）。

## translate 分支的 GitHub Actions 同步

`translate` 分支额外带有 `.github/workflows/weblate.yml`，可在 Actions 页面手动触发：

- `direction=pull`：从 Weblate 拉取全部翻译到 `po/`，校验 `msgfmt --check`，有变更时自动提交并推回 `translate`；
- `direction=push`：校验 `po/spark-client.pot` 为最新后上传到 Weblate 源语言；
- `direction=both`：先推送源字符串，再拉取翻译。

需要在仓库 Secrets 中配置：

| Secret | 说明 |
| --- | --- |
| `WEBLATE_URL` | Weblate 站点地址，例如 `https://weblate.example.org` |
| `WEBLATE_TOKEN` | Weblate API Token（`Authorization: Token ...`） |
| `WEBLATE_PROJECT` | 项目 slug |
| `WEBLATE_COMPONENT` | 组件 slug |
| `WEBLATE_SOURCE_LANG` | 可选，源语言代码，默认 `en` |

如果已经启用 Weblate 的 Git 集成（Weblate 自动推送 `translate`），可以只用 `push` 或工作流手动拉取。
