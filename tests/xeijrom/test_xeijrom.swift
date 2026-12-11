import Foundation

// Host checks for XEIJROMImage (no ROM files needed).

func makeUnifiedROM(
    sp: UInt32 = 0x0000_2000,
    pc: UInt32 = 0x00FF_0038,
    withSCSIIn: Bool = true
) -> Data {
    var bytes = [UInt8]((0..<XEIJROMImage.size).map { UInt8(truncatingIfNeeded: $0 &* 13 &+ 5) })

    // Write reset vectors at $FF0000 (offset 0xF0000)
    func putU32(_ val: UInt32, at offset: Int) {
        bytes[offset + 0] = UInt8((val >> 24) & 0xFF)
        bytes[offset + 1] = UInt8((val >> 16) & 0xFF)
        bytes[offset + 2] = UInt8((val >> 8) & 0xFF)
        bytes[offset + 3] = UInt8(val & 0xFF)
    }
    putU32(sp, at: 0xF0000)
    putU32(pc, at: 0xF0004)

    if withSCSIIn {
        let sig = Array("SCSIIN".utf8)
        for (i, b) in sig.enumerated() {
            bytes[XEIJROMImage.extRomOffset + XEIJROMImage.scsiInSignatureOffset + i] = b
        }
    } else {
        // Ensure no accidental "SCSIIN" signature at $FC0024
        bytes[XEIJROMImage.extRomOffset + XEIJROMImage.scsiInSignatureOffset] = 0x00
    }
    return Data(bytes)
}

func expectFailure(_ data: Data, _ problem: XEIJROMImage.Problem, _ name: String) {
    guard case .failure(let got) = XEIJROMImage.split(data), got == problem else {
        fatalError("FAIL: \(name)")
    }
    print("PASS: \(name)")
}

@main
struct XEIJROMChecks {
    static func main() {
        // 1MB image with SCSIINROM at $FC0000-$FC1FFF: stripped to $FF while keeping $FC2000-$FDFFFF.
        let withSCSIIn = makeUnifiedROM(withSCSIIn: true)
        guard case .success(let split1) = XEIJROMImage.split(withSCSIIn),
              split1.cgrom.count == XEIJROMImage.cgromSize,
              split1.extROM.count == XEIJROMImage.extRomSize,
              split1.iplROM.count == XEIJROMImage.iplRomSize,
              split1.strippedSCSIInROM == true,
              split1.cgrom == withSCSIIn[0..<XEIJROMImage.cgromSize],
              split1.extROM.prefix(XEIJROMImage.scsiInRomSize).allSatisfy({ $0 == 0xFF }),
              split1.extROM.suffix(from: XEIJROMImage.scsiInRomSize) ==
                withSCSIIn[(XEIJROMImage.extRomOffset + XEIJROMImage.scsiInRomSize)..<XEIJROMImage.iplRomOffset],
              split1.iplROM == withSCSIIn[XEIJROMImage.iplRomOffset..<XEIJROMImage.size] else {
            fatalError("FAIL: 1MB XEIJROM with SCSIIN is split and $FC0000-$FC1FFF is masked")
        }
        print("PASS: 1MB XEIJROM with SCSIIN is split and $FC0000-$FC1FFF is masked")

        // 1MB image without SCSIINROM: $FC0000-$FDFFFF preserved verbatim.
        let withoutSCSIIn = makeUnifiedROM(withSCSIIn: false)
        guard case .success(let split2) = XEIJROMImage.split(withoutSCSIIn),
              split2.strippedSCSIInROM == false,
              split2.extROM == withoutSCSIIn[XEIJROMImage.extRomOffset..<XEIJROMImage.iplRomOffset] else {
            fatalError("FAIL: 1MB XEIJROM without SCSIIN preserves $FC0000-$FDFFFF verbatim")
        }
        print("PASS: 1MB XEIJROM without SCSIIN preserves $FC0000-$FDFFFF verbatim")

        expectFailure(Data(repeating: 0xAA, count: 0x20000), .wrongSize(0x20000),
                      "128KB standard IPLROM size is rejected")
        expectFailure(Data(repeating: 0xFF, count: XEIJROMImage.size), .blank,
                      "blank 1MB image is rejected")
        expectFailure(makeUnifiedROM(sp: 0, pc: 0x00FF_0038), .invalidVectors(sp: 0, pc: 0x00FF_0038),
                      "zero SP vector is rejected")
        expectFailure(makeUnifiedROM(sp: 0x0000_2000, pc: 0x0010_0000), .invalidVectors(sp: 0x0000_2000, pc: 0x0010_0000),
                      "out-of-ROM PC vector is rejected")
        expectFailure(makeUnifiedROM(sp: 0x0000_2000, pc: 0x00FF_0039), .invalidVectors(sp: 0x0000_2000, pc: 0x00FF_0039),
                      "odd PC vector is rejected")

        // Optional real dump check (not in CI).
        if let path = ProcessInfo.processInfo.environment["XEIJROM"],
           let data = FileManager.default.contents(atPath: path) {
            guard case .success(let split) = XEIJROMImage.split(data),
                  split.cgrom.count == XEIJROMImage.cgromSize,
                  split.extROM.count == XEIJROMImage.extRomSize,
                  split.iplROM.count == XEIJROMImage.iplRomSize else {
                fatalError("FAIL: real XEIJROM.DAT at \(path) is accepted")
            }
            print("PASS: real XEIJROM.DAT is accepted (strippedSCSIInROM=\(split.strippedSCSIInROM))")
        }
        print("all tests passed")
    }
}
