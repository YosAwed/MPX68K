import Foundation
import XCTest

final class ROMSetupTests: XCTestCase {
    private func entry(_ method: String, _ payload: [UInt8] = []) -> Data {
        var header = Data(count: 25)
        header[0] = 23
        header.replaceSubrange(2..<7, with: method.utf8)
        header[7] = UInt8(payload.count)
        header[11] = UInt8(payload.count)
        header[21] = 1
        header[22] = 65
        let crc = LZHArchive.crc16(payload)
        header[23] = UInt8(truncatingIfNeeded: crc)
        header[24] = UInt8(crc >> 8)
        header[1] = header.dropFirst(2).reduce(0, &+)
        return header + Data(payload)
    }

    func testDirectoryAndBudget() throws {
        let file = entry("-lh0-", [1, 2, 3])
        let bytes = entry("-lhd-") + file + file
        let archive = try LZHArchive(bytes, maxEntrySize: 3, maxTotalSize: 6)
        XCTAssertEqual(archive.entries.map(\.data), [Data([1, 2, 3]), Data([1, 2, 3])])
        XCTAssertThrowsError(try LZHArchive(bytes, maxEntrySize: 2))
        XCTAssertThrowsError(try LZHArchive(bytes, maxTotalSize: 5))
        XCTAssertThrowsError(try LZHArchive(entry("-lhd-", [1])))
        XCTAssertThrowsError(try LZHArchive(entry("-lh9-")))
        var corrupt = file
        corrupt[25] ^= 1
        XCTAssertThrowsError(try LZHArchive(corrupt))
    }

    func testCompressedEntry() throws {
        // One LH5 block with three literals, using the single-symbol table for A.
        var bytes = entry("-lh5-", [65, 65, 65])
        bytes.replaceSubrange(25..., with: [0, 3, 0, 0, 4, 16, 0])
        bytes[7] = 7
        bytes[1] = bytes[2..<25].reduce(0, &+)
        let archive = try LZHArchive(bytes)
        XCTAssertEqual(archive.entry(named: "A")?.data, Data("AAA".utf8))
        XCTAssertThrowsError(try LZHArchive(bytes.dropLast()))
    }

    func testHeaderBounds() throws {
        for (level, size) in [24, 27, 26].enumerated() {
            var header = Data(count: size)
            header[0] = UInt8(level == 2 ? size : size - 2)
            header[20] = UInt8(level)
            header.replaceSubrange(2..<7, with: "-lh0-".utf8)
            XCTAssertNoThrow(try LZHArchive(header))
            for n in 1..<size {
                XCTAssertThrowsError(try LZHArchive(header.prefix(n)))
            }
            for length in [size - 1, 255] {
                var invalid = header
                invalid[0] = UInt8(level == 2 ? length : length - 2)
                XCTAssertThrowsError(try LZHArchive(invalid))
            }
            if level > 0 {
                header[size - 2] = 4
                header.append(contentsOf: [1, 65, 0, 0])
                XCTAssertThrowsError(try LZHArchive(header))
                if level == 1 { header[7] = 4 } else { header[0] = 30 }
                let parsed = try LZHArchive(header + header)
                XCTAssertEqual(parsed.entries.map(\.name), ["A", "A"])
            }
        }
    }

    func testStorage() throws {
        let files = FileManager.default
        let dir = files.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try files.createDirectory(at: dir, withIntermediateDirectories: false)
        defer { try? files.removeItem(at: dir) }
        let rom = dir.appendingPathComponent("ipl")
        let source = dir.appendingPathComponent("input")
        let terms = dir.appendingPathComponent("license")
        let package = SharpIPLROMDownload.Package(iplROM: Data([1, 2]), terms: "test")
        let original = Data([3, 4])
        try original.write(to: source)
        try ROMStorage.importFile(from: source, to: rom)
        try ROMStorage.importFile(from: rom, to: rom)
        try Data([5]).write(to: source)
        XCTAssertThrowsError(try ROMStorage.importFile(from: source, to: rom))
        try files.removeItem(at: source)
        XCTAssertThrowsError(try ROMStorage.importFile(from: source, to: rom))
        XCTAssertEqual(try Data(contentsOf: rom), original)

        // A destination created after the initial check must not be overwritten.
        func install() throws { try ROMStorage.install(package, rom: rom, terms: terms) }
        XCTAssertThrowsError(try install())
        XCTAssertFalse(files.fileExists(atPath: terms.path))
        XCTAssertEqual(try Data(contentsOf: rom), original)
        try files.removeItem(at: rom)
        try original.write(to: terms)
        XCTAssertThrowsError(try install())
        XCTAssertEqual(try Data(contentsOf: terms), original)
        XCTAssertFalse(files.fileExists(atPath: rom.path))

        try files.removeItem(at: terms)
        try install()
        let license = Data(package.terms.utf8)
        XCTAssertEqual(try Data(contentsOf: rom), package.iplROM)
        XCTAssertEqual(try Data(contentsOf: terms), license)
        XCTAssertThrowsError(try install())
        XCTAssertEqual(try Data(contentsOf: terms), license)
        try files.removeItem(at: rom)
        try install()
        XCTAssertEqual(try files.contentsOfDirectory(atPath: dir.path).sorted(), ["ipl", "license"])
    }
}
