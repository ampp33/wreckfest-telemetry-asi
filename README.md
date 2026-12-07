# Wreckfest Telemetry (ASI plugin)

Auto-loading ASI plugin that reads your Wreckfest race results live, straight out of the game's own memory, and prints/logs/POSTs each completed race automatically.  This is meant to be paired with the [Wreckfest Race Log](https://wfracelog.com/) site to automatically log and track your races.

It reads full race results, car/track/tuning/assist-settings/weight data, and lap splits directly from the game's own memory, logs every finished race to `race_log.jsonl`, and optionally posts results to [Wreckfest Race Log](https://wfracelog.com/), with an offline retry queue.

## Installation

Follow the instructions on the [Wreckfest Race Log plugin page](https://wfracelog.com/#/plugin).

**Upgrading**: extract the new release zip into your Wreckfest install folder and overwrite all
existing files when asked. Then delete any Wreckfest telemetry `.asi` file in the `scripts`
folder that isn't named `wreckfest_telemetry.asi` (e.g. an old `wreckfest_telemetry-v1.2.0.asi`).
Your `api-key.txt` is left alone.

**Verifing it's working**: Complete a race in Wreckfest, the race log entry should appear at the top of the table in the [races](https://wfracelog.com/#/races) page.

## Troubleshooting

1. Create an empty file named `debug.txt` in the `scripts/` folder (next to the `.asi`).
1. Send us `scripts/debug_log.txt` (e.g. attach it to a
   [GitHub issue](https://github.com/ampp33/wreckfest-telemetry-asi/issues)) -- it logs useful diagnostic info to help us debug your issues

Delete `debug.txt` afterwards to turn logging back off.

## Building

Requires CMake 3.16+ and a C++20 compiler. Either way, output is `wreckfest_telemetry.asi`.

### Docker (recommended)

No local toolchain needed beyond Docker itself.

```bash
mkdir -p build
docker build -t wreckfest-telemetry-asi-builder .
docker run --rm --user "$(id -u):$(id -g)" -v "$(pwd):/src" -v "$(pwd)/build:/src/build" \
    wreckfest-telemetry-asi-builder
```

`mkdir -p build` first so the directory exists before Docker bind-mounts it -- otherwise Docker creates it
itself owned by root, and the container's non-root user (from `--user`) can't write into it. `--user
"$(id -u):$(id -g)"` keeps the output files owned by you instead of root. Output:
`build/wreckfest_telemetry.asi`.

### Local

**Windows** (MSVC):
```
cmake -B build
cmake --build build --config Release
```

**Linux** (cross-compiles a Windows DLL via MinGW-w64):
```
sudo apt install mingw-w64
cmake -B build -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

### Appendix

`race_log.jsonl`, `api-key.txt`, and the offline retry queue (`pending_races.jsonl`,
`failed_races.jsonl`) all live next to the `.asi`, i.e. in `<Wreckfest install>/scripts/`.