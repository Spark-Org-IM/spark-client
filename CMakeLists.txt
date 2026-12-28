cmake_minimum_required(VERSION 3.20)

# VERSION is the single source of truth for the release version and follows
# SemVer: MAJOR.MINOR.PATCH, for example `0.3.0`.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" SPARK_TUI_VERSION_LINE
     LIMIT_COUNT 1)
string(STRIP "${SPARK_TUI_VERSION_LINE}" SPARK_TUI_VERSION_LINE)
if(NOT SPARK_TUI_VERSION_LINE MATCHES "^([0-9]+\.[0-9]+\.[0-9]+)$")
  message(FATAL_ERROR "VERSION must be a SemVer, e.g. 0.3.0")
endif()
set(SPARK_TUI_PROJECT_VERSION "${SPARK_TUI_VERSION_LINE}"
    CACHE STRING "spark-client version" FORCE)
set(SPARK_TUI_PACKAGE_VERSION "${SPARK_TUI_VERSION_LINE}"
    CACHE STRING "spark-client package version" FORCE)
project(spark-client VERSION ${SPARK_TUI_PROJECT_VERSION} LANGUAGES CXX)

# Keep the packaged ABI marker in sync with the C header plugins compile
# against. Out-of-tree plugin packages depend on spark-plugin-abi-<N>.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/src/plugin/api.h"
     _spark_plugin_abi_line REGEX "^#define SPARK_PLUGIN_ABI_VERSION ")
string(REGEX MATCH "[0-9]+" SPARK_PLUGIN_ABI_VERSION
       "${_spark_plugin_abi_line}")
if(NOT SPARK_PLUGIN_ABI_VERSION)
  message(FATAL_ERROR "cannot read SPARK_PLUGIN_ABI_VERSION from plugin/api.h")
endif()

# Build-tree binaries are copied into the standalone Linux tarball, so their
# rpath must not contain an absolute build directory. With this option CMake
# rewrites it to $ORIGIN, which is valid both in the build tree and in the
# extracted tarball.
set(CMAKE_BUILD_RPATH_USE_ORIGIN ON)

# ---------------------------------------------------------------------------
# Language / build defaults
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

include(GNUInstallDirs)
include(FetchContent)

option(SPARK_TUI_BUILD_TESTS       "Build the unit tests"          ON)
option(SPARK_TUI_BUILD_GTK         "Build the GTK4/libadwaita frontend" OFF)
option(SPARK_TUI_BUILD_QT          "Build the Qt6 frontend" OFF)
option(SPARK_TUI_USE_SYSTEM_FTXUI  "Require a system-installed FTXUI (no fetch)" OFF)
option(SPARK_TUI_USE_SYSTEM_JSON   "Use system nlohmann_json"      OFF)
option(SPARK_TUI_USE_SYSTEM_HTTPLIB "Use system cpp-httplib"       OFF)

find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED COMPONENTS SSL Crypto)
find_package(SQLite3 REQUIRED)

# Translation catalogs live in po/ at the repository root. Copy them into the
# build tree so running spark-tui / ctest from a build directory finds them;
# installed builds use share/spark-client/locale (SPARK_LOCALE_DIR).
file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/po" DESTINATION "${CMAKE_BINARY_DIR}")

if(MSVC)
  set(SPARK_TUI_WARNING_FLAGS /W4 /permissive- /utf-8)
else()
  set(SPARK_TUI_WARNING_FLAGS -Wall -Wextra -Wpedantic)
endif()

# ---------------------------------------------------------------------------
# FTXUI (TUI foundation): prefer a system package, otherwise fetch a pinned
# release. Debian/Ubuntu ship libftxui-dev (5.0.0 in trixie), which is the
# preferred choice for a .deb.
# ---------------------------------------------------------------------------
set(SPARK_TUI_FTXUI_FROM_SYSTEM OFF)
if(SPARK_TUI_USE_SYSTEM_FTXUI)
  find_package(ftxui REQUIRED)
  set(SPARK_TUI_FTXUI_FROM_SYSTEM ON)
else()
  find_package(ftxui QUIET)
  if(ftxui_FOUND)
    message(STATUS "Using system FTXUI")
    set(SPARK_TUI_FTXUI_FROM_SYSTEM ON)
  else()
    message(STATUS "System FTXUI not found; fetching v6.1.9")
    set(FTXUI_BUILD_DOCS       OFF CACHE BOOL "" FORCE)
    set(FTXUI_BUILD_EXAMPLES   OFF CACHE BOOL "" FORCE)
    set(FTXUI_BUILD_TESTS      OFF CACHE BOOL "" FORCE)
    set(FTXUI_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
    set(FTXUI_ENABLE_INSTALL   OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(ftxui
      GIT_REPOSITORY https://github.com/ArthurSonzogni/FTXUI.git
      GIT_TAG        v6.1.9
      GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(ftxui)
  endif()
endif()

# For a non-standard / extracted prefix where headers are not in the
# compiler's default search path.
if(SPARK_TUI_FTXUI_FROM_SYSTEM AND SPARK_TUI_FTXUI_INCLUDE_DIR)
  target_include_directories(ftxui::screen INTERFACE
    "${SPARK_TUI_FTXUI_INCLUDE_DIR}")
endif()

# ---------------------------------------------------------------------------
# nlohmann/json (header-only, vendored by default)
# ---------------------------------------------------------------------------
if(SPARK_TUI_USE_SYSTEM_JSON)
  find_package(nlohmann_json REQUIRED)
  add_library(spark_json INTERFACE)
  target_link_libraries(spark_json INTERFACE nlohmann_json::nlohmann_json)
else()
  add_library(spark_json INTERFACE)
  target_include_directories(spark_json INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
endif()

# ---------------------------------------------------------------------------
# toml++ (header-only, vendored)
# ---------------------------------------------------------------------------
add_library(spark_toml INTERFACE)
target_include_directories(spark_toml INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party")

# ---------------------------------------------------------------------------
# cpp-httplib (header-only, vendored by default) + OpenSSL for HTTPS
# ---------------------------------------------------------------------------
if(SPARK_TUI_USE_SYSTEM_HTTPLIB)
  find_package(httplib REQUIRED)
  add_library(spark_httplib INTERFACE)
  target_link_libraries(spark_httplib INTERFACE
    httplib::httplib OpenSSL::SSL OpenSSL::Crypto Threads::Threads)
  target_compile_definitions(spark_httplib INTERFACE CPPHTTPLIB_OPENSSL_SUPPORT)
else()
  add_library(spark_httplib INTERFACE)
  target_include_directories(spark_httplib INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
  target_compile_definitions(spark_httplib INTERFACE CPPHTTPLIB_OPENSSL_SUPPORT)
  target_link_libraries(spark_httplib INTERFACE
    OpenSSL::SSL OpenSSL::Crypto Threads::Threads)
endif()

# ---------------------------------------------------------------------------
# Core library (config, HTTP, API models) — no FTXUI dependency
# ---------------------------------------------------------------------------
set(SPARK_CORE_SOURCES
  src/util.cpp
  src/worker.cpp
  src/i18n.cpp
  src/config.cpp
  src/options.cpp
  src/platform/session.cpp
  src/service_source.cpp
  src/instance_sync.cpp
  src/api/client.cpp
  src/api/models.cpp
  src/forum/auth.cpp
  src/shortcut.cpp
  src/markdown.cpp
  src/ui/render_detail.cpp
  src/plugin/host.cpp
  src/plugin/store.cpp
  src/push/payload.cpp
  src/push/hook.cpp
  src/push/process.cpp
  src/push/distributor.cpp
  src/push/service.cpp
  src/push/relay.cpp
  src/push/click.cpp
  src/topbar.cpp
)
if(UNIX AND NOT APPLE)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(DBUS1 REQUIRED IMPORTED_TARGET dbus-1)
endif()
if(UNIX AND NOT APPLE)
  add_library(spark_core SHARED ${SPARK_CORE_SOURCES})
  set_target_properties(spark_core PROPERTIES
    OUTPUT_NAME sparkapp-core
    VERSION ${PROJECT_VERSION}
    SOVERSION 0)
else()
  add_library(spark_core STATIC ${SPARK_CORE_SOURCES})
endif()
target_include_directories(spark_core PUBLIC src)
target_link_libraries(spark_core PUBLIC spark_json spark_httplib
  PRIVATE spark_toml SQLite::SQLite3 ${CMAKE_DL_LIBS})
target_compile_definitions(spark_core PRIVATE
  SPARK_TUI_VERSION="${PROJECT_VERSION}"
  SPARK_PLUGIN_DIR="${CMAKE_INSTALL_FULL_LIBDIR}/spark-client/plugins"
  SPARK_LOCALE_DIR="${CMAKE_INSTALL_FULL_DATADIR}/spark-client/locale")
if(UNIX AND NOT APPLE)
  target_link_libraries(spark_core PRIVATE PkgConfig::DBUS1)
  target_compile_definitions(spark_core PRIVATE SPARK_HAVE_DBUS=1)
endif()
target_compile_options(spark_core PRIVATE ${SPARK_TUI_WARNING_FLAGS})
if(WIN32)
  # OpenUrl uses ShellExecuteA.
  target_link_libraries(spark_core PUBLIC shell32)
endif()

# ---------------------------------------------------------------------------
# Executable
# ---------------------------------------------------------------------------
add_executable(spark-tui
  src/main.cpp
  src/ui/app.cpp
  src/ui/extension_view.cpp
  src/ui/push_ui.cpp
)
target_link_libraries(spark-tui PRIVATE
  spark_core ftxui::screen ftxui::dom ftxui::component)
# Standalone Linux tarballs ship libsparkapp-core.so next to the binaries.
set_target_properties(spark-tui PROPERTIES
  BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
target_compile_definitions(spark-tui PRIVATE
  SPARK_TUI_VERSION="${PROJECT_VERSION}")
target_compile_options(spark-tui PRIVATE ${SPARK_TUI_WARNING_FLAGS})

# ---------------------------------------------------------------------------
# Extension config / data tool (ships with sparkapp-core)
# ---------------------------------------------------------------------------
add_executable(spark-extcfg src/tools/extcfg.cpp)
target_link_libraries(spark-extcfg PRIVATE spark_core)
target_compile_options(spark-extcfg PRIVATE ${SPARK_TUI_WARNING_FLAGS})
install(TARGETS spark-extcfg RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
        COMPONENT core)

# ---------------------------------------------------------------------------
# Dispatcher (ships with sparkapp-core, picks spark-gtk or spark-tui)
# ---------------------------------------------------------------------------
if(UNIX AND NOT APPLE)
  add_executable(spark-client src/entry/main.cpp)
  target_link_libraries(spark-client PRIVATE spark_core)
  set_target_properties(spark-client PROPERTIES
    BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
  target_compile_definitions(spark-client PRIVATE
    SPARK_TUI_VERSION="${PROJECT_VERSION}")
  target_compile_options(spark-client PRIVATE ${SPARK_TUI_WARNING_FLAGS})
endif()

# ---------------------------------------------------------------------------
# GTK / libadwaita frontend (code-only framework; packaging comes later)
# ---------------------------------------------------------------------------
if(SPARK_TUI_BUILD_GTK)
  if(WIN32)
    message(FATAL_ERROR "SPARK_TUI_BUILD_GTK is currently supported on Linux only")
  endif()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4)
  pkg_check_modules(ADWAITA REQUIRED IMPORTED_TARGET libadwaita-1)

  add_executable(spark-gtk
    src/gtk/main.cpp
    src/gtk/application.cpp
    src/gtk/widgets.cpp
    src/gtk/detail.cpp
    src/gtk/extension_page.cpp
    src/gtk/pages/me_page.cpp
    src/gtk/pages/plugins_page.cpp
    src/gtk/push_ui.cpp
  )
  target_link_libraries(spark-gtk PRIVATE
    spark_core
    PkgConfig::GTK4
    PkgConfig::ADWAITA
  )
  target_compile_definitions(spark-gtk PRIVATE
    SPARK_TUI_VERSION="${PROJECT_VERSION}")
  target_compile_options(spark-gtk PRIVATE ${SPARK_TUI_WARNING_FLAGS})

  install(TARGETS spark-gtk
          RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT gtk)
  install(FILES packaging/spark-gtk.desktop
          DESTINATION "${CMAKE_INSTALL_DATADIR}/applications"
          COMPONENT gtk)
  # Navigation glyphs shared with the Android client. IconFor() looks these
  # names up first and falls back to the icon theme when they are absent.
  file(GLOB SPARK_GTK_ICONS
       "${CMAKE_CURRENT_SOURCE_DIR}/packaging/icons/*.svg")
  install(FILES ${SPARK_GTK_ICONS}
          DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/actions"
          COMPONENT gtk)
endif()

# ---------------------------------------------------------------------------
# Qt 6 frontend
#
# Qt is linked dynamically (LGPLv3). A static Qt would make the release
# archive a combined work; the Windows build therefore also uses the dynamic
# C runtime (/MD) and ships the Qt DLLs in lib/.
# ---------------------------------------------------------------------------
if(SPARK_TUI_BUILD_QT)
  if(MSVC)
    if(NOT CMAKE_MSVC_RUNTIME_LIBRARY)
      set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
    endif()
    if(CMAKE_MSVC_RUNTIME_LIBRARY MATCHES "MultiThreaded$")
      message(FATAL_ERROR
        "SPARK_TUI_BUILD_QT needs the dynamic C runtime (/MD); configure with "
        "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL")
    endif()
  endif()

  find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets)

  # The navigation glyphs are compiled in (src/qt/icons/icons.qrc) so the
  # Windows archive needs no external icon files next to the executable.
  set(CMAKE_AUTORCC ON)

  set(SPARK_QT_APP_SOURCES
    src/qt/entry.cpp
    src/qt/application.cpp
    src/qt/extension_page.cpp
    src/qt/icons/icons.qrc
    src/qt/me_page.cpp
    src/qt/notifications.cpp
    src/qt/plugins_page.cpp
    src/qt/push_ui.cpp
    src/qt/widgets.cpp
  )

  # Qt cannot be delay-loaded (linker LNK1194: its data imports such as
  # QWidget::staticMetaObject cannot be delayed), so the Windows executable is
  # a launcher without any Qt import. The real frontend is lib/sparkqt.dll; the
  # launcher points the DLL loader at <exe>/lib before loading it. This keeps
  # the archive layout (exe at the root, Qt and the plugins in lib/) while
  # still linking Qt dynamically.
  if(WIN32)
    # Windows toast notifications use C++/WinRT when the Windows SDK ships the
    # winrt projection headers; otherwise the client falls back to the tray.
    find_path(SPARK_CPPWINRT_INCLUDE_DIR
      NAMES winrt/Windows.UI.Notifications.h
      HINTS
        "$ENV{WindowsSdkDir}/Include/$ENV{WindowsSDKVersion}/cppwinrt"
        "$ENV{WindowsSdkDir}/Include/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/cppwinrt"
        "$ENV{WindowsSdkDir}/cppwinrt"
    )
    add_library(spark-qt-app SHARED ${SPARK_QT_APP_SOURCES})
    set_target_properties(spark-qt-app PROPERTIES
      OUTPUT_NAME sparkqt
      PREFIX "")
    target_link_libraries(spark-qt-app PRIVATE spark_core Qt6::Widgets
      windowsapp shell32)
    if(SPARK_CPPWINRT_INCLUDE_DIR)
      target_include_directories(spark-qt-app PRIVATE
        "${SPARK_CPPWINRT_INCLUDE_DIR}")
      target_compile_definitions(spark-qt-app PRIVATE SPARK_HAVE_WINRT=1)
      message(STATUS "Qt: Windows toast via C++/WinRT (${SPARK_CPPWINRT_INCLUDE_DIR})")
    else()
      message(STATUS "Qt: C++/WinRT include dir not located; the compiler's "
        "own header detection is used when available")
    endif()
    target_compile_definitions(spark-qt-app PRIVATE
      SPARK_TUI_VERSION="${PROJECT_VERSION}"
      SPARK_QT_BUILD_DLL)
    target_compile_options(spark-qt-app PRIVATE ${SPARK_TUI_WARNING_FLAGS})

    # WIN32 = no console window; /ENTRY:mainCRTStartup keeps a plain main().
    add_executable(spark-qt WIN32 src/qt/launcher_win.cpp)
    # `--target spark-qt` must produce the DLL the exe loads.
    add_dependencies(spark-qt spark-qt-app)
    target_link_libraries(spark-qt PRIVATE user32)
    target_link_options(spark-qt PRIVATE /ENTRY:mainCRTStartup)
    target_compile_options(spark-qt PRIVATE ${SPARK_TUI_WARNING_FLAGS})
  else()
    add_executable(spark-qt ${SPARK_QT_APP_SOURCES})
    target_link_libraries(spark-qt PRIVATE spark_core Qt6::Widgets
      ${CMAKE_DL_LIBS})
    target_compile_definitions(spark-qt PRIVATE
      SPARK_TUI_VERSION="${PROJECT_VERSION}"
      SPARK_QT_STANDALONE)
    target_compile_options(spark-qt PRIVATE ${SPARK_TUI_WARNING_FLAGS})

    # Standalone Linux tarballs ship libsparkapp-core.so next to the binaries.
    set_target_properties(spark-qt PROPERTIES
      BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
  endif()

  install(TARGETS spark-qt
          RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT qt)
  if(WIN32)
    install(TARGETS spark-qt-app
            RUNTIME DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT qt)
  else()
    install(FILES packaging/spark-qt.desktop
            DESTINATION "${CMAKE_INSTALL_DATADIR}/applications"
            COMPONENT qt)
  endif()
endif()

# ---------------------------------------------------------------------------
# Plugin SDK
#
# The host only loads plugins. Official and third-party plugins are built in
# their own projects and are never part of this build or its packages. Install
# the header-only SDK so those projects can compile against the stable C ABI
# without carrying a copy of the host sources.
# ---------------------------------------------------------------------------
install(FILES
          src/plugin/api.h
          src/plugin/sdk.h
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/spark-client/plugin"
        COMPONENT core)

# Weblate/gettext catalogs. The runtime reader in i18n.cpp loads .po files
# directly, so no build-time msgfmt is required.
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/po/"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/spark-client/locale"
        COMPONENT core
        FILES_MATCHING PATTERN "*.po")

# ---------------------------------------------------------------------------
# Install
# ---------------------------------------------------------------------------
install(TARGETS spark_core
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT core
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT core
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT core)
if(UNIX AND NOT APPLE)
  install(TARGETS spark-client
          RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT core)
  install(FILES packaging/org.sparkorg.Spark.Push.service
          DESTINATION "${CMAKE_INSTALL_DATADIR}/dbus-1/services"
          COMPONENT core)
endif()
install(TARGETS spark-tui
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT tui)
install(FILES packaging/spark-tui.desktop
        DESTINATION "${CMAKE_INSTALL_DATADIR}/applications"
        COMPONENT tui)
# Shared by the TUI and GTK desktop entries, so it ships with sparkapp-core
# instead of being duplicated (and conflicting) in both frontend packages.
install(FILES packaging/spark-tui.svg
        DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps"
        COMPONENT core)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(SPARK_TUI_BUILD_TESTS)
  enable_testing()
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_FOUND)
    add_test(NAME spark-i18n-extract-check
      COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/scripts/i18n_extract.py --check)
  endif()
  add_executable(spark-tui-tests tests/test_core.cpp)
  target_link_libraries(spark-tui-tests PRIVATE spark_core)
  target_compile_options(spark-tui-tests PRIVATE ${SPARK_TUI_WARNING_FLAGS})
  add_test(NAME spark-tui-tests COMMAND spark-tui-tests)

  if(NOT WIN32)
    add_executable(spark-plugin-tests tests/test_plugin.cpp)
    target_link_libraries(spark-plugin-tests PRIVATE spark_core)
    target_compile_options(spark-plugin-tests PRIVATE ${SPARK_TUI_WARNING_FLAGS})
    add_test(NAME spark-plugin-tests COMMAND spark-plugin-tests)
  endif()

  if(UNIX AND NOT APPLE)
    add_executable(spark-push-register-test tests/test_push_register.cpp)
    target_link_libraries(spark-push-register-test PRIVATE spark_core)
    target_compile_options(spark-push-register-test PRIVATE
      ${SPARK_TUI_WARNING_FLAGS})
    find_package(Python3 COMPONENTS Interpreter)
    find_program(DBUS_RUN_SESSION dbus-run-session)
    if(Python3_FOUND AND DBUS_RUN_SESSION)
      add_test(NAME spark-push-dbus-smoke
        COMMAND ${DBUS_RUN_SESSION} -- ${Python3_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_push_dbus.py
          $<TARGET_FILE:spark-client>
          $<TARGET_FILE:spark-push-register-test>)
      set_tests_properties(spark-push-dbus-smoke PROPERTIES TIMEOUT 30)
    endif()
  endif()
endif()

# ---------------------------------------------------------------------------
# CPack (DEB)
# ---------------------------------------------------------------------------
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
set(CPACK_PACKAGE_NAME            "spark-client")
set(CPACK_PACKAGE_VENDOR          "Spark ORG")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Spark ORG client")
set(CPACK_PACKAGE_VERSION         "${SPARK_TUI_PACKAGE_VERSION}")
set(CPACK_PACKAGE_CONTACT         "Jianyin Li <jianyin@sparkorg.dpdns.org>")
set(CPACK_RESOURCE_FILE_LICENSE   "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_DEBIAN_PACKAGE_SECTION  "utils")
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
option(SPARK_TUI_DEB_SHLIBDEPS
       "Let dpkg-shlibdeps compute the runtime dependencies" ON)

set(CPACK_DEB_COMPONENT_INSTALL ON)
set(_spark_tui_components core tui)
if(SPARK_TUI_BUILD_GTK)
  list(APPEND _spark_tui_components gtk)
endif()
if(SPARK_TUI_BUILD_QT)
  list(APPEND _spark_tui_components qt)
endif()
set(CPACK_COMPONENT_CORE_DESCRIPTION
    "Shared runtime: API client, configuration and the plugin loader.")
set(CPACK_COMPONENT_TUI_DESCRIPTION
    "Terminal frontend for Spark ORG news, contacts and platforms, plus pages contributed by extensions.")
if(SPARK_TUI_BUILD_GTK)
  set(CPACK_COMPONENT_GTK_DESCRIPTION
      "GTK4 / libadwaita frontend for Spark ORG news, contacts and platforms, plus pages contributed by extensions.")
endif()
if(SPARK_TUI_BUILD_QT)
  set(CPACK_COMPONENT_QT_DESCRIPTION
      "Qt 6 frontend for Spark ORG news, contacts and platforms, plus pages contributed by extensions.")
endif()
set(CPACK_COMPONENTS_ALL ${_spark_tui_components})
set(CPACK_DEBIAN_CORE_PACKAGE_NAME "sparkapp-core")
set(CPACK_DEBIAN_TUI_PACKAGE_NAME  "sparkapp-tui")
set(CPACK_DEBIAN_GTK_PACKAGE_NAME  "sparkapp-gtk")
set(CPACK_DEBIAN_QT_PACKAGE_NAME   "sparkapp-qt")
# All binary packages come from the spark-client source package; reprepro
# rejects a binary whose Source does not match the .dsc.
set(CPACK_DEBIAN_CORE_PACKAGE_SOURCE "spark-client")
set(CPACK_DEBIAN_TUI_PACKAGE_SOURCE  "spark-client")
set(CPACK_DEBIAN_GTK_PACKAGE_SOURCE  "spark-client")
set(CPACK_DEBIAN_QT_PACKAGE_SOURCE   "spark-client")
# Plugins are separate packages from separate sources. They depend on this
# virtual package instead of an exact core version, so the ABI version decides
# compatibility and plugin releases can move independently.
# ABI 2 is append-only, so the host still loads ABI 1 modules. Both virtual
# packages are provided for as long as SPARK_PLUGIN_ABI_MIN_VERSION is 1.
set(CPACK_DEBIAN_CORE_PACKAGE_PROVIDES
    "spark-plugin-abi-1, spark-plugin-abi-${SPARK_PLUGIN_ABI_VERSION}")

if(SPARK_TUI_DEB_SHLIBDEPS)
  set(CPACK_DEBIAN_CORE_PACKAGE_SHLIBDEPS ON)
  set(CPACK_DEBIAN_TUI_PACKAGE_SHLIBDEPS OFF)
  set(CPACK_DEBIAN_GTK_PACKAGE_SHLIBDEPS OFF)
  if(SPARK_TUI_BUILD_GTK)
    set(CPACK_DEBIAN_GTK_PACKAGE_DEPENDS
        "sparkapp-core (= ${CPACK_PACKAGE_VERSION}), libgtk-4-1, libadwaita-1-0, libc6, libstdc++6")
  endif()
  # Qt6 library names differ between distributions (t64 transition), so both
  # spellings are accepted instead of pinning one suite's package names.
  if(SPARK_TUI_BUILD_QT)
    set(CPACK_DEBIAN_QT_PACKAGE_SHLIBDEPS OFF)
    set(CPACK_DEBIAN_QT_PACKAGE_DEPENDS
        "sparkapp-core (= ${CPACK_PACKAGE_VERSION}), libc6, libstdc++6, libqt6widgets6 | libqt6widgets6t64, libqt6gui6 | libqt6gui6t64, libqt6core6 | libqt6core6t64")
  endif()
  set(_spark_tui_depends "sparkapp-core (= ${CPACK_PACKAGE_VERSION}), libc6, libstdc++6")
  if(SPARK_TUI_FTXUI_FROM_SYSTEM)
    string(APPEND _spark_tui_depends
      ", libftxui-screen5.0.0, libftxui-dom5.0.0, libftxui-component5.0.0")
  endif()
  set(CPACK_DEBIAN_TUI_PACKAGE_DEPENDS "${_spark_tui_depends}")
  set(CPACK_DEBIAN_CORE_PACKAGE_DEPENDS "")
else()
  set(CPACK_DEBIAN_CORE_PACKAGE_SHLIBDEPS OFF)
  set(CPACK_DEBIAN_TUI_PACKAGE_SHLIBDEPS OFF)
  set(CPACK_DEBIAN_GTK_PACKAGE_SHLIBDEPS OFF)
  if(SPARK_TUI_BUILD_GTK)
    set(CPACK_DEBIAN_GTK_PACKAGE_DEPENDS
        "sparkapp-core (= ${CPACK_PACKAGE_VERSION}), libgtk-4-1, libadwaita-1-0, libc6, libstdc++6")
  endif()
  if(SPARK_TUI_BUILD_QT)
    set(CPACK_DEBIAN_QT_PACKAGE_SHLIBDEPS OFF)
    set(CPACK_DEBIAN_QT_PACKAGE_DEPENDS
        "sparkapp-core (= ${CPACK_PACKAGE_VERSION}), libc6, libstdc++6, libqt6widgets6 | libqt6widgets6t64, libqt6gui6 | libqt6gui6t64, libqt6core6 | libqt6core6t64")
  endif()
  set(CPACK_DEBIAN_CORE_PACKAGE_DEPENDS
      "libc6, libstdc++6, libssl3t64 | libssl3")
  set(CPACK_DEBIAN_TUI_PACKAGE_DEPENDS
      "sparkapp-core (= ${CPACK_PACKAGE_VERSION}), libc6, libstdc++6")
endif()
set(CPACK_DEBIAN_FILE_NAME        DEB-DEFAULT)
set(CPACK_GENERATOR               "DEB")
include(CPack)
endif()
