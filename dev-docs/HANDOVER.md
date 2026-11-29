# 交接说明（0.6.0）

## 现在的结构

`spark_core` 只保留“壳”：

- `Config`、令牌、服务源同步、HTTP 传输（`ApiClient` 只作为通用客户端）；
- 插件宿主（ABI 2）、扩展管理器、通知队列、鉴权代理；
- TUI / GTK 的窗口框架、顶栏、设置、登录菜单、“我的”、关于；
- 论坛登录（`src/forum/auth.*`，令牌不能跨 ABI）。

所有网页内容页都是扩展，源码在
[`spark-client-plugins`](https://github.com/Spark-Org-IM/spark-client-plugins)：

| 扩展 | 包 | 页面 |
| --- | --- | --- |
| `home` | `sparkapp-extension-home` | 主页（站点名 / 置顶 / 最新新闻） |
| `news` | `sparkapp-extension-news` | 新闻列表 / 详情 |
| `contact` | `sparkapp-extension-contact` | 联系列表 / 详情 / PGP 导入 |
| `platform` | `sparkapp-extension-platform` | 平台列表 / 详情 / 外链 |
| `search` | `sparkapp-extension-search` | 搜索（输入框 + 跨类别结果） |
| `forum` | `sparkapp-extension-forum` | 论坛列表 / 详情 / 回复 / 发新帖 |

管理动作仍是独立插件：`sparkapp-plugin-news`、`sparkapp-plugin-forum`。

## 已知取舍：没装扩展时的体验

0.6.0 **故意**删掉了内置内容页，而不是保留两套实现。只装
`sparkapp-core` / `sparkapp-tui` / `sparkapp-gtk`、不装任何扩展时：

- TUI 只剩“扩展”和“我的”两个标签，扩展页是空的；
- GTK 侧栏只剩扩展页（如果有）、“我的”和“插件”；
- 设置、登录、服务源、扩展管理仍然正常。

这不是 bug，是分阶段迁移的结果。补体验的方向（未做）：

1. 扩展列表为空时，页面显示“未安装扩展，请安装 `sparkapp-extension-*`”，
   而不是空白；
2. 前端包用 `Recommends` 带上官方扩展（已在 `debian/control` 里列出）；
3. 如果以后需要，可以做一个“首次启动”页面，引导用户从系统包管理器安装。

## 配置与数据

```text
<config dir>/main.toml        core 配置（旧 config.toml 自动迁移）
<config dir>/extensions.db    扩展设置（SQLite，config 命名空间）
<data dir>/plugin-data/<id>/  扩展数据（data 命名空间）
```

区别不是名字，而是**能不能直接改**：

- 配置：`spark-extcfg edit <id>` 导出 TOML → 系统 editor → 校验 → 写回
  SQLite；TUI 扩展管理里按 `e`；如果扩展提供了 `settings_schema_json`，
  TUI（扩展管理 `Enter`）和 GTK（扩展行“设置”）会按 schema 渲染表单；
- 数据：不提供编辑器，只能
  `spark-extcfg data clear|backup|import <id> [目录]`，TUI 里是 `c` / `b` / `i`。

## 扩展设置与登录

- 设置表单由扩展的 `settings_schema_json` 描述（`key` / `label` / `type` /
  `default` / `choices` / `required`）。值以 `{"values": {...}}` 存进
  `extensions.db`，保存后调用 `PluginHost::SaveSettings()` 并让页面
  `Refresh()`。
- 登录只对声明了 `auth: "forum"` 的扩展出现：TUI 扩展管理按 `l`，GTK 扩展
  行“登录”。凭据交给 `auth_login` 换取令牌，密码不落盘。

## 通知

- `PluginHost` 保留最近 100 条通知历史（`notificationHistory_`），
  `notify` 入队时同步记录；
- TUI：`设置 → 通知`，↑↓ 滚动、`c` 清空；
- GTK：设置页“最近通知”组显示最近 10 条。

## 快捷键

- 全局：插件只声明 id / 标题 / 描述，用户在 `设置 → 快捷键` 绑定
  Ctrl+字母或 F1–F12，保存在 `[shortcuts]`；
- 页面：视图文档里的 `shortcuts` 自带按键，只在页面打开时生效；
- 执行走 `run_shortcut_json`，可以返回 `view`、`message`，或
  `page` + `item` 跳转。

## 扩展接口（ABI 2）

完整说明在 [`PLUGINS.md`](PLUGINS.md)。要点：

- 页面：`pages_json` / `view_json` / `submit_json`；
- 顶栏：`topbar_json`；设置：`settings_schema_json`；服务器：`server_json`；
- 宿主侧：`notify`、`auth_*`、`plugin_settings*`、`open_external`、
  `import_pgp`；
- 视图节点：`list`（可带 `input`）、`detail`、`text`、`error` + 表单；
- 附加字段：`url`（浏览器打开）、`pgp_key`（导入公钥）。

新增一个内容页扩展的步骤：

1. `spark-client-plugins/plugins/<name>`：`plugin.cpp` + `view.*` + `tests/`；
2. `CMakeLists.txt` 加 `spark_add_extension` 和测试；
3. `debian/control` 加 `sparkapp-extension-<name>`（依赖
   `sparkapp-core (>= 0.6.0)`、`spark-plugin-abi-2`），加 `.install`；
4. `packaging/build-source.sh` 的 rm 列表、README 表格；
5. 前端不用改代码；页面、顶栏、设置都由视图文档驱动。

## 还没做的

- 扩展设置表单只支持 `text` / `password` / `bool` / `number` / `choice`
  五种；复杂结构（列表、嵌套）仍需 `spark-extcfg edit`；
- 登录只有用户名 + 密码；二步验证 / OAuth 走扩展自己的页面；
- 通知历史只在内存里，重启即清空，没有已读状态；
- GTK 的扩展管理开关要重启后生效，TUI 立即生效；
- `ApiClient` 里的 `List` / `Item` / `Search` / `HomeNews` 等辅助方法还在，
  但前端已不再调用；等确认没有外部使用者后再删。

## 分发边界

不做插件市场：没有远程索引、应用内安装或更新。扩展通过 Debian 包 /
GitHub Release / 手动复制 `.so` 分发；客户端只管理已安装模块的启停。
