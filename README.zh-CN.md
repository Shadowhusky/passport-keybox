<p align="center">
  <img src="docs/images/banner.zh.webp" alt="AI Passport 上的 KeyBox：像素哈士奇在敲电脑，三个 AI 正在干活" width="100%">
</p>

<p align="center">
  <a href="https://github.com/Shadowhusky/passport-keybox/releases/latest"><img src="https://img.shields.io/github/v/release/Shadowhusky/passport-keybox?style=flat-square&color=F02814&label=release" alt="最新版本"></a>
  <a href="https://github.com/Shadowhusky/passport-keybox/actions/workflows/checks.yml"><img src="https://img.shields.io/github/actions/workflow/status/Shadowhusky/passport-keybox/checks.yml?style=flat-square&label=checks" alt="检查"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/Shadowhusky/passport-keybox?style=flat-square&color=111" alt="MIT 许可证"></a>
  <a href="https://github.com/Shadowhusky/passport-keybox/stargazers"><img src="https://img.shields.io/github/stars/Shadowhusky/passport-keybox?style=flat-square&color=111" alt="Star"></a>
</p>

<p align="center">
  <a href="README.md">English</a> · <b>简体中文</b> · <a href="https://shadowhusky.github.io/passport-keybox/?lang=zh">浏览器里试试</a> · <a href="docs/guide.zh-CN.md">使用手册</a>
</p>

开了三个 AI 写代码，起身倒杯咖啡，回来发现有一个一直卡在那儿，等你点“同意”。

KeyBox 把它们搬到你胸前的牌子上，谁要你拍板，它就响一声。平时挂着也不闲：帮你输验证码，听你说话替你操作 Mac，还会告诉你几点下雨。

<a href="https://shadowhusky.github.io/passport-keybox/?lang=zh#film"><img src="docs/images/film.zh.webp" alt="看 33 秒短片" width="100%"></a>

## 能干什么

<p align="center">
  <img src="docs/images/agents.zh.webp" alt="哈士奇在打字，AI 在干活，打开会话列表和其中一个会话，随后红色页面弹出一个问题" width="32%">
  <img src="docs/images/assistant.zh.webp" alt="说出要求，胸牌显示缩小的 Mac 屏幕，然后给出结果" width="32%">
  <img src="docs/images/codes.zh.webp" alt="验证码、倒计时、自动输入" width="32%">
</p>

- **盯着 AI 干活。** Claude Code 和 Codex，谁在干、干了多久、谁在等你，一眼就知道。
- **当场就能回。** 同意一条命令、选个答案，或者按住说一句，不用跑回电脑前。
- **动动嘴就行。** 按住说话，它自己在 Mac 上把事办了，写代码的活交给 Claude Code。胸牌上的功能也都听它的：查股价、定倒计时、开灯，说一声就行。只有危险操作才在胸牌上问你。
- **交代的事都记着。** “六点提醒我打电话”“每天早上八点告诉我今天的安排”“下载完了说一声”。你跟它说过的习惯和叫法，它也会记住。
- **SSH 密钥挂脖子上。** `git push` 得等你在胸牌上按一下，不管是你敲的还是 Agent 敲的。
- **验证码自动输。** 两步验证码和密码，蓝牙直接打进任何电脑。支持从 Google 身份验证器导入。

<p align="center">
  <img src="docs/images/today.zh.webp" alt="转动的地球，加上时间、日程和下雨时间" width="32%">
  <img src="docs/images/speed.zh.webp" alt="正在测网速" width="32%">
  <img src="docs/images/snake.zh.webp" alt="贪吃蛇" width="32%">
</p>
<p align="center">
  <img src="docs/images/ssh.zh.webp" alt="git push 请求使用胸牌里的 SSH 密钥，按确定键签名" width="32%">
  <img src="docs/images/guard.zh.webp" alt="哈士奇看门，发现动静就叫" width="32%">
  <img src="docs/images/sunrise.zh.webp" alt="像素日出，然后闹钟响起" width="32%">
</p>

- **今天有什么事。** 下一个会几点开，外面几度，雨几点下。
- **顺手的小工具。** 测网速、Wi-Fi 二维码、把复制的文字扫到手机、看 Mac 状态、倒计时。
- **帮你看着工位。** 人走牌不走：有人动，哈士奇靠 Wi-Fi 就能察觉，叫两声，再把时间记下来。
- **叫你起床。** 屏幕慢慢亮成日出，然后才响。
- **量量离墙多远。** 声呐测距，最远 5 米，全靠自带的喇叭和麦克风。
- **隔空弹琴。** 手在屏幕上方上下移动，高低就成了音符。
- **看持仓，看行情。** Trading 212 的持仓实时更新，关注的市场也一目了然。只读不下单，按一下就能遮住金额，还能放到主屏上。
- **还有贪吃蛇。** 毕竟有些会，挺长的。

不止这些：带二维码的名片、音乐和 PPT 遥控、智能家居按键、找蓝牙设备、看哪个 Wi-Fi 信道最挤。

<img src="docs/images/more.zh.png" alt="菜单、名片、等待确认的命令、Mac 状态、声呐测距、寻找设备" width="100%">

上面都是真实界面，只有数据是编的。想自己按按看，[点这里](https://shadowhusky.github.io/passport-keybox/?lang=zh)，浏览器里就能玩。

## 安装

要准备：**FoloToy AI Passport（TRAE 联名版）**、一台 Apple 芯片的 Mac、一根 USB-C 数据线。

```bash
git clone https://github.com/Shadowhusky/passport-keybox.git && cd passport-keybox
./setup.sh
```

插上胸牌，跟着提示走完五步就行：先备份胸牌，再把 KeyBox 装到原厂系统旁边；连上 Wi-Fi；给语音助手选一个模型；最后启动 hub，也就是 Mac 上和胸牌通信的小程序。拿不准就直接回车。以后想改，随时运行 `keybox setup`。

原厂系统还在。想换回去，在胸牌的“设置”里选；想再回来，运行 `keybox toolbox`；不想要了，`keybox uninstall`。

> [!WARNING]
> 千万别对这块胸牌运行 `idf.py flash`，它会把原厂系统盖掉。`keybox install` 会先检查胸牌，对不上就不动手。

**语音助手用哪家的模型，你来选：** DeepSeek、Kimi、通义千问、智谱 GLM、Claude、OpenAI、Gemini，或者用 Ollama、LM Studio 在自己的 Mac 上跑。想换就运行 `keybox ai`。KeyBox 一直是用 Claude 开发和测试的，其他几家是新加的。不填 Key 也行，按住说话就是语音打字，在 Mac 本地完成。胸牌会把回答念出来：运行 `keybox voice install` 换上自然的声音，不想听就在设置里关掉。

## 它们怎么连

<img src="docs/images/wiring.zh.png" alt="胸牌通过数据线或加密的 Wi-Fi 连接你的 Mac，对其他电脑来说它是一个蓝牙键盘。只有填了自己的 Key，Mac 才会连接你选的 AI 模型。" width="100%">

## 先说清楚

- **当家门钥匙保管。** 密码和验证码都加密了，但解密的钥匙也在同一块芯片里，谁拿到胸牌谁就能用。别让它当你唯一的两步验证。
- **哪些东西会发出去：** 开了语音助手，你说的话、命令结果和需要的截图会发给你选的那家模型公司。录音，还有胸牌里的验证码和密码，都不会。问到你的投资时，持仓也会一起发过去；不问就只留在 Mac 上。你关注的市场、你问到的公司，价格会向 Yahoo Finance 查询，但不会透露你持有什么。
- **复制不了门禁卡。** 硬件上就没有读卡的东西。
- **其他版本的 AI Passport** 存储布局不一样，安装程序会直接跳过，不会乱写。
- **hub 只有 Mac 版。** 在 Windows 和 Linux 上，验证码、密码、快捷键和遥控走蓝牙，照样能用。

## 想改一改

改界面不需要胸牌，模拟器会在 Mac 上把每一页都画出来：

```bash
python3 tools/sim/run.py           # 画出全部页面，中英文都有，放在 build-host/sim
./tools/build_keybox.sh            # 用 Docker 编译固件
./tools/deploy_keybox.sh           # 装到你的胸牌上
```

所有功能、命令和目录都写在[使用手册](docs/guide.zh-CN.md)里。想自己写一个 hub，可以看[通信协议](docs/link-protocol.md)（英文）。

## 感谢

感谢 [FoloToy](https://github.com/FoloToy/ai-passport) 做出这块胸牌，还开源了板级代码。也感谢 LVGL、Spleen、Unifont、Fusion Pixel、Departure Mono 和 Phosphor 的作者，详见 [THIRD_PARTY.md](THIRD_PARTY.md)。这是社区项目，与 FoloToy、TRAE、Anthropic、OpenAI 没有关联。

## Star 走势

<a href="https://star-history.com/#Shadowhusky/passport-keybox&Date">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="https://api.star-history.com/svg?repos=Shadowhusky/passport-keybox&type=Date&theme=dark">
    <img src="https://api.star-history.com/svg?repos=Shadowhusky/passport-keybox&type=Date" alt="Star 走势" width="640">
  </picture>
</a>

[MIT](LICENSE)
