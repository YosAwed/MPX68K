//
//  SharedFolder.swift
//  X68000
//
//  The Mac folder the guest sees as a drive through WindrvXM.SYS (windrv.c).
//

import Foundation

/// Main thread only: the emulation runs there, and it must not be inside a
/// guest request while the folder changes.
final class SharedFolder {
    static let shared = SharedFolder()

    private let bookmarkKey = "WindrvFolderBookmark"
    /// Access is needed for as long as the folder is shared: the core opens
    /// files in it whenever the guest asks.
    private var scopedURL: URL?
    private(set) var url: URL?

    private init() {}

    /// Shares a folder and remembers it. Returns false if it cannot be opened;
    /// the folder shared before stays in that case.
    func share(_ folder: URL) -> Bool {
        guard activate(folder) else { return false }
        do {
            let bookmark = try folder.bookmarkData(options: [.withSecurityScope, .securityScopeAllowOnlyReadAccess],
                                                   includingResourceValuesForKeys: nil, relativeTo: nil)
            UserDefaults.standard.set(bookmark, forKey: bookmarkKey)
        } catch {
            UserDefaults.standard.removeObject(forKey: bookmarkKey)
            warningLog("Shared folder will not be remembered: \(error)", category: .fileSystem)
        }
        return true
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
            let ok = stale ? share(folder) : activate(folder)
            if !ok {
                warningLog("Shared folder is not available: \(folder.path)", category: .fileSystem)
            }
        } catch {
            warningLog("Shared folder could not be restored: \(error)", category: .fileSystem)
        }
    }

    func stop() {
        WINDRV_ClearFolder()
        scopedURL?.stopAccessingSecurityScopedResource()
        scopedURL = nil
        url = nil
        UserDefaults.standard.removeObject(forKey: bookmarkKey)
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
        infoLog("Shared folder: \(folder.path)", category: .fileSystem)
        return true
    }
}
