#include "renderer.hpp"
#include "capture.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <pango/pangocairo.h>

static constexpr float kHudIcon = 18;
static constexpr float kCardPad = 14;

static const char *kVertSrc = R"(
attribute vec4 a_pos;
attribute vec2 a_uv;
varying vec2 v_uv;
void main() {
  v_uv = a_uv;
  gl_Position = a_pos;
}
)";

static const char *kHead2d = "#extension GL_OES_standard_derivatives : enable\n#define SAMPLER sampler2D\n";
static const char *kHeadExt = "#extension GL_OES_EGL_image_external : require\n"
                              "#extension GL_OES_standard_derivatives : enable\n#define SAMPLER samplerExternalOES\n";

static const char *kPrelude = R"(
precision highp float;
varying vec2 v_uv;
float sdRoundBox(vec2 p, vec2 b, float r) {
  vec2 q = abs(p) - b + vec2(r);
  return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;
}
)";

static const char *kTexFrag = R"(
uniform sampler2D u_tex;
uniform float u_alpha;
void main() { gl_FragColor = texture2D(u_tex, v_uv) * u_alpha; }
)";

static const char *kCardFrag = R"(
uniform SAMPLER u_tex;
uniform vec2 u_size;
uniform float u_radius;
uniform vec4 u_fit;
uniform vec4 u_cover;
uniform float u_live;
uniform float u_sel;
uniform float u_hover;
uniform float u_close_vis;
uniform float u_close_hov;
uniform float u_alpha;
uniform vec2 u_tilt;
uniform vec4 u_accent;
uniform vec4 u_glass;
uniform vec4 u_badge;
uniform mat3 u_transform;
uniform vec4 u_bg;
uniform vec4 u_error;
uniform vec4 u_muted;
vec3 sample_frame(vec2 uv) { return texture2D(u_tex, (u_transform * vec3(uv, 1.0)).xy).rgb; }
vec2 remap(vec2 uv, vec4 r) { return (uv - r.xy) / (r.zw - r.xy); }
vec3 content(float aa) {
  vec2 ku = remap(v_uv, u_cover);
  vec3 back = vec3(0.0);
  for (int i = -1; i <= 1; i++) {
    for (int j = -1; j <= 1; j++) {
      back += sample_frame(ku + vec2(float(i), float(j)) * 0.04);
    }
  }
  vec2 cu = remap(v_uv, u_fit);
  vec2 fh = (u_fit.zw - u_fit.xy) * 0.5;
  vec2 q = (abs(v_uv - u_fit.xy - fh) - fh) * u_size;
  return mix(back * (0.3 / 9.0), sample_frame(cu), clamp(0.5 - max(q.x, q.y) / aa, 0.0, 1.0));
}
void main() {
  vec2 p = (v_uv - 0.5) * u_size;
  float d = sdRoundBox(p, u_size * 0.5, u_radius);
  float aa = max(fwidth(d), 0.0001);
  float inside = clamp(0.5 - d / aa, 0.0, 1.0);
  vec2 ar = vec2(u_size.x / u_size.y, 1.0);
  vec2 g = (v_uv - vec2(0.5, 0.44)) * ar;
  vec3 col = u_glass.rgb + u_accent.rgb * u_accent.a * 0.13 * exp(-dot(g, g) * 3.0) + vec3(0.03) * (1.0 - v_uv.y);
  if (u_live > 0.0) col = mix(col, content(aa), u_live);
  float focus = max(u_sel, u_hover * 0.65);
  float dim = 1.0 - focus;
  col = mix(col, vec3(dot(col, vec3(0.299, 0.587, 0.114))), dim * 0.25) * (1.0 - dim * 0.22);
  vec2 sq = (v_uv - vec2(0.5 - u_tilt.x * 2.0, 0.1 + u_tilt.y * 2.0)) * ar;
  col += vec3(0.025 + 0.045 * focus) * exp(-dot(sq, sq) * 4.0);
  float border_w = mix(mix(1.0, 1.5, u_hover), 2.0, u_sel);
  float ring = clamp((d + border_w) / aa + 0.5, 0.0, 1.0);
  float bev = smoothstep(-5.0, -border_w, d) * (1.0 - ring);
  float lit = dot(normalize(p + vec2(0.0001)), vec2(0.0, -1.0));
  col += vec3(0.06) * bev * max(lit, 0.0) - vec3(0.04) * bev * max(-lit, 0.0);
  vec3 bcol = mix(vec3(1.0), u_accent.rgb, u_sel * u_accent.a);
  float balpha = mix(mix(0.14, 0.58, u_hover), 0.95, u_sel);
  col = mix(col, bcol, ring * balpha);
  if (u_close_vis > 0.005) {
    float cscale = mix(0.86, 1.0, u_close_vis) * mix(1.0, 1.06, u_close_hov);
    vec2 bp = (p - vec2(u_size.x * 0.5 - u_badge.x, -u_size.y * 0.5 + u_badge.x)) / cscale;
    float cd = sdRoundBox(bp, vec2(u_badge.y), u_badge.z);
    float caa = max(fwidth(cd), 0.0001);
    float cm = clamp(0.5 - cd / caa, 0.0, 1.0);
    float bsh = (1.0 - smoothstep(0.0, 4.5, cd)) * (1.0 - cm) * 0.34 * u_close_vis;
    col *= (1.0 - bsh);
    vec3 cbg = mix(u_bg.rgb + vec3(0.02), mix(u_bg.rgb, u_error.rgb, 0.24 * u_error.a), u_close_hov);
    col = mix(col, cbg, cm * min(1.0, mix(0.76, 0.88, u_close_hov) * (u_bg.a / 0.8)) * u_close_vis);
    float crim = clamp((cd + 1.0) / caa + 0.5, 0.0, 1.0) * cm;
    vec3 crcol = mix(vec3(1.0), u_error.rgb, u_close_hov * u_error.a);
    col = mix(col, crcol, crim * mix(0.14, 0.55, u_close_hov) * u_close_vis);
    vec2 rp = vec2(bp.x + bp.y, bp.y - bp.x) * 0.70710678;
    float bx = length(vec2(max(abs(rp.x) - 3.5 * u_badge.w, 0.0), rp.y)) - 0.62 * u_badge.w;
    float by = length(vec2(rp.x, max(abs(rp.y) - 3.5 * u_badge.w, 0.0))) - 0.62 * u_badge.w;
    float xd = min(bx, by);
    float xaa = max(fwidth(xd), 0.0001);
    float xm = clamp(0.5 - xd / xaa, 0.0, 1.0);
    vec3 xcol = mix(u_muted.rgb, u_error.rgb, u_close_hov);
    col = mix(col, xcol, xm * mix(0.92 * u_muted.a, u_error.a, u_close_hov) * u_close_vis);
  }
  float off = 2.0 + 4.0 * focus;
  float blur = 5.0 + 5.0 * focus;
  float ds = sdRoundBox(p - vec2(0.0, off), u_size * 0.5 - 1.5, u_radius);
  float sh = (1.0 - smoothstep(-blur * 0.4, blur, ds)) * (0.22 + 0.14 * focus);
  float body = mix(u_glass.a, 1.0, u_live);
  gl_FragColor = mix(vec4(0.0, 0.0, 0.0, sh), vec4(col * body, body), inside) * u_alpha;
}
)";

static GLuint compile_shader(GLenum type, const std::string &src) {
  GLuint s = glCreateShader(type);
  const char *p = src.c_str();
  glShaderSource(s, 1, &p, nullptr);
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char log[1024];
    glGetShaderInfoLog(s, sizeof(log), nullptr, log);
    std::fprintf(stderr, "wlskimd shader error: %s\n", log);
    glDeleteShader(s);
    return 0;
  }
  return s;
}

static GLuint link_program(const std::string &fsrc) {
  GLuint vs = compile_shader(GL_VERTEX_SHADER, kVertSrc);
  GLuint fs = compile_shader(GL_FRAGMENT_SHADER, fsrc);
  if (!vs || !fs) {
    glDeleteShader(vs);
    glDeleteShader(fs);
    return 0;
  }
  GLuint p = glCreateProgram();
  glAttachShader(p, vs);
  glAttachShader(p, fs);
  glBindAttribLocation(p, 0, "a_pos");
  glBindAttribLocation(p, 1, "a_uv");
  glLinkProgram(p);
  glDeleteShader(vs);
  glDeleteShader(fs);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) {
    char log[1024];
    glGetProgramInfoLog(p, sizeof(log), nullptr, log);
    std::fprintf(stderr, "wlskimd link error: %s\n", log);
    glDeleteProgram(p);
    return 0;
  }
  return p;
}

static std::string short_app_label(const std::string &app_id) {
  size_t dot = app_id.rfind('.');
  std::string s = (dot != std::string::npos && dot + 1 < app_id.size()) ? app_id.substr(dot + 1) : app_id;
  if (!s.empty()) {
    s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
  }
  return s;
}

static void cairo_round_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
  cairo_new_sub_path(cr);
  cairo_arc(cr, x + w - r, y + r, r, -M_PI_2, 0.0);
  cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI_2);
  cairo_arc(cr, x + r, y + h - r, r, M_PI_2, M_PI);
  cairo_arc(cr, x + r, y + r, r, M_PI, 3.0 * M_PI_2);
  cairo_close_path(cr);
}

static void upload_rgba(GLuint &tex, int &tw, int &th, int w, int h, const uint8_t *rgba) {
  bool created = tex == 0;
  if (created) {
    glGenTextures(1, &tex);
  }
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  if (created || tw != w || th != h) {
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    tw = w;
    th = h;
  } else {
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
  }
  glBindTexture(GL_TEXTURE_2D, 0);
}

static void upload_cairo(cairo_surface_t *cs, GLuint &tex, int &tw, int &th) {
  cairo_surface_flush(cs);
  int w = cairo_image_surface_get_width(cs);
  int h = cairo_image_surface_get_height(cs);
  int stride = cairo_image_surface_get_stride(cs);
  const uint8_t *src = cairo_image_surface_get_data(cs);
  std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4);
  for (int y = 0; y < h; ++y) {
    const uint8_t *row = src + static_cast<size_t>(y) * stride;
    uint8_t *dst = rgba.data() + static_cast<size_t>(y) * w * 4;
    for (int x = 0; x < w; ++x) {
      dst[x * 4 + 0] = row[x * 4 + 2];
      dst[x * 4 + 1] = row[x * 4 + 1];
      dst[x * 4 + 2] = row[x * 4 + 0];
      dst[x * 4 + 3] = row[x * 4 + 3];
    }
  }
  upload_rgba(tex, tw, th, w, h, rgba.data());
}

static Quad local_uv(Quad q) {
  q[0].u = 0.0f;
  q[0].v = 0.0f;
  q[1].u = 1.0f;
  q[1].v = 0.0f;
  q[2].u = 0.0f;
  q[2].v = 1.0f;
  q[3].u = 1.0f;
  q[3].v = 1.0f;
  return q;
}

bool Renderer::init(wl_display *display_) {
  egl_dpy_ = eglGetDisplay(reinterpret_cast<EGLNativeDisplayType>(display_));
  if (egl_dpy_ == EGL_NO_DISPLAY || !eglInitialize(egl_dpy_, nullptr, nullptr)) {
    std::fprintf(stderr, "wlskimd: eglInitialize failed\n");
    return false;
  }
  eglBindAPI(EGL_OPENGL_ES_API);
  static constexpr EGLint kCfgAttrs[] = {
      EGL_SURFACE_TYPE,    EGL_WINDOW_BIT,     EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
      EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE,
  };
  EGLint n = 0;
  if (!eglChooseConfig(egl_dpy_, kCfgAttrs, &egl_cfg_, 1, &n) || n < 1) {
    std::fprintf(stderr, "wlskimd: eglChooseConfig failed\n");
    return false;
  }
  static constexpr EGLint kCtxAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  egl_ctx_ = eglCreateContext(egl_dpy_, egl_cfg_, EGL_NO_CONTEXT, kCtxAttrs);
  if (egl_ctx_ == EGL_NO_CONTEXT) {
    std::fprintf(stderr, "wlskimd: eglCreateContext failed\n");
    return false;
  }
  if (eglMakeCurrent(egl_dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, egl_ctx_)) {
    bool ok = link_programs();
    eglMakeCurrent(egl_dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    return ok;
  }
  return true;
}

bool Renderer::link_programs() {
  std::string h2 = std::string(kHead2d) + kPrelude;
  prog_tex_ = link_program(h2 + kTexFrag);
  if (!prog_tex_)
    return false;
  glUseProgram(prog_tex_);
  glUniform1i(glGetUniformLocation(prog_tex_, "u_tex"), 0);
  tex_alpha_ = glGetUniformLocation(prog_tex_, "u_alpha");
  auto *extensions = reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS));
  for (int i = 0; i < 2; ++i) {
    if (i && (!extensions || !std::strstr(extensions, "GL_OES_EGL_image_external")))
      break;
    auto &p = prog_card_[i];
    p.id = link_program((i ? std::string(kHeadExt) + kPrelude : h2) + kCardFrag);
    if (!p.id)
      return i == 1;
    p.tex = glGetUniformLocation(p.id, "u_tex");
    p.size = glGetUniformLocation(p.id, "u_size");
    p.radius = glGetUniformLocation(p.id, "u_radius");
    p.fit = glGetUniformLocation(p.id, "u_fit");
    p.cover = glGetUniformLocation(p.id, "u_cover");
    p.live = glGetUniformLocation(p.id, "u_live");
    p.sel = glGetUniformLocation(p.id, "u_sel");
    p.hover = glGetUniformLocation(p.id, "u_hover");
    p.close_vis = glGetUniformLocation(p.id, "u_close_vis");
    p.close_hov = glGetUniformLocation(p.id, "u_close_hov");
    p.alpha = glGetUniformLocation(p.id, "u_alpha");
    p.tilt = glGetUniformLocation(p.id, "u_tilt");
    p.accent = glGetUniformLocation(p.id, "u_accent");
    p.glass = glGetUniformLocation(p.id, "u_glass");
    p.badge = glGetUniformLocation(p.id, "u_badge");
    p.transform = glGetUniformLocation(p.id, "u_transform");
    p.bg = glGetUniformLocation(p.id, "u_bg");
    p.error = glGetUniformLocation(p.id, "u_error");
    p.muted = glGetUniformLocation(p.id, "u_muted");
    glUseProgram(p.id);
    glUniform1i(p.tex, 0);
  }
  return true;
}

bool Renderer::open(wl_surface *surface, int scale) {
  buf_scale_ = scale;
  egl_win_ = wl_egl_window_create(surface, layout_.panel_w * scale, layout_.panel_h * scale);
  if (!egl_win_)
    return false;
  egl_surf_ = eglCreateWindowSurface(egl_dpy_, egl_cfg_, reinterpret_cast<EGLNativeWindowType>(egl_win_), nullptr);
  if (egl_surf_ == EGL_NO_SURFACE || !eglMakeCurrent(egl_dpy_, egl_surf_, egl_surf_, egl_ctx_))
    return false;
  eglSwapInterval(egl_dpy_, 0);
  return prog_tex_ != 0 || link_programs();
}

void Renderer::resize(int scale) {
  buf_scale_ = scale;
  if (egl_win_)
    wl_egl_window_resize(egl_win_, layout_.panel_w * scale, layout_.panel_h * scale, 0, 0);
}

void Renderer::close() {
  if (hud_tex_)
    glDeleteTextures(1, &hud_tex_);
  hud_tex_ = 0;
  hud_w_ = hud_h_ = 0;
  eglMakeCurrent(egl_dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  if (egl_surf_ != EGL_NO_SURFACE)
    eglDestroySurface(egl_dpy_, egl_surf_);
  egl_surf_ = EGL_NO_SURFACE;
  if (egl_win_)
    wl_egl_window_destroy(egl_win_);
  egl_win_ = nullptr;
}

void Renderer::shutdown() {
  if (egl_ctx_ != EGL_NO_CONTEXT) {
    if (eglMakeCurrent(egl_dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, egl_ctx_)) {
      for (GLuint p : {prog_tex_, prog_card_[0].id, prog_card_[1].id})
        if (p)
          glDeleteProgram(p);
      eglMakeCurrent(egl_dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    eglDestroyContext(egl_dpy_, egl_ctx_);
  }
  if (egl_dpy_ != EGL_NO_DISPLAY)
    eglTerminate(egl_dpy_);
}

void Renderer::delete_icon(GLuint &texture) {
  if (texture)
    glDeleteTextures(1, &texture);
  texture = 0;
}

void Renderer::upload_icon(GLuint &texture, const Icon &icon) {
  if (texture == 0) {
    glGenTextures(1, &texture);
  }
  glBindTexture(GL_TEXTURE_2D, texture);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, icon.w, icon.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, icon.rgba.data());
  glGenerateMipmap(GL_TEXTURE_2D);
  glBindTexture(GL_TEXTURE_2D, 0);
}

IconPtr Renderer::monogram(const WindowInfo &info) const {
  const Theme &th = layout_.config.theme;
  cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, kIconPx, kIconPx);
  cairo_t *cr = cairo_create(cs);
  cairo_round_rect(cr, 8, 8, kIconPx - 16, kIconPx - 16, 28);
  cairo_pattern_t *grad = cairo_pattern_create_linear(0, 8, 0, kIconPx - 8);
  cairo_pattern_add_color_stop_rgb(grad, 0, th.accent.r * 0.62, th.accent.g * 0.62, th.accent.b * 0.62);
  cairo_pattern_add_color_stop_rgb(grad, 1, th.accent.r * 0.34, th.accent.g * 0.34, th.accent.b * 0.34);
  cairo_set_source(cr, grad);
  cairo_fill_preserve(cr);
  cairo_pattern_destroy(grad);
  cairo_set_source_rgba(cr, 1, 1, 1, 0.22);
  cairo_set_line_width(cr, 2);
  cairo_stroke(cr);

  std::string label = info.app_id.empty() ? info.title : short_app_label(info.app_id);
  gchar *ch =
      g_utf8_strup(label.empty() ? "?" : label.substr(0, g_utf8_next_char(label.c_str()) - label.c_str()).c_str(), -1);
  PangoFontDescription *font = pango_font_description_from_string("Inter Variable SemiBold 46");
  PangoLayout *layout = pango_cairo_create_layout(cr);
  pango_layout_set_font_description(layout, font);
  pango_layout_set_text(layout, ch, -1);
  int tw = 0;
  int tht = 0;
  pango_layout_get_pixel_size(layout, &tw, &tht);
  cairo_set_source_rgba(cr, 1, 1, 1, 0.95);
  cairo_move_to(cr, (kIconPx - tw) * 0.5, (kIconPx - tht) * 0.5);
  pango_cairo_show_layout(cr, layout);
  g_object_unref(layout);
  pango_font_description_free(font);
  g_free(ch);
  cairo_destroy(cr);
  cairo_surface_flush(cs);
  auto icon = icon_from_argb(cairo_image_surface_get_data(cs), kIconPx, kIconPx, cairo_image_surface_get_stride(cs));
  cairo_surface_destroy(cs);
  return icon;
}

void Renderer::begin() {
  glViewport(0, 0, layout_.panel_w * buf_scale_, layout_.panel_h * buf_scale_);
  glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
}

bool Renderer::present() { return eglSwapBuffers(egl_dpy_, egl_surf_); }

static void draw_quad(const Quad &q) {
  glEnableVertexAttribArray(0);
  glEnableVertexAttribArray(1);
  glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Vtx), &q[0].x);
  glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vtx), &q[0].u);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void Renderer::draw_tex(GLuint tex, const Quad &q, float alpha) {
  glUseProgram(prog_tex_);
  glUniform1f(tex_alpha_, alpha);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, tex);

  draw_quad(q);
  glBindTexture(GL_TEXTURE_2D, 0);
}

void Renderer::draw_card(const Card &c, const CaptureSlot *slot, GLuint icon, float live) {
  const auto &th = layout_.config.theme;
  const auto &l = layout_.config.layout;
  const auto &p = prog_card_[slot && slot->is_external];
  glUseProgram(p.id);
  glUniform4f(p.badge, l.close_inset, l.close_size * .5f, std::min(l.close_radius, l.close_size * .5f),
              l.close_size / Config::Layout{}.close_size);

  std::array<float, 4> fit = {0, 0, 1, 1};
  std::array<float, 4> cover = {0, 0, 1, 1};
  if (slot) {
    static constexpr float transforms[][9] = {{1, 0, 0, 0, 1, 0, 0, 0, 1},   {0, -1, 0, 1, 0, 0, 0, 1, 1},
                                              {-1, 0, 0, 0, -1, 0, 1, 1, 1}, {0, 1, 0, -1, 0, 0, 1, 0, 1},
                                              {-1, 0, 0, 0, 1, 0, 1, 0, 1},  {0, 1, 0, 1, 0, 0, 0, 0, 1},
                                              {1, 0, 0, 0, -1, 0, 0, 1, 1},  {0, -1, 0, -1, 0, 0, 1, 1, 1}};
    glUniformMatrix3fv(p.transform, 1, GL_FALSE, transforms[slot->transform % 8]);
    float aspect = static_cast<float>(slot->width) / slot->height;
    float r = (slot->transform % 2 ? 1.f / aspect : aspect) / l.aspect_ratio;
    if (r > 1.0f) {
      fit = {0, 0.5f - 0.5f / r, 1, 0.5f + 0.5f / r};
      cover = {0.5f - 0.5f * r, 0, 0.5f + 0.5f * r, 1};
    } else {
      fit = {0.5f - 0.5f * r, 0, 0.5f + 0.5f * r, 1};
      cover = {0, 0.5f - 0.5f / r, 1, 0.5f + 0.5f / r};
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(slot->is_external ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D, slot->tex);
  }

  glUniform2f(p.size, layout_.card_w, layout_.card_h);
  glUniform1f(p.radius, layout_.card_r);
  glUniform4f(p.fit, fit[0], fit[1], fit[2], fit[3]);
  glUniform4f(p.cover, cover[0], cover[1], cover[2], cover[3]);
  glUniform1f(p.live, slot ? live : 0.0f);
  glUniform1f(p.sel, c.sel);
  glUniform1f(p.hover, c.hover);
  glUniform1f(p.close_vis, c.close_vis);
  glUniform1f(p.close_hov, c.close_hov);
  glUniform1f(p.alpha, c.alpha);
  glUniform2f(p.tilt, c.yaw, c.pitch);
  glUniform4f(p.accent, th.accent.r, th.accent.g, th.accent.b, th.accent.a);
  glUniform4f(p.glass, th.card_background.r, th.card_background.g, th.card_background.b,
              std::min(1.f, th.card_background.a * (.92f * 255.f / 230.f)));
  glUniform4f(p.bg, th.background.r, th.background.g, th.background.b, th.background.a);
  glUniform4f(p.error, th.error.r, th.error.g, th.error.b, th.error.a);
  glUniform4f(p.muted, th.text_muted.r, th.text_muted.g, th.text_muted.b, th.text_muted.a);
  float pu = kCardPad / layout_.card_w;
  float pv = kCardPad / layout_.card_h;
  draw_quad(layout_.plane_quad(c, -pu, -pv, 1.0f + pu, 1.0f + pv));
  if (slot) {
    glBindTexture(slot->is_external ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D, 0);
  }
  float ph = slot ? 1.f - live : 1.f;
  if (ph <= 0.01f || icon == 0) {
    return;
  }
  float hu = layout_.card_h * 0.20f / layout_.card_w;
  float hv = 0.20f;
  draw_tex(icon, local_uv(layout_.plane_quad(c, 0.5f - hu, 0.5f - hv, 0.5f + hu, 0.5f + hv)), c.alpha * ph);
}

void Renderer::rebuild_hud_texture(const WindowInfo &sel, std::string app, int selected_) {
  const float kHudH = layout_.config.theme.hud_height;
  constexpr float kPad = 14.0f;
  constexpr float kIconGap = 10.0f;
  constexpr float kChipH = 22.0f;
  constexpr float kChipPad = 10.0f;
  constexpr float kChipGap = 8.0f;
  float s = static_cast<float>(buf_scale_);
  cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, layout_.panel_w * buf_scale_,
                                                   static_cast<int>(kHudH) * buf_scale_);
  cairo_t *cr = cairo_create(cs);
  cairo_scale(cr, s, s);

  const Theme &th = layout_.config.theme;

  if (app.empty()) {
    app = short_app_label(sel.app_id);
  }
  std::string title = sel.title.empty() ? (app.empty() ? "Window" : app) : sel.title;
  std::vector<std::pair<std::string, bool>> chips;
  if (!app.empty() && app != title) {
    chips.emplace_back(app, false);
  }
  chips.emplace_back(std::to_string(selected_ + 1) + " / " + std::to_string(layout_.count), false);
  if (sel.minimized) {
    chips.emplace_back("Minimized", true);
  }

  PangoFontDescription *font_chip = pango_font_description_from_string(th.font_chip.c_str());
  std::vector<PangoLayout *> chip_layouts;
  float chips_w = 12.0f - kChipGap;
  for (const auto &[text, accent] : chips) {
    PangoLayout *l = pango_cairo_create_layout(cr);
    pango_layout_set_font_description(l, font_chip);
    pango_layout_set_text(l, text.c_str(), -1);
    int w = 0;
    pango_layout_get_pixel_size(l, &w, nullptr);
    chips_w += kChipGap + static_cast<float>(w) + kChipPad * 2.0f;
    chip_layouts.push_back(l);
  }

  PangoFontDescription *font_title = pango_font_description_from_string(th.font_title.c_str());
  PangoLayout *tl = pango_cairo_create_layout(cr);
  pango_layout_set_font_description(tl, font_title);
  pango_layout_set_single_paragraph_mode(tl, TRUE);
  pango_layout_set_ellipsize(tl, PANGO_ELLIPSIZE_END);
  float fixed = kPad * 2.0f + kHudIcon + kIconGap + chips_w;
  float title_max = std::max(120.0f, std::min(static_cast<float>(layout_.panel_w) - 40.0f, 960.0f) - fixed);
  pango_layout_set_width(tl, static_cast<int>(title_max * PANGO_SCALE));
  pango_layout_set_text(tl, title.c_str(), -1);
  int tw = 0;
  int tht = 0;
  pango_layout_get_pixel_size(tl, &tw, &tht);

  float cap_w = fixed + static_cast<float>(tw);
  float cap_x = std::round((static_cast<float>(layout_.panel_w) - cap_w) * 0.5f);
  cairo_round_rect(cr, cap_x + 0.5, 0.5, cap_w - 1.0, kHudH - 1.0, (kHudH - 1.0) * 0.5);
  cairo_set_source_rgba(cr, th.background.r, th.background.g, th.background.b, th.background.a * 0.975);
  cairo_fill_preserve(cr);
  cairo_set_source_rgba(cr, 1, 1, 1, 0.10);
  cairo_set_line_width(cr, 1.0);
  cairo_stroke(cr);

  hud_icon_x_ = cap_x + kPad;
  hud_icon_y_ = (kHudH - kHudIcon) * 0.5f;
  float x = hud_icon_x_ + kHudIcon + kIconGap;
  cairo_set_source_rgba(cr, th.text_primary.r, th.text_primary.g, th.text_primary.b, th.text_primary.a * 0.98);
  cairo_move_to(cr, x, std::round((kHudH - static_cast<float>(tht)) * 0.5f));
  pango_cairo_show_layout(cr, tl);
  x += static_cast<float>(tw) + 12.0f;

  float cy = (kHudH - kChipH) * 0.5f;
  for (size_t i = 0; i < chips.size(); ++i) {
    int w = 0;
    int h = 0;
    pango_layout_get_pixel_size(chip_layouts[i], &w, &h);
    float cw = static_cast<float>(w) + kChipPad * 2.0f;
    cairo_round_rect(cr, x, cy, cw, kChipH, kChipH * 0.5);
    if (chips[i].second) {
      cairo_set_source_rgba(cr, th.accent.r, th.accent.g, th.accent.b, th.accent.a * 0.18);
    } else {
      cairo_set_source_rgba(cr, 1, 1, 1, 0.08);
    }
    cairo_fill(cr);
    if (chips[i].second) {
      cairo_set_source_rgba(cr, th.accent.r, th.accent.g, th.accent.b, th.accent.a);
    } else {
      cairo_set_source_rgba(cr, th.text_muted.r, th.text_muted.g, th.text_muted.b, th.text_muted.a * 0.9);
    }
    cairo_move_to(cr, x + kChipPad, std::round(cy + (kChipH - static_cast<float>(h)) * 0.5f));
    pango_cairo_show_layout(cr, chip_layouts[i]);
    g_object_unref(chip_layouts[i]);
    x += cw + kChipGap;
  }

  g_object_unref(tl);
  pango_font_description_free(font_title);
  pango_font_description_free(font_chip);
  cairo_destroy(cr);
  upload_cairo(cs, hud_tex_, hud_w_, hud_h_);
  cairo_surface_destroy(cs);
}

void Renderer::draw_hud(GLuint icon) {
  const float kHudH = layout_.config.theme.hud_height;
  float s = static_cast<float>(buf_scale_);
  float ha = std::clamp(layout_.hud.x, 0.0f, 1.0f) * std::clamp(layout_.opening.x, 0.0f, 1.0f);

  float y = std::round((layout_.hud_y + (1.0f - layout_.hud.x) * 6.0f) * s) / s;
  if (hud_tex_ != 0) {
    draw_tex(hud_tex_, layout_.screen_quad(0.0f, y, static_cast<float>(layout_.panel_w), kHudH), ha);
  }

  if (icon != 0) {
    draw_tex(icon, layout_.screen_quad(hud_icon_x_, y + hud_icon_y_, kHudIcon, kHudIcon), ha);
  }
}
