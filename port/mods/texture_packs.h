// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "../runtime/abi/mu_texture_source.h"

namespace host::texture_packs {
using Log = void (*)(const char*, ...);
gx::TextureSource source(Log log);
}
