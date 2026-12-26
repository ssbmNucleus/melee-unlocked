# AArch64 Linux-targeting GCC and binutils running on macOS. The host maps this
# fixed-layout ELF itself. Darwin's 4 GiB guard page requires a higher address.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(MU_NATIVE_MAC_ARM64 ON CACHE INTERNAL "Game image loaded by the native macOS host")
find_program(MU_MAC_GCC NAMES aarch64-unknown-linux-gnu-gcc aarch64-linux-gnu-gcc REQUIRED)
find_program(MU_MAC_GXX NAMES aarch64-unknown-linux-gnu-g++ aarch64-linux-gnu-g++ REQUIRED)
set(CMAKE_C_COMPILER "${MU_MAC_GCC}")
set(CMAKE_CXX_COMPILER "${MU_MAC_GXX}")
