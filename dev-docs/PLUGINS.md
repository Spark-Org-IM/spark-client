# 插件开发指南

插件用来承载按角色、按需安装的扩展功能，例如新闻管理、联系人/平台编辑、
论坛管理。插件是**可选包**：不装不影响 TUI / GUI 的启动和使用。

## 1. 边界：C ABI + C++ SDK

跨动态库边界只使用 C 结构和普通 UTF-8 字符串（`src/plugin/api.h`），
不传 `std::string`、`std::vector` 或 nlohmann 类型，也不跨模块
`new/delete`。插件内部仍然用 C++ 写，由 `src/plugin/sdk.h` 的适配宏
生成 C 导出：

```cpp
#include "plugin/sdk.h"

class MyPlugin : public spark::plugin::Plugin {
 public:
  explicit MyPlugin(const spark_host_api* host)
      : spark::plugin::Plugin(host) {}

  std::string Id() const override { return "my-plugin"; }
  std::string ActionsJson() const override;
  std::string RunJson(const std::string& action,
                      const std::string& input) override;
};

SPARK_PLUGIN_EXPORT(MyPlugin)
```

宿主只寻找一个符号：

```c
const spark_plugin_api* spark_plugin_entry(uint32_t host_abi_version);
```

`spark_plugin_api` 带 `struct_size` 和 `abi_version`；不匹配的插件会被
跳过并记录日志，不会影响主程序。

## 2. 宿主能力（以及安全边界）

插件拿到的 `spark_host_api` 只有：

- `api_request` / `forum_request`：由宿主带着用户令牌发起请求，插件只拿
  JSON 结果；
- `request(service, method, path, body_json)`（ABI 2）：同一传输的通用形式，
  `service` 支持 `"api"`、`"forum"`，以及按插件的 `server_json` 解析的
  `"@self"`；未知服务返回 `{"error":{"code":"no_service",...}}`。
  `forum_request` 从 ABI 2 起等价于 `request("forum", ...)`，保留是为了
  ABI 1 插件；
- `request_with_headers(service, method, path, headers_json, body_json)`
  （ABI 2 追加，SDK 里是 `Host::Request(..., headers)`）：多带一组请求头，
  用于 `If-Match` / `If-None-Match` 这类条件写。头名只允许字母、数字和
  `-`；`Authorization`、`Host`、`Cookie`、`Content-Length` 等由宿主管理的
  头会被拒绝（`{"error":{"code":"invalid_header",...}}`），插件不能替换
  用户令牌或改变连接目标。旧宿主没有这个回调时 SDK 自动退回不带头的
  `request`，条件写退化为普通写；
- 2xx 的空响应体（例如 `DELETE` 的 204）按成功处理，插件拿到 `{}`，不会
  因为“不是 JSON”报 `invalid_json`；
- 请求使用前端当前的凭据：优先浏览器会话 Cookie（0.7.0 起），没有会话或
  会话过期时才用个人令牌。服务端 0.16+ 的敏感写操作要 sudo 升权，插件自己
  调 `GET /api/v2/me/sudo.json?need=N` 和 `POST /api/v2/me/sudo/verify`：
  一次只交一种因子，`{"password":"…"}` 或 `{"code":"…"}`（邮箱验证码再加
  `"method":"email"`）。升权记录在前端这份凭据上，之后的写请求即可通过；
  表单里放可选 `password` / `text` 字段收集因子即可，不要自己保存密码；
- `settings_json`：实例地址（`main` / `status` / `forum`）、界面语言、插件
  私有数据目录；`forum` 是论坛地址，**不含令牌**；
- `log`；
- `free_string`；
- ABI 2 扩展接口：`notify`、`auth_status` / `auth_login` / `auth_logout`、
  `plugin_settings` / `plugin_settings_save`、`open_external`、`import_pgp`、
  `shortcuts_json` / `run_shortcut_json`、`instance_info` /
  `instance_settings_save` / `instance_sync`，见 2.1。

`settings_json` 里的 `language` 可能是 `system`，此时插件自己按
`LC_ALL` / `LANG` 之类做一次兜底即可；第一方扩展的做法是先当 `zh-cn`。

宿主**不会**把 `Config`、`ApiClient`、令牌、加密数据或任何凭据交给插件。
插件也不应该尝试从配置目录读取令牌；需要数据时通过 `api_request` 让宿主
代为请求。

> 说明：插件是原生动态库，和主程序同进程运行。上述是 API 层的强制边界；
> 如果以后要防住恶意插件直接读文件，需要把插件放到子进程并配合
> Landlock/seccomp，这是后续的加固项。

## 2.1 扩展接口（ABI 2，均为可选）

ABI 2 给扩展预留了以下几类接口。全部是 append-only：宿主和插件都按
`struct_size` 探测，对方没有哪一项时退回默认行为，不会因为版本差一点就
加载失败。

| 方向 | 接口 | 用途 |
| --- | --- | --- |
| 插件 → 宿主 | `pages_json` / `view_json` / `submit_json` | 页面内容（见 3.1） |
| 插件 → 宿主 | `topbar_json` | 顶栏 / 侧栏条目 |
| 插件 → 宿主 | `settings_schema_json` | 设置项 |
| 宿主 → 插件 | `notify` | 通知 |
| 宿主 → 插件 | `auth_status` / `auth_login` / `auth_logout` | 登录 |
| 插件 → 宿主 | `server_json` + `request("@self", ...)` | 服务器配置 |
| 插件 → 宿主 | `instance_info` / `instance_settings_save` / `instance_sync` | 服务源地址（见 2.1 末节） |

SDK 对应：`Host::Notify()`、`Host::AuthStatus()` / `AuthLogin()` /
`AuthLogout()`、`Host::PluginSettings()` / `SavePluginSettings()`、
`Host::InstanceInfo()` / `SaveInstanceSettings()` / `SyncInstance()`，以及
`Plugin::TopbarJson()` / `SettingsSchemaJson()` / `ServerJson()`。

### 顶栏

```json
[{"id": "forum", "title": {"zh-cn": "论坛", "en-us": "Forum"},
  "icon": "forum", "kind": "page", "target": "forum", "order": 20,
  "visible": true, "collapsed": false}]
```

`kind` 是 `page`（打开 `pages_json` 里的页面）或 `action`（执行
`actions_json` 里的动作）。条目是追加的，用户保存过的可见性和顺序优先。
TUI 把它显示为顶栏入口；GTK 里每个扩展页面本来就是侧栏页，所以 `page`
条目只用来说明该页的默认可见性，`action` 条目会生成固定入口。

### 快捷键

有两种，方向不同：

**全局快捷键**由插件声明用途，**不指定按键**。用户在设置里绑定
（`设置 → 快捷键`，GTK 在 `设置 → 快捷键`），列表显示
“扩展名 / 描述”：

```json
[{"id": "new-topic",
  "title": {"zh-cn": "发新帖", "en-us": "New topic"},
  "description": {"zh-cn": "在论坛发新帖", "en-us": "Post a new topic"}}]
```

按键只支持 `Ctrl+字母` 和 `F1–F12`，绑定保存在主配置的
`[shortcuts]` 里。执行时宿主调用：

```c
char* (*run_shortcut_json)(spark_plugin* plugin, const char* shortcut,
                           const char* context_json);
```

返回 `{"ok":true,"message":"...","page":"forum","item":"12"}`；`page/item`
可选，用来跳到某个页面/条目。

**页面快捷键**只在某个页面打开时有效，所以可以在视图文档里直接指定按键：

```json
{"type": "list", "title": "论坛",
 "shortcuts": [{"id": "new", "key": "c",
                "title": {"zh-cn": "发新帖", "en-us": "New topic"}}],
 "items": [...]}
```

按 `c` 时前端以 `{"page":"forum","item":"..."}` 为 context 调用
`run_shortcut_json`；返回的 `view` 会替换当前视图，`message` 显示在状态行。
这两个接口都不需要用户配置按键。

### 设置项

```json
{"fields": [{"key": "page_size",
  "label": {"zh-cn": "每页主题数", "en-us": "Topics per page"},
  "help": {"zh-cn": "5–100", "en-us": "5-100"},
  "type": "number", "default": "20", "required": false,
  "choices": ["a", "b"]}]}
```

`type` 是 `text` / `url` / `number` / `bool` / `password` / `choice`，未知
类型按 `text` 处理。插件用 `Host::PluginSettings()` 读取
（`{"values": {...}}`），用 `Host::SavePluginSettings({...})` 合并写入。

配置的落盘位置：

```text
<config dir>/main.toml        # core 配置（config dir = spark-client）
<data dir>/spark-client/extensions.db   # 所有扩展的设置（SQLite）
<data dir>/spark-client/plugin-data/<id>/  # 扩展数据（缓存/下载等，不可直接编辑）
```

**配置**可以直接改：`spark-extcfg edit <id>` 会把设置导出成 TOML，用
`$VISUAL` / `$EDITOR` / `editor`（Debian update-alternatives）打开，保存后
校验并写回 SQLite。TUI 的“设置 → 扩展管理”里按 `e` 也是同一个流程。

**数据**不允许直接编辑，只能整体清空 / 备份 / 导入：

```sh
spark-extcfg paths <id>
spark-extcfg data clear <id>
spark-extcfg data backup <id> <目录>
spark-extcfg data import <id> <目录>
```

TUI 的扩展管理里对应 `c` / `b` / `i`。备份是目录复制：`<目录>/<id>/`。

> 设置表单：TUI 在扩展管理里按 `Enter`，GTK 在扩展行点“设置”，都会按
> `settings_schema_json` 渲染。五种基本类型（text / password / bool /
> number / choice）可以直接改；`spark-extcfg edit` 始终可用。

### 通知

```c
host.Notify(/*level=*/0, "已刷新 20 个主题");
```

`level`：0 信息、1 警告、2 错误。宿主把消息排队，前端下一帧取走：TUI
写进状态行，GTK 用 toast。宿主另外保留最近 100 条历史：TUI 在
`设置 → 通知` 查看，GTK 在设置页“最近通知”看最近 10 条；TUI 里 `c` 清空。
历史只在内存里。

### 鉴权

```c
host.AuthStatus();   // {"authenticated":true,"service":"forum","user":{...}}
host.AuthLogin(R"({"username":"me","password":"..."})");
host.AuthLogout();
```

身份和令牌都不跨 ABI：

- `{"kind":"host","service":"forum"}`：宿主用 `ForumSignIn` 登录，把令牌
  返回给前端，由前端写回配置并保存；插件只拿到用户信息；
- `{"kind":"host","service":"api"}`（Spark ORG）：回答
  `{"ok":false,"error":{"code":"interactive_login_required"}}`，设备码流程
  仍由前端自己的登录菜单负责；
- `custom` 服务器：返回 `unsupported`。扩展自己定义凭据格式，把令牌存在
  `plugin_settings` 里，宿主只负责带上 `Bearer`。

> 前端入口：TUI 扩展管理按 `l`，GTK 扩展行“登录”（只对 `service: "forum"`
> 且未登录的扩展显示）。凭据只用于换取令牌，密码不保存。

### 服务器配置（三选一）

`server_json` 返回恰好一种描述：

```json
{"kind": "none"}
{"kind": "host", "service": "forum"}
{"kind": "custom", "title": {"zh-cn": "我的服务器", "en-us": "My server"},
 "url": "https://example.org", "auth": "bearer"}
```

- `none`：不需要网络，`request("@self", ...)` 返回 `no_service`；
- `host`：复用用户已配置的服务器（`api` / `forum`），地址、证书校验和
  令牌都由宿主负责；
- `custom`：扩展自带的服务器。默认地址来自描述符，用户可以改
  `server_url`；设置里的 `token` 会作为 `Bearer` 发出去。

插件里统一写 `Host::Request("@self", method, path, body)`，由宿主按描述符
解析，插件不需要知道用户最终连的是哪台服务器。

### 服务源（实例地址）

三个追加回调让扩展展示、修改用户连的服务地址，但**不暴露令牌、凭据或配置
文件**，最终仍由前端的设置流程拍板：

```c
char* (*instance_info)(void* userdata);
char* (*instance_settings_save)(void* userdata, const char* overrides_json);
char* (*instance_sync)(void* userdata);
```

`instance_info()` 返回：

```json
{"can_manage": true,
 "main": "https://spark.example", "status": "https://status.example",
 "forum": "https://forum.example", "sync": "https://example/services.json",
 "overrides": {"main": "https://spark.example", "status": "", "forum": ""}}
```

- `main` / `status` / `forum` 是客户端当前实际使用的地址；
- `sync` 是服务源文档（`services.json`）的地址；
- `overrides` 只含用户手动填的值，空串表示“自动”；
- `can_manage` 为 `false` 时表示当前前端没有注册设置桥（例如旧客户端），
  扩展应把地址显示成只读。

`instance_settings_save(overrides_json)` 接受 `sync` / `main` / `status` /
`forum` 任意子集：字符串设置，`""` 或 `null` 清除手动值并回退到服务源 /
内置默认，缺失的键保持不变。只接受 http(s) 地址（没写 scheme 时按
`https://` 补全），未知键、非字符串值或非法地址返回：

```json
{"ok": false, "error": {"status": 0, "code": "invalid_request", "message": "..."}}
```

请求会走前端自己的设置流程：换论坛地址前先用现有令牌探测，换主服务器立即
生效，TUI 还会让用户在“源变更确认”里确认。回调返回 `{"ok":true}` 表示已
受理；受理后才发现的问题（例如论坛地址不接受旧令牌）由前端用
`notify()` 告知，扩展刷新页面即可看到结果。

`instance_sync()` 请求前端用当前服务源同步一次，返回 `{"ok":true}` 或
`{"ok":false,"error":{...,"code":"busy"}}`（已有同步在跑、前端不支持等）。
同步结果同样通过 `notify()` 和下一次 `instance_info()` 体现。

SDK 对应 `Host::InstanceInfo()`、`Host::SaveInstanceSettings()`、
`Host::SyncInstance()`；旧宿主没有这些字段时分别返回空串，扩展按只读处理。
宿主在插件线程调用这些回调时会切到 UI 线程执行，因此**不要在回调里长时间
阻塞**。

### 扩展管理器

启停由 core 负责，不依赖任何前端：

- `PluginHost::Entries()` 列出每个已加载模块：id / 名称 / 版本、启停状态、
  服务器描述符、页面 / 动作 / 设置项数量；
- `PluginHost::SetEnabled(id, enabled, error)` 更新状态并写入
  `main.toml` 的 `[plugins] disabled`；
- 停用的模块**仍然加载**，所以设置和登录状态还能在管理器里查看；它只是
  不再贡献页面、动作和顶栏入口，`view_json` / `submit_json` / `run_json`
  也会被宿主拒绝。

TUI 在“设置 → 扩展管理”里切换（立即生效，页面和顶栏会重建）；GTK 在
“设置 → 扩展”里用开关切换，重启后生效。

## 3. 动作模型

插件用 JSON 描述动作，前端据此生成入口和输入表单：

```json
[
  {
    "id": "save-news",
    "title": "保存新闻",
    "description": "按 slug 创建或更新新闻",
    "scopes": ["news.edit"],
    "fields": [
      {"key": "slug", "label": "Slug", "type": "text", "required": true},
      {"key": "json", "label": "新闻 JSON", "type": "multiline",
       "required": true, "initial": "{}"}
    ]
  }
]
```

`run_json` 输入是字段 JSON，输出：

```json
{"ok": true, "message": "完成", "refresh": "news"}
```

失败时返回 `{"ok": false, "message": "..."}`；`scopes` 用来按令牌权限收起
动作：登录时客户端会保存令牌返回的 scopes，前端只显示 scopes 全部满足的
动作。旧令牌没有记录 scopes 时视为未知，全部显示，由服务端最终鉴权。

## 3.1 页面模型（ABI 2）

除了动作，ABI 2 插件还可以向前端贡献**页面**。前端不硬编码任何功能名：
它问宿主要页面列表，然后渲染插件返回的视图文档。

```c
char* (*pages_json)(spark_plugin* plugin);
char* (*view_json)(spark_plugin* plugin, const char* params_json);
char* (*submit_json)(spark_plugin* plugin, const char* form_json);
```

`pages_json` 返回描述符数组，`title` 保留所有语言：

```json
[{"id": "forum", "title": {"zh-cn": "论坛", "en-us": "Forum"},
  "icon": "forum", "order": 20}]
```

`view_json` 的入参是前端给的 JSON：

```json
{"page": "forum", "item": "12", "next": "<游标>", "width": 96}
```

- 没有 `item`：渲染该页的首屏（列表）；
- 有 `item`：渲染该条目的详情；
- `next`：列表的下一页游标，由插件自己解释，前端原样回传；
- `width`：建议的换行宽度（终端列数），插件可忽略。

返回的视图文档：

```json
{"type": "list", "title": "论坛",
 "items": [{"id": "12", "title": "新站点", "subtitle": "Jianyin Li · 3 条回复",
            "badge": "置顶", "tags": ["General"], "url": "https://..."}],
 "next": "<游标>",
 "form": {"action": "create", "title": "发新帖", "fields": [...]}}

{"type": "detail", "item": "12", "title": "新站点",
 "meta": [{"label": "作者", "value": "Jianyin Li"}],
 "body": [{"kind": "text", "text": "..."}],
 "tags": ["General"],
 "form": {"action": "reply", "title": "回复", "fields": [...]}}

{"type": "text", "title": "...", "text": "..."}
{"type": "error", "message": "..."}
```

`form.fields` 与动作的字段格式相同（`key` / `label` / `type` /
`required` / `initial`）。`type` 支持 `text` / `multiline` / `bool` /
`select`：`bool` 是复选框，取值 `true` / `false`；`select` 需要一并给出
`options`（`[{"value": "...", "label": "..."}]`，`label` 可以是本地化
对象），提交的是选项的 `value`。详情视图可以在 `form` 之外再给一个
`forms` 数组，每个元素是同样格式的表单；前端会依次渲染每个表单的按钮
（列表里的 `forms` 或 `form` 作为新建/撰写入口），没有 `forms` 时仍使用
`form`。multiline 字段在 Qt/GTK 会带 Markdown 工具条（粗体、斜体、链接、
标题、列表、引用、代码），TUI 使用 `Ctrl-B/E/L/T/U/N/Q/G` 快捷键。
前端把用户填的值放进 `form` 文档的 `values` 对象，交给 `submit_json`：

```json
{"action": "reply", "item": "12",
 "fields": [...], "values": {"content": "谢谢"}}
```

`submit_json` 返回：

```json
{"ok": true, "message": "已发布", "view": {"type": "detail", ...}}
```

`ok=false` 时 `message` 会原样显示给用户；`view` 可省略，此时前端重新请求
当前页。节点类型只增不改，前端遇到不认识的 `type` 应当显示错误而不是崩溃。

列表视图还可以带一个输入框，用来表达搜索：

```json
{"type": "list", "title": "搜索",
 "input": {"key": "q", "label": {"zh-cn": "搜索", "en-us": "Search"},
           "value": "spark"},
 "items": [...]}
```

前端把用户输入的值放在 `view_json` 的 `params.q` 里回传；`value` 是当前值
（首次为空）。TUI 按 `/` 编辑、Enter 重新请求，GTK 在列表上方显示搜索框。

视图可以带几个可选字段，交给前端处理，插件自己不执行任何命令：

- `url`：平台、联系等页面的链接。TUI 按 `o`、GTK 点“打开链接”，相对地址
  按 API origin 解析；
- `pgp_key`：ASCII Armor 公钥。TUI 按 `i`、GTK 点“导入 PGP 公钥”，宿主调用
  `gpg --import`；插件拿不到 keyring；
- `back_item`：详情视图的返回目标。用户在详情页按返回时，前端优先加载这个
  item，没有该字段才回到列表。例如论坛从帖子打开作者资料后，返回仍回到帖子。

详情视图还可以带一个 `secret_text`（客户端 0.7.0 起）：**只显示一次的秘密**
，例如 TOTP 绑定密钥、恢复码或新建令牌的明文。前端用一个醒目的只读区域展示
它并提示“只显示一次、立即保存”，离开视图后不再保留；它不进日志、不进调试
dump、也不写进插件设置。插件必须把秘密放在这个字段里，不要塞进 `meta`、
`body` 或 `message`：

```json
{"type": "detail", "title": "恢复码",
 "body": [{"kind": "text", "text": "这些代码只显示这一次。"}],
 "secret_text": "aaaa-1111\nbbbb-2222"}
```

秘密由服务端只返回一次，所以插件在重新请求页面时不应再构造 `secret_text`；
普通页面请求里省略该字段即可。

公开页面里**不要**放需要保密的字段：视图会被写进前端日志和调试 dump。
`secret_text` 是唯一的例外，前端不得记录它。

## 4. 在 TUI / GTK 里使用

TUI：

- 按 `P` 打开插件动作列表；没装插件时显示扫描目录。
- `↑↓` 选择动作，`Enter` 打开表单。
- `Tab` / `↑↓` 切换字段；文本字段直接输入。
- 文本字段的 `Enter` 跳到下一个字段，最后一个字段上 `Enter` 执行；多行字段
  的 `Enter` 调用 `$EDITOR` 编辑内容。
- `F5` / `Ctrl-R` 在任意字段执行；`Esc` 逐级返回。

GTK：

- 只有当前令牌至少能用上一个动作时，侧边栏才出现“插件”页；没装插件时
  界面不变。
- 点动作行打开对话框，文本字段用输入框，多行字段用等宽文本框。
- “执行”在后台线程调用插件，结果用 toast 显示，失败留在对话框里提示。

### 4.1 把插件动作放进顶栏

插件动作会自动成为顶栏候选（默认隐藏、默认收进“已折叠”），扩展还可以
用 `topbar_json` 声明自己的入口（见 2.1）。在 TUI 的“设置 → 顶栏元素”
或 GTK 的“设置 → 顶栏 → 顶栏元素”里打开显示、调整顺序或移出折叠组即可。
顶栏/TUI 标签与 GTK 侧栏共用同一份 `[topbar]` 配置，详见
[`TOPBAR.md`](TOPBAR.md)。

动作成功后插件可以返回 `{"refresh":"news"}`（也支持 `forum` / `me`），
TUI 会清掉对应缓存并在当前页重新加载。

扩展页面在 TUI 的“扩展”标签（第 1 个标签）里：先选页面，再按
`↑↓` 选条目、`Enter` 打开、`e` / `n` 填写插件提供的表单、`m` 加载下一页、
`r` 刷新、`Esc` 返回。GTK 为每个扩展页面生成一个侧边栏页面，交互相同。

## 5. 加载路径

按顺序扫描：

1. `$SPARK_PLUGIN_PATH`（冒号分隔）；
2. `$XDG_DATA_HOME/spark-client/plugins`（默认 `~/.local/share/...`）；
3. 构建时安装目录（`<libdir>/spark-client/plugins`）；
4. `/usr/lib/spark-client/plugins`、`/usr/local/lib/spark-client/plugins`；
5. `/usr/lib/*/spark-client/plugins` 等多架构目录。

同一个 id 只加载一次，重复的会被跳过。

## 6. 构建与打包

插件和扩展**不在本项目里构建**，也不属于 `spark-client` 的源码包或发布产物。
官方的插件与扩展放在独立项目 `spark-client-plugins`，第三方插件同样各自构建：

```bash
cmake -S ~/Projects/spark-client-plugins -B build \
  -DSPARK_PLUGIN_SDK_INCLUDE_DIR=/path/to/spark-client/src
cmake --build build
ctest --test-dir build --output-on-failure
```

- 插件只使用 `plugin/api.h` / `plugin/sdk.h`，不链接 `spark_core`、GTK 或 FTXUI；
- 扩展和插件用同一套构建方式（`spark_add_extension()`），也是独立的
  `sparkapp-extension-forum` 包，不链接 core；
- 主项目安装 SDK 头文件到 `/usr/include/spark-client/plugin/`，并在
  `sparkapp-core` 上提供 `spark-plugin-abi-<N>` 虚拟包（`N` 即
  `SPARK_PLUGIN_ABI_VERSION`）；
- 插件包自己声明依赖 `spark-plugin-abi-<N>`，ABI 变化后旧插件不会被错误安装；
- `sparkapp-tui` / `sparkapp-gtk` **不依赖**任何插件；
- 插件安装到 `<libdir>/spark-client/plugins/`。

官方插件与扩展：

- `plugins/forum`（`sparkapp-extension-forum`）：论坛列表、主题、回复、
  发新帖；
- `plugins/manage-news`：新闻保存/删除、主页置顶增删；
- `plugins/manage-forum`：主题发布、回复、修改（置顶/锁定/隐藏）、删除。

加载器本身也支持 Windows（`.dll` + `LoadLibrary`）；插件和 SDK 测试目前只在
Linux 构建。
