//
//  SharedFolder.swift
//  X68000
//
//  The Mac folder the guest sees as a drive through WindrvXM.SYS (windrv.c).
//

import Foundation

/// Main thread only. The core itself waits for a guest request in progress
/// before the folder changes, so access is given up only after that.
final class SharedFolder {
    static let shared = SharedFolder()

    private let bookmarkKey = "WindrvFolderBookmark"
    private let writableKey = "WindrvFolderWritable"
    /// Access is needed for as long as the folder is shared: the core opens
    /// files in it whenever the guest asks.
    private var scopedURL: URL?
    private(set) var url: URL?
    private(set) var isWritable = false
    /// Whether the sandbox lets this session write to the folder. It does when
    /// the folder was chosen in a panel, or remembered with writing allowed.
    private(set) var hasWriteAccess = false

    private init() {}

    /// Shares a folder chosen in a panel, read-only, and remembers it. Returns
    /// false if it cannot be opened; the folder shared before stays then.
    func share(_ folder: URL) -> Bool {
        guard activate(folder) else { return false }
        hasWriteAccess = true
        remember(folder)
        return true
    }

    /// Takes over write access from a panel in which the user chose the shared
    /// folder again. The share itself goes on: files the guest has open stay open.
    func gainWriteAccess(_ folder: URL) {
        guard url != nil else { return }
        if folder.startAccessingSecurityScopedResource() {
            scopedURL?.stopAccessingSecurityScopedResource()
            scopedURL = folder
        }
        url = folder
        hasWriteAccess = true
    }

    /// Lets the guest change the folder, or stops it. Takes effect at once and
    /// is remembered with the folder. Allowing it needs hasWriteAccess.
    func setWritable(_ writable: Bool) {
        guard let url, !writable || hasWriteAccess else { return }
        applyWritable(writable)
        remember(url)
    }

    private func applyWritable(_ writable: Bool) {
        WINDRV_SetWritable(writable ? 1 : 0)
        isWritable = writable
    }

    /// The bookmark carries no more access than the guest has.
    private func remember(_ folder: URL) {
        var options: URL.BookmarkCreationOptions = .withSecurityScope
        if !isWritable { options.insert(.securityScopeAllowOnlyReadAccess) }
        do {
            let bookmark = try folder.bookmarkData(options: options, includingResourceValuesForKeys: nil, relativeTo: nil)
            UserDefaults.standard.set(bookmark, forKey: bookmarkKey)
            UserDefaults.standard.set(isWritable, forKey: writableKey)
        } catch {
            forget()
            warningLog("Shared folder will not be remembered: \(error)", category: .fileSystem)
        }
    }

    private func forget() {
        UserDefaults.standard.removeObject(forKey: bookmarkKey)
        UserDefaults.standard.removeObject(forKey: writableKey)
    }

    /// Shares the remembered folder again. Call before the machine boots, so
    /// that the driver finds it.
    func restore() {
        guard url == nil, let bookmark = UserDefaults.standard.data(forKey: bookmarkKey) else { return }
        do {
            var stale = false
            let folder = try URL(resolvingBookmarkData: bookmark, options: [.withSecurityScope, .withoutUI, .withoutMounting],
                                 relativeTo: nil, bookmarkDataIsStale: &stale)
            // The bookmark is kept on failure: the volume may be back next time.
            guard activate(folder) else {
                warningLog("Shared folder is not available: \(folder.path)", category: .fileSystem)
                return
            }
            if UserDefaults.standard.bool(forKey: writableKey) {
                hasWriteAccess = true
                applyWritable(true)
            }
            if stale { remember(folder) }
        } catch {
            warningLog("Shared folder could not be restored: \(error)", category: .fileSystem)
        }
    }

    func stop() {
        WINDRV_ClearFolder()
        scopedURL?.stopAccessingSecurityScopedResource()
        scopedURL = nil
        url = nil
        isWritable = false
        hasWriteAccess = false
        forget()
    }

    private func activate(_ folder: URL) -> Bool {
        let accessed = folder.startAccessingSecurityScopedResource()
        guard WINDRV_SetFolder(folder.path) != 0 else {
            if accessed { folder.stopAccessingSecurityScopedResource() }
            return false
        }
        scopedURL?.stopAccessingSecurityScopedResource()
        scopedURL = accessed ? folder : nil
        url = folder
        // The core starts every folder read-only.
        isWritable = false
        hasWriteAccess = false
        infoLog("Shared folder: \(folder.path)", category: .fileSystem)
        return true
    }
}
