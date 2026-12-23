# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

MPX68K is a Sharp X68000 computer emulator for macOS, based on the px68k emulator core. The project bridges low-level C emulation code with modern Swift UI frameworks using SpriteKit. This is a document-based application with deep integration into Apple's ecosystem. (An earlier iOS target was removed in August 2025; the only build target today is macOS.)

## Build Commands

### Building the Project
```bash
# Open in Xcode (primary build method)
open X68000.xcodeproj

# List available schemes and targets
xcodebuild -list -project X68000.xcodeproj

# Build macOS version (the only target)
xcodebuild -project X68000.xcodeproj -scheme "X68000 macOS" -configuration Debug
xcodebuild -project X68000.xcodeproj -scheme "X68000 macOS" -configuration Release

# Clean build artifacts
xcodebuild clean -project X68000.xcodeproj -scheme "X68000 macOS"
```

### Running Tests
Host-side unit tests for the C emulation core live in `tests/core/` and run
on any platform with a C compiler (no Xcode required). CI runs them on Linux:
```bash
make -C tests/core
make -C tests/core musashi
```

### Dependencies
The macOS app compiles its MC68000 core (Musashi) directly, so it has no library to build first.
C68K is kept only as a reference core for the host tests, which compile its sources themselves:
```bash
# Optional: build the C68K static library (the app does not link it)
xcodebuild -project c68k/c68k.xcodeproj -scheme "c68k mac" -configuration Debug
```

## Architecture

### Design Pattern
The project keeps a shared core separated from the platform presentation layer (a layout inherited from the former iOS/macOS dual-target era):
- **X68000 Shared/**: Business logic and emulation core
- **X68000 macOS/**: macOS-specific UI, menu integration, and window management
- **c68k/**: Xcode project for the C68K CPU emulator, a reference core the app does not link

### Core Components
- **GameScene.swift**: Main SpriteKit-based emulation viewport and input handling
- **FileSystem.swift**: Document-based file management with iCloud integration
- **AudioStream.swift**: AVFoundation bridge for C++ audio output
- **X68JoyCard.swift**: Virtual joycard with cross-platform input support
- **px68k/**: Complete X68000 hardware emulation written in C/C++
  - `x68k/`: Hardware components (FDC, SCSI, ADPCM, graphics, CRTC)
  - `m68000/`: MC68000 core: Musashi (`musashi/`, `musashi_adapter.c`); C68K (`c68k/`) for comparison in host tests
  - `fmgen/`: FM sound synthesis engine (C++)
  - `x11/`: Platform abstraction and main emulation loop

### Language Stack and Interoperability
- **Swift**: UI frameworks, file system, audio bridge, input management
- **C**: Core emulation engine (CPU, hardware peripherals, timing)
- **C++**: FM sound synthesis (fmgen), some emulation components
- **Bridging**: Platform-specific bridging headers expose C APIs to Swift
- **CPU core**: Musashi compiled into the app target; edit `m68k_in.c` and regenerate `m68kops.c` (see `musashi/MPX68K.md`)

### Key Frameworks
- **SpriteKit**: Hardware-accelerated rendering and scene management
- **GameplayKit**: GameController integration for external controllers
- **AVFoundation**: Audio processing and output via AudioStream
- **UniformTypeIdentifiers**: Custom UTI declarations for X68000 file formats
- **CloudKit**: iCloud document synchronization (`iCloud.GOROman.X68000.1`)

### Document Architecture
- **File Format Support**: .dim, .xdf, .2hd, .d88 (floppy), .hdf, .hdm (hard disk)
- **Multi-Location Search**: Documents, Inbox, legacy paths for ROM discovery
- **Security-Scoped Resources**: Proper sandboxed file access on macOS
- **ROM Management**: Flexible loading from embedded or external ROM files

## Platform Implementation

### macOS Platform
- **Native Menu Integration**: File menu with FDD/HDD loading/ejecting shortcuts
- **Window Management**: Standard macOS document-based app architecture
- **Keyboard/Mouse Input**: Full support for traditional input methods
- **Drag & Drop**: Multi-file support with automatic drive assignment
- **Screen Rotation**: 90-degree rotation support for vertical games (tate mode)
- **SwiftUI Panels**: Auxiliary UI is SwiftUI hosted in AppKit via `NSHostingView` (see below)

### SwiftUI Views (macOS)
SwiftUI is used only for floating/auxiliary panels under `X68000 macOS/`, not for the main SpriteKit emulation viewport. Each panel is wrapped in an AppKit window/controller and hosted with `NSHostingView`:

| View / model | File | Hosting | Update pattern / when to profile |
| --- | --- | --- | --- |
| `SoftwareKeyboardView` + `SoftwareKeyboardModel` | `SoftwareKeyboard.swift` | `SoftwareKeyboardWindowController` → `NSHostingView` subclass | `ObservableObject` / `@Published`; a **30 Hz** `Timer` reads lit keys / LEDs from the core but assigns `litCodes` / `ledState` only when they change, so an idle keyboard causes no updates. `SoftwareKeyboardView` observes the whole model, so one key or LED change re-evaluates its body and can re-evaluate every `SoftwareKeyCap` — primary candidate for Cause & Effect Graph work when keyboard redraws feel heavy |
| `MonitorView` | `MonitorView.swift` | `MonitorWindowController` → `NSHostingView` | `@State` + command-driven CPU/memory refresh; useful when the Machine Monitor scrolls or refreshes registers excessively |
| `CRTSettingsPanel` | `GameViewController.swift` | `CRTSettingsWindowController` → `NSHostingView` | `@State` sliders/presets with callbacks into `GameScene`; useful when CRT slider edits cause unexpected body re-evaluation |

When diagnosing unexpected SwiftUI re-renders, start with the software keyboard (one key or LED change fans out to the whole key grid), then the monitor window during active debug use, then the CRT panel during slider interaction.

## Development Guidelines

### Swift-C Interoperability
- Bridging headers expose C emulation APIs to Swift code
- When modifying C code, ensure function signatures remain Swift-compatible
- Use `@objc` annotations for Swift functions called from C
- Memory management across Swift-C boundary requires careful attention

### Build Dependencies
- The app target builds on its own; the C68K static library is not needed
- CPU changes need both `make -C tests/core` (C68K) and `make -C tests/core musashi` (the app's core)

### File System Architecture
- **ROM Loading**: Multi-path search strategy for CGROM.DAT/IPLROM.DAT
- **Document Model**: All disk images managed through document-based architecture
- **Security**: Sandboxed file access with security-scoped resources on macOS
- **iCloud**: Ubiquitous container integration with automatic downloading

### Audio System
- **AudioStream Class**: Bridges C++ fmgen sound synthesis to AVFoundation
- **Real-time Audio**: Low-latency audio processing for accurate emulation

### Input Handling
- **Unified Input**: Single input system supports keyboard, mouse, and gamepad
- **Joycard Emulation**: Virtual joycard provides a consistent controller interface

### SwiftUI Profiling (Xcode 27.3+)
Use this workflow when investigating why a SwiftUI view body re-evaluates (especially the panels above). Requires **Xcode 27.3+** and recording on **macOS 26+**.

1. **Record with the SwiftUI instrument** in Instruments (product name: **SwiftUI**). Do **not** use the older **View Body** or **View Properties** instruments — they are deprecated/removed in Xcode 27.3.
2. Interact with the panel under investigation (open Software Keyboard, Machine Monitor, or CRT Settings; exercise the path that feels expensive).
3. **Discover the track path and graph name** on the local Mac. `xctrace show` requires `--track <path>` as well as `--object-graph <name>`. Run `xctrace toc <trace>` (and, for dynamic tracks, `xctrace list tracks --input <trace> --type <shape>` with a shape from `toc` such as `Process/Thread`) to find those strings, and `xctrace help show` / `xctrace show --help` for the current CLI. Without `--seed`, `--object-graph` lists the outline nodes and their IDs.
4. **Export the Cause & Effect Graph** from the saved `.trace`. Prefer Markdown for AI-readable Mermaid + backtraces; use JSON for scripts:

```bash
# Markdown (Mermaid diagram + backtraces — preferred for agent diagnosis)
xctrace show <trace> --track <track-path> --object-graph <graph-name> --seed <node-id> --depth <count> --format markdown

# JSON (scripting / tooling)
xctrace show <trace> --track <track-path> --object-graph <graph-name> --seed <node-id> --depth <count> --format json
```

5. **Do not hard-code an unverified `<track-path>`, `<graph-name>`, or seed.** Confirm them from `xctrace toc` / help on that Mac. Track paths, graph names, and node IDs can vary by Xcode/Instruments version and by how the trace was recorded.
6. Read the exported graph to see which state changes, publishers, or parent updates caused the view to re-evaluate; then fix the SwiftUI/`ObservableObject` boundary rather than guessing from Instruments timelines alone.
