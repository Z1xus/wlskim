#pragma once
#include "backend.hpp"
#include "capture.hpp"
#include "config.hpp"
#include "renderer.hpp"
#include <xkbcommon/xkbcommon.h>

struct wp_cursor_shape_manager_v1;
struct wp_cursor_shape_device_v1;
struct wp_viewporter;
struct DragProbe;
struct wl_data_device_manager;
struct wl_data_device;
struct wl_data_offer;
struct zwlr_layer_shell_v1;
struct zwlr_layer_surface_v1;
struct ext_foreign_toplevel_list_v1;
struct umbriel_toplevel_icon_manager_v1;
struct umbriel_toplevel_icon_v1;
struct OutputInfo;
struct ForeignToplevel;
struct SwitcherItem;

class Daemon {
public:
  explicit Daemon(std::string path);
  ~Daemon();
  bool init();
  int run();

  void on_global(wl_registry *reg, uint32_t name, const char *iface, uint32_t ver);
  void on_global_remove(uint32_t name);
  void on_toplevel_added(ext_foreign_toplevel_handle_v1 *handle);
  void on_seat_caps(uint32_t caps);
  void on_keymap(uint32_t format, int32_t fd, uint32_t size);
  void on_kbd_enter();
  void on_kbd_leave();
  void on_kbd_key(uint32_t key, uint32_t state);
  void on_kbd_mods(uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group);
  void on_kbd_repeat_info(int32_t delay_ms) { repeat_delay_ = delay_ms / 1000.; }
  void on_ptr_enter(wl_surface *surface, uint32_t serial, double x, double y);
  void on_ptr_leave(wl_surface *surface);
  void on_ptr_motion(double x, double y);
  void on_ptr_button(uint32_t button, uint32_t state);
  void on_ptr_axis(uint32_t axis, double value);
  void on_data_offer(wl_data_offer *offer);
  void on_data_enter(wl_surface *surface, wl_data_offer *offer);
  void on_data_leave();
  void on_data_selection(wl_data_offer *offer);
  void on_probe_closed();
  void on_probe_frame_done();
  void on_layer_configure(uint32_t serial, uint32_t w, uint32_t h);
  void on_layer_closed();
  void on_frame_done();

private:
  enum class Mode { Closed, Probing, Keyboard, Drag };

  bool is_open() const { return mode_ == Mode::Keyboard || mode_ == Mode::Drag; }
  bool init_trigger_socket();
  void ensure_data_device();
  bool ensure_probe_buffer();
  bool is_probe(wl_surface *surface) const;
  void begin_open(bool hold_mode, int step);
  void destroy_probes();
  void cancel_drag_probe();
  void finish_drag_probe(bool drag_active);
  void focus_selected();
  void subscribe();
  void update_windows(bool changed);
  void on_toplevel_done();
  void handle_trigger_cmd(char cmd);
  std::vector<WindowInfo> filtered_windows(bool fallback_all) const;
  OutputInfo *focused_output() const;
  void compute_layout();
  void destroy_item(SwitcherItem &it);
  void attach(SwitcherItem &it, ForeignToplevel *tl);
  void resolve_icon(SwitcherItem &it);
  void open_switcher(bool hold_mode, int step, bool drag_mode);
  void sync_items(bool opening = false);
  void close_switcher(bool confirm);
  void select_index(int i);
  void step_selection(int delta);
  bool navigate(xkb_keysym_t sym);
  void arm_repeat(uint32_t key);
  void fire_repeat();
  void update_pointer_hover();
  void apply_cursor_shape();
  void start_visible_captures();
  void ensure_toplevel_scale(ForeignToplevel *tl, int win_w);
  void draw_frame();
  int timeout() const;

  ConfigFile file_;
  Config config_;
  Theme base_theme_;
  Layout layout_{config_};
  Renderer renderer_{layout_};
  wl_display *display_ = nullptr;
  wl_registry *registry_ = nullptr;
  wl_compositor *compositor_ = nullptr;
  wl_seat *seat_ = nullptr;
  wl_keyboard *keyboard_ = nullptr;
  wl_pointer *pointer_ = nullptr;
  wp_cursor_shape_manager_v1 *cursor_shape_mgr_ = nullptr;
  wp_cursor_shape_device_v1 *cursor_shape_dev_ = nullptr;
  wp_viewporter *viewporter_ = nullptr;
  wl_data_device_manager *data_device_mgr_ = nullptr;
  wl_data_device *data_device_ = nullptr;
  wl_data_offer *pending_offer_ = nullptr;
  wl_data_offer *drag_offer_ = nullptr;
  wl_buffer *probe_buf_ = nullptr;
  std::vector<DragProbe> probes_;
  zwlr_layer_shell_v1 *layer_shell_ = nullptr;
  ext_foreign_toplevel_list_v1 *toplevel_list_ = nullptr;
  umbriel_toplevel_icon_manager_v1 *icon_mgr_ = nullptr;

  std::vector<std::unique_ptr<OutputInfo>> outputs_;

  std::vector<std::unique_ptr<ForeignToplevel>> toplevels_;
  std::unordered_map<wl_output *, std::string> output_names_;
  wl_output *target_output_ = nullptr;
  CaptureGlobals cap_globals_;
  UmbrielIpc ipc_;
  WlrBackend wlr_;
  IconCache icons_;
  wl_surface *surface_ = nullptr;
  zwlr_layer_surface_v1 *layer_surf_ = nullptr;

  wl_callback *frame_cb_ = nullptr;
  xkb_context *xkb_ctx_ = nullptr;
  xkb_keymap *xkb_keymap_ = nullptr;
  xkb_state *xkb_state_ = nullptr;
  xkb_mod_index_t alt_mod_idx_ = XKB_MOD_INVALID;

  std::string umbriel_sock_path_;
  std::string trigger_sock_path_;
  int trigger_fd_ = -1;

  Mode mode_ = Mode::Closed;
  bool hold_mode_ = false;
  bool drag_over_probe_ = false;
  bool probe_hold_mode_ = false;
  int probe_step_ = 0;
  double probe_deadline_ = 0;
  double drag_hide_at_ = 0;
  bool configured_ = false;
  bool saw_kbd_enter_ = false;
  bool needs_redraw_ = false, capture_arrived_ = false;
  bool hud_dirty_ = true;

  int desired_w_ = 0, desired_h_ = 0, buf_scale_ = 1, selected_ = 0;
  bool use_ipc_ = false, running_ = true, output_dirty_ = false;
  double last_time_ = 0;
  std::vector<std::unique_ptr<SwitcherItem>> items_;
  Pointer ptr_;
  uint32_t ptr_enter_serial_ = 0, cursor_shape_ = 0;
  uint32_t repeat_key_ = 0;
  double repeat_at_ = 0, repeat_delay_ = .4, last_trigger_ = 0;
};
