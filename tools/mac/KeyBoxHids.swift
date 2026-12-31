import Foundation
import CoreGraphics
import AppKit
import Carbon
import ApplicationServices

// KeyBoxHids — macOS native keyboard, consumer media, and mouse event backend for Passport KeyBox.
// Stdin stream lines follow the badge's USB-serial bridge format after stripping prefix `KBHID `:
//   K <mod> <usage>       Press/Release keyboard (usage==0 releases the prior active press)
//   C <usage16>           Consumer control usage (volume / mute / play / next / prev)
//   M <buttons> <dx> <dy> <wheel>
//   T <base64 utf-8>      Type this text at the cursor; answers "typed <characters>"
//   Q                     Answers "trusted 1" or "trusted 0" (Accessibility), without asking the person
// CLI:
//   keyboxhids --probe
//   keyboxhids action <vol_up|vol_down|mute|play_pause|next|prev>
//   keyboxhids            (stream stdin loop)
// With KEYBOX_DRY_RUN set, nothing reaches the Mac: every event is printed as a "dry ..." line.
// KEYBOX_DRY_RUN=untrusted also answers Q as if the permission was missing.

let dryRun = ProcessInfo.processInfo.environment["KEYBOX_DRY_RUN"]

func say(_ line: String) {
    print(line)
    fflush(stdout)
}

func isTrusted() -> Bool {
    if let dryRun { return dryRun != "untrusted" }
    return AXIsProcessTrusted()
}

let macLetters: [UInt16] = [
    UInt16(kVK_ANSI_A), UInt16(kVK_ANSI_B), UInt16(kVK_ANSI_C), UInt16(kVK_ANSI_D),
    UInt16(kVK_ANSI_E), UInt16(kVK_ANSI_F), UInt16(kVK_ANSI_G), UInt16(kVK_ANSI_H),
    UInt16(kVK_ANSI_I), UInt16(kVK_ANSI_J), UInt16(kVK_ANSI_K), UInt16(kVK_ANSI_L),
    UInt16(kVK_ANSI_M), UInt16(kVK_ANSI_N), UInt16(kVK_ANSI_O), UInt16(kVK_ANSI_P),
    UInt16(kVK_ANSI_Q), UInt16(kVK_ANSI_R), UInt16(kVK_ANSI_S), UInt16(kVK_ANSI_T),
    UInt16(kVK_ANSI_U), UInt16(kVK_ANSI_V), UInt16(kVK_ANSI_W), UInt16(kVK_ANSI_X),
    UInt16(kVK_ANSI_Y), UInt16(kVK_ANSI_Z)
]

let macDigitsOrderFromOne: [UInt16] = [
    UInt16(kVK_ANSI_1), UInt16(kVK_ANSI_2), UInt16(kVK_ANSI_3), UInt16(kVK_ANSI_4),
    UInt16(kVK_ANSI_5), UInt16(kVK_ANSI_6), UInt16(kVK_ANSI_7), UInt16(kVK_ANSI_8),
    UInt16(kVK_ANSI_9), UInt16(kVK_ANSI_0)
]

func eventFlags(mod: UInt8) -> CGEventFlags {
    var flags = CGEventFlags()
    if mod & 0x01 != 0 { flags.insert(.maskControl) }
    if mod & 0x02 != 0 { flags.insert(.maskShift) }
    if mod & 0x04 != 0 { flags.insert(.maskAlternate) }
    if mod & (0x08 | 0x80) != 0 { flags.insert(.maskCommand) }
    return flags
}

func carbonKey(for usage: UInt8) -> UInt16? {
    if usage >= 0x04 && usage <= 0x1D {
        let idx = Int(usage - 0x04)
        if macLetters.indices.contains(idx) { return macLetters[idx] }
    }
    if usage >= 0x1E && usage <= 0x27 {
        return macDigitsOrderFromOne[Int(usage - 0x1E)]
    }
    switch usage {
    case 0x28: return UInt16(kVK_Return)
    case 0x29: return UInt16(kVK_Escape)
    case 0x2A: return UInt16(kVK_Delete)
    case 0x2B: return UInt16(kVK_Tab)
    case 0x2C: return UInt16(kVK_Space)
    case 0x2D: return UInt16(kVK_ANSI_Minus)
    case 0x2E: return UInt16(kVK_ANSI_Equal)
    case 0x2F: return UInt16(kVK_ANSI_LeftBracket)
    case 0x30: return UInt16(kVK_ANSI_RightBracket)
    case 0x31: return UInt16(kVK_ANSI_Backslash)
    case 0x33: return UInt16(kVK_ANSI_Semicolon)
    case 0x34: return UInt16(kVK_ANSI_Quote)
    case 0x35: return UInt16(kVK_ANSI_Grave)
    case 0x36: return UInt16(kVK_ANSI_Comma)
    case 0x37: return UInt16(kVK_ANSI_Period)
    case 0x38: return UInt16(kVK_ANSI_Slash)
    case 0x39: return UInt16(kVK_CapsLock)
    case 0x3A: return UInt16(kVK_F1)
    case 0x3B: return UInt16(kVK_F2)
    case 0x3C: return UInt16(kVK_F3)
    case 0x3D: return UInt16(kVK_F4)
    case 0x3E: return UInt16(kVK_F5)
    case 0x3F: return UInt16(kVK_F6)
    case 0x40: return UInt16(kVK_F7)
    case 0x41: return UInt16(kVK_F8)
    case 0x42: return UInt16(kVK_F9)
    case 0x43: return UInt16(kVK_F10)
    case 0x44: return UInt16(kVK_F11)
    case 0x45: return UInt16(kVK_F12)
    case 0x4A: return UInt16(kVK_Home)
    case 0x4B: return UInt16(kVK_PageUp)
    case 0x4C: return UInt16(kVK_ForwardDelete)
    case 0x4D: return UInt16(kVK_End)
    case 0x4E: return UInt16(kVK_PageDown)
    case 0x4F: return UInt16(kVK_RightArrow)
    case 0x50: return UInt16(kVK_LeftArrow)
    case 0x51: return UInt16(kVK_DownArrow)
    case 0x52: return UInt16(kVK_UpArrow)
    case 0xE0: return UInt16(kVK_Control)
    case 0xE1: return UInt16(kVK_Shift)
    case 0xE2: return UInt16(kVK_Option)
    case 0xE3: return UInt16(kVK_Command)
    default: return nil
    }
}

var activeKeys = Set<UInt16>()

func takeKey(_ keyCode: UInt16, down: Bool, flags: CGEventFlags) {
    if dryRun != nil {
        say("dry key \(keyCode) \(down ? "down" : "up") \(flags.rawValue)")
        if down { activeKeys.insert(keyCode) } else { activeKeys.remove(keyCode) }
        return
    }
    let source = CGEventSource(stateID: .combinedSessionState)
    if let ev = CGEvent(keyboardEventSource: source, virtualKey: CGKeyCode(keyCode), keyDown: down) {
        ev.flags = flags
        // Tag every keyboard event injected by KeyBox so automated tests can consume ONLY tagged events
        // inside its private CGEventTap (normal user's keyboard events pass right through untouched and
        // automated verification never types into the user's foreground applications).
        ev.setIntegerValueField(.eventSourceUserData, value: 0x4B425854)
        ev.post(tap: .cghidEventTap)
        if down { activeKeys.insert(keyCode) } else { activeKeys.remove(keyCode) }
    }
}

func releaseActive() {
    for k in Array(activeKeys).sorted() {
        takeKey(k, down: false, flags: eventFlags(mod: 0))
    }
    activeKeys.removeAll()
}

struct LayoutMatch {
    let vk: UInt16
    let flags: CGEventFlags
}

var layoutASCIIEntries: [UInt8: LayoutMatch] = [:]
var layoutMapBuiltAt = Date.distantPast

func intendedUSASCII(mod: UInt8, usage: UInt8) -> UInt8 {
    let shiftOn = (mod & 0x02) != 0
    if usage >= 0x04 && usage <= 0x1D {
        let base: UInt8 = shiftOn ? 65 : 97 // 'A' or 'a'
        return base + (usage - 0x04)
    }
    if usage >= 0x1E && usage <= 0x26 {
        if shiftOn {
            let shiftedDigits: [UInt8] = Array("!@#$%^&*".utf8)
            return shiftedDigits[Int(usage - 0x1E)]
        }
        return 49 + (usage - 0x1E) // '1'..'9'
    }
    if usage == 0x27 { return shiftOn ? 41 : 48 } // '0' or ')'
    if usage == 0x2C { return 32 } // Space
    let plainPunct: [UInt8: UInt8] = [
        0x2D:45, 0x2E:61, 0x2F:91, 0x30:93, 0x31:92, 0x32:35,
        0x33:59, 0x34:39, 0x35:96, 0x36:44, 0x37:46, 0x38:47,
    ]
    let shiftPunct: [UInt8: UInt8] = [
        0x2D:95, 0x2E:43, 0x2F:123, 0x30:125, 0x31:124, 0x32:126,
        0x33:58, 0x34:34, 0x35:126, 0x36:60, 0x37:62, 0x38:63,
    ]
    guard let p = shiftOn ? shiftPunct[usage] : plainPunct[usage] else { return 0 }
    return p
}

func rebuildLayoutASCIIMapIfNeeded() {
    // Refresh layout map every 10s so users who switch Mac input layouts get matching symbol output.
    if Date().timeIntervalSince(layoutMapBuiltAt) < 10.0 && !layoutASCIIEntries.isEmpty {
        return
    }
    var newMap: [UInt8: LayoutMatch] = [:]
    let skipModVks: Set<Int> = [54, 55, 56, 58, 59, 60, 61, 62, 63]
    let flagList: [CGEventFlags] = [[], [.maskShift], [.maskAlternate], [.maskShift, .maskAlternate]]
    for vk in 0..<100 {
        if skipModVks.contains(vk) { continue }
        for fl in flagList {
            guard let ev = CGEvent(keyboardEventSource: nil, virtualKey: CGKeyCode(vk), keyDown: true) else { continue }
            ev.flags = fl
            guard let ns = NSEvent(cgEvent: ev), ns.type == .keyDown else { continue }
            let chars = Array((ns.characters ?? "").utf8)
            if chars.count == 1 {
                let valueByte = chars[0]
                // Store first occurrence ordered [] -> Shift -> Alt -> Shift+Alt (avoids unnecessary Alt/Ctrl chords).
                if newMap[valueByte] == nil {
                    newMap[valueByte] = LayoutMatch(vk: UInt16(vk), flags: fl)
                }
            }
        }
    }
    // Ensure newline-return virtual value is tracked explicitly when needed.
    newMap[10] = LayoutMatch(vk: UInt16(kVK_Return), flags: [])
    layoutASCIIEntries = newMap
    layoutMapBuiltAt = Date()
}

func sendKeyboard(mod: UInt8, usage: UInt8) {
    if usage == 0 {
        releaseActive()
        return
    }
    releaseActive()

    // Distinguish normal plain-character typing (only none or Shift) from global command/key-combo shortcuts
    // (Ctrl/Cmd/Alt macro chords which should follow physical shortcut keys).
    if (mod & 0xFD) == 0 {
        rebuildLayoutASCIIMapIfNeeded()
        let wanted = intendedUSASCII(mod: mod, usage: usage)
        if wanted != 0, let match = layoutASCIIEntries[wanted] {
            takeKey(match.vk, down: true, flags: match.flags)
            return
        }
    }

    // Shortcut macro chords (Cmd+Space, Ctrl+Cmd+Q, Alt+Tab etc.) and unmapped fallback use Carbon virtual keys.
    let f = eventFlags(mod: mod)
    if let keyCode = carbonKey(for: usage) {
        takeKey(keyCode, down: true, flags: f)
    }
}

// Apple defined media usage mapping from HID Consumer Usage Page:
// 0xCD Play/Pause -> 16; 0xB5 Next -> 17; 0xB6 Prev -> 18; 0xE2 Mute -> 7 (handled via AppleScript for robustness)
func fireMedia(appleType: Int) {
    let downFlag = 0xA00
    let upFlag = 0xB00
    for stage in [downFlag, upFlag] {
        let mflags = NSEvent.ModifierFlags(rawValue: UInt(stage))
        if let ev = NSEvent.otherEvent(with: .systemDefined, location: .zero,
                                       modifierFlags: mflags,
                                       timestamp: ProcessInfo.processInfo.systemUptime,
                                       windowNumber: 0, context: nil, subtype: 8,
                                       data1: (appleType << 16) | stage, data2: -1) {
            ev.cgEvent?.post(tap: .cghidEventTap)
        }
        usleep(20000)
    }
}

func osa(_ script: String) {
    let p = Process()
    p.executableURL = URL(fileURLWithPath: "/usr/bin/osascript")
    p.arguments = ["-e", script]
    p.standardOutput = Pipe()
    p.standardError = Pipe()
    try? p.run()
}

func consumerMedia(_ usage: UInt16) {
    if dryRun != nil {
        say("dry media \(usage)")
        return
    }
    switch usage {
    case 233:
        osa("set v to output volume of (get volume settings); set v to v + 7; if v > 100 then set v to 100; set volume output volume v")
    case 234:
        osa("set v to output volume of (get volume settings); set v to v - 7; if v < 0 then set v to 0; set volume output volume v")
    case 226:
        osa("set volume output muted (not (output muted of (get volume settings)))")
    case 205: fireMedia(appleType: 16)
    case 181: fireMedia(appleType: 17)
    case 182: fireMedia(appleType: 18)
    default: break
    }
}

func mouseCtrl(_ buttons: Int, _ dx: Int, _ dy: Int, _ wheel: Int) {
    if dryRun != nil {
        say("dry mouse \(buttons) \(dx) \(dy) \(wheel)")
        return
    }
    if wheel != 0 {
        let ev = CGEvent(scrollWheelEvent2Source: nil, units: .line, wheelCount: 1, wheel1: Int32(wheel), wheel2: 0, wheel3: 0)
        ev?.post(tap: .cghidEventTap)
    }
    let cur = CGEvent(source: nil)?.location ?? CGPoint(x: 120, y: 120)
    if dx != 0 || dy != 0 {
        let to = CGPoint(x: cur.x + CGFloat(dx * 2), y: cur.y + CGFloat(dy * 2))
        let mv = CGEvent(mouseEventSource: nil, mouseType: .mouseMoved, mouseCursorPosition: to, mouseButton: CGMouseButton.left)
        mv?.post(tap: .cghidEventTap)
    }
    if buttons != 0 {
        let isRight = (buttons & 2) != 0
        let dType: CGEventType = isRight ? CGEventType.rightMouseDown : CGEventType.leftMouseDown
        let uType: CGEventType = isRight ? CGEventType.rightMouseUp : CGEventType.leftMouseUp
        let b: CGMouseButton = isRight ? CGMouseButton.right : CGMouseButton.left
        let p = (CGEvent(source: nil)?.location ?? cur)
        CGEvent(mouseEventSource: nil, mouseType: dType, mouseCursorPosition: p, mouseButton: b)?.post(tap: .cghidEventTap)
        usleep(35000)
        CGEvent(mouseEventSource: nil, mouseType: uType, mouseCursorPosition: p, mouseButton: b)?.post(tap: .cghidEventTap)
    }
}

func postText(_ units: [UniChar]) {
    let source = CGEventSource(stateID: .combinedSessionState)
    for down in [true, false] {
        guard let ev = CGEvent(keyboardEventSource: source, virtualKey: 0, keyDown: down) else { continue }
        ev.flags = []
        ev.keyboardSetUnicodeString(stringLength: units.count, unicodeString: units)
        ev.setIntegerValueField(.eventSourceUserData, value: 0x4B425854)
        ev.post(tap: .cghidEventTap)
    }
    usleep(6000)
}

// macOS keeps at most 20 UTF-16 units of one event. A character that needs several is never split.
func typeText(_ text: String) {
    releaseActive()
    var units: [UniChar] = []
    func flush() {
        if units.isEmpty { return }
        if dryRun != nil {
            say("dry text \(Data(String(decoding: units, as: UTF16.self).utf8).base64EncodedString())")
        } else {
            postText(units)
        }
        units.removeAll()
    }
    for character in text {
        if character.isNewline {
            flush()
            takeKey(UInt16(kVK_Return), down: true, flags: [])
            takeKey(UInt16(kVK_Return), down: false, flags: [])
            continue
        }
        let next = Array(String(character).utf16)
        if units.count + next.count > 20 { flush() }
        units += next
    }
    flush()
}

func smallInt(_ s: String, _ def: Int) -> Int { Int(s) ?? def }

let args = CommandLine.arguments
if args.count >= 2, args[1] == "--probe" {
    let trusted = isTrusted()
    let json: [String: Any] = ["ok": true, "accessibility": trusted]
    if let d = try? JSONSerialization.data(withJSONObject: json), let s = String(data: d, encoding: .utf8) {
        print(s)
    }
    exit(0)
}

if args.count >= 3, args[1] == "action" {
    let name = args[2]
    switch name {
    case "vol_up": consumerMedia(233)
    case "vol_down": consumerMedia(234)
    case "mute": consumerMedia(226)
    case "play_pause": consumerMedia(205)
    case "next": consumerMedia(181)
    case "prev": consumerMedia(182)
    default: break
    }
    usleep(200000)
    exit(0)
}

while let line = readLine(strippingNewline: true) {
    let w = line.split(separator: " ").map(String.init)
    if w.isEmpty { continue }
    switch w[0] {
    case "K":
        if w.count >= 3 {
            sendKeyboard(mod: UInt8(smallInt(String(w[1]), 0) & 0xFF),
                         usage: UInt8(smallInt(String(w[2]), 0) & 0xFF))
        }
    case "C":
        if w.count >= 2 { consumerMedia(UInt16(min(65535, max(0, smallInt(String(w[1]), 0))))) }
    case "M":
        if w.count >= 5 {
            mouseCtrl(smallInt(String(w[1]), 0), smallInt(String(w[2]), 0), smallInt(String(w[3]), 0), smallInt(String(w[4]), 0))
        }
    case "A":
        if w.count >= 2 {
            switch w[1] {
            case "vol_up": consumerMedia(233)
            case "vol_down": consumerMedia(234)
            case "mute": consumerMedia(226)
            case "play_pause": consumerMedia(205)
            case "next": consumerMedia(181)
            case "prev": consumerMedia(182)
            default: break
            }
        }
    case "T":
        if w.count >= 2, let data = Data(base64Encoded: w[1]), let text = String(data: data, encoding: .utf8) {
            typeText(text)
            say("typed \(text.count)")
        } else {
            say("typed 0")
        }
    case "Q":
        say("trusted \(isTrusted() ? 1 : 0)")
    default:
        break
    }
}
releaseActive()
