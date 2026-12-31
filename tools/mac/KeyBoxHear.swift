// Speech in a WAV file as text, by the recogniser of macOS 26. It runs on this Mac and needs no permission.
//   keyboxhear FILE LANGUAGE... [--install]
// Prints one line of JSON per language: {"lang","text","sure"}, or {"lang","err"}.
import AVFoundation
import Foundation
import Speech

struct Heard: Encodable {
    var lang: String
    var text: String?
    var sure: Double?
    var err: String?
}

func hear(_ file: String, _ language: String, install: Bool) async -> Heard {
    guard let locale = await SpeechTranscriber.supportedLocale(equivalentTo: Locale(identifier: language)) else {
        return Heard(lang: language, err: "unsupported")
    }
    let transcriber = SpeechTranscriber(locale: locale, transcriptionOptions: [], reportingOptions: [], attributeOptions: [.transcriptionConfidence])
    do {
        if await AssetInventory.status(forModules: [transcriber]) != .installed {
            guard install else { return Heard(lang: language, err: "missing") }
            if let request = try await AssetInventory.assetInstallationRequest(supporting: [transcriber]) { try await request.downloadAndInstall() }
        }
        if file.isEmpty { return Heard(lang: language, text: "") }
        let analyzer = SpeechAnalyzer(modules: [transcriber])
        let audio = try AVAudioFile(forReading: URL(fileURLWithPath: file))
        async let found = transcriber.results.reduce(into: ("", 0.0, 0.0)) { sum, result in
            sum.0 += String(result.text.characters)
            for run in result.text.runs {
                let size = Double(result.text[run.range].characters.count)
                if let sure = run.transcriptionConfidence { sum.1 += sure * size; sum.2 += size }
            }
        }
        if let last = try await analyzer.analyzeSequence(from: audio) {
            try await analyzer.finalizeAndFinish(through: last)
        } else {
            await analyzer.cancelAndFinishNow()
        }
        let (text, sum, size) = try await found
        return Heard(lang: language, text: text.trimmingCharacters(in: .whitespacesAndNewlines), sure: size > 0 ? sum / size : 0)
    } catch {
        return Heard(lang: language, err: "failed")
    }
}

@main
struct KeyBoxHear {
    static func main() async {
        var arguments = Array(CommandLine.arguments.dropFirst())
        let install = arguments.contains("--install")
        arguments.removeAll { $0 == "--install" }
        guard arguments.count >= 2 else {
            FileHandle.standardError.write(Data("Usage: keyboxhear FILE LANGUAGE... [--install]\n".utf8))
            exit(2)
        }
        let file = arguments.removeFirst()
        await withTaskGroup(of: Heard.self) { group in
            for language in arguments { group.addTask { await hear(file, language, install: install) } }
            for await heard in group {
                if let line = try? JSONEncoder().encode(heard) { print(String(decoding: line, as: UTF8.self)) }
            }
        }
    }
}
