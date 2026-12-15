#include "config.hpp"
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <utility>

bool parse_color(std::string_view value, Rgba &color) {
  if ((value.size() != 7 && value.size() != 9) || value.front() != '#')
    return false;
  unsigned v;
  auto end = value.data() + value.size();
  auto result = std::from_chars(value.data() + 1, end, v, 16);
  if (result.ec != std::errc{} || result.ptr != end)
    return false;
  if (value.size() == 7)
    v = (v << 8) | 255;
  color = {(v >> 24) / 255.f, ((v >> 16) & 255) / 255.f, ((v >> 8) & 255) / 255.f, (v & 255) / 255.f};
  return true;
}

static std::string_view trim(std::string_view s) {
  auto start = s.find_first_not_of(" \t\r");
  if (start == s.npos)
    return {};
  return s.substr(start, s.find_last_not_of(" \t\r") - start + 1);
}

static bool assign(Config &cfg, std::string_view section, std::string_view key, std::string_view value) {
  auto number = [&](auto &out, double low, double high) {
    auto n = out;
    auto end = value.data() + value.size();
    auto begin = value.data() + (value.front() == '+');
    auto result = std::from_chars(begin, end, n);
    if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(n) || n < static_cast<decltype(n)>(low) ||
        n > high)
      return false;
    out = n;
    return true;
  };
  auto boolean = [&](bool &out) {
    if (value != "true" && value != "false")
      return false;
    out = value == "true";
    return true;
  };
  auto quoted = [&](std::string &out) {
    if (value.size() < 3 || (value.front() != '"' && value.front() != '\'') || value.back() != value.front())
      return false;
    out.clear();
    for (size_t i = 1; i < value.size() - 1; ++i) {
      char c = value[i];
      if (c == value.front())
        return false;
      if (c == '\\' && value.front() == '"') {
        if (++i >= value.size() - 1)
          return false;
        auto pos = std::string_view("btnfr\"\\").find(value[i]);
        if (pos == value.npos)
          return false;
        c = "\b\t\n\f\r\"\\"[pos];
      }
      out += c;
    }
    return true;
  };
  auto color = [&](Rgba &c) {
    std::string hex;
    return quoted(hex) && parse_color(hex, c);
  };
  if (section == "layout") {
    auto &settings = cfg.layout;
    if (key == "max_card_width")
      return number(settings.max_card_width, 1, 16384);
    if (key == "min_card_width")
      return number(settings.min_card_width, 1, 16384);
    if (key == "aspect_ratio")
      return number(settings.aspect_ratio, 0.1, 10);
    if (key == "gap")
      return number(settings.gap, 0, 4096);
    if (key == "margin")
      return number(settings.margin, 0, 4096);
    if (key == "max_screen_width_ratio")
      return number(settings.max_screen_width_ratio, 0.01, 1);
    if (key == "max_screen_height_ratio")
      return number(settings.max_screen_height_ratio, 0.01, 1);
    if (key == "max_visible_rows")
      return number(settings.max_visible_rows, 1, 128);
    if (key == "max_columns")
      return number(settings.max_columns, 1, 128);
    if (key == "corner_radius")
      return number(settings.corner_radius, 0, 4096);
    if (key == "close_size")
      return number(settings.close_size, 1, 4096);
    if (key == "close_inset")
      return number(settings.close_inset, 0, 4096);
    if (key == "close_radius")
      return number(settings.close_radius, 0, 4096);
  }
  if (section == "behavior") {
    auto &settings = cfg.behavior;
    if (key == "scope")
      return quoted(settings.scope) && (settings.scope == "workspace" || settings.scope == "all");
    if (key == "minimized_last")
      return boolean(settings.minimized_last);
    if (key == "close_button")
      return boolean(settings.close_button);
    if (key == "hover_selects")
      return boolean(settings.hover_selects);
    if (key == "tilt_strength")
      return number(settings.tilt_strength, 0, 10);
    if (key == "animations")
      return boolean(settings.animations);
    if (key == "animation_speed")
      return number(settings.animation_speed, 0.01, 100);
    if (key == "show_hud")
      return boolean(settings.show_hud);
    if (key == "live_capture")
      return boolean(settings.live_capture);
    if (key == "capture_scale_min")
      return number(settings.capture_scale_min, 0, 1);
    if (key == "capture_scale_max")
      return number(settings.capture_scale_max, 0, 1);
    if (key == "layer_namespace")
      return quoted(settings.layer_namespace);
  }
  if (section == "theme") {
    auto &settings = cfg.theme;
    if (key == "follow_compositor")
      return boolean(settings.follow_compositor);
    if (key == "background")
      return color(settings.background);
    if (key == "card_background")
      return color(settings.card_background);
    if (key == "accent")
      return color(settings.accent);
    if (key == "error")
      return color(settings.error);
    if (key == "text_primary")
      return color(settings.text_primary);
    if (key == "text_muted")
      return color(settings.text_muted);
    if (key == "font_title")
      return quoted(settings.font_title);
    if (key == "font_chip")
      return quoted(settings.font_chip);
    if (key == "hud_height")
      return number(settings.hud_height, 1, 2048);
    if (key == "hud_gap")
      return number(settings.hud_gap, 0, 4096);
  }

  return false;
}

static bool parse_line(Config &cfg, std::string &section, std::string_view s) {
  char quote = 0;
  for (size_t i = 0; i < s.size(); ++i) {
    if (quote) {
      if (quote == '"' && s[i] == '\\')
        ++i;
      else if (s[i] == quote)
        quote = 0;
    } else if (s[i] == '"' || s[i] == '\'')
      quote = s[i];
    else if (s[i] == '#') {
      s = s.substr(0, i);
      break;
    }
  }
  s = trim(s);
  if (s.empty())
    return true;
  if (s.front() == '[' && s.back() == ']') {
    section = trim(s.substr(1, s.size() - 2));
    return section == "layout" || section == "behavior" || section == "theme";
  }
  auto pos = s.find('=');
  if (pos == s.npos || quote)
    return false;
  auto val = trim(s.substr(pos + 1));
  return !val.empty() && assign(cfg, section, trim(s.substr(0, pos)), val);
}

ConfigFile::ConfigFile(std::string path) : path_(std::move(path)) {
  if (!path_.empty())
    return;
  if (auto root = std::getenv("XDG_CONFIG_HOME"); root && *root)
    path_ = root;
  else if (auto home = std::getenv("HOME"); home && *home)
    path_ = std::string(home) + "/.config";
  else
    return;
  path_ += "/wlskim/config.toml";
}

const Config &ConfigFile::reload() {
  struct stat st{};
  if (stat(path_.c_str(), &st) < 0) {
    if (errno == ENOENT && last_.st_ino) {
      config_ = {};
      last_ = {};
    }
    return config_;
  }
  if (st.st_ino == last_.st_ino && st.st_mtim.tv_sec == last_.st_mtim.tv_sec &&
      st.st_mtim.tv_nsec == last_.st_mtim.tv_nsec && st.st_size == last_.st_size)
    return config_;
  if (!S_ISREG(st.st_mode))
    return config_;
  std::ifstream in(path_);
  if (!in) {
    std::fprintf(stderr, "wlskimd: cannot read %s\n", path_.c_str());
    return config_;
  }
  last_ = st;
  Config next;
  std::string line, section;
  int n = 0;
  while (std::getline(in, line)) {
    ++n;
    if (!parse_line(next, section, line)) {
      std::fprintf(stderr, "wlskimd: invalid config at %s:%d, keeping previous settings\n", path_.c_str(), n);
      return config_;
    }
  }
  if (in.bad() || next.layout.min_card_width > next.layout.max_card_width ||
      next.behavior.capture_scale_min > next.behavior.capture_scale_max) {
    std::fprintf(stderr, "wlskimd: invalid config in %s, keeping previous settings\n", path_.c_str());
    return config_;
  }
  config_ = std::move(next);
  return config_;
}
