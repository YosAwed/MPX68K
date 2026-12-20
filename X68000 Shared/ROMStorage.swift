import Darwin
import Foundation

/// Publish complete files without replacing anything already in Documents.
enum ROMStorage {
    private static let files = FileManager.default

    private static func stage(beside destination: URL, perform: (URL) throws -> Void) throws {
        // Serialize publication and rollback across app instances. Never block the UI.
        let parent = destination.deletingLastPathComponent()
        let fd = open(parent.path, O_RDONLY | O_DIRECTORY | O_CLOEXEC)
        guard fd >= 0 else { throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO) }
        defer { close(fd) }
        guard flock(fd, LOCK_EX | LOCK_NB) == 0 else {
            throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO)
        }
        let directory = parent
            .appendingPathComponent(".rom-" + UUID().uuidString, isDirectory: true)
        try files.createDirectory(at: directory, withIntermediateDirectories: false)
        defer { try? files.removeItem(at: directory) }
        try perform(directory)
    }

    // The staging folder is on the destination volume. Publish without replacing
    // a file created by another writer, including one outside MPX68K.
    private static func publish(_ staged: URL, to destination: URL) throws {
        guard renamex_np(staged.path, destination.path, UInt32(RENAME_EXCL)) == 0 else {
            throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO)
        }
    }

    // Validate the entire selection before publishing any file. If an I/O
    // error follows, the caller rescans and prompts only for remaining ROMs.
    static func importSelection(_ urls: [URL], required: Set<String>,
                                destination: (String) throws -> URL,
                                validate: (URL) throws -> Void) throws -> Set<String> {
        var selected: [String: URL] = [:]
        for url in urls {
            let name = url.lastPathComponent.uppercased()
            guard required.contains(name), selected[name] == nil else { continue }
            try validate(url)
            selected[name] = url
        }
        for (name, source) in selected.sorted(by: { $0.key < $1.key }) {
            try importFile(from: source, to: destination(name))
        }
        return Set(selected.keys)
    }

    static func importFile(from source: URL, to destination: URL) throws {
        if source.standardizedFileURL == destination.standardizedFileURL {
            return // Already validated by FileSystem.
        }
        try stage(beside: destination) { directory in
            let staged = directory.appendingPathComponent("import")
            try files.copyItem(at: source.resolvingSymlinksInPath(), to: staged)
            try publish(staged, to: destination)
        }
    }

    static func install(_ package: SharpIPLROMDownload.Package, rom: URL, terms: URL) throws {
        let license = Data(package.terms.utf8)
        try stage(beside: rom) { directory in
            let stagedROM = directory.appendingPathComponent("ipl")
            let stagedTerms = directory.appendingPathComponent("terms")
            try package.iplROM.write(to: stagedROM)
            try license.write(to: stagedTerms)
            let identity = try files.attributesOfItem(atPath: stagedTerms.path)
            let reuseTerms = files.fileExists(atPath: terms.path)
            if reuseTerms {
                let metadata = try files.attributesOfItem(atPath: terms.path)
                guard metadata[.type] as? FileAttributeType == .typeRegular,
                      metadata[.size] as? Int == license.count,
                      try Data(contentsOf: terms) == license else {
                    throw SharpIPLROMDownload.Failure.conflictingTerms
                }
            } else {
                try publish(stagedTerms, to: terms)
            }
            do {
                try publish(stagedROM, to: rom)
            } catch {
                // Only roll back the file we created, never a pre-existing license.
                if !reuseTerms, sameFile(identity, terms) {
                    try files.removeItem(at: terms)
                }
                throw error
            }
        }
    }

    private static func sameFile(_ first: [FileAttributeKey: Any], _ b: URL) -> Bool {
        guard let second = try? files.attributesOfItem(atPath: b.path),
              let inode = first[.systemFileNumber] as? NSNumber,
              let device = first[.systemNumber] as? NSNumber else { return false }
        return inode == second[.systemFileNumber] as? NSNumber && device == second[.systemNumber] as? NSNumber
    }
}
