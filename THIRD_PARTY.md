# Third-party work

| What | Where | Licence |
|---|---|---|
| Board support from [FoloToy/ai-passport](https://github.com/FoloToy/ai-passport), with changes in `bsp_display.h` and `bsp_display_lvgl.c` | `components/bsp` | MIT, © 2026 FoloToy, [text](components/bsp/LICENSE) |
| Product picture of the AI Passport, screen redrawn | `art/readme/badge.png`, `docs/images/banner.*` | MIT, © 2026 FoloToy |
| [Spleen](https://github.com/fcambus/spleen) | `main/ui/fonts/kb_text_16.c` | BSD 2-Clause, [text](main/ui/fonts/Spleen-LICENSE.txt) |
| [GNU Unifont](https://unifoundry.com/unifont/) | `main/ui/fonts/kb_wide_16.c` | OFL 1.1, [text](main/ui/fonts/Unifont-OFL.txt) |
| [Fusion Pixel](https://github.com/TakWolf/fusion-pixel-font) | `main/ui/fonts/kb_text_12.c` | OFL 1.1, [text](main/ui/fonts/FusionPixel-OFL.txt) |
| [Departure Mono](https://github.com/rektdeckard/departure-mono) | `main/ui/fonts/kb_head_11.c` | OFL 1.1, [text](main/ui/fonts/DepartureMono-LICENSE.txt) |
| [Phosphor icons](https://github.com/phosphor-icons/web) | `main/ui/fonts/kb_icon_*.c` | MIT, [text](main/ui/fonts/Phosphor-LICENSE.txt) |
| Sounds in the film: Freesound [658711](https://freesound.org/s/658711/) (tlabrant1), [622060](https://freesound.org/s/622060/) (rydra_wong), [378085](https://freesound.org/s/378085/) (bigmonmulgrew), [380145](https://freesound.org/s/380145/) (yottasounds) | `keybox-*.mp4` in the releases | CC0 |
| [Qwen3-TTS 0.6B CustomVoice](https://huggingface.co/Qwen/Qwen3-TTS-12Hz-0.6B-CustomVoice), Qwen team | not in this repository; `keybox voice install` downloads it | Apache 2.0 |
| [qwen3-tts](https://github.com/gabriele-mastrapasqua/qwen3-tts), the engine that runs it, Gabriele Mastrapasqua, with [ingot](https://github.com/mynah-org/ingot) and LZ4 | not in this repository; `keybox voice install` downloads the source and builds it | MIT; LZ4: BSD 2-Clause |
| [Natural Earth](https://www.naturalearthdata.com) | `art/v3/land.png` | Public domain |

ESP-IDF, LVGL and the other components in `dependencies.lock` are downloaded when the firmware is built and keep their own licences.

FoloToy, AI Passport, TRAE, Claude and Codex belong to their owners. This is a community project and is not affiliated with any of them.
