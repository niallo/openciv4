#include "render/UiLayer.h"
#include <cstdio>

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <numbers>

namespace oc4::render
{
	namespace
	{
		using Kind = MapWindow::UiItem::Kind;

		std::wstring widen(std::string_view s)
		{
			if (s.empty())
				return {};
			const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
			std::wstring w(size_t(n), L'\0');
			MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
			return w;
		}

		constexpr Color kPanel{ 0.05f, 0.06f, 0.09f }, kEdge{ 0.78f, 0.64f, 0.36f }, kText{ 0.93f, 0.93f, 0.9f }, kHot{ 1, 0.9f, 0.6f };

		// The built-in panel styles that draw nothing (PANEL_STYLE_EMPTY, PANEL_STYLE_EXTERNAL).
		bool emptyPanel(const std::string& style)
		{
			return style == "PANEL_STYLE_EMPTY" || style == "PANEL_STYLE_EXTERNAL" || style.find("Empty") != std::string::npos;
		}

		bool interactiveKind(Kind k)
		{
			return k == Kind::ImageButton || k == Kind::Button || k == Kind::CheckBox || k == Kind::Cell || k == Kind::Dropdown || k == Kind::EndTurnButton;
		}

		// Until the theme is read: a styled button without art shows the style's own word.
		std::wstring styleWord(const std::string& style)
		{
			// ButtonStyles: the city screen's plus and minus, the arrows; the others none.
			if (style.starts_with("BUTTON_STYLE_") || (!style.empty() && std::isdigit(static_cast<unsigned char>(style[0]))))
				return style.ends_with("PLUS") ? L"+" : style.ends_with("MINUS") ? L"-" : style.ends_with("LEFT") ? L"<" : style.ends_with("RIGHT") ? L">" : L"";
			std::string s = style;
			for (const char* cut : { "Button_", "_Style", "HUDAdvisor", "HUDGlobe", "HUDJump", "HUD", "City" })
				if (const size_t at = s.find(cut); at != std::string::npos)
					s.erase(at, std::strlen(cut));
			return s.empty() ? std::wstring() : std::wstring(1, wchar_t(std::toupper(static_cast<unsigned char>(s[0]))));
		}
	}

	UiLayer::TooltipPlacement UiLayer::placeTooltip(float w, float h, float sw, float sh,
		float helpX, float helpY, bool expandRight, bool expandDown,
		TooltipAlign align, const TooltipRect* target)
	{
		float x = expandRight ? helpX : helpX - w;
		float y = expandDown ? helpY : helpY - h;
		if (align != TooltipAlign::Default && target)
		{
			const float tx0 = std::min(target->x0, target->x1);
			const float tx1 = std::max(target->x0, target->x1);
			const float ty0 = std::min(target->y0, target->y1);
			const float ty1 = std::max(target->y0, target->y1);
			const float tw = tx1 - tx0;
			const float th = ty1 - ty0;
			switch (align)
			{
			case TooltipAlign::TopLeft:
				x = tx0 - w;
				y = ty0 - h;
				break;
			case TooltipAlign::TopInLeft:
				x = tx0;
				y = ty0 - h;
				break;
			case TooltipAlign::TopCenter:
				x = tx0 + (tw - w) * 0.5f;
				y = ty0 - h;
				break;
			case TooltipAlign::TopInRight:
				x = tx1 - w;
				y = ty0 - h;
				break;
			case TooltipAlign::TopRight:
				x = tx1;
				y = ty0 - h;
				break;
			case TooltipAlign::InTopRight:
				x = tx1;
				y = ty0;
				break;
			case TooltipAlign::CenterRight:
				x = tx1;
				y = ty0 + (th - h) * 0.5f;
				break;
			case TooltipAlign::InBottomRight:
				x = tx1;
				y = ty1 - h;
				break;
			case TooltipAlign::BottomRight:
				x = tx1;
				y = ty1;
				break;
			case TooltipAlign::BottomInRight:
				x = tx1 - w;
				y = ty1;
				break;
			case TooltipAlign::BottomCenter:
				x = tx0 + (tw - w) * 0.5f;
				y = ty1;
				break;
			case TooltipAlign::BottomInLeft:
				x = tx0;
				y = ty1;
				break;
			case TooltipAlign::BottomLeft:
				x = tx0 - w;
				y = ty1;
				break;
			case TooltipAlign::InBottomLeft:
				x = tx0 - w;
				y = ty1 - h;
				break;
			case TooltipAlign::CenterLeft:
				x = tx0 - w;
				y = ty0 + (th - h) * 0.5f;
				break;
			case TooltipAlign::InTopLeft:
				x = tx0 - w;
				y = ty0;
				break;
			case TooltipAlign::Default:
				break;
			}
		}
		return {
			std::clamp(x, 0.0f, std::max(sw - w, 0.0f)),
			std::clamp(y, 0.0f, std::max(sh - h, 0.0f)),
		};
	}

	UiLayer::TooltipPlacement UiLayer::placeFloatingTooltip(float w, float h, float sw, float sh,
		const TooltipRect* target, float mouseX, float mouseY)
	{
		float x = 0.0f, y = 0.0f;
		if (target)
		{
			const float tx0 = std::min(target->x0, target->x1);
			const float tx1 = std::max(target->x0, target->x1);
			const float ty0 = std::min(target->y0, target->y1);
			const float ty1 = std::max(target->y0, target->y1);
			const float leftSpace = tx0;
			const float rightSpace = sw - tx1;
			const float topSpace = ty0;
			const float bottomSpace = sh - ty1;

			// Retail CvCtrlToolTip (0x0061640f default align = 0x1, layout 0x007b1676):
			// place immediately left of the hovered widget, flipping right if there is more room there,
			// and top-aligned by default, flipping to bottom-aligned when overflowing the bottom edge.
			// For wide horizontal bars (e.g. city food/production bars) where neither side fits,
			// anchor below/above the bar near the cursor so the tooltip does not cover the bar.
			if (leftSpace < w && rightSpace < w && (tx1 - tx0) > sw * 0.35f)
			{
				x = mouseX >= 0.0f ? mouseX + 12.0f : tx0;
				if (x + w > sw)
					x = mouseX >= 0.0f ? mouseX - w - 8.0f : sw - w;
				y = bottomSpace >= h || bottomSpace >= topSpace ? ty1 + 2.0f : ty0 - h - 2.0f;
			}
			else
			{
				if (leftSpace < w && rightSpace > leftSpace)
					x = tx1 + 1.0f;
				else
					x = tx0 - w;

				if ((sh - ty0) < h && topSpace > bottomSpace)
					y = ty1 - h;
				else
					y = ty0;
			}
		}
		else
		{
			// Cursor-anchored floating tooltip (e.g. city-screen plot hover with bFloating=True).
			const float cx = mouseX >= 0.0f ? mouseX : sw * 0.5f;
			const float cy = mouseY >= 0.0f ? mouseY : sh * 0.5f;
			x = cx + 18.0f;
			if (x + w > sw)
				x = cx - w - 10.0f;
			y = cy + 18.0f;
			if (y + h > sh)
				y = cy - h - 10.0f;
		}
		return {
			std::clamp(x, 0.0f, std::max(sw - w, 0.0f)),
			std::clamp(y, 0.0f, std::max(sh - h, 0.0f)),
		};
	}

	UiLayer::EndTurnColorState UiLayer::endTurnStateFromText(std::string_view text, bool enabled)
	{
		if (!enabled)
			return EndTurnColorState::Disable;
		std::string lower;
		lower.reserve(text.size());
		for (const char ch : text)
			lower.push_back(char(std::tolower(static_cast<unsigned char>(ch))));
		if (lower.find("green") != std::string::npos)
			return EndTurnColorState::Green;
		if (lower.find("dark") != std::string::npos)
			return EndTurnColorState::DarkRed;
		if (lower.find("disable") != std::string::npos || lower.find("gray") != std::string::npos || lower.find("grey") != std::string::npos)
			return EndTurnColorState::Disable;
		return EndTurnColorState::Red;
	}

	Color UiLayer::endTurnDotColor(const Theme* theme, EndTurnColorState state, double clock)
	{
		std::string_view prop;
		Color fallback{};
		switch (state)
		{
		case EndTurnColorState::Green:
			prop = "SF_CtrlTheme_Civ4_Control_Color_EndTurnDot_Green";
			fallback = { 0.0f, 192.0f / 255.0f, 0.0f };
			break;
		case EndTurnColorState::Red:
			prop = "SF_CtrlTheme_Civ4_Control_Color_EndTurnDot_Red";
			fallback = { 192.0f / 255.0f, 0.0f, 0.0f };
			break;
		case EndTurnColorState::DarkRed:
			prop = "SF_CtrlTheme_Civ4_Control_Color_EndTurnDot_DarkRed";
			fallback = { 100.0f / 255.0f, 0.0f, 0.0f };
			break;
		case EndTurnColorState::Disable:
			prop = "SF_CtrlTheme_Civ4_Control_Color_EndTurnDot_Disable";
			fallback = { 128.0f / 255.0f, 128.0f / 255.0f, 128.0f / 255.0f };
			break;
		}
		Color c = fallback;
		if (theme && theme->loaded())
			theme->color(prop, c);
		if (state == EndTurnColorState::Green)
		{
			// Smoothly pulse the green end-turn dot, quantized to 16 steps for AddSigned cache stability.
			const float pulse = 0.75f + 0.25f * float(std::sin(clock * 5.0));
			const float q = std::round(pulse * 16.0f) / 16.0f;
			c = { c.r * q, c.g * q, c.b * q };
		}
		return c;
	}

	void UiLayer::set(std::vector<MapWindow::UiItem> items)
	{
		const int prevHover = m_hover;
		m_items = std::move(items);
		m_tooltipAligns.clear();
		m_links.clear();
		if (!m_fontsRead && m_theme.loaded())
		{
			m_fontsRead = true;
			for (int i = 0; i < 5; ++i)
				m_sizes[size_t(i)] = m_theme.font(i).size;
			m_tooltip = m_theme.skin("GFC_Control_StandardToolTip_Style", "GFC_CtrlTheme_Bitmap_Control_ToolTip_Skin_Inner_Default");
			m_endTurnDot = m_theme.skin("", "SF_CtrlTheme_Civ4_Control_Button_EndTurn_Skin");
			constexpr std::string_view combo = "GFC_Control_StandardComboBox_Style", button = "SF_CtrlTheme_Civ4_Control_ComboBox_Standard_PopupButton_Style";
			m_comboBox = { m_theme.skin(combo, "GFC_CtrlTheme_Bitmap_Control_ComboBox_Skin_ViewItem_Default"),
				m_theme.skin(combo, "GFC_CtrlTheme_Bitmap_Control_ComboBox_Skin_ViewItem_Rollover") };
			m_comboButton = { m_theme.skin(button, "GFC_CtrlTheme_Bitmap_Control_Button_Skin_Default"),
				m_theme.skin(button, "GFC_CtrlTheme_Bitmap_Control_Button_Skin_Rollover") };
			m_dropInner = m_theme.skin("SF_CtrlTheme_Civ4_Control_ComboBox_Standard_PopupBoxTable_Style", "GFC_CtrlTheme_Bitmap_Control_Table_Skin_Inner_Default");
			m_dropBorder = m_theme.skin("SF_CtrlTheme_Civ4_Control_ComboBox_Standard_PopupBoxTableBorder_Style",
				"GFC_CtrlTheme_Bitmap_Control_Border_Skin_Full_Default");
			m_dropSelect = m_theme.skin(combo, "GFC_CtrlTheme_Bitmap_Control_ComboBox_Skin_PopupItem_Select");
			// Retail Civ4Theme_ComboBox.thm ViewItem text/shadow use AltText / AltTextShadow on stone.
			const bool hasAlt = m_theme.color("SF_CtrlTheme_Civ4_Control_Color_AltText", m_comboText, &m_comboTextAlpha);
			const bool hasAltShadow = m_theme.color("SF_CtrlTheme_Civ4_Control_Color_AltTextShadow", m_comboShadow, &m_comboShadowAlpha);
			m_theme.color("SF_CtrlTheme_Civ4_Control_Color_AltTextDisable", m_comboTextDisable, &m_comboTextDisableAlpha);
			m_theme.color("SF_CtrlTheme_Civ4_Control_Color_AltTextShadowDisable", m_comboShadowDisable, &m_comboShadowDisableAlpha);
			m_comboColoured = hasAlt || hasAltShadow || !m_comboBox[0].empty();
			constexpr std::string_view scroll = "GFC_Control_StandardScroll_Style";
			m_shaft = { m_theme.skin(scroll, "GFC_CtrlTheme_Bitmap_Control_Scroll_Skin_VShaft_Default"),
				m_theme.skin(scroll, "GFC_CtrlTheme_Bitmap_Control_Scroll_Skin_HShaft_Default") };
			for (size_t d = 0; d < 2; ++d)
			{
				const std::string_view grip = d == 0 ? "SF_CtrlTheme_Civ4_Control_Scroll_VGripButton_Style" : "SF_CtrlTheme_Civ4_Control_Scroll_HGripButton_Style";
				m_grip[d] = { m_theme.skin(grip, "GFC_CtrlTheme_Bitmap_Control_Button_Skin_Default"),
					m_theme.skin(grip, "GFC_CtrlTheme_Bitmap_Control_Button_Skin_Rollover") };
			}
		}
		// (the screens are made again whenever something on them changes, often between a press
		// and its release: the item pressed is the same one in the new list, and what is under the
		// mouse is looked for again)
		if (m_pressed >= 0)
		{
			const Item was = std::move(m_pressedItem);
			m_pressed = -1;
			for (size_t i = 0; i < m_items.size(); ++i)
				if (const Item& it = m_items[i]; it.kind == was.kind && it.x0 == was.x0 && it.y0 == was.y0 && it.x1 == was.x1 && it.y1 == was.y1 &&
					it.texture == was.texture && it.style == was.style)
				{
					m_pressed = int(i);
					m_pressedItem = it;
					break;
				}
		}
		m_hover = m_mouseX >= 0 ? hit(m_mouseX, m_mouseY) : m_hover < int(m_items.size()) ? m_hover : -1;
		// (the keyboard's choice: the same item, or what is now nearest it)
		if (m_keyHover)
		{
			const NavRect was{ std::min(m_keyItem.x0, m_keyItem.x1), m_keyItem.y0, std::max(m_keyItem.x0, m_keyItem.x1), m_keyItem.y1 };
			int nearest = -1;
			float best = 0;
			for (const int i : reachable())
			{
				const Item& it = m_items[size_t(i)];
				const float dx = (it.x0 + it.x1) / 2 - was.cx(), dy = (it.y0 + it.y1) / 2 - was.cy(), d = dx * dx + dy * dy;
				if (nearest < 0 || d < best)
					nearest = i, best = d;
			}
			m_hover = nearest;
			m_keyHover = nearest >= 0;
			if (m_keyHover)
				m_keyItem = m_items[size_t(nearest)];
		}
		if (m_hover != prevHover || m_hover < 0)
			resetHoverTimer();
	}

	std::vector<int> UiLayer::reachable() const
	{
		std::vector<int> out;
		for (size_t i = 0; i < m_items.size(); ++i)
			if (const Item& it = m_items[i]; it.interactive && std::abs(it.x1 - it.x0) >= 1 && it.y1 - it.y0 >= 1 &&
				(m_keyWithin ? (it.x0 + it.x1) / 2 >= m_keyWithin->x0 && (it.x0 + it.x1) / 2 < m_keyWithin->x1 && (it.y0 + it.y1) / 2 >= m_keyWithin->y0 &&
						(it.y0 + it.y1) / 2 < m_keyWithin->y1 : !it.mainInterface) &&
				hit(int((it.x0 + it.x1) / 2), int((it.y0 + it.y1) / 2)) == int(i))
				out.push_back(int(i));
		return out;
	}

	bool UiLayer::moveChoice(NavDirection direction, bool wrap, const NavRect* within)
	{
		// (what was chosen stays the start if it is in the new place too)
		m_keyWithin = within ? std::optional(*within) : std::nullopt;
		const std::vector<int> items = reachable();
		std::vector<NavRect> rects;
		int from = -1;
		for (const int i : items)
		{
			const Item& it = m_items[size_t(i)];
			if (m_keyHover && i == m_hover)
				from = int(rects.size());
			rects.push_back({ std::min(it.x0, it.x1), it.y0, std::max(it.x0, it.x1), it.y1 });
		}
		const int next = wrap ? navWrap(rects, from, direction) : navNearest(rects, from, direction);
		if (next < 0)
			return false;
		const int prevHover = m_hover;
		m_hover = items[size_t(next)];
		if (m_hover != prevHover)
			resetHoverTimer();
		m_keyHover = true;
		m_keyItem = m_items[size_t(m_hover)];
		m_mouseX = m_mouseY = -1;
		return true;
	}

	int UiLayer::useKeyChoice()
	{
		const int used = m_hover;
		const Item chosen = m_items[size_t(used)];
		if (chosen.style == "__option")
		{
			const Item* box = nullptr;
			for (const Item& it : m_items)
				if (it.kind == Kind::Dropdown && it.style != "__option" && it.x0 == chosen.x0 && it.y0 < chosen.y0 && (!box || it.y0 > box->y0))
					box = &it;
			if (box)
				m_keyItem = *box;
		}
		return used;
	}

	std::pair<int, int> UiLayer::keyChoicePlace() const
	{
		if (!keyChoice())
			return { -1, -1 };
		const Item& it = m_items[size_t(m_hover)];
		return { int((it.x0 + it.x1) / 2), int((it.y0 + it.y1) / 2) };
	}

	bool UiLayer::inside(const Item& item, int x, int y) const
	{
		const float fx = float(x), fy = float(y);
		if (item.clipped && (fx < item.clip[0] || fx >= item.clip[2] || fy < item.clip[1] || fy >= item.clip[3]))
			return false;
		return fx >= std::min(item.x0, item.x1) && fx < std::max(item.x0, item.x1) && fy >= item.y0 && fy < item.y1;
	}

	int UiLayer::hit(int x, int y) const
	{
		for (size_t i = m_items.size(); i-- > 0;)
			if (const Item& it = m_items[i]; inside(it, x, y))
			{
				if (it.interactive)
					return int(i);
				if (it.blocks)
					return -1; // (a screen over the main interface: nothing under it is clicked)
			}
		return -1;
	}

	void UiLayer::registerLinks(int item, const std::vector<Overlay::LinkSpan>& spans)
	{
		const Item* owner = (item >= 0 && size_t(item) < m_items.size()) ? &m_items[size_t(item)] : nullptr;
		for (const Overlay::LinkSpan& span : spans)
		{
			if (span.target.empty())
				continue;
			float lx0 = span.x0, ly0 = span.y0, lx1 = span.x1, ly1 = span.y1;
			if (owner && owner->clipped)
			{
				lx0 = std::max(lx0, owner->clip[0]);
				ly0 = std::max(ly0, owner->clip[1]);
				lx1 = std::min(lx1, owner->clip[2]);
				ly1 = std::min(ly1, owner->clip[3]);
			}
			if (lx1 > lx0 && ly1 > ly0)
				m_links.push_back({ item, span.target, lx0, ly0, lx1, ly1 });
		}
	}

	const UiLayer::LinkHit* UiLayer::linkHitAt(int x, int y) const
	{
		const float fx = float(x), fy = float(y);
		for (size_t i = m_links.size(); i-- > 0;)
		{
			const LinkHit& lh = m_links[i];
			if (fx < lh.x0 || fx >= lh.x1 || fy < lh.y0 || fy >= lh.y1)
				continue;
			bool blocked = false;
			if (lh.item >= 0)
				for (size_t j = size_t(lh.item) + 1; j < m_items.size(); ++j)
					if (m_items[j].blocks && inside(m_items[j], x, y))
					{
						blocked = true;
						break;
					}
			if (!blocked)
				return &lh;
		}
		return nullptr;
	}

	std::optional<std::string> UiLayer::linkAt(int x, int y) const
	{
		if (const LinkHit* lh = linkHitAt(x, y))
			return lh->target;
		return std::nullopt;
	}

	bool UiLayer::onMainMinimap(int x, int y) const
	{
		for (size_t i = m_items.size(); i-- > 0;)
			if (const Item& it = m_items[i]; inside(it, x, y))
			{
				if (it.kind == Kind::Minimap)
					return it.style != "__screenmap";
				if (it.interactive || it.blocks)
					return false;
			}
		return false;
	}

	bool UiLayer::solid(int x, int y) const
	{
		if (linkHitAt(x, y))
			return true;
		for (const Item& it : m_items)
		{
			if (!inside(it, x, y))
				continue;
			if (it.blocks)
				return true; // (a screen over the map)
			switch (it.kind)
			{
			case Kind::Panel:
				if (it.style.starts_with('@'))
				{
					if (const Theme::Skin* s = namedSkin(it.style))
					{
						if (Theme::hitTestable(*s))
							return true;
					}
					else if (!emptyPanel(it.style))
						return true;
				}
				else if (const Theme::Panel* p = themedPanel(it))
				{
					if (Theme::hitTestable(p->inner) || Theme::hitTestable(p->border))
						return true;
				}
				else if (!emptyPanel(it.style))
					return true;
				break;
			case Kind::Label:
			case Kind::Text:
			case Kind::EndTurnText:
			case Kind::Line:
			case Kind::Separator:
				if (it.interactive)
					return true;
				break;
			default:
				return true;
			}
		}
		return false;
	}

	void UiLayer::hover(int x, int y)
	{
		m_mouseX = x;
		m_mouseY = y;
		const int next = hit(x, y);
		if (next != m_hover)
			resetHoverTimer();
		m_hover = next;
		m_keyHover = false;
	}

	float UiLayer::fontSize(int font) const
	{
		// (as the game draws its labels: the game's and the small font the theme's size 2, the
		// title and the menus' 3)
		return m_sizes[font == 1 || font == 2 ? 2 : 3];
	}

	void UiLayer::drawPlotHelp(Overlay& o, const std::wstring& text)
	{
		if (m_helpFloating)
		{
			const float sw = o.screenWidth(), sh = o.screenHeight();
			const float naturalW = o.richWidth(text, m_sizes[2], false) + 24.0f;
			const float w = std::clamp(naturalW, std::min(140.0f, m_helpWidth), m_helpWidth);
			const float h = o.richHeight(text, w - 20.0f, m_sizes[2], false) + 10.0f;
			const TooltipPlacement pos = placeFloatingTooltip(w, h, sw, sh, nullptr, float(m_mouseX), float(m_mouseY));
			if (!m_tooltip.empty())
				Theme::draw(o, m_tooltip, pos.x, pos.y, pos.x + w, pos.y + h);
			else
			{
				o.rect(pos.x, pos.y, pos.x + w, pos.y + h, kPanel, 0.93f, 5);
				o.frame(pos.x, pos.y, pos.x + w, pos.y + h, kEdge, 0.6f, 5, 1);
			}
			o.richBlock(text, pos.x + 10.0f, pos.y + 5.0f, w - 20.0f, m_sizes[2], false, kText);
			return;
		}
		const float w = m_helpWidth, h = o.richHeight(text, w - 10, m_sizes[2], false);
		const float x = std::clamp(m_helpRight ? m_helpX : m_helpX - w, 0.0f, std::max(o.screenWidth() - w, 0.0f)) + 5;
		const float y = std::clamp(m_helpDown ? m_helpY : m_helpY - h - 4, 0.0f, std::max(o.screenHeight() - h, 0.0f));
		o.richBlock(text, x, y, w - 10, m_sizes[2], false, kText);
	}

	const Theme::Panel* UiLayer::themedPanel(const Item& it) const
	{
		return m_theme.loaded() && !it.style.empty() ? m_theme.panel(it.style) : nullptr;
	}

	const Theme::Skin* UiLayer::namedSkin(const std::string& style) const
	{
		if (!m_theme.loaded() || !style.starts_with('@'))
			return nullptr;
		auto at = m_namedSkins.find(style);
		if (at == m_namedSkins.end())
		{
			const size_t bar = style.find('|');
			at = m_namedSkins.emplace(style, bar == std::string::npos ? Theme::Skin{} :
				m_theme.skin(std::string_view(style).substr(1, bar - 1), std::string_view(style).substr(bar + 1))).first;
		}
		return &at->second;
	}

	bool UiLayer::themedButton(Overlay& o, const Item& it, int index, bool hot, bool toggled)
	{
		const Theme::Button* b = m_theme.loaded() && !it.style.empty() ? m_theme.button(it.style) : nullptr;
		if (!b)
			return false;
		using S = Theme::State;
		const bool pressed = hot && index == m_pressed;
		const S state = !it.enabled ? (toggled ? S::ToggleDisable : S::Disable)
			: pressed ? (toggled ? S::TogglePress : S::Press)
			: hot ? (toggled ? S::ToggleRollover : S::Rollover)
			: (toggled ? S::Toggle : S::Default);
		const S base = toggled ? S::Toggle : S::Default;
		// (a state the style leaves out looks as its plain one)
		const Theme::Skin& skin = !b->skin[size_t(state)].empty() ? b->skin[size_t(state)] : !b->skin[size_t(base)].empty() ? b->skin[size_t(base)] : b->skin[0];
		Theme::draw(o, skin, it.x0, it.y0, it.x1, it.y1, it.alpha);
		const Theme::Bitmap& image = b->image[size_t(state)] ? b->image[size_t(state)] : b->image[size_t(base)] ? b->image[size_t(base)] : b->image[0];
		if (image)
		{
			// At its size in the middle, smaller if the button is.
			const float w = it.x1 - it.x0, h = it.y1 - it.y0;
			const float scale = std::min({ 1.0f, w / std::max(image.width(), 1.0f), h / std::max(image.height(), 1.0f) });
			const float iw = image.width() * scale, ih = image.height() * scale;
			const float ix = std::round(it.x0 + (w - iw) / 2), iy = std::round(it.y0 + (h - ih) / 2);
			Theme::draw(o, image, ix, iy, ix + iw, iy + ih, it.alpha);
		}
		if (const Theme::Skin& mark = !b->mark[size_t(state)].empty() ? b->mark[size_t(state)] : b->mark[size_t(base)]; !mark.empty())
			Theme::draw(o, mark, it.x0, it.y0, it.x1, it.y1, it.alpha);
		return true;
	}

	void UiLayer::press(int x, int y, bool right)
	{
		m_pressed = hit(x, y);
		m_pressedRight = right;
		if (m_pressed >= 0)
			m_pressedItem = m_items[size_t(m_pressed)];
		if (const LinkHit* lh = linkHitAt(x, y))
		{
			m_pressedLink = lh->target;
			m_pressedLinkItem = lh->item;
		}
		else
		{
			m_pressedLink.clear();
			m_pressedLinkItem = -1;
		}
	}

	std::optional<MapWindow::UiClick> UiLayer::release(int x, int y, bool shift, bool ctrl, bool alt)
	{
		const int pressed = std::exchange(m_pressed, -1);
		const std::string pressedLink = std::exchange(m_pressedLink, {});
		const int pressedLinkItem = std::exchange(m_pressedLinkItem, -1);
		if (!pressedLink.empty())
			if (const LinkHit* lh = linkHitAt(x, y); lh && lh->target == pressedLink)
				return MapWindow::UiClick{ pressedLinkItem, m_pressedRight, shift, ctrl, alt, pressedLink };
		if (pressed < 0 && hit(x, y) < 0)
			return MapWindow::UiClick{ -1, m_pressedRight, shift, ctrl, alt }; // (on no widget: an open list closes)
		if (pressed < 0 || hit(x, y) != pressed || !m_items[size_t(pressed)].enabled)
			return std::nullopt;
		return MapWindow::UiClick{ pressed, m_pressedRight, shift, ctrl, alt };
	}

	void UiLayer::setHelp(const std::string& text, float x, float y, float width, bool expandRight, bool expandDown, TooltipAlign align, bool floating)
	{
		m_help = widen(text);
		m_helpX = x;
		m_helpY = y;
		m_helpWidth = std::max(200.0f, width);
		m_helpRight = expandRight;
		m_helpDown = expandDown;
		m_helpAlign = align;
		m_helpFloating = floating;
		if (m_help.empty())
			resetHoverTimer();
	}

	void UiLayer::setHelpArea(float x, float y, float width, bool expandRight, bool expandDown, bool floating)
	{
		m_helpX = x;
		m_helpY = y;
		m_helpWidth = std::max(200.0f, width);
		m_helpRight = expandRight;
		m_helpDown = expandDown;
		m_helpFloating = floating;
	}

	void UiLayer::updateTooltipTimer(double clock)
	{
		if (m_hover < 0 || m_help.empty())
		{
			resetHoverTimer();
			return;
		}
		if (m_hoverTimerItem != m_hover || m_hoverSince < 0.0)
		{
			m_hoverTimerItem = m_hover;
			m_hoverSince = clock;
		}
		else if (clock < m_hoverSince)
		{
			m_hoverSince = clock;
		}
	}

	bool UiLayer::tooltipVisible(double clock) const
	{
		if (m_hover < 0 || m_help.empty())
			return false;
		if (m_tooltipDelay <= 0.0)
			return true;
		if (m_hoverTimerItem != m_hover || m_hoverSince < 0.0)
			return false;
		return (clock - m_hoverSince) >= m_tooltipDelay;
	}

	void UiLayer::setToolTipAlignment(int item, TooltipAlign align)
	{
		if (item < 0)
			return;
		if (align == TooltipAlign::Default)
			m_tooltipAligns.erase(item);
		else
			m_tooltipAligns[item] = align;
	}

	UiLayer::TooltipAlign UiLayer::toolTipAlignment(int item) const
	{
		if (const auto it = m_tooltipAligns.find(item); it != m_tooltipAligns.end())
			return it->second;
		return TooltipAlign::Default;
	}

	void UiLayer::draw(Overlay& o, const std::function<void(float, float, float, float, bool)>& minimap, double clock,
		const std::function<bool(const Item&)>& leaderhead)
	{
		m_links.clear();
		Color linkRollover{ 1.0f, 211.0f / 255.0f, 126.0f / 255.0f };
		if (m_theme.loaded())
			m_theme.color("SF_CtrlTheme_Civ4_Control_Color_Link_Rollover", linkRollover);
		const float sw = o.screenWidth(), sh = o.screenHeight();
		const Item* map = nullptr;
		for (const Item& it : m_items)
			if (it.kind == Kind::Minimap)
				map = &it;
		for (size_t i = 0; i < m_items.size(); ++i)
		{
			Item& it = m_items[i];
			const bool hot = int(i) == m_hover && it.enabled;
			const float x0 = it.x0, y0 = it.y0, x1 = it.x1, y1 = it.y1, w = x1 - x0, h = y1 - y0;
			const float alpha = it.alpha * (it.enabled ? 1.0f : 0.45f);
			if (it.clipped)
				o.clip(it.clip[0], it.clip[1], it.clip[2], it.clip[3]);
			const auto icon = [&](const std::string& art, float ix0, float iy0, float ix1, float iy1, float a) {
				if (const ButtonArt::Icon* ic = m_art.icon(art))
				{
					o.image(ic->key, ic->bgra, ic->width, ic->height, 1, ix0, iy0, ix1, iy1, a);
					return true;
				}
				return false;
			};
			// (a text's box is on the side of its anchor that its justification says)
			const auto recordLinks = [&](const std::vector<Overlay::LinkSpan>& spans) {
				if (spans.empty())
					return;
				registerLinks(int(i), spans);
				if (m_mouseX >= 0 && m_mouseY >= 0)
				{
					const float mx = float(m_mouseX), my = float(m_mouseY);
					for (const Overlay::LinkSpan& sp : spans)
						if (mx >= sp.x0 && mx < sp.x1 && my >= sp.y0 && my < sp.y1)
							o.line(sp.x0, sp.y1 - 1.5f, sp.x1, sp.y1 - 1.5f, linkRollover, alpha, 1.0f);
				}
			};
			const auto label = [&](float y, float size, bool bold, Color c) {
				const std::wstring text = widen(it.text);
				std::vector<Overlay::LinkSpan> spans;
				if (it.flags & 4)
					o.richText(text, (x0 + x1) / 2, y, size, bold, c, alpha, Overlay::Align::Center, true, &spans);
				else if (it.flags & 2)
					o.richText(text, x1, y, size, bold, c, alpha, Overlay::Align::Right, true, &spans);
				else
					o.richText(text, x0, y, size, bold, c, alpha, Overlay::Align::Left, true, &spans);
				recordLinks(spans);
			};
			switch (it.kind)
			{
			case Kind::Panel:
				if (w <= 0 || h <= 0)
					break;
				if (it.style == "__droplist")
				{
					// An open pull down's list: the theme's, or a dark box with a rim.
					if (!m_dropInner.empty() || !m_dropBorder.empty())
					{
						Theme::draw(o, m_dropInner, x0, y0, x1, y1);
						Theme::draw(o, m_dropBorder, x0, y0, x1, y1);
					}
					else
					{
						o.rect(x0, y0, x1, y1, { 0.08f, 0.1f, 0.15f }, 0.95f, 2);
						o.frame(x0, y0, x1, y1, kEdge, 0.8f, 2, 1);
					}
					break;
				}
				if (it.style.starts_with('@'))
				{
					// (a skin of the theme by its style and property, "@style|property": the engine's own
					// controls the scripts do not draw, as the WorldBuilder's tool window and its tabs)
					if (const Theme::Skin* s = namedSkin(it.style))
						Theme::draw(o, *s, x0, y0, x1, y1, it.alpha);
				}
				else if (const Theme::Panel* p = themedPanel(it))
				{
					const Color* panelTint = it.hasColor ? &it.color : nullptr;
					Theme::draw(o, p->inner, x0, y0, x1, y1, it.alpha, panelTint);
					Theme::draw(o, p->border, x0, y0, x1, y1, it.alpha, panelTint);
				}
				else if (!emptyPanel(it.style))
				{
					// (one over much of the screen is a frame around the map, as the city screen's top: only its edge)
					if (w * h < 0.3f * sw * sh)
						o.rect(x0, y0, x1, y1, it.hasColor ? it.color : kPanel, 0.8f * alpha, 4);
					o.frame(x0, y0, x1, y1, kEdge, 0.45f * alpha, 4, 1);
				}
				if (!it.text.empty())
					o.richText(widen(it.text), x0 + 8, y0 + 3, m_sizes[2], true, kText, alpha);
				break;
			case Kind::Image:
			case Kind::Graphic:
				icon(it.texture, x0, y0, x1, y1, alpha);
				break;
			case Kind::ImageButton:
				if (icon(it.texture, x0, y0, x1, y1, alpha))
				{
					if (hot)
						o.frame(x0, y0, x1, y1, kHot, 1, 3, 2);
				}
				else if (!themedButton(o, it, int(i), hot, it.state) && w > 0)
				{
					o.rect(x0, y0, x1, y1, kPanel, 0.85f * alpha, 4);
					o.frame(x0, y0, x1, y1, hot ? kHot : kEdge, 0.8f * alpha, 4, 1);
					o.text(styleWord(it.style), (x0 + x1) / 2, y0 + h / 2 - 8, 13, kText, alpha, true, Overlay::Align::Center);
				}
				break;
			case Kind::Button:
			case Kind::Dropdown:
			case Kind::Edit:
			{
				const bool themed = it.kind == Kind::Button && themedButton(o, it, int(i), hot, it.state);
				// (a pull down in the theme's look: its box, and its button at the right)
				const bool combo = it.kind == Kind::Dropdown && !m_comboBox[0].empty() && w > 30;
				const float comboBtnW = combo ? std::min(25.0f, w / 3) : 0.0f;
				if (combo)
				{
					Theme::draw(o, m_comboBox[hot && !m_comboBox[1].empty() ? 1 : 0], x0, y0, x1 - comboBtnW, y1, alpha);
					Theme::draw(o, m_comboButton[hot && !m_comboButton[1].empty() ? 1 : 0], x1 - comboBtnW, y0, x1, y1, alpha);
				}
				else if (!themed)
				{
					// (a disabled edit box greyed: its box and text fainter)
					const float dim = it.kind == Kind::Edit && !it.enabled ? 0.45f : 1.0f;
					o.rect(x0, y0, x1, y1, hot ? Color{ 0.22f, 0.27f, 0.36f } : Color{ 0.12f, 0.14f, 0.2f }, 0.9f * alpha * dim, 4);
					o.frame(x0, y0, x1, y1, hot ? kHot : kEdge, 0.8f * alpha * dim, 4, 1);
				}
				float tx = x0 + 6;
				if (!it.texture.empty() && icon(it.texture, x0 + 2, y0 + 2, x0 + h - 2, y1 - 2, alpha))
					tx = x0 + h + 2;
				const std::wstring text = widen(it.text);
				const float size = m_sizes[2], ty = y0 + (h - o.richHeight(text, 4096, size, false)) / 2;
				// (a themed button's or dropdown's label in its colours: dark on stone, light shadow)
				const Theme::Button* look = themed && m_theme.loaded() ? m_theme.button(it.style) : nullptr;
				const size_t st = !it.enabled ? 3 : hot ? 1 : 0;
				Color colour = it.interactive && hot && !look && !combo ? kHot : kText;
				float a = it.kind == Kind::Edit && !it.enabled ? 0.45f * alpha : alpha;
				if (look && look->coloured)
				{
					colour = look->text[st];
					a = look->textAlpha[st] * alpha;
					o.setShadow(look->shadow[st], look->shadowAlpha[st]);
				}
				else if (combo && m_comboColoured)
				{
					colour = it.enabled ? m_comboText : m_comboTextDisable;
					a = (it.enabled ? m_comboTextAlpha : m_comboTextDisableAlpha) * alpha;
					o.setShadow(it.enabled ? m_comboShadow : m_comboShadowDisable,
						it.enabled ? m_comboShadowAlpha : m_comboShadowDisableAlpha);
				}
				if (combo)
					o.clip(x0 + 4, y0, x1 - comboBtnW - 3, y1);
				if (it.kind == Kind::Button && it.texture.empty())
					o.richText(text, (x0 + x1) / 2, ty, size, false, colour, a, Overlay::Align::Center);
				else
					o.richText(text, tx, ty, size, false, colour, a);
				if (combo)
					o.unclip();
				o.resetShadow();
				if (it.kind == Kind::Dropdown && !combo)
					o.text(L"\x25BE", x1 - 14, y0 + h / 2 - 9, 13, kText, alpha);
				if (!themed && w > 0 && it.text.empty() && it.texture.empty())
					o.text(styleWord(it.style), (x0 + x1) / 2, y0 + h / 2 - 8, 12, kText, alpha, true, Overlay::Align::Center);
				break;
			}
			case Kind::CheckBox:
				if (icon(it.texture, x0, y0, x1, y1, alpha))
				{
					if (it.state && !it.texture2.empty())
						icon(it.texture2, x0, y0, x1, y1, alpha);
				}
				else if (themedButton(o, it, int(i), hot, it.state))
					break; // (its toggled look says it is on)
				else
				{
					o.rect(x0, y0, x1, y1, it.state ? Color{ 0.35f, 0.3f, 0.15f } : kPanel, 0.85f * alpha, 4);
					o.frame(x0, y0, x1, y1, kEdge, 0.8f * alpha, 4, 1);
					o.text(styleWord(it.style), (x0 + x1) / 2, y0 + h / 2 - 8, 12, kText, alpha, true, Overlay::Align::Center);
				}
				if (it.state)
					o.frame(x0, y0, x1, y1, kHot, 0.9f, 3, 2);
				else if (hot)
					o.frame(x0, y0, x1, y1, kHot, 0.7f, 3, 1.5f);
				break;
			case Kind::Label:
			case Kind::Text:
				// (a text, CyGInterfaceScreen.setText, is in the theme's normal font, size 3, whatever
				// font it names; a label in the one it names)
				label(y0, it.kind == Kind::Text ? m_sizes[3] : fontSize(it.font), fontBold(it.font), it.interactive && hot ? kHot : kText);
				break;
			case Kind::EndTurnText:
				if (!it.text.empty())
					o.richText(widen(it.text), sw / 2, y0 + 6, m_sizes[3], false, { 0.85f, 0.85f, 0.8f }, 0.6f + 0.4f * float(std::sin(clock * 3)), Overlay::Align::Center);
				break;
			case Kind::Multiline:
			{
				std::vector<Overlay::LinkSpan> spans;
				o.richBlock(widen(it.text), x0, y0, std::max(20.0f, w), fontSize(it.font), fontBold(it.font), kText, alpha, &spans);
				recordLinks(spans);
				break;
			}
			case Kind::Bar:
			{
				// A stacked bar's part: the theme's track under the first, each part's fill (the theme's,
				// in the part's colour) over its share.
				const float fx0 = x0 + w * std::clamp(it.barStart, 0.0f, 1.0f), fx1 = x0 + w * std::clamp(it.barStart + it.barPercent, 0.0f, 1.0f);
				const Color colour = it.hasColor ? it.color : Color{ 0.5f, 0.5f, 0.5f };
				if (const Theme::Progress* p = m_theme.loaded() ? m_theme.progress(it.style) : nullptr)
				{
					if (it.barStart <= 0)
					{
						Theme::draw(o, p->outer, x0, y0, x1, y1);
						Theme::draw(o, p->track, x0, y0, x1, y1);
					}
					if (it.barPercent > 0 && p->fill.image && fx1 > fx0)
					{
						Theme::Layer fill = p->fill;
						fill.image = m_theme.modulate(fill.image, colour, it.alpha);
						o.clip(fx0, y0, fx1, y1);
						Theme::draw(o, Theme::Skin{ fill }, x0, y0, x1, y1);
						o.unclip();
					}
					if (it.barLast)
						Theme::draw(o, p->rim, x0, y0, x1, y1); // (the rim and its gloss over all the parts)
					break;
				}
				if (it.barStart <= 0)
					o.rect(x0, y0, x1, y1, { 0, 0, 0 }, 0.55f * alpha, 2);
				if (it.barPercent > 0)
					o.rect(fx0, y0, fx1, y1, colour, it.alpha, 1);
				break;
			}
			case Kind::Header:
				o.rect(x0, y0, x1, y1, { 0.1f, 0.11f, 0.15f }, 0.9f, 0);
				o.richText(widen(it.text), (it.flags & 2) ? x1 - 4 : x0 + 4, y0 + 2, m_sizes[1], true, { 1, 0.9f, 0.65f }, 1,
					(it.flags & 2) ? Overlay::Align::Right : Overlay::Align::Left);
				break;
			case Kind::Cell:
			{
				if (it.style == "__option")
				{
					// An item of an open pull down's list: the theme's band under the mouse (the
					// chosen one's text gold).
					if (hot)
					{
						if (!m_dropSelect.empty())
							Theme::draw(o, m_dropSelect, x0 + 2, y0, x1 - 2, y1);
						else
							o.rect(x0 + 2, y0, x1 - 2, y1, { 0.25f, 0.3f, 0.42f }, 0.7f, 0);
					}
					const std::wstring text = widen(it.text);
					o.richText(text, x0 + 8, y0 + (h - o.richHeight(text, 4096, m_sizes[2], false)) / 2, m_sizes[2], false, it.state ? kHot : kText, alpha);
					break;
				}
				if (it.state || hot)
					o.rect(x0, y0, x1, y1, { 0.25f, 0.3f, 0.42f }, it.state ? 0.7f : 0.4f, 0);
				float tx = x0 + 4;
				if (!it.texture.empty() && icon(it.texture, x0 + 2, y0 + 1, x0 + h - 1, y1 - 1, alpha))
					tx = x0 + h + 2;
				const bool right = (it.flags & 2) != 0, centre = (it.flags & 4) != 0;
				const std::wstring text = widen(it.text);
				std::vector<Overlay::LinkSpan> spans;
				o.richText(text, right ? x1 - 4 : centre ? (x0 + x1) / 2 : tx, y0 + (h - o.richHeight(text, 4096, m_sizes[2], false)) / 2, m_sizes[2], false,
					kText, alpha, right ? Overlay::Align::Right : centre ? Overlay::Align::Center : Overlay::Align::Left, true, &spans);
				recordLinks(spans);
				break;
			}
			case Kind::Line:
				o.line(x0, y0, x1, y1, it.hasColor ? it.color : kEdge, it.alpha, 2);
				break;
			case Kind::Separator:
				o.line(x0, y0 + h / 2, x1, y0 + h / 2, kEdge, 0.5f);
				break;
			case Kind::Slider:
				o.rect(x0, y0 + h / 2 - 2, x1, y0 + h / 2 + 2, kEdge, 0.6f, 2);
				break;
			case Kind::Minimap:
				if (minimap)
					minimap(x0, y0, x1, y1, it.style == "__screenmap");
				break;
			case Kind::Movie:
				if (leaderhead)
					leaderhead(it);
				break;
			case Kind::Leaderhead:
			case Kind::Model:
				if (!leaderhead || !leaderhead(it))
				{
					// (its button, as large as fits, in the middle)
					const float s = std::min({ w, h, 192.0f }), cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
					icon(it.leaderButton, cx - s / 2, cy - s / 2, cx + s / 2, cy + s / 2, alpha);
				}
				break;
			case Kind::Scrollbar:
			{
				// A scroll bar on the edge of what scrolls: its shaft, and its grip as long as the part
				// shown and where it is (the theme's look, or a dark track with a light grip).
				const bool down = h >= w;
				const size_t d = down ? 0 : 1;
				const float length = down ? h : w, grip = std::max(20.0f, length * std::clamp(it.barPercent, 0.0f, 1.0f));
				const float at = std::clamp(it.barStart, 0.0f, 1.0f) * length, from = std::min(at, length - grip);
				const float gx0 = down ? x0 : x0 + from, gy0 = down ? y0 + from : y0, gx1 = down ? x1 : gx0 + grip, gy1 = down ? gy0 + grip : y1;
				if (!m_shaft[d].empty())
					Theme::draw(o, m_shaft[d], x0, y0, x1, y1);
				else
					o.rect(x0, y0, x1, y1, { 0.05f, 0.06f, 0.09f }, 0.6f, 3);
				if (!m_grip[d][0].empty())
					Theme::draw(o, m_grip[d][hot && !m_grip[d][1].empty() ? 1 : 0], gx0, gy0, gx1, gy1);
				else
					o.rect(gx0 + 2, gy0 + 2, gx1 - 2, gy1 - 2, hot ? kHot : kEdge, 0.8f, 3);
				break;
			}
			case Kind::Flag:
			{
				// A player's flag, as the original's by the minimap (68 by 250, most below the
				// screen): its era's flag model waving, drawn by the window; where it cannot be, a
				// banner from a crossbar on its pole, in the player's colour with the
				// civilization's flag picture over it.
				if (leaderhead && leaderhead(it))
					break;
				const float s = w / 68.0f, px = x0 + w / 2;
				const Color wood{ 0.33f, 0.2f, 0.1f }, brass{ 0.76f, 0.64f, 0.4f }, shade{ 0, 0, 0 };
				o.rect(px - 1.5f * s, y0 + 14 * s, px + 1.5f * s, y1, wood, alpha, 0);
				o.rect(x0 + 3 * s, y0 + 29 * s, x1 - 3 * s, y0 + 33 * s, wood, alpha, 1);
				o.rect(px - 7 * s, y0 + 27.5f * s, px + 7 * s, y0 + 34.5f * s, brass, alpha, 3);
				const float bx0 = x0 + 6 * s, bx1 = x1 - 5 * s, by0 = y0 + 33 * s, by1 = y0 + 110 * s;
				o.rect(bx0, by0, bx1, by1, it.hasColor ? it.color : Color{ 0.5f, 0.5f, 0.5f }, alpha, 0);
				icon(it.texture, bx0, by0, bx1, by1, alpha);
				// (its folds: shade at its edges)
				o.rect(bx0, by0, bx0 + 2 * s, by1, shade, 0.3f * alpha, 0);
				o.rect(bx1 - 2 * s, by0, bx1, by1, shade, 0.3f * alpha, 0);
				o.rect(bx0, by1 - 2 * s, bx1, by1, shade, 0.2f * alpha, 0);
				if (hot)
					o.frame(bx0, by0, bx1, by1, kHot, 0.8f, 0, 1.5f);
				break;
			}
			case Kind::EndTurnButton:
			{
				// Retail CvEndTurnButtonCtrl: draw Button_HUDEndTurn_Style (HUD_EndTurn_btn.tga)
				// untinted as the base bezel, then composite SF_CtrlTheme_Civ4_Control_Button_EndTurn_Skin
				// (HUD_EndTurn.tga) with AddSigned modulation in the theme's EndTurnDot_* color.
				const float cx = w > 0 ? (x0 + x1) / 2 : map ? map->x0 - 22 : sw - 240, cy = h > 0 ? (y0 + y1) / 2 : map ? map->y0 + 18 : sh - 140;
				const float r = w > 0 ? std::min(w, h) / 2 - 1 : 15;
				const EndTurnColorState dotState = endTurnStateFromText(it.text, it.enabled);
				const Color colour = endTurnDotColor(m_theme.loaded() ? &m_theme : nullptr, dotState, clock);
				const std::string_view btnStyle = it.style.empty() ? std::string_view("Button_HUDEndTurn_Style") : std::string_view(it.style);
				const Theme::Button* frame = m_theme.loaded() ? m_theme.button(btnStyle) : nullptr;
				bool drewBezel = false;
				if (frame)
				{
					using S = Theme::State;
					const bool pressed = hot && int(i) == m_pressed;
					const S st = !it.enabled ? S::Disable : pressed ? S::Press : hot ? S::Rollover : S::Default;
					const Theme::Skin& baseSkin = !frame->skin[size_t(st)].empty() ? frame->skin[size_t(st)] : frame->skin[0];
					if (!baseSkin.empty())
					{
						Theme::draw(o, baseSkin, cx - r, cy - r, cx + r, cy + r, it.alpha);
						drewBezel = true;
					}
				}
				if (drewBezel && !m_endTurnDot.empty())
				{
					Theme::Skin dot = m_endTurnDot;
					for (Theme::Layer& l : dot)
						l.image = m_theme.addSigned(l.image, colour);
					Theme::draw(o, dot, cx - r, cy - r, cx + r, cy + r, it.alpha);
				}
				else if (drewBezel)
				{
					o.circle(cx, cy, r * 0.62f, colour, it.alpha);
				}
				else
				{
					o.circle(cx, cy, r + 2, { 0.05f, 0.05f, 0.05f }, 0.9f);
					o.circle(cx, cy, r, colour, 1);
					o.ellipse(cx, cy, r, r, hot ? kHot : kEdge, 1, hot ? 2.0f : 1.2f);
				}
				break;
			}
			}
			if (it.clipped)
				o.unclip();
		}
		// The help for what is under the mouse, in the help area (growing up from it unless it
		// expands down).
		// (what the keyboard chose: the mouse's highlight alone is too faint to follow)
		if (keyChoice())
		{
			const Item& it = m_items[size_t(m_hover)];
			const float x0 = std::min(it.x0, it.x1), x1 = std::max(it.x0, it.x1);
			o.frame(x0 - 2, it.y0 - 2, x1 + 2, it.y1 + 2, kHot, 1, 3, 2);
		}
		updateTooltipTimer(clock);
		if (tooltipVisible(clock))
		{
			const TooltipAlign activeAlign = m_helpAlign != TooltipAlign::Default
				? m_helpAlign
				: (m_hover >= 0 ? toolTipAlignment(m_hover) : TooltipAlign::Default);
			std::optional<TooltipRect> target;
			if ((activeAlign != TooltipAlign::Default || m_helpFloating) && m_hover >= 0 && size_t(m_hover) < m_items.size())
			{
				const Item& hoveredItem = m_items[size_t(m_hover)];
				target = TooltipRect{ hoveredItem.x0, hoveredItem.y0, hoveredItem.x1, hoveredItem.y1 };
			}
			// A help taller than the room it grows into gets wider, then is kept on the screen.
			const float room = (target || m_helpFloating)
				? std::max(sh, 100.0f)
				: std::max(m_helpDown ? sh - m_helpY : m_helpY, 100.0f);
			const float widest = (target || m_helpFloating)
				? std::max(sw, m_helpWidth)
				: std::max(m_helpRight ? sw - m_helpX : m_helpX, m_helpWidth);
			float w = m_helpWidth;
			if (m_helpFloating || activeAlign != TooltipAlign::Default)
			{
				const float naturalW = o.richWidth(m_help, m_sizes[2], false) + 24.0f;
				w = std::clamp(naturalW, std::min(140.0f, m_helpWidth), m_helpWidth);
			}
			float h = o.richHeight(m_help, w - 20, m_sizes[2], false) + 10;
			while (h > room && w < widest)
			{
				w = std::min(w * 1.5f, widest);
				h = o.richHeight(m_help, w - 20, m_sizes[2], false) + 10;
			}
			const TooltipPlacement pos = (activeAlign != TooltipAlign::Default && target)
				? placeTooltip(w, h, sw, sh, m_helpX, m_helpY, m_helpRight, m_helpDown, activeAlign, &*target)
				: (m_helpFloating
					? placeFloatingTooltip(w, h, sw, sh, target ? &*target : nullptr, float(m_mouseX), float(m_mouseY))
					: placeTooltip(w, h, sw, sh, m_helpX, m_helpY, m_helpRight, m_helpDown, TooltipAlign::Default, nullptr));
			// (in the theme's tooltip)
			if (!m_tooltip.empty())
				Theme::draw(o, m_tooltip, pos.x, pos.y, pos.x + w, pos.y + h);
			else
			{
				o.rect(pos.x, pos.y, pos.x + w, pos.y + h, kPanel, 0.93f, 5);
				o.frame(pos.x, pos.y, pos.x + w, pos.y + h, kEdge, 0.6f, 5, 1);
			}
			o.richBlock(m_help, pos.x + 10, pos.y + 5, w - 20, m_sizes[2], false, kText);
		}
	}
}
