#include "backend.hpp"
#include "config.hpp"
#include "json_util.hpp"
#include <charconv>
#include <glib.h>
#include <string_view>
#include <sys/time.h>

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int connect_unix(const std::string &path, bool nonblock) {
  int flags = SOCK_STREAM | SOCK_CLOEXEC | (nonblock ? SOCK_NONBLOCK : 0);
  int fd = socket(AF_UNIX, flags, 0);
  if (fd < 0) {
    return -1;
  }
  timeval timeout{0, 50000};
  if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) ||
      setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout))) {
    close(fd);
    return -1;
  }
  struct sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  if (path.size() >= sizeof(addr.sun_path)) {
    close(fd);
    return -1;
  }
  std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
  if (connect(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
    close(fd);
    return -1;
  }
  return fd;
}

static bool write_all(int fd, const char *data, size_t len) {
  size_t off = 0;
  while (off < len) {
    ssize_t n = send(fd, data + off, len - off, MSG_NOSIGNAL);
    if (n == 0)
      return false;
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    off += static_cast<size_t>(n);
  }
  return true;
}

static std::string quote_json(std::string_view input) {
  static constexpr char hex[] = "0123456789abcdef";
  std::string out = "\"";
  for (unsigned char c : input) {
    if (c < 32) {
      out += "\\u00";
      out += hex[c >> 4];
      out += hex[c & 15];
    } else {
      if (c == '"' || c == '\\')
        out += '\\';
      out += c;
    }
  }
  return out + '"';
}

UmbrielIpc::~UmbrielIpc() { disconnect(); }

bool UmbrielIpc::connect_subscribe(const std::string &sock_path) {
  disconnect();
  sock_path_ = sock_path;
  int sock = connect_unix(sock_path_, true);
  if (sock < 0) {
    return false;
  }
  static constexpr char kSub[] = R"({"cmd":"subscribe","events":["windows","workspaces","theme"]})"
                                 "\n";
  if (!write_all(sock, kSub, sizeof(kSub) - 1)) {
    close(sock);
    return false;
  }
  fd_ = sock;
  return true;
}

void UmbrielIpc::disconnect() {
  if (fd_ >= 0) {
    close(fd_);
    fd_ = -1;
  }
  rx_buf_.clear();
  windows_.clear();
  active_workspace_.clear();
  focused_output_.clear();
  background_.reset();
  accent_.reset();
  primary_.reset();
  muted_.reset();
  error_.reset();
}

bool UmbrielIpc::handle_readable() {
  if (fd_ < 0) {
    return false;
  }
  bool changed = false;
  char tmp[16384];
  for (int batch = 0; batch < 32; ++batch) {
    ssize_t n = read(fd_, tmp, sizeof(tmp));
    if (n > 0) {
      rx_buf_.append(tmp, static_cast<size_t>(n));
      if (rx_buf_.size() > 16 * 1024 * 1024) {
        disconnect();
        return true;
      }
      continue;
    }
    if (n == 0) {
      disconnect();
      return changed;
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      break;
    }
    disconnect();
    return changed;
  }
  size_t pos = 0;
  for (;;) {
    size_t nl = rx_buf_.find('\n', pos);
    if (nl == std::string::npos) {
      break;
    }
    std::string line = rx_buf_.substr(pos, nl - pos);
    pos = nl + 1;
    if (!line.empty()) {
      process_line(line);
      changed = true;
    }
  }
  if (pos > 0) {
    rx_buf_.erase(0, pos);
  }
  return changed;
}

void UmbrielIpc::process_line(const std::string &line) {
  std::string ev;
  if (!get_string(line, 0, line.size(), "event", ev)) {
    return;
  }
  if (ev == "windows") {
    parse_windows_event(line);
  } else if (ev == "workspaces") {
    parse_workspaces_event(line);
  } else if (ev == "theme") {
    parse_theme_event(line);
  }
}

void UmbrielIpc::parse_windows_event(const std::string &line) {
  size_t data_pos = 0;
  if (!find_key_in_object(line, 0, line.size(), "data", data_pos)) {
    return;
  }
  if (data_pos >= line.size() || line[data_pos] != '[') {
    return;
  }
  std::vector<WindowInfo> next;
  size_t i = skip_ws(line, data_pos + 1);
  while (i < line.size() && line[i] != ']') {
    if (line[i] != '{') {
      break;
    }
    size_t end = skip_json_value(line, i);
    WindowInfo w;
    get_string(line, i, end, "id", w.id);
    get_string(line, i, end, "app_id", w.app_id);
    get_string(line, i, end, "title", w.title);
    get_string(line, i, end, "workspace", w.workspace);
    get_string(line, i, end, "output", w.output);
    get_int(line, i, end, "w", w.w);
    get_int(line, i, end, "h", w.h);
    get_bool(line, i, end, "focused", w.focused);
    get_bool(line, i, end, "minimized", w.minimized);
    get_bool(line, i, end, "xwayland", w.xwayland);
    if (!w.id.empty()) {
      next.push_back(std::move(w));
    }
    i = skip_ws(line, end);
    if (i < line.size() && line[i] == ',') {
      i = skip_ws(line, i + 1);
    }
  }
  windows_ = std::move(next);
}

void UmbrielIpc::parse_workspaces_event(const std::string &line) {
  active_workspace_.clear();
  focused_output_.clear();
  size_t data_pos = 0;
  if (!find_key_in_object(line, 0, line.size(), "data", data_pos)) {
    return;
  }
  if (data_pos >= line.size() || line[data_pos] != '[') {
    return;
  }
  size_t i = skip_ws(line, data_pos + 1);
  while (i < line.size() && line[i] != ']') {
    if (line[i] != '{') {
      break;
    }
    size_t end = skip_json_value(line, i);
    bool focused = false;
    if (get_bool(line, i, end, "focused", focused) && focused) {
      get_string(line, i, end, "id", active_workspace_);
      get_string(line, i, end, "output", focused_output_);
    }
    i = skip_ws(line, end);
    if (i < line.size() && line[i] == ',') {
      i = skip_ws(line, i + 1);
    }
  }
}

void UmbrielIpc::parse_theme_event(const std::string &line) {
  size_t data_pos = 0;
  if (!find_key_in_object(line, 0, line.size(), "data", data_pos)) {
    return;
  }
  size_t data_end = skip_json_value(line, data_pos);
  auto read = [&](const char *key, std::optional<Rgba> &dst) {
    std::string hex;
    Rgba c;
    if (get_string(line, data_pos, data_end, key, hex) && parse_color(hex, c))
      dst = c;
  };
  read("background", background_);
  read("accent_primary", accent_);
  read("text_primary", primary_);
  read("text_muted", muted_);
  read("error", error_);
}

void UmbrielIpc::apply_theme(Theme &theme) const {
  if (!theme.follow_compositor)
    return;
  if (background_) {
    auto c = *background_;
    theme.background = {c.r, c.g, c.b, .8f};
    theme.card_background = {c.r + .04f, c.g + .04f, c.b + .04f, 230 / 255.f};
  }
  if (accent_)
    theme.accent = *accent_;
  if (primary_)
    theme.text_primary = *primary_;
  if (muted_)
    theme.text_muted = *muted_;
  if (error_)
    theme.error = *error_;
}

bool UmbrielIpc::send_window_action(const char *action, const std::string &window_id) const {
  if (sock_path_.empty() || window_id.empty()) {
    return false;
  }
  int sock = connect_unix(sock_path_, false);
  if (sock < 0) {
    return false;
  }
  std::string msg =
      R"({"cmd":"action","action":)" + quote_json(action) + R"(,"window":)" + quote_json(window_id) + "}\n";
  bool ok = write_all(sock, msg.data(), msg.size());
  shutdown(sock, SHUT_WR);
  char resp[256];
  ssize_t n = read(sock, resp, sizeof(resp));
  close(sock);
  return ok && n >= 0;
}

bool UmbrielIpc::focus_window(const std::string &window_id) const {
  return send_window_action("window-focus", window_id);
}

bool UmbrielIpc::close_window(const std::string &window_id) const {
  return send_window_action("window-close", window_id);
}
