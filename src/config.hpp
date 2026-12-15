#pragma once
#include "types.hpp"
#include <string_view>
#include <sys/stat.h>

bool parse_color(std::string_view value, Rgba &color);

class ConfigFile {
public:
  explicit ConfigFile(std::string path);
  const Config &reload();

private:
  std::string path_;
  struct stat last_{};
  Config config_;
};
