// Checklist and install worker shared by Menus and Particles.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "mods_menu_internal.h"
#include "mu_menu_parts_wire.h"

namespace host::mods_menu::menu_internal {
namespace {
struct Picker {
  uint64_t visit = 0;
  std::string title, installed_message, message;
  std::function<PartOffer()> load;
  PartOffer offer;
  bool loading = false, installing = false, installed = false;
};
Picker picker;

void queue_parts(std::function<void()> work) {
  Job job;
  job.kind = Job::kMenuParts;
  job.menu_parts = std::move(work);
  queue_install_locked(std::move(job));
}

void load_parts() {
  picker.loading = true;
  picker.offer = {};
  queue_parts([load = picker.load, visit = picker.visit] {
    auto offer = load();
    std::lock_guard<std::mutex> lock(g_mutex);
    if (picker.visit != visit) return;
    picker.offer = std::move(offer);
    picker.loading = false;
    picker.message = picker.offer.error;
    if (picker.message.empty() && !picker.offer.rows.empty()) picker.message = picker.offer.rows.front().reason;
    if (picker.offer.rows.empty() && picker.message.empty()) picker.message = "No changed parts.";
  });
}
}  // namespace

void reset_parts_locked() {
  const auto next = picker.visit + 1;
  picker = {};
  picker.visit = next;
}

bool open_parts_locked(std::string title, std::string installed, std::function<PartOffer()> load) {
  if (g_offline.load() || g_blocked.load()) return false;
  reset_parts_locked();
  picker.title = std::move(title);
  picker.installed_message = std::move(installed);
  picker.load = std::move(load);
  load_parts();
  return true;
}

bool parts_list_locked(int first, int count, std::vector<uint8_t>& reply) {
  if (!picker.load) return false;
  const int parts = (int)picker.offer.rows.size();
  const bool retry = !picker.offer.error.empty() && !picker.loading;
  const int rows = retry ? 1 : parts + (picker.offer.install ? 1 : 0);
  const std::string message = picker.loading ? "Reading parts..." : picker.message.empty() ?
      "A: Check or uncheck a part" : picker.message;
  write_gallery_list_head(reply, picker.loading ? kLoading : kReady, rows, 0, MU_MENU_PARTS_LIST, 8,
                          "", drawable(message, 47), drawable(picker.title, 47));
  count = std::clamp(count, 0, 60);
  for (int row = std::max(first, 0); row < rows && row < first + count; ++row) {
    if (retry)
      write_gallery_list_row(reply, "Try again", "", 0);
    else if (row == parts)
      write_gallery_list_row(reply, "Install", picker.installing ? "Installing" : picker.installed ? "Installed" : "", 0);
    else {
      const auto& part = picker.offer.rows[(size_t)row];
      write_gallery_list_row(reply, row_name(part.label), part.status.empty() ? (part.checked ? "X" : "-") : part.status, 0);
    }
  }
  return true;
}

bool parts_change_locked(int op, int row) {
  if (!picker.load) return false;
  if (op == MU_MENU_PARTS_BACK) {
    reset_parts_locked();
    return true;
  }
  if (op != MU_MENU_PARTS_PICK || picker.loading || picker.installing || row < 0 || g_blocked.load()) return false;
  if (!picker.offer.error.empty()) {
    if (row != 0) return false;
    load_parts();
    return true;
  }
  if ((size_t)row < picker.offer.rows.size()) {
    auto& part = picker.offer.rows[(size_t)row];
    picker.message = part.reason;
    if (part.status.empty()) {
      part.checked = !part.checked;
      picker.installed = false;
    }
    return true;
  }
  if ((size_t)row != picker.offer.rows.size() || !picker.offer.install || picker.installed) return false;
  std::vector<size_t> chosen;
  for (size_t i = 0; i < picker.offer.rows.size(); ++i)
    if (picker.offer.rows[i].checked) chosen.push_back(i);
  if (chosen.empty()) {
    picker.message = "Check a part before installing.";
    return false;
  }
  picker.installing = true;
  picker.message = "Installing checked parts...";
  queue_parts([install = picker.offer.install, visit = picker.visit, chosen = std::move(chosen)] {
    std::string error;
    const bool ok = !g_blocked.load() && install(chosen, &error);
    std::lock_guard<std::mutex> lock(g_mutex);
    if (ok) forget_pages_locked();
    if (picker.visit != visit) return;
    picker.installing = false;
    picker.installed = ok;
    picker.message = ok ? picker.installed_message : error.empty() ? "Try again later." : error;
  });
  return true;
}
}  // namespace host::mods_menu::menu_internal
