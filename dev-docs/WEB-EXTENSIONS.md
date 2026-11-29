# 网页内容页迁移为官方扩展

目标：`spark_core` 只做“壳”（配置、登录、传输、插件宿主、服务源、窗口框架），
新闻 / 联系 / 平台 / 搜索 / 首页这些网页内容页全部由扩展提供。TUI 的
“扩展”标签和 GTK 的侧栏页已经是通用渲染器，扩展只需要返回视图文档。

## 分发方式（不是插件市场）

- **不做**远程插件索引、应用内搜索 / 下载 / 安装 / 更新，也不做评分或推荐。
- 客户端只认识“已经装在本机的模块”：`PluginHost` 扫描目录，扩展管理器
  只负责启停和查看状态。
- 分发走普通系统渠道：Debian 源 / `sparkapp-extension-*` 包、GitHub
  Release、手动复制到插件目录。
- 前端包只写 `Recommends: sparkapp-extension-<name>`，不硬依赖。

## 官方扩展的定义

`spark-client-plugins` 里的包是**官方收录**，不等于官方从零编写。每个扩展
的 README 记录来源（原创 / 上游项目 / 作者 / 许可证）和本仓库做的适配改动。
收录标准只有两条：ABI 稳定后能独立构建，且不和 core 抢配置 / 令牌。

## 页面与扩展

| 页面 | 扩展 id / 包 | API | 视图需要 | 顺序 |
| --- | --- | --- | --- | --- |
| 平台 | `platform` / `sparkapp-extension-platform` | `/api/v2/{lang}/platform.json`、`/platform/{slug}.json` | list、detail、外链打开 | 1 |
| 联系 | `contact` / `sparkapp-extension-contact` | `/api/v2/{lang}/contact.json`、`/contact/{slug}.json` | list、detail、PGP 导入 | 2 |
| 新闻 | `news` / `sparkapp-extension-news` | `/api/v2/{lang}/news.json`、`/news/{slug}.json` | list、detail、分页、管理动作 | 3 |
| 搜索 | `search` / `sparkapp-extension-search` | `/api/v2/{lang}/search.json` | list + 关键词输入 | 4 |
| 首页 | `home` / `sparkapp-extension-home` | `/api/v2/home-news.json`、`/api/v2/{lang}/news.json` | 聚合区块、置顶管理 | 5 |

每个扩展声明 `server_json`：

- 平台 / 联系 / 新闻 / 搜索 / 首页都用 `{"kind":"host","service":"api"}`，
  请求走 `Host::Request("@self", ...)`，令牌始终在宿主；
- 新闻管理如果保留独立的 `manage-news`，两者可以分别安装；合并进新闻扩展
  时用 `actions_json` + `scopes: ["news.edit"]`。

## 需要补的 ABI

迁移按顺序做，缺什么补什么（全部 append-only，仍属 ABI 2）：

1. ~~`open_external(url)`~~（已完成）：视图里的链接用系统浏览器打开；
2. ~~`import_pgp(key)`~~（已完成）：联系页导入 ASCII Armor 公钥，不开放
   任意命令；
3. ~~`input` 视图节点~~（已完成）：搜索关键词输入；
4. 首页聚合如果 `list` 表达不了，再加 `sections` 节点或让首页扩展返回
   `detail` + `form`。

## 顺序与验证

每次只迁一页，顺序：平台 → 联系 → 新闻 → 搜索 → 首页。每一步：

1. 扩展仓库新增插件、单元测试和 `.deb` 定义；
2. 客户端删除对应的内置页 / 标签，保留“扩展”入口；
3. 两个仓库 CI 全绿后再进入下一页。

## 留在 core 的部分

- “我的”、设置、登录菜单、关于；
- 顶栏 / 侧栏框架、扩展管理器；
- 服务源同步、配置、令牌、HTTP 传输、插件宿主；
- 论坛登录（`src/forum/auth.*`，令牌不能跨 ABI）。

## 进度

- [x] `open_external`、`import_pgp`、`input` 视图节点
- [x] `plugins/platform`：列表 / 详情 / 外链
- [x] `plugins/contact`：列表 / 详情 / PGP 导入
- [x] `plugins/news`：列表 / 详情 / HTML 转纯文本（编辑仍在 `manage-news`）
- [x] `plugins/search`：关键词输入 / 跨类别结果 / 详情复用
- [x] `plugins/home`：站点名 / 置顶 / 最新新闻
- [ ] 删除 TUI / GTK 的内置内容页，只保留扩展入口（下一步）

扩展全部在 `spark-client-plugins`，客户端不内置任何页面代码；内置页暂时保留
作为未安装扩展时的回退，删除前先确认扩展包随安装一起装上。
