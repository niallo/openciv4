# OpenCiv4 Project Conventions

- **Upstream repository & branch**: `https://github.com/niallo/openciv4` on branch `main` (git remote `upstream`). Always base work on and push integrated changes to `upstream/main` (`https://github.com/niallo/openciv4.git`).
- **Default local runtime (macOS)**: Build and run from `main` with Beyond the Sword + BULL (`BUGMod`) enabled.
- **MCP server**: `tools/oc4-mcp/` (`oc4-mcp` Rust binary) connects to `oc4core`'s localhost `ControlServer` (`127.0.0.1`, discovery file `~/Documents/My Games/openciv4/control.json`). Keep `CvGameCoreDLL` ABI unchanged so vanilla BtS and mods (BULL/BUG, MNAI, AND2, CoM) continue to work.
- **No personal paths or machine-specific details in committed files**: Never commit personal usernames, absolute home directories (e.g. `/Users/<name>/...`, `C:\Users\<name>\...`), personal app bundle/wrapper paths, tokens, or machine-specific install paths into source code, READMEs, tests, or configs. Always use generic placeholders (e.g. `/path/to/openciv4`, `<Civ4>`) or CLI flags/environment variables.
