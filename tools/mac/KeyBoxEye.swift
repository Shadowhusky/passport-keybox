// The assistant's eyes and hands on this Mac: pictures of the screen, mouse, keyboard, and marks drawn over everything.
// Stdin: one JSON object per line, {"n":1,"do":"look",...}. Stdout: {"n":1,"ok":true,...}, and {"event":"taken"} when the person takes over.
// Points are pixels of the last picture. Needs Screen Recording for pictures and Accessibility for the rest.
import AppKit
import ApplicationServices
import Carbon
import ScreenCaptureKit
import Vision

let mark: Int64 = 0x4B42_4559
let red = NSColor(srgbRed: 0.92, green: 0.14, blue: 0.06, alpha: 1)
let hidden: Set<String> = ["com.1password.1password", "com.agilebits.onepassword7", "com.apple.Passwords", "com.apple.keychainaccess", "com.bitwarden.desktop",
                           "org.keepassxc.keepassxc", "com.dashlane.dashlanephonefinal", "com.lastpass.LastPass", "in.sinew.Enpass-Desktop", "me.proton.pass.electron"]
let guards: Set<String> = ["com.apple.UserNotificationCenter", "com.apple.SecurityAgent", "com.apple.accessibility.universalAccessAuthWarn", "com.apple.LocalAuthentication.UIAgent",
                          "com.apple.LocalAuthenticationRemoteService", "com.apple.CoreServices.CoreServicesUIAgent"]      // questions of macOS that only the owner answers
struct Problem: Error { let text: String }

let out = NSLock()
func say(_ message: [String: Any]) {
    guard let data = try? JSONSerialization.data(withJSONObject: message) else { return }
    out.withLock {
        FileHandle.standardOutput.write(data + Data([10]))
    }
}

// The view of the screen that the numbers refer to

struct View {
    var screen: CGRect          // in points, origin at the top left of the main display
    var id: CGDirectDisplayID
    var size: CGSize            // of the picture
    func point(_ x: Double, _ y: Double) throws -> CGPoint {
        guard x >= 0, y >= 0, x <= size.width, y <= size.height else { throw Problem(text: "That point is outside of the picture.") }
        return CGPoint(x: screen.minX + x / size.width * screen.width, y: screen.minY + y / size.height * screen.height)
    }
    func pixel(_ point: CGPoint) -> (Int, Int) {
        (Int((point.x - screen.minX) / screen.width * size.width), Int((point.y - screen.minY) / screen.height * size.height))
    }
}

var view: View?
let longest = 1456.0, highest = 924.0

func pictureSize(_ screen: CGSize) -> CGSize {
    let scale = min(1, longest / screen.width, highest / screen.height)
    return CGSize(width: (screen.width * scale).rounded(), height: (screen.height * scale).rounded())
}

func attribute<T>(_ element: AXUIElement, _ name: String) -> T? {
    var value: CFTypeRef?
    return AXUIElementCopyAttributeValue(element, name as CFString, &value) == .success ? value as? T : nil
}

func element(_ parent: AXUIElement, _ name: String) -> AXUIElement? {
    var value: CFTypeRef?
    guard AXUIElementCopyAttributeValue(parent, name as CFString, &value) == .success, let value, CFGetTypeID(value) == AXUIElementGetTypeID() else { return nil }
    return (value as! AXUIElement)
}

func frame(_ element: AXUIElement) -> CGRect? {
    var position: CFTypeRef?, extent: CFTypeRef?
    guard AXUIElementCopyAttributeValue(element, kAXPositionAttribute as CFString, &position) == .success,
          AXUIElementCopyAttributeValue(element, kAXSizeAttribute as CFString, &extent) == .success,
          let position, let extent, CFGetTypeID(position) == AXValueGetTypeID(), CFGetTypeID(extent) == AXValueGetTypeID() else { return nil }
    var point = CGPoint.zero, size = CGSize.zero
    AXValueGetValue(position as! AXValue, .cgPoint, &point)
    AXValueGetValue(extent as! AXValue, .cgSize, &size)
    return CGRect(origin: point, size: size)
}

func front() -> (NSRunningApplication?, AXUIElement?) {
    guard let app = NSWorkspace.shared.frontmostApplication else { return (nil, nil) }
    let root = AXUIElementCreateApplication(app.processIdentifier)
    AXUIElementSetMessagingTimeout(root, 0.4)
    AXUIElementSetAttributeValue(root, "AXManualAccessibility" as CFString, kCFBooleanTrue)
    return (app, element(root, kAXFocusedWindowAttribute))
}

func displays() -> [(CGDirectDisplayID, CGRect)] {
    var ids = [CGDirectDisplayID](repeating: 0, count: 8), count: UInt32 = 0
    CGGetActiveDisplayList(8, &ids, &count)
    return ids.prefix(Int(count)).map { ($0, CGDisplayBounds($0)) }
}

func isLocked() -> Bool {
    let session = CGSessionCopyCurrentDictionary() as? [String: Any]
    return session?["CGSSessionScreenIsLocked"] as? Bool ?? false
}

// Pictures

func capture(_ id: CGDirectDisplayID, _ size: CGSize, _ part: CGRect? = nil) async throws -> CGImage {
    if isLocked() { throw Problem(text: "The Mac is locked. Only the owner can unlock it.") }
    if !CGPreflightScreenCaptureAccess() { throw Problem(text: "no-permission") }
    let content = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: true)
    guard let display = content.displays.first(where: { $0.displayID == id }) else { throw Problem(text: "That display is gone.") }
    let away = content.applications.filter { hidden.contains($0.bundleIdentifier) || $0.processID == getpid() }
    let settings = SCStreamConfiguration()
    settings.width = Int(size.width)
    settings.height = Int(size.height)
    settings.showsCursor = false
    settings.captureResolution = .best
    if let part { settings.sourceRect = part }
    return try await SCScreenshotManager.captureImage(contentFilter: SCContentFilter(display: display, excludingApplications: away, exceptingWindows: []), configuration: settings)
}

func jpeg(_ image: CGImage) -> String {
    NSBitmapImageRep(cgImage: image).representation(using: .jpeg, properties: [.compressionFactor: 0.82])?.base64EncodedString() ?? ""
}

func grey(_ image: CGImage, _ width: Int, _ height: Int) -> [UInt8] {
    var pixels = [UInt8](repeating: 0, count: width * height)
    pixels.withUnsafeMutableBytes { raw in
        let context = CGContext(data: raw.baseAddress, width: width, height: height, bitsPerComponent: 8, bytesPerRow: width,
                                space: CGColorSpaceCreateDeviceGray(), bitmapInfo: CGImageAlphaInfo.none.rawValue)
        context?.interpolationQuality = .high
        context?.draw(image, in: CGRect(x: 0, y: 0, width: width, height: height))
    }
    return pixels
}

// For the badge: 1 bit per pixel, spread over the whole range first, so that a white page and a black one both show their shapes.
func miniature(_ image: CGImage) -> (Int, Int, String) {
    let width = 96, height = min(60, max(8, 96 * image.height / image.width))
    let pixels = grey(image, width, height)
    var near = [Double](repeating: 0, count: pixels.count)
    for y in 0..<height { for x in 0..<width {
        var sum = 0.0, count = 0.0
        for v in max(0, y - 3)...min(height - 1, y + 3) { for u in max(0, x - 3)...min(width - 1, x + 3) { sum += Double(pixels[v * width + u]); count += 1 } }
        near[y * width + x] = sum / count
    } }
    let sorted = pixels.sorted(), low = Double(sorted[sorted.count / 20]), high = max(low + 40, Double(sorted[sorted.count * 19 / 20]))
    var level = pixels.indices.map { min(262, max(-8, (Double(pixels[$0]) - low) / (high - low) * 255 + (Double(pixels[$0]) - near[$0]) * 1.8)) }
    var bits = [UInt8](repeating: 0, count: (width + 7) / 8 * height)
    for y in 0..<height { for x in 0..<width {
        let old = level[y * width + x], isOn = old > 127
        if isOn { bits[y * ((width + 7) / 8) + x / 8] |= 0x80 >> (x % 8) }
        let error = (old - (isOn ? 255 : 0)) / 8        // Atkinson keeps the darks clean
        for (u, v) in [(1, 0), (2, 0), (-1, 1), (0, 1), (1, 1), (0, 2)] where x + u >= 0 && x + u < width && y + v < height { level[(y + v) * width + x + u] += error }
    } }
    if bits.reduce(0, { $0 + $1.nonzeroBitCount }) > width * height / 2 { bits = bits.map { ~$0 } }     // the badge is black: a white page becomes lines on black
    return (width, height, Data(bits).base64EncodedString())
}

let useful: Set<String> = ["AXButton", "AXLink", "AXTextField", "AXTextArea", "AXCheckBox", "AXRadioButton", "AXPopUpButton", "AXMenuItem", "AXMenuButton", "AXComboBox",
                           "AXTab", "AXSlider", "AXSwitch", "AXCell", "AXRow", "AXStaticText", "AXMenuBarItem", "AXDisclosureTriangle"]

func label(_ element: AXUIElement) -> String {
    for name in [kAXTitleAttribute, kAXDescriptionAttribute, kAXHelpAttribute, "AXPlaceholderValue"] {
        if let text: String = attribute(element, name), !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty { return text }
    }
    if let title = Optional(element).flatMap({ parent -> AXUIElement? in
        var value: CFTypeRef?
        return AXUIElementCopyAttributeValue(parent, kAXTitleUIElementAttribute as CFString, &value) == .success && value != nil ? (value as! AXUIElement) : nil
    }), let text: String = attribute(title, kAXValueAttribute) { return text }
    return ""
}

// Some controls lie behind the Dock or another window: a click there would hit something else.
func isOnTop(_ point: CGPoint, _ pid: pid_t) -> Bool {
    var hit: AXUIElement?, owner: pid_t = 0
    guard AXUIElementCopyElementAtPosition(AXUIElementCreateSystemWide(), Float(point.x), Float(point.y), &hit) == .success, let hit else { return true }
    AXUIElementGetPid(hit, &owner)
    return owner == pid
}

// What can be pressed or filled in the front window, with its middle. Stops after a while: some trees are endless.
func controls(_ window: AXUIElement?, _ view: View) -> [String] {
    guard let window else { return [] }
    let end = Date().addingTimeInterval(0.45)
    var pid: pid_t = 0
    AXUIElementGetPid(window, &pid)
    var found: [String] = [], queue = [window], next = 0
    while next < queue.count, found.count < 90, Date() < end {
        let one = queue[next]
        next += 1
        let role: String = attribute(one, kAXRoleAttribute) ?? ""
        if useful.contains(role), role != "AXStaticText", role != "AXCell", role != "AXRow", let box = frame(one), box.width > 2, box.height > 2, view.screen.contains(CGPoint(x: box.midX, y: box.midY)) {
            var text = label(one)
            if text.isEmpty, let value: String = attribute(one, kAXValueAttribute) { text = value }
            if !text.isEmpty || role.hasPrefix("AXText"), isOnTop(CGPoint(x: box.midX, y: box.midY), pid) {
                let at = view.pixel(CGPoint(x: box.midX, y: box.midY))
                found.append("\(role.dropFirst(2)) \"\(text.prefix(50).replacingOccurrences(of: "\n", with: " "))\" \(at.0),\(at.1)")
            }
        }
        if let children: [AXUIElement] = attribute(one, "AXVisibleChildren") ?? attribute(one, kAXChildrenAttribute) { queue += children.prefix(200) }
    }
    return found
}

func look(_ given: [String: Any]) async throws -> [String: Any] {
    let (app, window) = front()
    let all = displays()
    guard var chosen = all.first else { throw Problem(text: "No display is on.") }
    let middle = window.flatMap(frame).map { CGPoint(x: $0.midX, y: $0.midY) } ?? CGEvent(source: nil)?.location ?? .zero
    chosen = all.first { $0.1.contains(middle) } ?? chosen
    if let wanted = given["screen"] as? Int {
        guard all.indices.contains(wanted - 1) else { throw Problem(text: "There are \(all.count) displays.") }
        chosen = all[wanted - 1]
    }
    let now = View(screen: chosen.1, id: chosen.0, size: pictureSize(chosen.1.size))
    let image = try await capture(chosen.0, now.size)
    view = now
    baseline = try await still()
    let small = miniature(image)
    let place = CGEvent(source: nil)?.location ?? .zero
    var found: [String: Any] = ["jpg": jpeg(image), "w": Int(now.size.width), "h": Int(now.size.height), "tw": small.0, "th": small.1, "tiny": small.2,
                                "app": app?.localizedName ?? "", "title": window.flatMap { attribute($0, kAXTitleAttribute) as String? } ?? "", "displays": all.count,
                                "display": (all.firstIndex { $0.0 == chosen.0 } ?? 0) + 1, "controls": controls(window, now)]
    if now.screen.contains(place) { found["cursor"] = [now.pixel(place).0, now.pixel(place).1] }
    if let id = app?.bundleIdentifier, hidden.contains(id) { found["hidden"] = true }
    return found
}

func zoom(_ given: [String: Any]) async throws -> [String: Any] {
    guard let view, let region = given["region"] as? [Double], region.count == 4, region[2] > region[0], region[3] > region[1] else { throw Problem(text: "The region is not valid.") }
    let from = try view.point(region[0], region[1]), to = try view.point(region[2], region[3])
    let part = CGRect(x: from.x - view.screen.minX, y: from.y - view.screen.minY, width: to.x - from.x, height: to.y - from.y)
    let scale = min(longest / part.width, highest / part.height, 4)
    return ["jpg": jpeg(try await capture(view.id, CGSize(width: (part.width * scale).rounded(), height: (part.height * scale).rounded()), part))]
}

var baseline: [UInt8] = []

func still() async throws -> [UInt8] {
    guard let view else { return [] }
    return grey(try await capture(view.id, CGSize(width: 320, height: 200)), 80, 50)
}

func differ(_ one: [UInt8], _ other: [UInt8]) -> Bool {
    one.count != other.count || zip(one, other).reduce(0) { $0 + (abs(Int($1.0) - Int($1.1)) > 10 ? 1 : 0) } > 6
}

// Waits until the screen has changed since the last picture, for `grace` seconds at most, and then stood still for `calm` seconds
func settle(_ most: Double, grace: Double, calm: Double) async throws {
    let start = Date()
    var last: [UInt8] = [], since = Date(), hasChanged = false
    try await Task.sleep(for: .milliseconds(90))
    while Date().timeIntervalSince(start) < most {
        let now = try await still()
        if differ(now, last) { since = Date() }
        hasChanged = hasChanged || differ(now, baseline)
        if hasChanged || Date().timeIntervalSince(start) > grace, Date().timeIntervalSince(since) >= calm { return }
        last = now
        try await Task.sleep(for: .milliseconds(60))
    }
}

// What lies under a point, by its name in the app, or by the words that can be read there
func under(_ point: CGPoint) async -> [String: Any] {
    var found: [String: Any] = [:]
    var hit: AXUIElement?
    let system = AXUIElementCreateSystemWide()
    AXUIElementSetMessagingTimeout(system, 0.4)
    if AXUIElementCopyElementAtPosition(system, Float(point.x), Float(point.y), &hit) == .success, let hit {
        var pid: pid_t = 0
        AXUIElementGetPid(hit, &pid)
        let app = NSRunningApplication(processIdentifier: pid)
        found["app"] = app?.localizedName ?? ""
        found["hidden"] = hidden.contains(app?.bundleIdentifier ?? "")
        found["guard"] = guards.contains(app?.bundleIdentifier ?? "")
        var one: AXUIElement? = hit
        for _ in 0..<4 {                // the words often sit inside of the button
            guard let now = one else { break }
            let role: String = attribute(now, kAXRoleAttribute) ?? ""
            if found["role"] == nil { found["role"] = role }
            let text = label(now)
            if !text.isEmpty, text.count < 80, frame(now).map({ $0.height < 160 }) ?? true {
                found["label"] = text
                if ["AXButton", "AXLink", "AXMenuItem", "AXMenuButton", "AXPopUpButton", "AXCheckBox"].contains(role) { found["role"] = role }
                break
            }
            one = element(now, kAXParentAttribute)
        }
    }
    if found["label"] == nil, let words = await read(point) { found["words"] = words }
    return found
}

func read(_ point: CGPoint) async -> String? {
    guard let view else { return nil }
    let part = CGRect(x: point.x - 130, y: point.y - 28, width: 260, height: 56).intersection(view.screen)
    guard part.width > 40, part.height > 16,
          let image = try? await capture(view.id, CGSize(width: part.width * 2, height: part.height * 2), part.offsetBy(dx: -view.screen.minX, dy: -view.screen.minY)) else { return nil }
    let request = VNRecognizeTextRequest()
    request.recognitionLanguages = ["zh-Hans", "en-US"]
    request.usesLanguageCorrection = false
    try? VNImageRequestHandler(cgImage: image).perform([request])
    let at = CGPoint(x: (point.x - part.minX) / part.width, y: 1 - (point.y - part.minY) / part.height)
    let lines = (request.results ?? []).filter { $0.boundingBox.insetBy(dx: -0.06, dy: -0.18).contains(at) }
    return lines.compactMap { $0.topCandidates(1).first?.string }.first
}

func focus() -> [String: Any] {
    guard let app = NSWorkspace.shared.frontmostApplication else { return [:] }
    let root = AXUIElementCreateApplication(app.processIdentifier)
    AXUIElementSetMessagingTimeout(root, 0.4)
    var found: [String: Any] = ["app": app.localizedName ?? "", "hidden": hidden.contains(app.bundleIdentifier ?? ""), "secure": IsSecureEventInputEnabled()]
    if let one = element(root, kAXFocusedUIElementAttribute) {
        found["role"] = attribute(one, kAXRoleAttribute) as String? ?? ""
        found["label"] = String(label(one).prefix(80))
        if attribute(one, kAXSubroleAttribute) as String? == "AXSecureTextField" { found["secure"] = true }
    }
    return found
}

// Hands

let source = CGEventSource(stateID: .hidSystemState)
let codes: [String: Int] = [
    "return": kVK_Return, "enter": kVK_Return, "kp_enter": kVK_ANSI_KeypadEnter, "tab": kVK_Tab, "space": kVK_Space, "backspace": kVK_Delete, "delete": kVK_ForwardDelete,
    "escape": kVK_Escape, "esc": kVK_Escape, "up": kVK_UpArrow, "down": kVK_DownArrow, "left": kVK_LeftArrow, "right": kVK_RightArrow, "home": kVK_Home, "end": kVK_End,
    "page_up": kVK_PageUp, "pageup": kVK_PageUp, "prior": kVK_PageUp, "page_down": kVK_PageDown, "pagedown": kVK_PageDown, "next": kVK_PageDown,
    "f1": kVK_F1, "f2": kVK_F2, "f3": kVK_F3, "f4": kVK_F4, "f5": kVK_F5, "f6": kVK_F6, "f7": kVK_F7, "f8": kVK_F8, "f9": kVK_F9, "f10": kVK_F10, "f11": kVK_F11, "f12": kVK_F12,
    "a": kVK_ANSI_A, "b": kVK_ANSI_B, "c": kVK_ANSI_C, "d": kVK_ANSI_D, "e": kVK_ANSI_E, "f": kVK_ANSI_F, "g": kVK_ANSI_G, "h": kVK_ANSI_H, "i": kVK_ANSI_I, "j": kVK_ANSI_J,
    "k": kVK_ANSI_K, "l": kVK_ANSI_L, "m": kVK_ANSI_M, "n": kVK_ANSI_N, "o": kVK_ANSI_O, "p": kVK_ANSI_P, "q": kVK_ANSI_Q, "r": kVK_ANSI_R, "s": kVK_ANSI_S, "t": kVK_ANSI_T,
    "u": kVK_ANSI_U, "v": kVK_ANSI_V, "w": kVK_ANSI_W, "x": kVK_ANSI_X, "y": kVK_ANSI_Y, "z": kVK_ANSI_Z, "0": kVK_ANSI_0, "1": kVK_ANSI_1, "2": kVK_ANSI_2, "3": kVK_ANSI_3,
    "4": kVK_ANSI_4, "5": kVK_ANSI_5, "6": kVK_ANSI_6, "7": kVK_ANSI_7, "8": kVK_ANSI_8, "9": kVK_ANSI_9, "minus": kVK_ANSI_Minus, "-": kVK_ANSI_Minus, "equal": kVK_ANSI_Equal,
    "=": kVK_ANSI_Equal, "comma": kVK_ANSI_Comma, ",": kVK_ANSI_Comma, "period": kVK_ANSI_Period, ".": kVK_ANSI_Period, "slash": kVK_ANSI_Slash, "/": kVK_ANSI_Slash,
    "semicolon": kVK_ANSI_Semicolon, ";": kVK_ANSI_Semicolon, "apostrophe": kVK_ANSI_Quote, "'": kVK_ANSI_Quote, "bracketleft": kVK_ANSI_LeftBracket, "[": kVK_ANSI_LeftBracket,
    "bracketright": kVK_ANSI_RightBracket, "]": kVK_ANSI_RightBracket, "backslash": kVK_ANSI_Backslash, "\\": kVK_ANSI_Backslash, "grave": kVK_ANSI_Grave, "`": kVK_ANSI_Grave,
]
let modifiers: [String: (CGEventFlags, Int)] = [
    "cmd": (.maskCommand, kVK_Command), "command": (.maskCommand, kVK_Command), "super": (.maskCommand, kVK_Command), "meta": (.maskCommand, kVK_Command), "win": (.maskCommand, kVK_Command),
    "ctrl": (.maskControl, kVK_Control), "control": (.maskControl, kVK_Control), "alt": (.maskAlternate, kVK_Option), "option": (.maskAlternate, kVK_Option), "opt": (.maskAlternate, kVK_Option),
    "shift": (.maskShift, kVK_Shift),
]

func post(_ event: CGEvent?, _ flags: CGEventFlags = []) {
    event?.flags = flags
    event?.setIntegerValueField(.eventSourceUserData, value: mark)
    event?.post(tap: .cghidEventTap)
}

func split(_ text: String) throws -> ([(CGEventFlags, Int)], Int?) {
    var held: [(CGEventFlags, Int)] = [], key: Int?
    for part in text.lowercased().replacingOccurrences(of: "++", with: "+equal").split(separator: "+").map(String.init) {
        if let one = modifiers[part] { held.append(one) } else if let code = codes[part], key == nil { key = code } else { throw Problem(text: "Unknown key: \(part)") }
    }
    return (held, key)
}

func press(_ text: String, times: Int, hold: Double) async throws {
    let (held, key) = try split(text)
    var flags: CGEventFlags = []
    for (flag, code) in held { flags.insert(flag); post(CGEvent(keyboardEventSource: source, virtualKey: CGKeyCode(code), keyDown: true), flags) }
    if let key {
        for _ in 0..<max(1, min(100, times)) {
            post(CGEvent(keyboardEventSource: source, virtualKey: CGKeyCode(key), keyDown: true), flags)
            try await Task.sleep(for: .milliseconds(Int(max(12, hold * 1000))))
            post(CGEvent(keyboardEventSource: source, virtualKey: CGKeyCode(key), keyDown: false), flags)
            try await Task.sleep(for: .milliseconds(12))
        }
    } else { try await Task.sleep(for: .milliseconds(Int(max(30, hold * 1000)))) }
    for (flag, code) in held.reversed() { flags.remove(flag); post(CGEvent(keyboardEventSource: source, virtualKey: CGKeyCode(code), keyDown: false), flags) }
}

func type(_ text: String) async throws {
    for line in text.split(separator: "\n", omittingEmptySubsequences: false).enumerated() {
        if line.offset > 0 { try await press("return", times: 1, hold: 0) }
        var units: [UniChar] = []
        func flush() async throws {
            if units.isEmpty { return }
            for isDown in [true, false] {
                let event = CGEvent(keyboardEventSource: source, virtualKey: 0, keyDown: isDown)
                event?.keyboardSetUnicodeString(stringLength: units.count, unicodeString: units)
                post(event)
            }
            units = []
            try await Task.sleep(for: .milliseconds(7))
        }
        for character in line.element {
            let next = Array(String(character).utf16)
            if units.count + next.count > 20 { try await flush() }
            units += next
        }
        try await flush()
    }
}

func mouse(_ kind: CGEventType, _ point: CGPoint, _ button: CGMouseButton = .left, count: Int64 = 1, _ flags: CGEventFlags = []) {
    let event = CGEvent(mouseEventSource: source, mouseType: kind, mouseCursorPosition: point, mouseButton: button)
    event?.setIntegerValueField(.mouseEventClickState, value: count)
    post(event, flags)
}

func click(_ point: CGPoint, _ name: String, _ count: Int, _ flags: CGEventFlags) async throws {
    let kinds: (CGEventType, CGEventType, CGMouseButton) = name == "right" ? (.rightMouseDown, .rightMouseUp, .right)
        : name == "middle" ? (.otherMouseDown, .otherMouseUp, .center) : (.leftMouseDown, .leftMouseUp, .left)
    mouse(.mouseMoved, point, .left, count: 0, flags)
    try await Task.sleep(for: .milliseconds(45))
    for number in 1...max(1, min(3, count)) {
        mouse(kinds.0, point, kinds.2, count: Int64(number), flags)
        try await Task.sleep(for: .milliseconds(28))
        mouse(kinds.1, point, kinds.2, count: Int64(number), flags)
        try await Task.sleep(for: .milliseconds(28))
    }
}

func drag(_ from: CGPoint, _ to: CGPoint, _ flags: CGEventFlags) async throws {
    mouse(.mouseMoved, from, flags)
    try await Task.sleep(for: .milliseconds(60))
    mouse(.leftMouseDown, from, flags)
    try await Task.sleep(for: .milliseconds(120))
    for step in 1...16 {
        let part = Double(step) / 16
        mouse(.leftMouseDragged, CGPoint(x: from.x + (to.x - from.x) * part, y: from.y + (to.y - from.y) * part), flags)
        try await Task.sleep(for: .milliseconds(16))
    }
    try await Task.sleep(for: .milliseconds(140))
    mouse(.leftMouseUp, to, flags)
}

func mouse(_ kind: CGEventType, _ point: CGPoint, _ flags: CGEventFlags) { mouse(kind, point, .left, count: 1, flags) }

func scroll(_ point: CGPoint, _ direction: String, _ amount: Int, _ flags: CGEventFlags) async throws {
    mouse(.mouseMoved, point, .left, count: 0)
    try await Task.sleep(for: .milliseconds(30))
    let sign: Int32 = direction == "up" || direction == "left" ? 1 : -1
    for _ in 0..<max(1, min(50, amount)) {
        let isAcross = direction == "left" || direction == "right"
        post(CGEvent(scrollWheelEvent2Source: source, units: .pixel, wheelCount: 2, wheel1: isAcross ? 0 : sign * 80, wheel2: isAcross ? sign * 80 : 0, wheel3: 0), flags)
        try await Task.sleep(for: .milliseconds(14))
    }
}

// What the person sees: a frame round the display, what is going on, and a ring where it points. None of it is in the pictures.

final class Canvas: NSView {
    var words = "", hint = "", ring: CGPoint?, ringAt = Date(), note = "", isDriving = false
    override var isFlipped: Bool { true }
    override func draw(_ dirty: NSRect) {
        if isDriving {
            red.setStroke()
            let edge = NSBezierPath(rect: bounds.insetBy(dx: 1.5, dy: 1.5))
            edge.lineWidth = 3
            edge.stroke()
            pill(words + "   " + hint, CGPoint(x: bounds.midX, y: bounds.maxY - 74), split: words.count)
        }
        guard let ring else { return }
        let age = Date().timeIntervalSince(ringAt), size = 17 + 34 * pow(max(0, 1 - age / 0.28), 3)
        let circle = NSBezierPath(ovalIn: CGRect(x: ring.x - size, y: ring.y - size, width: size * 2, height: size * 2))
        NSColor.white.setStroke(); circle.lineWidth = 7; circle.stroke()
        red.setStroke(); circle.lineWidth = 4; circle.stroke()
        if !note.isEmpty { pill(note, CGPoint(x: min(max(ring.x, 150), bounds.maxX - 150), y: ring.y + (ring.y > bounds.maxY - 110 ? -48 : 48)), split: note.count) }
    }
    private func pill(_ text: String, _ middle: CGPoint, split: Int) {
        let line = NSMutableAttributedString(string: text, attributes: [.font: NSFont.systemFont(ofSize: 15, weight: .medium), .foregroundColor: NSColor.white])
        if split < text.count {
            line.addAttributes([.foregroundColor: NSColor(white: 0.66, alpha: 1), .font: NSFont.systemFont(ofSize: 13)], range: NSRange(location: (text.prefix(split) as Substring).utf16.count, length: line.length - (text.prefix(split) as Substring).utf16.count))
        }
        let size = line.size(), box = CGRect(x: middle.x - size.width / 2 - 18, y: middle.y - 19, width: size.width + 36, height: 38)
        NSColor(white: 0.04, alpha: 0.94).setFill()
        NSBezierPath(roundedRect: box, xRadius: 19, yRadius: 19).fill()
        line.draw(at: CGPoint(x: box.minX + 18, y: box.midY - size.height / 2))
    }
}

@MainActor final class Overlay {
    private var panel: NSPanel?
    private let canvas = Canvas()
    private var timer: Timer?
    private var until: Date?

    private func open(_ screen: CGRect) {
        let high = CGDisplayBounds(CGMainDisplayID()).height
        let place = CGRect(x: screen.minX, y: high - screen.maxY, width: screen.width, height: screen.height)
        let panel = self.panel ?? NSPanel(contentRect: place, styleMask: [.borderless, .nonactivatingPanel], backing: .buffered, defer: false)
        if self.panel == nil {
            panel.level = .screenSaver
            panel.isOpaque = false
            panel.backgroundColor = .clear
            panel.hasShadow = false
            panel.animationBehavior = .none
            panel.ignoresMouseEvents = true
            panel.hidesOnDeactivate = false
            panel.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .stationary, .ignoresCycle]
            panel.contentView = canvas
            self.panel = panel
        }
        panel.setFrame(place, display: true)
        panel.orderFrontRegardless()
        canvas.needsDisplay = true
    }

    func drive(_ screen: CGRect, _ words: String, _ hint: String) {
        canvas.isDriving = true
        canvas.words = words
        canvas.hint = hint
        open(screen)
    }

    func ring(_ screen: CGRect, _ point: CGPoint, _ note: String, for seconds: Double?) {
        canvas.ring = CGPoint(x: point.x - screen.minX, y: point.y - screen.minY)
        canvas.ringAt = Date()
        canvas.note = note
        until = Date().addingTimeInterval(seconds ?? 1.1)
        open(screen)
        timer?.invalidate()
        timer = Timer.scheduledTimer(withTimeInterval: 1 / 60, repeats: true) { _ in MainActor.assumeIsolated { overlay.tick() } }
    }

    private func tick() {
        if let until, Date() > until {
            canvas.ring = nil
            timer?.invalidate()
            if !canvas.isDriving { panel?.orderOut(nil) }
        }
        if canvas.ring == nil || Date().timeIntervalSince(canvas.ringAt) < 0.35 { canvas.needsDisplay = true }
    }

    func end() {
        canvas.isDriving = false
        canvas.needsDisplay = true
        if canvas.ring == nil { panel?.orderOut(nil) }
    }
}

let overlay = MainActor.assumeIsolated { Overlay() }

// The person comes first: a real move of the mouse, a real click or two presses of Esc end what the assistant does.
final class Guard: @unchecked Sendable {
    private let lock = NSLock()
    private var isArmed = false, way = 0.0, since = Date(), escape = Date.distantPast
    var tap: CFMachPort?

    func arm(_ on: Bool) { lock.withLock { isArmed = on; way = 0; escape = .distantPast } }
    var isOn: Bool { lock.withLock { isArmed } }

    func see(_ kind: CGEventType, _ event: CGEvent) {
        if kind == .tapDisabledByTimeout || kind == .tapDisabledByUserInput {
            if let tap { CGEvent.tapEnable(tap: tap, enable: true) }
            return
        }
        guard event.getIntegerValueField(.eventSourceUserData) != mark else { return }
        let isTaken = lock.withLock { () -> Bool in
            guard isArmed else { return false }
            switch kind {
            case .mouseMoved, .leftMouseDragged:
                if Date().timeIntervalSince(since) > 0.4 { way = 0 }
                since = Date()
                way += hypot(event.getDoubleValueField(.mouseEventDeltaX), event.getDoubleValueField(.mouseEventDeltaY))
                guard way > 24 else { return false }
            case .keyDown:
                guard event.getIntegerValueField(.keyboardEventKeycode) == Int64(kVK_Escape) else { return false }
                defer { escape = Date() }
                guard Date().timeIntervalSince(escape) < 0.6 else { return false }
            default: break
            }
            isArmed = false
            return true
        }
        if isTaken { say(["event": "taken"]) }
    }

    func start() {
        guard tap == nil, AXIsProcessTrusted() else { return }
        let kinds: [CGEventType] = [.mouseMoved, .leftMouseDragged, .leftMouseDown, .rightMouseDown, .keyDown]
        tap = CGEvent.tapCreate(tap: .cgSessionEventTap, place: .headInsertEventTap, options: .listenOnly, eventsOfInterest: kinds.reduce(0) { $0 | 1 << $1.rawValue },
                                callback: { _, kind, event, _ in hands.see(kind, event); return Unmanaged.passUnretained(event) }, userInfo: nil)
        guard let tap else { return }
        CFRunLoopAddSource(CFRunLoopGetMain(), CFMachPortCreateRunLoopSource(nil, tap, 0), .commonModes)
    }
}

let hands = Guard()
let acts: Set<String> = ["click", "move", "drag", "down", "up", "scroll", "type", "key"]

func obey(_ given: [String: Any]) async throws -> [String: Any] {
    let what = given["do"] as? String ?? ""
    func number(_ name: String) -> Double? { (given[name] as? NSNumber)?.doubleValue }
    func place(_ x: String = "x", _ y: String = "y") throws -> CGPoint {
        guard let across = number(x), let down = number(y) else { return CGEvent(source: nil)?.location ?? .zero }
        guard let view else { throw Problem(text: "Take a screenshot first.") }
        return try view.point(across, down)
    }
    if acts.contains(what) {
        if !AXIsProcessTrusted() { throw Problem(text: "no-permission") }
        if isLocked() { throw Problem(text: "The Mac is locked. Only the owner can unlock it.") }
        if !hands.isOn { throw Problem(text: "taken") }
    }
    let flags = try split(given["mods"] as? String ?? "").0.reduce(into: CGEventFlags()) { $0.insert($1.0) }
    switch what {
    case "may":
        if given["ask"] as? Bool == true {
            if !CGPreflightScreenCaptureAccess() { CGRequestScreenCaptureAccess() }
            if !AXIsProcessTrusted() { _ = AXIsProcessTrustedWithOptions(["AXTrustedCheckOptionPrompt": true] as CFDictionary) }
        }
        return ["see": CGPreflightScreenCaptureAccess(), "touch": AXIsProcessTrusted()]
    case "look": return try await look(given)
    case "zoom": return try await zoom(given)
    case "settle": try await settle(number("most") ?? 2, grace: number("grace") ?? 0.7, calm: number("calm") ?? 0.16)
    case "under": return await under(try place())
    case "focus": return focus()
    case "cursor":
        guard let view, let point = CGEvent(source: nil)?.location else { throw Problem(text: "Take a screenshot first.") }
        return ["x": view.pixel(point).0, "y": view.pixel(point).1]
    case "begin":
        hands.start()
        hands.arm(true)
        Task.detached { _ = await read(CGPoint(x: 200, y: 12)) }        // the first reading of words takes seconds
        fallthrough
    case "words":
        let screen = view?.screen ?? CGDisplayBounds(CGMainDisplayID()), words = given["words"] as? String ?? "", hint = given["hint"] as? String ?? ""
        await overlay.drive(screen, words, hint)
    case "end":
        hands.arm(false)
        await overlay.end()
    case "point":
        guard let view else { throw Problem(text: "Take a screenshot first.") }
        await overlay.ring(view.screen, try place(), given["note"] as? String ?? "", for: number("for") ?? 6)
    case "click":
        let point = try place()
        if let view { await overlay.ring(view.screen, point, "", for: nil) }
        try await click(point, given["button"] as? String ?? "left", Int(number("count") ?? 1), flags)
    case "move": mouse(.mouseMoved, try place(), .left, count: 0)
    case "down": mouse(.leftMouseDown, try place())
    case "up": mouse(.leftMouseUp, try place())
    case "drag": try await drag(try place("x0", "y0"), try place(), flags)
    case "scroll": try await scroll(try place(), given["way"] as? String ?? "down", Int(number("amount") ?? 3), flags)
    case "type": try await type(given["text"] as? String ?? "")
    case "key": try await press(given["text"] as? String ?? "", times: Int(number("times") ?? 1), hold: number("hold") ?? 0)
    default: throw Problem(text: "Unknown: \(what)")
    }
    return [:]
}

func serve() {
    let (lines, feed) = AsyncStream.makeStream(of: [String: Any].self)
    Thread.detachNewThread {
        while let line = readLine() {
            if let given = try? JSONSerialization.jsonObject(with: Data(line.utf8)) as? [String: Any] { feed.yield(given) }
        }
        exit(0)
    }
    Task.detached {
        for await given in lines {
            var answer: [String: Any]
            do { answer = try await obey(given).merging(["ok": true]) { $1 } } catch let problem as Problem { answer = ["ok": false, "err": problem.text] } catch {
                answer = ["ok": false, "err": error.localizedDescription]
            }
            answer["n"] = given["n"] ?? 0
            say(answer)
        }
    }
}

if CommandLine.arguments.contains("--may") {
    say(["see": CGPreflightScreenCaptureAccess(), "touch": AXIsProcessTrusted()])
    exit(0)
}
NSApplication.shared.setActivationPolicy(.accessory)
serve()
NSApplication.shared.run()
