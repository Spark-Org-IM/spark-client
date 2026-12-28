// spark-extcfg: extension configuration / data tool.
//
// Extensions have two namespaces:
//   config  - editable. The tool exports it as TOML, opens the system editor
//             ($VISUAL / $EDITOR / editor from update-alternatives) and
//             imports the result back into SQLite.
//   data    - not directly editable. It can be cleared, backed up or restored
//             as a whole directory only.

#include <cstdio>
#include <cstdlib>
#include <string>

#include "i18n.h"
#include "plugin/store.h"

namespace {

void Usage() {
  const std::string usage = spark::Tr(
      "用法:\n"
      "  spark-extcfg list\n"
      "  spark-extcfg paths <id>\n"
      "  spark-extcfg edit <id>\n"
      "  spark-extcfg data clear <id>\n"
      "  spark-extcfg data backup <id> <目录>\n"
      "  spark-extcfg data import <id> <目录>\n",
      "Usage:\n"
      "  spark-extcfg list\n"
      "  spark-extcfg paths <id>\n"
      "  spark-extcfg edit <id>\n"
      "  spark-extcfg data clear <id>\n"
      "  spark-extcfg data backup <id> <directory>\n"
      "  spark-extcfg data import <id> <directory>\n");
  std::fputs(usage.c_str(), stdout);
}

}  // namespace

int main(int argc, char** argv) {
  const char* env_lang = std::getenv("SPARK_TUI_LANG");
  spark::SetTranslationLanguage(env_lang != nullptr ? env_lang : "");
  if (argc < 2) {
    Usage();
    return 2;
  }
  const std::string command = argv[1];

  if (command == "list") {
    for (const std::string& id : spark::plugin_store::Plugins()) {
      std::printf("%s\n", id.c_str());
    }
    return 0;
  }

  if (command == "paths" && argc == 3) {
    const std::string id = argv[2];
    std::printf("config: %s\n", spark::plugin_store::DatabasePath().c_str());
    std::printf("data:   %s\n", spark::plugin_store::DataDir(id).c_str());
    return 0;
  }

  if (command == "edit" && argc == 3) {
    std::string error;
    if (!spark::plugin_store::EditToml(argv[2], error)) {
      std::fprintf(stderr, "spark-extcfg: %s\n", error.c_str());
      return 1;
    }
    return 0;
  }

  if (command == "data" && argc >= 4) {
    const std::string action = argv[2];
    const std::string id = argv[3];
    std::string error;
    if (action == "clear") {
      if (!spark::plugin_store::ClearData(id, error)) {
        std::fprintf(stderr, "spark-extcfg: %s\n", error.c_str());
        return 1;
      }
      return 0;
    }
    if (argc != 5) {
      Usage();
      return 2;
    }
    const std::string directory = argv[4];
    const bool backup = action == "backup";
    if (!backup && action != "import") {
      Usage();
      return 2;
    }
    const bool ok =
        backup ? spark::plugin_store::BackupData(id, directory, error)
               : spark::plugin_store::ImportData(id, directory, error);
    if (!ok) {
      std::fprintf(stderr, "spark-extcfg: %s\n", error.c_str());
      return 1;
    }
    std::printf("%s\n", id.c_str());
    return 0;
  }

  Usage();
  return 2;
}
