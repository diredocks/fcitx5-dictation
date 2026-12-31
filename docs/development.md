# Development

## Environment

```bash
nix develop
```

Dependencies: CMake >= 3.22, Ninja, C++20, Fcitx5 >= 5.1.12, `libpulse-simple`, gettext. Optional: Qt6 Widgets, LayerShellQt, Catch2 v3.

## Build

### Nix Flake

```bash
nix build
```

Available via `overlays.default` and `packages.<system>.default`.

### CMake

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
cmake --install build
```

- `-DBUILD_CAPSULE=OFF`: Disable `fcitx5-dictation-capsule`.
- `-DBUILD_TESTING=OFF`: Disable Catch2 test suites.

## Layout

| Source | CMake Target | Tests | Test Target |
| --- | --- | --- | --- |
| `include/fcitx5-dictation`, `src/asr-sdk` | `dictation_asr_sdk` (`Fcitx5Dictation::AsrSDK`) | `tests/common` | `test_common` |
| `src/common` | `dictation_common` | `tests/common` | `test_common` |
| `src/audio` | `dictation_audio` | `tests/audio` | `test_audio` |
| `src/processor` | `dictation_processor` | `tests/processor` | `test_processor` |
| `src/addon` | `dictation_addon` / `fcitx5-dictation` | `tests/addon` | `test_addon` |
| `src/capsule` | `fcitx5-dictation-capsule` | - | - |
| `po` | `dictation_translations` | - | - |
| - | - | `tests/support` | `dictation_test_support` |

Data flow:

```mermaid
flowchart LR
    HotkeyTracker --> DictationAddon --> PulseCapture --> PcmRingBuffer --> AsrProviderAddon --> EventDispatcher --> TextProcessor --> InputContext
```

## Testing

```bash
ctest --test-dir build --output-on-failure -j 4
ctest --test-dir build -R '^addon\.'
```

- Do not call Catch2 macros from background threads or ASR callbacks. Capture errors and assert on the main thread.
- `test_addon` uses `FcitxTestEnvListener` to keep `XDG_CONFIG_HOME` / `XDG_DATA_HOME` isolated for the process lifetime and clear `dictation.conf` between cases.

### Manual Testing

After `nix build`:

```bash
mkdir -p ~/.local/share/fcitx5/addon
sed "s|Library=libfcitx5-dictation|Library=$PWD/result/lib/fcitx5/libfcitx5-dictation|" \
  result/share/fcitx5/addon/dictation.conf > ~/.local/share/fcitx5/addon/dictation.conf
fcitx5-remote -e
```

Then toggle the Fcitx5 virtual keyboard off and on in KDE System Settings to reload.

## Linting

Static analysis is configured in `.clang-tidy` using `compile_commands.json` (`CMAKE_EXPORT_COMPILE_COMMANDS=ON`).

```bash
run-clang-tidy -p build -quiet -warnings-as-errors='*' '^.*/src/.*\.cpp$'
```

## Conventions

- C++20, zero warnings under `-Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wold-style-cast -Woverloaded-virtual -Wdouble-promotion` and `.clang-tidy`.
- Keep `libfcitx5-dictation.so` Qt-free; capsule UI runs in `libexec/fcitx5-dictation-capsule` over a datagram `socketpair`.
- ASR provider plugins link against `Fcitx5Dictation::AsrSDK` (`<fcitx5-dictation/asr_addon.h>`).
- Dispatch `InputContext` and UI updates via `fcitx::EventDispatcher`.
- Update `po/zh_CN.po` when changing user-facing strings.
