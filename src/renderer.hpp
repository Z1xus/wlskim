#pragma once
#include "icons.hpp"
#include "layout.hpp"
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <wayland-egl.h>

struct CaptureSlot;
struct wl_display;

class Renderer {
public:
  explicit Renderer(const Layout &layout) : layout_(layout) {}
  bool init(wl_display *display);
  bool open(wl_surface *surface, int scale);
  void resize(int scale);
  void close();
  void shutdown();
  EGLDisplay display() const { return egl_dpy_; }
  bool external() const { return prog_card_[1].id != 0; }
  void upload_icon(GLuint &texture, const Icon &icon);
  void delete_icon(GLuint &texture);
  IconPtr monogram(const WindowInfo &info) const;
  void begin();
  void draw_card(const Card &c, const CaptureSlot *slot, GLuint icon, float live);
  void rebuild_hud_texture(const WindowInfo &sel, std::string app, int selected);
  void draw_hud(GLuint icon);
  bool present();

private:
  struct CardProgram {
    GLuint id = 0;
    GLint tex, size, radius, fit, cover, live, sel, hover, close_vis, close_hov, alpha, tilt, accent, glass, badge,
        transform, bg, error, muted;
  };
  bool link_programs();
  void draw_tex(GLuint tex, const Quad &q, float alpha);
  const Layout &layout_;
  EGLDisplay egl_dpy_ = EGL_NO_DISPLAY;
  EGLConfig egl_cfg_ = nullptr;
  EGLContext egl_ctx_ = EGL_NO_CONTEXT;
  EGLSurface egl_surf_ = EGL_NO_SURFACE;

  wl_egl_window *egl_win_ = nullptr;
  int buf_scale_ = 1;
  GLuint prog_tex_ = 0, hud_tex_ = 0;
  GLint tex_alpha_ = -1;
  CardProgram prog_card_[2]{};
  int hud_w_ = 0, hud_h_ = 0;
  float hud_icon_x_ = 0, hud_icon_y_ = 0;
};
