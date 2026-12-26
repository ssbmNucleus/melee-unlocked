// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>

namespace host {

struct PadState { uint16_t button; int8_t stick_x, stick_y, sub_x, sub_y; uint8_t trig_l, trig_r, analog_a, analog_b; int8_t err; };

}  // namespace host
