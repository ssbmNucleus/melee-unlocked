// Stage appearance policy over the shared cosmetic catalog publisher.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "cosmetic_mods.h"
#include "mu_content_service.h"

namespace host::stage_skins {
using PublishArchives = bool (*)(const std::string& slot, const cosmetics::RepublishResult& result);

void configure(const MuContentServices* services, std::vector<uint8_t>& fst, PublishArchives publish);
bool prepare(const char* path);
bool cycle(const char* path, int direction);
void refresh(const char* path);
}  // namespace host::stage_skins
