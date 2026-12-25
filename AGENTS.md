# OpenCiv4 Project Conventions

- **Canonical repository & branch**: Work exclusively in the single checkout on branch `main`, tracking `https://github.com/niallo/openciv4.git` (remote `upstream`, branch `main` — the fidelity fork). Do **not** base work on, build, or run `origin`/`master` (`bssth/openciv4`), old worker worktrees, or separate fork clones. Always push integrated changes to `upstream/main`.
- **Default local runtime & binaries (macOS)**:
  - Build and run from `main` with Beyond the Sword + BULL (`BUGMod`) enabled.
  - Use the repo-built fidelity binaries: `build/macos/bin/oc4core` (game engine) and `tools/oc4-mcp/target/release/oc4-mcp` (MCP server).
  - For packaged macOS apps, use the Fidelity bundle (`OpenCiv4 Fidelity BULL.app`, or `OpenCiv4 Fidelity BUG.app` if testing BUG without BULL). Do not recreate or launch legacy non-fidelity bundles.
- **MCP server**: `tools/oc4-mcp/` (`oc4-mcp` Rust binary) connects to `oc4core`'s localhost `ControlServer` (`127.0.0.1`, discovery file `~/Documents/My Games/openciv4/control.json`). Keep `CvGameCoreDLL` ABI unchanged so vanilla BtS and mods (BULL/BUG, MNAI, AND2, CoM) continue to work.
- **No personal paths or machine-specific details in committed files**: Never commit personal usernames, absolute home directories (e.g. `/Users/<name>/...`, `C:\Users\<name>\...`), personal app bundle/wrapper paths, tokens, or machine-specific install paths into source code, READMEs, tests, or configs. Always use generic placeholders (e.g. `/path/to/openciv4`, `<Civ4>`) or CLI flags/environment variables.
