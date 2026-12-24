import AVFoundation
import CryptoKit
import Foundation

/// Monotonic deadlines and FIFO byte order, including SysEx across UART backpressure.
struct SC55MIDIEventQueue {
    private struct Event {
        let bytes: [UInt8]
        let deadline: TimeInterval
    }
    private var events: [Event] = []
    private var head = 0
    private var byteOffset = 0
    private(set) var pendingBytes = 0

    mutating func enqueue(_ bytes: [UInt8], deadline: TimeInterval) -> Bool {
        guard deadline.isFinite, bytes.count <= 65536 - pendingBytes else { return false }
        guard !bytes.isEmpty else { return true }
        // A delay reduction must not send a later note-off ahead of its note-on.
        let orderedDeadline = max(deadline, events.last?.deadline ?? deadline)
        events.append(Event(bytes: bytes, deadline: orderedDeadline))
        pendingBytes += bytes.count
        return true
    }

    mutating func flush(dueBy now: TimeInterval, send: ([UInt8]) -> Bool) {
        while head < events.count, events[head].deadline <= now {
            let event = events[head]
            let end = min(byteOffset + 1024, event.bytes.count)
            let chunk = Array(event.bytes[byteOffset..<end])
            guard send(chunk) else { break }
            pendingBytes -= chunk.count
            byteOffset = end
            if byteOffset == event.bytes.count {
                head += 1
                byteOffset = 0
            }
        }
        if head == events.count || head >= 256 {
            events.removeFirst(head)
            head = 0
        }
    }
}

/// The SC-55 engine; all synthesis and audio scheduling work is serialized.
final class SC55Synthesizer {
    static let shared = SC55Synthesizer()
    private let worker = DispatchQueue(label: "MPX68K.SC55", qos: .userInteractive)
    private let engine = AVAudioEngine()
    private let player = AVAudioPlayerNode()
    private let format = AVAudioFormat(standardFormatWithSampleRate: 64000, channels: 2)!
    private var generation = 0
    private var running = false
    private var pendingMIDI = SC55MIDIEventQueue()
    private let framesPerBuffer: AVAudioFrameCount = 512
    private var audioBuffers: [AVAudioPCMBuffer] = []
    var onFailure: ((String) -> Void)? // Installed and called on the main queue.

    // Host output gain, independent of MIDI channel volume and firmware resets.
    // Read/write from the main thread; audio changes are serialized with playback.
    var volume: Double {
        get {
            let saved = UserDefaults.standard.object(forKey: "SC55OutputVolume") as? NSNumber
            let value = saved?.doubleValue ?? 1.0
            return value.isFinite ? min(1.0, max(0.0, value)) : 1.0
        }
        set {
            guard newValue.isFinite else { return }
            let value = min(1.0, max(0.0, newValue))
            UserDefaults.standard.set(value, forKey: "SC55OutputVolume")
            worker.async { self.engine.mainMixerNode.outputVolume = Float(value) }
        }
    }

    private init() {
        engine.attach(player)
        engine.connect(player, to: engine.mainMixerNode, format: format)
        engine.mainMixerNode.outputVolume = Float(volume)
    }

    static let requiredROMs: [(String, Set<Int>)] = [
        ("sc55_rom1.bin", [0x8000]),
        ("sc55_rom2.bin", [0x40000, 0x80000]),
        ("sc55_waverom1.bin", [0x100000]),
        ("sc55_waverom2.bin", [0x100000]),
        ("sc55_waverom3.bin", [0x100000])
    ]

    /// Known dumps by SHA-256, in `start(roms:)` order, so any file names work.
    /// The mkII set has one 2 MiB wave ROM, split into two banks after reading.
    private struct KnownSet {
        let hashes: [String]
    }

    private static let sc55Waves = [
        "5655509a531804f97ea2d7ef05b8fec20ebf46216b389a84c44169257a4d2007",
        "c655b159792d999b90df9e4fa782cf56411ba1eaa0bb3ac2bdaf09e1391006b1",
        "334b2d16be3c2362210fdbec1c866ad58badeb0f84fd9bf5d0ac599baf077cc2"
    ]
    private static let knownSets = [
        KnownSet(hashes: [ // SC-55 v1.21
            "7e1bacd1d7c62ed66e465ba05597dcd60dfc13fc23de0287fdbce6cf906c6544",
            "effc6132d68f7e300aaef915ccdd08aba93606c22d23e580daf9ea6617913af1"
        ] + sc55Waves),
        KnownSet(hashes: [ // SC-155
            "24a65c97cdbaa847d6f59193523ce63c73394b4b693a6517ee79441f2fb8a3ee",
            "ceb7b9d3d9d264efe5dc3ba992b94f3be35eb6d0451abc574b6f6b5dc3db237b"
        ] + sc55Waves),
        KnownSet(hashes: [ // SC-55mkII
            "8a1eb33c7599b746c0c50283e4349a1bb1773b5c0ec0e9661219bf6c067d2042",
            "a4c9fd821059054c7e7681d61f49ce6f42ed2fe407a7ec1ba0dfdc9722582ce0",
            "c6429e21b9b3a02fbd68ef0b2053668433bee0bccd537a71841bc70b8874243b",
            "5b753f6cef4cfc7fcafe1430fecbb94a739b874e55356246a46abe24097ee491"
        ])
    ]

    static func sha256(_ data: Data) -> String {
        SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    /// Finds a complete known set among the regular files directly in the folder.
    private static func identifyROMs(in folder: URL, knownSets: [[String]]) throws -> [Data]? {
        let sizes: Set<Int> = [0x8000, 0x40000, 0x80000, 0x100000, 0x200000]
        let wanted = Set(knownSets.flatMap { $0 })
        let keys: Set<URLResourceKey> = [.isRegularFileKey, .fileSizeKey]
        let files = try FileManager.default.contentsOfDirectory(
            at: folder, includingPropertiesForKeys: Array(keys), options: .skipsHiddenFiles)
        var found: [String: Data] = [:]
        var examined = 0
        for url in files {
            guard let values = try? url.resourceValues(forKeys: keys), values.isRegularFile == true,
                  let size = values.fileSize, sizes.contains(size) else { continue }
            examined += 1
            guard examined <= 64 else { break } // Not a ROM folder.
            guard let handle = try? FileHandle(forReadingFrom: url) else { continue }
            let data = (try? handle.read(upToCount: size + 1)) ?? nil
            try? handle.close()
            guard let data, data.count == size else { continue }
            let hash = sha256(data)
            if wanted.contains(hash) { found[hash] = data }
        }
        guard let set = knownSets.first(where: { $0.allSatisfy { found[$0] != nil } }) else { return nil }
        return set.flatMap { hash -> [Data] in
            let data = found[hash]!
            // Rebase the halves: Data slices keep their parent's indices.
            return data.count == 0x200000 ? [Data(data.prefix(0x100000)), Data(data.suffix(0x100000))] : [data]
        }
    }

    static func readROMs(from folder: URL) throws -> [Data] {
        try readROMs(from: folder, knownSets: knownSets.map(\.hashes))
    }

    static func readROMs(from folder: URL, knownSets: [[String]]) throws -> [Data] {
        let accessed = folder.startAccessingSecurityScopedResource()
        defer { if accessed { folder.stopAccessingSecurityScopedResource() } }
        let allNamed = requiredROMs.allSatisfy {
            FileManager.default.fileExists(atPath: folder.appendingPathComponent($0.0).path)
        }
        if !allNamed, let roms = try identifyROMs(in: folder, knownSets: knownSets) { return roms }
        let roms = try requiredROMs.map { name, sizes in
            let url = folder.appendingPathComponent(name)
            let values = try url.resourceValues(forKeys: [.isRegularFileKey, .fileSizeKey])
            guard values.isRegularFile == true, let size = values.fileSize, sizes.contains(size) else {
                throw failure("\(name): ROMサイズが正しくありません（必要: \(sizes.sorted().map(String.init).joined(separator: " / ")) bytes）。")
            }
            let handle = try FileHandle(forReadingFrom: url)
            defer { try? handle.close() }
            // Bound the read even if the file changes after the metadata check.
            let data = try handle.read(upToCount: sizes.max()! + 1) ?? Data()
            guard sizes.contains(data.count), data.contains(where: { $0 != 0 && $0 != 255 }) else {
                throw failure("\(name): 空または無効なROMです。")
            }
            return data
        }
        return roms
    }

    static func failure(_ message: String) -> NSError {
        NSError(domain: "MPX68K.SC55", code: 1, userInfo: [NSLocalizedDescriptionKey: message])
    }

    func start(roms: [Data], completion: @escaping (Error?) -> Void) {
        worker.async {
            self.stopOnWorker()
            guard roms.count == 5 else {
                DispatchQueue.main.async { completion(Self.failure("SC-55 ROMセットが不足しています。")) }
                return
            }
            let loaded: Bool = roms[0].withUnsafeBytes { p1 in
                roms[1].withUnsafeBytes { p2 in
                    roms[2].withUnsafeBytes { w1 in
                        roms[3].withUnsafeBytes { w2 in
                            roms[4].withUnsafeBytes { w3 in
                                guard w1.count == w2.count, w2.count == w3.count else { return false }
                                return X68Native_Load(p1.bindMemory(to: UInt8.self).baseAddress, p1.count,
                                                      p2.bindMemory(to: UInt8.self).baseAddress, p2.count,
                                                      w1.bindMemory(to: UInt8.self).baseAddress,
                                                      w2.bindMemory(to: UInt8.self).baseAddress,
                                                      w3.bindMemory(to: UInt8.self).baseAddress, w1.count)
                            }
                        }
                    }
                }
            }
            do {
                guard loaded else { throw Self.failure("このROMセットには対応していません。SC-55 v1.21、SC-155、SC-55mkIIのROMを使用してください。") }
                if self.audioBuffers.isEmpty {
                    var buffers: [AVAudioPCMBuffer] = []
                    for _ in 0..<3 {
                        guard let buffer = AVAudioPCMBuffer(pcmFormat: self.format, frameCapacity: self.framesPerBuffer) else {
                            throw Self.failure("SC-55音声バッファを確保できませんでした。")
                        }
                        buffers.append(buffer)
                    }
                    self.audioBuffers = buffers
                }
                try self.engine.start()
                self.running = true
                for buffer in self.audioBuffers { self.scheduleBuffer(buffer, generation: self.generation) }
                guard self.running else { throw Self.failure("SC-55の初期化に失敗しました。") }
                self.player.play()
                DispatchQueue.main.async { completion(nil) }
            } catch {
                self.stopOnWorker()
                DispatchQueue.main.async { completion(error) }
            }
        }
    }

    func stop() { worker.async { self.stopOnWorker() } }

    private func stopOnWorker() {
        generation += 1
        running = false
        player.stop()
        engine.stop()
        X68Native_Unload()
        pendingMIDI = SC55MIDIEventQueue()
    }

    func reset() {
        worker.async {
            guard self.running else { return }
            self.generation += 1
            self.player.stop()
            self.pendingMIDI = SC55MIDIEventQueue()
            X68Native_Reset()
            for buffer in self.audioBuffers { self.scheduleBuffer(buffer, generation: self.generation) }
            self.player.play()
        }
    }

    func setPaused(_ paused: Bool) {
        worker.async {
            guard self.running else { return }
            if paused { self.player.pause() } else { self.player.play() }
        }
    }

    func send(_ event: [UInt8], delayMs: Double = 0) {
        guard delayMs.isFinite else { return }
        // Capture arrival before dispatch: worker congestion must not shift the deadline.
        let deadline = ProcessInfo.processInfo.systemUptime + max(0, delayMs) / 1000
        worker.async {
            guard self.running else { return }
            guard self.pendingMIDI.enqueue(event, deadline: deadline) else {
                self.fail("SC-55のMIDI入力が処理上限を超えました。音源を再選択してください。")
                return
            }
        }
    }

    private func fail(_ message: String) {
        stopOnWorker()
        DispatchQueue.main.async { self.onFailure?(message) }
    }

    private func scheduleBuffer(_ buffer: AVAudioPCMBuffer, generation: Int) {
        guard running, self.generation == generation,
              let channels = buffer.floatChannelData else { return }
        // Check deadlines every 8 ms of audio, independently of SpriteKit frames.
        pendingMIDI.flush(dueBy: ProcessInfo.processInfo.systemUptime) { chunk in
            X68Native_Send(chunk, chunk.count)
        }
        guard X68Native_Render(channels[0], channels[1], Int(framesPerBuffer)) else {
            fail("SC-55音源の処理が停止しました。ROMセットを確認してください。")
            return
        }
        buffer.frameLength = framesPerBuffer
        player.scheduleBuffer(buffer, completionCallbackType: .dataConsumed) { [weak self] _ in
            guard let self else { return }
            self.worker.async { self.scheduleBuffer(buffer, generation: generation) }
        }
    }
}
