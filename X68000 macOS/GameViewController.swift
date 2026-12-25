//
//  GameViewController.swift
//  X68000 macOS
//
//  Created by GOROman on 2020/03/28.
//  Copyright © 2020 GOROman/Awed. All rights reserved.
//

import Cocoa
import SpriteKit
import GameplayKit
import UniformTypeIdentifiers
import AVFoundation

// MARK: - Serial Communication Support

public enum SCCMode: Int32 {
    case mouseOnly = 0
    case serialPTY = 1
    case serialTCP = 2
    case serialFile = 3
    case serialTCPServer = 4
}

// SCC Function declarations
@_silgen_name("SCC_Init") func SCC_Init()
@_silgen_name("SCC_SetMode") func SCC_SetMode(_ mode: Int32, _ config: UnsafePointer<CChar>?) -> Int32
@_silgen_name("SCC_CloseSerial") func SCC_CloseSerial()
@_silgen_name("SCC_GetSlavePath") func SCC_GetSlavePath() -> UnsafePointer<CChar>?

private final class ScreenRecorder {
    private let writer: AVAssetWriter
    private let input: AVAssetWriterInput
    private let audioInput: AVAssetWriterInput
    private let adaptor: AVAssetWriterInputPixelBufferAdaptor
    private let width: Int
    private let height: Int
    private let frameRate: Int32
    private let audioSampleRate: Int
    private let audioQueue = DispatchQueue(label: "MPX68K.ScreenRecorder.audio")
    private let audioFormatDescription: CMAudioFormatDescription
    private var sourceRowBytes = 0
    private var sourceOffsets: [Int] = []
    private var frameIndex: Int64 = 0
    private var audioFrameIndex: Int64 = 0
    private var timer: Timer?
    private var completion: ((Result<URL, Error>) -> Void)?
    private var isStopping = false

    var outputURL: URL {
        writer.outputURL
    }

    init(url: URL, width: Int, height: Int, frameRate: Int32, audioSampleRate: Int) throws {
        self.width = width
        self.height = height
        self.frameRate = frameRate
        self.audioSampleRate = audioSampleRate

        if FileManager.default.fileExists(atPath: url.path) {
            try FileManager.default.removeItem(at: url)
        }

        writer = try AVAssetWriter(outputURL: url, fileType: .mov)
        let settings: [String: Any] = [
            AVVideoCodecKey: AVVideoCodecType.h264,
            AVVideoWidthKey: width,
            AVVideoHeightKey: height,
            AVVideoCompressionPropertiesKey: [
                AVVideoAverageBitRateKey: max(2_000_000, width * height * 12),
                AVVideoExpectedSourceFrameRateKey: frameRate
            ]
        ]
        input = AVAssetWriterInput(mediaType: .video, outputSettings: settings)
        input.expectsMediaDataInRealTime = true

        let audioSettings: [String: Any] = [
            AVFormatIDKey: kAudioFormatMPEG4AAC,
            AVSampleRateKey: audioSampleRate,
            AVNumberOfChannelsKey: 2,
            AVEncoderBitRateKey: 128_000
        ]
        audioInput = AVAssetWriterInput(mediaType: .audio, outputSettings: audioSettings)
        audioInput.expectsMediaDataInRealTime = true

        var audioDescription = AudioStreamBasicDescription(
            mSampleRate: Float64(audioSampleRate),
            mFormatID: kAudioFormatLinearPCM,
            mFormatFlags: kLinearPCMFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked,
            mBytesPerPacket: 4,
            mFramesPerPacket: 1,
            mBytesPerFrame: 4,
            mChannelsPerFrame: 2,
            mBitsPerChannel: 16,
            mReserved: 0
        )
        var formatDescription: CMAudioFormatDescription?
        let formatStatus = CMAudioFormatDescriptionCreate(allocator: kCFAllocatorDefault,
                                                          asbd: &audioDescription,
                                                          layoutSize: 0,
                                                          layout: nil,
                                                          magicCookieSize: 0,
                                                          magicCookie: nil,
                                                          extensions: nil,
                                                          formatDescriptionOut: &formatDescription)
        guard formatStatus == noErr, let formatDescription = formatDescription else {
            throw NSError(domain: "MPX68K.ScreenRecorder", code: 3, userInfo: [
                NSLocalizedDescriptionKey: "Cannot create audio format description"
            ])
        }
        audioFormatDescription = formatDescription

        let attributes: [String: Any] = [
            kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA,
            kCVPixelBufferWidthKey as String: width,
            kCVPixelBufferHeightKey as String: height,
            kCVPixelBufferIOSurfacePropertiesKey as String: [:]
        ]
        adaptor = AVAssetWriterInputPixelBufferAdaptor(assetWriterInput: input,
                                                       sourcePixelBufferAttributes: attributes)

        guard writer.canAdd(input) else {
            throw NSError(domain: "MPX68K.ScreenRecorder", code: 1, userInfo: [
                NSLocalizedDescriptionKey: "Cannot add video input"
            ])
        }
        writer.add(input)

        guard writer.canAdd(audioInput) else {
            throw NSError(domain: "MPX68K.ScreenRecorder", code: 4, userInfo: [
                NSLocalizedDescriptionKey: "Cannot add audio input"
            ])
        }
        writer.add(audioInput)
    }

    func start(initialFrame: (data: Data, width: Int, height: Int),
               frameProvider: @escaping () -> (data: Data, width: Int, height: Int)?,
               completion: @escaping (Result<URL, Error>) -> Void) {
        self.completion = completion
        guard writer.startWriting() else {
            let error = writer.error ?? NSError(domain: "MPX68K.ScreenRecorder", code: 2, userInfo: [
                NSLocalizedDescriptionKey: "Cannot start writing recording"
            ])
            completion(.failure(error))
            self.completion = nil
            return
        }
        writer.startSession(atSourceTime: .zero)
        append(initialFrame)
        appendSilentAudio(frameCount: max(1, audioSampleRate / 20))

        AudioStream.recordingTap = { [weak self] samples, frameCount, sampleRate in
            guard sampleRate == self?.audioSampleRate else { return }
            self?.appendAudio(samples, frameCount: frameCount)
        }

        timer = Timer(timeInterval: 1.0 / Double(frameRate), repeats: true) { [weak self] _ in
            guard let self = self, !self.isStopping else { return }
            guard let frame = frameProvider() else { return }
            self.append(frame)
        }
        if let timer = timer {
            RunLoop.main.add(timer, forMode: .common)
        }
    }

    func stop() {
        guard !isStopping else { return }
        isStopping = true
        timer?.invalidate()
        timer = nil
        AudioStream.recordingTap = nil

        input.markAsFinished()
        audioQueue.async { [weak self] in
            guard let self = self else { return }
            self.audioInput.markAsFinished()
            self.writer.finishWriting { [weak self] in
                guard let self = self else { return }
                if let error = self.writer.error {
                    self.completion?(.failure(error))
                } else {
                    self.completion?(.success(self.outputURL))
                    infoLog("Saved screen recording: \(self.outputURL.path)", category: .fileSystem)
                }
                self.completion = nil
            }
        }
    }

    private func append(_ frame: (data: Data, width: Int, height: Int)) {
        guard writer.status == .writing,
              input.isReadyForMoreMediaData,
              (1...1024).contains(frame.width), (1...1024).contains(frame.height),
              frame.data.count == frame.width * frame.height * 4 else { return }

        var pixelBuffer: CVPixelBuffer?
        if let pool = adaptor.pixelBufferPool {
            CVPixelBufferPoolCreatePixelBuffer(nil, pool, &pixelBuffer)
        }
        if pixelBuffer == nil {
            let attributes: [String: Any] = [
                kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA,
                kCVPixelBufferWidthKey as String: width,
                kCVPixelBufferHeightKey as String: height,
                kCVPixelBufferIOSurfacePropertiesKey as String: [:]
            ]
            CVPixelBufferCreate(kCFAllocatorDefault,
                                width,
                                height,
                                kCVPixelFormatType_32BGRA,
                                attributes as CFDictionary,
                                &pixelBuffer)
        }
        guard let pixelBuffer = pixelBuffer else {
            return
        }

        guard fillPixelBuffer(pixelBuffer, from: frame) else { return }

        let time = CMTime(value: frameIndex, timescale: frameRate)
        if adaptor.append(pixelBuffer, withPresentationTime: time) {
            frameIndex += 1
        }
    }

    private func fillPixelBuffer(_ pixelBuffer: CVPixelBuffer,
                                 from frame: (data: Data, width: Int, height: Int)) -> Bool {
        guard CVPixelBufferLockBaseAddress(pixelBuffer, []) == kCVReturnSuccess else { return false }
        defer { CVPixelBufferUnlockBaseAddress(pixelBuffer, []) }
        guard let baseAddress = CVPixelBufferGetBaseAddress(pixelBuffer) else { return false }
        let bytesPerRow = CVPixelBufferGetBytesPerRow(pixelBuffer)

        return frame.data.withUnsafeBytes { (src: UnsafeRawBufferPointer) -> Bool in
            guard let srcBase = src.baseAddress?.assumingMemoryBound(to: UInt8.self) else { return false }
            let dstBase = baseAddress.assumingMemoryBound(to: UInt8.self)
            if frame.width == width && frame.height == height {
                let rowBytes = width * 4
                for y in 0..<height {
                    let srcRow = srcBase.advanced(by: y * rowBytes)
                    let dstRow = dstBase.advanced(by: y * bytesPerRow)
                    var offset = 0
                    while offset < rowBytes {
                        dstRow[offset + 0] = srcRow[offset + 2]
                        dstRow[offset + 1] = srcRow[offset + 1]
                        dstRow[offset + 2] = srcRow[offset + 0]
                        dstRow[offset + 3] = srcRow[offset + 3]
                        offset += 4
                    }
                }
                return true
            }

            // The movie has fixed dimensions even when the CRTC switches modes.
            // Fill the landscape viewport like GameScene, sampling pixel centers.
            if sourceRowBytes != frame.width * 4 {
                sourceRowBytes = frame.width * 4
                sourceOffsets = (0..<width).map { x in
                    ((2 * x + 1) * frame.width / (2 * width)) * 4
                }
            }

            sourceOffsets.withUnsafeBufferPointer { offsets in
                guard let offsetBase = offsets.baseAddress else { return }
                for y in 0..<height {
                    let sourceY = (2 * y + 1) * frame.height / (2 * height)
                    let srcRow = srcBase.advanced(by: sourceY * sourceRowBytes)
                    let dstRow = dstBase.advanced(by: y * bytesPerRow)
                    for x in 0..<width {
                        let si = offsetBase[x]
                        let di = x * 4
                        dstRow[di + 0] = srcRow[si + 2]
                        dstRow[di + 1] = srcRow[si + 1]
                        dstRow[di + 2] = srcRow[si + 0]
                        dstRow[di + 3] = srcRow[si + 3]
                    }
                }
            }
            return true
        }
    }

    private func appendAudio(_ samples: UnsafeRawPointer, frameCount: Int) {
        guard frameCount > 0, !isStopping else { return }

        let byteCount = frameCount * 4
        let pcmData = Data(bytes: samples, count: byteCount)
        audioQueue.async { [weak self] in
            self?.appendAudioData(pcmData, frameCount: frameCount)
        }
    }

    private func appendSilentAudio(frameCount: Int) {
        guard frameCount > 0 else { return }

        let pcmData = Data(count: frameCount * 4)
        audioQueue.async { [weak self] in
            self?.appendAudioData(pcmData, frameCount: frameCount)
        }
    }

    private func appendAudioData(_ pcmData: Data, frameCount: Int) {
        guard audioInput.isReadyForMoreMediaData,
              writer.status == .writing else {
            return
        }

        var blockBuffer: CMBlockBuffer?
        let createStatus = CMBlockBufferCreateWithMemoryBlock(allocator: kCFAllocatorDefault,
                                                              memoryBlock: nil,
                                                              blockLength: pcmData.count,
                                                              blockAllocator: kCFAllocatorDefault,
                                                              customBlockSource: nil,
                                                              offsetToData: 0,
                                                              dataLength: pcmData.count,
                                                              flags: 0,
                                                              blockBufferOut: &blockBuffer)
        guard createStatus == kCMBlockBufferNoErr, let blockBuffer = blockBuffer else { return }

        let replaceStatus = pcmData.withUnsafeBytes { rawBuffer in
            CMBlockBufferReplaceDataBytes(with: rawBuffer.baseAddress!,
                                          blockBuffer: blockBuffer,
                                          offsetIntoDestination: 0,
                                          dataLength: pcmData.count)
        }
        guard replaceStatus == kCMBlockBufferNoErr else { return }

        var timing = CMSampleTimingInfo(duration: CMTime(value: 1, timescale: CMTimeScale(audioSampleRate)),
                                        presentationTimeStamp: CMTime(value: audioFrameIndex,
                                                                      timescale: CMTimeScale(audioSampleRate)),
                                        decodeTimeStamp: .invalid)
        var sampleSize = 4
        var sampleBuffer: CMSampleBuffer?
        let sampleStatus = CMSampleBufferCreateReady(allocator: kCFAllocatorDefault,
                                                     dataBuffer: blockBuffer,
                                                     formatDescription: audioFormatDescription,
                                                     sampleCount: frameCount,
                                                     sampleTimingEntryCount: 1,
                                                     sampleTimingArray: &timing,
                                                     sampleSizeEntryCount: 1,
                                                     sampleSizeArray: &sampleSize,
                                                     sampleBufferOut: &sampleBuffer)
        guard sampleStatus == noErr, let sampleBuffer = sampleBuffer else { return }

        if audioInput.append(sampleBuffer) {
            audioFrameIndex += Int64(frameCount)
        }
    }
}

// MARK: - Custom SKView for Mouse Event Forwarding

class MouseCaptureSKView: SKView {
    
    weak var gameViewController: GameViewController?
    
    override var acceptsFirstResponder: Bool {
        return true
    }
    
    override func mouseDown(with event: NSEvent) {
        infoLog("🖱️ MouseCaptureSKView.mouseDown - forwarding to GameViewController", category: .input)
        gameViewController?.mouseDown(with: event)
        // Don't call super to prevent SKView from handling the event
    }
    
    override func mouseUp(with event: NSEvent) {
        infoLog("🖱️ MouseCaptureSKView.mouseUp - forwarding to GameViewController", category: .input)
        gameViewController?.mouseUp(with: event)
        // Don't call super to prevent SKView from handling the event
    }
    
    override func rightMouseDown(with event: NSEvent) {
        infoLog("🖱️ MouseCaptureSKView.rightMouseDown - forwarding to GameViewController", category: .input)
        gameViewController?.rightMouseDown(with: event)
        // Don't call super to prevent SKView from handling the event
    }
    
    override func rightMouseUp(with event: NSEvent) {
        infoLog("🖱️ MouseCaptureSKView.rightMouseUp - forwarding to GameViewController", category: .input)
        gameViewController?.rightMouseUp(with: event)
        // Don't call super to prevent SKView from handling the event
    }
    
    override func mouseMoved(with event: NSEvent) {
        gameViewController?.mouseMoved(with: event)
        // Don't call super to prevent SKView from handling the event
    }

    override func mouseDragged(with event: NSEvent) {
        gameViewController?.mouseDragged(with: event)
        // Don't call super to prevent SKView from handling the event
    }
    
    override func rightMouseDragged(with event: NSEvent) {
        gameViewController?.rightMouseDragged(with: event)
        // Don't call super to prevent SKView from handling the event
    }

    // Disable default contextual menu only while capture is active
    override func menu(for event: NSEvent) -> NSMenu? {
        if let gc = gameViewController,
           let mc = gc.gameScene?.mouseController,
           mc.isCaptureMode {
            return nil
        }
        return super.menu(for: event)
    }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    // AppKit asks the view registered for the dragged types, not its controller.
    override func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation {
        gameViewController?.draggingEntered(sender) ?? []
    }

    override func draggingUpdated(_ sender: NSDraggingInfo) -> NSDragOperation {
        gameViewController?.draggingUpdated(sender) ?? []
    }

    override func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        gameViewController?.performDragOperation(sender) ?? false
    }
}

class GameViewController: NSViewController {
    
    static weak var shared: GameViewController?
    var gameScene: GameScene?
    
    // Serial Communication Manager wrapper
    internal var currentSerialMode: SCCMode = .mouseOnly
    internal var isSerialConnected: Bool = false
    
    // Mouse tracking for mouse capture mode
    private var mouseTrackingArea: NSTrackingArea?
    private var suppressNextMouseEvent: Bool = false
    private var discardNextDelta: Bool = false
    private var discardDeltaCount: Int = 0
    // Swallow initial noisy deltas after enabling capture
    private var captureSettleUntil: TimeInterval? = nil
    private var didShowInitialDiskPrompt = false
    private var isSelectingBootMedia = false
    private var isWaitingForBootMedia = false
    private var bootMediaTimer: Timer?
    private var bootMediaOverlay: NSVisualEffectView?
    private var bootMediaMessage: NSTextField?
    private var bootMediaButton: NSButton?
    /// The "起動ディスクを選択してください" sheet while it is shown.
    private var bootMediaAlert: NSAlert?
    
    
    
    func load(_ url: URL) {
        // Reduced logging for performance
        // print("🐛 GameViewController.load() called with: \(url.lastPathComponent)")
        // print("🐛 Full path: \(url.path)")
        gameScene?.load(url: url)
    }

    // MARK: - ROM Management
    @MainActor
    func offerROMSetup(_ missing: [String], completion: @escaping (Bool) -> Void) {
        guard let files = gameScene?.fileSystem else { return completion(false) }
        guard !missing.isEmpty else { return completion(true) }
        let needsIPL = missing.contains("IPLROM.DAT")
        let alert = NSAlert()
        alert.messageText = needsIPL ? "IPLROM.DAT を入手しますか？" : "代替フォントを生成しますか？"
        alert.informativeText = needsIPL
            ? "retropc.net からシャープが無償公開した X68000 EXPERT の IPL-ROM 1.0 を取得します。HTTP で受信した ROM を SHA-256 で照合し、保存前に許諾条件を表示します。"
            : "CGROM.DAT が見つかりません。Mac のフォントから代替画像を生成できます。実機とは字形が異なります。次回以降も CGROM.DAT がない場合に使用します。"
        alert.addButton(withTitle: needsIPL ? "ダウンロード" : "生成して使用")
        alert.addButton(withTitle: "ファイルを選択…")
        alert.addButton(withTitle: "キャンセル")
        switch alert.runModal() {
        case .alertSecondButtonReturn:
            promptForMissingROMFiles(missing, completion: completion)
        case .alertFirstButtonReturn:
            guard needsIPL else {
                files.acceptGeneratedCGROM()
                return completion(true)
            }
            Task { @MainActor in
                do {
                    let package = try await SharpIPLROMDownload.download()
                    let terms = NSAlert()
                    terms.messageText = "IPL-ROM の許諾条件"
                    let scroll = NSTextView.scrollableTextView()
                    scroll.frame.size = NSSize(width: 540, height: 320)
                    let view = scroll.documentView as? NSTextView
                    view?.isEditable = false
                    view?.string = package.terms
                    terms.accessoryView = scroll
                    terms.addButton(withTitle: "同意しない")
                    terms.addButton(withTitle: "同意して保存")
                    guard terms.runModal() == .alertSecondButtonReturn else {
                        return completion(false)
                    }
                    try files.installDownloadedIPLROM(package)
                } catch {
                    NSAlert(error: error).runModal()
                }
                offerROMSetup(files.missingROMFilenames(), completion: completion)
            }
        default:
            completion(false)
        }
    }

    func promptForMissingROMFiles(_ missing: [String], completion: @escaping (Bool) -> Void) {
        if !Thread.isMainThread {
            DispatchQueue.main.async { [weak self] in
                self?.promptForMissingROMFiles(missing, completion: completion)
            }
            return
        }
        guard let fileSystem = gameScene?.fileSystem else {
            errorLog("ROM import failed: FileSystem not available", category: .fileSystem)
            completion(false)
            return
        }

        guard !missing.isEmpty else {
            completion(true)
            return
        }

        let openPanel = NSOpenPanel()
        openPanel.title = "Select MPX68K ROM Files"
        openPanel.message = "Select \(missing.joined(separator: " and ")) to import into Documents/MPX68K."
        if #available(macOS 11.0, *) {
            openPanel.allowedContentTypes = [UTType(filenameExtension: "dat") ?? .data]
        } else {
            openPanel.allowedFileTypes = ["dat"]
        }
        openPanel.allowsMultipleSelection = true
        openPanel.canChooseFiles = true
        openPanel.canChooseDirectories = false
        openPanel.treatsFilePackagesAsDirectories = false

        var defaultDirectory: URL?
        let userDocumentsMPX68K = URL(fileURLWithPath: NSHomeDirectory()).appendingPathComponent("Documents/\(FileSystem.documentsDirectoryName)")
        if FileManager.default.fileExists(atPath: userDocumentsMPX68K.path) {
            defaultDirectory = userDocumentsMPX68K
        } else if let userDocuments = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first {
            if FileManager.default.fileExists(atPath: userDocuments.path) {
                defaultDirectory = userDocuments
            }
        } else if let documentsURL = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first {
            defaultDirectory = documentsURL
        }
        if let defaultDir = defaultDirectory {
            openPanel.directoryURL = defaultDir
        }

        let handleResponse: (NSApplication.ModalResponse) -> Void = { [weak self] response in
            guard response == .OK else {
                warningLog("ROM selection cancelled or failed", category: .ui)
                completion(false)
                return
            }

            let urls = openPanel.urls
            var accessed: [URL] = []
            for url in urls {
                if url.startAccessingSecurityScopedResource() {
                    accessed.append(url)
                }
            }
            defer {
                for url in accessed {
                    url.stopAccessingSecurityScopedResource()
                }
            }

            do {
                let imported = try fileSystem.importROMFiles(urls, requiredFilenames: missing)
                let requiredSet = Set(missing.map { $0.uppercased() })
                let remaining = requiredSet.subtracting(imported)
                if !remaining.isEmpty {
                    if remaining == ["CGROM.DAT"], fileSystem.findFileInDocuments("CGROM.DAT") == nil {
                        self?.offerROMSetup(["CGROM.DAT"], completion: completion)
                        return
                    }
                    let remainingList = remaining.sorted().joined(separator: ", ")
                    self?.showROMMissingAlert(remainingList: remainingList) { [weak self] in
                        self?.promptForMissingROMFiles(Array(remaining), completion: completion)
                    }
                    return
                }
                completion(true)
            } catch {
                guard let self else { return completion(false) }
                // A previous file may have succeeded, or another instance may
                // have installed a required ROM while the panel was open.
                let remaining = missing.filter { name in
                    guard let url = fileSystem.findFileInDocuments(name) else { return true }
                    return (try? X68Security.validateROMFile(url)) != true
                }
                guard !remaining.isEmpty else { return completion(true) }
                let alert = NSAlert()
                alert.messageText = "ROM を取り込めませんでした"
                alert.informativeText = error.localizedDescription + "\n未導入: " + remaining.joined(separator: ", ")
                alert.addButton(withTitle: "再選択")
                alert.addButton(withTitle: "キャンセル")
                guard alert.runModal() == .alertFirstButtonReturn else { return completion(false) }
                DispatchQueue.main.async {
                    if remaining == ["CGROM.DAT"], fileSystem.findFileInDocuments("CGROM.DAT") == nil {
                        self.offerROMSetup(remaining, completion: completion)
                    } else {
                        self.promptForMissingROMFiles(remaining, completion: completion)
                    }
                }
            }
        }

        if let window = view.window ?? NSApplication.shared.mainWindow ?? NSApplication.shared.keyWindow {
            openPanel.beginSheetModal(for: window, completionHandler: handleResponse)
        } else {
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.1) { [weak self] in
                if let window = self?.view.window ?? NSApplication.shared.mainWindow ?? NSApplication.shared.keyWindow {
                    openPanel.beginSheetModal(for: window, completionHandler: handleResponse)
                } else {
                    let response = openPanel.runModal()
                    handleResponse(response)
                }
            }
        }
    }

    private func showROMMissingAlert(remainingList: String, completion: @escaping () -> Void) {
        if !Thread.isMainThread {
            DispatchQueue.main.async { [weak self] in
                self?.showROMMissingAlert(remainingList: remainingList, completion: completion)
            }
            return
        }

        let alert = NSAlert()
        alert.messageText = "ROM Files Required"
        alert.informativeText = "ROM files still missing: \(remainingList)."
        alert.alertStyle = .warning
        alert.addButton(withTitle: "OK")

        if let window = view.window ?? NSApplication.shared.mainWindow ?? NSApplication.shared.keyWindow {
            alert.beginSheetModal(for: window) { _ in
                completion()
            }
        } else {
            alert.runModal()
            completion()
        }
    }
    
    // MARK: - ROM Invalid Alert

    func showROMInvalidAlert(error: ROMLoadError) {
        guard Thread.isMainThread else {
            DispatchQueue.main.async { [weak self] in self?.showROMInvalidAlert(error: error) }
            return
        }
        let alert = NSAlert()
        alert.messageText = "ROM ファイルエラー"
        alert.informativeText = error.localizedDescription
        alert.alertStyle = .critical
        alert.addButton(withTitle: "OK")
        if let window = view.window ?? NSApplication.shared.mainWindow ?? NSApplication.shared.keyWindow {
            alert.beginSheetModal(for: window) { _ in }
        } else {
            alert.runModal()
        }
    }

    // MARK: - FDD Management
    @IBAction func openFDDDriveA(_ sender: Any) {
        openFDDForDrive(0)
    }
    
    @IBAction func openFDDDriveB(_ sender: Any) {
        openFDDForDrive(1)
    }
    
    @IBAction func ejectFDDDriveA(_ sender: Any) {
        ejectFDDFromDrive(0)
    }
    
    @IBAction func ejectFDDDriveB(_ sender: Any) {
        ejectFDDFromDrive(1)
    }
    
    private func openFDDForDrive(_ drive: Int) {
        setBootMediaSelectionInProgress(true)
        let appDelegate = NSApplication.shared.delegate as? AppDelegate
        appDelegate?.appendSCSILogPublic("FDD_OPEN enter drive=\(drive) thread=\(Thread.isMainThread ? "main" : "bg")")
        appDelegate?.appendSCSILogPublic("FDD_OPEN before_alloc")
        let openPanel = NSOpenPanel()
        appDelegate?.appendSCSILogPublic("FDD_OPEN after_alloc")
        openPanel.title = "Open FDD Image for Drive \(drive == 0 ? "0" : "1")"
        if #available(macOS 11.0, *) {
            var types: [UTType] = []
            if let dim = UTType(filenameExtension: "dim") { types.append(dim) }
            if let xdf = UTType(filenameExtension: "xdf") { types.append(xdf) }
            if let twoHD = UTType(filenameExtension: "2hd") { types.append(twoHD) }
            if let d88 = UTType(filenameExtension: "d88") { types.append(d88) }
            if types.isEmpty { types = [.data] }
            openPanel.allowedContentTypes = types
        } else {
            openPanel.allowedFileTypes = ["dim", "xdf", "2hd", "d88"]
        }
        openPanel.allowsMultipleSelection = false
        openPanel.canChooseFiles = true
        openPanel.canChooseDirectories = false
        openPanel.treatsFilePackagesAsDirectories = false
        
        // Try to set default directory to user's actual Documents folder first
        var defaultDirectory: URL?
        
        // Priority 1: User's actual Documents/MPX68K folder
        let userDocumentsMPX68K = URL(fileURLWithPath: NSHomeDirectory()).appendingPathComponent("Documents/\(FileSystem.documentsDirectoryName)")
        if FileManager.default.fileExists(atPath: userDocumentsMPX68K.path) {
            defaultDirectory = userDocumentsMPX68K
            // Reduced logging for performance
            // print("🔧 Using user Documents/MPX68K as default: \(userDocumentsMPX68K.path)")
        }
        // Priority 2: User's Documents folder
        else if let userDocuments = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first {
            if FileManager.default.fileExists(atPath: userDocuments.path) {
                defaultDirectory = userDocuments
                // Reduced logging for performance
                // print("🔧 Using user Documents as default: \(userDocuments.path)")
            }
        }
        // Priority 3: Sandboxed Documents folder
        else if let documentsURL = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first {
            defaultDirectory = documentsURL
            // Reduced logging for performance
            // print("🔧 Using sandboxed Documents as default: \(documentsURL.path)")
        }
        
        if let defaultDir = defaultDirectory {
            openPanel.directoryURL = defaultDir
        }
        
        // Reduced logging for performance
        appDelegate?.appendSCSILogPublic("FDD_OPEN configured drive=\(drive)")
        appDelegate?.appendSCSILogPublic("FDD_OPEN begin_call drive=\(drive)")
        openPanel.begin { [weak self] response in
            appDelegate?.appendSCSILogPublic("FDD_OPEN callback response=\(response.rawValue)")
            if response == .OK, let url = openPanel.url {
                infoLog("NSOpenPanel selected file: \(url.path)", category: .fileSystem)
                let accessible = url.startAccessingSecurityScopedResource()
                DispatchQueue.main.async {
                    let result = self?.gameScene?.loadFDDToDrive(url: url, drive: drive)
                        ?? .failure(X68MacError.emulationError("エミュレータが準備できていません。"))
                    if accessible {
                        url.stopAccessingSecurityScopedResource()
                    }
                    self?.finishDiskSelection(result)
                }
            } else {
                debugLog("FDD selection cancelled", category: .ui)
                self?.finishDiskSelection(nil)
            }
        }
        appDelegate?.appendSCSILogPublic("FDD_OPEN begin_returned drive=\(drive)")
    }
    
    private func ejectFDDFromDrive(_ drive: Int) {
        gameScene?.ejectFDDFromDrive(drive)
    }

    
    // MARK: - HDD Management
    @IBAction func openHDD(_ sender: Any) {
        openHDDWithCompletion(slot: 0)
    }

    func openHDD(slot: Int) {
        openHDDWithCompletion(slot: slot)
    }

    private func openHDDWithCompletion(slot: Int) {
        setBootMediaSelectionInProgress(true)
        let openPanel = NSOpenPanel()
        openPanel.title = slot == 0 ? "Open Hard Disk Image" : "Open Hard Disk Image (HD\(slot))"
        
        var allowedTypes: [UTType] = []
        if let hdfType = UTType(filenameExtension: "hdf") { allowedTypes.append(hdfType) }
        if let hdmType = UTType(filenameExtension: "hdm") { allowedTypes.append(hdmType) }
        if allowedTypes.isEmpty {
            let exportedType = UTType(exportedAs: "NANKIN.X68000.1.HDD")
            allowedTypes.append(exportedType)
        }
        
        if #available(macOS 11.0, *) {
            openPanel.allowedContentTypes = allowedTypes
        } else {
            openPanel.allowedFileTypes = ["hdf", "hdm"]
        }
        
        openPanel.allowsOtherFileTypes = false
        openPanel.allowsMultipleSelection = false
        openPanel.canChooseFiles = true
        openPanel.canChooseDirectories = false
        openPanel.treatsFilePackagesAsDirectories = false
        
        var defaultDirectory: URL?
        let userDocumentsMPX68K = URL(fileURLWithPath: NSHomeDirectory()).appendingPathComponent("Documents/\(FileSystem.documentsDirectoryName)")
        if FileManager.default.fileExists(atPath: userDocumentsMPX68K.path) {
            defaultDirectory = userDocumentsMPX68K
        } else if let userDocuments = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first,
                  FileManager.default.fileExists(atPath: userDocuments.path) {
            defaultDirectory = userDocuments
        } else if let documentsURL = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first {
            defaultDirectory = documentsURL
        }
        
        if let defaultDir = defaultDirectory {
            openPanel.directoryURL = defaultDir
        }
        
        openPanel.begin { [weak self] response in
            if response == .OK, let url = openPanel.url {
                infoLog("NSOpenPanel selected HDD file: \(url.path)", category: .fileSystem)
                guard let self = self else { return }
                guard let scene = self.gameScene else {
                    self.finishDiskSelection(.failure(X68MacError.emulationError("エミュレータが準備できていません。")))
                    return
                }
                scene.loadHDD(url: url, slot: slot) { [weak self] result in
                    self?.finishDiskSelection(result)
                }
            } else {
                debugLog("HDD selection cancelled", category: .ui)
                self?.finishDiskSelection(nil)
            }
        }
    }

    private var hasBootMedia: Bool {
        if X68000_IsFDDMounted(0) != 0 || X68000_IsFDDMounted(1) != 0 {
            return true
        }
        // FLOPPY Ukun drives a real floppy drive in place of the images.
        if FUK_IsActive() != 0 {
            return true
        }
        switch X68000_GetStorageBusMode() {
        case 1: return X68000_SCSI_IsMounted(0, 0) != 0
        case 2: return X68000_SCSIU_IsConnected() != 0
        default: return X68000_IsHDDReady(0) != 0
        }
    }

    func promptForBootMediaIfNeeded() {
        guard Thread.isMainThread else {
            DispatchQueue.main.async { [weak self] in self?.promptForBootMediaIfNeeded() }
            return
        }
        guard !didShowInitialDiskPrompt, !hasBootMedia else { return }
        didShowInitialDiskPrompt = true
        isWaitingForBootMedia = true
        showBootMediaStatus()
        // Menu actions and drag-and-drop can mount media outside this picker.
        // Watch only while waiting for the first disk, then stop permanently.
        // bootMediaBecameAvailable, not resumeBootIfMediaMounted: the prompt
        // itself counts as a selection in progress and would block the resume.
        bootMediaTimer = Timer.scheduledTimer(withTimeInterval: 0.25, repeats: true) { [weak self] _ in
            self?.bootMediaBecameAvailable()
        }
        chooseBootMedia()
    }

    private func showBootMediaStatus(error: Error? = nil) {
        guard isWaitingForBootMedia else { return }
        if bootMediaOverlay == nil {
            let overlay = NSVisualEffectView()
            overlay.material = .hudWindow
            overlay.blendingMode = .withinWindow
            overlay.state = .active
            overlay.wantsLayer = true
            overlay.layer?.cornerRadius = 12
            overlay.translatesAutoresizingMaskIntoConstraints = false

            let message = NSTextField(wrappingLabelWithString: "")
            message.alignment = .center
            message.font = .systemFont(ofSize: 16, weight: .medium)
            let button = NSButton(title: "ディスクを選択…", target: self, action: #selector(chooseBootMedia))
            button.bezelStyle = .rounded
            let stack = NSStackView(views: [message, button])
            stack.orientation = .vertical
            stack.spacing = 18
            stack.translatesAutoresizingMaskIntoConstraints = false
            overlay.addSubview(stack)
            view.addSubview(overlay)
            NSLayoutConstraint.activate([
                overlay.centerXAnchor.constraint(equalTo: view.centerXAnchor),
                overlay.centerYAnchor.constraint(equalTo: view.centerYAnchor),
                overlay.widthAnchor.constraint(lessThanOrEqualTo: view.widthAnchor, constant: -32),
                stack.leadingAnchor.constraint(equalTo: overlay.leadingAnchor, constant: 24),
                stack.trailingAnchor.constraint(equalTo: overlay.trailingAnchor, constant: -24),
                stack.topAnchor.constraint(equalTo: overlay.topAnchor, constant: 24),
                stack.bottomAnchor.constraint(equalTo: overlay.bottomAnchor, constant: -24),
                message.widthAnchor.constraint(lessThanOrEqualToConstant: 420)
            ])
            bootMediaOverlay = overlay
            bootMediaMessage = message
            bootMediaButton = button
        }
        if let error = error {
            let detail: String
            if let diskError = error as? X68MacError,
               case .diskImageCorrupted(let reason) = diskError,
               reason.hasPrefix("File is empty:") {
                detail = "ディスクイメージが空（0バイト）です。別のファイルを選択してください。"
            } else {
                detail = error.localizedDescription
            }
            bootMediaMessage?.stringValue = "ディスクを読み込めませんでした。\n\(detail)"
        } else {
            bootMediaMessage?.stringValue = "起動ディスクが未選択です。\nFDD または HDD のディスクイメージを選択してください。"
        }
        bootMediaButton?.isEnabled = !isSelectingBootMedia
    }

    private func setBootMediaSelectionInProgress(_ inProgress: Bool) {
        isSelectingBootMedia = inProgress
        bootMediaButton?.isEnabled = !inProgress
    }

    private func finishDiskSelection(_ result: Result<Void, Error>?) {
        setBootMediaSelectionInProgress(false)
        if let result = result, case .failure(let error) = result {
            if isWaitingForBootMedia {
                showBootMediaStatus(error: error)
            } else {
                handleError(error, context: "Disk load")
            }
        } else {
            showBootMediaStatus()
            resumeBootIfMediaMounted()
        }
    }

    /// Boot media that appears without picking a disk (FLOPPY Ukun connected
    /// from the menu). Closes the boot-disk prompt unless a file picker is
    /// open, and boots. Returns true when this reset the machine.
    @discardableResult
    func bootMediaBecameAvailable() -> Bool {
        guard isWaitingForBootMedia else { return false }
        if bootMediaAlert != nil {
            // Only the prompt is open; it does not own a selection yet.
            setBootMediaSelectionInProgress(false)
        }
        resumeBootIfMediaMounted()
        return !isWaitingForBootMedia
    }

    private func resumeBootIfMediaMounted() {
        guard isWaitingForBootMedia, !isSelectingBootMedia, hasBootMedia else { return }
        isWaitingForBootMedia = false
        // Media mounted from the menu or by drag and drop: the prompt is stale.
        dismissBootMediaAlert()
        bootMediaTimer?.invalidate()
        bootMediaTimer = nil
        bootMediaOverlay?.removeFromSuperview()
        bootMediaOverlay = nil
        bootMediaMessage = nil
        bootMediaButton = nil
        gameScene?.resetSystem()
        view.window?.makeFirstResponder(self)
    }

    /// Closes the boot-disk prompt without acting on it.
    private func dismissBootMediaAlert() {
        guard let alert = bootMediaAlert else { return }
        bootMediaAlert = nil
        if let parent = alert.window.sheetParent {
            parent.endSheet(alert.window, returnCode: .abort)
        }
    }

    @objc private func chooseBootMedia() {
        guard !isSelectingBootMedia else { return }
        if hasBootMedia {
            resumeBootIfMediaMounted()
            return
        }
        setBootMediaSelectionInProgress(true)
        let alert = NSAlert()
        alert.messageText = "起動ディスクを選択してください"
        alert.informativeText = "記録メディアがマウントされていません。FDD 0/1 または HDD を選んでください。"
        alert.alertStyle = .informational
        alert.addButton(withTitle: "FDD 0")
        alert.addButton(withTitle: "FDD 1")
        alert.addButton(withTitle: "HDD")
        alert.addButton(withTitle: "キャンセル")

        let handleResponse: (NSApplication.ModalResponse) -> Void = { [weak self] response in
            if self?.bootMediaAlert === alert { self?.bootMediaAlert = nil }
            // Closed by dismissBootMediaAlert(): whoever closed it owns the selection.
            if response == .abort { return }
            // Let the sheet dismiss before creating the file picker.
            DispatchQueue.main.async { [weak self] in
                switch response {
                case .alertFirstButtonReturn: self?.openFDDForDrive(0)
                case .alertSecondButtonReturn: self?.openFDDForDrive(1)
                case .alertThirdButtonReturn: self?.openHDDWithCompletion(slot: 0)
                default: self?.finishDiskSelection(nil)
                }
            }
        }
        if let window = view.window ?? NSApplication.shared.mainWindow ?? NSApplication.shared.keyWindow {
            bootMediaAlert = alert
            alert.beginSheetModal(for: window, completionHandler: handleResponse)
        } else {
            handleResponse(alert.runModal())
        }
    }

    /// Present an NSOpenPanel for picking a SCSI (.hds) image. Called from
    /// AppDelegate — routed through GameViewController because allocating
    /// NSOpenPanel directly from an AppDelegate (NSObject without a window
    /// context) can hang the remote view service on macOS. The FDD open
    /// panel uses this same pattern and works reliably.
    func presentSCSIOpenPanel(initialDirectoryURL: URL?, scsiID: Int = 0, completion: @escaping (URL?) -> Void) {
        // v12: copy the EXACT pattern the FDD picker uses (which works).
        // No scene pause, no drain, no skView pause, no sheet modal — just
        // allocate NSOpenPanel, configure, and call .begin{} with the
        // completion. The FDD picker is called from the same app, same
        // SKView, same menu dispatch mechanism; if this hangs, the bug is
        // not about our ceremony.
        let appDelegate = NSApplication.shared.delegate as? AppDelegate
        appDelegate?.appendSCSILogPublic("GVC_SCSI v12 enter thread=\(Thread.isMainThread ? "main" : "bg")")

        appDelegate?.appendSCSILogPublic("GVC_SCSI v12 before_alloc")
        let openPanel = NSOpenPanel()
        appDelegate?.appendSCSILogPublic("GVC_SCSI v12 after_alloc")
        openPanel.title = "Open SCSI (ID \(scsiID)) Image"
        if #available(macOS 11.0, *) {
            var types: [UTType] = []
            if let hds = UTType(filenameExtension: "hds") { types.append(hds) }
            if let hdf = UTType(filenameExtension: "hdf") { types.append(hdf) }
            if types.isEmpty { types = [.data] }
            openPanel.allowedContentTypes = types
        } else {
            openPanel.allowedFileTypes = ["hds", "hdf"]
        }
        openPanel.allowsMultipleSelection = false
        openPanel.canChooseFiles = true
        openPanel.canChooseDirectories = false
        openPanel.treatsFilePackagesAsDirectories = false

        if let directoryURL = initialDirectoryURL,
           FileManager.default.fileExists(atPath: directoryURL.path) {
            openPanel.directoryURL = directoryURL
        }
        appDelegate?.appendSCSILogPublic("GVC_SCSI v12 configured")

        appDelegate?.appendSCSILogPublic("GVC_SCSI v12 begin_call")
        openPanel.begin { [weak appDelegate] response in
            appDelegate?.appendSCSILogPublic("GVC_SCSI v12 callback response=\(response.rawValue)")
            if response == .OK, let url = openPanel.url {
                infoLog("NSOpenPanel selected SCSI file: \(url.path)", category: .fileSystem)
                completion(url)
            } else {
                warningLog("SCSI NSOpenPanel cancelled or failed", category: .ui)
                completion(nil)
            }
        }
        appDelegate?.appendSCSILogPublic("GVC_SCSI v12 begin_returned")
    }

    @IBAction func ejectHDD(_ sender: Any) {
        gameScene?.ejectHDD(slot: 0)
    }

    @discardableResult
    func ejectHDD(slot: Int, allowDiscardPrompt: Bool = true) -> Bool {
        return gameScene?.ejectHDD(slot: slot, allowDiscardPrompt: allowDiscardPrompt) ?? false
    }
    
    /// Sizes offered for a new SCSI (ID 0) image, all within what Human68k
    /// 3.02 FORMAT.X can partition.
    static let emptySCSIHDDSizesInMB = [100, 250, 500, 1000]

    /// Ask for a size and a destination, then create an all-zero SCSI image.
    /// The image is left unformatted on purpose: the user initialises it with
    /// FORMAT.X after booting a Human68k floppy.
    func presentCreateEmptySCSIHDD(completion: @escaping (URL?) -> Void) {
        let alert = NSAlert()
        alert.messageText = "空の SCSI ハードディスクを作成"
        alert.informativeText = "容量を選んでください。作成したイメージは SCSI ID 0 にマウントされます。"
        alert.alertStyle = .informational
        for sizeInMB in Self.emptySCSIHDDSizesInMB {
            alert.addButton(withTitle: sizeInMB >= 1000 ? "\(sizeInMB / 1000) GB" : "\(sizeInMB) MB")
        }
        alert.addButton(withTitle: "キャンセル")

        let index = alert.runModal().rawValue - NSApplication.ModalResponse.alertFirstButtonReturn.rawValue
        guard index >= 0 && index < Self.emptySCSIHDDSizesInMB.count else {
            completion(nil)
            return
        }
        let sizeInMB = Self.emptySCSIHDDSizesInMB[index]
        let sizeInBytes = UInt64(sizeInMB) * 1024 * 1024

        let savePanel = NSSavePanel()
        savePanel.title = "SCSI ハードディスクイメージの作成"
        savePanel.allowedContentTypes = [UTType(filenameExtension: "hds") ?? .data]
        savePanel.nameFieldStringValue = "NewSCSI_\(sizeInMB)MB.hds"
        let userDocumentsMPX68K = URL(fileURLWithPath: NSHomeDirectory())
            .appendingPathComponent("Documents/\(FileSystem.documentsDirectoryName)")
        if FileManager.default.fileExists(atPath: userDocumentsMPX68K.path) {
            savePanel.directoryURL = userDocumentsMPX68K
        }

        savePanel.begin { [weak self] response in
            guard response == .OK, let url = savePanel.url else {
                completion(nil)
                return
            }
            do {
                try Self.writeEmptyImage(at: url, sizeInBytes: sizeInBytes)
                infoLog("Empty SCSI HDD created: \(url.lastPathComponent) (\(sizeInMB) MB)", category: .fileSystem)
                completion(url)
            } catch {
                errorLog("Failed to create SCSI HDD image", error: error, category: .fileSystem)
                self?.showCreateSCSIHDDFailure(url: url, error: error)
                completion(nil)
            }
        }
    }

    /// Write a zero-filled file by setting its length, so even a 1 GB image
    /// is created instantly (and sparsely) instead of writing every byte.
    private static func writeEmptyImage(at url: URL, sizeInBytes: UInt64) throws {
        let accessing = url.startAccessingSecurityScopedResource()
        defer {
            if accessing { url.stopAccessingSecurityScopedResource() }
        }
        if FileManager.default.fileExists(atPath: url.path) {
            try FileManager.default.removeItem(at: url)
        }
        guard FileManager.default.createFile(atPath: url.path, contents: nil) else {
            throw CocoaError(.fileWriteUnknown, userInfo: [NSFilePathErrorKey: url.path])
        }
        let handle = try FileHandle(forWritingTo: url)
        defer { try? handle.close() }
        try handle.truncate(atOffset: sizeInBytes)
    }

    private func showCreateSCSIHDDFailure(url: URL, error: Error) {
        let alert = NSAlert()
        alert.messageText = "SCSI ハードディスクイメージを作成できませんでした"
        alert.informativeText = "\(url.lastPathComponent)\n\(error.localizedDescription)"
        alert.alertStyle = .warning
        alert.addButton(withTitle: "OK")
        if let window = view.window {
            alert.beginSheetModal(for: window, completionHandler: nil)
        } else {
            alert.runModal()
        }
    }

    @IBAction func createEmptyHDD(_ sender: Any) {
        // debugLog("Creating empty HDD dialog", category: .ui)
        
        // Step 1: Show size selection alert
        let alert = NSAlert()
        alert.messageText = "Create Empty Hard Disk"
        alert.informativeText = "Select the size for the new hard disk image:"
        alert.alertStyle = .informational
        
        // Add size options (FORMAT.X supports up to 40MB)
        alert.addButton(withTitle: "10 MB")
        alert.addButton(withTitle: "20 MB")
        alert.addButton(withTitle: "40 MB")
        alert.addButton(withTitle: "Cancel")
        
        let response = alert.runModal()
        
        // Check for Cancel button (fourth button)
        if response.rawValue == NSApplication.ModalResponse.alertFirstButtonReturn.rawValue + 3 {
            // debugLog("HDD creation cancelled", category: .ui)
            return
        }
        
        // Determine size based on button selection
        let sizeInMB: Int
        let sizeInBytes: Int
        
        switch response.rawValue {
        case NSApplication.ModalResponse.alertFirstButtonReturn.rawValue:   // 10 MB
            sizeInMB = 10
            sizeInBytes = 10 * 1024 * 1024
        case NSApplication.ModalResponse.alertSecondButtonReturn.rawValue:  // 20 MB
            sizeInMB = 20
            sizeInBytes = 20 * 1024 * 1024
        case NSApplication.ModalResponse.alertThirdButtonReturn.rawValue:   // 40 MB
            sizeInMB = 40
            sizeInBytes = 40 * 1024 * 1024
        default:
            errorLog("Unexpected button response", category: .ui)
            return
        }
        
        infoLog("Selected HDD size: \(sizeInMB) MB (\(sizeInBytes) bytes)", category: .fileSystem)
        
        // Step 2: Show save dialog
        let savePanel = NSSavePanel()
        savePanel.title = "Create Hard Disk Image"
        savePanel.allowedContentTypes = [UTType(filenameExtension: "hdf") ?? .data]
        savePanel.nameFieldStringValue = "NewHDD_\(sizeInMB)MB.hdf"
        
        // Set default directory - same logic as openHDD
        var defaultDirectory: URL?
        
        let userDocumentsMPX68K = URL(fileURLWithPath: NSHomeDirectory()).appendingPathComponent("Documents/\(FileSystem.documentsDirectoryName)")
        if FileManager.default.fileExists(atPath: userDocumentsMPX68K.path) {
            defaultDirectory = userDocumentsMPX68K
        } else {
            let userDocuments = URL(fileURLWithPath: NSHomeDirectory()).appendingPathComponent("Documents")
            if FileManager.default.fileExists(atPath: userDocuments.path) {
                defaultDirectory = userDocuments
            }
        }
        
        if let defaultDir = defaultDirectory {
            savePanel.directoryURL = defaultDir
            // debugLog("Set HDD creation default directory to: \(defaultDir.path)", category: .fileSystem)
        }
        
        savePanel.begin { response in
            guard response == .OK, let url = savePanel.url else {
                warningLog("HDD creation save dialog cancelled", category: .ui)
                return
            }
            
            infoLog("Creating HDD at: \(url.path)", category: .fileSystem)
            
            // Step 3: Create the empty HDD file
            self.gameScene?.createEmptyHDD(at: url, sizeInBytes: sizeInBytes)
        }
    }
    
    // MARK: - Screen Rotation Management
    @IBAction func rotateScreen(_ sender: Any) {
        gameScene?.rotateScreen()
    }
    
    @IBAction func setLandscapeMode(_ sender: Any) {
        gameScene?.setScreenRotation(.landscape)
    }
    
    @IBAction func setPortraitMode(_ sender: Any) {
        gameScene?.setScreenRotation(.portrait)
    }

    @IBAction func takeScreenshot(_ sender: Any) {
        guard let pngData = gameScene?.makeScreenshotPNGData() else {
            showScreenshotAlert(message: "スクリーンショットを作成できませんでした。エミュレータ画面の初期化後にもう一度お試しください。")
            return
        }

        let savePanel = NSSavePanel()
        savePanel.title = "Save Screenshot"
        savePanel.nameFieldStringValue = defaultScreenshotFilename()
        if #available(macOS 11.0, *) {
            savePanel.allowedContentTypes = [.png]
        } else {
            savePanel.allowedFileTypes = ["png"]
        }
        savePanel.canCreateDirectories = true

        if let picturesURL = FileManager.default.urls(for: .picturesDirectory, in: .userDomainMask).first {
            savePanel.directoryURL = picturesURL
        } else if let documentsURL = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first {
            savePanel.directoryURL = documentsURL
        }

        let handleResponse: (NSApplication.ModalResponse) -> Void = { [weak self] response in
            guard response == .OK, let url = savePanel.url else {
                return
            }

            do {
                try pngData.write(to: url, options: .atomic)
                infoLog("Saved screenshot: \(url.path)", category: .fileSystem)
            } catch {
                errorLog("Failed to save screenshot", error: error, category: .fileSystem)
                self?.showScreenshotAlert(message: "スクリーンショットの保存に失敗しました。")
            }
        }

        if let window = view.window ?? NSApplication.shared.mainWindow ?? NSApplication.shared.keyWindow {
            savePanel.beginSheetModal(for: window, completionHandler: handleResponse)
        } else {
            savePanel.begin(completionHandler: handleResponse)
        }
    }

    var isScreenRecording: Bool {
        screenRecorder != nil
    }

    @IBAction func toggleScreenRecording(_ sender: Any) {
        if screenRecorder != nil {
            stopScreenRecording()
        } else {
            beginScreenRecording()
        }
    }

    private var screenRecorder: ScreenRecorder?

    private func beginScreenRecording() {
        let savePanel = NSSavePanel()
        savePanel.title = "Save Recording"
        savePanel.nameFieldStringValue = defaultRecordingFilename()
        if #available(macOS 11.0, *) {
            savePanel.allowedContentTypes = [.quickTimeMovie]
        } else {
            savePanel.allowedFileTypes = ["mov"]
        }
        savePanel.canCreateDirectories = true

        if let moviesURL = FileManager.default.urls(for: .moviesDirectory, in: .userDomainMask).first {
            savePanel.directoryURL = moviesURL
        } else if let picturesURL = FileManager.default.urls(for: .picturesDirectory, in: .userDomainMask).first {
            savePanel.directoryURL = picturesURL
        }

        let handleResponse: (NSApplication.ModalResponse) -> Void = { [weak self] response in
            guard let self = self else { return }
            guard response == .OK, let url = savePanel.url else {
                return
            }

            guard let frame = self.gameScene?.copyCurrentFrameRGBAData(),
                  frame.width > 1, frame.height > 1 else {
                self.showRecordingAlert(message: "録画を開始できませんでした。エミュレータ画面の初期化後にもう一度お試しください。")
                return
            }

            do {
                let audioSampleRate = self.gameScene?.audioSampleRateForRecording ?? 22_050
                let recorder = try ScreenRecorder(url: url,
                                                  width: frame.width,
                                                  height: frame.height,
                                                  frameRate: 30,
                                                  audioSampleRate: audioSampleRate)
                self.screenRecorder = recorder
                recorder.start(initialFrame: frame, frameProvider: { [weak self] in
                    self?.gameScene?.copyCurrentFrameRGBAData()
                }, completion: { [weak self] result in
                    DispatchQueue.main.async {
                        self?.screenRecorder = nil
                        if case .failure(let error) = result {
                            errorLog("Screen recording failed", error: error, category: .fileSystem)
                            self?.showRecordingAlert(message: "録画の保存に失敗しました。")
                        }
                    }
                })
                infoLog("Started screen recording: \(url.path)", category: .fileSystem)
            } catch {
                errorLog("Failed to start screen recording", error: error, category: .fileSystem)
                self.showRecordingAlert(message: "録画を開始できませんでした。")
            }
        }

        if let window = view.window ?? NSApplication.shared.mainWindow ?? NSApplication.shared.keyWindow {
            savePanel.beginSheetModal(for: window, completionHandler: handleResponse)
        } else {
            savePanel.begin(completionHandler: handleResponse)
        }
    }

    private func stopScreenRecording() {
        guard let recorder = screenRecorder else { return }
        recorder.stop()
    }

    private func defaultScreenshotFilename() -> String {
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.dateFormat = "yyyy-MM-dd HH.mm.ss"
        return "MPX68K Screenshot \(formatter.string(from: Date())).png"
    }

    private func defaultRecordingFilename() -> String {
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.dateFormat = "yyyy-MM-dd HH.mm.ss"
        return "MPX68K Recording \(formatter.string(from: Date())).mov"
    }

    private func showScreenshotAlert(message: String) {
        let alert = NSAlert()
        alert.messageText = "Screenshot"
        alert.informativeText = message
        alert.alertStyle = .warning
        alert.addButton(withTitle: "OK")

        if let window = view.window ?? NSApplication.shared.mainWindow ?? NSApplication.shared.keyWindow {
            alert.beginSheetModal(for: window) { _ in }
        } else {
            alert.runModal()
        }
    }

    private func showRecordingAlert(message: String) {
        let alert = NSAlert()
        alert.messageText = "Recording"
        alert.informativeText = message
        alert.alertStyle = .warning
        alert.addButton(withTitle: "OK")

        if let window = view.window ?? NSApplication.shared.mainWindow ?? NSApplication.shared.keyWindow {
            alert.beginSheetModal(for: window) { _ in }
        } else {
            alert.runModal()
        }
    }
    
    // MARK: - Clock Management
    @IBAction func setClock1MHz(_ sender: Any) {
        gameScene?.setCPUClock(1)
    }
    
    @IBAction func setClock10MHz(_ sender: Any) {
        gameScene?.setCPUClock(10)
    }
    
    @IBAction func setClock16MHz(_ sender: Any) {
        gameScene?.setCPUClock(16)
    }
    
    @IBAction func setClock24MHz(_ sender: Any) {
        gameScene?.setCPUClock(24)
    }
    
    @IBAction func setClock40MHz(_ sender: Any) {
        gameScene?.setCPUClock(40)
    }
    
    @IBAction func setClock50MHz(_ sender: Any) {
        gameScene?.setCPUClock(50)
    }
    
    // MARK: - System Management
    @IBAction func resetSystem(_ sender: Any) {
        gameScene?.resetSystem()
    }

    /// Hold OPT.1 and reset: the IPL ignores the boot device in SRAM and
    /// boots with the standard order (floppy first).
    @IBAction func resetSystemHoldingOPT1(_ sender: Any) {
        gameScene?.resetSystem(holding: 0x72)
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        
        // 静的参照を設定
        GameViewController.shared = self
        // debugLog("GameViewController.shared set in viewDidLoad", category: .ui)
        
        // Initialize SCC for serial communication
        SCC_Init()
        
        gameScene = GameScene.newGameScene()
        
        // Configure SKView settings BEFORE presenting scene
        let skView = self.view as! MouseCaptureSKView
        skView.gameViewController = self  // Set reference for event forwarding
        
        // Critical: Set frame synchronization settings first
        skView.preferredFramesPerSecond = 60
        skView.isAsynchronous = false  // Essential for consistent timing
        skView.ignoresSiblingOrder = false // ensure strict zPosition ordering for SKVideoNode/spr layering
        
        // Present the scene AFTER configuration
        skView.presentScene(gameScene)
        
        skView.showsFPS = true
        skView.showsNodeCount = true
        skView.showsDrawCount = true
        
        // Enable keyboard and mouse input for the SKView
        view.window?.makeFirstResponder(self.view)
        
        // Ensure the view accepts mouse events
        view.wantsLayer = true
        
        // ドラッグ&ドロップを有効にする
        setupDragAndDrop()
        
        // 画面回転変更の通知を監視
        NotificationCenter.default.addObserver(
            self,
            selector: #selector(screenRotationChanged(_:)),
            name: .screenRotationChanged,
            object: nil
        )
        
        // アプリ起動時は常に横長ウィンドウサイズでスタート
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.0) {
            self.forceInitialLandscapeWindow()
        }
        
        // Set up window delegate for close events
        DispatchQueue.main.async {
            if let window = self.view.window {
                window.delegate = self
                // debugLog("Window delegate set for close event handling", category: .ui)
            }
        }
    }
    
    private func setupDragAndDrop() {
        view.registerForDraggedTypes([.fileURL])
    }
    
    // MARK: - First Responder and Keyboard Handling
    override var acceptsFirstResponder: Bool {
        return true
    }
    
    override func viewDidAppear() {
        super.viewDidAppear()
        // Ensure the view becomes first responder to receive keyboard and mouse events
        view.window?.makeFirstResponder(self)
        infoLog("GameViewController became first responder", category: .input)
    }
    
    override func keyDown(with event: NSEvent) {
        // Forward keyboard events to the game scene
        gameScene?.keyDown(with: event)
    }
    
    override func keyUp(with event: NSEvent) {
        // Forward keyboard events to the game scene
        gameScene?.keyUp(with: event)
    }

    override func flagsChanged(with event: NSEvent) {
        gameScene?.flagsChanged(with: event)
    }
    
    @objc private func screenRotationChanged(_ notification: Notification) {
        guard let rotation = notification.object as? GameScene.ScreenRotation else { return }
        
        // debugLog("Screen rotation changed to: \(rotation.displayName)", category: .ui)
        
        // ウィンドウサイズを回転に応じて調整
        DispatchQueue.main.async {
            self.adjustWindowSizeForRotation(rotation)
        }
    }
    
    private func adjustWindowSizeForSavedRotation() {
        let userDefaults = UserDefaults.standard
        let isPortrait = userDefaults.bool(forKey: "ScreenRotation_Portrait")
        let savedRotation: GameScene.ScreenRotation = isPortrait ? .portrait : .landscape
        
        // debugLog("Adjusting window size for saved rotation: \(savedRotation.displayName)", category: .ui)
        adjustWindowSizeForRotation(savedRotation)
    }
    
    private func forceInitialLandscapeWindow() {
        // debugLog("Forcing initial landscape window size", category: .ui)
        adjustWindowSizeForRotation(.landscape)
    }
    
    private func adjustWindowSizeForRotation(_ rotation: GameScene.ScreenRotation) {
        guard let window = view.window else { return }
        
        _ = window.frame  // Get current frame for potential future use
        
        // 基本的なX68000解像度（768x512）に基づいて計算
        let baseWidth: CGFloat = 768
        let baseHeight: CGFloat = 512
        
        // 固定的な最適サイズを計算（現在のウィンドウサイズに依存しない）
        let optimalScale: CGFloat = 1.5  // 適度なサイズ倍率
        
        let newContentSize: NSSize
        
        switch rotation {
        case .landscape:
            // 横画面：通常のアスペクト比
            newContentSize = NSSize(
                width: baseWidth * optimalScale,
                height: baseHeight * optimalScale
            )
            
        case .portrait:
            // 縦画面：アスペクト比を反転し、縦長ウィンドウに
            newContentSize = NSSize(
                width: baseHeight * optimalScale,  // 元の高さが新しい幅
                height: baseWidth * optimalScale   // 元の幅が新しい高さ
            )
        }
        
        // ウィンドウの新しい位置を計算（中央に配置）
        let screenFrame = window.screen?.visibleFrame ?? NSRect(x: 0, y: 0, width: 1920, height: 1080)
        let newX = screenFrame.midX - newContentSize.width / 2
        let newY = screenFrame.midY - newContentSize.height / 2
        
        let newFrame = window.frameRect(forContentRect: NSRect(
            x: newX,
            y: newY,
            width: newContentSize.width,
            height: newContentSize.height
        ))
        
        window.setFrame(newFrame, display: true, animate: false)
        
        debugLog("Window size adjusted for \(rotation.displayName): \(newContentSize)", category: .ui)
    }
    
    deinit {
        bootMediaTimer?.invalidate()
        infoLog("GameViewController.deinit - final save", category: .ui)
        // Final save attempt
        gameScene?.saveHDD()
        gameScene?.fileSystem?.saveSRAM()
    }

}

// MARK: - Window Delegate Support
extension GameViewController: NSWindowDelegate {
    func windowDidResignKey(_ notification: Notification) {
        gameScene?.releaseHostKeyboard()
    }
    
    func windowShouldClose(_ sender: NSWindow) -> Bool {
        infoLog("Window is about to close - saving all data", category: .ui)
        
        // Save HDD and SRAM before window closes
        gameScene?.saveHDD()
        gameScene?.fileSystem?.saveSRAM()
        
        return true
    }
    
    func windowWillClose(_ notification: Notification) {
        infoLog("Window will close - final save attempt", category: .ui)
        
        // Final save attempt
        gameScene?.saveHDD()
        gameScene?.fileSystem?.saveSRAM()
    }
}

// MARK: - Drag and Drop Support
extension GameViewController: NSDraggingDestination {
    
    func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation {
        guard let types = sender.draggingPasteboard.types, types.contains(.fileURL) else {
            return []
        }
        
        // ファイルがサポートされた形式かチェック
        if let urls = sender.draggingPasteboard.readObjects(forClasses: [NSURL.self]) as? [URL] {
            for url in urls {
                let ext = url.pathExtension.lowercased()
                if ["dim", "xdf", "2hd", "d88", "hdm", "hdf", "hds"].contains(ext) {
                    return .copy
                }
            }
        }
        
        return []
    }
    
    func draggingUpdated(_ sender: NSDraggingInfo) -> NSDragOperation {
        return draggingEntered(sender)
    }
    
    func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        debugLog("Drag and drop operation started", category: .ui)
        guard let urls = sender.draggingPasteboard.readObjects(forClasses: [NSURL.self]) as? [URL] else {
            warningLog("No URLs found in drag operation", category: .ui)
            return false
        }
        
        var validUrls: [URL] = []
        for url in urls {
            debugLog("Dropped file: \(url.lastPathComponent)", category: .fileSystem)
            let ext = url.pathExtension.lowercased()
            if ["dim", "xdf", "2hd", "d88", "hdm", "hdf", "hds"].contains(ext) {
                validUrls.append(url)
            }
        }
        
        if validUrls.isEmpty {
            warningLog("No valid disk image files found in drop", category: .fileSystem)
            return false
        }
        
        // If multiple floppy disk files, try to load them to separate drives
        let floppyUrls = validUrls.filter { ["dim", "xdf", "2hd", "d88"].contains($0.pathExtension.lowercased()) }
        let hddUrls = validUrls.filter { ["hdm", "hdf", "hds"].contains($0.pathExtension.lowercased()) }
        
        if floppyUrls.count >= 2 {
            // Load first two floppy disks to drives A and B
            gameScene?.loadFDDToDrive(url: floppyUrls[0], drive: 0)
            gameScene?.loadFDDToDrive(url: floppyUrls[1], drive: 1)
            infoLog("Loaded \(floppyUrls[0].lastPathComponent) to Drive 0 and \(floppyUrls[1].lastPathComponent) to Drive 1", category: .fileSystem)
        } else if floppyUrls.count == 1 {
            // Load single floppy to drive A
            gameScene?.loadFDDToDrive(url: floppyUrls[0], drive: 0)
            infoLog("Loaded \(floppyUrls[0].lastPathComponent) to Drive 0", category: .fileSystem)
        }
        
        // Load HDD images using existing method
        for hddUrl in hddUrls {
            load(hddUrl)
        }

        // Dropped media can satisfy a pending boot-media prompt, just like
        // media connected from the menu: close the prompt and resume boot.
        bootMediaBecameAvailable()

        return true
    }
    
    func saveSRAM() {
        debugLog("GameViewController.saveSRAM() called", category: .fileSystem)
        gameScene?.fileSystem?.saveSRAM()
        
        // Also save HDD changes
        gameScene?.saveHDD()
    }
    
    override func viewWillDisappear() {
        super.viewWillDisappear()
        debugLog("GameViewController.viewWillDisappear - saving data before disappearing", category: .ui)
        
        // Save HDD changes when view is about to disappear
        gameScene?.saveHDD()
        gameScene?.fileSystem?.saveSRAM()
    }
    
    // MARK: - Mouse Capture Management
    
    func enableMouseCapture() {
        // debugLog("Enabling X68000 mouse capture", category: .input)
        
        // Route events via SKView for consistent forwarding
        view.window?.makeFirstResponder(self.view)
        infoLog("MouseCaptureSKView made first responder for mouse capture", category: .input)
        
        // Ensure our app/window is active to receive clicks after capture
        NSApp.activate(ignoringOtherApps: true)

        // Hide the macOS cursor (AppKit only)
        NSCursor.hide()
        // Ensure we receive mouseMoved events even when not key only
        view.window?.acceptsMouseMovedEvents = true
        // Decouple OS cursor for true capture (prevent host edge clamp/click-through)
        CGAssociateMouseAndMouseCursorPosition(0)
        // Immediately warp the OS cursor into our window so the next click
        // lands in this app rather than at the old global location.
        warpCursorToViewCenter()
        discardNextDelta = true // Drop the first delta after enabling to avoid spikes
        discardDeltaCount = 0    // No extra discards; rely on single suppress
        captureSettleUntil = Date().timeIntervalSince1970 + 0.15 // swallow ~150ms of synthetic noise
        
        // Enable mouse capture mode in the game scene
        gameScene?.enableMouseCapture()
        
        // Add mouse tracking area to the view
        setupMouseTracking()

        // Do not warp OS cursor here

        // Do not warp on enable to avoid visual jump
        
        // Mouse controller will be initialized automatically in enableCaptureMode
        // No need for manual initialization here
        
        // No warping on enable to avoid macOS cursor reappearing outside window
        
        infoLog("X68000 mouse capture enabled - Mac cursor hidden", category: .input)
    }
    
    func disableMouseCapture() {
        // debugLog("Disabling X68000 mouse capture", category: .input)
        
        // Remove mouse tracking area
        removeMouseTracking()
        
        // Show the macOS cursor (AppKit only)
        NSCursor.unhide()
        view.window?.acceptsMouseMovedEvents = false
        // Re-attach OS cursor to hardware mouse
        CGAssociateMouseAndMouseCursorPosition(1)
        
        // Disable mouse capture mode in the game scene
        gameScene?.disableMouseCapture()
        captureSettleUntil = nil
        
        infoLog("X68000 mouse capture disabled - Mac cursor visible", category: .input)
    }
    
    private func setupMouseTracking() {
        removeMouseTracking() // Remove existing tracking area if any
        
        let trackingArea = NSTrackingArea(
            rect: view.bounds,
            options: [.activeInKeyWindow, .mouseMoved, .enabledDuringMouseDrag, .mouseEnteredAndExited, .inVisibleRect],
            owner: self,
            userInfo: nil
        )
        
        view.addTrackingArea(trackingArea)
        mouseTrackingArea = trackingArea
        // debugLog("Mouse tracking area added: \(view.bounds)", category: .input)
    }
    
    private func removeMouseTracking() {
        if let trackingArea = mouseTrackingArea {
            view.removeTrackingArea(trackingArea)
            mouseTrackingArea = nil
            // debugLog("Mouse tracking area removed", category: .input)
        }
    }
    
    // MARK: - Mouse Event Handling

    private func handleMouseEvent(_ event: NSEvent) {
        guard let gameScene = gameScene,
              let mouseController = gameScene.mouseController else { return }

        if mouseController.isCaptureMode {
            // Capture mode: use raw deltas and re-center each event
            if let until = captureSettleUntil, Date().timeIntervalSince1970 < until {
                // During settle window, just swallow events (no warping needed when decoupled)
                return
            } else if captureSettleUntil != nil {
                // Settle window elapsed
                captureSettleUntil = nil
            }
            // No synthetic events from warping when decoupled; no need to discard here
            // Invert Y here to cancel core inversion; matches prior good behavior
            mouseController.addDeltas(event.deltaX, -event.deltaY)
            // Reduced verbose per-event logging; no cursor warping when decoupled
        } else {
            // Non-capture: ignore macOS mouse movement entirely to avoid visual drift in emulator
            return
        }
    }

    override func mouseMoved(with event: NSEvent) {
        // If CRT overlay is open, forward to overlay and consume
        if let scene = gameScene, let overlay = scene.crtOverlay {
            if let skView = self.view as? SKView {
                let viewPoint = skView.convert(event.locationInWindow, from: nil)
                let scenePoint = skView.convert(viewPoint, to: scene)
                overlay.receivePointFromScene(scenePoint, in: scene)
                return
            }
        }
        handleMouseEvent(event)
    }

    override func mouseDragged(with event: NSEvent) {
        // If CRT overlay is open, forward to overlay and consume
        if let scene = gameScene, let overlay = scene.crtOverlay {
            if let skView = self.view as? SKView {
                let viewPoint = skView.convert(event.locationInWindow, from: nil)
                let scenePoint = skView.convert(viewPoint, to: scene)
                overlay.receivePointFromScene(scenePoint, in: scene)
                return
            }
        }
        handleMouseEvent(event)
    }

    override func rightMouseDragged(with event: NSEvent) {
        handleMouseEvent(event)
    }
    
    override func mouseDown(with event: NSEvent) {
        // If CRT overlay is open, forward to overlay and consume
        if let scene = gameScene, let overlay = scene.crtOverlay {
            if let skView = self.view as? SKView {
                let viewPoint = skView.convert(event.locationInWindow, from: nil)
                let scenePoint = skView.convert(viewPoint, to: scene)
                overlay.receivePointFromScene(scenePoint, in: scene)
                return
            }
        }

        guard let gameScene = gameScene,
              let mouseController = gameScene.mouseController else { return }

        // 非キャプチャ時は先に座標更新（ダブルクリック時の位置ズレ防止）
        // 修正: マウスモードOFFでは座標を更新しない（視覚的なズレ防止）
        if mouseController.isCaptureMode {
            // Queue via controller; emission is frame-locked for stable cadence
            mouseController.Click(0, true)
        } else {
            // In SCC compat mode, send direct events for VS.X compatibility
            if SCC_GetCompatMode() != 0 {
                // First update mouse position for VS.X coordinate awareness
                let locationInView = event.locationInWindow
                if let windowContentView = view.window?.contentView {
                    let viewLocation = windowContentView.convert(locationInView, to: view)
                    let normalizedX = Float(viewLocation.x / view.bounds.width)
                    let normalizedY = Float(1.0 - (viewLocation.y / view.bounds.height)) // Flip Y
                    // Update mouse coordinates
                    mouseController.mx = max(0.0, min(1.0, normalizedX))
                    mouseController.my = max(0.0, min(1.0, normalizedY))
                    // Send position first, then button press
                    mouseController.sendDirectUpdate(forceAbsolute: true)
                }
                X68000_Mouse_Event(1, 1.0, 0.0)
            }
            mouseController.Click(0, true)
            if SCC_GetCompatMode() == 0 {
                mouseController.sendDirectUpdate()
            }
        }
    }

    override func mouseUp(with event: NSEvent) {
        // If CRT overlay is open, forward to overlay and consume
        if let scene = gameScene, let overlay = scene.crtOverlay {
            if let skView = self.view as? SKView {
                let viewPoint = skView.convert(event.locationInWindow, from: nil)
                let scenePoint = skView.convert(viewPoint, to: scene)
                overlay.receivePointFromScene(scenePoint, in: scene)
                return
            }
        }

        guard let gameScene = gameScene,
              let mouseController = gameScene.mouseController else { return }
        if mouseController.isCaptureMode {
            mouseController.Click(0, false)
        } else {
            // In SCC compat mode, send direct events for VS.X compatibility
            if SCC_GetCompatMode() != 0 {
                X68000_Mouse_Event(1, 0.0, 0.0)
            }
            mouseController.Click(0, false)
            if SCC_GetCompatMode() == 0 {
                mouseController.sendDirectUpdate()
            }
        }
    }

    override func rightMouseDown(with event: NSEvent) {
        guard let gameScene = gameScene,
              let mouseController = gameScene.mouseController else { return }
        // In capture mode, cursor visibility is managed by enable/disableMouseCapture
        // 修正: マウスモードOFFでは座標を更新しない
        if mouseController.isCaptureMode {
            mouseController.Click(1, true)
        } else {
            // In SCC compat mode, send direct events for VS.X compatibility
            if SCC_GetCompatMode() != 0 {
                // First update mouse position for VS.X coordinate awareness
                let locationInView = event.locationInWindow
                if let windowContentView = view.window?.contentView {
                    let viewLocation = windowContentView.convert(locationInView, to: view)
                    let normalizedX = Float(viewLocation.x / view.bounds.width)
                    let normalizedY = Float(1.0 - (viewLocation.y / view.bounds.height)) // Flip Y
                    // Update mouse coordinates
                    mouseController.mx = max(0.0, min(1.0, normalizedX))
                    mouseController.my = max(0.0, min(1.0, normalizedY))
                    // Send position first, then button press
                    mouseController.sendDirectUpdate(forceAbsolute: true)
                }
                X68000_Mouse_Event(2, 1.0, 0.0)
            }
            mouseController.Click(1, true)
            if SCC_GetCompatMode() == 0 {
                mouseController.sendDirectUpdate()
            }
        }
    }

    override func rightMouseUp(with event: NSEvent) {
        guard let gameScene = gameScene,
              let mouseController = gameScene.mouseController else { return }
        // Always send right mouseUp for single click processing
        // 修正: 右クリックのmouseUpも常にシングルクリック処理として送信
        if mouseController.isCaptureMode {
            mouseController.Click(1, false)
        } else {
            // In SCC compat mode, send direct events for VS.X compatibility
            if SCC_GetCompatMode() != 0 {
                X68000_Mouse_Event(2, 0.0, 0.0)
            }
            mouseController.Click(1, false)
            if SCC_GetCompatMode() == 0 {
                mouseController.sendDirectUpdate()
            }
        }
    }
    
    // MARK: - JoyportU Settings
    func setJoyportUMode(_ mode: Int) {
        infoLog("Setting JoyportU mode to \(mode)", category: .input)
        // Call C function to set PPI JoyportU mode
        PPI_SetJoyportUMode(Int32(mode))
    }
    
    func getJoyportUMode() -> Int {
        // Call C function to get PPI JoyportU mode
        return Int(PPI_GetJoyportUMode())
    }
    
    // MARK: - Serial Communication Management
    
    var sccManager: SCCManagerProxy {
        return SCCManagerProxy(gameViewController: self)
    }
    
    func setSerialMouseOnly() -> Bool {
        let result = SCC_SetMode(SCCMode.mouseOnly.rawValue, nil)
        if result == 0 {
            currentSerialMode = .mouseOnly
            isSerialConnected = false
            return true
        }
        return false
    }
    
    func createSerialPTY() -> Bool {
        let result = SCC_SetMode(SCCMode.serialPTY.rawValue, nil)
        if result == 0 {
            currentSerialMode = .serialPTY
            isSerialConnected = true
            return true
        }
        return false
    }
    
    func connectSerialTCP(host: String, port: Int) -> Bool {
        let config = "\(host):\(port)"
        let result = config.withCString { ptr in SCC_SetMode(SCCMode.serialTCP.rawValue, ptr) }
        if result == 0 {
            currentSerialMode = .serialTCP
            isSerialConnected = true
            return true
        }
        return false
    }
    
    func startSerialTCPServer(port: Int, allowExternal: Bool = false) -> Bool {
        let config = allowExternal ? "external:\(port)" : "\(port)"
        let result = config.withCString { ptr in SCC_SetMode(SCCMode.serialTCPServer.rawValue, ptr) }
        if result == 0 {
            currentSerialMode = .serialTCPServer
            isSerialConnected = true
            return true
        }
        return false
    }
    
    func disconnectSerial() {
        SCC_CloseSerial()
        currentSerialMode = .mouseOnly
        isSerialConnected = false
    }
    
    func getPTYSlavePath() -> String? {
        if let cPath = SCC_GetSlavePath() {
            return String(cString: cPath)
        }
        return nil
    }
    
    func getScreenCommand() -> String? {
        if let slavePath = getPTYSlavePath() {
            return "screen \(slavePath) 9600"
        }
        return nil
    }
}

// MARK: - Cursor Utilities
extension GameViewController {
    /// Warp the OS cursor to the center of our view in screen coordinates.
    /// Keeps future clicks within this app when the cursor is decoupled.
    fileprivate func warpCursorToViewCenter() {
        guard let window = self.view.window else { return }
        // View bounds in window coords
        let rectInWindow = view.convert(view.bounds, to: nil)
        // Convert to screen coords (global Quartz space expected by CGWarp)
        let rectOnScreen = window.convertToScreen(rectInWindow)
        let center = CGPoint(x: rectOnScreen.midX, y: rectOnScreen.midY)
        CGWarpMouseCursorPosition(center)
    }
}

// MARK: - SCCManager Proxy for AppDelegate compatibility

struct SCCManagerProxy {
    weak var gameViewController: GameViewController?
    
    var currentMode: SCCMode {
        return gameViewController?.currentSerialMode ?? .mouseOnly
    }
    
    func setMouseOnlyMode() -> Bool {
        return gameViewController?.setSerialMouseOnly() ?? false
    }
    
    func createPTY() -> Bool {
        return gameViewController?.createSerialPTY() ?? false
    }
    
    func connectTCP(host: String, port: Int) -> Bool {
        return gameViewController?.connectSerialTCP(host: host, port: port) ?? false
    }
    
    func startTCPServer(port: Int, allowExternal: Bool = false) -> Bool {
        return gameViewController?.startSerialTCPServer(port: port, allowExternal: allowExternal) ?? false
    }
    
    func disconnect() {
        gameViewController?.disconnectSerial()
    }
    
    func getPTYSlavePath() -> String? {
        return gameViewController?.getPTYSlavePath()
    }
    
    func getScreenCommand() -> String? {
        return gameViewController?.getScreenCommand()
    }
}

// MARK: - CRT Settings SwiftUI Panel

import SwiftUI

/// Modern SwiftUI-based CRT settings window controller
class CRTSettingsWindowController: NSWindowController {
    private weak var gameScene: GameScene?

    convenience init(gameScene: GameScene, settings: CRTSettings, preset: CRTPreset) {
        let window = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 500, height: 600),
            styleMask: [.titled, .closable, .fullSizeContentView],
            backing: .buffered,
            defer: false
        )

        self.init(window: window)

        self.gameScene = gameScene

        window.title = "CRT Display Settings"
        window.titlebarAppearsTransparent = true
        window.titleVisibility = .hidden
        window.isMovableByWindowBackground = true
        window.center()
        window.setFrameAutosaveName("CRTSettingsWindow")

        // Create SwiftUI view with callbacks
        let settingsView = CRTSettingsPanel(
            settings: settings,
            preset: preset,
            onSettingsChanged: { [weak gameScene] newSettings in
                gameScene?.applyCRTSettings(newSettings)
            },
            onPresetChanged: { [weak gameScene] newPreset in
                gameScene?.setCRTDisplayPreset(newPreset)
            },
            onClose: { [weak window] in
                window?.close()
            }
        )

        // Host SwiftUI view in NSHostingView
        let hostingView = NSHostingView(rootView: settingsView)
        window.contentView = hostingView

        // Window appearance
        window.isReleasedWhenClosed = false
        window.level = .floating

        // Handle close button in SwiftUI.
        window.standardWindowButton(.closeButton)?.isHidden = true
        window.standardWindowButton(.miniaturizeButton)?.isHidden = true
        window.standardWindowButton(.zoomButton)?.isHidden = true
    }

    func show() {
        window?.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
    }
}

/// Modern SwiftUI-based CRT settings panel with macOS design language
struct CRTSettingsPanel: View {
    @State private var scanlineIntensity: Double
    @State private var curvature: Double
    @State private var chromatic: Double
    @State private var persistence: Double
    @State private var vignette: Double
    @State private var bloom: Double
    @State private var noise: Double

    @State private var selectedPreset: CRTPreset

    let initialSettings: CRTSettings
    let onSettingsChanged: (CRTSettings) -> Void
    let onPresetChanged: (CRTPreset) -> Void
    let onClose: () -> Void

    init(settings: CRTSettings, preset: CRTPreset, onSettingsChanged: @escaping (CRTSettings) -> Void, onPresetChanged: @escaping (CRTPreset) -> Void, onClose: @escaping () -> Void) {
        self.initialSettings = settings
        self.onSettingsChanged = onSettingsChanged
        self.onPresetChanged = onPresetChanged
        self.onClose = onClose

        _scanlineIntensity = State(initialValue: Double(settings.scanlineIntensity))
        _curvature = State(initialValue: Double(settings.curvature))
        _chromatic = State(initialValue: Double(max(abs(settings.chromaShiftR), abs(settings.chromaShiftB))))
        _persistence = State(initialValue: Double(settings.phosphorPersistence))
        _vignette = State(initialValue: Double(settings.vignetteIntensity))
        _bloom = State(initialValue: Double(settings.bloomIntensity))
        _noise = State(initialValue: Double(settings.noiseIntensity))
        _selectedPreset = State(initialValue: preset)
    }

    var body: some View {
        VStack(spacing: 0) {
            // Header
            HStack {
                Text("CRT Display Settings")
                    .font(.system(size: 20, weight: .semibold))
                    .foregroundColor(.primary)

                Spacer()

                Button(action: onClose) {
                    Image(systemName: "xmark.circle.fill")
                        .font(.system(size: 20))
                        .foregroundColor(.secondary)
                }
                .buttonStyle(.plain)
                .help("Close settings")
            }
            .padding(.horizontal, 24)
            .padding(.vertical, 20)

            Divider()

            ScrollView {
                VStack(spacing: 20) {
                    // Presets section
                    VStack(alignment: .leading, spacing: 12) {
                        Text("Presets")
                            .font(.system(size: 13, weight: .semibold))
                            .foregroundColor(.secondary)
                            .textCase(.uppercase)

                        HStack(spacing: 8) {
                            ForEach([CRTPreset.off, .subtle, .standard, .enhanced], id: \.self) { preset in
                                PresetButton(
                                    title: preset.displayName,
                                    isSelected: selectedPreset == preset,
                                    action: {
                                        selectedPreset = preset
                                        applyPreset(preset)
                                    }
                                )
                            }
                        }
                        .presetGlassGroup(spacing: 8)
                    }
                    .padding(.horizontal, 24)
                    .padding(.top, 16)

                    Divider()
                        .padding(.horizontal, 24)

                    // Custom adjustments section
                    VStack(alignment: .leading, spacing: 16) {
                        Text("Fine Tuning")
                            .font(.system(size: 13, weight: .semibold))
                            .foregroundColor(.secondary)
                            .textCase(.uppercase)

                        VStack(spacing: 20) {
                            SettingSlider(
                                title: "Scanlines",
                                value: $scanlineIntensity,
                                range: 0.0...1.0,
                                onChange: settingsDidChange
                            )

                            SettingSlider(
                                title: "Screen Curvature",
                                value: $curvature,
                                range: 0.0...0.4,
                                onChange: settingsDidChange
                            )

                            SettingSlider(
                                title: "Chromatic Aberration",
                                value: $chromatic,
                                range: 0.0...2.5,
                                unit: "px",
                                onChange: settingsDidChange
                            )

                            SettingSlider(
                                title: "Phosphor Persistence",
                                value: $persistence,
                                range: 0.0...0.8,
                                onChange: settingsDidChange
                            )

                            SettingSlider(
                                title: "Vignette",
                                value: $vignette,
                                range: 0.0...0.8,
                                onChange: settingsDidChange
                            )

                            SettingSlider(
                                title: "Bloom",
                                value: $bloom,
                                range: 0.0...0.6,
                                onChange: settingsDidChange
                            )

                            SettingSlider(
                                title: "Noise",
                                value: $noise,
                                range: 0.0...0.2,
                                onChange: settingsDidChange
                            )
                        }
                    }
                    .padding(.horizontal, 24)
                    .padding(.bottom, 20)
                }
            }
        }
        .frame(width: 500, height: 600)
        .background(Color(NSColor.windowBackgroundColor))
    }

    private func applyPreset(_ preset: CRTPreset) {
        let settings = CRTPresets.settings(for: preset)

        withAnimation(.easeInOut(duration: 0.2)) {
            scanlineIntensity = Double(settings.scanlineIntensity)
            curvature = Double(settings.curvature)
            chromatic = Double(max(abs(settings.chromaShiftR), abs(settings.chromaShiftB)))
            persistence = Double(settings.phosphorPersistence)
            vignette = Double(settings.vignetteIntensity)
            bloom = Double(settings.bloomIntensity)
            noise = Double(settings.noiseIntensity)
        }

        onPresetChanged(preset)
    }

    private func settingsDidChange() {
        // Mark as custom when manually adjusted
        if selectedPreset != .custom {
            selectedPreset = .custom
        }

        let settings = CRTSettings(
            enabled: true,
            scanlineIntensity: Float(scanlineIntensity),
            scanlinePitch: 1.0,
            curvature: Float(curvature),
            phosphorPersistence: Float(persistence),
            chromaShiftR: Float(chromatic),
            chromaShiftB: -Float(chromatic),
            noiseIntensity: Float(noise),
            vignetteIntensity: Float(vignette),
            bloomIntensity: Float(bloom)
        )

        onSettingsChanged(settings)
    }
}

// MARK: - Preset Button Component
private struct PresetButton: View {
    let title: String
    let isSelected: Bool
    let action: () -> Void

    var body: some View {
        Button(action: action) {
            Text(title)
                .font(.system(size: 13, weight: isSelected ? .semibold : .regular))
                .foregroundColor(isSelected ? .white : .primary)
                .frame(maxWidth: .infinity)
                .padding(.vertical, 8)
                .padding(.horizontal, 4)
        }
        .buttonStyle(.plain)
        .presetCapsuleStyle(isSelected: isSelected)
    }
}

// MARK: - Liquid Glass Helpers (macOS 26+)

private extension View {
    /// Wraps grouped glass elements in a `GlassEffectContainer` so they share
    /// a sampling region. No-op on macOS < 26 (and iOS < 26).
    @ViewBuilder
    func presetGlassGroup(spacing: CGFloat) -> some View {
        if #available(macOS 26.0, iOS 26.0, *) {
            GlassEffectContainer(spacing: spacing) { self }
        } else {
            self
        }
    }

    /// Capsule preset chip: prominent tinted glass when selected, regular
    /// interactive glass otherwise. Falls back to the prior accent-color +
    /// stroke style on older OSes.
    @ViewBuilder
    func presetCapsuleStyle(isSelected: Bool) -> some View {
        if #available(macOS 26.0, iOS 26.0, *) {
            if isSelected {
                self.glassEffect(.regular.tint(.accentColor).interactive(), in: .capsule)
            } else {
                self.glassEffect(.regular.interactive(), in: .capsule)
            }
        } else {
            self
                .background(
                    RoundedRectangle(cornerRadius: 6)
                        .fill(isSelected ? Color.accentColor : Color(NSColor.controlBackgroundColor))
                )
                .overlay(
                    RoundedRectangle(cornerRadius: 6)
                        .stroke(Color(NSColor.separatorColor), lineWidth: isSelected ? 0 : 1)
                )
        }
    }
}

// MARK: - Setting Slider Component
private struct SettingSlider: View {
    let title: String
    @Binding var value: Double
    let range: ClosedRange<Double>
    var unit: String = ""
    let onChange: () -> Void

    @State private var isEditing = false

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text(title)
                    .font(.system(size: 13, weight: .medium))
                    .foregroundColor(.primary)

                Spacer()

                Text(formattedValue)
                    .font(.system(size: 12, weight: .regular, design: .monospaced))
                    .foregroundColor(.secondary)
            }

            Slider(
                value: $value,
                in: range,
                onEditingChanged: { editing in
                    isEditing = editing
                    if !editing {
                        onChange()
                    }
                }
            )
            .accentColor(.accentColor)
        }
    }

    private var formattedValue: String {
        if unit.isEmpty {
            return String(format: "%.2f", value)
        } else {
            return String(format: "%.2f %@", value, unit)
        }
    }
}

// MARK: - CRTPreset Extension
extension CRTPreset {
    var displayName: String {
        switch self {
        case .off: return "Off"
        case .subtle: return "Subtle"
        case .standard: return "Standard"
        case .enhanced: return "Enhanced"
        case .custom: return "Custom"
        }
    }
}
