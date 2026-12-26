// New Stages startup wiring. SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "mu_content_service.h"

namespace host::new_stages {
struct Context {
  uint32_t (*flags)();
  int (*mode)();
  int direct;
  int teams;
  MuStageSelectOnline online;
};
MuMatchContentProvider provider(const MuContentServices* services, const Context& context);
}
