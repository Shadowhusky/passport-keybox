# Badge ↔ Mac link

`keybox hub` runs on the Mac. It is the one process that owns the badge's USB port and serves the badge over Wi-Fi.
The same messages travel over both. Every JSON message is at most **1100 bytes** of UTF-8.

## Wi-Fi

1. **Find**: the badge broadcasts UDP `KBHUB?` + 8 random bytes to port 53421. The hub answers the sender with `KBHUB!` + the same 8 bytes.
2. **Connect**: the badge opens TCP 53421 on the address that answered.
3. **Keys**: hub sends `KBH1` + 16 random bytes `hs`. Badge sends `KBC1` + 16 random bytes `cs`.
   `key = HMAC-SHA256(token, "keybox-link" + hs + cs)`, where `token` is the text in `~/.config/keybox/bridge.token` (the badge has it from `keybox link-mac`).
4. **Frames**: `u16 BE n` + `n` bytes of AES-256-GCM ciphertext with its 16-byte tag at the end. No additional data.
   Nonce (12 bytes): direction (`1` hub to badge, `2` badge to hub), three zero bytes, `u64 BE` counter from 0, one counter per direction.
   Plaintext: one type byte, then the body. `J` = JSON, `A` = audio.
5. A frame that fails its tag closes the connection. Each side sends `hello` first; the hub sends nothing else until the badge's `hello` decrypts.
6. Both sides send `{"t":"ping"}` after 10 s of silence and drop the connection after 25 s without a frame.

## USB

- Badge to Mac: lines `KBHUB <json>` and `KBMIC <base64 audio>`, mixed with the existing `KBOUT`, `KBHID` and log lines.
- Mac to badge: `{"cmd":"hub","id":-1,"m":<json>}`. The badge gives no reply to it.
- `bridge_ping` every 1.5 s, as before; the badge treats USB as linked while pings arrive. A new USB link is greeted with `hello`, and the badge answers every `hello` on USB with its own, so a restarted hub links at once. The hub answers one only if its last was more than 3 s ago.
- When both links are up the hub sends to both; the badge sends on USB only.

## Audio

16 kHz mono, µ-law (G.711), 8 bits per sample. Badge to hub: 320 to 640 samples per message. Hub to badge: at most 512, as `A` frames on Wi-Fi and as `voice` messages with `d` on USB. The badge holds 12288 samples (0.77 s) and drops a message that does not fit. It tells how much it has played with `heard`, and the hub sends by that. A badge that sends no `heard` gets about 0.4 s ahead of the clock.

## Hub to badge

| Message | Meaning |
|---|---|
| `{"t":"hello","mac":"name","epoch":s,"tz":minutes,"type":true,"ai":true,"v":2}` | `type`: this Mac lets the hub type (Accessibility); `ai`: the voice assistant has a key; `v` ≥ 2: it knows `peek`, `act` and a `reply` with `s` |
| `{"t":"agents","work":n,"list":[{"id","app","name","st","at"}]}` | up to 8, on every change and after `hello` |
| `{"t":"event","id","name","st","secs","text","note"}` | one agent just changed; the badge decides whether to interrupt. `note`: a reminder that the owner asked for, which always does |
| `{"t":"agent","id","name","st","at","ask","text"}` | answer to `get`; `ask` = the last request (≤ 160 bytes), `text` = the last message (≤ 640 bytes) |
| `{"t":"agent",…,"app","dir","can":"rwx","do","on","i"}` | more about it, left out when a long command needs the room. `dir` = its folder; `can`: `r` read its words out, `w` show its window, `x` stop it. While it works: `do` = kind of step, `on` = with what (≤ 60 bytes), `i` = steps so far. Sent again on every change for 5 minutes after a `get` |
| `{"t":"agent",…,"n","k":"say|pick|may","o":["label"],"long":true}` | the same, for a session that the badge can answer. `n` = number of the question, new after every answer. `say`: only words; `pick`: `text` is the question, `o` its 2 to 4 options (≤ 56 bytes each); `may`: `text` is all that would run (≤ 600 bytes, never shortened), `ask` what for. `long`: it wants a yes or no, but is too long or has hidden characters. Sent again without being asked when the open question of this session changes |
| `{"t":"said","ok":true,"how":"check","text"}`, then `"sent"` or `"later"` | a spoken answer, to be read before it is sent; it reached the session, or waits until that Codex session is opened |
| `{"t":"today","cal":"ok|off|denied","events":[{"at","end","name","where"}],"wx":{"temp","high","low","code","rain"}}` | up to 4 events from now to the end of tomorrow; `wx` missing without a city; `rain` = epoch when rain starts within 12 h, or 0 |
| `{"t":"said","ok":true,"how":"typed|copied|note","text"}` | what was heard (≤ 600 bytes) |
| `{"t":"said","ok":false,"err":"silence|model|failed|gone|key|credit|busy|net"}` | `gone`: the question was answered already; the last four only from the assistant |
| `{"t":"said","ok":true,"how":"heard|step","text","i"}` | the assistant: what it understood; what it is doing now. `i` = steps on the screen so far. While it works, a `step` or `eye` comes at least every 12 s; the badge gives up after 45 s without one |
| `{"t":"eye","w":96,"h":54,"d","x","y"}` | the assistant works on the Mac's screen: a picture of it, 1 bit per pixel, rows filled up to bytes, highest bit first, base64; `h` ≤ 60. `x`,`y` = where it points, in these pixels, or missing. Without `d` only the point moves |
| `{"t":"said","ok":true,"how":"may","n","text","cmd"}` | it asks before it runs `cmd` (≤ 230 bytes, never shortened); `text` = what for. No answer in 60 s means no |
| `{"t":"said","ok":true,"how":"part","text"}` | the answer as far as it is written, at most seven times a second; only after a `rec` with `part`. A `step` after it takes it back |
| `{"t":"said","ok":true,"how":"done","text","page","p"}` | its answer; `page` and `p` only when OK should open a page of the badge |
| `{"t":"voice","on":true}`, audio, `{"t":"voice","on":false}` | the answer, read out; only after a `rec` with `say`. On USB the audio is `{"t":"voice","at":samples before it,"d":"base64"}`, no more than three at once and 66 in a second: the badge has 4 KB for lines that wait |
| `{"t":"said","ok":true,"how":"go","page","p"}` | nothing to read: open this page now |
| `{"t":"ask","n","a":"names","k":"totp|vault|macro|http|wake"}` | the names of saved entries, never their contents |
| `{"t":"ask","n","a":"press","k":"http|wake|macro","i"}`, `{…,"k":"keys","spec"}` | press a saved button or a key combination |
| `{"t":"ask","n","a":"timer","i":seconds}`, `{"t":"ask","n","a":"alarm","i":minute of the day + repeat * 2048 + on * 8192}`, `{"t":"ask","n","a":"set","bl","vol","lang","alerts","say","dim","hide","home"}` | start a countdown; set the alarm, repeat is 0 once, 1 daily, 2 Monday to Friday; change settings. `dim` = seconds, 0 never; `hide` covers amounts of money; `home` = pages of the home screen, 4 bits each from the lowest: 1 agents, 2 today, 3 name card, 4 investments, 5 markets, 6 Mac status. The last three since firmware 3.7 |
| `{"t":"ask","n","a":"state"}` | how the badge is. The answer's `l` is an object: `bat`, `chg`, `left` (minutes), `temp`, `rssi`, `up`, `fw`, `alarm` (packed as above), `due` (seconds until it rings), `timer` (seconds left), `ble`, the name card and the settings. Since 3.7, like the next two |
| `{"t":"ask","n","a":"card","k":"name|line|link","s"}`, `{"t":"ask","n","a":"add","k":"macro","spec":name,"s":keys}` | change one part of the name card; save a shortcut |
| `{"t":"key","n"}` | asks for the public SSH key; sent after `hello` |
| `{"t":"sign","n","d":"base64","host","by"}`, `{"t":"sign","n","off":true}` | sign these bytes (≤ 840) once the owner has pressed OK; it is no longer needed. The badge reads the user name from the bytes and signs nothing but SSH logins and SSHSIG messages. `host` and `by` (≤ 27 bytes) come from the Mac |
| `{"t":"did","a":"vol_up","ok":true}` | answer to `do`; with `"a":"reply"`, to a `reply` that chose something or brought its own words; with `"a":"act"`, to an `act` |
| `{"t":"speed","st":"run","down","up"}` | a speed test is running, 2 to 3 times a second; Mbit/s of the Mac's connection |
| `{"t":"speed","st":"done|fail","down","up","ms","mb"}` | the result; `ms` = idle delay, `mb` = roughly how much data it used |
| `{"t":"clip","ok":true,"text"}` | the copied text, at most 330 bytes |
| `{"t":"clip","ok":false,"err":"empty|long|hidden|failed"}` | `hidden`: a password manager marked it as secret |
| `{"t":"stats","cpu","mem","disk","top":[{"name","cpu"}]}` | percent of the whole Mac, free GB, the 3 busiest apps |
| `{"t":"mkt","tab","st","has","at","sum","g","c","n","i","r":[{"k","n","s","p","c","l","z"}]}` | prices. `tab` 0 the holdings, 1 the watchlist; `st` empty, or `net`, `key`, `refused`, `off`; `has`: there are prices, with `net` those of `at`. Total, gain and percent of the holdings. `n` rows in all, these start at `i`: key, name, shares or `late`, price, percent, 20 points 0..100 in base64, closed |
| `{"t":"mkt1","tab","k","n","p","c","g","f":[3],"l","m","from","to","z"}` | one of them: three facts as text, 96 points, `m` where the price paid or yesterday's close lies among them (-1 = outside) |

`id`: 8 characters. `app`: `claude` or `codex`. `name` ≤ 60 bytes, cut at a character. `at`, epoch seconds: when the state began; for `limit`, when the quota is back.

`st`: `work` busy · `ask` finished with a question or waiting for an answer · `done` finished · `limit` out of quota · `idle` finished more than 30 minutes ago or already seen.
Order in `list`: ask, work, limit, done, idle; newest first.

## Badge to hub

| Message | Meaning |
|---|---|
| `{"t":"hello","fw":"2.0.0","lang":"zh"}` | |
| `{"t":"get","id","peek":true}` | details of one agent; also marks it as seen, except with `peek`. An empty `id`: nobody looks at one any more |
| `{"t":"act","id","a":"read|show|stop"}` | read its last words out, show its window on the Mac, stop a job that the assistant started |
| `{"t":"rec","on":true,"to":"type|note|ask|reply","n","say":true,"part":true}` | audio follows; `say`: read the answer out; `part`: show it while it is written; `reply` is for the question `n`; `ask` is for the assistant, and the same as `type` without a key |
| `{"t":"rec","on":false}` | done speaking: transcribe |
| `{"t":"rec","on":false,"drop":true}` | forget it; also stops the assistant and the command it runs |
| `{"t":"hush"}` | stop reading the answer out |
| `{"t":"heard","n","dry","lost"}` | samples of the answer played so far, with the lost ones: at once after `voice` on, every 0.1 s, and at the end. `dry` = times nothing was left to play, `lost` = samples that did not arrive or did not fit |
| `{"t":"may","n","ok","shown"}` | answer to `may`; `shown` is false when the command did not fit the screen |
| `{"t":"reply","n","i"}`, `{"t":"reply","n","s":"words"}` | answer to the question `n` of a session: option `i`, or 1 = allow once and 0 = refuse. `s`: send these words. Without both: send what was just said. The hub takes a yes only for a command that it has shown in full |
| `{"t":"ans","n","ok","err","l":[[slot,"name"]]}` | answer to `ask`; to `state`, `l` is an object. The badge only does what `ask` says while somebody waits on the talk page |
| `{"t":"hid","l":["K 2 4","K 0 0"]}` | Wi-Fi only: the same lines as `KBHID` on USB, up to 24, in order. The hub plays them through the helper like `KBHID` |
| `{"t":"key","n","d":"base64"}` | the public SSH key, a point on P-256 (65 bytes), or empty without one; also unasked, with `n` 0, when it was made or deleted |
| `{"t":"sig","n","s":"base64"}`, `{"t":"sig","n","err"}` | the signature, r and s with 32 bytes each; or why there is none |
| `{"t":"guard","k":"on|off|move|noise"}` | the guard dog starts, stops, or noticed something |
| `{"t":"tool","a"}` | `speed`, `stop` (the speed test), `clip`, `stats` |
| `{"t":"mkt","tab","k","l"}` | wants prices, every 2 s while the page is open. `k`: tell all about this one too; `l` the language |
| `{"t":"do","a"}` | `vol_up vol_down mute play_pause next prev lock mission` |
