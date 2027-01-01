<p align="center">
  <img src="docs/images/banner.en.webp" alt="KeyBox on the AI Passport: a pixel husky at a computer, three agents working" width="100%">
</p>

<p align="center">
  <a href="https://github.com/Shadowhusky/passport-keybox/releases/latest"><img src="https://img.shields.io/github/v/release/Shadowhusky/passport-keybox?style=flat-square&color=F02814&label=release" alt="Latest release"></a>
  <a href="https://github.com/Shadowhusky/passport-keybox/actions/workflows/checks.yml"><img src="https://img.shields.io/github/actions/workflow/status/Shadowhusky/passport-keybox/checks.yml?style=flat-square&label=checks" alt="Checks"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/Shadowhusky/passport-keybox?style=flat-square&color=111" alt="MIT licence"></a>
  <a href="https://github.com/Shadowhusky/passport-keybox/stargazers"><img src="https://img.shields.io/github/stars/Shadowhusky/passport-keybox?style=flat-square&color=111" alt="Stars"></a>
</p>

<p align="center">
  <b>English</b> · <a href="README.zh-CN.md">简体中文</a> · <a href="https://shadowhusky.github.io/passport-keybox/">Try it in the browser</a> · <a href="docs/guide.md">Guide</a>
</p>

You start three coding agents, go make coffee, and one of them has been waiting for a "yes" the whole time.

KeyBox puts them on the badge around your neck. It chimes when one needs an answer. While it hangs there, it also types your 2FA codes, listens to what you want done on your Mac, and knows when it will rain.

<a href="https://shadowhusky.github.io/passport-keybox/#film"><img src="docs/images/film.en.webp" alt="Watch the 33 second film" width="100%"></a>

## What it does

<p align="center">
  <img src="docs/images/agents.en.webp" alt="The husky types while agents work, the list of sessions, one session step by step, then a red page shows a question" width="32%">
  <img src="docs/images/assistant.en.webp" alt="A spoken request, the Mac's screen in miniature, and the answer" width="32%">
  <img src="docs/images/codes.en.webp" alt="A 2FA code, a countdown, and the code being typed" width="32%">
</p>

- **Watches your agents.** Claude Code and Codex: who works, for how long, who waits for you.
- **Answers them too.** Allow a command, pick an option, or hold OK and say it. No walk back to the desk.
- **Does what you say.** Hold OK and talk. It works on your Mac by itself, gives coding jobs to Claude Code, and can use everything on the badge: ask for a stock price, a timer or the lights. Only dangerous steps need your OK on the badge.
- **Keeps things in mind.** "Remind me at six", "every morning at eight, tell me about my day", "tell me when the download is done". It also remembers what you told it about yourself.
- **Holds your SSH key.** `git push` waits until you press OK on the badge, whoever typed it: you or an agent.
- **Types your codes.** 2FA and passwords go straight into any computer over Bluetooth. Import from Google Authenticator.

<p align="center">
  <img src="docs/images/today.en.webp" alt="A turning globe with the time, two events and the rain" width="32%">
  <img src="docs/images/speed.en.webp" alt="A running speed test" width="32%">
  <img src="docs/images/snake.en.webp" alt="Snake" width="32%">
</p>
<p align="center">
  <img src="docs/images/ssh.en.webp" alt="git push asks for the SSH key in the badge, OK signs" width="32%">
  <img src="docs/images/guard.en.webp" alt="The husky sleeps on guard, notices movement and barks" width="32%">
  <img src="docs/images/sunrise.en.webp" alt="A sunrise in big pixels, then the alarm" width="32%">
</p>

- **Knows your day.** Next meeting, weather, and what time the rain starts.
- **Has handy tools.** Speed test, Wi-Fi as a QR code, copied text to your phone, Mac status, timer.
- **Guards your desk.** Leave it there: the husky notices movement through Wi-Fi, barks, and writes down when.
- **Wakes you up.** A slow sunrise on the screen, then a tune.
- **Measures the room.** Sonar up to 5 m, with nothing but its speaker and microphone.
- **Plays music.** Move a hand above the screen: the air organ turns its height into notes.
- **Shows your money.** Your Trading 212 holdings, live, and the markets you follow. Read only, one press hides the amounts, and it can be a page of the home screen.
- **And yes, Snake.** Meetings can be long.

There is more: a name pass with a QR code, media and slide remote, smart home buttons, a finder for lost Bluetooth things, a Wi-Fi channel meter.

<img src="docs/images/more.en.png" alt="Menu, name pass, a command waiting for approval, Mac status, sonar, device finder" width="100%">

Every screen here is the real interface, with made-up data. You can press its buttons [in the browser](https://shadowhusky.github.io/passport-keybox/).

## Install

You need a **FoloToy AI Passport, TRAE edition**, a Mac with Apple silicon, and a USB-C cable.

```bash
git clone https://github.com/Shadowhusky/passport-keybox.git && cd passport-keybox
./setup.sh
```

Plug the badge in. The setup then goes with you through five steps: it backs the badge up and adds KeyBox next to the original firmware, connects it to your Wi-Fi, lets you choose a model for the voice assistant, and starts the hub, the small program on your Mac that the badge talks to. Enter takes the suggestion. `keybox setup` runs it again at any time.

The original firmware stays. Switch to it in the badge's settings, come back with `keybox toolbox`, or take KeyBox off with `keybox uninstall`.

> [!WARNING]
> Never run `idf.py flash` on this badge. It overwrites the original firmware. `keybox install` looks at the badge first and refuses if it is laid out in another way.

**The voice assistant thinks with the model you choose:** Claude, DeepSeek, Kimi, Qwen, GLM, OpenAI, Gemini, or one on your own Mac through Ollama or LM Studio. `keybox ai` changes it. KeyBox is made and tested with Claude, the others are newer here. Without a key, holding OK turns your speech into text, on your Mac. The badge reads the answers out: `keybox voice install` gives it a natural voice, and Settings turns it off.

## How it fits together

<img src="docs/images/wiring.en.png" alt="The badge talks to your Mac over the cable or encrypted Wi-Fi, and to any computer as a Bluetooth keyboard. The Mac talks to the AI model you chose only with your own key." width="100%">

## Good to know

- **Treat it like a house key.** Your secrets are encrypted, but the key sits on the same chip. Someone who has the badge can use it. Don't make it your only second factor.
- **What leaves your Mac:** with the assistant on, your words, command results and screenshots it needs go to the company whose model you chose. Recordings and the badge's codes and passwords never do. Ask it about your investments and your holdings go along too; otherwise they stay on your Mac. Yahoo Finance is asked about the markets you follow and the companies you ask about, and never told what you hold.
- **It can't copy door cards.** The hardware has no reader for that.
- **Other editions of the AI Passport** store their data differently, so the installer leaves them alone.
- **No Windows or Linux hub.** Codes, passwords, shortcuts and the remote still work there over Bluetooth.

## Hack on it

You don't need the badge to change the interface. The simulator draws every page on your Mac:

```bash
python3 tools/sim/run.py           # all pages, English and Chinese, into build-host/sim
./tools/build_keybox.sh            # firmware, in Docker
./tools/deploy_keybox.sh           # onto your badge
```

The [guide](docs/guide.md) covers every feature, command and folder. The [link protocol](docs/link-protocol.md) is there if you want to write your own hub.

## Thanks

[FoloToy](https://github.com/FoloToy/ai-passport) for the badge and its open board support. The makers of LVGL, Spleen, Unifont, Fusion Pixel, Departure Mono and Phosphor, see [THIRD_PARTY.md](THIRD_PARTY.md). A community project, not made or endorsed by FoloToy, TRAE, Anthropic or OpenAI.

## Stars

<a href="https://star-history.com/#Shadowhusky/passport-keybox&Date">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="https://api.star-history.com/svg?repos=Shadowhusky/passport-keybox&type=Date&theme=dark">
    <img src="https://api.star-history.com/svg?repos=Shadowhusky/passport-keybox&type=Date" alt="Star history" width="640">
  </picture>
</a>

[MIT](LICENSE)
