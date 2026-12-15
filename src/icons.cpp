#include "icons.hpp"

#include <algorithm>
#include <array>
#include <cairo/cairo.h>
#include <cctype>
#include <cstdlib>
#include <dlfcn.h>
#include <fstream>
#include <librsvg/rsvg.h>
#include <png.h>
#include <sstream>
#include <string_view>

namespace fs = std::filesystem;

static std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

static std::string tail(const std::string &s) {
  size_t dot = s.rfind('.');
  return dot == std::string::npos ? s : s.substr(dot + 1);
}

static std::string steam_game_id(const std::string &app_id) {
  constexpr std::string_view kPrefix = "steam_app_";
  return app_id.starts_with(kPrefix) ? app_id.substr(kPrefix.size()) : std::string();
}

static int icon_score(const fs::path &p) {
  if (p.extension() == ".svg") {
    return 1000;
  }
  fs::path d = p.parent_path();
  for (int i = 0; i < 3 && d.has_filename(); ++i, d = d.parent_path()) {
    const char *name = d.filename().c_str();
    char *end = nullptr;
    long s = std::strtol(name, &end, 10);
    if (end != name && s > 0) {
      return s == 256 ? 600 : (s > 256 ? 500 : static_cast<int>(s));
    }
  }
  return 90;
}

static IconPtr decode_svg(const std::string &path) {
  static void *library = dlopen("librsvg-2.so.2", RTLD_LOCAL | RTLD_NOW);
  if (!library)
    return nullptr;
  static auto load =
      reinterpret_cast<decltype(&rsvg_handle_new_from_file)>(dlsym(library, "rsvg_handle_new_from_file"));
  static auto render =
      reinterpret_cast<decltype(&rsvg_handle_render_document)>(dlsym(library, "rsvg_handle_render_document"));
  if (!load || !render)
    return nullptr;
  RsvgHandle *svg = load(path.c_str(), nullptr);
  if (!svg)
    return nullptr;
  auto *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, kIconPx, kIconPx);
  cairo_t *cr = cairo_create(surface);
  RsvgRectangle viewport{0, 0, kIconPx, kIconPx};
  bool ok = render(svg, cr, &viewport, nullptr);
  cairo_destroy(cr);
  g_object_unref(svg);
  cairo_surface_flush(surface);
  IconPtr icon;
  if (ok)
    icon = icon_from_argb(cairo_image_surface_get_data(surface), kIconPx, kIconPx,
                          cairo_image_surface_get_stride(surface));
  cairo_surface_destroy(surface);
  return icon;
}

static IconPtr decode(const std::string &path) {
  if (path.ends_with(".svg"))
    return decode_svg(path);
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  if (!png_image_begin_read_from_file(&image, path.c_str()))
    return nullptr;
  if (image.width > 4096 || image.height > 4096) {
    png_image_free(&image);
    return nullptr;
  }
  image.format = PNG_FORMAT_BGRA;
  std::vector<uint8_t> pixels(PNG_IMAGE_SIZE(image));
  if (!png_image_finish_read(&image, nullptr, pixels.data(), 0, nullptr))
    return nullptr;
  for (size_t i = 0; i < pixels.size(); i += 4) {
    unsigned a = pixels[i + 3];
    for (int c = 0; c < 3; ++c)
      pixels[i + c] = (pixels[i + c] * a + 127) / 255;
  }
  return icon_from_argb(pixels.data(), image.width, image.height, image.width * 4);
}

IconPtr icon_from_argb(const uint8_t *data, int w, int h, int stride, bool opaque) {
  if (!data || w <= 0 || h <= 0 || stride / 4 < w)
    return nullptr;
  cairo_surface_t *src = cairo_image_surface_create_for_data(
      const_cast<uint8_t *>(data), opaque ? CAIRO_FORMAT_RGB24 : CAIRO_FORMAT_ARGB32, w, h, stride);
  cairo_surface_t *dst = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, kIconPx, kIconPx);
  cairo_t *cr = cairo_create(dst);
  double s = static_cast<double>(kIconPx) / std::max(w, h);
  cairo_translate(cr, (kIconPx - w * s) * 0.5, (kIconPx - h * s) * 0.5);
  cairo_scale(cr, s, s);
  cairo_set_source_surface(cr, src, 0, 0);
  cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
  cairo_paint(cr);
  cairo_destroy(cr);
  cairo_surface_flush(dst);

  auto icon = std::make_shared<Icon>();
  icon->w = kIconPx;
  icon->h = kIconPx;
  icon->rgba.resize(static_cast<size_t>(kIconPx) * kIconPx * 4);
  const uint8_t *px = cairo_image_surface_get_data(dst);
  int ds = cairo_image_surface_get_stride(dst);
  for (int y = 0; y < kIconPx; ++y) {
    const uint8_t *row = px + static_cast<size_t>(y) * ds;
    uint8_t *out = icon->rgba.data() + static_cast<size_t>(y) * kIconPx * 4;
    for (int x = 0; x < kIconPx; ++x) {
      out[x * 4 + 0] = row[x * 4 + 2];
      out[x * 4 + 1] = row[x * 4 + 1];
      out[x * 4 + 2] = row[x * 4 + 0];
      out[x * 4 + 3] = row[x * 4 + 3];
    }
  }
  cairo_surface_destroy(dst);
  cairo_surface_destroy(src);
  return icon;
}

void IconCache::scan() {
  std::vector<fs::path> dirs, roots;
  auto add = [&](const fs::path &dir) {
    if (!dir.is_absolute() || std::find(dirs.begin(), dirs.end(), dir) != dirs.end())
      return;
    dirs.push_back(dir);
    roots.push_back(dir / "icons");
    roots.push_back(dir / "pixmaps");
  };
  if (auto xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg)
    add(xdg);
  if (auto home = std::getenv("HOME"); home && *home) {
    auto local = fs::path(home) / ".local/share";
    add(local);
    add(local / "flatpak/exports/share");
    roots.push_back(fs::path(home) / ".icons");
  }
  const char *xdg = std::getenv("XDG_DATA_DIRS");
  std::istringstream paths(xdg && *xdg ? xdg : "/usr/local/share:/usr/share");
  for (std::string path; std::getline(paths, path, ':');)
    add(path);
  add("/var/lib/flatpak/exports/share");
  for (const auto &dir : dirs) {
    std::error_code ec;
    fs::recursive_directory_iterator it(dir / "applications", fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
      const auto &e = *it;
      if (e.path().extension() == ".desktop" && e.is_regular_file(ec)) {
        add_desktop(e.path());
      }
    }
  }

  static constexpr std::array<std::string_view, 12> kSkip = {"actions", "animations", "categories",  "cursors",
                                                             "devices", "emblems",    "emotes",      "mimetypes",
                                                             "places",  "status",     "preferences", "symbolic"};
  for (const auto &root : roots) {
    std::error_code ec;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
      const fs::path &p = it->path();
      std::string name = p.filename().string();
      if (it->is_directory(ec)) {
        if (std::find(kSkip.begin(), kSkip.end(), name) != kSkip.end()) {
          it.disable_recursion_pending();
        }
        continue;
      }
      std::string ext = p.extension().string();
      std::string stem = p.stem().string();
      if ((ext != ".png" && ext != ".svg") || stem.ends_with("-symbolic")) {
        continue;
      }
      if (p.parent_path() != root && p.native().find("/apps/") == std::string::npos &&
          p.native().find("/applications/") == std::string::npos) {
        continue;
      }
      int score = icon_score(p);
      auto [slot, added] = paths_.try_emplace(stem, score, p.string());
      if (!added && score > slot->second.first) {
        slot->second = {score, p.string()};
      }
    }
  }
}

void IconCache::add_desktop(const fs::path &path) {
  std::ifstream in(path);
  std::string line;
  std::string wm_class;
  Entry e;
  bool main = false;
  while (std::getline(in, line)) {
    if (line.starts_with('[')) {
      if (main) {
        break;
      }
      main = line == "[Desktop Entry]";
    } else if (!main) {
      continue;
    } else if (line.starts_with("Icon=")) {
      e.icon = line.substr(5);
    } else if (line.starts_with("Name=")) {
      e.name = line.substr(5);
    } else if (line.starts_with("StartupWMClass=")) {
      wm_class = line.substr(15);
    }
  }
  if (e.icon.empty() && e.name.empty()) {
    return;
  }
  std::string id = path.stem().string();
  by_id_.try_emplace(lower(id), e);
  by_tail_.try_emplace(lower(tail(id)), e);
  if (!wm_class.empty()) {
    by_wmclass_.try_emplace(lower(wm_class), e);
  }
}

const IconCache::Entry *IconCache::find_entry(const std::string &app_id) const {
  if (app_id.empty()) {
    return nullptr;
  }
  std::string key = lower(app_id);
  for (const auto *map : {&by_id_, &by_wmclass_}) {
    if (auto it = map->find(key); it != map->end()) {
      return &it->second;
    }
  }
  auto it = by_tail_.find(lower(tail(app_id)));
  return it != by_tail_.end() ? &it->second : nullptr;
}

IconPtr IconCache::for_name(const std::string &name) {
  if (name.empty()) {
    return nullptr;
  }
  if (auto it = by_name_.find(name); it != by_name_.end()) {
    return it->second;
  }
  IconPtr icon;
  if (name.front() == '/') {
    icon = decode(name);
  } else if (auto it = paths_.find(name); it != paths_.end()) {
    icon = decode(it->second.second);
  }
  by_name_[name] = icon;
  return icon;
}

IconPtr IconCache::for_app(const std::string &app_id) {
  if (auto it = by_app_.find(app_id); it != by_app_.end()) {
    return it->second;
  }
  IconPtr icon;
  if (const Entry *e = find_entry(app_id)) {
    icon = for_name(e->icon);
  }
  if (!icon) {
    icon = for_name(app_id);
  }
  if (std::string game = steam_game_id(app_id); !icon && !game.empty()) {
    icon = for_name("steam_icon_" + game);
    if (!icon) {
      icon = for_app("steam");
    }
  }
  by_app_[app_id] = icon;
  return icon;
}

std::string IconCache::app_name(const std::string &app_id) const {
  const Entry *e = find_entry(steam_game_id(app_id).empty() ? app_id : "steam");
  return e ? e->name : std::string();
}
