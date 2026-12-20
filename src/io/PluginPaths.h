#pragma once

#include <string>
#include <windows.h>

namespace wreckfest_telemetry {

// The plugin reads the files a player puts next to the .asi (api-key.txt,
// debug.txt) from the plugin directory, and writes everything it creates
// -- asi_loaded.txt, debug_log.txt, the race folders (io/RaceStore.h) --
// under its own data directory, <plugin dir>\wreckfest_telemetry, so the
// scripts folder shows at a glance what belongs to it.

// Directory the plugin DLL lives in. Empty on failure.
std::wstring GetPluginDirectory(HMODULE hModule);

// <plugin dir>\<fileName>: a file the player provides.
std::wstring PluginFilePath(HMODULE hModule, const wchar_t* fileName);

// <plugin dir>\wreckfest_telemetry. Empty on failure.
std::wstring GetPluginDataDirectory(HMODULE hModule);

// <plugin dir>\wreckfest_telemetry\<fileName>: a file the plugin writes.
std::wstring PluginDataPath(HMODULE hModule, const wchar_t* fileName);

}  // namespace wreckfest_telemetry
