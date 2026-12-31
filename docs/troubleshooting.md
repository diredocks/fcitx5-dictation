# Troubleshooting

## First words are cut off after idle

Mic is suspended by WirePlumber (default 5 s idle timeout), so the first words are missed while the hardware wakes up.

Fix: set `session.suspend-timeout-seconds = 0` for `~alsa_input.*` in `~/.config/wireplumber/wireplumber.conf.d/`, then restart WirePlumber.

See [vinput-universe/vinput#249](https://github.com/vinput-universe/vinput/issues/249).
