# Saturn Explorer — cross-platform build.
#
# CMake generates the native build files for whatever toolchain you use, so you
# do not have to use Visual Studio. Examples:
#
#   Visual Studio solution (Windows):
#     cmake -B build -G "Visual Studio 17 2022" -A x64
#     cmake --build build --config Debug
#     (or just open build/SaturnExplorer.sln)
#
#   Ninja / Makefiles (Windows, macOS, Linux):
#     cmake -B build
#     cmake --build build
#
# The Core engine and the savestate driver are portable and build everywhere.
# The FrontEnd app is Win32 + Direct3D 11, so it is built only on Windows; on
# other platforms CMake configures the two libraries and skips the app.

cmake_minimum_required(VERSION 3.15)
project(SaturnExplorer LANGUAGES CXX)

if(WIN32)
    enable_language(RC)
endif()

include(CTest)

# Opt-in sanitizer build (default off, no effect on normal builds). SE_SANITIZE=thread instruments every target
# (C and C++, compile and link) with ThreadSanitizer, for the live socket tap's threads; see
# Docs/Codebase/Systems/Profiler.md "Race-detector run". Use a separate build directory.
set(SE_SANITIZE "" CACHE STRING "Sanitizer for every target: empty (off) or 'thread'")
if(SE_SANITIZE STREQUAL "thread")
    add_compile_options(-fsanitize=thread -g -O1 -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
elseif(NOT SE_SANITIZE STREQUAL "")
    message(FATAL_ERROR "SE_SANITIZE must be empty or 'thread' (got '${SE_SANITIZE}')")
endif()

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# saturnexplorer/SeFilePath.h (UTF-8 paths on Windows, A12-25) is used by FileRead.h, FileWrite.cpp and the Disc code, which
# many targets compile; the public headers directory is on every target's path rather than on each one's.
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include)

# The decompiler suites' ctest ceilings only catch hangs (no millisecond gate, A7). They were sized on
# optimised builds; a Debug build runs those suites several times slower (the engine tests: about 50 s
# in RelWithDebInfo, 110 s in Debug on Linux, more on CI's macOS, Rosetta and Windows runners). Where the
# build may be Debug (a Debug or untyped single-config build, or a multi-config generator), scale them.
if(CMAKE_CONFIGURATION_TYPES OR NOT CMAKE_BUILD_TYPE OR CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(SE_DECOMP_TIMEOUT_SCALE 10)
else()
    set(SE_DECOMP_TIMEOUT_SCALE 1)
endif()
foreach(seconds 60 120 300 600)
    math(EXPR SE_DECOMP_TIMEOUT_${seconds} "${seconds} * ${SE_DECOMP_TIMEOUT_SCALE}")
endforeach()

# Put binaries in one place regardless of generator.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# Web live mode (opt-in). The browser has no local socket, so live connect tunnels a
# TCP connection over a WebSocket->TCP bridge; that needs Emscripten's proxied POSIX
# sockets + pthreads, which in turn need a COOP/COEP cross-origin-isolated host for
# SharedArrayBuffer. GitHub Pages can't set those headers, so the default web build
# stays viewer-only and this is off by default. Turn on with -DSE_WEB_LIVE=ON and host
# on a cross-origin-isolated server (see Integration/Yabause/README.md "Web live").
option(SE_WEB_LIVE "Emscripten: include the live driver (needs pthreads + a COOP/COEP host)" OFF)

# The SH-2 decompiler (Ghidra's native engine, FrontEnd/third_party/ghidra-decompiler; see
# Docs/Decompiler/PLAN.md). Desktop only: the web build has neither the threads nor the
# filesystem it needs, so it is forced off under Emscripten whatever the cache says.
option(SE_ENABLE_DECOMPILER "Build the SH-2 decompiler engine (desktop)" ON)
if(EMSCRIPTEN AND SE_ENABLE_DECOMPILER)
    set(SE_ENABLE_DECOMPILER OFF CACHE BOOL "Build the SH-2 decompiler engine (desktop)" FORCE)
endif()

# ctest reports a test that exits 77 as "skipped" and still exits 0, so a CI job cannot tell a suite that did not run (the
# game save states moved, no C compiler) from one that passed (A12-52). With SE_FAIL_ON_SKIP=ON (the verify workflow's
# configure steps) the tests that skip themselves carry no SKIP_RETURN_CODE, and their exit 77 is a failure.
option(SE_FAIL_ON_SKIP "Treat a skipping test's exit code 77 as a failure (for CI)" OFF)
function(se_skip_code_77 test)
    if(NOT SE_FAIL_ON_SKIP)
        set_property(TEST ${test} PROPERTY SKIP_RETURN_CODE 77)
    endif()
endfunction()

# The Demo menu (scripted feature-tour playback, F7/F8) is for recording demos of the tool, not for users:
# release builds turn it off (Integration/install.py --no-demo-menu, the release workflow, make-release.bat).
# It is a compile definition for every target, so the app and the tests that build App.cpp agree.
option(SE_DEMO_MENU "Include the Demo menu and its F7/F8 shortcuts" ON)
if(NOT SE_DEMO_MENU)
    add_compile_definitions(SE_NO_DEMO_MENU)
endif()

# Header-only JSON tokenizer for the AI investigation formats (FrontEnd/third_party/nlohmann-json).
set(SE_NLOHMANN_JSON_DIR ${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/third_party/nlohmann-json/include)

# The AI investigation module (Docs/AIInvestigation/PLAN.md): ImGui-free contracts and logic, listed once.
# The desktop frontends compile all of it; SE_AI_CORE_SOURCES adds what the module itself calls, for the
# test programs. Nothing in the application calls it until M1.
set(SE_AI_SOURCES
    FrontEnd/src/AIInvestigation/ActionRegistry.cpp
    FrontEnd/src/AIInvestigation/CanonicalTarget.cpp
    FrontEnd/src/AIInvestigation/Encoding.cpp
    FrontEnd/src/AIInvestigation/EvidenceCapture.cpp
    FrontEnd/src/AIInvestigation/JsonReader.cpp
    FrontEnd/src/AIInvestigation/JsonWriter.cpp
    FrontEnd/src/AIInvestigation/PackageManifest.cpp
    FrontEnd/src/AIInvestigation/ResponseValidator.cpp
    FrontEnd/src/AIInvestigation/SourceKey.cpp
    FrontEnd/src/AIInvestigation/WriteInterval.cpp)
set(SE_AI_CORE_SOURCES
    ${SE_AI_SOURCES}
    FrontEnd/src/Debug/ConditionEval.cpp
    FrontEnd/src/Debug/FormatString.cpp
    FrontEnd/src/Debug/MemoryCompare.cpp
    FrontEnd/src/Sh2Address.cpp
    FrontEnd/src/Sha256.cpp)

# Vendored zlib (FrontEnd/third_party/zlib), on every desktop build. The decompiler's .sla
# files are deflate-compressed, and the savestate driver inflates gzip Mednafen states; neither
# may depend on whether the build machine happens to have zlib installed. The web build uses
# Emscripten's port instead (below).
if(NOT EMSCRIPTEN)
    enable_language(C)
    set(SE_ZLIB_DIR ${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/third_party/zlib)
    add_library(SaturnExplorerZlib STATIC
        ${SE_ZLIB_DIR}/adler32.c
        ${SE_ZLIB_DIR}/compress.c
        ${SE_ZLIB_DIR}/crc32.c
        ${SE_ZLIB_DIR}/deflate.c
        ${SE_ZLIB_DIR}/infback.c
        ${SE_ZLIB_DIR}/inffast.c
        ${SE_ZLIB_DIR}/inflate.c
        ${SE_ZLIB_DIR}/inftrees.c
        ${SE_ZLIB_DIR}/trees.c
        ${SE_ZLIB_DIR}/uncompr.c
        ${SE_ZLIB_DIR}/zutil.c
    )
    target_include_directories(SaturnExplorerZlib PUBLIC ${SE_ZLIB_DIR})
    if(MSVC)
        target_compile_definitions(SaturnExplorerZlib PRIVATE _CRT_SECURE_NO_DEPRECATE _CRT_NONSTDC_NO_DEPRECATE)
    endif()
endif()

# ---------------------------------------------------------------------------
# Core engine — portable static library (no UI, no OS types in public headers).
# ---------------------------------------------------------------------------
add_library(SaturnExplorerCore STATIC
    Core/src/HardwareSnapshot.cpp
    Core/src/HostAbi.cpp
    Core/src/Vdp1Parser.cpp
    Core/src/GeometryBuilder.cpp
    Core/src/Vdp1Rasterizer.cpp
    Core/src/Vdp2Compositor.cpp
)
target_include_directories(SaturnExplorerCore
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Core/src
)

# ---------------------------------------------------------------------------
# Driver common — shared, portable helpers (endian normalization + VDP2 register
# image reconstruction) used by the savestate and live drivers.
# ---------------------------------------------------------------------------
add_library(SaturnExplorerDriverCommon STATIC
    Drivers/Common/src/SaturnStateShared.cpp
)
target_include_directories(SaturnExplorerDriverCommon
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/Drivers/Common/src
           ${CMAKE_CURRENT_SOURCE_DIR}/include   # se_sh2_regs (SaturnStateShared.h)
)

# What the savestate parsers do with a container whose shape is not what the format declares,
# and with one that holds only part of the machine. Synthesizes the .yss and MDFNSVST containers
# so the tests reach the code a user's file goes through.
if(BUILD_TESTING)
    add_executable(SaturnExplorerSavestateShapeTests
        Drivers/Savestate/tests/SavestateShapeTests.cpp)
    target_link_libraries(SaturnExplorerSavestateShapeTests
        PRIVATE SaturnExplorerSavestateDriver)
    add_test(NAME SaturnExplorerSavestateShapeTests
             COMMAND SaturnExplorerSavestateShapeTests)

    # And the same parser against real Yabause states, so the structural validation is checked
    # against files that exist rather than only against synthesized ones. Skips itself when the
    # game data is not in the checkout.
    add_executable(SaturnExplorerYssFixtureTests
        Drivers/Savestate/tests/YssFixtureTests.cpp)
    target_link_libraries(SaturnExplorerYssFixtureTests
        PRIVATE SaturnExplorerSavestateDriver)
    target_compile_definitions(SaturnExplorerYssFixtureTests PRIVATE
        SE_YSS_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../SakuraTaisen2/Data/SaveFiles/SaveStates/Yabause/OhrimeMiniGame")
    add_test(NAME SaturnExplorerYssFixtureTests
             COMMAND SaturnExplorerYssFixtureTests)
    # Without the states it exits 77: ctest reports it skipped, not passed (A11-10).
    se_skip_code_77(SaturnExplorerYssFixtureTests)
endif()

# Does the Windows live tap's shutdown actually end its server thread (HOOK-01)? The threads it
# has to join are parked in synchronous named-pipe calls, so this needs the real Win32 pipe
# implementation -- it is built on Windows, and cross-compiles to run under wine from a Linux
# checkout (the command is in the test's header comment).
if(BUILD_TESTING AND WIN32)
    add_executable(SaturnExplorerExportShutdownTests
        Integration/Common/tests/SeExportShutdownTests.c
        Integration/Common/se_export.c)
    target_include_directories(SaturnExplorerExportShutdownTests
        PRIVATE Integration/Common ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerExportShutdownTests
             COMMAND SaturnExplorerExportShutdownTests)
endif()

# Does the live tap leave the emulator alone while nothing is attached? The per-frame capture
# (ring copy + a full savestate for rewind) has no reader until Saturn Explorer connects, and it
# costs real frame rate, so this pins that it does not run. Needs the real unix-socket listener,
# so it is the POSIX counterpart of the Windows-only shutdown test above.
if(BUILD_TESTING AND NOT WIN32 AND NOT EMSCRIPTEN)
    enable_language(C)
    find_package(Threads REQUIRED)   # se_export runs its listener on a thread
    add_executable(SaturnExplorerExportAttachTests
        Integration/Common/tests/SeExportAttachTests.c
        Integration/Common/se_export.c)
    target_include_directories(SaturnExplorerExportAttachTests
        PRIVATE Integration/Common)
    target_link_libraries(SaturnExplorerExportAttachTests PRIVATE Threads::Threads)
    add_test(NAME SaturnExplorerExportAttachTests
             COMMAND SaturnExplorerExportAttachTests)

    # Start/stop churn of the listener threads: the published listening descriptors (TSan, double close).
    add_executable(SaturnExplorerExportStartStopTests
        Integration/Common/tests/SeExportStartStopTests.c
        Integration/Common/se_export.c)
    target_include_directories(SaturnExplorerExportStartStopTests
        PRIVATE Integration/Common)
    target_link_libraries(SaturnExplorerExportStartStopTests PRIVATE Threads::Threads)
    add_test(NAME SaturnExplorerExportStartStopTests
             COMMAND SaturnExplorerExportStartStopTests)
    # Starts and stops the exporter on the default socket path and port, like the live tests.
    set_tests_properties(SaturnExplorerExportStartStopTests PROPERTIES RESOURCE_LOCK live_tap_socket)
endif()

# The shared normalization helpers: what they do with input that is not the shape the
# savestate/live formats promised. Portable, no emulator and no socket needed.
if(BUILD_TESTING)
    add_executable(SaturnExplorerStateSharedTests
        Drivers/Common/tests/StateSharedTests.cpp)
    target_link_libraries(SaturnExplorerStateSharedTests PRIVATE SaturnExplorerDriverCommon)
    add_test(NAME SaturnExplorerStateSharedTests COMMAND SaturnExplorerStateSharedTests)
endif()

# ---------------------------------------------------------------------------
# Savestate / memory-dump driver — portable static library (Seam A reference).
# ---------------------------------------------------------------------------
add_library(SaturnExplorerSavestateDriver STATIC
    Drivers/Savestate/src/SavestateDriver.cpp
)
target_include_directories(SaturnExplorerSavestateDriver
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/Drivers/Savestate/src
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(SaturnExplorerSavestateDriver
    PUBLIC SaturnExplorerCore SaturnExplorerDriverCommon)
# Real Mednafen mcs/ savestates are gzip-compressed (magic 1f 8b); zlib lets the driver
# inflate them transparently. Always available: the vendored copy on desktop, Emscripten's
# port on the web. SE_HAVE_ZLIB is PUBLIC so the savestate tests know the gzip case must pass.
if(EMSCRIPTEN)
    # Emscripten ships a zlib port; -sUSE_ZLIB makes <zlib.h> + libz available.
    target_compile_options(SaturnExplorerSavestateDriver PUBLIC "-sUSE_ZLIB=1")
    target_link_options(SaturnExplorerSavestateDriver PUBLIC "-sUSE_ZLIB=1")
else()
    target_link_libraries(SaturnExplorerSavestateDriver PUBLIC SaturnExplorerZlib)
endif()
target_compile_definitions(SaturnExplorerSavestateDriver PUBLIC SE_HAVE_ZLIB)

if(SE_ENABLE_DECOMPILER)
    add_subdirectory(FrontEnd/third_party/ghidra-decompiler)

    # The decompiler's own sources (FrontEnd/src/Decompiler), shared by the desktop frontends
    # and the decompiler tests.
    set(SE_DECOMPILER_SOURCES
        FrontEnd/src/Decompiler/SpecBundle.cpp
        FrontEnd/src/Decompiler/MemorySnapshot.cpp
        FrontEnd/src/Decompiler/BiosImageFile.cpp
        FrontEnd/src/Decompiler/AddressRanges.cpp
        FrontEnd/src/Sh2Address.cpp   # the A2 partition/fold rule MemorySnapshot shares with the AI investigation
        FrontEnd/src/Decompiler/CaptureLoadImage.cpp
        FrontEnd/src/Decompiler/SaturnArchitecture.cpp
        FrontEnd/src/Decompiler/SaturnHardwareMap.cpp
        FrontEnd/src/Decompiler/RegisterHint.cpp
        FrontEnd/src/Decompiler/Sh2Decompiler.cpp
        FrontEnd/src/Decompiler/Sh2FunctionFinder.cpp
        FrontEnd/src/Decompiler/DecompilerRunner.cpp)
    # The panel is UI: it joins the frontends, not the headless engine tests.
    set(SE_DECOMPILER_UI_SOURCES
        FrontEnd/src/DecompilerPanel.cpp
        FrontEnd/src/Debug/CapturedValueInspection.cpp)

    if(BUILD_TESTING)
        add_executable(SaturnExplorerCapturedValueInspectionTests
            FrontEnd/tests/CapturedValueInspectionTests.cpp
            FrontEnd/src/Debug/CapturedValueInspection.cpp
            FrontEnd/src/Decompiler/MemorySnapshot.cpp
            FrontEnd/src/Sh2Address.cpp
            FrontEnd/src/Sha256.cpp)
        target_include_directories(SaturnExplorerCapturedValueInspectionTests PRIVATE FrontEnd/src include)
        add_test(NAME SaturnExplorerCapturedValueInspectionTests COMMAND SaturnExplorerCapturedValueInspectionTests)

        # The .slaspec sources, the checked-in sh-2.sla and the copy embedded in Sh2SpecData.h
        # must be one spec (PLAN.md A5): compiles the .slaspec afresh and compares all three.
        add_executable(SaturnExplorerSlaFreshnessTests FrontEnd/tests/SlaFreshnessTests.cpp)
        target_include_directories(SaturnExplorerSlaFreshnessTests PRIVATE FrontEnd/src)
        target_compile_definitions(SaturnExplorerSlaFreshnessTests PRIVATE
            SE_SPEC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/third_party/ghidra-decompiler/processors/SuperH")
        add_dependencies(SaturnExplorerSlaFreshnessTests se-sleighc)
        add_test(NAME SaturnExplorerSlaFreshnessTests
                 COMMAND SaturnExplorerSlaFreshnessTests $<TARGET_FILE:se-sleighc> ${CMAKE_CURRENT_BINARY_DIR})

        # The engine end to end, with its language files materialised by SpecBundle exactly as
        # the app does it, plus SpecBundle's repair / foreign-hash / unwritable-dir rules (A5).
        add_executable(SaturnExplorerSh2DecompilerEngineTests
            FrontEnd/tests/Sh2DecompilerEngineTests.cpp
            FrontEnd/src/Decompiler/SpecBundle.cpp
            FrontEnd/src/Sha256.cpp
            FrontEnd/src/FileWrite.cpp)
        target_include_directories(SaturnExplorerSh2DecompilerEngineTests PRIVATE FrontEnd/src)
        find_package(Threads REQUIRED)   # the concurrent-repair case
        target_link_libraries(SaturnExplorerSh2DecompilerEngineTests PRIVATE
            SaturnExplorerGhidraDecomp Threads::Threads)
        add_test(NAME SaturnExplorerSh2DecompilerEngineTests
                 COMMAND SaturnExplorerSh2DecompilerEngineTests ${CMAKE_CURRENT_BINARY_DIR}/decompiler_engine_test)

        # se-regen-sla's header step must fail, keeping its output, when it cannot publish.
        add_test(NAME SaturnExplorerGenerateSpecDataFailureTests
                 COMMAND ${CMAKE_COMMAND}
                     -DGENERATOR=${CMAKE_CURRENT_SOURCE_DIR}/cmake/GenerateSpecData.cmake
                     -DSPEC_DIR=${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/third_party/ghidra-decompiler/processors/SuperH
                     -DWORK=${CMAKE_CURRENT_BINARY_DIR}/generate_spec_data_failure
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/tests/GenerateSpecDataFailure.cmake)

        # Step 2: the engine wrapper, snapshot, function finder and worker (PLAN.md Step 2).
        # Every test links the same production sources the frontends compile.
        set(SE_DECOMPILER_TEST_SOURCES
            ${SE_DECOMPILER_SOURCES}
            FrontEnd/src/Sha256.cpp
            FrontEnd/src/FileWrite.cpp
            FrontEnd/src/Debug/Sh2Disasm.cpp)
        foreach(name Sh2Decompiler DecompilerRunner Sh2Semantics Sh2Decode Sh2Generated)
            add_executable(SaturnExplorer${name}Tests FrontEnd/tests/${name}Tests.cpp ${SE_DECOMPILER_TEST_SOURCES})
            target_include_directories(SaturnExplorer${name}Tests PRIVATE FrontEnd/src FrontEnd/tests include)
            target_link_libraries(SaturnExplorer${name}Tests PRIVATE SaturnExplorerGhidraDecomp Threads::Threads)
            add_test(NAME SaturnExplorer${name}Tests
                     COMMAND SaturnExplorer${name}Tests ${CMAKE_CURRENT_BINARY_DIR}/decompiler_${name}_test)
        endforeach()

        # Area 5 round 3: the hardware width table -- every register, three widths, both directions, what
        # Mednafen's handler does -- printed and compared with the checked-in golden file, and its rules
        # table with the copy in HARDWARE_REGISTER_AUDIT.md. Pure: no engine linked. SE_UPDATE_GOLDEN=1
        # rewrites both (15_DECOMPILER_STEP5.md, "Area 5, round 3: the width table").
        add_executable(SaturnExplorerHardwareWidthTableTests
            FrontEnd/tests/HardwareWidthTableTests.cpp
            FrontEnd/src/Decompiler/SaturnHardwareMap.cpp)
        target_include_directories(SaturnExplorerHardwareWidthTableTests PRIVATE FrontEnd/src FrontEnd/tests)
        # A5-59: two cautions were cut off in the middle of a word by buffers a few characters short, which no test saw (they
        # match prefixes). The map's texts are built with a std::string now; gcc's -Wformat-truncation=2 makes a fixed buffer
        # that a text can overrun a build error again (the file compiled with it is clean, the round 7 file has three).
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            set_source_files_properties(FrontEnd/src/Decompiler/SaturnHardwareMap.cpp PROPERTIES COMPILE_OPTIONS "-Werror=format-truncation=2")
        endif()
        add_test(NAME SaturnExplorerHardwareWidthTableTests
                 COMMAND SaturnExplorerHardwareWidthTableTests
                     ${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/tests/HardwareWidthTable.golden.txt
                     ${CMAKE_CURRENT_SOURCE_DIR}/Docs/Decompiler/HARDWARE_REGISTER_AUDIT.md
                     ${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/tests/MednafenHandlerCases.txt)

        add_executable(SaturnExplorerCapturedInspectionMetadataTests
            FrontEnd/tests/CapturedInspectionMetadataTests.cpp ${SE_DECOMPILER_TEST_SOURCES})
        target_include_directories(SaturnExplorerCapturedInspectionMetadataTests PRIVATE FrontEnd/src FrontEnd/tests include)
        target_link_libraries(SaturnExplorerCapturedInspectionMetadataTests PRIVATE SaturnExplorerGhidraDecomp Threads::Threads)
        add_test(NAME SaturnExplorerCapturedInspectionMetadataTests COMMAND SaturnExplorerCapturedInspectionMetadataTests
                 ${CMAKE_CURRENT_BINARY_DIR}/captured_inspection_metadata_test)
        set_tests_properties(SaturnExplorerCapturedInspectionMetadataTests PROPERTIES TIMEOUT 60)

        # Area 6's oracle (REVIEW_PROGRAM.md): fault injection as a matrix -- allocation k failing for
        # every k, the cancel flag raised at every phase entry, allocation and millisecond, and the
        # runner's Stop / supersede / invalidate / budget / disable / destroy with the worker held at
        # every phase entry -- each cell in a child process. POSIX only (it forks). The default run is
        # a deterministic subset; SE_FAULT_FULL=1 runs the whole matrix (minutes in RelWithDebInfo,
        # much longer under the sanitizers; see 15_DECOMPILER_STEP5.md, "Area 6, oracle").
        if(UNIX)
            add_executable(SaturnExplorerDecompilerFaultTests
                FrontEnd/tests/DecompilerFaultTests.cpp ${SE_DECOMPILER_TEST_SOURCES})
            target_include_directories(SaturnExplorerDecompilerFaultTests PRIVATE FrontEnd/src FrontEnd/tests include)
            target_link_libraries(SaturnExplorerDecompilerFaultTests PRIVATE SaturnExplorerGhidraDecomp Threads::Threads)
            # The pins of the fault matrix check which function made the allocation they name (dladdr on a
            # backtrace), which needs the executable's functions in its dynamic symbol table (A6-12).
            if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
                target_link_options(SaturnExplorerDecompilerFaultTests PRIVATE -rdynamic)
            endif()
            add_test(NAME SaturnExplorerDecompilerFaultTests
                     COMMAND SaturnExplorerDecompilerFaultTests ${CMAKE_CURRENT_BINARY_DIR}/decompiler_fault_test)
            # The leak check of a child that leaves through _Exit is made by the test itself, which
            # needs LeakSanitizer on in a sanitizer build (it is harmless in any other).
            # SKIP_RETURN_CODE: where the matrix cannot run (it prints SKIPPED) ctest reports it skipped, not passed.
            set_tests_properties(SaturnExplorerDecompilerFaultTests PROPERTIES TIMEOUT ${SE_DECOMP_TIMEOUT_600}
                                 ENVIRONMENT "ASAN_OPTIONS=detect_leaks=1")
            se_skip_code_77(SaturnExplorerDecompilerFaultTests)
            # The default subset pins cells for each finding of the sweep (kPins in
            # DecompilerFaultTests.cpp; REVIEW_LEDGER.md, rows A6-1 .. A6-15), each with the name of the
            # function whose allocation it fails, so it fails again if one comes back or if a pin no
            # longer leads to its site. It was WILL_FAIL until patch 0023 and the host's stream and
            # pass-boundary fixes closed the first nine.
        endif()

        # Real game code from the spike's Yabause savestate, through the savestate driver.
        # Skips itself when the game data is not in the checkout.
        add_executable(SaturnExplorerSh2DecompilerFixtureTests
            FrontEnd/tests/Sh2DecompilerFixtureTests.cpp ${SE_DECOMPILER_TEST_SOURCES})
        target_include_directories(SaturnExplorerSh2DecompilerFixtureTests PRIVATE FrontEnd/src FrontEnd/tests include)
        target_link_libraries(SaturnExplorerSh2DecompilerFixtureTests PRIVATE
            SaturnExplorerGhidraDecomp SaturnExplorerSavestateDriver)
        target_compile_definitions(SaturnExplorerSh2DecompilerFixtureTests PRIVATE
            SE_YSS_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../SakuraTaisen2/Data/SaveFiles/SaveStates/Yabause/OhrimeMiniGame"
            SE_DECOMPILER_SPIKE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Docs/Decompiler/spike")
        add_test(NAME SaturnExplorerSh2DecompilerFixtureTests
                 COMMAND SaturnExplorerSh2DecompilerFixtureTests ${CMAKE_CURRENT_BINARY_DIR}/decompiler_fixture_test)
        # Without the game state it exits 77: ctest reports it skipped, not passed (A11-10).
        se_skip_code_77(SaturnExplorerSh2DecompilerFixtureTests)

        # The snapshot's A2 rules and the function finder are pure: no engine linked.
        foreach(name MemorySnapshot Sh2FunctionFinder)
            add_executable(SaturnExplorer${name}Tests FrontEnd/tests/${name}Tests.cpp
                FrontEnd/src/Decompiler/MemorySnapshot.cpp
                FrontEnd/src/Decompiler/Sh2FunctionFinder.cpp
                FrontEnd/src/Sh2Address.cpp
                FrontEnd/src/Sha256.cpp   # the BIOS image's content hash
                FrontEnd/src/FileWrite.cpp
                FrontEnd/src/Debug/Sh2Disasm.cpp)
            target_include_directories(SaturnExplorer${name}Tests PRIVATE FrontEnd/src FrontEnd/tests include)
            add_test(NAME SaturnExplorer${name}Tests
                     COMMAND SaturnExplorer${name}Tests ${CMAKE_CURRENT_BINARY_DIR}/decompiler_${name}_test)
        endforeach()

        # No hard millisecond gate (A7): a generous ceiling, and the tests print their timings.
        # The runner test decompiles the cancellation spike's large fixtures several times (A4).
        # The engine suite takes about 50 s on an idle 4-core machine, so 60 s timed it out
        # whenever anything else was building (A11-17); it shares the runner's ceiling.
        set_tests_properties(SaturnExplorerSlaFreshnessTests SaturnExplorerMemorySnapshotTests
                             SaturnExplorerSh2FunctionFinderTests SaturnExplorerSh2DecompilerFixtureTests
                             PROPERTIES TIMEOUT ${SE_DECOMP_TIMEOUT_60})
        # The decompiler suite grows with every round's pins and timed out at 60 s under load too (A11-19).
        set_tests_properties(SaturnExplorerSh2DecompilerEngineTests PROPERTIES TIMEOUT ${SE_DECOMP_TIMEOUT_120})
        # It and the generated suite each take about 170 s in a Linux Debug build and some 7x that in CI's Windows Debug build, which
        # passed their 1200 s Debug ceiling on 2026-11-17 (A3-214's walks and the round pins); 300 s (3000 s in Debug) stays a hang catch.
        set_tests_properties(SaturnExplorerSh2DecompilerTests PROPERTIES TIMEOUT ${SE_DECOMP_TIMEOUT_300})
        # The runner suite is one thread and about 70 s of CPU (69 s user, RelWithDebInfo, 2026-11-13, measured with the machine busy: the
        # run is CPU bound, so an idle machine is not much faster), so 120 s left it 1.7x and it timed out whenever several builds shared
        # four cores (A11-22). 300 s is about 4x: still only a hang catch.
        set_tests_properties(SaturnExplorerDecompilerRunnerTests PROPERTIES TIMEOUT ${SE_DECOMP_TIMEOUT_300})
        # Random SH-2 functions against the emulator's access trace (REVIEW_PROGRAM.md, Phase 0), in two
        # grammars: version 1, one function with loads, stores, branches, loops and polls; version 2, modules
        # of functions with a stack, calls with lent prototypes, tail calls, jump tables, shared exits and
        # data in code, checked for areas 3 and 4 as well (Step 5 record, "Areas 3 and 4, oracle"). The
        # default run is 300 seeds, odd ones version 1 and even ones version 2, in about 5 seconds;
        # SE_GENERATED_SEEDS=<n> runs a long one. It passes: the dropped reads it found (A5-1, A5-2, A4-1)
        # are fixed by patch 0018, and the version 2 grammar's A4-2 and A4-3 (REVIEW_LEDGER.md; about 1 in
        # 400 version 2 seeds) by patches 0021 and 0024, so a failure now is a regression or a new class.
        # Version 1 also has mac.l / mac.w, and its "dropped" check spends one ledger entry per access. The
        # nightly CI job runs 20000 seeds.
        set_tests_properties(SaturnExplorerSh2GeneratedTests PROPERTIES TIMEOUT ${SE_DECOMP_TIMEOUT_300})   # (see the decompiler suite's)
        # The printed-C differential (15_DECOMPILER_STEP5.md, "Area 2, round 3: ..."): register-only generated
        # functions, decompiled, their text compiled with the system C compiler and its return value compared with
        # the emulator's. The same executable, told by the environment to run only that. SE_GENERATED_SEEDS=<n>
        # makes it longer. Without a C compiler it exits 77 and ctest reports it skipped (never passed).
        # UNIX only (A12-38): the test compiles the printed text with the system C compiler (`cc`/`gcc`/`clang` on PATH),
        # which a plain MSVC machine does not have on PATH (no row asks for it there). It runs
        # on macOS (arm64 in the native job; Rosetta does not list it, see SE_ROSETTA_TESTS in saturn-explorer-verify.yml)
        # and in the Linux sanitizers job and the nightly.
        if(UNIX)
            add_test(NAME SaturnExplorerSh2PrintedCTests
                     COMMAND SaturnExplorerSh2GeneratedTests ${CMAKE_CURRENT_BINARY_DIR}/decompiler_PrintedC_test)
            set_tests_properties(SaturnExplorerSh2PrintedCTests PROPERTIES TIMEOUT ${SE_DECOMP_TIMEOUT_300}
                                 ENVIRONMENT "SE_GENERATED_PRINTEDC=only")
            se_skip_code_77(SaturnExplorerSh2PrintedCTests)
        endif()
        # Area 2's oracle: all 65,536 words decoded three ways, and every instruction form run against
        # a reference model transcribed from Mednafen (REVIEW_LEDGER.md rows A2-1 .. A2-8). The default
        # run is 2,000 cases per form; SE_DECODE_CASES=<n> runs more. It passes: A2-1 to A2-3 (SR),
        # A2-5 (the parse-tree cache) and A2-6, A2-7 (Sh2Disasm) are fixed. A2-4, the PC a slot reads
        # after a taken branch other than bra and bsr, is not: the oracle reports those cases as a known
        # limit and fails if the decompiler stops marking such a function unsupported.
        set_tests_properties(SaturnExplorerSh2DecodeTests PROPERTIES TIMEOUT ${SE_DECOMP_TIMEOUT_120})
    endif()
endif()

# Dear ImGui sources. Defined here rather than with the FrontEnd target because the
# headless panel interaction tests link the same core (no backend, no window).
set(SE_IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/third_party/imgui)
set(SE_IMGUI_CORE
    ${SE_IMGUI_DIR}/imgui.cpp
    ${SE_IMGUI_DIR}/imgui_draw.cpp
    ${SE_IMGUI_DIR}/imgui_tables.cpp
    ${SE_IMGUI_DIR}/imgui_widgets.cpp
    ${SE_IMGUI_DIR}/imgui_demo.cpp
)

if(BUILD_TESTING)
    add_executable(SaturnExplorerThemeTests
        FrontEnd/tests/ThemeTests.cpp FrontEnd/src/Theme.cpp FrontEnd/src/LogPanel.cpp FrontEnd/src/HwEventFormat.cpp
        FrontEnd/src/Settings.cpp FrontEnd/src/FileWrite.cpp ${SE_IMGUI_CORE})
    target_include_directories(SaturnExplorerThemeTests PRIVATE FrontEnd/src Integration/Common ${SE_IMGUI_DIR})
    add_test(NAME SaturnExplorerThemeTests COMMAND SaturnExplorerThemeTests)

    add_executable(SaturnExplorerVdp2Tests
        Core/tests/Vdp2CompositorTests.cpp
    )
    target_link_libraries(SaturnExplorerVdp2Tests PRIVATE SaturnExplorerCore)
    add_test(NAME SaturnExplorerVdp2Tests COMMAND SaturnExplorerVdp2Tests)
    add_executable(SaturnExplorerVdp1PreviewTests Core/tests/Vdp1PreviewTests.cpp)
    target_include_directories(SaturnExplorerVdp1PreviewTests PRIVATE Core/src Core/tests)
    target_link_libraries(SaturnExplorerVdp1PreviewTests PRIVATE SaturnExplorerCore)
    add_test(NAME SaturnExplorerVdp1PreviewTests COMMAND SaturnExplorerVdp1PreviewTests)

    # CRAM index wrapping: exact on the hardware sizes, and still correct on a partially
    # captured CRAM, where power-of-two masking is not modulo.
    add_executable(SaturnExplorerCramWrapTests
        Core/tests/CramWrapTests.cpp
    )
    target_link_libraries(SaturnExplorerCramWrapTests PRIVATE SaturnExplorerCore)
    # Core/src is PRIVATE to the Core library on purpose — the other Core tests go through the
    # public ABI. This one asserts on a decode helper the ABI has no direct route to, so it
    # needs the internal header; the include stays on this target rather than widening Core's.
    # (Which is also why the snapshot-validity tests that were once here live in
    # Vdp2CompositorTests: they are ABI-level, and belong on the target that has no such reach.)
    target_include_directories(SaturnExplorerCramWrapTests
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Core/src)
    add_test(NAME SaturnExplorerCramWrapTests COMMAND SaturnExplorerCramWrapTests)

    # Seam B's no-throw contract, exercised by replacing operator new so the core's
    # allocations fail while the harness's own still work.
    add_executable(SaturnExplorerAbiNoThrowTests
        Core/tests/AbiNoThrowTests.cpp
    )
    target_link_libraries(SaturnExplorerAbiNoThrowTests PRIVATE SaturnExplorerCore)
    target_include_directories(SaturnExplorerAbiNoThrowTests
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Core/tests)
    add_test(NAME SaturnExplorerAbiNoThrowTests COMMAND SaturnExplorerAbiNoThrowTests)

    # 3D View orientation — the exploded world view checked against the 2D composite.
    add_executable(SaturnExplorerGeometry3DTests
        Core/tests/Geometry3DTests.cpp
    )
    target_link_libraries(SaturnExplorerGeometry3DTests PRIVATE SaturnExplorerCore)
    add_test(NAME SaturnExplorerGeometry3DTests COMMAND SaturnExplorerGeometry3DTests)

    add_executable(SaturnExplorerVramMapTests
        Core/tests/VramMapTests.cpp
    )
    target_link_libraries(SaturnExplorerVramMapTests PRIVATE SaturnExplorerCore)
    add_test(NAME SaturnExplorerVramMapTests COMMAND SaturnExplorerVramMapTests)

    add_executable(SaturnExplorerTopBarTests
        FrontEnd/tests/TopBarTests.cpp
        FrontEnd/src/TopBar.cpp
        FrontEnd/src/NativeMenu.cpp
        FrontEnd/src/Launcher.cpp
        FrontEnd/src/Settings.cpp
        FrontEnd/src/FileWrite.cpp   # Settings::Save stages through WriteFileAtomically
        FrontEnd/src/DataSearch.cpp
        FrontEnd/src/DataSearchRunner.cpp
        FrontEnd/src/Prs.cpp
    )
    target_include_directories(SaturnExplorerTopBarTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    if(WIN32)
        target_compile_definitions(SaturnExplorerTopBarTests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    endif()
    add_test(NAME SaturnExplorerTopBarTests COMMAND SaturnExplorerTopBarTests)

    add_executable(SaturnExplorerConditionEvalTests
        FrontEnd/tests/ConditionEvalTests.cpp
        FrontEnd/src/Debug/ConditionEval.cpp
        FrontEnd/src/Debug/FormatString.cpp   # the tracepoint format strings share its name vocabulary
    )
    target_include_directories(SaturnExplorerConditionEvalTests PRIVATE FrontEnd/src)
    add_test(NAME SaturnExplorerConditionEvalTests COMMAND SaturnExplorerConditionEvalTests)

    # The byte-sequence scan behind the Memory panel's "find these bytes in RAM": a match
    # straddling the 64 KiB read chunk, overlapping occurrences, an unreadable region, the cap.
    add_executable(SaturnExplorerBytePatternSearchTests
        FrontEnd/tests/BytePatternSearchTests.cpp
        FrontEnd/src/Debug/BytePatternSearch.cpp
    )
    target_include_directories(SaturnExplorerBytePatternSearchTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerBytePatternSearchTests
             COMMAND SaturnExplorerBytePatternSearchTests)

    add_executable(SaturnExplorerMemorySearchTests
        FrontEnd/tests/MemorySearchTests.cpp
        FrontEnd/src/Debug/MemorySearch.cpp
        FrontEnd/src/Debug/WatchList.cpp
    )
    target_include_directories(SaturnExplorerMemorySearchTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerMemorySearchTests COMMAND SaturnExplorerMemorySearchTests)

    # Struct views' model: layout, the text format, Emit/Parse identity and field decode/encode.
    # Pure logic over byte buffers (no ImGui, no emulator); WriteDestText.h only needs the
    # IMemoryBackend interface header.
    add_executable(SaturnExplorerStructDefsTests
        FrontEnd/tests/StructDefsTests.cpp
        FrontEnd/src/Debug/StructDefs.cpp
    )
    target_include_directories(SaturnExplorerStructDefsTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerStructDefsTests COMMAND SaturnExplorerStructDefsTests)

    # Inline SH-2 assembler: pure text -> opcode, checked exhaustively against Sh2Disasm (linked here as
    # the oracle). No ImGui, no emulator.
    add_executable(SaturnExplorerSh2AsmTests
        FrontEnd/tests/Sh2AsmTests.cpp
        FrontEnd/src/Debug/Sh2Asm.cpp
        FrontEnd/src/Debug/Sh2Disasm.cpp
    )
    target_include_directories(SaturnExplorerSh2AsmTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerSh2AsmTests COMMAND SaturnExplorerSh2AsmTests)

    # The assembler's symbol lookup (function names, func_0x/bios_0x, the old sub_XXXXXX) and the default
    # name it shares with every panel (DefaultFunctionName.h, which folds through Sh2Address.cpp).
    add_executable(SaturnExplorerFunctionSymbolTests FrontEnd/tests/FunctionSymbolTests.cpp
        FrontEnd/src/Sh2Address.cpp
        FrontEnd/src/FileWrite.cpp)   # ListDirectory, for the formatter check
    target_include_directories(SaturnExplorerFunctionSymbolTests PRIVATE FrontEnd/src)
    target_compile_definitions(SaturnExplorerFunctionSymbolTests PRIVATE
        SE_FRONTEND_SRC="${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/src")   # the formatter check reads the sources
    add_test(NAME SaturnExplorerFunctionSymbolTests COMMAND SaturnExplorerFunctionSymbolTests)

    # Frame Memory Compare's snapshot + diff engine: pure logic over byte vectors, no ImGui.
    add_executable(SaturnExplorerMemoryCompareTests
        FrontEnd/tests/MemoryCompareTests.cpp
        FrontEnd/src/Debug/MemoryCompare.cpp
    )
    target_include_directories(SaturnExplorerMemoryCompareTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerMemoryCompareTests COMMAND SaturnExplorerMemoryCompareTests)

    # The worker that keeps a RAM scan off the UI thread: same results as the synchronous scan,
    # one scan at a time, and the sparse narrowing pass reads only the pages the hits are in.
    add_executable(SaturnExplorerMemorySearchRunnerTests
        FrontEnd/tests/MemorySearchRunnerTests.cpp
        FrontEnd/src/Debug/MemorySearch.cpp
        FrontEnd/src/Debug/MemorySearchRunner.cpp
        FrontEnd/src/Debug/WatchList.cpp
    )
    target_include_directories(SaturnExplorerMemorySearchRunnerTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    find_package(Threads REQUIRED)
    target_link_libraries(SaturnExplorerMemorySearchRunnerTests PRIVATE Threads::Threads)
    add_test(NAME SaturnExplorerMemorySearchRunnerTests COMMAND SaturnExplorerMemorySearchRunnerTests)

    # The PRS search's bounds (ROM-04): the candidate filter must not drop a real match, and the
    # per-file work budget must report a scan it cut short.
    # The search worker's lifecycle, which had no test while it was nine members of App:
    # one worker at a time, cancel-and-queue, result routing, and a clean shutdown.
    add_executable(SaturnExplorerDataSearchRunnerTests
        FrontEnd/tests/DataSearchRunnerTests.cpp
        FrontEnd/src/DataSearchRunner.cpp
        FrontEnd/src/DataSearch.cpp
        FrontEnd/src/Prs.cpp       # DataSearch's PRS path, which these tests use to be slow
    )
    target_include_directories(SaturnExplorerDataSearchRunnerTests PRIVATE FrontEnd/src)
    find_package(Threads REQUIRED)   # the runner owns a std::thread
    target_link_libraries(SaturnExplorerDataSearchRunnerTests PRIVATE Threads::Threads)
    add_test(NAME SaturnExplorerDataSearchRunnerTests
             COMMAND SaturnExplorerDataSearchRunnerTests)

    add_executable(SaturnExplorerPrsSearchTests
        FrontEnd/tests/PrsSearchTests.cpp
        FrontEnd/src/DataSearch.cpp
        FrontEnd/src/Prs.cpp
    )
    target_include_directories(SaturnExplorerPrsSearchTests PRIVATE FrontEnd/src)
    add_test(NAME SaturnExplorerPrsSearchTests COMMAND SaturnExplorerPrsSearchTests)

    # The data-search directory walk: symlink cycles and the depth cap. Creates real
    # symlinks, so POSIX only -- the Windows walk uses the reparse-point attribute and
    # would need its own harness.
    if(NOT WIN32)
        add_executable(SaturnExplorerDataSearchWalkTests
            FrontEnd/tests/DataSearchWalkTests.cpp
            FrontEnd/src/DataSearch.cpp
            FrontEnd/src/Prs.cpp)
        target_include_directories(SaturnExplorerDataSearchWalkTests
            PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
        add_test(NAME SaturnExplorerDataSearchWalkTests
                 COMMAND SaturnExplorerDataSearchWalkTests)
    endif()

    add_executable(SaturnExplorerExpressionResolverTests
        FrontEnd/tests/ExpressionResolverTests.cpp
        FrontEnd/src/Debug/WatchList.cpp
    )
    target_include_directories(SaturnExplorerExpressionResolverTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerExpressionResolverTests COMMAND SaturnExplorerExpressionResolverTests)

    add_executable(SaturnExplorerAccessLogTests
        FrontEnd/tests/AccessLogTests.cpp
        FrontEnd/src/Debug/AccessLog.cpp
    )
    target_include_directories(SaturnExplorerAccessLogTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerAccessLogTests COMMAND SaturnExplorerAccessLogTests)

    add_executable(SaturnExplorerExecutionActionsTests
        FrontEnd/tests/ExecutionActionsTests.cpp
        FrontEnd/src/Debug/ExecutionActions.cpp
    )
    target_include_directories(SaturnExplorerExecutionActionsTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerExecutionActionsTests COMMAND SaturnExplorerExecutionActionsTests)

    add_executable(SaturnExplorerStepHaltMachineTests
        FrontEnd/tests/StepHaltMachineTests.cpp
        FrontEnd/src/Debug/StepHaltMachine.cpp
    )
    target_include_directories(SaturnExplorerStepHaltMachineTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerStepHaltMachineTests COMMAND SaturnExplorerStepHaltMachineTests)

    add_executable(SaturnExplorerBreakpointManagerTests
        FrontEnd/tests/BreakpointManagerTests.cpp
        FrontEnd/src/Debug/BreakpointManager.cpp
    )
    target_include_directories(SaturnExplorerBreakpointManagerTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerBreakpointManagerTests COMMAND SaturnExplorerBreakpointManagerTests)

    add_executable(SaturnExplorerFunctionExportTests
        FrontEnd/tests/FunctionExportTests.cpp
        FrontEnd/src/Debug/FunctionExport.cpp
        FrontEnd/src/Sh2Address.cpp
        FrontEnd/src/Debug/Sh2Disasm.cpp
    )
    target_include_directories(SaturnExplorerFunctionExportTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerFunctionExportTests COMMAND SaturnExplorerFunctionExportTests)

    add_executable(SaturnExplorerFunctionNamesTests
        FrontEnd/tests/FunctionNamesTests.cpp
        FrontEnd/src/Debug/CallStack.cpp
        FrontEnd/src/Sh2Address.cpp
        FrontEnd/src/FileWrite.cpp   # FunctionNames::Save stages through WriteFileAtomically
    )
    target_include_directories(SaturnExplorerFunctionNamesTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerFunctionNamesTests COMMAND SaturnExplorerFunctionNamesTests)

    # FileLock and the settings save on it, with no fork or namespace: the Windows branch (LockFileEx, GetLastError reasons,
    # FlushFileBuffers) gets an automated test here; the Area9Round3..7 tests that need POSIX stay Linux only (A12-19).
    add_executable(SaturnExplorerFileLockTests
        FrontEnd/tests/FileLockTests.cpp
        FrontEnd/src/Debug/CallStack.cpp
        FrontEnd/src/Sh2Address.cpp
        FrontEnd/src/Settings.cpp
        FrontEnd/src/FileWrite.cpp
    )
    target_include_directories(SaturnExplorerFileLockTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(SaturnExplorerFileLockTests PRIVATE Threads::Threads)
    add_test(NAME SaturnExplorerFileLockTests COMMAND SaturnExplorerFileLockTests)
    set_tests_properties(SaturnExplorerFileLockTests PROPERTIES TIMEOUT 60)

    # Area 9 round 3 (review): the stores' save, the address word, the capped read; pins of the findings A9-31 and later. Linux only.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(SaturnExplorerArea9Round3Tests
            FrontEnd/tests/Area9Round3Tests.cpp
            FrontEnd/src/Debug/CallStack.cpp
            FrontEnd/src/Sh2Address.cpp
            FrontEnd/src/Settings.cpp
            FrontEnd/src/FileWrite.cpp
        )
        target_include_directories(SaturnExplorerArea9Round3Tests
            PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_link_libraries(SaturnExplorerArea9Round3Tests PRIVATE Threads::Threads)
        add_test(NAME SaturnExplorerArea9Round3Tests COMMAND SaturnExplorerArea9Round3Tests)
    endif()

    # What the heuristic call-stack reconstruction claims to know: a bsr encodes the callee's
    # entry point, a jsr through a register does not, and a return address is not one.
    add_executable(SaturnExplorerCallStackHeuristicTests
        FrontEnd/tests/CallStackHeuristicTests.cpp
        FrontEnd/src/Debug/CallStack.cpp
        FrontEnd/src/Sh2Address.cpp
        FrontEnd/src/FileWrite.cpp   # FunctionNames::Save stages through WriteFileAtomically
    )
    target_include_directories(SaturnExplorerCallStackHeuristicTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerCallStackHeuristicTests
             COMMAND SaturnExplorerCallStackHeuristicTests)

    add_executable(SaturnExplorerM68kDisasmTests
        FrontEnd/tests/M68kDisasmTests.cpp
        FrontEnd/src/Debug/M68kDisasm.cpp
    )
    target_include_directories(SaturnExplorerM68kDisasmTests PRIVATE FrontEnd/src)
    add_test(NAME SaturnExplorerM68kDisasmTests COMMAND SaturnExplorerM68kDisasmTests)

    add_executable(SaturnExplorerIsoFsTests
        FrontEnd/tests/IsoFsTests.cpp
        FrontEnd/src/Disc/IsoFs.cpp
    )
    target_include_directories(SaturnExplorerIsoFsTests PRIVATE FrontEnd/src)
    add_test(NAME SaturnExplorerIsoFsTests COMMAND SaturnExplorerIsoFsTests)

    # ISO builder — round-trips a built image back through the reader (DiscImage + IsoParse).
    add_executable(SaturnExplorerIsoBuilderTests
        FrontEnd/tests/IsoBuilderTests.cpp
        FrontEnd/src/Disc/IsoBuilder.cpp
        FrontEnd/src/Disc/DiscImage.cpp
        FrontEnd/src/Disc/IsoFs.cpp
    )
    target_include_directories(SaturnExplorerIsoBuilderTests PRIVATE FrontEnd/src)
    add_test(NAME SaturnExplorerIsoBuilderTests COMMAND SaturnExplorerIsoBuilderTests)

    # MODE1/2352 raw-sector encoder (EDC/ECC).
    add_executable(SaturnExplorerCdSectorTests
        FrontEnd/tests/CdSectorTests.cpp
        FrontEnd/src/Disc/CdSector.cpp
    )
    target_include_directories(SaturnExplorerCdSectorTests PRIVATE FrontEnd/src)
    add_test(NAME SaturnExplorerCdSectorTests COMMAND SaturnExplorerCdSectorTests)

    # .cue parser + per-track byte ranges.
    add_executable(SaturnExplorerCueSheetTests
        FrontEnd/tests/CueSheetTests.cpp
        FrontEnd/src/Disc/CueSheet.cpp
    )
    target_include_directories(SaturnExplorerCueSheetTests PRIVATE FrontEnd/src)
    add_test(NAME SaturnExplorerCueSheetTests COMMAND SaturnExplorerCueSheetTests)

    # Build Disc Image — end-to-end BIN/CUE + ISO, read back through DiscImage + IsoParse.
    add_executable(SaturnExplorerDiscBuilderTests
        FrontEnd/tests/DiscBuilderTests.cpp
        FrontEnd/src/Disc/DiscBuilder.cpp
        FrontEnd/src/Disc/IsoBuilder.cpp
        FrontEnd/src/Disc/CdSector.cpp
        FrontEnd/src/Disc/CueSheet.cpp
        FrontEnd/src/Disc/DiscImage.cpp
        FrontEnd/src/Disc/IsoFs.cpp
        FrontEnd/src/FileWrite.cpp
    )
    target_include_directories(SaturnExplorerDiscBuilderTests PRIVATE FrontEnd/src)
    add_test(NAME SaturnExplorerDiscBuilderTests COMMAND SaturnExplorerDiscBuilderTests)

    # Savestate delta codec (XOR + zero-run RLE) — the v16 rewind stream primitives. Header-
    # only; the test just needs the Integration/Common include path.
    add_executable(SaturnExplorerSeStateCodecTests
        Core/tests/SeStateCodecTests.cpp
    )
    target_include_directories(SaturnExplorerSeStateCodecTests
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
    add_test(NAME SaturnExplorerSeStateCodecTests COMMAND SaturnExplorerSeStateCodecTests)

    # ControllerPanel logic that needs no window (macro playback vs. deletion, live key map).
    add_executable(SaturnExplorerControllerPanelTests
        FrontEnd/tests/ControllerPanelTests.cpp
        FrontEnd/src/ControllerPanel.cpp
        FrontEnd/src/Settings.cpp
        FrontEnd/src/FileWrite.cpp   # Settings::Save stages through WriteFileAtomically
        ${SE_IMGUI_CORE}
    )
    target_include_directories(SaturnExplorerControllerPanelTests
        PRIVATE FrontEnd/src FrontEnd/tests Integration/Common ${SE_IMGUI_DIR})
    add_test(NAME SaturnExplorerControllerPanelTests COMMAND SaturnExplorerControllerPanelTests)

    # Panel interaction — ImGui hit testing driven headlessly (no backend or window).
    # Guards the row/cell click behaviour the panels depend on; see PanelWidgets.h.
    add_executable(SaturnExplorerPanelInteractionTests
        FrontEnd/tests/PanelInteractionTests.cpp
        FrontEnd/src/Sh2Address.cpp   # the Rename dialog's reserved-name check folds mirrors
        FrontEnd/src/Settings.cpp
        FrontEnd/src/FileWrite.cpp   # Settings::Save stages through WriteFileAtomically      # the Call Stack split height's persistence
        ${SE_IMGUI_CORE}
    )
    target_include_directories(SaturnExplorerPanelInteractionTests
        PRIVATE FrontEnd/src FrontEnd/tests ${SE_IMGUI_DIR})
    add_test(NAME SaturnExplorerPanelInteractionTests
             COMMAND SaturnExplorerPanelInteractionTests)

    # The Log panel's detail pane opens when a row is selected (A12-26), driven headlessly.
    add_executable(SaturnExplorerLogPanelTests
        FrontEnd/tests/LogPanelTests.cpp
        FrontEnd/src/LogPanel.cpp
        FrontEnd/src/HwEventFormat.cpp
        FrontEnd/src/Settings.cpp
        FrontEnd/src/FileWrite.cpp   # Settings::Save stages through WriteFileAtomically
        ${SE_IMGUI_CORE}
    )
    target_include_directories(SaturnExplorerLogPanelTests
        PRIVATE FrontEnd/src FrontEnd/tests Integration/Common ${SE_IMGUI_DIR})
    add_test(NAME SaturnExplorerLogPanelTests COMMAND SaturnExplorerLogPanelTests)
    set_tests_properties(SaturnExplorerLogPanelTests PROPERTIES TIMEOUT 120)

    # Hardware event text: one golden message per kind, the name tables, the fallback for a kind
    # this build does not know. Pure (no ImGui, no driver).
    add_executable(SaturnExplorerHwEventFormatTests
        FrontEnd/tests/HwEventFormatTests.cpp
        FrontEnd/src/HwEventFormat.cpp
    )
    target_include_directories(SaturnExplorerHwEventFormatTests
        PRIVATE FrontEnd/src Integration/Common)
    add_test(NAME SaturnExplorerHwEventFormatTests COMMAND SaturnExplorerHwEventFormatTests)

    # Profiler: the model's arithmetic (frame shares, bus totals, history window, hot functions,
    # memory-pool occupancy) with no emulator and no UI, then the panel drawn headlessly.
    add_executable(SaturnExplorerProfilerModelTests
        FrontEnd/tests/ProfilerModelTests.cpp
        FrontEnd/src/Debug/ProfilerModel.cpp
    )
    target_include_directories(SaturnExplorerProfilerModelTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
    add_test(NAME SaturnExplorerProfilerModelTests COMMAND SaturnExplorerProfilerModelTests)

    # The F4 / F5 / F8 counters as the model presents them (unclamped command work, idle-based 68000
    # share, bus buckets that are no device).
    add_executable(SaturnExplorerProfilerHookModelTests
        FrontEnd/tests/ProfilerHookModelTests.cpp
        FrontEnd/src/Debug/ProfilerModel.cpp
    )
    target_include_directories(SaturnExplorerProfilerHookModelTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
    add_test(NAME SaturnExplorerProfilerHookModelTests COMMAND SaturnExplorerProfilerHookModelTests)

    # Which function a Profiler raw-PC range is proven to belong to: every halfword reached by flow
    # from a declared entry, a cache per (CPU, range), and a per-frame bound on the proofs run.
    add_executable(SaturnExplorerRawPcFolderTests
        FrontEnd/tests/RawPcFolderTests.cpp
        FrontEnd/src/Debug/RawPcFolder.cpp
        FrontEnd/src/Sh2Address.cpp   # FunctionFamily: distances between mirrors
    )
    target_include_directories(SaturnExplorerRawPcFolderTests PRIVATE FrontEnd/src)
    add_test(NAME SaturnExplorerRawPcFolderTests COMMAND SaturnExplorerRawPcFolderTests)

    add_executable(SaturnExplorerProfilerPanelTests
        FrontEnd/tests/ProfilerPanelTests.cpp
        FrontEnd/src/ProfilerPanel.cpp
        FrontEnd/src/Theme.cpp             # the selected row's outline is the app's selection colour
        FrontEnd/src/Sh2Address.cpp
        FrontEnd/src/Debug/CallStack.cpp   # the rows are named by FunctionNames, as App names them
        FrontEnd/src/FileWrite.cpp
        FrontEnd/src/Debug/ProfilerModel.cpp
        ${SE_IMGUI_CORE}
    )
    target_include_directories(SaturnExplorerProfilerPanelTests
        PRIVATE FrontEnd/src FrontEnd/tests ${SE_IMGUI_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
    add_test(NAME SaturnExplorerProfilerPanelTests COMMAND SaturnExplorerProfilerPanelTests)
    set_tests_properties(SaturnExplorerProfilerPanelTests PROPERTIES TIMEOUT 120)

    # The Memory panel -- the real panel under the app's real theme and font, against a mock
    # backend: typed digits, edit-box fit, row-height/scroll agreement, and click gating.
    add_executable(SaturnExplorerHexEditorPanelTests
        FrontEnd/tests/HexEditorPanelTests.cpp
        FrontEnd/src/HexEditorPanel.cpp
        FrontEnd/src/Theme.cpp
        FrontEnd/src/Debug/BytePatternSearch.cpp
        FrontEnd/src/Debug/MemorySearch.cpp
        FrontEnd/src/Debug/WatchList.cpp      # WatchTypeSize, used by MemorySearch
        FrontEnd/src/Debug/ShiftJis.cpp
        ${SE_IMGUI_CORE}
    )
    target_include_directories(SaturnExplorerHexEditorPanelTests
        PRIVATE FrontEnd/src FrontEnd/tests ${SE_IMGUI_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerHexEditorPanelTests
             COMMAND SaturnExplorerHexEditorPanelTests)

    # The Watch panel's row menu ("View as Struct..." hand-off to the Structs panel).
    add_executable(SaturnExplorerWatchPanelTests
        FrontEnd/tests/WatchPanelTests.cpp
        FrontEnd/src/WatchPanel.cpp
        FrontEnd/src/Debug/WatchList.cpp
        FrontEnd/src/Debug/BreakpointManager.cpp
        FrontEnd/src/FileWrite.cpp
        FrontEnd/src/Theme.cpp
        ${SE_IMGUI_CORE}
    )
    target_include_directories(SaturnExplorerWatchPanelTests
        PRIVATE FrontEnd/src FrontEnd/tests ${SE_IMGUI_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerWatchPanelTests COMMAND SaturnExplorerWatchPanelTests)

    # The Structs panel -- the real panel under the app's theme and font against a mock backend:
    # clicks reaching edit boxes, the write path, pointer follow, clipped array reads, persistence.
    add_executable(SaturnExplorerStructPanelTests
        FrontEnd/tests/StructPanelTests.cpp
        FrontEnd/src/StructPanel.cpp
        FrontEnd/src/Debug/StructDefs.cpp
        FrontEnd/src/Debug/WatchList.cpp
        FrontEnd/src/Debug/BreakpointManager.cpp
        FrontEnd/src/FileWrite.cpp
        FrontEnd/src/Theme.cpp
        ${SE_IMGUI_CORE}
    )
    target_include_directories(SaturnExplorerStructPanelTests
        PRIVATE FrontEnd/src FrontEnd/tests ${SE_IMGUI_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerStructPanelTests COMMAND SaturnExplorerStructPanelTests)
    set_tests_properties(SaturnExplorerStructPanelTests PROPERTIES TIMEOUT 120)

    # A layout saved before a window existed: the new window docks beside its neighbour instead of floating.
    add_executable(SaturnExplorerLayoutAdoptionTests
        FrontEnd/tests/LayoutAdoptionTests.cpp
        ${SE_IMGUI_CORE}
    )
    target_include_directories(SaturnExplorerLayoutAdoptionTests
        PRIVATE FrontEnd/src FrontEnd/tests ${SE_IMGUI_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerLayoutAdoptionTests COMMAND SaturnExplorerLayoutAdoptionTests)

    # The SH-2 Pseudocode panel (PLAN.md Step 3) -- the real panel, the real engine and runner, and
    # the real Memory panel typing into a mock backend: navigation, CPU retention, the install rule,
    # stale retention and the A1 refresh policy.
    if(SE_ENABLE_DECOMPILER)
        add_executable(SaturnExplorerDecompilerPanelTests
            FrontEnd/tests/DecompilerPanelTests.cpp
            FrontEnd/src/DecompilerPanel.cpp
            FrontEnd/src/Debug/FunctionExport.cpp
            FrontEnd/src/Sh2Address.cpp
            FrontEnd/src/Debug/CallStack.cpp   # FunctionNames, for the one-name-everywhere check
            FrontEnd/src/Debug/CapturedValueInspection.cpp
            FrontEnd/src/HexEditorPanel.cpp
            FrontEnd/src/Theme.cpp
            FrontEnd/src/Debug/BytePatternSearch.cpp
            FrontEnd/src/Debug/MemorySearch.cpp
            FrontEnd/src/Debug/WatchList.cpp
            FrontEnd/src/Debug/ShiftJis.cpp
            ${SE_DECOMPILER_TEST_SOURCES}
            ${SE_IMGUI_CORE}
        )
        target_include_directories(SaturnExplorerDecompilerPanelTests
            PRIVATE FrontEnd/src FrontEnd/tests ${SE_IMGUI_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_link_libraries(SaturnExplorerDecompilerPanelTests PRIVATE SaturnExplorerGhidraDecomp Threads::Threads)
        # The guide quotes the line tooltip (A7-1); the test reads it to keep the two the same.
        target_compile_definitions(SaturnExplorerDecompilerPanelTests PRIVATE
            SE_DECOMPILER_GUIDE="${CMAKE_CURRENT_SOURCE_DIR}/Docs/DECOMPILER_GUIDE.md")
        add_test(NAME SaturnExplorerDecompilerPanelTests
                 COMMAND SaturnExplorerDecompilerPanelTests ${CMAKE_CURRENT_BINARY_DIR}/decompiler_panel_test)
        set_tests_properties(SaturnExplorerDecompilerPanelTests PROPERTIES TIMEOUT ${SE_DECOMP_TIMEOUT_60})

        # Area 1 of the review program (REVIEW_PROGRAM.md): random sequences of edit, scrub, Refresh,
        # reconnect, source replacement and prototype change against the real panel, runner and
        # engine, checked against a from-scratch recomputation. A fixed set of seeds by default;
        # SE_MODEL_SEEDS=<n> runs a long one, SE_MODEL_SEED=<k> replays one with every step printed.
        add_executable(SaturnExplorerDecompilerModelTests
            FrontEnd/tests/DecompilerModelTests.cpp
            FrontEnd/src/DecompilerPanel.cpp
            FrontEnd/src/Debug/FunctionExport.cpp
            FrontEnd/src/Sh2Address.cpp
            FrontEnd/src/Debug/CapturedValueInspection.cpp
            FrontEnd/src/Theme.cpp
            ${SE_DECOMPILER_TEST_SOURCES}
            ${SE_IMGUI_CORE}
        )
        target_include_directories(SaturnExplorerDecompilerModelTests
            PRIVATE FrontEnd/src FrontEnd/tests ${SE_IMGUI_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_link_libraries(SaturnExplorerDecompilerModelTests PRIVATE SaturnExplorerGhidraDecomp Threads::Threads)
        add_test(NAME SaturnExplorerDecompilerModelTests
                 COMMAND SaturnExplorerDecompilerModelTests ${CMAKE_CURRENT_BINARY_DIR}/decompiler_model_test)
        # The default run ends with the shrunk sequences of the findings it has fixed (kPinned:
        # REVIEW_LEDGER.md A1-1, A1-2 and A1-3, the runner's too-large memo and the entry box after
        # Stop), kept as regression pins. A finding the model makes later that is not yet fixed goes
        # in kPinned with WILL_FAIL TRUE here, so ctest stays green until the fix lands and goes red
        # the day it does -- the signal to remove WILL_FAIL and keep the line.
        set_tests_properties(SaturnExplorerDecompilerModelTests PROPERTIES TIMEOUT ${SE_DECOMP_TIMEOUT_120})

        # Area 8 of the review program: the trust indicators. The area 1 rig (it includes DecompilerModelTests.cpp, which
        # brings no main of its own here) run through outcome mixes -- truncated, unsupported, too large, unavailable,
        # unimplemented, failed, stopped, disabled -- with a reference model of what the badge, its tooltip, the dimming and the
        # amber and red lines must say (DecompilerTrustModel.h) held to what the panel drew (DrawnText.h reads the glyphs back).
        # SE_TRUST_STEPS=<n> runs n steps per mix, SE_TRUST_MIX=<k> one mix, SE_TRUST_SEED=<k> one sequence printed.
        add_executable(SaturnExplorerDecompilerTrustTests
            FrontEnd/tests/DecompilerTrustTests.cpp
            FrontEnd/src/DecompilerPanel.cpp
            FrontEnd/src/Debug/FunctionExport.cpp
            FrontEnd/src/Sh2Address.cpp
            FrontEnd/src/Debug/CapturedValueInspection.cpp
            FrontEnd/src/Theme.cpp
            ${SE_DECOMPILER_TEST_SOURCES}
            ${SE_IMGUI_CORE}
        )
        target_include_directories(SaturnExplorerDecompilerTrustTests
            PRIVATE FrontEnd/src FrontEnd/tests ${SE_IMGUI_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_link_libraries(SaturnExplorerDecompilerTrustTests PRIVATE SaturnExplorerGhidraDecomp Threads::Threads)
        # The model's phrases are the guide's: the test reads the guide and fails if one is not in it.
        target_compile_definitions(SaturnExplorerDecompilerTrustTests PRIVATE
            SE_DECOMPILER_GUIDE="${CMAKE_CURRENT_SOURCE_DIR}/Docs/DECOMPILER_GUIDE.md")
        add_test(NAME SaturnExplorerDecompilerTrustTests
                 COMMAND SaturnExplorerDecompilerTrustTests ${CMAKE_CURRENT_BINARY_DIR}/decompiler_trust_test)
        # About 30 s of CPU, 60 s of wall clock with the machine busy (2026-11-13): the 300 s ceiling is 5x that of a loaded run (A11-22).
        set_tests_properties(SaturnExplorerDecompilerTrustTests PROPERTIES TIMEOUT ${SE_DECOMP_TIMEOUT_300})

        # Area 9 of the review program: every loader the decompiler's path depends on (savestates and dumps, the BIOS
        # image, settings.ini, the function-name, symbol and bounds files, the volatile list, the language files)
        # fed truncated, oversized, bit-flipped and malformed input, two instances at once, and links. No engine
        # linked, so the whole target builds under the sanitizers cheaply. A fixed, seeded run by default;
        # SE_LOADFUZZ_CASES, _SEED, _FROM, _ONLY, _CASE, _PROCS and _ROUNDS make a long one (see the file's header).
        # Linux only: the harness uses glibc's malloc_usable_size (<malloc.h>), <dirent.h>, fork and rlimits, which
        # macOS and MSVC do not have, so building it elsewhere breaks a plain `cmake --build` of the whole project.
        # The Linux sanitizer job is where it runs.
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            add_executable(SaturnExplorerLoaderFuzzTests
                FrontEnd/tests/LoaderFuzzTests.cpp
                FrontEnd/src/Settings.cpp
                FrontEnd/src/FileWrite.cpp
                FrontEnd/src/Sha256.cpp
                FrontEnd/src/Sh2Address.cpp
                FrontEnd/src/Debug/CallStack.cpp
                FrontEnd/src/Debug/MemoryBackend.cpp
                FrontEnd/src/Debug/Sh2Asm.cpp
                FrontEnd/src/Debug/Sh2Disasm.cpp
                FrontEnd/src/Decompiler/MemorySnapshot.cpp
                FrontEnd/src/Decompiler/BiosImageFile.cpp
                FrontEnd/src/Decompiler/AddressRanges.cpp
                FrontEnd/src/Decompiler/Sh2FunctionFinder.cpp
                FrontEnd/src/Decompiler/SpecBundle.cpp
                FrontEnd/src/AssemblyPanel.cpp       # the notes file (LoadComments / SaveComments)
                FrontEnd/src/Debug/FunctionExport.cpp
                FrontEnd/src/Sh2Operands.cpp
                FrontEnd/src/WatchPanel.cpp
                FrontEnd/src/Debug/BreakpointManager.cpp
                FrontEnd/src/Debug/ExecutionActions.cpp
                FrontEnd/src/Debug/WatchList.cpp
                ${SE_IMGUI_CORE})
            target_include_directories(SaturnExplorerLoaderFuzzTests PRIVATE FrontEnd/src FrontEnd/tests include ${SE_IMGUI_DIR}
                ${CMAKE_CURRENT_SOURCE_DIR}/Drivers/Savestate/src)
            target_link_libraries(SaturnExplorerLoaderFuzzTests PRIVATE SaturnExplorerSavestateDriver SaturnExplorerCore)
            add_test(NAME SaturnExplorerLoaderFuzzTests
                     COMMAND SaturnExplorerLoaderFuzzTests ${CMAKE_CURRENT_BINARY_DIR}/loader_fuzz_test)
            set_tests_properties(SaturnExplorerLoaderFuzzTests PROPERTIES TIMEOUT ${SE_DECOMP_TIMEOUT_120})

            # Area 9 round 4 (review): pins of A9-40 and later (the prose address words, the lock's refusal text and wait), and
            # regression guards for the settings merge, the staging cleanup, blank names and a link loop. Linux only.
            add_executable(SaturnExplorerArea9Round4Tests
                FrontEnd/tests/Area9Round4Tests.cpp
                FrontEnd/src/Settings.cpp
                FrontEnd/src/FileWrite.cpp
                FrontEnd/src/Sh2Address.cpp
                FrontEnd/src/Debug/CallStack.cpp
                FrontEnd/src/Debug/MemoryBackend.cpp
                FrontEnd/src/Debug/Sh2Disasm.cpp
                FrontEnd/src/Decompiler/MemorySnapshot.cpp
                FrontEnd/src/Decompiler/AddressRanges.cpp
                FrontEnd/src/Decompiler/Sh2FunctionFinder.cpp
                FrontEnd/src/Sha256.cpp)
            target_include_directories(SaturnExplorerArea9Round4Tests PRIVATE FrontEnd/src include
                ${CMAKE_CURRENT_SOURCE_DIR}/Drivers/Savestate/src)
            target_link_libraries(SaturnExplorerArea9Round4Tests PRIVATE SaturnExplorerSavestateDriver SaturnExplorerCore)
            add_test(NAME SaturnExplorerArea9Round4Tests COMMAND SaturnExplorerArea9Round4Tests)

            # Area 9 round 5 (review): pins of A9-45 and later (a remark that opens with a number, a save refused at exit after the
            # lock's bounded wait, the lock's texts, no flush before the rename), and guards for a full disk mid-write, paths with
            # spaces and Unicode, files at the read cap. Linux only.
            add_executable(SaturnExplorerArea9Round5Tests
                FrontEnd/tests/Area9Round5Tests.cpp
                FrontEnd/src/Settings.cpp
                FrontEnd/src/FileWrite.cpp
                FrontEnd/src/Sh2Address.cpp
                FrontEnd/src/Debug/CallStack.cpp
                FrontEnd/src/Debug/MemoryBackend.cpp
                FrontEnd/src/Debug/Sh2Disasm.cpp
                FrontEnd/src/Decompiler/MemorySnapshot.cpp
                FrontEnd/src/Decompiler/AddressRanges.cpp
                FrontEnd/src/Decompiler/Sh2FunctionFinder.cpp
                FrontEnd/src/Decompiler/SpecBundle.cpp
                FrontEnd/src/Sha256.cpp)
            target_include_directories(SaturnExplorerArea9Round5Tests PRIVATE FrontEnd/src include
                ${CMAKE_CURRENT_SOURCE_DIR}/Drivers/Savestate/src)
            target_link_libraries(SaturnExplorerArea9Round5Tests PRIVATE SaturnExplorerSavestateDriver SaturnExplorerCore ${CMAKE_DL_LIBS})
            add_test(NAME SaturnExplorerArea9Round5Tests COMMAND SaturnExplorerArea9Round5Tests)
            # A11-16: the real ENOSPC case (a 64 KiB tmpfs mounted in a private user namespace, or SE_A9R5_FULLDIR). Exit 77 = skipped;
            # the CI sets SE_A9R5_FULLDIR_REQUIRED=1 so the case cannot be skipped there.
            add_test(NAME SaturnExplorerArea9Round5FullDisk COMMAND SaturnExplorerArea9Round5Tests --real-full-disk)
            set_tests_properties(SaturnExplorerArea9Round5FullDisk PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)

            # Area 9 round 6 (review): the sync before the rename (order, refused syncs, cost), an older version's unpadded names file,
            # the residual number-led remarks, the exit wait and the frame's no-wait settings try. Linux only.
            add_executable(SaturnExplorerArea9Round6Tests
                FrontEnd/tests/Area9Round6Tests.cpp
                FrontEnd/src/Settings.cpp
                FrontEnd/src/FileWrite.cpp
                FrontEnd/src/Sh2Address.cpp
                FrontEnd/src/Debug/CallStack.cpp
                FrontEnd/src/Debug/MemoryBackend.cpp
                FrontEnd/src/Debug/Sh2Disasm.cpp
                FrontEnd/src/Decompiler/MemorySnapshot.cpp
                FrontEnd/src/Decompiler/AddressRanges.cpp
                FrontEnd/src/Decompiler/Sh2FunctionFinder.cpp
                FrontEnd/src/Sha256.cpp)
            target_include_directories(SaturnExplorerArea9Round6Tests PRIVATE FrontEnd/src include
                ${CMAKE_CURRENT_SOURCE_DIR}/Drivers/Savestate/src)
            target_link_libraries(SaturnExplorerArea9Round6Tests PRIVATE SaturnExplorerSavestateDriver SaturnExplorerCore ${CMAKE_DL_LIBS})
            add_test(NAME SaturnExplorerArea9Round6Tests COMMAND SaturnExplorerArea9Round6Tests)

            # Area 9 round 7 (review): the shared exit deadline, the frame try's stall, the refusal texts. Linux only.
            add_executable(SaturnExplorerArea9Round7Tests
                FrontEnd/tests/Area9Round7Tests.cpp
                FrontEnd/src/Settings.cpp
                FrontEnd/src/FileWrite.cpp
                FrontEnd/src/Sh2Address.cpp
                FrontEnd/src/Debug/CallStack.cpp
                FrontEnd/src/Debug/MemoryBackend.cpp
                FrontEnd/src/Debug/Sh2Disasm.cpp
                FrontEnd/src/Decompiler/MemorySnapshot.cpp
                FrontEnd/src/Decompiler/AddressRanges.cpp
                FrontEnd/src/Decompiler/Sh2FunctionFinder.cpp
                FrontEnd/src/Sha256.cpp)
            target_include_directories(SaturnExplorerArea9Round7Tests PRIVATE FrontEnd/src include
                ${CMAKE_CURRENT_SOURCE_DIR}/Drivers/Savestate/src)
            target_link_libraries(SaturnExplorerArea9Round7Tests PRIVATE SaturnExplorerSavestateDriver SaturnExplorerCore ${CMAKE_DL_LIBS})
            add_test(NAME SaturnExplorerArea9Round7Tests COMMAND SaturnExplorerArea9Round7Tests)
        endif()
    endif()

    # Frame identity in the scrub view: what a refresh shows as the ring evicts, and which frame edits
    # belong to (per frame: see FrameEditsTests). Pure logic against a ring that evicts like FrameRecorder's.
    add_executable(SaturnExplorerScrubStateTests
        FrontEnd/tests/ScrubStateTests.cpp
    )
    target_include_directories(SaturnExplorerScrubStateTests PRIVATE FrontEnd/src
        ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
    add_test(NAME SaturnExplorerScrubStateTests COMMAND SaturnExplorerScrubStateTests)

    # Per-frame memory edits on recorded frames: kept with their frame, dropped only when it leaves the
    # recording, never inherited by a frame number a rewind reuses.
    add_executable(SaturnExplorerFrameEditsTests FrontEnd/tests/FrameEditsTests.cpp)
    target_include_directories(SaturnExplorerFrameEditsTests PRIVATE FrontEnd/src
        ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
    add_test(NAME SaturnExplorerFrameEditsTests COMMAND SaturnExplorerFrameEditsTests)

    # What the scrub slider's label and handle show across Play / Play From Here / eviction.
    add_executable(SaturnExplorerScrubBarTests FrontEnd/tests/ScrubBarTests.cpp)
    target_include_directories(SaturnExplorerScrubBarTests PRIVATE FrontEnd/src)
    add_test(NAME SaturnExplorerScrubBarTests COMMAND SaturnExplorerScrubBarTests)

    # Which context a debugger / transport command acts on while scrubbed, and whether it ends the scrub.
    add_executable(SaturnExplorerDebuggerControlTests FrontEnd/tests/DebuggerControlTests.cpp)
    target_include_directories(SaturnExplorerDebuggerControlTests PRIVATE FrontEnd/src)
    add_test(NAME SaturnExplorerDebuggerControlTests COMMAND SaturnExplorerDebuggerControlTests)

    # The compare markers' session / timeline-epoch rules, exact frame lookup, and the slider
    # geometry they are drawn with (checked against ImGui's own SliderBehavior).
    add_executable(SaturnExplorerCompareMarkersTests
        FrontEnd/tests/CompareMarkersTests.cpp
        ${SE_IMGUI_CORE}
    )
    target_include_directories(SaturnExplorerCompareMarkersTests
        PRIVATE FrontEnd/src FrontEnd/tests ${SE_IMGUI_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerCompareMarkersTests COMMAND SaturnExplorerCompareMarkersTests)

    # The Memory Compare panel -- the real panel under the app's theme and font, over hand-built
    # snapshots: region and byte selection, GoTo, address parsing, the action capability table.
    add_executable(SaturnExplorerMemoryComparePanelTests
        FrontEnd/tests/MemoryComparePanelTests.cpp
        FrontEnd/src/MemoryComparePanel.cpp
        FrontEnd/src/Debug/MemoryCompare.cpp
        FrontEnd/src/Theme.cpp
        ${SE_IMGUI_CORE}
    )
    target_include_directories(SaturnExplorerMemoryComparePanelTests
        PRIVATE FrontEnd/src FrontEnd/tests ${SE_IMGUI_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerMemoryComparePanelTests COMMAND SaturnExplorerMemoryComparePanelTests)

    # The SH-2 Assembly panel itself -- links the real panel (an unoptimized C++14 build catches an
    # ODR-use of a class-static constant) and pins that its virtual list's row height does not
    # change while a comment is being edited, which would shift every jump.
    add_executable(SaturnExplorerAssemblyPanelTests
        FrontEnd/tests/AssemblyPanelTests.cpp
        FrontEnd/src/AssemblyPanel.cpp
        FrontEnd/src/Debug/FunctionExport.cpp
        FrontEnd/src/Sh2Address.cpp
        FrontEnd/src/FileWrite.cpp   # AssemblyPanel::SaveComments stages through WriteFileAtomically
        FrontEnd/src/Sh2Operands.cpp
        FrontEnd/src/WatchPanel.cpp
        FrontEnd/src/Debug/Sh2Asm.cpp   # in-place assembly editing
        FrontEnd/src/Debug/Sh2Disasm.cpp
        FrontEnd/src/Debug/BreakpointManager.cpp
        FrontEnd/src/Debug/ExecutionActions.cpp
        FrontEnd/src/Debug/WatchList.cpp
        FrontEnd/src/Debug/MemoryBackend.cpp
        ${SE_IMGUI_CORE}
    )
    target_include_directories(SaturnExplorerAssemblyPanelTests
        PRIVATE FrontEnd/src FrontEnd/tests Core/tests ${SE_IMGUI_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(SaturnExplorerAssemblyPanelTests PRIVATE SaturnExplorerCore)
    add_test(NAME SaturnExplorerAssemblyPanelTests COMMAND SaturnExplorerAssemblyPanelTests)

    # ContextBackend over a real core context: read-only enforced at write time, driver refusals
    # surfaced as unwritten bytes, and SourceId moving with the data behind an address.
    add_executable(SaturnExplorerMemoryBackendTests
        FrontEnd/tests/MemoryBackendTests.cpp
        FrontEnd/src/Debug/MemoryBackend.cpp
        FrontEnd/src/Debug/Sh2Asm.cpp       # the assembled-write test assembles through the real assembler
        FrontEnd/src/Debug/Sh2Disasm.cpp
    )
    target_include_directories(SaturnExplorerMemoryBackendTests PRIVATE
        FrontEnd/src Core/tests ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(SaturnExplorerMemoryBackendTests PRIVATE SaturnExplorerCore)
    add_test(NAME SaturnExplorerMemoryBackendTests COMMAND SaturnExplorerMemoryBackendTests)

    # The Assembly panel's decode window, including its lead-in: it must stay inside the region
    # it is in, at both ends, or the single whole-window read is rejected and every line of a
    # perfectly readable window shows "????". Header-only, so nothing to link.
    add_executable(SaturnExplorerAsmCodeWindowTests
        FrontEnd/tests/AsmCodeWindowTests.cpp
    )
    target_include_directories(SaturnExplorerAsmCodeWindowTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerAsmCodeWindowTests
             COMMAND SaturnExplorerAsmCodeWindowTests)

    # The Assembly panel's scroll rule, driven headlessly: a jump to an address that is not the
    # PC (a Call Stack frame, a branch target, Back) has to scroll, and land the target on the
    # first visible line. Keyed off the PC row, those jumps never moved the view at all.
    add_executable(SaturnExplorerAsmScrollTargetTests
        FrontEnd/tests/AsmScrollTargetTests.cpp
        ${SE_IMGUI_CORE}
    )
    target_include_directories(SaturnExplorerAsmScrollTargetTests
        PRIVATE FrontEnd/src FrontEnd/tests ${SE_IMGUI_DIR})
    add_test(NAME SaturnExplorerAsmScrollTargetTests
             COMMAND SaturnExplorerAsmScrollTargetTests)

    # SH-2 operand hover — the Assembly panel's operand cell, driven headlessly. Pins that
    # every operand is its own hover target (see FrontEnd/src/Sh2Operands.h).
    add_executable(SaturnExplorerSh2OperandHoverTests
        FrontEnd/tests/Sh2OperandHoverTests.cpp
        FrontEnd/src/Sh2Operands.cpp
        FrontEnd/src/Debug/Sh2Disasm.cpp
        ${SE_IMGUI_CORE}
    )
    target_include_directories(SaturnExplorerSh2OperandHoverTests
        PRIVATE FrontEnd/src FrontEnd/tests ${SE_IMGUI_DIR}
                ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerSh2OperandHoverTests
             COMMAND SaturnExplorerSh2OperandHoverTests)

    # Settings > Diff...: the argument template, and the folders of raw region files the external
    # diff tool is handed.
    add_executable(SaturnExplorerDiffToolTests
        FrontEnd/tests/DiffToolTests.cpp
        FrontEnd/src/DiffTool.cpp
        FrontEnd/src/FileWrite.cpp
        FrontEnd/src/Debug/MemoryCompare.cpp
    )
    target_include_directories(SaturnExplorerDiffToolTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerDiffToolTests COMMAND SaturnExplorerDiffToolTests)
    # 0.1 s on Linux. A hang on Windows (A12-27) must end in two minutes, not at ctest's 1500 s default.
    set_tests_properties(SaturnExplorerDiffToolTests PROPERTIES TIMEOUT 120)

    # A12-25: a non-ASCII path through FileWrite, ReadFileCapped and the savestate driver (the wide-call plumbing on Windows,
    # the UTF-8 converters everywhere).
    add_executable(SaturnExplorerUtf8PathTests
        FrontEnd/tests/Utf8PathTests.cpp
        FrontEnd/src/FileWrite.cpp
    )
    target_include_directories(SaturnExplorerUtf8PathTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(SaturnExplorerUtf8PathTests PRIVATE SaturnExplorerSavestateDriver)
    add_test(NAME SaturnExplorerUtf8PathTests COMMAND SaturnExplorerUtf8PathTests)
    set_tests_properties(SaturnExplorerUtf8PathTests PROPERTIES TIMEOUT 120)

    # LaunchTool's launcher on macOS/Linux: arguments reach the program literally, and a launch that
    # failed is reported as one. Needs fork/exec, so POSIX only.
    if(NOT WIN32 AND NOT EMSCRIPTEN)
        add_executable(SaturnExplorerPosixSpawnTests
            FrontEnd/tests/PosixSpawnTests.cpp
            FrontEnd/src/PosixSpawn.cpp
        )
        target_include_directories(SaturnExplorerPosixSpawnTests PRIVATE FrontEnd/src)
        find_package(Threads REQUIRED)   # StopChild hands a stuck child to a reaper thread
        target_link_libraries(SaturnExplorerPosixSpawnTests PRIVATE Threads::Threads)
        add_test(NAME SaturnExplorerPosixSpawnTests COMMAND SaturnExplorerPosixSpawnTests)
    endif()

    # A whole launch with a relative ROM (argument builder + AbsolutePath + the real spawn): the emulator
    # starts in its own folder, so the ROM it is handed must already be absolute -- including POSIX names
    # that look like Windows paths.
    if(NOT WIN32 AND NOT EMSCRIPTEN)
        add_executable(SaturnExplorerLaunchPathTests
            FrontEnd/tests/LaunchPathTests.cpp
            FrontEnd/src/Launcher.cpp
            FrontEnd/src/PosixSpawn.cpp
            FrontEnd/src/Settings.cpp
            FrontEnd/src/FileWrite.cpp
            FrontEnd/src/DataSearch.cpp
            FrontEnd/src/DataSearchRunner.cpp
            FrontEnd/src/Prs.cpp
        )
        target_include_directories(SaturnExplorerLaunchPathTests PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
        find_package(Threads REQUIRED)
        target_link_libraries(SaturnExplorerLaunchPathTests PRIVATE Threads::Threads)
        add_test(NAME SaturnExplorerLaunchPathTests COMMAND SaturnExplorerLaunchPathTests)
    endif()

    # The emulators the Emulator menu and Launch Settings offer (Mednafen only), and that a settings file from when
    # Yabause was offered still loads. Portable: no spawning, no POSIX calls.
    if(NOT EMSCRIPTEN)
        add_executable(SaturnExplorerLauncherEmulatorsTests
            FrontEnd/tests/LauncherEmulatorsTests.cpp
            FrontEnd/src/Launcher.cpp
            FrontEnd/src/Settings.cpp
            FrontEnd/src/FileWrite.cpp
            FrontEnd/src/DataSearch.cpp
            FrontEnd/src/DataSearchRunner.cpp
            FrontEnd/src/Prs.cpp
        )
        if(NOT WIN32)
            target_sources(SaturnExplorerLauncherEmulatorsTests PRIVATE FrontEnd/src/PosixSpawn.cpp)
        endif()
        target_include_directories(SaturnExplorerLauncherEmulatorsTests PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
        find_package(Threads REQUIRED)
        target_link_libraries(SaturnExplorerLauncherEmulatorsTests PRIVATE Threads::Threads)
        add_test(NAME SaturnExplorerLauncherEmulatorsTests COMMAND SaturnExplorerLauncherEmulatorsTests)
    endif()

    # Settings::Save is all-or-nothing and reports a failed write (POSIX paths: it uses chmod and /dev/full).
    if(NOT WIN32 AND NOT EMSCRIPTEN)
        add_executable(SaturnExplorerSettingsTests
            FrontEnd/tests/SettingsTests.cpp
            FrontEnd/src/Settings.cpp
            FrontEnd/src/FileWrite.cpp
        )
        target_include_directories(SaturnExplorerSettingsTests PRIVATE FrontEnd/src)
        add_test(NAME SaturnExplorerSettingsTests COMMAND SaturnExplorerSettingsTests)
    endif()

    # Data > Dump SH-2: the text the command writes -- columns, user notes over generated ones,
    # block-boundary-independent decoding, unavailable regions skipped.
    add_executable(SaturnExplorerSh2DumpTests
        FrontEnd/tests/Sh2DumpTests.cpp
        FrontEnd/src/Sh2Dump.cpp
        FrontEnd/src/Sh2Operands.cpp
        FrontEnd/src/Debug/Sh2Disasm.cpp
        ${SE_IMGUI_CORE}
    )
    target_include_directories(SaturnExplorerSh2DumpTests
        PRIVATE FrontEnd/src FrontEnd/tests ${SE_IMGUI_DIR}
                ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerSh2DumpTests COMMAND SaturnExplorerSh2DumpTests)

    # Save-state slots: keyframe/delta reconstruction + the slot file format.
    add_executable(SaturnExplorerSavestateSlotsTests
        FrontEnd/tests/SavestateSlotsTests.cpp
        FrontEnd/src/SavestateSlots.cpp
        FrontEnd/src/Settings.cpp
        FrontEnd/src/FileWrite.cpp   # Settings::Save stages through WriteFileAtomically
    )
    target_include_directories(SaturnExplorerSavestateSlotsTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
    add_test(NAME SaturnExplorerSavestateSlotsTests COMMAND SaturnExplorerSavestateSlotsTests)

    # FrameRecorder rewind machinery — attach/reconstruct/truncate/evict of per-frame
    # savestate blocks. Drives Capture() against a trivial context (needs the Core lib), so
    # it also uses threads (the recorder's compression worker).
    add_executable(SaturnExplorerFrameRecorderTests
        FrontEnd/tests/FrameRecorderTests.cpp
        FrontEnd/src/FrameRecorder.cpp
        FrontEnd/src/FrameLz.cpp
    )
    target_include_directories(SaturnExplorerFrameRecorderTests PRIVATE
        FrontEnd/src
        Core/tests                       # FakeVdpSource.h, the shared Seam A mock
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
    target_link_libraries(SaturnExplorerFrameRecorderTests PRIVATE SaturnExplorerCore)
    find_package(Threads REQUIRED)
    target_link_libraries(SaturnExplorerFrameRecorderTests PRIVATE Threads::Threads)
    add_test(NAME SaturnExplorerFrameRecorderTests COMMAND SaturnExplorerFrameRecorderTests)

    # SCSP frame mixer — the attenuation/pan laws and the voice summing behind Play Frame.
    add_executable(SaturnExplorerScspMixTests
        FrontEnd/tests/ScspMixTests.cpp
        FrontEnd/src/ScspMix.cpp
    )
    target_include_directories(SaturnExplorerScspMixTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerScspMixTests COMMAND SaturnExplorerScspMixTests)

    # SH-2 register metadata + the SR flag decode behind the Registers panel's SH-2 tab.
    add_executable(SaturnExplorerSh2RegInfoTests
        FrontEnd/tests/Sh2RegInfoTests.cpp
    )
    target_include_directories(SaturnExplorerSh2RegInfoTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerSh2RegInfoTests COMMAND SaturnExplorerSh2RegInfoTests)

    # PatchLibrary — known-locations model, project I/O, and Python patch-script emission.
    # The e2e leg runs the emitted script with python3 when available (skips gracefully if not).
    add_executable(SaturnExplorerPatchLibraryTests
        FrontEnd/tests/PatchLibraryTests.cpp
        FrontEnd/src/PatchLibrary.cpp
    )
    target_include_directories(SaturnExplorerPatchLibraryTests PRIVATE FrontEnd/src)
    add_test(NAME SaturnExplorerPatchLibraryTests COMMAND SaturnExplorerPatchLibraryTests)

    # Per-layer viewers: the isolated layer render, the tile map/tileset extraction, and
    # the export artifacts (tileset BMP, tile-index CSV, per-sprite images). Links the core
    # against a synthetic VDP2 snapshot -- no renderer, no window.
    # The write/close/publish layer every save and export ends in. Uses /dev/full for the
    # close-time failure, which is the one fault that needs no mock.
    # Shared SHA-256 (FrontEnd/src/Sha256.cpp): known answers and streaming-equals-one-shot.
    add_executable(SaturnExplorerSha256Tests
        FrontEnd/tests/Sha256Tests.cpp
        FrontEnd/src/Sha256.cpp
    )
    target_include_directories(SaturnExplorerSha256Tests PRIVATE FrontEnd/src)
    add_test(NAME SaturnExplorerSha256Tests COMMAND SaturnExplorerSha256Tests)

    # The "Check for Updates" verdict from a canned /releases/latest reply: tag extraction, version
    # ordering and each outcome. No network, no platform (IPlatform is header-only).
    add_executable(SaturnExplorerUpdateCheckerTests
        FrontEnd/tests/UpdateCheckerTests.cpp
        FrontEnd/src/UpdateChecker.cpp
    )
    target_include_directories(SaturnExplorerUpdateCheckerTests PRIVATE FrontEnd/src ${SE_IMGUI_DIR})   # IPlatform.h names ImGui types
    find_package(Threads REQUIRED)   # UpdateChecker runs its request on a worker thread
    target_link_libraries(SaturnExplorerUpdateCheckerTests PRIVATE Threads::Threads)
    add_test(NAME SaturnExplorerUpdateCheckerTests COMMAND SaturnExplorerUpdateCheckerTests)
    # The strict JSON reader/writer behind the AI investigation formats: duplicate keys, exact
    # 64-bit integers and the size limits (FrontEnd/third_party/nlohmann-json/VENDOR.md says why
    # the tokenizer is nlohmann/json).
    add_executable(SaturnExplorerJsonTests
        FrontEnd/tests/JsonTests.cpp
        FrontEnd/src/AIInvestigation/JsonReader.cpp
        FrontEnd/src/AIInvestigation/JsonWriter.cpp
    )
    target_include_directories(SaturnExplorerJsonTests
        PRIVATE FrontEnd/src ${SE_NLOHMANN_JSON_DIR})
    add_test(NAME SaturnExplorerJsonTests COMMAND SaturnExplorerJsonTests)

    # AI investigation contracts (FrontEnd/src/AIInvestigation, Docs/AIInvestigation/PLAN.md §5):
    # encodings, then CanonicalTarget against the shared A2 rule.
    add_executable(SaturnExplorerAIEncodingTests
        FrontEnd/tests/AIEncodingTests.cpp
        FrontEnd/src/AIInvestigation/Encoding.cpp
    )
    target_include_directories(SaturnExplorerAIEncodingTests PRIVATE FrontEnd/src)
    add_test(NAME SaturnExplorerAIEncodingTests COMMAND SaturnExplorerAIEncodingTests)

    add_executable(SaturnExplorerCanonicalTargetTests
        FrontEnd/tests/CanonicalTargetTests.cpp
        FrontEnd/src/AIInvestigation/CanonicalTarget.cpp
        FrontEnd/src/AIInvestigation/Encoding.cpp
        FrontEnd/src/AIInvestigation/JsonReader.cpp
        FrontEnd/src/AIInvestigation/JsonWriter.cpp
        FrontEnd/src/Debug/MemoryCompare.cpp
        FrontEnd/src/Sh2Address.cpp
    )
    target_include_directories(SaturnExplorerCanonicalTargetTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include ${SE_NLOHMANN_JSON_DIR})
    if(SE_ENABLE_DECOMPILER)
        # Also check the decompiler's own spelling of the A2 rule is the shared function.
        target_sources(SaturnExplorerCanonicalTargetTests PRIVATE
            FrontEnd/src/Decompiler/MemorySnapshot.cpp FrontEnd/src/Sha256.cpp)
        target_compile_definitions(SaturnExplorerCanonicalTargetTests PRIVATE SE_TEST_WITH_DECOMPILER)
    endif()
    add_test(NAME SaturnExplorerCanonicalTargetTests COMMAND SaturnExplorerCanonicalTargetTests)

    add_executable(SaturnExplorerWriteIntervalTests
        FrontEnd/tests/WriteIntervalTests.cpp
        FrontEnd/src/AIInvestigation/WriteInterval.cpp
    )
    target_include_directories(SaturnExplorerWriteIntervalTests PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME SaturnExplorerWriteIntervalTests COMMAND SaturnExplorerWriteIntervalTests)

    add_executable(SaturnExplorerSourceKeyTests
        FrontEnd/tests/SourceKeyTests.cpp
        ${SE_AI_CORE_SOURCES}
    )
    target_include_directories(SaturnExplorerSourceKeyTests
        PRIVATE FrontEnd/src ${CMAKE_CURRENT_SOURCE_DIR}/include ${SE_NLOHMANN_JSON_DIR})
    add_test(NAME SaturnExplorerSourceKeyTests COMMAND SaturnExplorerSourceKeyTests)

    # The response validator links NO application model (no WatchList, BreakpointManager, FunctionNames,
    # ...): that it builds and passes without them is part of "no side effects".
    add_executable(SaturnExplorerResponseValidatorTests
        FrontEnd/tests/ResponseValidatorTests.cpp
        ${SE_AI_CORE_SOURCES}
    )
    target_include_directories(SaturnExplorerResponseValidatorTests
        PRIVATE FrontEnd/src FrontEnd/tests ${CMAKE_CURRENT_SOURCE_DIR}/include ${SE_NLOHMANN_JSON_DIR})
    add_test(NAME SaturnExplorerResponseValidatorTests COMMAND SaturnExplorerResponseValidatorTests)

    # The registry against the existing models: signatures at compile time, behaviour at run time. Also
    # checks the generated reference files in Docs/AIInvestigation/Generated against the registry.
    add_executable(SaturnExplorerActionRegistryTests
        FrontEnd/tests/ActionRegistryTests.cpp
        ${SE_AI_CORE_SOURCES}
        FrontEnd/src/Debug/BreakpointManager.cpp
        FrontEnd/src/Debug/CallStack.cpp
        FrontEnd/src/Sh2Address.cpp
        FrontEnd/src/FileWrite.cpp   # FunctionNames::Save stages through WriteFileAtomically
        FrontEnd/src/Debug/ExecutionActions.cpp
        FrontEnd/src/Debug/WatchList.cpp
    )
    target_include_directories(SaturnExplorerActionRegistryTests
        PRIVATE FrontEnd/src FrontEnd/tests ${CMAKE_CURRENT_SOURCE_DIR}/include ${SE_NLOHMANN_JSON_DIR}
                ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
    add_test(NAME SaturnExplorerActionRegistryTests
             COMMAND SaturnExplorerActionRegistryTests ${CMAKE_CURRENT_SOURCE_DIR}/Docs/AIInvestigation/Generated)

    add_executable(SaturnExplorerPackageManifestTests
        FrontEnd/tests/PackageManifestTests.cpp
        ${SE_AI_CORE_SOURCES}
    )
    target_include_directories(SaturnExplorerPackageManifestTests
        PRIVATE FrontEnd/src FrontEnd/tests ${CMAKE_CURRENT_SOURCE_DIR}/include ${SE_NLOHMANN_JSON_DIR})
    add_test(NAME SaturnExplorerPackageManifestTests COMMAND SaturnExplorerPackageManifestTests)

    # Captures -> manifest -> response -> validation -> preview, with the existing models under observation.
    add_executable(SaturnExplorerAIInvestigationEndToEndTests
        FrontEnd/tests/AIInvestigationEndToEndTests.cpp
        ${SE_AI_CORE_SOURCES}
        FrontEnd/src/Debug/BreakpointManager.cpp
        FrontEnd/src/Debug/CallStack.cpp
        FrontEnd/src/Sh2Address.cpp
        FrontEnd/src/FileWrite.cpp   # FunctionNames::Save stages through WriteFileAtomically
        FrontEnd/src/Debug/ExecutionActions.cpp
        FrontEnd/src/Debug/WatchList.cpp
    )
    target_include_directories(SaturnExplorerAIInvestigationEndToEndTests
        PRIVATE FrontEnd/src FrontEnd/tests ${CMAKE_CURRENT_SOURCE_DIR}/include ${SE_NLOHMANN_JSON_DIR})
    add_test(NAME SaturnExplorerAIInvestigationEndToEndTests COMMAND SaturnExplorerAIInvestigationEndToEndTests)

    # Static rules for FrontEnd/src/AIInvestigation: no AI, no network, no ImGui or platform, no file I/O,
    # C++14, in both build systems, and not yet called from the application. POSIX hosts only (it walks the
    # source tree).
    if(NOT WIN32 AND NOT EMSCRIPTEN)
        add_executable(SaturnExplorerAIInvestigationLintTests FrontEnd/tests/AIInvestigationLintTests.cpp)
        add_test(NAME SaturnExplorerAIInvestigationLintTests
                 COMMAND SaturnExplorerAIInvestigationLintTests ${CMAKE_CURRENT_SOURCE_DIR})
    endif()

    add_executable(SaturnExplorerFileWriteTests
        FrontEnd/tests/FileWriteTests.cpp
        FrontEnd/src/FileWrite.cpp
    )
    target_include_directories(SaturnExplorerFileWriteTests PRIVATE FrontEnd/src)
    add_test(NAME SaturnExplorerFileWriteTests COMMAND SaturnExplorerFileWriteTests)

    add_executable(SaturnExplorerLayerExportTests
        FrontEnd/tests/LayerExportTests.cpp
        FrontEnd/src/LayerExport.cpp
        FrontEnd/src/FileWrite.cpp
        FrontEnd/src/BinaryWriter.cpp
        FrontEnd/src/Settings.cpp
    )
    target_include_directories(SaturnExplorerLayerExportTests
        PRIVATE FrontEnd/src Core/tests ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(SaturnExplorerLayerExportTests PRIVATE SaturnExplorerCore)
    add_test(NAME SaturnExplorerLayerExportTests COMMAND SaturnExplorerLayerExportTests)

    # Per-layer viewer panels: window registration and the Tile Grid toggle, driven
    # headlessly through ImGui (no backend or window) -- see FrontEnd/tests/ImGuiHarness.h.
    add_executable(SaturnExplorerLayerPanelTests
        FrontEnd/tests/LayerPanelTests.cpp
        FrontEnd/src/LayerPanels.cpp
        FrontEnd/src/LayerExport.cpp
        FrontEnd/src/FileWrite.cpp
        FrontEnd/src/BinaryWriter.cpp
        FrontEnd/src/Settings.cpp
        ${SE_IMGUI_CORE}
    )
    target_include_directories(SaturnExplorerLayerPanelTests
        PRIVATE FrontEnd/src FrontEnd/tests Core/tests ${SE_IMGUI_DIR}
                ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(SaturnExplorerLayerPanelTests PRIVATE SaturnExplorerCore)
    add_test(NAME SaturnExplorerLayerPanelTests COMMAND SaturnExplorerLayerPanelTests)

    # Feature-tour demo engine — the .sedemo parser + the beat sequencer (both pure).
    add_executable(SaturnExplorerDemoScriptTests
        FrontEnd/tests/DemoScriptTests.cpp
        FrontEnd/src/Demo/DemoScript.cpp
        FrontEnd/src/Demo/DemoPlayer.cpp
    )
    target_include_directories(SaturnExplorerDemoScriptTests PRIVATE FrontEnd/src)
    add_test(NAME SaturnExplorerDemoScriptTests COMMAND SaturnExplorerDemoScriptTests)

    # Shadow call stack — the emulator-side recording model (the Mednafen glue's flow
    # tracker driving se_export's per-CPU stack), run against a synthetic instruction
    # stream. The glue compiles to a stub without SE_MEDNAFEN_WIRED, so this needs no
    # emulator; the test includes the glue source directly (it has no header) and links
    # the real se_export. Both are C, hence the extra language.
    enable_language(C)
    add_executable(SaturnExplorerShadowCallStackTests
        Integration/tests/ShadowCallStackTests.c
        Integration/Common/se_export.c
    )
    target_include_directories(SaturnExplorerShadowCallStackTests
        PRIVATE Integration/Common Integration/Mednafen)
    target_link_libraries(SaturnExplorerShadowCallStackTests PRIVATE Threads::Threads)
    add_test(NAME SaturnExplorerShadowCallStackTests COMMAND SaturnExplorerShadowCallStackTests)

    # The profiler's frame-lifecycle contract (F2 + F6: slave on-time integrated over its power edges,
    # the latched attribution mode, a last interval charged exactly) and function ownership (F9: a
    # function is charged only while ownership is known; the positive oracle), on the same footing:
    # the real glue accounting and the real shadow stack, a clock the test controls, no emulator.
    add_executable(SaturnExplorerProfilerLifecycleTests
        Integration/tests/ProfilerLifecycleTests.c
        Integration/Common/se_export.c
    )
    target_include_directories(SaturnExplorerProfilerLifecycleTests
        PRIVATE Integration/Common Integration/Mednafen)
    target_link_libraries(SaturnExplorerProfilerLifecycleTests PRIVATE Threads::Threads)
    add_test(NAME SaturnExplorerProfilerLifecycleTests COMMAND SaturnExplorerProfilerLifecycleTests)

    # The hardware event log's glue: the enable mask, the kind -> source mapping, the per-source frame cap and
    # its SUPPRESSED record, the DMAC edge shadow and the resets, with the sink replaced by a capture.
    add_executable(SaturnExplorerHwEventGlueTests
        Integration/tests/HwEventGlueTests.c
        Integration/Common/se_export.c
    )
    target_include_directories(SaturnExplorerHwEventGlueTests
        PRIVATE Integration/Common Integration/Mednafen)
    target_link_libraries(SaturnExplorerHwEventGlueTests PRIVATE Threads::Threads)
    add_test(NAME SaturnExplorerHwEventGlueTests COMMAND SaturnExplorerHwEventGlueTests)

    # The hardware event record is one 32-byte layout in C and C++ (SeHwEvents.h).
    add_executable(SaturnExplorerHwEventsHeaderTests
        Integration/tests/HwEventsHeaderTests.c
        Integration/tests/HwEventsHeaderCxx.cpp
    )
    target_include_directories(SaturnExplorerHwEventsHeaderTests PRIVATE Integration/Common)
    add_test(NAME SaturnExplorerHwEventsHeaderTests COMMAND SaturnExplorerHwEventsHeaderTests)

    # The timeline profiler's recorder and wire layouts: the capture state machine and the bounded builder
    # with the test as both server and emulate thread, every offset pinned in C and compiled as C++14.
    add_executable(SaturnExplorerTimelineRecorderTests
        Integration/tests/TimelineRecorderTests.c
        Integration/tests/TimelineHeaderCxx.cpp
        Integration/Mednafen/se_timeline_capture.c
    )
    target_include_directories(SaturnExplorerTimelineRecorderTests
        PRIVATE Integration/Common Integration/Mednafen)
    add_test(NAME SaturnExplorerTimelineRecorderTests COMMAND SaturnExplorerTimelineRecorderTests)

    # F7: the per-frame function table's Other, per CPU and by cause (not admitted / evicted), with the
    # real glue table and end-of-frame code and the publication replaced by a capture.
    add_executable(SaturnExplorerProfilerOtherTests
        Integration/tests/ProfilerOtherTests.c
        Integration/Common/se_export.c
    )
    target_include_directories(SaturnExplorerProfilerOtherTests
        PRIVATE Integration/Common Integration/Mednafen)
    target_link_libraries(SaturnExplorerProfilerOtherTests PRIVATE Threads::Threads)
    add_test(NAME SaturnExplorerProfilerOtherTests COMMAND SaturnExplorerProfilerOtherTests)
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_FOUND)
        # Release packaging, offline: the MSYS2 library manifest against canned pacman output, the rule that a
        # shipped copyleft library needs a findable source, credential scrubbing, and (macOS) @rpath bundling.
        add_test(NAME SaturnExplorerPackageRelease
                 COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tests/check_package_release.py)
        # The release version baked into the app for the update check (cmake/GenerateBuildInfo.cmake), per way it can arise.
        add_test(NAME SaturnExplorerBuildInfo
                 COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tests/check_build_info.py
                         ${CMAKE_COMMAND} ${CMAKE_CURRENT_SOURCE_DIR})
        # The profiler hooks apply.py injects, as far as they can be checked without a Mednafen tree:
        # retirement of an older apply.py's fences, exact revert of appended blocks, the F4 debit macro
        # and the F8 address table compiled. check_migration.py / check_component.py (Integration/Mednafen)
        # run the same hooks against the real source and need the checkout, so they are scripts.
        find_program(SE_CXX_FOR_HOOKTEST NAMES g++ c++ clang++)
        if(SE_CXX_FOR_HOOKTEST)
            add_test(NAME SaturnExplorerMednafenProfilerHooks
                     COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tests/check_apply_hooks.py
                             ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Mednafen/apply.py
                             ${CMAKE_CURRENT_BINARY_DIR}/profiler_hooks_test ${SE_CXX_FOR_HOOKTEST})
            # F8 bus counts of cache fills and the SH-2 DMAC, on the real patched SH-2 core (about a minute of
            # compiling ss.cpp). Needs the Mednafen checkout (untracked _emu/mednafen, or -DSE_MEDNAFEN_ROOT=...):
            # without one check_component.py exits 77 and CTest reports the test as skipped, not passed.
            set(SE_MEDNAFEN_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/_emu/mednafen" CACHE PATH
                "Mednafen checkout for the component tests that run the real patched source")
            add_test(NAME SaturnExplorerMednafenBusComponent
                     COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Mednafen/check_component.py
                             ${SE_MEDNAFEN_ROOT} ${CMAKE_CURRENT_BINARY_DIR}/bus_component_test ${SE_CXX_FOR_HOOKTEST}
                             --only f8_bus --skip-if-missing)
            set_tests_properties(SaturnExplorerMednafenBusComponent PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
            # Timeline profiler step 0: the producer clocks at the existing hook sites, on the real patched vdp1.cpp
            # and ss.cpp (Docs/ProfilerTimelineStep0.md). Skipped, like the one above, without a checkout.
            add_test(NAME SaturnExplorerMednafenTimelineSpike
                     COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Mednafen/check_component.py
                             ${SE_MEDNAFEN_ROOT} ${CMAKE_CURRENT_BINARY_DIR}/timeline_spike_test ${SE_CXX_FOR_HOOKTEST}
                             --only tl_vdp1 --only tl_sh2 --only tl_dsp --skip-if-missing)
            set_tests_properties(SaturnExplorerMednafenTimelineSpike PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
        endif()
        # apply.py's line endings: apply/--revert byte-exact on an LF and a CRLF tree, no CR added to LF, with
        # Windows' text-mode newline translation simulated (so the Windows bug is caught on Linux).
        add_test(NAME SaturnExplorerPatcherCLI
                 COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tests/check_patcher_cli.py)
        add_test(NAME SaturnExplorerMednafenApplyNewlines
                 COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tests/check_apply_newlines.py
                         ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Mednafen/apply.py
                         ${CMAKE_CURRENT_BINARY_DIR}/apply_newlines_test)
        # The patcher checks' scratch tree: <mednafen/...> must resolve to the patched sources with or without
        # symlinks (a copy made before apply.py ran left the compile checks on pristine headers).
        add_test(NAME SaturnExplorerMednafenScratchIncludes
                 COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tests/check_scratch_includes.py
                         ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Mednafen
                         ${CMAKE_CURRENT_BINARY_DIR}/scratch_includes_test)
        se_skip_code_77(SaturnExplorerMednafenScratchIncludes)   # exits 77 with no C++ compiler on PATH
        add_test(NAME SaturnExplorerMednafenHaltOrdering
                 COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tests/check_halt_ordering.py
                         ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Mednafen/apply.py)
        # The injected SMPC pad code is C++ that never compiles in this build; this compiles
        # it against stub Mednafen types and checks each button on both pad layouts.
        find_program(SE_CXX_FOR_PADTEST NAMES g++ c++ clang++)
        if(SE_CXX_FOR_PADTEST)
            add_test(NAME SaturnExplorerMednafenPadInjection
                     COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tests/check_pad_injection.py
                             ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Mednafen/apply.py
                             ${CMAKE_CURRENT_BINARY_DIR}/pad_injection_test ${SE_CXX_FOR_PADTEST})
            add_test(NAME SaturnExplorerMednafenVdp1Latch
                     COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tests/check_vdp1_latch.py
                             ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Mednafen/apply.py
                             ${CMAKE_CURRENT_BINARY_DIR}/vdp1_latch_test ${SE_CXX_FOR_PADTEST})
            add_test(NAME SaturnExplorerMednafenVdpPoke
                     COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tests/check_vdp_poke.py
                             ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Mednafen/apply.py
                             ${CMAKE_CURRENT_BINARY_DIR}/vdp_poke_test ${SE_CXX_FOR_PADTEST})
            # A MinGW g++ found by full path builds programs that need its runtime DLLs, which sit
            # beside it; without that folder on PATH each run raises a "missing DLL" dialog on
            # Windows (A12-29, verify7). The tests run with the compiler's folder put first.
            if(WIN32 AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.22)
                get_filename_component(SE_CXX_FOR_PADTEST_DIR "${SE_CXX_FOR_PADTEST}" DIRECTORY)
                set_tests_properties(SaturnExplorerMednafenPadInjection SaturnExplorerMednafenVdp1Latch
                                     SaturnExplorerMednafenVdpPoke PROPERTIES
                                     ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${SE_CXX_FOR_PADTEST_DIR}")
            endif()
        endif()
        # V1 validation guest (Integration/Validation/V1): builds without an SH-2 toolchain, so what can be
        # checked without a BIOS is checked here -- the emitted instructions decoded by the repository's own
        # SH-2 decoder, the pure-loop cycle arithmetic of EXPECTED.md, and the guest run on a fake machine.
        # Skipped when Python is missing (this whole block); it asserts nothing about profiler counters.
        add_executable(SaturnExplorerV1Disasm Integration/Validation/V1/tests/v1_disasm.cpp
                       FrontEnd/src/Debug/Sh2Disasm.cpp)
        target_include_directories(SaturnExplorerV1Disasm PRIVATE FrontEnd/src)
        add_test(NAME SaturnExplorerV1Guest
                 COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Validation/V1/tests/check_v1.py
                         $<TARGET_FILE:SaturnExplorerV1Disasm>)
    endif()
endif()

# ---------------------------------------------------------------------------
# se-render — headless golden-frame harness (roadmap E1): render a .sedump through
# the core and diff it against a reference PPM. A plain CLI utility, native only.
# ---------------------------------------------------------------------------
if(NOT EMSCRIPTEN)
    add_executable(se-render Core/tools/SeRender.cpp)
    target_link_libraries(se-render PRIVATE SaturnExplorerCore)
endif()

# ---------------------------------------------------------------------------
# Live driver — reads a running, patched emulator over a local socket (native) or a
# WebSocket->TCP bridge (web). Uses threads + sockets, so on Emscripten it is built
# only for the opt-in web-live build (-DSE_WEB_LIVE=ON).
# ---------------------------------------------------------------------------
if(NOT EMSCRIPTEN OR SE_WEB_LIVE)
    add_library(SaturnExplorerLiveDriver STATIC
        Drivers/Live/src/LiveDriver.cpp
    )
    target_include_directories(SaturnExplorerLiveDriver
        PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/Drivers/Live/src
                # The wire protocol (SeLiveProtocol.h) is the single source of truth
                # shared by the LiveDriver and every emulator's export server (Yabause,
                # Mednafen, ...); it lives in Integration/Common with the portable
                # se_export module the per-emulator patchers copy in. PUBLIC so the
                # FrontEnd (which #includes it under SE_ENABLE_LIVE) inherits the path.
                ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
    target_link_libraries(SaturnExplorerLiveDriver
        PUBLIC SaturnExplorerCore SaturnExplorerDriverCommon)
    if(EMSCRIPTEN)
        # Web: BSD socket calls are proxied to a worker; pthreads carry both that proxy
        # and the driver's own poll thread. PUBLIC so the FrontEnd inherits -pthread.
        target_compile_options(SaturnExplorerLiveDriver PUBLIC -pthread)
    else()
        find_package(Threads REQUIRED)
        target_link_libraries(SaturnExplorerLiveDriver PUBLIC Threads::Threads)
        if(WIN32)
            target_link_libraries(SaturnExplorerLiveDriver PUBLIC ws2_32)
        endif()
    endif()

    # The driver's byte-budgeted queue. A header-only container needing no socket, so unlike
    # the reconnect test below it builds wherever the driver is configured — MSVC included,
    # where the template's ADL size lookup is the part most worth having a compiler check.
    if(BUILD_TESTING)
        add_executable(SaturnExplorerByteQueueTests
            FrontEnd/tests/ByteQueueTests.cpp)
        target_include_directories(SaturnExplorerByteQueueTests PRIVATE
            Drivers/Live/src)
        add_test(NAME SaturnExplorerByteQueueTests
                 COMMAND SaturnExplorerByteQueueTests)
    endif()

    # V3 benchmark client (Docs/ProfilerFixPlan.md V3; Integration/Validation/V3/PROCEDURE.md): a headless
    # client that records the profiler stream to CSV through the real driver. Native only; CPU-time columns
    # are Linux-only, everything else is portable.
    if(NOT EMSCRIPTEN)
        add_library(SaturnExplorerV3Bench STATIC Integration/Validation/V3/BenchClient.cpp)
        target_include_directories(SaturnExplorerV3Bench PUBLIC
            Integration/Validation/V3
            ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_link_libraries(SaturnExplorerV3Bench PUBLIC SaturnExplorerLiveDriver SaturnExplorerCore)
        add_executable(se-bench-client Integration/Validation/V3/bench_client_main.cpp)
        target_link_libraries(se-bench-client PRIVATE SaturnExplorerV3Bench)
    endif()

    # V3 analyzer on synthetic runs with known answers (invalid-run, drift and overhead cases).
    if(BUILD_TESTING AND Python3_FOUND)
        add_test(NAME SaturnExplorerV3AnalyzeTests
                 COMMAND ${Python3_EXECUTABLE} -I
                         ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Validation/V3/test_analyze_v3.py)
        add_test(NAME SaturnExplorerV3CheckSettingsTests
                 COMMAND ${Python3_EXECUTABLE} -I
                         ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Validation/V3/test_check_settings.py)
    endif()

    # The driver's reconnect counter — how a client notices the emulator on the other end
    # was replaced. Stands up a loopback listener, so POSIX sockets only; the Windows
    # driver speaks a named pipe and would need its own harness.
    if(BUILD_TESTING AND NOT WIN32 AND NOT EMSCRIPTEN)
        add_executable(SaturnExplorerLiveReconnectTests
            FrontEnd/tests/LiveReconnectTests.cpp)
        target_include_directories(SaturnExplorerLiveReconnectTests PRIVATE
            Drivers/Live/src
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerLiveReconnectTests PRIVATE
            SaturnExplorerLiveDriver SaturnExplorerCore Threads::Threads)
        add_test(NAME SaturnExplorerLiveReconnectTests
                 COMMAND SaturnExplorerLiveReconnectTests)

        # The restore-completion signal, end to end: the real exporter against the real driver
        # over the default unix socket, so it shares that socket (and a lock) with the attach test.
        add_executable(SaturnExplorerLiveRestoreSignalTests
            FrontEnd/tests/LiveRestoreSignalTests.cpp
            Integration/Common/se_export.c)
        target_include_directories(SaturnExplorerLiveRestoreSignalTests PRIVATE
            Drivers/Live/src
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerLiveRestoreSignalTests PRIVATE
            SaturnExplorerLiveDriver SaturnExplorerCore Threads::Threads)
        add_test(NAME SaturnExplorerLiveRestoreSignalTests
                 COMMAND SaturnExplorerLiveRestoreSignalTests)

        # The profiler's wire record in both forms (v26 and v27) against a scripted server on an
        # ephemeral loopback port: a v26 section still parses, a v27 record round-trips every field.
        add_executable(SaturnExplorerLiveProfilerFormatTests
            FrontEnd/tests/LiveProfilerFormatTests.cpp)
        target_include_directories(SaturnExplorerLiveProfilerFormatTests PRIVATE
            Drivers/Live/src
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerLiveProfilerFormatTests PRIVATE
            SaturnExplorerLiveDriver SaturnExplorerCore Threads::Threads)
        add_test(NAME SaturnExplorerLiveProfilerFormatTests
                 COMMAND SaturnExplorerLiveProfilerFormatTests)

        # The control block's snapshot timeline (+56): stamped, unstated, absent (a 56-byte block from a
        # server older than the field) and longer, against a scripted server on an ephemeral port.
        add_executable(SaturnExplorerLiveCaptureTimelineCompatTests
            FrontEnd/tests/LiveCaptureTimelineCompatTests.cpp)
        target_include_directories(SaturnExplorerLiveCaptureTimelineCompatTests PRIVATE
            Drivers/Live/src
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerLiveCaptureTimelineCompatTests PRIVATE
            SaturnExplorerLiveDriver SaturnExplorerCore Threads::Threads)
        add_test(NAME SaturnExplorerLiveCaptureTimelineCompatTests
                 COMMAND SaturnExplorerLiveCaptureTimelineCompatTests)

        # The profiler's wire path (v27 record): the real exporter hands over per-frame counters, the
        # real driver must deliver each frame once and intact, and function attribution must be
        # armed on request and disarmed on disconnect. Shares the default socket.
        add_executable(SaturnExplorerLiveProfilerTests
            FrontEnd/tests/LiveProfilerTests.cpp
            Integration/Common/se_export.c)
        target_include_directories(SaturnExplorerLiveProfilerTests PRIVATE
            Drivers/Live/src
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerLiveProfilerTests PRIVATE
            SaturnExplorerLiveDriver SaturnExplorerCore Threads::Threads)
        add_test(NAME SaturnExplorerLiveProfilerTests
                 COMMAND SaturnExplorerLiveProfilerTests)

        # F6: the attribution mode is latched per frame. A request that arrives during a frame (halt,
        # snapshot) is applied at the boundary, in both directions; each record carries the mode it ran in.
        add_executable(SaturnExplorerLiveProfilerModeTests
            FrontEnd/tests/LiveProfilerModeTests.cpp
            Integration/Common/se_export.c)
        target_include_directories(SaturnExplorerLiveProfilerModeTests PRIVATE
            Drivers/Live/src
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerLiveProfilerModeTests PRIVATE
            SaturnExplorerLiveDriver SaturnExplorerCore Threads::Threads)
        add_test(NAME SaturnExplorerLiveProfilerModeTests
                 COMMAND SaturnExplorerLiveProfilerModeTests)

        # F10: the Memory tab's tracker is told the timeline of the capture's own bytes (the server stamps
        # each snapshot), not the perf stream's. Real exporter + real driver; port and socket of its own.
        add_executable(SaturnExplorerMemoryTimelineTests
            FrontEnd/tests/MemoryTimelineTests.cpp
            FrontEnd/src/Debug/ProfilerModel.cpp
            FrontEnd/src/Debug/MemoryBackend.cpp
            Integration/Common/se_export.c)
        target_compile_definitions(SaturnExplorerMemoryTimelineTests PRIVATE
            SE_LIVE_DEFAULT_SOCK_PATH="/tmp/saturn_explorer_memory_timeline_test.sock"
            SE_LIVE_DEFAULT_TCP_PORT=6956)
        target_include_directories(SaturnExplorerMemoryTimelineTests PRIVATE
            FrontEnd/src
            Drivers/Live/src
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerMemoryTimelineTests PRIVATE
            SaturnExplorerLiveDriver SaturnExplorerCore Threads::Threads)
        add_test(NAME SaturnExplorerMemoryTimelineTests COMMAND SaturnExplorerMemoryTimelineTests)
        set_tests_properties(SaturnExplorerMemoryTimelineTests PROPERTIES TIMEOUT 120 RESOURCE_LOCK live_tap_socket)

        # Frame identity and lost records of the profiler stream (F3) and the first reply's capability
        # bits (F14): the exporter's section builder without a socket, the driver against a scripted
        # server, and the real pair end to end on a socket and port of their own.
        add_executable(SaturnExplorerLivePerfLossTests
            FrontEnd/tests/LivePerfLossTests.cpp
            Integration/Common/se_export.c)
        target_compile_definitions(SaturnExplorerLivePerfLossTests PRIVATE
            SE_EXPORT_TEST_HOOKS=1
            SE_LIVE_DEFAULT_SOCK_PATH="/tmp/saturn_explorer_perf_loss_test.sock"
            SE_LIVE_DEFAULT_TCP_PORT=6951)
        target_include_directories(SaturnExplorerLivePerfLossTests PRIVATE
            Drivers/Live/src
            FrontEnd/tests
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerLivePerfLossTests PRIVATE
            SaturnExplorerLiveDriver SaturnExplorerCore Threads::Threads)
        add_test(NAME SaturnExplorerLivePerfLossTests COMMAND SaturnExplorerLivePerfLossTests)
        set_tests_properties(SaturnExplorerLivePerfLossTests PROPERTIES TIMEOUT 180)
        add_test(NAME SaturnExplorerPosixListenerShutdownTests COMMAND SaturnExplorerLivePerfLossTests --shutdown-only)
        set_tests_properties(SaturnExplorerPosixListenerShutdownTests PROPERTIES TIMEOUT 120 RESOURCE_LOCK live_tap_socket)

        # F1: the profiler request is per connection. Real exporter and driver with two clients at
        # once, on a socket and port of their own, plus the driver's restate on reconnect.
        add_executable(SaturnExplorerLiveProfilerRequestTests
            FrontEnd/tests/LiveProfilerRequestTests.cpp
            Integration/Common/se_export.c)
        target_compile_definitions(SaturnExplorerLiveProfilerRequestTests PRIVATE
            SE_EXPORT_TEST_HOOKS=1
            SE_LIVE_DEFAULT_SOCK_PATH="/tmp/saturn_explorer_prof_request_test.sock"
            SE_LIVE_DEFAULT_TCP_PORT=6952)
        target_include_directories(SaturnExplorerLiveProfilerRequestTests PRIVATE
            Drivers/Live/src
            FrontEnd/tests
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerLiveProfilerRequestTests PRIVATE
            SaturnExplorerLiveDriver SaturnExplorerCore Threads::Threads)
        add_test(NAME SaturnExplorerLiveProfilerRequestTests COMMAND SaturnExplorerLiveProfilerRequestTests)

        # Hardware event log transport (HWE verb, trailing section, enable mask): real exporter and
        # driver in lockstep on a socket and port of their own, plus the driver against a scripted server.
        add_executable(SaturnExplorerLiveHwEventTests
            FrontEnd/tests/LiveHwEventTests.cpp
            Integration/Common/se_export.c)
        target_compile_definitions(SaturnExplorerLiveHwEventTests PRIVATE
            SE_EXPORT_TEST_HOOKS=1
            SE_LIVE_DEFAULT_SOCK_PATH="/tmp/saturn_explorer_hw_event_test.sock"
            SE_LIVE_DEFAULT_TCP_PORT=6957)
        target_include_directories(SaturnExplorerLiveHwEventTests PRIVATE
            Drivers/Live/src
            FrontEnd/tests
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerLiveHwEventTests PRIVATE
            SaturnExplorerLiveDriver SaturnExplorerCore Threads::Threads)
        add_test(NAME SaturnExplorerLiveHwEventTests COMMAND SaturnExplorerLiveHwEventTests)
        set_tests_properties(SaturnExplorerLiveHwEventTests PROPERTIES TIMEOUT 300 RESOURCE_LOCK live_tap_socket)

        # V3 harness: se-bench-client against the real exporter and driver (own socket and port 6953), in
        # process and through the executable. Measures nothing about the emulator; see PROCEDURE.md.
        add_executable(SaturnExplorerV3BenchClientTests
            Integration/Validation/V3/BenchClientTests.cpp
            Integration/Common/se_export.c)
        target_compile_definitions(SaturnExplorerV3BenchClientTests PRIVATE
            SE_LIVE_DEFAULT_SOCK_PATH="/tmp/saturn_explorer_v3_bench_test.sock"
            SE_LIVE_DEFAULT_TCP_PORT=6953)
        target_include_directories(SaturnExplorerV3BenchClientTests PRIVATE
            Drivers/Live/src
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerV3BenchClientTests PRIVATE
            SaturnExplorerV3Bench SaturnExplorerLiveDriver SaturnExplorerCore Threads::Threads)
        add_dependencies(SaturnExplorerV3BenchClientTests se-bench-client)
        add_test(NAME SaturnExplorerV3BenchClientTests
                 COMMAND SaturnExplorerV3BenchClientTests $<TARGET_FILE:se-bench-client>)
        set_tests_properties(SaturnExplorerV3BenchClientTests PROPERTIES TIMEOUT 300)

        # run_v3.sh end to end against a stand-in emulator built on the real exporter (own socket and port 6954).
        add_executable(SaturnExplorerV3FakeEmulator
            Integration/Validation/V3/FakeEmulator.cpp
            Integration/Common/se_export.c)
        target_compile_definitions(SaturnExplorerV3FakeEmulator PRIVATE
            SE_LIVE_DEFAULT_SOCK_PATH="/tmp/saturn_explorer_v3_script_test.sock"
            SE_LIVE_DEFAULT_TCP_PORT=6954)
        target_include_directories(SaturnExplorerV3FakeEmulator PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerV3FakeEmulator PRIVATE Threads::Threads)

        # Diagnostic (not a test): poll period and loss over the unix socket versus TCP (own socket, port 6955).
        add_executable(se-v3-poll-probe
            Integration/Validation/V3/PollPeriodProbe.cpp
            Integration/Common/se_export.c)
        target_compile_definitions(se-v3-poll-probe PRIVATE
            SE_LIVE_DEFAULT_SOCK_PATH="/tmp/saturn_explorer_v3_poll_probe.sock"
            SE_LIVE_DEFAULT_TCP_PORT=6955)
        target_include_directories(se-v3-poll-probe PRIVATE
            Drivers/Live/src
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(se-v3-poll-probe PRIVATE
            SaturnExplorerLiveDriver SaturnExplorerCore Threads::Threads)
        find_program(SE_BASH bash)
        if(SE_BASH AND Python3_FOUND)
            add_test(NAME SaturnExplorerV3RunScriptTests
                     COMMAND ${SE_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Validation/V3/test_run_v3.sh
                             $<TARGET_FILE:SaturnExplorerV3FakeEmulator> $<TARGET_FILE:se-bench-client>
                             /tmp/saturn_explorer_v3_script_test.sock)
            set_tests_properties(SaturnExplorerV3RunScriptTests PROPERTIES TIMEOUT 600)
        endif()

        # A1-7: a paused emulator that is captured every UI frame (a state load nobody confirms)
        # must not make the SH-2 Pseudocode panel ask again every frame. The real exporter withholds
        # the confirmation, the real driver and context capture it through CaptureLiveFrame, and
        # the real panel, runner and engine read the memory through ContextBackend. Shares the
        # default socket with the other live tests.
        if(SE_ENABLE_DECOMPILER)
            add_executable(SaturnExplorerLiveDecompilerCaptureTests
                FrontEnd/tests/LiveDecompilerCaptureTests.cpp
                FrontEnd/src/DecompilerPanel.cpp
                FrontEnd/src/Debug/FunctionExport.cpp
                FrontEnd/src/Sh2Address.cpp
                FrontEnd/src/Debug/CapturedValueInspection.cpp
                FrontEnd/src/Theme.cpp
                FrontEnd/src/Debug/MemoryBackend.cpp
                Integration/Common/se_export.c
                ${SE_DECOMPILER_TEST_SOURCES}
                ${SE_IMGUI_CORE})
            target_include_directories(SaturnExplorerLiveDecompilerCaptureTests PRIVATE
                FrontEnd/src FrontEnd/tests ${SE_IMGUI_DIR}
                Drivers/Live/src
                ${CMAKE_CURRENT_SOURCE_DIR}/include
                ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
            target_link_libraries(SaturnExplorerLiveDecompilerCaptureTests PRIVATE
                SaturnExplorerLiveDriver SaturnExplorerCore SaturnExplorerGhidraDecomp Threads::Threads)
            add_test(NAME SaturnExplorerLiveDecompilerCaptureTests
                     COMMAND SaturnExplorerLiveDecompilerCaptureTests
                             ${CMAKE_CURRENT_BINARY_DIR}/live_decompiler_capture_test)
            set_tests_properties(SaturnExplorerLiveDecompilerCaptureTests PROPERTIES
                                 TIMEOUT 120 RESOURCE_LOCK live_tap_socket)
        endif()

        # The rewind path as a whole -- exporter, driver and FrameRecorder -- asking whether a
        # recorded frame can be resumed from. Listens on a socket and port of its own, so unlike
        # the tests around it it neither needs the shared lock nor disturbs a running emulator.
        add_executable(SaturnExplorerRewindPipelineTests
            FrontEnd/tests/RewindPipelineTests.cpp
            FrontEnd/src/FrameRecorder.cpp
            FrontEnd/src/FrameLz.cpp
            Integration/Common/se_export.c)
        target_compile_definitions(SaturnExplorerRewindPipelineTests PRIVATE
            SE_LIVE_DEFAULT_SOCK_PATH="/tmp/saturn_explorer_rewind_pipeline_test.sock"
            SE_LIVE_DEFAULT_TCP_PORT=6947)
        target_include_directories(SaturnExplorerRewindPipelineTests PRIVATE
            FrontEnd/src
            Drivers/Live/src
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerRewindPipelineTests PRIVATE
            SaturnExplorerLiveDriver SaturnExplorerCore Threads::Threads)
        add_test(NAME SaturnExplorerRewindPipelineTests COMMAND SaturnExplorerRewindPipelineTests)

        # Emulator pokes end to end: applied on the emulate thread at the gate, CRAM / frame-buffer
        # pokes gated on the server's capability bit, counted, and discarded by a state load. Its own
        # socket and port, so it neither needs the shared lock nor disturbs a running emulator.
        add_executable(SaturnExplorerLivePokeTests
            FrontEnd/tests/LivePokeTests.cpp
            Integration/Common/se_export.c)
        target_compile_definitions(SaturnExplorerLivePokeTests PRIVATE
            SE_LIVE_DEFAULT_SOCK_PATH="/tmp/saturn_explorer_live_poke_test.sock"
            SE_LIVE_DEFAULT_TCP_PORT=6948)
        target_include_directories(SaturnExplorerLivePokeTests PRIVATE
            Drivers/Live/src
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerLivePokeTests PRIVATE
            SaturnExplorerLiveDriver SaturnExplorerCore Threads::Threads)
        add_test(NAME SaturnExplorerLivePokeTests COMMAND SaturnExplorerLivePokeTests)

        # Every reader and writer of emulated memory agreeing on which byte is which: the real
        # Mednafen glue and the accessor code apply.py injects (extracted from apply.py at build
        # time, so it is the injected code and not a copy), over Mednafen-shaped storage, through
        # the real exporter, live driver, core, savestate importer and FrameRecorder.
        find_package(Python3 COMPONENTS Interpreter)
        if(Python3_FOUND)
            set(SE_RT_GEN ${CMAKE_CURRENT_BINARY_DIR}/mednafen_accessors)
            add_custom_command(
                OUTPUT ${SE_RT_GEN}/vdp1_accessors.inc ${SE_RT_GEN}/vdp1_poke.inc
                       ${SE_RT_GEN}/vdp2_accessors.inc ${SE_RT_GEN}/vdp2_poke.inc ${SE_RT_GEN}/ss_poke.inc
                COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tests/emit_mednafen_accessors.py
                        ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Mednafen/apply.py ${SE_RT_GEN}
                DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Mednafen/apply.py
                        ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tests/emit_mednafen_accessors.py
                COMMENT "Extracting the Mednafen accessors from apply.py")
            add_executable(SaturnExplorerMemoryRoundTripTests
                FrontEnd/tests/MemoryRoundTripTests.cpp
                FrontEnd/src/FrameRecorder.cpp
                FrontEnd/src/FrameLz.cpp
                Integration/Common/se_export.c
                Integration/Mednafen/se_mednafen_glue.c
                ${SE_RT_GEN}/vdp1_accessors.inc ${SE_RT_GEN}/vdp1_poke.inc
                ${SE_RT_GEN}/vdp2_accessors.inc ${SE_RT_GEN}/vdp2_poke.inc ${SE_RT_GEN}/ss_poke.inc)
            set_source_files_properties(Integration/Mednafen/se_mednafen_glue.c PROPERTIES
                COMPILE_DEFINITIONS SE_MEDNAFEN_WIRED)
            target_compile_definitions(SaturnExplorerMemoryRoundTripTests PRIVATE
                SE_LIVE_DEFAULT_SOCK_PATH="/tmp/saturn_explorer_memory_roundtrip_test.sock"
                SE_LIVE_DEFAULT_TCP_PORT=6949)
            target_include_directories(SaturnExplorerMemoryRoundTripTests PRIVATE
                ${SE_RT_GEN}
                FrontEnd/src
                Drivers/Live/src
                Drivers/Savestate/src
                ${CMAKE_CURRENT_SOURCE_DIR}/include
                ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
            target_link_libraries(SaturnExplorerMemoryRoundTripTests PRIVATE
                SaturnExplorerLiveDriver SaturnExplorerSavestateDriver SaturnExplorerCore Threads::Threads)
            add_test(NAME SaturnExplorerMemoryRoundTripTests COMMAND SaturnExplorerMemoryRoundTripTests)
        endif()

        # Play From Here against a REAL emulator: restores a recorded frame and checks the game
        # re-runs the following frames byte for byte as it did the first time. Needs a patched
        # Mednafen already running a game (see Docs/PlayFromHereVerification.md), so it is a tool
        # to run by hand and deliberately not a test.
        add_executable(se-rewind-live-check
            FrontEnd/tools/RewindLiveCheck.cpp
            FrontEnd/src/FrameRecorder.cpp
            FrontEnd/src/FrameLz.cpp)
        target_include_directories(se-rewind-live-check PRIVATE
            FrontEnd/src
            Drivers/Live/src
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(se-rewind-live-check PRIVATE
            SaturnExplorerLiveDriver SaturnExplorerCore Threads::Threads)

        # The exporter against hostile/slow peers, and frame-step accounting, over the same
        # default socket.
        add_executable(SaturnExplorerLiveExporterRobustnessTests
            FrontEnd/tests/LiveExporterRobustnessTests.cpp
            Integration/Common/se_export.c)
        target_include_directories(SaturnExplorerLiveExporterRobustnessTests PRIVATE
            Drivers/Live/src
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerLiveExporterRobustnessTests PRIVATE
            SaturnExplorerLiveDriver SaturnExplorerCore Threads::Threads)
        add_test(NAME SaturnExplorerLiveExporterRobustnessTests
                 COMMAND SaturnExplorerLiveExporterRobustnessTests)
        # The halt handshake (lost stops, stop sequence, instruction-step retirement). Built with the
        # halt gate spinning so the emulate thread is at the gate the instant the server releases it:
        # the race under test is a few hundred nanoseconds wide, and the production 2 ms sleep
        # makes it effectively unreachable.
        add_executable(SaturnExplorerLiveHaltRaceTests
            FrontEnd/tests/LiveHaltRaceTests.cpp
            Integration/Common/se_export.c)
        target_compile_definitions(SaturnExplorerLiveHaltRaceTests PRIVATE SE_EXPORT_SPIN_GATE=1)
        target_include_directories(SaturnExplorerLiveHaltRaceTests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerLiveHaltRaceTests PRIVATE Threads::Threads)
        add_test(NAME SaturnExplorerLiveHaltRaceTests COMMAND SaturnExplorerLiveHaltRaceTests)
        # The ring's snapshot delivery sequence: a first halt, halts inside one frame, a halt in a later
        # frame and a rewind after a halt, each followed by normal frames that are already queued.
        add_executable(SaturnExplorerLiveSnapshotDeliveryTests
            FrontEnd/tests/LiveSnapshotDeliveryTests.cpp
            Integration/Common/se_export.c)
        target_include_directories(SaturnExplorerLiveSnapshotDeliveryTests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common)
        target_link_libraries(SaturnExplorerLiveSnapshotDeliveryTests PRIVATE Threads::Threads)
        add_test(NAME SaturnExplorerLiveSnapshotDeliveryTests COMMAND SaturnExplorerLiveSnapshotDeliveryTests)
        set_tests_properties(SaturnExplorerLiveRestoreSignalTests SaturnExplorerLiveProfilerTests SaturnExplorerLivePerfLossTests SaturnExplorerLiveProfilerRequestTests SaturnExplorerExportAttachTests
                             SaturnExplorerLiveExporterRobustnessTests SaturnExplorerLiveHaltRaceTests SaturnExplorerLiveSnapshotDeliveryTests
                             PROPERTIES RESOURCE_LOCK live_tap_socket)
    endif()
endif()

# ---------------------------------------------------------------------------
# FrontEnd — reference app (Dear ImGui). Three interchangeable Seam C backends:
#   * Windows  : Win32 + Direct3D 11        (native desktop)
#   * Emscripten: SDL2 + WebGL2/GLES3        (browser, via `emcmake cmake`)
#   * Desktop  : SDL2 + OpenGL (if SDL2 found) — a local build of the web backend
#                so the frontend can be validated without a browser.
# The portable App + all panels are shared; only the backend + entry point differ.
# ---------------------------------------------------------------------------
# Bake the git commit into BuildInfo.h at build time so the in-app update check knows
# exactly which build it is. The custom target re-runs the resolver every build; the
# resolver only rewrites the header when the SHA changes, so it doesn't force rebuilds.
set(SE_BUILDINFO_DIR ${CMAKE_BINARY_DIR}/generated)
file(MAKE_DIRECTORY ${SE_BUILDINFO_DIR})
add_custom_target(SaturnExplorerBuildInfo
    BYPRODUCTS ${SE_BUILDINFO_DIR}/BuildInfo.h
    COMMAND ${CMAKE_COMMAND}
        -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}
        -DIN_FILE=${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/BuildInfo.h.in
        -DOUT_FILE=${SE_BUILDINFO_DIR}/BuildInfo.h
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/GenerateBuildInfo.cmake
    COMMENT "Resolving build commit -> BuildInfo.h"
    VERBATIM)

# Portable, platform-free sources both desktop frontends (Win32 and SDL2) compile and the web one
# does not: nothing in the web build uses them (the AI Prompts menu is hidden when
# IPlatform::HasHostFilesystem() is false). The MSBuild project globs src/**, so it needs no
# matching list; its include path and licence copy are in FrontEnd.vcxproj.
set(SE_DESKTOP_SHARED_SRC
    FrontEnd/src/Sha256.cpp
    FrontEnd/src/Sh2Address.cpp
    ${SE_AI_SOURCES}
)

if(WIN32)
    add_executable(SaturnExplorerFrontEnd WIN32
        FrontEnd/src/App.cpp
        FrontEnd/src/Theme.cpp
        FrontEnd/src/DataSearch.cpp
        FrontEnd/src/DataSearchRunner.cpp
        FrontEnd/src/Prs.cpp
        FrontEnd/src/Settings.cpp
        FrontEnd/src/Launcher.cpp
        FrontEnd/src/TopBar.cpp
        FrontEnd/src/NativeMenu.cpp
        FrontEnd/src/WatchPanel.cpp
        FrontEnd/src/StructPanel.cpp
        FrontEnd/src/AssemblyPanel.cpp
        FrontEnd/src/Sh2Operands.cpp
        FrontEnd/src/Sh2Dump.cpp
        FrontEnd/src/DiffTool.cpp
        FrontEnd/src/HexEditorPanel.cpp
        FrontEnd/src/MemoryComparePanel.cpp
        FrontEnd/src/ControllerPanel.cpp
        FrontEnd/src/LogPanel.cpp
        FrontEnd/src/HwEventFormat.cpp
        FrontEnd/src/LayerPanels.cpp
        FrontEnd/src/LayerExport.cpp
        FrontEnd/src/FileWrite.cpp
        FrontEnd/src/BinaryWriter.cpp
        ${SE_DESKTOP_SHARED_SRC}
        FrontEnd/src/Debug/WatchList.cpp
        FrontEnd/src/Debug/StructDefs.cpp
        FrontEnd/src/Debug/MemoryBackend.cpp
        FrontEnd/src/Debug/Sh2Asm.cpp
        FrontEnd/src/Debug/Sh2Disasm.cpp
        FrontEnd/src/Debug/BreakpointManager.cpp
        FrontEnd/src/Debug/FunctionExport.cpp
        FrontEnd/src/Debug/StepHaltMachine.cpp
        FrontEnd/src/Debug/ShiftJis.cpp
        FrontEnd/src/Debug/FormatString.cpp
        FrontEnd/src/Debug/ConditionEval.cpp
        FrontEnd/src/Debug/MemorySearch.cpp
        FrontEnd/src/Debug/MemoryCompare.cpp
        FrontEnd/src/Debug/MemorySearchRunner.cpp
        FrontEnd/src/Debug/BytePatternSearch.cpp
        FrontEnd/src/Debug/AccessLog.cpp
        FrontEnd/src/Debug/ProfilerModel.cpp
        FrontEnd/src/ProfilerPanel.cpp
        FrontEnd/src/Debug/RawPcFolder.cpp
        FrontEnd/src/Debug/M68kDisasm.cpp
        FrontEnd/src/Disc/IsoFs.cpp
        FrontEnd/src/Disc/DiscImage.cpp
        FrontEnd/src/Disc/IsoBuilder.cpp
        FrontEnd/src/Disc/CdSector.cpp
        FrontEnd/src/Disc/CueSheet.cpp
        FrontEnd/src/Disc/DiscBuilder.cpp
        FrontEnd/src/Debug/ExecutionActions.cpp
        FrontEnd/src/Debug/CallStack.cpp
        FrontEnd/src/FrameRecorder.cpp
        FrontEnd/src/FrameLz.cpp
        FrontEnd/src/SavestateSlots.cpp
        FrontEnd/src/ScspMix.cpp
        FrontEnd/src/PatchLibrary.cpp
        FrontEnd/src/Demo/DemoScript.cpp
        FrontEnd/src/Demo/DemoPlayer.cpp
        FrontEnd/src/UpdateChecker.cpp
        FrontEnd/Platforms/Windows/WindowsPlatform.cpp
        FrontEnd/Platforms/Windows/Win32MenuBar.cpp
        FrontEnd/Platforms/Windows/WinMain.cpp
        FrontEnd/Platforms/Windows/SaturnExplorer.rc
        ${SE_IMGUI_CORE}
        ${SE_IMGUI_DIR}/backends/imgui_impl_win32.cpp
        ${SE_IMGUI_DIR}/backends/imgui_impl_dx11.cpp
    )
    target_include_directories(SaturnExplorerFrontEnd PRIVATE
        FrontEnd/src
        ${SE_IMGUI_DIR}
        ${SE_IMGUI_DIR}/backends
    )
    target_compile_definitions(SaturnExplorerFrontEnd PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        SE_ENABLE_LIVE
        SE_NATIVE_MENUBAR   # use the native Win32 HMENU menu bar instead of the ImGui toolbar
    )
    target_include_directories(SaturnExplorerFrontEnd PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Drivers/Live/src)
    target_link_libraries(SaturnExplorerFrontEnd PRIVATE
        SaturnExplorerCore
        SaturnExplorerSavestateDriver
        SaturnExplorerLiveDriver
        d3d11
        dxgi
        d3dcompiler
        winhttp                 # IPlatform::HttpsGet (update check)
        winmm                   # IPlatform::PlayAudio (waveOut sound preview)
    )
    # Make F5 in Visual Studio launch the app.
    set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                 PROPERTY VS_STARTUP_PROJECT SaturnExplorerFrontEnd)

elseif(EMSCRIPTEN)
    # Web build: `emcmake cmake -B build-web && cmake --build build-web`.
    # -DSE_WEB_LIVE=ON additionally links the LiveDriver + the frame recorder
    # (pause/scrub) and Emscripten's proxied POSIX sockets + pthreads for live connect.
    set(SE_WEB_SRC
        FrontEnd/src/App.cpp
        FrontEnd/src/Theme.cpp
        FrontEnd/src/DataSearch.cpp
        FrontEnd/src/DataSearchRunner.cpp
        FrontEnd/src/Prs.cpp
        FrontEnd/src/Settings.cpp
        FrontEnd/src/Launcher.cpp
        FrontEnd/src/TopBar.cpp
        FrontEnd/src/NativeMenu.cpp
        FrontEnd/src/WatchPanel.cpp
        FrontEnd/src/StructPanel.cpp
        FrontEnd/src/AssemblyPanel.cpp
        FrontEnd/src/Sh2Operands.cpp
        FrontEnd/src/Sh2Dump.cpp
        FrontEnd/src/DiffTool.cpp
        FrontEnd/src/HexEditorPanel.cpp
        FrontEnd/src/MemoryComparePanel.cpp
        FrontEnd/src/ControllerPanel.cpp
        FrontEnd/src/LogPanel.cpp
        FrontEnd/src/HwEventFormat.cpp
        FrontEnd/src/LayerPanels.cpp
        FrontEnd/src/LayerExport.cpp
        FrontEnd/src/FileWrite.cpp
        FrontEnd/src/BinaryWriter.cpp
        FrontEnd/src/Debug/WatchList.cpp
        FrontEnd/src/Debug/StructDefs.cpp
        FrontEnd/src/Debug/MemoryBackend.cpp
        FrontEnd/src/Debug/Sh2Asm.cpp
        FrontEnd/src/Debug/Sh2Disasm.cpp
        FrontEnd/src/Debug/BreakpointManager.cpp
        FrontEnd/src/Debug/FunctionExport.cpp
        FrontEnd/src/Debug/StepHaltMachine.cpp
        FrontEnd/src/Debug/ShiftJis.cpp
        FrontEnd/src/Debug/FormatString.cpp
        FrontEnd/src/Debug/ConditionEval.cpp
        FrontEnd/src/Debug/MemorySearch.cpp
        FrontEnd/src/Debug/MemoryCompare.cpp
        FrontEnd/src/Debug/MemorySearchRunner.cpp
        FrontEnd/src/Debug/BytePatternSearch.cpp
        FrontEnd/src/Debug/AccessLog.cpp
        FrontEnd/src/Debug/ProfilerModel.cpp
        FrontEnd/src/ProfilerPanel.cpp
        FrontEnd/src/Debug/RawPcFolder.cpp
        FrontEnd/src/Debug/M68kDisasm.cpp
        FrontEnd/src/Disc/IsoFs.cpp
        FrontEnd/src/Disc/DiscImage.cpp
        FrontEnd/src/Disc/IsoBuilder.cpp
        FrontEnd/src/Disc/CdSector.cpp
        FrontEnd/src/Disc/CueSheet.cpp
        FrontEnd/src/Disc/DiscBuilder.cpp
        FrontEnd/src/Debug/ExecutionActions.cpp
        FrontEnd/src/Debug/CallStack.cpp
        FrontEnd/src/Sh2Address.cpp
        FrontEnd/src/Demo/DemoScript.cpp
        FrontEnd/src/Demo/DemoPlayer.cpp
        FrontEnd/src/UpdateChecker.cpp
        FrontEnd/src/PosixSpawn.cpp
        FrontEnd/Platforms/Web/WebPlatform.cpp
        FrontEnd/Platforms/Web/WebMain.cpp
        ${SE_IMGUI_CORE}
        ${SE_IMGUI_DIR}/backends/imgui_impl_sdl2.cpp
        ${SE_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
    )
    # App.cpp's sound export calls ScspMixVoices and ScspResampleMono in every build (pure code, no live dependency).
    list(APPEND SE_WEB_SRC FrontEnd/src/ScspMix.cpp)
    if(SE_WEB_LIVE)
        list(APPEND SE_WEB_SRC FrontEnd/src/FrameRecorder.cpp FrontEnd/src/FrameLz.cpp
                               FrontEnd/src/SavestateSlots.cpp
                               FrontEnd/src/PatchLibrary.cpp)
    endif()
    add_executable(SaturnExplorerFrontEnd ${SE_WEB_SRC})
    target_include_directories(SaturnExplorerFrontEnd PRIVATE
        FrontEnd/src
        FrontEnd/Platforms/Web
        ${SE_IMGUI_DIR}
        ${SE_IMGUI_DIR}/backends
        # SeLiveProtocol.h (SE_PAD_* masks, protocol constants) is included
        # unconditionally by ControllerPanel.cpp/App.cpp, so the path is needed
        # even in the default (non-live) web build, not just under SE_WEB_LIVE.
        ${CMAKE_CURRENT_SOURCE_DIR}/Integration/Common
    )
    # The OpenGL3 backend must target GLES3 (WebGL2).
    target_compile_definitions(SaturnExplorerFrontEnd PRIVATE IMGUI_IMPL_OPENGL_ES3)
    # SDL2 is an Emscripten port; the flag is needed at compile (headers) + link.
    target_compile_options(SaturnExplorerFrontEnd PRIVATE "-sUSE_SDL=2")
    target_link_libraries(SaturnExplorerFrontEnd PRIVATE
        SaturnExplorerCore
        SaturnExplorerSavestateDriver
    )
    # Base (viewer) link flags; live mode appends pthreads + the socket bridge below.
    set(SE_WEB_LINK "-sUSE_SDL=2 -sUSE_WEBGL2=1 -sFULL_ES3 -sALLOW_MEMORY_GROWTH \
-sEXPORTED_FUNCTIONS=['_main','_se_web_load_file','_se_web_resize','_malloc','_free'] \
-sEXPORTED_RUNTIME_METHODS=['ccall','cwrap','HEAPU8','UTF8ToString']")
    if(SE_WEB_LIVE)
        target_compile_definitions(SaturnExplorerFrontEnd PRIVATE SE_ENABLE_LIVE)
        target_compile_options(SaturnExplorerFrontEnd PRIVATE -pthread)
        target_include_directories(SaturnExplorerFrontEnd PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/Drivers/Live/src)
        target_link_libraries(SaturnExplorerFrontEnd PRIVATE SaturnExplorerLiveDriver)
        # pthreads carry the driver's poll thread + recorder worker + the socket proxy;
        # BSD sockets are tunneled to a WebSocket bridge (default ws://localhost:8846).
        # Requires a COOP/COEP cross-origin-isolated host at runtime (SharedArrayBuffer).
        string(APPEND SE_WEB_LINK " -pthread -sPTHREAD_POOL_SIZE=8 \
-sPROXY_POSIX_SOCKETS -sWEBSOCKET_URL=ws://localhost:8846")
    endif()
    set(SE_SHELL ${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/Platforms/Web/shell.html)
    string(APPEND SE_WEB_LINK " --shell-file ${SE_SHELL}")
    set_target_properties(SaturnExplorerFrontEnd PROPERTIES
        OUTPUT_NAME "index"
        SUFFIX ".html"
        LINK_DEPENDS ${SE_SHELL}
        LINK_FLAGS "${SE_WEB_LINK}")

else()
    # Non-Windows desktop: build the web backend natively against system SDL2 +
    # OpenGL when available (a browser-free way to run/validate the frontend).
    find_package(SDL2 QUIET)
    # Link libGL.so.1, not GLVND's libOpenGL.so.0: newer CMake prefers the latter, which lives in its own
    # package (libopengl0 on Debian/Ubuntu) that many desktops do not install, so a release built that way does
    # not start there. Every Linux GL stack provides libGL.so.1.
    if(NOT APPLE AND NOT DEFINED OpenGL_GL_PREFERENCE)
        set(OpenGL_GL_PREFERENCE LEGACY)
    endif()
    find_package(OpenGL QUIET)
    if(SDL2_FOUND AND OPENGL_FOUND)
        add_executable(SaturnExplorerFrontEnd
            FrontEnd/src/App.cpp
            FrontEnd/src/Theme.cpp
            FrontEnd/src/DataSearch.cpp
        FrontEnd/src/DataSearchRunner.cpp
            FrontEnd/src/Prs.cpp
            FrontEnd/src/Settings.cpp
            FrontEnd/src/Launcher.cpp
            FrontEnd/src/TopBar.cpp
            FrontEnd/src/NativeMenu.cpp
            FrontEnd/src/WatchPanel.cpp
            FrontEnd/src/StructPanel.cpp
            FrontEnd/src/AssemblyPanel.cpp
            FrontEnd/src/Sh2Operands.cpp
            FrontEnd/src/Sh2Dump.cpp
            FrontEnd/src/DiffTool.cpp
            FrontEnd/src/HexEditorPanel.cpp
            FrontEnd/src/MemoryComparePanel.cpp
            FrontEnd/src/ControllerPanel.cpp
            FrontEnd/src/LogPanel.cpp
            FrontEnd/src/HwEventFormat.cpp
            FrontEnd/src/LayerPanels.cpp
            FrontEnd/src/LayerExport.cpp
            FrontEnd/src/FileWrite.cpp
            FrontEnd/src/BinaryWriter.cpp
            ${SE_DESKTOP_SHARED_SRC}
            FrontEnd/src/Debug/WatchList.cpp
            FrontEnd/src/Debug/StructDefs.cpp
            FrontEnd/src/Debug/MemoryBackend.cpp
            FrontEnd/src/Debug/Sh2Asm.cpp
            FrontEnd/src/Debug/Sh2Disasm.cpp
            FrontEnd/src/Debug/BreakpointManager.cpp
            FrontEnd/src/Debug/FunctionExport.cpp
            FrontEnd/src/Debug/StepHaltMachine.cpp
            FrontEnd/src/Debug/ShiftJis.cpp
            FrontEnd/src/Debug/FormatString.cpp
            FrontEnd/src/Debug/ConditionEval.cpp
            FrontEnd/src/Debug/MemorySearch.cpp
            FrontEnd/src/Debug/MemoryCompare.cpp
            FrontEnd/src/Debug/MemorySearchRunner.cpp
            FrontEnd/src/Debug/BytePatternSearch.cpp
            FrontEnd/src/Debug/AccessLog.cpp
            FrontEnd/src/Debug/ProfilerModel.cpp
            FrontEnd/src/ProfilerPanel.cpp
            FrontEnd/src/Debug/RawPcFolder.cpp
            FrontEnd/src/Debug/M68kDisasm.cpp
            FrontEnd/src/Disc/IsoFs.cpp
            FrontEnd/src/Disc/DiscImage.cpp
            FrontEnd/src/Disc/IsoBuilder.cpp
            FrontEnd/src/Disc/CdSector.cpp
            FrontEnd/src/Disc/CueSheet.cpp
            FrontEnd/src/Disc/DiscBuilder.cpp
            FrontEnd/src/Debug/ExecutionActions.cpp
            FrontEnd/src/Debug/CallStack.cpp
            FrontEnd/src/FrameRecorder.cpp
            FrontEnd/src/FrameLz.cpp
            FrontEnd/src/SavestateSlots.cpp
            FrontEnd/src/ScspMix.cpp
            FrontEnd/src/PatchLibrary.cpp
            FrontEnd/src/Demo/DemoScript.cpp
            FrontEnd/src/Demo/DemoPlayer.cpp
            FrontEnd/src/UpdateChecker.cpp
            FrontEnd/src/PosixSpawn.cpp
            FrontEnd/Platforms/Web/WebPlatform.cpp
            FrontEnd/Platforms/Web/WebMain.cpp
            ${SE_IMGUI_CORE}
            ${SE_IMGUI_DIR}/backends/imgui_impl_sdl2.cpp
            ${SE_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
        )
        target_include_directories(SaturnExplorerFrontEnd PRIVATE
            FrontEnd/src
            FrontEnd/Platforms/Web
            FrontEnd/Platforms/Linux   # SaturnExplorerIcon.h (the include is skipped on macOS)
            ${SE_IMGUI_DIR}
            ${SE_IMGUI_DIR}/backends
            ${SDL2_INCLUDE_DIRS}
            ${CMAKE_CURRENT_SOURCE_DIR}/Drivers/Live/src
        )
        target_compile_definitions(SaturnExplorerFrontEnd PRIVATE SE_ENABLE_LIVE)
        # Core goes after the drivers: they depend on it and a static library must follow its
        # dependents. Listed first, CMake emits it a second time after them anyway, and Apple's
        # linker warns about the duplicate.
        target_link_libraries(SaturnExplorerFrontEnd PRIVATE
            SaturnExplorerSavestateDriver
            SaturnExplorerLiveDriver
            SaturnExplorerCore
            ${SDL2_LIBRARIES}
            OpenGL::GL
        )
        # Native desktop (Linux/macOS) HttpsGet uses libcurl when available (macOS ships
        # it). Without it the update check degrades to "unsupported" — no hard dependency.
        # A release sets SE_REQUIRE_CURL so a missing libcurl fails the build instead of shipping a
        # program whose update check always reports "not available".
        option(SE_REQUIRE_CURL "Fail configuration when libcurl (headers) is not found" OFF)
        if(SE_REQUIRE_CURL)
            find_package(CURL REQUIRED)
        else()
            find_package(CURL QUIET)
        endif()
        if(CURL_FOUND AND NOT APPLE)
            # Linux: compile against the headers, load the user's libcurl.so.4 at run time (see
            # LoadCurl in WebPlatform.cpp), so a release never ships the build machine's libcurl.
            target_compile_definitions(SaturnExplorerFrontEnd PRIVATE SE_HAVE_CURL SE_CURL_DLOPEN)
            target_include_directories(SaturnExplorerFrontEnd PRIVATE ${CURL_INCLUDE_DIRS})
            target_link_libraries(SaturnExplorerFrontEnd PRIVATE ${CMAKE_DL_LIBS})
        elseif(CURL_FOUND)
            target_compile_definitions(SaturnExplorerFrontEnd PRIVATE SE_HAVE_CURL)
            target_link_libraries(SaturnExplorerFrontEnd PRIVATE CURL::libcurl)
        else()
            message(STATUS "SaturnExplorer: libcurl not found — the in-app update check "
                           "will report 'unsupported' on this desktop build.")
        endif()
        # macOS: build a double-clickable SaturnExplorer.app bundle (parity with the Windows
        # .exe) so the app gets a Dock icon + proper window focus instead of running as a bare
        # CLI binary. A plain build is dynamically linked against Homebrew/system SDL2 — fine
        # locally; the SE_MACOS_BUNDLE_LIBS path below makes it self-contained + signable.
        if(APPLE)
            # Native macOS menu bar (parity with the Windows SE_NATIVE_MENUBAR build): the Cocoa
            # NSMenu renderer replaces the ImGui top toolbar on this desktop build. Linux desktop
            # keeps the ImGui toolbar (SDL2 there has no OS menu-bar API and SE_NATIVE_MENUBAR is
            # only defined here). MacMenuBar.mm is Objective-C++ (ARC) and the only Cocoa TU; the
            # rest of the frontend stays plain C++ behind the MacMenuBar facade.
            target_sources(SaturnExplorerFrontEnd PRIVATE
                FrontEnd/Platforms/macOS/MacMenuBar.mm)
            set_source_files_properties(FrontEnd/Platforms/macOS/MacMenuBar.mm PROPERTIES
                COMPILE_OPTIONS "-fobjc-arc")
            target_include_directories(SaturnExplorerFrontEnd PRIVATE FrontEnd/Platforms/macOS)
            target_compile_definitions(SaturnExplorerFrontEnd PRIVATE SE_NATIVE_MENUBAR)
            target_link_libraries(SaturnExplorerFrontEnd PRIVATE "-framework AppKit" "-framework Foundation")

            # Dock / Finder icon — the macOS counterpart of the Windows .ico wired via
            # Platforms/Windows/SaturnExplorer.rc. The .icns is generated from that same
            # .ico (see FrontEnd/Platforms/macOS/). Adding it as a target source with a
            # Resources package location makes CMake copy it into the .app's Contents/
            # Resources; MACOSX_BUNDLE_ICON_FILE points CFBundleIconFile at it.
            set(SE_MACOS_ICON "${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/Platforms/macOS/SaturnExplorer.icns")
            target_sources(SaturnExplorerFrontEnd PRIVATE "${SE_MACOS_ICON}")
            set_source_files_properties("${SE_MACOS_ICON}" PROPERTIES
                MACOSX_PACKAGE_LOCATION "Resources")
            set_target_properties(SaturnExplorerFrontEnd PROPERTIES
                OUTPUT_NAME "SaturnExplorer"
                MACOSX_BUNDLE TRUE
                MACOSX_BUNDLE_BUNDLE_NAME "Saturn Explorer"
                MACOSX_BUNDLE_GUI_IDENTIFIER "com.noahsteam.saturnexplorer"
                MACOSX_BUNDLE_BUNDLE_VERSION "1.0"
                MACOSX_BUNDLE_SHORT_VERSION_STRING "1.0"
                MACOSX_BUNDLE_ICON_FILE "SaturnExplorer.icns")

            # Distributable, self-contained .app: at `cmake --install` (or `cpack`) copy the
            # dynamic deps (SDL2, …) into the bundle and rewrite their install names, then
            # optionally code-sign. Off by default (a plain build stays fast + Homebrew-linked);
            # enable with -DSE_MACOS_BUNDLE_LIBS=ON. See Docs/BUILD.md "macOS packaging".
            option(SE_MACOS_BUNDLE_LIBS "macOS: bundle dylibs into the .app (self-contained)" OFF)
            if(SE_MACOS_BUNDLE_LIBS)
                # Default "-" (ad hoc), never "skip": fixup_bundle's install_name_tool edits and the
                # Resources added to the bundle invalidate the linker's ad-hoc signature, and macOS
                # kills an executable whose signature does not verify (Code Signature Invalid).
                set(SE_MACOS_SIGN_IDENTITY "-" CACHE STRING
                    "codesign identity for the .app (e.g. 'Developer ID Application: …'); '-' = ad hoc")
                install(TARGETS SaturnExplorerFrontEnd BUNDLE DESTINATION .)
                set(SE_APP_PATH "\${CMAKE_INSTALL_PREFIX}/SaturnExplorer.app")

                # Homebrew's sdl2 is now sdl2-compat: a libSDL2 that dlopens libSDL3 at run time
                # (from @loader_path first). fixup_bundle follows load commands only, so it never
                # sees SDL3 and the bundle dies with "Failed loading SDL3 library" on any Mac
                # without Homebrew's sdl3. Detect the shim and copy SDL3 in beside libSDL2.
                set(SE_BUNDLE_EXTRA_LIBS "")
                # SDL2_LIBRARIES may hold a path or an imported target (SDL2::SDL2), by SDL version.
                set(se_sdl_files "")
                foreach(item ${SDL2_LIBRARIES})
                    if(TARGET ${item})
                        get_target_property(se_loc ${item} LOCATION)
                        if(se_loc)
                            list(APPEND se_sdl_files "${se_loc}")
                        endif()
                    else()
                        list(APPEND se_sdl_files "${item}")
                    endif()
                endforeach()
                foreach(lib ${se_sdl_files})
                    if(lib MATCHES "\\.dylib$" AND EXISTS "${lib}")
                        file(STRINGS "${lib}" se_sdl3_refs REGEX "libSDL3" LIMIT_COUNT 1)
                        if(se_sdl3_refs)
                            get_filename_component(se_sdl_dir "${lib}" DIRECTORY)
                            find_library(SE_SDL3_LIBRARY NAMES SDL3
                                HINTS "${se_sdl_dir}" /opt/homebrew/lib /usr/local/lib)
                            if(NOT SE_SDL3_LIBRARY)
                                message(FATAL_ERROR "${lib} is sdl2-compat, which loads SDL3 at run time, "
                                    "but no libSDL3 was found to bundle (brew install sdl3)")
                            endif()
                            get_filename_component(se_sdl3_real "${SE_SDL3_LIBRARY}" REALPATH)
                            # Named as sdl2-compat looks for it: @loader_path/libSDL3.dylib.
                            install(FILES "${se_sdl3_real}"
                                DESTINATION "SaturnExplorer.app/Contents/Frameworks"
                                RENAME "libSDL3.dylib"
                                PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ WORLD_READ)
                            set(SE_BUNDLE_EXTRA_LIBS "${SE_APP_PATH}/Contents/Frameworks/libSDL3.dylib")
                            message(STATUS "SaturnExplorer: ${lib} is sdl2-compat; bundling ${se_sdl3_real}")
                            break()
                        endif()
                    endif()
                endforeach()

                # fixup_bundle follows the exe's dylib dependencies; the dir hints resolve
                # Homebrew/@rpath libraries on both Apple-silicon and Intel prefixes. Extra libs
                # (SDL3 above) get their install names rewritten too.
                install(CODE "
                    include(BundleUtilities)
                    set(BU_CHMOD_BUNDLE_ITEMS ON)
                    fixup_bundle(\"${SE_APP_PATH}\" \"${SE_BUNDLE_EXTRA_LIBS}\" \"/opt/homebrew/lib;/usr/local/lib\")
                ")

                # Hardened runtime only with a real identity. It turns on library validation, which
                # requires every loaded dylib to share the executable's Team ID; ad hoc there is no
                # Team ID, so dyld refuses the bundled libSDL2 ("different Team IDs"). Notarisation
                # requires the hardened runtime, and a Developer ID gives everything one Team ID.
                if(SE_MACOS_SIGN_IDENTITY STREQUAL "-")
                    set(SE_SIGN_OPTIONS "")
                else()
                    set(SE_SIGN_OPTIONS "--timestamp --options runtime")
                endif()
                # A requested signature that was not produced must fail the install (and so the
                # package): an unsigned bundle shipped as signed is worse than no bundle. The result
                # is checked, then the signature is verified rather than assumed.
                install(CODE "
                    separate_arguments(se_sign_opts UNIX_COMMAND \"${SE_SIGN_OPTIONS}\")
                    execute_process(COMMAND codesign --force --deep \${se_sign_opts}
                            --sign \"${SE_MACOS_SIGN_IDENTITY}\" \"${SE_APP_PATH}\"
                        RESULT_VARIABLE se_sign_rc ERROR_VARIABLE se_sign_err)
                    if(NOT se_sign_rc EQUAL 0)
                        message(FATAL_ERROR \"codesign failed (\${se_sign_rc}): \${se_sign_err}\")
                    endif()
                    execute_process(COMMAND codesign --verify --deep --strict \"${SE_APP_PATH}\"
                        RESULT_VARIABLE se_verify_rc ERROR_VARIABLE se_verify_err)
                    if(NOT se_verify_rc EQUAL 0)
                        message(FATAL_ERROR \"The signed bundle does not verify (\${se_verify_rc}): \${se_verify_err}\")
                    endif()
                ")
                # `cpack -G DragNDrop` then produces a .dmg of the finished bundle.
                set(CPACK_GENERATOR "DragNDrop")
                set(CPACK_PACKAGE_NAME "SaturnExplorer")
                set(CPACK_PACKAGE_FILE_NAME "SaturnExplorer-macos")
                include(CPack)
            endif()
        endif()
    else()
        message(STATUS
            "SaturnExplorer: no SDL2/OpenGL found — configuring Core + savestate "
            "driver only. Use `emcmake cmake` for the web app, or install SDL2 for "
            "a native desktop build.")
    endif()
endif()

# Every frontend target consumes the generated BuildInfo.h and must be (re)generated
# before it compiles UpdateChecker.cpp.
if(TARGET SaturnExplorerFrontEnd AND NOT EMSCRIPTEN)
    target_include_directories(SaturnExplorerFrontEnd PRIVATE ${SE_NLOHMANN_JSON_DIR})
endif()
if(TARGET SaturnExplorerFrontEnd)
    add_dependencies(SaturnExplorerFrontEnd SaturnExplorerBuildInfo)
    target_include_directories(SaturnExplorerFrontEnd PRIVATE ${SE_BUILDINFO_DIR})
endif()

# The decompiler's sources join the two desktop frontends (Win32 and SDL2), never the web one,
# where SE_ENABLE_DECOMPILER is forced off. SE_ENABLE_DECOMPILER=1 is what later steps compile
# the panel under; FrontEnd.vcxproj defines the same for the MSBuild path.
if(TARGET SaturnExplorerFrontEnd AND SE_ENABLE_DECOMPILER)
    target_sources(SaturnExplorerFrontEnd PRIVATE ${SE_DECOMPILER_SOURCES} ${SE_DECOMPILER_UI_SOURCES})
    target_compile_definitions(SaturnExplorerFrontEnd PRIVATE SE_ENABLE_DECOMPILER=1)
    target_link_libraries(SaturnExplorerFrontEnd PRIVATE SaturnExplorerGhidraDecomp)
endif()

# Licence texts that must travel with the binary: Apache-2.0 requires Ghidra's LICENSE and NOTICE
# in every distribution of the engine; zlib, Dear ImGui (MIT), nlohmann/json (MIT) and the two
# embedded fonts (IPA, OFL) ask for their notices too. The About dialog's "Third-party" list names
# the same set. In the macOS
# bundle they are resources (so the signature seals them); beside the Windows exe, a folder.
if(TARGET SaturnExplorerFrontEnd AND NOT EMSCRIPTEN)
    set(SE_LICENSE_FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/third_party/imgui/LICENSE.txt|imgui"
        "${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/third_party/fonts/LICENSE-IPAfont.txt|fonts"
        "${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/third_party/fonts/LICENSE-Liberation.txt|fonts"
        "${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/third_party/zlib/LICENSE|zlib"
        "${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/third_party/nlohmann-json/LICENSE.MIT|nlohmann-json")
    if(SE_ENABLE_DECOMPILER)
        list(APPEND SE_LICENSE_FILES
            "${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/third_party/ghidra-decompiler/LICENSE|ghidra-decompiler"
            "${CMAKE_CURRENT_SOURCE_DIR}/FrontEnd/third_party/ghidra-decompiler/NOTICE|ghidra-decompiler")
    endif()
    foreach(entry ${SE_LICENSE_FILES})
        string(REPLACE "|" ";" parts "${entry}")
        list(GET parts 0 file)
        list(GET parts 1 folder)
        if(APPLE)
            target_sources(SaturnExplorerFrontEnd PRIVATE "${file}")
            set_source_files_properties("${file}" PROPERTIES
                MACOSX_PACKAGE_LOCATION "Resources/licenses/${folder}")
        else()
            get_filename_component(name "${file}" NAME)
            add_custom_command(TARGET SaturnExplorerFrontEnd POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:SaturnExplorerFrontEnd>/licenses/${folder}"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${file}"
                        "$<TARGET_FILE_DIR:SaturnExplorerFrontEnd>/licenses/${folder}/${name}"
                VERBATIM)
        endif()
    endforeach()
endif()

# The viewer-only web build compiles the front end WITHOUT SE_ENABLE_LIVE, and nothing on the desktop
# does: code that names a live-only member (the recorder, the scrub view) outside the guard built
# everywhere CI looks and broke only there (the Profiler did, for two releases). This compiles App.cpp,
# where every such member lives, once more with the definition removed and everything else the same,
# so that mistake fails the ordinary build. It links nothing and ships nothing.
if(TARGET SaturnExplorerFrontEnd AND NOT EMSCRIPTEN)
    add_library(SaturnExplorerFrontEndNoLiveCheck OBJECT FrontEnd/src/App.cpp)
    target_include_directories(SaturnExplorerFrontEndNoLiveCheck PRIVATE
        $<TARGET_PROPERTY:SaturnExplorerFrontEnd,INCLUDE_DIRECTORIES>)
    target_compile_definitions(SaturnExplorerFrontEndNoLiveCheck PRIVATE
        $<FILTER:$<TARGET_PROPERTY:SaturnExplorerFrontEnd,COMPILE_DEFINITIONS>,EXCLUDE,^SE_ENABLE_LIVE$>)
    target_compile_options(SaturnExplorerFrontEndNoLiveCheck PRIVATE
        $<TARGET_PROPERTY:SaturnExplorerFrontEnd,COMPILE_OPTIONS>)
    add_dependencies(SaturnExplorerFrontEnd SaturnExplorerFrontEndNoLiveCheck)
endif()
