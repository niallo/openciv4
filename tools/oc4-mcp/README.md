# `oc4-mcp` — OpenCiv4 MCP Server

A fast, standalone Rust MCP server for **OpenCiv4** (*Civilization IV: Beyond the Sword*, vanilla & mods) designed for agents like **Codex CLI** and **Hermes**.

It connects to `oc4core`'s localhost `ControlServer` (`127.0.0.1`, auto-discovered via `~/Documents/My Games/openciv4/control.json` with a per-session bearer token) and also launches/configures new games or loads saves on demand.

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
- `--http <ADDR>`: serve Streamable HTTP instead of stdio
- `--read-only`: lock server to read-only advisor mode (disables `execute_orders`)
- `--omniscient`: opt-in debug visibility (automatically disabled in multiplayer)

## Tools Overview (16 Tools)

- **Setup & Lifecycle**: `list_setup_options`, `validate_game_config`, `start_new_game`, `manage_save`, `get_session_status`, `wait_for_turn`
- **Strategic Analysis (fair-play by default)**: `get_turn_brief`, `inspect_empire`, `inspect_research`, `inspect_diplomacy`, `inspect_map`, `simulate_or_query`
- **In-Game Copilot UI**: `annotate_map`, `focus_camera`
- **Memory & Execution**: `manage_turn_plan`, `execute_orders`

## Resources & Prompts

- Resources: `civ4://session/status`, `civ4://game/turn-brief`, `civ4://catalog/setup`, `civ4://catalog/rules/{techs|units|buildings|civics|improvements|resources}`
- Prompts: `configure_new_game`, `turn_advisor`, `opening_analysis`, `war_room`
