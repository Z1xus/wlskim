#pragma once

#include "types.hpp"

#include <string>
#include <vector>

class WlrBackend;

struct HyprClient {
  std::string stable_id, app_id, title, workspace;
  bool focused = false;
};

struct HyprSnapshot {
  bool ok = false;
  std::string active_workspace;
  std::vector<HyprClient> clients;
};

HyprSnapshot query_hyprland();
void assign_hyprland_workspaces(std::vector<WindowInfo> &windows, const HyprSnapshot &snap, const WlrBackend &wlr);
