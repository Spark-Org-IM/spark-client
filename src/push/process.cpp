#include "push/process.h"

#ifndef _WIN32
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#endif

#include <filesystem>

namespace spark {
namespace {

bool IsExecutable(const std::string& path) {
#ifndef _WIN32
  struct stat info {};
  if (stat(path.c_str(), &info) != 0) return false;
  return S_ISREG(info.st_mode) && access(path.c_str(), X_OK) == 0;
#else
  (void)path;
  return false;
#endif
}

std::string DirectoryOf(const std::string& path) {
  const std::size_t slash = path.find_last_of("/\\");
  if (slash == std::string::npos) return {};
  return path.substr(0, slash);
}

}  // namespace

std::string SelfExecutablePath() {
#ifndef _WIN32
  char buffer[PATH_MAX];
  const ssize_t size =
      readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
  if (size > 0) {
    buffer[size] = '\0';
    return std::string(buffer);
  }
#endif
  return {};
}

std::string FindSiblingOrPath(const std::string& name) {
  const std::string self = SelfExecutablePath();
  if (!self.empty()) {
    const std::string dir = DirectoryOf(self);
    if (!dir.empty()) {
      const std::string candidate = dir + "/" + name;
      if (IsExecutable(candidate)) return candidate;
    }
  }
#ifndef _WIN32
  const char* raw = std::getenv("PATH");
  if (raw == nullptr) return {};
  const std::string path(raw);
  std::size_t start = 0;
  while (start <= path.size()) {
    const std::size_t end = path.find(':', start);
    const std::string dir =
        path.substr(start, end == std::string::npos ? std::string::npos
                                                    : end - start);
    if (!dir.empty()) {
      const std::string candidate = dir + "/" + name;
      if (IsExecutable(candidate)) return candidate;
    }
    if (end == std::string::npos) break;
    start = end + 1;
  }
#endif
  return {};
}

bool SpawnDetached(const std::string& exe,
                   const std::vector<std::string>& args) {
#ifndef _WIN32
  if (exe.empty() || !IsExecutable(exe)) return false;
  std::vector<char*> argv;
  argv.reserve(args.size() + 2);
  argv.push_back(const_cast<char*>(exe.c_str()));
  for (const std::string& arg : args) {
    argv.push_back(const_cast<char*>(arg.c_str()));
  }
  argv.push_back(nullptr);

  const pid_t first = fork();
  if (first < 0) return false;
  if (first == 0) {
    // Intermediate child: detach from the parent's session and fork again so
    // the grandchild is reparented to init and never becomes a zombie of the
    // caller.
    setsid();
    const pid_t second = fork();
    if (second < 0) _exit(1);
    if (second > 0) _exit(0);

    const int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      dup2(devnull, STDIN_FILENO);
      dup2(devnull, STDOUT_FILENO);
      dup2(devnull, STDERR_FILENO);
      if (devnull > STDERR_FILENO) close(devnull);
    }
    execv(exe.c_str(), argv.data());
    _exit(127);
  }
  int status = 0;
  while (waitpid(first, &status, 0) < 0 && errno == EINTR) {
  }
  return true;
#else
  (void)exe;
  (void)args;
  return false;
#endif
}

bool SpawnSparkClient(const std::vector<std::string>& args) {
  const std::string exe = FindSiblingOrPath("spark-client");
  if (exe.empty()) return false;
  return SpawnDetached(exe, args);
}

bool SpawnFrontendOpen(const std::string& descriptorJson) {
  for (const char* name : {"spark-gtk", "spark-qt"}) {
    const std::string exe = FindSiblingOrPath(name);
    if (exe.empty()) continue;
    return SpawnDetached(exe, {"--unifiedpush-open", descriptorJson});
  }
  return false;
}

}  // namespace spark
