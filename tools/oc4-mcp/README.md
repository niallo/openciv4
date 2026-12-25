# `oc4-mcp` — OpenCiv4 Code-Mode MCP Server

A fast, standalone Rust MCP server for **OpenCiv4** (*Civilization IV: Beyond the Sword*, vanilla & mods) designed for agents like **Codex CLI** and **Hermes**.

It embeds a sandboxed **QuickJS** ES2020 engine (`rquickjs`) for **Code Mode** — collapsing the tool surface to **5 tools** while letting agents query, cross-filter, compute combat/path math, annotate the map, and batch orders in a single round-trip.

It connects to `oc4core`'s localhost `ControlServer` (`127.0.0.1`, auto-discovered via `~/Documents/My Games/openciv4/control.json` with a per-session bearer token) and launches/configures new games or loads saves on demand.

## Building

```sh
cd tools/oc4-mcp
cargo build --release
# Binary: tools/oc4-mcp/target/release/oc4-mcp
```

## Connecting Codex CLI

Add to `~/.codex/config.toml`:

```toml
[mcp_servers.openciv4]
command = "/path/to/openciv4/tools/oc4-mcp/target/release/oc4-mcp"
# Optional explicit overrides (auto-discovered by default):
# args = ["--oc4core", "/path/to/oc4core", "--civ4", "/path/to/Civ4", "--default-mod", "/path/to/Mod"]
```

## Connecting Hermes / HTTP Clients

Stdio (default):
```json
{
  "mcpServers": {
    "openciv4": {
      "command": "/path/to/openciv4/tools/oc4-mcp/target/release/oc4-mcp"
    }
  }
}
```

Or run as a local Streamable HTTP daemon:
```sh
./target/release/oc4-mcp --http 127.0.0.1:8765
# Endpoint: http://127.0.0.1:8765/mcp
```

## CLI Flags

- `--oc4core <PATH>` / `OC4_CORE_BIN`: override `oc4core` binary path (auto-discovers sibling or `build/*/bin/oc4core`)
- `--civ4 <PATH>` / `OC4_CIV4_DIR`: Civ4 Beyond the Sword install root
- `--default-mod <PATH>` / `OC4_DEFAULT_MOD`: default mod folder/name used when a tool omits `mod`
- `--mod-bin-map <NAME=PATH>`: map a mod name (e.g. `bull`, `mnai`) to its custom `oc4core` build
- `--documents <PATH>` / `OC4_DOCUMENTS`: override Documents directory (also forwarded to launched `oc4core`)
- `--http <ADDR>`: serve Streamable HTTP instead of stdio
- `--read-only`: lock server to read-only advisor mode (blocks `civ4_eval(mode='act')` mutations)
- `--omniscient`: opt-in debug visibility (automatically disabled in multiplayer)

## Tool Surface (5 Code-Mode Tools)

1. **`civ4_brief`** — Zero-code per-turn strategic digest (~400 tokens, RAM pre-fetched on `turn_started` for `<1 ms` hits): economy, tech, score/rank, pending popups/diplomacy, idle cities/units, alerts, reminders, delta, turn log, and `state_version`. Optional `include=[...]` bundles `cities`, `tech_options`, `local_map`, `worker_tasks`, or `diplomacy` in a single call.
2. **`civ4_eval`** — Runs sandboxed ES2020 JavaScript in QuickJS against the fair-play `civ` SDK (zero FS/network/process globals, 16 MiB memory cap, 512 KiB stack cap, 150 ms pure-JS CPU interrupt cap, per-script RPC memoization).
   - `mode="read"` (default): read-only queries + map annotations/camera focus; `civ.order()` throws `ORDERS_DISABLED_IN_READ_MODE`.
   - `mode="act"`: buffers `civ.order(...)` calls and commits them in **one atomic `game.execute_orders` batch** with `expected_state_version` (and optional `wait_next_turn=true`) **only if the script finishes without throwing**.
   - `civ` SDK highlights: `civ.status()`, `civ.brief(opts)`, `civ.cities(opts)`, `civ.units(opts)`, `civ.tsv('cities'|'units')`, `civ.economy()`, `civ.civics()`, `civ.victory()`, `civ.demographics()`, `civ.research(mode, targetTech)`, `civ.diplomacy(playerId)`, `civ.map.{region, cityCross, plot, settleSites, workerTasks, threats, resources, borders}`, `civ.combatOdds(...)`, `civ.path(...)`, `civ.plotHelp(...)`, `civ.pedia(...)`, `civ.annotate(...)`, `civ.focusCamera(...)`, `civ.focusEntity(...)`, `civ.order(...)`.
3. **`civ4_setup`** — Unified lifecycle, binary selection, & setup: `action` in `status` (includes `running_binary`, `configured_binary`, `configured_binary_supports_control`, `default_mod`), `list_binaries` (discovers macOS `.app` bundles, repo builds, and running/configured binaries with MCP bridge support & bundled mod hints), `configure` (dynamically switch `oc4core` binary / `.app` bundle, `default_mod`, `civ4` dir, or `mod_bin_map`; persisted in `My Games/openciv4/mcp/config.json` unless `persist=false`; guards against binaries built without `ControlServer`), `list_options`, `validate`, `start_new_game`, `list_saves`, `load_save`, `save_game`.
4. **`civ4_wait_turn`** — Wait for AI turns to finish (or a diplomacy interrupt) and immediately return the new turn brief.
5. **`civ4_plan`** — Read/update persistent per-game advisor strategy notes & turn reminders (`My Games/openciv4/mcp/`), or toggle `copilot` vs `advisor` mode.

## Resources & Prompts

- Resources: `civ4://session/status`, `civ4://game/turn-brief`, `civ4://catalog/setup`, `civ4://catalog/rules/{techs|units|buildings|civics|improvements|resources}`
- Prompts: `configure_new_game`, `turn_advisor`, `opening_analysis`, `war_room`
