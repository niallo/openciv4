# OpenCiv4 (Fidelity Fork)

A personal fork of [bssth/openciv4](https://github.com/bssth/openciv4) focused on building a **more identical game engine** to *Sid Meier's Civilization IV: Beyond the Sword* 3.19, with particular attention to UI accuracy, map/rendering fidelity, and native macOS / Apple Silicon (Metal) performance.

For full project background, Windows/Linux build instructions, mod porting, and bundled tools, see the [original upstream README](https://github.com/bssth/openciv4/blob/master/README.md).

Nothing from the game is included in this repository — you need your own installed copy of *Civilization IV: Beyond the Sword* 3.19 (GOG, Steam, or disc).

## Focus & Key Differences from Upstream

* **City screen & UI fidelity**: cancelable production queue orders, clickable 21-tile BFC worked-tile assignment, auto-displayed BFC yield overlays (worked vs. dimmed unworked), locked city-screen camera honoring retail XML defines, blocked turn-advance inside the city screen, live Shift/Ctrl/Alt tooltip modifiers, tooltip clamping/hover delay/alignment, clickable GTML links, multi-unit stack summaries, and theme `NOHITTEST` / `CENTER_TILE` / `COLORKEY` support.
* **Map & HUD visual parity**: world-space scaled `yields.dds` tile yields (including 5-unit icons), two-layer retail End Turn button (`HUD_EndTurn_btn.tga` + `HUD_EndTurn.tga`), 3D terrain-hugging glowing Move-To path ribbon and target ring, `FOW_WAS_VISIBLE_COLOR` / coastline FOW / water blending parity, `PlotStyles` highlights, globe-view FOW fix, and retail camera/city XML defines.
* **Gamebryo NIF & rendering fidelity**: `NiBillboardNode` camera orientation, `NiLODNode` distance switching, `NiGeomMorpherController` leaderhead facial morphs, `NiPSysGravityModifier` decay, unit gloss/glow/specular, optional Civ4Bloom (`--bloom`), and 4× MSAA (`--msaa`).
* **Apple Silicon / Metal performance**: pre-render `SDL_GPUCopyPass` staging to eliminate mid-frame TBDR render-pass splits and direct swapchain presentation.

## Quick Build & Run (macOS / Apple Silicon)

```sh
cmake -S . -B build/macos -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DOC4_PYTHON27_DIR=$HOME/.pyenv/versions/2.7.18 -DOC4_FFMPEG_DIR=$(brew --prefix ffmpeg)
cmake --build build/macos
ctest --test-dir build/macos --output-on-failure
build/macos/bin/oc4core --civ4 "<Civ4>" --menu
```

## License

MIT License — see [LICENSE](LICENSE). The `gamecore` submodule contains the Firaxis SDK game core under its own terms.
