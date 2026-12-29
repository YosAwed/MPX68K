//
//  AppDelegate.swift
//  X68000 macOS
//
//  Created by GOROman on 2020/03/28.
//  Copyright © 2020 GOROman/Awed. All rights reserved.
//

import Cocoa
import UniformTypeIdentifiers
import os.log
import SwiftUI

// Storage bus selection. Default is SASI.
enum StorageBusMode: Int {
    case sasi = 0
    case scsi = 1
    case scsiU = 2
}

extension UserDefaults {
    private static let storageBusModeKey = "StorageBusMode"
    private static let scsi0ReadyKey = "SCSI0Ready"
    private static let scsi0FilenameKey = "SCSI0Filename"

    var storageBusMode: StorageBusMode {
        get { StorageBusMode(rawValue: integer(forKey: Self.storageBusModeKey)) ?? .sasi }
        set { set(newValue.rawValue, forKey: Self.storageBusModeKey) }
    }

    var scsi0Ready: Bool {
        get { bool(forKey: Self.scsi0ReadyKey) }
        set { set(newValue, forKey: Self.scsi0ReadyKey) }
    }

    var scsi0Filename: String? {
        get { string(forKey: Self.scsi0FilenameKey) }
        set { set(newValue, forKey: Self.scsi0FilenameKey) }
    }
}

@NSApplicationMain
class AppDelegate: NSObject, NSApplicationDelegate, NSMenuItemValidation, NSMenuDelegate {
    
    // Logger for menu updates
    private let logger = Logger(subsystem: "NANKIN.X68000", category: "MenuUpdate")
    
    // Timer for updating menu items
    private var menuUpdateTimer: Timer?
    private var sc55VolumePanel: NSPanel?
    private var sc55VolumeSlider: NSSlider?
    private var sc55VolumeLabel: NSTextField?
    
    // Mouse mode state tracking
    private var isMouseCaptureEnabled = false

    // Caching for FDD/HDD status to prevent infinite loops
    private var cachedFDDReady: [Int: Bool] = [:]
    private var cachedFDDFilename: [Int: String?] = [:]
    private var cachedHDDReady: Bool = false
    private var cachedHDDFilename: String? = nil
    private var lastDriveStatusCheck: TimeInterval = 0
    private let driveStatusCheckInterval: TimeInterval = 1.0

    // Prevent recursive calls to updateMenuTitles
    private var isUpdatingMenuTitles = false
    private var isUpdatingSerialMenuCheckmarks = false

    // Caching for SCC compat mode to prevent infinite loops
    private var cachedSCCCompatMode: Int32 = 0
    private var lastSCCCompatCheck: TimeInterval = 0
    private let sccCompatCheckInterval: TimeInterval = 1.0

    // Storage bus / SCSI ID0 cached state
    private var cachedStorageBusMode: Int = 0 // 0=SASI,1=SCSI image,2=SCSI-U
    // Per-target open/eject token so a superseded async open cannot overwrite
    // a newer selection or mount after an eject on that same SCSI ID.
    private var scsiTargetOpenTokens: [Int: UInt64] = [:]

    @discardableResult
    private func advanceSCSITargetOpenToken(for id: Int) -> UInt64 {
        let next = (scsiTargetOpenTokens[id] ?? 0) &+ 1
        scsiTargetOpenTokens[id] = next
        return next
    }
    private var cachedSCSIReady0: Bool = false
    private var cachedSCSIFilename0: String? = nil
    private var storageRestoreRetryCount: Int = 0
    private let maxStorageRestoreRetries: Int = 5
    private let storageRestoreRetryDelay: TimeInterval = 0.6
    private var isPresentingSCSIOpenPanel = false
    private var isConnectingSCSIU = false

    // MARK: - Core Bridge Helpers
    // Runtime file logging is off by default, matching the core's
    // MPX68K_ENABLE_RUNTIME_FILE_LOGS. Add MPX68K_ENABLE_RUNTIME_FILE_LOGS to
    // Active Compilation Conditions to write these logs when debugging.
    private func resetSCSILogs() {
        #if MPX68K_ENABLE_RUNTIME_FILE_LOGS
        let home = NSHomeDirectory()
        let logDir = "\(home)/Documents/\(FileSystem.documentsDirectoryName)"
        let fileManager = FileManager.default
        try? fileManager.createDirectory(atPath: logDir, withIntermediateDirectories: true)

        let logPaths = [
            "\(logDir)/_scsi_iocs.txt",
            "/tmp/mpx68k_scsi_iocs.txt",
            "/tmp/x68_restore_trace.log"
        ]

        for logPath in logPaths {
            if fileManager.fileExists(atPath: logPath) {
                if let handle = try? FileHandle(forWritingTo: URL(fileURLWithPath: logPath)) {
                    defer { try? handle.close() }
                    try? handle.truncate(atOffset: 0)
                    continue
                }
            }
            try? "".write(toFile: logPath, atomically: true, encoding: .utf8)
        }
        #endif
    }

    /// Public wrapper so GameViewController can write to the same SCSI log file.
    func appendSCSILogPublic(_ message: String) {
        appendSCSILog(message)
    }

    private func appendSCSILog(_ message: String) {
        #if MPX68K_ENABLE_RUNTIME_FILE_LOGS
        guard let data = "\(message)\n".data(using: .utf8) else { return }
        let home = NSHomeDirectory()
        let fileManager = FileManager.default
        let maxLogSize = 512 * 1024
        let paths = [
            "\(home)/Documents/\(FileSystem.documentsDirectoryName)/_scsi_iocs.txt",
            "/tmp/x68_restore_trace.log"
        ]
        for logPath in paths {
            if let attrs = try? fileManager.attributesOfItem(atPath: logPath),
               let fileSize = attrs[.size] as? NSNumber,
               fileSize.intValue > maxLogSize {
                if let handle = try? FileHandle(forWritingTo: URL(fileURLWithPath: logPath)) {
                    defer { try? handle.close() }
                    try? handle.truncate(atOffset: 0)
                } else {
                    try? "".write(toFile: logPath, atomically: true, encoding: .utf8)
                }
            }
            if FileManager.default.fileExists(atPath: logPath) {
                if let handle = FileHandle(forWritingAtPath: logPath) {
                    defer { try? handle.close() }
                    do {
                        try handle.seekToEnd()
                        try handle.write(contentsOf: data)
                    } catch {
                        continue
                    }
                }
            } else {
                try? data.write(to: URL(fileURLWithPath: logPath))
            }
        }
        #endif
    }

    private func coreGetStorageBusMode() -> StorageBusMode {
        let mode = X68000_GetStorageBusMode()
        switch mode {
        case 1:
            return .scsi
        case 2:
            return .scsiU
        default:
            return .sasi
        }
    }

    private func coreSetStorageBusMode(_ mode: StorageBusMode) {
        X68000_SetStorageBusMode(Int32(mode.rawValue))
    }

    private func coreGetSCSI0State() -> (ready: Bool, path: String?) {
        // If core exposes query APIs, prefer them; otherwise fall back to our cached values
        // Here we reuse our cache variables if core query is not available
        return (X68000_SCSI_IsMounted(0, 0) != 0, X68000_SCSI_GetImagePath(0, 0).flatMap { String(cString: $0) })
    }

    private func coreGetSCSIUState() -> (connected: Bool, status: String) {
        let connected = X68000_SCSIU_IsConnected() != 0
        let status = X68000_SCSIU_GetStatus().flatMap { String(cString: $0) } ?? "Unknown"
        return (connected, status)
    }

    private func coreConnectSCSIU() -> Bool {
        X68000_SCSIU_Connect() != 0
    }

    private func coreDisconnectSCSIU() {
        X68000_SCSIU_Disconnect()
    }

    private func clearPersistedSCSI0State() {
        let defaults = UserDefaults.standard
        defaults.scsi0Ready = false
        defaults.scsi0Filename = nil
    }

    private func coreMountSCSI0(path: String) -> Bool {
        appendSCSILog("MAC_RESTORE_MOUNT begin path=\(path)")
        guard let staged = stageSCSIImageBuffer(path: path) else {
            appendSCSILog("MAC_RESTORE_MOUNT preload_failed path=\(path)")
            return false
        }
        guard X68000_CommitHDDImage(
            0,
            staged.buffer,
            Int(staged.size),
            path,
            staged.identity != nil ? 1 : 0,
            staged.identity?.dev ?? 0,
            staged.identity?.ino ?? 0
        ) != 0 else {
            X68000_FreeHDDStagingBuffer(staged.buffer)
            appendSCSILog("MAC_RESTORE_MOUNT commit_refused path=\(path)")
            return false
        }
        let result = X68000_SCSI_Mount(0, 0, path, 0)
        appendSCSILog("MAC_RESTORE_MOUNT result=\(result) path=\(path)")
        return result != 0
    }

    private func preloadSCSIImageData(url: URL) -> Int64? {
        do {
            return try X68Security.validatedDiskImageSize(url)
        } catch {
            errorLog("Failed to preload SCSI image data", error: error, category: .fileSystem)
            return nil
        }
    }

    private func stageSCSIImageBuffer(path: String) -> (buffer: UnsafeMutablePointer<UInt8>, size: Int64, identity: (dev: UInt64, ino: UInt64)?)? {
        let fileURL = URL(fileURLWithPath: path)
        guard let fileSize = preloadSCSIImageData(url: fileURL) else {
            return nil
        }

        guard let staged = X68000_AllocHDDStagingBuffer(Int(fileSize)) else {
            errorLog("Failed to allocate SCSI staging buffer", category: .fileSystem)
            return nil
        }

        do {
            let identity = try X68Security.streamFileContents(fileURL, to: staged, expectedSize: fileSize)
            return (staged, fileSize, identity)
        } catch {
            X68000_FreeHDDStagingBuffer(staged)
            errorLog("Failed to stream SCSI image into staging buffer", error: error, category: .fileSystem)
            return nil
        }
    }

    /// Checked before a mount replaces id's buffer: two buffers of one file
    /// would each save over the other's writes.
    private func refuseSCSIImageMountedElsewhere(url: URL, id: Int) -> Bool {
        guard let other = (0...DiskMountState.scsiDataTargetIDs.upperBound).first(where: {
            $0 != id && DiskMountState.scsiImagePath(id: $0) == url.path
        }) else {
            return false
        }
        showSCSIMountFailureAlert(url: url, reason: "このイメージは SCSI ID \(other) にマウントされています。")
        return true
    }

    private func mountSCSI0Async(url: URL, onMounted: (() -> Void)? = nil) {
        if refuseSCSIImageMountedElsewhere(url: url, id: 0) {
            return
        }
        let startBusGeneration = GameScene.storageBusTransitionGeneration
        let openToken = advanceSCSITargetOpenToken(for: 0)
        let accessible = url.startAccessingSecurityScopedResource()
        let bookmarkData = try? url.bookmarkData(
            options: .withSecurityScope,
            includingResourceValuesForKeys: nil,
            relativeTo: nil
        )

        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            guard let self = self else {
                if accessible {
                    url.stopAccessingSecurityScopedResource()
                }
                return
            }

            // Stream the image into a private staging buffer on the background
            // queue so large SCSI mounts do not block the main run loop or
            // disturb any live mounted slot before commit.
            let staged = self.stageSCSIImageBuffer(path: url.path)

            DispatchQueue.main.async {
                guard GameScene.storageBusTransitionGeneration == startBusGeneration,
                      self.scsiTargetOpenTokens[0] == openToken else {
                    if let staged = staged {
                        X68000_FreeHDDStagingBuffer(staged.buffer)
                    }
                    if accessible { url.stopAccessingSecurityScopedResource() }
                    warningLog("Cancelling stale SCSI(ID0) mount: \(url.path)", category: .fileSystem)
                    return
                }

                guard let staged = staged else {
                    if accessible { url.stopAccessingSecurityScopedResource() }
                    self.appendSCSILog("MAC_SCSI_MOUNT preload_failed path=\(url.path)")
                    warningLog("SCSI(ID0) preload failed for \(url.path)", category: .fileSystem)
                    self.showSCSIMountFailureAlert(url: url,
                                                   reason: "ディスクイメージの読み込みに失敗しました。")
                    return
                }

                if self.coreGetStorageBusMode() == .sasi {
                    let sasiSlots = self.mountedSASISlots()
                    if !sasiSlots.isEmpty {
                        guard X68000_SaveHDD() != 0 else {
                            X68000_FreeHDDStagingBuffer(staged.buffer)
                            if accessible { url.stopAccessingSecurityScopedResource() }
                            errorLog("Failed to save pending SASI HDD writes before SCSI mount", category: .fileSystem)
                            self.showSCSIMountFailureAlert(url: url,
                                                           reason: "SASI ハードディスクの保存に失敗したため、SCSI への切り替えを中止しました。")
                            return
                        }
                        for sasiSlot in sasiSlots where sasiSlot != 0 {
                            X68000_EjectHDD(sasiSlot)
                            DiskStateManager.shared.recordHDDEject(slot: sasiSlot)
                        }
                    }
                }

                let committed = X68000_CommitHDDImage(
                    0,
                    staged.buffer,
                    Int(staged.size),
                    url.path,
                    staged.identity != nil ? 1 : 0,
                    staged.identity?.dev ?? 0,
                    staged.identity?.ino ?? 0
                ) != 0
                guard committed else {
                    X68000_FreeHDDStagingBuffer(staged.buffer)
                    if accessible { url.stopAccessingSecurityScopedResource() }
                    warningLog("SCSI(ID0) commit refused for \(url.path)", category: .fileSystem)
                    self.showSCSIMountFailureAlert(url: url,
                                                   reason: "エミュレータコアがマウントを拒否しました。")
                    return
                }

                if self.coreGetStorageBusMode() != .scsi {
                    GameScene.storageBusTransitionGeneration &+= 1
                    X68000_SetStorageBusMode(1)
                }
                self.appendSCSILog("MAC_SCSI_MOUNT calling X68000_SCSI_Mount path=\(url.path)")
                let mounted = X68000_SCSI_Mount(0, 0, url.path, 0) != 0
                self.appendSCSILog("MAC_SCSI_MOUNT result=\(mounted ? 1 : 0)")
                if mounted {
                    let defaults = UserDefaults.standard
                    defaults.scsi0Ready = true
                    defaults.scsi0Filename = url.path
                    defaults.storageBusMode = .scsi
                    DiskStateManager.shared.recordHDDMount(url, slot: 0, bookmarkData: bookmarkData)
                    if accessible {
                        DiskStateManager.shared.holdMountedHDDAccess(url, slot: 0)
                    }
                    DiskStateManager.shared.saveCurrentState()
                    NotificationCenter.default.post(name: .diskImageLoaded, object: nil)
                    self.updateMenuOnFileOperation()
                    self.autoSaveDiskStateIfNeeded()
                    infoLog("SCSI(ID0) image mounted asynchronously: \(url.lastPathComponent)", category: .fileSystem)
                    // A waiting boot-disk prompt closes and resets by itself.
                    if self.gameViewController?.bootMediaBecameAvailable() != true {
                        self.appendSCSILog("MAC_SCSI_MOUNT calling X68000_Reset")
                        X68000_Reset()
                    }
                    onMounted?()
                } else {
                    if accessible { url.stopAccessingSecurityScopedResource() }
                    warningLog("SCSI(ID0) async mount failed for \(url.path)", category: .fileSystem)
                    self.showSCSIMountFailureAlert(url: url,
                                                   reason: "エミュレータコアがマウントを拒否しました。")
                }
            }
        }
    }

    /// Mounts url as the data disk at SCSI ID id (1-6). Unlike ID 0 this
    /// neither switches the bus nor resets: the disk sits next to the boot disk.
    private func mountSCSIDataTargetAsync(url: URL, id: Int) {
        if refuseSCSIImageMountedElsewhere(url: url, id: id) {
            return
        }
        let startBusGeneration = GameScene.storageBusTransitionGeneration
        let openToken = advanceSCSITargetOpenToken(for: id)
        let slot = DiskMountState.hddSlot(scsiID: id)
        let accessible = url.startAccessingSecurityScopedResource()
        let bookmarkData = try? url.bookmarkData(
            options: .withSecurityScope,
            includingResourceValuesForKeys: nil,
            relativeTo: nil
        )

        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            guard let self = self else {
                if accessible {
                    url.stopAccessingSecurityScopedResource()
                }
                return
            }

            // Stage into a private buffer on the background queue so a failed
            // read never disturbs an already-mounted data target.
            let staged = self.stageSCSIImageBuffer(path: url.path)

            DispatchQueue.main.async {
                guard GameScene.storageBusTransitionGeneration == startBusGeneration,
                      self.coreGetStorageBusMode() == .scsi,
                      self.scsiTargetOpenTokens[id] == openToken else {
                    if let staged = staged {
                        X68000_FreeHDDStagingBuffer(staged.buffer)
                    }
                    if accessible { url.stopAccessingSecurityScopedResource() }
                    warningLog("Cancelling stale SCSI(ID\(id)) mount: \(url.path)", category: .fileSystem)
                    return
                }

                guard let staged = staged else {
                    if accessible { url.stopAccessingSecurityScopedResource() }
                    warningLog("SCSI(ID\(id)) preload failed for \(url.path)", category: .fileSystem)
                    self.showSCSIMountFailureAlert(url: url,
                                                   reason: "ディスクイメージの読み込みに失敗しました。")
                    return
                }

                let committed = X68000_CommitHDDImage(
                    slot,
                    staged.buffer,
                    Int(staged.size),
                    url.path,
                    staged.identity != nil ? 1 : 0,
                    staged.identity?.dev ?? 0,
                    staged.identity?.ino ?? 0
                ) != 0
                guard committed else {
                    X68000_FreeHDDStagingBuffer(staged.buffer)
                    if accessible { url.stopAccessingSecurityScopedResource() }
                    warningLog("SCSI(ID\(id)) commit refused for \(url.path)", category: .fileSystem)
                    self.showSCSIMountFailureAlert(url: url,
                                                   reason: "エミュレータコアがマウントを拒否しました。")
                    return
                }

                guard X68000_SCSI_Mount(0, Int32(id), url.path, 0) != 0 else {
                    if accessible { url.stopAccessingSecurityScopedResource() }
                    warningLog("SCSI(ID\(id)) mount failed for \(url.path)", category: .fileSystem)
                    self.showSCSIMountFailureAlert(url: url,
                                                   reason: "エミュレータコアがマウントを拒否しました。")
                    return
                }

                DiskStateManager.shared.recordHDDMount(url, slot: slot, bookmarkData: bookmarkData)
                if accessible {
                    DiskStateManager.shared.holdMountedHDDAccess(url, slot: slot)
                }
                DiskStateManager.shared.saveCurrentState()
                NotificationCenter.default.post(name: .diskImageLoaded, object: nil)
                self.updateMenuOnFileOperation()
                self.autoSaveDiskStateIfNeeded()
                infoLog("SCSI(ID\(id)) image mounted: \(url.lastPathComponent)", category: .fileSystem)
            }
        }
    }

    private func anySCSIImageMounted() -> Bool {
        return (0...DiskMountState.scsiDataTargetIDs.upperBound).contains { X68000_SCSI_IsMounted(0, Int32($0)) != 0 }
    }

    /// Saves and ejects every SCSI data disk (IDs 1-6); returns false if any
    /// slot could not be saved or ejected.
    @discardableResult
    private func ejectSCSIDataTargets() -> Bool {
        var allEjected = true
        for id in DiskMountState.scsiDataTargetIDs where X68000_SCSI_IsMounted(0, Int32(id)) != 0 {
            let slot = DiskMountState.hddSlot(scsiID: id)
            if X68000_SaveHDDSlot(slot) != 0 && X68000_SCSI_Eject(0, Int32(id)) != 0 {
                advanceSCSITargetOpenToken(for: id)
                DiskStateManager.shared.recordHDDEject(slot: slot)
            } else {
                errorLog("Failed to save/eject SCSI(ID\(id))", category: .fileSystem)
                allEjected = false
            }
        }
        return allEjected
    }

    /// Saves all pending SCSI HDD writes before ejecting ID 0 and IDs 1-6.
    /// Keeps mounts intact and alerts the user if saving fails.
    private func saveAndEjectAllSCSITargets() -> Bool {
        guard X68000_SaveHDD() != 0 else {
            errorLog("Failed to save pending SCSI HDD writes before bus switch", category: .fileSystem)
            showSCSISaveFailureBeforeBusSwitchAlert()
            return false
        }
        if coreGetSCSI0State().ready {
            guard coreEjectSCSI0() else {
                errorLog("Failed to eject SCSI(ID0) before bus switch", category: .fileSystem)
                showSCSISaveFailureBeforeBusSwitchAlert()
                return false
            }
            advanceSCSITargetOpenToken(for: 0)
            clearPersistedSCSI0State()
            DiskStateManager.shared.recordHDDEject(slot: 0)
        }
        guard ejectSCSIDataTargets() else {
            showSCSISaveFailureBeforeBusSwitchAlert()
            return false
        }
        return true
    }

    private func showSCSISaveFailureBeforeBusSwitchAlert() {
        let alert = NSAlert()
        alert.messageText = "SCSI ハードディスクの保存に失敗しました"
        alert.informativeText = "未保存の変更を保護するため、バスモードの切り替えを中止しました。"
        alert.alertStyle = .warning
        alert.addButton(withTitle: "OK")
        alert.runModal()
    }

    private func preferredSCSIOpenDirectoryURL() -> URL? {
        let fileManager = FileManager.default

        if let currentPath = UserDefaults.standard.scsi0Filename, !currentPath.isEmpty {
            let currentDirectory = URL(fileURLWithPath: currentPath).deletingLastPathComponent()
            if fileManager.fileExists(atPath: currentDirectory.path) {
                return currentDirectory
            }
        }

        if let savedState = DiskStateManager.shared.loadSavedState(),
           let hddState = savedState.hddState,
           hddState.filePath.lowercased().hasSuffix(".hds") {
            let savedDirectory = URL(fileURLWithPath: hddState.filePath).deletingLastPathComponent()
            if fileManager.fileExists(atPath: savedDirectory.path) {
                return savedDirectory
            }
        }

        let sandboxDocumentsMPX68K = URL(fileURLWithPath: NSHomeDirectory()).appendingPathComponent("Documents/\(FileSystem.documentsDirectoryName)")
        if fileManager.fileExists(atPath: sandboxDocumentsMPX68K.path) {
            return sandboxDocumentsMPX68K
        }

        if let documentsURL = fileManager.urls(for: .documentDirectory, in: .userDomainMask).first,
           fileManager.fileExists(atPath: documentsURL.path) {
            return documentsURL
        }

        return nil
    }

    private func preferredSCSIImageURLForDirectMount() -> URL? {
        let fileManager = FileManager.default

        if let savedState = DiskStateManager.shared.loadSavedState(),
           let hddState = savedState.hddState,
           hddState.filePath.lowercased().hasSuffix(".hds") {
            if let bookmarkData = hddState.bookmarkData {
                do {
                    var isStale = false
                    let resolvedURL = try URL(
                        resolvingBookmarkData: bookmarkData,
                        options: .withSecurityScope,
                        relativeTo: nil,
                        bookmarkDataIsStale: &isStale
                    )
                    if !isStale, fileManager.fileExists(atPath: resolvedURL.path) {
                        return resolvedURL
                    }
                } catch {
                    warningLog("Failed to resolve saved SCSI bookmark: \(error)", category: .fileSystem)
                }
            }

            let savedURL = URL(fileURLWithPath: hddState.filePath)
            if fileManager.fileExists(atPath: savedURL.path) {
                return savedURL
            }
        }

        if let currentPath = UserDefaults.standard.scsi0Filename, !currentPath.isEmpty {
            let currentURL = URL(fileURLWithPath: currentPath)
            if fileManager.fileExists(atPath: currentURL.path) {
                return currentURL
            }
        }

        return nil
    }

    private func presentSCSIOpenPanel() {
        debugLog("MAC_SCSI_OPEN_PANEL v5 presentSCSIOpenPanel entry", category: .ui)
        fflush(stdout)
        appendSCSILog("MAC_SCSI_OPEN_PANEL v5 present")

        // Route the NSOpenPanel creation through GameViewController.
        // Allocating NSOpenPanel directly from AppDelegate hangs (v3/v4 logs
        // stopped on `let panel = NSOpenPanel()` — the remote view service
        // XPC handshake can't resolve a parent window context when the
        // caller isn't an NSResponder/NSViewController). The FDD open panel
        // already uses this pattern from GameViewController and works.
        guard let gameVC = gameViewController else {
            appendSCSILog("MAC_SCSI_OPEN_PANEL v5 no_gameVC")
            isPresentingSCSIOpenPanel = false
            return
        }
        appendSCSILog("MAC_SCSI_OPEN_PANEL v5 gameVC_ok")

        let initialDirectory = preferredSCSIOpenDirectoryURL()
        appendSCSILog("MAC_SCSI_OPEN_PANEL v5 initial_dir=\(initialDirectory?.path ?? "nil")")

        gameVC.presentSCSIOpenPanel(initialDirectoryURL: initialDirectory) { [weak self] url in
            guard let self = self else { return }
            self.isPresentingSCSIOpenPanel = false
            if let url = url {
                self.appendSCSILog("MAC_SCSI_OPEN_PANEL v5 picked=\(url.path)")
                self.mountSCSI0Async(url: url)
            } else {
                self.appendSCSILog("MAC_SCSI_OPEN_PANEL v5 cancelled")
            }
        }
        appendSCSILog("MAC_SCSI_OPEN_PANEL v5 begin_returned")
    }

    private func coreEjectSCSI0() -> Bool {
        let result = X68000_SCSI_Eject(0, 0)
        return result != 0
    }

    private func showSCSIMountFailureAlert(url: URL, reason: String) {
        let alert = NSAlert()
        alert.messageText = "SCSI イメージをマウントできませんでした"
        alert.informativeText = "\(url.lastPathComponent)\n\(reason)"
        alert.alertStyle = .warning
        alert.addButton(withTitle: "OK")
        if let window = gameViewController?.view.window ?? NSApplication.shared.mainWindow {
            alert.beginSheetModal(for: window, completionHandler: nil)
        } else {
            alert.runModal()
        }
    }

    private func showSCSIUConnectionFailureAlert() {
        let alert = NSAlert()
        alert.messageText = "SCSI-U に接続できませんでした"
        alert.informativeText = coreGetSCSIUState().status
        alert.alertStyle = .warning
        alert.addButton(withTitle: "OK")
        if let window = gameViewController?.view.window ?? NSApplication.shared.mainWindow {
            alert.beginSheetModal(for: window, completionHandler: nil)
        } else {
            alert.runModal()
        }
    }

    private func performSCSIUConnect(rollbackToSASIOnFailure: Bool,
                                     onSuccess: (() -> Void)? = nil) {
        guard !isConnectingSCSIU else { return }

        isConnectingSCSIU = true
        updateMenuTitles()

        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            guard let self = self else { return }

            let connected = self.coreConnectSCSIU()

            DispatchQueue.main.async {
                self.isConnectingSCSIU = false

                if connected {
                    onSuccess?()
                } else {
                    if rollbackToSASIOnFailure {
                        self.coreSetStorageBusMode(.sasi)
                        UserDefaults.standard.storageBusMode = .sasi
                        self.cachedStorageBusMode = StorageBusMode.sasi.rawValue
                        DiskStateManager.shared.saveCurrentState()
                    }
                    self.showSCSIUConnectionFailureAlert()
                }

                self.updateMenuTitles()
            }
        }
    }

    private func scheduleStorageRestoreRetryIfNeeded() {
        guard storageRestoreRetryCount < maxStorageRestoreRetries else { return }
        storageRestoreRetryCount += 1
        DispatchQueue.main.asyncAfter(deadline: .now() + storageRestoreRetryDelay) { [weak self] in
            self?.restoreStorageBusStateIfNeeded()
        }
    }

    private func restoreStorageBusStateIfNeeded() {
        let stateManager = DiskStateManager.shared
        let autoMountMode = stateManager.autoMountMode
        appendSCSILog("MAC_RESTORE_ENTRY mode=\(autoMountMode.rawValue) retry=\(storageRestoreRetryCount)")
        guard autoMountMode == .lastSession || autoMountMode == .smartLoad else { return }
        _ = stateManager.loadLastState()

        let defaults = UserDefaults.standard
        var desiredBusMode = defaults.storageBusMode
        var desiredScsiPath = defaults.scsi0Filename

        // Debug override for automated boot-loop analysis.
        if let debugPath = ProcessInfo.processInfo.environment["X68_DEBUG_SCSI0_PATH"],
           !debugPath.isEmpty {
            if FileManager.default.fileExists(atPath: debugPath) {
                desiredBusMode = .scsi
                desiredScsiPath = debugPath
                defaults.storageBusMode = .scsi
                defaults.scsi0Ready = true
                defaults.scsi0Filename = debugPath
                appendSCSILog("MAC_RESTORE_DEBUG path=\(debugPath)")
            } else {
                appendSCSILog("MAC_RESTORE_DEBUG_MISSING path=\(debugPath)")
            }
        }

        let savedPath = desiredScsiPath ?? "<nil>"
        let scsiReady = defaults.scsi0Ready || (desiredScsiPath != nil)
        appendSCSILog("MAC_RESTORE_STATE desiredBus=\(desiredBusMode.rawValue) scsiReady=\(scsiReady) path=\(savedPath)")

        if coreGetStorageBusMode() != desiredBusMode {
            coreSetStorageBusMode(desiredBusMode)
        }
        cachedStorageBusMode = desiredBusMode.rawValue

        if desiredBusMode == .scsi {
            if let path = desiredScsiPath, !path.isEmpty {
                appendSCSILog("MAC_RESTORE_TRY path=\(path) exists=\(FileManager.default.fileExists(atPath: path) ? 1 : 0)")
                if !coreGetSCSI0State().ready {
                    if coreMountSCSI0(path: path) {
                        appendSCSILog("MAC_RESTORE_OK path=\(path)")
                        infoLog("Restored SCSI(ID0) image: \(URL(fileURLWithPath: path).lastPathComponent)", category: .fileSystem)
                        // Startup restore happens after the first core reset.
                        // Reset once more so the IPL boots from the restored SCSI disk.
                        X68000_Reset()
                        storageRestoreRetryCount = 0
                    } else {
                        appendSCSILog("MAC_RESTORE_FAIL path=\(path) retry=\(storageRestoreRetryCount + 1)")
                        warningLog("Failed to restore SCSI(ID0) image from saved state", category: .fileSystem)
                        scheduleStorageRestoreRetryIfNeeded()
                    }
                }
            }
        } else if coreGetSCSI0State().ready {
            let _ = coreEjectSCSI0()
        }

        updateMenuTitles()
    }
    
    var gameViewController: GameViewController? {
        // 方法1: 静的参照を使用（最も確実）
        if let shared = GameViewController.shared {
            // debugLog("Found GameViewController via shared reference", category: .ui)
            return shared
        }
        
        // 方法2: mainWindow経由
        if let mainWindow = NSApplication.shared.mainWindow,
           let gameVC = mainWindow.contentViewController as? GameViewController {
            // debugLog("Found GameViewController via mainWindow", category: .ui)
            return gameVC
        }
        
        // 方法3: keyWindow経由
        if let keyWindow = NSApplication.shared.keyWindow,
           let gameVC = keyWindow.contentViewController as? GameViewController {
            // debugLog("Found GameViewController via keyWindow", category: .ui)
            return gameVC
        }
        
        // 方法4: 全windowsを検索
        for window in NSApplication.shared.windows {
            if let gameVC = window.contentViewController as? GameViewController {
                // debugLog("Found GameViewController via windows search", category: .ui)
                return gameVC
            }
        }
        
        warningLog("GameViewController not found - mainWindow: \(NSApplication.shared.mainWindow != nil)", category: .ui)
        warningLog("Total windows: \(NSApplication.shared.windows.count)", category: .ui)
        return nil
    }

    func applicationDidFinishLaunching(_ aNotification: Notification) {
        // Insert code here to initialize your application
        if UserDefaults.standard.bool(forKey: "monitorSocketEnabled") {
            MonitorSocket_Start()
        }
        resetSCSILogs()
        appendSCSILog("MAC_APP_DID_FINISH")
        // Enable verbose logs only in development builds.
        #if DEBUG
        X68LogConfig.enableInfoLogs = true
        X68LogConfig.enableDebugLogs = true
        infoLog("Verbose logging enabled (info/debug)", category: .ui)
        #endif

        // Defer menu setup to next runloop to ensure storyboard menu is fully loaded.
        // Build a consistent menu to avoid AppKit validating an incomplete storyboard menu.
        // Note: We also build in applicationWillFinishLaunching for even earlier stabilization.
        rebuildMenuSystem()
        // Perform initial updates after build
        updateMenuTitles()
        updateCRTMenuCheckmarks()
        updateSerialMenuCheckmarks()
        updateJoyportUMenuCheckmarks()

        // Initialize HDD/Bus menu state
        updateMenuTitles()
        
        // Listen for disk image loading notifications to update menus
        NotificationCenter.default.addObserver(
            self,
            selector: #selector(diskImageLoadedNotification),
            name: .diskImageLoaded,
            object: nil
        )

        // Note: storage bus state restoration goes through DiskStateManager
        // via GameScene.bootWithStateRestore(); the old UserDefaults-based
        // restoreStorageBusStateIfNeeded() path (SCSI0Filename keys etc.)
        // was disabled because it went out of sync with DiskStateManager.
    }

    // MARK: - Menu System Rebuild
    private func rebuildMenuSystem() {
        infoLog("Rebuilding corrupted menu system programmatically", category: .ui)

        // Create new main menu
        let mainMenu = NSMenu(title: "Main Menu")

        // App Menu (MPX68K)
        let appMenuItem = NSMenuItem(title: FileSystem.displayName, action: nil, keyEquivalent: "")
        let appMenu = NSMenu(title: FileSystem.displayName)
        appMenuItem.submenu = appMenu

        // About MPX68K
        let aboutItem = NSMenuItem(title: "About \(FileSystem.displayName)", action: #selector(NSApplication.orderFrontStandardAboutPanel(_:)), keyEquivalent: "")
        appMenu.addItem(aboutItem)

        appMenu.addItem(NSMenuItem.separator())

        // Services submenu
        let servicesItem = NSMenuItem(title: "Services", action: nil, keyEquivalent: "")
        let servicesMenu = NSMenu(title: "Services")
        servicesItem.submenu = servicesMenu
        NSApp.servicesMenu = servicesMenu
        appMenu.addItem(servicesItem)

        appMenu.addItem(NSMenuItem.separator())

        // Hide/Show items
        let hideItem = NSMenuItem(title: "Hide \(FileSystem.displayName)", action: #selector(NSApplication.hide(_:)), keyEquivalent: "h")
        appMenu.addItem(hideItem)

        let hideOthersItem = NSMenuItem(title: "Hide Others", action: #selector(NSApplication.hideOtherApplications(_:)), keyEquivalent: "h")
        hideOthersItem.keyEquivalentModifierMask = [.command, .option]
        appMenu.addItem(hideOthersItem)

        let showAllItem = NSMenuItem(title: "Show All", action: #selector(NSApplication.unhideAllApplications(_:)), keyEquivalent: "")
        appMenu.addItem(showAllItem)

        appMenu.addItem(NSMenuItem.separator())

        // Quit
        let quitItem = NSMenuItem(title: "Quit \(FileSystem.displayName)", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        appMenu.addItem(quitItem)

        mainMenu.addItem(appMenuItem)

        // FDD Menu
        let fddMenuItem = NSMenuItem(title: "FDD", action: nil, keyEquivalent: "")
        let fddMenu = NSMenu(title: "FDD")
        fddMenuItem.submenu = fddMenu

        // Drive 0
        let openDrive0Item = NSMenuItem(title: "Open Drive 0...", action: #selector(openFDDDriveA(_:)), keyEquivalent: "")
        openDrive0Item.target = self
        openDrive0Item.identifier = NSUserInterfaceItemIdentifier("FDD-open-drive-A")
        fddMenu.addItem(openDrive0Item)

        let ejectDrive0Item = NSMenuItem(title: "Eject Drive 0", action: #selector(ejectFDDDriveA(_:)), keyEquivalent: "")
        ejectDrive0Item.target = self
        ejectDrive0Item.identifier = NSUserInterfaceItemIdentifier("FDD-eject-drive-A")
        fddMenu.addItem(ejectDrive0Item)

        let protectDrive0Item = NSMenuItem(title: "Write-Protect Drive 0", action: #selector(toggleFDDWriteProtect(_:)), keyEquivalent: "")
        protectDrive0Item.target = self
        protectDrive0Item.representedObject = 0
        protectDrive0Item.identifier = NSUserInterfaceItemIdentifier("FDD-protect-drive-A")
        fddMenu.addItem(protectDrive0Item)

        fddMenu.addItem(NSMenuItem.separator())

        // Drive 1
        let openDrive1Item = NSMenuItem(title: "Open Drive 1...", action: #selector(openFDDDriveB(_:)), keyEquivalent: "")
        openDrive1Item.target = self
        openDrive1Item.identifier = NSUserInterfaceItemIdentifier("FDD-open-drive-B")
        fddMenu.addItem(openDrive1Item)

        let ejectDrive1Item = NSMenuItem(title: "Eject Drive 1", action: #selector(ejectFDDDriveB(_:)), keyEquivalent: "")
        ejectDrive1Item.target = self
        ejectDrive1Item.identifier = NSUserInterfaceItemIdentifier("FDD-eject-drive-B")
        fddMenu.addItem(ejectDrive1Item)

        let protectDrive1Item = NSMenuItem(title: "Write-Protect Drive 1", action: #selector(toggleFDDWriteProtect(_:)), keyEquivalent: "")
        protectDrive1Item.target = self
        protectDrive1Item.representedObject = 1
        protectDrive1Item.identifier = NSUserInterfaceItemIdentifier("FDD-protect-drive-B")
        fddMenu.addItem(protectDrive1Item)

        fddMenu.addItem(NSMenuItem.separator())
        let floppyUkunItem = NSMenuItem(title: "FLOPPY Ukun", action: nil, keyEquivalent: "")
        let floppyUkunMenu = NSMenu(title: "FLOPPY Ukun")
        floppyUkunItem.submenu = floppyUkunMenu
        let floppyUkunStatusItem = NSMenuItem(title: "Status: Not connected", action: #selector(floppyUkunStatus(_:)), keyEquivalent: "")
        floppyUkunStatusItem.target = self
        floppyUkunMenu.addItem(floppyUkunStatusItem)
        let floppyUkunConnectItem = NSMenuItem(title: "Connect", action: #selector(connectFloppyUkun(_:)), keyEquivalent: "")
        floppyUkunConnectItem.target = self
        floppyUkunMenu.addItem(floppyUkunConnectItem)
        let floppyUkunDisconnectItem = NSMenuItem(title: "Disconnect", action: #selector(disconnectFloppyUkun(_:)), keyEquivalent: "")
        floppyUkunDisconnectItem.target = self
        floppyUkunMenu.addItem(floppyUkunDisconnectItem)
        floppyUkunMenu.addItem(NSMenuItem.separator())
        let floppyUkunTestItem = NSMenuItem(title: "Test Connection", action: #selector(testFloppyUkunConnection(_:)), keyEquivalent: "")
        floppyUkunTestItem.target = self
        floppyUkunMenu.addItem(floppyUkunTestItem)
        fddMenu.addItem(floppyUkunItem)

        mainMenu.addItem(fddMenuItem)

        // HDD Menu
        let hddMenuItem = NSMenuItem(title: "HDD", action: nil, keyEquivalent: "")
        let hddMenu = NSMenu(title: "HDD")
        hddMenu.delegate = self
        hddMenuItem.submenu = hddMenu

        let openHDDItem = NSMenuItem(title: "Open Hard Disk...", action: #selector(openHDD(_:)), keyEquivalent: "")
        openHDDItem.target = self
        openHDDItem.identifier = NSUserInterfaceItemIdentifier("HDD-open")
        hddMenu.addItem(openHDDItem)

        let ejectHDDItem = NSMenuItem(title: "Eject Hard Disk", action: #selector(ejectHDD(_:)), keyEquivalent: "")
        ejectHDDItem.target = self
        ejectHDDItem.identifier = NSUserInterfaceItemIdentifier("HDD-eject")
        hddMenu.addItem(ejectHDDItem)

        hddMenu.addItem(NSMenuItem.separator())

        let createHDDItem = NSMenuItem(title: "Create Empty HDD...", action: #selector(createEmptyHDD(_:)), keyEquivalent: "")
        createHDDItem.target = self
        createHDDItem.identifier = NSUserInterfaceItemIdentifier("HDD-create")
        hddMenu.addItem(createHDDItem)

        let saveHDDItem = NSMenuItem(title: "Save HDD", action: #selector(saveHDD(_:)), keyEquivalent: "s")
        saveHDDItem.keyEquivalentModifierMask = [.command, .shift]
        saveHDDItem.target = self
        saveHDDItem.identifier = NSUserInterfaceItemIdentifier("HDD-save")
        hddMenu.addItem(saveHDDItem)

        // Shared Folder submenu (Windrv)
        hddMenu.addItem(NSMenuItem.separator())
        let sharedFolderItem = NSMenuItem(title: "Shared Folder", action: nil, keyEquivalent: "")
        let sharedFolderMenu = NSMenu(title: "Shared Folder")
        sharedFolderItem.submenu = sharedFolderMenu
        let sharedFolderStatusItem = NSMenuItem(title: "Not shared", action: #selector(sharedFolderStatus(_:)), keyEquivalent: "")
        sharedFolderStatusItem.target = self
        sharedFolderMenu.addItem(sharedFolderStatusItem)
        let chooseSharedFolderItem = NSMenuItem(title: "Choose Folder...", action: #selector(chooseSharedFolder(_:)), keyEquivalent: "")
        chooseSharedFolderItem.target = self
        sharedFolderMenu.addItem(chooseSharedFolderItem)
        let sharedFolderWritableItem = NSMenuItem(title: "Allow Writing", action: #selector(toggleSharedFolderWritable(_:)), keyEquivalent: "")
        sharedFolderWritableItem.target = self
        sharedFolderMenu.addItem(sharedFolderWritableItem)
        let stopSharedFolderItem = NSMenuItem(title: "Stop Sharing", action: #selector(stopSharedFolder(_:)), keyEquivalent: "")
        stopSharedFolderItem.target = self
        sharedFolderMenu.addItem(stopSharedFolderItem)
        hddMenu.addItem(sharedFolderItem)

        // Add separator before new submenus
        hddMenu.addItem(NSMenuItem.separator())

        // Storage Bus Mode submenu
        let busMenuItem = NSMenuItem(title: "Storage Bus Mode", action: nil, keyEquivalent: "")
        let busMenu = NSMenu(title: "Storage Bus Mode")
        busMenuItem.submenu = busMenu

        let busSASI = NSMenuItem(title: "SASI", action: #selector(setStorageBusSASI(_:)), keyEquivalent: "")
        busSASI.target = self
        busSASI.identifier = NSUserInterfaceItemIdentifier("HDD-bus-SASI")
        busMenu.addItem(busSASI)

        let busSCSI = NSMenuItem(title: "SCSI", action: #selector(setStorageBusSCSI(_:)), keyEquivalent: "")
        busSCSI.target = self
        busSCSI.identifier = NSUserInterfaceItemIdentifier("HDD-bus-SCSI")
        busMenu.addItem(busSCSI)

        let busSCSIU = NSMenuItem(title: "SCSI-U", action: #selector(setStorageBusSCSIU(_:)), keyEquivalent: "")
        busSCSIU.target = self
        busSCSIU.identifier = NSUserInterfaceItemIdentifier("HDD-bus-SCSIU")
        busMenu.addItem(busSCSIU)

        hddMenu.addItem(busMenuItem)

        // SASI Drives submenu: one entry per HDD slot (slot = ID * 2 + unit).
        // As with SCSI Devices, the entries are enabled from menuWillOpen(_:)
        // (SASI bus only) because NSMenu always enables submenu parents.
        let sasiDrivesMenuItem = NSMenuItem(title: "SASI Drives", action: nil, keyEquivalent: "")
        sasiDrivesMenuItem.identifier = NSUserInterfaceItemIdentifier("SASI-drives")
        let sasiDrivesMenu = NSMenu(title: "SASI Drives")
        sasiDrivesMenuItem.submenu = sasiDrivesMenu

        for slot in 0..<DiskMountState.usableHDDSlots {
            let driveItem = NSMenuItem(title: sasiDriveTitle(slot: slot), action: nil, keyEquivalent: "")
            driveItem.identifier = NSUserInterfaceItemIdentifier("SASI-drive-\(slot)")
            driveItem.tag = slot
            let driveMenu = NSMenu(title: "HD\(slot)")
            driveItem.submenu = driveMenu

            let openItem = NSMenuItem(title: "Open...", action: #selector(openSASIDrive(_:)), keyEquivalent: "")
            openItem.target = self
            openItem.tag = slot
            openItem.identifier = NSUserInterfaceItemIdentifier("SASI-open-\(slot)")
            driveMenu.addItem(openItem)

            let ejectItem = NSMenuItem(title: "Eject", action: #selector(ejectSASIDrive(_:)), keyEquivalent: "")
            ejectItem.target = self
            ejectItem.tag = slot
            ejectItem.identifier = NSUserInterfaceItemIdentifier("SASI-eject-\(slot)")
            driveMenu.addItem(ejectItem)

            sasiDrivesMenu.addItem(driveItem)
        }

        hddMenu.addItem(sasiDrivesMenuItem)

        // SCSI Devices submenu: ID 0 (the boot disk) and data disks at IDs 1-6.
        // The parent item has no action — its enabled state is driven by
        // menuWillOpen(_:) below, because NSMenu's auto-enable logic always
        // treats submenu-bearing items as enabled and would override a direct
        // isEnabled = false assignment.
        let scsiDevicesMenuItem = NSMenuItem(title: "SCSI Devices", action: nil, keyEquivalent: "")
        scsiDevicesMenuItem.identifier = NSUserInterfaceItemIdentifier("SCSI-devices")
        let scsiDevicesMenu = NSMenu(title: "SCSI Devices")
        scsiDevicesMenuItem.submenu = scsiDevicesMenu

        let scsiOpen0 = NSMenuItem(title: "Open SCSI (ID 0)...", action: #selector(openSCSI0(_:)), keyEquivalent: "")
        scsiOpen0.target = self
        scsiOpen0.identifier = NSUserInterfaceItemIdentifier("SCSI0-open")
        scsiDevicesMenu.addItem(scsiOpen0)

        let scsiEject0 = NSMenuItem(title: "Eject SCSI (ID 0)", action: #selector(ejectSCSI0(_:)), keyEquivalent: "")
        scsiEject0.target = self
        scsiEject0.identifier = NSUserInterfaceItemIdentifier("SCSI0-eject")
        scsiDevicesMenu.addItem(scsiEject0)

        scsiDevicesMenu.addItem(NSMenuItem.separator())

        for id in DiskMountState.scsiDataTargetIDs {
            let targetItem = NSMenuItem(title: scsiTargetTitle(id: id), action: nil, keyEquivalent: "")
            targetItem.identifier = NSUserInterfaceItemIdentifier("SCSI-target-\(id)")
            targetItem.tag = id
            let targetMenu = NSMenu(title: "SCSI ID \(id)")
            targetItem.submenu = targetMenu

            let openItem = NSMenuItem(title: "Open...", action: #selector(openSCSITarget(_:)), keyEquivalent: "")
            openItem.target = self
            openItem.tag = id
            openItem.identifier = NSUserInterfaceItemIdentifier("SCSI-open-\(id)")
            targetMenu.addItem(openItem)

            let ejectItem = NSMenuItem(title: "Eject", action: #selector(ejectSCSITarget(_:)), keyEquivalent: "")
            ejectItem.target = self
            ejectItem.tag = id
            ejectItem.identifier = NSUserInterfaceItemIdentifier("SCSI-eject-\(id)")
            targetMenu.addItem(ejectItem)

            scsiDevicesMenu.addItem(targetItem)
        }

        scsiDevicesMenu.addItem(NSMenuItem.separator())

        let scsiCreate0 = NSMenuItem(title: "Create Empty SCSI HDD...", action: #selector(createEmptySCSIHDD(_:)), keyEquivalent: "")
        scsiCreate0.target = self
        scsiCreate0.identifier = NSUserInterfaceItemIdentifier("SCSI0-create")
        scsiDevicesMenu.addItem(scsiCreate0)

        hddMenu.addItem(scsiDevicesMenuItem)

        let scsiUDevicesMenuItem = NSMenuItem(title: "SCSI-U Device", action: nil, keyEquivalent: "")
        scsiUDevicesMenuItem.identifier = NSUserInterfaceItemIdentifier("SCSIU-device")
        let scsiUDevicesMenu = NSMenu(title: "SCSI-U Device")
        scsiUDevicesMenuItem.submenu = scsiUDevicesMenu

        let scsiUStatus = NSMenuItem(title: "Status: Disconnected", action: nil, keyEquivalent: "")
        scsiUStatus.identifier = NSUserInterfaceItemIdentifier("SCSIU-status")
        scsiUStatus.isEnabled = false
        scsiUDevicesMenu.addItem(scsiUStatus)

        let scsiUConnect = NSMenuItem(title: "Connect SCSI-U", action: #selector(connectSCSIU(_:)), keyEquivalent: "")
        scsiUConnect.target = self
        scsiUConnect.identifier = NSUserInterfaceItemIdentifier("SCSIU-connect")
        scsiUDevicesMenu.addItem(scsiUConnect)

        let scsiUDisconnect = NSMenuItem(title: "Disconnect SCSI-U", action: #selector(disconnectSCSIU(_:)), keyEquivalent: "")
        scsiUDisconnect.target = self
        scsiUDisconnect.identifier = NSUserInterfaceItemIdentifier("SCSIU-disconnect")
        scsiUDevicesMenu.addItem(scsiUDisconnect)

        hddMenu.addItem(scsiUDevicesMenuItem)

        mainMenu.addItem(hddMenuItem)

        // Clock Menu
        let clockMenuItem = NSMenuItem(title: "Clock", action: nil, keyEquivalent: "")
        let clockMenu = NSMenu(title: "Clock")
        clockMenuItem.submenu = clockMenu

        // Target the app delegate directly: nil-targeted items depend on the
        // responder chain and go disabled whenever the game window isn't key.
        let clocks: [(String, Int, String)] = [
            ("1 MHz", 1, "1"), ("10 MHz", 10, "2"), ("16 MHz", 16, "3"),
            ("24 MHz (Default)", 24, "4"), ("", 0, ""),
            ("40 MHz", 40, "5"), ("50 MHz (Max)", 50, "6"),
        ]
        for (title, mhz, key) in clocks {
            guard mhz > 0 else {
                clockMenu.addItem(NSMenuItem.separator())
                continue
            }
            let item = NSMenuItem(title: title, action: #selector(selectCPUClock(_:)), keyEquivalent: key)
            item.keyEquivalentModifierMask = [.control]
            item.target = self
            item.representedObject = mhz
            clockMenu.addItem(item)
        }

        // Speed: extra emulated frames per displayed frame, on top of the
        // CPU clock above (which now runs at its nominal rate).
        clockMenu.addItem(NSMenuItem.separator())
        let speeds: [(String, Int)] = [
            ("Normal Speed", 1), ("Turbo 2x", 2), ("Turbo 3x", 3),
            ("Turbo 4x", 4), ("Turbo 5x", 5), ("No-Wait", 0),
        ]
        for (title, speed) in speeds {
            let item = NSMenuItem(title: title, action: #selector(setEmulationSpeed(_:)), keyEquivalent: "")
            item.target = self
            item.representedObject = speed
            clockMenu.addItem(item)
        }

        mainMenu.addItem(clockMenuItem)

        // Display Menu
        let displayMenuItem = NSMenuItem(title: "Display", action: nil, keyEquivalent: "")
        let displayMenu = NSMenu(title: "Display")
        displayMenuItem.submenu = displayMenu

        let rotateItem = NSMenuItem(title: "Rotate Screen", action: #selector(rotateScreen(_:)), keyEquivalent: "r")
        rotateItem.target = self
        displayMenu.addItem(rotateItem)

        let landscapeItem = NSMenuItem(title: "Landscape Mode", action: #selector(setLandscapeMode(_:)), keyEquivalent: "")
        landscapeItem.target = self
        displayMenu.addItem(landscapeItem)

        let portraitItem = NSMenuItem(title: "Portrait Mode", action: #selector(setPortraitMode(_:)), keyEquivalent: "")
        portraitItem.target = self
        displayMenu.addItem(portraitItem)

        displayMenu.addItem(NSMenuItem.separator())

        let screenshotItem = NSMenuItem(title: "Take Screenshot...", action: #selector(takeScreenshot(_:)), keyEquivalent: "p")
        screenshotItem.keyEquivalentModifierMask = [.command, .shift]
        screenshotItem.target = self
        screenshotItem.identifier = NSUserInterfaceItemIdentifier("Display-take-screenshot")
        displayMenu.addItem(screenshotItem)

        let recordingItem = NSMenuItem(title: "Start Recording...", action: #selector(toggleScreenRecording(_:)), keyEquivalent: "r")
        recordingItem.keyEquivalentModifierMask = [.command, .shift]
        recordingItem.target = self
        recordingItem.identifier = NSUserInterfaceItemIdentifier("Display-toggle-recording")
        displayMenu.addItem(recordingItem)

        displayMenu.addItem(NSMenuItem.separator())

        let crtSettingsItem = NSMenuItem(title: "CRT Settings...", action: #selector(showCRTSettings(_:)), keyEquivalent: ",")
        crtSettingsItem.keyEquivalentModifierMask = [.command, .shift]
        crtSettingsItem.target = self
        displayMenu.addItem(crtSettingsItem)

        // Debug menu items (Invert/Tint) removed

        // CRT Display Mode submenu
        displayMenu.addItem(NSMenuItem.separator())
        let crtMenuItem = NSMenuItem(title: "CRT Display Mode", action: nil, keyEquivalent: "")
        crtMenuItem.identifier = NSUserInterfaceItemIdentifier("Display-CRTMode")
        let crtSubmenu = NSMenu(title: "CRT Display Mode")
        crtMenuItem.submenu = crtSubmenu

        let crtOff = NSMenuItem(title: "Off", action: #selector(setCRTModeOff(_:)), keyEquivalent: "")
        crtOff.target = self
        crtOff.identifier = NSUserInterfaceItemIdentifier("CRTMode-off")
        crtSubmenu.addItem(crtOff)

        let crtSubtle = NSMenuItem(title: "Subtle", action: #selector(setCRTModeSubtle(_:)), keyEquivalent: "")
        crtSubtle.target = self
        crtSubtle.identifier = NSUserInterfaceItemIdentifier("CRTMode-subtle")
        crtSubmenu.addItem(crtSubtle)

        let crtStandard = NSMenuItem(title: "Standard", action: #selector(setCRTModeStandard(_:)), keyEquivalent: "")
        crtStandard.target = self
        crtStandard.identifier = NSUserInterfaceItemIdentifier("CRTMode-standard")
        crtSubmenu.addItem(crtStandard)

        let crtEnhanced = NSMenuItem(title: "Enhanced", action: #selector(setCRTModeEnhanced(_:)), keyEquivalent: "")
        crtEnhanced.target = self
        crtEnhanced.identifier = NSUserInterfaceItemIdentifier("CRTMode-enhanced")
        crtSubmenu.addItem(crtEnhanced)

        displayMenu.addItem(crtMenuItem)

        // Background Video submenu
        let bgMenuItem = NSMenuItem(title: "Background Video", action: nil, keyEquivalent: "")
        let bgMenu = NSMenu(title: "Background Video")
        bgMenuItem.submenu = bgMenu

        let setVideo = NSMenuItem(title: "Set Video File…", action: #selector(setBackgroundVideo(_:)), keyEquivalent: "")
        setVideo.target = self
        bgMenu.addItem(setVideo)

        let removeVideo = NSMenuItem(title: "Remove Video", action: #selector(removeBackgroundVideo(_:)), keyEquivalent: "")
        removeVideo.target = self
        bgMenu.addItem(removeVideo)

        bgMenu.addItem(NSMenuItem.separator())

        let enableVideo = NSMenuItem(title: "Superimpose", action: #selector(toggleBackgroundVideo(_:)), keyEquivalent: "")
        enableVideo.target = self
        enableVideo.identifier = NSUserInterfaceItemIdentifier("BGVideo-Enable")
        bgMenu.addItem(enableVideo)

        let threshItem = NSMenuItem(title: "Threshold", action: #selector(adjustBGVideoThreshold(_:)), keyEquivalent: "")
        threshItem.target = self
        threshItem.identifier = NSUserInterfaceItemIdentifier("BGVideo-Threshold")
        bgMenu.addItem(threshItem)

        let softItem = NSMenuItem(title: "Softness", action: #selector(adjustBGVideoSoftness(_:)), keyEquivalent: "")
        softItem.target = self
        softItem.identifier = NSUserInterfaceItemIdentifier("BGVideo-Softness")
        bgMenu.addItem(softItem)

        let alphaItem = NSMenuItem(title: "Intensity", action: #selector(adjustBGVideoAlpha(_:)), keyEquivalent: "")
        alphaItem.target = self
        alphaItem.identifier = NSUserInterfaceItemIdentifier("BGVideo-Alpha")
        bgMenu.addItem(alphaItem)

        let brightnessItem = NSMenuItem(title: "Video Brightness", action: nil, keyEquivalent: "")
        let brightnessMenu = NSMenu(title: "Video Brightness")
        for level in SuperimposeManager.VideoBrightness.allCases {
            let item = NSMenuItem(title: level.menuTitle, action: #selector(setBGVideoBrightness(_:)), keyEquivalent: "")
            item.target = self
            item.representedObject = level.rawValue
            brightnessMenu.addItem(item)
        }
        brightnessItem.submenu = brightnessMenu
        bgMenu.addItem(brightnessItem)


        displayMenu.addItem(bgMenuItem)

        mainMenu.addItem(displayMenuItem)

        // System Menu
        let systemMenuItem = NSMenuItem(title: "System", action: nil, keyEquivalent: "")
        let systemMenu = NSMenu(title: "System")
        systemMenuItem.submenu = systemMenu

        let resetItem = NSMenuItem(title: "Reset System", action: #selector(resetSystem(_:)), keyEquivalent: "")
        resetItem.target = self
        systemMenu.addItem(resetItem)

        let resetOPT1Item = NSMenuItem(title: "Reset with OPT.1 Held", action: #selector(resetSystemHoldingOPT1(_:)), keyEquivalent: "")
        resetOPT1Item.target = self
        resetOPT1Item.toolTip = "Boots with the standard device order (floppy first), ignoring the boot device set in SRAM"
        systemMenu.addItem(resetOPT1Item)

        let mouseToggleItem = NSMenuItem(title: "Use MPX68K Mouse", action: #selector(toggleMouseMode(_:)), keyEquivalent: "m")
        mouseToggleItem.keyEquivalentModifierMask = [.command, .shift]
        mouseToggleItem.target = self
        mouseToggleItem.identifier = NSUserInterfaceItemIdentifier("Display-mouse-mode")
        systemMenu.addItem(mouseToggleItem)

        let inputToggleItem = NSMenuItem(title: "Joycard Mode", action: #selector(toggleInputMode(_:)), keyEquivalent: "")
        inputToggleItem.target = self
        systemMenu.addItem(inputToggleItem)

        let usKeyboardItem = NSMenuItem(title: "US Keyboard Layout", action: #selector(toggleUSKeyboardLayout(_:)), keyEquivalent: "")
        usKeyboardItem.target = self
        systemMenu.addItem(usKeyboardItem)

        let functionKeysItem = NSMenuItem(title: "Key Remapping (F11–F20)", action: nil, keyEquivalent: "")
        let functionKeysMenu = NSMenu(title: "Key Remapping (F11–F20)")
        GameScene.migrateFunctionKeyMappings()
        for functionKey in GameScene.configurableFunctionKeys {
            let keyItem = NSMenuItem(title: functionKey.name, action: nil, keyEquivalent: "")
            let keyMenu = NSMenu(title: functionKey.name)
            for (index, action) in GameScene.functionKeyActions.enumerated() {
                let item = NSMenuItem(title: action.name, action: #selector(setFunctionKeyMapping(_:)), keyEquivalent: "")
                item.target = self
                item.representedObject = ["key": functionKey.name, "action": index] as [String: Any]
                keyMenu.addItem(item)
            }
            keyItem.submenu = keyMenu
            functionKeysMenu.addItem(keyItem)
        }
        functionKeysItem.submenu = functionKeysMenu
        systemMenu.addItem(functionKeysItem)

        let midiOutputItem = NSMenuItem(title: "MIDI Output", action: nil, keyEquivalent: "")
        let midiOutputMenu = NSMenu(title: "MIDI Output")
        for (title, action) in [
            ("External MIDI", #selector(useExternalMIDI(_:))),
            ("Internal SC-55", #selector(useInternalSC55(_:))),
            ("Choose SC-55 ROM Folder...", #selector(chooseSC55ROMFolder(_:))),
            ("SC-55 Volume...", #selector(showSC55Volume(_:))),
            ("Test SC-55 Sound", #selector(testSC55Sound(_:)))
        ] {
            let item = NSMenuItem(title: title, action: action, keyEquivalent: "")
            item.target = self
            midiOutputMenu.addItem(item)
        }
        midiOutputItem.submenu = midiOutputMenu
        systemMenu.addItem(midiOutputItem)

        let midiDelayItem = NSMenuItem(title: "MIDI Output Delay...", action: #selector(setMIDIDelay(_:)), keyEquivalent: "")
        midiDelayItem.target = self
        systemMenu.addItem(midiDelayItem)

        // Main memory size in SRAM ($ED0008), shared with SWITCH.X: the items are
        // rebuilt each time the submenu opens (menuNeedsUpdate), so they follow it.
        let mainMemoryItem = NSMenuItem(title: "Main Memory", action: nil, keyEquivalent: "")
        let mainMemoryMenu = NSMenu(title: "Main Memory")
        mainMemoryMenu.delegate = self
        mainMemoryItem.submenu = mainMemoryMenu
        systemMenu.addItem(mainMemoryItem)

        let deleteIplItem = NSMenuItem(title: "Delete IPLROM.DAT...", action: #selector(deleteIPLROM(_:)), keyEquivalent: "")
        deleteIplItem.target = self
        deleteIplItem.identifier = NSUserInterfaceItemIdentifier("ROM-delete-IPL")
        systemMenu.addItem(deleteIplItem)

        // Serial Communication submenu
        systemMenu.addItem(NSMenuItem.separator())
        let serialMenuItem = NSMenuItem(title: "Serial Communication", action: nil, keyEquivalent: "")
        let serialMenu = NSMenu(title: "Serial Communication")
        serialMenuItem.submenu = serialMenu

        let mouseOnlyItem = NSMenuItem(title: "Mouse Only (Default)", action: #selector(setSerialMouseOnly(_:)), keyEquivalent: "")
        mouseOnlyItem.target = self
        mouseOnlyItem.identifier = NSUserInterfaceItemIdentifier("Serial-mouseOnly")
        serialMenu.addItem(mouseOnlyItem)

        let ptyItem = NSMenuItem(title: "PTY (Terminal Access)", action: #selector(setSerialPTY(_:)), keyEquivalent: "")
        ptyItem.target = self
        ptyItem.identifier = NSUserInterfaceItemIdentifier("Serial-PTY")
        serialMenu.addItem(ptyItem)

        let tcpItem = NSMenuItem(title: "TCP Connection...", action: #selector(setSerialTCP(_:)), keyEquivalent: "")
        tcpItem.target = self
        tcpItem.identifier = NSUserInterfaceItemIdentifier("Serial-TCP")
        serialMenu.addItem(tcpItem)

        let tcpServerItem = NSMenuItem(title: "TCP Server...", action: #selector(setSerialTCPServer(_:)), keyEquivalent: "")
        tcpServerItem.target = self
        tcpServerItem.identifier = NSUserInterfaceItemIdentifier("Serial-TCPServer")
        serialMenu.addItem(tcpServerItem)

        serialMenu.addItem(NSMenuItem.separator())

        let disconnectItem = NSMenuItem(title: "Disconnect", action: #selector(disconnectSerial(_:)), keyEquivalent: "")
        disconnectItem.target = self
        serialMenu.addItem(disconnectItem)

        serialMenu.addItem(NSMenuItem.separator())

        // CRITICAL: SCC Compatibility Mode toggle - this was causing the infinite loop
        let compatItem = NSMenuItem(title: "Original Mouse SCC (Compat)", action: #selector(toggleSCCCompatMode(_:)), keyEquivalent: "")
        compatItem.target = self
        compatItem.identifier = NSUserInterfaceItemIdentifier("Serial-CompatMouse")
        serialMenu.addItem(compatItem)

        systemMenu.addItem(serialMenuItem)

        // Disk State Management submenu
        systemMenu.addItem(NSMenuItem.separator())
        let diskStateMenuItem = NSMenuItem(title: "Disk State Management", action: nil, keyEquivalent: "")
        let diskStateMenu = NSMenu(title: "Disk State Management")
        diskStateMenuItem.submenu = diskStateMenu

        // Auto-Mount Mode submenu
        let autoMountMenuItem = NSMenuItem(title: "Auto-Mount Mode", action: nil, keyEquivalent: "")
        let autoMountMenu = NSMenu(title: "Auto-Mount Mode")
        autoMountMenuItem.submenu = autoMountMenu

        let disabledItem = NSMenuItem(title: "Disabled", action: #selector(setAutoMountDisabled(_:)), keyEquivalent: "")
        disabledItem.target = self
        disabledItem.identifier = NSUserInterfaceItemIdentifier("AutoMount-disabled")
        autoMountMenu.addItem(disabledItem)

        let lastSessionItem = NSMenuItem(title: "Restore Last Session", action: #selector(setAutoMountLastSession(_:)), keyEquivalent: "")
        lastSessionItem.target = self
        lastSessionItem.identifier = NSUserInterfaceItemIdentifier("AutoMount-lastSession")
        autoMountMenu.addItem(lastSessionItem)

        let smartLoadItem = NSMenuItem(title: "Smart Load", action: #selector(setAutoMountSmartLoad(_:)), keyEquivalent: "")
        smartLoadItem.target = self
        smartLoadItem.identifier = NSUserInterfaceItemIdentifier("AutoMount-smartLoad")
        autoMountMenu.addItem(smartLoadItem)

        let manualItem = NSMenuItem(title: "Manual Selection", action: #selector(setAutoMountManual(_:)), keyEquivalent: "")
        manualItem.target = self
        manualItem.identifier = NSUserInterfaceItemIdentifier("AutoMount-manual")
        autoMountMenu.addItem(manualItem)

        diskStateMenu.addItem(autoMountMenuItem)
        diskStateMenu.addItem(NSMenuItem.separator())

        let saveStateItem = NSMenuItem(title: "Save Current State", action: #selector(saveDiskState(_:)), keyEquivalent: "s")
        saveStateItem.keyEquivalentModifierMask = [.command, .option]
        saveStateItem.target = self
        diskStateMenu.addItem(saveStateItem)

        let clearStateItem = NSMenuItem(title: "Clear Saved State", action: #selector(clearDiskState(_:)), keyEquivalent: "")
        clearStateItem.target = self
        diskStateMenu.addItem(clearStateItem)

        let showStateItem = NSMenuItem(title: "Show State Information", action: #selector(showDiskStateInfo(_:)), keyEquivalent: "")
        showStateItem.target = self
        diskStateMenu.addItem(showStateItem)

        systemMenu.addItem(diskStateMenuItem)

        // JoyportU Settings submenu
        systemMenu.addItem(NSMenuItem.separator())
        let joyportUMenuItem = NSMenuItem(title: "JoyportU Settings", action: nil, keyEquivalent: "")
        let joyportUMenu = NSMenu(title: "JoyportU Settings")
        joyportUMenuItem.submenu = joyportUMenu

        let joyportUDisabledItem = NSMenuItem(title: "Disabled", action: #selector(setJoyportUDisabled(_:)), keyEquivalent: "")
        joyportUDisabledItem.target = self
        joyportUDisabledItem.identifier = NSUserInterfaceItemIdentifier("JoyportU-disabled")
        joyportUMenu.addItem(joyportUDisabledItem)

        let notifyModeItem = NSMenuItem(title: "Notify Mode", action: #selector(setJoyportUNotifyMode(_:)), keyEquivalent: "")
        notifyModeItem.target = self
        notifyModeItem.identifier = NSUserInterfaceItemIdentifier("JoyportU-notifyMode")
        joyportUMenu.addItem(notifyModeItem)

        let commandModeItem = NSMenuItem(title: "Command Mode", action: #selector(setJoyportUCommandMode(_:)), keyEquivalent: "")
        commandModeItem.target = self
        commandModeItem.identifier = NSUserInterfaceItemIdentifier("JoyportU-commandMode")
        joyportUMenu.addItem(commandModeItem)

        systemMenu.addItem(joyportUMenuItem)

        mainMenu.addItem(systemMenuItem)

        // Window Menu (standard)
        let windowMenuItem = NSMenuItem(title: "Window", action: nil, keyEquivalent: "")
        let windowMenu = NSMenu(title: "Window")
        windowMenuItem.submenu = windowMenu

        let minimizeItem = NSMenuItem(title: "Minimize", action: #selector(NSWindow.performMiniaturize(_:)), keyEquivalent: "m")
        windowMenu.addItem(minimizeItem)

        let zoomItem = NSMenuItem(title: "Zoom", action: #selector(NSWindow.performZoom(_:)), keyEquivalent: "")
        windowMenu.addItem(zoomItem)

        windowMenu.addItem(NSMenuItem.separator())

        let softwareKeyboardItem = NSMenuItem(
            title: "Software Keyboard",
            action: #selector(toggleSoftwareKeyboard(_:)),
            keyEquivalent: "k"
        )
        softwareKeyboardItem.keyEquivalentModifierMask = [.command, .option]
        softwareKeyboardItem.target = self
        windowMenu.addItem(softwareKeyboardItem)

        windowMenu.addItem(NSMenuItem.separator())

        let bringAllToFrontItem = NSMenuItem(title: "Bring All to Front", action: #selector(NSApplication.arrangeInFront(_:)), keyEquivalent: "")
        windowMenu.addItem(bringAllToFrontItem)

        mainMenu.addItem(windowMenuItem)

        // Debug Menu
        let debugMenuItem = NSMenuItem(title: "Debug", action: nil, keyEquivalent: "")
        let debugMenu = NSMenu(title: "Debug")
        debugMenuItem.submenu = debugMenu
        // Note: ⌘⇧M is taken by "Use MPX68K Mouse" (System menu), so the
        // monitor uses ⌥⌘M to avoid a key-equivalent conflict.
        let monitorItem = NSMenuItem(
            title: "Machine Monitor",
            action: #selector(showMachineMonitor),
            keyEquivalent: "m"
        )
        monitorItem.keyEquivalentModifierMask = [.command, .option]
        debugMenu.addItem(monitorItem)
        mainMenu.addItem(debugMenuItem)

        // Help Menu
        let helpMenuItem = NSMenuItem(title: "Help", action: nil, keyEquivalent: "")
        let helpMenu = NSMenu(title: "Help")
        helpMenuItem.submenu = helpMenu

        let helpItem = NSMenuItem(title: "MPX68K Help", action: #selector(NSApplication.showHelp(_:)), keyEquivalent: "?")
        helpMenu.addItem(helpItem)

        mainMenu.addItem(helpMenuItem)

        // Wire system menus for AppKit
        NSApp.servicesMenu = servicesMenu
        NSApp.windowsMenu = windowMenu
        NSApp.helpMenu = helpMenu

        // Set the new main menu
        NSApplication.shared.mainMenu = mainMenu

        infoLog("Successfully rebuilt menu system programmatically", category: .ui)
    }

    // MARK: - CRT Display Mode Actions
    private func persistCRTPreset(_ preset: CRTPreset) {
        UserDefaults.standard.set(preset.rawValue, forKey: "CRTDisplayPreset")
    }

    @objc func setCRTModeOff(_ sender: Any?) {
        if let scene = gameViewController?.gameScene { scene.setCRTDisplayPreset(.off) } else { persistCRTPreset(.off) }
        updateCRTMenuCheckmarks()
    }
    @objc func setCRTModeSubtle(_ sender: Any?) {
        if let scene = gameViewController?.gameScene { scene.setCRTDisplayPreset(.subtle) } else { persistCRTPreset(.subtle) }
        updateCRTMenuCheckmarks()
    }
    @objc func setCRTModeStandard(_ sender: Any?) {
        if let scene = gameViewController?.gameScene { scene.setCRTDisplayPreset(.standard) } else { persistCRTPreset(.standard) }
        updateCRTMenuCheckmarks()
    }
    @objc func setCRTModeEnhanced(_ sender: Any?) {
        if let scene = gameViewController?.gameScene { scene.setCRTDisplayPreset(.enhanced) } else { persistCRTPreset(.enhanced) }
        updateCRTMenuCheckmarks()
    }

    private func currentCRTPreset() -> CRTPreset {
        if let s = UserDefaults.standard.string(forKey: "CRTDisplayPreset"), let p = CRTPreset(rawValue: s) {
            return p
        }
        return .off
    }

    // Helper: find item by identifier in a menu (no native API)
    private func menuItem(in menu: NSMenu, withIdentifier raw: String) -> NSMenuItem? {
        let id = NSUserInterfaceItemIdentifier(raw)
        for item in menu.items {
            if item.identifier == id { return item }
        }
        return nil
    }

    func updateCRTMenuCheckmarks() {
        guard let mainMenu = NSApplication.shared.mainMenu else { return }
        for mi in mainMenu.items where mi.title == "Display" {
            guard let displayMenu = mi.submenu else { continue }
            if let crtMenuItem = menuItem(in: displayMenu, withIdentifier: "Display-CRTMode"),
               let crtSub = crtMenuItem.submenu {
                let preset = currentCRTPreset()
                for item in crtSub.items {
                    item.state = .off
                }
                let idMap: [CRTPreset: String] = [
                    .off: "CRTMode-off",
                    .subtle: "CRTMode-subtle",
                    .standard: "CRTMode-standard",
                    .enhanced: "CRTMode-enhanced"
                ]
                if let id = idMap[preset], let mark = menuItem(in: crtSub, withIdentifier: id) {
                    mark.state = .on
                }
            }
            // Debug checkmarks removed
        }
    }

    // MARK: - Show CRT Settings Panel
    @objc func showCRTSettings(_ sender: Any?) {
        guard let scene = gameViewController?.gameScene else { return }

        // Check if settings window is already open
        if let windowController = scene.crtSettingsWindowController as? CRTSettingsWindowController {
            windowController.window?.makeKeyAndOrderFront(nil)
            return
        }

        // Create new SwiftUI settings window
        let current = scene.currentCRTSettings()
        let preset = scene.crtPreset
        let windowController = CRTSettingsWindowController(
            gameScene: scene,
            settings: current,
            preset: preset
        )
        scene.crtSettingsWindowController = windowController
        windowController.show()
    }

    // MARK: - Machine Monitor

    private var monitorWindowController: MonitorWindowController?

    @objc func showMachineMonitor(_ sender: Any? = nil) {
        if monitorWindowController == nil {
            monitorWindowController = MonitorWindowController()
        }
        monitorWindowController?.show()
    }

    // MARK: - Software Keyboard

    private var softwareKeyboardWindowController: SoftwareKeyboardWindowController?

    @objc func toggleSoftwareKeyboard(_ sender: Any? = nil) {
        // The menu/shortcut may have swallowed a host key-up event.
        gameViewController?.gameScene?.releaseHostKeyboard()
        if let controller = softwareKeyboardWindowController, controller.isVisible {
            controller.hide()
            return
        }
        if softwareKeyboardWindowController == nil {
            softwareKeyboardWindowController = SoftwareKeyboardWindowController()
        }
        softwareKeyboardWindowController?.show()
    }

    // Debug toggle handlers removed

    private func setupHDDMenu() {
        // Find and modify the HDD menu programmatically
        guard let mainMenu = NSApplication.shared.mainMenu else {
            errorLog("Could not find main menu", category: .ui)
            return
        }
        
        // Look for HDD menu item
        for menuItem in mainMenu.items {
            if let submenu = menuItem.submenu {
                // Search for "HDD" menu or containing HDD-related items
                if submenu.title.contains("HDD") || 
                   submenu.items.contains(where: { $0.title.contains("Hard Disk") || $0.title.contains("ハードディスク") }) {
                    
                    // debugLog("Found HDD menu: \(submenu.title)", category: .ui)
                    // Avoid duplicate insertion
                    if submenu.items.contains(where: { $0.title.contains("Create Empty HDD") }) {
                        debugLog("HDD creation items already present", category: .ui)
                        return
                    }
                    
                    // Add separator if not already present
                    let separator = NSMenuItem.separator()
                    submenu.addItem(separator)
                    
                    // Add "Create Empty HDD..." menu item
                    let createHDDItem = NSMenuItem(
                        title: "Create Empty HDD...",
                        action: #selector(createEmptyHDD(_:)),
                        keyEquivalent: ""
                    )
                    createHDDItem.target = self
                    submenu.addItem(createHDDItem)
                    
                    // Add "Save HDD" menu item
                    let saveHDDItem = NSMenuItem(
                        title: "Save HDD",
                        action: #selector(saveHDD(_:)),
                        keyEquivalent: "s"
                    )
                    saveHDDItem.keyEquivalentModifierMask = [.command, .shift]
                    saveHDDItem.target = self
                    submenu.addItem(saveHDDItem)
                    
                    infoLog("Added 'Create Empty HDD...' and 'Save HDD' menu items", category: .ui)
                    return
                }
            }
        }
        
        // If HDD menu not found, check File menu as backup
        for menuItem in mainMenu.items {
            if let submenu = menuItem.submenu,
               submenu.title.contains("File") || submenu.title.contains("ファイル") {
                
                // debugLog("Adding HDD creation to File menu as fallback", category: .ui)
                
                let separator = NSMenuItem.separator()
                submenu.addItem(separator)
                
                let createHDDItem = NSMenuItem(
                    title: "Create Empty HDD...",
                    action: #selector(createEmptyHDD(_:)),
                    keyEquivalent: ""
                )
                createHDDItem.target = self
                submenu.addItem(createHDDItem)
                
                let saveHDDItem = NSMenuItem(
                    title: "Save HDD",
                    action: #selector(saveHDD(_:)),
                    keyEquivalent: "s"
                )
                saveHDDItem.keyEquivalentModifierMask = [.command, .shift]
                saveHDDItem.target = self
                submenu.addItem(saveHDDItem)
                
                infoLog("Added 'Create Empty HDD...' and 'Save HDD' to File menu", category: .ui)
                return
            }
        }
        
        errorLog("Could not find suitable menu to add HDD creation item", category: .ui)
    }
    
    private func setupSettingsMenu() {
        guard let mainMenu = NSApplication.shared.mainMenu else {
            errorLog("Could not find main menu for settings", category: .ui)
            return
        }
        
        // Look for Settings or Options menu, or add to main menu if not found
        for menuItem in mainMenu.items {
            if let submenu = menuItem.submenu {
                // Check for Settings, Preferences, Options, or X68000 menu
                if submenu.title.contains("Settings") || 
                   submenu.title.contains("Preferences") ||
                   submenu.title.contains("Options") ||
                   submenu.title.contains("MPX68K") {
                    
                    // debugLog("Found settings menu: \(submenu.title)", category: .ui)
                    addAutoMountMenuItem(to: submenu)
                    addSerialMenuItem(to: submenu)
                    addJoyportUMenuItem(to: submenu)
                    return
                }
            }
        }
        
        // If no settings menu found, add to the app menu (first menu)
        if let firstMenuItem = mainMenu.items.first,
           let firstSubmenu = firstMenuItem.submenu {
            // debugLog("Adding auto-mount setting to app menu as fallback", category: .ui)
            addAutoMountMenuItem(to: firstSubmenu)
            addSerialMenuItem(to: firstSubmenu)
            addJoyportUMenuItem(to: firstSubmenu)
        }
    }
    
    private func addAutoMountMenuItem(to menu: NSMenu) {
        // Skip if already added
        if menu.items.contains(where: { $0.submenu?.title == "Disk State Management" }) {
            debugLog("'Disk State Management' menu already present", category: .ui)
            return
        }
        // Separator will be added automatically before Quit menu
        
        // Create Disk State Management submenu
        let diskStateSubmenu = NSMenu(title: "Disk State Management")
        let diskStateMenuItem = NSMenuItem(
            title: "Disk State Management",
            action: nil,
            keyEquivalent: ""
        )
        diskStateMenuItem.submenu = diskStateSubmenu
        
        // Auto-Mount Mode submenu
        let autoMountSubmenu = NSMenu(title: "Auto-Mount Mode")
        let autoMountMenuItem = NSMenuItem(
            title: "Auto-Mount Mode",
            action: nil,
            keyEquivalent: ""
        )
        autoMountMenuItem.submenu = autoMountSubmenu
        
        // Auto-Mount Mode options
        let disabledItem = NSMenuItem(
            title: "Disabled",
            action: #selector(setAutoMountDisabled(_:)),
            keyEquivalent: ""
        )
        disabledItem.target = self
        disabledItem.identifier = NSUserInterfaceItemIdentifier("AutoMount-disabled")
        
        let lastSessionItem = NSMenuItem(
            title: "Restore Last Session",
            action: #selector(setAutoMountLastSession(_:)),
            keyEquivalent: ""
        )
        lastSessionItem.target = self
        lastSessionItem.identifier = NSUserInterfaceItemIdentifier("AutoMount-lastSession")
        
        let smartLoadItem = NSMenuItem(
            title: "Smart Load",
            action: #selector(setAutoMountSmartLoad(_:)),
            keyEquivalent: ""
        )
        smartLoadItem.target = self
        smartLoadItem.identifier = NSUserInterfaceItemIdentifier("AutoMount-smartLoad")
        
        let manualItem = NSMenuItem(
            title: "Manual Selection",
            action: #selector(setAutoMountManual(_:)),
            keyEquivalent: ""
        )
        manualItem.target = self
        manualItem.identifier = NSUserInterfaceItemIdentifier("AutoMount-manual")
        
        // Add mode items to submenu
        autoMountSubmenu.addItem(disabledItem)
        autoMountSubmenu.addItem(lastSessionItem)
        autoMountSubmenu.addItem(smartLoadItem)
        autoMountSubmenu.addItem(manualItem)
        
        // State management actions
        let separator1 = NSMenuItem.separator()
        let saveStateItem = NSMenuItem(
            title: "Save Current State",
            action: #selector(saveDiskState(_:)),
            keyEquivalent: ""
        )
        saveStateItem.target = self
        saveStateItem.keyEquivalent = "s"
        saveStateItem.keyEquivalentModifierMask = [.command, .option]
        
        let clearStateItem = NSMenuItem(
            title: "Clear Saved State",
            action: #selector(clearDiskState(_:)),
            keyEquivalent: ""
        )
        clearStateItem.target = self
        
        let showStateItem = NSMenuItem(
            title: "Show State Information",
            action: #selector(showDiskStateInfo(_:)),
            keyEquivalent: ""
        )
        showStateItem.target = self
        
        // Add items to disk state submenu
        diskStateSubmenu.addItem(autoMountMenuItem)
        diskStateSubmenu.addItem(separator1)
        diskStateSubmenu.addItem(saveStateItem)
        diskStateSubmenu.addItem(clearStateItem)
        diskStateSubmenu.addItem(showStateItem)
        
        // Insert before Quit menu item (find Quit and insert before it)  
        var insertIndex = menu.items.count
        for (index, item) in menu.items.enumerated() {
            if item.keyEquivalent == "q" && item.action == #selector(NSApplication.terminate(_:)) {
                insertIndex = index
                break
            }
        }
        
        // Add separator before Disk State Management if not already present
        if insertIndex > 0 && !menu.items[insertIndex - 1].isSeparatorItem {
            let separator = NSMenuItem.separator()
            menu.insertItem(separator, at: insertIndex)
            insertIndex += 1  // Adjust for the separator we just added
        }
        
        menu.insertItem(diskStateMenuItem, at: insertIndex)
        
        infoLog("Added 'Disk State Management' menu with AutoMountMode options", category: .ui)
    }
    
    private func addSerialMenuItem(to menu: NSMenu) {
        // Skip if already added
        if menu.items.contains(where: { $0.submenu?.title == "Serial Communication" }) {
            debugLog("'Serial Communication' menu already present", category: .ui)
            return
        }
        // Create Serial Communication submenu
        let serialSubmenu = NSMenu(title: "Serial Communication")
        let serialMenuItem = NSMenuItem(
            title: "Serial Communication",
            action: nil,
            keyEquivalent: ""
        )
        serialMenuItem.submenu = serialSubmenu
        
        // Serial mode options
        let mouseOnlyItem = NSMenuItem(
            title: "Mouse Only (Default)",
            action: #selector(setSerialMouseOnly(_:)),
            keyEquivalent: ""
        )
        mouseOnlyItem.target = self
        mouseOnlyItem.identifier = NSUserInterfaceItemIdentifier("Serial-mouseOnly")
        
        let ptyItem = NSMenuItem(
            title: "PTY (Terminal Access)",
            action: #selector(setSerialPTY(_:)),
            keyEquivalent: ""
        )
        ptyItem.target = self
        ptyItem.identifier = NSUserInterfaceItemIdentifier("Serial-PTY")
        
        let tcpItem = NSMenuItem(
            title: "TCP Connection...",
            action: #selector(setSerialTCP(_:)),
            keyEquivalent: ""
        )
        tcpItem.target = self
        tcpItem.identifier = NSUserInterfaceItemIdentifier("Serial-TCP")
        
        let tcpServerItem = NSMenuItem(
            title: "TCP Server...",
            action: #selector(setSerialTCPServer(_:)),
            keyEquivalent: ""
        )
        tcpServerItem.target = self
        tcpServerItem.identifier = NSUserInterfaceItemIdentifier("Serial-TCPServer")
        
        let separator = NSMenuItem.separator()

        let compatItem = NSMenuItem(
            title: "Original Mouse SCC (Compat)",
            action: #selector(toggleSCCCompatMode(_:)),
            keyEquivalent: ""
        )
        compatItem.target = self
        compatItem.identifier = NSUserInterfaceItemIdentifier("Serial-CompatMouse")
        
        let disconnectItem = NSMenuItem(
            title: "Disconnect",
            action: #selector(disconnectSerial(_:)),
            keyEquivalent: ""
        )
        disconnectItem.target = self
        
        // Add mode items to submenu
        serialSubmenu.addItem(mouseOnlyItem)
        serialSubmenu.addItem(ptyItem)
        serialSubmenu.addItem(tcpItem)
        serialSubmenu.addItem(tcpServerItem)
        serialSubmenu.addItem(separator)
        serialSubmenu.addItem(disconnectItem)
        serialSubmenu.addItem(NSMenuItem.separator())
        serialSubmenu.addItem(compatItem)
        
        // Find insertion point before Quit menu item
        var insertIndex = menu.items.count
        for (index, item) in menu.items.enumerated() {
            if item.keyEquivalent == "q" && item.action == #selector(NSApplication.terminate(_:)) {
                insertIndex = index
                break
            }
        }
        
        // Add separator before Serial Communication if not already present
        if insertIndex > 0 && !menu.items[insertIndex - 1].isSeparatorItem {
            let separator = NSMenuItem.separator()
            menu.insertItem(separator, at: insertIndex)
            insertIndex += 1
        }
        
        menu.insertItem(serialMenuItem, at: insertIndex)
        
        infoLog("Added 'Serial Communication' menu with mode options", category: .ui)
    }
    
    private func addJoyportUMenuItem(to menu: NSMenu) {
        // Skip if already added
        if menu.items.contains(where: { $0.submenu?.title == "JoyportU Settings" }) {
            debugLog("'JoyportU Settings' menu already present", category: .ui)
            return
        }
        // Create JoyportU submenu
        let joyportUSubmenu = NSMenu(title: "JoyportU Settings")
        let joyportUMenuItem = NSMenuItem(
            title: "JoyportU Settings",
            action: nil,
            keyEquivalent: ""
        )
        joyportUMenuItem.submenu = joyportUSubmenu
        
        // JoyportU mode options
        let disabledItem = NSMenuItem(
            title: "Disabled",
            action: #selector(setJoyportUDisabled(_:)),
            keyEquivalent: ""
        )
        disabledItem.target = self
        disabledItem.identifier = NSUserInterfaceItemIdentifier("JoyportU-disabled")
        
        let notifyModeItem = NSMenuItem(
            title: "Notify Mode",
            action: #selector(setJoyportUNotifyMode(_:)),
            keyEquivalent: ""
        )
        notifyModeItem.target = self
        notifyModeItem.identifier = NSUserInterfaceItemIdentifier("JoyportU-notifyMode")
        
        let commandModeItem = NSMenuItem(
            title: "Command Mode",
            action: #selector(setJoyportUCommandMode(_:)),
            keyEquivalent: ""
        )
        commandModeItem.target = self
        commandModeItem.identifier = NSUserInterfaceItemIdentifier("JoyportU-commandMode")
        
        // Add mode items to submenu
        joyportUSubmenu.addItem(disabledItem)
        joyportUSubmenu.addItem(notifyModeItem)
        joyportUSubmenu.addItem(commandModeItem)
        
        // Find insertion point before Quit menu item
        var insertIndex = menu.items.count
        for (index, item) in menu.items.enumerated() {
            if item.keyEquivalent == "q" && item.action == #selector(NSApplication.terminate(_:)) {
                insertIndex = index
                break
            }
        }
        
        // Add separator before JoyportU Settings if not already present
        if insertIndex > 0 && !menu.items[insertIndex - 1].isSeparatorItem {
            let separator = NSMenuItem.separator()
            menu.insertItem(separator, at: insertIndex)
            insertIndex += 1
        }
        
        menu.insertItem(joyportUMenuItem, at: insertIndex)
        
        infoLog("Added 'JoyportU Settings' menu with mode options", category: .ui)
    }
    
    // Manual menu update when files are opened/closed
    func updateMenuOnFileOperation() {
        // Add small delay to allow C functions to complete disk operations
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.2) { [weak self] in
            self?.updateMenuTitles()
        }
    }
    
    // Auto-save disk state after disk operations (mount/eject)
    func autoSaveDiskStateIfNeeded() {
        let stateManager = DiskStateManager.shared
        
        // Only auto-save if mode supports it
        switch stateManager.autoMountMode {
        case .lastSession, .smartLoad:
            // Add delay to ensure disk operation completes before saving state
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.3) {
                let currentState = stateManager.createCurrentState()
                stateManager.saveState(currentState)
                // debugLog("Auto-saved disk state after operation", category: .fileSystem)
            }
        case .disabled, .manual:
            // No auto-save for these modes
            break
        }
    }
    
    private func clearMenuTitles() {
        guard let mainMenu = NSApplication.shared.mainMenu else { return }
        
        // Clear FDD and HDD menu titles using existing loop pattern
        for menuItem in mainMenu.items {
            guard let submenu = menuItem.submenu else { continue }
            
            if menuItem.title == "FDD" {
                // Clear FDD menu titles
                for i in 0..<2 {
                    if let fddItem = submenu.item(withTag: i) {
                        fddItem.title = "FDD\(i): (None)"
                    }
                }
            } else if menuItem.title == "HDD" {
                // Clear HDD menu titles
                for i in 0..<2 {
                    if let hddItem = submenu.item(withTag: i) {
                        hddItem.title = "HDD\(i): (None)"
                    }
                }
            }
            // (Background Video labels are updated in updateCRTMenuCheckmarks())
        }
    }

    // MARK: - Background Video Actions
    @objc func setBackgroundVideo(_ sender: Any?) {
        debugLog("setBackgroundVideo called", category: .ui)
        guard let gvc = gameViewController else {
            debugLog("No gameViewController", category: .ui)
            return
        }
        debugLog("gameViewController exists, gameScene: \(gvc.gameScene != nil)", category: .ui)

        let panel = NSOpenPanel()
        panel.allowsMultipleSelection = false
        if #available(macOS 12.0, *) {
            var types: [UTType] = []
            if let t = UTType(filenameExtension: "mp4") { types.append(t) }
            if let t = UTType(filenameExtension: "mov") { types.append(t) }
            if let t = UTType(filenameExtension: "m4v") { types.append(t) }
            panel.allowedContentTypes = types.isEmpty ? [.movie] : types
        } else {
            panel.allowedFileTypes = ["mp4", "mov", "m4v"]
        }

        debugLog("About to show file panel", category: .ui)
        if panel.runModal() == .OK, let url = panel.url {
            debugLog("File selected: \(url.lastPathComponent)", category: .ui)

            if let gameScene = gvc.gameScene {
                debugLog("GameScene exists, calling loadBackgroundVideo", category: .ui)
                gameScene.loadBackgroundVideo(url: url)
                gameScene.setSuperimposeEnabled(true)
                debugLog("setSuperimposeEnabled(true) called", category: .ui)
            } else {
                errorLog("GameScene is nil!", category: .ui)
            }

            updateCRTMenuCheckmarks()
            debugLog("Video loading and enable completed", category: .ui)
        } else {
            debugLog("File panel cancelled or no URL", category: .ui)
        }
    }
    @objc func removeBackgroundVideo(_ sender: Any?) {
        gameViewController?.gameScene?.removeBackgroundVideo()
        updateCRTMenuCheckmarks()
    }
    @objc func toggleBackgroundVideo(_ sender: Any?) {
        guard let scene = gameViewController?.gameScene else { return }
        scene.setSuperimposeEnabled(!scene.isSuperimposeEnabled())
        scene.osdUpdateSuperimpose()
        updateCRTMenuCheckmarks()
    }
    @objc func adjustBGVideoThreshold(_ sender: Any?) {
        guard let scene = gameViewController?.gameScene else { return }
        let cur = scene.getSuperimposeThreshold()
        // Cycle 0.02 -> 0.05 -> 0.08 -> 0.02
        // Cycle finer: 2%,5%,8%,12%,16%,20%
        let next: Float = (cur < 0.03) ? 0.05 : (cur < 0.07) ? 0.08 : (cur < 0.11) ? 0.12 : (cur < 0.15) ? 0.16 : (cur < 0.19) ? 0.20 : 0.02
        scene.setSuperimposeThreshold(next)
        scene.osdUpdateSuperimpose()
        updateCRTMenuCheckmarks()
    }
    @objc func adjustBGVideoSoftness(_ sender: Any?) {
        guard let scene = gameViewController?.gameScene else { return }
        let cur = scene.getSuperimposeSoftness()
        // Cycle finer: 2%,6%,10%,14%,18%,20%
        let next: Float = (cur < 0.03) ? 0.06 : (cur < 0.09) ? 0.10 : (cur < 0.13) ? 0.14 : (cur < 0.17) ? 0.18 : 0.02
        scene.setSuperimposeSoftness(next)
        scene.osdUpdateSuperimpose()
        updateCRTMenuCheckmarks()
    }

    private func romFileURL(_ filename: String) -> URL? {
        guard let documentsURL = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first else {
            return nil
        }
        return documentsURL.appendingPathComponent(FileSystem.documentsDirectoryName).appendingPathComponent(filename)
    }

    private func showSimpleAlert(title: String, message: String) {
        DispatchQueue.main.async {
            let alert = NSAlert()
            alert.messageText = title
            alert.informativeText = message
            alert.alertStyle = .informational
            alert.addButton(withTitle: "OK")
            if let window = NSApplication.shared.mainWindow ?? NSApplication.shared.keyWindow {
                alert.beginSheetModal(for: window) { _ in }
            } else {
                alert.runModal()
            }
        }
    }
    @objc func setBGVideoBrightness(_ sender: NSMenuItem) {
        guard let scene = gameViewController?.gameScene,
              let raw = sender.representedObject as? String,
              let level = SuperimposeManager.VideoBrightness(rawValue: raw) else { return }
        scene.setSuperimposeBrightness(level)
    }

    @objc func adjustBGVideoAlpha(_ sender: Any?) {
        guard let scene = gameViewController?.gameScene else { return }
        let cur = scene.getSuperimposeAlpha()
        let steps: [Float] = [0.25, 0.5, 0.75, 1.0]
        let next = steps.first(where: { $0 > cur + 0.01 }) ?? steps[0]
        scene.setSuperimposeAlpha(next)
        scene.osdUpdateSuperimpose()
        updateCRTMenuCheckmarks()
    }

    
    private func updateMenuTitles() {
        // Prevent recursive calls
        guard !isUpdatingMenuTitles else {
            logger.debug("Preventing recursive updateMenuTitles call")
            return
        }

        guard let mainMenu = NSApplication.shared.mainMenu else {
            logger.debug("Could not get main menu")
            return
        }

        isUpdatingMenuTitles = true
        defer { isUpdatingMenuTitles = false }
        
        logger.debug("Updating menu titles - found \(mainMenu.items.count) menu items")
        
        // Find FDD and HDD menus
        for menuItem in mainMenu.items {
            if let submenu = menuItem.submenu {
                logger.debug("Found submenu for menu item: '\(menuItem.title)'")
                if menuItem.title == "FDD" {
                    logger.debug("Updating FDD menu")
                    self.updateFDDMenuTitles(submenu: submenu)
                } else if menuItem.title == "HDD" {
                    logger.debug("Updating HDD menu")
                    self.updateHDDMenuTitles(submenu: submenu)
                    self.updateSCSIMenuTitles(hddSubmenu: submenu)
                    self.updateSCSITargetItems(in: submenu)
                    self.updateSCSIUMenuTitles(hddSubmenu: submenu)
                } else if menuItem.title == "Display" {
                    logger.debug("Updating Display menu - skipping mouse checkmark update to prevent infinite loop")
                    // Commented out to prevent infinite loop:
                    // self.updateMouseMenuCheckmark()
                }
            } else {
                logger.debug("Menu item '\(menuItem.title)' has no submenu")
            }
        }
    }
    
    private func updateSCSIMenuTitles(hddSubmenu: NSMenu) {
        // Find SCSI Devices submenu by title
        guard let scsiDevicesItem = hddSubmenu.items.first(where: { $0.submenu?.title == "SCSI Devices" }) else { return }
        guard let scsiSub = scsiDevicesItem.submenu else { return }

        // Refresh cached state from Core bridge instead of UserDefaults
        let busMode = coreGetStorageBusMode()
        let scsi0 = coreGetSCSI0State()

        // Gray out the whole "SCSI Devices" submenu header when bus is SASI.
        scsiDevicesItem.isEnabled = (busMode == .scsi)

        for item in scsiSub.items {
            let itemId = item.identifier?.rawValue ?? ""
            let title = item.title
            if itemId == "SCSI0-open" || title.contains("Open SCSI (ID 0)") || title.contains("SCSI (ID 0):") {
                if scsi0.ready {
                    if let name = scsi0.path, !name.isEmpty {
                        let displayName = URL(fileURLWithPath: name).lastPathComponent
                        item.title = "SCSI (ID 0): \(displayName)"
                    } else {
                        item.title = "SCSI (ID 0): [Mounted]"
                    }
                } else {
                    item.title = "Open SCSI (ID 0)..."
                }
                // Enable only in SCSI mode
                item.isEnabled = (busMode == .scsi)
            } else if itemId == "SCSI0-create" {
                item.isEnabled = (busMode == .scsi)
            } else if itemId == "SCSI0-eject" || title.contains("Eject SCSI (ID 0)") {
                if scsi0.ready {
                    if let name = scsi0.path, !name.isEmpty {
                        let displayName = URL(fileURLWithPath: name).lastPathComponent
                        item.title = "Eject SCSI (ID 0) (\(displayName))"
                    } else {
                        item.title = "Eject SCSI (ID 0)"
                    }
                    item.isEnabled = (busMode == .scsi)
                } else {
                    item.title = "Eject SCSI (ID 0)"
                    item.isEnabled = false
                }
            }
        }
    }

    private func updateSCSIUMenuTitles(hddSubmenu: NSMenu) {
        guard let scsiUDevicesItem = hddSubmenu.items.first(where: { $0.submenu?.title == "SCSI-U Device" }) else { return }
        guard let scsiUSub = scsiUDevicesItem.submenu else { return }

        let busMode = coreGetStorageBusMode()
        let scsiU = coreGetSCSIUState()
        let statusText = isConnectingSCSIU ? "Connecting..." : scsiU.status

        scsiUDevicesItem.isEnabled = (busMode == .scsiU)

        for item in scsiUSub.items {
            let itemId = item.identifier?.rawValue ?? ""
            switch itemId {
            case "SCSIU-status":
                item.title = "Status: \(statusText)"
                item.isEnabled = false
            case "SCSIU-connect":
                item.title = isConnectingSCSIU ? "Connecting SCSI-U..." :
                             (scsiU.connected ? "Reconnect SCSI-U" : "Connect SCSI-U")
                item.isEnabled = (busMode == .scsiU && !isConnectingSCSIU)
            case "SCSIU-disconnect":
                item.title = "Disconnect SCSI-U"
                item.isEnabled = (busMode == .scsiU && scsiU.connected && !isConnectingSCSIU)
            default:
                break
            }
        }
    }

    func updateMenusAfterStateRestore() {
        infoLog("Updating menus after state restoration", category: .ui)
        updateMenuTitles()
    }
    
    @objc private func diskImageLoadedNotification() {
        infoLog("Disk image loaded notification received - updating menus", category: .ui)
        updateMenuTitles()
    }
    
    private func updateFDDMenuTitles(submenu: NSMenu) {
        logger.debug("UpdateFDDMenuTitles - found \(submenu.items.count) items")
        for item in submenu.items {
            let itemId = item.identifier?.rawValue ?? ""
            let itemTitle = item.title
            logger.debug("FDD Menu item: '\(itemTitle)' with ID: '\(itemId)'")
            
            // Update FDD Drive 0 menu items (using title matching as fallback)
            if itemId == "FDD-open-drive-A" || itemTitle.contains("Open Drive 0") || itemTitle.contains("Drive 0:") {
                logger.debug("Updating Drive 0 open item")
                if getCachedFDDReady(0) {
                    logger.debug("Drive 0 is ready")
                    if let filename = getCachedFDDFilename(0) {
                        let name = filename
                        logger.debug("Raw filename for Drive 0: '\(name)'")
                        
                        // Check if we have a valid filename
                        if !name.isEmpty && name != "/" && name.count > 1 {
                            let displayName: String
                            if name.hasPrefix("file://") {
                                displayName = URL(string: name)?.lastPathComponent ?? name
                            } else {
                                displayName = URL(fileURLWithPath: name).lastPathComponent
                            }
                            if !displayName.isEmpty {
                                item.title = "Drive 0: \(displayName)"
                                logger.debug("Set Drive 0 title to: Drive 0: \(displayName)")
                            } else {
                                item.title = "Drive 0: [Mounted]"
                                logger.debug("Set Drive 0 title to: Drive 0: [Mounted] (empty displayName)")
                            }
                        } else {
                            item.title = "Drive 0: [Mounted]"
                            logger.debug("Set Drive 0 title to: Drive 0: [Mounted] (invalid name: '\(name)')")
                        }
                    } else {
                        item.title = "Drive 0: [Mounted]"
                        logger.debug("Set Drive 0 title to: Drive 0: [Mounted] (nil filename)")
                    }
                } else {
                    logger.debug("Drive 0 not ready")
                    item.title = "Open Drive 0..."
                }
            } else if itemId == "FDD-eject-drive-A" || itemTitle.contains("Eject Drive 0") {
                logger.debug("Updating Drive 0 eject item")
                if getCachedFDDReady(0) {
                    if let filename = getCachedFDDFilename(0) {
                        let name = filename
                        if !name.isEmpty && name != "/" && name.count > 1 {
                            let displayName: String
                            if name.hasPrefix("file://") {
                                displayName = URL(string: name)?.lastPathComponent ?? name
                            } else {
                                displayName = URL(fileURLWithPath: name).lastPathComponent
                            }
                            if !displayName.isEmpty {
                                item.title = "Eject Drive 0 (\(displayName))"
                            } else {
                                item.title = "Eject Drive 0"
                            }
                        } else {
                            item.title = "Eject Drive 0"
                        }
                    } else {
                        item.title = "Eject Drive 0"
                    }
                    item.isEnabled = true
                } else {
                    item.title = "Eject Drive 0"
                    item.isEnabled = false
                }
            }
            // Update FDD Drive 1 menu items
            else if itemId == "FDD-open-drive-B" || itemTitle.contains("Open Drive 1") || itemTitle.contains("Drive 1:") {
                logger.debug("Updating Drive 1 open item")
                if getCachedFDDReady(1) {
                    logger.debug("Drive 1 is ready")
                    if let filename = getCachedFDDFilename(1) {
                        let name = filename
                        logger.debug("Raw filename for Drive 1: '\(name)'")
                        
                        // Check if we have a valid filename
                        if !name.isEmpty && name != "/" && name.count > 1 {
                            let displayName: String
                            if name.hasPrefix("file://") {
                                displayName = URL(string: name)?.lastPathComponent ?? name
                            } else {
                                displayName = URL(fileURLWithPath: name).lastPathComponent
                            }
                            if !displayName.isEmpty {
                                item.title = "Drive 1: \(displayName)"
                                logger.debug("Set Drive 1 title to: Drive 1: \(displayName)")
                            } else {
                                item.title = "Drive 1: [Mounted]"
                                logger.debug("Set Drive 1 title to: Drive 1: [Mounted] (empty displayName)")
                            }
                        } else {
                            item.title = "Drive 1: [Mounted]"
                            logger.debug("Set Drive 1 title to: Drive 1: [Mounted] (invalid name: '\(name)')")
                        }
                    } else {
                        item.title = "Drive 1: [Mounted]"
                        logger.debug("Set Drive 1 title to: Drive 1: [Mounted] (nil filename)")
                    }
                } else {
                    logger.debug("Drive 1 not ready")
                    item.title = "Open Drive 1..."
                }
            } else if itemId == "FDD-eject-drive-B" || itemTitle.contains("Eject Drive 1") {
                logger.debug("Updating Drive 1 eject item")
                if getCachedFDDReady(1) {
                    if let filename = getCachedFDDFilename(1) {
                        let name = filename
                        if !name.isEmpty && name != "/" && name.count > 1 {
                            let displayName: String
                            if name.hasPrefix("file://") {
                                displayName = URL(string: name)?.lastPathComponent ?? name
                            } else {
                                displayName = URL(fileURLWithPath: name).lastPathComponent
                            }
                            if !displayName.isEmpty {
                                item.title = "Eject Drive 1 (\(displayName))"
                            } else {
                                item.title = "Eject Drive 1"
                            }
                        } else {
                            item.title = "Eject Drive 1"
                        }
                    } else {
                        item.title = "Eject Drive 1"
                    }
                    item.isEnabled = true
                } else {
                    item.title = "Eject Drive 1"
                    item.isEnabled = false
                }
            }
        }
    }
    
    private func sasiDriveTitle(slot: Int) -> String {
        let label = "HD\(slot) (ID \(slot / 2) Unit \(slot % 2))"
        guard X68000_IsHDDReady(slot) != 0 else {
            return "\(label): Empty"
        }
        guard let filename = X68000_GetHDDFilename(slot) else {
            return "\(label): [Mounted]"
        }
        return "\(label): \(URL(fileURLWithPath: String(cString: filename)).lastPathComponent)"
    }

    private func scsiTargetTitle(id: Int) -> String {
        guard let path = DiskMountState.scsiImagePath(id: id) else {
            return "SCSI ID \(id): Empty"
        }
        return "SCSI ID \(id): \(URL(fileURLWithPath: path).lastPathComponent)"
    }

    /// Titles the SCSI ID 1-6 entries and enables them only on the SCSI image
    /// bus (NSMenu always enables submenu parents, so menuWillOpen sets it).
    private func updateSCSITargetItems(in hddMenu: NSMenu) {
        guard let scsiMenu = hddMenu.items.first(where: { $0.identifier?.rawValue == "SCSI-devices" })?.submenu else {
            return
        }
        let enabled = coreGetStorageBusMode() == .scsi
        for item in scsiMenu.items where item.identifier?.rawValue.hasPrefix("SCSI-target-") == true {
            item.title = scsiTargetTitle(id: item.tag)
            item.isEnabled = enabled
        }
    }

    private func updateSASIDriveTitles(in menu: NSMenu) {
        guard let drivesMenu = menu.items.first(where: { $0.identifier?.rawValue == "SASI-drives" })?.submenu else {
            return
        }
        for item in drivesMenu.items {
            item.title = sasiDriveTitle(slot: item.tag)
        }
    }

    private func updateHDDMenuTitles(submenu: NSMenu) {
        logger.debug("UpdateHDDMenuTitles - found \(submenu.items.count) items")
        updateSASIDriveTitles(in: submenu)
        for item in submenu.items {
            let itemId = item.identifier?.rawValue ?? ""
            let itemTitle = item.title
            logger.debug("HDD Menu item: '\(itemTitle)' with ID: '\(itemId)'")
            
            if itemId == "HDD-open" || itemTitle.contains("Open Hard Disk") || itemTitle.contains("HDD:") {
                logger.debug("Updating HDD open item")
                if getCachedHDDReady() {
                    logger.debug("HDD is ready")
                    if let filename = getCachedHDDFilename() {
                        let name = filename
                        let displayName: String
                        if name.hasPrefix("file://") {
                            displayName = URL(string: name)?.lastPathComponent ?? name
                        } else {
                            displayName = URL(fileURLWithPath: name).lastPathComponent
                        }
                        item.title = "HDD: \(displayName)"
                        logger.debug("Set HDD title to: HDD: \(displayName)")
                    } else {
                        item.title = "HDD: [Mounted]"
                        logger.debug("Set HDD title to: HDD: [Mounted]")
                    }
                } else {
                    logger.debug("HDD not ready")
                    item.title = "Open Hard Disk..."
                }
            } else if itemId == "HDD-eject" || itemTitle.contains("Eject Hard Disk") {
                logger.debug("Updating HDD eject item")
                if getCachedHDDReady() {
                    if let filename = getCachedHDDFilename() {
                        let name = filename
                        let displayName: String
                        if name.hasPrefix("file://") {
                            displayName = URL(string: name)?.lastPathComponent ?? name
                        } else {
                            displayName = URL(fileURLWithPath: name).lastPathComponent
                        }
                        item.title = "Eject Hard Disk (\(displayName))"
                    } else {
                        item.title = "Eject Hard Disk"
                    }
                    item.isEnabled = true
                } else {
                    item.title = "Eject Hard Disk"
                    item.isEnabled = false
                }
            }
        }
    }

    func applicationWillTerminate(_ aNotification: Notification) {
        if UserDefaults.standard.bool(forKey: "monitorSocketEnabled") {
            MonitorSocket_Stop()
        }
        // Save SRAM data before terminating
        // debugLog("AppDelegate.applicationWillTerminate - saving SRAM", category: .x68mac)
        gameViewController?.saveSRAM()
        
        // Stop the menu update timer
        menuUpdateTimer?.invalidate()
        menuUpdateTimer = nil
        
        // Clear menu titles on app termination
        clearMenuTitles()
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        return true
    }

    // Prevent modal "restore windows after crash?" prompts from blocking boot.
    // This app's runtime state is reconstructed by our own disk-state logic.
    func applicationShouldSaveApplicationState(_ app: NSApplication) -> Bool {
        return false
    }

    func applicationShouldRestoreApplicationState(_ app: NSApplication) -> Bool {
        return false
    }
    
    func applicationWillHide(_ notification: Notification) {
        // debugLog("AppDelegate.applicationWillHide - saving data", category: .x68mac)
        gameViewController?.saveSRAM()
    }
    
    func applicationWillResignActive(_ notification: Notification) {
        gameViewController?.gameScene?.releaseHostKeyboard()
        // debugLog("AppDelegate.applicationWillResignActive - saving data", category: .x68mac)
        gameViewController?.saveSRAM()
    }

    // Opt-in to secure state restoration coding on supported macOS versions
    @available(macOS 12.0, *)
    func applicationSupportsSecureRestorableState(_ app: NSApplication) -> Bool {
        return true
    }
    
    // ファイルメニューからの「開く」アクション
    @IBAction func openDocument(_ sender: Any) {
        // debugLog("AppDelegate.openDocument() called", category: .fileSystem)
        let openPanel = NSOpenPanel()
        if #available(macOS 11.0, *) {
            openPanel.allowedContentTypes = [
                UTType(filenameExtension: "dim") ?? .data,
                UTType(filenameExtension: "xdf") ?? .data,
                UTType(filenameExtension: "2hd") ?? .data,
                UTType(filenameExtension: "d88") ?? .data,
                UTType(filenameExtension: "hdm") ?? .data,
                UTType(filenameExtension: "hdf") ?? .data,
                UTType(filenameExtension: "hds") ?? .data  // Added hds here for completeness
            ]
        } else {
            openPanel.allowedFileTypes = ["dim", "xdf", "2hd", "d88", "hdm", "hdf", "hds"]
        }
        openPanel.allowsMultipleSelection = false
        openPanel.canChooseDirectories = false
        openPanel.canChooseFiles = true
        
        openPanel.begin { response in
            // debugLog("File dialog response: \(response == .OK ? "OK" : "Cancel")", category: .fileSystem)
            if response == .OK, let url = openPanel.url {
                self.gameViewController?.load(url)
                self.updateMenuOnFileOperation()  // Immediate menu update
                self.autoSaveDiskStateIfNeeded()
            }
        }
    }
    
    // アプリケーションレベルでのファイルオープン処理（ダブルクリックで開いた場合）
    func application(_ sender: NSApplication, openFile filename: String) -> Bool {
        infoLog("AppDelegate.application(openFile:) called with: \(filename)", category: .fileSystem)
        let url = URL(fileURLWithPath: filename)
        gameViewController?.load(url)
        updateMenuOnFileOperation()  // Immediate menu update
        autoSaveDiskStateIfNeeded()
        return true
    }
    
    // より新しいファイルオープン処理
    func application(_ application: NSApplication, open urls: [URL]) {
        infoLog("AppDelegate.application(open urls:) called with: \(urls)", category: .fileSystem)
        for url in urls {
            gameViewController?.load(url)
        }
        if !urls.isEmpty {
            updateMenuOnFileOperation()  // Immediate menu update
            autoSaveDiskStateIfNeeded()
        }
    }
    
    // MARK: - FDD Menu Actions
    @IBAction func openFDDDriveA(_ sender: Any) {
        gameViewController?.openFDDDriveA(sender)
        updateMenuOnFileOperation()  // Immediate menu update
        autoSaveDiskStateIfNeeded()
    }
    
    @IBAction func openFDDDriveB(_ sender: Any) {
        gameViewController?.openFDDDriveB(sender)
        updateMenuOnFileOperation()  // Immediate menu update
        autoSaveDiskStateIfNeeded()
    }
    
    @IBAction func ejectFDDDriveA(_ sender: Any) {
        gameViewController?.ejectFDDDriveA(sender)
        updateMenuOnFileOperation()  // Immediate menu update
        autoSaveDiskStateIfNeeded()
    }
    
    @IBAction func ejectFDDDriveB(_ sender: Any) {
        gameViewController?.ejectFDDDriveB(sender)
        updateMenuOnFileOperation()  // Immediate menu update
        autoSaveDiskStateIfNeeded()
    }
    
    @IBAction func selectCPUClock(_ sender: NSMenuItem) {
        guard let mhz = sender.representedObject as? Int else { return }
        gameViewController?.gameScene?.setCPUClock(mhz)
    }

    @IBAction func setEmulationSpeed(_ sender: NSMenuItem) {
        guard let speed = sender.representedObject as? Int else { return }
        gameViewController?.gameScene?.setEmulationSpeed(speed)
    }

    @IBAction func toggleFDDWriteProtect(_ sender: NSMenuItem) {
        guard let drive = sender.representedObject as? Int,
              X68000_IsFDDMounted(drive) != 0, X68000_IsFDDImageReadOnly(drive) == 0 else { return }
        let protect = X68000_IsFDDWriteProtected(drive) == 0
        X68000_SetFDDWriteProtect(drive, protect ? 1 : 0)
        infoLog("FDD drive \(drive) write-protect \(protect ? "ON" : "OFF")", category: .fileSystem)
        autoSaveDiskStateIfNeeded()
    }

    // MARK: - HDD Menu Actions
    @IBAction func openHDD(_ sender: Any) {
        guard coreGetStorageBusMode() == .sasi else {
            warningLog("Open Hard Disk requested while SCSI bus is active", category: .fileSystem)
            return
        }
        gameViewController?.openHDD(sender)
        updateMenuOnFileOperation()  // Immediate menu update
        autoSaveDiskStateIfNeeded()
    }
    
    @IBAction func ejectHDD(_ sender: Any) {
        gameViewController?.ejectHDD(sender)
        updateMenuOnFileOperation()  // Immediate menu update
        autoSaveDiskStateIfNeeded()
    }
    
    @IBAction func createEmptyHDD(_ sender: Any) {
        gameViewController?.createEmptyHDD(sender)
    }
    
    @IBAction func saveHDD(_ sender: Any) {
        gameViewController?.gameScene?.saveHDD()
    }

    @objc func openSASIDrive(_ sender: NSMenuItem) {
        guard coreGetStorageBusMode() == .sasi else {
            warningLog("Open HD\(sender.tag) requested while SCSI bus is active", category: .fileSystem)
            return
        }
        gameViewController?.openHDD(slot: sender.tag)
        updateMenuOnFileOperation()
        autoSaveDiskStateIfNeeded()
    }

    @objc func ejectSASIDrive(_ sender: NSMenuItem) {
        gameViewController?.ejectHDD(slot: sender.tag)
        updateMenuOnFileOperation()
        autoSaveDiskStateIfNeeded()
    }
    
    // MARK: - Storage Bus Mode Actions
    @objc func setStorageBusSASI(_ sender: Any?) {
        guard coreGetStorageBusMode() != .sasi else { return }

        let currentMode = coreGetStorageBusMode()

        if currentMode == .scsiU && coreGetSCSIUState().connected {
            let alert = NSAlert()
            alert.messageText = "Switch to SASI Mode?"
            alert.informativeText = "SCSI-U を切断して SASI に切り替えます。よろしいですか？"
            alert.alertStyle = .warning
            alert.addButton(withTitle: "Switch")
            alert.addButton(withTitle: "Cancel")
            if alert.runModal() != .alertFirstButtonReturn { return }
            coreDisconnectSCSIU()
        }

        if currentMode == .scsi {
            if anySCSIImageMounted() {
                let alert = NSAlert()
                alert.messageText = "Switch to SASI Mode?"
                alert.informativeText = "SCSI イメージを保存・アンマウントして SASI に切り替えます。よろしいですか？"
                alert.alertStyle = .warning
                alert.addButton(withTitle: "Switch")
                alert.addButton(withTitle: "Cancel")
                if alert.runModal() != .alertFirstButtonReturn { return }
            }
            if anySCSIImageMounted() {
                guard saveAndEjectAllSCSITargets() else { return }
            }
        }
        GameScene.storageBusTransitionGeneration &+= 1

        coreSetStorageBusMode(.sasi)
        UserDefaults.standard.storageBusMode = .sasi
        cachedStorageBusMode = StorageBusMode.sasi.rawValue
        // Save DiskStateManager state IMMEDIATELY (not with delay).
        // If the user quits before the delayed save runs, the old
        // SCSI state persists and gets restored on next launch.
        DiskStateManager.shared.saveCurrentState()
        updateMenuTitles()
    }

    private func mountedSASISlots() -> [Int] {
        (0..<DiskMountState.usableHDDSlots).filter { X68000_IsHDDReady($0) != 0 }
    }

    private func saveAndEjectSASISlots(_ slots: [Int]) -> Bool {
        guard !slots.isEmpty else { return true }
        guard X68000_SaveHDD() != 0 else {
            errorLog("Failed to save pending SASI HDD writes before bus switch", category: .fileSystem)
            let alert = NSAlert()
            alert.messageText = "SASI ハードディスクの保存に失敗しました"
            alert.informativeText = "未保存の変更を保護するため、バスモードの切り替えを中止しました。"
            alert.alertStyle = .warning
            alert.addButton(withTitle: "OK")
            alert.runModal()
            return false
        }
        for slot in slots {
            if let gvc = gameViewController {
                guard gvc.ejectHDD(slot: slot, allowDiscardPrompt: false) else {
                    return false
                }
            } else {
                X68000_EjectHDD(slot)
                DiskStateManager.shared.recordHDDEject(slot: slot)
            }
        }
        if gameViewController == nil {
            DiskStateManager.shared.saveCurrentState()
            updateMenuOnFileOperation()
        }
        return true
    }

    @objc func setStorageBusSCSI(_ sender: Any?) {
        guard coreGetStorageBusMode() != .scsi else { return }
        let currentMode = coreGetStorageBusMode()

        if currentMode == .scsiU && coreGetSCSIUState().connected {
            let alert = NSAlert()
            alert.messageText = "Switch to SCSI Mode?"
            alert.informativeText = "SCSI-U を切断して SCSI イメージに切り替えます。よろしいですか？"
            alert.alertStyle = .warning
            alert.addButton(withTitle: "Switch")
            alert.addButton(withTitle: "Cancel")
            if alert.runModal() != .alertFirstButtonReturn { return }
            coreDisconnectSCSIU()
        }

        if currentMode == .sasi {
            if !mountedSASISlots().isEmpty {
                let alert = NSAlert()
                alert.messageText = "Switch to SCSI Mode?"
                alert.informativeText = "SASI のハードディスクを保存・アンマウントして SCSI に切り替えます。よろしいですか？"
                alert.alertStyle = .warning
                alert.addButton(withTitle: "Switch")
                alert.addButton(withTitle: "Cancel")
                if alert.runModal() != .alertFirstButtonReturn { return }
            }
            // Advance generation before re-snapshotting so no in-flight SASI open
            // can commit after the confirmation modal and survive the bus switch.
            GameScene.storageBusTransitionGeneration &+= 1
            let slotsToEject = mountedSASISlots()
            if !slotsToEject.isEmpty {
                guard saveAndEjectSASISlots(slotsToEject) else { return }
            }
        } else {
            GameScene.storageBusTransitionGeneration &+= 1
        }

        coreSetStorageBusMode(.scsi)
        UserDefaults.standard.storageBusMode = .scsi
        cachedStorageBusMode = StorageBusMode.scsi.rawValue
        DiskStateManager.shared.saveCurrentState()
        updateMenuTitles()
    }

    @objc func setStorageBusSCSIU(_ sender: Any?) {
        guard coreGetStorageBusMode() != .scsiU else { return }
        let currentMode = coreGetStorageBusMode()

        if currentMode == .scsi {
            if anySCSIImageMounted() {
                let alert = NSAlert()
                alert.messageText = "Switch to SCSI-U Mode?"
                alert.informativeText = "SCSI イメージを保存・アンマウントして SCSI-U に切り替えます。よろしいですか？"
                alert.alertStyle = .warning
                alert.addButton(withTitle: "Switch")
                alert.addButton(withTitle: "Cancel")
                if alert.runModal() != .alertFirstButtonReturn { return }
            }
            if anySCSIImageMounted() {
                guard saveAndEjectAllSCSITargets() else { return }
            }
            GameScene.storageBusTransitionGeneration &+= 1
        } else if currentMode == .sasi {
            if !mountedSASISlots().isEmpty {
                let alert = NSAlert()
                alert.messageText = "Switch to SCSI-U Mode?"
                alert.informativeText = "SASI のハードディスクを保存・アンマウントして SCSI-U に切り替えます。よろしいですか？"
                alert.alertStyle = .warning
                alert.addButton(withTitle: "Switch")
                alert.addButton(withTitle: "Cancel")
                if alert.runModal() != .alertFirstButtonReturn { return }
            }
            GameScene.storageBusTransitionGeneration &+= 1
            let slotsToEject = mountedSASISlots()
            if !slotsToEject.isEmpty {
                guard saveAndEjectSASISlots(slotsToEject) else { return }
            }
        } else {
            GameScene.storageBusTransitionGeneration &+= 1
        }

        coreSetStorageBusMode(.scsiU)
        performSCSIUConnect(rollbackToSASIOnFailure: true) { [weak self] in
            guard let self = self else { return }
            self.clearPersistedSCSI0State()
            UserDefaults.standard.storageBusMode = .scsiU
            self.cachedStorageBusMode = StorageBusMode.scsiU.rawValue
            DiskStateManager.shared.saveCurrentState()
        }
    }

    @objc func connectSCSIU(_ sender: Any?) {
        guard coreGetStorageBusMode() == .scsiU else { return }
        if coreGetSCSIUState().connected {
            coreDisconnectSCSIU()
        }
        performSCSIUConnect(rollbackToSASIOnFailure: false)
    }

    @objc func disconnectSCSIU(_ sender: Any?) {
        guard coreGetStorageBusMode() == .scsiU else { return }
        guard coreGetSCSIUState().connected else { return }

        coreDisconnectSCSIU()
        UserDefaults.standard.storageBusMode = .sasi
        cachedStorageBusMode = StorageBusMode.sasi.rawValue
        DiskStateManager.shared.saveCurrentState()
        updateMenuTitles()
    }

    // MARK: - FLOPPY Ukun

    /// Status line of the FLOPPY Ukun submenu; the title is set in validateMenuItem.
    @objc func floppyUkunStatus(_ sender: Any?) {}

    /// Attaches FLOPPY Ukun in place of the emulated FDC and resets the
    /// machine, which initialises the unit.
    @objc func connectFloppyUkun(_ sender: Any?) {
        guard FUK_IsActive() == 0 else { return }
        let ok = FUK_Connect() != 0
        let report = String(cString: FUK_GetStatus())
        infoLog("FLOPPY Ukun connect: \(ok ? "OK" : "NG")\n\(report)", category: .fileSystem)
        if ok {
            // The reset initialises the unit; a waiting boot-disk prompt
            // closes and resets by itself.
            if gameViewController?.bootMediaBecameAvailable() != true {
                gameViewController?.resetSystem(self)
            }
        } else {
            let alert = NSAlert()
            alert.messageText = "FLOPPY Ukun could not be connected"
            alert.informativeText = report
            alert.alertStyle = .warning
            alert.addButton(withTitle: "OK")
            alert.runModal()
        }
    }

    /// Hands the floppy drives back to the emulated FDC and resets the machine.
    @objc func disconnectFloppyUkun(_ sender: Any?) {
        guard FUK_IsActive() != 0 else { return }
        FUK_Disconnect()
        infoLog("FLOPPY Ukun disconnected", category: .fileSystem)
        gameViewController?.resetSystem(self)
    }

    /// Finds the FLOPPY Ukun unit, opens both serial ports and identifies them
    /// ('f' / 'F'), then closes them. The emulated FDC is not touched.
    @objc func testFloppyUkunConnection(_ sender: Any?) {
        DispatchQueue.global(qos: .userInitiated).async {
            let ok = FUK_Probe() != 0
            let report = String(cString: FUK_GetStatus())
            DispatchQueue.main.async {
                infoLog("FLOPPY Ukun probe: \(ok ? "OK" : "NG")\n\(report)", category: .fileSystem)
                let alert = NSAlert()
                alert.messageText = ok ? "FLOPPY Ukun found" : "FLOPPY Ukun not ready"
                alert.informativeText = report
                alert.alertStyle = ok ? .informational : .warning
                alert.addButton(withTitle: "OK")
                alert.runModal()
            }
        }
    }

    // MARK: - Shared Folder (Windrv)

    /// Status line of the Shared Folder submenu; the title is set in validateMenuItem.
    @objc func sharedFolderStatus(_ sender: Any?) {}

    @objc func chooseSharedFolder(_ sender: Any?) {
        let panel = NSOpenPanel()
        panel.title = "Shared Folder"
        panel.message = "Choose a folder to use as a drive in Human68k. It is read-only until you turn on Allow Writing."
        panel.prompt = "Share"
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.allowsMultipleSelection = false
        panel.directoryURL = SharedFolder.shared.url
        guard panel.runModal() == .OK, let folder = panel.url else { return }

        // A driver that found a folder at boot sees the new one right away.
        let driverMayBeLoaded = SharedFolder.shared.url != nil
        guard SharedFolder.shared.share(folder) else {
            showSimpleAlert(title: "Shared Folder", message: "\"\(folder.lastPathComponent)\" could not be opened.")
            return
        }
        if driverMayBeLoaded { return }

        let alert = NSAlert()
        alert.messageText = "Reset to use the shared folder?"
        alert.informativeText = "Human68k adds the drive when it starts. This needs WindrvXM.SYS in CONFIG.SYS (DEVICE = WindrvXM.SYS). Anything not saved in the X68000 is lost by a reset."
        alert.addButton(withTitle: "Reset Now")
        alert.addButton(withTitle: "Later")
        if alert.runModal() == .alertFirstButtonReturn {
            gameViewController?.resetSystem(self)
        }
    }

    @objc func toggleSharedFolderWritable(_ sender: Any?) {
        let shared = SharedFolder.shared
        guard let folder = shared.url else { return }
        if shared.isWritable {
            shared.setWritable(false)
            return
        }

        let alert = NSAlert()
        alert.alertStyle = .warning
        alert.messageText = "Allow the X68000 to change \"\(folder.lastPathComponent)\"?"
        alert.informativeText = "Programs running in the emulator will be able to create, overwrite, rename and delete files in this folder and the folders inside it. Deleted files do not go to the Trash."
        // Cancel first: Return must not be the way to allow this.
        alert.addButton(withTitle: "Cancel")
        alert.addButton(withTitle: "Allow Writing")
        guard alert.runModal() == .alertSecondButtonReturn else { return }

        if !shared.hasWriteAccess {
            // The folder was remembered read-only; macOS grants more only
            // through a panel.
            let panel = NSOpenPanel()
            panel.title = "Shared Folder"
            panel.message = "Select \"\(folder.lastPathComponent)\" again to give MPX68K permission to write to it."
            panel.prompt = "Allow Writing"
            panel.canChooseDirectories = true
            panel.canChooseFiles = false
            panel.allowsMultipleSelection = false
            panel.directoryURL = folder
            guard panel.runModal() == .OK, let chosen = panel.url else { return }
            guard chosen.standardizedFileURL.path == folder.standardizedFileURL.path else {
                showSimpleAlert(title: "Shared Folder", message: "A different folder was selected. \"\(folder.lastPathComponent)\" stays read-only.")
                return
            }
            guard shared.share(chosen) else {
                showSimpleAlert(title: "Shared Folder", message: "\"\(folder.lastPathComponent)\" could not be opened.")
                return
            }
        }
        shared.setWritable(true)
    }

    @objc func stopSharedFolder(_ sender: Any?) {
        SharedFolder.shared.stop()
    }

    // MARK: - SCSI(ID 0) Menu Actions
    @objc func openSCSI0(_ sender: Any?) {
        // Version marker so the log file makes it obvious which build is live.
        // If you see "v3" in the log, the current source is running.
        debugLog("MAC_SCSI_OPEN_PANEL v3 openSCSI0 entry", category: .ui)
        fflush(stdout)
        appendSCSILog("MAC_SCSI_OPEN_PANEL v3 entry")

        // Only allow in SCSI mode
        guard coreGetStorageBusMode() == .scsi else {
            appendSCSILog("MAC_SCSI_OPEN_PANEL v3 guard_not_scsi")
            return
        }
        guard !isPresentingSCSIOpenPanel else {
            appendSCSILog("MAC_SCSI_OPEN_PANEL v3 guard_already_presenting")
            return
        }

        appendSCSILog("MAC_SCSI_OPEN_PANEL begin")

        // Always present the file picker when invoked from the menu.
        // The direct-mount shortcut is reserved for startup auto-restore.
        isPresentingSCSIOpenPanel = true

        // Safety net: if the panel never calls its completion (silent failure,
        // attached sheet conflict, etc.), clear the flag after 30s so the user
        // can try again instead of being permanently locked out.
        DispatchQueue.main.asyncAfter(deadline: .now() + 30.0) { [weak self] in
            guard let self = self else { return }
            if self.isPresentingSCSIOpenPanel {
                self.appendSCSILog("MAC_SCSI_OPEN_PANEL v3 watchdog_reset")
                self.isPresentingSCSIOpenPanel = false
            }
        }

        presentSCSIOpenPanel()
    }

    @objc func openSCSITarget(_ sender: NSMenuItem) {
        let id = sender.tag
        guard coreGetStorageBusMode() == .scsi, !isPresentingSCSIOpenPanel,
              let gameVC = gameViewController else { return }
        isPresentingSCSIOpenPanel = true
        // As for ID 0: a panel that never completes must not lock the menu out.
        DispatchQueue.main.asyncAfter(deadline: .now() + 30.0) { [weak self] in
            self?.isPresentingSCSIOpenPanel = false
        }
        gameVC.presentSCSIOpenPanel(initialDirectoryURL: preferredSCSIOpenDirectoryURL(), scsiID: id) { [weak self] url in
            guard let self = self else { return }
            self.isPresentingSCSIOpenPanel = false
            if let url = url {
                self.mountSCSIDataTargetAsync(url: url, id: id)
            }
        }
    }

    @objc func ejectSCSITarget(_ sender: NSMenuItem) {
        let id = sender.tag
        guard coreGetStorageBusMode() == .scsi,
              DiskMountState.scsiDataTargetIDs.contains(id),
              X68000_SCSI_IsMounted(0, Int32(id)) != 0 else { return }
        let slot = DiskMountState.hddSlot(scsiID: id)
        if X68000_SaveHDDSlot(slot) == 0 {
            errorLog("Failed to save SCSI(ID\(id)) before ejecting", category: .fileSystem)
            let alert = NSAlert()
            alert.messageText = "SCSI ID \(id) の変更を保存できませんでした"
            alert.informativeText = "イメージファイルへの書き戻しに失敗しました。このままイジェクトすると未保存の変更は失われます。"
            alert.alertStyle = .warning
            alert.addButton(withTitle: "キャンセル")
            alert.addButton(withTitle: "破棄してイジェクト")
            guard alert.runModal() == .alertSecondButtonReturn else { return }
            guard X68000_SCSI_EjectDiscard(0, Int32(id)) != 0 else { return }
        } else {
            guard X68000_SCSI_Eject(0, Int32(id)) != 0 else { return }
        }
        advanceSCSITargetOpenToken(for: id)
        DiskStateManager.shared.recordHDDEject(slot: slot)
        DiskStateManager.shared.saveCurrentState()
        infoLog("SCSI(ID\(id)) image ejected", category: .fileSystem)
        NotificationCenter.default.post(name: .diskImageLoaded, object: nil)
        updateMenuOnFileOperation()
        autoSaveDiskStateIfNeeded()
    }

    @objc func createEmptySCSIHDD(_ sender: Any?) {
        guard coreGetStorageBusMode() == .scsi else { return }
        guard let gameVC = gameViewController else { return }
        gameVC.presentCreateEmptySCSIHDD { [weak self] url in
            guard let self = self, let url = url else { return }
            self.mountSCSI0Async(url: url) { [weak self] in
                self?.showEmptySCSIHDDNextSteps(url: url)
            }
        }
    }

    private func showEmptySCSIHDDNextSteps(url: URL) {
        let alert = NSAlert()
        alert.messageText = "空の SCSI ハードディスクをマウントしました"
        alert.informativeText = """
        \(url.lastPathComponent) は未フォーマットです。
        1. Human68k のシステムフロッピーをドライブ 0 に入れて起動します。
        2. FORMAT.X で SCSI 装置 (ID 0) を初期化し、システムを転送します。
        3. フロッピーを取り出してリセットすると、SCSI から起動します。
        """
        alert.alertStyle = .informational
        alert.addButton(withTitle: "OK")
        if let window = gameViewController?.view.window ?? NSApplication.shared.mainWindow {
            alert.beginSheetModal(for: window, completionHandler: nil)
        } else {
            alert.runModal()
        }
    }

    @objc func ejectSCSI0(_ sender: Any?) {
        guard coreGetStorageBusMode() == .scsi else { return }
        if coreGetSCSI0State().ready {
            let ejected: Bool
            if X68000_SaveHDDSlot(0) == 0 {
                errorLog("Failed to save SCSI(ID0) before ejecting", category: .fileSystem)
                let alert = NSAlert()
                alert.messageText = "SCSI ID 0 の変更を保存できませんでした"
                alert.informativeText = "イメージファイルへの書き戻しに失敗しました。このままイジェクトすると未保存の変更は失われます。"
                alert.alertStyle = .warning
                alert.addButton(withTitle: "キャンセル")
                alert.addButton(withTitle: "破棄してイジェクト")
                guard alert.runModal() == .alertSecondButtonReturn else { return }
                ejected = X68000_SCSI_EjectDiscard(0, 0) != 0
            } else {
                ejected = coreEjectSCSI0()
            }
            if ejected {
                advanceSCSITargetOpenToken(for: 0)
                clearPersistedSCSI0State()
                DiskStateManager.shared.recordHDDEject(slot: 0)
                infoLog("SCSI(ID0) image ejected", category: .fileSystem)
                NotificationCenter.default.post(name: .diskImageLoaded, object: nil)
                updateMenuOnFileOperation()
                autoSaveDiskStateIfNeeded()
                // Save disk state after eject
                let currentState = DiskStateManager.shared.createCurrentState()
                DiskStateManager.shared.saveState(currentState)
            } else {
                errorLog("Failed to eject SCSI(ID0)", category: .fileSystem)
            }
        }
    }
    
    // MARK: - Settings Menu Actions
    @IBAction func toggleAutoMount(_ sender: Any) {
        // Legacy method - replaced by AutoMountMode system
        // Keep for backward compatibility if needed
        let userDefaults = UserDefaults.standard
        let currentDisabled = userDefaults.bool(forKey: "DisableAutoMount")
        
        // Toggle the setting
        userDefaults.set(!currentDisabled, forKey: "DisableAutoMount")
        
        // Update menu checkmark
        if let menuItem = sender as? NSMenuItem {
            menuItem.state = currentDisabled ? .on : .off
        }
    }
    
    // MARK: - Auto-Mount Mode Menu Actions
    
    @IBAction func setAutoMountDisabled(_ sender: Any) {
        DiskStateManager.shared.autoMountMode = .disabled
        infoLog("Auto-mount mode set to: Disabled", category: .fileSystem)
    }
    
    @IBAction func setAutoMountLastSession(_ sender: Any) {
        DiskStateManager.shared.autoMountMode = .lastSession
        infoLog("Auto-mount mode set to: Last Session", category: .fileSystem)
    }
    
    @IBAction func setAutoMountSmartLoad(_ sender: Any) {
        DiskStateManager.shared.autoMountMode = .smartLoad
        infoLog("Auto-mount mode set to: Smart Load", category: .fileSystem)
    }
    
    @IBAction func setAutoMountManual(_ sender: Any) {
        DiskStateManager.shared.autoMountMode = .manual
        infoLog("Auto-mount mode set to: Manual Selection", category: .fileSystem)
    }
    
    @IBAction func clearDiskState(_ sender: Any) {
        let alert = NSAlert()
        alert.messageText = "Clear Disk State History"
        alert.informativeText = "This will clear all saved disk mount states. Are you sure?"
        alert.alertStyle = .warning
        alert.addButton(withTitle: "Clear")
        alert.addButton(withTitle: "Cancel")
        
        let response = alert.runModal()
        if response == .alertFirstButtonReturn {
            DiskStateManager.shared.clearAllStates()
            infoLog("All disk states cleared by user", category: .fileSystem)
        }
    }
    
    @IBAction func saveDiskState(_ sender: Any) {
        debugLog("Manual save disk state requested", category: .fileSystem)
        let currentState = DiskStateManager.shared.createCurrentState()
        debugLog("Manual save: FDD states count = \(currentState.fddStates.count)", category: .fileSystem)
        debugLog("Manual save: HDD state = \(currentState.hddState != nil ? "present" : "nil")", category: .fileSystem)
        DiskStateManager.shared.saveState(currentState)
        
        let alert = NSAlert()
        alert.messageText = "Disk State Saved"
        alert.informativeText = "Current disk mount state has been saved successfully."
        alert.alertStyle = .informational
        alert.addButton(withTitle: "OK")
        alert.runModal()
        
        infoLog("Current disk state saved by user", category: .fileSystem)
    }
    
    @IBAction func showDiskStateInfo(_ sender: Any) {
        let stateManager = DiskStateManager.shared
        let alert = NSAlert()
        alert.messageText = "Disk State Information"
        
        var infoText = "Auto-Mount Mode: \(stateManager.autoMountMode.displayName)\n\n"
        
        debugLog("showDiskStateInfo: Loading last state...", category: .fileSystem)
        if let lastState = stateManager.loadLastState() {
            debugLog("showDiskStateInfo: Found saved state with \(lastState.fddStates.count) FDD states", category: .fileSystem)
            infoText += "Last Saved State:\n"
            infoText += "• Timestamp: \(DateFormatter.localizedString(from: lastState.timestamp, dateStyle: .medium, timeStyle: .short))\n"
            infoText += "• Session ID: \(lastState.sessionId.uuidString.prefix(8))...\n\n"
            
            infoText += "Floppy Drives:\n"
            for fddState in lastState.fddStates {
                let driveName = fddState.drive == 0 ? "Drive 0" : "Drive 1"
                infoText += "• \(driveName): \(fddState.fileName) (\(fddState.isReadOnly ? "Read-Only" : "Read-Write"))\n"
            }
            
            if !lastState.hddStates.isEmpty {
                infoText += "\nHard Drives:\n"
                for hddState in lastState.hddStates.sorted(by: { $0.slot < $1.slot }) {
                    let name = DiskMountState.scsiDataTargetID(hddSlot: hddState.slot).map { "SCSI ID \($0)" } ?? "HD\(hddState.slot)"
                    infoText += "• \(name): \(hddState.fileName) (\(hddState.isReadOnly ? "Read-Only" : "Read-Write"))\n"
                }
            } else {
                infoText += "\nHard Drive: Not mounted\n"
            }
        } else {
            infoText += "No saved state available."
        }
        
        alert.informativeText = infoText
        alert.alertStyle = .informational
        alert.addButton(withTitle: "OK")
        alert.runModal()
        
        debugLog("Displayed disk state information to user", category: .fileSystem)
    }
    
    // MARK: - Screen Rotation Menu Actions
    @IBAction func rotateScreen(_ sender: Any) {
        debugLog("AppDelegate.rotateScreen called", category: .ui)
        gameViewController?.rotateScreen(sender)
    }
    
    @IBAction func setLandscapeMode(_ sender: Any) {
        debugLog("AppDelegate.setLandscapeMode called", category: .ui)
        gameViewController?.setLandscapeMode(sender)
    }
    
    @IBAction func setPortraitMode(_ sender: Any) {
        debugLog("AppDelegate.setPortraitMode called", category: .ui)
        gameViewController?.setPortraitMode(sender)
    }

    @IBAction func takeScreenshot(_ sender: Any) {
        debugLog("AppDelegate.takeScreenshot called", category: .ui)
        gameViewController?.takeScreenshot(sender)
    }

    @IBAction func toggleScreenRecording(_ sender: Any) {
        debugLog("AppDelegate.toggleScreenRecording called", category: .ui)
        gameViewController?.toggleScreenRecording(sender)
    }
    
    // MARK: - System Menu Actions
    @IBAction func resetSystem(_ sender: Any) {
        debugLog("AppDelegate.resetSystem called", category: .ui)
        gameViewController?.resetSystem(sender)
    }

    @IBAction func resetSystemHoldingOPT1(_ sender: Any) {
        debugLog("AppDelegate.resetSystemHoldingOPT1 called", category: .ui)
        gameViewController?.resetSystemHoldingOPT1(sender)
    }

    @IBAction func setMIDIDelay(_ sender: Any) {
        let current = gameViewController?.gameScene?.getMIDIOutputDelayMs()
            ?? UserDefaults.standard.double(forKey: "MIDIOutputDelayMs")

        let alert = NSAlert()
        alert.messageText = "MIDI Output Delay (ms)"
        alert.informativeText = "内蔵FMとのタイミング調整用。0で遅延なし。"
        alert.alertStyle = .informational
        alert.addButton(withTitle: "OK")
        alert.addButton(withTitle: "Cancel")

        let inputField = NSTextField(frame: NSRect(x: 0, y: 0, width: 200, height: 24))
        inputField.stringValue = String(format: "%.0f", current)
        alert.accessoryView = inputField

        let response = alert.runModal()
        guard response == .alertFirstButtonReturn else { return }

        let text = inputField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        guard let value = Double(text) else {
            showSimpleAlert(title: "MIDI Output Delay", message: "数値を入力してください。")
            return
        }

        let clamped = max(0.0, value)
        if let scene = gameViewController?.gameScene {
            scene.setMIDIOutputDelayMs(clamped)
        } else {
            UserDefaults.standard.set(clamped, forKey: "MIDIOutputDelayMs")
        }
    }

    @IBAction func useExternalMIDI(_ sender: Any) {
        gameViewController?.gameScene?.midiOutputController.useExternalMIDI()
    }

    @IBAction func useInternalSC55(_ sender: Any) {
        gameViewController?.gameScene?.midiOutputController.restoreSC55 { [weak self] error in
            if let error {
                self?.showSimpleAlert(title: "SC-55 Internal MIDI", message: error.localizedDescription)
            }
        }
    }

    @IBAction func chooseSC55ROMFolder(_ sender: Any) {
        guard let controller = gameViewController?.gameScene?.midiOutputController else { return }
        let panel = NSOpenPanel()
        panel.title = "SC-55 ROM Folder"
        panel.message = "SC-55 v1.21、SC-155、SC-55mkIIいずれかのROM一式が入ったフォルダを選択"
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let folder = panel.url else { return }
        controller.configureSC55(folder: folder) { [weak self] error in
            if let error {
                self?.showSimpleAlert(title: "SC-55 Internal MIDI", message: error.localizedDescription)
            }
        }
    }

    @IBAction func testSC55Sound(_ sender: Any) {
        guard gameViewController?.gameScene?.midiOutputController.usesInternalSC55 == true else { return }
        SC55Synthesizer.shared.send([0x90, 60, 100])
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.6) {
            SC55Synthesizer.shared.send([0x80, 60, 0])
        }
    }

    @IBAction func showSC55Volume(_ sender: Any) {
        if sc55VolumePanel == nil {
            // A modeless panel keeps emulation and MIDI timers running while adjusting sound.
            let panel = NSPanel(contentRect: NSRect(x: 0, y: 0, width: 340, height: 132),
                                styleMask: [.titled, .closable, .utilityWindow],
                                backing: .buffered, defer: false)
            panel.title = "SC-55 Volume"
            panel.isReleasedWhenClosed = false
            panel.isFloatingPanel = true
            let description = NSTextField(labelWithString: "SC-55の音量")
            description.frame = NSRect(x: 20, y: 82, width: 240, height: 22)
            let valueLabel = NSTextField(labelWithString: "")
            valueLabel.alignment = .right
            valueLabel.frame = NSRect(x: 260, y: 82, width: 60, height: 22)
            let slider = NSSlider(value: 100, minValue: 0, maxValue: 100,
                                  target: self, action: #selector(changeSC55Volume(_:)))
            slider.frame = NSRect(x: 20, y: 48, width: 300, height: 24)
            slider.isContinuous = true
            slider.setAccessibilityLabel("SC-55音量（パーセント）")
            let hint = NSTextField(labelWithString: "0%で消音・100%で元の音量")
            hint.font = .systemFont(ofSize: NSFont.smallSystemFontSize)
            hint.textColor = .secondaryLabelColor
            hint.frame = NSRect(x: 20, y: 18, width: 300, height: 18)
            for view in [description, valueLabel, slider, hint] {
                panel.contentView?.addSubview(view)
            }
            panel.center()
            sc55VolumePanel = panel
            sc55VolumeSlider = slider
            sc55VolumeLabel = valueLabel
        }
        let percent = SC55Synthesizer.shared.volume * 100
        sc55VolumeSlider?.doubleValue = percent
        sc55VolumeLabel?.stringValue = String(format: "%.0f%%", percent)
        sc55VolumePanel?.makeKeyAndOrderFront(sender)
    }

    @objc private func changeSC55Volume(_ sender: NSSlider) {
        SC55Synthesizer.shared.volume = sender.doubleValue / 100
        sc55VolumeLabel?.stringValue = String(format: "%.0f%%", sender.doubleValue)
    }

    @IBAction func deleteIPLROM(_ sender: Any) {
        guard let romURL = romFileURL("IPLROM.DAT") else {
            showSimpleAlert(title: "Delete IPLROM.DAT", message: "Documents/MPX68K の場所を取得できませんでした。")
            return
        }

        if !FileManager.default.fileExists(atPath: romURL.path) {
            showSimpleAlert(title: "Delete IPLROM.DAT", message: "IPLROM.DAT が見つかりません。")
            return
        }

        let alert = NSAlert()
        alert.messageText = "Delete IPLROM.DAT?"
        alert.informativeText = "削除すると次回起動時にROMの再指定が必要です。"
        alert.alertStyle = .warning
        alert.addButton(withTitle: "Delete")
        alert.addButton(withTitle: "Cancel")

        let handleResponse: (NSApplication.ModalResponse) -> Void = { response in
            guard response == .alertFirstButtonReturn else { return }
            do {
                try FileManager.default.removeItem(at: romURL)
                FileSystem.clearFileSearchCache()
                infoLog("Deleted IPLROM.DAT at \(romURL.path)", category: .fileSystem)
                self.showSimpleAlert(title: "Delete IPLROM.DAT", message: "IPLROM.DAT を削除しました。再起動時にROMを再指定してください。")
            } catch {
                errorLog("Failed to delete IPLROM.DAT", error: error, category: .fileSystem)
                self.showSimpleAlert(title: "Delete IPLROM.DAT", message: "削除に失敗しました。")
            }
        }

        if let window = NSApplication.shared.mainWindow ?? NSApplication.shared.keyWindow {
            alert.beginSheetModal(for: window, completionHandler: handleResponse)
        } else {
            let response = alert.runModal()
            handleResponse(response)
        }
    }
    
    // MARK: - Mouse Mode Actions
    @IBAction func toggleMouseMode(_ sender: Any) {
        debugLog("AppDelegate.toggleMouseMode called", category: .input)
        isMouseCaptureEnabled.toggle()
        
        if isMouseCaptureEnabled {
            // Enable X68000 mouse mode
            gameViewController?.enableMouseCapture()
            infoLog("X68000 mouse mode enabled", category: .input)
        } else {
            // Disable X68000 mouse mode
            gameViewController?.disableMouseCapture()
            infoLog("X68000 mouse mode disabled", category: .input)
        }
        
        // Update menu checkmark immediately
        updateMouseMenuCheckmark()
    }
    
    @objc private func setFunctionKeyMapping(_ sender: NSMenuItem) {
        guard let setting = sender.representedObject as? [String: Any],
              let key = setting["key"] as? String, let action = setting["action"] as? Int,
              GameScene.configurableFunctionKeys.contains(where: { $0.name == key }),
              GameScene.functionKeyActions.indices.contains(action) else { return }
        UserDefaults.standard.set(GameScene.functionKeyActionIDs[action], forKey: "KeyboardRemapping." + key)
    }

    @objc private func toggleUSKeyboardLayout(_ sender: Any) {
        let defaults = UserDefaults.standard
        defaults.set(!defaults.bool(forKey: "USKeyboardLayout"), forKey: "USKeyboardLayout")
    }

    @IBAction func toggleInputMode(_ sender: Any) {
        gameViewController?.gameScene?.toggleInputMode()
    }
    
    // MARK: - Mouse Mode Direct Control (for F12 key)
    func disableMouseCapture() {
        if isMouseCaptureEnabled {
            debugLog("AppDelegate.disableMouseCapture called via F12 key", category: .input)
            isMouseCaptureEnabled = false
            
            // Disable X68000 mouse mode
            if let gvc = gameViewController, let scene = gvc.gameScene {
                scene.releaseAllMouseButtons()
                gvc.disableMouseCapture()
            } else {
                gameViewController?.disableMouseCapture()
            }
            infoLog("X68000 mouse mode disabled via F12", category: .input)
            
            // Update menu checkmark immediately
            updateMouseMenuCheckmark()
        }
    }
    
    private func updateMouseMenuCheckmark() {
        guard let mainMenu = NSApplication.shared.mainMenu else { return }
        
        for menuItem in mainMenu.items {
            guard let submenu = menuItem.submenu else { continue }
            for item in submenu.items {
                if item.identifier?.rawValue == "Display-mouse-mode" || item.title.contains("Use MPX68K Mouse") {
                    item.state = isMouseCaptureEnabled ? .on : .off
                    debugLog("Updated mouse menu checkmark: \(isMouseCaptureEnabled ? "ON" : "OFF")", category: .ui)
                    return
                }
            }
        }
    }

    // Helper functions for cached drive status to prevent infinite loops
    private func getCachedFDDReady(_ drive: Int) -> Bool {
        let now = Date().timeIntervalSince1970
        if now - lastDriveStatusCheck > driveStatusCheckInterval {
            cachedFDDReady[0] = X68000_IsFDDReady(0) != 0
            cachedFDDReady[1] = X68000_IsFDDReady(1) != 0
            cachedHDDReady = X68000_IsHDDReady(0) != 0
            lastDriveStatusCheck = now
        }
        return cachedFDDReady[drive] ?? false
    }

    private func getCachedFDDFilename(_ drive: Int) -> String? {
        let now = Date().timeIntervalSince1970
        if now - lastDriveStatusCheck > driveStatusCheckInterval {
            cachedFDDFilename[0] = X68000_GetFDDFilename(0) != nil ? String(cString: X68000_GetFDDFilename(0)!) : nil
            cachedFDDFilename[1] = X68000_GetFDDFilename(1) != nil ? String(cString: X68000_GetFDDFilename(1)!) : nil
            cachedHDDFilename = X68000_GetHDDFilename(0) != nil ? String(cString: X68000_GetHDDFilename(0)!) : nil
            lastDriveStatusCheck = now
        }
        return cachedFDDFilename[drive] ?? nil
    }

    private func getCachedHDDReady() -> Bool {
        let now = Date().timeIntervalSince1970
        if now - lastDriveStatusCheck > driveStatusCheckInterval {
            cachedFDDReady[0] = X68000_IsFDDReady(0) != 0
            cachedFDDReady[1] = X68000_IsFDDReady(1) != 0
            cachedHDDReady = X68000_IsHDDReady(0) != 0
            lastDriveStatusCheck = now
        }
        return cachedHDDReady
    }

    private func getCachedHDDFilename() -> String? {
        let now = Date().timeIntervalSince1970
        if now - lastDriveStatusCheck > driveStatusCheckInterval {
            cachedFDDFilename[0] = X68000_GetFDDFilename(0) != nil ? String(cString: X68000_GetFDDFilename(0)!) : nil
            cachedFDDFilename[1] = X68000_GetFDDFilename(1) != nil ? String(cString: X68000_GetFDDFilename(1)!) : nil
            cachedHDDFilename = X68000_GetHDDFilename(0) != nil ? String(cString: X68000_GetHDDFilename(0)!) : nil
            lastDriveStatusCheck = now
        }
        return cachedHDDFilename
    }

    private func getCachedSCCCompatMode() -> Int32 {
        let now = Date().timeIntervalSince1970
        if now - lastSCCCompatCheck > sccCompatCheckInterval {
            cachedSCCCompatMode = SCC_GetCompatMode()
            lastSCCCompatCheck = now
        }
        return cachedSCCCompatMode
    }

    // MARK: - Serial Communication Settings Actions
    @objc private func setSerialMouseOnly(_ sender: Any) {
        infoLog("Setting serial mode to Mouse Only", category: .ui)
        _ = gameViewController?.sccManager.setMouseOnlyMode()
        updateSerialMenuCheckmarks()
    }
    
    @objc private func setSerialPTY(_ sender: Any) {
        infoLog("Setting serial mode to PTY", category: .ui)
        if gameViewController?.sccManager.createPTY() == true {
            // Show PTY path information
            if let slavePath = gameViewController?.sccManager.getPTYSlavePath(),
               let screenCommand = gameViewController?.sccManager.getScreenCommand() {
                
                let alert = NSAlert()
                alert.messageText = "PTY Created Successfully"
                alert.informativeText = "PTY slave path: \(slavePath)\n\nTo connect from terminal, use:\n\(screenCommand)"
                alert.alertStyle = .informational
                alert.addButton(withTitle: "OK")
                alert.runModal()
            }
        } else {
            let alert = NSAlert()
            alert.messageText = "PTY Creation Failed"
            alert.informativeText = "Could not create PTY for serial communication."
            alert.alertStyle = .warning
            alert.addButton(withTitle: "OK")
            alert.runModal()
        }
        updateSerialMenuCheckmarks()
    }
    
    @objc private func setSerialTCP(_ sender: Any) {
        // Show TCP configuration dialog
        let alert = NSAlert()
        alert.messageText = "TCP Serial Connection"
        alert.informativeText = "Enter host and port for TCP serial connection:"
        alert.alertStyle = .informational
        alert.addButton(withTitle: "Connect")
        alert.addButton(withTitle: "Cancel")
        
        let hostField = NSTextField(frame: NSRect(x: 0, y: 28, width: 200, height: 24))
        hostField.stringValue = "localhost"
        hostField.placeholderString = "Host (e.g., localhost)"
        
        let portField = NSTextField(frame: NSRect(x: 0, y: 0, width: 200, height: 24))
        portField.stringValue = "23"
        portField.placeholderString = "Port (e.g., 23)"
        
        let accessoryView = NSView(frame: NSRect(x: 0, y: 0, width: 200, height: 52))
        accessoryView.addSubview(hostField)
        accessoryView.addSubview(portField)
        alert.accessoryView = accessoryView
        
        let response = alert.runModal()
        if response == .alertFirstButtonReturn {
            let host = hostField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
            if let port = Int(portField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)),
               !host.isEmpty, port > 0, port <= 65535 {
                
                infoLog("Setting serial mode to TCP: \(host):\(port)", category: .ui)
                if gameViewController?.sccManager.connectTCP(host: host, port: port) == true {
                    let successAlert = NSAlert()
                    successAlert.messageText = "TCP Connection Established"
                    successAlert.informativeText = "Successfully connected to \(host):\(port)\nSerial communication is now active."
                    successAlert.alertStyle = .informational
                    successAlert.addButton(withTitle: "OK")
                    successAlert.runModal()
                } else {
                    let errorAlert = NSAlert()
                    errorAlert.messageText = "TCP Connection Failed"
                    errorAlert.informativeText = "Could not connect to \(host):\(port). Please check the host and port settings."
                    errorAlert.alertStyle = .warning
                    errorAlert.addButton(withTitle: "OK")
                    errorAlert.runModal()
                }
            } else {
                let errorAlert = NSAlert()
                errorAlert.messageText = "Invalid Input"
                errorAlert.informativeText = "Please enter a valid host name and port number (1-65535)."
                errorAlert.alertStyle = .warning
                errorAlert.addButton(withTitle: "OK")
                errorAlert.runModal()
            }
        }
        updateSerialMenuCheckmarks()
    }

    @objc private func toggleSCCCompatMode(_ sender: Any) {
        // Toggle original px68k SCC mouse behavior
        let enabled = getCachedSCCCompatMode() != 0
        SCC_SetCompatMode(enabled ? 0 : 1)

        // Force cache update immediately after setting
        cachedSCCCompatMode = SCC_GetCompatMode()
        lastSCCCompatCheck = Date().timeIntervalSince1970

        // Update mouse controller cache to avoid infinite loops
        gameViewController?.gameScene?.mouseController?.updateSCCCompatModeCache()

        infoLog("SCC Mouse Compat Mode: \(enabled ? "OFF" : "ON")", category: .ui)
        updateSerialMenuCheckmarks()
    }
    
    @objc private func setSerialTCPServer(_ sender: Any) {
        // Show TCP Server configuration dialog
        let alert = NSAlert()
        alert.messageText = "TCP Serial Server"
        alert.informativeText = "By default, only this Mac can connect (127.0.0.1). External connections use all IPv4 interfaces without authentication or encryption. Only allow them on trusted networks."
        alert.alertStyle = .informational
        alert.addButton(withTitle: "Start Server")
        alert.addButton(withTitle: "Cancel")
        
        let portField = NSTextField(frame: NSRect(x: 0, y: 30, width: 300, height: 24))
        portField.stringValue = "54321"
        portField.placeholderString = "Port (e.g., 54321)"
        
        let external = NSButton(checkboxWithTitle: "Allow external connections this time", target: nil, action: nil)
        external.state = .off
        external.sizeToFit()
        let accessoryView = NSView(frame: NSRect(x: 0, y: 0, width: max(300, external.frame.width), height: 54))
        accessoryView.addSubview(portField)
        accessoryView.addSubview(external)
        alert.accessoryView = accessoryView
        
        let response = alert.runModal()
        if response == .alertFirstButtonReturn {
            if let port = Int(portField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)),
               port > 0, port <= 65535 {
                
                let allowExternal = external.state == .on
                let address = allowExternal ? "0.0.0.0" : "127.0.0.1"
                infoLog("Starting TCP server on \(address):\(port)", category: .ui)
                if gameViewController?.sccManager.startTCPServer(port: port, allowExternal: allowExternal) == true {
                    let successAlert = NSAlert()
                    successAlert.messageText = "TCP Server Started"
                    successAlert.informativeText = allowExternal
                        ? "Listening on all IPv4 interfaces (\(address):\(port)).\n\nFrom another host:\nnc <emulator-ip> \(port)"
                        : "Listening only on this Mac (\(address):\(port)).\n\nFrom Terminal:\nnc \(address) \(port)"
                    successAlert.alertStyle = .informational
                    successAlert.addButton(withTitle: "OK")
                    successAlert.runModal()
                } else {
                    let errorAlert = NSAlert()
                    errorAlert.messageText = "TCP Server Failed"
                    errorAlert.informativeText = "Could not start TCP server on port \(port). Port may be in use."
                    errorAlert.alertStyle = .warning
                    errorAlert.addButton(withTitle: "OK")
                    errorAlert.runModal()
                }
            } else {
                let errorAlert = NSAlert()
                errorAlert.messageText = "Invalid Port"
                errorAlert.informativeText = "Please enter a valid port number (1-65535)."
                errorAlert.alertStyle = .warning
                errorAlert.addButton(withTitle: "OK")
                errorAlert.runModal()
            }
        }
        updateSerialMenuCheckmarks()
    }
    
    @objc private func disconnectSerial(_ sender: Any) {
        infoLog("Disconnecting serial communication", category: .ui)
        gameViewController?.sccManager.disconnect()
        updateSerialMenuCheckmarks()
    }
    
    private func updateSerialMenuCheckmarks() {
        // Prevent recursive calls
        guard !isUpdatingSerialMenuCheckmarks else {
            logger.debug("Preventing recursive updateSerialMenuCheckmarks call")
            return
        }

        guard let mainMenu = NSApplication.shared.mainMenu else { return }

        isUpdatingSerialMenuCheckmarks = true
        defer { isUpdatingSerialMenuCheckmarks = false }
        
        let currentMode = gameViewController?.sccManager.currentMode ?? .mouseOnly
        
        // Find and update Serial menu items
        for menuItem in mainMenu.items {
            if let submenu = menuItem.submenu {
                for subMenuItem in submenu.items {
                    if let subSubmenu = subMenuItem.submenu,
                       subMenuItem.title == "Serial Communication" {
                        for serialItem in subSubmenu.items {
                            switch serialItem.identifier?.rawValue {
                            case "Serial-mouseOnly":
                                serialItem.state = (currentMode == .mouseOnly) ? .on : .off
                            case "Serial-PTY":
                                serialItem.state = (currentMode == .serialPTY) ? .on : .off
                            case "Serial-TCP":
                                serialItem.state = (currentMode == .serialTCP) ? .on : .off
                            case "Serial-TCPServer":
                                serialItem.state = (currentMode == .serialTCPServer) ? .on : .off
                            case "Serial-CompatMouse":
                                serialItem.state = (getCachedSCCCompatMode() != 0) ? .on : .off
                            default:
                                break
                            }
                        }
                    }
                }
            }
        }
    }
    
    // MARK: - JoyportU Settings Actions
    @objc private func setJoyportUDisabled(_ sender: Any) {
        infoLog("Setting JoyportU mode to Disabled", category: .ui)
        gameViewController?.setJoyportUMode(0)
        updateJoyportUMenuCheckmarks()
    }

    func applicationWillFinishLaunching(_ notification: Notification) {
        // Disable AppKit persistent UI restore prompts after crash.
        // Those modal dialogs can block core execution and appear as a black screen.
        UserDefaults.standard.set(false, forKey: "NSQuitAlwaysKeepsWindows")
        UserDefaults.standard.set(true, forKey: "ApplePersistenceIgnoreState")
        if let bundleID = Bundle.main.bundleIdentifier {
            let savedStatePath = ("~/Library/Saved Application State/\(bundleID).savedState" as NSString).expandingTildeInPath
            if FileManager.default.fileExists(atPath: savedStatePath) {
                try? FileManager.default.removeItem(atPath: savedStatePath)
            }
        }
        // Build menu as early as possible to avoid transient storyboard inconsistencies.
        rebuildMenuSystem()
    }
    
    @objc private func setJoyportUNotifyMode(_ sender: Any) {
        infoLog("Setting JoyportU mode to Notify Mode", category: .ui)
        gameViewController?.setJoyportUMode(1)
        updateJoyportUMenuCheckmarks()
    }
    
    @objc private func setJoyportUCommandMode(_ sender: Any) {
        infoLog("Setting JoyportU mode to Command Mode", category: .ui)
        gameViewController?.setJoyportUMode(2)
        updateJoyportUMenuCheckmarks()
    }
    
    private func updateJoyportUMenuCheckmarks() {
        guard let mainMenu = NSApplication.shared.mainMenu else { return }
        
        let currentMode = gameViewController?.getJoyportUMode() ?? 0
        
        // Find and update JoyportU menu items
        for menuItem in mainMenu.items {
            if let submenu = menuItem.submenu {
                for subMenuItem in submenu.items {
                    if let subSubmenu = subMenuItem.submenu,
                       subMenuItem.title == "JoyportU Settings" {
                        for joyportUItem in subSubmenu.items {
                            switch joyportUItem.identifier?.rawValue {
                            case "JoyportU-disabled":
                                joyportUItem.state = (currentMode == 0) ? .on : .off
                            case "JoyportU-notifyMode":
                                joyportUItem.state = (currentMode == 1) ? .on : .off
                            case "JoyportU-commandMode":
                                joyportUItem.state = (currentMode == 2) ? .on : .off
                            default:
                                break
                            }
                        }
                    }
                }
            }
        }
    }
    
    // MARK: - Menu Validation
    func validateMenuItem(_ menuItem: NSMenuItem) -> Bool {
        if menuItem.action == #selector(toggleSoftwareKeyboard(_:)) {
            menuItem.state = softwareKeyboardWindowController?.isVisible == true ? .on : .off
            return true
        }
        if menuItem.action == #selector(sharedFolderStatus(_:)) {
            menuItem.title = SharedFolder.shared.url.map {
                SharedFolder.shared.isWritable ? "\($0.lastPathComponent) (writable)" : "\($0.lastPathComponent) (read-only)"
            } ?? "Not shared"
            menuItem.toolTip = SharedFolder.shared.url?.path
            return false
        }
        if menuItem.action == #selector(toggleSharedFolderWritable(_:)) {
            menuItem.state = SharedFolder.shared.isWritable ? .on : .off
            return SharedFolder.shared.url != nil
        }
        if menuItem.action == #selector(stopSharedFolder(_:)) {
            return SharedFolder.shared.url != nil
        }
        if menuItem.action == #selector(floppyUkunStatus(_:)) {
            menuItem.title = FUK_IsActive() != 0 ? "Status: Connected" : "Status: Not connected"
            return false
        }
        if menuItem.action == #selector(connectFloppyUkun(_:)) || menuItem.action == #selector(testFloppyUkunConnection(_:)) {
            return FUK_IsActive() == 0
        }
        if menuItem.action == #selector(disconnectFloppyUkun(_:)) {
            return FUK_IsActive() != 0
        }
        if menuItem.action == #selector(setBGVideoBrightness(_:)) {
            let current = gameViewController?.gameScene?.getSuperimposeBrightness().rawValue
            menuItem.state = (menuItem.representedObject as? String) == current ? .on : .off
            return gameViewController?.gameScene != nil
        }
        if menuItem.action == #selector(selectCPUClock(_:)) {
            let current = Int(UserDefaults.standard.string(forKey: "clock") ?? "") ?? 24
            menuItem.state = (menuItem.representedObject as? Int) == current ? .on : .off
            return gameViewController?.gameScene != nil
        }
        if menuItem.action == #selector(setEmulationSpeed(_:)) {
            let current = gameViewController?.gameScene?.emulationSpeed ?? 1
            menuItem.state = (menuItem.representedObject as? Int) == current ? .on : .off
            return gameViewController?.gameScene != nil
        }
        if menuItem.action == #selector(toggleFDDWriteProtect(_:)) {
            guard let drive = menuItem.representedObject as? Int else { return false }
            let mounted = X68000_IsFDDMounted(drive) != 0
            menuItem.state = (mounted && X68000_IsFDDWriteProtected(drive) != 0) ? .on : .off
            // A read-only image file stays protected; nothing to toggle.
            return mounted && X68000_IsFDDImageReadOnly(drive) == 0
        }
        if menuItem.action == #selector(testSC55Sound(_:)) {
            return gameViewController?.gameScene?.midiOutputController.usesInternalSC55 == true
        }
        if menuItem.action == #selector(useExternalMIDI(_:)) || menuItem.action == #selector(useInternalSC55(_:)) {
            let controller = gameViewController?.gameScene?.midiOutputController
            let internalSelected = controller?.usesInternalSC55 == true
            let isInternalItem = menuItem.action == #selector(useInternalSC55(_:))
            menuItem.state = internalSelected == isInternalItem ? .on : .off
            return controller != nil
        }
        if menuItem.action == #selector(setFunctionKeyMapping(_:)) {
            guard let setting = menuItem.representedObject as? [String: Any],
                  let name = setting["key"] as? String, let action = setting["action"] as? Int,
                  let key = GameScene.configurableFunctionKeys.first(where: { $0.name == name }) else { return false }
            menuItem.state = GameScene.functionKeyAction(for: name, defaultAction: key.defaultAction) == action ? .on : .off
            return true
        }
        if menuItem.action == #selector(toggleUSKeyboardLayout(_:)) {
            menuItem.state = UserDefaults.standard.bool(forKey: "USKeyboardLayout") ? .on : .off
            return true
        }
        if menuItem.action == #selector(toggleInputMode(_:)) {
            // A checkmark shows the current mode; the title is not a
            // "switch to" label, which read as the opposite state.
            menuItem.title = "Joycard Mode"
            menuItem.state = gameViewController?.gameScene?.isJoycardMode == true ? .on : .off
            return gameViewController?.gameScene != nil
        }
        if menuItem.action == #selector(chooseSC55ROMFolder(_:)) {
            return gameViewController?.gameScene != nil
        }
        // Avoid touching menu state until the main menu is fully attached.
        if NSApplication.shared.mainMenu == nil || (NSApplication.shared.mainMenu?.items.isEmpty ?? true) {
            return true
        }
        // Enable all menu items by default
        if menuItem.identifier?.rawValue == "Display-mouse-mode" || menuItem.title.contains("Use MPX68K Mouse") {
            // Always enable the mouse toggle menu item
            menuItem.state = isMouseCaptureEnabled ? .on : .off
            debugLog("Validating mouse menu item - enabled: true, state: \(isMouseCaptureEnabled ? "ON" : "OFF")", category: .ui)
            return true
        } else if menuItem.identifier?.rawValue == "Display-toggle-recording" {
            let isRecording = gameViewController?.isScreenRecording ?? false
            menuItem.title = isRecording ? "Stop Recording" : "Start Recording..."
            return true
        } else if menuItem.identifier?.rawValue == "Settings-auto-mount" || menuItem.title.contains("Auto-Mount Disk Images") {
            // Legacy auto-mount menu item - keep for compatibility
            let isAutoMountEnabled = !UserDefaults.standard.bool(forKey: "DisableAutoMount")
            menuItem.state = isAutoMountEnabled ? .on : .off
            return true
        } else if let identifier = menuItem.identifier?.rawValue, identifier.hasPrefix("SASI-open-") {
            return coreGetStorageBusMode() == .sasi
        } else if let identifier = menuItem.identifier?.rawValue, identifier.hasPrefix("SASI-eject-") {
            return coreGetStorageBusMode() == .sasi && X68000_IsHDDReady(menuItem.tag) != 0
        } else if let identifier = menuItem.identifier?.rawValue, identifier.hasPrefix("SCSI-open-") {
            return coreGetStorageBusMode() == .scsi
        } else if let identifier = menuItem.identifier?.rawValue, identifier.hasPrefix("SCSI-eject-") {
            return coreGetStorageBusMode() == .scsi && X68000_SCSI_IsMounted(0, Int32(menuItem.tag)) != 0
        } else if let identifier = menuItem.identifier?.rawValue {
            // Handle AutoMountMode menu items
            let currentMode = DiskStateManager.shared.autoMountMode
            let busMode = coreGetStorageBusMode()
            switch identifier {
            case "AutoMount-disabled":
                menuItem.state = (currentMode == .disabled) ? .on : .off
            case "AutoMount-lastSession":
                menuItem.state = (currentMode == .lastSession) ? .on : .off
            case "AutoMount-smartLoad":
                menuItem.state = (currentMode == .smartLoad) ? .on : .off
            case "AutoMount-manual":
                menuItem.state = (currentMode == .manual) ? .on : .off
            case "HDD-bus-SASI":
                menuItem.state = (busMode == .sasi) ? .on : .off
            case "HDD-bus-SCSI":
                menuItem.state = (busMode == .scsi) ? .on : .off
            case "HDD-bus-SCSIU":
                menuItem.state = (busMode == .scsiU) ? .on : .off
            case "HDD-open", "HDD-create":
                return busMode == .sasi
            case "HDD-eject":
                return busMode == .sasi && getCachedHDDReady()
            case "HDD-save":
                return busMode != .scsiU && DiskMountState.anyHDDMounted
            case "SCSI0-open":
                return busMode == .scsi
            case "SCSI0-eject":
                return busMode == .scsi && coreGetSCSI0State().ready
            case "SCSI0-create":
                return busMode == .scsi
            case "SCSIU-status":
                return false
            case "SCSIU-connect":
                return busMode == .scsiU && !isConnectingSCSIU
            case "SCSIU-disconnect":
                return busMode == .scsiU && coreGetSCSIUState().connected && !isConnectingSCSIU
            default:
                break
            }
        }
        
        // Default validation for other menu items
        return true
    }

    // MARK: - Main memory

    @objc func selectMainMemorySize(_ sender: NSMenuItem) {
        guard let size = (sender.representedObject as? NSNumber)?.uint32Value,
              let fileSystem = gameViewController?.gameScene?.fileSystem,
              size != fileSystem.mainMemorySize else { return }
        let saved = fileSystem.setMainMemorySize(size)
        let label = FileSystem.memorySizeLabel(size)
        let alert = NSAlert()
        alert.messageText = "メインメモリを \(label) にしました"
        if saved {
            alert.informativeText = "リセットすると Human68k が \(label) を使います。SRAM.DAT に保存したので、SWITCH.X でも同じ値が表示されます。"
            alert.alertStyle = .informational
        } else {
            alert.informativeText = "リセットすると Human68k が \(label) を使いますが、SRAM.DAT に保存できませんでした。アプリを終了すると元のサイズに戻ります。"
            alert.alertStyle = .warning
        }
        alert.addButton(withTitle: "今すぐリセット")
        alert.addButton(withTitle: "あとで")
        let handle: (NSApplication.ModalResponse) -> Void = { [weak self] response in
            if response == .alertFirstButtonReturn {
                self?.resetSystem(sender)
            }
        }
        if let window = NSApplication.shared.mainWindow ?? NSApplication.shared.keyWindow {
            alert.beginSheetModal(for: window, completionHandler: handle)
        } else {
            handle(alert.runModal())
        }
    }

    /// Fills the Main Memory submenu from the current SRAM setting.
    private func rebuildMainMemoryMenu(_ menu: NSMenu) {
        menu.removeAllItems()
        guard let fileSystem = gameViewController?.gameScene?.fileSystem else {
            let item = NSMenuItem(title: "Not running", action: nil, keyEquivalent: "")
            item.isEnabled = false
            menu.addItem(item)
            return
        }
        let current = fileSystem.mainMemorySize
        let installed = fileSystem.installedMemorySize
        for size in fileSystem.mainMemoryMenuSizes {
            var title = FileSystem.memorySizeLabel(size)
            if size == installed { title += " (all installed)" }
            if size > installed { title += " (more than installed)" }
            let item = NSMenuItem(title: title, action: #selector(selectMainMemorySize(_:)), keyEquivalent: "")
            item.target = self
            item.representedObject = NSNumber(value: size)
            item.state = size == current ? .on : .off
            menu.addItem(item)
        }
        menu.addItem(.separator())
        let note = NSMenuItem(title: "Same setting as SWITCH.X; takes effect after Reset", action: nil, keyEquivalent: "")
        note.isEnabled = false
        menu.addItem(note)
    }

    // MARK: - NSMenuDelegate

    func menuNeedsUpdate(_ menu: NSMenu) {
        if menu.title == "Main Memory" {
            rebuildMainMemoryMenu(menu)
        }
    }

    /// Called right before a menu becomes visible. We use this to force the
    /// "SCSI Devices" submenu header to be gray when the storage bus is SASI.
    /// NSMenu's autoenablesItems logic treats any NSMenuItem that has a
    /// submenu as always-enabled, so validateMenuItem(_:) is useless for this
    /// case — the isEnabled flag set here is the last word before drawing.
    func menuWillOpen(_ menu: NSMenu) {
        guard menu.title == "HDD" else { return }
        updateSASIDriveTitles(in: menu)
        if let drivesMenu = menu.items.first(where: { $0.identifier?.rawValue == "SASI-drives" })?.submenu {
            for item in drivesMenu.items {
                item.isEnabled = coreGetStorageBusMode() == .sasi
            }
        }
        updateSCSITargetItems(in: menu)
        guard let scsiDevicesItem = menu.items.first(where: {
            $0.identifier?.rawValue == "SCSI-devices"
        }) else { return }
        scsiDevicesItem.isEnabled = (coreGetStorageBusMode() == .scsi)
        if let scsiUDevicesItem = menu.items.first(where: {
            $0.identifier?.rawValue == "SCSIU-device"
        }) {
            scsiUDevicesItem.isEnabled = (coreGetStorageBusMode() == .scsiU)
        }
    }

}
