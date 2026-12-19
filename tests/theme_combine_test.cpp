// Checks that a theme layer with the Add combine is drawn added to what is under it (a HUD
// button's rollover glow, opaque black where it adds nothing), not painted over it: a small
// theme written here, its rollover's glow layer read back with its colours kept and no alpha,
// and the ordinary layer under it unchanged.

#include "core/AssetResolver.h"
#include "render/ButtonArt.h"
#include "render/MapWindow.h"
#include "render/Overlay.h"
#include "render/Theme.h"
#include "render/UiLayer.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace oc4::render;
namespace fs = std::filesystem;

namespace
{
	int failures = 0;

	void check(bool ok, const char* what)
	{
		if (!ok)
		{
			std::printf("FAILED: %s\n", what);
			++failures;
		}
	}

	// A 2 x 4 top-down 32-bit TGA: rows 0-1 a half-transparent grey, rows 2-3 opaque, dark grey
	// on black (the glow).
	void writeTga(const fs::path& file)
	{
		std::vector<unsigned char> d(18, 0);
		d[2] = 2, d[12] = 2, d[14] = 4, d[16] = 32, d[17] = 0x28;
		const unsigned char rows[4][4] = { { 80, 80, 80, 128 }, { 80, 80, 80, 128 }, { 0x1a, 0x1a, 0x1a, 255 }, { 0, 0, 0, 255 } };
		for (const auto& r : rows)
			for (int x = 0; x < 2; ++x)
				d.insert(d.end(), r, r + 4);
		std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
	}

	// A 4 x 1 top-down 32-bit TGA (BGRA pixels) for colorkey tests:
	// (0,0) opaque magenta (255, 0, 255, 255)
	// (1,0) opaque cyan    (255, 255, 0, 255)
	// (2,0) low-alpha grey (100, 100, 100, 96)
	// (3,0) high-alpha grey (100, 100, 100, 220)
	void writeColorKeyTga(const fs::path& file)
	{
		std::vector<unsigned char> d(18, 0);
		d[2] = 2, d[12] = 4, d[14] = 1, d[16] = 32, d[17] = 0x28;
		const unsigned char px[4][4] = {
			{ 255, 0, 255, 255 },
			{ 255, 255, 0, 255 },
			{ 100, 100, 100, 96 },
			{ 100, 100, 100, 220 },
		};
		for (const auto& p : px)
			d.insert(d.end(), p, p + 4);
		std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
	}

	// The picture's pixel (BGRA) at (x, y) of the bitmap's part.
	const unsigned char* pixel(const Theme::Bitmap& b, int x, int y)
	{
		return &b.picture->bgra[(size_t(int(b.y0) + y) * b.picture->width + size_t(int(b.x0) + x)) * 4];
	}

	bool near(float a, float b, float eps = 1e-3f)
	{
		return std::fabs(a - b) <= eps;
	}
}

int main()
{
	const fs::path dir = fs::current_path() / "theme_combine_test";
	fs::remove_all(dir);
	fs::create_directories(dir / "Assets");
	fs::create_directories(dir / "Resource");
	writeTga(dir / "Resource/glow.tga");
	writeColorKeyTga(dir / "Resource/ck.tga");
	std::ofstream(dir / "Resource/Civ4.thm") << R"(
with SF_CtrlTheme_Civ4_Control_Color
{
	GColor .EndTurnDot_Green   = GColor(0, 192, 0, 255);
	GColor .EndTurnDot_Red     = GColor(192, 0, 0, 255);
	GColor .EndTurnDot_DarkRed = GColor(100, 0, 0, 255);
	GColor .EndTurnDot_Disable = GColor(128, 128, 128, 255);
}

skin SF_CtrlTheme_Civ4_Control_Button_EndTurn_Skin
{
	layer {
		LayerFlags		= GFlags(GCtrlBitmapSkin, GFC_BITMAPSKIN_CENTER_FIXED);
		DestCombine		= GColorCombine(BlendSource,Disable);
		Image			= GBitmap("glow.tga", HVGrid, 1, 2, 0, 0);
		Margin			= GRectMargin(0,0,0,0);
	}
}

style SF_CtrlTheme_Civ4_Control_Button_Test_Style
{
	with GFC_CtrlTheme_Bitmap_Control_Button_Skin
	{
		.Default
		{
			layer {
				LayerFlags		= GFlags(GCtrlBitmapSkin, GFC_BITMAPSKIN_CENTER_FIXED);
				DestCombine		= GColorCombine(BlendSource,Disable);
				Image			= GBitmap("glow.tga", HVGrid, 1, 2, 0, 0);
				Margin			= GRectMargin(0,0,0,0);
			}
		}
		.Rollover
		{
			layer { Inherit = .Default; }
			layer {}
			layer {
				LayerFlags		= GFlags(GCtrlBitmapSkin, GFC_BITMAPSKIN_CENTER_FIXED);
				DestCombine		= GColorCombine(Add,Disable);
				Image			= GBitmap("glow.tga", HVGrid, 1, 2, 0, 1);
				Margin			= GRectMargin(0,0,0,0);
			}
		}
	}
}

style Panel_NoHitTest_Style
{
	with GFC_CtrlTheme_Bitmap_Control_Panel_Skin
	{
		.Inner_Default
		{
			layer {
				LayerFlags		= GFlags(GCtrlBitmapSkin, GFC_BITMAPSKIN_CENTER_SCALE, GFC_BITMAPSKIN_NOHITTEST);
				DestCombine		= GColorCombine(BlendSource,Disable);
				Image			= GBitmap("glow.tga", HVGrid, 1, 2, 0, 0);
				Margin			= GRectMargin(0,0,0,0);
			}
		}
	}
}

style Panel_MixedHitTest_Style
{
	with GFC_CtrlTheme_Bitmap_Control_Panel_Skin
	{
		.Inner_Default
		{
			layer {
				LayerFlags		= GFlags(GCtrlBitmapSkin, GFC_BITMAPSKIN_CENTER_SCALE, GFC_BITMAPSKIN_NOHITTEST);
				DestCombine		= GColorCombine(BlendSource,Disable);
				Image			= GBitmap("glow.tga", HVGrid, 1, 2, 0, 0);
				Margin			= GRectMargin(0,0,0,0);
			}
			layer {
				LayerFlags		= GFlags(GCtrlBitmapSkin, GFC_BITMAPSKIN_CENTER_SCALE);
				DestCombine		= GColorCombine(BlendSource,Disable);
				Image			= GBitmap("glow.tga", HVGrid, 1, 2, 0, 1);
				Margin			= GRectMargin(0,0,0,0);
			}
		}
	}
}

style Panel_Tiled_Style
{
	with GFC_CtrlTheme_Bitmap_Control_Panel_Skin
	{
		.Inner_Default
		{
			layer {
				LayerFlags		= GFlags(GCtrlBitmapSkin, GFC_BITMAPSKIN_CENTER_TILE, GFC_BITMAPSKIN_SIDES_NOTVISIBLE);
				DestCombine		= GColorCombine(BlendSource,Disable);
				Image			= GBitmap("glow.tga", HVGrid, 1, 1, 0, 0);
				Margin			= GRectMargin(0,0,0,0);
			}
		}
	}
}

skin Skin_ColorKey_Magenta
{
	layer {
		LayerFlags		= GFlags(GCtrlBitmapSkin, GFC_BITMAPSKIN_CENTER_SCALE, GFC_BITMAPSKIN_COLORKEY);
		DestCombine		= GColorCombine(BlendSource,Disable);
		Image			= GBitmap("ck.tga", HVGrid, 1, 1, 0, 0);
		Margin			= GRectMargin(0,0,0,0);
		ColorKey		= GColor(255,0,255,255);
	}
}

skin Skin_ColorKey_AlphaRange
{
	layer {
		LayerFlags		= GFlags(GCtrlBitmapSkin, GFC_BITMAPSKIN_CENTER_SCALE, GFC_BITMAPSKIN_COLORKEY);
		DestCombine		= GColorCombine(BlendSource,Disable);
		Image			= GBitmap("ck.tga", HVGrid, 1, 1, 0, 0);
		Margin			= GRectMargin(0,0,0,0);
		ColorKey		= GColor(0,0,0,0);
		ColorKeyMax		= GColor(0,0,0,128);
		ColorKeyMask	= GColor(0,0,0,255);
	}
}

skin Skin_ColorKey_Plain
{
	layer {
		LayerFlags		= GFlags(GCtrlBitmapSkin, GFC_BITMAPSKIN_CENTER_SCALE);
		DestCombine		= GColorCombine(BlendSource,Disable);
		Image			= GBitmap("ck.tga", HVGrid, 1, 1, 0, 0);
		Margin			= GRectMargin(0,0,0,0);
	}
}
)";

	Theme theme;
	check(theme.load({ dir / "Assets" }), "theme loads");
	for (const std::string& p : theme.problems())
		std::printf("  theme problem: %s\n", p.c_str());
	const Theme::Button* b = theme.button("Button_Test_Style");
	check(b != nullptr, "button style found");
	if (b)
	{
		const Theme::Skin& normal = b->skin[size_t(Theme::State::Default)];
		const Theme::Skin& over = b->skin[size_t(Theme::State::Rollover)];
		check(normal.size() == 1, "default: one layer");
		check(over.size() == 2, "rollover: the default's layer and the glow");
		if (normal.size() == 1 && normal[0].image)
		{
			const unsigned char* p = pixel(normal[0].image, 0, 0);
			check(p[3] == 128, "ordinary layer keeps its alpha");
		}
		if (over.size() == 2 && over[1].image)
		{
			const unsigned char* glow = pixel(over[1].image, 0, 0);
			const unsigned char* black = pixel(over[1].image, 0, 1);
			check(glow[3] == 0, "added layer has no alpha (adds, does not cover)");
			check(glow[0] == 0x1a && glow[1] == 0x1a && glow[2] == 0x1a, "added layer keeps its colour");
			check(black[0] == 0 && black[1] == 0 && black[2] == 0 && black[3] == 0, "added black is nothing at all");
			check(over[0].image && pixel(over[0].image, 0, 0)[3] == 128, "the inherited layer under it unchanged");
		}
	}

	// EndTurnButton theme colors, EndTurn_Skin, AddSigned modulation, and state mapping.
	{
		Color c{};
		check(theme.color("SF_CtrlTheme_Civ4_Control_Color_EndTurnDot_Green", c) && near(c.r, 0.0f) && near(c.g, 192.0f / 255.0f) && near(c.b, 0.0f),
			"theme EndTurnDot_Green color");
		check(theme.color("SF_CtrlTheme_Civ4_Control_Color_EndTurnDot_Red", c) && near(c.r, 192.0f / 255.0f) && near(c.g, 0.0f) && near(c.b, 0.0f),
			"theme EndTurnDot_Red color");
		check(theme.color("SF_CtrlTheme_Civ4_Control_Color_EndTurnDot_DarkRed", c) && near(c.r, 100.0f / 255.0f) && near(c.g, 0.0f) && near(c.b, 0.0f),
			"theme EndTurnDot_DarkRed color");
		check(theme.color("SF_CtrlTheme_Civ4_Control_Color_EndTurnDot_Disable", c) && near(c.r, 128.0f / 255.0f) && near(c.g, 128.0f / 255.0f) &&
			near(c.b, 128.0f / 255.0f), "theme EndTurnDot_Disable color");

		const Theme::Skin endTurnSkin = theme.skin("", "SF_CtrlTheme_Civ4_Control_Button_EndTurn_Skin");
		check(endTurnSkin.size() == 1 && bool(endTurnSkin[0].image), "EndTurn_Skin loaded");
		if (endTurnSkin.size() == 1 && endTurnSkin[0].image)
		{
			// Neutral (128, 128, 128) AddSigned leaves RGB unchanged.
			const Theme::Bitmap neutral = theme.addSigned(endTurnSkin[0].image, { 128.0f / 255.0f, 128.0f / 255.0f, 128.0f / 255.0f });
			const unsigned char* origP = pixel(endTurnSkin[0].image, 0, 0);
			const unsigned char* neutP = pixel(neutral, 0, 0);
			check(neutP[0] == origP[0] && neutP[1] == origP[1] && neutP[2] == origP[2] && neutP[3] == origP[3],
				"AddSigned neutral (128,128,128) preserves pixel");

			// Green (0, 192, 0) AddSigned boosts G (+64) and subtracts R/B (-128 -> clamped to 0).
			const Theme::Bitmap greenDot = theme.addSigned(endTurnSkin[0].image, { 0.0f, 192.0f / 255.0f, 0.0f });
			const unsigned char* gP = pixel(greenDot, 0, 0);
			check(gP[2] == 0 && gP[0] == 0 && gP[1] > origP[1], "AddSigned green boosts green and clamps red/blue");
		}

		check(UiLayer::endTurnStateFromText("Green", true) == UiLayer::EndTurnColorState::Green, "state Green");
		check(UiLayer::endTurnStateFromText("Red", true) == UiLayer::EndTurnColorState::Red, "state Red");
		check(UiLayer::endTurnStateFromText("DarkRed", true) == UiLayer::EndTurnColorState::DarkRed, "state DarkRed");
		check(UiLayer::endTurnStateFromText("Disable", true) == UiLayer::EndTurnColorState::Disable, "state Disable");
		check(UiLayer::endTurnStateFromText("Green", false) == UiLayer::EndTurnColorState::Disable, "disabled overrides Green");

		const Color redC = UiLayer::endTurnDotColor(&theme, UiLayer::EndTurnColorState::Red, 0.0);
		const Color darkRedC = UiLayer::endTurnDotColor(&theme, UiLayer::EndTurnColorState::DarkRed, 0.0);
		const Color disableC = UiLayer::endTurnDotColor(&theme, UiLayer::EndTurnColorState::Disable, 0.0);
		check(near(redC.r, 192.0f / 255.0f) && near(redC.g, 0.0f) && near(redC.b, 0.0f), "endTurnDotColor Red");
		check(near(darkRedC.r, 100.0f / 255.0f) && near(darkRedC.g, 0.0f) && near(darkRedC.b, 0.0f), "endTurnDotColor DarkRed");
		check(near(disableC.r, 128.0f / 255.0f) && near(disableC.g, 128.0f / 255.0f) && near(disableC.b, 128.0f / 255.0f), "endTurnDotColor Disable");

		// Green pulses between 0.5x and 1.0x of EndTurnDot_Green.
		const Color greenMid = UiLayer::endTurnDotColor(&theme, UiLayer::EndTurnColorState::Green, 0.0);
		const Color greenPeak = UiLayer::endTurnDotColor(&theme, UiLayer::EndTurnColorState::Green, 3.14159265 / 10.0);
		const Color greenLow = UiLayer::endTurnDotColor(&theme, UiLayer::EndTurnColorState::Green, 3.0 * 3.14159265 / 10.0);
		check(greenPeak.g > greenMid.g && greenMid.g > greenLow.g && greenLow.g > 0.0f, "endTurnDotColor Green pulses");
		check(near(greenPeak.g, 192.0f / 255.0f, 1e-2f), "endTurnDotColor Green peak reaches EndTurnDot_Green");
	}

	// Tile yield 5-unit decomposition, atlas mapping, and world-space screen sizing.
	{
		check(MapWindow::decomposeYield(0, 0).empty(), "decompose 0 is empty");
		check(MapWindow::decomposeYield(-1, 3).empty(), "decompose invalid yield type -1 is empty");
		check(MapWindow::decomposeYield(3, 3).empty(), "decompose invalid yield type 3 is empty");

		const auto f3 = MapWindow::decomposeYield(0, 3);
		check(f3.size() == 1 && f3[0].yieldType == 0 && f3[0].count == 3 && f3[0].atlasIndex == 2, "3 food -> atlas 2");

		const auto f5 = MapWindow::decomposeYield(0, 5);
		check(f5.size() == 1 && f5[0].yieldType == 0 && f5[0].count == 5 && f5[0].atlasIndex == 4, "5 food -> single 5-unit icon (atlas 4)");

		const auto p5 = MapWindow::decomposeYield(1, 5);
		check(p5.size() == 1 && p5[0].yieldType == 1 && p5[0].count == 5 && p5[0].atlasIndex == 9, "5 production -> single 5-unit icon (atlas 9)");

		const auto c5 = MapWindow::decomposeYield(2, 5);
		check(c5.size() == 1 && c5[0].yieldType == 2 && c5[0].count == 5 && c5[0].atlasIndex == 14, "5 commerce -> single 5-unit icon (atlas 14)");

		const auto f7 = MapWindow::decomposeYield(0, 7);
		check(f7.size() == 2 && f7[0].count == 5 && f7[0].atlasIndex == 4 && f7[1].count == 2 && f7[1].atlasIndex == 1,
			"7 food -> 5-unit + 2-unit stacks");

		const auto c12 = MapWindow::decomposeYield(2, 12);
		check(c12.size() == 3 && c12[0].count == 5 && c12[1].count == 5 && c12[2].count == 2 && c12[0].atlasIndex == 14 && c12[2].atlasIndex == 11,
			"12 commerce -> 5 + 5 + 2 stacks");

		const auto cell4 = MapWindow::yieldAtlasCellRect(4, 64, 1024);
		check(cell4.valid && near(cell4.sx0, 0.0f) && near(cell4.sy0, 256.0f) && near(cell4.sx1, 64.0f) && near(cell4.sy1, 320.0f),
			"yieldAtlasCellRect cell 4 on 64x1024 atlas");
		check(!MapWindow::yieldAtlasCellRect(16, 64, 1024).valid, "yieldAtlasCellRect rejects index 16");
		check(!MapWindow::yieldAtlasCellRect(0, 64, 512).valid, "yieldAtlasCellRect rejects short atlas");

		// Retail CvPlot::getSymbolSize() and CvPlot::updateSymbolDisplay() scale & alpha tiers.
		check(near(MapWindow::yieldSymbolSize(false, false), 0.8f), "world unworked symbol size is 0.8");
		check(near(MapWindow::yieldSymbolSize(false, true), 1.2f), "world worked symbol size is 1.2");
		check(near(MapWindow::yieldSymbolSize(true, false), 1.2f), "city unworked symbol size is 1.2");
		check(near(MapWindow::yieldSymbolSize(true, true), 1.6f), "city worked symbol size is 1.6");
		check(near(MapWindow::yieldSymbolAlpha(false, false), 0.6f), "world unworked alpha is 0.6");
		check(near(MapWindow::yieldSymbolAlpha(false, true), 0.8f), "world worked alpha is 0.8");
		check(near(MapWindow::yieldSymbolAlpha(true, false), 0.8f), "city unworked alpha is 0.8");
		check(near(MapWindow::yieldSymbolAlpha(true, true), 1.0f), "city worked alpha is 1.0");

		// World-space projected tile size scales inversely with camera distance (clipW) and
		// proportionally with UI viewport height, and matches retail Symbols_*.nif 50/180 quad ratio.
		const float worldTilePx = MapWindow::projectedTileScreenSize(1.0f, 18.0f, 0.61f, 900.0f);
		const float cityTilePx = MapWindow::projectedTileScreenSize(1.0f, 7.5f, 0.61f, 900.0f);
		check(cityTilePx > worldTilePx * 2.0f, "city-screen zoom projects significantly larger tile than world map");
		const float worldUnworked = MapWindow::yieldCellSizeForTile(worldTilePx, MapWindow::yieldSymbolSize(false, false));
		const float worldWorked = MapWindow::yieldCellSizeForTile(worldTilePx, MapWindow::yieldSymbolSize(false, true));
		const float cityUnworked = MapWindow::yieldCellSizeForTile(cityTilePx, MapWindow::yieldSymbolSize(true, false));
		const float cityWorked = MapWindow::yieldCellSizeForTile(cityTilePx, MapWindow::yieldSymbolSize(true, true));
		check(near(worldWorked, worldUnworked * 1.5f, 1e-2f), "world worked yields are 1.5x larger than unworked");
		check(cityWorked > cityUnworked && cityUnworked > worldWorked, "city screen worked > unworked > world worked");
		check(MapWindow::yieldCellSizeForTile(5.0f, 0.8f) >= 10.0f, "yield icon size clamps lower bound");
		check(MapWindow::yieldCellSizeForTile(1000.0f, 1.6f) <= 84.0f, "yield icon size clamps upper bound");
	}

	// GTML <link=...> parsing and UiLayer hit-testing / click delivery.
	{
		const auto links = Overlay::parseMarkupLinks(L"Requires <link=TECH_BRONZE_WORKING>Bronze Working</link> and <LINK='UNIT_WARRIOR'>Warrior</LINK>.");
		check(links.size() == 2, "parseMarkupLinks finds 2 links");
		if (links.size() == 2)
		{
			check(links[0].target == "TECH_BRONZE_WORKING" && links[0].start == 9 && links[0].length == 14, "first link target and span");
			check(links[1].target == "UNIT_WARRIOR" && links[1].start == 28 && links[1].length == 7, "second link target and span");
		}

		oc4::AssetResolver assets;
		ButtonArt art(assets);
		UiLayer ui(art, theme);
		MapWindow::UiItem textItem;
		textItem.kind = MapWindow::UiItem::Kind::Multiline;
		textItem.x0 = 10;
		textItem.y0 = 10;
		textItem.x1 = 300;
		textItem.y1 = 100;
		textItem.interactive = false;
		ui.set({ textItem });
		ui.registerLinks(0, { Overlay::LinkSpan{ "TECH_BRONZE_WORKING", 50, 20, 140, 36 } });
		check(ui.linkAt(80, 28) == std::optional<std::string>("TECH_BRONZE_WORKING"), "linkAt hits registered link");
		check(!ui.linkAt(20, 28).has_value(), "linkAt misses outside link");
		check(ui.solid(80, 28), "solid returns true over link");
		ui.press(80, 28, false);
		const auto click = ui.release(82, 29, false, false, false);
		check(click.has_value() && click->item == 0 && click->link == "TECH_BRONZE_WORKING", "clicking link yields UiClick with link target");

		// A modal blocking panel above the link occludes it.
		MapWindow::UiItem modal;
		modal.kind = MapWindow::UiItem::Kind::Panel;
		modal.x0 = 0;
		modal.y0 = 0;
		modal.x1 = 400;
		modal.y1 = 400;
		modal.blocks = true;
		ui.set({ textItem, modal });
		ui.registerLinks(0, { Overlay::LinkSpan{ "TECH_BRONZE_WORKING", 50, 20, 140, 36 } });
		check(!ui.linkAt(80, 28).has_value(), "modal blocking panel occludes link underneath");
	}

	// GFC_BITMAPSKIN_NOHITTEST, GFC_BITMAPSKIN_CENTER_TILE, and GFC_BITMAPSKIN_COLORKEY.
	{
		// 1) NOHITTEST: decorative panel skin passes clicks through in UiLayer::solid().
		const Theme::Panel* noHit = theme.panel("Panel_NoHitTest_Style");
		check(noHit != nullptr && noHit->inner.size() == 1 && noHit->inner[0].noHitTest, "NOHITTEST flag parsed on panel layer");
		if (noHit)
			check(!Theme::hitTestable(noHit->inner), "skin with only NOHITTEST layers is not hit-testable");

		const Theme::Panel* mixedHit = theme.panel("Panel_MixedHitTest_Style");
		check(mixedHit != nullptr && mixedHit->inner.size() == 2 && mixedHit->inner[0].noHitTest && !mixedHit->inner[1].noHitTest,
			"mixed NOHITTEST panel preserves per-layer flag");
		if (mixedHit)
			check(Theme::hitTestable(mixedHit->inner), "skin with a hit-testable layer remains hit-testable");

		oc4::AssetResolver assets;
		ButtonArt art(assets);
		UiLayer ui(art, theme);
		MapWindow::UiItem decoPanel;
		decoPanel.kind = MapWindow::UiItem::Kind::Panel;
		decoPanel.style = "Panel_NoHitTest_Style";
		decoPanel.x0 = 0;
		decoPanel.y0 = 0;
		decoPanel.x1 = 200;
		decoPanel.y1 = 200;
		ui.set({ decoPanel });
		check(!ui.solid(50, 50), "UiLayer::solid returns false over NOHITTEST panel");

		// Named @style|property panel marked NOHITTEST also passes clicks through.
		MapWindow::UiItem namedNoHit = decoPanel;
		namedNoHit.style = "@Panel_NoHitTest_Style|GFC_CtrlTheme_Bitmap_Control_Panel_Skin_Inner_Default";
		ui.set({ namedNoHit });
		check(!ui.solid(50, 50), "UiLayer::solid returns false over @style|property NOHITTEST panel");

		// Mixed panel with a hit-testable layer stays solid.
		MapWindow::UiItem solidPanel = decoPanel;
		solidPanel.style = "Panel_MixedHitTest_Style";
		ui.set({ solidPanel });
		check(ui.solid(50, 50), "UiLayer::solid returns true over panel with hit-testable layer");

		// 2) CENTER_TILE: parsed as Middle::Tile and tileRects repeats without stretching.
		const Theme::Panel* tiled = theme.panel("Panel_Tiled_Style");
		check(tiled != nullptr && tiled->inner.size() == 1 && tiled->inner[0].middle == Theme::Layer::Middle::Tile,
			"CENTER_TILE flag parsed as Middle::Tile");
		const auto tiles = Theme::tileRects(10, 20, 60, 55, 0, 0, 20, 20);
		check(tiles.size() == 6, "tileRects emits 3x2=6 tiles for 50x35 dest with 20x20 source");
		if (tiles.size() == 6)
		{
			// Top-left full tile.
			check(near(tiles[0].dx0, 10) && near(tiles[0].dy0, 20) && near(tiles[0].dx1, 30) && near(tiles[0].dy1, 40) &&
				near(tiles[0].sx0, 0) && near(tiles[0].sy0, 0) && near(tiles[0].sx1, 20) && near(tiles[0].sy1, 20),
				"tileRects first full tile matches source size");
			// Top-right clipped tile (10px wide).
			check(near(tiles[2].dx0, 50) && near(tiles[2].dy0, 20) && near(tiles[2].dx1, 60) && near(tiles[2].dy1, 40) &&
				near(tiles[2].sx0, 0) && near(tiles[2].sy0, 0) && near(tiles[2].sx1, 10) && near(tiles[2].sy1, 20),
				"tileRects right edge tile clips source width proportionally");
			// Bottom-right clipped tile (10x15).
			check(near(tiles[5].dx0, 50) && near(tiles[5].dy0, 40) && near(tiles[5].dx1, 60) && near(tiles[5].dy1, 55) &&
				near(tiles[5].sx0, 0) && near(tiles[5].sy0, 0) && near(tiles[5].sx1, 10) && near(tiles[5].sy1, 15),
				"tileRects bottom-right corner tile clips both dimensions proportionally");
		}
		// Degenerate 1x1 source stretches in a single quad instead of emitting W*H quads.
		const auto unitTiles = Theme::tileRects(0, 0, 100, 80, 0, 0, 1, 1);
		check(unitTiles.size() == 1 && near(unitTiles[0].dx1, 100) && near(unitTiles[0].dy1, 80),
			"tileRects collapses 1x1 tile to a single quad");

		// 3) COLORKEY: exact color match and masked alpha-range match clear matching pixels only.
		const Theme::Skin ckMagenta = theme.skin("", "Skin_ColorKey_Magenta");
		const Theme::Skin ckAlpha = theme.skin("", "Skin_ColorKey_AlphaRange");
		const Theme::Skin ckPlain = theme.skin("", "Skin_ColorKey_Plain");
		check(ckMagenta.size() == 1 && bool(ckMagenta[0].image), "magenta colorkey skin loaded");
		check(ckAlpha.size() == 1 && bool(ckAlpha[0].image), "alpha-range colorkey skin loaded");
		check(ckPlain.size() == 1 && bool(ckPlain[0].image), "plain skin loaded");
		if (ckMagenta.size() == 1 && ckMagenta[0].image)
		{
			const unsigned char* p0 = pixel(ckMagenta[0].image, 0, 0); // magenta -> transparent
			const unsigned char* p1 = pixel(ckMagenta[0].image, 1, 0); // cyan -> preserved
			check(p0[0] == 0 && p0[1] == 0 && p0[2] == 0 && p0[3] == 0, "COLORKEY clears exact magenta pixel");
			check(p1[0] == 255 && p1[1] == 255 && p1[2] == 0 && p1[3] == 255, "COLORKEY preserves non-matching cyan pixel");
		}
		if (ckAlpha.size() == 1 && ckAlpha[0].image)
		{
			const unsigned char* p2 = pixel(ckAlpha[0].image, 2, 0); // alpha 96 <= 128 -> transparent
			const unsigned char* p3 = pixel(ckAlpha[0].image, 3, 0); // alpha 220 > 128 -> preserved
			check(p2[0] == 0 && p2[1] == 0 && p2[2] == 0 && p2[3] == 0, "COLORKEY alpha range clears alpha <= 128 pixel");
			check(p3[3] == 220, "COLORKEY alpha range preserves alpha > 128 pixel");
		}
		if (ckPlain.size() == 1 && ckPlain[0].image)
		{
			const unsigned char* p0 = pixel(ckPlain[0].image, 0, 0); // plain cache untouched
			check(p0[0] == 255 && p0[1] == 0 && p0[2] == 255 && p0[3] == 255, "non-COLORKEY picture cache remains intact");
		}
	}
	fs::remove_all(dir);
	if (failures == 0)
		std::printf("theme_combine: all checks passed\n");
	return failures == 0 ? 0 : 1;
}
