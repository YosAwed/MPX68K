//
//  LZHArchive.swift
//  MPX68K
//
//  Reads LZH (LHa) archives: header levels 0, 1 and 2, stored (-lh0-) and
//  -lh5- entries, the format of Sharp's free-release X68000 archives.
//  Each entry's CRC-16 is checked.
//

import Foundation

struct LZHArchive {
    struct Entry {
        /// The name as stored, decoded from Shift_JIS.
        let name: String
        let data: Data
    }

    enum Failure: LocalizedError {
        case truncated
        case badHeader
        case unsupportedMethod(String)
        case corrupt(String)
        case crcMismatch(String)

        var errorDescription: String? {
            switch self {
            case .truncated: return "LZH アーカイブが途中で切れています。"
            case .badHeader: return "LZH のヘッダを読めません。"
            case .unsupportedMethod(let m): return "未対応の圧縮形式です（\(m)）。"
            case .corrupt(let name): return "\(name) の圧縮データが壊れています。"
            case .crcMismatch(let name): return "\(name) の CRC が一致しません。"
            }
        }
    }

    let entries: [Entry]

    /// Charge each entry against the archive budget before decoding it.
    init(_ archive: Data, maxEntrySize: Int = 16 << 20, maxTotalSize: Int = 16 << 20) throws {
        let bytes = [UInt8](archive)
        var entries: [Entry] = []
        var remaining = maxTotalSize
        var p = 0
        while p < bytes.count, bytes[p] != 0 {
            let header = try LZHArchive.readHeader(bytes, at: p)
            let start = header.dataOffset
            guard start + header.compressedSize <= bytes.count else { throw Failure.truncated }
            if header.isDirectory {
                guard header.originalSize == 0, header.compressedSize == 0 else {
                    throw Failure.corrupt(header.name)
                }
                p = start
                continue
            }
            guard header.originalSize <= maxEntrySize, header.originalSize <= remaining else {
                throw Failure.corrupt(header.name)
            }
            remaining -= header.originalSize
            let packed = Array(bytes[start ..< start + header.compressedSize])

            let data: [UInt8]
            switch header.method {
            case "-lh0-":
                data = packed
            case "-lh5-":
                var decoder = LH5Decoder(packed, name: header.name)
                data = try decoder.decode(count: header.originalSize)
            default:
                throw Failure.unsupportedMethod(header.method)
            }
            guard data.count == header.originalSize else { throw Failure.corrupt(header.name) }
            if let crc = header.crc, LZHArchive.crc16(data) != crc {
                throw Failure.crcMismatch(header.name)
            }
            entries.append(Entry(name: header.name, data: Data(data)))
            p = start + header.compressedSize
        }
        self.entries = entries
    }

    /// The entry whose base name matches `name`, ignoring case.
    func entry(named name: String) -> Entry? {
        entries.first { ($0.name as NSString).lastPathComponent.uppercased() == name.uppercased() }
    }

    // MARK: - Headers

    private struct Header {
        var method = ""
        var compressedSize = 0
        var originalSize = 0
        var name = ""
        var crc: UInt16?
        var isDirectory = false
        var dataOffset = 0
    }

    private static func le16(_ b: [UInt8], _ i: Int) -> Int { Int(b[i]) | Int(b[i + 1]) << 8 }
    private static func le32(_ b: [UInt8], _ i: Int) -> Int { le16(b, i) | le16(b, i + 2) << 16 }

    private static func decodeName(_ raw: [UInt8]) -> String {
        // Directory separators are stored as 0xFF in extended headers.
        let path = raw.map { $0 == 0xFF ? UInt8(ascii: "/") : $0 }
        return String(data: Data(path), encoding: .shiftJIS)
            ?? String(decoding: path, as: UTF8.self)
    }

    private static func readHeader(_ b: [UInt8], at p: Int) throws -> Header {
        guard p + 22 <= b.count else { throw Failure.truncated }
        var h = Header()
        guard let method = String(bytes: b[p + 2 ..< p + 7], encoding: .ascii),
              method.hasPrefix("-l"), method.hasSuffix("-") else { throw Failure.badHeader }
        h.method = method
        h.isDirectory = method == "-lhd-"
        h.compressedSize = le32(b, p + 7)
        h.originalSize = le32(b, p + 11)
        let level = b[p + 20]
        var directory = ""
        var name = ""

        // Walks the extended headers starting at `q`, `size` being the size
        // of the first one; returns the total bytes they take.
        func readExtended(at start: Int, firstSize: Int, end: Int) throws -> Int {
            var q = start
            var size = firstSize
            var total = 0
            while size > 0 {
                guard size >= 3, q + size <= end else { throw Failure.badHeader }
                let type = b[q]
                let body = Array(b[q + 1 ..< q + size - 2])
                switch type {
                case 0x01: name = decodeName(body)
                case 0x02: directory = decodeName(body)
                default: break
                }
                total += size
                q += size
                size = le16(b, q - 2)
            }
            return total
        }

        switch level {
        case 0, 1:
            let headerSize = Int(b[p])
            let nameLength = Int(b[p + 21])
            // Level 1 adds an OS byte and the first extension length after the CRC.
            let minimum = 22 + nameLength + 2 + (level == 1 ? 3 : 0)
            guard headerSize + 2 >= minimum else { throw Failure.badHeader }
            guard p + 2 + headerSize <= b.count else { throw Failure.truncated }
            name = decodeName(Array(b[p + 22 ..< p + 22 + nameLength]))
            h.crc = UInt16(le16(b, p + 22 + nameLength))
            var dataStart = p + 2 + headerSize
            if level == 1 {
                // The extended headers follow the base header and are counted
                // in the compressed size.
                let end = dataStart + h.compressedSize
                guard end <= b.count else { throw Failure.truncated }
                let extended = try readExtended(at: dataStart, firstSize: le16(b, dataStart - 2), end: end)
                dataStart += extended
                h.compressedSize -= extended
            }
            h.dataOffset = dataStart
        case 2:
            let headerSize = le16(b, p)
            guard headerSize >= 26 else { throw Failure.badHeader }
            guard p + headerSize <= b.count else { throw Failure.truncated }
            h.crc = UInt16(le16(b, p + 21))
            _ = try readExtended(at: p + 26, firstSize: le16(b, p + 24), end: p + headerSize)
            h.dataOffset = p + headerSize
        default:
            throw Failure.badHeader
        }
        guard h.compressedSize >= 0, h.originalSize >= 0, h.dataOffset <= b.count else { throw Failure.badHeader }
        h.name = directory.isEmpty ? name : (directory.hasSuffix("/") ? directory : directory + "/") + name
        return h
    }

    // MARK: - CRC-16 (polynomial 0xA001, as LHa uses)

    static func crc16(_ data: [UInt8]) -> UInt16 {
        var crc: UInt16 = 0
        for byte in data {
            crc ^= UInt16(byte)
            for _ in 0..<8 {
                crc = crc & 1 != 0 ? (crc >> 1) ^ 0xA001 : crc >> 1
            }
        }
        return crc
    }
}

// MARK: - -lh5- decoder

/// Static-Huffman LZSS with an 8 KiB window, as in LHa's -lh5- method.
private struct LH5Decoder {
    private static let dictionaryBits = 13
    private static let nc = 256 + 256 - 3 + 1   // literals + match lengths 3...256
    private static let np = dictionaryBits + 1   // position code count
    private static let nt = 16 + 3               // code-length code count
    private static let cBits = 9
    private static let pBits = 4
    private static let tBits = 5

    private let name: String
    private var input: [UInt8]
    private var inputPos = 0
    private var accumulator: UInt64 = 0
    private var bitCount = 0

    private var cLen = [UInt8](repeating: 0, count: nc)
    private var cTable = [UInt16](repeating: 0, count: 4096)
    private var ptLen = [UInt8](repeating: 0, count: max(nt, np))
    private var ptTable = [UInt16](repeating: 0, count: 256)
    private var left = [UInt16](repeating: 0, count: 2 * nc - 1)
    private var right = [UInt16](repeating: 0, count: 2 * nc - 1)
    private var blockRemaining = 0

    init(_ input: [UInt8], name: String) {
        self.input = input
        self.name = name
    }

    mutating func decode(count: Int) throws -> [UInt8] {
        var out = [UInt8]()
        out.reserveCapacity(count)
        while out.count < count {
            if blockRemaining == 0 {
                blockRemaining = Int(getBits(16))
                try readPtLen(Self.nt, Self.tBits, special: 3)
                try readCLen()
                try readPtLen(Self.np, Self.pBits, special: -1)
            }
            blockRemaining -= 1
            let c = try decodeC()
            if c < 256 {
                out.append(UInt8(c))
            } else {
                let length = c - 256 + 3
                let distance = try decodeP() + 1
                var from = out.count - distance
                for _ in 0..<length where out.count < count {
                    // Before the first byte the window holds spaces.
                    out.append(from >= 0 ? out[from] : 0x20)
                    from += 1
                }
            }
        }
        return out
    }

    // MARK: Bits, most significant first

    /// The next 16 bits without consuming them.
    private mutating func peek16() -> Int {
        while bitCount < 16 {
            let byte: UInt64 = inputPos < input.count ? UInt64(input[inputPos]) : 0
            inputPos += 1
            accumulator = (accumulator << 8) | byte
            bitCount += 8
        }
        return Int((accumulator >> UInt64(bitCount - 16)) & 0xFFFF)
    }

    private mutating func skip(_ n: Int) {
        _ = peek16()
        bitCount -= n
        accumulator &= (UInt64(1) << UInt64(bitCount)) - 1
    }

    private mutating func getBits(_ n: Int) -> Int {
        guard n > 0 else { return 0 }
        let value = peek16() >> (16 - n)
        skip(n)
        return value
    }

    // MARK: Tables

    private mutating func readPtLen(_ nn: Int, _ nBits: Int, special: Int) throws {
        let n = getBits(nBits)
        if n == 0 {
            let c = getBits(nBits)
            for i in 0..<nn { ptLen[i] = 0 }
            for i in 0..<256 { ptTable[i] = UInt16(c) }
            return
        }
        guard n <= nn else { throw LZHArchive.Failure.corrupt(name) }
        var i = 0
        while i < n {
            let bits = peek16()
            var c = bits >> 13
            if c == 7 {
                var mask = 1 << 12
                while mask & bits != 0 {
                    mask >>= 1
                    c += 1
                }
                guard c <= 16 else { throw LZHArchive.Failure.corrupt(name) }
            }
            skip(c < 7 ? 3 : c - 3)
            ptLen[i] = UInt8(c)
            i += 1
            if i == special {
                var zeros = getBits(2)
                while zeros > 0, i < nn {
                    ptLen[i] = 0
                    i += 1
                    zeros -= 1
                }
            }
        }
        while i < nn {
            ptLen[i] = 0
            i += 1
        }
        var table = ptTable
        try makeTable(nn, lengths: ptLen, tableBits: 8, table: &table)
        ptTable = table
    }

    private mutating func readCLen() throws {
        let n = getBits(Self.cBits)
        if n == 0 {
            let c = getBits(Self.cBits)
            for i in 0..<Self.nc { cLen[i] = 0 }
            for i in 0..<4096 { cTable[i] = UInt16(c) }
            return
        }
        guard n <= Self.nc else { throw LZHArchive.Failure.corrupt(name) }
        var i = 0
        while i < n {
            let bits = peek16()
            var c = Int(ptTable[bits >> 8])
            if c >= Self.nt {
                var mask = 1 << 7
                repeat {
                    c = Int(bits & mask != 0 ? right[c] : left[c])
                    mask >>= 1
                } while c >= Self.nt && mask != 0
                guard c < Self.nt else { throw LZHArchive.Failure.corrupt(name) }
            }
            skip(Int(ptLen[c]))
            if c <= 2 {
                var zeros: Int
                switch c {
                case 0: zeros = 1
                case 1: zeros = getBits(4) + 3
                default: zeros = getBits(Self.cBits) + 20
                }
                while zeros > 0, i < Self.nc {
                    cLen[i] = 0
                    i += 1
                    zeros -= 1
                }
            } else {
                cLen[i] = UInt8(c - 2)
                i += 1
            }
        }
        while i < Self.nc {
            cLen[i] = 0
            i += 1
        }
        var table = cTable
        try makeTable(Self.nc, lengths: cLen, tableBits: 12, table: &table)
        cTable = table
    }

    private mutating func decodeC() throws -> Int {
        let bits = peek16()
        var j = Int(cTable[bits >> 4])
        if j >= Self.nc {
            var mask = 1 << 3
            repeat {
                j = Int(bits & mask != 0 ? right[j] : left[j])
                mask >>= 1
            } while j >= Self.nc && mask != 0
            guard j < Self.nc else { throw LZHArchive.Failure.corrupt(name) }
        }
        skip(Int(cLen[j]))
        return j
    }

    private mutating func decodeP() throws -> Int {
        let bits = peek16()
        var j = Int(ptTable[bits >> 8])
        if j >= Self.np {
            var mask = 1 << 7
            repeat {
                j = Int(bits & mask != 0 ? right[j] : left[j])
                mask >>= 1
            } while j >= Self.np && mask != 0
            guard j < Self.np else { throw LZHArchive.Failure.corrupt(name) }
        }
        skip(Int(ptLen[j]))
        if j > 1 {
            j = (1 << (j - 1)) + getBits(j - 1)
        }
        return j
    }

    /// Builds a lookup table for canonical Huffman codes: codes up to
    /// `tableBits` long index `table` directly, longer ones continue in the
    /// `left`/`right` tree.
    private mutating func makeTable(_ nChar: Int, lengths: [UInt8], tableBits: Int,
                                    table: inout [UInt16]) throws {
        var count = [Int](repeating: 0, count: 17)
        var weight = [Int](repeating: 0, count: 17)
        var start = [Int](repeating: 0, count: 18)
        for i in 0..<nChar {
            let len = Int(lengths[i])
            guard len <= 16 else { throw LZHArchive.Failure.corrupt(name) }
            count[len] += 1
        }
        for i in 1...16 {
            start[i + 1] = start[i] + (count[i] << (16 - i))
        }
        guard start[17] == 1 << 16 else { throw LZHArchive.Failure.corrupt(name) }

        let jutBits = 16 - tableBits
        for i in 1...tableBits {
            start[i] >>= jutBits
            weight[i] = 1 << (tableBits - i)
        }
        for i in (tableBits + 1)...16 {
            weight[i] = 1 << (16 - i)
        }
        var i = start[tableBits + 1] >> jutBits
        let tableSize = 1 << tableBits
        while i < tableSize {
            table[i] = 0
            i += 1
        }

        // Where the next tree link is written: the table, or a tree node.
        enum Slot { case table(Int), left(Int), right(Int) }

        var avail = nChar
        let mask = 1 << (15 - tableBits)
        for ch in 0..<nChar {
            let len = Int(lengths[ch])
            if len == 0 { continue }
            var k = start[len]
            let nextCode = k + weight[len]
            if len <= tableBits {
                guard nextCode <= tableSize else { throw LZHArchive.Failure.corrupt(name) }
                for index in k..<nextCode { table[index] = UInt16(ch) }
            } else {
                var slot = Slot.table(k >> jutBits)
                for _ in 0..<(len - tableBits) {
                    var node: Int
                    switch slot {
                    case .table(let index): node = Int(table[index])
                    case .left(let index): node = Int(left[index])
                    case .right(let index): node = Int(right[index])
                    }
                    if node == 0 {
                        guard avail < left.count else { throw LZHArchive.Failure.corrupt(name) }
                        left[avail] = 0
                        right[avail] = 0
                        node = avail
                        switch slot {
                        case .table(let index): table[index] = UInt16(avail)
                        case .left(let index): left[index] = UInt16(avail)
                        case .right(let index): right[index] = UInt16(avail)
                        }
                        avail += 1
                    }
                    slot = k & mask != 0 ? .right(node) : .left(node)
                    k <<= 1
                }
                switch slot {
                case .table(let index): table[index] = UInt16(ch)
                case .left(let index): left[index] = UInt16(ch)
                case .right(let index): right[index] = UInt16(ch)
                }
            }
            start[len] = nextCode
        }
    }
}
