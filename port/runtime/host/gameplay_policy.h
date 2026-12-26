// Session restrictions for launchers that expose vanilla and mods as separate listings.
// These affect execution only: saved mod choices and the native implementations stay intact.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
namespace host::gameplay {
// Set during the first argument pass, before settings or worker threads start. Never saved.
inline bool vanilla_only_session = false;
inline bool vanilla_only() { return vanilla_only_session; }

}  // namespace host::gameplay
