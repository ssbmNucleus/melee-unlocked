// SPDX-License-Identifier: GPL-2.0-or-later
// Linux only (GLib/GIO for the desktop portal): the Mac build compiles every file in this folder
// (port/mac/build_full.py) and has its own chooser, port/mac/file_picker.mm.
#ifdef __linux__
#include "desktop_picker.h"
#include <gio/gio.h>
#include <mutex>
#include <thread>

namespace host {
namespace {
constexpr const char* kPortal = "org.freedesktop.portal.Desktop";
constexpr const char* kChooser = "org.freedesktop.portal.FileChooser";
constexpr const char* kRequest = "org.freedesktop.portal.Request";
constexpr const char* kDesktopPath = "/org/freedesktop/portal/desktop";

struct Selection {
  bool answered = false;   // the chooser answered: a path, or the player canceled in it
  std::filesystem::path path;
};

struct PortalRequest {
  GMainLoop* loop;
  std::string path;
  Selection selection;
};

void portal_response(GDBusConnection*, const gchar*, const gchar* path, const gchar*, const gchar*,
                     GVariant* args, gpointer data) {
  auto& request = *static_cast<PortalRequest*>(data);
  if (request.path != path || !g_variant_is_of_type(args, G_VARIANT_TYPE("(ua{sv})"))) return;
  guint32 response;
  g_autoptr(GVariant) results = nullptr;
  g_variant_get(args, "(u@a{sv})", &response, &results);
  request.selection.answered = response == 1;   // canceled
  if (response == 0) {
    g_autoptr(GVariant) uris = g_variant_lookup_value(results, "uris", G_VARIANT_TYPE("as"));
    const char* uri = nullptr;
    if (uris && g_variant_n_children(uris)) {
      g_variant_get_child(uris, 0, "&s", &uri);
      g_autofree char* hostname = nullptr;
      g_autofree char* filename = g_filename_from_uri(uri, &hostname, nullptr);
      if (filename && (!hostname || g_ascii_strcasecmp(hostname, "localhost") == 0))
        request.selection = {true, filename};
    }
  }
  g_main_loop_quit(request.loop);
}

gboolean quit_on_cancel(GCancellable*, gpointer loop) {
  g_main_loop_quit(static_cast<GMainLoop*>(loop));
  return G_SOURCE_REMOVE;
}

// Closes the portal's dialog for a request that is not wanted any more. Sent without waiting for the
// reply (a portal that never answers would not answer this either), and flushed so it leaves at once.
void close_request(GDBusConnection* bus, const std::string& path) {
  if (path.empty()) return;
  g_dbus_connection_call(bus, kPortal, path.c_str(), kRequest, "Close", nullptr, nullptr,
                         G_DBUS_CALL_FLAGS_NO_AUTO_START, -1, nullptr, nullptr, nullptr);
  g_dbus_connection_flush_sync(bus, nullptr, nullptr);
}

Selection ask_portal(DesktopPick kind, const std::string& title, GCancellable* cancel) {
  g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SESSION, cancel, nullptr);
  if (!bus) return {};
  g_autoptr(GMainContext) context = g_main_context_new();
  g_autoptr(GMainLoop) loop = g_main_loop_new(context, FALSE);
  PortalRequest request{loop, {}, {}};
  g_main_context_push_thread_default(context);
  // Subscribe before OpenFile. The chooser may already have answered by the time OpenFile replies.
  const guint subscription = g_dbus_connection_signal_subscribe(
      bus, kPortal, kRequest, "Response", nullptr, nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
      portal_response, &request, nullptr);
  GVariantBuilder options;
  g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
  g_autofree char* token = g_uuid_string_random();
  for (char* at = token; *at; ++at) if (*at == '-') *at = '_';
  g_variant_builder_add(&options, "{sv}", "handle_token", g_variant_new_string(token));
  // The request's object path, as the portal documents it: known before the call, so a request whose
  // reply never came can still be closed.
  std::string predicted = std::string(kDesktopPath) + "/request/";
  for (const char* at = g_dbus_connection_get_unique_name(bus); at && *at; ++at)
    if (*at != ':') predicted += *at == '.' ? '_' : *at;
  predicted += std::string("/") + token;
  if (kind == DesktopPick::Folder) {
    g_variant_builder_add(&options, "{sv}", "directory", g_variant_new_boolean(TRUE));
  } else {
    GVariantBuilder filters;
    g_variant_builder_init(&filters, G_VARIANT_TYPE("a(sa(us))"));
    GVariantBuilder patterns;
    g_variant_builder_init(&patterns, G_VARIANT_TYPE("a(us)"));
    g_variant_builder_add(&patterns, "(us)", 0u, "*.[iI][nN][iI]");
    g_variant_builder_add(&filters, "(sa(us))", "Dolphin INI (*.ini)", &patterns);
    g_variant_builder_add(&options, "{sv}", "filters", g_variant_builder_end(&filters));
  }
  // The call itself is answered at once by a working portal (the dialog's answer comes later, as the
  // Response signal); five seconds without that reply mean no usable portal, and the fallbacks are tried.
  g_autoptr(GVariant) answer = g_dbus_connection_call_sync(
      bus, kPortal, kDesktopPath, kChooser, "OpenFile", g_variant_new("(ssa{sv})", "", title.c_str(), &options),
      G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 5000, cancel, nullptr);
  if (answer) {
    const char* path = nullptr;
    g_variant_get(answer, "(&o)", &path);
    request.path = path;
    // No time limit on the player: the wait ends with the answer, the portal leaving the bus, or Cancel.
    const guint watch = g_bus_watch_name_on_connection(bus, kPortal, G_BUS_NAME_WATCHER_FLAGS_NONE, nullptr,
        [](GDBusConnection*, const gchar*, gpointer data) { g_main_loop_quit(static_cast<GMainLoop*>(data)); },
        loop, nullptr);
    GSource* canceled = g_cancellable_source_new(cancel);
    g_source_set_callback(canceled, reinterpret_cast<GSourceFunc>(quit_on_cancel), loop, nullptr);
    g_source_attach(canceled, context);
    if (!g_cancellable_is_cancelled(cancel)) g_main_loop_run(loop);
    g_source_destroy(canceled);
    g_source_unref(canceled);
    g_bus_unwatch_name(watch);
    if (!request.selection.answered) close_request(bus, request.path);
  } else {
    close_request(bus, predicted);   // a dialog may still come up for a call whose reply was lost
  }
  g_dbus_connection_signal_unsubscribe(bus, subscription);
  g_main_context_pop_thread_default(context);
  return request.selection;
}

// Zenity or KDialog. Canceled, the program is killed (its dialog goes with it) and waited for.
Selection ask_program(const char* const* args, GCancellable* cancel) {
  g_autoptr(GSubprocess) child = g_subprocess_newv(args,
      static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE), nullptr);
  if (!child) return {};
  g_autoptr(GBytes) output = nullptr;
  if (!g_subprocess_communicate(child, nullptr, cancel, &output, nullptr, nullptr)) {
    g_subprocess_force_exit(child);
    g_subprocess_wait(child, nullptr, nullptr);
    return {};
  }
  if (!g_subprocess_get_if_exited(child)) return {};
  if (g_subprocess_get_exit_status(child) == 1) return {true, {}};
  if (!g_subprocess_get_successful(child) || !output) return {};
  gsize size = 0;
  const char* bytes = static_cast<const char*>(g_bytes_get_data(output, &size));
  std::string path(bytes ? bytes : "", size);   // a file name, in whatever bytes the filesystem has
  if (!path.empty() && path.back() == '\n') path.pop_back();
  return {!path.empty(), path};
}

DesktopPickResult pick(DesktopPick kind, const std::string& title, GCancellable* cancel) {
  Selection picked = ask_portal(kind, title, cancel);
  if (picked.answered || g_cancellable_is_cancelled(cancel)) return {picked.path, {}};
  if (g_getenv("DISPLAY") || g_getenv("WAYLAND_DISPLAY")) {
    const bool folder = kind == DesktopPick::Folder;
    const std::string zenity_title = "--title=" + title;
    const char* zenity[] = {"zenity", "--file-selection", zenity_title.c_str(),
        folder ? "--directory" : "--file-filter=Dolphin INI (*.ini) | *.[iI][nN][iI]", nullptr};
    picked = ask_program(zenity, cancel);
    if (picked.answered || g_cancellable_is_cancelled(cancel)) return {picked.path, {}};
    const char* kdialog[] = {"kdialog", "--title", title.c_str(),
        folder ? "--getexistingdirectory" : "--getopenfilename", g_get_home_dir(),
        folder ? nullptr : "*.ini *.INI|Dolphin INI (*.ini)", nullptr};
    picked = ask_program(kdialog, cancel);
    if (picked.answered || g_cancellable_is_cancelled(cancel)) return {picked.path, {}};
  }
  return {{}, "No file picker is available. Use a desktop session with an XDG file chooser portal, Zenity, or KDialog."};
}
}  // namespace

struct DesktopPathPicker::State {
  GCancellable* cancel = g_cancellable_new();
  std::mutex mutex;
  std::optional<DesktopPickResult> result;
  std::thread thread;
  ~State() { g_object_unref(cancel); }
};

DesktopPathPicker::DesktopPathPicker(DesktopPick kind, const std::string& title) : state_(new State) {
  State* state = state_.get();
  state->thread = std::thread([state, kind, title] {
    DesktopPickResult result = pick(kind, title, state->cancel);
    std::lock_guard<std::mutex> lock(state->mutex);
    state->result = std::move(result);
  });
}

DesktopPathPicker::~DesktopPathPicker() {
  cancel();
  if (state_->thread.joinable()) state_->thread.join();
}

void DesktopPathPicker::cancel() { g_cancellable_cancel(state_->cancel); }

std::optional<DesktopPickResult> DesktopPathPicker::poll() {
  std::lock_guard<std::mutex> lock(state_->mutex);
  return state_->result;
}
}  // namespace host
#endif
