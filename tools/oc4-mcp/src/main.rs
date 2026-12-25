mod bridge;
mod catalog;
mod discovery;
mod format;
mod js;
mod mcp;
mod store;
mod tools;

use anyhow::Result;
use clap::Parser;
use discovery::{default_documents_dir, parse_mod_bin_map, RuntimeConfig};
use std::net::SocketAddr;
use std::path::PathBuf;
use tools::AppState;

#[derive(Parser, Debug)]
#[command(name = "oc4-mcp", version, about = "Token-efficient MCP server for OpenCiv4")]
struct Cli {
    /// Path to oc4core binary (auto-discovered if omitted)
    #[arg(long, env = "OC4_CORE_BIN")]
    oc4core: Option<PathBuf>,

    /// Path to Civilization IV: Beyond the Sword install root
    #[arg(long, env = "OC4_CIV4_DIR")]
    civ4: Option<PathBuf>,

    /// Default mod folder/name to use when tools omit 'mod' (e.g. path to BUGMod for BTS+BULL)
    #[arg(long, env = "OC4_DEFAULT_MOD")]
    default_mod: Option<String>,

    /// Map a mod name to a specific oc4core binary (repeatable: --mod-bin-map bull=/path/to/oc4core)
    #[arg(long = "mod-bin-map")]
    mod_bin_map: Vec<String>,

    /// Override Documents folder (defaults to OC4_DOCUMENTS or ~/Documents)
    #[arg(long, env = "OC4_DOCUMENTS")]
    documents: Option<PathBuf>,

    /// Run as a Streamable HTTP MCP server on this address (e.g. 127.0.0.1:8765) instead of stdio
    #[arg(long)]
    http: Option<SocketAddr>,

    /// Lock server to read-only advisor mode (disables execute_orders)
    #[arg(long)]
    read_only: bool,

    /// Opt-in debug omniscient visibility (automatically disabled in multiplayer)
    #[arg(long)]
    omniscient: bool,
}

#[tokio::main]
async fn main() -> Result<()> {
    let cli = Cli::parse();
    let config = RuntimeConfig {
        oc4core: cli.oc4core,
        civ4: cli.civ4,
        default_mod: cli.default_mod.filter(|s| !s.is_empty()),
        mod_bins: parse_mod_bin_map(&cli.mod_bin_map),
        documents_dir: cli.documents.unwrap_or_else(default_documents_dir),
        read_only_locked: cli.read_only,
        omniscient: cli.omniscient,
    };

    let state = AppState::new(config);
    if let Some(addr) = cli.http {
        mcp::run_http(state, addr).await
    } else {
        mcp::run_stdio(state).await
    }
}
