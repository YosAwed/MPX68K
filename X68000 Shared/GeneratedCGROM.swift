//
//  GeneratedCGROM.swift
//  MPX68K
//
//  Builds a CGROM.DAT-compatible font image from the fonts installed on the
//  device, so the emulator can start without the user's own CGROM.DAT. A real
//  CGROM.DAT (or the CGROM half of a unified XEiJ image) always takes priority.
//
//  Only the glyph shapes differ from Sharp's ROM: the layout is the one the
//  IPL ROM's font routines expect (all offsets from $F00000):
//
//    $00000  16x16 full-width, 32 bytes each   (JIS rows $21-$28, $30-$74)
//    $3A000  8x8 ANK, 8 bytes each             (256 codes)
//    $3A800  8x16 ANK, 16 bytes each
//    $3B800  12x12 ANK, 24 bytes each          (2 bytes a row, left aligned)
//    $3D000  12x24 ANK, 48 bytes each
//    $40000  24x24 full-width, 72 bytes each   (same JIS rows as 16x16)
//    $BF400  6x12 ANK, 12 bytes each           (empty in the X68000 ROM)
//
//  A full-width glyph's index is (row - $21) * 94 + (column - $21), with the
//  unassigned rows $29-$2F left out (subtract 7 from rows $30 and above).
//  Bits are packed MSB first, leftmost pixel first, top row first.
//

import CoreGraphics
import CoreText
import Foundation

enum GeneratedCGROM {
    static let size = 0xC0000
    /// Bump when the generated image changes, so a cached copy is rebuilt.
    static let formatVersion = 1

    static let kanji16Offset = 0x00000
    static let ank8x8Offset = 0x3A000
    static let ank8x16Offset = 0x3A800
    static let ank12x12Offset = 0x3B800
    static let ank12x24Offset = 0x3D000
    static let kanji24Offset = 0x40000
    static let ank6x12Offset = 0xBF400

    /// JIS rows present in the full-width tables, in table order.
    static let kanjiRows: [Int] = Array(0x21...0x28) + Array(0x30...0x74)

    /// Index of a JIS X 0208 code in the full-width tables, or nil when the
    /// ROM has no slot for it.
    static func kanjiIndex(row: Int, column: Int) -> Int? {
        guard (0x21...0x7E).contains(column) else { return nil }
        let r: Int
        switch row {
        case 0x21...0x28: r = row - 0x21
        case 0x30...0x74: r = row - 0x21 - 7
        default: return nil
        }
        return r * 94 + (column - 0x21)
    }

    // MARK: - Cache

    private static var cacheURL: URL? {
        FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask).first?
            .appendingPathComponent("MPX68K", isDirectory: true)
            .appendingPathComponent("GeneratedCGROM-v\(formatVersion).dat")
    }

    /// The generated image, from the cache when it holds one; otherwise it is
    /// generated (about a second) and cached. Caches can be purged by the
    /// system, which only costs a rebuild.
    static func image() -> Data {
        if let url = cacheURL, let data = try? Data(contentsOf: url), data.count == size {
            return data
        }
        let data = generate()
        if let url = cacheURL {
            do {
                try FileManager.default.createDirectory(at: url.deletingLastPathComponent(),
                                                        withIntermediateDirectories: true)
                try data.write(to: url, options: .atomic)
            } catch {
                warningLog("Could not cache the generated CGROM: \(error.localizedDescription)", category: .fileSystem)
            }
        }
        return data
    }

    // MARK: - Generation

    static func generate() -> Data {
        var rom = [UInt8](repeating: 0, count: size)
        let fonts = Fonts()

        for (cell, offset) in [(ANKCell.w8h8, ank8x8Offset), (.w8h16, ank8x16Offset),
                               (.w12h12, ank12x12Offset), (.w12h24, ank12x24Offset),
                               (.w6h12, ank6x12Offset)] {
            let raster = Rasterizer(width: cell.width, height: cell.height)
            let stride = raster.bytesPerGlyph
            for code in 0..<256 {
                let glyph = raster.ank(ANK.table[code], cell: cell, fonts: fonts)
                rom.replaceSubrange(offset + code * stride ..< offset + (code + 1) * stride, with: glyph)
            }
        }

        for (cellSize, offset) in [(16, kanji16Offset), (24, kanji24Offset)] {
            let raster = Rasterizer(width: cellSize, height: cellSize)
            let stride = raster.bytesPerGlyph
            for row in kanjiRows {
                for column in 0x21...0x7E {
                    guard let index = kanjiIndex(row: row, column: column),
                          let text = jisCharacter(row: row, column: column) else { continue }
                    let glyph = raster.fullWidth(text, fonts: fonts)
                    let start = offset + index * stride
                    rom.replaceSubrange(start ..< start + stride, with: glyph)
                }
            }
        }
        return Data(rom)
    }

    /// The Unicode character for a JIS X 0208 code, via EUC-JP.
    static func jisCharacter(row: Int, column: Int) -> String? {
        let bytes = Data([UInt8(row | 0x80), UInt8(column | 0x80)])
        guard let text = String(data: bytes, encoding: .japaneseEUC), text.count == 1 else { return nil }
        return text
    }
}

// MARK: - Fonts

private struct Fonts {
    /// Japanese gothic for full-width characters and kana.
    let gothicName: CFString
    /// Monospaced face for Latin ANK characters.
    let latinName: CFString

    init() {
        gothicName = Fonts.firstInstalled(["HiraginoSans-W3", "HiraKakuProN-W3", "HiraKakuPro-W3"])
            ?? "HiraginoSans-W3" as CFString
        latinName = Fonts.firstInstalled(["Menlo-Regular", "Courier"]) ?? "Courier" as CFString
    }

    private static func firstInstalled(_ names: [String]) -> CFString? {
        for name in names {
            let font = CTFontCreateWithName(name as CFString, 12, nil)
            if (CTFontCopyPostScriptName(font) as String) == name { return name as CFString }
        }
        return nil
    }

    func gothic(_ size: CGFloat) -> CTFont { CTFontCreateWithName(gothicName, size, nil) }
    func latin(_ size: CGFloat) -> CTFont { CTFontCreateWithName(latinName, size, nil) }
}

// MARK: - ANK character set

private enum ANKCell {
    case w8h8, w8h16, w12h12, w12h24, w6h12

    var width: Int {
        switch self {
        case .w8h8, .w8h16: return 8
        case .w12h12, .w12h24: return 12
        case .w6h12: return 6
        }
    }

    var height: Int {
        switch self {
        case .w8h8: return 8
        case .w8h16: return 16
        case .w12h12, .w6h12: return 12
        case .w12h24: return 24
        }
    }

    /// Half-width cells are twice as tall as wide; the others are square.
    var isHalfWidth: Bool { height == width * 2 }
}

private enum ANKGlyph {
    case blank
    /// Two-letter abbreviation of a control code, drawn small and stacked.
    case control(String)
    /// Drawn in the monospaced Latin face.
    case latin(String)
    /// Kana and Japanese punctuation. `half` is the half-width form, when
    /// Unicode has one; otherwise half-width cells squeeze `full`.
    case kana(full: String, half: String?)
}

private enum ANK {
    static let table: [ANKGlyph] = {
        var t = [ANKGlyph](repeating: .blank, count: 256)
        let controls = ["SH", "SX", "EX", "ET", "EQ", "AK", "BL", "BS", "HT", "LF", "VT", "FF", "CR", "SO",
                        "SI", "DE", "D1", "D2", "D3", "D4", "NK", "SN", "EB", "CN", "EM", "SB", "EC"]
        for (i, name) in controls.enumerated() { t[0x01 + i] = .control(name) }
        for (i, arrow) in ["→", "←", "↑", "↓"].enumerated() { t[0x1C + i] = .latin(arrow) }

        for code in 0x21...0x7E { t[code] = .latin(String(UnicodeScalar(UInt8(code)))) }
        t[0x5C] = .latin("¥")
        t[0x7E] = .latin("‾")
        t[0x80] = .latin("\\")
        t[0x81] = .latin("~")
        t[0x82] = .latin("¦")

        // Hiragana occupy the codes JIS X 0201 leaves free.
        let hiragana: [(Int, String)] = [
            (0x86, "をぁぃぅぇぉゃゅょっ"), (0x91, "あいうえおかきくけこさしすせそ"),
            (0xE0, "たちつてとなにぬねのはひふへほま"), (0xF0, "みむめもやゆよらりるれろわん"),
        ]
        for (start, run) in hiragana {
            for (i, ch) in run.enumerated() { t[start + i] = .kana(full: String(ch), half: nil) }
        }

        // JIS X 0201 katakana and punctuation, $A1-$DF = U+FF61-U+FF9F.
        for code in 0xA1...0xDF {
            let half = String(UnicodeScalar(UInt32(0xFF61 + code - 0xA1))!)
            let full = half.applyingTransform(.fullwidthToHalfwidth, reverse: true) ?? half
            t[code] = .kana(full: full, half: half)
        }
        return t
    }()
}

// MARK: - Rasterizer

/// Draws one glyph at a time into a supersampled grayscale bitmap and reduces
/// it to a 1-bit cell.
private final class Rasterizer {
    let width: Int
    let height: Int
    let bytesPerRow: Int
    var bytesPerGlyph: Int { bytesPerRow * height }

    private let scale = 4
    private let context: CGContext
    private let pixels: UnsafeMutablePointer<UInt8>

    init(width: Int, height: Int) {
        self.width = width
        self.height = height
        bytesPerRow = (width + 7) / 8
        let w = width * scale, h = height * scale
        pixels = .allocate(capacity: w * h)
        pixels.initialize(repeating: 0, count: w * h)
        context = CGContext(data: pixels, width: w, height: h, bitsPerComponent: 8, bytesPerRow: w,
                            space: CGColorSpaceCreateDeviceGray(),
                            bitmapInfo: CGImageAlphaInfo.none.rawValue)!
        context.scaleBy(x: CGFloat(scale), y: CGFloat(scale))
        context.setShouldAntialias(true)
        context.setShouldSmoothFonts(false)
        context.setFillColor(gray: 1, alpha: 1)
    }

    deinit { pixels.deallocate() }

    // MARK: Glyph kinds

    /// A full-width character filling a square cell.
    func fullWidth(_ text: String, fonts: Fonts) -> [UInt8] {
        clear()
        let font = emFont(fonts.gothic, height: CGFloat(height))
        draw(text, font: font, scaleX: 1, baseline: descent(font))
        return reduce()
    }

    func ank(_ glyph: ANKGlyph, cell: ANKCell, fonts: Fonts) -> [UInt8] {
        clear()
        let h = CGFloat(height), w = CGFloat(width)
        switch glyph {
        case .blank:
            return [UInt8](repeating: 0, count: bytesPerGlyph)

        case .control(let name):
            return controlGlyph(name)

        case .latin(let text) where !cell.isHalfWidth:
            // Square cells take the full-width form from the Japanese face,
            // which is drawn to fill an em square.
            let full = text.applyingTransform(.fullwidthToHalfwidth, reverse: true) ?? text
            let font = emFont(fonts.gothic, height: h)
            draw(full, font: font, scaleX: 1, baseline: descent(font))
            return reduce(faint: height <= 8 ? 0.15 : 0.25)

        case .latin(let text):
            // Half-width cells: the monospaced face, its cap height about 65%
            // of the cell, squeezed only when wider than the cell.
            let font = fonts.latin(h * 0.88)
            let advance = lineWidth(text, font: font)
            let scaleX = advance > w ? w / advance : 1
            draw(text, font: font, scaleX: scaleX, baseline: h * 0.2)
            return reduce()

        case .kana(let full, let half):
            let font = emFont(fonts.gothic, height: h)
            if cell.isHalfWidth, let half {
                draw(half, font: font, scaleX: 1, baseline: descent(font))
            } else {
                draw(full, font: font, scaleX: cell.isHalfWidth ? 0.5 : w / h, baseline: descent(font))
            }
            return reduce()
        }
    }

    // MARK: Drawing

    private func clear() {
        memset(pixels, 0, width * scale * height * scale)
    }

    /// The gothic face sized so its ascent plus descent spans `height`.
    private func emFont(_ make: (CGFloat) -> CTFont, height: CGFloat) -> CTFont {
        let probe = make(100)
        let em = (CTFontGetAscent(probe) + CTFontGetDescent(probe)) / 100
        return make(height / max(em, 0.5))
    }

    private func descent(_ font: CTFont) -> CGFloat { CTFontGetDescent(font) }

    private func line(_ text: String, font: CTFont) -> CTLine {
        let attributes: [NSAttributedString.Key: Any] = [
            NSAttributedString.Key(kCTFontAttributeName as String): font,
            NSAttributedString.Key(kCTForegroundColorFromContextAttributeName as String): true,
        ]
        return CTLineCreateWithAttributedString(NSAttributedString(string: text, attributes: attributes))
    }

    private func lineWidth(_ text: String, font: CTFont) -> CGFloat {
        CGFloat(CTLineGetTypographicBounds(line(text, font: font), nil, nil, nil))
    }

    /// Draws `text` centred horizontally, its baseline `baseline` cell pixels
    /// above the bottom edge.
    private func draw(_ text: String, font: CTFont, scaleX: CGFloat, baseline: CGFloat) {
        let ctLine = line(text, font: font)
        let advance = CGFloat(CTLineGetTypographicBounds(ctLine, nil, nil, nil)) * scaleX
        let x = (CGFloat(width) - advance) / 2
        context.textMatrix = CGAffineTransform(a: scaleX, b: 0, c: 0, d: 1, tx: x, ty: baseline)
        CTLineDraw(ctLine, context)
    }

    /// Reduces the supersampled bitmap to 1 bit a pixel. A pixel is set when
    /// it is nearly covered, or when it is the strongest pixel across a thin
    /// stroke: a stroke that falls between two pixels then stays one pixel
    /// wide instead of doubling, as in a hand-drawn bitmap font.
    private func reduce(solid: Float = 0.75, faint: Float = 0.3) -> [UInt8] {
        var coverage = [Float](repeating: 0, count: width * height)
        let rowStride = width * scale
        let norm = 1 / Float(255 * scale * scale)
        for y in 0..<height {
            for x in 0..<width {
                var sum = 0
                for sy in 0..<scale {
                    let base = (y * scale + sy) * rowStride + x * scale
                    for sx in 0..<scale { sum += Int(pixels[base + sx]) }
                }
                coverage[y * width + x] = Float(sum) * norm
            }
        }
        func c(_ x: Int, _ y: Int) -> Float {
            x < 0 || y < 0 || x >= width || y >= height ? 0 : coverage[y * width + x]
        }
        var out = [UInt8](repeating: 0, count: bytesPerGlyph)
        for y in 0..<height {
            for x in 0..<width {
                let v = c(x, y)
                guard v >= faint else { continue }
                // Ties go to the left or upper pixel.
                let acrossVertical = v > c(x - 1, y) && v >= c(x + 1, y)
                let acrossHorizontal = v > c(x, y - 1) && v >= c(x, y + 1)
                if v >= solid || acrossVertical || acrossHorizontal {
                    out[y * bytesPerRow + x / 8] |= 0x80 >> UInt8(x % 8)
                }
            }
        }
        return out
    }

    // MARK: Control-code abbreviations

    /// Two letters from a 3x5 pixel font, the first at the top left and the
    /// second at the bottom right, as in the X68000's own ROM.
    private func controlGlyph(_ name: String) -> [UInt8] {
        var out = [UInt8](repeating: 0, count: bytesPerGlyph)
        let sy = 1
        let letters = Array(name)
        let top = max(0, height / 2 - 5)
        let positions = [(width >= 12 ? 1 : 0, top), (width / 2, min(height - 5, top + 5))]
        for (letter, origin) in zip(letters, positions) {
            guard let rows = MiniFont.rows[letter] else { continue }
            for (ry, bits) in rows.enumerated() {
                for rx in 0..<3 where bits & (0b100 >> rx) != 0 {
                    let x = origin.0 + rx
                    for dy in 0..<sy {
                        let y = origin.1 + ry * sy + dy
                        guard x < width, y >= 0, y < height else { continue }
                        out[y * bytesPerRow + x / 8] |= 0x80 >> UInt8(x % 8)
                    }
                }
            }
        }
        return out
    }
}

/// A 3x5 pixel font covering the letters of the control-code abbreviations.
private enum MiniFont {
    static let rows: [Character: [UInt8]] = [
        "A": [0b010, 0b101, 0b111, 0b101, 0b101],
        "B": [0b110, 0b101, 0b110, 0b101, 0b110],
        "C": [0b011, 0b100, 0b100, 0b100, 0b011],
        "D": [0b110, 0b101, 0b101, 0b101, 0b110],
        "E": [0b111, 0b100, 0b110, 0b100, 0b111],
        "F": [0b111, 0b100, 0b110, 0b100, 0b100],
        "H": [0b101, 0b101, 0b111, 0b101, 0b101],
        "I": [0b111, 0b010, 0b010, 0b010, 0b111],
        "K": [0b101, 0b101, 0b110, 0b101, 0b101],
        "L": [0b100, 0b100, 0b100, 0b100, 0b111],
        "M": [0b101, 0b111, 0b111, 0b101, 0b101],
        "N": [0b101, 0b111, 0b111, 0b111, 0b101],
        "O": [0b010, 0b101, 0b101, 0b101, 0b010],
        "Q": [0b010, 0b101, 0b101, 0b110, 0b011],
        "R": [0b110, 0b101, 0b110, 0b101, 0b101],
        "S": [0b011, 0b100, 0b010, 0b001, 0b110],
        "T": [0b111, 0b010, 0b010, 0b010, 0b010],
        "V": [0b101, 0b101, 0b101, 0b101, 0b010],
        "X": [0b101, 0b101, 0b010, 0b101, 0b101],
        "1": [0b010, 0b110, 0b010, 0b010, 0b111],
        "2": [0b110, 0b001, 0b010, 0b100, 0b111],
        "3": [0b110, 0b001, 0b010, 0b001, 0b110],
        "4": [0b101, 0b101, 0b111, 0b001, 0b001],
    ]
}
