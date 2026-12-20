import Foundation

/// Publish complete files without replacing anything already in Documents.
enum ROMStorage {
    private static let files = FileManager.default

    private static func stage(beside destination: URL, perform: (URL) throws -> Void) throws {
        let directory = destination.deletingLastPathComponent()
            .appendingPathComponent(".rom-" + UUID().uuidString, isDirectory: true)
        try files.createDirectory(at: directory, withIntermediateDirectories: false)
        defer { try? files.removeItem(at: directory) }
        try perform(directory)
    }

    static func importFile(from source: URL, to destination: URL) throws {
        if source.standardizedFileURL == destination.standardizedFileURL {
            return // Already validated by FileSystem.
        }
        try stage(beside: destination) { directory in
            let staged = directory.appendingPathComponent("import")
            try files.copyItem(at: source.resolvingSymlinksInPath(), to: staged)
            // A same-volume hard link publishes atomically and fails if the name exists.
            try files.linkItem(at: staged, to: destination)
        }
    }

    static func install(_ package: SharpIPLROMDownload.Package, rom: URL, terms: URL) throws {
        let license = Data(package.terms.utf8)
        try stage(beside: rom) { directory in
            let stagedROM = directory.appendingPathComponent("ipl")
            let stagedTerms = directory.appendingPathComponent("terms")
            try package.iplROM.write(to: stagedROM)
            try license.write(to: stagedTerms)
            let reuseTerms = files.fileExists(atPath: terms.path)
            if reuseTerms {
                let metadata = try files.attributesOfItem(atPath: terms.path)
                guard metadata[.type] as? FileAttributeType == .typeRegular,
                      metadata[.size] as? Int == license.count,
                      try Data(contentsOf: terms) == license else {
                    throw SharpIPLROMDownload.Failure.conflictingTerms
                }
            } else {
                try files.linkItem(at: stagedTerms, to: terms)
            }
            do {
                try files.linkItem(at: stagedROM, to: rom)
            } catch {
                // Only roll back the link we created, never a pre-existing license.
                if !reuseTerms, sameFile(stagedTerms, terms) {
                    try files.removeItem(at: terms)
                }
                throw error
            }
        }
    }

    private static func sameFile(_ a: URL, _ b: URL) -> Bool {
        guard let first = try? files.attributesOfItem(atPath: a.path),
              let second = try? files.attributesOfItem(atPath: b.path),
              let inode = first[.systemFileNumber] as? NSNumber,
              let device = first[.systemNumber] as? NSNumber else { return false }
        return inode == second[.systemFileNumber] as? NSNumber && device == second[.systemNumber] as? NSNumber
    }
}
