import EventKit
import Foundation

// KeyBoxCalendar writes the events from now to the end of tomorrow as JSON and ends.
// It is an app of its own, so that macOS asks about the calendars once, for "KeyBox Calendar".
//   --out FILE     where the JSON goes (default ~/.config/keybox/calendar.json)
//   --fake FILE    events from a JSON file instead of the calendars, for tests

struct Entry {
    let start: Date, end: Date
    let title: String, place: String
    let isAllDay: Bool, isDeclined: Bool
}

func value(after flag: String) -> String? {
    guard let at = CommandLine.arguments.firstIndex(of: flag), at + 1 < CommandLine.arguments.count else { return nil }
    return CommandLine.arguments[at + 1]
}

let out = URL(fileURLWithPath: value(after: "--out") ?? NSHomeDirectory() + "/.config/keybox/calendar.json")

func write(_ state: String, _ entries: [Entry]) {
    let coming = entries
        .filter { !$0.isAllDay && !$0.isDeclined && $0.end > Date() }
        .sorted { $0.start < $1.start }
        .prefix(20)
        .map { ["at": Int($0.start.timeIntervalSince1970), "end": Int($0.end.timeIntervalSince1970), "name": $0.title, "where": $0.place] as [String: Any] }
    let whole: [String: Any] = ["cal": state, "written": Int(Date().timeIntervalSince1970), "events": Array(coming)]
    guard let data = try? JSONSerialization.data(withJSONObject: whole, options: [.sortedKeys]) else { exit(1) }
    do {
        try data.write(to: out, options: .atomic)
        try FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: out.path)
    } catch {
        exit(1)
    }
}

func fakeEntries(_ path: String) -> [Entry] {
    guard let data = FileManager.default.contents(atPath: path),
          let list = try? JSONSerialization.jsonObject(with: data) as? [[String: Any]] else { return [] }
    return list.map {
        Entry(start: Date(timeIntervalSince1970: $0["start"] as? Double ?? 0), end: Date(timeIntervalSince1970: $0["end"] as? Double ?? 0),
              title: $0["title"] as? String ?? "", place: $0["location"] as? String ?? "",
              isAllDay: $0["allDay"] as? Bool ?? false, isDeclined: $0["declined"] as? Bool ?? false)
    }
}

if let fake = value(after: "--fake") {
    write("ok", fakeEntries(fake))
    exit(0)
}

let store = EKEventStore()
store.requestFullAccessToEvents { granted, _ in
    guard granted else {
        write("denied", [])
        exit(0)
    }
    let days = Calendar.current
    let end = days.date(byAdding: .day, value: 2, to: days.startOfDay(for: Date()))!
    let found = store.events(matching: store.predicateForEvents(withStart: Date(), end: end, calendars: nil))
    write("ok", found.map { event in
        let me = event.attendees?.first { $0.isCurrentUser }
        return Entry(start: event.startDate, end: event.endDate, title: event.title ?? "", place: event.location ?? "",
                     isAllDay: event.isAllDay, isDeclined: me?.participantStatus == .declined || event.status == .canceled)
    })
    exit(0)
}
RunLoop.main.run()
