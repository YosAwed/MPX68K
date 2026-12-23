# Repository Guidelines

## Project Structure & Module Organization
- `X68000 Shared/`: Cross‑platform Swift code (GameScene, FileSystem, X68Logger, X68Security, px68k core).
- `X68000 macOS/`: macOS UI, app lifecycle, menus, entitlements; SwiftUI panels hosted via `NSHostingView` (`SoftwareKeyboard.swift`, `MonitorView.swift`, `CRTSettingsPanel` in `GameViewController.swift`).
- `c68k/`: Xcode project for the C68K CPU emulator, a reference core the app does not link (the app compiles Musashi from `X68000 Shared/px68k/m68000/musashi/`).
- `zsrc/`: Standalone C++ X68000Z emulator sources.
- `build/`: Generated archives/packages; do not edit by hand. See `README.md` and `ARCHITECTURE.md` for deeper context.

## Build, Test, and Development Commands
- Open in Xcode: `open X68000.xcodeproj` (primary workflow; run the “X68000 macOS” scheme with ⌘R).
- Core tests: `make -C tests/core` and `make -C tests/core musashi` (the app's CPU core). The app needs no library built first.
- Debug build: `xcodebuild -project X68000.xcodeproj -scheme "X68000 macOS" -configuration Debug build`.
- Release/archiving: adjust `-configuration Release` or add `archive` as needed.

## Coding Style & Naming Conventions
- Swift/C/C++ all use 4‑space indentation, no tabs; match surrounding style and avoid mass reformatting.
- Types use `UpperCamelCase`; functions, properties, and local variables use `lowerCamelCase`.
- Prefer descriptive names over abbreviations; follow existing prefixes such as `X68…`.
- Use `X68Logger` (`debugLog("…", category: .input)`) instead of raw `print`/`NSLog`.

## Testing Guidelines
- There is currently no dedicated automated test target; always build Debug and Release and run the app to exercise core flows (boot, FDD/HDD load, input, rotation).
- When adding tests, use XCTest targets, name suites `*Tests`, and group them logically by feature (e.g., FileSystem, security, input).
- Keep tests deterministic and independent of ROM content paths; document any special setup in the PR description.

## SwiftUI Views & Profiling
- SwiftUI is limited to macOS auxiliary panels (not the SpriteKit viewport): software keyboard (`SoftwareKeyboardModel` polls the core at **30 Hz** but publishes `@Published` changes only when lit keys or LEDs change), Machine Monitor (`MonitorView`), and CRT settings (`CRTSettingsPanel`). Profile those first when chasing unexpected view updates — on the keyboard, one key or LED change re-evaluates the whole key grid, not idle polling.
- On **Xcode 27.3+** / **macOS 26+**, record with the **SwiftUI** instrument only (the old **View Body** / **View Properties** instruments are deprecated/removed). Discover the track path and graph name with `xctrace toc <trace>` (and `xctrace help show`). Export the Cause & Effect Graph with `xctrace show <trace> --track <track-path> --object-graph <graph-name> --seed <node-id> --depth <count> --format markdown` (Mermaid + backtraces for agents) or `--format json` (scripts). Do not invent track paths, graph names, or seed IDs. Full detail lives in `CLAUDE.md` under **SwiftUI Views** and **SwiftUI Profiling**.

## Commit & Pull Request Guidelines
- Use clear, imperative commit messages (e.g., `Fix audio underrun on macOS`, `Refine FDD error handling`).
- Keep PRs focused on a small, coherent set of changes; update `README.md`/`ARCHITECTURE.md` when behavior or architecture changes.
- For UI or UX changes, include short notes and screenshots/video when possible.
- Never commit ROMs or other copyrighted assets; reference expected paths only.

## Security & Agent-Specific Notes
- Always validate user input and file formats; prefer using `X68Security` and existing validation helpers.
- Respect sandboxed file access patterns (FileSystem-based loading) and avoid introducing new global paths.
- AI/code agents should read this file plus `CLAUDE.md` before large refactors and avoid repository-wide rewrites or unsolicited style changes.

