#include "backend.hpp"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"
#include <algorithm>
#include <unordered_set>

using Manager = zwlr_foreign_toplevel_manager_v1;
using Handle = zwlr_foreign_toplevel_handle_v1;

void WlrBackend::bind(Manager *manager) {
  static const zwlr_foreign_toplevel_manager_v1_listener listener{
      .toplevel = [](void *data, Manager *, Handle *handle) { static_cast<WlrBackend *>(data)->add(handle); },
      .finished =
          [](void *data, Manager *m) {
            zwlr_foreign_toplevel_manager_v1_destroy(m);
            static_cast<WlrBackend *>(data)->manager_ = nullptr;
          }};
  manager_ = manager;
  zwlr_foreign_toplevel_manager_v1_add_listener(manager_, &listener, this);
}

void WlrBackend::add(Handle *handle) {
  static const zwlr_foreign_toplevel_handle_v1_listener listener{
      .title = [](void *d, Handle *, const char *v) { static_cast<Entry *>(d)->pending.title = v ? v : ""; },
      .app_id = [](void *d, Handle *, const char *v) { static_cast<Entry *>(d)->pending.app_id = v ? v : ""; },
      .output_enter =
          [](void *d, Handle *, wl_output *output) {
            if (output)
              static_cast<Entry *>(d)->outputs.push_back(output);
          },
      .output_leave = [](void *d, Handle *,
                         wl_output *output) { std::erase(static_cast<Entry *>(d)->outputs, output); },
      .state =
          [](void *d, Handle *, wl_array *states) {
            auto &next = static_cast<Entry *>(d)->pending;
            next.focused = next.minimized = false;
            auto *values = static_cast<const uint32_t *>(states->data);
            for (size_t i = 0; i < states->size / sizeof(uint32_t); ++i) {
              if (values[i] == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED)
                next.focused = true;
              if (values[i] == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED)
                next.minimized = true;
            }
          },
      .done =
          [](void *d, Handle *) {
            static uint64_t activation = 0;
            auto &e = *static_cast<Entry *>(d);
            if (e.pending.focused && !e.info.focused)
              e.rank = ++activation;
            e.info = e.pending;
            e.output = e.outputs.empty() ? nullptr : e.outputs.back();
            e.changed = true;
          },
      .closed =
          [](void *d, Handle *h) {
            zwlr_foreign_toplevel_handle_v1_destroy(h);
            static_cast<Entry *>(d)->handle = nullptr;
          },
      .parent = [](void *, Handle *, Handle *) {}};
  auto &entry = entries_.emplace_back(std::make_unique<Entry>());
  entry->pending.id = "wlr-" + std::to_string(++serial_);
  entry->handle = handle;
  zwlr_foreign_toplevel_handle_v1_add_listener(handle, &listener, entry.get());
}

bool WlrBackend::sync(const std::unordered_map<wl_output *, std::string> &outputs) {
  bool changed = std::erase_if(entries_, [](const auto &e) { return !e->handle; }) != 0;
  for (auto &e : entries_) {
    if (e->info.id.empty())
      continue;
    auto it = outputs.find(e->output);
    if (e->changed || (it == outputs.end() ? !e->info.output.empty() : it->second != e->info.output)) {
      e->info.output = it == outputs.end() ? std::string{} : it->second;
      changed = true;
      e->changed = false;
    }
  }
  if (!changed)
    return false;
  std::vector<const Entry *> order;
  for (auto &e : entries_)
    if (!e->info.id.empty())
      order.push_back(e.get());
  std::stable_sort(order.begin(), order.end(), [](auto *a, auto *b) { return a->rank > b->rank; });
  windows_.clear();
  focused_output_.clear();
  for (auto *e : order) {
    if (e->info.focused)
      focused_output_ = e->info.output;
    windows_.push_back(e->info);
  }
  if (focused_output_.empty() && !windows_.empty())
    focused_output_ = windows_.front().output;
  return true;
}

void WlrBackend::correlate(const std::vector<const ForeignInfo *> &handles) {
  std::unordered_set<std::string> used;
  auto matches = [](const Entry &e, const ForeignInfo &h) {
    return !h.identifier.empty() && h.app_id == e.info.app_id && h.title == e.info.title;
  };
  for (auto &entry : entries_) {
    auto &e = *entry;
    if (e.match.empty())
      continue;
    auto it = std::find_if(handles.begin(), handles.end(),
                           [&](auto *h) { return h->identifier == e.match && matches(e, *h); });
    if (it == handles.end())
      e.match.clear();
    else
      used.insert(e.match);
  }
  for (auto &entry : entries_) {
    auto &e = *entry;
    if (!e.match.empty() || e.info.id.empty())
      continue;
    for (auto *h : handles) {
      if (matches(e, *h) && used.insert(h->identifier).second) {
        e.match = h->identifier;
        break;
      }
    }
  }
}

const WlrBackend::Entry *WlrBackend::lookup(const std::string &id) const {
  for (const auto &e : entries_)
    if (e->handle && e->info.id == id)
      return e.get();
  return nullptr;
}

std::string WlrBackend::identifier(const std::string &id) const {
  auto *e = lookup(id);
  return e ? e->match : std::string{};
}

bool WlrBackend::focus_window(const std::string &id, wl_seat *seat) const {
  auto *e = lookup(id);
  if (!e || !seat)
    return false;
  zwlr_foreign_toplevel_handle_v1_activate(e->handle, seat);
  return true;
}

bool WlrBackend::close_window(const std::string &id) const {
  auto *e = lookup(id);
  if (!e)
    return false;
  zwlr_foreign_toplevel_handle_v1_close(e->handle);
  return true;
}

void WlrBackend::destroy() {
  for (auto &e : entries_)
    if (e->handle)
      zwlr_foreign_toplevel_handle_v1_destroy(e->handle);
  entries_.clear();
  if (manager_)
    zwlr_foreign_toplevel_manager_v1_destroy(manager_);
  manager_ = nullptr;
}
