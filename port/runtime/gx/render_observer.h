// Native render metadata used by optional display effects and pose capture.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

namespace gx {
void set_authored_capture(bool enabled);
bool authored_capture_enabled();
void set_owner_tracking(bool enabled);
bool owner_tracking_enabled();
}  // namespace gx
