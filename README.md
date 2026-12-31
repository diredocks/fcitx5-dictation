# fcitx5-dictation

A lightweight voice input addon for fcitx5

## Features

- Streaming ASR via Doubao IME
- Tap, toggle, or hold triggers (including bare modifiers)
- Punctuation processing and optional silence auto-stop
- Native Fcitx5 preview and error notifications

## TODO

- [ ] `Antigravity CLI` ASR engine
- [ ] Wayland `Capsule` overlay UI
- [ ] Split ASR into standalone plugins
- [ ] LLM post-processing plugin

## Usage

Configure in `fcitx5-configtool` -> Addons -> **Voice Dictation**. Stored at `$XDG_CONFIG_HOME/fcitx5/conf/dictation.conf`.

### Shortcuts

- `Control+Alt+M`: Start / stop recording
- `Enter`: Finish and commit
- `Esc`: Cancel
- Typing / cursor keys: Commit preview and pass through

## Development

See [docs/development.md](docs/development.md).
