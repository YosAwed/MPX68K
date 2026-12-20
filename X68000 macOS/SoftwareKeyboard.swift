//
//  SoftwareKeyboard.swift
//  X68000 macOS
//
//  On-screen X68000 keyboard in a floating, non-activating panel.
//  Clicks send raw X68000 scan codes, and keys light up while the guest
//  sees them held, whether they came from here or the host keyboard.
//
//  Modifiers (SHIFT, CTRL): one click holds the key for the
//  next key press, a double click locks it until it is clicked again.
//  OPT.1 and OPT.2 are held while the mouse is down. A short click releases
//  them once the double-click window has passed, so a double click can lock
//  them without the guest seeing a release in between; click again to unlock.
//

import Cocoa
import SwiftUI

// MARK: - Layout

struct SoftwareKey: Identifiable {
    let id: Int
    let label: String
    let code: UInt8
    let rect: CGRect

    var isModifier: Bool {
        SoftwareKeyboardModel.modifierCodes.contains(code) || isOption
    }

    var isOption: Bool { SoftwareKeyboardModel.optionCodes.contains(code) }

    /// The seven LED keys occupy consecutive scan codes, in wire bit order.
    var ledMask: UInt8? {
        guard (0x5a...0x60).contains(code) else { return nil }
        return UInt8(1) << (code - 0x5a)
    }
}

enum SoftwareKeyboardLayout {
    /// Coordinate space of the key rectangles (from px68k's keytbl.inc).
    static let size = CGSize(width: 766, height: 218)

    static let keys: [SoftwareKey] = {
        // (x, y, w, h, label, scan code)
        let table: [(CGFloat, CGFloat, CGFloat, CGFloat, String, UInt8)] = [
            (  2,   2,  32,  32, "BREAK", 0x61),
            ( 40,   2,  32,  32, "COPY", 0x62),
            ( 86,  16,  40,  18, "F1", 0x63),
            (128,  16,  40,  18, "F2", 0x64),
            (170,  16,  40,  18, "F3", 0x65),
            (212,  16,  40,  18, "F4", 0x66),
            (254,  16,  40,  18, "F5", 0x67),
            (302,  16,  40,  18, "F6", 0x68),
            (344,  16,  40,  18, "F7", 0x69),
            (386,  16,  40,  18, "F8", 0x6a),
            (428,  16,  40,  18, "F9", 0x6b),
            (470,  16,  40,  18, "F10", 0x6c),
            (520,   2,  32,  32, "かな", 0x5a),
            (554,   2,  32,  32, "ローマ字", 0x5b),
            (588,   2,  32,  32, "コード\n入力", 0x5c),
            (630,   2,  32,  32, "CAPS", 0x5d),
            (664,   2,  32,  32, "記号\n入力", 0x52),
            (698,   2,  32,  32, "登録", 0x53),
            (732,   2,  32,  32, "HELP", 0x54),

            (  2,  48,  32,  32, "ESC", 0x01),
            ( 36,  48,  32,  32, "1", 0x02),
            ( 70,  48,  32,  32, "2", 0x03),
            (104,  48,  32,  32, "3", 0x04),
            (138,  48,  32,  32, "4", 0x05),
            (172,  48,  32,  32, "5", 0x06),
            (206,  48,  32,  32, "6", 0x07),
            (240,  48,  32,  32, "7", 0x08),
            (274,  48,  32,  32, "8", 0x09),
            (308,  48,  32,  32, "9", 0x0a),
            (342,  48,  32,  32, "0", 0x0b),
            (376,  48,  32,  32, "-", 0x0c),
            (410,  48,  32,  32, "^", 0x0d),
            (444,  48,  32,  32, "¥", 0x0e),
            (478,  48,  32,  32, "BS", 0x0f),
            (520,  48,  32,  32, "HOME", 0x36),
            (554,  48,  32,  32, "INS", 0x5e),
            (588,  48,  32,  32, "DEL", 0x37),
            (630,  48,  32,  32, "CLR", 0x3f),
            (664,  48,  32,  32, "/", 0x40),
            (698,  48,  32,  32, "*", 0x41),
            (732,  48,  32,  32, "-", 0x42),

            (  2,  82,  44,  32, "TAB", 0x10),
            ( 48,  82,  32,  32, "Q", 0x11),
            ( 82,  82,  32,  32, "W", 0x12),
            (116,  82,  32,  32, "E", 0x13),
            (150,  82,  32,  32, "R", 0x14),
            (184,  82,  32,  32, "T", 0x15),
            (218,  82,  32,  32, "Y", 0x16),
            (252,  82,  32,  32, "U", 0x17),
            (286,  82,  32,  32, "I", 0x18),
            (320,  82,  32,  32, "O", 0x19),
            (354,  82,  32,  32, "P", 0x1a),
            (388,  82,  32,  32, "@", 0x1b),
            (422,  82,  32,  32, "[", 0x1c),
            (456,  82,  54,  66, "RETURN", 0x1d),
            (520,  82,  32,  32, "ROLL\nUP", 0x38),
            (554,  82,  32,  32, "ROLL\nDOWN", 0x39),
            (588,  82,  32,  32, "UNDO", 0x3a),
            (630,  82,  32,  32, "7", 0x43),
            (664,  82,  32,  32, "8", 0x44),
            (698,  82,  32,  32, "9", 0x45),
            (732,  82,  32,  32, "+", 0x46),

            (  2, 116,  56,  32, "CTRL", 0x71),
            ( 60, 116,  32,  32, "A", 0x1e),
            ( 94, 116,  32,  32, "S", 0x1f),
            (128, 116,  32,  32, "D", 0x20),
            (162, 116,  32,  32, "F", 0x21),
            (196, 116,  32,  32, "G", 0x22),
            (230, 116,  32,  32, "H", 0x23),
            (264, 116,  32,  32, "J", 0x24),
            (298, 116,  32,  32, "K", 0x25),
            (332, 116,  32,  32, "L", 0x26),
            (366, 116,  32,  32, ";", 0x27),
            (400, 116,  32,  32, ":", 0x28),
            (434, 116,  20,  32, "]", 0x29),
            (554, 116,  32,  32, "↑", 0x3c),
            (630, 116,  32,  32, "4", 0x47),
            (664, 116,  32,  32, "5", 0x48),
            (698, 116,  32,  32, "6", 0x49),
            (732, 116,  32,  32, "=", 0x4a),

            (  2, 150,  68,  32, "SHIFT", 0x70),
            ( 72, 150,  32,  32, "Z", 0x2a),
            (106, 150,  32,  32, "X", 0x2b),
            (140, 150,  32,  32, "C", 0x2c),
            (174, 150,  32,  32, "V", 0x2d),
            (208, 150,  32,  32, "B", 0x2e),
            (242, 150,  32,  32, "N", 0x2f),
            (276, 150,  32,  32, "M", 0x30),
            (310, 150,  32,  32, ",", 0x31),
            (344, 150,  32,  32, ".", 0x32),
            (378, 150,  32,  32, "/", 0x33),
            (412, 150,  32,  32, "_", 0x34),
            (446, 150,  64,  32, "SHIFT", 0x70),
            (520, 132,  32,  32, "←", 0x3b),
            (554, 150,  32,  32, "↓", 0x3e),
            (588, 132,  32,  32, "→", 0x3d),
            (630, 150,  32,  32, "1", 0x4b),
            (664, 150,  32,  32, "2", 0x4c),
            (698, 150,  32,  32, "3", 0x4d),
            (732, 150,  32,  66, "ENTER", 0x4e),

            ( 60, 184,  32,  32, "ひらがな", 0x5f),
            ( 94, 184,  38,  32, "XF1", 0x55),
            (134, 184,  38,  32, "XF2", 0x56),
            (174, 184, 128,  32, "", 0x35),
            (304, 184,  38,  32, "XF3", 0x57),
            (344, 184,  42,  32, "XF4", 0x58),
            (388, 184,  42,  32, "XF5", 0x59),
            (432, 184,  32,  32, "全角", 0x60),
            (520, 184,  48,  32, "OPT.1", 0x72),
            (572, 184,  48,  32, "OPT.2", 0x73),
            (630, 184,  32,  32, "0", 0x4f),
            (664, 184,  32,  32, ",", 0x50),
            (698, 184,  32,  32, ".", 0x51),
        ]
        return table.enumerated().map { index, entry in
            SoftwareKey(id: index,
                        label: entry.4,
                        code: entry.5,
                        rect: CGRect(x: entry.0, y: entry.1, width: entry.2, height: entry.3))
        }
    }()

    static let scanCodes: [UInt8] = Array(Set(keys.map(\.code))).sorted()
}

// MARK: - Model

final class SoftwareKeyboardModel: ObservableObject {
    enum ModifierState {
        case off
        case oneShot   // released after the next non-modifier key
        case locked    // held until clicked again
    }

    /// Only SHIFT and CTRL use sticky modifiers in the software keyboard.
    static let modifierCodes: Set<UInt8> = [0x70, 0x71]
    static let optionCodes: Set<UInt8> = [0x72, 0x73]

    /// Scan codes the guest currently sees held (any source).
    @Published private(set) var litCodes: Set<UInt8> = []
    /// Mode indicators commanded by the guest, independent of held keys.
    @Published private(set) var ledState: UInt8 = 0
    @Published private(set) var modifierStates: [UInt8: ModifierState] = [:]

    private var heldCode: UInt8?
    private var heldSince = Date.distantPast
    private var lastModifierClick: [UInt8: Date] = [:]
    /// OPT key released by a click whose double-click window is still open:
    /// it stays down in the guest until the window closes.
    private var pendingOptionRelease: (code: UInt8, work: DispatchWorkItem)?

    /// Double-click window for OPT locking, capped so a click never holds
    /// the key much longer than a quick tap would.
    private static var optionDoubleClickWindow: TimeInterval {
        min(NSEvent.doubleClickInterval, 0.5)
    }
    private var pollTimer: Timer?
    private var lastResetCount = X68000_Key_GetResetCount()

    func start() {
        guard pollTimer == nil else { return }
        let timer = Timer(timeInterval: 1.0 / 30.0, repeats: true) { [weak self] _ in
            self?.refreshLitKeys()
        }
        RunLoop.main.add(timer, forMode: .common)
        pollTimer = timer
        refreshLitKeys()
    }

    /// Stops polling and releases everything this keyboard is holding,
    /// so closing the window never leaves a key stuck down in the guest.
    func stop() {
        pause()
        releaseAll()
    }

    /// Stops polling without touching any key (the panel is hidden).
    func pause() {
        pollTimer?.invalidate()
        pollTimer = nil
    }

    /// Releases the key held by the mouse, including an OPT key waiting
    /// out its double-click window, but keeps SHIFT/CTRL/OPT locks and
    /// one-shot modifiers. Used when the app loses focus mid-click, where
    /// the click's mouse-up may never arrive.
    func releaseHeld() {
        if let pending = pendingOptionRelease {
            pending.work.cancel()
            pendingOptionRelease = nil
            send(pending.code, down: false)
        }
        if let held = heldCode {
            heldCode = nil
            send(held, down: false)
        }
    }

    func state(of code: UInt8) -> ModifierState {
        modifierStates[code] ?? .off
    }

    func press(_ code: UInt8) {
        if let pending = pendingOptionRelease {
            pending.work.cancel()
            pendingOptionRelease = nil
            if pending.code == code {
                // Second click of a double click: the key is still down in
                // the guest, so just keep it there.
                modifierStates[code] = .locked
                return
            }
            send(pending.code, down: false)
        }
        if Self.optionCodes.contains(code), state(of: code) == .locked {
            send(code, down: false)
            modifierStates[code] = .off
            return
        }
        if Self.modifierCodes.contains(code) {
            clickModifier(code)
            return
        }
        if let held = heldCode, held != code {
            send(held, down: false)
        }
        heldCode = code
        heldSince = Date()
        send(code, down: true)
    }

    func release(_ code: UInt8) {
        guard !Self.modifierCodes.contains(code), heldCode == code else { return }
        heldCode = nil
        // Only a short click can be the first half of a double click; a key
        // held longer than the window is released at mouse-up as usual.
        if Self.optionCodes.contains(code),
           Date().timeIntervalSince(heldSince) < Self.optionDoubleClickWindow {
            let work = DispatchWorkItem { [weak self] in
                guard let self = self, self.pendingOptionRelease?.code == code else { return }
                self.pendingOptionRelease = nil
                self.send(code, down: false)
            }
            pendingOptionRelease = (code, work)
            DispatchQueue.main.asyncAfter(deadline: .now() + Self.optionDoubleClickWindow,
                                          execute: work)
        } else {
            send(code, down: false)
        }
        releaseOneShotModifiers()
    }

    func releaseAll() {
        if let pending = pendingOptionRelease {
            pending.work.cancel()
            pendingOptionRelease = nil
            send(pending.code, down: false)
        }
        if let held = heldCode {
            send(held, down: false)
            heldCode = nil
        }
        for (code, state) in modifierStates where state != .off {
            send(code, down: false)
        }
        modifierStates.removeAll()
        lastModifierClick.removeAll()
    }

    private func clickModifier(_ code: UInt8) {
        let now = Date()
        switch state(of: code) {
        case .off:
            send(code, down: true)
            modifierStates[code] = .oneShot
            lastModifierClick[code] = now
        case .oneShot:
            if let last = lastModifierClick[code],
               now.timeIntervalSince(last) <= NSEvent.doubleClickInterval {
                modifierStates[code] = .locked
            } else {
                send(code, down: false)
                modifierStates[code] = .off
            }
        case .locked:
            send(code, down: false)
            modifierStates[code] = .off
        }
    }

    private func releaseOneShotModifiers() {
        for (code, state) in modifierStates where state == .oneShot {
            send(code, down: false)
            modifierStates[code] = .off
        }
    }

    private func send(_ code: UInt8, down: Bool) {
        X68000_Key_SendScanCode(UInt32(code), down ? 1 : 0)
        refreshLitKeys()
    }

    private func refreshLitKeys() {
        let resetCount = X68000_Key_GetResetCount()
        if resetCount != lastResetCount {
            // The machine was reset and the core forgot every held key;
            // forget ours too (no breaks to send), so the panel and the
            // guest agree that nothing is held.
            lastResetCount = resetCount
            pendingOptionRelease?.work.cancel()
            pendingOptionRelease = nil
            heldCode = nil
            modifierStates.removeAll()
            lastModifierClick.removeAll()
        }
        let leds = UInt8(X68000_Key_GetLEDState() & 0x7f)
        if leds != ledState {
            ledState = leds
        }
        var lit = Set<UInt8>()
        for code in SoftwareKeyboardLayout.scanCodes
        where X68000_Key_IsScanCodePressed(UInt32(code)) != 0 {
            lit.insert(code)
        }
        if lit != litCodes {
            litCodes = lit
        }
    }
}

// MARK: - Views

struct SoftwareKeyboardView: View {
    @ObservedObject var model: SoftwareKeyboardModel

    static let padding: CGFloat = 8

    var body: some View {
        GeometryReader { geometry in
            let layout = SoftwareKeyboardLayout.size
            let pad = Self.padding
            // geometry.size can be zero on the first layout pass.
            let scale = max(0.01, min((geometry.size.width - pad * 2) / layout.width,
                                      (geometry.size.height - pad * 2) / layout.height))
            let originX = (geometry.size.width - layout.width * scale) / 2
            let originY = (geometry.size.height - layout.height * scale) / 2

            ZStack(alignment: .topLeading) {
                ForEach(SoftwareKeyboardLayout.keys) { key in
                    SoftwareKeyCap(key: key,
                                   scale: scale,
                                   isLit: model.litCodes.contains(key.code),
                                   isLEDOn: key.ledMask.map { model.ledState & $0 != 0 } ?? false,
                                   modifierState: model.state(of: key.code),
                                   onPress: { model.press(key.code) },
                                   onRelease: { model.release(key.code) })
                        .equatable()
                        .frame(width: key.rect.width * scale,
                               height: key.rect.height * scale)
                        .position(x: originX + key.rect.midX * scale,
                                  y: originY + key.rect.midY * scale)
                }
            }
            .frame(width: geometry.size.width, height: geometry.size.height)
        }
        .background(Color(white: 0.16))
    }
}

private struct SoftwareKeyCap: View, Equatable {
    /// SwiftUI cannot compare the closures, so without this every key's
    /// body re-ran whenever any key or LED changed. The closures only
    /// capture the model and this key's code, which `key.id` already fixes.
    static func == (lhs: Self, rhs: Self) -> Bool {
        lhs.key.id == rhs.key.id && lhs.scale == rhs.scale && lhs.isLit == rhs.isLit &&
            lhs.isLEDOn == rhs.isLEDOn && lhs.modifierState == rhs.modifierState
    }

    let key: SoftwareKey
    let scale: CGFloat
    let isLit: Bool
    let isLEDOn: Bool
    let modifierState: SoftwareKeyboardModel.ModifierState
    let onPress: () -> Void
    let onRelease: () -> Void

    /// True while the mouse is down on this key. As a GestureState it
    /// returns to false when the gesture ends *or is cancelled* (e.g. the
    /// app is deactivated mid-click), so the key never stays stuck.
    @GestureState private var isTracking = false

    private var ledColor: Color {
        // Hiragana and Zenkaku have green LEDs; the other five are red.
        key.code == 0x5f || key.code == 0x60 ? .green : .red
    }

    private var fillColor: Color {
        if key.isModifier && modifierState == .locked { return .orange }
        if isLit || isTracking { return .accentColor }
        return Color(white: 0.30)
    }

    var body: some View {
        ZStack {
            RoundedRectangle(cornerRadius: 3 * scale)
                .fill(fillColor)
            RoundedRectangle(cornerRadius: 3 * scale)
                .stroke(Color(white: 0.05), lineWidth: max(1, scale * 0.8))
            Text(key.label)
                .font(.system(size: 9 * scale, weight: .medium))
                .foregroundColor(.white)
                .multilineTextAlignment(.center)
                .lineLimit(2)
                .minimumScaleFactor(0.4)
                .padding(.top, key.ledMask != nil ? 6 * scale : 0)
                .padding(1.5 * scale)
        }
        .overlay(alignment: .top) {
            if key.ledMask != nil {
                Capsule()
                    .fill(isLEDOn ? ledColor : Color(white: 0.10))
                    .frame(width: 10 * scale, height: 3 * scale)
                    .padding(.top, 3 * scale)
                    .allowsHitTesting(false)
            }
        }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(key.label.isEmpty ? "Space" : key.label)
        .accessibilityValue(key.ledMask != nil ? (isLEDOn ? "LED on" : "LED off") : (isLit ? "Pressed" : "Released"))
        .contentShape(Rectangle())
        .gesture(
            DragGesture(minimumDistance: 0)
                .updating($isTracking) { _, tracking, _ in
                    tracking = true
                }
        )
        // Press and release follow the tracking state, so a cancelled
        // gesture releases the key just like a normal mouse-up.
        .onChange(of: isTracking) { tracking in
            if tracking {
                onPress()
            } else {
                onRelease()
            }
        }
        .help(key.isOption ? "Click or hold: press / Double-click: lock / Click locked key: unlock" :
              (key.isModifier ? "Click: hold for the next key / Double-click: lock" : ""))
    }
}

// MARK: - Window

final class SoftwareKeyboardPanel: NSPanel {
    // Never take key status, so the host keyboard keeps typing into the
    // emulator window while the panel is clicked.
    override var canBecomeKey: Bool { false }
    override var canBecomeMain: Bool { false }
}

/// Takes the first click even though the panel never becomes key.
private final class SoftwareKeyboardHostingView<Content: View>: NSHostingView<Content> {
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
}

final class SoftwareKeyboardWindowController: NSWindowController, NSWindowDelegate {

    let model = SoftwareKeyboardModel()

    convenience init() {
        let pad = SoftwareKeyboardView.padding * 2
        let contentSize = NSSize(width: SoftwareKeyboardLayout.size.width + pad,
                                 height: SoftwareKeyboardLayout.size.height + pad)
        let panel = SoftwareKeyboardPanel(
            contentRect: NSRect(origin: .zero, size: contentSize),
            styleMask: [.titled, .closable, .resizable, .utilityWindow, .nonactivatingPanel],
            backing: .buffered,
            defer: false
        )
        self.init(window: panel)

        panel.title = "Software Keyboard"
        panel.isReleasedWhenClosed = false
        panel.isFloatingPanel = true
        panel.hidesOnDeactivate = true
        panel.becomesKeyOnlyIfNeeded = true
        panel.contentAspectRatio = contentSize
        panel.contentMinSize = NSSize(width: contentSize.width * 0.6,
                                      height: contentSize.height * 0.6)
        panel.contentView = SoftwareKeyboardHostingView(rootView: SoftwareKeyboardView(model: model))
        panel.delegate = self
        if !panel.setFrameUsingName("SoftwareKeyboardWindow") {
            panel.center()
        }
        panel.setFrameAutosaveName("SoftwareKeyboardWindow")

        let center = NotificationCenter.default
        center.addObserver(self, selector: #selector(appWillResignActive(_:)),
                           name: NSApplication.willResignActiveNotification, object: nil)
        center.addObserver(self, selector: #selector(appDidBecomeActive(_:)),
                           name: NSApplication.didBecomeActiveNotification, object: nil)
    }

    deinit {
        NotificationCenter.default.removeObserver(self)
    }

    // hidesOnDeactivate hides the panel without closing it, so a click in
    // progress would never see its mouse-up: release it here (locks stay)
    // and stop polling while the panel is hidden.
    @objc private func appWillResignActive(_ notification: Notification) {
        guard window?.isVisible == true else { return }
        model.releaseHeld()
        model.pause()
    }

    @objc private func appDidBecomeActive(_ notification: Notification) {
        // The panel reappears with the app if it was open; resume then.
        DispatchQueue.main.async { [weak self] in
            guard let self = self, self.window?.isVisible == true else { return }
            self.model.start()
        }
    }

    var isVisible: Bool { window?.isVisible ?? false }

    func show() {
        model.start()
        window?.orderFront(nil)
    }

    func hide() {
        window?.performClose(nil)
    }

    func windowWillClose(_ notification: Notification) {
        model.stop()
    }
}
