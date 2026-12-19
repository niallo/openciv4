#pragma once

// The game's Python screens over the map: draws the items the host gives (panels, pictures,
// buttons, texts, bars, tables, the minimap's place), finds what is under the mouse and
// turns presses on interactive items into clicks for the host. Panels and buttons look as
// the game's theme has their styles; one it does not know has a plain look of its own.

#include "render/ButtonArt.h"
#include "render/KeyNav.h"
#include "render/MapWindow.h"
#include "render/Overlay.h"
#include "render/Theme.h"

#include <array>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace oc4::render
{
	class UiLayer
	{
	public:
		// Tooltip positioning anchor modes matching Civ4's ToolTipAlignTypes (0..15),
		// plus Default (-1) for the screen's help area.
		enum class TooltipAlign : int
		{
			Default = -1,
			TopLeft = 0,        // TOOLTIP_TOP_LEFT
			TopInLeft = 1,      // TOOLTIP_TOP_INLEFT
			TopCenter = 2,      // TOOLTIP_TOP_CENTER
			TopInRight = 3,     // TOOLTIP_TOP_INRIGHT
			TopRight = 4,       // TOOLTIP_TOP_RIGHT
			InTopRight = 5,     // TOOLTIP_INTOP_RIGHT
			CenterRight = 6,    // TOOLTIP_CENTER_RIGHT
			InBottomRight = 7,  // TOOLTIP_INBOTTOM_RIGHT
			BottomRight = 8,    // TOOLTIP_BOTTOM_RIGHT
			BottomInRight = 9,  // TOOLTIP_BOTTOM_INRIGHT
			BottomCenter = 10,  // TOOLTIP_BOTTOM_CENTER
			BottomInLeft = 11,  // TOOLTIP_BOTTOM_INLEFT
			BottomLeft = 12,    // TOOLTIP_BOTTOM_LEFT
			InBottomLeft = 13,  // TOOLTIP_INBOTTOM_LEFT
			CenterLeft = 14,    // TOOLTIP_CENTER_LEFT
			InTopLeft = 15,     // TOOLTIP_INTOP_LEFT
		};

		struct TooltipRect
		{
			float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
		};

		struct TooltipPlacement
		{
			float x = 0, y = 0;
		};

		// Retail CvEndTurnButtonCtrl dot color states matching Civ4Theme_Common.thm
		// EndTurnDot_{Green,Red,DarkRed,Disable}.
		enum class EndTurnColorState : uint8_t
		{
			Green,
			Red,
			DarkRed,
			Disable,
		};

		static EndTurnColorState endTurnStateFromText(std::string_view text, bool enabled = true);
		static Color endTurnDotColor(const Theme* theme, EndTurnColorState state, double clock = 0.0);

		static constexpr double kDefaultTooltipDelay = 0.25; // 250 ms

		static TooltipAlign tooltipAlignFromInt(int align)
		{
			return align >= 0 && align <= 15 ? static_cast<TooltipAlign>(align) : TooltipAlign::Default;
		}

		// Places a tooltip of size (w, h) inside a viewport (sw, sh), anchored either relative to
		// `target` according to `align` or to the help area (helpX, helpY, expandRight, expandDown),
		// and clamps both x to [0, max(sw - w, 0)] and y to [0, max(sh - h, 0)].
		static TooltipPlacement placeTooltip(float w, float h, float sw, float sh,
			float helpX, float helpY, bool expandRight, bool expandDown,
			TooltipAlign align = TooltipAlign::Default,
			const TooltipRect* target = nullptr);

		// Places a floating tooltip (retail CvCtrlToolTip::getToolTipPosition 0x00616750 + 0x007b1676):
		// when `target` is present, positions adjacent to the hovered widget (left by default, flipping
		// right/bottom-aligned when overflowing the viewport, or below/above wide bars near cursor);
		// when `target` is null (e.g. city-screen plot hover), floats near (mouseX, mouseY) with edge flip.
		static TooltipPlacement placeFloatingTooltip(float w, float h, float sw, float sh,
			const TooltipRect* target, float mouseX, float mouseY);

		UiLayer(ButtonArt& art, Theme& theme) : m_art(art), m_theme(theme) {}

		void set(std::vector<MapWindow::UiItem> items);
		bool active() const { return !m_items.empty(); }
		const std::vector<MapWindow::UiItem>& items() const { return m_items; }

		// The interactive item under the mouse, -1 none.
		int hit(int x, int y) const;
		// The GTML <link=...> target under the mouse, if any (populated during draw).
		std::optional<std::string> linkAt(int x, int y) const;
		// Registers hit-testable <link=...> spans for an item (used by draw and tests).
		void registerLinks(int item, const std::vector<Overlay::LinkSpan>& spans);
		// Whether the mouse is on something of the screens (a click there is theirs, not the map's).
		bool solid(int x, int y) const;
		// Whether the main interface's minimap is what the mouse is on (no button nor screen over it).
		bool onMainMinimap(int x, int y) const;
		void hover(int x, int y);
		int hovered() const { return m_hover; }
		void hoverItem(int item) // (as if the mouse were on it)
		{
			const int next = item >= 0 && size_t(item) < m_items.size() ? item : -1;
			if (next != m_hover)
				resetHoverTimer();
			m_hover = next;
			m_mouseX = m_mouseY = -1;
		}
		// The keyboard's choice, where the mouse is not: the nearest thing that can be used that
		// way (round the far side with `wrap`); false if there is nothing. Moving the mouse ends it.
		// (`within`: only among what has its middle there, the main interface's widgets too: the
		// gamepad's walk along the unit's action buttons)
		bool moveChoice(NavDirection direction, bool wrap, const NavRect* within = nullptr);
		bool keyChoice() const { return m_keyHover && m_hover >= 0; }
		void clearKeyChoice() { m_keyHover = false; }
		// What it chose, about to be used: an open pull down's item hands the choice back to its box.
		int useKeyChoice();
		// The middle of what the keyboard has chosen.
		std::pair<int, int> keyChoicePlace() const;
		// A press and its release on the same item make a click.
		void press(int x, int y, bool right);
		std::optional<MapWindow::UiClick> release(int x, int y, bool shift, bool ctrl, bool alt);

		void setHelp(const std::string& text, float x, float y, float width, bool expandRight, bool expandDown,
			TooltipAlign align = TooltipAlign::Default, bool floating = false);
		void setHelpArea(float x, float y, float width, bool expandRight, bool expandDown, bool floating = false);
		// Configurable hover delay in seconds before a hovered widget's tooltip appears (default 250ms).
		void setTooltipDelay(double seconds) { m_tooltipDelay = seconds > 0.0 ? seconds : 0.0; }
		double tooltipDelay() const { return m_tooltipDelay; }
		void updateTooltipTimer(double clock);
		bool tooltipVisible(double clock) const;
		// Per-widget tooltip alignment (ToolTipAlignTypes) relative to the hovered widget's bounds.
		void setToolTipAlignment(int item, TooltipAlign align);
		void setToolTipAlignment(int item, int toolTipAlignType) { setToolTipAlignment(item, tooltipAlignFromInt(toolTipAlignType)); }
		TooltipAlign toolTipAlignment(int item) const;
		void clearToolTipAlignments() { m_tooltipAligns.clear(); }
		// The size of a widget's font (FontTypes) as the screens draw it.
		float textSize(int font) const { return fontSize(font); }
		// The plot's help where the screens show theirs, over the map without a box (the game's look).
		void drawPlotHelp(Overlay& overlay, const std::wstring& text);
		// minimap(x0, y0, x1, y1, screen) draws the map's minimap there (screen: a screen's own, the
		// military advisor's); leaderhead(item) a leader's head
		// (false: it has none, its button shows).
		void draw(Overlay& overlay, const std::function<void(float, float, float, float, bool)>& minimap, double clock,
			const std::function<bool(const MapWindow::UiItem&)>& leaderhead = {});

	private:
		using Item = MapWindow::UiItem;
		bool inside(const Item& item, int x, int y) const;
		// What can be reached now: nothing clipped away or covered by a screen on top.
		std::vector<int> reachable() const;
		// The theme's look for the item's style, in its state (toggled: a checkbox that is on);
		// false if the theme has no such button.
		bool themedButton(Overlay& o, const Item& it, int index, bool hot, bool toggled);
		const Theme::Panel* themedPanel(const Item& it) const;
		const Theme::Skin* namedSkin(const std::string& style) const;

		// A widget's FontTypes (TITLE, GAME, SMALL, MENU, MENU_HIGHLIGHT) as the theme's sizes.
		float fontSize(int font) const;
		static bool fontBold(int font) { return font == 0 || font == 4; }
		void resetHoverTimer()
		{
			m_hoverSince = -1.0;
			m_hoverTimerItem = -1;
		}

		ButtonArt& m_art;
		Theme& m_theme;
		mutable std::map<std::string, Theme::Skin, std::less<>> m_namedSkins; // panels styled "@style|property": that skin of the theme
		bool m_fontsRead = false;
		Theme::Skin m_tooltip; // the theme's (the help's box)
		Theme::Skin m_endTurnDot; // SF_CtrlTheme_Civ4_Control_Button_EndTurn_Skin (HUD_EndTurn.tga)
		// The theme's pull down (GFC_Control_StandardComboBox_Style): its box and its button, plain
		// and under the mouse; its open list's box, frame and chosen item; ViewItem AltText colours.
		std::array<Theme::Skin, 2> m_comboBox, m_comboButton;
		Theme::Skin m_dropInner, m_dropBorder, m_dropSelect;
		bool m_comboColoured = false;
		Color m_comboText{ 64.0f / 255.0f, 40.0f / 255.0f, 38.0f / 255.0f };
		float m_comboTextAlpha = 1.0f;
		Color m_comboShadow{ 1.0f, 227.0f / 255.0f, 200.0f / 255.0f };
		float m_comboShadowAlpha = 128.0f / 255.0f;
		Color m_comboTextDisable{ 43.0f / 255.0f, 40.0f / 255.0f, 17.0f / 255.0f };
		float m_comboTextDisableAlpha = 1.0f;
		Color m_comboShadowDisable{ 182.0f / 255.0f, 171.0f / 255.0f, 151.0f / 255.0f };
		float m_comboShadowDisableAlpha = 128.0f / 255.0f;
		// The theme's scroll bars (GFC_Control_StandardScroll_Style): the shaft, up and down and
		// across, and the grip, plain and under the mouse.
		std::array<Theme::Skin, 2> m_shaft;
		std::array<std::array<Theme::Skin, 2>, 2> m_grip;
		std::array<float, 5> m_sizes{ 10, 12, 14, 16, 22 }; // the markup's <font=0..4> (the theme's)
		std::vector<Item> m_items;
		int m_hover = -1, m_pressed = -1;
		bool m_keyHover = false; // m_hover is the keyboard's
		std::optional<NavRect> m_keyWithin; // (the keys choose only in there, and from the main interface too)
		Item m_keyItem;          // (to find it again when the items are made again)
		Item m_pressedItem;          // (to find it again when the items are made again)
		struct LinkHit
		{
			int item = -1;
			std::string target;
			float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
		};
		const LinkHit* linkHitAt(int x, int y) const;
		std::vector<LinkHit> m_links;
		std::string m_pressedLink;
		int m_pressedLinkItem = -1;
		int m_mouseX = -1, m_mouseY = -1;
		bool m_pressedRight = false;
		std::wstring m_help;
		float m_helpX = 0, m_helpY = 0, m_helpWidth = 350;
		bool m_helpRight = true, m_helpDown = false, m_helpFloating = false;
		TooltipAlign m_helpAlign = TooltipAlign::Default;
		std::map<int, TooltipAlign> m_tooltipAligns;
		double m_tooltipDelay = kDefaultTooltipDelay;
		int m_hoverTimerItem = -1;
		double m_hoverSince = -1.0;
	};
}
