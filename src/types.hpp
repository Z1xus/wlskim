#pragma once
#include <string>

struct Rgba {
  float r, g, b, a;
  bool operator==(const Rgba &) const = default;
};

struct Theme {
  bool follow_compositor = true;
  Rgba background{9 / 255.f, 11 / 255.f, 13 / 255.f, 204 / 255.f};
  Rgba card_background{19 / 255.f, 22 / 255.f, 26 / 255.f, 230 / 255.f};
  Rgba accent{154 / 255.f, 204 / 255.f, 242 / 255.f, 255 / 255.f};
  Rgba error{255 / 255.f, 180 / 255.f, 171 / 255.f, 255 / 255.f};
  Rgba text_primary{226 / 255.f, 226 / 255.f, 229 / 255.f, 255 / 255.f};
  Rgba text_muted{193 / 255.f, 199 / 255.f, 206 / 255.f, 255 / 255.f};
  std::string font_title = "Inter Variable Bold 11.5";
  std::string font_chip = "Inter Variable Medium 9";
  int hud_height = 38;
  float hud_gap = 16;
};

struct Config {
  struct Layout {
    float max_card_width = 310;
    float min_card_width = 160;
    float aspect_ratio = 1.6;
    float gap = 18;
    float margin = 28;
    float max_screen_width_ratio = 0.74;
    float max_screen_height_ratio = 0.72;
    int max_visible_rows = 3;
    int max_columns = 4;
    float corner_radius = 0;
    float close_size = 22;
    float close_inset = 18;
    float close_radius = 6.5;

  } layout;
  struct Behavior {
    std::string scope = "workspace";
    bool minimized_last = true;
    bool close_button = true;
    bool hover_selects = false;
    float tilt_strength = 1;
    bool animations = true;
    float animation_speed = 1;
    bool show_hud = true;
    bool live_capture = true;
    float capture_scale_min = 0.25;
    float capture_scale_max = 0.55;
    std::string layer_namespace = "wlskim";

  } behavior;
  Theme theme;
};

struct WindowInfo {
  std::string id, app_id, title, workspace, output;
  int w = 0, h = 0;
  bool focused = false, minimized = false, xwayland = false;
};

struct Spring {
  float x = 0, v = 0;
};

struct Card {
  int item = 0;
  float cx = 0, cy = 0, z = 0, yaw = 0, pitch = 0, alpha = 0, sel = 0, hover = 0, close_vis = 0, close_hov = 0;
};
