#include "daemon.hpp"
#include "cursor-shape-v1-client-protocol.h"
#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "hyprland.hpp"
#include "linux-dmabuf-v1-client-protocol.h"
#include "umbriel-capture-scale-v1-client-protocol.h"
#include "umbriel-toplevel-icon-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"
#define namespace wl_namespace
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <drm_fourcc.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

struct DragProbe {
  Daemon *daemon = nullptr;
  wl_buffer *buffer = nullptr;
  wl_surface *surface = nullptr;
  wp_viewport *viewport = nullptr;
  zwlr_layer_surface_v1 *layer = nullptr;
  wl_callback *frame = nullptr;
  bool done = false;
};

struct OutputInfo {
  wl_output *output = nullptr;
  uint32_t global_name = 0;
  std::string name;
  int width = 1920;
  int height = 1080;
  int scale = 1;
  bool dirty = true;
  int transform = 0;
};

struct ForeignToplevel {
  ext_foreign_toplevel_handle_v1 *handle = nullptr;
  umbriel_capture_scale_v1 *scale_ctrl = nullptr;
  bool source_ever_requested = false, closed = false, changed = false;
  wl_fixed_t scale = -1;
  ForeignInfo pending, info;
  ~ForeignToplevel() {
    if (scale_ctrl)
      umbriel_capture_scale_v1_destroy(scale_ctrl);
    ext_foreign_toplevel_handle_v1_destroy(handle);
  }
};

struct SwitcherItem {
  WindowInfo info;
  ForeignToplevel *toplevel = nullptr;
  std::unique_ptr<LiveCapture> capture;
  Motion motion;
  umbriel_toplevel_icon_v1 *icon_obj = nullptr;
  std::string icon_name, pending_name;
  IconPtr pixels, icon;
  GLuint icon_tex = 0;
  bool icon_has_buf = false, icon_dirty = true, monogram = false;
  void detach() {
    capture.reset();
    motion.live_a = 0;
    if (icon_obj)
      umbriel_toplevel_icon_v1_destroy(icon_obj);
    icon_obj = nullptr;
    toplevel = nullptr;
    pixels.reset();
    icon_name.clear();
    pending_name.clear();
    icon_has_buf = false;
    icon_dirty = true;
  }
};

static volatile sig_atomic_t running = 1;
static void on_signal(int) { running = 0; }
constexpr double kRepeatInterval = .12;
constexpr double kDragProbeTimeout = .25;
constexpr double kDragHideDelay = .85;

static double mono_now() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
}

void reg_global(void *d, wl_registry *r, uint32_t n, const char *i, uint32_t v) {
  static_cast<Daemon *>(d)->on_global(r, n, i, v);
}
void reg_remove(void *d, wl_registry *, uint32_t n) { static_cast<Daemon *>(d)->on_global_remove(n); }
const wl_registry_listener kRegListener = {.global = reg_global, .global_remove = reg_remove};

void out_geom(void *d, wl_output *, int32_t, int32_t, int32_t, int32_t, int32_t, const char *, const char *,
              int32_t transform) {
  static_cast<OutputInfo *>(d)->transform = transform;
}
void out_mode(void *d, wl_output *, uint32_t flags, int32_t w, int32_t h, int32_t) {
  if ((flags & WL_OUTPUT_MODE_CURRENT) != 0) {
    auto *o = static_cast<OutputInfo *>(d);
    o->width = w;
    o->height = h;
  }
}
void out_done(void *d, wl_output *) { static_cast<OutputInfo *>(d)->dirty = true; }
void out_scale(void *d, wl_output *, int32_t factor) { static_cast<OutputInfo *>(d)->scale = std::max(1, factor); }
void out_name(void *d, wl_output *, const char *name) { static_cast<OutputInfo *>(d)->name = name ? name : ""; }
void out_desc(void *, wl_output *, const char *) {}
const wl_output_listener kOutListener = {
    .geometry = out_geom,
    .mode = out_mode,
    .done = out_done,
    .scale = out_scale,
    .name = out_name,
    .description = out_desc,
};

using Handle = ext_foreign_toplevel_handle_v1;
constexpr ext_foreign_toplevel_handle_v1_listener kTlHandleListener = {
    .closed = [](void *d, Handle *) { static_cast<ForeignToplevel *>(d)->closed = true; },
    .done =
        [](void *d, Handle *) {
          auto *tl = static_cast<ForeignToplevel *>(d);
          tl->info = tl->pending;
          tl->changed = true;
        },
    .title = [](void *d, Handle *, const char *s) { static_cast<ForeignToplevel *>(d)->pending.title = s ? s : ""; },
    .app_id = [](void *d, Handle *, const char *s) { static_cast<ForeignToplevel *>(d)->pending.app_id = s ? s : ""; },
    .identifier = [](void *d, Handle *,
                     const char *s) { static_cast<ForeignToplevel *>(d)->pending.identifier = s ? s : ""; }};
constexpr umbriel_capture_scale_v1_listener kScaleListener = {.closed = [](void *d, umbriel_capture_scale_v1 *scale) {
  umbriel_capture_scale_v1_destroy(scale);
  static_cast<ForeignToplevel *>(d)->scale_ctrl = nullptr;
}};
void tl_list_added(void *d, ext_foreign_toplevel_list_v1 *, ext_foreign_toplevel_handle_v1 *h) {
  static_cast<Daemon *>(d)->on_toplevel_added(h);
}
void tl_list_finished(void *, ext_foreign_toplevel_list_v1 *) {}
const ext_foreign_toplevel_list_v1_listener kTlListListener = {
    .toplevel = tl_list_added,
    .finished = tl_list_finished,
};

void seat_caps(void *d, wl_seat *, uint32_t caps) { static_cast<Daemon *>(d)->on_seat_caps(caps); }
void seat_name(void *, wl_seat *, const char *) {}
const wl_seat_listener kSeatListener = {.capabilities = seat_caps, .name = seat_name};

void kbd_keymap(void *d, wl_keyboard *, uint32_t f, int32_t fd, uint32_t s) {
  static_cast<Daemon *>(d)->on_keymap(f, fd, s);
}
void kbd_enter(void *d, wl_keyboard *, uint32_t, wl_surface *, wl_array *) { static_cast<Daemon *>(d)->on_kbd_enter(); }
void kbd_leave(void *d, wl_keyboard *, uint32_t, wl_surface *) { static_cast<Daemon *>(d)->on_kbd_leave(); }
void kbd_key(void *d, wl_keyboard *, uint32_t, uint32_t, uint32_t k, uint32_t st) {
  static_cast<Daemon *>(d)->on_kbd_key(k, st);
}
void kbd_mods(void *d, wl_keyboard *, uint32_t, uint32_t dep, uint32_t lat, uint32_t loc, uint32_t grp) {
  static_cast<Daemon *>(d)->on_kbd_mods(dep, lat, loc, grp);
}
void kbd_repeat(void *d, wl_keyboard *, int32_t, int32_t delay) { static_cast<Daemon *>(d)->on_kbd_repeat_info(delay); }
const wl_keyboard_listener kKbdListener = {
    .keymap = kbd_keymap,
    .enter = kbd_enter,
    .leave = kbd_leave,
    .key = kbd_key,
    .modifiers = kbd_mods,
    .repeat_info = kbd_repeat,
};

void ptr_enter(void *d, wl_pointer *, uint32_t serial, wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy) {
  static_cast<Daemon *>(d)->on_ptr_enter(surface, serial, wl_fixed_to_double(sx), wl_fixed_to_double(sy));
}
void ptr_leave(void *d, wl_pointer *, uint32_t, wl_surface *surface) {
  static_cast<Daemon *>(d)->on_ptr_leave(surface);
}
void ptr_motion(void *d, wl_pointer *, uint32_t, wl_fixed_t sx, wl_fixed_t sy) {
  static_cast<Daemon *>(d)->on_ptr_motion(wl_fixed_to_double(sx), wl_fixed_to_double(sy));
}
void ptr_button(void *d, wl_pointer *, uint32_t, uint32_t, uint32_t b, uint32_t st) {
  static_cast<Daemon *>(d)->on_ptr_button(b, st);
}
void ptr_axis(void *d, wl_pointer *, uint32_t, uint32_t axis, wl_fixed_t val) {
  static_cast<Daemon *>(d)->on_ptr_axis(axis, wl_fixed_to_double(val));
}
void ptr_frame(void *, wl_pointer *) {}
void ptr_axis_source(void *, wl_pointer *, uint32_t) {}
void ptr_axis_stop(void *, wl_pointer *, uint32_t, uint32_t) {}
void ptr_axis_discrete(void *, wl_pointer *, uint32_t, int32_t) {}
constexpr wl_pointer_listener kPtrListener = [] {
  wl_pointer_listener l{};
  l.enter = ptr_enter;
  l.leave = ptr_leave;
  l.motion = ptr_motion;
  l.button = ptr_button;
  l.axis = ptr_axis;
  l.frame = ptr_frame;
  l.axis_source = ptr_axis_source;
  l.axis_stop = ptr_axis_stop;
  l.axis_discrete = ptr_axis_discrete;
  return l;
}();

void data_offer(void *d, wl_data_device *, wl_data_offer *offer) { static_cast<Daemon *>(d)->on_data_offer(offer); }
void data_enter(void *d, wl_data_device *, uint32_t, wl_surface *surface, wl_fixed_t, wl_fixed_t,
                wl_data_offer *offer) {
  static_cast<Daemon *>(d)->on_data_enter(surface, offer);
}
void data_leave(void *d, wl_data_device *) { static_cast<Daemon *>(d)->on_data_leave(); }
void data_motion(void *, wl_data_device *, uint32_t, wl_fixed_t, wl_fixed_t) {}
void data_selection(void *d, wl_data_device *, wl_data_offer *offer) {
  static_cast<Daemon *>(d)->on_data_selection(offer);
}
const wl_data_device_listener kDataDeviceListener = {
    .data_offer = data_offer,
    .enter = data_enter,
    .leave = data_leave,
    .motion = data_motion,
    .drop = data_leave,
    .selection = data_selection,
};

void probe_frame_done(void *d, wl_callback *cb, uint32_t) {
  auto &probe = *static_cast<DragProbe *>(d);
  wl_callback_destroy(cb);
  probe.frame = nullptr;
  probe.done = true;
  probe.daemon->on_probe_frame_done();
}
const wl_callback_listener kProbeFrameListener = {.done = probe_frame_done};

void probe_configure(void *d, zwlr_layer_surface_v1 *layer, uint32_t serial, uint32_t w, uint32_t h) {
  auto &probe = *static_cast<DragProbe *>(d);
  zwlr_layer_surface_v1_ack_configure(layer, serial);
  wp_viewport_set_destination(probe.viewport, static_cast<int32_t>(std::max(1u, w)),
                              static_cast<int32_t>(std::max(1u, h)));
  if (!probe.frame && !probe.done) {
    probe.frame = wl_surface_frame(probe.surface);
    if (!probe.frame) {
      probe.daemon->on_probe_closed();
      return;
    }
    wl_callback_add_listener(probe.frame, &kProbeFrameListener, &probe);
    wl_surface_attach(probe.surface, probe.buffer, 0, 0);
    wl_surface_damage(probe.surface, 0, 0, INT32_MAX, INT32_MAX);
  }
  wl_surface_commit(probe.surface);
}
void probe_closed(void *d, zwlr_layer_surface_v1 *) { static_cast<DragProbe *>(d)->daemon->on_probe_closed(); }
const zwlr_layer_surface_v1_listener kProbeLayerListener = {
    .configure = probe_configure,
    .closed = probe_closed,
};

void layer_configure(void *d, zwlr_layer_surface_v1 *, uint32_t serial, uint32_t w, uint32_t h) {
  static_cast<Daemon *>(d)->on_layer_configure(serial, w, h);
}
void layer_closed(void *d, zwlr_layer_surface_v1 *) { static_cast<Daemon *>(d)->on_layer_closed(); }
const zwlr_layer_surface_v1_listener kLayerListener = {
    .configure = layer_configure,
    .closed = layer_closed,
};

void frame_done(void *d, wl_callback *cb, uint32_t) {
  wl_callback_destroy(cb);
  static_cast<Daemon *>(d)->on_frame_done();
}
const wl_callback_listener kFrameDoneListener = {.done = frame_done};

using Observer = umbriel_toplevel_icon_v1;
constexpr umbriel_toplevel_icon_v1_listener kIconListener = {
    .name = [](void *d, Observer *, const char *s) { static_cast<SwitcherItem *>(d)->pending_name = s ? s : ""; },
    .buffer_info = [](void *d, Observer *, uint32_t w, uint32_t h, uint32_t,
                      uint32_t) { static_cast<SwitcherItem *>(d)->icon_has_buf = w && h; },
    .done =
        [](void *d, Observer *observer) {
          auto &it = *static_cast<SwitcherItem *>(d);
          it.icon_name = it.pending_name;
          if (it.icon_has_buf)
            umbriel_toplevel_icon_v1_request_pixels(observer);
          else {
            it.pixels.reset();
            it.icon_dirty = true;
          }
        },
    .pixels =
        [](void *d, Observer *, int32_t fd, uint32_t w, uint32_t h, uint32_t stride, uint32_t format) {
          auto &it = *static_cast<SwitcherItem *>(d);
          struct stat st{};
          size_t total = static_cast<size_t>(stride) * h;
          it.pixels.reset();
          if (w && h && w <= stride / 4 && total <= INT32_MAX && fstat(fd, &st) == 0 &&
              st.st_size >= static_cast<off_t>(total) &&
              (format == DRM_FORMAT_ARGB8888 || format == DRM_FORMAT_XRGB8888)) {
            auto *src = static_cast<uint8_t *>(mmap(nullptr, total, PROT_READ, MAP_PRIVATE, fd, 0));
            if (src != MAP_FAILED) {
              it.pixels = icon_from_argb(src, w, h, stride, format == DRM_FORMAT_XRGB8888);
              munmap(src, total);
            }
          }
          close(fd);
          it.icon_dirty = true;
        },
    .pixels_failed =
        [](void *d, Observer *) {
          auto &it = *static_cast<SwitcherItem *>(d);
          it.pixels.reset();
          it.icon_dirty = true;
        },
    .closed =
        [](void *d, Observer *observer) {
          umbriel_toplevel_icon_v1_destroy(observer);
          static_cast<SwitcherItem *>(d)->icon_obj = nullptr;
        }};

Daemon::Daemon(std::string path) : file_(std::move(path)) {}

bool Daemon::init() {
  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);
  std::signal(SIGPIPE, SIG_IGN);
  display_ = wl_display_connect(nullptr);
  if (!display_) {
    std::fprintf(stderr, "wlskimd: cannot connect to Wayland display\n");
    return false;
  }
  xkb_ctx_ = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  if (!xkb_ctx_)
    return false;
  registry_ = wl_display_get_registry(display_);
  wl_registry_add_listener(registry_, &kRegListener, this);

  if (wl_display_roundtrip(display_) < 0 || wl_display_roundtrip(display_) < 0)
    return false;
  const char *runtime = std::getenv("XDG_RUNTIME_DIR");
  const char *display = std::getenv("WAYLAND_DISPLAY");
  if (!runtime || !*runtime)
    return false;
  if (!display || !*display)
    display = "wayland-0";
  umbriel_sock_path_ = std::string(runtime) + "/umbriel-" + display + ".sock";
  subscribe();
  if (!compositor_ || !layer_shell_ || !seat_ || (!use_ipc_ && !wlr_.available())) {
    std::fprintf(stderr,
                 "wlskimd: requires layer-shell, a seat and either Umbriel IPC or wlr foreign toplevel management\n");
    return false;
  }
  if (!renderer_.init(display_))
    return false;
  icons_.scan();
  update_windows(true);
  trigger_sock_path_ = std::string(runtime) + "/wlskim-" + display + ".sock";
  return init_trigger_socket();
}

void Daemon::subscribe() {
  if (ipc_.fd() < 0 && ipc_.connect_subscribe(umbriel_sock_path_)) {
    pollfd pfd{ipc_.fd(), POLLIN, 0};
    if (poll(&pfd, 1, 200) > 0)
      ipc_.handle_readable();
  }
  use_ipc_ = ipc_.fd() >= 0;
}

bool Daemon::init_trigger_socket() {
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  if (trigger_sock_path_.size() >= sizeof(addr.sun_path))
    return false;
  std::memcpy(addr.sun_path, trigger_sock_path_.c_str(), trigger_sock_path_.size() + 1);
  int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (fd < 0)
    return false;
  auto *sa = reinterpret_cast<sockaddr *>(&addr);
  if (bind(fd, sa, sizeof(addr)) != 0) {
    struct stat st{};
    if (errno != EADDRINUSE || lstat(addr.sun_path, &st) != 0 || !S_ISSOCK(st.st_mode) || st.st_uid != getuid() ||
        connect(fd, sa, sizeof(addr)) == 0 || errno != ECONNREFUSED || unlink(addr.sun_path) != 0 ||
        bind(fd, sa, sizeof(addr)) != 0) {
      std::fprintf(stderr, "wlskimd: cannot bind %s\n", addr.sun_path);
      close(fd);
      return false;
    }
  }
  trigger_fd_ = fd;
  return true;
}

void Daemon::on_global(wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
  if (std::strcmp(iface, zwlr_foreign_toplevel_manager_v1_interface.name) == 0 && !wlr_.available()) {
    wlr_.bind(static_cast<zwlr_foreign_toplevel_manager_v1 *>(
        wl_registry_bind(reg, name, &zwlr_foreign_toplevel_manager_v1_interface, std::min(ver, 3U))));
  } else if (std::strcmp(iface, wl_compositor_interface.name) == 0) {
    compositor_ =
        static_cast<wl_compositor *>(wl_registry_bind(reg, name, &wl_compositor_interface, std::min(ver, 4U)));
  } else if (std::strcmp(iface, wl_shm_interface.name) == 0) {
    cap_globals_.shm = static_cast<wl_shm *>(wl_registry_bind(reg, name, &wl_shm_interface, 1));
  } else if (std::strcmp(iface, wl_seat_interface.name) == 0 && !seat_) {
    seat_ = static_cast<wl_seat *>(wl_registry_bind(reg, name, &wl_seat_interface, std::min(ver, 7U)));
    wl_seat_add_listener(seat_, &kSeatListener, this);
    ensure_data_device();
  } else if (std::strcmp(iface, wl_data_device_manager_interface.name) == 0 && !data_device_mgr_) {
    data_device_mgr_ = static_cast<wl_data_device_manager *>(
        wl_registry_bind(reg, name, &wl_data_device_manager_interface, std::min(ver, 3U)));
    ensure_data_device();
  } else if (std::strcmp(iface, wp_viewporter_interface.name) == 0 && !viewporter_) {
    viewporter_ = static_cast<wp_viewporter *>(wl_registry_bind(reg, name, &wp_viewporter_interface, 1));
  } else if (std::strcmp(iface, wl_output_interface.name) == 0) {
    auto out = std::make_unique<OutputInfo>();
    out->global_name = name;
    out->output = static_cast<wl_output *>(wl_registry_bind(reg, name, &wl_output_interface, std::min(ver, 4U)));
    wl_output_add_listener(out->output, &kOutListener, out.get());
    outputs_.push_back(std::move(out));
  } else if (std::strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
    layer_shell_ = static_cast<zwlr_layer_shell_v1 *>(
        wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, std::min(ver, 4U)));
  } else if (std::strcmp(iface, ext_foreign_toplevel_list_v1_interface.name) == 0) {
    toplevel_list_ = static_cast<ext_foreign_toplevel_list_v1 *>(
        wl_registry_bind(reg, name, &ext_foreign_toplevel_list_v1_interface, 1));
    ext_foreign_toplevel_list_v1_add_listener(toplevel_list_, &kTlListListener, this);
  } else if (std::strcmp(iface, ext_foreign_toplevel_image_capture_source_manager_v1_interface.name) == 0) {
    cap_globals_.source_mgr = static_cast<ext_foreign_toplevel_image_capture_source_manager_v1 *>(
        wl_registry_bind(reg, name, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1));
  } else if (std::strcmp(iface, ext_image_copy_capture_manager_v1_interface.name) == 0) {
    cap_globals_.copy_mgr = static_cast<ext_image_copy_capture_manager_v1 *>(
        wl_registry_bind(reg, name, &ext_image_copy_capture_manager_v1_interface, 1));
  } else if (std::strcmp(iface, zwp_linux_dmabuf_v1_interface.name) == 0 && ver >= 2) {
    cap_globals_.dmabuf = static_cast<zwp_linux_dmabuf_v1 *>(
        wl_registry_bind(reg, name, &zwp_linux_dmabuf_v1_interface, std::min(ver, 4U)));
  } else if (std::strcmp(iface, umbriel_capture_scale_manager_v1_interface.name) == 0) {
    cap_globals_.scale_mgr = static_cast<umbriel_capture_scale_manager_v1 *>(
        wl_registry_bind(reg, name, &umbriel_capture_scale_manager_v1_interface, 1));
  } else if (std::strcmp(iface, umbriel_toplevel_icon_manager_v1_interface.name) == 0) {
    icon_mgr_ = static_cast<umbriel_toplevel_icon_manager_v1 *>(
        wl_registry_bind(reg, name, &umbriel_toplevel_icon_manager_v1_interface, 1));
  } else if (std::strcmp(iface, wp_cursor_shape_manager_v1_interface.name) == 0) {
    cursor_shape_mgr_ = static_cast<wp_cursor_shape_manager_v1 *>(
        wl_registry_bind(reg, name, &wp_cursor_shape_manager_v1_interface, 1));
    if (pointer_ && !cursor_shape_dev_) {
      cursor_shape_dev_ = wp_cursor_shape_manager_v1_get_pointer(cursor_shape_mgr_, pointer_);
    }
  }
}

void Daemon::on_global_remove(uint32_t name) {
  std::erase_if(outputs_, [&](const auto &out) {
    if (out->global_name != name)
      return false;
    if (out->output == target_output_)
      close_switcher(false);
    output_names_.erase(out->output);
    wl_output_destroy(out->output);
    output_dirty_ = true;
    return true;
  });
}

void Daemon::on_toplevel_added(Handle *handle) {
  auto &tl = toplevels_.emplace_back(std::make_unique<ForeignToplevel>());
  tl->handle = handle;
  ext_foreign_toplevel_handle_v1_add_listener(handle, &kTlHandleListener, tl.get());
}

void Daemon::on_toplevel_done() {
  if (!use_ipc_) {
    std::vector<const ForeignInfo *> handles;
    for (auto &tl : toplevels_)
      if (!tl->closed)
        handles.push_back(&tl->info);
    wlr_.correlate(handles);
  }
  if (is_open())
    sync_items();
  else {
    const auto &windows = use_ipc_ ? ipc_.windows() : wlr_.windows();
    for (auto &w : windows)
      icons_.for_app(w.app_id);
  }
  std::erase_if(toplevels_, [](const auto &tl) { return tl->closed; });
}

void Daemon::update_windows(bool changed) {
  for (auto &out : outputs_) {
    if (!std::exchange(out->dirty, false))
      continue;
    output_names_[out->output] = out->name.empty() ? std::to_string(out->global_name) : out->name;
    output_dirty_ = true;
  }
  bool output_changed = std::exchange(output_dirty_, false);
  if (wlr_.sync(output_names_) && !use_ipc_)
    changed = true;
  for (auto &tl : toplevels_)
    if (std::exchange(tl->changed, false) || tl->closed)
      changed = true;
  if (changed || output_changed)
    on_toplevel_done();
  if (is_open()) {
    if (cap_globals_.consume_dirty())
      capture_arrived_ = needs_redraw_ = true;
    for (auto &it : items_)
      if (it->icon_dirty)
        resolve_icon(*it);
  }
}

OutputInfo *Daemon::focused_output() const {
  const auto &name = use_ipc_ ? ipc_.focused_output() : wlr_.focused_output();
  for (const auto &out : outputs_) {
    if (target_output_ && out->output == target_output_)
      return out.get();
    if (!target_output_ && (outputs_.size() == 1 || (!name.empty() && output_names_.contains(out->output) &&
                                                     output_names_.at(out->output) == name)))
      return out.get();
  }
  return nullptr;
}

void Daemon::compute_layout() {
  auto *output = focused_output();
  int w = output ? output->width : 1920;
  int h = output ? output->height : 1080;
  if (output && (output->transform & 1))
    std::swap(w, h);
  int previous_scale = desired_w_ ? buf_scale_ : 0;
  buf_scale_ = output && wl_surface_get_version(surface_) >= 3 ? output->scale : 1;
  layout_.compute(items_.size(), w / buf_scale_, h / buf_scale_);
  desired_w_ = layout_.panel_w;
  desired_h_ = layout_.panel_h;
  if (wl_surface_get_version(surface_) >= 3 && previous_scale != buf_scale_)
    wl_surface_set_buffer_scale(surface_, buf_scale_);
}

void Daemon::on_seat_caps(uint32_t caps) {
  if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) != 0 && !keyboard_) {
    keyboard_ = wl_seat_get_keyboard(seat_);
    wl_keyboard_add_listener(keyboard_, &kKbdListener, this);
  } else if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) == 0 && keyboard_) {
    wl_keyboard_destroy(keyboard_);
    keyboard_ = nullptr;
  }
  if ((caps & WL_SEAT_CAPABILITY_POINTER) != 0 && !pointer_) {
    pointer_ = wl_seat_get_pointer(seat_);
    wl_pointer_add_listener(pointer_, &kPtrListener, this);
    if (cursor_shape_mgr_ && !cursor_shape_dev_) {
      cursor_shape_dev_ = wp_cursor_shape_manager_v1_get_pointer(cursor_shape_mgr_, pointer_);
    }
  } else if ((caps & WL_SEAT_CAPABILITY_POINTER) == 0 && pointer_) {
    if (cursor_shape_dev_) {
      wp_cursor_shape_device_v1_destroy(cursor_shape_dev_);
      cursor_shape_dev_ = nullptr;
    }
    wl_pointer_destroy(pointer_);
    pointer_ = nullptr;
  }
}

void Daemon::on_keymap(uint32_t format, int32_t fd, uint32_t size) {
  if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
    close(fd);
    return;
  }
  char *map = static_cast<char *>(mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0));
  close(fd);
  if (map == MAP_FAILED) {
    return;
  }
  xkb_keymap *km = xkb_keymap_new_from_string(xkb_ctx_, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
  munmap(map, size);
  if (!km) {
    return;
  }
  if (xkb_state_) {
    xkb_state_unref(xkb_state_);
  }
  if (xkb_keymap_) {
    xkb_keymap_unref(xkb_keymap_);
  }
  xkb_keymap_ = km;
  xkb_state_ = xkb_state_new(km);
  alt_mod_idx_ = xkb_keymap_mod_get_index(km, XKB_MOD_NAME_ALT);
}

void Daemon::on_kbd_enter() { saw_kbd_enter_ = true; }
void Daemon::on_kbd_leave() {
  saw_kbd_enter_ = false;
  repeat_key_ = 0;
  if (mode_ == Mode::Keyboard && hold_mode_) {
    close_switcher(false);
  }
}

void Daemon::on_kbd_key(uint32_t key, uint32_t state) {
  if (mode_ != Mode::Keyboard || !xkb_state_) {
    return;
  }
  xkb_keysym_t sym = xkb_state_key_get_one_sym(xkb_state_, key + 8);
  if (state == WL_KEYBOARD_KEY_STATE_RELEASED) {
    if (key == repeat_key_)
      repeat_key_ = 0;
    if (hold_mode_ && (sym == XKB_KEY_Alt_L || sym == XKB_KEY_Alt_R)) {
      close_switcher(true);
    }
    return;
  }
  if (state != WL_KEYBOARD_KEY_STATE_PRESSED) {
    return;
  }
  if (navigate(sym)) {
    arm_repeat(key);
    return;
  }
  switch (sym) {
  case XKB_KEY_Escape:
    close_switcher(false);
    break;
  case XKB_KEY_Return:
  case XKB_KEY_KP_Enter:
  case XKB_KEY_space:
    close_switcher(true);
    break;
  default:
    if (sym >= XKB_KEY_1 && sym <= XKB_KEY_9) {
      int idx = static_cast<int>(sym - XKB_KEY_1);
      if (idx < static_cast<int>(items_.size())) {
        selected_ = idx;
        close_switcher(true);
      }
    }
    break;
  }
}

bool Daemon::navigate(xkb_keysym_t sym) {
  switch (sym) {
  case XKB_KEY_Tab:
  case XKB_KEY_Right:
  case XKB_KEY_l:
    step_selection(1);
    break;
  case XKB_KEY_ISO_Left_Tab:
  case XKB_KEY_Left:
  case XKB_KEY_h:
    step_selection(-1);
    break;
  case XKB_KEY_Up:
  case XKB_KEY_k:
    select_index(layout_.adjacent_row(selected_, -1));
    break;
  case XKB_KEY_Down:
  case XKB_KEY_j:
    select_index(layout_.adjacent_row(selected_, 1));
    break;
  default:
    return false;
  }
  return true;
}

void Daemon::arm_repeat(uint32_t key) {
  repeat_key_ = key;
  repeat_at_ = mono_now() + repeat_delay_;
}

void Daemon::fire_repeat() {
  double now = mono_now();
  if (!repeat_key_ || now < repeat_at_)
    return;
  if (!navigate(xkb_state_key_get_one_sym(xkb_state_, repeat_key_ + 8))) {
    repeat_key_ = 0;
    return;
  }
  repeat_at_ = now + kRepeatInterval;
}

void Daemon::on_kbd_mods(uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
  if (xkb_state_) {
    xkb_state_update_mask(xkb_state_, depressed, latched, locked, 0, 0, group);
  }
  if (!hold_mode_ || alt_mod_idx_ >= 32) {
    return;
  }
  if (mode_ == Mode::Keyboard) {
    if (!saw_kbd_enter_)
      return;
  } else if (mode_ == Mode::Drag && drag_over_probe_) {
    drag_hide_at_ = 0;
  } else {
    return;
  }
  if ((depressed & (1U << alt_mod_idx_)) == 0) {
    close_switcher(true);
  }
}

void Daemon::apply_cursor_shape() {
  if (!ptr_.inside || !cursor_shape_dev_) {
    return;
  }
  uint32_t want = (ptr_.hovered >= 0 || ptr_.close_hovered >= 0) ? WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER
                                                                 : WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;
  if (want == cursor_shape_) {
    return;
  }
  cursor_shape_ = want;
  wp_cursor_shape_device_v1_set_shape(cursor_shape_dev_, ptr_enter_serial_, want);
  wl_display_flush(display_);
}

void Daemon::update_pointer_hover() {
  int old = ptr_.hovered, old_close = ptr_.close_hovered;
  ptr_.close_hovered = layout_.hit_test_close(ptr_.x, ptr_.y);
  ptr_.hovered = (ptr_.close_hovered >= 0) ? ptr_.close_hovered : layout_.hit_test(ptr_.x, ptr_.y, false);
  apply_cursor_shape();
  if (old != ptr_.hovered || old_close != ptr_.close_hovered)
    needs_redraw_ = true;
}

void Daemon::on_ptr_enter(wl_surface *surface, uint32_t serial, double x, double y) {
  if (is_probe(surface)) {
    if (mode_ == Mode::Probing)
      finish_drag_probe(false);
    else if (mode_ == Mode::Drag)
      close_switcher(false);
    return;
  }
  if (mode_ != Mode::Keyboard || surface != surface_)
    return;
  needs_redraw_ = true;
  ptr_enter_serial_ = serial;
  cursor_shape_ = 0;
  ptr_.x = x;
  ptr_.y = y;
  ptr_.inside = true;
  if (ptr_.moved) {
    update_pointer_hover();
  } else {
    ptr_.hovered = -1;
    ptr_.close_hovered = -1;
    apply_cursor_shape();
  }
}

void Daemon::on_ptr_leave(wl_surface *surface) {
  if (mode_ != Mode::Keyboard || surface != surface_)
    return;
  needs_redraw_ = true;
  ptr_.inside = false;
  cursor_shape_ = 0;
  ptr_.hovered = -1;
  ptr_.close_hovered = -1;
}

void Daemon::on_ptr_motion(double x, double y) {
  if (mode_ != Mode::Keyboard || !ptr_.inside) {
    return;
  }

  ptr_.x = x;
  ptr_.y = y;
  ptr_.moved = true;
  update_pointer_hover();
  needs_redraw_ = true;
  if (config_.behavior.hover_selects && ptr_.hovered >= 0 && ptr_.hovered != selected_)
    select_index(ptr_.hovered);
}

void Daemon::on_ptr_button(uint32_t button, uint32_t state) {
  if (mode_ != Mode::Keyboard || !ptr_.inside || state != WL_POINTER_BUTTON_STATE_PRESSED || button != BTN_LEFT) {
    return;
  }
  int ci = ptr_.moved ? layout_.hit_test_close(ptr_.x, ptr_.y) : -1;
  if (ci >= 0 && ci < static_cast<int>(items_.size())) {
    auto &it = *items_[static_cast<size_t>(ci)];
    double now = mono_now();
    if (it.motion.closing_since <= 0.0 || now - it.motion.closing_since >= 0.6) {
      it.motion.closing_since = now;
      if (use_ipc_)
        ipc_.close_window(it.info.id);
      else
        wlr_.close_window(it.info.id);
    }
    needs_redraw_ = true;
    return;
  }
  int i = layout_.hit_test(ptr_.x, ptr_.y, true);
  if (i >= 0) {
    selected_ = i;
    close_switcher(true);
  } else {
    close_switcher(false);
  }
}

void Daemon::on_ptr_axis(uint32_t axis, double value) {
  if (mode_ != Mode::Keyboard || !ptr_.inside || axis != WL_POINTER_AXIS_VERTICAL_SCROLL) {
    return;
  }
  if (value > 0.0) {
    step_selection(1);
  } else if (value < 0.0) {
    step_selection(-1);
  }
}

void Daemon::ensure_data_device() {
  if (data_device_ || !data_device_mgr_ || !seat_)
    return;
  data_device_ = wl_data_device_manager_get_data_device(data_device_mgr_, seat_);
  if (data_device_)
    wl_data_device_add_listener(data_device_, &kDataDeviceListener, this);
}

bool Daemon::ensure_probe_buffer() {
  if (probe_buf_)
    return true;
  int fd = memfd_create("wlskim-probe", MFD_CLOEXEC);
  if (fd < 0)
    return false;
  if (ftruncate(fd, 4) != 0) {
    close(fd);
    return false;
  }
  wl_shm_pool *pool = wl_shm_create_pool(cap_globals_.shm, fd, 4);
  close(fd);
  if (!pool)
    return false;
  probe_buf_ = wl_shm_pool_create_buffer(pool, 0, 1, 1, 4, WL_SHM_FORMAT_ARGB8888);
  wl_shm_pool_destroy(pool);
  return probe_buf_ != nullptr;
}

void Daemon::on_data_offer(wl_data_offer *offer) {
  if (pending_offer_)
    wl_data_offer_destroy(pending_offer_);
  pending_offer_ = offer;
}

void Daemon::on_data_enter(wl_surface *surface, wl_data_offer *offer) {
  if (offer == pending_offer_)
    pending_offer_ = nullptr;
  if (drag_offer_ && drag_offer_ != offer)
    wl_data_offer_destroy(drag_offer_);
  drag_offer_ = offer;
  drag_over_probe_ = is_probe(surface);
  if (mode_ == Mode::Probing && drag_over_probe_)
    finish_drag_probe(true);
}

void Daemon::on_data_leave() {
  // umbriel can reset modifiers on leave, including when a drag is cancelled
  drag_over_probe_ = false;
  if (mode_ == Mode::Drag && hold_mode_)
    drag_hide_at_ = mono_now() + kDragHideDelay;
  if (drag_offer_) {
    wl_data_offer_destroy(drag_offer_);
    drag_offer_ = nullptr;
  }
}

void Daemon::on_data_selection(wl_data_offer *offer) {
  if (offer == pending_offer_)
    pending_offer_ = nullptr;
  if (offer)
    wl_data_offer_destroy(offer);
}

bool Daemon::is_probe(wl_surface *surface) const {
  return std::ranges::find(probes_, surface, &DragProbe::surface) != probes_.end();
}

void Daemon::begin_open(bool hold_mode, int step) {
  if (!data_device_ || !viewporter_ || !cap_globals_.shm) {
    open_switcher(hold_mode, step, false);
    return;
  }
  if (!ensure_probe_buffer()) {
    std::fprintf(stderr, "wlskimd: cannot create drag probe buffer\n");
    return;
  }
  mode_ = Mode::Probing;
  probe_hold_mode_ = hold_mode;
  probe_step_ = step;
  probe_deadline_ = mono_now() + kDragProbeTimeout;
  probes_.resize(std::max<size_t>(1, outputs_.size()));
  for (size_t i = 0; i < probes_.size(); ++i) {
    auto &probe = probes_[i];
    probe.daemon = this;
    probe.buffer = probe_buf_;
    probe.surface = wl_compositor_create_surface(compositor_);
    if (probe.surface)
      probe.viewport = wp_viewporter_get_viewport(viewporter_, probe.surface);
    if (probe.viewport)
      probe.layer = zwlr_layer_shell_v1_get_layer_surface(layer_shell_, probe.surface,
                                                          outputs_.empty() ? nullptr : outputs_[i]->output,
                                                          ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "wlskim-probe");
    if (!probe.layer) {
      cancel_drag_probe();
      return;
    }
    zwlr_layer_surface_v1_set_anchor(probe.layer,
                                     ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(probe.layer, -1);
    zwlr_layer_surface_v1_set_size(probe.layer, 0, 0);
    zwlr_layer_surface_v1_set_keyboard_interactivity(probe.layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    zwlr_layer_surface_v1_add_listener(probe.layer, &kProbeLayerListener, &probe);
    wl_surface_commit(probe.surface);
  }
}

void Daemon::on_probe_closed() { close_switcher(false); }

void Daemon::on_probe_frame_done() {
  if (mode_ == Mode::Probing && std::ranges::all_of(probes_, &DragProbe::done))
    finish_drag_probe(false);
}

void Daemon::destroy_probes() {
  for (auto &probe : probes_) {
    if (probe.frame)
      wl_callback_destroy(probe.frame);
    if (probe.layer)
      zwlr_layer_surface_v1_destroy(probe.layer);
    if (probe.viewport)
      wp_viewport_destroy(probe.viewport);
    if (probe.surface)
      wl_surface_destroy(probe.surface);
  }
  probes_.clear();
  drag_over_probe_ = false;
  probe_deadline_ = 0;
}

void Daemon::cancel_drag_probe() {
  destroy_probes();
  if (mode_ == Mode::Probing)
    mode_ = Mode::Closed;
}

void Daemon::finish_drag_probe(bool drag_active) {
  mode_ = Mode::Closed;
  probe_deadline_ = 0;
  // umbriel sends modifiers to the drag target while alt is held
  if (!drag_active || !probe_hold_mode_) {
    destroy_probes();
    wl_display_flush(display_);
  }
  open_switcher(probe_hold_mode_, probe_step_, drag_active);
}

void Daemon::focus_selected() {
  if (selected_ < 0 || selected_ >= static_cast<int>(items_.size()))
    return;
  const std::string &id = items_[selected_]->info.id;
  if (id.empty())
    return;
  if (use_ipc_)
    ipc_.focus_window(id);
  else
    wlr_.focus_window(id, seat_);
}

void Daemon::on_layer_configure(uint32_t serial, uint32_t w, uint32_t h) {
  zwlr_layer_surface_v1_ack_configure(layer_surf_, serial);
  layout_.panel_w = w ? static_cast<int>(w) : desired_w_;
  layout_.panel_h = h ? static_cast<int>(h) : desired_h_;
  renderer_.resize(buf_scale_);
  configured_ = true;
  hud_dirty_ = needs_redraw_ = true;
}

void Daemon::on_layer_closed() { close_switcher(false); }
void Daemon::on_frame_done() { frame_cb_ = nullptr; }

void Daemon::resolve_icon(SwitcherItem &it) {
  it.icon_dirty = false;
  IconPtr icon = it.pixels;
  if (!icon && !it.icon_name.empty())
    icon = icons_.for_name(it.icon_name);
  if (!icon)
    icon = icons_.for_app(it.info.app_id);
  it.monogram = !icon;
  if (!icon)
    icon = renderer_.monogram(it.info);
  if (!icon || icon == it.icon)
    return;
  it.icon = icon;
  renderer_.upload_icon(it.icon_tex, *icon);
  needs_redraw_ = true;
}

void Daemon::attach(SwitcherItem &it, ForeignToplevel *tl) {
  if (it.toplevel == tl)
    return;
  it.detach();
  it.toplevel = tl;
  if (tl && icon_mgr_) {
    it.icon_obj = umbriel_toplevel_icon_manager_v1_get_toplevel_icon(icon_mgr_, tl->handle);
    if (it.icon_obj)
      umbriel_toplevel_icon_v1_add_listener(it.icon_obj, &kIconListener, &it);
  }
}

void Daemon::handle_trigger_cmd(char cmd) {
  if (cmd == 'q') {
    running_ = false;
    return;
  }
  if (cmd == 't') {
    if (mode_ == Mode::Closed)
      begin_open(false, 1);
    else
      close_switcher(false);
    return;
  }
  if (cmd != 'n' && cmd != 'p')
    return;
  int step = (cmd == 'p') ? -1 : 1;
  // a held shortcut arrives as a fast stream of compositor keybind repeats, so pace it
  double now = mono_now();
  bool held = now - last_trigger_ < .1;
  last_trigger_ = now;
  if (mode_ == Mode::Closed) {
    begin_open(true, step);
  } else if (mode_ == Mode::Probing) {
    if (!held || now >= repeat_at_) {
      probe_step_ += step;
      repeat_at_ = now + kRepeatInterval;
    }
  } else if (!held || now >= repeat_at_) {
    step_selection(step);
    repeat_at_ = now + kRepeatInterval;
  }
}

std::vector<WindowInfo> Daemon::filtered_windows(bool fallback_all) const {
  std::vector<WindowInfo> all = use_ipc_ ? ipc_.windows() : wlr_.windows();
  std::string ws;
  if (use_ipc_) {
    ws = ipc_.active_workspace();
  } else if (config_.behavior.scope != "all") {
    HyprSnapshot snap = query_hyprland();
    if (snap.ok && !snap.active_workspace.empty()) {
      assign_hyprland_workspaces(all, snap, wlr_);
      ws = std::move(snap.active_workspace);
    }
  }
  std::vector<WindowInfo> filtered;
  for (const auto &w : all) {
    if (config_.behavior.scope == "all" || ws.empty() || w.workspace == ws) {
      filtered.push_back(w);
    }
  }
  if (filtered.empty() && fallback_all) {
    filtered = std::move(all);
  }

  return filtered;
}

void Daemon::destroy_item(SwitcherItem &it) {
  it.detach();
  renderer_.delete_icon(it.icon_tex);
}

void Daemon::open_switcher(bool hold_mode, int step, bool drag_mode) {
  config_ = file_.reload();
  base_theme_ = config_.theme;
  if (!use_ipc_)
    subscribe();
  if (auto *out = focused_output())
    target_output_ = out->output;
  hold_mode_ = hold_mode;
  saw_kbd_enter_ = false;
  ptr_ = {};
  cursor_shape_ = 0;
  layout_.top_row = 0;
  layout_.opening = layout_.hud = {};
  selected_ = step;
  sync_items(true);
  if (items_.empty()) {
    destroy_probes();
    target_output_ = nullptr;
    return;
  }
  mode_ = drag_mode ? Mode::Drag : Mode::Keyboard;
  drag_hide_at_ = drag_mode ? mono_now() + kDragHideDelay : 0;
  last_time_ = mono_now();
  surface_ = wl_compositor_create_surface(compositor_);
  if (!surface_) {
    close_switcher(false);
    return;
  }
  if (drag_mode) {
    wl_region *empty = wl_compositor_create_region(compositor_);
    if (!empty) {
      close_switcher(false);
      return;
    }
    wl_surface_set_input_region(surface_, empty);
    wl_region_destroy(empty);
  }
  compute_layout();
  layout_.reveal(selected_);
  layout_.scroll = {static_cast<float>(layout_.top_row), 0};
  layer_surf_ =
      zwlr_layer_shell_v1_get_layer_surface(layer_shell_, surface_, target_output_, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
                                            config_.behavior.layer_namespace.c_str());
  if (!layer_surf_) {
    close_switcher(false);
    return;
  }
  zwlr_layer_surface_v1_set_size(layer_surf_, desired_w_, desired_h_);
  zwlr_layer_surface_v1_set_anchor(layer_surf_, 0);
  // exclusive keyboard focus cancels an active wlroots data drag on umbriel
  zwlr_layer_surface_v1_set_keyboard_interactivity(layer_surf_,
                                                   drag_mode ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE
                                                             : ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
  zwlr_layer_surface_v1_add_listener(layer_surf_, &kLayerListener, this);
  if (!renderer_.open(surface_, buf_scale_)) {
    std::fprintf(stderr, "wlskimd: cannot create EGL surface\n");
    close_switcher(false);
    return;
  }
  cap_globals_.init_gl(renderer_.display(), renderer_.external());
  for (auto &it : items_)
    resolve_icon(*it);
  wl_surface_commit(surface_);
  start_visible_captures();
  needs_redraw_ = hud_dirty_ = true;
  if (drag_mode && !hold_mode_)
    focus_selected();
}

void Daemon::sync_items(bool opening) {
  auto windows = filtered_windows(opening || mode_ == Mode::Drag);
  if (windows.empty()) {
    close_switcher(false);
    return;
  }
  auto accent = config_.theme.accent;
  config_.theme = base_theme_;
  if (use_ipc_)
    ipc_.apply_theme(config_.theme);
  std::string selection;
  if (!opening)
    selection = items_[selected_]->info.id;
  std::unordered_map<std::string, WindowInfo *> next;
  for (auto &w : windows)
    next.emplace(w.id, &w);
  std::unordered_map<std::string, ForeignToplevel *> handles;
  for (auto &tl : toplevels_)
    if (!tl->closed && !tl->info.identifier.empty())
      handles.emplace(tl->info.identifier, tl.get());
  std::erase_if(items_, [&](const auto &it) {
    auto found = next.find(it->info.id);
    if (found == next.end()) {
      destroy_item(*it);
      return true;
    }
    auto &w = *found->second;
    if (it->info.app_id != w.app_id || (it->monogram && (accent != config_.theme.accent || it->info.title != w.title)))
      it->icon_dirty = true;
    it->info = w;
    next.erase(found);
    return false;
  });
  for (auto &w : windows) {
    if (!next.erase(w.id))
      continue;
    auto &it = items_.emplace_back(std::make_unique<SwitcherItem>());
    it->info = std::move(w);
  }
  if (config_.behavior.minimized_last)
    std::stable_partition(items_.begin(), items_.end(), [](const auto &it) { return !it->info.minimized; });
  for (size_t i = 0; i < items_.size(); ++i) {
    auto &it = *items_[i];
    if (it.info.id == selection)
      selected_ = i;
    auto handle = handles.find(use_ipc_ ? it.info.id : wlr_.identifier(it.info.id));
    attach(it, handle == handles.end() ? nullptr : handle->second);
  }
  int n = static_cast<int>(items_.size());
  if (opening) {
    selected_ = wrap_index(selected_, n);
    return;
  }
  selected_ = std::clamp(selected_, 0, n - 1);
  int old_w = desired_w_, old_h = desired_h_, old_scale = buf_scale_;
  int panel_w = layout_.panel_w, panel_h = layout_.panel_h;
  compute_layout();
  layout_.reveal(selected_);
  if (old_w != desired_w_ || old_h != desired_h_) {
    configured_ = false;
    if (frame_cb_) {
      wl_callback_destroy(frame_cb_);
      frame_cb_ = nullptr;
    }
    zwlr_layer_surface_v1_set_size(layer_surf_, desired_w_, desired_h_);
    wl_surface_commit(surface_);
  } else {
    layout_.panel_w = panel_w;
    layout_.panel_h = panel_h;
    if (old_scale != buf_scale_)
      renderer_.resize(buf_scale_);
  }
  if (ptr_.inside && ptr_.moved)
    update_pointer_hover();
  start_visible_captures();
  hud_dirty_ = needs_redraw_ = true;
}

void Daemon::close_switcher(bool confirm) {
  if (mode_ == Mode::Probing) {
    cancel_drag_probe();
    return;
  }
  if (!is_open())
    return;
  std::string focus;
  if (confirm && (mode_ == Mode::Keyboard || hold_mode_))
    focus = items_[selected_]->info.id;
  mode_ = Mode::Closed;
  hold_mode_ = false;
  drag_hide_at_ = 0;
  configured_ = capture_arrived_ = needs_redraw_ = false;
  repeat_key_ = 0;
  ptr_ = {};
  target_output_ = nullptr;
  desired_w_ = desired_h_ = 0;
  if (frame_cb_) {
    wl_callback_destroy(frame_cb_);
    frame_cb_ = nullptr;
  }
  for (auto &it : items_)
    destroy_item(*it);
  items_.clear();
  layout_.cards.clear();
  cap_globals_.consume_dirty();
  renderer_.close();
  if (layer_surf_) {
    zwlr_layer_surface_v1_destroy(layer_surf_);
    layer_surf_ = nullptr;
  }
  if (surface_) {
    wl_surface_destroy(surface_);
    surface_ = nullptr;
  }
  destroy_probes();
  wl_display_flush(display_);
  if (!focus.empty()) {
    if (use_ipc_)
      ipc_.focus_window(focus);
    else
      wlr_.focus_window(focus, seat_);
  }
}

void Daemon::select_index(int i) {
  selected_ = i;
  layout_.reveal(i);
  layout_.hud = {.5f, 0};
  needs_redraw_ = hud_dirty_ = true;
  start_visible_captures();
  if (mode_ == Mode::Drag && drag_hide_at_ > 0) {
    drag_hide_at_ = mono_now() + kDragHideDelay;
    if (!hold_mode_)
      focus_selected();
  }
}

void Daemon::step_selection(int delta) {
  if (!items_.empty())
    select_index(wrap_index(selected_ + delta, items_.size()));
}

void Daemon::ensure_toplevel_scale(ForeignToplevel *tl, int win_w) {
  if (!cap_globals_.scale_mgr)
    return;
  const auto &b = config_.behavior;
  float ratio = layout_.card_w * buf_scale_ / std::max(win_w, 640);
  wl_fixed_t scale = wl_fixed_from_double(std::clamp(ratio, b.capture_scale_min, b.capture_scale_max));
  if (scale == tl->scale)
    return;
  tl->scale = scale;
  if (tl->scale_ctrl)
    umbriel_capture_scale_v1_set_scale(tl->scale_ctrl, scale);
  else if (!tl->source_ever_requested) {
    tl->scale_ctrl = umbriel_capture_scale_manager_v1_get_toplevel_scale(cap_globals_.scale_mgr, tl->handle, scale);
    if (tl->scale_ctrl)
      umbriel_capture_scale_v1_add_listener(tl->scale_ctrl, &kScaleListener, tl);
  }
}

void Daemon::start_visible_captures() {
  if (!config_.behavior.live_capture || !cap_globals_.source_mgr || !cap_globals_.copy_mgr)
    return;
  for (int i = 0; i < layout_.count; ++i) {
    auto &it = *items_[i];
    auto *tl = it.toplevel;
    int row = i / layout_.cols - layout_.top_row;
    bool visible = layout_.row_alpha(i) > 0 || (row >= 0 && row < layout_.vis_rows);
    if (!visible || !tl || tl->closed || (it.info.minimized && it.info.xwayland)) {
      it.capture.reset();
      it.motion.live_a = 0;
      continue;
    }
    ensure_toplevel_scale(tl, it.info.w);
    if (!it.capture) {
      tl->source_ever_requested = true;
      it.capture = std::make_unique<LiveCapture>(&cap_globals_, tl->handle);
    }
  }
}

void Daemon::draw_frame() {
  double now = mono_now();
  float scroll = layout_.scroll.x;
  layout_.begin_frame(now - last_time_);
  last_time_ = now;
  if (scroll != layout_.scroll.x)
    start_visible_captures();
  for (int i = 0; i < layout_.count; ++i) {
    auto &it = *items_[i];
    layout_.add_card(i, it.motion, selected_, ptr_, it.capture && it.capture->has_frame(), now);
  }
  layout_.sort_cards();
  needs_redraw_ = layout_.moving;
  if (ptr_.inside && ptr_.moved)
    update_pointer_hover();
  auto &sel = *items_[selected_];
  if (config_.behavior.show_hud && hud_dirty_) {
    renderer_.rebuild_hud_texture(sel.info, icons_.app_name(sel.info.app_id), selected_);
    hud_dirty_ = false;
  }
  renderer_.begin();
  for (auto &card : layout_.cards) {
    auto &it = *items_[card.item];
    auto *slot = it.capture && it.capture->has_frame() ? &it.capture->front() : nullptr;
    renderer_.draw_card(card, slot, it.icon_tex, it.motion.live_a);
  }
  if (config_.behavior.show_hud)
    renderer_.draw_hud(sel.icon_tex);
  if (needs_redraw_ || capture_arrived_) {
    capture_arrived_ = false;
    frame_cb_ = wl_surface_frame(surface_);
    if (!frame_cb_) {
      close_switcher(false);
      return;
    }
    wl_callback_add_listener(frame_cb_, &kFrameDoneListener, this);
  }
  if (!renderer_.present()) {
    std::fprintf(stderr, "wlskimd: eglSwapBuffers failed\n");
    close_switcher(false);
  }
}

int Daemon::timeout() const {
  double deadline = repeat_key_ ? repeat_at_ : 0;
  auto clamp_deadline = [&](double t) {
    if (t > 0 && (!deadline || deadline > t))
      deadline = t;
  };
  if (mode_ == Mode::Probing)
    clamp_deadline(probe_deadline_);
  if (mode_ == Mode::Drag)
    clamp_deadline(drag_hide_at_);
  if (is_open() && configured_ && !frame_cb_)
    for (auto &it : items_) {
      auto closing = it->motion.closing_since;
      if (closing > 0)
        clamp_deadline(closing + .6);
    }
  return deadline ? std::max(0, static_cast<int>(std::ceil((deadline - mono_now()) * 1000))) : -1;
}
int Daemon::run() {
  while (running && running_) {
    int dispatched = wl_display_dispatch_pending(display_);
    if (dispatched < 0)
      return 1;
    if (dispatched)
      update_windows(false);
    fire_repeat();
    if (mode_ == Mode::Probing && mono_now() >= probe_deadline_)
      cancel_drag_probe();
    if (mode_ == Mode::Drag && drag_hide_at_ > 0 && mono_now() >= drag_hide_at_)
      close_switcher(hold_mode_ && drag_over_probe_);
    if (is_open() && configured_ && needs_redraw_ && !frame_cb_)
      draw_frame();
    if (wl_display_prepare_read(display_) != 0)
      continue;
    pollfd fds[] = {{wl_display_get_fd(display_), POLLIN, 0}, {ipc_.fd(), POLLIN, 0}, {trigger_fd_, POLLIN, 0}};
    if (wl_display_flush(display_) < 0) {
      if (errno == EAGAIN)
        fds[0].events |= POLLOUT;
      else {
        wl_display_cancel_read(display_);
        return 1;
      }
    }
    int ready = poll(fds, 3, timeout());
    if (ready < 0) {
      int error = errno;
      wl_display_cancel_read(display_);
      if (error == EINTR)
        continue;
      return 1;
    }
    if (fds[0].revents & POLLIN) {
      if (wl_display_read_events(display_) < 0 || wl_display_dispatch_pending(display_) < 0)
        return 1;
    } else {
      wl_display_cancel_read(display_);
      if (fds[0].revents & (POLLHUP | POLLERR | POLLNVAL))
        return 1;
    }
    if (!ready)
      needs_redraw_ = true;
    bool changed = false;
    if (fds[1].revents) {
      changed = ipc_.handle_readable();
      if (ipc_.fd() < 0) {
        close_switcher(false);
        use_ipc_ = false;
        changed = true;
      }
    }
    update_windows(changed);
    if (fds[2].revents & POLLIN) {
      char cmd;
      for (int n = 0; n < 64 && running_ && recv(trigger_fd_, &cmd, 1, 0) == 1; ++n)
        handle_trigger_cmd(cmd);
    }
  }
  return 0;
}

Daemon::~Daemon() {
  close_switcher(false);
  if (trigger_fd_ >= 0) {
    close(trigger_fd_);
    unlink(trigger_sock_path_.c_str());
  }
  ipc_.disconnect();
  cap_globals_.destroy_gbm();
  renderer_.shutdown();
  wlr_.destroy();
  toplevels_.clear();
  if (xkb_state_) {
    xkb_state_unref(xkb_state_);
    xkb_state_ = nullptr;
  }
  if (xkb_keymap_) {
    xkb_keymap_unref(xkb_keymap_);
    xkb_keymap_ = nullptr;
  }
  if (xkb_ctx_) {
    xkb_context_unref(xkb_ctx_);
    xkb_ctx_ = nullptr;
  }

  if (probe_buf_) {
    wl_buffer_destroy(probe_buf_);
    probe_buf_ = nullptr;
  }
  if (pending_offer_) {
    wl_data_offer_destroy(pending_offer_);
    pending_offer_ = nullptr;
  }
  on_data_leave();
  if (data_device_) {
    if (wl_data_device_get_version(data_device_) >= WL_DATA_DEVICE_RELEASE_SINCE_VERSION)
      wl_data_device_release(data_device_);
    else
      wl_data_device_destroy(data_device_);
    data_device_ = nullptr;
  }
  if (data_device_mgr_) {
    wl_data_device_manager_destroy(data_device_mgr_);
    data_device_mgr_ = nullptr;
  }
  if (viewporter_) {
    wp_viewporter_destroy(viewporter_);
    viewporter_ = nullptr;
  }
  if (keyboard_) {
    wl_keyboard_destroy(keyboard_);
    keyboard_ = nullptr;
  }
  if (cursor_shape_dev_) {
    wp_cursor_shape_device_v1_destroy(cursor_shape_dev_);
    cursor_shape_dev_ = nullptr;
  }
  if (cursor_shape_mgr_) {
    wp_cursor_shape_manager_v1_destroy(cursor_shape_mgr_);
    cursor_shape_mgr_ = nullptr;
  }
  if (pointer_) {
    wl_pointer_destroy(pointer_);
    pointer_ = nullptr;
  }
  if (seat_) {
    wl_seat_destroy(seat_);
    seat_ = nullptr;
  }
  for (auto &o : outputs_) {
    wl_output_destroy(o->output);
  }
  outputs_.clear();

  if (icon_mgr_) {
    umbriel_toplevel_icon_manager_v1_destroy(icon_mgr_);
    icon_mgr_ = nullptr;
  }
  if (cap_globals_.scale_mgr) {
    umbriel_capture_scale_manager_v1_destroy(cap_globals_.scale_mgr);
    cap_globals_.scale_mgr = nullptr;
  }
  if (cap_globals_.copy_mgr) {
    ext_image_copy_capture_manager_v1_destroy(cap_globals_.copy_mgr);
    cap_globals_.copy_mgr = nullptr;
  }
  if (cap_globals_.source_mgr) {
    ext_foreign_toplevel_image_capture_source_manager_v1_destroy(cap_globals_.source_mgr);
    cap_globals_.source_mgr = nullptr;
  }
  if (cap_globals_.dmabuf) {
    zwp_linux_dmabuf_v1_destroy(cap_globals_.dmabuf);
    cap_globals_.dmabuf = nullptr;
  }
  if (cap_globals_.shm) {
    wl_shm_destroy(cap_globals_.shm);
    cap_globals_.shm = nullptr;
  }
  if (toplevel_list_) {
    ext_foreign_toplevel_list_v1_destroy(toplevel_list_);
    toplevel_list_ = nullptr;
  }
  if (layer_shell_) {
    if (zwlr_layer_shell_v1_get_version(layer_shell_) >= ZWLR_LAYER_SHELL_V1_DESTROY_SINCE_VERSION)
      zwlr_layer_shell_v1_destroy(layer_shell_);
    else
      wl_proxy_destroy(reinterpret_cast<wl_proxy *>(layer_shell_));
    layer_shell_ = nullptr;
  }
  if (compositor_) {
    wl_compositor_destroy(compositor_);
    compositor_ = nullptr;
  }
  if (registry_) {
    wl_registry_destroy(registry_);
    registry_ = nullptr;
  }
  if (display_) {
    wl_display_disconnect(display_);
    display_ = nullptr;
  }
}
