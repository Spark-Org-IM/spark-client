# 多后端与扩展化重构方案（spark-gtk / spark-qt）

状态：草案
目标版本：0.5.0
最后更新：2026-11-29

> 当前 `VERSION` 是 `0.4.2`，`0.4.x` 已经发布，所以本轮目标定为 `0.5.0`。
> 阶段 1 开始时执行：
>
> ```bash
> echo 0.5.0 > VERSION
> packaging/sync-version.sh
> ```
>
> `packaging/sync-version.sh` 会同步 `debian/changelog` 和 `vcpkg.json`。

## 1. 背景与现状核对

### 1.1 草案假设与仓库实际

| 草案中的说法 | 仓库实际（2026-11-29） | 处理 |
| --- | --- | --- |
| core 在 `src/core` | 不存在 `src/core`；core 源文件在 `src/` 根，include 根就是 `src`（`src/util.cpp`、`src/api/`、`src/forum/`、`src/plugin/` 等） | 本轮不强制搬目录，避免 30+ 文件的 include 与 CMake churn；`src/core` 只作为以后的可选项 |
| core 混入 ftxui 渲染 | 只有 `src/ui/app.cpp`、`src/ui/app.h` 含 `ftxui`；`spark_core` 的 `target_link_libraries` 没有 ftxui | 阶段 0 只加防回归，不做文件搬迁 |
| 把 `src/forum/render.*` 移到 `src/tui` | 纯逻辑，不含 ftxui；被 `src/ui/app.cpp` 和 `tests/test_core.cpp` 使用 | 不搬；阶段 5 随 forum 一起进扩展 |
| 把 `src/ui/render_detail.*` 移到 `src/tui` | 纯逻辑，不含 ftxui，只被 TUI 使用 | 可选，收益低；本轮不搬 |
| 把 `src/topbar.*` 移到 `src/tui` | `src/config.h` 直接 `#include "topbar.h"`，`Config::topBar` 依赖它 | **不能搬**，留在 core |
| `spark-gui` 是元包 | 实际是 GTK4/libadwaita 可执行文件；CMake target、desktop、deb 都叫 `spark-gui` | 阶段 1 重命名为 `spark-gtk` |
| 调度器用 `--gui=qt\|gtk\|auto` | 实际是 `spark-client --ui auto\|tui\|gtk`，环境变量 `SPARK_UI`；且只在 `UNIX AND NOT APPLE` 构建 | 阶段 2 扩展 `--ui`，不新增 `--gui` |
| 插件 ABI 含 ftxui | `src/plugin/api.h` 是纯 C，只传 UTF-8 JSON 字符串；`sdk.h` 也不含 ftxui | 待决问题 1 已有答案；阶段 5 只需追加通用请求与页面字段 |
| 需要移除 macOS 预留 | 只有 `if(UNIX AND NOT APPLE)` 判断，CI 无 macOS，也没有 macOS 包 | 无动作 |
| 需要移除 `spark-wx` | 仓库没有 `spark-wx` | 无动作 |
| 目标版本 0.4.0 | `VERSION` = `0.4.2`，0.4.x 已发布；现有 `build/` 里的二进制还是 0.2.1，已过期 | 目标改 `0.5.0`；验收一律用全新 build 目录 |

### 1.2 现状结论

1. **core 实际上已经无 UI 依赖**：`spark_core` 不链接 ftxui，ftxui 只出现在 TUI 前端 `src/ui/app.*`。原 PR 1a 的“剥离渲染”在本仓库已经是事实，剩下的是把事实固化成 CI 约束。
2. **真正的耦合不是 ftxui，而是 forum**：Flarum 协议、模型、登录、管理、页面同时编进 `spark_core`、TUI 和 GTK。`src/config.*` 保存论坛地址和令牌，`src/plugin/host.*` 持有 `ForumClient*`，插件 ABI 里还有专门的 `forum_request`。
3. **插件系统目前只能贡献“动作”**（`actions_json` / `run_json`），不能贡献页面。要把 forum 变成扩展，必须先补“页面/视图”能力。
4. **调度器只在 Unix 构建**：Windows 没有 `spark-client`，Windows 用户直接运行 `spark-tui.exe`；引入 Qt 后，Windows 直接运行 `spark-qt.exe`。
5. **GTK 前端是独立可执行文件**，不是元包；元包 `sparkapp-gui` 目前不存在。

## 2. 目标

1. `spark_core` 保持无 UI、无 ftxui，可被 GTK、Qt 和 TUI 同时链接。
2. `sparkapp-gui` 退为元包，`spark-gui` 二进制改名为 `spark-gtk`；启动器仍是 `spark-client`。
3. 新增 `spark-qt` 原生后端，覆盖 Windows + Linux，不设适配层。
4. 新增可选的 `spark-gnome-tray`，只服务 `spark-qt` 在 GNOME 下的托盘场景。
5. **forum 从 core 解耦为扩展**：core 只保留论坛地址和令牌，Flarum 协议、模型、页面全部进 `extensions/forum`。
6. **长期把内容页都扩展化**：news、contacts、platforms、home 逐个变成扩展；`me`、登录、设置、插件管理因为涉及凭据，留在 core。
7. 不提供 macOS；不保留 `spark-wx`；不设 `spark-qt-platform` 适配层。
8. 0.5.0 只要求完成目标 1–5；阶段 5 只做 5.1–5.6，5.7 的其余功能扩展化是后续版本路线。

## 3. 目标包结构

### 3.1 源码与产物

| 现状源码 | 目标源码 | CMake target | 产物 | DEB 包 | 组件 |
| --- | --- | --- | --- | --- | --- |
| `src/*.cpp`、`src/api`、`src/plugin`、`src/platform`、`src/topbar.*` | 同左（暂不搬 `src/core`） | `spark_core` | `libsparkapp-core.so` | `sparkapp-core` | `core` |
| `src/entry` | 同左 | `spark-client` | `spark-client` | `sparkapp-core` | `core` |
| `src/main.cpp`、`src/ui` | 同左 | `spark-tui` | `spark-tui` | `sparkapp-tui` | `tui` |
| — | `src/gui-core`（按需） | `spark-gui-core` | `libsparkapp-gui-core.so` | `sparkapp-gui-core` | `gui-core` |
| `src/gtk` | 同左 | `spark-gtk` | `spark-gtk` | `sparkapp-gtk` | `gtk` |
| — | `src/qt` | `spark-qt` | `spark-qt` | `sparkapp-qt` | `qt` |
| — | `src/gnome-tray` | `spark-gnome-tray` | `spark-gnome-tray` | `sparkapp-gnome-tray` | `gnome-tray` |
| `src/forum` | `extensions/forum` | `spark-extension-forum` | `libsparkapp-extension-forum.so` | `sparkapp-extension-forum` | `forum` |
| 无源码 | — | 元包 | — | `sparkapp-gui` | `gui` |

> CMake target 保持下划线风格（`spark_core`、`spark-tui`），与现有工程一致；只有可执行文件产物用连字符。

> 后续 news / contacts / platforms / home 按同一模式增加 `extensions/<name>`、`sparkapp-extension-<name>` 和对应组件，见 5.7。

### 3.2 依赖关系

```text
spark_core
├── spark-tui
├── spark-gtk
├── spark-qt
│    └── (dlopen，无链接依赖) spark-extension-forum
└── (dlopen，无链接依赖) spark-extension-news / ...

sparkapp-gui (元包)
├── Depends: sparkapp-core
├── Recommends: sparkapp-qt | sparkapp-gtk
└── Recommends: sparkapp-extension-forum
```

扩展和插件一样是同进程原生共享库，通过 `src/plugin/api.h` 的 C ABI 加载；**不链接 `libsparkapp-core.so` 的 C++ 符号**，避免跨编译器/标准库的 ABI 问题。

## 4. 阶段计划

建议顺序：**阶段 0 → 1 → 2 → 3（按需）→ 4 → 5**。阶段 5 可以在阶段 0 之后并行启动。

---

### 阶段 0（原 PR 1a）：把“core 无 UI”从事实变成约束

**现状**：`grep -R "ftxui" src/` 只命中 `src/ui/app.cpp`、`src/ui/app.h`；`spark_core` 没有链接 ftxui。不需要移动任何文件。

**文件级改动**

| 文件 | 改动 |
| --- | --- |
| `.github/workflows/ci.yml` | 在 Configure 之后、Build 之前增加 `Guard core against UI toolkits` 步骤 |
| `CMakeLists.txt` | 不改；`SPARK_CORE_SOURCES` 保持现状 |
| `src/forum/render.*` | 不动；阶段 5 随 forum 进扩展 |
| `src/ui/render_detail.*` | 不动；只被 TUI 使用 |
| `src/topbar.*` | 不动；`config.h` 依赖它 |
| `tests/test_core.cpp` | 不动；阶段 5 再把 forum 相关用例迁走 |

CI 步骤：

```yaml
      - name: Guard core against UI toolkits
        run: |
          set -eu
          leaked="$(grep -RIl 'ftxui' src --include='*.cpp' --include='*.h' \
            | grep -vE '^src/(ui|tui)/' || true)"
          if [ -n "$leaked" ]; then
            echo "ftxui leaked outside the TUI frontend:" >&2
            echo "$leaked" >&2
            exit 1
          fi
```

**验收**

```bash
# 只允许 TUI 目录出现 ftxui
test -z "$(grep -R "ftxui" src --include=*.cpp --include=*.h \
  | grep -vE '^src/(ui|tui)/')"

cmake -S . -B build-check -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-check --target spark_core spark-tui spark-tui-tests
ctest --test-dir build-check --output-on-failure
```

> 说明：`build/` 是旧产物（`spark-tui 0.2.1`），不要拿它做验收。

---

### 阶段 1（原 PR 1b）：`spark-gui` → `spark-gtk`

**文件级改动**

| 文件 | 改动 |
| --- | --- |
| `VERSION` | `0.4.2` → `0.5.0` |
| `debian/changelog`、`vcpkg.json` | 由 `packaging/sync-version.sh` 生成/同步 |
| `CMakeLists.txt` | target、install 组件、desktop 文件名、CPack 组件与变量全部 `gui` → `gtk` |
| `packaging/spark-gui.desktop` | `git mv` 为 `packaging/spark-gtk.desktop`；`Exec=spark-gtk %U`；`Keywords` 去掉重复的 `gui` |
| `debian/sparkapp-gui.install` | `git mv` 为 `debian/sparkapp-gtk.install`；内容改为 `usr/bin/spark-gtk`、`usr/share/applications/spark-gtk.desktop` |
| `debian/control` | `Package: sparkapp-gui` → `sparkapp-gtk`；描述改为 GTK 后端；增加 `Replaces` / `Breaks` |
| `packaging/build-source.sh` | 清理路径 `debian/sparkapp-gui` → `debian/sparkapp-gtk` |
| `.gitignore` | `debian/sparkapp-gui/` → `debian/sparkapp-gtk/` |
| `src/entry/main.cpp` | `kGuiName = "spark-gtk"`；usage、错误文案同步 |
| `src/gtk/main.cpp` | `--version` 输出改为 `spark-gtk <version>` |
| `src/main.cpp` | `"GTK 前端请运行 spark-gtk 或 spark-client"` |
| `.github/workflows/ci.yml` | `--target spark-gui` → `spark-gtk`；注释与 job 名同步 |
| `README.md`、`dev-docs/GTK.md`、`dev-docs/PLUGINS.md` | 命令、包名、二进制名同步；旧 CHANGELOG 条目不改 |

CMake 关键片段：

```cmake
add_executable(spark-gtk
  src/gtk/main.cpp
  src/gtk/application.cpp
  src/gtk/widgets.cpp
  src/gtk/detail.cpp
  src/gtk/pages/home_page.cpp
  src/gtk/pages/list_page.cpp
  src/gtk/pages/forum_page.cpp
  src/gtk/pages/me_page.cpp
  src/gtk/pages/plugins_page.cpp
)
target_link_libraries(spark-gtk PRIVATE
  spark_core
  PkgConfig::GTK4
  PkgConfig::ADWAITA
)
target_compile_definitions(spark-gtk PRIVATE
  SPARK_TUI_VERSION="${PROJECT_VERSION}"
)
target_compile_options(spark-gtk PRIVATE ${SPARK_TUI_WARNING_FLAGS})

install(TARGETS spark-gtk
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT gtk)
install(FILES packaging/spark-gtk.desktop
        DESTINATION "${CMAKE_INSTALL_DATADIR}/applications"
        COMPONENT gtk)
```

CPack 变量：

```cmake
set(_spark_tui_components core tui)
if(SPARK_TUI_BUILD_GTK)
  list(APPEND _spark_tui_components gtk)
endif()

set(CPACK_COMPONENT_GTK_DESCRIPTION "...")
set(CPACK_DEBIAN_GTK_PACKAGE_NAME   "sparkapp-gtk")
set(CPACK_DEBIAN_GTK_PACKAGE_SOURCE "spark-client")
set(CPACK_DEBIAN_GTK_PACKAGE_SHLIBDEPS OFF)
set(CPACK_DEBIAN_GTK_PACKAGE_DEPENDS
    "sparkapp-core (= ${CPACK_PACKAGE_VERSION}), libgtk-4-1, libadwaita-1-0, libc6, libstdc++6")
```

`debian/control` 增加升级关系，避免旧包残留：

```text
Package: sparkapp-gtk
Architecture: any
Section: utils
Depends: sparkapp-core (= ${binary:Version}), ${shlibs:Depends}, ${misc:Depends}
Replaces: sparkapp-gui (<< 0.5.0)
Breaks: sparkapp-gui (<< 0.5.0)
Description: Spark ORG GTK client
 ...
```

`spark-client` 的兼容：`--ui gtk` 继续可用，它只是用户可见的模式名，不必改成 `--ui spark-gtk`。

> CPack 生成的 deb 不读 `debian/control`。如果 CPack 包也要带 `Replaces` / `Breaks`，用
> `CPACK_DEBIAN_GTK_PACKAGE_CONTROL_EXTRA` 指向一个 `packaging/deb/sparkapp-gtk.control`
> 片段；否则 0.5.0 的 CPack 包和旧 `sparkapp-gui` 会并存（不冲突，但会留下旧二进制）。

**验收**

```bash
cmake -S . -B build-gtk -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DSPARK_TUI_BUILD_GTK=ON
cmake --build build-gtk --target spark-gtk
./build-gtk/spark-gtk --version          # 输出 spark-gtk 0.5.0

cd build-gtk && cpack -G DEB && cd ..
dpkg-deb -c build-gtk/sparkapp-gtk_*.deb | grep -E 'spark-gtk|spark-gtk.desktop'
dpkg-deb -f build-gtk/sparkapp-gtk_*.deb Package Depends Replaces Breaks

# 调度器参数解析（实际 exec 需要图形会话手工验证）
./build-gtk/spark-client --ui gtk --version
```

---

### 阶段 2（原 PR 2）：新增 `spark-qt` 原生后端

**命名**：沿用现有 `SPARK_TUI_*` 前缀，使用 `SPARK_TUI_BUILD_QT`；不引入孤立的 `SPARK_BUILD_QT`。

**文件级改动**

| 文件 | 改动 |
| --- | --- |
| `CMakeLists.txt` | 新增 `option(SPARK_TUI_BUILD_QT ...)`；`find_package(Qt6 ...)`；`spark-qt` target；`install` 到 `qt` 组件 |
| `src/qt/main.cpp` | 新建；解析 `Options`/`Config`，设置 Linux 平台环境变量，启动 `QApplication` |
| `src/qt/application.h/.cpp` | 新建；最小 `QMainWindow`，标题 `Spark ORG`，窗口大小 1100×760，与 GTK 对齐 |
| `src/qt/platform.h` | 新建；封装 Linux 环境变量，Windows 不写分支 |
| `packaging/spark-qt.desktop` | 新建；`Exec=spark-qt %U`，`Icon=spark-tui` |
| `debian/sparkapp-qt.install` | 新建；`usr/bin/spark-qt`、`usr/share/applications/spark-qt.desktop` |
| `debian/control` | `Build-Depends` 增加 `qt6-base-dev`（Linux 打包时） |
| `src/platform/session.h/.cpp` | `UiMode` 增加 `Qt` 和 `Gui`；`ParseUiMode("qt")`；`DetectUiMode` 图形会话返回 `Gui` |
| `src/entry/main.cpp` | 增加 `spark-qt` 查找；`--ui qt`；`Gui` 下 Qt 优先、GTK 次之 |
| `src/options.h/.cpp` | `--ui` 注释与 usage 改为 `auto \| tui \| gtk \| qt` |
| `src/main.cpp` | `--ui qt\|gtk` 都提示改用对应前端或 `spark-client` |
| `vcpkg.json` | Windows 增加 `qtbase`（待决问题 4） |
| `.github/workflows/ci.yml` | 新增 `qt` 任务（Linux 编译 + Windows 编译/打包） |

CMake：

```cmake
option(SPARK_TUI_BUILD_QT "Build the Qt6 frontend" OFF)
if(SPARK_TUI_BUILD_QT)
  find_package(Qt6 REQUIRED COMPONENTS Widgets)
  add_executable(spark-qt
    src/qt/main.cpp
    src/qt/application.cpp
  )
  target_link_libraries(spark-qt PRIVATE spark_core Qt6::Widgets)
  target_compile_definitions(spark-qt PRIVATE
    SPARK_TUI_VERSION="${PROJECT_VERSION}")
  target_compile_options(spark-qt PRIVATE ${SPARK_TUI_WARNING_FLAGS})

  install(TARGETS spark-qt
          RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT qt)
  install(FILES packaging/spark-qt.desktop
          DESTINATION "${CMAKE_INSTALL_DATADIR}/applications"
          COMPONENT qt)
endif()
```

Linux 平台环境变量，必须在 `QApplication` 构造前设置，且不覆盖用户显式配置：

```cpp
#ifdef Q_OS_LINUX
if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM"))
  qputenv("QT_QPA_PLATFORM", "wayland;xcb");
if (!qEnvironmentVariableIsSet("QT_IM_MODULES"))
  qputenv("QT_IM_MODULES", "wayland;ibus");
if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORMTHEME"))
  qputenv("QT_QPA_PLATFORMTHEME", "xdgdesktopportal");
#endif
```

Windows：不写平台分支；默认 windows QPA，Qt Widgets 用 raster 后端，不依赖 D3D11/RHI。部署时用 `windeployqt`；如果以后引入 Qt Quick，再把 `opengl32sw.dll` 作为软件 GL 回退一起带上。

调度器改造：

```cpp
constexpr const char* kQtName  = "spark-qt";
constexpr const char* kGtkName = "spark-gtk";
constexpr const char* kTuiName = "spark-tui";

// 显式选择：失败就报错，不静默回退。
if (requested == spark::UiMode::Qt) { /* 只找 spark-qt */ }
if (requested == spark::UiMode::Gtk) { /* 只找 spark-gtk */ }

// 自动 / 图形会话：Qt 优先，GTK 次之。
if (detected == spark::UiMode::Gui) {
  if (!qt.empty()) return RunFrontend(qt, argc, argv);
  if (!gtk.empty()) return RunFrontend(gtk, argc, argv);
  if (!tui.empty() && terminal) return RunFrontend(tui, argc, argv);
  ShowError("未找到 spark-qt 或 spark-gtk：请安装 sparkapp-qt / sparkapp-gtk。",
            graphical);
  return 1;
}
```

`DetectUiMode` 的变化：

- `.desktop` / GIO 启动、有图形会话 → `UiMode::Gui`
- `--ui gtk` / `SPARK_UI=gtk` → `UiMode::Gtk`（强制 GTK）
- `--ui qt` / `SPARK_UI=qt` → `UiMode::Qt`（强制 Qt）
- `--ui gui` → `UiMode::Gui`（任一 GUI；旧版本里 `gui` 等同 `gtk`，0.5.0 起语义放宽）

Qt 的 CPack 变量：

```cmake
set(CPACK_DEBIAN_QT_PACKAGE_NAME   "sparkapp-qt")
set(CPACK_DEBIAN_QT_PACKAGE_SOURCE "spark-client")
set(CPACK_DEBIAN_QT_PACKAGE_DEPENDS
    "sparkapp-core (= ${CPACK_PACKAGE_VERSION}), libc6, libstdc++6,
     libqt6core6, libqt6gui6, libqt6widgets6, qt6-qpa-plugins")
# 包名以发行版为准：Debian/Ubuntu 上是 qt6-wayland；没有它时自动回退 xcb。
set(CPACK_DEBIAN_QT_PACKAGE_RECOMMENDS "qt6-wayland, sparkapp-gnome-tray")
```

**验收**

```bash
cmake -S . -B build-qt -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DSPARK_TUI_BUILD_QT=ON
cmake --build build-qt --target spark-qt spark-client
./build-qt/spark-qt --version

# Wayland 会话
QT_LOGGING_RULES="qt.qpa.*=true" ./build-qt/spark-qt 2>&1 | grep -i platform

# X11 回退
QT_QPA_PLATFORM=xcb ./build-qt/spark-qt

# 调度器参数解析（实际 exec 需要图形会话手工验证）
./build-qt/spark-client --ui qt --version
./build-qt/spark-client --ui gui --version
```

Windows 验收在 CI 的 `windows` 任务里加一步：

```powershell
build\Release\spark-qt.exe --version
windeployqt --release --no-translations build\Release\spark-qt.exe
Test-Path build\Release\opengl32sw.dll
```

---

### 阶段 3（原 PR 3）：`spark-gui-core`（按需，不建空包）

**现状**：GTK 直接链接 `spark_core`，没有独立的 GUI 共享层。`src/gtk/page.h` 里的 `PageContext` 是 GTK 私有结构。

**建议**：0.5.0 **不创建** `spark-gui-core`。空 INTERFACE 库 + 空 deb 只会增加包数量，没有收益。

**触发条件**（满足任一再做）：

1. Qt 和 GTK 需要同一份非平凡代码，例如扩展视图渲染、详情格式化、登录流程、文件对话框。
2. 需要把 `PageContext` 这类前端上下文抽成与工具包无关的接口。

**若触发，文件级改动**

```text
src/gui-core/include/spark/gui/detail_model.h
src/gui-core/include/spark/gui/extension_view.h
src/gui-core/detail_model.cpp
src/gui-core/extension_view.cpp
```

```cmake
add_library(spark-gui-core STATIC
  src/gui-core/detail_model.cpp
  src/gui-core/extension_view.cpp)
set_target_properties(spark-gui-core PROPERTIES
  OUTPUT_NAME sparkapp-gui-core)
target_link_libraries(spark-gui-core PUBLIC spark_core)
target_include_directories(spark-gui-core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src/gui-core/include")
```

只有 `src/gui-core` 里出现第一个真实实现时才增加 `sparkapp-gui-core` 包；否则不发布。

**验收**

```bash
cmake --build build-qt --target spark-gui-core
nm -C build-qt/libsparkapp-gui-core.a | head
```

---

### 阶段 4（原 PR 4）：元包 + `spark-gnome-tray`

#### 4.1 元包 `sparkapp-gui`

CPack 不适合生成空包，用 `packaging/metapackage/` + `dpkg-deb`。

| 文件 | 改动 |
| --- | --- |
| `packaging/metapackage/DEBIAN/control.in` | 新建；`Package: sparkapp-gui`、`Architecture: all`、`Depends`、`Recommends` |
| `packaging/metapackage/usr/share/applications/spark-client.desktop` | 新建；唯一可见入口，`Exec=spark-client` |
| `packaging/build-metapackage.sh` | 新建；替换 `@VERSION@` 后 `dpkg-deb --build --root-owner-group` |
| `packaging/spark-tui.desktop` | 增加 `NoDisplay=true` |
| `packaging/spark-gtk.desktop` | 增加 `NoDisplay=true` |
| `packaging/spark-qt.desktop` | 增加 `NoDisplay=true` |
| `packaging/sync-version.sh` | 同步 `control.in` 里的版本 |
| `.github/workflows/ci.yml` | tag 构建时调用 `packaging/build-metapackage.sh` |

`control.in`：

```text
Package: sparkapp-gui
Version: @VERSION@
Architecture: all
Maintainer: Jianyin Li <jianyin@sparkorg.dpdns.org>
Section: utils
Priority: optional
Depends: sparkapp-core (= @VERSION@)
Recommends: sparkapp-qt | sparkapp-gtk, sparkapp-extension-forum
Description: Spark ORG desktop client (metapackage)
 Installs the visible launcher and recommends one graphical backend.
```

> 如果阶段 3 真的创建了 `sparkapp-gui-core`，`Depends` 再加 `sparkapp-gui-core (= @VERSION@)`。

> 取舍：把 `spark-tui.desktop` 也设成 `NoDisplay=true` 后，只安装 `sparkapp-tui`（不装元包）的用户没有菜单入口，只能从终端运行。如果希望保留 TUI 入口，就不给 `spark-tui.desktop` 加 `NoDisplay`；此时菜单里会同时出现 “Spark ORG” 和终端版两个入口。

> 元包只由 `packaging/build-metapackage.sh` 生成，**不要**再往 `debian/control` 加 `sparkapp-gui` stanza，否则 `dpkg-buildpackage` 会重复产出同名包。同名包从 0.4.x 的 `Architecture: any` 变成 0.5.0 的 `all`，dpkg 可以处理；如果担心 multiarch，改用新包名 `sparkapp-desktop` 并在 control 里 `Provides/Replaces: sparkapp-gui`。

`packaging/build-metapackage.sh`：

```bash
#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
version="${1:-$(head -n 1 "$root/VERSION" | tr -d '[:space:]')}"
stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
mkdir -p "$stage/DEBIAN" \
         "$stage/usr/share/applications"
sed "s/@VERSION@/${version}/g" \
  "$root/packaging/metapackage/DEBIAN/control.in" > "$stage/DEBIAN/control"
install -m 0644 "$root/packaging/metapackage/usr/share/applications/spark-client.desktop" \
  "$stage/usr/share/applications/spark-client.desktop"
mkdir -p "$root/build"
dpkg-deb --build --root-owner-group "$stage" \
  "$root/build/sparkapp-gui_${version}_all.deb"
```

#### 4.2 `spark-gnome-tray`

GNOME 的 AppIndicator 只支持 GTK3，所以托盘是独立小进程，不链接 GTK4/Qt。

| 文件 | 改动 |
| --- | --- |
| `src/gnome-tray/main.c` | 新建；GTK3 + `libayatana-appindicator3`，注册 SNI |
| `CMakeLists.txt` | `option(SPARK_TUI_BUILD_GNOME_TRAY ...)`；`pkg_check_modules(APPINDICATOR ...)`；`spark-gnome-tray` target |
| `src/qt/dbus.h/.cpp` | 新建；导出 `org.sparkorg.Spark1`（`Activate`、`OpenForum`、`Quit`） |
| `src/qt/application.cpp` | GNOME 下尝试启动 `spark-gnome-tray`；失败只记日志 |
| `packaging/spark-gnome-tray.desktop` | 可选；如果用 autostart 方案则放 `/etc/xdg/autostart/` |
| `debian/sparkapp-gnome-tray.install` | 新建 |
| `debian/control` | `Build-Depends` 增加 `libgtk-3-dev`、`libayatana-appindicator3-dev` |

CMake：

```cmake
option(SPARK_TUI_BUILD_GNOME_TRAY "Build the GNOME tray helper" OFF)
if(SPARK_TUI_BUILD_GNOME_TRAY)
  if(NOT UNIX OR APPLE)
    message(FATAL_ERROR "spark-gnome-tray is Linux only")
  endif()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(APPINDICATOR REQUIRED IMPORTED_TARGET
    ayatana-appindicator3-0.1)
  pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0)

  add_executable(spark-gnome-tray src/gnome-tray/main.c)
  target_link_libraries(spark-gnome-tray PRIVATE
    PkgConfig::APPINDICATOR PkgConfig::GTK3)
  install(TARGETS spark-gnome-tray
          RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT gnome-tray)
endif()
```

D-Bus 约定：

- Qt 端注册 `org.sparkorg.Spark`，对象 `/org/sparkorg/Spark`，接口 `org.sparkorg.Spark1`。
- 托盘端只做 SNI 菜单和转发，不加载业务逻辑。
- GNOME 45+ 需要 `gnome-shell-extension-appindicator`；没有扩展就没有托盘，这是环境限制，不是程序错误。

**验收**

```bash
cmake -S . -B build-tray -G Ninja \
  -DSPARK_TUI_BUILD_QT=ON -DSPARK_TUI_BUILD_GNOME_TRAY=ON
cmake --build build-tray --target spark-qt spark-gnome-tray
./build-tray/spark-gnome-tray &
busctl --user list | grep -i StatusNotifierItem
gdbus call --session \
  --dest org.sparkorg.Spark \
  --object-path /org/sparkorg/Spark \
  --method org.sparkorg.Spark1.Activate

packaging/build-metapackage.sh 0.5.0
dpkg-deb -f build/sparkapp-gui_0.5.0_all.deb Depends Recommends
```

---

### 阶段 5（新增）：forum 解耦为扩展

这是本轮最大的一块，拆成 5.1–5.7；0.5.0 做到 5.6。

> **0.5.0 落地状态**
>
> - 5.1–5.4、5.6 已完成：论坛扩展是独立仓库
>   [`spark-client-plugins`](https://github.com/Spark-Org-IM/spark-client-plugins)
>   里的 `plugins/forum`，打包成 `sparkapp-extension-forum`，通过 ABI 2
>   加载，不链接 `spark_core`。本仓库不再包含 `extensions/`。
> - 5.5 的视图渲染器完成：TUI 的“扩展”标签
>   （`src/ui/extension_view.*`）和 GTK 的每页一个
>   `src/gtk/extension_page.*` 都只认 `list / detail / text / error` 加
>   附带表单。
> - ABI 2 补齐了扩展需要的六类接口：页面内容、顶栏、设置项、通知、鉴权、
>   服务器配置（复用已有服务器 / 自定义 / 不用服务器）。设置项和登录在
>   0.5.0 只有宿主接口与持久化，前端入口排在 0.5.x。
> - core 提供扩展管理器（`PluginHost::Entries()` / `SetEnabled()`）：启停
>   写入 `[plugins] disabled`，停用的模块不再贡献页面 / 动作 / 顶栏，但
>   设置和登录状态保留。TUI 立即生效，GTK 重启后生效。
> - 0.6.0 删除内置内容页：主页 / 新闻 / 联系 / 平台 / 搜索全部由
>   `spark-client-plugins` 的官方扩展提供，客户端只保留“扩展 / 我的”。
>   没装扩展时内容页为空的取舍记录在
>   [`HANDOVER.md`](HANDOVER.md)。
> - 论坛**登录**仍留在 core（`src/forum/auth.*`）：令牌不能跨插件 ABI
>   传递，前端签名流程因此没有搬。管理菜单（置顶 / 锁定 / 隐藏 / 标签）
>   和 JSON:API 控制台没有迁进扩展，排在 0.5.x / 0.6。
> - `src/forum` 现在只剩 `auth.h/.cpp`；`ForumClient`、Flarum 模型和
>   渲染已全部移出，`spark_core` 不再导出这些符号。

#### 5.1 边界

**留在 core**：

- `Config`：论坛地址（`forumOverride` / `autoForum` / `EffectiveForum()`）和论坛令牌（`ForumAccount`）。
- 通用 HTTP 传输、JSON、i18n、Worker、插件加载器、服务源同步。
- `me`、登录、设置、插件管理页面（涉及凭据）。

**移到扩展**：

- Flarum 协议：`ForumClient` 的全部端点、登录、管理、`RawRequest`。
- Flarum JSON:API 模型：`ForumTag`、`ForumUser`、`ForumDiscussion`、`ForumPost`、`ForumThread`、`ForumPage`、`ForumAuth`。
- 论坛页面：TUI 的论坛标签/详情/管理/API 控制台，GTK 的 `forum_page`、`detail` 里的论坛分支。

**关键约束**：扩展只能通过 C ABI 拿数据，不能链接 `libsparkapp-core.so` 的 C++ 符号，也不能读配置文件里的令牌。令牌由 core 代理请求。

#### 5.2 插件 ABI v2（append-only）

> **实现补充（0.5.0）**：最终落地的 ABI 2 除了 `pages_json` / `view_json` /
> `submit_json`，还追加了扩展需要的接口。宿主侧：`notify`、
> `auth_status` / `auth_login` / `auth_logout`、`plugin_settings` /
> `plugin_settings_save`；插件侧：`topbar_json`、`settings_schema_json`、
> `server_json`。每一项都按 `struct_size` 单独探测，说明见
> [`PLUGINS.md`](PLUGINS.md) 2.1。

当前 ABI 检查是精确相等：

```cpp
api->struct_size < sizeof(spark_plugin_api) || api->abi_version != SPARK_PLUGIN_ABI_VERSION
```

直接加字段会让所有已发布的 ABI 1 插件失效。必须同时改宿主兼容策略。

`src/plugin/api.h`：

```c
#define SPARK_PLUGIN_ABI_VERSION 2u

typedef struct spark_host_api {
  /* ABI 1 字段保持不变 */
  ...
  /* ABI 2 追加；旧插件通过 struct_size 判断是否存在 */
  char* (*request)(void* userdata, const char* service,
                   const char* method, const char* path,
                   const char* body_json);
} spark_host_api;

typedef struct spark_plugin_api {
  /* ABI 1 字段保持不变 */
  ...
  /* ABI 2 追加 */
  char* (*pages_json)(spark_plugin* plugin);
  char* (*view_json)(spark_plugin* plugin, const char* page,
                     const char* params_json);
} spark_plugin_api;
```

`src/plugin/host.cpp` 的加载逻辑：

```cpp
// 先按 2 握手，失败再按 1 握手。
const spark_plugin_api* api = entry(2);
if (api == nullptr) api = entry(1);
if (api == nullptr) { /* 跳过 */ }

// 只要求 ABI 1 的最小布局，允许旧插件 struct_size 较小。
constexpr std::size_t kApiV1Size = offsetof(spark_plugin_api, free_string)
                                 + sizeof(api->free_string);
if (api->struct_size < kApiV1Size || api->abi_version > 2) { /* 跳过 */ }

const bool has_views = api->struct_size >= sizeof(spark_plugin_api);
```

`src/plugin/sdk.h`：

- `Host::Request(service, method, path, body)`。
- `Plugin::PagesJson()` 默认返回 `"[]"`；`Plugin::ViewJson(page, params)` 默认返回 `{"type":"error",...}`。
- `SPARK_PLUGIN_EXPORT` 的初始化列表追加新字段，`struct_size` 用 `sizeof(spark_plugin_api)`。

`src/plugin/host.cpp` 新增 `RequestThunk`：

```cpp
char* PluginHost::RequestThunk(void* userdata, const char* service,
                               const char* method, const char* path,
                               const char* body) {
  auto* self = static_cast<PluginHost*>(userdata);
  return self->RequestJson(service, method, path, body);
}
```

`service` 取值：

- `"api"` → `ApiClient::RawRequest`
- `"forum"` → 通用 `JsonHttpClient`（`Token` 认证，base URL 来自 `config.EffectiveForum()`）
- 其他 → 扩展自定义端点，暂不支持

`tests/test_plugin.cpp` 增加 ABI 1/2 兼容用例；`dev-docs/PLUGINS.md` 更新能力表。

> `PluginHost::RequestJson` 的签名从 `(bool forum, ...)` 改为 `(const char* service, ...)`；`ForumRequestThunk` 在兼容期只是 `RequestThunk("forum", ...)` 的包装。

#### 5.3 通用 HTTP 传输

`src/api/client.cpp` 和 `src/forum/client.cpp` 各自实现了一遍 `httplib::Client` + 头 + 错误映射。先把这部分抽到 core：

```text
src/net/http_client.h
src/net/http_client.cpp
```

```cpp
class JsonHttpClient {
 public:
  JsonHttpClient(std::string baseUrl, bool insecure, std::string token,
                 std::string authScheme);  // "Bearer" 或 "Token"
  Result<nlohmann::json> Request(const std::string& method,
                                 const std::string& path,
                                 const nlohmann::json& body);
};
```

- `ApiClient` 内部改用它（`authScheme = "Bearer"`）。
- `PluginHost` 持有一个 `JsonHttpClient forum_`（`authScheme = "Token"`），不再持有 `ForumClient*`。
- `src/forum/client.cpp` 迁移到扩展后，改为 `host.Request("forum", ...)`，不再直接链接 httplib。

#### 5.4 迁移 forum 代码

> 实际落地时扩展源码直接进入独立仓库 `spark-client-plugins/plugins/forum`，
> 本仓库不再有 `extensions/`；下面的 `git mv` 只是当初的迁移草案。

```bash
git mv src/forum extensions/forum
git mv extensions/forum/render.cpp extensions/forum/view.cpp
git mv extensions/forum/render.h   extensions/forum/view.h
```

`extensions/forum/` 新结构：

```text
extensions/forum/CMakeLists.txt
extensions/forum/plugin.cpp        # spark::plugin::Plugin 实现
extensions/forum/client.h/.cpp     # 通过 host.Request("forum", ...) 访问
extensions/forum/models.h/.cpp     # 原 forum/models.*
extensions/forum/view.h/.cpp       # 原 forum/render.*，改为生成 view JSON
extensions/forum/tests/test_forum.cpp
```

`extensions/forum/CMakeLists.txt`：

```cmake
add_library(spark-extension-forum SHARED
  plugin.cpp
  client.cpp
  models.cpp
  view.cpp)
set_target_properties(spark-extension-forum PROPERTIES
  OUTPUT_NAME sparkapp-extension-forum
  PREFIX "lib")
target_include_directories(spark-extension-forum PRIVATE
  "${PROJECT_SOURCE_DIR}/src")     # 只包含 plugin/sdk.h
target_link_libraries(spark-extension-forum PRIVATE spark_json)
target_compile_options(spark-extension-forum PRIVATE ${SPARK_TUI_WARNING_FLAGS})

install(TARGETS spark-extension-forum
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/spark-client/plugins"
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"   # Windows DLL
        COMPONENT forum)
```

> 扩展只用 `spark_json`（header-only nlohmann）和 `plugin/sdk.h`，不链接 `spark_core`。

#### 5.5 前端去 forum

| 文件 | 改动 |
| --- | --- |
| `src/ui/app.h/.cpp` | 删除 `ForumState`、`ForumThreadState`、`ForumManageState`、`ForumApiState`、`ForumLoginState` 和全部 `*Forum*` 方法；论坛标签改为扩展页面 |
| `src/ui/extension_view.h/.cpp` | 新建；把 view JSON 渲染成 FTXUI 组件（list / detail / form / text / error） |
| `src/gtk/application.h/.cpp` | 删除 `ForumClient forum_`；页面列表不再硬编码 `ForumPage` |
| `src/gtk/pages/forum_page.*` | 删除 |
| `src/gtk/detail.h/.cpp` | 删除 `OpenForumThread`；详情统一走扩展视图 |
| `src/gtk/page.h` | `PageContext` 去掉 `ForumClient* forum`，保留 `PluginHost*` |
| `src/gtk/extension_view.h/.cpp` | 新建；GTK4 版 view 渲染器 |
| `src/qt/extension_view.h/.cpp` | 新建；Qt Widgets 版 view 渲染器 |
| `src/plugin/host.h` | 去掉 `#include "forum/client.h"`、`ForumClient*` 构造参数 |
| `src/plugin/host.cpp` | 去掉 `ForumRequestThunk`（ABI 1 兼容期保留一个转发到 `RequestThunk("forum", ...)` 的壳） |

视图 JSON 最小约定：

```json
{"type":"list","title":{"zh-cn":"论坛","en-us":"Forum"},
 "items":[{"id":"12","title":"...","subtitle":"...","badges":["置顶"]}],
 "next":"20",
 "actions":[{"id":"new","label":{"zh-cn":"发主题"}}]}

{"type":"detail","title":"...","sections":[{"heading":"...","body":"markdown"}]}
{"type":"form","title":"...","fields":[{"key":"title","type":"text","required":true}],
 "submit":{"page":"forum","action":"create"}}
{"type":"text","body":"..."}
{"type":"error","message":"..."}
```

三个前端各实现一个渲染器；论坛的置顶/锁定/标签编辑用 `form` + `actions` 表达，先做最小集。

#### 5.6 打包

| 文件 | 改动 |
| --- | --- |
| `CMakeLists.txt` | `option(SPARK_TUI_BUILD_EXTENSIONS ...)`；`add_subdirectory(extensions/forum)`；CPack `forum` 组件 |
| `debian/sparkapp-extension-forum.install` | 新建；`usr/lib/*/spark-client/plugins/libsparkapp-extension-forum.so` |
| `debian/control` | 新增 `Package: sparkapp-extension-forum`；`sparkapp-tui` / `sparkapp-gtk` / `sparkapp-qt` 加 `Recommends` |
| `packaging/build-source.sh` | 清理 `debian/sparkapp-extension-forum` |
| `CPACK_DEBIAN_CORE_PACKAGE_PROVIDES` | 改为 `"spark-plugin-abi-1, spark-plugin-abi-2"` |

CPack 组件名用 `forum`，不要用 `extension-forum`（CPack 变量名不能带连字符）；包名仍是 `sparkapp-extension-forum`：

```cmake
if(SPARK_TUI_BUILD_EXTENSIONS)
  list(APPEND _spark_tui_components forum)
  add_subdirectory(extensions/forum)
endif()

set(CPACK_DEBIAN_FORUM_PACKAGE_NAME   "sparkapp-extension-forum")
set(CPACK_DEBIAN_FORUM_PACKAGE_SOURCE "spark-client")
set(CPACK_DEBIAN_FORUM_PACKAGE_DEPENDS
    "sparkapp-core (= ${CPACK_PACKAGE_VERSION}), libc6, libstdc++6")
```

#### 5.7 其余功能扩展化（长期）

| 功能 | 现有位置 | 目标 | 说明 |
| --- | --- | --- | --- |
| forum | `src/forum`、两个前端的论坛页 | `extensions/forum` | 本阶段完成 |
| news | `ApiClient::List/Item/SaveNews/...`、`src/gtk/pages/list_page.cpp`、TUI 新闻页 | `extensions/news` | 先用 `request("api", ...)`，模型留在扩展内 |
| contacts | 同上（kind=contact） | `extensions/contacts` | 与 news 共用列表渲染器 |
| platforms | 同上（kind=platform） | `extensions/platforms` | 与 news 共用列表渲染器 |
| home | `ApiClient::HomeNews*`、GTK `home_page`、TUI 主页 | `extensions/home` | 依赖 news 扩展的条目视图 |
| search | `ApiClient::Search`、TUI/GTK 搜索页 | core 聚合器 | 搜索要跨扩展查询，先留在 core，由 core 调各扩展 |
| me / 登录 / 设置 / 插件管理 | `src/api/client.*`、`src/gtk/pages/me_page.cpp`、TUI 我的页 | **留在 core** | 涉及令牌、凭据、配置，不能交给插件 |

顺序建议：forum → news → contacts/platforms → home → search 聚合。每迁一个功能，都按 5.4–5.6 的模式走一遍，并保证旧包升级时配置能读。

**验收**

```bash
cmake -S . -B build-ext -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DSPARK_TUI_BUILD_GTK=ON -DSPARK_TUI_BUILD_QT=ON \
  -DSPARK_TUI_BUILD_EXTENSIONS=ON
cmake --build build-ext --target \
  spark-extension-forum spark-tui spark-gtk spark-qt
ctest --test-dir build-ext --output-on-failure

# 扩展产物存在并导出唯一入口
test -f build-ext/extensions/forum/libsparkapp-extension-forum.so
nm -D build-ext/extensions/forum/libsparkapp-extension-forum.so \
  | grep -q spark_plugin_entry

# core 不再含 Flarum 协议
test -z "$(nm -D build-ext/libsparkapp-core.so \
  | grep -E 'ForumClient|ForumDiscussion|ForumThread')"
test -z "$(grep -R 'forum/client.h\|forum/models.h\|Flarum' \
  src --include=*.cpp --include=*.h)"
test -z "$(grep -R 'ForumDiscussion\|ForumThread' \
  src/ui src/gtk src/qt --include=*.cpp --include=*.h)"

# ABI 1 插件仍可加载
cmake --build build-ext --target spark-plugin-tests
./build-ext/spark-plugin-tests

# 包
cd build-ext && cpack -G DEB && cd ..
dpkg-deb -c build-ext/sparkapp-extension-forum_*.deb
dpkg-deb -f build-ext/sparkapp-core_*.deb Provides
```

## 5. 待决问题

1. **插件 ABI 兼容**：ABI 1 已发布，`spark-plugin-abi-1` 是虚拟包。阶段 5 必须保留 ABI 1 插件加载；`forum_request` 在 0.5.0 保留为 deprecated 转发，1.0 再删除。不要直接做精确相等检查。
2. **调度器如何查找后端**：现状是 `spark-client` 同目录 → `PATH`。建议保持，不新增配置项；安装前缀已经决定路径。Qt/GTK 都不在 PATH 时由包管理器保证 `/usr/bin` 可见。
3. **core 是否还有隐藏 TUI 依赖**：阶段 0 的 grep 是唯一可靠检查，已固化到 CI。
4. **vcpkg + Qt**：Windows 当前用 `x64-windows-static` / `arm64-windows-static` 和 `openssl`。Qt6 走 vcpkg 静态构建需要验证插件、平台主题和 `windeployqt`；如果成本过高，Windows 改用官方 Qt 安装 + `windeployqt`，`vcpkg.json` 不加 `qtbase`。
5. **forum 扩展放仓库内还是独立源码包**：建议第一方扩展放 `extensions/`、同仓库构建、独立 deb；第三方插件仍然在外部项目。这样默认体验不依赖额外下载，同时保持包边界。
6. **视图 ABI 的表达力**：`list / detail / form / text / error` 是否够 forum 管理（置顶、锁定、隐藏、标签、回复）。先做最小集，不够再追加节点类型；节点类型只增不改。
7. **GNOME 托盘**：`Recommends` 无法按桌面环境条件化，`sparkapp-qt` 只能无条件 `Recommends: sparkapp-gnome-tray`。GNOME 45+ 还需要 `gnome-shell-extension-appindicator`，文档要写清楚。

## 6. 不在本轮范围

- macOS 支持。
- `spark-wx` 后端。
- `spark-qt-platform` 适配层（Qt 直接原生）。
- 插件进程隔离（Landlock / seccomp / 子进程）。
- 全部功能扩展化的具体实现；0.5.0 只做 forum。
- 重命名 `spark_core` target 或把源文件搬进 `src/core`。

## 7. 验收总清单

- [ ] `grep -R "ftxui" src --include=*.cpp --include=*.h` 只命中 `src/ui/`
- [ ] `spark_core` 的 `target_link_libraries` 不含 ftxui
- [ ] `spark-tui`、`spark-tui-tests`、`spark-plugin-tests`、`spark-gtk` 构建通过
- [ ] `ctest --test-dir build --output-on-failure` 全绿（Linux 至少 2 个测试；阶段 5 后增加 forum 测试）
- [ ] `spark-qt` 在 Linux Wayland、Linux X11、Windows 三处可启动
- [ ] `sparkapp-core`、`sparkapp-tui`、`sparkapp-gtk`、`sparkapp-qt`、`sparkapp-extension-forum` 五个 deb 可安装
- [ ] `sparkapp-gui` 元包 `Depends` / `Recommends` 正确
- [ ] GNOME 下 `spark-qt` 可拉起 `spark-gnome-tray`
- [ ] 菜单中只出现一个 Spark 入口
- [ ] `nm -D build/libsparkapp-core.so | grep -E 'ForumClient|ForumDiscussion|ForumThread'` 无输出
- [ ] `grep -R "forum/client.h\|forum/models.h\|Flarum" src --include=*.cpp --include=*.h` 无输出
- [ ] `grep -R "ForumDiscussion\|ForumThread" src/ui src/gtk src/qt` 无输出
- [ ] ABI 1 插件仍能加载，ABI 2 扩展能加载
- [ ] `dpkg-deb -f sparkapp-core_*.deb Provides` 同时包含 `spark-plugin-abi-1` 和 `spark-plugin-abi-2`
