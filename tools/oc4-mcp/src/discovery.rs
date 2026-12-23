use std::collections::HashMap;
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
                if k.to_lowercase() == lower && v.is_file() {
                    return Some(v.clone());
                }
            }
            // Auto-discover build/<platform>-<mod>/bin/oc4core next to repo
            if let Some(repo) = find_repo_root() {
                let build_dir = repo.join("build");
                if let Ok(entries) = std::fs::read_dir(&build_dir) {
                    for e in entries.flatten() {
                        let name = e.file_name().to_string_lossy().to_lowercase();
                        if name.contains(&lower) {
                            let cand = oc4core_in_build(&e.path());
                            if let Some(p) = cand {
                                return Some(p);
                            }
                        }
                    }
                }
            }
        }

        if let Some(p) = &self.oc4core {
            if p.is_file() {
                return Some(p.clone());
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
            if is_civ4_root(p) {
                return Some(p.clone());
            }
        }
        if let Ok(v) = env::var("OC4_CIV4_DIR") {
            let p = PathBuf::from(v);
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
            map.insert(k.trim().to_string(), PathBuf::from(v.trim()));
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

fn is_civ4_root(p: &Path) -> bool {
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
