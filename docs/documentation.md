# Documentation maintenance and Doxygen

The canonical navigation is [docs/index.md](index.md). Read the current
[candidate status](candidate_status.md) before using an optional integration.
The [API inventory](api/namespace_workers.md) maps public headers to actual
source declarations; public headers and documented contracts take precedence
over prose summaries. No private implementation header is a public child API.

The native CMake targets are opt-in for rendering; normal library builds do
not require Doxygen. The static check is available independently:

```sh
cmake -S . -B build/doc-reference -DWORKERS_BUILD_DOCS=ON
cmake --build build/doc-reference --target docs
cmake --build build/doc-reference --target docs-check
```

The generated entry point is `build/doc-reference/docs/html/index.html`.
The diagnostic log is `build/doc-reference/docs/warnings.log`. The `docs-check`
target requires both native source checks and an actual HTML entry point with
no Doxygen diagnostic text. `docs_doxygen` is retained as a compatibility alias
when documentation is enabled. None of these targets builds the Workers library.
The Doxygen version string follows the CMake project version. The current-page
inventory selects active Markdown sources. The native checker stages these
pages under the build directory, assigning explicit Doxygen page IDs and
HTML links to current pages and their referenced sections. The checker verifies
all generated page files, section anchors and source-page link edges. The
Doxygen groups header is rendered from a copy with a narrowly corrected
comment; the original public header is unchanged.
References to non-rendered documents and headers become local source snapshots
under `html/source/`; the original repository files are never edited by the
renderer. Referenced source files are shown as source snapshots, not promoted to API guidance. The rendered
check requires every staged source reference to be present in HTML and every
asset to match the staged bytes. Do not commit generated HTML as source.

For source-only checks (Doxygen not needed):

```sh
cmake -S . -B build/doc-static
cmake --build build/doc-static --target docs-static-check
```

The C++20 checker validates relative Markdown link destinations outside code
fences and the exact public source-header inventory. It does not validate
external URLs or prove semantic documentation completeness; the rendered
check verifies the staged page/section targets.


Optional installation: configure additionally with `WORKERS_INSTALL_DOCS=ON`,
build `docs-check`, then run `cmake --install build/doc-reference --component Documentation`.
HTML is installed under `${CMAKE_INSTALL_DATADIR}/Workers/docs/html/`.
The default package remains unchanged. Missing Doxygen when enabled is a
configuration error; missing generated HTML when requested is an install error.
