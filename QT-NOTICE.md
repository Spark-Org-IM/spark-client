# Qt notice

This archive contains the Spark ORG Qt frontend built against **Qt 6.9.3** from
the official Qt open-source release.

`spark-qt.exe` is a small launcher at the archive root; the frontend itself is
`lib/sparkqt.dll`. The launcher points the Windows DLL loader at `lib/` and then
runs the frontend in the same process.

## Linking

Qt is **dynamically linked**: the Qt libraries are shipped as DLLs in `lib/`
and are not compiled into `spark-qt.exe` or `lib/sparkqt.dll`. The frontend
DLL imports them at load time from `lib/` (the launcher puts that directory on
the DLL search path first). You may replace the Qt DLLs in `lib/` with your own
compatible build of the same Qt version without rebuilding or relinking
anything.

## Licence

Qt 6 is available under the GNU Lesser General Public License v3 (LGPLv3) for
the modules used here (`QtCore`, `QtGui`, `QtWidgets`, the platform plugin and
the image-format plugins). The full LGPLv3 text is in
`LICENSES/LGPL-3.0.txt`.

Qt is Copyright (C) The Qt Company Ltd. and contributors.
Project home: https://www.qt.io/
Source code for Qt 6.9.3: https://download.qt.io/official_releases/qt/6.9/6.9.3/submodules/

Qt also bundles third-party components (for example PCRE2, zlib, HarfBuzz,
FreeType and libjpeg-turbo) inside the Qt DLLs; their notices are part of the
Qt source distribution, in the `src/3rdparty` directories of the corresponding
submodules. If you need those notices separately, they can be extracted from
the Qt source archive linked above.

## Replacing the libraries

1. Close Spark ORG.
2. Replace the Qt DLLs under `lib/` (keep `lib/sparkqt.dll`) with a compatible
   Qt 6.9.3 build for the same architecture (MSVC 2022 x64 or ARM64).
3. Start `spark-qt.exe` again.

`qt.conf` points Qt at `lib/plugins`, so the platform plugin must stay in
`lib/plugins/platforms/`.
