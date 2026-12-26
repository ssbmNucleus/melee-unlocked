// The Linux Settings window's file chooser (runtime/host/desktop_picker.h), on stand-in programs: a Dolphin
// INI and a folder picked through the Zenity and KDialog fallbacks, the player canceling, no picker at all;
// a Zenity that never answers, ended by Cancel and by the picker going away (the window closing), its
// process killed each time; and, on a private D-Bus with a stand-in portal that accepts OpenFile and never
// answers, the wait outlasting the old five seconds, then ended by Cancel and by the window closing, each
// closing the portal's request without falling back to Zenity. The portal part needs dbus-daemon (else it
// says it skipped).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "desktop_picker.h"
#include "dolphin_profile.h"
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <gio/gio.h>
#include <optional>
#include <poll.h>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

static int g_failures = 0;
static void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
  std::fflush(stdout);
  if (!ok) ++g_failures;
}

static double since(Clock::time_point start) { return std::chrono::duration<double>(Clock::now() - start).count(); }

// The answer within `seconds`, polled the way a window does each frame.
static std::optional<host::DesktopPickResult> answer(host::DesktopPathPicker& picker, double seconds) {
  const auto start = Clock::now();
  while (since(start) < seconds) {
    if (auto result = picker.poll()) return result;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return std::nullopt;
}

static bool wait_for(const std::function<bool()>& done, double seconds) {
  const auto start = Clock::now();
  while (since(start) < seconds) {
    if (done()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return done();
}

static pid_t read_pid(const fs::path& file) {
  std::ifstream in(file);
  long pid = 0;
  in >> pid;
  return (pid_t)pid;
}

static bool gone(pid_t pid) { return pid > 0 && kill(pid, 0) != 0 && errno == ESRCH; }

// ---- a stand-in portal on a private bus: OpenFile accepted, then never a Response ----
static const char* kPortalXml =
    "<node>"
    "<interface name='org.freedesktop.portal.FileChooser'>"
    "<method name='OpenFile'><arg type='s' direction='in'/><arg type='s' direction='in'/>"
    "<arg type='a{sv}' direction='in'/><arg type='o' direction='out'/></method></interface>"
    "<interface name='org.freedesktop.portal.Request'><method name='Close'/></interface>"
    "</node>";

struct SilentPortal {
  std::string address;
  GDBusNodeInfo* info = nullptr;
  GDBusConnection* bus = nullptr;
  GMainContext* context = nullptr;
  GMainLoop* loop = nullptr;
  std::thread thread;
  std::atomic<bool> ready{false};
  std::atomic<int> opened{0}, closed{0};

  static void request_call(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* method,
                           GVariant*, GDBusMethodInvocation* invocation, gpointer data) {
    if (g_strcmp0(method, "Close") == 0) ++static_cast<SilentPortal*>(data)->closed;
    g_dbus_method_invocation_return_value(invocation, nullptr);
  }
  static void chooser_call(GDBusConnection* bus, const gchar* sender, const gchar*, const gchar*, const gchar*,
                           GVariant* parameters, GDBusMethodInvocation* invocation, gpointer data) {
    auto* portal = static_cast<SilentPortal*>(data);
    g_autoptr(GVariant) options = g_variant_get_child_value(parameters, 2);
    const char* token = "t";
    g_variant_lookup(options, "handle_token", "&s", &token);
    std::string path = "/org/freedesktop/portal/desktop/request/";
    for (const char* at = sender; *at; ++at) if (*at != ':') path += *at == '.' ? '_' : *at;
    path += std::string("/") + token;
    static const GDBusInterfaceVTable request{request_call, nullptr, nullptr, {}};
    g_dbus_connection_register_object(bus, path.c_str(), portal->info->interfaces[1], &request, portal, nullptr, nullptr);
    ++portal->opened;
    g_dbus_method_invocation_return_value(invocation, g_variant_new("(o)", path.c_str()));
  }

  void start() {
    info = g_dbus_node_info_new_for_xml(kPortalXml, nullptr);
    context = g_main_context_new();
    loop = g_main_loop_new(context, FALSE);
    thread = std::thread([this] {
      g_main_context_push_thread_default(context);
      bus = g_dbus_connection_new_for_address_sync(address.c_str(),
          static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                            G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION), nullptr, nullptr, nullptr);
      if (bus) {
        g_dbus_connection_set_exit_on_close(bus, FALSE);
        static const GDBusInterfaceVTable chooser{chooser_call, nullptr, nullptr, {}};
        g_dbus_connection_register_object(bus, "/org/freedesktop/portal/desktop", info->interfaces[0], &chooser, this,
                                          nullptr, nullptr);
        g_autoptr(GVariant) owned = g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
            "org.freedesktop.DBus", "RequestName", g_variant_new("(su)", "org.freedesktop.portal.Desktop", 4u),
            G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, nullptr);
        guint32 reply = 0;
        if (owned) g_variant_get(owned, "(u)", &reply);
        ready = reply == 1;
      }
      g_main_loop_run(loop);
      if (bus) g_dbus_connection_close_sync(bus, nullptr, nullptr);
      g_main_context_pop_thread_default(context);
    });
  }
  void stop() {
    if (!thread.joinable()) return;
    g_main_context_invoke(context, [](gpointer loop) -> gboolean { g_main_loop_quit(static_cast<GMainLoop*>(loop)); return G_SOURCE_REMOVE; }, loop);
    thread.join();
    if (bus) g_object_unref(bus);
    g_main_loop_unref(loop);
    g_main_context_unref(context);
    g_dbus_node_info_unref(info);
  }
};

// A private bus (dbus-daemon with a configuration of its own: no service is ever started on it).
// AppArmor mediation is off on it: with the system read-only (a bwrap --ro-bind / / sandbox) the
// daemon cannot query its AppArmor policy ("Read-only file system") and no client gets through.
static pid_t start_bus(const std::string& daemon, const fs::path& scratch, std::string& address) {
  if (daemon.empty()) return -1;
  const fs::path config = scratch / "bus.conf";
  std::ofstream(config) << "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\" "
                           "\"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n<busconfig><type>session</type>"
                           "<listen>unix:tmpdir=" << g_get_tmp_dir() << "</listen><auth>EXTERNAL</auth>"
                           "<apparmor mode=\"disabled\"/>"
                           "<policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/>"
                           "<allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>\n";
  const std::string config_arg = "--config-file=" + config.string();
  const char* argv[] = {daemon.c_str(), config_arg.c_str(), "--nofork", "--print-address=1", nullptr};
  GPid pid = 0;
  int out = -1;
  if (!g_spawn_async_with_pipes(nullptr, const_cast<char**>(argv), nullptr, G_SPAWN_DO_NOT_REAP_CHILD, nullptr,
                                nullptr, &pid, nullptr, &out, nullptr, nullptr))
    return -1;
  std::string line;
  const auto start = Clock::now();
  while (line.find('\n') == std::string::npos && since(start) < 5.0) {
    pollfd ready{out, POLLIN, 0};
    if (poll(&ready, 1, 100) <= 0) continue;
    char buffer[256];
    const ssize_t n = read(out, buffer, sizeof buffer);
    if (n <= 0) break;
    line.append(buffer, (size_t)n);
  }
  close(out);
  if (line.find('\n') == std::string::npos) { kill(pid, SIGTERM); waitpid(pid, nullptr, 0); return -1; }
  address = line.substr(0, line.find('\n'));
  return pid;
}

int main() {
  char folder[] = "desktop-picker-test-XXXXXX";
  if (!mkdtemp(folder)) return 1;
  const auto scratch = fs::absolute(folder);
  const auto ini = scratch / "My Dolphin Pad.ini";
  std::ofstream(ini) << "[Profile]\nDevice = DInput/0/Keyboard Mouse\nButtons/A = X\n";
  g_autofree char* sleep_program = g_find_program_in_path("sleep");
  const std::string sleeper = sleep_program ? sleep_program : "/bin/sleep";
  g_autofree char* daemon_program = g_find_program_in_path("dbus-daemon");
  const std::string daemon = daemon_program ? daemon_program : "";

  // A session with no portal, and deterministic selections from the two fallbacks.
  setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/dev/null", 1);
  setenv("DISPLAY", ":0", 1);
  setenv("PATH", scratch.c_str(), 1);
  setenv("PICKER_TEST_INI", ini.c_str(), 1);
  setenv("PICKER_TEST_DIR", scratch.c_str(), 1);
  const auto helper = [&](const char* name, const std::string& script) {
    const auto file = scratch / name;
    std::ofstream(file) << "#!/bin/sh\n" << script;
    fs::permissions(file, fs::perms::owner_all);
  };
  const auto pick = [](host::DesktopPick kind, const char* title) {
    host::DesktopPathPicker picker(kind, title);
    return answer(picker, 10.0).value_or(host::DesktopPickResult{{}, "no answer in 10 s"});
  };
  helper("zenity", "case \"$3\" in --file-filter=*) printf '%s\\n' \"$PICKER_TEST_INI\";; *) exit 2;; esac\n");
  helper("kdialog", "[ \"$3\" = --getexistingdirectory ] || exit 2\nprintf '%s\\n' \"$PICKER_TEST_DIR\"\n");
  std::string name;
  const auto picked = pick(host::DesktopPick::DolphinIni, "Import from Dolphin");
  const auto profile = host::dolphin_profile_read_file(picked.path.u8string(), &name);
  check(picked.path == ini && picked.error.empty() && profile.ok && name == "My Dolphin Pad" &&
            profile.device == host::ProfileDevice::Keyboard &&
            profile.bindings[static_cast<int>(host::BindAction::A)] == 'X',
        "a Dolphin INI picked through Zenity is imported");
  const auto directory = pick(host::DesktopPick::Folder, "Choose patch folder");
  check(directory.path == scratch && directory.error.empty(), "a folder picked through KDialog");
  helper("zenity", "exit 1\n");
  const auto canceled = pick(host::DesktopPick::Folder, "Choose patch folder");
  check(canceled.path.empty() && canceled.error.empty(), "the player canceling in Zenity");

  // A Zenity that never answers: the window's Cancel, then the window closing, each end it at once.
  const auto pid_file = scratch / "zenity.pid";
  helper("zenity", "echo $$ > \"" + pid_file.string() + "\"\nexec \"" + sleeper + "\" 600\n");
  {
    fs::remove(pid_file);
    host::DesktopPathPicker picker(host::DesktopPick::Folder, "Choose patch folder");
    const bool started = wait_for([&] { return read_pid(pid_file) > 0; }, 10.0);
    const pid_t zenity = read_pid(pid_file);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const bool waiting = !picker.poll();
    const auto start = Clock::now();
    picker.cancel();
    const auto result = answer(picker, 5.0);
    const double took = since(start);
    check(started && waiting, "a Zenity that does not answer is waited for");
    check(result && result->path.empty() && result->error.empty() && took < 3.0,
          "Cancel ends it at once, as canceled (" + std::to_string(took) + " s)");
    check(wait_for([&] { return gone(zenity); }, 3.0), "and the Zenity process is gone");
  }
  {
    fs::remove(pid_file);
    std::optional<host::DesktopPathPicker> picker;
    picker.emplace(host::DesktopPick::DolphinIni, "Import from Dolphin");
    wait_for([&] { return read_pid(pid_file) > 0; }, 10.0);
    const pid_t zenity = read_pid(pid_file);
    const auto start = Clock::now();
    picker.reset();   // the window closed
    const double took = since(start);
    check(zenity > 0 && took < 3.0, "the window closing ends it at once (" + std::to_string(took) + " s)");
    check(wait_for([&] { return gone(zenity); }, 3.0), "and the Zenity process is gone");
  }

  fs::remove(scratch / "zenity");
  fs::remove(scratch / "kdialog");
  const auto unavailable = pick(host::DesktopPick::Folder, "Choose patch folder");
  check(unavailable.path.empty() && unavailable.error.find("No file picker is available") != std::string::npos,
        "no picker at all: said so");

  // A portal that accepts the request and never answers. Zenity stands by to show a fallback would run.
  const auto zenity_ran = scratch / "zenity.ran";
  helper("zenity", "touch \"" + zenity_ran.string() + "\"\nexit 1\n");
  std::string address;
  const pid_t bus = start_bus(daemon, scratch, address);
  if (bus < 0) {
    std::printf("SKIP no dbus-daemon here: the silent portal is not checked\n");
  } else {
    setenv("DBUS_SESSION_BUS_ADDRESS", address.c_str(), 1);
    // The process's shared session connection, kept from ending the program when the bus goes at the end.
    GDBusConnection* shared = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (shared) g_dbus_connection_set_exit_on_close(shared, FALSE);
    SilentPortal portal;
    portal.address = address;
    portal.start();
    check(shared && wait_for([&] { return portal.ready.load(); }, 5.0), "a stand-in portal on a private bus");
    {
      host::DesktopPathPicker picker(host::DesktopPick::Folder, "Choose patch folder");
      const bool asked = wait_for([&] { return portal.opened.load() == 1; }, 5.0);
      std::this_thread::sleep_for(std::chrono::milliseconds(5500));
      const bool waiting = !picker.poll();
      picker.cancel();
      const auto result = answer(picker, 5.0);
      check(asked && waiting, "a portal that never answers is still waited for after 5.5 s (no time limit)");
      check(result && result->path.empty() && result->error.empty(), "Cancel ends it, as canceled");
      check(wait_for([&] { return portal.closed.load() == 1; }, 3.0), "and closes the portal's request");
    }
    {
      std::optional<host::DesktopPathPicker> picker;
      picker.emplace(host::DesktopPick::DolphinIni, "Import from Dolphin");
      const bool asked = wait_for([&] { return portal.opened.load() == 2; }, 5.0);
      const auto start = Clock::now();
      picker.reset();   // the window closed
      const double took = since(start);
      check(asked && took < 3.0, "the window closing while the portal waits ends it (" + std::to_string(took) + " s)");
      check(wait_for([&] { return portal.closed.load() == 2; }, 3.0), "and closes that request too");
    }
    check(!fs::exists(zenity_ran), "no fallback picker opened after a canceled portal request");
    portal.stop();
    kill(bus, SIGTERM);
    waitpid(bus, nullptr, 0);
    if (shared) g_object_unref(shared);
  }
  fs::remove_all(scratch);
  std::printf("%s\n", g_failures ? "FAILED" : "all passed");
  return g_failures ? 1 : 0;
}
