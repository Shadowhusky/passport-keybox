# KeyBox guide

Everything the badge and the `keybox` command do. For the short version, see the [README](../README.md). 中文：[guide.zh-CN.md](guide.zh-CN.md)

> **Never run `idf.py flash` on this badge.** It writes over the original TRAE firmware. Use `keybox install`. It checks the badge first and leaves the original firmware alone.

## Three buttons

| Press | What it does |
|---|---|
| UP, DOWN | Flip through the home screen, move in a list. Hold them to jump five rows |
| OK | Open, send, start |
| Hold OK | On the home screen: speak, and let go when you are done. On other pages: back. It also cancels typing that has not started |
| Hold OK for 5 seconds | Restart. Nothing is lost |

Other hold actions are written at the bottom of each page.

**Language:** Settings, first row. Or `keybox lang zh` and `keybox lang en` from the Mac.

## Start here

**Bluetooth:** open Bluetooth settings on the computer, choose **KeyBox** and allow it. The link icon at the top of the badge turns black.

**Everything at once:** plug the badge in and run `keybox setup`. It asks step by step: the badge, Wi-Fi, the voice assistant, calendar and weather, the hub. It shows what is set already, so you can run it again to change one thing. `./setup.sh` starts it by itself, and so does the first `keybox hub`.

**Or one by one.** Your Mac, for agents, speech and the day: plug the badge in once, then keep the hub running.

```bash
keybox link-mac          # once, with the cable: pairs the badge with this Mac
keybox hub               # leave it open
keybox hub-install       # or this instead: starts it at every login. hub-uninstall undoes it
```

The hub works over the cable, and over Wi-Fi when both are on the same network. It types for the badge, so it needs Accessibility permission. Bluetooth does not.

**Wi-Fi:** on the badge choose Wi-Fi, Set up by phone, and scan the code. Or from the Mac: `keybox wifi "My Wi-Fi" --apply`. Only 2.4 GHz networks work.

Wi-Fi and Bluetooth take turns, because the chip does not have the memory for both. Turning one on pauses the other.

## What is on the badge

### Home screen

UP and DOWN flip through the pages, then the menu. You choose the pages: **Settings, Home pages** turns on Agents, Today, Name card, Investments, Markets and Mac status. The one you turn on first comes first.

- **Agents**: every Claude Code and Codex session on your Mac, which ones work, for how long, and which ones wait. OK opens the list: the marked session shows its last words below, and the ones that wait for you come first. When an agent asks something, or a job of a minute or more is done, the badge chimes and shows it. Settings, Agent alerts limits this to questions or turns it off.
  - **Open a session** with OK: the step it is at right now, its last words, and what you asked. Hold Up or Down to go to the next session.
  - **OK opens its menu**: send a quick answer ("Yes, go ahead", "Go on", "Check it once more"), speak to it, have its words read out, bring its window to the front on the Mac, or stop a job that the voice assistant started.
  - **Answer from the badge**: open the session, then
    - a question with options: Up and Down move, OK sends the marked one;
    - a command that needs your yes: the badge shows the whole command. OK allows it this once, Down refuses, Up leaves it for later;
    - anything else, or an answer in your own words: hold OK, speak, let go. You see the text first, and OK sends it.

    The question stays open on the Mac as well, and the first answer counts. The badge never says "always allow". A command that does not fit on one screen can only be refused or allowed on the Mac.
  - Codex sessions take a spoken answer at once. For Claude Code, run `keybox agents on`: it adds two hooks to `~/.claude/settings.json`, changes nothing else and keeps a copy of the file. `keybox agents off` takes them out. They do nothing while the hub is off, and `claude -p` is left alone.
  - Not from the badge: Codex's own questions about commands, and accepting a plan of Claude Code. You can speak an answer to the plan, and Claude goes on planning with it.
  - Whoever holds the badge can answer. Leave this off if other people carry it around.
- **Today**: the time, your next events, and when rain starts. Five minutes before an event the badge tells you. Both parts are off until you turn them on: `keybox hub-set --calendar on` and `keybox hub-set --city London`.
- **Pass**: your name, one line and a QR code. Fill it in on the web page, or with `keybox pass --name "Sam Lee" --line "Makes things" --link https://example.com`.
- **Voice assistant**: hold OK on the home screen, say what you want in Chinese or English, let go. The assistant does it: "open GitHub and start a five minute timer", "which app uses the most memory", "show me the code for GitHub", "turn on the desk lamp", "what are my agents doing", "type: see you at three", "note: send the contract by Friday". Hold OK on the answer to go on. Up or Down stops it.
  - **Choose its model** with `keybox ai`. It opens the page where you make a key, tries the key with one short question, and keeps it in `~/.config/keybox`, where only you can read it. `keybox ai off` turns the assistant off and deletes the key of the model in use.

    | | Usual model | For hard requests | |
    |---|---|---|---|
    | `keybox ai claude` | claude-haiku-5-5 | claude-sonnet-5-6 | KeyBox is made and tested with it. The only one with its own web search |
    | `keybox ai deepseek` | deepseek-flash | deepseek-v4-pro | The strong one cannot see pictures, so work on the screen stays with the usual one, which then thinks longer |
    | `keybox ai kimi` | kimi-k3.2-flash | kimi-k3.1-pro | Keys of kimi.ai and kimi.com both work |
    | `keybox ai qwen` | qwen3.8-flash | qwen4-max | Keys of Singapore and Beijing both work |
    | `keybox ai glm` | glm-5.3-flash | glm-5.4 | Keys of z.ai and bigmodel.cn both work |
    | `keybox ai openai` | gpt-6-luna | gpt-6.1-terra | |
    | `keybox ai gemini` | gemini-3.5-flash-lite | gemini-helium | |
    | `keybox ai other` | your choice | the same | Anything that speaks the chat format of OpenAI. For Ollama and LM Studio on your Mac, take a model that can use tools and give it a context of at least 32,000 tokens |

    - A new choice counts from the next request, without a restart. `keybox ai model NAME` takes another model of the same company.
    - The others get the same tools as Claude, and the same questions on the badge before anything dangerous. How well they find their way on the screen differs: watch the first few jobs.
  - **It sees the screen and works on it**: "what does this error mean", "fill in this form with my name and order it", "show me where I move the Dock", "look it up on Wikipedia and write one sentence about it in a new document". It takes a picture of the screen when the request needs one, then clicks, types and scrolls. A red frame and a line at the bottom of the Mac's screen say what it is doing, and the badge shows the screen in miniature with a red cross where it clicks.
    - You come first: move the mouse, click, press Esc twice, or press UP or DOWN on the badge, and it stops. Hold OK and speak to correct it ("no, the other one") or to let it go on.
    - It asks on the badge before it presses anything that sends, deletes, buys, publishes or allows something, and before Return in a chat with people. That check goes by the words on the button, so a button with only a picture can slip through: watch it when it matters.
    - It never types into password fields, never answers macOS's own permission questions, and password managers are left out of the pictures.
    - macOS asks once whether the program that runs the hub (your terminal) may record the screen: switch it on, choose Later when macOS wants to quit it, and ask the assistant again. `keybox hub-status` shows whether it is allowed.
    - Everything else that is visible on the screen is in the picture that goes to the company of your model. Close what they should not see.
  - **It knows the rest of KeyBox**: "how are my stocks doing", "what does Tesla cost", "what's next in my calendar", "how much battery does the badge have", "put Investments on the home screen", "follow Bitcoin", "guard my desk", "change the line on my name card", "how do I add a 2FA code". For the last kind it reads this guide.
    - Holdings come from your Trading 212 account, other prices from Yahoo Finance. It reads and never trades. With **Hide amounts** on, it gets and tells only prices and percentages.
  - When a request is hard or something goes wrong, it hands over to the stronger model by itself, and stays with it until the conversation ends. That one makes fewer detours and costs more: Claude Sonnet 10 to 20 times as much as Haiku. Say "think hard" or "用强模型" to have it from the start. `keybox ai strong` uses it always, `keybox ai fast` goes back. With Claude Haiku, a job on the screen costs about one US cent or less.
  - **It works on its own and only asks about what is dangerous**: deleting, `sudo`, `git push`, publishing, sending, buying, anything with keys or passwords. Then the badge shows the whole command and waits: OK runs it, Up or Down does not, and after a minute the answer is no.
    - A fixed list decides the clear cases. For the rest, the usual model has a second look: it gets your words and the step, not what the assistant has read, and when it has doubts or does not answer, you are asked. It is a good judge, not a perfect one. Keep a backup of what matters.
    - Tired of one question? Say "don't ask me about git push here any more" and confirm it once on the badge. That holds for one folder, and for a push, a pull request or a deployment. Forced pushes, other addresses, deleting, `sudo` and keys are always asked about. `keybox memory` lists what you allowed, `keybox memory ask-again` takes it back.
  - **It works later, too**: "remind me at six to call Anna", "every weekday at half past eight, tell me about my day", "tell me when the download is done", "tell me when example.com is up again". The badge chimes and shows it, and chimes twice more until you press a button. Without a badge in reach it is a notification on the Mac, and the badge tells you once it is back.
    - "What is planned?" lists it all, "forget the one about Anna" takes one back. The hub has to run at that time. What should have been done more than two hours ago, while the Mac slept, is left out; reminders always come.
    - Nobody is there to say yes then, so it leaves out whatever would have to ask you, and does not touch the screen.
  - **It remembers what you tell it**: "the shop means my shop-web project", "always answer in English". It stays on your Mac, and goes to the model at the start of each conversation. `keybox memory` shows it, `keybox memory forget 2` drops one.
  - Give it a manner of speaking: "talk like a pirate from now on", "short and dry, please". `keybox hub-set --manner off` ends it.
  - Short orders (a timer, the volume, the next song, lock the Mac, open a page of the badge) are done at once, without asking the model. Longer answers show and are read out while they are still being written.
  - **Coding goes to Claude Code**: "fix the login page in my shop project", "add a dark mode", "tell the shop session to run the tests again". It starts a session in that project, in the background and in Claude Code's own auto mode. The badge lists it, and tells you when it is finished or has a question.
    - It needs Claude Code on the Mac, and you must have opened that project (or the folder around it) in Claude Code once. It uses your Claude Code account, not the API key.
    - It changes the project itself. When another session is at work there, it takes a copy of its own (a git worktree). `claude attach` opens the session on the Mac.
  - Your Mac turns the speech into text by itself (macOS 26). The text, the results of commands, the names it had to look up, the folders of your Claude Code and Codex projects, its pictures of the screen, and your holdings, events or notes when you ask about them, go to the company of the model you chose. The badge's login codes and passwords, and the recordings, do not.
  - The badge reads the answer out, and moves with the voice. OK stops it. Turn it off in Settings, Speak answers, or say "don't read your answers out"; at volume 0 it stays quiet too.
    - `keybox voice install` puts a natural voice on your Mac: a download of about 2.5 GB, for Macs with Apple silicon and Apple's command line tools (`xcode-select --install`). Until then macOS speaks. The voice is made on your Mac, takes about 1.6 GB of memory while it is in use, and leaves again after a minute and a half of quiet.
    - `keybox voice` lists the voices, `keybox voice try` plays them on the Mac, `keybox voice Serena` chooses one. Chinese and English each have their own. Too slow or too fast? Say so, or run `keybox voice faster`, `slower` or `normal`.
- **Speech to text**: Tools, Speak to type or Speak a note. Without an API key, holding OK on the home screen does the same: the words are typed where the cursor is, in Chinese, English or both, and on the Today face they go into `~/KeyBox Notes.md`. Without Accessibility permission they go to the clipboard. The Mac writes them down by itself with `whisper-cpp`; nothing goes to a cloud service and the recording is deleted right after. It needs `brew install whisper-cpp` and `ggml-large-v3-turbo-q5_0.bin` or `ggml-base.bin` in `~/.cache/whisper.cpp`.

### Keys

- **2FA codes**: 20 accounts, SHA-1 or SHA-256, 6 to 8 digits. Press OK, click the box on the computer, and the badge types the code after 3 seconds. Press OK again to cancel. Hold UP to add Enter.
- **Passwords**: 16 logins. It types the user name, Tab, the password and, if you want, Enter. Hold UP shows or hides the password.
- **Shortcuts**: 24 places, 12 filled in. A key combination (`cmd+shift+4`), a media key (`c:mute`) or a line of text (`text:Hello`).
- **HTTP keys**: 8 buttons that call a web address, for Home Assistant, webhooks and similar.
- **Wake a PC**: 4 computers, by Wake-on-LAN.
- **SSH key**: a key that is made in the badge and never leaves it. `ssh` and `git push` wait until you press OK, and the badge shows the server, the user and the program that asks.
  - Make it on the badge: Keys, SSH key. Then run `keybox ssh on` on the Mac, and `keybox ssh` to see the public key. Add that to GitHub or to `~/.ssh/authorized_keys` on your server.
  - `keybox ssh on` adds a marked block to `~/.ssh/config` and keeps a copy of the file. `keybox ssh on github.com my-server` limits it to these hosts, `keybox ssh off` takes the block out. Your other keys keep working.
  - It needs the hub. For signed commits: `git config gpg.format ssh`, `git config user.signingkey ~/.config/keybox/ssh.pub`, and start Git with `SSH_AUTH_SOCK=~/.config/keybox/ssh.sock`.
  - The key is not in `keybox backup`. Keep a second way into your servers.
- **Generator**: password, hex key, UUID, dice and coin. Nothing is stored. Hold UP types the result.

### Remote

- **Media**: volume, play, next, previous, mute.
- **Slides**: next, previous, black screen, and a pointer mode that moves the mouse.
- **Mouse**: up and down, left and right, or scroll. Hold UP changes the mode, hold DOWN is a right click.
- **Mac buttons**: play, volume, lock, Mission Control and more, through the hub.

### Wi-Fi and Bluetooth

- **Nearby networks**, **channel meter** (which channel is busiest, and which one to give your router) and **set clock**.
- **Web page**: starts by itself when the badge is on Wi-Fi. Open the address shown on the badge and enter the PIN. It has the remote buttons and forms for the pass and everything above.
- **Device finder**: open Bluetooth, choose a device, and walk around. More bars means closer. OK turns on a sound that speeds up as you get near.

### Tools

- **Speed test**: download, upload and response time of the Mac's internet connection, with Apple's own test. The hub runs it. It takes 10 seconds and uses several hundred MB on a fast line, so it starts only when you press OK.
- **Share Wi-Fi**: the saved network as a code that phones join with. The code contains the password, so show it only to people you would tell it to.
- **Copied text as code**: whatever you copied on the Mac, up to 330 bytes, for a phone to scan. Text that a password manager marked as secret is not shown.
- **Alarm**: once, every day or Monday to Friday. Hold DOWN there and the badge sleeps deeply until the alarm, so the battery lasts for days. A sunrise fills the screen for five minutes, then a tune plays. Any button snoozes for nine minutes, holding OK stops it. The voice assistant sets it too: "wake me at half past seven".
- **Guard dog**: put the badge on your desk and leave the room. It notices people by how they change the Wi-Fi signal, and it hears noise. Then it barks, keeps a list with times, and the hub shows a notification on the Mac. UP makes it silent.
  - It learns the empty room for 15 seconds first. The badge restarts for this, which takes a few seconds.
  - It is a watchful pet, not an alarm system: someone who moves very little, or is far from the badge and the router, can go unnoticed. Without Wi-Fi it only hears. Nothing is recorded.
- **Sonar**: how far it is to a wall, a desk or the ceiling, from 40 cm to 5 m. Point the screen at it: the speaker and the microphone are on that side. The badge chirps 13 times a second, too high for most people to hear, and draws the echoes. OK measures: it waits until the echoes agree, then beeps and keeps the number, and when they do not agree, it says so. The line below shows the last result and multiplies the two, for the area of a room. Talking and music hardly disturb it. Large, hard surfaces work best; curtains and people swallow the sound. The speed of sound is taken for 21 °C; ten degrees more or less make 2 %.
- **Air organ**: lay the badge down, screen up, take your hands away for a second, then move a hand between 12 and 48 cm above it. Nearer is higher. Up or Down changes between notes and glide, OK starts anew.
- **Investments**: your Trading 212 holdings, and the markets you follow. The Mac fetches the prices and the badge shows them, new every 2 seconds for holdings and every 5 for markets.
  - `keybox hub-set --t212-key` asks for a Trading 212 API key (in its app: Settings, API) and keeps it in `~/.config/keybox/trading212.json`. Give the key only the permissions Account data and Portfolio: KeyBox reads and never trades. `--t212-key off` removes it.
  - Trading 212 opens its API to Invest and Stocks ISA accounts, not to CFD. **Markets** therefore shows the markets themselves: gold, US 100, US 500, oil, EUR/USD and Bitcoin, from Yahoo Finance. These are not Trading 212's own buy and sell prices, and futures (gold, oil, the US indices) arrive late, so do not trade by them.
  - `keybox hub-set --watch gold,us100,btc,TSLA` chooses others. Yahoo learns which markets you follow and which companies you ask the assistant about, never what you hold: the lines of your holdings are drawn from prices the hub has seen itself, so they begin when the hub starts.
  - **Hide amounts**, the last row, covers your total, shares and gains, and leaves the percentages. The badge remembers it.
- **Vitals**: battery of the last 24 hours and how long it will last, voltage, chip temperature, Wi-Fi signal, free memory.
- **Mac status**: processor, memory, free disk space and the three busiest apps. Percentages are of the whole Mac.

Also: stopwatch and countdown (the alarm rings on any page), torch, scoreboard, dice and coin, sound spectrum (nothing is recorded), synth, Morse code, Snake and Sky Runner.

### Settings

Language, brightness, volume, spoken answers, agent alerts, dim after, time zone, clock, how keys are sent (automatic, Bluetooth or USB), restart, deep sleep, and back to the original firmware. The screen never dims unless you ask for it.

## The `keybox` command

```bash
keybox status
keybox lang zh
keybox totp-import                                 # 2FA accounts from a QR code you copied, or: totp-import picture.png
keybox totp-add GitHub SECRET --digits 6 --period 30
keybox vault-add GitHub my_name                    # asks for the password without showing it
keybox macro-add "Screenshot" "cmd+shift+4"
keybox http-set 0 "Desk lamp" GET http://192.168.1.20/on
keybox http-set 1 "Scene" POST http://192.168.1.50:8123/api/webhook/x --header "Authorization: Bearer TOKEN" --body "{}"
keybox wol-set 0 "Gaming PC" AA:BB:CC:DD:EE:FF
keybox config brightness 90 volume 60 btname MyBadge
keybox backup -o ~/Desktop/keybox.json             # plain text, contains your secrets
keybox restore ~/Desktop/keybox.json
keybox pair-reset                                  # forgets paired computers
keybox snap -o screen.png                          # picture of the screen
keybox ssh on                                      # ssh and git use the key in the badge; off undoes it
keybox agents on                                   # lets the badge answer Claude Code; off undoes it
keybox hub-status                                  # what is connected, allowed and turned on
```

`totp-import` reads the export code of Google Authenticator (Transfer accounts, Export) and the setup code any website shows. It runs on the Mac only, skips accounts the badge already has, and never prints a key.

`totp-del`, `vault-del`, `macro-del`, `http-del` and `wol-del` take the place number, counting from 0.

A backup restores into the same places. Files made with version 1.0 also work; their items go into free places.

## What it protects, and what it does not

- Passwords, 2FA secrets, HTTP keys and the Wi-Fi password are stored encrypted (AES-256-GCM), each tied to its place.
- The key for that encryption is on the same flash chip, because the chip's own flash encryption is not switched on. Somebody who holds the badge can press its buttons, and with the right tools can read the whole flash. **Treat the badge like a house key.** Keep a backup, and do not make it your only second factor.
- The SSH key is stored in the same way. Nothing on the Mac can use it without a press on the badge, but read what the badge shows: the server name comes from the Mac.
- The hub and the badge talk over Wi-Fi with AES-256-GCM, using the key from `keybox link-mac`. See [link-protocol.md](link-protocol.md).
- The hub reads the session files of Claude Code and Codex on your Mac. It sends the badge a name, a time, your last request and the last words. With a city set, it asks Open-Meteo for the weather.
- The web page uses plain HTTP inside your network, behind a PIN that changes on every start. Use it on networks you trust.
- The setup hotspot gets a new password and a new PIN each time.
- The badge has no infrared, no sub-GHz radio and cannot read or copy door cards. The NFC tag in the case (NTAG213) is not connected to the chip. A phone app can write a web link or a contact onto it.

## Two firmwares on one badge

The original TRAE firmware and all of its data stay where they were. KeyBox lives in the part of the flash that was empty.

| Address | Content | Written by KeyBox |
|---|---|---|
| `0x8000` | Partition table: every original row, plus three new ones | on install |
| `0x9000` to `0x4FA000` | Original settings, firmware, card identity, pictures, sounds | never |
| `0x4FA000` | `otadata`: which firmware starts | on switching |
| `0x4FC000` | `keyvault`: your keys and settings | yes |
| `0x510000` | `ota_0`: KeyBox, at most 3008 KB | on install |

| Switch | How |
|---|---|
| To the original | On the badge: Settings, Original firmware. Or `keybox stock --yes` |
| Back to KeyBox | `keybox toolbox` with the badge plugged in |
| KeyBox off the badge | `keybox uninstall`. Your keys stay on the badge for a later install, `keybox uninstall --clear` erases them too |

The first `keybox install` copies the whole 8 MB flash to `~/KeyBox Backup/original-….bin`. Keep that file and do not share it: it holds your badge's own identity. If everything else fails, `esptool write-flash 0x0 FILE` puts the badge back as it was that day.

## Hardware

ESP32-C3 with 8 MB flash and no PSRAM, ST7789P3 screen (240 x 320, corners rounded by 30 px), three buttons on one ADC pin, ES8311 sound with microphone and speaker, CW2017 battery gauge, 500 mAh battery. The USB port is a fixed serial and JTAG device, so the badge cannot act as a USB keyboard by itself. That is why USB typing goes through `keybox hub`.

## Building

Run `./setup.sh` once. The firmware also needs Docker, which fetches `espressif/idf:v5.5.3` by itself.

```bash
./tools/build_keybox.sh       # unit tests, then the firmware into dist
./tools/deploy_keybox.sh      # installs that build
```

| Folder | Content |
|---|---|
| `main/core` | Button timing, key codes, 2FA maths, record formats. Plain C, tested on the Mac |
| `main/services` | Storage, Bluetooth, Wi-Fi, sound, web server, USB protocol |
| `main/ui` | Menus and pages. `T("English", "中文")` holds both languages side by side |
| `main/web` | The badge's web page |
| `tools/mac` | `keybox`, the hub and its Swift helpers |
| `tools/sim` | Draws the real UI on the Mac. `web.sh` builds it for a web page |
| `tools/readme` | Films the simulator for the pictures in the README |
| `docs/explainer` | The feature guide with a working badge. Serve the folder to view it: `python3 -m http.server` |

After adding Chinese text or an icon, run `python tools/gen_fonts.py`. It puts exactly the characters in use into the fonts. Names you type yourself use a 16 px font with 6,900 common characters.

### Checks

```bash
python3 tools/sim/run.py                          # every page, both languages: missing glyphs, overlaps, text off the screen
python3 tools/sim/run.py tools/sim/flows.txt      # button sequences
python3 tools/sim/run.py tools/sim/senses.txt     # SSH key, alarm, guard dog, vitals
python3 tools/sim/run.py tools/sim/sonar.txt      # sonar and air organ
python3 tools/sim/run.py tools/sim/market.txt     # holdings and markets
python3 tools/sim/run.py tools/sim/stress.txt     # long names, empty lists, error messages
python3 tests/run_hid_sim.py                      # typing engine
.venv/bin/python tools/mac/test_hub.py            # the hub, with a pretend badge
.venv/bin/python tests/test_install.py            # the installer, with a pretend flash chip
```

With the badge plugged in, one at a time, and with your own hub stopped. Nothing is typed on the Mac:

```bash
.venv/bin/python tools/device_check.py    # keys, radios, web page, under two minutes
.venv/bin/python tools/link_check.py      # the hub over Wi-Fi
.venv/bin/python tools/usb_check.py       # the hub over the cable
```

The simulator writes pictures to `build-host/sim/en` and `build-host/sim/zh`.
