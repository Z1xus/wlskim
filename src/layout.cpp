#include "layout.hpp"
#include <algorithm>
#include <cmath>

int wrap_index(int j, int n) { return ((j % n) + n) % n; }

void Layout::reveal(int selected) {
  top_row = std::clamp(top_row, 0, rows - vis_rows);
  int row = selected / cols;
  top_row = std::clamp(top_row, row - vis_rows + 1, row);
}

int Layout::adjacent_row(int selected, int delta) const {
  if (rows < 2) {
    return selected;
  }
  int n = count;
  float x = 0.0f;
  float y = 0.0f;
  slot_center(selected, x, y);
  int row = wrap_index(selected / cols + delta, rows);
  int best = row * cols;
  float best_d = 1e9f;
  for (int i = row * cols; i < std::min(n, (row + 1) * cols); ++i) {
    float cx = 0.0f;
    slot_center(i, cx, y);
    if (std::abs(cx - x) < best_d) {
      best_d = std::abs(cx - x);
      best = i;
    }
  }
  return best;
}

void Layout::compute(int n, int out_w, int out_h) {
  count = n;
  cards.clear();
  const auto &l = config.layout;
  cols = std::min(l.max_columns, n <= 3   ? n
                                 : n == 4 ? 2
                                 : n <= 9 ? 3
                                          : std::max(4, static_cast<int>(std::ceil(std::sqrt(n)))));
  rows = (n + cols - 1) / cols;
  vis_rows = std::min(rows, l.max_visible_rows);
  float bottom = config.behavior.show_hud ? config.theme.hud_gap + config.theme.hud_height + 18.f : l.margin;
  float fc = static_cast<float>(cols);
  float fv = static_cast<float>(vis_rows);
  float fit_w = (static_cast<float>(out_w) * l.max_screen_width_ratio - 2.0f * config.layout.margin -
                 (fc - 1.0f) * config.layout.gap) /
                fc;
  float fit_h = (static_cast<float>(out_h) * l.max_screen_height_ratio - config.layout.margin - bottom -
                 (fv - 1.0f) * config.layout.gap) /
                fv;
  card_w = std::floor(std::max(l.min_card_width, std::min({l.max_card_width, fit_w, fit_h * l.aspect_ratio})));
  card_h = std::max(1.f, std::round(card_w / l.aspect_ratio));
  card_r = std::min(std::min(card_w, card_h) * .5f,
                    l.corner_radius > 0 ? l.corner_radius : std::clamp(card_w * .04f, 8.f, 12.f));
  focal = 2.4f * card_w;
  float grid_w = fc * card_w + (fc - 1.0f) * config.layout.gap;
  float grid_h = fv * card_h + (fv - 1.0f) * config.layout.gap;
  panel_w = std::max(460, static_cast<int>(std::ceil(grid_w + 2.0f * config.layout.margin)));
  panel_h = static_cast<int>(std::ceil(config.layout.margin + grid_h + bottom));
  hud_y = config.layout.margin + grid_h + config.theme.hud_gap;
}

void Layout::slot_center(int i, float &x, float &y) const {
  int n = count;
  int row = i / cols;
  int in_row = std::min(cols, n - row * cols);
  float rw = static_cast<float>(in_row) * card_w + static_cast<float>(in_row - 1) * config.layout.gap;
  x = (static_cast<float>(panel_w) - rw) * 0.5f + static_cast<float>(i % cols) * (card_w + config.layout.gap) +
      card_w * 0.5f;
  y = config.layout.margin + (static_cast<float>(row) - scroll.x) * (card_h + config.layout.gap) + card_h * 0.5f;
}

float Layout::row_alpha(int i) const {
  int row = i / cols;
  float rr = static_cast<float>(row) - scroll.x;
  return std::clamp(std::min(rr + 1.0f, static_cast<float>(vis_rows) - rr), 0.0f, 1.0f);
}

int Layout::hit_test(double x, double y, bool full) const {
  for (int i = 0; i < count; ++i) {
    float cx = 0.0f;
    float cy = 0.0f;
    slot_center(i, cx, cy);
    if (std::abs(x - cx) <= card_w * 0.5f && std::abs(y - cy) <= card_h * 0.5f &&
        row_alpha(i) >= (full ? 0.5f : 0.99f)) {
      return i;
    }
  }
  return -1;
}

int Layout::hit_test_close(double x, double y) const {
  if (!config.behavior.close_button)
    return -1;
  const float inset = config.layout.close_inset;
  const float hit_radius = config.layout.close_size * .5f + 4.f;
  if (cards.empty()) {
    for (int i = count - 1; i >= 0; --i) {
      if (row_alpha(i) < 0.5f) {
        continue;
      }
      float cx = 0.0f;
      float cy = 0.0f;
      slot_center(i, cx, cy);
      float dx = static_cast<float>(x) - (cx + card_w * 0.5f - inset);
      float dy = static_cast<float>(y) - (cy - card_h * 0.5f + inset);
      if (dx * dx + dy * dy <= hit_radius * hit_radius) {
        return i;
      }
    }
    return -1;
  }
  float ux = 1.0f - inset / card_w;
  float vy = inset / card_h;
  for (auto it = cards.rbegin(); it != cards.rend(); ++it) {
    if (it->alpha < 0.5f) {
      continue;
    }
    float bx = 0.0f;
    float by = 0.0f;
    float w = 1.0f;
    project_card_pt(*it, ux, vy, bx, by, w);
    float r = hit_radius / std::max(0.25f, w);
    float dx = static_cast<float>(x) - bx;
    float dy = static_cast<float>(y) - by;
    if (dx * dx + dy * dy <= r * r) {
      return it->item;
    }
  }
  return -1;
}

void Layout::project_card_pt(const Card &c, float u, float v, float &sx, float &sy, float &w_out) const {
  float cy = std::cos(c.yaw);
  float sy_a = std::sin(c.yaw);
  float cp = std::cos(c.pitch);
  float sp = std::sin(c.pitch);
  float lx = (u - 0.5f) * card_w;
  float ly = (v - 0.5f) * card_h;
  float x = lx * cy;
  float y = ly * cp + lx * sy_a * sp;
  float z = ly * sp - lx * sy_a * cp + c.z;
  w_out = (focal - z) / focal;
  sx = c.cx + x / w_out;
  sy = c.cy + y / w_out;
}

Quad Layout::plane_quad(const Card &c, float u0, float v0, float u1, float v1) const {
  auto pt = [&](float u, float v) {
    float sx = 0.0f;
    float sv = 0.0f;
    float w = 1.0f;
    project_card_pt(c, u, v, sx, sv, w);
    return Vtx{(sx / static_cast<float>(panel_w) * 2.0f - 1.0f) * w,
               (1.0f - sv / static_cast<float>(panel_h) * 2.0f) * w,
               0.0f,
               w,
               u,
               v};
  };
  return {pt(u0, v0), pt(u1, v0), pt(u0, v1), pt(u1, v1)};
}

Quad Layout::screen_quad(float x, float y, float w, float h) const {
  auto pt = [&](float px, float py, float u, float v) {
    return Vtx{px / static_cast<float>(panel_w) * 2.0f - 1.0f,
               1.0f - py / static_cast<float>(panel_h) * 2.0f,
               0.0f,
               1.0f,
               u,
               v};
  };
  return {pt(x, y, 0, 0), pt(x + w, y, 1, 0), pt(x, y + h, 0, 1), pt(x + w, y + h, 1, 1)};
}

void Layout::step(Spring &spring, float target, float omega) {
  if (!config.behavior.animations) {
    spring = {target, 0};
    return;
  }
  float y = spring.x - target;
  float decay = std::exp(-omega * dt);
  float speed = spring.v + omega * y;
  spring.x = target + (y + speed * dt) * decay;
  spring.v = (spring.v - omega * speed * dt) * decay;
  if (std::abs(spring.x - target) < .0001f && std::abs(spring.v) < .001f)
    spring = {target, 0};
  else
    moving = true;
}

void Layout::begin_frame(float elapsed) {
  moving = false;
  dt = std::clamp(elapsed, 0.f, 1.f / 30.f) * config.behavior.animation_speed;
  step(opening, 1, 13);
  if (config.behavior.show_hud)
    step(hud, 1, 18);
  step(scroll, static_cast<float>(top_row), 15);
  cards.clear();
}

void Layout::add_card(int i, Motion &it, int selected, const Pointer &pointer, bool live, double now) {
  int sr = selected / cols;
  int sc = selected % cols;
  float dmax = static_cast<float>(rows + cols - 2);
  Card c;
  c.item = i;
  slot_center(i, c.cx, c.cy);
  bool sel = i == selected;
  bool hov = i == pointer.hovered;
  float ty = 0.0f;
  float tp = 0.0f;
  if ((sel || hov) && pointer.inside) {
    float nx = (static_cast<float>(pointer.x) - c.cx) / (card_w * 0.5f);
    float ny = (static_cast<float>(pointer.y) - c.cy) / (card_h * 0.5f);
    if (std::abs(nx) <= 1.1f && std::abs(ny) <= 1.1f) {
      ty = nx * 0.14f * config.behavior.tilt_strength;
      tp = -ny * 0.10f * config.behavior.tilt_strength;
    }
  }
  if (it.closing_since > 0.0 && now - it.closing_since >= 0.6) {
    it.closing_since = 0.0;
  }
  step(it.lift, sel ? 1.0f : 0.0f, 16.0f);
  step(it.hover, hov && !sel ? 1.0f : 0.0f, 18.0f);
  step(it.yaw, ty, 10.0f);
  step(it.pitch, tp, 10.0f);
  step(it.close_vis, config.behavior.close_button && hov ? 1.0f : 0.0f, 20.0f);
  step(it.close_hov, i == pointer.close_hovered ? 1.0f : 0.0f, 22.0f);

  float dist = static_cast<float>(std::abs(i / cols - sr) + std::abs(i % cols - sc));
  float o = std::clamp(opening.x * (1.0f + 0.05f * dmax) - 0.05f * dist, 0.0f, 1.0f);
  c.z = (it.lift.x * 0.06f + it.hover.x * 0.03f - (1.0f - o) * 0.2f) * focal;
  c.yaw = it.yaw.x;
  c.pitch = it.pitch.x;
  c.alpha = o * row_alpha(i) * (it.closing_since > 0.0 ? 0.45f : 1.0f);
  c.sel = std::clamp(it.lift.x, 0.0f, 1.0f);
  c.hover = std::clamp(it.hover.x, 0.0f, 1.0f);
  c.close_vis = std::clamp(it.close_vis.x, 0.0f, 1.0f);
  c.close_hov = std::clamp(it.close_hov.x, 0.0f, 1.0f);
  if (c.alpha > 0.002f) {
    cards.push_back(c);
  }

  it.live_a = live ? (config.behavior.animations && o >= 1.f ? std::min(1.f, it.live_a + dt * 5.f) : 1.f) : 0.f;
  if (live && it.live_a < 1.f)
    moving = true;
}
void Layout::sort_cards() {
  std::stable_sort(cards.begin(), cards.end(),
                   [](const Card &a, const Card &b) { return (a.sel * 2.0f + a.hover) < (b.sel * 2.0f + b.hover); });
}
