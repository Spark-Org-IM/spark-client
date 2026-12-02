# 页面图标

这里的 `spark-*-symbolic.svg` 是 Material Design 图标（Apache-2.0），从
Spark ORG 安卓客户端 `app/src/main/res/drawable/` 的 VectorDrawable 转成 SVG，
让桌面端和安卓端的导航图标看起来是同一套。许可全文见
[`LICENSES/Apache-2.0.txt`](../../LICENSES/Apache-2.0.txt)。

| 文件 | 来源 | 用在哪 |
| --- | --- | --- |
| `spark-home-symbolic.svg` | `ic_home.xml` | 主页 |
| `spark-news-symbolic.svg` | `ic_news.xml` | 新闻 |
| `spark-contact-symbolic.svg` | `ic_contact.xml` | 联系 |
| `spark-members-symbolic.svg` | `ic_account.xml` | 成员 |
| `spark-me-symbolic.svg` | `ic_account.xml` | 我的 |
| `spark-forum-symbolic.svg` | `ic_forum.xml` | 论坛 |
| `spark-search-symbolic.svg` | `ic_search.xml` | 搜索 |
| `spark-notices-symbolic.svg` | `ic_notification.xml` | 通知 |

GTK 端把它们装进 `hicolor/scalable/actions/`；`IconFor()` 先找
`spark-<页面 id>-symbolic`，找不到（例如没装图标包）再退回系统图标主题。
图标名以 `-symbolic` 结尾，GTK 会按主题前景色重新着色，深浅色都能用。

Qt 端没有 GTK 那种自动改色，Windows 的 Qt base 也不带 qsvg 插件，所以
`render-qt-icons.py` 把同样的 SVG 渲染成白色、背景透明的 PNG 蒙版
（`src/qt/icons/*-16/22/32/48.png`），编进 `icons.qrc`；运行时用调色板
（正常 / 选中 / 禁用）给蒙版上色。改了 SVG 后重跑：

```sh
python3 packaging/icons/render-qt-icons.py
```

需要 `python3-gi` 和 `gir1.2-rsvg-2.0`。

要加新页面图标：从安卓工程对应 drawable 取 `android:pathData`，写成同样
结构的 SVG，文件名按 `spark-<页面 id>-symbolic.svg` 放进来，再在
`src/gtk/application.cpp` 的图标表里登记。
