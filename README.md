# spark-client

Spark ORG 客户端，包含终端前端 `spark-tui`（基于
[FTXUI](https://github.com/ArthurSonzogni/FTXUI)）、GTK4 / libadwaita 前端
`spark-gtk` 和 Qt 6 前端 `spark-qt`，共享同一套 `spark_core`，使用 C++20。
`spark-qt` 动态链接 Qt（LGPLv3），在 Linux 上可选，也是 Windows 版的图形
前端。

## 功能

`spark_core` 现在是一个“壳”：配置、登录、传输、服务源、插件宿主和窗口
框架。网页内容页由官方扩展提供，两个前端共用同一份视图模型。

- 内容页（官方扩展，装在 `spark-client-plugins`）：
  - 主页：站点名称、置顶新闻、最新新闻（`sparkapp-extension-home`）
  - 新闻：列表、详情、分页（`sparkapp-extension-news`）
  - 联系：列表、详情、PGP 公钥导入（`sparkapp-extension-contact`）
  - 平台：列表、详情、外链（`sparkapp-extension-platform`）
  - 搜索：关键词输入、跨类别结果（`sparkapp-extension-search`）
  - 论坛：主题列表 / 详情、回复、发新帖（`sparkapp-extension-forum`）
- 管理动作（`sparkapp-plugin-news` / `sparkapp-plugin-forum`）：
  置顶、新闻编辑 / 删除 / 历史回滚、论坛管理；需要 `news.edit` 或论坛权限
- 扩展管理器：启停已安装模块，写入 `[plugins] disabled`；`e` 编辑配置，
  `Enter` 打开扩展设置表单，`l` 登录，`c` / `b` / `i` 清空 / 备份 / 导入数据
- 通知中心：最近 100 条扩展通知（设置 → 通知）
- 全局快捷键：扩展声明用途，用户在设置里绑定 Ctrl+字母或 F1–F12
- 扩展配置工具 `spark-extcfg`（随 `sparkapp-core` 安装）
- 多语言界面：gettext `.po` 词条（`po/`，Weblate 维护），支持任意 BCP 47 语言；跟随系统 / 手动选择（设置页持久化；`l` 临时切换不保存），见 [`docs/TRANSLATING.md`](docs/TRANSLATING.md)
- TOML 配置（`~/.config/spark-client/main.toml`）
- 服务源管理：自动从 `services.json` 同步主服务器 / 状态服务器 / 论坛服务器
  地址，支持手动覆盖（`s` 打开设置页）
- Spark ORG 设备码登录 + 独立的 Flarum 论坛账号登录（用户名 / 密码只用于换取令牌）
- 令牌保存在 `~/.config/spark-client/main.toml`（权限 `0600`）
- 扩展页面里的链接用系统浏览器打开（`xdg-open`）
- CPack 生成 `.deb` 包

> 只装 `sparkapp-core` / `sparkapp-tui` 而不装扩展时，内容页是空的；这是
> 0.6.0 的已知取舍，见 [`dev-docs/HANDOVER.md`](dev-docs/HANDOVER.md)。

## 依赖

构建时：

- CMake ≥ 3.20
- 支持 C++20 的编译器（GCC 11+ / Clang 14+）
- OpenSSL 开发头文件（`libssl-dev`）
- FTXUI：优先使用系统包（Debian 的 `libftxui-dev`）；找不到时通过
  `FetchContent` 拉取 v6.1.9。强制要求系统包：`-DSPARK_TUI_USE_SYSTEM_FTXUI=ON`。

`nlohmann/json`、`cpp-httplib` 与 `toml++` 以头文件形式放在
`third_party/`，不需要额外安装。

Debian/Ubuntu 安装构建依赖：

```bash
sudo apt install build-essential cmake libssl-dev
# 可选：使用系统 FTXUI
sudo apt install libftxui-dev
```

## 构建

Debian/Ubuntu 推荐直接使用系统 FTXUI：

```bash
sudo apt install libftxui-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DSPARK_TUI_USE_SYSTEM_FTXUI=ON
cmake --build build
```

CMake 默认也会自动检测系统 FTXUI；检测不到时才通过 FetchContent 联网拉取
v6.1.9。加 `-DSPARK_TUI_USE_SYSTEM_FTXUI=ON` 可以强制使用系统包，避免联网。

运行：

```bash
./build/spark-tui       # 只跑 TUI
./build/spark-client    # 按会话选择 TUI / GUI（Linux）
```

## 本机开发（Service-Newsite，端口 8096）

8096 是 HTTPS（自签名证书），需要 `-k`。使用 `--no-sync` 可以避免启动时
从服务源切换走本机地址：

```bash
./build/spark-tui --base-url https://127.0.0.1:8096 --insecure --no-sync
```

或使用环境变量：

```bash
SPARK_TUI_BASE_URL=https://127.0.0.1:8096 \
SPARK_TUI_INSECURE=1 \
SPARK_TUI_NO_SYNC=1 \
./build/spark-tui
```

## 配置

默认配置文件：`~/.config/spark-client/main.toml`（可用 `--config` 或
`SPARK_TUI_CONFIG` 覆盖）。TUI 与 GTK / Qt 同时运行时，保存会加锁并按字段
三方合并：另一个前端刚写入的令牌、地址或设置不会被整文件覆盖。

Windows 下使用 `%APPDATA%\spark-client\main.toml`；外部编辑器默认
`notepad`，可用 `EDITOR` / `VISUAL` 覆盖。导入 PGP 公钥需要 `gpg`
在 `PATH` 中。

```toml
[instance]
# 服务源：JSON（home_domain + services.STATUS）或纯文本裸域名
sync_url = 'https://spark-org-im.github.io/api/services.json'
# 启动时自动同步服务源
sync_on_start = true

# 手动覆盖；省略 / 留空表示自动（按优先级回退）
# main = 'https://sparkorg.dpdns.org'
# status = 'https://status.sparkorg.dpdns.org'
# forum = 'https://forum.sparkorg.dpdns.org'

# 上次成功同步的缓存，由客户端维护
auto_main = 'https://sparkorg.dpdns.org'
auto_status = 'https://status.sparkorg.dpdns.org'
auto_forum = 'https://forum.sparkorg.dpdns.org'

[ui]
language = 'zh-cn'
insecure = false
# 详情默认显示底层 JSON；false = 渲染（默认）
show_raw_details = false

[auth]
token = 'spark_…'
token_id = '12'
token_label = 'Spark ORG Android'
username = 'jianyin'

# Flarum 论坛账号：登录成功后自动写入，退出论坛登录时删除。
# 密码不会保存。
[forum]
token = 'flarum_…'
user_id = '2'
username = 'hoewllo'
display_name = 'Jianyin Li'

# 扩展管理器里停用的模块；重新启用时从这里删除。
[plugins]
disabled = ['manage-forum']

# 全局扩展快捷键（设置 → 快捷键 里绑定）。
[[shortcuts.bindings]]
id = 'shortcut:forum:new-topic'
key = 'ctrl-n'
```

扩展配置不在这个文件里：`~/.local/share/spark-client/extensions.db` 保存所有扩展
的设置，`spark-extcfg edit <id>` 可以导出为 TOML 用系统编辑器修改；扩展
数据在 `~/.local/share/spark-client/plugin-data/<id>/`，只能清空 / 备份 /
导入，不能直接编辑。

### 服务源与地址优先级

与 Android 客户端一致，三个地址分别是：

| 地址 | 默认值 | 说明 |
| --- | --- | --- |
| 同步源 | `https://spark-org-im.github.io/api/services.json` | 必填，读取主站 / 状态页 / 论坛地址 |
| 主服务器 | `https://sparkorg.dpdns.org` | 业务 API，可手动覆盖 |
| 状态服务器 | `https://status.sparkorg.dpdns.org` | 当前仅缓存 / 展示 |
| 论坛服务器 | `https://forum.sparkorg.dpdns.org` | Flarum 实例，支持匿名只读浏览 |

生效顺序：**手动覆盖 → 上次同步值 → 内置默认**。

- TUI 的「设置 → 服务源与实例地址」可以编辑四个地址并立即同步；Qt / GTK
  的设置 →「实例」也有同步源输入框和「立即同步」按钮。GUI 前端的地址
  变更在重启客户端后生效；`--no-sync` / `SPARK_TUI_NO_SYNC` 可跳过启动同步；
- 自动同步只更新 `auto_main` / `auto_status` / `auto_forum`，不会覆盖手动值；
- 自动同步时如果主服务器或论坛服务器发生变化，客户端会先用现有令牌
  探测新地址：接受则切换；被拒绝或不可达则保留旧地址，不会静默清除
  登录。需要切换时请到设置页手动确认，并先退出失效的登录；
- 状态服务器目前没有对应的 API 客户端，只做缓存和展示。
- 论坛服务器指向 Flarum 实例（`services.FORUM`）。论坛使用独立的
  Flarum 令牌，不复用 Spark ORG 的 `spark_…` 令牌；匿名即可只读浏览，
  登录后可读取账号相关内容。论坛不可达不会影响新闻 / 联系 / 平台。

按 `s` 打开设置页，选中「服务源与实例地址」后按 `Enter` 进入，
可编辑四个地址（同步源 / 主服务器 / 状态服务器 / 论坛服务器）：

- `↑` `↓` / `j` `k`：选择设置条目
- `Enter`：进入条目
- 条目内 `Tab` / `↑` `↓`：切换字段
- 条目内 `Enter`（或 `Ctrl-S`）：核对变更
- 条目内 `F5`（或 `Ctrl-R`）：立即同步服务源
- `Esc`：返回上一级；设置首页 `Esc` / `q` 关闭

按 `Enter` 后不会立即保存，而是进入「确认服务源变更」页面：

1. 逐条列出旧值 → 新值（主服务器 / 状态服务器 / 论坛服务器 / 同步源）；
2. 如果主服务器或论坛服务器发生变化，且本地已有对应令牌，自动用该令牌
   请求新地址：Spark ORG 使用 `GET /api/v2/me.json`，论坛使用
   `GET /api`；
3. 令牌可用（或本地本来没有登录）时按 `Enter` 保存并应用；
4. 令牌被拒绝时应用会被阻止，按 `O` 退出失效的登录，再按 `Enter`
   保存；保存后会直接进入登录管理，提示重新登录；
5. 新地址不可达时同样阻止应用，可修复网络后按 `r` 重新检查，或按
   `Esc` 取消且不写入任何配置。

取消（`Esc` / `q`）不会修改配置文件。

设置首页第二项「详情显示底层数据」控制详情 / 我的页面的默认视图：

- `关`（默认）：渲染为标题、日期、正文、联系方式等；
- `开`：直接显示完整 JSON；
- 详情页按 `x` 可临时切换，不改变设置项。

设置首页第三项「界面语言」在「跟随系统 → 站点可用语言 / 已安装词条语言」
之间循环，并写入 `[ui] language`。`l` 只临时切换当前运行的语言，不会写入配置。
新增语言只需在 `po/` 放入对应 `.po`（通常由 Weblate 推送），无需改代码；
翻译与 Weblate 流程见 [`docs/TRANSLATING.md`](docs/TRANSLATING.md)。

设置首页后面的条目：

- 「扩展管理」：`e` 编辑配置、`Enter` 打开扩展设置表单、`l` 登录、`c` / `b` / `i`
  清空 / 备份 / 导入扩展数据；
- 「通知」：最近 100 条扩展通知，`↑` `↓` 滚动，`c` 清空；
- 「快捷键」：为扩展声明动作绑定 Ctrl+字母或 F1–F12。

0.6.2 起配置目录从 `~/.config/spark-tui` 改为 `~/.config/spark-client`，
旧目录不会自动迁移。需要保留设置时手动移动：

```sh
mv ~/.config/spark-tui ~/.config/spark-client
```

Windows 下把 `%APPDATA%\spark-tui` 改名为 `%APPDATA%\spark-client`。

令牌只保存在本机，文件权限为 `0600`。登出（`O`）会调用
`POST /api/v2/me/tokens/{id}/revoke` 并删除本地令牌。

### 命令行 / 环境变量

| 选项 | 环境变量 | 说明 |
| --- | --- | --- |
| `-u`, `--base-url` | `SPARK_TUI_BASE_URL` | 手动主服务器（写入 `instance.main`） |
| `--sync-url` | `SPARK_TUI_SYNC_URL` | 服务源地址 |
| `--status-url` | `SPARK_TUI_STATUS_URL` | 手动状态服务器 |
| `--forum-url` | `SPARK_TUI_FORUM_URL` | 手动论坛服务器（Flarum） |
| `--no-sync` | `SPARK_TUI_NO_SYNC` | 启动时不自动同步 |
| `-l`, `--lang` | `SPARK_TUI_LANG` | `zh-cn` / `en-us` |
| `--config` | `SPARK_TUI_CONFIG` | 配置文件路径 |
| `-k`, `--insecure` | `SPARK_TUI_INSECURE` | 跳过 TLS 校验 |
| `--ui` | `SPARK_UI` | 前端：`auto` / `tui` / `gtk` / `qt`，由 `spark-client` 处理 |

### 启动入口

| 命令 | 所属包 | 行为 |
| --- | --- | --- |
| `spark-client` | `sparkapp-core` | 检测会话，`exec` 到 `spark-gtk` / `spark-qt` / `spark-tui` |
| `spark-tui` | `sparkapp-tui` | 只运行终端界面，不做任何 GUI 判断 |
| `spark-gtk` | `sparkapp-gtk` | 只运行 GTK 界面，不做任何终端判断 |
| `spark-qt` | `sparkapp-qt` | 只运行 Qt 界面；Windows 版即此前端 |
| `spark-extcfg` | `sparkapp-core` | 扩展配置（TOML + 系统编辑器）与数据（清空 / 备份 / 导入） |

`spark-client` 的判定顺序与 `--ui` / `SPARK_UI` 一致：

1. `--ui tui|gtk|qt` 或 `SPARK_UI` 显式指定；
2. 从 `.desktop` / GIO 启动 → GUI；
3. SSH 会话 → TUI；
4. stdin/stdout 是 TTY → TUI；
5. 有图形会话 → GUI（优先 `spark-gtk`，其次 `spark-qt`）；
6. 都没有 → 报错并提示安装哪个包。

前端可执行文件优先在 `spark-client` 同目录查找，其次 `PATH`。

## 快捷键

底部状态栏只显示 `? 帮助`；完整快捷键和分场景说明在帮助页（按 `?` 打开，支持上下滚动）。

| 按键 | 作用 |
| --- | --- |
| `1` / `2` | 扩展 / 我的 |
| `Tab` / `Shift-Tab` | 切换标签 |
| `↑` `↓` / `j` `k` | 选择 / 滚动 |
| `Enter` | 打开页面或条目 |
| `m` | 扩展列表：加载下一页 |
| `e` / `n` | 扩展页面：填写插件提供的表单 |
| `/` | 扩展页面有输入框时输入搜索词 |
| `o` | 在浏览器打开链接 |
| `i` | 联系详情：导入 PGP 公钥 |
| `r` | 刷新 |
| `l` | 临时切换语言（不保存） |
| `s` | 设置（服务源 / 实例地址 / 扩展管理 / 通知 / 快捷键 / 界面语言） |
| `P` | 插件动作（新闻 / 论坛管理） |
| `x` | 我的：渲染 ↔ 底层数据 |
| `L` | 登录菜单（Spark ORG 设备码 / 论坛账号） |
| `O` | 登出 |
| `?` | 帮助 |
| `Esc` | 返回 / 取消 |
| `q` | 退出确认（`y` 确认 / `n` 取消；`Ctrl-C` 立即退出） |

## 登录流程

按 `L` 打开登录菜单，可选择 Spark ORG 或论坛账号。

### Spark ORG 设备码

1. 选择「Spark ORG 账号」后，客户端调用 `POST /api/v2/auth/device/code`；
2. 终端显示 `user_code` 与 `verification_uri_complete`；
3. 在浏览器打开链接并批准（需要已登录的浏览器会话）；
4. 客户端每 5 秒轮询 `POST /api/v2/auth/device/token`；
5. 成功后保存返回的 `spark_…` 个人令牌，之后请求带
   `Authorization: Bearer spark_…`。

### 论坛账号

1. 选择「论坛账号」，输入用户名 / 邮箱和密码；
2. 客户端调用 Flarum 的 `POST /api/token`；
3. 成功后只保存返回的 Flarum 令牌，之后请求带
   `Authorization: Token <flarum-token>`；
4. 密码只用于本次换取令牌，不会写入配置；
5. 论坛令牌与 Spark ORG 令牌完全独立，退出论坛不影响主站登录。

## 管理工具

管理入口是上下文相关的，不额外占用标签页：

- 主页按 `m`：打开主页置顶管理。`Enter` / `Space` 置顶或取消，
  `J` / `K` 调整置顶顺序，`r` 刷新候选列表，`Esc` 返回主页。
  该功能使用 Spark ORG 令牌，需要 `news.edit` 权限。
- 新闻列表按 `a`：新建新闻；按 `m`：编辑底层 JSON、查看历史并回滚、删除。
  编辑内容会写入临时文件并调用 `$VISUAL` / `$EDITOR`（默认 `vi`）。
- 新闻删除、历史回滚都有二次确认。
- 论坛的操作由扩展自己描述：扩展页面里按 `e` / `n` 打开插件给的
  表单（论坛是回复 / 发新帖，正文用外部编辑器），按 `r` 刷新、`Esc`
  返回。论坛管理（置顶 / 锁定 / 隐藏 / 标签）和 JSON:API 控制台还没有
  迁进扩展，排在后续版本。

权限不足时服务端返回 403，客户端会在界面/状态栏显示错误，不会假装成功。
Flarum 2.x 的置顶 / 锁定 / 隐藏 / 重命名 / 标签通过
`PATCH /api/discussions/{id}` 修改，删除使用
`DELETE /api/discussions/{id}`，回复使用 `POST /api/posts`，
发主题使用 `POST /api/discussions`。

## CI 与发布（不需要自己的服务器）

项目是桌面 / 终端客户端，发布物是 Linux `.deb` / 独立可执行文件和 Windows `.exe`，不需要“目标服务器”做持续部署。
推荐把 **GitHub Releases 当作分发 CDN**，CI 只负责构建、测试和上传产物：

1. 在 GitHub 建一个公开仓库（例如 `Spark-Org-IM/spark-client`）；
2. 当前本地 remote 约定：
   - `origin` = GitHub SSH
   - `gitea` = 自建 Git

   ```bash
   git push origin <branch>
   ```
3. `.github/workflows/ci.yml` 在 push / PR 时只做**构建和单元测试**，方便合并前
   快速检查；打包和上传产物只在 `v*` tag 上执行：
   - Linux amd64 / arm64：`sparkapp-core`、`sparkapp-tui`、`sparkapp-gtk`、
     `sparkapp-qt` 四个 `.deb`；
   - Windows amd64 / arm64：`.zip`（静态链接 OpenSSL，单 exe 的 TUI）；
   - Windows amd64 / arm64 Qt：`spark-qt_<version>_windows-<arch>.zip`
     （exe 在根目录，Qt DLL 与插件在 `lib/`，动态链接 Qt）；
   - Debian 源码包（native）：`.dsc` + `.tar.xz` + `.changes` + `.buildinfo`；
   - GTK 前端 `spark-gtk` 在独立的 `gtk-framework` 任务里做分支 / PR 的快速
     构建检查（仅当 `src/gtk/` 存在）；tag 构建时由 Linux 任务一并编译并生成
     `sparkapp-gtk` 的 `.deb`；
   - Qt 前端同理：`qt-framework` 做分支检查，`windows-qt-amd64` /
     `windows-qt-arm64` 每次 push 都产出可下载的 Windows zip，tag 时并入
     Release。

   Release 页面按下面方式发布：

   - `spark-client_<version>_linux-amd64.tar.gz` /
     `spark-client_<version>_linux-arm64.tar.gz`：只包含该架构的 core / tui /
     gtk / qt 四个 `.deb`，以及内部 `SHA256SUMS`；
   - `spark-client_<version>_apt-repo.tar.gz`：两个架构的 `.deb`、源码包
     `.dsc` / `.tar.xz` / `.changes` / `.buildinfo`，以及 README、LICENSE、
     `SHA256SUMS`，所有文件平铺在 tar 根目录，可直接 `reprepro include`
     导入 deb 源。它只装 Debian 产物，不含 Windows 的 zip；
   - `spark-client_<version>_windows-amd64.zip` /
     `spark-client_<version>_windows-arm64.zip`（TUI）；
   - `spark-qt_<version>_windows-amd64.zip` /
     `spark-qt_<version>_windows-arm64.zip`（Qt，动态链接）。
4. 发布版本只需要推 tag：
   ```bash
   git tag v0.4.2
   git push origin v0.4.2
   ```
   同一个 workflow 会创建 GitHub Release，并附上各架构的 Debian 包 tar、
   `apt-repo` tar（含源码包）和 Windows zip。
5. 用户从 Release 页面下载后校验并安装：
   ```bash
   sha256sum -c SHA256SUMS

   # Debian / Ubuntu：解压对应架构的 tar，按需安装
   #   - core：共享库 + spark-client，不依赖 GTK
   #   - tui ：终端前端，不依赖 GTK
   #   - gtk ：GTK 前端，依赖 core + libgtk-4-1 + libadwaita-1-0
   #   - qt  ：Qt 6 前端，依赖 core + libqt6widgets6(或 t64 变体)
   tar -xzf spark-client_0.4.2_linux-amd64.tar.gz
   cd spark-client-0.4.2-linux-amd64
   sha256sum -c SHA256SUMS
   sudo apt install ./sparkapp-core_0.4.2_amd64.deb \
                    ./sparkapp-tui_0.4.2_amd64.deb
   sudo apt install ./sparkapp-core_0.4.2_amd64.deb \
                    ./sparkapp-gtk_0.4.2_amd64.deb

   # 统一入口：按会话自动启动 spark-gtk 或 spark-tui
   spark-client
   ```
   Windows 解压 `spark-client_0.4.2_windows-amd64.zip` 或
   `spark-client_0.4.2_windows-arm64.zip` 后运行 `spark-tui.exe`；
   解压 `spark-qt_0.4.2_windows-amd64.zip` / `..._windows-arm64.zip` 后运行
   根目录的 `spark-qt.exe`（依赖在 `lib/`，不要移动 exe）。

   `spark-client_0.4.2_apt-repo.tar.gz` 解压后文件平铺在当前目录，包含两个
   架构的 `.deb`、源码包和校验和，可以直接作为手动导入 deb 源的目录。

   二进制包拆分为：

   - `sparkapp-core`：共享 `libsparkapp-core.so`、配置、API 逻辑、统一入口
     `spark-client`，以及两个前端共用的桌面图标；不依赖 GTK / FTXUI；
   - `sparkapp-tui`：`spark-tui` 可执行文件，依赖 `sparkapp-core`，不依赖 GTK；
   - `sparkapp-gtk`：`spark-gtk` 可执行文件和桌面项，依赖 `sparkapp-core`、
     `libgtk-4-1`、`libadwaita-1-0`，不依赖 FTXUI；
   - `sparkapp-qt`：`spark-qt` 可执行文件和桌面项，依赖 `sparkapp-core` 和
     Qt 6 运行库（动态链接），不依赖 GTK / FTXUI。

   各包共用同一个配置目录，可以只装 TUI、只装 GTK、只装 Qt，或都装。
   默认 `.desktop` 也可以写 `spark-client`，由统一入口按会话选择前端。

   `spark-client` 只负责选择前端，不做界面：图形会话优先启动 `spark-gtk`，
   终端 / SSH 启动 `spark-tui`；如果只装了 `sparkapp-core`，它会直接提示
   缺少哪个前端（图形会话下用 zenity/kdialog 弹窗），不会静默失败。

   项目使用 Debian native 源码包（`debian/source/format` 为
   `3.0 (native)`），所以只有一个 `.tar.xz`，`debian/` 也在里面：
   ```bash
   dpkg-source -x spark-client_0.4.2.dsc
   cd spark-client-0.4.2
   dpkg-buildpackage -us -uc
   ```

   CI 生成源码包时使用 `dpkg-buildpackage -S -us -uc -d -nc`。

版本号遵循 SemVer（`MAJOR.MINOR.PATCH`，例如 `0.4.2`），不带 Debian
修订后缀；重要测试节点直接打对应 tag（如 `v0.4.2`），日常测试不推 tag，
直接使用 Actions artifact 即可。

GitHub Actions 对公开仓库的标准 Linux runner **不计分钟数**；私有仓库
免费额度是每月 2,000 分钟。当前项目一次完整构建通常几分钟，公开仓库
完全够用。

> 首次推送后如果 Release 步骤报 403，到仓库
> `Settings → Actions → General → Workflow permissions`，选择
> “Read and write permissions” 即可；workflow 本身已经声明了
> `contents: write`。

GitHub Actions 是唯一的 CI。极狐 GitLab 如果只作为国内镜像，就不要放
`.gitlab-ci.yml`，否则它的共享 runner 会重复跑同一套构建；之前已经因为
`job_execution_timeout` 失败过一次，所以仓库里不再保留 GitLab CI 配置。

自建 Gitea 只做代码托管。仓库里的 `.gitea/workflows/README.md` 会让
Gitea 忽略 `.github/workflows`，避免在没有 runner 时出现
`Waiting to run` 队列；如果仍然排队，到仓库设置关闭 Actions 单元并取消
旧任务。

> 如果以后需要 `apt upgrade` 自动更新，可以在 GitHub Pages 上放一个
> 用 `reprepro` / `aptly` 生成的静态 APT 仓库；当前阶段用 Releases +
> 手动安装 `.deb` 更简单，也不需要维护服务器。

## 版本号

根目录的 `VERSION` 是唯一版本源，格式为 SemVer：

```text
MAJOR.MINOR.PATCH
0.4.2
```

CMake 从这里生成：

- `SPARK_TUI_PROJECT_VERSION`：`0.4.2`
- `SPARK_TUI_PACKAGE_VERSION`：`0.4.2`
- 程序里的 `SPARK_TUI_VERSION`、`spark-tui --version`
- `.deb` 文件名、Linux tar / Windows zip 文件名
- Debian 源码包版本

修改版本时只改 `VERSION`，然后同步派生文件：

```bash
packaging/sync-version.sh
```

它会更新 `debian/changelog` 和 `vcpkg.json`。CI 会运行
`packaging/sync-version.sh --check`，并校验 tag 必须等于 `v${VERSION}`，
例如 `VERSION=0.4.2` 只能打 `v0.4.2`。

## 打包 .deb

只装终端前端（不需要 GTK 开发包）：

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
cd build && cpack -G DEB
```

产物：

- `sparkapp-core_<version>_<arch>.deb`
- `sparkapp-tui_<version>_<arch>.deb`

同时生成 GTK 前端包（需要 `libgtk-4-dev`、`libadwaita-1-dev`、`pkg-config`）：

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DSPARK_TUI_BUILD_GTK=ON
cmake --build build
cd build && cpack -G DEB
```

产物额外包含 `sparkapp-gtk_<version>_<arch>.deb`，依赖 `sparkapp-core`、
`libgtk-4-1` 和 `libadwaita-1-0`。

同时生成 Qt 前端包（需要 `qt6-base-dev`，Qt 6.4 及以上）：

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DSPARK_TUI_BUILD_QT=ON
cmake --build build
cd build && cpack -G DEB
```

产物额外包含 `sparkapp-qt_<version>_<arch>.deb`。Qt 必须动态链接：产物里不带
Qt 静态库，运行时用系统的 Qt 6。

安装（三个包互相独立）：

```bash
# 终端
sudo apt install ./sparkapp-core_*.deb ./sparkapp-tui_*.deb
# 图形
sudo apt install ./sparkapp-core_*.deb ./sparkapp-gtk_*.deb
# Qt 图形
sudo apt install ./sparkapp-core_*.deb ./sparkapp-qt_*.deb
# 论坛页面（可选，由插件仓库构建）
sudo apt install ./sparkapp-extension-forum_*.deb
```

插件和扩展**不在本项目里构建**。官方插件（新闻管理、论坛管理）和论坛扩展
（`sparkapp-extension-forum`）都在独立项目
[`spark-client-plugins`](https://github.com/Spark-Org-IM/spark-client-plugins) 中，
第三方插件也各自单独构建；主项目只安装 SDK 头文件并提供
`spark-plugin-abi-<N>` 虚拟包。构建方法见
[`dev-docs/PLUGINS.md`](dev-docs/PLUGINS.md#6-构建与打包)。

依赖计算：

- `sparkapp-core` 用 `dpkg-shlibdeps` 自动计算；
- `sparkapp-tui` / `sparkapp-gtk` 使用显式依赖（core + 各自的 UI 库），
  这样 TUI 不会带进 GTK、GUI 不会带进 FTXUI；
- 需要完全手写依赖时可以加 `-DSPARK_TUI_DEB_SHLIBDEPS=OFF`。

## Windows Qt 版

Windows 没有 GTK 栈，图形前端用 Qt 6（官方 MSVC 2022 构建）。CI 在
`windows-qt-amd64` / `windows-qt-arm64` 里用 `aqtinstall` 安装 Qt 6.9.3，
vcpkg 用 `*-windows-static-md`（`/MD`），然后：

```powershell
cmake -S . -B build-qt -A x64 `
  -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL `
  -DSPARK_TUI_BUILD_QT=ON -DCMAKE_PREFIX_PATH=C:/Qt/6.9.3/msvc2022_64
```

**Qt 一律动态链接**（`Qt6Core/Gui/Widgets.dll` 作为导入库），不会把 Qt 静态库
链进 exe 或 `lib/sparkqt.dll`，因此用户可以自行替换 `lib/` 下的 Qt DLL，
不构成静态链接的衍生作品。

zip 结构：

```
spark-qt.exe            # 启动器（不导入 Qt），根目录
lib/sparkqt.dll         # 真正的前端
lib/Qt6Core|Gui|Widgets.dll、插件
vcruntime140*.dll / msvcp140*.dll（和 exe 同层）
qt.conf                 # Plugins = lib/plugins
LICENSES/LGPL-3.0.txt
QT-NOTICE.md
README.md / LICENSE
```

Qt 的数据导入（`QWidget::staticMetaObject` 等）不能被 `/DELAYLOAD` 延迟，
所以 exe 只是一层不带 Qt 的启动器：它先
`SetDllDirectoryW("<exe目录>/lib")`，再 `LoadLibrary` 同目录的
`lib/sparkqt.dll` 并在同一进程里进入 `main`。`qt.conf` 把插件目录指到
`lib/plugins`。exe 与 `lib/` 必须保持在同一个解压目录里。

## 目录结构

```
.
├── CMakeLists.txt
├── src/
│   ├── api/          # Spark ORG API 客户端与模型
│   ├── forum/        # Flarum JSON:API 客户端、解析与文本渲染
│   ├── ui/           # FTXUI 界面与线程池
│   ├── gtk/          # GTK4 / libadwaita 前端
│   ├── qt/           # Qt 6 前端（Linux 可选，Windows 默认）
│   ├── config.*      # TOML 配置与令牌存储
│   ├── topbar.*      # 顶栏条目的合并、顺序与持久化
│   ├── plugin/       # 可选插件的 C ABI、SDK 与加载器
│   ├── service_source.*  # 服务源抓取 / 解析 / 地址同步
│   ├── options.*     # 命令行参数
│   ├── util.*        # UTF-8 / 换行 / URL 工具
│   └── main.cpp
├── third_party/      # httplib.h, nlohmann/json, toml++
├── docs/api-v2/      # 从站点抓取的 site/schema/openapi 配置
├── packaging/        # .desktop 与图标
└── tests/
```

`spark_core`（`api/`、`forum/`、`config.*`、`service_source.*`、`util.*`、
`worker.*`、`ui/render_detail.*`）不依赖 FTXUI，是可以被其它前端复用的
业务层。TUI 只是其中一种前端；GTK 前端 `spark-gtk` 同样直接链接
`spark_core`，不要把 API / 配置 / 服务源逻辑复制到界面层。

GTK / GNOME 前端设计、GUI/TUI 启动检测、libadwaita 主题和打包方式见
[`dev-docs/GTK.md`](dev-docs/GTK.md)；Qt 前端的目录、构建、Windows `lib/`
布局与 LGPL 合规见 [`dev-docs/QT.md`](dev-docs/QT.md)。

可选插件（新闻管理、论坛管理等）以 `sparkapp-plugin-*` 独立包安装，论坛页面
以 `sparkapp-extension-forum` 安装，运行时都由 `spark_core` 的 C ABI 动态
加载；前端包不依赖任何插件，只用 `Recommends` 提示。启停由 core 的扩展
管理器负责：TUI 在“设置 → 扩展管理”，GTK 在“设置 → 扩展”；停用后模块
不再贡献页面、动作和顶栏入口，设置与登录状态保留。TUI 中按 `P` 打开插件
动作列表，扩展页面在“扩展”标签里；GTK 在至少一个动作可用时显示“插件”页，
每个扩展页面直接成为侧栏页。插件动作和扩展入口可以固定到顶栏（设置 →
顶栏元素）。六类扩展接口（页面、顶栏、设置、通知、鉴权、服务器）见
[`dev-docs/PLUGINS.md`](dev-docs/PLUGINS.md)，顶栏配置与两端交互见
[`dev-docs/TOPBAR.md`](dev-docs/TOPBAR.md)。

## API 文档

`docs/api-v2/` 保存了本机 8096 抓取的：

- `site.json` — 站点信息与端点表
- `schema.json` — JSON Schema（机器可读）
- `openapi.json` — OpenAPI 3.1

在线文档：`/docs/api-guide.html`。
