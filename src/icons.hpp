#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

constexpr int kIconPx = 128;

struct Icon {
  int w = 0;
  int h = 0;
  std::vector<uint8_t> rgba;
};
using IconPtr = std::shared_ptr<const Icon>;

IconPtr icon_from_argb(const uint8_t *data, int w, int h, int stride, bool opaque = false);

class IconCache {
public:
  void scan();
  IconPtr for_app(const std::string &app_id);
  IconPtr for_name(const std::string &name);
  std::string app_name(const std::string &app_id) const;

private:
  struct Entry {
    std::string icon;
    std::string name;
  };
  void add_desktop(const std::filesystem::path &path);
  const Entry *find_entry(const std::string &app_id) const;

  std::unordered_map<std::string, Entry> by_id_;
  std::unordered_map<std::string, Entry> by_wmclass_;
  std::unordered_map<std::string, Entry> by_tail_;
  std::unordered_map<std::string, std::pair<int, std::string>> paths_;
  std::unordered_map<std::string, IconPtr> by_name_;
  std::unordered_map<std::string, IconPtr> by_app_;
};
