# Host-side tests for pure logic (no Windows APIs, no game needed) --
# build and run natively on Linux with the normal (non-MinGW) compiler, for
# fast iteration on ported logic before it's verified live in-game. See plan
# Phase 6 (Lz4), Phase 9 (JSON payload shape), Phase 10 (queue file
# semantics).
#
# No test framework dependency -- each test is a small standalone
# executable that exits non-zero on failure. DEPS_DIR comes from
# cmake/Dependencies.cmake, included by the top-level CMakeLists.txt.

set(PURE_LOGIC_SOURCES
    native_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/tuning/Lz4Block.cpp
    ${CMAKE_SOURCE_DIR}/src/tuning/SaveFileTuning.cpp
    ${CMAKE_SOURCE_DIR}/src/tuning/TuningMerge.cpp
    ${CMAKE_SOURCE_DIR}/src/tuning/AssemblyTuning.cpp
    ${CMAKE_SOURCE_DIR}/src/tuning/CarParts.cpp
    ${CMAKE_SOURCE_DIR}/src/tuning/TuningDisplay.cpp
    ${CMAKE_SOURCE_DIR}/src/strings/Utf8.cpp
    ${CMAKE_SOURCE_DIR}/src/race/RaceEmitGate.cpp
    ${CMAKE_SOURCE_DIR}/src/race/RaceRoster.cpp
    ${CMAKE_SOURCE_DIR}/src/race/GameMode.cpp
    ${CMAKE_SOURCE_DIR}/src/replay/ReplayRecorder.cpp
    ${CMAKE_SOURCE_DIR}/src/replay/ReplayEncode.cpp
    ${CMAKE_SOURCE_DIR}/src/race/LapSplits.cpp
    ${DEPS_DIR}/lz4.c
    ${DEPS_DIR}/miniz.c
)

add_executable(unit_tests unit_tests.cpp ${PURE_LOGIC_SOURCES})
target_compile_features(unit_tests PRIVATE cxx_std_20)
target_include_directories(unit_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_include_directories(unit_tests SYSTEM PRIVATE ${DEPS_DIR})
add_test(NAME unit_tests COMMAND unit_tests)

# Exercises the LZ4/cars5.ccrs pipeline against a REAL save file. Not run
# via add_test (needs a real file + car name passed on the command line) --
# invoke it directly, e.g.:
#   ./cars5_tuning_test ~/.local/share/Steam/userdata/<id>/228380/local/wreckfest/cars5.ccrs "RoadSlayer"
add_executable(cars5_tuning_test cars5_tuning_test.cpp ${PURE_LOGIC_SOURCES})
target_compile_features(cars5_tuning_test PRIVATE cxx_std_20)
target_include_directories(cars5_tuning_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_include_directories(cars5_tuning_test SYSTEM PRIVATE ${DEPS_DIR})

# The race folders (store, send/retry, upgrade from the old layout) against
# a temp folder, with the HTTP post and AtomicWriteFile faked in the test.
add_executable(queue_tests queue_tests.cpp native_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/io/Queue.cpp
    ${CMAKE_SOURCE_DIR}/src/io/RaceStore.cpp
    ${CMAKE_SOURCE_DIR}/src/io/Upgrade.cpp
)
target_compile_features(queue_tests PRIVATE cxx_std_20)
target_include_directories(queue_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_include_directories(queue_tests SYSTEM PRIVATE ${DEPS_DIR})
add_test(NAME queue_tests COMMAND queue_tests)
