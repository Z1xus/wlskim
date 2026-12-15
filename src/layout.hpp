#pragma once
#include "types.hpp"
#include <array>
#include <vector>

struct Vtx {
  float x, y, z, w, u, v;
};
using Quad = std::array<Vtx, 4>;

struct Motion {
  Spring lift, hover, yaw, pitch, close_vis, close_hov;
  float live_a = 0;
  double closing_since = 0;
};

struct Pointer {
  double x = -1, y = -1;
  int hovered = -1, close_hovered = -1;
  bool inside = false, moved = false;
};

int wrap_index(int j, int n);

struct Layout {
  explicit Layout(const Config &cfg) : config(cfg) {}
  const Config &config;
  int panel_w = 0, panel_h = 0, cols = 1, rows = 1, vis_rows = 1, top_row = 0, count = 0;
  float card_w = 0, card_h = 0, card_r = 0, focal = 1, hud_y = 0;
  Spring scroll, opening, hud;
  std::vector<Card> cards;
  bool moving = false;

  void compute(int n, int out_w, int out_h);
  void reveal(int selected);
  int adjacent_row(int selected, int delta) const;
  void slot_center(int i, float &x, float &y) const;
  float row_alpha(int i) const;
  int hit_test(double x, double y, bool full) const;
  int hit_test_close(double x, double y) const;
  void project_card_pt(const Card &c, float u, float v, float &sx, float &sy, float &w_out) const;
  Quad plane_quad(const Card &c, float u0, float v0, float u1, float v1) const;
  Quad screen_quad(float x, float y, float w, float h) const;
  void begin_frame(float elapsed);
  void add_card(int i, Motion &motion, int selected, const Pointer &pointer, bool live, double now);
  void sort_cards();

private:
  void step(Spring &spring, float target, float omega);
  float dt = 0;
};
