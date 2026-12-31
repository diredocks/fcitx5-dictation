# fcitx5-dictation

A lightweight voice input addon for fcitx5

## Features

- Streaming ASR via various provider
- Tap, toggle, or hold triggers (including bare modifiers)
- Punctuation processing and optional silence auto-stop
- Native preview and error notifications

## TODO

- [ ] `Antigravity CLI` ASR engine
- [ ] LLM post-processing plugin
- [ ] Wayland `Capsule` overlay UI
- [x] Split ASR into standalone plugins
- [ ] Floating-window preview via IME panel
- [ ] OpenCC Integration

## Usage

Configure in `fcitx5-configtool` -> Addons -> **Dictation**. Stored at `$XDG_CONFIG_HOME/fcitx5/conf/dictation.conf`.

ASR providers are loaded on demand as separate `dictation_asr_*` Fcitx5 addons.

### Shortcuts

- `Control+Alt+M`: Start / stop recording
- `Enter`: Finish and commit
- `Esc`: Cancel
- Typing / cursor keys: Commit preview and pass through

## Development

See [docs/development.md](docs/development.md).

For common issues, see [docs/troubleshooting.md](docs/troubleshooting.md).
