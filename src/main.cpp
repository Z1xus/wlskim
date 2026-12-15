#include "daemon.hpp"
#include <cstdio>
#include <string_view>

int main(int argc, char **argv) {
  const char *usage = "usage: wlskimd [--config <path>]\n";
  if (argc == 2 && (std::string_view(argv[1]) == "-h" || std::string_view(argv[1]) == "--help")) {
    std::fputs(usage, stdout);
    return 0;
  }
  if (argc != 1 && (argc != 3 || std::string_view(argv[1]) != "--config" || !*argv[2])) {
    std::fputs(usage, stderr);
    return 2;
  }
  Daemon daemon(argc == 3 ? argv[2] : "");
  if (!daemon.init())
    return 1;
  return daemon.run();
}
