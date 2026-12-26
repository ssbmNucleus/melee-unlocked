# Compiler cache for development builds (docs/guide/build-and-run.md, "Compiler cache (ccache)").
#
# Off unless the build is configured with -DMELEE_CCACHE=ON. tools/new_worktree.py turns it on for
# agent worktrees; build.bat and every release leave it off, and a player release
# (NUCLEUS_PUBLIC_BUILD) never uses it whatever the option says. If ccache is not found, the build
# warns and compiles without it. ccache is looked for on PATH, then in C:/toolchains/ccache-*/ on
# Windows; -DMELEE_CCACHE_PROGRAM=<path> names one.
#
# Include once per project, after project() and before any target: both the host (root
# CMakeLists.txt) and the game (sourceport/game/CMakeLists.txt) do. Then call
#   melee_ccache([HASH_DIR OFF])
# HASH_DIR OFF leaves the compile folder out of the hash, for a Ninja or Makefile build whose debug
# information maps every build path (the game's -ffile-prefix-map). base_dir is always the
# worktree, so absolute paths inside it hash the same in every worktree.
#
# Ninja and Makefile builds compile through it as the compiler launcher, with the settings on its
# command line. The Visual Studio generator ignores the launcher variables, so MSBuild gets
# ccache's own route instead (written into the build folder's Directory.Build.props):
# - a copy of ccache named cl.exe that MSBuild runs in place of the compiler (CLToolExe/CLToolPath);
# - one source file per compiler call (UseMultiToolTask), which ccache needs;
# - no MSBuild file tracking (TrackFileAccess=false). Tracked, the tracker logs the cache's own
#   files against every object, and a header change was then missed (tried on 11-30);
#   the test runner passes MeleeUseCompilerCache=false to use native incremental tracking instead;
# - debug information inside the objects (/Z7) for the configurations that have any, because
#   ccache cannot cache /Zi, whose debug information goes to a PDB shared by many compiles. The
#   linker still writes the program's PDB.
# The settings reach that cl.exe as environment variables of the build (MSBuild's BuildMacro items).

option(MELEE_CCACHE "Compile through ccache (development builds; releases leave it off)" OFF)
set(MELEE_CCACHE_DIR "" CACHE PATH "ccache's cache folder (empty: ccache's own default)")
set(MELEE_CCACHE_MAXSIZE "" CACHE STRING "ccache's size cap, e.g. 25G (empty: what the cache folder has)")

function(_melee_ccache_find out)
  set(${out} "" PARENT_SCOPE)
  find_program(MELEE_CCACHE_PROGRAM NAMES ccache DOC "ccache for -DMELEE_CCACHE=ON")
  if(MELEE_CCACHE_PROGRAM)
    set(${out} "${MELEE_CCACHE_PROGRAM}" PARENT_SCOPE)
    return()
  endif()
  if(CMAKE_HOST_WIN32)
    file(GLOB found "C:/toolchains/ccache-*/ccache.exe")
    if(found)
      list(SORT found COMPARE NATURAL ORDER DESCENDING)   # the newest version first
      list(GET found 0 newest)
      set(MELEE_CCACHE_PROGRAM "${newest}" CACHE FILEPATH "ccache for -DMELEE_CCACHE=ON" FORCE)
      set(${out} "${newest}" PARENT_SCOPE)
    endif()
  endif()
endfunction()

function(melee_ccache)
  cmake_parse_arguments(arg "" "HASH_DIR" "" ${ARGN})
  set(props "${CMAKE_BINARY_DIR}/Directory.Build.props")
  set(marker "Written by sourceport/cmake/ccache.cmake")
  set(use OFF)
  if(MELEE_CCACHE AND NUCLEUS_PUBLIC_BUILD)
    message(WARNING "MELEE_CCACHE: a player release (NUCLEUS_PUBLIC_BUILD) never compiles through ccache; building without it")
  elseif(MELEE_CCACHE)
    _melee_ccache_find(program)
    if(NOT program)
      message(WARNING "MELEE_CCACHE: ccache not found on PATH or in C:/toolchains/ccache-*/; building without it")
    else()
      execute_process(COMMAND "${program}" --version OUTPUT_VARIABLE version_text ERROR_QUIET RESULT_VARIABLE failed)
      string(REGEX MATCH "ccache version ([0-9]+\\.[0-9]+(\\.[0-9]+)?)" _ "${version_text}")
      set(version "${CMAKE_MATCH_1}")
      if(failed OR NOT version)
        message(WARNING "MELEE_CCACHE: ${program} does not run; building without it")
      elseif(version VERSION_LESS 4.8)   # settings as KEY=VALUE arguments came in 4.8
        message(WARNING "MELEE_CCACHE: ${program} is ccache ${version}; 4.8 or newer is needed. Building without it")
      else()
        set(use ON)
      endif()
    endif()
  endif()

  # A Directory.Build.props this file wrote for an earlier configure goes when ccache is off.
  if(EXISTS "${props}")
    file(READ "${props}" old)
    if(old MATCHES "${marker}" AND NOT (use AND CMAKE_GENERATOR MATCHES "^Visual Studio"))
      file(REMOVE "${props}")
    endif()
  endif()
  if(NOT use)
    return()
  endif()

  # The settings every compile gets. base_dir: the worktree, so the same file in two worktrees
  # hashes the same. cache_dir and max_size go on every call too: ccache reads the cache folder's
  # own ccache.conf only when it is named in the environment.
  get_filename_component(repo "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../.." ABSOLUTE)
  set(settings "base_dir=${repo}")
  if(MELEE_CCACHE_DIR)
    file(TO_CMAKE_PATH "${MELEE_CCACHE_DIR}" cache_dir)
    list(APPEND settings "cache_dir=${cache_dir}")
  endif()
  if(MELEE_CCACHE_MAXSIZE)
    list(APPEND settings "max_size=${MELEE_CCACHE_MAXSIZE}")
    # The cap in the cache folder's own ccache.conf too, for `ccache -d <folder> -s` and cleanups.
    if(MELEE_CCACHE_DIR)
      file(MAKE_DIRECTORY "${cache_dir}")
      execute_process(COMMAND "${program}" --dir "${cache_dir}" --max-size "${MELEE_CCACHE_MAXSIZE}"
                      OUTPUT_QUIET ERROR_QUIET)
    endif()
  endif()
  if(CMAKE_GENERATOR MATCHES "^Visual Studio")
    if(NOT MSVC)
      message(WARNING "MELEE_CCACHE: the Visual Studio route is for MSVC only; building without ccache")
      return()
    endif()
    set(wrap "${CMAKE_BINARY_DIR}/ccache-msvc")
    file(MAKE_DIRECTORY "${wrap}")
    configure_file("${program}" "${wrap}/cl.exe" COPYONLY)
    if(CMAKE_CXX_COMPILER)
      set(real_cl "${CMAKE_CXX_COMPILER}")
    else()
      set(real_cl "${CMAKE_C_COMPILER}")
    endif()
    list(APPEND settings "compiler=${real_cl}")
    set(macros "")
    foreach(setting IN LISTS settings)
      string(REGEX MATCH "^([a-z_]+)=(.*)$" _ "${setting}")
      set(value "${CMAKE_MATCH_2}")
      if(CMAKE_MATCH_1 STREQUAL "cache_dir")
        set(name CCACHE_DIR)
      else()
        string(REPLACE "_" "" name "${CMAKE_MATCH_1}")
        string(TOUPPER "CCACHE_${name}" name)
      endif()
      file(TO_NATIVE_PATH "${value}" value)
      string(APPEND macros "    <BuildMacro Include=\"${name}\"><Value>${value}</Value><EnvironmentVariable>true</EnvironmentVariable></BuildMacro>\n")
    endforeach()
    file(TO_NATIVE_PATH "${wrap}" wrap_native)
    # MSVC writes the object's own full path into every object, debug information or not, so ccache
    # hashes the compile folder for it. Release and MinSizeRel have no other path in them: there
    # the folder is left out (hash_dir=false), and a second worktree gets the first one's objects.
    # Debug and RelWithDebInfo keep it, so their debug information names this worktree's files.
    # Without MSBuild's file tracking every source goes through ccache on every build (hits when
    # unchanged) and the program links again; tracking through ccache missed header changes.
    # One compiler call per file would otherwise run as many compilers as the PC has cores in every
    # project (MultiProcMaxCount 0); the count is held to the build's /m across its projects.
    # The settings reach ccache as environment variables of the project (BuildMacro). A compile
    # task that yields its MSBuild node while the compilers run lets the node switch to another
    # project's environment, and compilers it starts after that ran without them (default cache,
    # no base_dir: misses, seen on 11-30); so the compile task keeps its node.
    # Not for CMake's own probe projects under CMakeFiles (compiler checks, try_compile).
    file(CONFIGURE OUTPUT "${props}" CONTENT [[<?xml version="1.0" encoding="utf-8"?>
<!-- @marker@ (MELEE_CCACHE=ON): MSBuild compiles through ccache. Removed when it is off. -->
<Project>
  <PropertyGroup Condition="!$(MSBuildProjectDirectory.Contains('CMakeFiles')) And '$(MeleeUseCompilerCache)' != 'false'">
    <CLToolExe>cl.exe</CLToolExe>
    <CLToolPath>@wrap_native@</CLToolPath>
    <UseMultiToolTask>true</UseMultiToolTask>
    <MultiProcMaxCount>$(MSBuildNodeCount)</MultiProcMaxCount>
    <EnforceProcessCountAcrossBuilds>true</EnforceProcessCountAcrossBuilds>
    <ClYieldDuringToolExecution>false</ClYieldDuringToolExecution>
    <TrackFileAccess>false</TrackFileAccess>
  </PropertyGroup>
  <ItemGroup Condition="!$(MSBuildProjectDirectory.Contains('CMakeFiles')) And '$(MeleeUseCompilerCache)' != 'false'">
@macros@    <BuildMacro Include="CCACHE_NOHASHDIR" Condition="'$(Configuration)' == 'Release' or '$(Configuration)' == 'MinSizeRel'"><Value>1</Value><EnvironmentVariable>true</EnvironmentVariable></BuildMacro>
  </ItemGroup>
</Project>
]] @ONLY)
    # /Z7 in place of /Zi wherever a configuration has debug information (policy CMP0141, set before
    # project() in the root CMakeLists.txt). A build folder first configured without that policy
    # still has /Zi in its cached flags: taken out here, for this configure only.
    set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>" PARENT_SCOPE)
    foreach(lang C CXX)
      foreach(config "" _DEBUG _RELWITHDEBINFO _RELEASE _MINSIZEREL)
        if(DEFINED CMAKE_${lang}_FLAGS${config})
          string(REGEX REPLACE "(^| )[/-]Z[iI]( |$)" " " flags "${CMAKE_${lang}_FLAGS${config}}")
          set(CMAKE_${lang}_FLAGS${config} "${flags}" PARENT_SCOPE)
        endif()
      endforeach()
    endforeach()
  else()
    if(DEFINED arg_HASH_DIR AND NOT arg_HASH_DIR)
      list(APPEND settings "hash_dir=false")
    endif()
    foreach(lang C CXX)
      # A launcher given on the command line stays (tools/fma_exact/gcc_fma_wrap.py); an older
      # ccache launcher from an earlier configure is replaced.
      if(CMAKE_${lang}_COMPILER_LAUNCHER AND NOT CMAKE_${lang}_COMPILER_LAUNCHER MATCHES "ccache")
        message(WARNING "MELEE_CCACHE: CMAKE_${lang}_COMPILER_LAUNCHER is ${CMAKE_${lang}_COMPILER_LAUNCHER}; ${lang} compiles without ccache")
      else()
        set(CMAKE_${lang}_COMPILER_LAUNCHER "${program};${settings}" PARENT_SCOPE)
      endif()
    endforeach()
  endif()
  string(REPLACE ";" " " shown "${settings}")
  message(STATUS "MELEE_CCACHE: compiling through ${program} (ccache ${version}): ${shown}")
endfunction()
