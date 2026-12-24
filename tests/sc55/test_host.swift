import Foundation

@main
struct SC55HostChecks {
    static func checkMIDIDeadlines() {
        var queue = SC55MIDIEventQueue()
        let noteOn: [UInt8] = [0x90, 60, 100]
        let noteOff: [UInt8] = [0x80, 60, 0]
        var sent: [[UInt8]] = []
        precondition(queue.enqueue(noteOn, deadline: 10.300))
        // A later event with a reduced delay must still follow the earlier event.
        precondition(queue.enqueue(noteOff, deadline: 10.100))
        queue.flush(dueBy: 10.299) { sent.append($0); return true }
        precondition(sent.isEmpty)
        queue.flush(dueBy: 10.300) { sent.append($0); return true }
        precondition(sent == [noteOn, noteOff] && queue.pendingBytes == 0)
        precondition(!queue.enqueue(noteOn, deadline: .nan))

        let sysEx = [UInt8](repeating: 0x42, count: 2499) + [0xF7]
        precondition(queue.enqueue(sysEx, deadline: 11))
        precondition(queue.enqueue(noteOn, deadline: 11.1))
        var bytes: [UInt8] = []
        queue.flush(dueBy: 12) { chunk in
            guard bytes.isEmpty else { return false } // Simulate UART becoming full.
            bytes += chunk
            return true
        }
        precondition(bytes.count == 1024 && queue.pendingBytes == sysEx.count + 3 - 1024)
        queue.flush(dueBy: 12) { bytes += $0; return true }
        precondition(bytes == sysEx + noteOn && queue.pendingBytes == 0)
        precondition(queue.enqueue([UInt8](repeating: 0xFE, count: 65536), deadline: 20))
        precondition(!queue.enqueue(noteOn, deadline: 20))
        queue = SC55MIDIEventQueue() // Stop/reset cancels future messages.
        queue.flush(dueBy: 30) { _ in preconditionFailure("Reset leaked delayed MIDI") }
    }

    /// Optional: each folder holds one real set under its original file names.
    static func wait(_ what: String, until done: () -> Bool) {
        let deadline = Date().addingTimeInterval(15)
        while !done() && Date() < deadline { RunLoop.main.run(until: Date().addingTimeInterval(0.01)) }
        precondition(done(), "\(what) timed out")
    }

    static func checkLifecycle(_ roms: [Data], _ path: String) {
        let synth = SC55Synthesizer.shared
        var done = false
        synth.onFailure = { message in fatalError(message) }
        synth.start(roms: roms) { error in
            precondition(error == nil, "\(path): \(String(describing: error))")
            synth.send([0x90, 60, 1])
            synth.send([0x80, 60, 0], delayMs: 300)
            synth.setPaused(true)
            synth.setPaused(false)
            synth.reset()
            synth.stop()
            // A new start after pending callbacks must remain independent of the old generation.
            synth.start(roms: roms) { error in
                precondition(error == nil, "\(path): \(String(describing: error))")
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.2) {
                    synth.stop()
                    done = true
                }
            }
        }
        wait("Audio lifecycle") { done }
    }

    static func checkKnownSets(_ folders: [String]) throws {
        for path in folders {
            let roms = try SC55Synthesizer.readROMs(from: URL(fileURLWithPath: path))
            precondition(roms.count == 5 && roms[2...].allSatisfy { $0.count == 0x100000 && $0.startIndex == 0 })
            checkLifecycle(roms, path)
            print("Loaded \(path)")
        }
    }

    static func checkMixedAndSplitIdentification() throws {
        // SC-155 scenario: original CPU/Control ROM names placed alongside
        // sc55_waverom1..3.bin must still be recognized by content hash.
        let mixed = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: mixed, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: mixed) }

        let entries: [(String, Int, UInt8)] = [
            ("r15199799.bin", 0x8000, 0x11),
            ("r15209361.bin", 0x40000, 0x22),
            ("sc55_waverom1.bin", 0x100000, 0x33),
            ("sc55_waverom2.bin", 0x100000, 0x44),
            ("sc55_waverom3.bin", 0x100000, 0x55)
        ]
        var hashes: [String] = []
        for (name, size, tag) in entries {
            var data = Data(repeating: 0, count: size)
            data[0] = tag
            try data.write(to: mixed.appendingPathComponent(name))
            hashes.append(SC55Synthesizer.sha256(data))
        }
        let identified = try SC55Synthesizer.readROMs(from: mixed, knownSets: [hashes])
        precondition(identified.count == 5 && identified.map { $0[0] } == [0x11, 0x22, 0x33, 0x44, 0x55])

        // SC-55mkII scenario: a single 2 MiB wave ROM splits into two rebased 1 MiB banks.
        let mk2 = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: mk2, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: mk2) }

        var cpu = Data(repeating: 0, count: 0x8000); cpu[0] = 0x61
        var ctrl = Data(repeating: 0, count: 0x80000); ctrl[0] = 0x62
        var wave12 = Data(repeating: 0, count: 0x200000); wave12[0] = 0x63; wave12[0x100000] = 0x64
        var wave3 = Data(repeating: 0, count: 0x100000); wave3[0] = 0x65
        let mk2Files: [(String, Data)] = [
            ("r15199858.bin", cpu), ("r00233567.bin", ctrl),
            ("pcm1.bin", wave12), ("pcm2.bin", wave3)
        ]
        for (name, data) in mk2Files { try data.write(to: mk2.appendingPathComponent(name)) }
        let mk2Hashes = mk2Files.map { SC55Synthesizer.sha256($0.1) }
        let split = try SC55Synthesizer.readROMs(from: mk2, knownSets: [mk2Hashes])
        precondition(split.count == 5)
        precondition(split[2...].allSatisfy { $0.count == 0x100000 && $0.startIndex == 0 })
        precondition(split.map { $0[0] } == [0x61, 0x62, 0x63, 0x64, 0x65])
    }

    static func main() throws {
        let folders = Array(CommandLine.arguments.dropFirst())
        if !folders.isEmpty { return try checkKnownSets(folders) }
        checkMIDIDeadlines()
        try checkMixedAndSplitIdentification()
        let folder = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: folder) }
        do {
            _ = try SC55Synthesizer.readROMs(from: folder)
            assertionFailure("Missing ROM files must fail")
        } catch {}
        for (name, sizes) in SC55Synthesizer.requiredROMs {
            var data = Data(repeating: 0, count: sizes.min()!)
            data[0] = 1
            try data.write(to: folder.appendingPathComponent(name))
        }
        let roms = try SC55Synthesizer.readROMs(from: folder)
        let waveURL = folder.appendingPathComponent("sc55_waverom3.bin")
        try Data([1]).write(to: waveURL)
        do {
            _ = try SC55Synthesizer.readROMs(from: folder)
            assertionFailure("Truncated ROM must fail")
        } catch {}
        try Data(repeating: 0, count: 0x100000).write(to: waveURL)
        do {
            _ = try SC55Synthesizer.readROMs(from: folder)
            assertionFailure("Blank ROM must fail")
        } catch {}
        // Files of the right sizes that are not a supported set must be refused.
        var refused = false
        SC55Synthesizer.shared.start(roms: roms) { error in
            precondition(error != nil, "Unknown firmware must fail")
            refused = true
        }
        wait("Refusal") { refused }
        print("SC-55 host validation passed (synthetic files)")
    }
}
