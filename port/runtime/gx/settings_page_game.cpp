// Game settings actions, and the folder dialog of the settings window's folder rows (the replay folder).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_log.h"
#include "host_exit.h"
#include "pc_settings_internal.h"
#if defined(_WIN32)
#include <shobjidl.h>
#elif defined(__APPLE__)
#include "../../mac/full_launch.h"
#else
#include <commdlg.h>   // the Linux stand-in's linux_compat::choose_folder
#endif

namespace gx {
// MELEE_TEST_FOLDER_PICK=<folder> (tests): the dialog is not shown and that folder is the answer. A run
// with dialogs off (--no-dialogs, hidden or headless) opens none without it.
std::optional<std::string> settings_choose_folder(const std::string& title, std::string& problem) {
  if (const char* answer = host::test_env::automated_getenv("MELEE_TEST_FOLDER_PICK")) {
    host::log("settings: the folder dialog answered %s (MELEE_TEST_FOLDER_PICK)", answer);
    return std::string(answer);
  }
  if (host::g_no_dialogs) {
    problem = "Folder dialogs are off in this run.";
    return std::nullopt;
  }
#if defined(_WIN32)
  if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) {
    problem = "The folder dialog could not open.";
    return std::nullopt;
  }
  std::optional<std::string> picked;
  {
    using Microsoft::WRL::ComPtr;
    ComPtr<IFileOpenDialog> dialog;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
      DWORD flags = 0;
      dialog->GetOptions(&flags);
      dialog->SetOptions(flags | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR);
      dialog->SetTitle(std::filesystem::u8path(title).wstring().c_str());
      ComPtr<IShellItem> chosen;
      PWSTR folder = nullptr;
      picked = std::string();   // canceled, unless a folder comes back
      if (SUCCEEDED(dialog->Show(GetActiveWindow())) && SUCCEEDED(dialog->GetResult(&chosen)) &&
          SUCCEEDED(chosen->GetDisplayName(SIGDN_FILESYSPATH, &folder))) {
        picked = std::filesystem::path(folder).u8string();
        CoTaskMemFree(folder);
      }
    }
  }
  CoUninitialize();
  if (!picked) problem = "The folder dialog could not open.";
  return picked;
#elif defined(__APPLE__)
  (void)title;
  return mac_host::choose_replay_folder().u8string();
#else
  if (auto picked = linux_compat::choose_folder(std::filesystem::u8path(title).wstring().c_str())) return picked;
  problem = "Install Zenity or KDialog to choose a folder.";
  return std::nullopt;
#endif
}

bool settings_game_action(const std::string& id, const char* label, SettingsPageContext& page) {
  if (id == "reset_cpu_training") {
    auto& options = page.options;
    ImGui::BeginDisabled(options.cpu_training_word() == 0);
    if (ImGui::Button(label)) {
      options.cpu_tech = options.cpu_getup = options.cpu_di = options.cpu_sdi = 0;
      options.cpu_no_taunt = options.cpu_lcancel = options.cpu_no_rapid_jab = options.cpu_no_transform = false;
      RenderOptions::live_cpu_training() = options.cpu_training_word();
      page.changed = true;
    }
    settings_help("Restore the default tech, getup, movement and attack behavior for CPUs.");
    ImGui::EndDisabled();
    return true;
  }
  if (id == "spectator_status") {
    if (slippi::spectate::running())
      settings_hint("Serving on port %u.", slippi::spectate::port());
    else if (page.options.slippi_spectator)
      settings_hint("The spectator server starts with the game.");
    return true;
  }
  return false;
}
}  // namespace gx
