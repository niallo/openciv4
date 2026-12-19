// Checks UiLayer tooltip horizontal/vertical clamping, configurable hover delay,
// and ToolTipAlignTypes (0..15) anchor positioning.

#include "render/UiLayer.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace oc4;
using namespace oc4::render;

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

	bool near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

	MapWindow::UiItem makeButton(float x0, float y0, float x1, float y1)
	{
		MapWindow::UiItem it;
		it.kind = MapWindow::UiItem::Kind::Button;
		it.x0 = x0;
		it.y0 = y0;
		it.x1 = x1;
		it.y1 = y1;
		it.interactive = true;
		it.enabled = true;
		return it;
	}
}

int main()
{
	// 1) Horizontal and vertical clamping in Default help-area mode.
	{
		// Normal interior placement (expand right, expand up).
		auto p = UiLayer::placeTooltip(200, 80, 1280, 720, 400, 500, true, false);
		check(near(p.x, 400) && near(p.y, 420), "default interior placement (right, up)");

		// Expand left past left edge -> x clamped to 0.
		p = UiLayer::placeTooltip(200, 80, 1280, 720, 100, 500, false, false);
		check(near(p.x, 0) && near(p.y, 420), "clamp x at left edge");

		// Expand right past right edge -> x clamped to sw - w.
		p = UiLayer::placeTooltip(300, 80, 1280, 720, 1100, 500, true, false);
		check(near(p.x, 980) && near(p.y, 420), "clamp x at right edge");

		// Expand up past top edge -> y clamped to 0.
		p = UiLayer::placeTooltip(200, 120, 1280, 720, 400, 50, true, false);
		check(near(p.x, 400) && near(p.y, 0), "clamp y at top edge");

		// Expand down past bottom edge -> y clamped to sh - h.
		p = UiLayer::placeTooltip(200, 120, 1280, 720, 400, 680, true, true);
		check(near(p.x, 400) && near(p.y, 600), "clamp y at bottom edge");

		// Both x and y overflowing simultaneously.
		p = UiLayer::placeTooltip(300, 150, 1280, 720, 1200, 700, true, true);
		check(near(p.x, 980) && near(p.y, 570), "clamp both x and y at bottom-right");

		// Tooltip larger than viewport -> clamped to (0, 0).
		p = UiLayer::placeTooltip(1500, 900, 1280, 720, 500, 500, true, true);
		check(near(p.x, 0) && near(p.y, 0), "oversized tooltip clamps to origin");
	}

	// 2) All 16 ToolTipAlignTypes anchor modes (0..15) relative to target widget.
	{
		check(UiLayer::tooltipAlignFromInt(-1) == UiLayer::TooltipAlign::Default, "align -1 -> Default");
		check(UiLayer::tooltipAlignFromInt(16) == UiLayer::TooltipAlign::Default, "align 16 -> Default");
		check(UiLayer::tooltipAlignFromInt(0) == UiLayer::TooltipAlign::TopLeft, "align 0 -> TopLeft");
		check(UiLayer::tooltipAlignFromInt(15) == UiLayer::TooltipAlign::InTopLeft, "align 15 -> InTopLeft");

		const UiLayer::TooltipRect target{ 400, 300, 500, 360 }; // tw=100, th=60
		const float w = 200, h = 80, sw = 1280, sh = 720;

		struct Case { UiLayer::TooltipAlign align; float ex; float ey; const char* name; };
		const Case cases[] = {
			{ UiLayer::TooltipAlign::TopLeft,       200, 220, "TopLeft" },
			{ UiLayer::TooltipAlign::TopInLeft,     400, 220, "TopInLeft" },
			{ UiLayer::TooltipAlign::TopCenter,     350, 220, "TopCenter" },
			{ UiLayer::TooltipAlign::TopInRight,    300, 220, "TopInRight" },
			{ UiLayer::TooltipAlign::TopRight,      500, 220, "TopRight" },
			{ UiLayer::TooltipAlign::InTopRight,    500, 300, "InTopRight" },
			{ UiLayer::TooltipAlign::CenterRight,   500, 290, "CenterRight" },
			{ UiLayer::TooltipAlign::InBottomRight, 500, 280, "InBottomRight" },
			{ UiLayer::TooltipAlign::BottomRight,   500, 360, "BottomRight" },
			{ UiLayer::TooltipAlign::BottomInRight, 300, 360, "BottomInRight" },
			{ UiLayer::TooltipAlign::BottomCenter,  350, 360, "BottomCenter" },
			{ UiLayer::TooltipAlign::BottomInLeft,  400, 360, "BottomInLeft" },
			{ UiLayer::TooltipAlign::BottomLeft,    200, 360, "BottomLeft" },
			{ UiLayer::TooltipAlign::InBottomLeft,  200, 280, "InBottomLeft" },
			{ UiLayer::TooltipAlign::CenterLeft,    200, 290, "CenterLeft" },
			{ UiLayer::TooltipAlign::InTopLeft,     200, 300, "InTopLeft" },
		};
		for (const auto& c : cases)
		{
			const auto p = UiLayer::placeTooltip(w, h, sw, sh, 0, 0, true, true, c.align, &target);
			check(near(p.x, c.ex) && near(p.y, c.ey), c.name);
		}

		// Inverted target rect coordinates normalize cleanly.
		const UiLayer::TooltipRect inverted{ 500, 360, 400, 300 };
		const auto pinv = UiLayer::placeTooltip(w, h, sw, sh, 0, 0, true, true, UiLayer::TooltipAlign::BottomCenter, &inverted);
		check(near(pinv.x, 350) && near(pinv.y, 360), "inverted target rect normalized");

		// Aligned tooltip near viewport edge is still clamped inside viewport.
		const UiLayer::TooltipRect edgeTarget{ 1200, 10, 1270, 50 };
		const auto pedge = UiLayer::placeTooltip(200, 80, sw, sh, 0, 0, true, true, UiLayer::TooltipAlign::TopRight, &edgeTarget);
		check(near(pedge.x, 1080) && near(pedge.y, 0), "aligned tooltip clamped to viewport");

		// Non-default align with null target falls back to help-area anchor.
		const auto pfallback = UiLayer::placeTooltip(200, 80, sw, sh, 100, 200, true, true, UiLayer::TooltipAlign::TopCenter, nullptr);
		check(near(pfallback.x, 100) && near(pfallback.y, 200), "null target falls back to help area");
	}

	// 3) Hover delay & per-widget tooltip alignment on UiLayer.
	{
		AssetResolver assets;
		ButtonArt art(assets);
		Theme theme;
		UiLayer ui(art, theme);

		check(std::fabs(ui.tooltipDelay() - UiLayer::kDefaultTooltipDelay) < 1e-9, "default tooltip delay is 250ms");

		std::vector<MapWindow::UiItem> items{
			makeButton(10, 10, 110, 50),
			makeButton(200, 10, 300, 50),
		};
		ui.set(items);

		// Per-widget alignment storage.
		check(ui.toolTipAlignment(0) == UiLayer::TooltipAlign::Default, "unset alignment is Default");
		ui.setToolTipAlignment(0, UiLayer::TooltipAlign::TopCenter);
		ui.setToolTipAlignment(1, 10); // TOOLTIP_BOTTOM_CENTER
		ui.setToolTipAlignment(-1, UiLayer::TooltipAlign::TopLeft);
		check(ui.toolTipAlignment(0) == UiLayer::TooltipAlign::TopCenter, "setToolTipAlignment enum");
		check(ui.toolTipAlignment(1) == UiLayer::TooltipAlign::BottomCenter, "setToolTipAlignment int");
		check(ui.toolTipAlignment(-1) == UiLayer::TooltipAlign::Default, "negative item ignored");
		ui.setToolTipAlignment(0, UiLayer::TooltipAlign::Default);
		check(ui.toolTipAlignment(0) == UiLayer::TooltipAlign::Default, "Default erases alignment");
		ui.clearToolTipAlignments();
		check(ui.toolTipAlignment(1) == UiLayer::TooltipAlign::Default, "clearToolTipAlignments clears all");

		// Hovering item 0 with help text respects 250ms delay.
		ui.hover(50, 30);
		check(ui.hovered() == 0, "hovered item 0");
		ui.setHelp("Unit info", 10, 500, 250, true, false);
		ui.updateTooltipTimer(1.0);
		check(!ui.tooltipVisible(1.0), "hidden immediately at t=1.0");
		ui.updateTooltipTimer(1.20);
		check(!ui.tooltipVisible(1.20), "still hidden before 250ms (t=1.20)");

		// Moving mouse within the same widget does not reset timer.
		ui.hover(60, 35);
		ui.updateTooltipTimer(1.25);
		check(ui.tooltipVisible(1.25), "visible at t=1.25 (after 250ms)");

		// Refreshing items via set() while still hovering same widget keeps timer.
		ui.set(items);
		ui.updateTooltipTimer(1.30);
		check(ui.tooltipVisible(1.30), "visible after set() with same hovered item");

		// Switching to item 1 resets the hover timer.
		ui.hover(250, 30);
		check(ui.hovered() == 1, "hovered item 1");
		ui.updateTooltipTimer(1.35);
		check(!ui.tooltipVisible(1.35), "reset on hover change to item 1");
		ui.updateTooltipTimer(1.59);
		check(!ui.tooltipVisible(1.59), "still hidden at +240ms on item 1");
		ui.updateTooltipTimer(1.60);
		check(ui.tooltipVisible(1.60), "visible at +250ms on item 1");

		// Immediate hide when unhovered.
		ui.hover(500, 500);
		check(ui.hovered() == -1, "unhovered");
		check(!ui.tooltipVisible(1.65), "immediate hide when unhovered");
		ui.updateTooltipTimer(1.65);
		check(!ui.tooltipVisible(2.50), "stays hidden while unhovered");

		// Re-hovering item 0 requires fresh delay.
		ui.hover(50, 30);
		ui.updateTooltipTimer(3.0);
		check(!ui.tooltipVisible(3.0), "fresh delay on re-hover");
		ui.updateTooltipTimer(3.25);
		check(ui.tooltipVisible(3.25), "visible after fresh delay");

		// Configurable delay: 0ms shows immediately; negative clamps to 0.
		ui.setTooltipDelay(-1.0);
		check(ui.tooltipDelay() == 0.0, "negative delay clamped to 0");
		ui.hover(250, 30);
		ui.updateTooltipTimer(4.0);
		check(ui.tooltipVisible(4.0), "zero delay shows immediately");

		// Clearing help hides immediately.
		ui.setHelp("", 10, 500, 250, true, false);
		check(!ui.tooltipVisible(4.0), "empty help hides immediately");

		// Non-monotonic clock safety with custom delay.
		ui.setTooltipDelay(0.5);
		ui.setHelp("Delayed", 10, 500, 250, true, false);
		ui.updateTooltipTimer(10.0);
		check(!ui.tooltipVisible(10.0), "custom 500ms delay hidden at start");
		ui.updateTooltipTimer(5.0); // clock moved backwards
		check(!ui.tooltipVisible(5.2), "non-monotonic clock resets start cleanly");
		ui.updateTooltipTimer(5.5);
		check(ui.tooltipVisible(5.5), "visible 500ms after reset clock");

		// setHelpArea updates layout config without resetting hover timer or clearing text.
		ui.setHelpArea(0, 0, 390, true, true, true);
		check(ui.tooltipVisible(5.5), "setHelpArea preserves tooltip visibility");
	}

	// 4) Floating tooltip placement (retail CvCtrlToolTip 0x00616750 + 0x007b1676 + cursor plot help).
	{
		const float sw = 1280, sh = 720;

		// City-screen production chooser unit button (e.g. Settler/Worker at bottom-center):
		// fits to the left of the button and flips to bottom-aligned upward so it stays above bottom edge.
		const UiLayer::TooltipRect unitBtn{ 400, 600, 442, 642 };
		auto p = UiLayer::placeFloatingTooltip(240, 140, sw, sh, &unitBtn, 420, 620);
		check(near(p.x, 160) && near(p.y, 502), "floating unit button: left of button, bottom-aligned upward");

		// Left-edge widget (e.g. build queue / left sidebar): flips to right side of widget.
		const UiLayer::TooltipRect leftQueue{ 16, 600, 200, 630 };
		p = UiLayer::placeFloatingTooltip(240, 140, sw, sh, &leftQueue, 100, 615);
		check(near(p.x, 201) && near(p.y, 490), "floating left-edge widget flips to right side");

		// Right-edge widget (e.g. specialist icon): stays on left side and top-aligned when room below.
		const UiLayer::TooltipRect specialist{ 1180, 300, 1220, 340 };
		p = UiLayer::placeFloatingTooltip(240, 100, sw, sh, &specialist, 1200, 320);
		check(near(p.x, 940) && near(p.y, 300), "floating right-edge widget stays left and top-aligned");

		// Wide top bar (e.g. PopulationBar / ProductionBar): drops cleanly below bar near cursor.
		const UiLayer::TooltipRect foodBar{ 260, 75, 1020, 95 };
		p = UiLayer::placeFloatingTooltip(320, 120, sw, sh, &foodBar, 500, 85);
		check(near(p.x, 512) && near(p.y, 97), "floating wide bar places below bar near cursor");

		// Floating plot tooltip (target == nullptr): cursor + 18 in interior.
		p = UiLayer::placeFloatingTooltip(220, 80, sw, sh, nullptr, 600, 350);
		check(near(p.x, 618) && near(p.y, 368), "floating plot tooltip offsets from cursor in interior");

		// Floating plot tooltip near bottom-right flips left and above cursor.
		p = UiLayer::placeFloatingTooltip(220, 80, sw, sh, nullptr, 1180, 680);
		check(near(p.x, 950) && near(p.y, 590), "floating plot tooltip flips left and above near bottom-right");
	}

	if (!failures)
		std::puts("ui_tooltip_test: all passed");
	return failures ? 1 : 0;
}
