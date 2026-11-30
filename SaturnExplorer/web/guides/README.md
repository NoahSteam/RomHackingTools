# Hardware guides — canonical source

These self-contained HTML files **are the source of truth** for the Saturn hardware field
guides (audio, VDP1, VDP2). Edit the content here.

- `index.html` — landing page linking the three guides and the feature tour.
- `audio.html`, `vdp1.html`, `vdp2.html` — the hardware guides (inline CSS/JS, no external
  requests, theme-aware via `prefers-color-scheme`).
- `features.html` — a tour of the Saturn Explorer app itself: every panel, tool, and workflow.
- `profiler.html` — how the profiler works and how its numbers were verified.
- `profiler-reference.html` — the Profiler panel field by field, with annotated screenshots from
  `img/profiler/` (keep screenshots cropped to the panel). Saturn Explorer's
  Help > Guides > Profiler Reference (web) opens it on the published site.
- `sh2-reference.html` — the SH-2 Assembly panel part by part, with screenshots from `img/sh2/`.
  Help > Guides > SH-2 Assembly Reference (web) opens it.
- `decompiler-reference.html` — the SH-2 Pseudocode (decompiler) panel, with screenshots from
  `img/decompiler/`. Help > Guides > SH-2 Pseudocode Reference (web) opens it.
- `memory-reference.html` — the Memory panel (hex view and editor), with screenshots from `img/memory/`.
  Help > Guides > Memory Reference (web) opens it.
- `debugging-reference.html` — the Breakpoints, Tracepoints, Access Log, Call Stack, Registers, Watch and
  Log panels, with screenshots from `img/debugging/`. Help > Guides > Debugging Reference (web) opens it.
- `memory-tools-reference.html` — RAM Search, Memory Compare, Data Search and Structs, with screenshots from
  `img/memory-tools/`. Help > Guides > Memory Tools Reference (web) opens it.
- `input-and-rewind-reference.html` — the Controller and its input tools, the rewind timeline with Play From
  Here, and save states, with screenshots from `img/input-rewind/`. Help > Guides > Input and Rewind Reference (web)
  opens it.

The panel reference pages share one shell (styles, sidebar, section order); start a new one as a copy of
`profiler-reference.html`. Each has a Help-menu entry, listed in `PanelGuideList()` in
`FrontEnd/src/NativeMenu.cpp`; add the entry in the same change as the page.

The `../../Docs/AUDIO_GUIDE.md`, `../../Docs/VDP1_GUIDE.md`, and `../../Docs/VDP2_GUIDE.md` are
thin pointer stubs, not copies — so there is nothing to keep in sync.

## Publishing

`.github/workflows/saturn-explorer-guides.yml` deploys this folder to GitHub Pages on every push to
`master` that touches it; `index.html` is the site root. Each page is also self-contained: open it in a browser.

No build step — just edit an HTML file and push.
