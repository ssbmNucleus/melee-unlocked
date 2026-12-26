"""Exercise the fighter gate's file length checks and approval lock retries."""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

import fixture_compiler
from online_menu_test import ROOT, compiler_command, fixture


def main():
    source = (ROOT / "port/app/plugin_gate.cpp").read_text(encoding="utf-8")
    update = fixture.extract(source, "update_store")
    approval_lock = update.split("#ifdef _WIN32", 1)[1].split("#endif", 1)[0]
    lock_case = r'''
using HANDLE = int;
constexpr HANDLE INVALID_HANDLE_VALUE = -1;
enum {
  GENERIC_READ = 1, GENERIC_WRITE = 2, OPEN_ALWAYS = 4, FILE_ATTRIBUTE_NORMAL = 8,
  FILE_FLAG_DELETE_ON_CLOSE = 16, ERROR_SHARING_VIOLATION = 32, ERROR_ACCESS_DENIED = 5
};
int tries, waits, opens_at, lock_error;
HANDLE CreateFileW(const fs::path::value_type*, int access, int share, void*, int disposition, int flags, void*) {
  assert(access == (GENERIC_READ | GENERIC_WRITE) && share == 0 && disposition == OPEN_ALWAYS);
  assert(flags == (FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE));
  return ++tries == opens_at ? 1 : INVALID_HANDLE_VALUE;
}
int GetLastError() { return lock_error; }
void Sleep(int millis) { assert(millis == 50); ++waits; }

bool acquire_approval_lock(const fs::path& lock_path, std::string* error) {
''' + approval_lock + r'''
  return true;
}

void check_lock_retries(const fs::path& lock_path) {
  std::string why;
  for (int retryable : {ERROR_SHARING_VIOLATION, ERROR_ACCESS_DENIED}) {
    tries = waits = 0;
    opens_at = 3;
    lock_error = retryable;
    assert(acquire_approval_lock(lock_path, &why) && tries == 3 && waits == 2 && why.empty());
  }
  tries = waits = opens_at = 0;
  lock_error = 2;
  assert(!acquire_approval_lock(lock_path, &why) && tries == 1 && waits == 0);
  assert(why.find("the approvals file is locked") != std::string::npos);
}
'''
    program = r'''
#include <cassert>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#undef _WIN32
namespace fs = std::filesystem;
namespace host::user_data { void require_agent_path(const fs::path&, const char*) {} }
''' + fixture.extract(source, "read_file") + lock_case + r'''
int main(int argc, char** argv) {
  assert(argc == 2);
  const auto file = fs::path(argv[1]) / "fixture.sig";
  check_lock_retries(fs::path(argv[1]) / "fixture.lock");
  std::vector<uint8_t> data{0xFF};
  std::string why;
  std::ofstream(file, std::ios::binary).close();
  assert(read_file(file, 0, &data, &why, false) && data.empty());
  std::ofstream(file, std::ios::binary) << "XY";
  assert(read_file(file, 2, &data, &why, false) && (data == std::vector<uint8_t>{'X', 'Y'}));
  assert(!read_file(file, 1, &data, &why, false) && data.empty());
  assert(why == "the file is too large");
}
'''
    with fixture_compiler.executable("plugin-file-length", program, compiler_command(), ["-std=c++17"]) as exe:
        if exe is not None:
            with TemporaryDirectory(prefix="plugin-file-length-") as directory:
                subprocess.run([str(exe), str(Path(directory))], check=True, timeout=10)


if __name__ == "__main__":
    main()
