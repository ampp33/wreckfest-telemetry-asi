# Wreckfest Telemetry (ASI plugin)

Auto-loading ASI plugin that reads your Wreckfest race results live, straight out of the game's own memory, and prints/logs/POSTs each completed race automatically.  This is meant to be paired with the [Wreckfest Race Log](https://wfracelog.com/) site to automatically log and track your races.

It reads full race results, car/track/tuning/assist-settings/weight data, and lap splits directly from the game's own memory, posts each finished race to [Wreckfest Race Log](https://wfracelog.com/), retrying any that couldn't be sent, and keeps a local copy of recent races.

## Installation

Follow the instructions on the [Wreckfest Race Log plugin page](https://wfracelog.com/#/plugin).

**Upgrading**: extract the new release zip into your Wreckfest install folder and overwrite all
existing files when asked. Then delete any Wreckfest telemetry `.asi` file in the `scripts`
folder that isn't named `wreckfest_telemetry.asi` (e.g. an old `wreckfest_telemetry-v1.2.0.asi`).
Your `api-key.txt` is left alone.

**Verifing it's working**: Complete a race in Wreckfest, the race log entry should appear at the top of the table in the [races](https://wfracelog.com/#/races) page.

## Troubleshooting

1. Create an empty file named `debug.txt` in the `scripts/` folder (next to the `.asi`).
1. Send us `scripts/wreckfest_telemetry/debug_log.txt` (e.g. attach it to a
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

The files you provide (`api-key.txt`, and `debug.txt` when troubleshooting) go next to the `.asi`, i.e. in
`<Wreckfest install>/scripts/`. Everything the plugin writes goes in `scripts/wreckfest_telemetry/`:

| Path | What's in it |
|---|---|
| `pending/` | Races not on the site yet, waiting to be sent or retried (on a backoff, and at every game start). Never trimmed. |
| `failed/` | Races the site rejected, or that weren't posted because the plugin couldn't confirm which racer was you. The newest 20 are kept, with their replays. |
| `uploaded/` | Races the site accepted, as sent, without their replays (those are on the site). The newest 100 are kept. |
| `debug_log.txt`, `asi_loaded.txt` | Diagnostics (see Troubleshooting). |

Each race is `<id>-race.json` plus, if it was recorded, `<id>-replay.json` (the replay, gzipped and
base64-encoded). The id is when the race was captured, in epoch milliseconds, so files sort oldest first
with each replay beside its race. It's only used locally and is never sent to the site.

Upgrading from a version that wrote its files next to the `.asi`: on its first start the plugin moves them
into `wreckfest_telemetry/`, and converts any races still queued in `pending_races.jsonl` /
`failed_races.jsonl` into race files. `race_log.jsonl` is no longer written; an existing one is moved in
and left as it is.