# aember-stats

A tiny container for [aember](https://github.com/ajdariarian94/aember)
([website](https://ajdariarian94.github.io/aember-website/)) that collects
system statistics and serves them to viewers such as
[aember-monitor](https://github.com/ajdariarian94/aember-monitor). One
~150 KB binary in a ~2 MB container, no UI.

Every second it samples CPU, memory, load, network, disk space,
temperatures and aember's own status (`/var/log/aember-status.json`), and
writes one JSON line per sample to every client of
`/run/aember-stats/stats.sock`:

```json
{"version":1,"time":1795194984,"uptime_s":36142,"cpu":{"percent":12.5,"cores":4},
 "memory":{...},"load":[...],"net":[...],"disks":[...],"thermal":[...],"aember":{...}}
```

## Build

In the dev container (`.devcontainer/`):

```bash
git submodule update --init
aember-cli/run.py all -a x64-poky-linux          # SDK, build, pack → build/aember-out/
aember-cli/run.py install -a x64-poky-linux ../aember
aember-cli/run.py test
```

Run it on a PC: `build/configure/host/Debug/aember-stats --once`.

Releases: push a `v*` tag; CI publishes signed packages for every target.
Details for contributors: [AGENTS.md](AGENTS.md).

## License

See [LICENSE](LICENSE).
