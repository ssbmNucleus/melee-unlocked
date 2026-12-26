// The Mods menu's categories: what the site calls each, the catalog kind each installs as, its words.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "mods_menu_internal.h"

namespace host::mods_menu {
namespace menu_internal {
#if !MU_EXTRA_MOD_CATEGORY
const CategoryAdapter* extra_category() { return nullptr; }
#endif

#if MU_NEW_STAGES
const CategoryAdapter* optional_stage_category();
#else
const CategoryAdapter* optional_stage_category() { return nullptr; }
#endif

const CategoryAdapter* category_adapter(int id) {
  if (const auto* adapter = optional_stage_category(); adapter && adapter->id == id) return adapter;
  const auto* adapter = extra_category();
  return adapter && adapter->id == id ? adapter : nullptr;
}

const CategoryAdapter* card_adapter(const Card& card) {
  if (const auto* adapter = optional_stage_category(); adapter && card.kind == adapter->kind) return adapter;
  const auto* adapter = extra_category();
  return adapter && card.kind == adapter->kind ? adapter : nullptr;
}

bool individual_cards(int category) {
  const auto* adapter = category_adapter(category);
  return adapter && adapter->individual_cards;
}

bool individual_card(const Card& card) {
  const auto* adapter = card_adapter(card);
  return adapter && adapter->individual_cards;
}

int category_of(int c) {
#ifdef MU_STAGE_SKINS_DISABLED
  if (c == kStages) return kCharacters;
#endif
  return c == kStages || c == kEffects || c == kFighters || category_adapter(c) ? c : kCharacters;
}
const char* site_type(int c) {
  if (const auto* adapter = category_adapter(c)) return adapter->site_type;
  return c == kStages ? "stage_skin" : c == kEffects ? "effects" : "costume";
}
const char* file_type(int c) { return c == kStages ? "stage_dat" : c == kEffects ? "effects_dat" : "character_dat"; }
const char* asset_kind(int c) {
  if (const auto* adapter = category_adapter(c)) return adapter->kind;
  return c == kStages ? "stage_visual" : c == kEffects ? "effect_visual" : "character_costume";
}
const char* category_name(int c) {
  if (const auto* adapter = category_adapter(c)) return adapter->name;
  return c == kFighters ? "Fighters" : c == kStages ? "Stages" : c == kEffects ? "Effects" : "Characters";
}
// Characters and Effects are a fighter's: their lists start with the fighters.
bool by_fighter(int c) { return c != kStages && c != kFighters && !category_adapter(c); }
// The item count shown on a pack row.
std::string things(int c, int n) {
  if (const auto* adapter = category_adapter(c)) return std::to_string(n) + adapter->item_label + (n == 1 ? "" : "s");
  return std::to_string(n) + (c == kStages ? " stage skin" : c == kEffects ? " effect" : " skin") +
         (n == 1 ? "" : "s");
}

}  // namespace menu_internal
}  // namespace host::mods_menu
