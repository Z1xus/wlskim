#pragma once
#include "types.hpp"
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

struct wl_output;
struct wl_seat;
struct zwlr_foreign_toplevel_manager_v1;
struct zwlr_foreign_toplevel_handle_v1;

struct ForeignInfo {
  std::string identifier, app_id, title;
};

class UmbrielIpc {
public:
  ~UmbrielIpc();

  bool connect_subscribe(const std::string &sock_path);
  void disconnect();
  int fd() const { return fd_; }

  bool handle_readable();
  bool focus_window(const std::string &window_id) const;
  bool close_window(const std::string &window_id) const;

  const std::vector<WindowInfo> &windows() const { return windows_; }
  const std::string &active_workspace() const { return active_workspace_; }
  const std::string &focused_output() const { return focused_output_; }
  void apply_theme(Theme &theme) const;

private:
  bool send_window_action(const char *action, const std::string &window_id) const;
  void process_line(const std::string &line);
  void parse_windows_event(const std::string &line);
  void parse_workspaces_event(const std::string &line);
  void parse_theme_event(const std::string &line);

  std::string sock_path_;
  int fd_ = -1;
  std::string rx_buf_;
  std::vector<WindowInfo> windows_;
  std::string active_workspace_;
  std::string focused_output_;
  std::optional<Rgba> background_, accent_, primary_, muted_, error_;
};

class WlrBackend {
public:
  void bind(zwlr_foreign_toplevel_manager_v1 *manager);
  void destroy();
  bool available() const { return manager_ != nullptr; }
  bool sync(const std::unordered_map<wl_output *, std::string> &outputs);
  void correlate(const std::vector<const ForeignInfo *> &handles);
  std::string identifier(const std::string &id) const;
  bool focus_window(const std::string &id, wl_seat *seat) const;
  bool close_window(const std::string &id) const;
  const std::vector<WindowInfo> &windows() const { return windows_; }
  const std::string &focused_output() const { return focused_output_; }

private:
  struct Entry {
    zwlr_foreign_toplevel_handle_v1 *handle = nullptr;
    WindowInfo pending, info;
    std::vector<wl_output *> outputs;
    wl_output *output = nullptr;
    std::string match;
    uint64_t rank = 0;
    bool changed = false;
  };
  void add(zwlr_foreign_toplevel_handle_v1 *handle);
  const Entry *lookup(const std::string &id) const;
  zwlr_foreign_toplevel_manager_v1 *manager_ = nullptr;
  std::vector<std::unique_ptr<Entry>> entries_;
  std::vector<WindowInfo> windows_;
  uint64_t serial_ = 0;
  std::string focused_output_;
};
