// Prints what the QR codes in picture files say, one per line. Without files it reads the clipboard: a picture or text.
// --clear empties the clipboard.
import AppKit
import Vision

func codes(_ image: CGImage) -> [String] {
    let request = VNDetectBarcodesRequest()
    request.symbologies = [.qr]
    try? VNImageRequestHandler(cgImage: image).perform([request])
    return (request.results ?? []).compactMap { $0.payloadStringValue }
}

func fail(_ text: String) -> Never {
    FileHandle.standardError.write((text + "\n").data(using: .utf8)!)
    exit(1)
}

let files = Array(CommandLine.arguments.dropFirst())
let board = NSPasteboard.general
if files == ["--clear"] {
    board.clearContents()
} else if files.isEmpty {
    if let image = NSImage(pasteboard: board)?.cgImage(forProposedRect: nil, context: nil, hints: nil) {
        codes(image).forEach { print($0) }
    } else if let text = board.string(forType: .string) {
        print(text)
    } else {
        fail("The clipboard holds no picture and no text.")
    }
} else {
    for path in files {
        guard let image = NSImage(contentsOfFile: path)?.cgImage(forProposedRect: nil, context: nil, hints: nil) else {
            fail("Not a picture: \(path)")
        }
        codes(image).forEach { print($0) }
    }
}
