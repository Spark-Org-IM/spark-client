# Qt 6 前端开发指南

`spark-qt` 是 `spark_core` 之上的 Qt 6 Widgets 前端。它和 `spark-gtk` 共用
同一份 core（配置、API、插件宿主、扩展视图文档），不复制业务逻辑。

```text
spark_core
   ├── spark-client  (会话检测 / 分发，仅 Unix)
   ├── spark-tui     (FTXUI)
   ├── spark-gtk     (GTK4 / libadwaita)
   └── spark-qt      (Qt 6 Widgets，Linux 可选、Windows 图形前端)
```

## 1. 目录

```text
src/qt/
├── entry.cpp           # 参数解析、QApplication、SparkQtMain / main()
├── launcher_win.cpp    # Windows 启动器：先指向 lib/ 再加载 sparkqt.dll
├── application.h/.cpp  # 主窗口、侧栏、设置/关于、插件动作、扩展设置与登录、快捷键
├── page.h              # Page 接口 + PageContext + T()/UiLanguage()
├── async.h             # PostToMainThread()（工作线程 → GUI 线程）
├── widgets.h/.cpp      # QLabel/QString 小工具、滚动区、clamp
├── extension_page.h/.cpp # ABI 2 扩展页渲染（list/detail/text/error/form）
├── plugins_page.h/.cpp # 插件动作总览（扩展声明的 action 不固定到侧栏时从这里进）
└── me_page.h/.cpp      # “我的”页面（/api/v2/me.json + 论坛账号）
```

布局与 GTK 版保持一致：顶部标题栏（标题 / 侧栏开关 / 刷新 / ☰ 菜单），左侧是
一个 `QStackedWidget`（主 `QListWidget` 和“已折叠”子列表），右侧是
`QStackedWidget` 内容区。扩展页和“我的”页各是一个 `Page`，数据在工作线程
拉取，通过 `PostToMainThread()` 回到 GUI 线程。

## 2. 构建

Linux（Ubuntu 24.04 的 Qt 6.4 即可）：

```bash
sudo apt install qt6-base-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DSPARK_TUI_BUILD_QT=ON
cmake --build build --target spark-qt
```

Windows（官方 Qt，MSVC 2022）：

```powershell
cmake -S . -B build-qt -A x64 `
  -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake `
  -DVCPKG_TARGET_TRIPLET=x64-windows-static-md `
  -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL `
  -DSPARK_TUI_BUILD_QT=ON `
  -DCMAKE_PREFIX_PATH=C:/Qt/6.9.3/msvc2022_64
cmake --build build-qt --config Release --target spark-qt
```

**Qt 一律动态链接**（LGPLv3）。`CMAKE_MSVC_RUNTIME_LIBRARY` 必须是
`MultiThreadedDLL`（`/MD`），CMake 里检测到 `/MT` 会直接报错：静态 Qt 或
静态 CRT 都会让发布包变成需要额外授权考量的组合作品。依赖用 vcpkg 的
`*-windows-static-md` triplet，保证和 `/MD` 一致。

## 3. Windows 发布包

CI 任务 `windows-qt-amd64` / `windows-qt-arm64`（`.github/workflows/ci.yml`）
用 `aqtinstall` 安装 Qt 6.9.3，构建后用 `windeployqt` 生成：

```text
spark-qt.exe            # launcher（不导入 Qt）
lib/sparkqt.dll         # 前端本体 + 全部业务代码
lib/Qt6Core|Gui|Widgets.dll、platforms/、styles/、imageformats/
qt.conf                 # [Paths] Prefix=. Plugins=lib/plugins Libraries=lib
vcruntime140*.dll / msvcp140*.dll（必须和 exe 同层）
LICENSES/LGPL-3.0.txt
QT-NOTICE.md
README.md / LICENSE
docs 里的 config.example.toml
```

ARM64 使用 `win64_msvc2022_arm64_cross_compiled`（安装目录仍是
`C:/Qt/6.9.3/msvc2022_arm64`）。这个包只含目标库、不含 `windeployqt`
等宿主工具，所以 CI 的做法是：

1. 用 x64 的 `windeployqt` 跑一遍，让它算出**需要哪些文件**；
2. 按同样的相对路径用目标安装里的文件覆盖（Qt 的 DLL 在 `bin/`，插件在
   `plugins/`），避免拿到 x64 的 DLL；
3. 逐个读 PE 头校验 machine（`0x8664` / `0xAA64`），任何不匹配直接失败；
4. C 运行库不交给 `windeployqt`，而是从 Visual Studio redist 里挑相同架构的
   `vcruntime140/msvcp140` 拷到 exe 同层。

为什么不是 `/DELAYLOAD`：MSVC 无法延迟加载 Qt 的数据导入
（`LNK1194: cannot delay-load 'Qt6Widgets.dll' due to import of data symbol
...staticMetaObject`），而任何 `connect`/`qobject_cast` 都会用到它。所以拆成
两层：

1. `spark-qt.exe` 只链 Win32，进入 `main()` 后先
   `SetDllDirectoryW("<exe目录>/lib")`；
2. `LoadLibraryW("<exe目录>/lib/sparkqt.dll")`，`GetProcAddress("SparkQtMain")`，
   在同一进程里调用；
3. `sparkqt.dll` 的 Qt 导入在加载时解析，Qt DLL 从 `lib/` 找到；插件目录由
   `qt.conf` 指向 `lib/plugins`。

`windeployqt` 以 `sparkqt.dll` 为输入运行。

C 运行库（`vcruntime140*.dll`、`msvcp140*.dll`）由 exe 和 `sparkqt.dll` 在
启动时导入，必须和 `spark-qt.exe` 同层，CI 直接把它们拷到根目录而不是
`lib/`。`lib/` 必须和 exe 保持在同一目录，用户可以替换其中的 Qt DLL
（保留 `sparkqt.dll`，见 `QT-NOTICE.md`）。

## 4. 打包

- 分支 / PR：`qt-framework` 任务只编译 `spark-qt`，快速发现 Linux 上的
  编译问题；`windows-qt-*` 每次 push 都会产出可下载的 zip artifact。
- tag：Linux 任务额外配置 `-DSPARK_TUI_BUILD_QT=ON`，CPack 生成
  `sparkapp-qt_<version>_<arch>.deb`；Windows Qt zip 与 TUI zip 一起进入
  Release。
- `debian/control` 的 `sparkapp-qt` 显式写 Qt 运行库依赖（同时接受
  `libqt6core6` 与 t64 变体），不用 shlibdeps，避免不同发行版的包名差异。

## 5. 当前边界

- 只实现 Widgets；不引入 Qt Quick / QML。
- “我的”页用 RFC 8628 设备码登录（浏览器确认），成功后写回配置；也提供
  “退出登录”。论坛账号登录仍只在扩展里做。
- 侧栏显示可见条目，折叠项收进末尾的“已折叠”行：点开后是带“返回”的
  子列表，条目执行完自动滑回主栏，行文案记住上次打开的条目，和 GTK 一致。
  窗口窄于 700 像素时侧栏自动收起，标题栏按钮可以随时打开；设置里的
  “编辑顶栏元素”可以改显隐、折叠和顺序。设置里还会列出最近通知和绑定扩展
  声明的全局快捷键。
- 设置窗口只保留一个实例，且和 GTK 的偏好设置窗口一样是非模态的；再次打开
  会聚焦已有窗口，主窗口可以继续使用。
- 扩展页渲染器只理解 `dev-docs/PLUGINS.md` 里的视图文档，新扩展不需要写
  Qt 代码。
- 扩展声明的页和动作同样由插件宿主提供：有可用动作时多一个“插件”页，
  动作默认不进侧栏，可以在顶栏设置里固定；侧栏可以用标题栏按钮收起。
  ☰ 菜单里的“刷新”和标题栏按钮等价。
