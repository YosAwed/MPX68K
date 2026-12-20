//
//  FileSystem.swift
//  X68000
//
//  Created by GOROman on 2020/03/31.
//  Copyright 2020 GOROman. All rights reserved.
//

import Foundation
import UniformTypeIdentifiers
#if os(macOS)
import AppKit
#endif

// Notification for disk image loading
extension Notification.Name {
    static let diskImageLoaded = Notification.Name("diskImageLoaded")
}

// MARK: - Disk Mount State Data Structures

/// Where a disk image is read into: an FDD drive, or the buffer of one SASI
/// HDD slot (slot = ID * 2 + unit).
enum DiskImageBuffer {
    case fdd(Int)
    case hdd(slot: Int)

    func pointer(size: Int) -> UnsafeMutablePointer<UInt8>? {
        switch self {
        case .fdd(let drive): return X68000_GetDiskImageBufferPointer(drive, size)
        case .hdd(let slot): return X68000_GetHDDImageBufferPointer(slot, size)
        }
    }
}

public struct DiskMountState: Codable {
    /// HD15 is addressable by the core but the IPL ROM's IOCS rejects it, so
    /// only HD0-HD14 are offered and restored.
    static let usableHDDSlots = 15

    let timestamp: Date
    let fddStates: [FDDState]
    let hddStates: [HDDState]
    let sessionId: UUID
    let storageBusMode: Int?

    static var anyHDDMounted: Bool {
        return (0..<usableHDDSlots).contains { X68000_IsHDDReady($0) != 0 } ||
               scsiDataTargetIDs.contains { X68000_SCSI_IsMounted(0, Int32($0)) != 0 }
    }

    /// SCSI IDs 1-6: data disks next to the SCSI ID 0 boot disk (HD0).
    static let scsiDataTargetIDs = 1...6

    /// The HDD state slot of a SCSI ID: 0 for ID 0 (HD0), 16-21 for IDs 1-6,
    /// after the 16 SASI slots, as in the core.
    static func hddSlot(scsiID: Int) -> Int {
        return scsiID == 0 ? 0 : 15 + scsiID
    }

    /// The SCSI data disk (ID 1-6) an HDD state slot holds, if any.
    static func scsiDataTargetID(hddSlot slot: Int) -> Int? {
        let id = slot - 15
        return scsiDataTargetIDs.contains(id) ? id : nil
    }

    /// Image path of SCSI ID id, nil when nothing is mounted there.
    static func scsiImagePath(id: Int) -> String? {
        guard X68000_SCSI_IsMounted(0, Int32(id)) != 0,
              let path = X68000_SCSI_GetImagePath(0, Int32(id)) else {
            return nil
        }
        return String(cString: path)
    }

    /// The HD0 state: the only HDD that can be a SCSI image.
    var hddState: HDDState? { hddStates.first { $0.slot == 0 } }

    public struct FDDState: Codable {
        let drive: Int  // 0 = Drive 0, 1 = Drive 1
        let filePath: String
        let fileName: String
        let isReadOnly: Bool
        let fileSize: Int64
        let lastModified: Date
        let bookmarkData: Data?  // Security-scoped bookmark
    }

    public struct HDDState: Codable {
        let slot: Int  // 0-15: SASI ID * 2 + unit; 16-21: SCSI IDs 1-6
        let filePath: String
        let fileName: String
        let fileSize: Int64
        let lastModified: Date
        let bookmarkData: Data?  // Security-scoped bookmark
        let isDirty: Bool
        let isReadOnly: Bool

        init(slot: Int, filePath: String, fileName: String, fileSize: Int64, lastModified: Date,
             bookmarkData: Data?, isDirty: Bool, isReadOnly: Bool) {
            self.slot = slot
            self.filePath = filePath
            self.fileName = fileName
            self.fileSize = fileSize
            self.lastModified = lastModified
            self.bookmarkData = bookmarkData
            self.isDirty = isDirty
            self.isReadOnly = isReadOnly
        }

        // States saved before multi-slot support have no slot: they are HD0.
        public init(from decoder: Decoder) throws {
            let c = try decoder.container(keyedBy: CodingKeys.self)
            slot = try c.decodeIfPresent(Int.self, forKey: .slot) ?? 0
            filePath = try c.decode(String.self, forKey: .filePath)
            fileName = try c.decode(String.self, forKey: .fileName)
            fileSize = try c.decode(Int64.self, forKey: .fileSize)
            lastModified = try c.decode(Date.self, forKey: .lastModified)
            bookmarkData = try c.decodeIfPresent(Data.self, forKey: .bookmarkData)
            isDirty = try c.decode(Bool.self, forKey: .isDirty)
            isReadOnly = try c.decode(Bool.self, forKey: .isReadOnly)
        }
    }

    init(timestamp: Date, fddStates: [FDDState], hddStates: [HDDState], sessionId: UUID, storageBusMode: Int? = nil) {
        self.timestamp = timestamp
        self.fddStates = fddStates
        self.hddStates = hddStates
        self.sessionId = sessionId
        self.storageBusMode = storageBusMode
    }

    private enum CodingKeys: String, CodingKey {
        case timestamp, fddStates, hddStates, hddState, sessionId, storageBusMode
    }

    // States saved before multi-slot support hold a single hddState: HD0.
    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        timestamp = try c.decode(Date.self, forKey: .timestamp)
        fddStates = try c.decode([FDDState].self, forKey: .fddStates)
        sessionId = try c.decode(UUID.self, forKey: .sessionId)
        storageBusMode = try c.decodeIfPresent(Int.self, forKey: .storageBusMode)
        if let states = try c.decodeIfPresent([HDDState].self, forKey: .hddStates) {
            hddStates = states
        } else if let legacy = try c.decodeIfPresent(HDDState.self, forKey: .hddState) {
            hddStates = [legacy]
        } else {
            hddStates = []
        }
    }

    public func encode(to encoder: Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(timestamp, forKey: .timestamp)
        try c.encode(fddStates, forKey: .fddStates)
        try c.encode(hddStates, forKey: .hddStates)
        try c.encode(sessionId, forKey: .sessionId)
        try c.encodeIfPresent(storageBusMode, forKey: .storageBusMode)
    }
}

public enum AutoMountMode: String, CaseIterable, Codable {
    case disabled = "disabled"              // 自動マウント無効
    case lastSession = "restore_last"       // 前回状態復元  
    case smartLoad = "hybrid"               // 復元 + 新規ファイルスキャン
    case manual = "manual"                  // 手動選択
    
    public var displayName: String {
        switch self {
        case .disabled: return "Disabled"
        case .lastSession: return "Restore Last Session"
        case .smartLoad: return "Smart Load"
        case .manual: return "Manual Selection"
        }
    }
}

// MARK: - Disk State Manager

public class DiskStateManager {
    public static let shared = DiskStateManager()
    private init() {}

    private struct PreparedHDDRestore {
        let filePath: String
        let fileName: String
        let fileURL: URL
        let fileSize: Int64
        let securityScopedURL: URL?
    }
    
    private let userDefaults = UserDefaults.standard
    private let stateKey = "DiskMountState_v1"  // バージョン管理のため
    private let autoMountModeKey = "AutoMountMode_v1"
    
    // Swift側でマウント情報を記録（C関数からファイル名が取得できない場合の代替）
    private var mountedFDDFiles: [Int: URL] = [:]  // drive -> URL
    private var mountedFDDBookmarks: [Int: Data] = [:]
    private var mountedHDDBookmarks: [Int: Data] = [:]  // slot -> bookmark

    // Program-driven eject guard: briefly reinsert restored FDDs if ejected at boot
    private var fddReinsertProtection: [Int: (path: String, attempts: Int)] = [:]
    private var reinsertProtectionDeadline: Date?
    
    // Public autoMountMode property
    public var autoMountMode: AutoMountMode {
        get {
            if let modeString = userDefaults.string(forKey: autoMountModeKey),
               let mode = AutoMountMode(rawValue: modeString) {
                return mode
            }
            return .smartLoad // Default mode
        }
        set {
            userDefaults.set(newValue.rawValue, forKey: autoMountModeKey)
        }
    }

    // Mark a restored FDD for temporary protection against program-driven ejects
    public func markFDDReinsertProtection(drive: Int, path: String, windowSeconds: TimeInterval = 3.0) {
        fddReinsertProtection[drive] = (path: path, attempts: 0)
        let deadline = Date().addingTimeInterval(windowSeconds)
        if let current = reinsertProtectionDeadline {
            if deadline > current { reinsertProtectionDeadline = deadline }
        } else {
            reinsertProtectionDeadline = deadline
        }
        debugLog("Reinsert protection armed for drive \(drive) until \(reinsertProtectionDeadline!)", category: .fileSystem)
    }

    // Called each frame to enforce protection window; reinserts once if ejected
    public func tickFDDReinsertProtection() {
        guard let deadline = reinsertProtectionDeadline else { return }
        if Date() > deadline {
            fddReinsertProtection.removeAll()
            reinsertProtectionDeadline = nil
            return
        }
        for (drive, info) in fddReinsertProtection {
            // Already mounted? then clear
            if X68000_IsFDDReady(drive) != 0 { fddReinsertProtection.removeValue(forKey: drive); continue }
            // Avoid infinite loops
            if info.attempts >= 1 { continue }
            X68000_LoadFDD(drive, info.path)
            fddReinsertProtection[drive] = (path: info.path, attempts: info.attempts + 1)
            infoLog("Reinserted restored FDD to drive \(drive) after program eject", category: .fileSystem)
        }
    }
    
    // 現在の状態をUserDefaultsに永続保存
    func saveCurrentState() {
        let state = createCurrentState()
        saveState(state)
    }
    
    // 指定された状態をUserDefaultsに保存
    public func saveState(_ state: DiskMountState) {
        do {
            let data = try JSONEncoder().encode(state)
            userDefaults.set(data, forKey: stateKey)
            // UserDefaultsは自動的に永続化される
            debugLog("saveState: Saving state with \(state.fddStates.count) FDD states, HDDs: \(state.hddStates.count)", category: .fileSystem)
            debugLog("saveState: Data size = \(data.count) bytes", category: .fileSystem)
            infoLog("Disk mount state saved to UserDefaults", category: .fileSystem)
        } catch {
            errorLog("Failed to save disk mount state: \(error)", category: .fileSystem)
        }
    }
    
    // UserDefaultsから保存された状態を復元
    func restoreLastState() -> Bool {
        guard let state = loadSavedState() else {
            infoLog("No saved disk mount state found", category: .fileSystem)
            return false
        }
        
        return restoreState(state)
    }

    public func restoreLastStateAsync(completion: ((Bool) -> Void)? = nil) {
        guard let state = loadSavedState() else {
            infoLog("No saved disk mount state found", category: .fileSystem)
            DispatchQueue.main.async {
                completion?(false)
            }
            return
        }

        restoreStateAsync(state, completion: completion)
    }
    
    // UserDefaultsからデータを読み込み
    public func loadSavedState() -> DiskMountState? {
        debugLog("loadSavedState: Checking for saved data with key '\(stateKey)'", category: .fileSystem)
        guard let data = userDefaults.data(forKey: stateKey) else {
            debugLog("loadSavedState: No data found in UserDefaults", category: .fileSystem)
            return nil
        }
        
        debugLog("loadSavedState: Found data, size = \(data.count) bytes", category: .fileSystem)
        do {
            let state = try JSONDecoder().decode(DiskMountState.self, from: data)
            debugLog("loadSavedState: Successfully decoded state with \(state.fddStates.count) FDD states", category: .fileSystem)
            return state
        } catch {
            errorLog("Failed to decode saved state, clearing corrupted data: \(error)", category: .fileSystem)
            userDefaults.removeObject(forKey: stateKey)
            return nil
        }
    }
    
    // 保存された状態をクリア
    public func clearAllStates() {
        userDefaults.removeObject(forKey: stateKey)
        infoLog("Saved disk mount state cleared", category: .fileSystem)
    }
    
    public func loadLastState() -> DiskMountState? {
        return loadSavedState()
    }
    
    // Security-scoped access kept open for restored disks, keyed by "fdd0",
    // "fdd1" or "hdd<slot>". Released when that drive is ejected or remounted.
    private var heldSecurityScopes: [String: URL] = [:]

    private func holdSecurityScope(_ url: URL, forKey key: String) {
        heldSecurityScopes.removeValue(forKey: key)?.stopAccessingSecurityScopedResource()
        heldSecurityScopes[key] = url
    }

    private func releaseSecurityScope(forKey key: String) {
        heldSecurityScopes.removeValue(forKey: key)?.stopAccessingSecurityScopedResource()
    }

    /// Keeps the security scope of a floppy image mounted through the normal
    /// load path until that drive is ejected or remounted.
    public func holdMountedFDDAccess(_ url: URL, drive: Int) {
        holdSecurityScope(url, forKey: "fdd\(drive)")
    }

    /// Keeps the security scope of an HDD image mounted through the normal
    /// load path until that slot is ejected or remounted.
    public func holdMountedHDDAccess(_ url: URL, slot: Int) {
        holdSecurityScope(url, forKey: "hdd\(slot)")
    }

    // Resolves a saved security-scoped bookmark and starts access. A stale
    // bookmark still resolves to the file and is used (and refreshed by the
    // caller); only when resolution or access fails does this fall back to
    // the plain saved path.
    private func resolveSecurityScopedURL(_ bookmarkData: Data?, fallbackPath: String, label: String) -> (URL, URL?) {
        if let bookmarkData = bookmarkData {
            do {
                var isStale = false
                let resolvedURL = try URL(resolvingBookmarkData: bookmarkData, options: .withSecurityScope, relativeTo: nil, bookmarkDataIsStale: &isStale)
                if resolvedURL.startAccessingSecurityScopedResource() {
                    if isStale {
                        infoLog("Using stale security bookmark for \(label)", category: .fileSystem)
                    }
                    infoLog("Security-scoped access restored for \(label)", category: .fileSystem)
                    return (resolvedURL, resolvedURL)
                }
                warningLog("Could not start security-scoped access for \(label)", category: .fileSystem)
            } catch {
                warningLog("Failed to resolve security bookmark for \(label): \(error)", category: .fileSystem)
            }
        }
        return (URL(fileURLWithPath: fallbackPath), nil)
    }

    // Swift側でのマウント情報記録
    public func recordFDDMount(_ url: URL, drive: Int, bookmarkData: Data? = nil) {
        releaseSecurityScope(forKey: "fdd\(drive)")
        mountedFDDFiles[drive] = url
        if let bookmarkData = bookmarkData {
            mountedFDDBookmarks[drive] = bookmarkData
        } else if let data = try? url.bookmarkData(options: .withSecurityScope, includingResourceValuesForKeys: nil, relativeTo: nil) {
            mountedFDDBookmarks[drive] = data
        }
        debugLog("Recorded FDD mount: drive \(drive) -> \(url.lastPathComponent)", category: .fileSystem)
    }
    
    public func recordHDDMount(_ url: URL, slot: Int, bookmarkData: Data? = nil) {
        releaseSecurityScope(forKey: "hdd\(slot)")
        if let bookmarkData = bookmarkData {
            mountedHDDBookmarks[slot] = bookmarkData
        } else if let data = try? url.bookmarkData(options: .withSecurityScope, includingResourceValuesForKeys: nil, relativeTo: nil) {
            mountedHDDBookmarks[slot] = data
        }
        debugLog("Recorded HDD mount: slot \(slot) -> \(url.lastPathComponent)", category: .fileSystem)
    }
    
    public func recordFDDEject(_ drive: Int) {
        releaseSecurityScope(forKey: "fdd\(drive)")
        mountedFDDFiles.removeValue(forKey: drive)
        mountedFDDBookmarks.removeValue(forKey: drive)
        debugLog("Recorded FDD eject: drive \(drive)", category: .fileSystem)
    }
    
    public func recordHDDEject(slot: Int) {
        releaseSecurityScope(forKey: "hdd\(slot)")
        mountedHDDBookmarks.removeValue(forKey: slot)
        debugLog("Recorded HDD eject: slot \(slot)", category: .fileSystem)
    }
    
    // 現在のマウント状態をキャプチャ
    public func createCurrentState() -> DiskMountState {
        var fddStates: [DiskMountState.FDDState] = []
        
        // FDD状態の取得
        for drive in 0..<2 {
            let isReady = X68000_IsFDDReady(drive)
            debugLog("createCurrentState: Drive \(drive) ready = \(isReady)", category: .fileSystem)
            
            if isReady != 0 {
                var url: URL?
                
                // まずC関数からファイル名を取得を試す
                if let filename = X68000_GetFDDFilename(drive) {
                    let path = String(cString: filename)
                    debugLog("createCurrentState: Drive \(drive) C path = '\(path)'", category: .fileSystem)
                    if !path.isEmpty && path != "/" && path.count > 1 {
                        url = URL(fileURLWithPath: path)
                    }
                }
                
                // C関数から取得できない場合はSwift側の記録を使用
                if url == nil, let swiftUrl = mountedFDDFiles[drive] {
                    url = swiftUrl
                    debugLog("createCurrentState: Drive \(drive) using Swift record = '\(swiftUrl.path)'", category: .fileSystem)
                }
                
                guard let finalUrl = url else {
                    debugLog("createCurrentState: Drive \(drive) - no valid path found", category: .fileSystem)
                    continue
                }
                
                if let attributes = try? FileManager.default.attributesOfItem(atPath: finalUrl.path),
                   let fileSize = attributes[.size] as? Int64,
                   let modDate = attributes[.modificationDate] as? Date {

                    let bookmarkData = (try? finalUrl.bookmarkData(
                        options: .withSecurityScope,
                        includingResourceValuesForKeys: nil,
                        relativeTo: nil
                    )) ?? mountedFDDBookmarks[drive]

                    let fddState = DiskMountState.FDDState(
                        drive: drive,
                        filePath: finalUrl.path,
                        fileName: finalUrl.lastPathComponent,
                        // Only the user's write-protect tab; a read-only image
                        // file is detected again when it is remounted.
                        isReadOnly: X68000_IsFDDWriteProtected(drive) != 0 && X68000_IsFDDImageReadOnly(drive) == 0,
                        fileSize: fileSize,
                        lastModified: modDate,
                        bookmarkData: bookmarkData
                    )
                    fddStates.append(fddState)
                    debugLog("createCurrentState: Added FDD state for drive \(drive): \(finalUrl.lastPathComponent)", category: .fileSystem)
                }
            }
        }
        
        // HDD状態の取得
        var mountedHDDPaths: [(slot: Int, path: String)] = []
        for slot in 0..<DiskMountState.usableHDDSlots {
            if X68000_IsHDDReady(slot) != 0, let filename = X68000_GetHDDFilename(slot) {
                mountedHDDPaths.append((slot, String(cString: filename)))
            }
        }
        for id in DiskMountState.scsiDataTargetIDs {
            if let path = DiskMountState.scsiImagePath(id: id) {
                mountedHDDPaths.append((DiskMountState.hddSlot(scsiID: id), path))
            }
        }
        var hddStates: [DiskMountState.HDDState] = []
        for (slot, path) in mountedHDDPaths {
            let url = URL(fileURLWithPath: path)

            if let attributes = try? FileManager.default.attributesOfItem(atPath: path),
               let fileSize = attributes[.size] as? Int64,
               let modDate = attributes[.modificationDate] as? Date {

                let bookmarkData = (try? url.bookmarkData(
                    options: .withSecurityScope,
                    includingResourceValuesForKeys: nil,
                    relativeTo: nil
                )) ?? mountedHDDBookmarks[slot]

                hddStates.append(DiskMountState.HDDState(
                    slot: slot,
                    filePath: path,
                    fileName: url.lastPathComponent,
                    fileSize: fileSize,
                    lastModified: modDate,
                    bookmarkData: bookmarkData,
                    isDirty: false, // TODO: HDDのdirty状態取得
                    isReadOnly: false // TODO: HDDの読み取り専用状態取得
                ))
            }
        }

        return DiskMountState(
            timestamp: Date(),
            fddStates: fddStates,
            hddStates: hddStates,
            sessionId: UUID(),
            storageBusMode: Int(X68000_GetStorageBusMode())
        )
    }
    
    // 状態復元の実装
    private func restoreState(_ state: DiskMountState) -> Bool {
        var successCount = 0
        var totalCount = 0
        
        infoLog("Restoring disk mount state from \(state.timestamp)", category: .fileSystem)
        
        // FDD状態の復元
        for fddState in state.fddStates {
            totalCount += 1
            if restoreFDDState(fddState) {
                successCount += 1
                // Arm reinsert protection for apps that auto-eject on startup
                DiskStateManager.shared.markFDDReinsertProtection(drive: fddState.drive, path: fddState.filePath)
            }
        }
        
        // HDD状態の復元。保存時のバスモードを復元してから HD0 を先に戻す。
        let hddStates = restorableHDDStates(state)
        let hasSavedSCSIDataTargets = hddStates.contains { DiskMountState.scsiDataTargetID(hddSlot: $0.slot) != nil }
        if !hddStates.isEmpty && (state.storageBusMode == 1 || (state.storageBusMode == nil && hasSavedSCSIDataTargets)) {
            X68000_SetStorageBusMode(1)
            #if os(macOS)
            UserDefaults.standard.set(1, forKey: "StorageBusMode")
            #endif
        }
        for hddState in hddStates {
            if !busAcceptsRestore(hddState) {
                continue
            }
            totalCount += 1
            if restoreHDDState(hddState, savedBusMode: state.storageBusMode, hasSavedSCSIDataTargets: hasSavedSCSIDataTargets) {
                successCount += 1
            }
        }
        
        let success = successCount > 0
        infoLog("State restore completed: \(successCount)/\(totalCount) drives restored", category: .fileSystem)
        
        if successCount < totalCount {
            showRestoreWarning(successCount: successCount, totalCount: totalCount)
        }
        
        // Notify that disk images have been loaded/restored
        if success {
            NotificationCenter.default.post(name: .diskImageLoaded, object: nil)
        }
        
        return success
    }

    private func restoreStateAsync(_ state: DiskMountState, completion: ((Bool) -> Void)? = nil) {
        var successCount = 0
        var totalCount = 0

        infoLog("Restoring disk mount state asynchronously from \(state.timestamp)", category: .fileSystem)

        for fddState in state.fddStates {
            totalCount += 1
            if restoreFDDState(fddState) {
                successCount += 1
                DiskStateManager.shared.markFDDReinsertProtection(drive: fddState.drive, path: fddState.filePath)
            }
        }

        let hddStates = restorableHDDStates(state)
        if hddStates.isEmpty {
            let success = finalizeRestoreState(successCount: successCount, totalCount: totalCount)
            completion?(success)
            return
        }

        let hasSavedSCSIDataTargets = hddStates.contains { DiskMountState.scsiDataTargetID(hddSlot: $0.slot) != nil }
        if state.storageBusMode == 1 || (state.storageBusMode == nil && hasSavedSCSIDataTargets) {
            X68000_SetStorageBusMode(1)
            #if os(macOS)
            UserDefaults.standard.set(1, forKey: "StorageBusMode")
            #endif
        }

        let fddSuccessCount = successCount
        let savedBusMode = state.storageBusMode
        let startBusGeneration = GameScene.storageBusTransitionGeneration
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            guard let self = self else {
                DispatchQueue.main.async {
                    completion?(fddSuccessCount > 0)
                }
                return
            }

            var finalSuccessCount = fddSuccessCount
            var finalTotalCount = totalCount
            var cancelledByBusSwitch = false

            // Stage one image at a time on this worker queue (HD0 first) so
            // large restores never block the main queue or retain a full second
            // set of images in memory.
            for hddState in hddStates {
                var shouldContinue = true
                var shouldSkip = false
                DispatchQueue.main.sync {
                    if GameScene.storageBusTransitionGeneration != startBusGeneration {
                        cancelledByBusSwitch = true
                        shouldContinue = false
                    } else if !self.busAcceptsRestore(hddState) {
                        shouldSkip = true
                    }
                }
                if !shouldContinue { break }
                if shouldSkip { continue }

                guard let prepared = self.prepareHDDRestore(hddState) else {
                    finalTotalCount += 1
                    continue
                }

                let staged = self.stageHDDRestore(prepared)
                DispatchQueue.main.sync {
                    guard GameScene.storageBusTransitionGeneration == startBusGeneration else {
                        if let staged = staged {
                            X68000_FreeHDDStagingBuffer(staged.buffer)
                        }
                        prepared.securityScopedURL?.stopAccessingSecurityScopedResource()
                        cancelledByBusSwitch = true
                        shouldContinue = false
                        return
                    }
                    if !self.busAcceptsRestore(hddState) {
                        if let staged = staged {
                            X68000_FreeHDDStagingBuffer(staged.buffer)
                        }
                        prepared.securityScopedURL?.stopAccessingSecurityScopedResource()
                        return
                    }
                    finalTotalCount += 1
                    if let staged = staged,
                       self.commitStagedHDDRestore(staged,
                                                   hddState: hddState,
                                                   savedBusMode: savedBusMode,
                                                   hasSavedSCSIDataTargets: hasSavedSCSIDataTargets) {
                        finalSuccessCount += 1
                    } else if staged == nil {
                        prepared.securityScopedURL?.stopAccessingSecurityScopedResource()
                    }
                }
                if !shouldContinue { break }
            }

            DispatchQueue.main.async {
                if cancelledByBusSwitch {
                    infoLog("Session HDD restore cancelled after storage bus change", category: .fileSystem)
                    completion?(finalSuccessCount > 0)
                    return
                }
                let success = self.finalizeRestoreState(successCount: finalSuccessCount, totalCount: finalTotalCount)
                completion?(success)
            }
        }
    }

    private func restorableHDDStates(_ state: DiskMountState) -> [DiskMountState.HDDState] {
        return state.hddStates
            .filter {
                ($0.slot >= 0 && $0.slot < DiskMountState.usableHDDSlots) ||
                DiskMountState.scsiDataTargetID(hddSlot: $0.slot) != nil
            }
            .sorted { $0.slot < $1.slot }
    }

    /// Only HD0 can switch the bus mode (an .hds image is SCSI), so it is
    /// restored first. HD1-HD14 exist only on the SASI bus and SCSI IDs 1-6
    /// only on the SCSI image bus.
    private func busAcceptsRestore(_ hddState: DiskMountState.HDDState) -> Bool {
        if hddState.slot == 0 {
            return true
        }
        if DiskMountState.scsiDataTargetID(hddSlot: hddState.slot) != nil {
            return X68000_GetStorageBusMode() == 1
        }
        return X68000_GetStorageBusMode() == 0
    }
    
    // FDD状態の復元
    private func restoreFDDState(_ fddState: DiskMountState.FDDState) -> Bool {
        // Resolve the bookmark first: in the sandbox the saved path is not
        // even visible (fileExists returns false) until access is granted.
        let (restoreURL, securityScopedURL) = resolveSecurityScopedURL(
            fddState.bookmarkData, fallbackPath: fddState.filePath, label: "FDD drive \(fddState.drive)")
        var keepAccess = false
        defer {
            if !keepAccess { securityScopedURL?.stopAccessingSecurityScopedResource() }
        }

        // ファイル整合性検証
        guard validateFileIntegrity(url: restoreURL, expectedSize: fddState.fileSize, expectedModDate: fddState.lastModified) else {
            warningLog("FDD file validation failed for drive \(fddState.drive): \(fddState.fileName)", category: .fileSystem)
            return false
        }

        do {
            let fileSize = try X68Security.validatedDiskImageSize(restoreURL, maximumSize: 2 * 1024 * 1024)
            guard let buffer = X68000_GetDiskImageBufferPointer(fddState.drive, Int(fileSize)) else {
                errorLog("Failed to get FDD buffer pointer for restore: drive \(fddState.drive)", category: .fileSystem)
                return false
            }

            try X68Security.streamFileContents(restoreURL, to: buffer, expectedSize: fileSize, chunkSize: 256 * 1024)
        } catch {
            errorLog("Failed to stream FDD file for restore: \(error)", category: .fileSystem)
            return false
        }

        // ディスクイメージをロード
        X68000_LoadFDD(fddState.drive, restoreURL.path)
        if fddState.isReadOnly {
            X68000_SetFDDWriteProtect(fddState.drive, 1)
        }
        mountedFDDFiles[fddState.drive] = restoreURL
        // Re-create the bookmark while access is active so a stale one is
        // refreshed on the next save.
        if let bookmarkData = (try? restoreURL.bookmarkData(options: .withSecurityScope, includingResourceValuesForKeys: nil, relativeTo: nil)) ?? fddState.bookmarkData {
            mountedFDDBookmarks[fddState.drive] = bookmarkData
        }
        // Keep access while the disk is mounted: the core writes the image
        // back by path, and later state saves need to stat it.
        if let scoped = securityScopedURL {
            keepAccess = true
            holdSecurityScope(scoped, forKey: "fdd\(fddState.drive)")
        }
        infoLog("Restored FDD drive \(fddState.drive): \(fddState.fileName)", category: .fileSystem)
        return true
    }
    
    private struct StagedHDDRestore {
        let prepared: PreparedHDDRestore
        let buffer: UnsafeMutablePointer<UInt8>
        let identity: (dev: UInt64, ino: UInt64)?
    }

    // HDD状態の復元（同期）
    private func restoreHDDState(_ hddState: DiskMountState.HDDState,
                                 savedBusMode: Int? = nil,
                                 hasSavedSCSIDataTargets: Bool = false) -> Bool {
        guard let prepared = prepareHDDRestore(hddState) else {
            return false
        }
        guard let staged = stageHDDRestore(prepared) else {
            prepared.securityScopedURL?.stopAccessingSecurityScopedResource()
            return false
        }
        return commitStagedHDDRestore(staged,
                                      hddState: hddState,
                                      savedBusMode: savedBusMode,
                                      hasSavedSCSIDataTargets: hasSavedSCSIDataTargets)
    }

    private func stageHDDRestore(_ prepared: PreparedHDDRestore) -> StagedHDDRestore? {
        guard let buffer = X68000_AllocHDDStagingBuffer(Int(prepared.fileSize)) else {
            errorLog("Failed to allocate HDD staging buffer for restore", category: .fileSystem)
            return nil
        }
        do {
            let identity = try X68Security.streamFileContents(prepared.fileURL, to: buffer, expectedSize: prepared.fileSize)
            return StagedHDDRestore(prepared: prepared, buffer: buffer, identity: identity)
        } catch {
            X68000_FreeHDDStagingBuffer(buffer)
            errorLog("Failed to stream HDD file for restore: \(error)", category: .fileSystem)
            return nil
        }
    }

    private func prepareHDDRestore(_ hddState: DiskMountState.HDDState) -> PreparedHDDRestore? {
        let (restoreURL, securityScopedURL) = resolveSecurityScopedURL(
            hddState.bookmarkData, fallbackPath: hddState.filePath, label: "HDD")

        guard validateFileIntegrity(url: restoreURL, expectedSize: hddState.fileSize, expectedModDate: hddState.lastModified) else {
            warningLog("HDD file validation failed: \(hddState.fileName)", category: .fileSystem)
            securityScopedURL?.stopAccessingSecurityScopedResource()
            return nil
        }

        do {
            let fileSize = try X68Security.validatedDiskImageSize(restoreURL)
            return PreparedHDDRestore(
                filePath: restoreURL.path,
                fileName: hddState.fileName,
                fileURL: restoreURL,
                fileSize: fileSize,
                securityScopedURL: securityScopedURL
            )
        } catch {
            securityScopedURL?.stopAccessingSecurityScopedResource()
            errorLog("Failed to prepare HDD file for restore: \(error)", category: .fileSystem)
            return nil
        }
    }

    private func commitStagedHDDRestore(_ staged: StagedHDDRestore,
                                        hddState: DiskMountState.HDDState,
                                        savedBusMode: Int?,
                                        hasSavedSCSIDataTargets: Bool) -> Bool {
        let prepared = staged.prepared
        guard commitStagedHDDImage(staged,
                                   hddState: hddState,
                                   savedBusMode: savedBusMode,
                                   hasSavedSCSIDataTargets: hasSavedSCSIDataTargets) else {
            prepared.securityScopedURL?.stopAccessingSecurityScopedResource()
            return false
        }
        // As for floppies: the core writes the image back by path, and later
        // state saves can only bookmark the file while access is held.
        mountedHDDBookmarks[hddState.slot] = (try? prepared.fileURL.bookmarkData(
            options: .withSecurityScope, includingResourceValuesForKeys: nil, relativeTo: nil)) ?? hddState.bookmarkData
        if let scoped = prepared.securityScopedURL {
            holdSecurityScope(scoped, forKey: "hdd\(hddState.slot)")
        }
        return true
    }

    private func commitStagedHDDImage(_ staged: StagedHDDRestore,
                                      hddState: DiskMountState.HDDState,
                                      savedBusMode: Int?,
                                      hasSavedSCSIDataTargets: Bool) -> Bool {
        let prepared = staged.prepared
        let owningSlot = X68000_HDDFindOwningSlot(hddState.slot, prepared.filePath)
        if owningSlot >= 0 {
            X68000_FreeHDDStagingBuffer(staged.buffer)
            warningLog("Refusing duplicate HDD restore for HD\(hddState.slot): \(prepared.filePath) is already mounted in HD\(owningSlot)", category: .fileSystem)
            return false
        }

        let extname = URL(fileURLWithPath: prepared.filePath).pathExtension.lowercased()

        let committed = X68000_CommitHDDImage(
            hddState.slot,
            staged.buffer,
            Int(prepared.fileSize),
            prepared.filePath,
            staged.identity != nil ? 1 : 0,
            staged.identity?.dev ?? 0,
            staged.identity?.ino ?? 0
        ) != 0
        guard committed else {
            X68000_FreeHDDStagingBuffer(staged.buffer)
            warningLog("Core refused HDD restore commit for HD\(hddState.slot): \(prepared.fileName)", category: .fileSystem)
            return false
        }

        if let id = DiskMountState.scsiDataTargetID(hddSlot: hddState.slot) {
            guard X68000_SCSI_Mount(0, Int32(id), prepared.filePath, 0) != 0 else {
                _ = X68000_SCSI_EjectDiscard(0, Int32(id))
                warningLog("Failed to restore SCSI ID \(id): \(prepared.fileName)", category: .fileSystem)
                return false
            }
            infoLog("Restored SCSI ID \(id): \(prepared.fileName) (\(prepared.fileSize) bytes)", category: .fileSystem)
            return true
        }

        if hddState.slot != 0 {
            infoLog("Restored HDD\(hddState.slot): \(prepared.fileName) (\(prepared.fileSize) bytes)", category: .fileSystem)
            return true
        }

        let restoreAsSCSI: Bool
        if let savedBusMode = savedBusMode {
            restoreAsSCSI = (savedBusMode == 1)
        } else {
            restoreAsSCSI = (extname == "hds") || hasSavedSCSIDataTargets
        }

        if restoreAsSCSI {
            X68000_SetStorageBusMode(1)
            let mounted = X68000_SCSI_Mount(0, 0, prepared.filePath, 0) != 0
            if mounted {
                #if os(macOS)
                UserDefaults.standard.set(1, forKey: "StorageBusMode")
                UserDefaults.standard.set(true, forKey: "SCSI0Ready")
                UserDefaults.standard.set(prepared.filePath, forKey: "SCSI0Filename")
                #endif
                infoLog("Restored SCSI HDD: \(prepared.fileName) (\(prepared.fileSize) bytes)", category: .fileSystem)
                return true
            }

            warningLog("Failed to restore as SCSI HDD, falling back to SASI: \(prepared.fileName)", category: .fileSystem)
            X68000_SetStorageBusMode(0)
            #if os(macOS)
            UserDefaults.standard.set(0, forKey: "StorageBusMode")
            UserDefaults.standard.set(false, forKey: "SCSI0Ready")
            UserDefaults.standard.removeObject(forKey: "SCSI0Filename")
            #endif
        } else {
            X68000_SetStorageBusMode(0)
            #if os(macOS)
            UserDefaults.standard.set(0, forKey: "StorageBusMode")
            UserDefaults.standard.set(false, forKey: "SCSI0Ready")
            UserDefaults.standard.removeObject(forKey: "SCSI0Filename")
            #endif
        }

        infoLog("Restored HDD: \(prepared.fileName) (\(prepared.fileSize) bytes)", category: .fileSystem)
        return true
    }

    @discardableResult
    private func finalizeRestoreState(successCount: Int, totalCount: Int) -> Bool {
        let success = successCount > 0
        infoLog("State restore completed: \(successCount)/\(totalCount) drives restored", category: .fileSystem)

        if successCount < totalCount {
            showRestoreWarning(successCount: successCount, totalCount: totalCount)
        }

        if success {
            NotificationCenter.default.post(name: .diskImageLoaded, object: nil)
        }

        return success
    }
    
    // ファイル整合性検証
    private func validateFileIntegrity(url: URL, expectedSize: Int64, expectedModDate: Date) -> Bool {
        guard FileManager.default.fileExists(atPath: url.path) else {
            warningLog("File not found: \(url.path)", category: .fileSystem)
            return false
        }
        
        do {
            let attributes = try FileManager.default.attributesOfItem(atPath: url.path)
            
            if let currentSize = attributes[.size] as? Int64,
               currentSize != expectedSize {
                warningLog("File size mismatch for \(url.lastPathComponent): expected \(expectedSize), got \(currentSize)", category: .fileSystem)
                return false
            }
            
            // Note: modification date check removed because HDD images are
            // saved on exit (X68000_SaveHDD), which updates the mod date.
            // The saved state's expected date is always stale.
            
            return true
        } catch {
            errorLog("Failed to get file attributes for \(url.path): \(error)", category: .fileSystem)
            return false
        }
    }
    
    // 復元警告の表示
    private func showRestoreWarning(successCount: Int, totalCount: Int) {
        DispatchQueue.main.async {
            // Alert表示の実装は後でAppDelegateで実装
            warningLog("Partial state restore: \(successCount)/\(totalCount) drives restored", category: .fileSystem)
        }
    }
}

class FileSystem {
    static let displayName = "MPX68K"
    static let documentsDirectoryName = "MPX68K"
    private static let legacyDocumentsDirectoryName = "X68000"

    weak var gameScene: GameScene?
    private var cgromLoadedFromUnifiedROM: Bool = false
    
    // Track currently loading disk pairs to prevent duplicate operations (static to work across instances)
    private static var currentlyLoadingPair: String?
    private static let loadingPairLock = NSLock()
    private let diskLoadQueue = DispatchQueue(
        label: "com.goroman.x68mac.disk-loading",
        qos: .userInitiated
    )
    
    // File search cache for performance optimization
    private static var fileSearchCache: [String: URL] = [:]
    private static var cacheTimestamp: Date = Date.distantPast
    private static let cacheValidityDuration: TimeInterval = 300 // 5 minutes
    private static let cacheAccessLock = NSLock()
    
    // MARK: - State Management Integration
    
    /// Save current disk mount state when disks are loaded/ejected
    func saveCurrentDiskState() {
        DiskStateManager.shared.saveCurrentState()
    }

    private func clearLegacyScsiRestoreDefaults() {
        #if os(macOS)
        let defaults = UserDefaults.standard
        defaults.set(0, forKey: "StorageBusMode")
        defaults.set(false, forKey: "SCSI0Ready")
        defaults.removeObject(forKey: "SCSI0Filename")
        #endif
    }

    private func finishBootStateRestore(_ restored: Bool) {
        // IMPORTANT: only reset if the user hasn't already manually mounted
        // a disk. If the user picked a disk via the initial boot prompt
        // while the async restore was still running, issuing a Reset here
        // would clobber the freshly-loaded buffer and break boot.
        let userMountedFDD0 = X68000_IsFDDReady(0) != 0
        let userMountedFDD1 = X68000_IsFDDReady(1) != 0
        let busMode = X68000_GetStorageBusMode()
        let scsiMounted = (busMode == 1 && X68000_SCSI_IsMounted(0, 0) != 0)
        let sasiMounted = (busMode == 0 && X68000_IsHDDReady(0) != 0)
        #if os(macOS)
        let scsiUMounted = (busMode == 2 && X68000_SCSIU_IsConnected() != 0)
        #else
        let scsiUMounted = false
        #endif

        if restored && (scsiMounted || sasiMounted || scsiUMounted) && !(userMountedFDD0 || userMountedFDD1) {
            infoLog("FileSystem: HDD ready after async restore (scsi=\(scsiMounted) sasi=\(sasiMounted) scsiU=\(scsiUMounted)), issuing post-restore reset", category: .fileSystem)
            X68000_Reset()
        } else if restored {
            infoLog("FileSystem: skipping post-restore reset (user already mounted media)", category: .fileSystem)
        }

        #if os(macOS)
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.3) {
            if let appDelegate = NSApplication.shared.delegate as? AppDelegate {
                appDelegate.updateMenusAfterStateRestore()
            }
            // Now that the async restore is done (success or fail), ask
            // GameViewController whether the boot-media prompt needs to
            // appear. It no-ops if a disk is already ready.
            GameViewController.shared?.promptForBootMediaIfNeeded()
        }
        #endif
    }
    
    /// Boot with state restore based on current auto-mount mode
    func bootWithStateRestore() {
        let autoMountMode = getAutoMountMode()
        debugLog("bootWithStateRestore: Current mode = \(autoMountMode)", category: .fileSystem)

        switch autoMountMode {
        case .disabled:
            infoLog("Auto-mount disabled", category: .fileSystem)
            // Still fire the finish path so the boot-media prompt appears.
            finishBootStateRestore(false)
            return

        case .manual:
            // 手動選択のため何もしない
            infoLog("Manual mode - no auto-mounting", category: .fileSystem)
            finishBootStateRestore(false)
            return

        case .lastSession:
            let savedState = DiskStateManager.shared.loadSavedState()
            if savedState?.hddState != nil {
                clearLegacyScsiRestoreDefaults()
            }
            DiskStateManager.shared.restoreLastStateAsync { restored in
                if !restored {
                    infoLog("State restore failed, falling back to directory scan", category: .fileSystem)
                    self.scanForNewFiles()
                }
                self.finishBootStateRestore(restored)
            }
            
        case .smartLoad:
            // 状態復元後、新規ファイルをスキャン
            let savedState = DiskStateManager.shared.loadSavedState()
            if savedState?.hddState != nil {
                clearLegacyScsiRestoreDefaults()
            }
            DiskStateManager.shared.restoreLastStateAsync { restored in
                self.scanForNewFiles()
                if !restored {
                    infoLog("No previous state found for smart load mode", category: .fileSystem)
                }
                self.finishBootStateRestore(restored)
            }
        }
    }

    func bootWithStateRestoreAsync(completion: ((Bool) -> Void)? = nil) {
        let autoMountMode = getAutoMountMode()
        debugLog("bootWithStateRestoreAsync: Current mode = \(autoMountMode)", category: .fileSystem)

        let finish: (Bool) -> Void = { restored in
            self.finishBootStateRestore(restored)
            completion?(restored)
        }

        switch autoMountMode {
        case .disabled:
            infoLog("Auto-mount disabled", category: .fileSystem)
            finish(false)

        case .manual:
            infoLog("Manual mode - no auto-mounting", category: .fileSystem)
            finish(false)

        case .lastSession:
            let savedState = DiskStateManager.shared.loadSavedState()
            if savedState?.hddState != nil {
                clearLegacyScsiRestoreDefaults()
            }
            DiskStateManager.shared.restoreLastStateAsync { restored in
                if !restored {
                    infoLog("State restore failed, falling back to directory scan", category: .fileSystem)
                    self.scanForNewFiles()
                }
                finish(restored)
            }

        case .smartLoad:
            let savedState = DiskStateManager.shared.loadSavedState()
            if savedState?.hddState != nil {
                clearLegacyScsiRestoreDefaults()
            }
            DiskStateManager.shared.restoreLastStateAsync { restored in
                self.scanForNewFiles()
                if !restored {
                    infoLog("No previous state found for smart load mode", category: .fileSystem)
                }
                finish(restored)
            }
        }
    }
    
    /// Get current auto-mount mode from UserDefaults
    private func getAutoMountMode() -> AutoMountMode {
        let modeString = UserDefaults.standard.string(forKey: "AutoMountMode_v1") ?? AutoMountMode.smartLoad.rawValue
        return AutoMountMode(rawValue: modeString) ?? .smartLoad
    }
    
    /// Scan for new files not currently mounted (for hybrid mode)
    private func scanForNewFiles() {
        guard let documentsURL = getDocumentsPath("") else { return }
        
        let currentlyMounted = getCurrentlyMountedFiles()
        scanDiskImagesEfficientlyFiltered(in: documentsURL, currentlyMounted: currentlyMounted)
    }
    
    /// Scan disk images with filter for already mounted files
    private func scanDiskImagesEfficientlyFiltered(in directory: URL, currentlyMounted: Set<String>) {
        debugLog("Starting filtered disk image scan in: \(directory.path)", category: .fileSystem)
        
        // Define valid disk extensions as Set for O(1) lookup performance
        let validDiskExtensions: Set<String> = ["dim", "xdf", "2hd", "d88", "hdm", "hdf"]
        
        // Request only the resource values we need to minimize I/O
        let resourceKeys: [URLResourceKey] = [.nameKey, .isRegularFileKey, .fileResourceTypeKey]
        
        // Use DirectoryEnumerator for stream processing instead of loading entire directory
        guard let enumerator = FileManager.default.enumerator(
            at: directory,
            includingPropertiesForKeys: resourceKeys,
            options: [.skipsHiddenFiles, .skipsPackageDescendants],
            errorHandler: { url, error in
                warningLog("Error accessing file during filtered scan: \(url.path) - \(error.localizedDescription)", category: .fileSystem)
                return true // Continue enumeration
            }
        ) else {
            warningLog("Failed to create directory enumerator for: \(directory.path)", category: .fileSystem)
            return
        }
        
        var scannedCount = 0
        var foundCount = 0
        
        // Stream process files using the enumerator
        for case let fileURL as URL in enumerator {
            scannedCount += 1
            
            // Skip if already mounted
            if currentlyMounted.contains(fileURL.path) {
                debugLog("Skipping already mounted file: \(fileURL.lastPathComponent)", category: .fileSystem)
                continue
            }
            
            do {
                // Efficiently get resource values in a single call
                let resourceValues = try fileURL.resourceValues(forKeys: Set(resourceKeys))
                
                // Skip non-regular files (directories, symlinks, etc.)
                guard resourceValues.isRegularFile == true else { continue }
                
                // Check file extension efficiently using file URL
                let pathExtension = fileURL.pathExtension.lowercased()
                
                if validDiskExtensions.contains(pathExtension) {
                    foundCount += 1
                    debugLog("Found new disk image: \(fileURL.lastPathComponent)", category: .fileSystem)

                    // In smart load mode, only log found files without auto-loading
                    // Files will be loaded when user explicitly selects them
                }
            } catch {
                // Handle individual file access errors without stopping the scan
                warningLog("Failed to get resource values for file: \(fileURL.path) - \(error.localizedDescription)", category: .fileSystem)
                continue
            }
        }
        
        infoLog("Filtered disk scan completed: \(foundCount) new disk images found out of \(scannedCount) files scanned", category: .fileSystem)
    }
    
    /// Get set of currently mounted file paths
    private func getCurrentlyMountedFiles() -> Set<String> {
        var mountedFiles = Set<String>()
        
        // FDD
        for drive in 0..<2 {
            if X68000_IsFDDReady(drive) != 0,
               let filename = X68000_GetFDDFilename(drive) {
                mountedFiles.insert(String(cString: filename))
            }
        }
        
        // HDD
        for slot in 0..<DiskMountState.usableHDDSlots {
            if X68000_IsHDDReady(slot) != 0,
               let filename = X68000_GetHDDFilename(slot) {
                mountedFiles.insert(String(cString: filename))
            }
        }
        for id in DiskMountState.scsiDataTargetIDs {
            if let path = DiskMountState.scsiImagePath(id: id) {
                mountedFiles.insert(path)
            }
        }
        
        return mountedFiles
    }
    
    init() {
#if false
        let documentsPath = NSSearchPathForDirectoriesInDomains(.documentDirectory, .userDomainMask, true)[0]
        //      let documentsPath = NSHomeDirectory() + "/Documents"
        let libraryPath = NSHomeDirectory() + "/Library"
        let applicationSupportPath = NSHomeDirectory() + "/Library/Application Support"
        let cachesPath = NSHomeDirectory() + "/Library/Caches"
        //        let tmpDirectory = NSHomeDirectory() + "/tmp"
        let tmpDirectory = NSTemporaryDirectory()
#endif
        
        createDocumentsFolder()
    }
    
    func createDocumentsFolder() {
        guard let url = try? FileManager.default.url(for: .documentDirectory, in: .userDomainMask, appropriateFor: nil, create: true) else {
            errorLog("Failed to get documents directory URL", category: .fileSystem)
            return
        }
        let path = url.appendingPathComponent(FileSystem.documentsDirectoryName)
        do {
            try FileManager.default.createDirectory(at: path, withIntermediateDirectories: true, attributes: nil)
        } catch let error as NSError {
            errorLog("Error creating directory", error: error, category: .fileSystem)
        }

#if true
        guard let fileURL = getDocumentsPath("README.txt") else {
            errorLog("Failed to get README.txt path", category: .fileSystem)
            return
        }
        let todayText = "MPX68K is ready. Put CGROM.DAT, IPLROM.DAT, and disk images here.\nSRAM.DAT (save data) is also saved in this directory."
        if ( FileManager.default.fileExists( atPath: fileURL.path ) == true ) {
        } else {
            do {
                try todayText.write(to: fileURL, atomically: true, encoding: .utf8)
            }
            catch {
                errorLog("Write error", category: .fileSystem)
            }
        }
#endif
    }
    
    func getDocumentsPath(_ filename: String )->URL? {
        let containerURL = try? FileManager.default.url(for: .documentDirectory, in: .userDomainMask, appropriateFor: nil, create: true)
        
        let documentsURL = containerURL?.appendingPathComponent(FileSystem.documentsDirectoryName)
        let url = documentsURL?.appendingPathComponent(filename)
        return url
    }
    
    // Optimized file search with caching and enumeration
    func findFileInDocuments(_ filename: String) -> URL? {
        // Check cache first
        if let cachedResult = getCachedFileLocation(filename) {
            return cachedResult
        }
        
        // Perform enumeration-based search
        return searchFileWithEnumeration(filename)
    }
    
    /// Check if file location is cached and still valid
    private func getCachedFileLocation(_ filename: String) -> URL? {
        return FileSystem.cacheAccessLock.withLock {
            let now = Date()
            let cacheAge = now.timeIntervalSince(FileSystem.cacheTimestamp)
            
            // Check if cache is still valid
            if cacheAge < FileSystem.cacheValidityDuration,
               let cachedURL = FileSystem.fileSearchCache[filename] {
                
                // Verify cached file still exists and is accessible
                if FileManager.default.isReadableFile(atPath: cachedURL.path) {
                    debugLog("Cache hit for \(filename): \(cachedURL.path)", category: .fileSystem)
                    return cachedURL
                } else {
                    // Remove stale entry
                    FileSystem.fileSearchCache.removeValue(forKey: filename)
                }
            }
            
            return nil
        }
    }
    
    /// Perform optimized file search using directory enumeration
    private func searchFileWithEnumeration(_ filename: String) -> URL? {
        guard let containerURL = try? FileManager.default.url(for: .documentDirectory, in: .userDomainMask, appropriateFor: nil, create: false) else { 
            return nil 
        }
        
        // Get search directories in priority order
        let searchDirectories = getSearchDirectories(containerURL: containerURL)
        
        for searchDir in searchDirectories {
            if let foundURL = searchInDirectory(searchDir, filename: filename) {
                // Cache successful result
                cacheFileLocation(filename, url: foundURL)
                infoLog("Found \(filename) at: \(foundURL.path)", category: .fileSystem)
                return foundURL
            }
        }
        
        debugLog("File \(filename) not found in any search directory", category: .fileSystem)
        return nil
    }
    
    /// Get prioritized list of search directories
    private func getSearchDirectories(containerURL: URL) -> [URL] {
        var directories: [URL] = []
        
        // Priority search directories
        let priorityDirs = [
            containerURL.appendingPathComponent(FileSystem.documentsDirectoryName),
            containerURL.appendingPathComponent(FileSystem.legacyDocumentsDirectoryName),
            containerURL.appendingPathComponent("Documents"), // Legacy compatibility
            containerURL.appendingPathComponent("Inbox"),
            containerURL, // Direct in documents root
            containerURL.appendingPathComponent("Data").appendingPathComponent("Documents").appendingPathComponent(FileSystem.documentsDirectoryName),
            containerURL.appendingPathComponent("Data").appendingPathComponent("Documents").appendingPathComponent(FileSystem.legacyDocumentsDirectoryName)
        ]
        
        // Add existing directories only
        for dir in priorityDirs {
            var isDirectory: ObjCBool = false
            if FileManager.default.fileExists(atPath: dir.path, isDirectory: &isDirectory) && isDirectory.boolValue {
                directories.append(dir)
            }
        }
        
        // Add user Documents directory if accessible
        if let userHome = FileManager.default.urls(for: .userDirectory, in: .localDomainMask).first {
            let userDocuments = userHome.appendingPathComponent("Documents")
            for directoryName in [FileSystem.documentsDirectoryName, FileSystem.legacyDocumentsDirectoryName] {
                let userDocumentsDirectory = userDocuments.appendingPathComponent(directoryName)
                var isDirectory: ObjCBool = false
                if FileManager.default.fileExists(atPath: userDocumentsDirectory.path, isDirectory: &isDirectory) && isDirectory.boolValue {
                    directories.append(userDocumentsDirectory)
                }
            }
        }
        
        // Add common user Documents location
        let commonDocuments = URL(fileURLWithPath: NSHomeDirectory()).appendingPathComponent("Documents")
        for directoryName in [FileSystem.documentsDirectoryName, FileSystem.legacyDocumentsDirectoryName] {
            let commonUserDocs = commonDocuments.appendingPathComponent(directoryName)
            var isDirectory: ObjCBool = false
            if FileManager.default.fileExists(atPath: commonUserDocs.path, isDirectory: &isDirectory) && isDirectory.boolValue {
                directories.append(commonUserDocs)
            }
        }
        
        return directories
    }
    
    /// Search for file in specific directory using enumeration
    private func searchInDirectory(_ directory: URL, filename: String) -> URL? {
        let targetURL = directory.appendingPathComponent(filename)
        
        // Direct file check first (most common case)
        if FileManager.default.isReadableFile(atPath: targetURL.path) {
            return targetURL
        }
        
        // Case-insensitive search using enumeration for more thorough search
        let resourceKeys: [URLResourceKey] = [.nameKey, .isRegularFileKey]
        
        guard let enumerator = FileManager.default.enumerator(
            at: directory,
            includingPropertiesForKeys: resourceKeys,
            options: [.skipsHiddenFiles, .skipsSubdirectoryDescendants], // Single level only for performance
            errorHandler: { _, _ in true } // Continue on errors
        ) else {
            return nil
        }
        
        let lowercaseTarget = filename.lowercased()
        
        for case let fileURL as URL in enumerator {
            do {
                let resourceValues = try fileURL.resourceValues(forKeys: Set(resourceKeys))
                
                // Only check regular files
                guard resourceValues.isRegularFile == true,
                      let fileName = resourceValues.name else { continue }
                
                // Case-insensitive comparison for flexibility
                if fileName.lowercased() == lowercaseTarget {
                    if FileManager.default.isReadableFile(atPath: fileURL.path) {
                        debugLog("Found \(filename) via enumeration: \(fileURL.path)", category: .fileSystem)
                        return fileURL
                    }
                }
            } catch {
                continue // Skip files with errors
            }
        }
        
        return nil
    }
    
    /// Cache successful file location
    private func cacheFileLocation(_ filename: String, url: URL) {
        FileSystem.cacheAccessLock.withLock {
            FileSystem.fileSearchCache[filename] = url
            FileSystem.cacheTimestamp = Date()
            debugLog("Cached location for \(filename): \(url.path)", category: .fileSystem)
        }
    }
    
    /// Clear file search cache (useful for testing or when file system changes are detected)
    static func clearFileSearchCache() {
        cacheAccessLock.withLock {
            fileSearchCache.removeAll()
            cacheTimestamp = Date.distantPast
            debugLog("File search cache cleared", category: .fileSystem)
        }
    }
    
    
    func clearAllDiskImages() {
        infoLog("==== Clear All Disk Images ====", category: .fileSystem)
        
        // Eject all FDD drives (typically 0 and 1)
        for drive in 0...1 {
            X68000_EjectFDD(drive)
            DiskStateManager.shared.recordFDDEject(drive)
            debugLog("Ejected FDD drive \(drive)", category: .fileSystem)
        }
        
        // Eject HDD if mounted (save pending writes first; keep mounted on save failure)
        var failedDrives: [String] = []
        for slot in 0..<DiskMountState.usableHDDSlots where X68000_IsHDDReady(slot) != 0 {
            infoLog("HDD\(slot) mounted, saving before eject...", category: .fileSystem)
            guard X68000_SaveHDDSlot(slot) != 0 else {
                errorLog("Failed to save HDD\(slot) during clearAllDiskImages; keeping mounted", category: .fileSystem)
                failedDrives.append("HD\(slot)")
                continue
            }
            if slot == 0 && X68000_SCSI_IsMounted(0, 0) != 0 {
                guard X68000_SCSI_Eject(0, 0) != 0 else {
                    errorLog("Failed to eject SCSI ID 0 during clearAllDiskImages; keeping mounted", category: .fileSystem)
                    failedDrives.append("SCSI ID 0")
                    continue
                }
            } else {
                X68000_EjectHDD(slot)
            }
            DiskStateManager.shared.recordHDDEject(slot: slot)
        }
        for id in DiskMountState.scsiDataTargetIDs where X68000_SCSI_IsMounted(0, Int32(id)) != 0 {
            let slot = DiskMountState.hddSlot(scsiID: id)
            infoLog("SCSI ID \(id) mounted, saving before eject...", category: .fileSystem)
            guard X68000_SaveHDDSlot(slot) != 0,
                  X68000_SCSI_Eject(0, Int32(id)) != 0 else {
                errorLog("Failed to save/eject SCSI ID \(id) during clearAllDiskImages; keeping mounted", category: .fileSystem)
                failedDrives.append("SCSI ID \(id)")
                continue
            }
            DiskStateManager.shared.recordHDDEject(slot: slot)
        }
        
        // Save current state after clearing all disks
        saveCurrentDiskState()
        
        if failedDrives.isEmpty {
            infoLog("All disk images cleared successfully", category: .fileSystem)
        } else {
            warningLog("Partially cleared disk images; kept mounted after save/eject failure: \(failedDrives.joined(separator: ", "))", category: .fileSystem)
        }
    }
    
    /// Efficiently scan directory for disk images using FileManager enumerator and URLResourceValues
    private func scanDiskImagesEfficiently(in directory: URL) {
        debugLog("Starting efficient disk image scan in: \(directory.path)", category: .fileSystem)
        
        // Define valid disk extensions as Set for O(1) lookup performance
        let validDiskExtensions: Set<String> = ["dim", "xdf", "2hd", "d88", "hdm", "hdf"]
        
        // Request only the resource values we need to minimize I/O
        let resourceKeys: [URLResourceKey] = [.nameKey, .isRegularFileKey, .fileResourceTypeKey]
        
        // Use DirectoryEnumerator for stream processing instead of loading entire directory
        guard let enumerator = FileManager.default.enumerator(
            at: directory,
            includingPropertiesForKeys: resourceKeys,
            options: [.skipsHiddenFiles, .skipsPackageDescendants],
            errorHandler: { url, error in
                warningLog("Error accessing file during scan: \(url.path) - \(error.localizedDescription)", category: .fileSystem)
                return true // Continue enumeration
            }
        ) else {
            warningLog("Failed to create directory enumerator for: \(directory.path)", category: .fileSystem)
            return
        }
        
        var scannedCount = 0
        var foundCount = 0
        
        // Stream process files using the enumerator
        for case let fileURL as URL in enumerator {
            scannedCount += 1
            
            do {
                // Efficiently get resource values in a single call
                let resourceValues = try fileURL.resourceValues(forKeys: Set(resourceKeys))
                
                // Skip non-regular files (directories, symlinks, etc.)
                guard resourceValues.isRegularFile == true else { continue }
                
                // Check file extension efficiently using file URL
                let pathExtension = fileURL.pathExtension.lowercased()
                
                if validDiskExtensions.contains(pathExtension) {
                    foundCount += 1
                    debugLog("Found disk image: \(fileURL.lastPathComponent)", category: .fileSystem)

                    // Security: Validate file paths and types
                    if isValidDiskImageFile(fileURL) {
                        loadDiskImage(fileURL)
                    }
                }
            } catch {
                // Handle individual file access errors without stopping the scan
                warningLog("Failed to get resource values for file: \(fileURL.path) - \(error.localizedDescription)", category: .fileSystem)
                continue
            }
        }
        
        infoLog("Disk scan completed: \(foundCount) disk images found out of \(scannedCount) files scanned", category: .fileSystem)
    }
    
    
    
    // Security: Validate disk image files
    // No path allow-list here: under App Sandbox .documentDirectory and
    // .downloadsDirectory resolve inside the container, so a list rejects every
    // file the user picks from the Desktop or the real ~/Documents. The sandbox
    // already decides what can be read.
    private func isValidDiskImageFile(_ url: URL) -> Bool {
        guard FileManager.default.fileExists(atPath: url.path) else {
            debugLog("File does not exist: \(url.lastPathComponent)", category: .fileSystem)
            return false
        }
        let validExtensions = ["dim", "xdf", "2hd", "d88", "hdm", "hdf"]
        let ext = url.pathExtension.lowercased()
        guard validExtensions.contains(ext) else {
            debugLog("Invalid file extension: \(ext)", category: .fileSystem)
            return false
        }
        return true
    }
    
    /// Tells the user that a disk image could not be loaded, instead of
    /// returning to the main window as if nothing had been asked for.
    func reportDiskLoadFailure(url: URL, reason: String) {
        errorLog("Disk image load failed (\(url.lastPathComponent)): \(reason)", category: .fileSystem)
#if os(macOS)
        DispatchQueue.main.async {
            let alert = NSAlert()
            alert.messageText = "“\(url.lastPathComponent)” を開けませんでした"
            alert.informativeText = reason
            alert.alertStyle = .warning
            alert.addButton(withTitle: "OK")
            if let window = NSApplication.shared.mainWindow ?? NSApplication.shared.keyWindow {
                alert.beginSheetModal(for: window) { _ in }
            } else {
                alert.runModal()
            }
        }
#endif
    }
    
    func loadAsynchronously(_ url: URL?) -> Void {
        guard let url = url else { 
            errorLog("loadAsynchronously called with nil URL", category: .fileSystem)
            return 
        }
        
        debugLog("loadAsynchronously called with: \(url.lastPathComponent)", category: .fileSystem)
        debugLog("Loading file: \(url.path)", category: .fileSystem)
        
        diskLoadQueue.async { [weak self] in
            self?.handleiCloudFileLoading(url: url)
        }
    }
    
    /// Downloads an iCloud Drive file that is only a placeholder and waits up to
    /// 30 seconds for it. Returns nil when the file can be read, otherwise the
    /// reason to show the user. Files outside iCloud Drive return nil at once.
    static func downloadUbiquitousItemIfNeeded(_ url: URL) -> String? {
        guard url.path.contains("/Mobile Documents/") || url.path.contains("com~apple~CloudDocs") else {
            return nil
        }
        if FileManager.default.fileExists(atPath: url.path) {
            infoLog("iCloud file already exists locally", category: .fileSystem)
            return nil
        }
        do {
            try FileManager.default.startDownloadingUbiquitousItem(at: url)
            infoLog("Download request sent to iCloud", category: .fileSystem)
        } catch {
            errorLog("Error downloading iCloud file", error: error, category: .fileSystem)
            return FileManager.default.fileExists(atPath: url.path) ? nil : "iCloud からファイルをダウンロードできませんでした。"
        }
        let startTime = Date()
        while Date().timeIntervalSince(startTime) < 30.0 {
            if let status = try? url.resourceValues(forKeys: [.ubiquitousItemDownloadingStatusKey]).ubiquitousItemDownloadingStatus,
               status == .current {
                infoLog("iCloud file download completed", category: .fileSystem)
                return nil
            }
            if FileManager.default.fileExists(atPath: url.path) {
                return nil
            }
            Thread.sleep(forTimeInterval: 1.0)
        }
        warningLog("Timeout waiting for iCloud download", category: .fileSystem)
        return "iCloud からのダウンロードが 30 秒以内に終わりませんでした。ダウンロードが終わってからもう一度開いてください。"
    }

    private func handleiCloudFileLoading(url: URL) {
        debugLog("handleiCloudFileLoading called with: \(url.lastPathComponent)", category: .fileSystem)
        // false also means "not a security-scoped URL" (a file opened from Finder
        // or dropped on the window), which the app can still read; a file that
        // really cannot be read fails in performFileLoad and is reported there.
        let didStartAccess = url.startAccessingSecurityScopedResource()
        // Set once performFileLoad has taken over the access (it keeps it while
        // the disk is mounted).
        var accessHandedOver = false
        
        defer {
            if didStartAccess && !accessHandedOver {
                url.stopAccessingSecurityScopedResource()
            }
            // Clean up loading state after security scope is released
            if let gameScene = self.gameScene {
                DispatchQueue.main.async {
                    gameScene.clearLoadingFile(url)
                }
            }
        }
        
        if let reason = FileSystem.downloadUbiquitousItemIfNeeded(url) {
            reportDiskLoadFailure(url: url, reason: reason)
            return
        }
        
        let validExtensions = ["dim", "xdf", "2hd", "d88", "hdm", "hdf"]
        let ext = url.pathExtension.lowercased()
        guard validExtensions.contains(ext) else {
            reportDiskLoadFailure(url: url, reason: "“.\(ext)” はフロッピーディスクイメージとして読み込めない形式です。")
            return
        }
        
        guard self.isValidDiskImageFile(url) else {
            reportDiskLoadFailure(url: url, reason: "ファイルが見つかりません。移動・名前の変更・削除が行われた可能性があります。")
            return
        }
        
        infoLog("Security: File validation passed for: \(url.lastPathComponent)", category: .fileSystem)
        
        // Read synchronously while the security scope is active.
        accessHandedOver = self.performFileLoad(url: url, securityScoped: didStartAccess)
    }
    
    /// Reads the image and mounts it on the main queue. Returns true when it
    /// took over a started security scope: the core reopens the image by path
    /// to write sectors back, so access is kept until the drive is ejected.
    private func performFileLoad(url: URL, securityScoped: Bool) -> Bool {
        do {
            let extname = url.pathExtension.removingPercentEncoding?.lowercased()
            let fileSize = try validatedDiskImageSize(for: url)
            let target: DiskImageBuffer = extname == "hdf" ? .hdd(slot: 0) : .fdd(inferredFDDDrive(for: url))
            try streamDiskImage(at: url, target: target, fileSize: fileSize)
            debugLog("size: \(fileSize)", category: .fileSystem)

            // UI updates need to be on main thread
            DispatchQueue.main.async {
                if extname == "hdf" {
                    let loaded = X68000_LoadHDD(0, url.path) != 0
                    if loaded {
                        DiskStateManager.shared.recordHDDMount(url, slot: 0)
                        if securityScoped {
                            DiskStateManager.shared.holdMountedHDDAccess(url, slot: 0)
                        }
                        infoLog("HDD loaded successfully - no automatic reset", category: .fileSystem)
                    } else {
                        if securityScoped { url.stopAccessingSecurityScopedResource() }
                        warningLog("HDD mount refused for \(url.lastPathComponent)", category: .fileSystem)
                    }
                } else {
                    let drive = self.inferredFDDDrive(for: url)
                    X68000_LoadFDD(drive, url.path)
                    if securityScoped {
                        DiskStateManager.shared.holdMountedFDDAccess(url, drive: drive)
                    }
                    infoLog("FDD loaded successfully (drive \(drive)) - no automatic reset", category: .fileSystem)
                }
            }
            return securityScoped
        } catch let error as NSError {
            errorLog("Error loading file data", error: error, category: .fileSystem)
            reportDiskLoadFailure(url: url, reason: error.localizedDescription)
            return false
        }
    }

    private func inferredFDDDrive(for url: URL) -> Int {
        if url.path.contains(" B.") || url.path.contains("_B.") {
            return 1
        }

        let filename = url.deletingPathExtension().lastPathComponent.lowercased()
        if filename.hasSuffix("b") || filename.hasSuffix(" b") || filename.hasSuffix("_b") {
            return 1
        }

        return 0
    }

    private func validatedDiskImageSize(for url: URL) throws -> Int64 {
        let ext = url.pathExtension.lowercased()
        let maximumSize: Int64
        if ["hdf", "hdm", "hds"].contains(ext) {
            maximumSize = X68Security.maxDiskImageSize
        } else {
            maximumSize = 2 * 1024 * 1024
        }
        return try X68Security.validatedDiskImageSize(url, maximumSize: maximumSize)
    }

    private func streamDiskImage(at url: URL,
                                 target: DiskImageBuffer,
                                 fileSize: Int64,
                                 chunkSize: Int = 1024 * 1024) throws {
        guard let buffer = target.pointer(size: Int(fileSize)) else {
            throw X68MacError.invalidConfiguration("Failed to get disk buffer pointer for \(url.lastPathComponent)")
        }
        try X68Security.streamFileContents(url, to: buffer, expectedSize: fileSize, chunkSize: chunkSize)
    }
    func loadDiskImage( _ url : URL )
    {
        debugLog("FileSystem.loadDiskImage called with: \(url.lastPathComponent)", category: .fileSystem)
        debugLog("Full path: \(url.path)", category: .fileSystem)
        debugLog("File extension: \(url.pathExtension)", category: .fileSystem)
        saveSRAM()
        //        X68000_Reset()
        
        // Check for A/B disk pair functionality
        if shouldCheckForDiskPair(url) {
            infoLog("A/B disk pair detected for: \(url.lastPathComponent)", category: .fileSystem)
            // For File Provider Storage, we can only reliably access the file the user clicked
            // So we'll try to load as a pair, but fall back to single disk if companion fails
            if checkForCompanionDisk(url) {
                infoLog("Companion disk might exist, attempting A/B pair load with fallback", category: .fileSystem)
                loadDiskPairWithFallback(primaryUrl: url)
            } else {
                infoLog("No companion disk found, loading single disk", category: .fileSystem)
                loadAsynchronously( url )
            }
        } else {
            infoLog("Single disk load for: \(url.lastPathComponent)", category: .fileSystem)
            loadAsynchronously( url )
        }
    }
    
    // Check if this file should trigger A/B disk pair loading
    private func shouldCheckForDiskPair(_ url: URL) -> Bool {
        let filename = url.deletingPathExtension().lastPathComponent.lowercased()
        // Check for various A/B patterns: "a", " a", "_a", "a.", " b", "_b", "b."
        return filename.hasSuffix("a") || filename.hasSuffix("b") || 
               filename.hasSuffix(" a") || filename.hasSuffix(" b") ||
               filename.hasSuffix("_a") || filename.hasSuffix("_b")
    }
    
    // Check if the companion disk (A or B) actually exists
    private func checkForCompanionDisk(_ url: URL) -> Bool {
        let filename = url.deletingPathExtension().lastPathComponent
        let fileExtension = url.pathExtension
        let directory = url.deletingLastPathComponent()
        let lowercaseFilename = filename.lowercased()
        
        // Extract base filename and determine if this is A or B
        var baseFilename = filename
        var isCurrentA = false
        var isCurrentB = false
        
        if lowercaseFilename.hasSuffix(" a") {
            baseFilename = String(filename.dropLast(2))
            isCurrentA = true
        } else if lowercaseFilename.hasSuffix(" b") {
            baseFilename = String(filename.dropLast(2))
            isCurrentB = true
        } else if lowercaseFilename.hasSuffix("_a") {
            baseFilename = String(filename.dropLast(2))
            isCurrentA = true
        } else if lowercaseFilename.hasSuffix("_b") {
            baseFilename = String(filename.dropLast(2))
            isCurrentB = true
        } else if lowercaseFilename.hasSuffix("a") {
            baseFilename = String(filename.dropLast())
            isCurrentA = true
        } else if lowercaseFilename.hasSuffix("b") {
            baseFilename = String(filename.dropLast())
            isCurrentB = true
        }
        
        // Generate companion filename
        let companionFilename: String
        if isCurrentA {
            // Current is A, look for B
            if lowercaseFilename.hasSuffix(" a") {
                companionFilename = baseFilename + " B"
            } else if lowercaseFilename.hasSuffix("_a") {
                companionFilename = baseFilename + "_B"
            } else {
                companionFilename = baseFilename + "B"
            }
        } else if isCurrentB {
            // Current is B, look for A
            if lowercaseFilename.hasSuffix(" b") {
                companionFilename = baseFilename + " A"
            } else if lowercaseFilename.hasSuffix("_b") {
                companionFilename = baseFilename + "_A"
            } else {
                companionFilename = baseFilename + "A"
            }
        } else {
            return false
        }
        
        let companionUrl = directory.appendingPathComponent(companionFilename).appendingPathExtension(fileExtension)
        
        // For File Provider Storage and iCloud files, we can't easily check existence without security scope
        // So we'll assume the companion exists and let the loading process handle missing files
        if url.path.contains("/File Provider Storage/") || 
           url.path.contains("/Mobile Documents/") || 
           url.path.contains("com~apple~CloudDocs") {
            debugLog("Assuming companion exists for cloud storage: \(companionUrl.lastPathComponent)", category: .fileSystem)
            return true
        }
        
        // For local files, check if companion actually exists
        let companionExists = FileManager.default.fileExists(atPath: companionUrl.path)
        debugLog("Companion disk check - looking for: \(companionUrl.lastPathComponent), exists: \(companionExists)", category: .fileSystem)
        return companionExists
    }
    
    // Load A/B disk pair with fallback to single disk
    private func loadDiskPairWithFallback(primaryUrl: URL) {
        let filename = primaryUrl.deletingPathExtension().lastPathComponent
        let fileExtension = primaryUrl.pathExtension
        let directory = primaryUrl.deletingLastPathComponent()
        let lowercaseFilename = filename.lowercased()
        
        // Extract base filename
        var baseFilename = filename
        if lowercaseFilename.hasSuffix(" a") {
            baseFilename = String(filename.dropLast(2))
        } else if lowercaseFilename.hasSuffix(" b") {
            baseFilename = String(filename.dropLast(2))
        } else if lowercaseFilename.hasSuffix("_a") {
            baseFilename = String(filename.dropLast(2))
        } else if lowercaseFilename.hasSuffix("_b") {
            baseFilename = String(filename.dropLast(2))
        } else if lowercaseFilename.hasSuffix("a") {
            baseFilename = String(filename.dropLast())
        } else if lowercaseFilename.hasSuffix("b") {
            baseFilename = String(filename.dropLast())
        }
        
        // Generate pair identifier for duplicate prevention
        let pairIdentifier = directory.path + "/" + baseFilename.lowercased()
        
        // Thread-safe check and set for loading pair
        FileSystem.loadingPairLock.lock()
        defer { FileSystem.loadingPairLock.unlock() }
        
        // Check if we're already loading this pair
        if let currentPair = FileSystem.currentlyLoadingPair, currentPair == pairIdentifier {
            warningLog("Already loading disk pair: \(pairIdentifier), skipping", category: .fileSystem)
            if let gameScene = self.gameScene {
                gameScene.clearLoadingFile(primaryUrl)
            }
            return
        }
        
        // Mark this pair as currently loading
        FileSystem.currentlyLoadingPair = pairIdentifier
        debugLog("Set currently loading pair to: \(pairIdentifier)", category: .fileSystem)
        
        // Generate A and B filenames
        let aFilename: String
        let bFilename: String
        
        if lowercaseFilename.hasSuffix(" a") || lowercaseFilename.hasSuffix(" b") {
            aFilename = baseFilename + " A"
            bFilename = baseFilename + " B"
        } else if lowercaseFilename.hasSuffix("_a") || lowercaseFilename.hasSuffix("_b") {
            aFilename = baseFilename + "_A"
            bFilename = baseFilename + "_B"
        } else {
            aFilename = baseFilename + "A"
            bFilename = baseFilename + "B"
        }
        
        let aUrl = directory.appendingPathComponent(aFilename).appendingPathExtension(fileExtension)
        let bUrl = directory.appendingPathComponent(bFilename).appendingPathExtension(fileExtension)
        
        infoLog("A/B disk pair attempt:", category: .fileSystem)
        infoLog("A disk: \(aUrl.path)", category: .fileSystem)
        infoLog("B disk: \(bUrl.path)", category: .fileSystem)
        infoLog("Primary (clicked): \(primaryUrl.path)", category: .fileSystem)
        
        // Try to load the primary disk first (the one user clicked)
        loadAsynchronously(primaryUrl)
        
        // Try to load the companion disk, but don't fail if it doesn't work
        let companionUrl = (primaryUrl.path == aUrl.path) ? bUrl : aUrl
        debugLog("Attempting to load companion disk: \(companionUrl.lastPathComponent)", category: .fileSystem)
        
        // Load companion with fallback - don't block if it fails
        diskLoadQueue.asyncAfter(deadline: .now() + 0.5) { [weak self] in
            self?.loadCompanionDiskWithFallback(companionUrl: companionUrl) {
                // Cleanup regardless of success/failure (thread-safe)
                FileSystem.loadingPairLock.lock()
                defer { FileSystem.loadingPairLock.unlock() }
                FileSystem.currentlyLoadingPair = nil
                debugLog("Cleared pair loading state for: \(pairIdentifier)", category: .fileSystem)
            }
        }
    }
    
    // Try to load companion disk, but don't fail if access is denied
    private func loadCompanionDiskWithFallback(companionUrl: URL, completion: @escaping () -> Void) {
        debugLog("Attempting companion disk load: \(companionUrl.lastPathComponent)", category: .fileSystem)
        
        // Try to start security scope for companion
        guard companionUrl.startAccessingSecurityScopedResource() else {
            infoLog("Cannot access companion disk \(companionUrl.lastPathComponent) - user did not grant permission", category: .fileSystem)
            completion()
            return
        }
        
        defer {
            companionUrl.stopAccessingSecurityScopedResource()
        }
        
        // Try to load companion disk
        do {
            let drive = inferredFDDDrive(for: companionUrl)
            let fileSize = try X68Security.validatedDiskImageSize(companionUrl, maximumSize: 2 * 1024 * 1024)
            try streamDiskImage(at: companionUrl, target: .fdd(drive), fileSize: fileSize, chunkSize: 256 * 1024)
            
            DispatchQueue.main.async {
                X68000_LoadFDD(drive, companionUrl.path)
                infoLog("Success: Companion disk loaded: \(companionUrl.lastPathComponent) (drive \(drive))", category: .fileSystem)
                completion()
            }
        } catch {
            infoLog("Could not load companion disk \(companionUrl.lastPathComponent): \(error)", category: .fileSystem)
            completion()
        }
    }
    
    // Load A/B disk pair (B first, then A)
    private func loadDiskPair(primaryUrl: URL) {
        let filename = primaryUrl.deletingPathExtension().lastPathComponent
        let fileExtension = primaryUrl.pathExtension
        let directory = primaryUrl.deletingLastPathComponent()
        
        // Generate both A and B filenames first to create a proper pair identifier
        var baseFilename = filename
        let lowercaseFilename = filename.lowercased()
        
        // Detect various A/B patterns and extract base filename
        if lowercaseFilename.hasSuffix(" a") {
            baseFilename = String(filename.dropLast(2)) // Remove ' A'
        } else if lowercaseFilename.hasSuffix(" b") {
            baseFilename = String(filename.dropLast(2)) // Remove ' B'
        } else if lowercaseFilename.hasSuffix("_a") {
            baseFilename = String(filename.dropLast(2)) // Remove '_A'
        } else if lowercaseFilename.hasSuffix("_b") {
            baseFilename = String(filename.dropLast(2)) // Remove '_B'
        } else if lowercaseFilename.hasSuffix("a") {
            baseFilename = String(filename.dropLast()) // Remove 'A'
        } else if lowercaseFilename.hasSuffix("b") {
            baseFilename = String(filename.dropLast()) // Remove 'B'
        }
        
        // Generate a unique identifier for this disk pair to prevent duplicates
        let pairIdentifier = directory.path + "/" + baseFilename.lowercased()
        
        debugLog("Checking pair identifier: \(pairIdentifier)", category: .fileSystem)

        // Thread-safe check and set for loading pair
        FileSystem.loadingPairLock.lock()
        defer { FileSystem.loadingPairLock.unlock() }

        debugLog("Currently loading: \(FileSystem.currentlyLoadingPair ?? "none")", category: .fileSystem)

        // Check if we're already loading this pair - only check at the pair level
        if let currentPair = FileSystem.currentlyLoadingPair, currentPair == pairIdentifier {
            warningLog("Already loading disk pair: \(pairIdentifier), skipping", category: .fileSystem)
            // Clean up the individual file tracking for this file since we're skipping the pair
            if let gameScene = self.gameScene {
                gameScene.clearLoadingFile(primaryUrl)
            }
            return
        }
        
        // Mark this pair as currently loading
        FileSystem.currentlyLoadingPair = pairIdentifier
        debugLog("Set currently loading pair to: \(pairIdentifier)", category: .fileSystem)
        
        // Create completion handler that clears the pair loading state
        let completePairLoading = {
            FileSystem.loadingPairLock.lock()
            defer { FileSystem.loadingPairLock.unlock() }
            FileSystem.currentlyLoadingPair = nil
            debugLog("Cleared pair loading state for: \(pairIdentifier)", category: .fileSystem)
        }
        
        // Generate A and B filenames with the same separator pattern
        let aFilename: String
        let bFilename: String
        
        if lowercaseFilename.hasSuffix(" a") || lowercaseFilename.hasSuffix(" b") {
            aFilename = baseFilename + " A"
            bFilename = baseFilename + " B"
        } else if lowercaseFilename.hasSuffix("_a") || lowercaseFilename.hasSuffix("_b") {
            aFilename = baseFilename + "_A"
            bFilename = baseFilename + "_B"
        } else {
            aFilename = baseFilename + "A"
            bFilename = baseFilename + "B"
        }
        let aUrl = directory.appendingPathComponent(aFilename).appendingPathExtension(fileExtension)
        let bUrl = directory.appendingPathComponent(bFilename).appendingPathExtension(fileExtension)
        
        infoLog("A/B disk pair detected:", category: .fileSystem)
        infoLog("A disk: \(aUrl.path)", category: .fileSystem)
        infoLog("B disk: \(bUrl.path)", category: .fileSystem)
        
        // Check which files exist
        var existingUrls: [URL] = []
        
        // Start security-scoped access for files that need it
        let needsSecurityScope = aUrl.path.contains("/Mobile Documents/") || 
                                aUrl.path.contains("com~apple~CloudDocs") ||
                                aUrl.path.contains("/File Provider Storage/")
        
        if needsSecurityScope {
            // For iCloud files and File Provider Storage, use the file existence check after security scope
            loadDiskPairWithSecurityScope(aUrl: aUrl, bUrl: bUrl, originalUrl: primaryUrl, completion: completePairLoading)
        } else {
            // For local files, check existence directly
            if FileManager.default.fileExists(atPath: bUrl.path) {
                existingUrls.append(bUrl)
            }
            if FileManager.default.fileExists(atPath: aUrl.path) {
                existingUrls.append(aUrl)
            }
            
            if existingUrls.isEmpty {
                warningLog("Neither A nor B disk found, loading single disk", category: .fileSystem)
                loadAsynchronously(primaryUrl)
                completePairLoading()
            } else {
                loadMultipleDiskImages(existingUrls, completion: completePairLoading)
            }
        }
    }
    
    // Handle A/B disk pair loading with security scope (iCloud and File Provider Storage)
    private func loadDiskPairWithSecurityScope(aUrl: URL, bUrl: URL, originalUrl: URL, completion: @escaping () -> Void) {
        debugLog("loadDiskPairWithSecurityScope called", category: .fileSystem)
        debugLog("A URL: \(aUrl.path)", category: .fileSystem)
        debugLog("B URL: \(bUrl.path)", category: .fileSystem)
        debugLog("Original URL (with security scope): \(originalUrl.path)", category: .fileSystem)
        
        // Load both files with the same security scope session
        // We'll use a single security scope session to load both files
        loadDiskPairWithSharedSecurityScope(aUrl: aUrl, bUrl: bUrl, originalUrl: originalUrl, completion: completion)
    }
    
    // Load A/B disk pair with shared security scope
    private func loadDiskPairWithSharedSecurityScope(aUrl: URL, bUrl: URL, originalUrl: URL, completion: @escaping () -> Void) {
        debugLog("loadDiskPairWithSharedSecurityScope called", category: .fileSystem)
        debugLog("Using original URL for security scope: \(originalUrl.lastPathComponent)", category: .fileSystem)
        
        diskLoadQueue.async { [weak self] in
            guard let self = self else {
                DispatchQueue.main.async { completion() }
                return
            }
            
            // Start security scope with the original URL (the one user clicked)
            guard originalUrl.startAccessingSecurityScopedResource() else {
                errorLog("Failed to start security scope with original URL: \(originalUrl.lastPathComponent)", category: .fileSystem)
                DispatchQueue.main.async { completion() }
                return
            }
            
            defer {
                originalUrl.stopAccessingSecurityScopedResource()
                debugLog("Released security scope for: \(originalUrl.lastPathComponent)", category: .fileSystem)
            }
            
            // Now load both files within the same security scope
            let group = DispatchGroup()
            
            // Load B disk
            group.enter()
            self.loadDiskFileWithData(bUrl) { success in
                if success {
                    infoLog("B disk loaded successfully", category: .fileSystem)
                } else {
                    warningLog("B disk failed to load", category: .fileSystem)
                }
                group.leave()
            }
            
            // Load A disk
            group.enter()
            self.loadDiskFileWithData(aUrl) { success in
                if success {
                    infoLog("A disk loaded successfully", category: .fileSystem)
                } else {
                    warningLog("A disk failed to load", category: .fileSystem)
                }
                group.leave()
            }
            
            group.notify(queue: .main) {
                infoLog("A/B disk pair loading completed - no automatic reset", category: .fileSystem)
                completion()
            }
        }
    }
    
    // Load disk file with data (assumes security scope is already active)
    private func loadDiskFileWithData(_ url: URL, completion: @escaping (Bool) -> Void) {
        debugLog("loadDiskFileWithData called for: \(url.lastPathComponent)", category: .fileSystem)
        
        // Validate file extension
        let validExtensions = ["dim", "xdf", "2hd", "d88", "hdm", "hdf"]
        let ext = url.pathExtension.lowercased()
        guard validExtensions.contains(ext) else {
            errorLog("Invalid file extension: \(ext)", category: .fileSystem)
            completion(false)
            return
        }
        
        do {
            let extname = url.pathExtension.lowercased()
            let fileSize = try validatedDiskImageSize(for: url)
            let drive = inferredFDDDrive(for: url)
            let target: DiskImageBuffer = extname == "hdf" ? .hdd(slot: 0) : .fdd(drive)
            debugLog("Reading data from: \(url.path)", category: .fileSystem)
            try streamDiskImage(at: url, target: target, fileSize: fileSize)
            debugLog("Determined drive: \(drive) for \(url.lastPathComponent)", category: .fileSystem)
            
            DispatchQueue.main.async {
                if extname == "hdf" {
                    debugLog("Loading as HDD image", category: .fileSystem)
                    guard X68000_LoadHDD(0, url.path) != 0 else {
                        warningLog("HDD mount refused: \(url.lastPathComponent)", category: .fileSystem)
                        completion(false)
                        return
                    }
                    infoLog("Success: HDD loaded: \(url.lastPathComponent)", category: .fileSystem)
                    // Save current disk state after successful HDD load
                    self.saveCurrentDiskState()
                    completion(true)
                } else {
                    debugLog("Loading as FDD image to drive \(drive)", category: .fileSystem)
                    X68000_LoadFDD(drive, url.path)
                    infoLog("Success: FDD loaded: \(url.lastPathComponent) to drive \(drive)", category: .fileSystem)
                    // Save current disk state after successful load
                    self.saveCurrentDiskState()
                    completion(true)
                }
            }
        } catch {
            errorLog("Failed to read data from \(url.lastPathComponent)", error: error, category: .fileSystem)
            completion(false)
        }
    }
    
    // Load multiple disk images in sequence (B first, then A)
    private func loadMultipleDiskImages(_ urls: [URL], completion: @escaping () -> Void) {
        guard !urls.isEmpty else { 
            completion()
            return 
        }
        
        // Sort to ensure B is loaded before A
        let sortedUrls = urls.sorted { url1, url2 in
            let name1 = url1.deletingPathExtension().lastPathComponent.lowercased()
            let name2 = url2.deletingPathExtension().lastPathComponent.lowercased()
            
            let isBDisk1 = name1.hasSuffix("b") || name1.hasSuffix(" b") || name1.hasSuffix("_b")
            let isADisk1 = name1.hasSuffix("a") || name1.hasSuffix(" a") || name1.hasSuffix("_a")
            let isBDisk2 = name2.hasSuffix("b") || name2.hasSuffix(" b") || name2.hasSuffix("_b")
            let isADisk2 = name2.hasSuffix("a") || name2.hasSuffix(" a") || name2.hasSuffix("_a")
            
            // B comes before A
            if isBDisk1 && isADisk2 {
                return true
            } else if isADisk1 && isBDisk2 {
                return false
            }
            return name1 < name2
        }
        
        loadDiskSequentially(urls: sortedUrls, index: 0, completion: completion)
    }
    
    // Load disks sequentially
    private func loadDiskSequentially(urls: [URL], index: Int, completion: @escaping () -> Void) {
        guard index < urls.count else { 
            completion()
            return 
        }
        
        let url = urls[index]
        let _ = (index == urls.count - 1)  // isLastDisk - potentially needed for future logic
        let filename = url.deletingPathExtension().lastPathComponent.lowercased()
        let _ = filename.hasSuffix("a") || filename.hasSuffix(" a") || filename.hasSuffix("_a")  // isADisk - potentially needed for future logic
        
        loadDiskImageWithCallback(url) { [weak self] success in
            if success {
                infoLog("Disk \(url.lastPathComponent) loaded successfully", category: .fileSystem)
                
                infoLog("Disk sequence loaded - no automatic reset", category: .fileSystem)
            }
            
            // Load next disk or complete
            if index + 1 < urls.count {
                self?.loadDiskSequentially(urls: urls, index: index + 1, completion: completion)
            } else {
                completion()
            }
        }
    }
    
    // Load disk image with completion callback
    private func loadDiskImageWithCallback(_ url: URL, completion: @escaping (Bool) -> Void) {
        debugLog("loadDiskImageWithCallback called for: \(url.lastPathComponent)", category: .fileSystem)
        diskLoadQueue.async { [weak self] in
            debugLog("Background queue started for: \(url.lastPathComponent)", category: .fileSystem)
            guard let self = self else {
                debugLog("Self is nil, completing with false", category: .fileSystem)
                DispatchQueue.main.async { completion(false) }
                return
            }
            
            // Start security-scoped access for files that need it
            var needsSecurityScope = false
            if url.path.contains("/Mobile Documents/") || 
               url.path.contains("com~apple~CloudDocs") ||
               url.path.contains("/File Provider Storage/") {
                needsSecurityScope = true
                debugLog("Starting security-scoped access for: \(url.path)", category: .fileSystem)
                guard url.startAccessingSecurityScopedResource() else {
                    errorLog("Failed to start accessing security-scoped resource for: \(url.lastPathComponent)", category: .fileSystem)
                    errorLog("Full path: \(url.path)", category: .fileSystem)
                    DispatchQueue.main.async { completion(false) }
                    return
                }
                debugLog("Security-scoped access started successfully for: \(url.lastPathComponent)", category: .fileSystem)
            }
            
            defer {
                if needsSecurityScope {
                    url.stopAccessingSecurityScopedResource()
                }
                // Clean up loading state after security scope is released
                if let gameScene = self.gameScene {
                    DispatchQueue.main.async {
                        gameScene.clearLoadingFile(url)
                    }
                }
            }
            
            // Handle iCloud download if needed
            if needsSecurityScope {
                self.handleiCloudDownload(url: url) { success in
                    if success {
                        self.performActualFileLoad(url: url, completion: completion)
                    } else {
                        DispatchQueue.main.async { completion(false) }
                    }
                }
            } else {
                self.performActualFileLoad(url: url, completion: completion)
            }
        }
    }
    
    // Handle iCloud download
    private func handleiCloudDownload(url: URL, completion: @escaping (Bool) -> Void) {
        debugLog("handleiCloudDownload called for: \(url.lastPathComponent)", category: .fileSystem)
        do {
            let fileExists = FileManager.default.fileExists(atPath: url.path)
            debugLog("File exists check: \(fileExists) for \(url.path)", category: .fileSystem)
            
            if !fileExists {
                debugLog("File doesn't exist, attempting to download from iCloud", category: .fileSystem)
                try FileManager.default.startDownloadingUbiquitousItem(at: url)
                
                let timeout = 30.0
                let startTime = Date()
                
                while !FileManager.default.fileExists(atPath: url.path) {
                    if Date().timeIntervalSince(startTime) > timeout {
                        errorLog("Timeout downloading: \(url.lastPathComponent)", category: .fileSystem)
                        completion(false)
                        return
                    }
                    Thread.sleep(forTimeInterval: 0.5)
                }
                debugLog("Download completed for: \(url.lastPathComponent)", category: .fileSystem)
            } else {
                debugLog("File already exists locally: \(url.lastPathComponent)", category: .fileSystem)
            }
            completion(true)
        } catch {
            errorLog("Error downloading: \(url.lastPathComponent)", error: error, category: .fileSystem)
            completion(false)
        }
    }
    
    // Perform actual file loading
    private func performActualFileLoad(url: URL, completion: @escaping (Bool) -> Void) {
        debugLog("performActualFileLoad called for: \(url.lastPathComponent)", category: .fileSystem)
        
        // Validate file
        let validExtensions = ["dim", "xdf", "2hd", "d88", "hdm", "hdf"]
        let ext = url.pathExtension.lowercased()
        guard validExtensions.contains(ext) else {
            errorLog("Invalid file extension: \(ext)", category: .fileSystem)
            DispatchQueue.main.async { completion(false) }
            return
        }
        debugLog("File extension validation passed: \(ext)", category: .fileSystem)
        
        do {
            debugLog("Attempting to read data from: \(url.path)", category: .fileSystem)
            let extname = url.pathExtension.lowercased()
            let fileSize = try validatedDiskImageSize(for: url)
            let drive = inferredFDDDrive(for: url)
            let target: DiskImageBuffer = extname == "hdf" ? .hdd(slot: 0) : .fdd(drive)
            try streamDiskImage(at: url, target: target, fileSize: fileSize)
            debugLog("Successfully streamed \(fileSize) bytes from \(url.lastPathComponent)", category: .fileSystem)
            
            // Determine drive based on filename
            debugLog("Determined drive: \(drive) for \(url.lastPathComponent)", category: .fileSystem)
            
            DispatchQueue.main.async {
                if extname == "hdf" {
                    debugLog("Loading as HDD image", category: .fileSystem)
                    guard X68000_LoadHDD(0, url.path) != 0 else {
                        warningLog("HDD mount refused: \(url.lastPathComponent)", category: .fileSystem)
                        completion(false)
                        return
                    }
                    infoLog("Success: HDD loaded: \(url.lastPathComponent)", category: .fileSystem)
                    // Save current disk state after successful HDD load
                    self.saveCurrentDiskState()
                    completion(true)
                } else {
                    debugLog("Loading as FDD image to drive \(drive)", category: .fileSystem)
                    X68000_LoadFDD(drive, url.path)
                    infoLog("Success: FDD loaded: \(url.lastPathComponent) to drive \(drive)", category: .fileSystem)
                    // Save current disk state after successful load
                    self.saveCurrentDiskState()
                    completion(true)
                }
            }
        } catch {
            errorLog("Failed to load file data from \(url.lastPathComponent): \(error)", category: .fileSystem)
            DispatchQueue.main.async { completion(false) }
        }
    }
    /// Returns true when SRAM.DAT was written. loadSRAM() prefers it over
    /// SRAM.BAK, so only then does the next launch see this SRAM.
    @discardableResult
    func saveSRAM() -> Bool
    {
        infoLog("==== Save SRAM ====", category: .fileSystem)
        guard let sramPointer = X68000_GetSRAMPointer() else {
            errorLog("Failed to get SRAM pointer", category: .fileSystem)
            return false
        }
        
        let data = Data(bytes: sramPointer, count: 0x4000)
        guard let url = getDocumentsPath("SRAM.DAT") else {
            errorLog("Failed to get SRAM file path", category: .fileSystem)
            return false
        }
        
        var saved = false
        do {
            try data.write(to: url, options: .atomic)
            saved = true
            infoLog("SRAM.DAT saved successfully (\(data.count) bytes) to: \(url.path)", category: .fileSystem)
        } catch let error as NSError {
            errorLog("Failed to save SRAM.DAT", error: error, category: .fileSystem)
        }

        if let backupURL = getDocumentsPath("SRAM.BAK") {
            do {
                try data.write(to: backupURL, options: .atomic)
                infoLog("SRAM.BAK saved successfully (\(data.count) bytes) to: \(backupURL.path)", category: .fileSystem)
            } catch let error as NSError {
                errorLog("Failed to save SRAM.BAK", error: error, category: .fileSystem)
            }
        }

        // In SASI mode, notify C layer of updated RAM size so it survives the next reset.
        if X68000_GetStorageBusMode() == 0 {
            WinX68k_UpdateSASIRamSize()
        }
        return saved
    }
    
    func loadSRAM()
    {
        infoLog("==== Load SRAM ====", category: .fileSystem)

        func loadSRAMData(from filename: String) -> Data? {
            guard let url = findFileInDocuments(filename) else { return nil }
            do {
                let data: Data = try Data(contentsOf: url)
                guard data.count == 0x4000 else {
                    errorLog("Security: Invalid \(filename) size: \(data.count), expected 0x4000", category: .fileSystem)
                    return nil
                }
                return data
            } catch let error as NSError {
                errorLog("Error loading \(filename)", error: error, category: .fileSystem)
                return nil
            }
        }

        let data = loadSRAMData(from: "SRAM.DAT") ?? loadSRAMData(from: "SRAM.BAK")
        guard let sramData = data else {
            infoLog("SRAM data not found - initializing with default values", category: .fileSystem)
            initializeDefaultSRAM()
            // Blank SRAM: the IPL ROM initializes it on boot; the core keeps the
            // memory size set here (or chosen in the menu) instead of its 1MB.
            X68000_SRAM_PowerOn()
            return
        }

        if let p = X68000_GetSRAMPointer() {
            sramData.copyBytes(to: p, count: sramData.count)
            infoLog("SRAM loaded successfully (\(sramData.count) bytes)", category: .fileSystem)
            if !isSRAMInitialized(p) {
                // The IPL ROM rewrites an SRAM without its magic with its own
                // defaults on boot, so there is nothing to repair here.
                warningLog("SRAM.DAT is not initialized ($ED0000 magic missing) - the IPL ROM will initialize it", category: .fileSystem)
            }
            // The memory size ($ED0008) stays as saved (menu or SWITCH.X).
            X68000_SRAM_PowerOn()
            WinX68k_UpdateSASIRamSize()
        } else {
            errorLog("Failed to get SRAM pointer", category: .fileSystem)
        }
    }

    /// Initialize SRAM with factory default values for X68000
    private func initializeDefaultSRAM() {
        guard let p = X68000_GetSRAMPointer() else {
            errorLog("Failed to get SRAM pointer for initialization", category: .fileSystem)
            return
        }

        // Initialize SRAM with 0xFF (original px68k factory default).
        // The IPL ROM expects $FF-filled SRAM; $00 breaks SASI detection.
        for i in 0..<0x4000 {
            p[i] = 0xFF
        }

        func setSRAM(_ addr: Int, _ value: UInt8) {
            p[addr ^ 1] = value
        }

        // $ED0008-$ED000B: Main RAM size (12MB = 0x00C00000)
        setSRAM(0x08, 0x00)
        setSRAM(0x09, 0xC0)
        setSRAM(0x0A, 0x00)
        setSRAM(0x0B, 0x00)

        // $ED0010-$ED0013: SRAM boot address (default $00ED0100)
        setSRAM(0x10, 0x00)
        setSRAM(0x11, 0xED)
        setSRAM(0x12, 0x01)
        setSRAM(0x13, 0x00)

        // $ED0018-$ED001B: Boot device and related settings
        // $00 = FDD boot (safe default). SCSI path overrides to $80.
        // SASI HDD boot requires user to configure via SWITCH.X or SRAM.DAT.
        setSRAM(0x18, 0x00)
        setSRAM(0x19, 0x00)
        setSRAM(0x1A, 0x00)
        setSRAM(0x1B, 0x00)

        // $ED0070: Boot device setting (0x00 = standard boot sequence)
        // Must be $00; $FF causes IPL ROM to crash during SCSI boot.
        setSRAM(0x70, 0x00)

        // $ED0072-$ED0073: ROM start mode (0x0000 = normal)
        setSRAM(0x72, 0x00)
        setSRAM(0x73, 0x00)

        infoLog("SRAM initialized with factory default values", category: .fileSystem)

        // Save the initialized SRAM
        saveSRAM()
    }

    // MARK: - Main memory size (SRAM $ED0008)

    /// Sizes offered in the menus, in MB (SWITCH.X accepts the same range).
    static let mainMemoryChoicesMB: [UInt32] = [1, 2, 4, 6, 8, 10, 12]

    /// Main memory installed in the emulated machine, in bytes.
    var installedMemorySize: UInt32 { X68000_GetInstalledMemorySize() }

    /// The main memory size Human68k uses: the setting in SRAM ($ED0008), the same
    /// one SWITCH.X changes. Read it each time a menu is shown so it follows SWITCH.X.
    var mainMemorySize: UInt32 { X68000_GetSRAMMemorySize() }

    /// Sets the main memory size in SRAM and saves SRAM.DAT. Takes effect at the
    /// next reset, as with SWITCH.X. Returns false when SRAM.DAT could not be
    /// written: the setting then lasts only until the app quits.
    @discardableResult
    func setMainMemorySize(_ bytes: UInt32) -> Bool {
        X68000_SetSRAMMemorySize(bytes)
        let saved = saveSRAM()
        infoLog("Main memory size set to \(FileSystem.memorySizeLabel(bytes)) (SRAM $ED0008)", category: .fileSystem)
        return saved
    }

    /// The sizes to list: the standard choices up to the installed memory, plus the
    /// current setting if SWITCH.X set something else.
    var mainMemoryMenuSizes: [UInt32] {
        let installed = installedMemorySize
        var sizes = FileSystem.mainMemoryChoicesMB.map { $0 << 20 }.filter { $0 <= installed }
        let current = mainMemorySize
        // 16MB is the whole 68000 address space; anything beyond is not a setting.
        if current != 0 && current <= 0x0100_0000 && !sizes.contains(current) {
            sizes.append(current)
            sizes.sort()
        }
        return sizes
    }

    /// "12MB", or "768KB" for a size that is not a whole number of MB.
    static func memorySizeLabel(_ bytes: UInt32) -> String {
        if bytes & 0xFFFFF == 0 { return "\(bytes >> 20)MB" }
        return "\(bytes >> 10)KB"
    }

    /// True when $ED0000-$ED0007 holds "\u{82}\u{77}" "68000W", the mark the IPL ROM
    /// writes when it initializes the SRAM. SRAM[] is byte-swapped (addr ^ 1).
    private func isSRAMInitialized(_ p: UnsafeMutablePointer<UInt8>) -> Bool {
        let magic: [UInt8] = [0x82, 0x77, 0x36, 0x38, 0x30, 0x30, 0x30, 0x57]
        for (i, byte) in magic.enumerated() where p[i ^ 1] != byte {
            return false
        }
        return true
    }

    // MARK: - ROM Management
    /// Locate XEIJROM.DAT, preferring the same directory as IPLROM.DAT when
    /// IPLROM.DAT exists, and falling back to the standard ROM search paths.
    func findXEIJROM() -> URL? {
        if let iplURL = findFileInDocuments("IPLROM.DAT") {
            let iplDir = iplURL.deletingLastPathComponent()
            if let sibling = searchInDirectory(iplDir, filename: XEIJROMImage.filename) {
                return sibling
            }
        }
        return findFileInDocuments(XEIJROMImage.filename)
    }

    private var useGeneratedCGROM: Bool {
        UserDefaults.standard.bool(forKey: "UseGeneratedCGROM")
    }

    func acceptGeneratedCGROM() {
        UserDefaults.standard.set(true, forKey: "UseGeneratedCGROM")
    }

    func installDownloadedIPLROM(_ package: SharpIPLROMDownload.Package) throws {
        guard let rom = getDocumentsPath("IPLROM.DAT"),
              let terms = getDocumentsPath(SharpIPLROMDownload.termsFilename) else {
            throw SharpIPLROMDownload.Failure.cannotSave
        }
        guard findFileInDocuments("IPLROM.DAT") == nil else {
            throw SharpIPLROMDownload.Failure.alreadyInstalled
        }
        try Data(package.terms.utf8).write(to: terms, options: .atomic)
        try package.iplROM.write(to: rom, options: .withoutOverwriting)
        FileSystem.clearFileSearchCache()
    }

    func missingROMFilenames() -> [String] {
        if findXEIJROM() != nil {
            return []
        }
        let required = useGeneratedCGROM ? ["IPLROM.DAT"] : ["IPLROM.DAT", "CGROM.DAT"]
        return required.filter { findFileInDocuments($0) == nil }
    }

    func importROMFiles(_ urls: [URL], requiredFilenames: [String]) throws -> Set<String> {
        let requiredSet = Set(requiredFilenames.map { $0.uppercased() })
        var imported: Set<String> = []

        for url in urls {
            let filename = url.lastPathComponent.uppercased()
            guard requiredSet.contains(filename) else { continue }
            _ = try X68Security.validateROMFile(url)

            guard let destination = getDocumentsPath(filename) else {
                throw X68MacError.invalidConfiguration("Documents path unavailable for \(filename)")
            }

            if FileManager.default.fileExists(atPath: destination.path) {
                try FileManager.default.removeItem(at: destination)
            }
            try FileManager.default.copyItem(at: url, to: destination)
            imported.insert(filename)
            infoLog("Imported ROM file \(filename) to \(destination.path)", category: .fileSystem)
        }

        FileSystem.clearFileSearchCache()
        return imported
    }

    // Added by Awed 2023/10/7
    func loadCGROM() -> Bool
    {
        infoLog("==== Load CGROM ====", category: .fileSystem)
        if cgromLoadedFromUnifiedROM {
            infoLog("CGROM already loaded from \(XEIJROMImage.filename)", category: .fileSystem)
            return true
        }
        guard let url = findFileInDocuments("CGROM.DAT") else {
            if useGeneratedCGROM, let pointer = X68000_GetCGROMPointer() {
                GeneratedCGROM.image().copyBytes(to: pointer, count: GeneratedCGROM.size)
                return true
            }
            errorLog("CRITICAL: CGROM.DAT not found - emulator cannot start", category: .fileSystem)
            return false
        }
        
        do {
            let data: Data = try Data(contentsOf: url)
            // Security: Validate CGROM file size (typical size is 0xc0000 bytes)
            guard data.count > 0 && data.count <= 0xc0000 else {
                errorLog("Security: CGROM file invalid size: \(data.count)", category: .fileSystem)
                return false
            }
            if let p = X68000_GetCGROMPointer() {
                data.copyBytes(to: p, count: data.count)
                infoLog("CGROM.DAT loaded successfully (\(data.count) bytes)", category: .fileSystem)
                return true
            } else {
                errorLog("Failed to get CGROM pointer", category: .fileSystem)
                return false
            }
        } catch let error as NSError {
            errorLog("Error loading CGROM.DAT", error: error, category: .fileSystem)
            return false
        }
    }
    
    // MARK: - ROM Validation Helpers

    /// IPLROM.DAT / IPLROM0.DAT の内容を検証する。
    /// winx68k.cpp がロード後に各バイトペアをスワップするため、
    /// ファイル上の raw バイト順から M68K 初期 PC を逆算して範囲チェックする。
    private func validateIPLROM(_ data: Data, name: String) -> ROMLoadError? {
        // 1. サイズ完全一致（0x20000 = 131072 バイト）
        guard data.count == 0x20000 else {
            return .invalidSize(name, expected: 0x20000, actual: data.count)
        }
        // 2. 全バイト同一値チェック（ゼロ埋め・FF埋めなど）
        let first = data[0]
        guard data.contains(where: { $0 != first }) else {
            return .blankContent(name)
        }
        return nil
    }

    /// SCSIEXROM.DAT を検証し、$EA0000-$EA1FFF に置く 8KB のイメージを返す。
    /// 判定は SCSIEXROMImage(識別文字列 "SCSIEX" が $EA0044 に 6 バイト)。
    private func validatedSCSIEXROM(_ data: Data) -> Result<Data, ROMLoadError> {
        let name = "SCSIEXROM.DAT"
        switch SCSIEXROMImage.normalize(data) {
        case .success(let image):
            return .success(image)
        case .failure(.wrongSize(let actual)):
            return .failure(.invalidSize(name, expected: SCSIEXROMImage.size, actual: actual))
        case .failure(.blank):
            return .failure(.blankContent(name))
        case .failure(.internalROM):
            return .failure(.internalSCSIROM(name))
        case .failure(.noSignature):
            return .failure(.invalidHeader(name))
        }
    }

    // MARK: - ROM Loading

    func loadIPLROM(selectedStorageBusMode: Int) -> Result<Void, ROMLoadError>
    {
        infoLog("==== Load IPLROM ====", category: .fileSystem)
        cgromLoadedFromUnifiedROM = false
        X68000_ClearExtIPLROM()

        if let xeijURL = findXEIJROM() {
            let name = XEIJROMImage.filename
            do {
                let data = try Data(contentsOf: xeijURL)
                let split: XEIJROMImage.SplitImage
                switch XEIJROMImage.split(data) {
                case .success(let image):
                    split = image
                case .failure(.wrongSize(let actual)):
                    let err = ROMLoadError.invalidSize(name, expected: XEIJROMImage.size, actual: actual)
                    errorLog("\(name) validation failed: \(err.localizedDescription)", category: .fileSystem)
                    return .failure(err)
                case .failure(.blank):
                    let err = ROMLoadError.blankContent(name)
                    errorLog("\(name) validation failed: \(err.localizedDescription)", category: .fileSystem)
                    return .failure(err)
                case .failure(.invalidVectors(let sp, let pc)):
                    let err = ROMLoadError.invalidXEIJROM(name)
                    errorLog("\(name) invalid reset vectors (SP=0x\(String(sp, radix: 16)), PC=0x\(String(pc, radix: 16)))", category: .fileSystem)
                    return .failure(err)
                }

                guard let cgPtr = X68000_GetCGROMPointer(),
                      let iplPtr = X68000_GetIPLROMPointer(),
                      let extPtr = X68000_GetExtIPLROMPointer() else {
                    X68000_ClearExtIPLROM()
                    errorLog("Failed to get ROM buffer pointers for \(name)", category: .fileSystem)
                    return .failure(.blankContent(name))
                }

                split.cgrom.copyBytes(to: cgPtr, count: XEIJROMImage.cgromSize)
                split.extROM.copyBytes(to: extPtr, count: XEIJROMImage.extRomSize)
                split.iplROM.copyBytes(to: iplPtr, count: XEIJROMImage.iplRomSize)
                cgromLoadedFromUnifiedROM = true
                infoLog("\(name) loaded successfully from \(xeijURL.path) (\(data.count) bytes, strippedSCSIInROM=\(split.strippedSCSIInROM))", category: .fileSystem)
            } catch let error as NSError {
                errorLog("Error loading \(name)", error: error, category: .fileSystem)
                return .failure(.blankContent(name))
            }
        } else {
            guard let url = findFileInDocuments("IPLROM.DAT") else {
                errorLog("CRITICAL: IPLROM.DAT not found - emulator cannot start", category: .fileSystem)
                return .failure(.missingFile("IPLROM.DAT"))
            }

            do {
                let data: Data = try Data(contentsOf: url)
                // 内容検証（サイズ・全同一値・M68K PC ベクタ）
                if let err = validateIPLROM(data, name: "IPLROM.DAT") {
                    errorLog("IPLROM.DAT validation failed: \(err.localizedDescription)", category: .fileSystem)
                    return .failure(err)
                }
                if let p = X68000_GetIPLROMPointer() {
                    data.copyBytes(to: p, count: 0x20000)
                    infoLog("IPLROM.DAT loaded successfully (\(data.count) bytes)", category: .fileSystem)
                } else {
                    errorLog("Failed to get IPLROM pointer", category: .fileSystem)
                    return .failure(.blankContent("IPLROM.DAT"))
                }
            } catch let error as NSError {
                errorLog("Error loading IPLROM.DAT", error: error, category: .fileSystem)
                return .failure(.blankContent("IPLROM.DAT"))
            }

            // Optional: Load IPLROM0.DAT (SASI-compatible IPL ROM) as secondary.
            // Used by WinX68k_Reset when bus mode is SASI.
            // ⚠️ 検証失敗は非致命的。ただし X68000_GetSASI_IPLROMPointer() を
            //    呼ばないこと（呼ぶと C 側で SASI_IPLROM_loaded=1 が立つ）。
            if let sasiRomURL = findFileInDocuments("IPLROM0.DAT") {
                do {
                    let sasiData: Data = try Data(contentsOf: sasiRomURL)
                    if let err = validateIPLROM(sasiData, name: "IPLROM0.DAT") {
                        warningLog("IPLROM0.DAT 検証失敗。SASIモードでは標準IPLを使用します: \(err.localizedDescription)", category: .fileSystem)
                        // ポインタは取得しない → SASI_IPLROM_loaded フラグを立てない
                    } else {
                        if let p = X68000_GetSASI_IPLROMPointer() {
                            sasiData.copyBytes(to: p, count: 0x20000)
                            infoLog("IPLROM0.DAT loaded as SASI IPL (\(sasiData.count) bytes)", category: .fileSystem)
                        }
                    }
                } catch {
                    debugLog("IPLROM0.DAT not loaded: \(error)", category: .fileSystem)
                }
            }
        }

        // Optional: Load SCSI external ROM (8KB) for SCSI / SCSI-U mode.
        // SCSIEXROM.DAT (external SCSI, SCSIEX type) is required — its layout
        // matches the IPL ROM IOCS table.  SCSIINROM.DAT is an internal SCSI
        // ROM (SCSIIN type) with an incompatible layout and cannot be used.
        if selectedStorageBusMode == 1 || selectedStorageBusMode == 2 {
            guard let scsiRomURL = findFileInDocuments("SCSIEXROM.DAT") else {
                errorLog("CRITICAL: SCSIEXROM.DAT not found while SCSI/SCSI-U mode is enabled", category: .fileSystem)
                return .failure(.missingFile("SCSIEXROM.DAT"))
            }
            do {
                let fileData: Data = try Data(contentsOf: scsiRomURL)
                // SCIモード設定時に無効 ROM は致命的エラー
                let scsiData: Data
                switch validatedSCSIEXROM(fileData) {
                case .success(let image):
                    scsiData = image
                case .failure(let err):
                    errorLog("SCSIEXROM.DAT 検証失敗: \(err.localizedDescription)", category: .fileSystem)
                    return .failure(err)
                }
                if let scsiPtr = X68000_GetSCSIIPLPointer() {
                    scsiData.copyBytes(to: scsiPtr, count: SCSIEXROMImage.size)
                    infoLog("SCSIEXROM.DAT loaded successfully (\(fileData.count) bytes)", category: .fileSystem)
                } else {
                    errorLog("Failed to get SCSI IPL pointer", category: .fileSystem)
                }
            } catch let error as NSError {
                errorLog("Error loading SCSIEXROM.DAT", error: error, category: .fileSystem)
            }
        }

        return .success(())
    }
    
    // MARK: - Explicit FDD Drive Loading
    @discardableResult
    func loadFDDToDrive(_ url: URL, drive: Int) -> Result<Void, Error> {
        debugLog("FileSystem.loadFDDToDrive() called with: \(url.lastPathComponent) to drive \(drive)", category: .fileSystem)
        
        do {
            guard (0...1).contains(drive) else {
                throw X68MacError.invalidConfiguration("Invalid FDD drive: \(drive)")
            }
            let fileSize = try X68Security.validatedDiskImageSize(url, maximumSize: 2 * 1024 * 1024)
            try streamDiskImage(at: url, target: .fdd(drive), fileSize: fileSize, chunkSize: 256 * 1024)
            X68000_LoadFDD(drive, url.path)
            guard X68000_IsFDDMounted(drive) != 0 else {
                X68000_EjectFDD(drive)
                throw X68MacError.diskImageCorrupted(url.lastPathComponent)
            }
            
            // Record mount in Swift side for state management
            let bookmarkData = try? url.bookmarkData(options: .withSecurityScope, includingResourceValuesForKeys: nil, relativeTo: nil)
            DiskStateManager.shared.recordFDDMount(url, drive: drive, bookmarkData: bookmarkData)
            infoLog("Success: FDD loaded: \(url.lastPathComponent) to drive \(drive)", category: .fileSystem)
            // Save current disk state after successful load
            self.saveCurrentDiskState()
            infoLog("FDD loaded to drive \(drive) - no automatic reset", category: .fileSystem)
            return .success(())
        } catch let error as NSError {
            errorLog("Error loading FDD image", error: error, category: .fileSystem)
            return .failure(error)
        }
    }
    
    // end
    
    
}
