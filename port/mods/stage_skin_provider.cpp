// Installed stage appearances at match preload, stage select and catalog changes.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "stage_skin_provider.h"

namespace host::stage_skins {
namespace {
const MuContentServices* services;
std::vector<uint8_t>* fst;
PublishArchives publish;
uint64_t match_token = 0;

bool republish(const char* path) {
  return publish(path, cosmetics::republish_stage(fst->data(), static_cast<uint32_t>(fst->size()), path));
}

void log(const std::string& message) {
  services->log_line(services->ctx, message.c_str());
}
}  // namespace

void configure(const MuContentServices* content, std::vector<uint8_t>& archives, PublishArchives publisher) {
  services = content;
  fst = &archives;
  publish = publisher;
}

bool prepare(const char* path) {
  if (fst->empty()) return false;
  const auto plan = cosmetics::plan_stage_skin(fst->data(), static_cast<uint32_t>(fst->size()), path, ++match_token);
  return plan.ok && publish(path, plan);
}

bool cycle(const char* path, int direction) {
  if (fst->empty()) return false;
  const auto pick = cosmetics::cycle_stage_live(path, direction);
  if (!pick.ok || !pick.changed) {
    if (!pick.message.empty()) log(std::string("cosmetics: ") + path + " skin not changed (" + pick.message + ")");
    return false;
  }
  if (!republish(path)) {
    cosmetics::cycle_stage_live(path, -direction);
    republish(path);
    return false;
  }
  log("cosmetics: stage select picked " + pick.name + " for " + path);
  return true;
}

void refresh(const char* path) {
  if (!fst->empty()) republish(path);
}
}  // namespace host::stage_skins
