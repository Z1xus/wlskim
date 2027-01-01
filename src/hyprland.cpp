#include "hyprland.hpp"
#include "backend.hpp"
#include "json_util.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>

namespace {

bool connect_socket(const std::string &path, int &fd) {
  if (path.size() >= sizeof(sockaddr_un::sun_path))
    return false;
  fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0)
    return false;
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
  if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
    close(fd);
    fd = -1;
    return false;
  }
  timeval timeout{1, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
  return true;
}

bool hyprland_ipc(const char *request, std::string &out) {
  const char *runtime = std::getenv("XDG_RUNTIME_DIR");
  const char *sig = std::getenv("HYPRLAND_INSTANCE_SIGNATURE");
  if (!sig || !*sig)
    return false;
  int fd = -1;
  if (runtime && *runtime) {
    std::string base = std::string(runtime) + "/hypr/" + sig;
    if (!connect_socket(base + "/.socket.sock", fd))
      fd = -1;
  }
  if (fd < 0) {
    std::string base = std::string("/tmp/hypr/") + sig;
    if (!connect_socket(base + "/.socket.sock", fd))
      return false;
  }

  std::string_view req(request);
  while (!req.empty()) {
    ssize_t n = send(fd, req.data(), req.size(), MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      close(fd);
      return false;
    }
    req.remove_prefix(static_cast<size_t>(n));
  }
  out.clear();
  constexpr size_t kMaxResponse = 16 * 1024 * 1024;
  char buf[4096];
  while (true) {
    ssize_t n = recv(fd, buf, sizeof(buf), 0);
    if (n > 0) {
      if (static_cast<size_t>(n) > kMaxResponse - out.size()) {
        close(fd);
        return false;
      }
      out.append(buf, static_cast<size_t>(n));
      continue;
    }
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0) {
      close(fd);
      return false;
    }
    break;
  }
  close(fd);
  return true;
}

} // namespace

HyprSnapshot query_hyprland() {
  HyprSnapshot snap;
  std::string active_raw;
  if (!hyprland_ipc("j/activeworkspace", active_raw) ||
      !get_string(active_raw, 0, active_raw.size(), "name", snap.active_workspace) || snap.active_workspace.empty())
    return snap;

  std::string clients_raw;
  if (!hyprland_ipc("j/clients", clients_raw))
    return snap;
  size_t i = skip_ws(clients_raw, 0);
  if (i >= clients_raw.size() || clients_raw[i] != '[')
    return snap;
  ++i;
  while (true) {
    i = skip_ws(clients_raw, i);
    if (i >= clients_raw.size() || clients_raw[i] != '{')
      break;
    size_t end = skip_json_value(clients_raw, i);
    HyprClient c;
    get_string(clients_raw, i, end, "stableId", c.stable_id);
    get_string(clients_raw, i, end, "class", c.app_id);
    get_string(clients_raw, i, end, "title", c.title);
    get_bool(clients_raw, i, end, "focused", c.focused);
    size_t ws_pos = 0;
    if (find_key_in_object(clients_raw, i, end, "workspace", ws_pos)) {
      size_t ws_end = skip_json_value(clients_raw, ws_pos);
      if (!get_string(clients_raw, ws_pos, ws_end, "name", c.workspace)) {
        int ws_id = 0;
        if (get_int(clients_raw, ws_pos, ws_end, "id", ws_id))
          c.workspace = std::to_string(ws_id);
      }
    }
    snap.clients.push_back(std::move(c));
    i = skip_ws(clients_raw, end);
    if (i < clients_raw.size() && clients_raw[i] == ',')
      ++i;
  }
  snap.ok = true;
  return snap;
}

void assign_hyprland_workspaces(std::vector<WindowInfo> &windows, const HyprSnapshot &snap, const WlrBackend &wlr) {
  if (!snap.ok)
    return;
  std::vector<bool> used(snap.clients.size(), false);

  // Hyprland's ext-foreign-toplevel-list identifier is the same stableId reported by its IPC.
  for (auto &w : windows) {
    const std::string id = wlr.identifier(w.id);
    if (id.empty())
      continue;
    for (size_t i = 0; i < snap.clients.size(); ++i) {
      if (used[i] || snap.clients[i].stable_id != id)
        continue;
      w.workspace = snap.clients[i].workspace;
      used[i] = true;
      break;
    }
  }

  auto pick = [&](WindowInfo &w, bool need_class, bool need_title) {
    if (!w.workspace.empty())
      return;
    size_t best = snap.clients.size();
    int best_score = -1;
    for (size_t i = 0; i < snap.clients.size(); ++i) {
      if (used[i])
        continue;
      const auto &c = snap.clients[i];
      if (need_class && c.app_id != w.app_id)
        continue;
      if (need_title && c.title != w.title)
        continue;
      int score = 0;
      if (c.app_id == w.app_id)
        score += 4;
      if (c.title == w.title)
        score += 2;
      if (!need_class && !need_title && score == 0)
        continue;
      if (c.focused == w.focused)
        score += 1;
      if (score > best_score) {
        best_score = score;
        best = i;
      }
    }
    if (best < snap.clients.size()) {
      w.workspace = snap.clients[best].workspace;
      used[best] = true;
    }
  };
  for (auto &w : windows)
    if (w.focused)
      pick(w, true, true);
  for (auto &w : windows)
    pick(w, true, true);
  for (auto &w : windows)
    pick(w, true, false);
  for (auto &w : windows)
    pick(w, false, true);
}
