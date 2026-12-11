import Foundation

/// Parses and validates a 1MB XEiJ unified ROM image (`XEIJROM.DAT`), covering
/// the full X68000 `$F00000-$FFFFFF` ROM address space:
/// - `$F00000-$FBFFFF` (`0x00000-0xBFFFF`, 768KB): CGROM
/// - `$FC0000-$FDFFFF` (`0xC0000-0xDFFFF`, 128KB): Extended ROM
///   (`$FC0000-$FC1FFF`: optional SCSIINROM, `$FC2000-$FDFFFF`: ROM Human /
///    ROM FLOAT / ROM Debugger)
/// - `$FE0000-$FFFFFF` (`0xE0000-0xFFFFF`, 128KB): IPLROM + BIOS
enum XEIJROMImage {
    static let filename = "XEIJROM.DAT"
    static let size = 0x100000
    static let cgromOffset = 0x00000
    static let cgromSize = 0xC0000
    static let extRomOffset = 0xC0000
    static let extRomSize = 0x20000
    static let iplRomOffset = 0xE0000
    static let iplRomSize = 0x20000

    static let scsiInRomSize = 0x2000
    static let scsiInSignatureOffset = 0x24
    static let scsiInSignature = Array("SCSIIN".utf8)

    struct SplitImage: Equatable {
        let cgrom: Data
        let extROM: Data
        let iplROM: Data
        let strippedSCSIInROM: Bool
    }

    enum Problem: Error, Equatable {
        case wrongSize(Int)
        case blank
        case invalidVectors(sp: UInt32, pc: UInt32)
    }

    static func split(_ data: Data) -> Result<SplitImage, Problem> {
        guard data.count == size else {
            return .failure(.wrongSize(data.count))
        }
        let bytes = [UInt8](data)
        if let first = bytes.first, !bytes.contains(where: { $0 != first }) {
            return .failure(.blank)
        }

        // Verify 68000 reset vectors at $FF0000 (offset 0xF0000): SSP and PC.
        let sp = readBigEndianUInt32(bytes, at: 0xF0000)
        let pc = readBigEndianUInt32(bytes, at: 0xF0004)
        let validSP = sp != 0 && sp != 0xFFFF_FFFF
        let validPC = pc >= 0x00FC_0000 && pc <= 0x00FF_FFFF && (pc & 1) == 0
        guard validSP && validPC else {
            return .failure(.invalidVectors(sp: sp, pc: pc))
        }

        let cgrom = Data(bytes[cgromOffset..<(cgromOffset + cgromSize)])
        var extBytes = Array(bytes[extRomOffset..<(extRomOffset + extRomSize)])
        let iplROM = Data(bytes[iplRomOffset..<(iplRomOffset + iplRomSize)])

        // MPX68K emulates a SASI motherboard ($E9602D reads 0x00) plus optional
        // external CZ-6BS1 SCSI at $EA0000. XEiJ IPLROM 1.6 checks $FC0024 on
        // SASI machines and halts with "SCSIINROM is not required" if "SCSIIN"
        // is present. Clear only the 8KB $FC0000-$FC1FFF built-in SCSI ROM
        // window to $FF so ROM Human / FLOAT / Debugger in $FC2000-$FDFFFF stay
        // intact.
        var strippedSCSIInROM = false
        if hasSignature(scsiInSignature, in: extBytes, at: scsiInSignatureOffset) {
            for i in 0..<scsiInRomSize {
                extBytes[i] = 0xFF
            }
            strippedSCSIInROM = true
        }

        return .success(SplitImage(
            cgrom: cgrom,
            extROM: Data(extBytes),
            iplROM: iplROM,
            strippedSCSIInROM: strippedSCSIInROM
        ))
    }

    private static func readBigEndianUInt32(_ bytes: [UInt8], at offset: Int) -> UInt32 {
        (UInt32(bytes[offset]) << 24) |
        (UInt32(bytes[offset + 1]) << 16) |
        (UInt32(bytes[offset + 2]) << 8) |
        UInt32(bytes[offset + 3])
    }

    private static func hasSignature(_ sig: [UInt8], in bytes: [UInt8], at offset: Int) -> Bool {
        bytes.count >= offset + sig.count && Array(bytes[offset..<(offset + sig.count)]) == sig
    }
}
