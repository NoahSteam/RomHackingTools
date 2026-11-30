# Panel guides plan

Web guides for Saturn Explorer's panels, modelled on `web/guides/profiler-reference.html`.
Nine pages, in priority order. Each is a separate deliverable: finish, verify and hand over one
before starting the next.

## Rules for every page

**Shell.** Start each page as a copy of `web/guides/profiler-reference.html` and replace only the
content. Keep, unchanged: the whole `<style>` block (fonts, colour variables, light and dark themes),
the theme switch and sidebar script, the `page-layout` / `aside.sidebar` / `nav.toc` structure with
`data-section` items and nested `ul.subsections`, the `← All guides` back link, the kicker line
(`Saturn Explorer · <panel> · reference`), the lede, and the "Click any screenshot to open it at full
size" note. If a page needs a new style, add it at the end of the block and say so in the hand-over.
Do not link external fonts, scripts or stylesheets: pages stay self-contained.

**Section order.** Every page uses the same skeleton, so a reader who knows one knows them all:

1. Quick start: the three or four things most people came for, as short steps.
2. Open the panel: the menu path, and what it needs (a live emulator, a loaded dump, a paused CPU).
3. Panel tour: one annotated screenshot of the whole panel with yellow numbered boxes, and a numbered
   list saying what each part is.
4. One section per area of the panel (toolbar, columns, tabs), each with its own cropped screenshot.
5. Right-click menu: every item, in menu order, one line each, with a screenshot of the open menu.
6. Tasks: "How do I ..." recipes that string the controls together.
7. Messages and troubleshooting: every empty-state and error text the panel can show, what causes it,
   what to do. Screenshot the common ones.
8. Glossary.

The sidebar lists exactly these sections; sub-headings with an `id` go in `ul.subsections`.

**Writing.** Plain, second person, present tense. Name controls exactly as the app labels them. Say
what a control does and when you would use it, not how it is implemented. Describe only what you
have seen the real app do: read the panel's source for the full list of controls and messages, then
confirm each one in the running app. If the app and this plan disagree, the app wins; note the
difference in the hand-over.

**Screenshots.**
- Store in `web/guides/img/<page-name>/`, PNG, cropped to the panel, dark theme, same window scale
  as the profiler shots.
- Annotate the same way as the profiler guide: yellow numbered boxes for tours, a yellow box around
  the one thing a detail shot is about.
- Every `<img>` has `width`, `height`, a full descriptive `alt`, and is wrapped in
  `<a class="full" href="..." title="Open full size">`.
- Use V1 (the validation program) or other freely distributable content. Do not publish a commercial
  game's graphics, text or code listings. Where a guide cannot be illustrated without game content
  (graphics viewers, disc explorer), stop and ask the user which content to use.
- Standing constraints still apply: scratch `%APPDATA%`, nothing under the user's `sav`/`mcs`, no
  BIOS or disc downloads, window kept left of x = 1380.

**Wiring.** For each new page: add a card to `web/guides/index.html`, a line to
`web/guides/README.md`, a link from the matching section of `web/guides/features.html`, and a link
from the related `Docs/*.md` guide if one exists. Cross-link sibling pages where a task crosses
panels (for example SH-2 → Decompiler → Breakpoints).

**Help menu.** Each page ships with its own entry in the Help → Guides submenu, named `<Panel> Reference (web)...`,
grouped with `Hardware Guides (web)...` and the existing `Profiler Reference (web)...`, in the page order of
this plan. A new page only adds a `PanelGuideList` row; all three menus list that table inside Guides. Follow
that entry in all three places it lives: the ImGui menus and command handler in `FrontEnd/src/App.cpp`
(`TopBarCommandType::OpenProfilerReference`, opened from `kGuidesSiteUrl`), the Windows native menu
(`FrontEnd/Platforms/Windows/Win32MenuBar.cpp`) and the macOS native menu
(`FrontEnd/Platforms/macOS/MacMenuBar.mm`). Prefer one command carrying the page name over a new
command type per page. Add an entry only in the same change as its page, so no entry opens a missing
page. Check the Windows entry opens the right page; macOS is checked by CI building it.

**Hand-over.** Per page: the branch and commit, the list of screenshots, anything in the app that
looked wrong while documenting it (report it, do not document around it), and anything left out and
why. Ask the user before pushing, as usual.

## 1. `sh2-reference.html` — SH-2 Assembly panel

Source: `FrontEnd/src/AssemblyPanel.*`, `Docs/Codebase/Systems/Debugger.md`.

- Quick start: go to an address, set a breakpoint, step, jump to the decompiled function.
- Open the panel; master and slave CPU selection; what changes when the emulator runs or is paused.
- Panel tour: address bar and navigation history, CPU selector, follow-PC control, the listing
  columns (breakpoint gutter, address, bytes, mnemonic, operands, comment or label), the PC marker.
- Reading the listing: labels and function names, branch targets, literal-pool values, delay slots,
  data shown between functions, how unknown bytes appear.
- Navigation: Goto, back and forward, following a branch or call, follow PC, keyboard shortcuts.
- Running and stepping: Run, Pause, Step Into, Step Over, Step Out, Run to cursor; what "fresh pause"
  shows and why the PC can sit a few bytes ahead while free-running.
- Breakpoints from the listing: click in the gutter, conditional or disabled states and their marks.
- Right-click menu, item by item: Goto Decompiled Function, Goto Decompiled Line, Export SH-2
  Function, Export Decompiled Code, and every other item present.
- Exports: what each file contains, the file name it suggests, exporting while the game runs.
- Labels, comments and renaming a function, if the panel offers them.
- Tasks: find who calls a function (References), follow a value into Memory, patch an instruction
  if supported.
- Messages and troubleshooting. Glossary (PC, PR, delay slot, literal pool, master/slave).

## 2. `decompiler-reference.html` — Decompiler panel

Source: `FrontEnd/src/DecompilerPanel.*`, `Docs/DECOMPILER_GUIDE.md` (this page replaces nothing
there; link both ways).

- Quick start: decompile the function at the PC, click a line to see its assembly, rename a variable.
- Open the panel; what it needs (memory to read; works paused or running).
- Panel tour: function header, the C listing, marks in the margin, status line, toolbar.
- How to read the output: variable and parameter names, register and stack variables, types the
  decompiler guessed, hardware register names, the warning comments it emits and what each means.
- Linking with assembly: line ↔ address, Goto Decompiled Line, the highlighted current line when
  paused.
- Stale and refreshed results: what the stale mark means, when the panel re-decompiles, what happens
  when memory changes or the source switches (live ↔ dump).
- Variable inspection while paused: values shown, when a value is unavailable and why.
- Renames, types and other edits the panel supports; where they are saved.
- Export Decompiled Code: contents of the `.c` file, its header comment, file name.
- Limits, stated plainly: what it cannot recover, when to trust the assembly instead.
- Messages and troubleshooting (every failure text). Glossary.

## 3. `memory-reference.html` — Memory panel

Source: the Memory panel in `FrontEnd/src/App.cpp`, `Docs/Codebase/Systems/MemoryAndHistory.md`.

- Quick start: go to an address, change a byte, add a watch, break when a byte is written.
- Open the panel; the memory regions it can show and their address ranges (work RAM high and low,
  VDP1 and VDP2 VRAM, colour RAM, sound RAM, others present).
- Panel tour: address bar, region selector, hex grid, text column, display options, status line.
- Display options: bytes per row, grouping (8/16/32-bit), big-endian reading, text encoding.
- Editing: typing over bytes, what happens live versus on a static dump, undo if present.
- Change highlighting and what the colours mean.
- Right-click menu, item by item: add breakpoint or memory breakpoint, add watch, go to in SH-2
  Assembly, copy, and every other item present.
- Tasks: find a value you see on screen, watch a variable over time, find what writes an address
  (link to Breakpoints and Access Log).
- Messages and troubleshooting. Glossary (work RAM, VRAM, endianness, cache-through addresses).

## 4. `debugging-reference.html` — Breakpoints, Tracepoints, Access Log, Call Stack, Registers, Watch, Log

Source: `FrontEnd/src/Debug/*`, `Docs/EXECUTION_ACTIONS.md`, `Docs/CALL_STACK.md`. One page because
these panels are used together; each panel gets its own top-level section and tour screenshot.

- Quick start: stop at an address, stop when memory is written, see how you got here.
- Breakpoints: the row layout, types (execute, read, write, read/write), byte count, enable box, Go
  and X buttons, right-click Edit... and Delete, the Edit Breakpoint dialog, conditions, Clear All.
- Tracepoints and execution actions: logging without stopping, the format a tracepoint prints.
- Access Log: starting a watch on a range, the columns, what ends a watch.
- Call Stack: live stack versus recorded stack, the split view, jumping to a frame.
- Registers: every group shown, editing a value, change highlighting.
- Watch: adding an expression or address, types and formats.
- Log: what is written there, filtering, clearing, saved-file messages.
- Tasks: "who writes this address", "why did this function run", "log every call without stopping".
- Messages and troubleshooting. Glossary.

## 5. `memory-tools-reference.html` — RAM Search, Memory Compare, Data Search, Structs

Source: the matching panels, `Docs/MemoryCompare/`.

- Quick start: find the address of a value that changes (lives, timer, position).
- RAM Search: value size, the comparison choices, narrowing passes, results list, sending a result
  to Memory or Watch.
- Memory Compare: taking snapshots, the difference view, frame labels.
- Data Search and its Results panel: searching for bytes, text and values; scope.
- Structs: defining a struct, applying it at an address, reading fields live.
- Tasks, messages and troubleshooting, glossary.

## 6. `input-and-rewind-reference.html` — Input Recording, Input Timeline, Input Queue, Macros, Current Input, rewind and save states

Source: the input panels, `Docs/PlayFromHereVerification.md`, `Integration/Mednafen/README.md`
("Rewind").

- Quick start: record input, scrub back, play from an earlier frame.
- Each panel as its own section with a tour screenshot.
- Scrubbing the timeline: what every other panel shows while scrubbed, Play From Here, timelines
  after a rewind.
- Save states and slots.
- Macros: recording, editing and replaying.
- Tasks, messages and troubleshooting, glossary.

## 7. `graphics-viewers-reference.html` — VDP1 Command List, Texture Viewer, VRAM Map, Palette Viewer, Color RAM, VDP Output, VDP1/VDP2 Table, 3D View, Selected Object

The existing `vdp1.html` and `vdp2.html` explain the hardware; this page explains the panels and
links to them for the theory. **Ask the user what content to screenshot before starting.**

- Quick start: find the sprite you see on screen and export its texture.
- One section per panel with a tour screenshot; selection linking between panels (Selected Object).
- Layer isolation in VDP Output; exporting images and layers.
- Tasks, messages and troubleshooting, glossary.

## 8. `disc-reference.html` — Disc Explorer, Find in Game Files

Source: `Docs/Codebase/Systems/DiscAndPatching.md`. **Ask the user what content to screenshot.**

- Quick start: open a disc, find a file, extract it.
- Tree and file list, file details, extracting and replacing files, searching inside files and the
  Results panel, patching workflow.
- Tasks, messages and troubleshooting, glossary.

## 9. `sound-reference.html` — Sound (SCSP), Sound CPU (68K)

The existing `audio.html` covers the hardware; this page covers the panels.

- Quick start: see which slot is playing a sound and mute the rest.
- Slot list and per-slot fields, mute and solo, waveform or level displays, the 68000 view.
- Tasks, messages and troubleshooting, glossary.
