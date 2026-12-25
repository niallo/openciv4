use anyhow::{anyhow, Result};
use serde::{Deserialize, Serialize};
use std::collections::{HashMap, HashSet};
use std::env;
use std::path::{Path, PathBuf};

#[derive(Debug, Clone)]
pub struct RuntimeConfig {
    pub oc4core: Option<PathBuf>,
    pub civ4: Option<PathBuf>,
    pub default_mod: Option<String>,
    pub mod_bins: HashMap<String, PathBuf>,
    pub documents_dir: PathBuf,
    pub read_only_locked: bool,
    pub omniscient: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct DiscoveredBinary {
    pub name: String,
    pub path: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub app_bundle: Option<String>,
    pub source: String,
    pub supports_control_bridge: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub default_mod_hint: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub gamecore_dylib_bytes: Option<u64>,
    pub active_configured: bool,
    pub active_running: bool,
}

#[derive(Debug, Clone)]
pub struct ResolvedBinary {
    pub path: PathBuf,
    pub app_bundle: Option<PathBuf>,
    pub default_mod_hint: Option<String>,
    pub supports_control_bridge: bool,
}

impl RuntimeConfig {
    pub fn mcp_dir(&self) -> PathBuf {
        self.documents_dir
            .join("My Games")
            .join("openciv4")
            .join("mcp")
    }

    pub fn control_json_path(&self) -> PathBuf {
        self.documents_dir
            .join("My Games")
            .join("openciv4")
            .join("control.json")
    }

    /// Resolves the best oc4core binary for an optional mod name.
    pub fn resolve_oc4core(&self, mod_name: Option<&str>) -> Option<PathBuf> {
        if let Some(m) = mod_name.filter(|s| !s.is_empty()) {
            let lower = m.to_lowercase();
            for (k, v) in &self.mod_bins {
                if k.to_lowercase() == lower {
                    if let Some(bin) = normalize_binary_path(v) {
                        return Some(bin);
                    }
                }
            }
            // Auto-discover build/<platform>-<mod>/bin/oc4core next to repo
            if let Some(repo) = find_repo_root() {
                let build_dir = repo.join("build");
                if let Ok(entries) = std::fs::read_dir(&build_dir) {
                    for e in entries.flatten() {
                        let name = e.file_name().to_string_lossy().to_lowercase();
                        if name.contains(&lower) {
                            if let Some(p) = oc4core_in_build(&e.path()) {
                                return Some(p);
                            }
                        }
                    }
                }
            }
        }

        if let Some(p) = &self.oc4core {
            if let Some(bin) = normalize_binary_path(p) {
                return Some(bin);
            }
        }

        // Sibling binary next to oc4-mcp executable
        if let Ok(exe) = env::current_exe() {
            if let Some(dir) = exe.parent() {
                for name in binary_names() {
                    let sib = dir.join(name);
                    if sib.is_file() {
                        return Some(sib);
                    }
                }
            }
        }

        // Repo build directories (prefer Release / macos / linux / default)
        if let Some(repo) = find_repo_root() {
            for rel in &[
                "build/macos/bin",
                "build/Release/bin",
                "build/linux/bin",
                "build/RelWithDebInfo/bin",
                "build/Debug/bin",
            ] {
                let dir = repo.join(rel);
                for name in binary_names() {
                    let cand = dir.join(name);
                    if cand.is_file() {
                        return Some(cand);
                    }
                }
            }
        }

        None
    }

    /// Resolves Civ4 Beyond the Sword root folder (CLI/env, CMakeCache.txt fallback, or standard paths).
    pub fn resolve_civ4(&self) -> Option<PathBuf> {
        if let Some(p) = &self.civ4 {
            let expanded = expand_tilde(p);
            if is_civ4_root(&expanded) {
                return Some(expanded);
            }
        }
        if let Ok(v) = env::var("OC4_CIV4_DIR") {
            let p = expand_tilde(Path::new(&v));
            if is_civ4_root(&p) {
                return Some(p);
            }
        }
        // Check CMakeCache.txt in repo build directories for OC4_CIV4_DIR
        if let Some(repo) = find_repo_root() {
            for rel in &["build/macos", "build/Release", "build/linux"] {
                let cache = repo.join(rel).join("CMakeCache.txt");
                if let Ok(txt) = std::fs::read_to_string(&cache) {
                    for line in txt.lines() {
                        if let Some(val) = line.strip_prefix("OC4_CIV4_DIR:PATH=") {
                            let p = PathBuf::from(val.trim());
                            if is_civ4_root(&p) {
                                return Some(p);
                            }
                        }
                    }
                }
            }
        }
        // Standard Steam install locations
        if let Ok(home) = env::var("HOME") {
            let h = PathBuf::from(home);
            for cand in &[
                h.join(".local/share/Steam/steamapps/common/Sid Meier's Civilization IV Beyond the Sword"),
                h.join("Library/Application Support/Steam/steamapps/common/Sid Meier's Civilization IV Beyond the Sword"),
            ] {
                if is_civ4_root(cand) {
                    return Some(cand.clone());
                }
            }
        }
        None
    }

    /// Discovers candidate OpenCiv4 binaries across configured paths, running process,
    /// macOS .app bundles in /Applications & ~/Applications, sibling executable, and local repo builds.
    pub fn discover_binaries(&self, running_binary: Option<&Path>) -> Vec<DiscoveredBinary> {
        let configured = self
            .resolve_oc4core(self.default_mod.as_deref())
            .map(canonical_or_self);
        let running = running_binary.map(|p| canonical_or_self(p.to_path_buf()));

        let mut seen: HashSet<PathBuf> = HashSet::new();
        let mut out: Vec<DiscoveredBinary> = Vec::new();

        let mut push_candidate = |name: String, bin_path: PathBuf, app_bundle: Option<PathBuf>, source: &str| {
            let Some(norm) = normalize_binary_path(&bin_path) else {
                return;
            };
            let canon = canonical_or_self(norm.clone());
            if !seen.insert(canon.clone()) {
                return;
            }
            let bundle = app_bundle.or_else(|| enclosing_app_bundle(&norm));
            let mod_hint = bundle.as_deref().and_then(detect_app_bundle_mod_hint);
            let dylib_bytes = find_gamecore_dylib_size(&norm, bundle.as_deref());
            let supports_ctrl = binary_supports_control_bridge(&norm);
            let is_cfg = configured.as_ref().map(|c| *c == canon).unwrap_or(false);
            let is_run = running.as_ref().map(|r| *r == canon).unwrap_or(false);
            out.push(DiscoveredBinary {
                name,
                path: norm.to_string_lossy().to_string(),
                app_bundle: bundle.map(|b| b.to_string_lossy().to_string()),
                source: source.to_string(),
                supports_control_bridge: supports_ctrl,
                default_mod_hint: mod_hint,
                gamecore_dylib_bytes: dylib_bytes,
                active_configured: is_cfg,
                active_running: is_run,
            });
        };

        // 1. Explicitly configured binary
        if let Some(ref p) = self.oc4core {
            let label = enclosing_app_bundle(p)
                .and_then(|b| b.file_stem().map(|s| s.to_string_lossy().to_string()))
                .unwrap_or_else(|| format!("configured ({})", p.display()));
            push_candidate(label, p.clone(), None, "configured");
        }

        // 2. Currently running binary
        if let Some(rp) = running_binary {
            let label = enclosing_app_bundle(rp)
                .and_then(|b| b.file_stem().map(|s| s.to_string_lossy().to_string()))
                .unwrap_or_else(|| {
                    rp.parent()
                        .and_then(|p| p.parent())
                        .and_then(|p| p.file_name())
                        .map(|n| format!("running ({})", n.to_string_lossy()))
                        .unwrap_or_else(|| "running".to_string())
                });
            push_candidate(label, rp.to_path_buf(), None, "running");
        }

        // 3. Mod-mapped binaries
        for (mod_k, p) in &self.mod_bins {
            push_candidate(format!("mod:{}", mod_k), p.clone(), None, "mod_bin_map");
        }

        // 4. macOS app bundles in /Applications and ~/Applications
        #[cfg(target_os = "macos")]
        {
            let mut app_dirs = vec![PathBuf::from("/Applications")];
            if let Ok(home) = env::var("HOME") {
                app_dirs.push(PathBuf::from(home).join("Applications"));
            }
            for dir in app_dirs {
                if let Ok(entries) = std::fs::read_dir(&dir) {
                    let mut bundles: Vec<PathBuf> = entries
                        .flatten()
                        .map(|e| e.path())
                        .filter(|p| p.extension().and_then(|x| x.to_str()) == Some("app"))
                        .collect();
                    bundles.sort();
                    for bundle in bundles {
                        let oc4 = bundle.join("Contents/MacOS/oc4core");
                        if oc4.is_file() {
                            let name = bundle
                                .file_stem()
                                .map(|s| s.to_string_lossy().to_string())
                                .unwrap_or_else(|| "OpenCiv4".to_string());
                            let src = if dir == Path::new("/Applications") {
                                "applications"
                            } else {
                                "user_applications"
                            };
                            push_candidate(name, oc4, Some(bundle), src);
                        }
                    }
                }
            }
        }

        // 5. Sibling oc4core next to oc4-mcp
        if let Ok(exe) = env::current_exe() {
            if let Some(dir) = exe.parent() {
                for name in binary_names() {
                    let sib = dir.join(name);
                    if sib.is_file() {
                        push_candidate("sibling oc4core".to_string(), sib, None, "sibling");
                    }
                }
            }
        }

        // 6. Local repo build directories (build/*/bin/oc4core)
        if let Some(repo) = find_repo_root() {
            let build_dir = repo.join("build");
            if let Ok(entries) = std::fs::read_dir(&build_dir) {
                let mut subdirs: Vec<PathBuf> = entries.flatten().map(|e| e.path()).collect();
                subdirs.sort();
                for sub in subdirs {
                    if let Some(bin) = oc4core_in_build(&sub) {
                        let bname = sub
                            .file_name()
                            .map(|n| n.to_string_lossy().to_string())
                            .unwrap_or_else(|| "build".into());
                        push_candidate(format!("repo build/{}", bname), bin, None, "repo_build");
                    }
                }
            }
        }

        out
    }

    /// Resolves a user-provided binary specification:
    /// - Direct executable path (with `~/` expansion)
    /// - macOS `.app` bundle path (auto-resolves to `Contents/MacOS/oc4core`)
    /// - Case-insensitive name or substring match against discovered binaries
    pub fn resolve_binary_spec(&self, spec: &str, running_binary: Option<&Path>) -> Result<ResolvedBinary> {
        let trimmed = spec.trim();
        if trimmed.is_empty() {
            return Err(anyhow!("binary path or name cannot be empty"));
        }

        // Direct path or .app bundle path
        let direct_path = expand_tilde(Path::new(trimmed));
        if let Some(bin) = normalize_binary_path(&direct_path) {
            let bundle = enclosing_app_bundle(&bin);
            let mod_hint = bundle.as_deref().and_then(detect_app_bundle_mod_hint);
            let supports_ctrl = binary_supports_control_bridge(&bin);
            return Ok(ResolvedBinary {
                path: bin,
                app_bundle: bundle,
                default_mod_hint: mod_hint,
                supports_control_bridge: supports_ctrl,
            });
        }

        // Match against discovered binaries by exact name or case-insensitive substring
        let discovered = self.discover_binaries(running_binary);
        let q = trimmed.to_lowercase();
        let exact: Vec<&DiscoveredBinary> = discovered
            .iter()
            .filter(|b| b.name.to_lowercase() == q || b.path.to_lowercase() == q)
            .collect();
        let matched = if exact.len() == 1 {
            exact[0]
        } else {
            let partial: Vec<&DiscoveredBinary> = discovered
                .iter()
                .filter(|b| {
                    b.name.to_lowercase().contains(&q)
                        || b.path.to_lowercase().contains(&q)
                        || b.app_bundle
                            .as_ref()
                            .map(|a| a.to_lowercase().contains(&q))
                            .unwrap_or(false)
                })
                .collect();
            if partial.len() == 1 {
                partial[0]
            } else if partial.is_empty() {
                let avail: Vec<String> = discovered.iter().map(|b| b.name.clone()).collect();
                return Err(anyhow!(
                    "no OpenCiv4 binary matched '{}'. Discovered binaries: {:?}",
                    trimmed,
                    avail
                ));
            } else {
                let names: Vec<String> = partial
                    .iter()
                    .map(|b| format!("{} ({})", b.name, b.path))
                    .collect();
                return Err(anyhow!(
                    "ambiguous binary match for '{}'; matches: {}",
                    trimmed,
                    names.join(", ")
                ));
            }
        };

        Ok(ResolvedBinary {
            path: PathBuf::from(&matched.path),
            app_bundle: matched.app_bundle.as_ref().map(PathBuf::from),
            default_mod_hint: matched.default_mod_hint.clone(),
            supports_control_bridge: matched.supports_control_bridge,
        })
    }
}

pub fn expand_tilde(p: &Path) -> PathBuf {
    if let Some(s) = p.to_str() {
        if let Some(rest) = s.strip_prefix("~/") {
            if let Ok(home) = env::var("HOME") {
                return PathBuf::from(home).join(rest);
            }
        }
    }
    p.to_path_buf()
}

/// Accepts either an `oc4core` binary path or a macOS `.app` bundle directory containing `Contents/MacOS/oc4core`.
pub fn normalize_binary_path(p: &Path) -> Option<PathBuf> {
    let expanded = expand_tilde(p);
    if expanded.is_file() {
        return Some(expanded);
    }
    if expanded.is_dir() && expanded.extension().and_then(|x| x.to_str()) == Some("app") {
        let inner = expanded.join("Contents/MacOS/oc4core");
        if inner.is_file() {
            return Some(inner);
        }
    }
    None
}

pub fn enclosing_app_bundle(p: &Path) -> Option<PathBuf> {
    let mut cur = Some(p);
    while let Some(path) = cur {
        if path.extension().and_then(|x| x.to_str()) == Some("app") && path.is_dir() {
            return Some(path.to_path_buf());
        }
        cur = path.parent();
    }
    None
}

/// Checks whether an `oc4core` binary has the MCP ControlServer + embedded `oc4mcp` bridge compiled in.
pub fn binary_supports_control_bridge(path: &Path) -> bool {
    const NEEDLES: &[&[u8]] = &[b"game.turn_brief", b"--control-port"];
    let Ok(bytes) = std::fs::read(path) else {
        return false;
    };
    NEEDLES
        .iter()
        .any(|needle| bytes.windows(needle.len()).any(|w| w == *needle))
}

/// Inspects a macOS `.app` bundle's wrapper executable (if any) for a bundled default mod path
/// under `Library/Application Support/...`.
fn detect_app_bundle_mod_hint(app_bundle: &Path) -> Option<String> {
    const MARKER: &[u8] = b"Library/Application Support/";
    let macos_dir = app_bundle.join("Contents/MacOS");
    let entries = std::fs::read_dir(&macos_dir).ok()?;
    let home = env::var("HOME").ok()?;

    for entry in entries.flatten() {
        let path = entry.path();
        if !path.is_file() {
            continue;
        }
        let fname = path.file_name().and_then(|n| n.to_str()).unwrap_or("");
        if fname == "oc4core" {
            continue;
        }
        // Only inspect small launcher stubs/scripts (< 2 MiB)
        if path.metadata().map(|m| m.len()).unwrap_or(u64::MAX) > 2 * 1024 * 1024 {
            continue;
        }
        if let Ok(bytes) = std::fs::read(&path) {
            if let Some(pos) = bytes.windows(MARKER.len()).position(|w| w == MARKER) {
                let tail = &bytes[pos..];
                let end = tail
                    .iter()
                    .position(|&b| b == 0 || b == b'\n' || b == b'\r' || b == b'"' || b == b'\'')
                    .unwrap_or(tail.len().min(256));
                if let Ok(rel) = std::str::from_utf8(&tail[..end]) {
                    let full = PathBuf::from(&home).join(rel);
                    if full.is_dir() {
                        return Some(full.to_string_lossy().to_string());
                    }
                }
            }
        }
    }
    None
}

fn find_gamecore_dylib_size(bin: &Path, bundle: Option<&Path>) -> Option<u64> {
    if let Some(app) = bundle {
        let fw = app.join("Contents/Frameworks");
        if let Ok(entries) = std::fs::read_dir(fw) {
            for e in entries.flatten() {
                let n = e.file_name().to_string_lossy().to_string();
                if n.starts_with("libCvGameCoreDLL") {
                    return e.metadata().ok().map(|m| m.len());
                }
            }
        }
    }
    // Check sibling ../gamecore/libCvGameCoreDLL* for repo build trees
    if let Some(gc_dir) = bin.parent().and_then(|p| p.parent()).map(|p| p.join("gamecore")) {
        if let Ok(entries) = std::fs::read_dir(gc_dir) {
            for e in entries.flatten() {
                let n = e.file_name().to_string_lossy().to_string();
                if n.starts_with("libCvGameCoreDLL") || n.eq_ignore_ascii_case("CvGameCoreDLL.dll") {
                    return e.metadata().ok().map(|m| m.len());
                }
            }
        }
    }
    None
}

/// Returns the executable path of a running process ID (macOS via `proc_pidpath`, Linux via `/proc`).
pub fn running_binary_for_pid(pid: u64) -> Option<PathBuf> {
    #[cfg(target_os = "macos")]
    {
        extern "C" {
            fn proc_pidpath(
                pid: libc::c_int,
                buffer: *mut libc::c_void,
                buffersize: u32,
            ) -> libc::c_int;
        }
        let mut buf = vec![0u8; 4096];
        let ret = unsafe {
            proc_pidpath(
                pid as libc::c_int,
                buf.as_mut_ptr() as *mut libc::c_void,
                buf.len() as u32,
            )
        };
        if ret > 0 {
            let s = String::from_utf8_lossy(&buf[..ret as usize]).to_string();
            return Some(PathBuf::from(s));
        }
        None
    }
    #[cfg(target_os = "linux")]
    {
        std::fs::read_link(format!("/proc/{}/exe", pid)).ok()
    }
    #[cfg(not(any(target_os = "macos", target_os = "linux")))]
    {
        let _ = pid;
        None
    }
}

fn canonical_or_self(p: PathBuf) -> PathBuf {
    std::fs::canonicalize(&p).unwrap_or(p)
}

pub fn default_documents_dir() -> PathBuf {
    if let Ok(v) = env::var("OC4_DOCUMENTS") {
        if !v.is_empty() {
            return PathBuf::from(v);
        }
    }
    #[cfg(windows)]
    {
        if let Ok(v) = env::var("USERPROFILE") {
            return PathBuf::from(v).join("Documents");
        }
    }
    if let Ok(home) = env::var("HOME") {
        return PathBuf::from(home).join("Documents");
    }
    env::current_dir().unwrap_or_else(|_| PathBuf::from("."))
}

pub fn parse_mod_bin_map(entries: &[String]) -> HashMap<String, PathBuf> {
    let mut map = HashMap::new();
    for raw in entries {
        if let Some((k, v)) = raw.split_once('=') {
            map.insert(k.trim().to_string(), expand_tilde(Path::new(v.trim())));
        }
    }
    map
}

fn binary_names() -> &'static [&'static str] {
    #[cfg(windows)]
    {
        &["oc4core.exe", "oc4core"]
    }
    #[cfg(not(windows))]
    {
        &["oc4core", "oc4core.exe"]
    }
}

fn oc4core_in_build(dir: &Path) -> Option<PathBuf> {
    for name in binary_names() {
        let p = dir.join("bin").join(name);
        if p.is_file() {
            return Some(p);
        }
    }
    None
}

pub fn is_civ4_root(p: &Path) -> bool {
    p.join("Assets").is_dir() && p.join("Beyond the Sword").is_dir()
}

fn find_repo_root() -> Option<PathBuf> {
    let mut candidates = Vec::new();
    if let Ok(cwd) = env::current_dir() {
        candidates.push(cwd);
    }
    if let Ok(exe) = env::current_exe() {
        if let Some(p) = exe.parent() {
            candidates.push(p.to_path_buf());
        }
    }
    for start in candidates {
        let mut cur = Some(start.as_path());
        while let Some(dir) = cur {
            if dir.join("apps/oc4core/main.cpp").is_file() {
                return Some(dir.to_path_buf());
            }
            cur = dir.parent();
        }
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_normalize_app_bundle_and_control_probe() {
        let tmp = std::env::temp_dir().join(format!("oc4_disc_test_{}", std::process::id()));
        let app = tmp.join("OpenCiv4 Custom.app");
        let macos = app.join("Contents/MacOS");
        std::fs::create_dir_all(&macos).unwrap();
        let bin = macos.join("oc4core");
        std::fs::write(&bin, b"hello --control-port world").unwrap();

        assert_eq!(normalize_binary_path(&app), Some(bin.clone()));
        assert_eq!(enclosing_app_bundle(&bin), Some(app.clone()));
        assert!(binary_supports_control_bridge(&bin));

        let old_bin = tmp.join("old_oc4core");
        std::fs::write(&old_bin, b"no bridge flag here").unwrap();
        assert!(!binary_supports_control_bridge(&old_bin));

        let _ = std::fs::remove_dir_all(&tmp);
    }

    #[test]
    fn test_running_binary_for_self_pid() {
        let self_bin = running_binary_for_pid(std::process::id() as u64);
        assert!(self_bin.is_some());
    }
}
