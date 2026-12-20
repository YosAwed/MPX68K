//
//  SharpIPLROMDownload.swift
//  MPX68K
//
//  Fetches the IPL-ROM that Sharp released free of charge (X68000 EXPERT,
//  version 1.0) from X68000 LIBRARY, for users who have no IPLROM.DAT.
//
//  The ROM is not shipped with the app. Its licence (許諾条件.txt, in the
//  archive) lets users run it on X-series machines and their emulators and
//  forbids any commercial distribution, so the user downloads it to their own
//  device and agrees to that licence before it is saved.
//
//  The site serves the archive over plain HTTP only (its HTTPS certificate is
//  self-signed), so the ROM and licence are checked against fixed SHA-256 digests and
//  used only when both match. retropc.net is the one HTTP exception in
//  Info.plist (NSAppTransportSecurity).
//

import CryptoKit
import Foundation

enum SharpIPLROMDownload {
    static let archiveURL = URL(string: "http://retropc.net/x68000/software/sharp/x68bios/X68BIOSE.LZH")!
    static let archiveName = "X68BIOSE.LZH"
    /// IPLROM.DAT in X68BIOSE.LZH: IPL-ROM 1.0, 131,072 bytes.
    static let iplROMSHA256 = "8ead1d0f4ebb9c59a7fa118596f819e191c310442a00c56ab5ec5e9e7a189677"
    private static let termsSHA256 = "6d8e254081388c32d748757327313aa831efd7fc785b24678d770be9efbaf00f"
    /// Where the licence is saved next to the ROM, as the licence asks it to
    /// accompany copies.
    static let termsFilename = "IPLROM_許諾条件.txt"

    /// The archive is about 67 KB; anything much larger is not it.
    private static let maxArchiveSize = 1 << 20

    struct Package {
        let iplROM: Data
        let terms: String
    }

    enum Failure: LocalizedError {
        case network(String)
        case http(Int)
        case tooLarge
        case archive(String)
        case missingROM
        case invalidTerms
        case checksumMismatch
        case alreadyInstalled
        case conflictingTerms
        case cannotSave

        var errorDescription: String? {
            switch self {
            case .network(let message): return "ダウンロードできませんでした（\(message)）。"
            case .http(let status): return "サーバーがエラーを返しました（HTTP \(status)）。"
            case .tooLarge: return "ダウンロードしたファイルが想定より大きいため使いません。"
            case .archive(let message): return "アーカイブを展開できませんでした（\(message)）。"
            case .missingROM: return "アーカイブに IPLROM.DAT が入っていません。"
            case .invalidTerms:
                return "許諾条件を確認できないため、IPL-ROM は保存しません。"
            case .checksumMismatch:
                return "取得した IPLROM.DAT が想定の内容と一致しないため使いません。配布ファイルが変わったか、通信途中で書き換えられた可能性があります。"
            case .alreadyInstalled:
                return "MPX68K フォルダに IPLROM.DAT が既にあります。移動または削除してからやり直してください。"
            case .conflictingTerms:
                return "既存の許諾条件ファイルが配布版と異なるため、上書きせずに中止しました。"
            case .cannotSave: return "MPX68K フォルダに保存できませんでした。"
            }
        }
    }

    static func download(session: URLSession = .shared) async throws -> Package {
        var request = URLRequest(url: archiveURL, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: 30)
        request.setValue("MPX68K", forHTTPHeaderField: "User-Agent")
        var data = Data()
        do {
            let (bytes, response) = try await session.bytes(for: request)
            defer { bytes.task.cancel() }
            if let http = response as? HTTPURLResponse, !(200..<300).contains(http.statusCode) {
                throw Failure.http(http.statusCode)
            }
            guard response.expectedContentLength <= Int64(maxArchiveSize) else { throw Failure.tooLarge }
            for try await byte in bytes {
                guard data.count < maxArchiveSize else { throw Failure.tooLarge }
                data.append(byte)
            }
        } catch let failure as Failure {
            throw failure
        } catch {
            throw Failure.network(error.localizedDescription)
        }
        return try extract(data)
    }

    /// Unpacks the archive and checks the ROM. Separate from the download so
    /// it can be tested against a local copy.
    static func extract(_ archiveData: Data) throws -> Package {
        guard archiveData.count <= maxArchiveSize else { throw Failure.tooLarge }
        let archive: LZHArchive
        do {
            archive = try LZHArchive(archiveData, maxEntrySize: maxArchiveSize, maxTotalSize: maxArchiveSize)
        } catch {
            throw Failure.archive(error.localizedDescription)
        }
        guard let rom = archive.entry(named: "IPLROM.DAT")?.data else { throw Failure.missingROM }
        let digest = SHA256.hash(data: rom).map { String(format: "%02x", $0) }.joined()
        guard digest == iplROMSHA256 else { throw Failure.checksumMismatch }

        // Verify the original Shift-JIS bytes before presenting the agreement.
        guard let rawTerms = archive.entry(named: "許諾条件.txt")?.data,
              SHA256.hash(data: rawTerms).map({ String(format: "%02x", $0) }).joined() == termsSHA256,
              let terms = String(data: rawTerms, encoding: .shiftJIS) else {
            throw Failure.invalidTerms
        }
        return Package(iplROM: rom, terms: terms)
    }
}
