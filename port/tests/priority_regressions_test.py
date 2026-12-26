"""Replay production functions against local fixtures for the priority history cases."""
import argparse
from pathlib import Path
import re

from online_menu_test import OnlineMenuTest, ROOT, fixture
from source_test_helpers import body


class Regressions:
    def __init__(self, override):
        self.override = override

    def read(self, name):
        previous = self.override / name if self.override else None
        return (previous if previous and previous.is_file() else ROOT / name).read_text(encoding="utf-8")

    def run(self, name, program, *flags):
        OnlineMenuTest().compile_fixture(name, '#include <cassert>\n' + program,
                                         '-I', str(ROOT / 'port/runtime/host'),
                                         '-I', str(ROOT / 'port/runtime/gx'), '-I', str(ROOT / 'port/runtime/abi'),
                                         *flags)

    def sysgen_cross_volume(self):
        source = self.read('port/runtime/host/sysgen_paths.h')
        self.run('sysgen-cross-volume', r'''
#include <filesystem>
namespace fs = std::filesystem;
namespace path_detail {
bool same_component(const fs::path& a, const fs::path& b) { return a == b; }
bool missing(const std::error_code& ec) { return ec == std::errc::no_such_file_or_directory; }
}
const auto build = fs::current_path();
const auto other_volume = build.parent_path() / "fixture-other-volume";
fs::path resolve_ancestors(const fs::path& path, std::error_code& ec, bool volume_lookup = false) {
  ec.clear();
  if (path == build) return path;
  if (!volume_lookup) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return {};
  }
  if (path == "build-junction") return build;
  if (path == "outside-junction/new/file") return other_volume / "new/file";
  assert(path == "inside-junction/new/file");
  return build / "new/file";
}
''' + fixture.extract(source, 'outside_build') + r'''
int main() {
  std::error_code ec;
  // Opposite crossings, including the unfinished suffix, must be decided against the physical path.
  assert(outside_build(build, "outside-junction/new/file", ec) && !ec);
  assert(!outside_build(build, "inside-junction/new/file", ec) && !ec);
  assert(outside_build("build-junction", "outside-junction/new/file", ec) && !ec);
  assert(!outside_build("build-junction", "inside-junction/new/file", ec) && !ec);
}
''')

    def adapter_preview_is_optional(self):
        source = self.read('port/runtime/host/gc_adapter.cpp')
        pad = re.search(r'enum\s*:\s*uint16_t\s*\{[^{}]*\bPAD_A\s*=[^{}]+\};', source).group()
        self.run('adapter-optional-preview', r'''
#include "host.h"
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
namespace host {
''' + pad + r'''
Options options;
std::atomic<bool> g_resetting{false}, g_running{true};
bool g_have_report = true;
uint8_t g_report[37]{};
std::mutex g_mutex;
std::chrono::steady_clock::time_point g_report_time = std::chrono::steady_clock::now();
TickTiming timing;
TickTiming& tick_timing() { return timing; }
void ensure_scanner_started() {}
struct Origin { bool set; uint8_t sx, sy, cx, cy, tl, tr; } g_origin[4]{};
void take_origin(int port, const uint8_t* c) { g_origin[port] = {true, c[3], c[4], c[5], c[6], c[7], c[8]}; }
int lag_reports;
void lag_test_trace(int port, const uint8_t* c, uint16_t buttons) {
  assert(port == 0 && (buttons & PAD_A) && c[0] == 0x10);
  ++lag_reports;
}
bool g_phob_live[4]{};
phob::StickCal::StickCal() = default;
phob::Prepared g_phob[4];
phob::Output g_phob_out[4];
''' + fixture.extract(source, 'gcadapter_poll') + r'''
}
int main() {
  using namespace host;
  g_report[1] = 0x10;
  g_report[2] = 1;
  g_report[4] = 120;
  assert(gcadapter_poll(nullptr) == 1 && g_origin[0].set && g_origin[0].sx == 120 && lag_reports == 1);
  ++g_report[4];
  PadState preview[4]{};
  assert(gcadapter_poll(preview) == 1 && lag_reports == 2);
  assert(preview[0].button == PAD_A && preview[0].stick_x == 1);
}
''', '-I', str(ROOT / 'port/runtime/ppc'))

    def settings_rejects_recycled_pid(self):
        source = self.read('port/runtime/host/settings_window_instance.cpp')
        alive = body(source, 'settings_game_alive')
        windows = alive.split('#ifdef _WIN32', 1)[1].split('#else', 1)[0]
        current = (ROOT / 'port/runtime/host/settings_window_instance.cpp').read_text(encoding='utf-8')
        pump = body(current, 'SettingsWindowInstance::pump').split('#ifndef _WIN32', 1)[1].split('#else', 1)[0]
        self.run('settings-pid-start', r'''
#include <atomic>
#include <cstdint>
using HANDLE = void*;
struct FILETIME { uint32_t dwLowDateTime, dwHighDateTime; };
enum { FALSE = 0, SYNCHRONIZE = 1, PROCESS_QUERY_LIMITED_INFORMATION = 2, WAIT_TIMEOUT = 3, ERROR_ACCESS_DENIED = 4 };
int GetLastError() { return 0; }
HANDLE OpenProcess(int, bool, unsigned long pid) { return pid == 72 ? reinterpret_cast<void*>(1) : nullptr; }
int WaitForSingleObject(HANDLE, int) { return WAIT_TIMEOUT; }
void CloseHandle(HANDLE) {}
bool GetProcessTimes(HANDLE, FILETIME* creation, FILETIME*, FILETIME*, FILETIME*) {
  const uint64_t ticks = (11644473600000ull + 1000) * 10000;
  *creation = {uint32_t(ticks), uint32_t(ticks >> 32)};
  return true;
}
bool settings_game_alive(unsigned long pid, uint64_t started_ms) {''' + windows + r'''}
namespace linux_fixture {
struct siginfo_t { int si_code; struct { int sival_int; } si_value; };
constexpr int SI_QUEUE = 1;
std::atomic<int> raise_pending{0}, requested_game{0};
struct SDL_Window {};
SDL_Window window;
void* window_ = &window;
int raised;
bool window_keep_hidden() { return false; }
void SDL_RestoreWindow(SDL_Window* value) { assert(value == &window); }
void SDL_RaiseWindow(SDL_Window* value) { assert(value == &window); ++raised; }
''' + fixture.extract(current, 'request_raise') + 'unsigned long pump() {' + pump + r'''}
}
int main() {
  assert(!settings_game_alive(72, 999));
  assert(settings_game_alive(72, 1000) && settings_game_alive(72, 1001));
  assert(!settings_game_alive(73, 1000));
  using namespace linux_fixture;
  siginfo_t queued{SI_QUEUE, {72}};
  request_raise(0, &queued, nullptr);
  assert(pump() == 72 && raised == 1 && pump() == 0);
  request_raise(0, nullptr, nullptr);
  assert(pump() == 0 && raised == 2);
}
''')

    def d3d11_present_requests_restart(self):
        source = self.read('port/runtime/gx/gx_d3d11.cpp')
        start = source.index('    // Tests only (hidden runs): MELEE_TEST_DEVICE_LOST=')
        end = source.index('    if ((present_result == DXGI_STATUS_OCCLUDED)', start)
        self.run('d3d11-present-loss', r'''
#include "device_loss_settings.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
using HRESULT = int32_t;
constexpr HRESULT S_OK = 0;
bool FAILED(HRESULT status) { return status < 0; }
struct Device { HRESULT GetDeviceRemovedReason() { return (HRESULT)0x887a0006u; } } device;
Device* g_check_device = &device;
HRESULT g_test_removed_reason = S_OK;
std::atomic<int> g_texture_out_of_memory{0};
int lower_settings_after_loss() { std::abort(); }
namespace gx::cache_store { void freeze() {} }
namespace host {
int restarts = 0;
std::string why;
struct { bool no_gc_adapter = true; } options;
namespace test_env { const char* getenv(const char*) { return "2"; } }
void restart_after_device_loss(const char* reason, bool (*)()) { ++restarts; why = reason; }
struct Fatal {};
[[noreturn]] void die(const char*, ...) { throw Fatal{}; }
}
''' + '\n'.join(fixture.extract(source, name) for name in ('device_lost_reason', 'is_device_lost', 'check')) + r'''
void present(int frames_presented_, HRESULT present_result = S_OK) {
''' + source[start:end] + r'''}
int main() {
  present(1);
  assert(host::restarts == 0);
  for (int i = 0; i != 2; ++i) {
    bool fatal = false;
    try { present(2); } catch (const host::Fatal&) { fatal = true; }
    assert(fatal && host::restarts == 1);
    assert(host::why.find("present") != std::string::npos && host::why.find("stopped answering") != std::string::npos);
  }
}
''')

    def knockback_keeps_positive_zero(self):
        source = self.read('sourceport/game/shim/mu_math.c')
        online = self.read('sourceport/game/shim/mu_online.c')
        self.run('knockback-signed-zero', r'''
#include <cstdint>
#include <cstring>
struct Fighter { bool is_sleeping; int matrix; };
struct HSD_GObj { HSD_GObj* next; void* hsd_obj; Fighter* user_data; };
constexpr int HSD_GOBJ_PLINK_FIGHTER = 0;
HSD_GObj* HSD_GObjPLinkHead[1];
int frame = 7, camera_stamp;
bool online_active = true;
bool hooks_on() { return online_active; }
HSD_GObj camera{};
HSD_GObj* Camera_80030A50() { return &camera; }
void Camera_8002A4AC(HSD_GObj* object) { assert(object == &camera); camera_stamp = frame; }
void HSD_CObjSetCurrent(void* object) { assert(object == camera.hsd_obj); }
bool ftLib_80086A8C(HSD_GObj*) { return true; }
void mu_refresh_part_matrices(Fighter* fighter) { fighter->matrix = frame; }
''' + fixture.extract(source, 'mu_fnmsubs') + fixture.extract(online, 'mu_online_camera_tasks') + r'''
int main() {
  const float result = mu_fnmsubs(3.0f, 4.0f, 12.0f);
  uint32_t bits;
  std::memcpy(&bits, &result, sizeof bits);
  assert(bits == 0);
  assert(mu_fnmsubs(3.0f, 4.0f, 11.0f) == -1.0f);
  Fighter sleeper{true, -1}, awake{false, -1};
  HSD_GObj second{nullptr, nullptr, &sleeper}, first{&second, nullptr, &awake};
  HSD_GObjPLinkHead[0] = &first;
  Camera_8002A4AC(&camera);
  mu_refresh_part_matrices(&awake);
  const int drawn_camera = camera_stamp, drawn_matrix = awake.matrix;
  camera_stamp = 0;
  awake.matrix = -1;
  mu_online_camera_tasks();
  assert(camera_stamp == drawn_camera && awake.matrix == drawn_matrix && sleeper.matrix == -1);
  online_active = false;
  ++frame;
  mu_online_camera_tasks();
  assert(camera_stamp == drawn_camera && awake.matrix == drawn_matrix);
}
''')

    def stage_points_stay_in_table(self):
        base = 'sourceport/extern/melee/src/melee/gr/'
        source = self.read(base + 'ground.c')
        limit = int(re.search(r'x280\[(\d+)\]', self.read(base + 'types.h')).group(1))
        self.run('stage-point-bound', r'''
#include <cstddef>
#include <cstdint>
#define MU_NATIVE 1
#define DP(x) (x)
#define DISC_PTR(x) x*
#define DISC_STRUCT
#define BEV(x) (x)
// The last physical entry is a sentinel, outside the logical table. A parent build
// can overwrite it without invoking undefined behavior in the fixture.
#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]) - 1)
using s32 = int32_t;
using be_s16 = int16_t;
struct HSD_Joint {};
struct HSD_JObj { unsigned flags; };
HSD_JObj* HSD_JObjGetChild(HSD_JObj*) { return nullptr; }
HSD_JObj* HSD_JObjGetNext(HSD_JObj*) { return nullptr; }
HSD_JObj* HSD_JObjGetParent(HSD_JObj*) { return nullptr; }
enum { JOBJ_INSTANCE = 1 };
struct EntryPointer {
  void* value;
  template<class T> operator T*() const { return static_cast<T*>(value); }
};
struct UnkStageDat { EntryPointer unk0; int unk4; };
struct UnkArchiveStruct { UnkStageDat* unk4; };
UnkArchiveStruct archive;
UnkArchiveStruct* grDatFiles_801C6330(int) { return &archive; }
void OSReport(const char*, ...) {}
''' + f'constexpr int limit = {limit};\n' + r'''
struct { HSD_JObj* x280[limit + 1]; } stage_info;
''' + fixture.extract(source, 'Ground_801C34AC') + r'''
int main() {
  HSD_Joint joint;
  HSD_JObj root{}, sentinel{};
  be_s16 pairs[] = {0, limit - 1, 0, limit};
  struct { void* joint; be_s16* pairs; s32 pair_count; } entry{&joint, pairs, 2};
  UnkStageDat stage{{&entry}, 1};
  archive.unk4 = &stage;
  stage_info.x280[limit] = &sentinel;
  Ground_801C34AC(0, &root, &joint);
  assert(stage_info.x280[limit - 1] == &root && stage_info.x280[limit] == &sentinel);
}
''')

    def kirby_copies_clone_donor(self):
        source = self.read('sourceport/extern/melee/src/melee/ft/kinds/ftCommon/ftCo_ThrownKirby.c')
        hat_source = self.read('sourceport/extern/melee/src/melee/ft/kinds/ftKirby/ftkirby.c')
        self.run('kirby-clone-donor', r'''
#include <string>
#define MU_NATIVE 1
#define MU_FIGHTER_PLUGINS 1
using FighterKind = int;
enum { Ft_Kind_Fox, Ft_Kind_Kirby, Ft_Kind_Boy, Ft_Kind_Girl, Ft_Kind_Sandbag,
       Ft_Kind_Nana, Ft_Kind_Popo, DataClone, NativeFighter };
struct Fighter { FighterKind kind; struct { struct { struct { FighterKind kind; } hat; } kb; } u; };
using ftKb_Fighter = Fighter;
struct Fighter_GObj { Fighter* fighter; };
#define GET_FIGHTER(gobj) ((gobj)->fighter)
#define FT_DONOR_KIND(kind) ((kind) == DataClone ? Ft_Kind_Fox : (kind))
bool MU_AK_KIND(FighterKind kind) { return kind == DataClone || kind == NativeFighter; }
bool mu_ak_kirby_has_copy(FighterKind kind) { return kind == NativeFighter; }
void ftCo_800BDA50(Fighter_GObj*) {}
void OSReport(const char*, ...) {}
std::string loaded_hat;
struct { const char* filename; } ftKb_Init_803CA9D0[] = {{"FoxHat"}};
struct Hat { const char* dat_filename; };
Hat* ftKb_Init_803CB3E8[NativeFighter + 1]{};
char ftKb_Init_803CB46C[NativeFighter + 1] = {-1};
void efAsync_LoadAsync(char) {}
int mu_mex_parts_costume(int, int costume) { return costume; }
void lbDvd_800178E8(int, const char* name, ...) { loaded_hat = name; }
void mu_ak_kirby_preload(int kind) { loaded_hat = kind == NativeFighter ? "NativeHat" : "UnknownHat"; }
''' + fixture.extract(source, 'ftCo_800BD9E0') + fixture.extract(hat_source, 'ftKb_SpecialN_800EEC34') + r'''
int main() {
  Fighter kirby{Ft_Kind_Kirby, {{{Ft_Kind_Kirby}}}}, fox{Ft_Kind_Fox, {}}, clone{DataClone, {}}, native{NativeFighter, {}};
  Fighter_GObj copier{&kirby}, donor{&fox}, installed{&clone}, custom{&native};
  assert(ftCo_800BD9E0(&copier, &donor) == Ft_Kind_Fox);
  assert(ftCo_800BD9E0(&copier, &installed) == Ft_Kind_Fox);
  assert(ftCo_800BD9E0(&copier, &custom) == NativeFighter);
  ftKb_SpecialN_800EEC34(Ft_Kind_Fox, 0, 0);
  assert(loaded_hat == "FoxHat");
  loaded_hat.clear();
  ftKb_SpecialN_800EEC34(DataClone, 0, 0);
  assert(loaded_hat == "FoxHat");
  ftKb_SpecialN_800EEC34(NativeFighter, 0, 0);
  assert(loaded_hat == "NativeHat");
}
''')

    def public_match_logs_hide_connect_codes(self):
        direct = self.read('port/runtime/hle/slippi_net.cpp')
        join = self.read('port/runtime/hle/slippi_online.cpp')
        overlay = self.read('port/runtime/gx/pc_settings_game_overlays.cpp')
        calls = []
        for source, text in ((direct, 'slippi: matchmaking started'), (join, 'slippi: Discord invite from'),
                             (overlay, 'discord: invite from')):
            start = source.index('host::log("' + text)
            calls.append(source[start:source.index(';', source.index('.c_str()', start)) + 1])
        self.run('public-invite-logs', r'''
#include "public_build.h"
#include <cstdarg>
#include <cstdio>
std::string logged;
namespace host {
void log(const char* format, ...) {
  char buffer[256];
  va_list args;
  va_start(args, format);
  std::vsnprintf(buffer, sizeof buffer, format, args);
  va_end(args);
  logged += buffer;
}
}
int main() {
  const std::string code = "FIXTURE#817";
  const struct { int mode; std::string connect_code; } settings{2, code};
  const auto id = host::public_build::log_id(code);
''' + '\n'.join(call + '\n  assert(logged.find(id) != std::string::npos && logged.find(code) == std::string::npos);\n'
                '  logged.clear();' for call in calls) + '\n}\n', '-DNUCLEUS_PUBLIC_BUILD')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('case')
    parser.add_argument('--source-root', type=Path, help='optional scratch checkout of the historical source file')
    args = parser.parse_args()
    getattr(Regressions(args.source_root), args.case)()
