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
looking unrelated, and the name alone does not say which memory the function is in.

## Decision

The panels adopt the decompiler's spelling. An unnamed function is `func_0x0600e882` everywhere
(lowercase hex, eight digits, `0x`), and `bios_0x00000600` for an address in the BIOS ROM. `sub_`
is no longer printed. The decompiler engine and its pinned outputs do not change.

## Changes

1. **One function makes the name.** A new header, `FrontEnd/src/Debug/DefaultFunctionName.h`:
   `DefaultFunctionName(address)`.
   - The address is first reduced with `CanonicalAddress` from `Sh2Address.cpp` (the portable layer
     `decomp::CanonicalAddress` is an alias of; reuse it, do not copy it), so `0x2600E882` and
     `0x0600E882` both give `func_0x0600e882` and one function never has two default names. This is
     the identity the engine registers functions under. An address `CanonicalAddress` rejects (the
     cache array, on-chip partitions) is formatted as given.
   - BIOS naming is an **address policy**: a canonical address in the BIOS ROM range
     (`0x00000000`-`0x0007FFFF`) gives `bios_0x%08x`, everything else `func_0x%08x`. This is
     deliberately not the engine's `InBios`, which also requires a captured BIOS region holding the
     address: a panel has no snapshot to ask, and the address alone says where the code lives. The
     engine's behaviour is untouched: with no BIOS image a call into that range stays opaque in
     decompiled C (`TestFixture1b`), and no pinned engine output changes.
2. **Callers.** `FunctionNames::NameOf`, `FunctionExport.cpp`'s `DisplayName`, and the Profiler's
   fallback all call it. No other front-end code may format a default name: a test greps
   `FrontEnd/src` for `"sub_%`, `"func_0x%` and `"bios_0x%` outside the header. The engine's own
   formatters are exempt and unchanged: `BiosFunctionName` in `Sh2Decompiler.cpp` and Ghidra's
   `Architecture::nameFunction`.
3. **A user name belongs to the function, not to one spelling of its address.** The engine
   canonicalises user-name keys; `FunctionNames` works on the exact address. One policy now covers
   lookup, rename and clear. A function's *alias family* is every stored key with the same
   `CanonicalAddress` (cached, cache-through, and high work RAM repeats).
   - **Lookup** (`NameOf`, `HasName`, and what `All()`-based readers such as the symbol lookup and
     `FunctionContaining` see): the family's name. When the family holds several non-empty names
     (only possible from a loaded or imported file), the one stored under the highest key wins.
     That is the name the decompiler registers: it walks the map in key order and a later key
     replaces an earlier one (`Sh2Decompiler.cpp` around 14263). So the panels and decompiled C
     always agree.
   - **Rename** at any address of the family: every key of the family is erased, then the new name
     is stored under the address the rename was made at. An older alias can never override the edit.
   - **Clear** (an empty name): every key of the family is erased, so the default name returns at
     every spelling.
   - **Load and import** leave keys as they are in the file; nothing is rewritten until the user
     edits that function. A conflict in a file is resolved by the lookup rule, not reported.
   - An address `CanonicalAddress` rejects is its own family of one.
4. **Name to address** (`FrontEnd/src/Debug/FunctionSymbol.h`, the SH-2 assembler's symbol lookup).
   Order, first match decides:
   1. *Reserved spellings.* Text of the form `func_0x` or `bios_0x` plus exactly eight hex digits
      (prefix and digits in any case) always means that address. If a user name with that text,
      compared without regard to case, is stored for a **different** canonical address, the lookup
      is refused and lists both addresses. Stored for the same canonical address (including through
      a mirror) it is simply that address.
   2. *User names*, exact and case-sensitive as today. One match resolves; several are refused with
      the addresses listed, as today. This still comes before the old `sub_` spellings, so a stored
      name `sub_00ABCD` keeps overriding the default reading (`FunctionSymbolTests` pins that).
   3. *Old default spellings*, `sub_XXXXXX` (24 bits, the present rules) and `sub_XXXXXXXX`, because
      they are in users' notes and copied listings.
   - Error text names the new spelling.
   - The check is at lookup, not only in the Rename dialog, because imported and existing symbol
     files never pass through that dialog.
5. **Rename Function.** Its field stays **blank** for an unnamed function (it is today: `App.cpp`
   around 3528 and 5789), so confirming the dialog cannot store a generated default as a user name.
   New: typing a reserved spelling that belongs to a different function shows an error and does not
   save. This is feedback only; item 4 is the guarantee.
6. **Text in the UI.** Profiler Function-header tooltip, the `at ...` tooltip, and any other string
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

- `DefaultFunctionName`: high and low work RAM; the cache-through mirror; high work RAM repeats
  (`07F0....` and `27F0....`); an address `CanonicalAddress` rejects; an odd address; BIOS at
  `0x00000600` and through `0x20000600`; the last BIOS address and the first one past it.
- BIOS and the engine: with no BIOS image, with a partial image (the loader accepts one smaller than
  512 KiB) and with a full one, the engine's output is what it was (the opaque call, the pinned
  `bios_0x` names); the panels' name for the same address is `bios_0x...` in all three.
- `FunctionNamesTests`, `FunctionExportTests`, `FunctionSymbolTests`, `ProfilerPanelTests`,
  `LoaderFuzzTests`: expectations move to the new spelling; none removed or weakened.
- Symbol lookup: `func_0x`/`bios_0x` resolve in upper, lower and mixed case; old `sub_` spellings
  still resolve; a stored `sub_00ABCD` still wins; a stored reserved spelling for a different
  address is refused with both listed, including when it differs only by case and when it arrives
  from an imported symbol file; the same function stored through its mirror resolves.
- Alias families, each through save and reload of `saturn_functions.txt`:
  - a name stored at the cache-through address shows at the cached address in `NameOf`, the Profiler
    row and the Call Stack frame;
  - rename from the opposite mirror leaves one key, the new name at both spellings;
  - clear from the opposite mirror leaves no key, the default name at both spellings (the case
    `{2600E882: "Old"}`, clear at `0600E882`);
  - a file with different names at the cached and cache-through keys: the highest key's name shows
    everywhere and equals the name in decompiled C; a rename then leaves one key;
  - a high work RAM repeat (`07F0....`) as the stored key, read and edited through `06......`.
- One unnamed function shows the same text in the Profiler row, the Call Stack frame and the
  Pseudocode header.
- Rename Function: the field is blank for an unnamed function; a colliding reserved spelling is not
  saved.
- The formatter grep of item 2.
- Full `ctest` serially, and `SaturnExplorerFrontEndNoLiveCheck` and the web build still compile.

## In-app check (Windows, scratch settings)

One unnamed function, seen in every place: Profiler row, Call Stack frame, Rename Function's
field (blank), Export SH-2 Function and Export Decompiled Code (file name, header, label), the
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
