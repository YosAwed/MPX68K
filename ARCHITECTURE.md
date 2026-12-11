# MPX68K Software Architecture

This document describes the software architecture of MPX68K, a Sharp X68000 emulator for macOS. (The former iOS target was removed in August 2025; the shared/platform split in the source layout is a legacy of that era.)

## Overall System Architecture

```mermaid
graph TB
    subgraph "User Interface Layer"
        macOS[macOS App]
    end
    
    subgraph "Swift Shared Layer"
        GameScene[GameScene.swift<br/>SpriteKit Viewport]
        FileSystem[FileSystem.swift<br/>Document Management]
        AudioStream[AudioStream.swift<br/>Audio Bridge]
        JoyCard[X68JoyCard.swift<br/>Input Controller]
    end
    
    subgraph "C/C++ Emulation Core"
        PX68K[px68k Core<br/>X68000 Hardware]
        M68K[M68000 CPU Wrapper]
        FMGen[fmgen<br/>FM Sound Engine]
        X68KHW[X68000 Hardware<br/>FDC, SCSI, ADPCF, Graphics]
    end
    
    subgraph "CPU Emulator"
        C68K[C68K Library<br/>M68000 CPU Core]
    end
    
    subgraph "Apple Frameworks"
        SpriteKit[SpriteKit]
        AVFoundation[AVFoundation]
        GameplayKit[GameplayKit]
        CloudKit[CloudKit/iCloud]
        UTI[UniformTypeIdentifiers]
    end
    
    macOS --> GameScene
    
    GameScene --> SpriteKit
    GameScene --> JoyCard
    GameScene --> PX68K
    
    FileSystem --> CloudKit
    FileSystem --> UTI
    
    AudioStream --> AVFoundation
    AudioStream --> FMGen
    
    JoyCard --> GameplayKit
    JoyCard --> PX68K
    
    PX68K --> M68K
    PX68K --> FMGen
    PX68K --> X68KHW
    
    M68K --> C68K
    
    style macOS fill:#e8f5e8
    style GameScene fill:#fff3e0
    style PX68K fill:#fce4ec
    style C68K fill:#f3e5f5
```

## Platform Architecture

```mermaid
graph LR
    subgraph "macOS Platform"
        macOSUI[macOS UI Layer]
        MenuBar[Menu Bar Integration]
        KeyMouse[Keyboard/Mouse Input]
        DragDrop[Drag & Drop]
        WindowMgmt[Window Management]
    end
    
    subgraph "Shared Core"
        SharedCore[X68000 Shared<br/>Business Logic]
    end
    
    macOSUI --> SharedCore
    MenuBar --> SharedCore
    KeyMouse --> SharedCore
    DragDrop --> SharedCore
    WindowMgmt --> SharedCore
    
    style macOSUI fill:#e8f5e8
    style SharedCore fill:#fff3e0
```

## Data Flow Architecture

```mermaid
sequenceDiagram
    participant User
    participant Swift_UI
    participant GameScene
    participant PX68K_Core
    participant C68K_CPU
    participant Audio_System
    
    User->>Swift_UI: Input (Keyboard/Mouse/Gamepad)
    Swift_UI->>GameScene: Process Input
    GameScene->>PX68K_Core: Emulation Step
    PX68K_Core->>C68K_CPU: Execute CPU Instructions
    C68K_CPU-->>PX68K_Core: CPU State Update
    PX68K_Core->>Audio_System: Generate Audio
    Audio_System-->>Swift_UI: Audio Output
    PX68K_Core-->>GameScene: Screen Update
    GameScene-->>Swift_UI: Render Frame
    Swift_UI-->>User: Display & Audio
```

## File System Architecture

```mermaid
graph TD
    subgraph "File Sources"
        iCloudDocs[iCloud Documents]
        LocalDocs[Local Documents]
        AppBundle[App Bundle ROMs]
        Inbox[App Inbox]
    end
    
    subgraph "File Management"
        FileSystem[FileSystem.swift]
        SecurityScope[Security Scoped Resources]
        UTIHandler[UTI Handler]
    end
    
    subgraph "File Types"
        ROM[ROM Files<br/>CGROM.DAT, IPLROM.DAT, XEIJROM.DAT]
        Floppy[Floppy Images<br/>.dim, .xdf, .2hd, .d88]
        HDD[Hard Disk Images<br/>.hdf, .hdm, .hds]
        SaveData[Save Data<br/>SRAM.DAT]
    end
    
    subgraph "Emulation Core"
        PX68K_FS[px68k File Access]
    end
    
    iCloudDocs --> FileSystem
    LocalDocs --> FileSystem
    AppBundle --> FileSystem
    Inbox --> FileSystem
    
    FileSystem --> SecurityScope
    FileSystem --> UTIHandler
    
    FileSystem --> ROM
    FileSystem --> Floppy
    FileSystem --> HDD
    FileSystem --> SaveData
    
    ROM --> PX68K_FS
    Floppy --> PX68K_FS
    HDD --> PX68K_FS
    SaveData --> PX68K_FS
    
    style iCloudDocs fill:#e3f2fd
    style FileSystem fill:#fff3e0
    style PX68K_FS fill:#fce4ec
```

## Audio System Architecture

```mermaid
graph TB
    subgraph "C++ Audio Generation"
        FMGen[fmgen Engine<br/>FM Synthesis]
        ADPCM[ADPCM Audio]
        PCM[PCM Audio]
    end
    
    subgraph "Swift Audio Bridge"
        AudioStream[AudioStream.swift]
        AudioBuffer[Audio Buffer Management]
    end
    
    subgraph "Apple Audio Framework"
        AVAudio[AVFoundation]
        AudioOutput[Audio Output]
    end
    
    subgraph "X68000 Hardware"
        OPM[OPM Chip Emulation]
        AudioHW[Audio Hardware]
    end
    
    OPM --> FMGen
    AudioHW --> ADPCM
    AudioHW --> PCM
    
    FMGen --> AudioStream
    ADPCM --> AudioStream
    PCM --> AudioStream
    
    AudioStream --> AudioBuffer
    AudioBuffer --> AVAudio
    AVAudio --> AudioOutput
    
    style FMGen fill:#fce4ec
    style AudioStream fill:#fff3e0
    style AVAudio fill:#e8f5e8
```

## Input System Architecture

```mermaid
graph TB
    subgraph "Input Sources"
        Keyboard[Keyboard Input<br/>macOS]
        Mouse[Mouse Input<br/>macOS]
        GameController[Game Controller]
    end
    
    subgraph "Swift Input Processing"
        JoyCard[X68JoyCard.swift]
        InputMapper[Input Mapping]
        GameplayKit[GameplayKit Integration]
    end
    
    subgraph "Emulation Core"
        X68KInput[X68000 Input System]
        JoyStick[Joystick Emulation]
        KeyboardEmu[Keyboard Emulation]
        MouseEmu[Mouse Emulation]
    end
    
    Keyboard --> JoyCard
    Mouse --> JoyCard
    GameController --> GameplayKit
    GameplayKit --> JoyCard
    
    JoyCard --> InputMapper
    InputMapper --> X68KInput
    
    X68KInput --> JoyStick
    X68KInput --> KeyboardEmu
    X68KInput --> MouseEmu
    
    style Keyboard fill:#e8f5e8
    style Mouse fill:#e8f5e8
    style JoyCard fill:#fff3e0
    style X68KInput fill:#fce4ec
```

## Build System Architecture

```mermaid
graph TD
    subgraph "Source Code"
        SwiftCode[Swift Source Code]
        CCode[C Source Code]
        CPPCode[C++ Source Code]
        C68KSource[C68K Source Code]
    end
    
    subgraph "Build Process"
        C68KBuild[C68K Static Library Build]
        MainBuild[Main Project Build]
        BridgingHeaders[Bridging Headers]
    end
    
    subgraph "Output"
        C68KLib[libc68k.a]
        macOSApp[macOS App Bundle]
    end
    
    C68KSource --> C68KBuild
    C68KBuild --> C68KLib
    
    SwiftCode --> MainBuild
    CCode --> MainBuild
    CPPCode --> MainBuild
    C68KLib --> MainBuild
    BridgingHeaders --> MainBuild
    
    MainBuild --> macOSApp
    
    style C68KBuild fill:#f3e5f5
    style MainBuild fill:#fff3e0
    style C68KLib fill:#e1f5fe
```

## Key Design Patterns

### 1. Multi-Platform Strategy
- **Shared Core**: Common business logic and emulation engine
- **Platform UI**: macOS presentation layer kept separate from the shared core
- **Conditional Compilation**: Platform-specific code using `#if os()` directives

### 2. Document-Based Architecture
- **File Type Integration**: Custom UTI declarations for X68000 file formats
- **iCloud Synchronization**: Automatic document sync across devices
- **Sandboxed Access**: Security-scoped resource management

### 3. Bridge Pattern
- **Swift-C Interop**: Bridging headers for C API access from Swift
- **Audio Bridge**: AudioStream class bridges C++ audio to AVFoundation
- **Input Bridge**: Unified input system across different input methods

### 4. Emulation Core Isolation
- **Static Library**: C68K CPU emulator as independent static library
- **C/C++ Core**: px68k emulation engine in separate language layer
- **Minimal Dependencies**: Clean separation between emulation and UI layers

### 5. Machine Monitor Socket (macOS only)

The bottom of `X68000 Shared/px68k/x11/winx68k.cpp` implements a UNIX domain socket server that wraps the existing `X68000_Monitor_*` C API defined in the same file.

```mermaid
graph LR
    subgraph "External Client"
        Client[nc / Python / shell script]
    end
    subgraph "monitor_socket.cpp"
        Thread[POSIX server thread]
        Parser[Line protocol parser]
    end
    subgraph "Machine Monitor API"
        MonitorAPI[X68000_Monitor_*\nwinx68k.cpp]
    end
    subgraph "Emulation Core"
        PX68K[px68k]
    end

    Client -- sandbox HOME/mpx68k_monitor.sock --> Thread
    Thread --> Parser
    Parser --> MonitorAPI
    MonitorAPI --> PX68K
```

The server runs on a dedicated POSIX thread and is lifecycle-managed by `AppDelegate`:
- **Start**: `applicationDidFinishLaunching` calls `MonitorSocket_Start()` when `UserDefaults["monitorSocketEnabled"]` is `true` (default: `false`)
- **Stop**: `applicationWillTerminate` calls `MonitorSocket_Stop()`, which shuts down the listener, removes the socket file, and joins the thread

The socket is placed in the sandbox-writable home directory, restricted to mode `0600`, and can be overridden with `MPX68K_MONITOR_SOCK`. `SO_NOSIGPIPE` is set on each accepted client fd so that a disconnecting client cannot deliver `SIGPIPE` to the main emulator process. Live CPU, memory, and device commands require an acknowledged `PAUSE`. The no-pause `DIAG` command reads a mutex-protected snapshot produced by the emulation thread instead of racing live core state.

This architecture enables MPX68K to provide authentic X68000 emulation while maintaining modern macOS user experience standards.

## Internal SC-55 MIDI destination

`MIDIController` routes complete messages, including running-status MIDI and SysEx,
to either CoreMIDI or `SC55Synthesizer`. Internal MIDI captures a monotonic arrival
deadline and applies the configured delay on the audio worker, without waiting for
another SpriteKit frame. External MIDI retains the existing frame-flushed delay queue.
Changing destinations clears delayed messages and parser state. The fallback frame
timer also flushes external delayed events.

`SC55Synthesizer` owns a single Nuked SC-55 instance on a serial worker queue. It
reads bounded ROM files under security-scoped folder access, then passes their
contents through `SC55Bridge.h`. The core performs no host filesystem access.
The headless adapter retains MCU/timer/PCM emulation, wave-ROM unscrambling and
LCD interrupt timing while replacing SDL, MIDI device input and the standalone
main loop. It currently selects only the original SC-55 model.

Audio is rendered at the upstream mk1 rate of 64 kHz into three reusable 512-frame
buffers (24 ms total, formerly 48 ms). The audio worker checks MIDI deadlines every
8 ms of generated audio; it preserves byte order under UART backpressure and delay
changes. Arrival deadlines are captured before dispatch, so queue contention does
not extend the requested delay. The emulation core still supplies MIDI in frame batches.
AVAudioPlayerNode/AVAudioEngine performs hardware-rate conversion. Generation tokens
invalidate completions after stop/reset/reconfiguration. Firmware is advanced silently
for four emulated seconds (validated with SC-55 v1.21) before playback. MIDI queues and per-render
instruction work are bounded; failures stop the internal module and surface an alert.
The existing FM/ADPCM AudioQueue and recording tap are independent of this engine.

Run `make -C tests/sc55` for synthetic-firmware sanitizer checks (no proprietary ROMs).
Actual boot, GS SysEx behavior, musical timing and audible fidelity require user ROMs.

Non-sandboxed development builds can store an ordinary folder bookmark if creation
of a security-scoped bookmark is unavailable. The saved bookmark kind determines
resolution options; ordinary bookmarks grant no additional filesystem access.

SC-55 output volume is a persisted 0–1 host mixer gain (`SC55OutputVolume`),
applied on the audio worker. A modeless panel updates it continuously without
pausing emulation. Firmware MIDI volume, OPM/ADPCM and system volume are independent.
