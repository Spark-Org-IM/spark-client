// Windows bootstrap for spark-qt.
//
// The archive keeps Qt and the real frontend in lib/. Native imports are
// resolved before main(), so this stub must not import Qt at all: it points the
// Windows DLL loader at <exe>/lib and then calls lib/sparkqt.dll in the same
// process. Splitting it this way keeps the exe at the archive root and still
// lets users replace the Qt DLLs under lib/.
#include <windows.h>

#include <string>

namespace {

std::wstring ExecutablePath() {
  std::wstring buffer(MAX_PATH, L'\0');
  for (;;) {
    const DWORD length = GetModuleFileNameW(
        nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0) return {};
    if (length < buffer.size()) {
      buffer.resize(length);
      return buffer;
    }
    buffer.resize(buffer.size() * 2);
  }
}

std::wstring ExecutableDirectory() {
  const std::wstring path = ExecutablePath();
  const std::wstring::size_type slash = path.find_last_of(L"\\/");
  if (slash == std::wstring::npos) return {};
  return path.substr(0, slash + 1);
}

int Fail(const std::wstring& message) {
  MessageBoxW(nullptr, message.c_str(), L"Spark ORG", MB_OK | MB_ICONERROR);
  return 1;
}

}  // namespace

int main(int argc, char** argv) {
  const std::wstring dir = ExecutableDirectory();
  if (dir.empty()) return Fail(L"无法确定程序目录。");

  const std::wstring lib = dir + L"lib";
  SetDllDirectoryW(lib.c_str());

  const std::wstring module = lib + L"\\sparkqt.dll";
  const HMODULE handle = LoadLibraryW(module.c_str());
  if (handle == nullptr) {
    return Fail(L"无法加载 lib\\sparkqt.dll（错误 " +
                std::to_wstring(GetLastError()) +
                L"）。请保持 lib 目录与 spark-qt.exe 在同一层。");
  }

  using Entry = int (*)(int, char**);
  const auto entry = reinterpret_cast<Entry>(
      GetProcAddress(handle, "SparkQtMain"));
  if (entry == nullptr) return Fail(L"lib\\sparkqt.dll 缺少入口点。");

  // Do not free the module: the process exits with the frontend still loaded.
  return entry(argc, argv);
}
