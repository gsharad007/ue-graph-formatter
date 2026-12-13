# Third-party notices

Graph Formatter's own source remains MIT licensed under [`LICENSE`](LICENSE).

## Blueprint Auto Layout

- Project: <https://github.com/ibrews/blueprint-auto-layout>
- Pinned revision: `de8394f2f83cfc02e4595c6c15e2eb655fae1c55`
- License: MIT
- Vendored license: `Source/GraphFormatter/Private/ThirdParty/BlueprintAutoLayout/LICENSE`
- Scope: callable layout implementation used only by the formatter bakeoff
- Local changes (see `UPSTREAM.md` and the notice at the top of each changed file):
  - optional host-supplied pin-Y resolver hook
  - 2026-12-12, `BlueprintAutoLayout.{h,cpp}`: the exec output pin order lambda is now the free function
    `BlueprintAutoLayoutExecPinPrecedes` so tests can check it, and it no longer orders a pin name before
    itself (strict weak order)
  - 2026-12-12, `BlueprintAutoLayout.cpp`: includes `Runtime/Launch/Resources/Version.h`, so the
    `ENGINE_MAJOR_VERSION` checks select the UE 5.6+ code in every build mode
  - 2026-12-12, `BlueprintAutoLayout.{h,cpp}`: `HadNoExecutionRoots()` reports that a layout found no
    execution root, so the bakeoff can report unsupported input separately from a layout failure

## Adaptagrams/libavoid

- Project: <https://github.com/mjwybrow/adaptagrams>
- Pinned revision: `840ebcff20dbba36ad03a2160edf7cbaf9859984`
- License: LGPL-2.1-or-later
- Vendored license: `Source/GraphFormatterAdaptagrams/Private/ThirdParty/Adaptagrams/LICENSE.LGPL-2.1`
- Scope: object-avoiding orthogonal routing in the separately built and dynamically loaded
  `GraphFormatterAdaptagrams` editor module
- Local changes (LGPL-2.1 section 2(b); each changed file carries a dated notice):
  - `hyperedgeimprover.cpp`: an implicit pointer-to-`bool` conversion is explicit (earlier change; see
    `Source/GraphFormatterAdaptagrams/README.md`)
  - 2026-12-12, `debughandler.h`, `hyperedgeimprover.h`, `mtst.h`: added the includes and forward
    declarations each header needs to compile on its own
  - 2026-12-12, `connector.cpp`, `orthogonal.cpp`: locals that MSVC reports as possibly uninitialised
    (`p_dir_back`, `touchPos`) are initialised
  - 2026-12-12, `geomtypes.cpp`: a local no longer hides the `poly` constructor parameter
  - 2026-12-12, `vpsc.cpp`: the unsatisfied-constraint error throws a string literal instead of a pointer
    into a destroyed temporary; the unused, deprecated `using std::iterator` is removed
  - 2026-12-12, `scanline.{h,cpp}`, `orthogonal.cpp`: scanline events no longer break ties by subtracting
    unrelated pointers; they are sorted with `std::stable_sort`, so ties keep their insertion order

The main MIT module communicates with the Adaptagrams module through Unreal-native value types and a pure module
interface. Adaptagrams implementation types do not cross the DLL boundary.

## elkjs / Eclipse Layout Kernel

- Project: <https://github.com/kieler/elkjs>
- Package: `elkjs@0.12.0`
- Pinned release revision: `ff5771d7165445c42c408bb8a090c8035272218c`
- npm package SHA-1: `7dc1bc71ab8f402d1b6564e2fa509ca1caee276c`
- Upstream license expression: EPL-2.0 OR GPL-3.0-or-later
- Selected license for the unmodified vendored copy: EPL-2.0
- Vendored license: `Resources/ElkJs/package/LICENSE.md`
- Scope: optional, out-of-process ELK Layered layout and orthogonal-routing oracle used only by the formatter
  bakeoff; it is not loaded or linked by the production formatter

The pinned upstream bundle and package metadata are unmodified. GraphFormatter's MIT `run-layout.cjs` launcher
and C++ adapter communicate with it through JSON files.
