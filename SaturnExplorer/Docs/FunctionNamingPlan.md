# One default name for an unnamed function

A function with no user name is shown two ways today, and they read as two different things:

| Where | Today | Made by |
|---|---|---|
| Call Stack, Profiler, Rename Function, frame labels | `sub_00E882` | `FunctionNames::NameOf` (`FrontEnd/src/Debug/CallStack.cpp`) |
| Export SH-2 Function / Export Decompiled Code: file name, header, label | `sub_00E882` | `DisplayName` (`FrontEnd/src/Debug/FunctionExport.cpp`) |
| Profiler row whose name lookup is missing | `sub_0600E882` | `ProfilerPanel.cpp` fallback |
| Decompiled C, Pseudocode header | `func_0x0600e882` | the Ghidra engine |
| A BIOS function in decompiled C | `bios_0x00000600` | `BiosFunctionName` (`Sh2Decompiler.cpp`) |

`sub_` keeps only the low 24 bits, so `sub_00E882` sits beside `at 0600C0F0` and `func_0x0600e868`
looking unrelated, and a function at `0020E882` would get the same name as one at `0600E882`.

## Decision

The panels adopt the decompiler's spelling. An unnamed function is `func_0x0600e882` everywhere
(lowercase hex, eight digits, `0x`), and `bios_0x00000600` for an address in the BIOS ROM. `sub_`
is no longer printed. The decompiler engine and its pinned outputs do not change.

## Changes

1. **One function makes the name.** A new header, `FrontEnd/src/Debug/DefaultFunctionName.h`, with no
   dependency on the decompiler (the web build has none): `DefaultFunctionName(address)`.
   - The address is first reduced to the one spelling the decompiler uses for it (the cached
     work-RAM address: `0x2600E882` and `0x0600E882` both give `func_0x0600e882`), so one function
     never has two default names. Use the same rule as `decomp::CanonicalAddress`; where that is not
     built, the header carries the equivalent rule and a test pins the two against each other.
   - BIOS ROM addresses (`0x00000000`-`0x0007FFFF`) give `bios_0x%08x`; everything else `func_0x%08x`.
2. **Callers.** `FunctionNames::NameOf`, `FunctionExport.cpp`'s `DisplayName`, and the Profiler's
   fallback all call it. No other code may format a default name: a test greps the sources for
   `"sub_%` and `"func_0x%` outside the header.
3. **Name to address** (`FrontEnd/src/Debug/FunctionSymbol.h`, the SH-2 assembler's symbol lookup).
   - New: `func_0xXXXXXXXX` and `bios_0xXXXXXXXX` (eight hex digits, any case) resolve to that address.
   - Kept: `sub_XXXXXX` (24 bits, the present rules) and `sub_XXXXXXXX`, because they are in users'
     notes and copied listings. A user name still wins over every default spelling.
   - Error text names the new spelling.
4. **A user name that looks like a default.** Rename Function accepts any text today. Naming some
   other function `func_0x06001000` would make that name mean two addresses. The lookup already
   refuses a name that matches more than one function and lists them; extend that check so a user
   name equal to another address's default spelling is reported the same way, never silently
   resolved to either.
5. **Text in the UI.** Profiler Function-header tooltip, the `at ...` tooltip, and any other string
   that says `sub_`.

## What is not changed

- Saved files. `saturn_functions.txt` holds only names the user typed; defaults are made on display.
  The implementer confirms nothing else writes a default name to a file that is read back
  (tracepoint and log output, watch labels, layouts, exported symbol maps). If something does, it
  must still load.
- The decompiler engine, its patches and its pinned outputs.
- `at XXXXXXXX` Profiler rows (a code range, not a function) and Call Stack frames whose function
  is unknown.

## Tests

- `DefaultFunctionName`: high and low work RAM, the cache-through mirror, BIOS, an odd address.
- `FunctionNamesTests`, `FunctionExportTests`, `FunctionSymbolTests`, `ProfilerPanelTests`,
  `LoaderFuzzTests`: expectations move to the new spelling; none removed or weakened.
- New: old `sub_` spellings still resolve; `func_0x`/`bios_0x` resolve; a user name colliding with
  a default is refused with both addresses listed; the Profiler row, the Call Stack frame and the
  Pseudocode header of one unnamed function show the same text.
- Full `ctest` serially, and `SaturnExplorerFrontEndNoLiveCheck` and the web build still compile.

## In-app check (Windows, scratch settings)

One unnamed function, seen in every place: Profiler row, Call Stack frame, Rename Function's
prefilled text, Export SH-2 Function and Export Decompiled Code (file name, header, label), the
Pseudocode header. Assemble a branch to `func_0x...`, to the old `sub_...` and to a user name.
Rename the function and confirm every place switches to the name; clear it and confirm the default
returns.

## Docs

`web/guides/profiler-reference.html`, `sh2-reference.html`, `debugging-reference.html`,
`decompiler-reference.html`, `Docs/DECOMPILER_GUIDE.md`, `Docs/CALL_STACK.md`,
`Docs/Codebase/Systems/` pages that mention the default name, the comments in `CallStack.h`,
`FunctionSymbol.h` and `ProfilerPanel.h`; remove the "Naming" entry from `Docs/todo.txt`. Guide
screenshots that show a `sub_` name are retaken on freely distributable content. This file is
deleted in the same change that implements it.
