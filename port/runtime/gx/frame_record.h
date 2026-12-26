// One frame's draw input, saved at the submit_frame seam and loaded without the game.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "gx_core.h"
#include <string>

namespace gx::frame_record {

// spec is "<presented-frame>:<file>" (1-based, the same count as --capture-frame) or
// "scene:<major>:<minor>[:<file>]" for the first presented frame of that scene. minor may be
// "<minor>@<skip>" to wait that many presented frames after the scene appears (a shield, after the
// fighters' entry). major and minor are decimal, or hex with a 0x prefix. The file is everything
// after the separating colon, so a Windows drive letter stays part of the path
// ("4:D:\\frames\\menu.mfr1", "scene:2:2@140:D:\\frames\\shield.mfr1").
bool parse_spec(const char* spec, std::string* path, std::string* error);
bool add_spec(const char* spec, std::string* error);

// Called once per presented frame, before the backend takes it. No requests: it returns immediately.
void observe(const Frame& frame);

bool save(const Frame& frame, const std::string& path, std::string* error);
bool load(const std::string& path, Frame& frame, std::string* error);
// The fields a backend reads to draw. Pointer identity is not part of the comparison.
bool same_draw_input(const Frame& a, const Frame& b, std::string* why);

// A single textured quad, the smallest frame both Direct3D backends already know how to draw.
void fill_synthetic(Frame& frame);

}  // namespace gx::frame_record
