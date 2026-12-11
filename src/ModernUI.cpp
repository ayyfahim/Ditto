#include "stdafx.h"
#include "ModernUI.h"
#include "Theme.h"
#include <algorithm>
#include <cmath>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "uxtheme.lib")

namespace
{
	constexpr DWORD MODERN_DWMWA_USE_IMMERSIVE_DARK_MODE = 20;
	constexpr DWORD MODERN_DWMWA_WINDOW_CORNER_PREFERENCE = 33;
	constexpr DWORD MODERN_DWMWA_BORDER_COLOR = 34;
	constexpr DWORD MODERN_DWMWA_SYSTEMBACKDROP_TYPE = 38;

	constexpr int MODERN_DWMWCP_DEFAULT = 0;
	constexpr int MODERN_DWMWCP_DONOTROUND = 1;
	constexpr int MODERN_DWMWCP_ROUND = 2;
	constexpr int MODERN_DWMWCP_ROUNDSMALL = 3;

	constexpr COLORREF MODERN_DWMWA_COLOR_DEFAULT = 0xFFFFFFFF;
	constexpr COLORREF MODERN_DWMWA_COLOR_NONE = 0xFFFFFFFE;

	constexpr int MODERN_DWMSBT_AUTO = 0;
	constexpr int MODERN_DWMSBT_NONE = 1;
	constexpr int MODERN_DWMSBT_MAINWINDOW = 2;      // Mica
	constexpr int MODERN_DWMSBT_TRANSIENTWINDOW = 3; // Acrylic
	constexpr int MODERN_DWMSBT_TABBEDWINDOW = 4;    // Mica Alt

	enum PreferredAppMode
	{
		PAM_Default = 0,
		PAM_AllowDark = 1,
		PAM_ForceDark = 2,
		PAM_ForceLight = 3,
		PAM_Max = 4
	};

	using FnSetPreferredAppMode = PreferredAppMode(WINAPI*)(PreferredAppMode appMode);
	using FnFlushMenuThemes = void(WINAPI*)();

	bool IsWindows11BuildOrGreater(DWORD minBuild)
	{
		using FnRtlGetVersion = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
		HMODULE hNtDll = ::GetModuleHandleW(L"ntdll.dll");
		if (hNtDll != NULL)
		{
			auto pRtlGetVersion = reinterpret_cast<FnRtlGetVersion>(::GetProcAddress(hNtDll, "RtlGetVersion"));
			if (pRtlGetVersion != nullptr)
			{
				RTL_OSVERSIONINFOW rovi = {};
				rovi.dwOSVersionInfoSize = sizeof(rovi);
				if (pRtlGetVersion(&rovi) == 0)
				{
					return rovi.dwMajorVersion > 10 || (rovi.dwMajorVersion == 10 && rovi.dwBuildNumber >= minBuild);
				}
			}
		}
		return false;
	}

	std::unique_ptr<Gdiplus::Font> CreateResolvedFont(const CString& fontName, float fontSizePx, bool bold)
	{
		const INT style = bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular;
		const float clampedPx = (std::max)(8.0f, fontSizePx);

		CString primaryName = fontName;
		primaryName.Trim();
		if (!primaryName.IsEmpty())
		{
			Gdiplus::FontFamily family(primaryName);
			if (family.IsAvailable())
			{
				auto font = std::make_unique<Gdiplus::Font>(&family, clampedPx, style, Gdiplus::UnitPixel);
				if (font->IsAvailable())
				{
					return font;
				}
			}
		}

		Gdiplus::FontFamily fallbackFamily(L"Segoe UI");
		if (fallbackFamily.IsAvailable())
		{
			auto font = std::make_unique<Gdiplus::Font>(&fallbackFamily, clampedPx, style, Gdiplus::UnitPixel);
			if (font->IsAvailable())
			{
				return font;
			}
		}

		return std::make_unique<Gdiplus::Font>(Gdiplus::FontFamily::GenericSansSerif(), clampedPx, style, Gdiplus::UnitPixel);
	}
}

ModernDIBBuffer::ModernDIBBuffer(HDC refDC, int width, int height)
	: m_memDC(NULL)
	, m_hBitmap(NULL)
	, m_hOldBitmap(NULL)
	, m_pBits(nullptr)
	, m_width(width)
	, m_height(height)
{
	if (width <= 0 || height <= 0 || refDC == NULL)
	{
		return;
	}

	BITMAPINFO bmi = {};
	bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	bmi.bmiHeader.biWidth = width;
	bmi.bmiHeader.biHeight = -height; // Top-down DIB matches Gdiplus::Bitmap row order
	bmi.bmiHeader.biPlanes = 1;
	bmi.bmiHeader.biBitCount = 32;
	bmi.bmiHeader.biCompression = BI_RGB;

	m_memDC = ::CreateCompatibleDC(refDC);
	if (m_memDC == NULL)
	{
		return;
	}

	m_hBitmap = ::CreateDIBSection(m_memDC, &bmi, DIB_RGB_COLORS, &m_pBits, NULL, 0);
	if (m_hBitmap == NULL || m_pBits == nullptr)
	{
		::DeleteDC(m_memDC);
		m_memDC = NULL;
		m_hBitmap = NULL;
		m_pBits = nullptr;
		return;
	}

	m_hOldBitmap = static_cast<HBITMAP>(::SelectObject(m_memDC, m_hBitmap));
}

ModernDIBBuffer::~ModernDIBBuffer()
{
	if (m_memDC != NULL)
	{
		if (m_hOldBitmap != NULL)
		{
			::SelectObject(m_memDC, m_hOldBitmap);
		}
		if (m_hBitmap != NULL)
		{
			::DeleteObject(m_hBitmap);
		}
		::DeleteDC(m_memDC);
	}
}

void ModernDIBBuffer::ClearPremultiplied(Gdiplus::Color color)
{
	if (!IsValid())
	{
		return;
	}

	const DWORD a = color.GetA();
	const DWORD r = (color.GetR() * a + 127) / 255;
	const DWORD g = (color.GetG() * a + 127) / 255;
	const DWORD b = (color.GetB() * a + 127) / 255;
	const DWORD packed = (a << 24) | (r << 16) | (g << 8) | b;

	DWORD* pixels = static_cast<DWORD*>(m_pBits);
	const size_t total = static_cast<size_t>(m_width) * static_cast<size_t>(m_height);
	std::fill_n(pixels, total, packed);
}

void ModernDIBBuffer::ForceOpaqueAlpha(const CRect* pRect)
{
	if (!IsValid())
	{
		return;
	}

	CRect rc(0, 0, m_width, m_height);
	if (pRect != nullptr)
	{
		rc.IntersectRect(rc, *pRect);
	}
	if (rc.IsRectEmpty())
	{
		return;
	}

	DWORD* pixels = static_cast<DWORD*>(m_pBits);
	for (int y = rc.top; y < rc.bottom; ++y)
	{
		DWORD* row = pixels + static_cast<size_t>(y) * static_cast<size_t>(m_width);
		for (int x = rc.left; x < rc.right; ++x)
		{
			row[x] |= 0xFF000000;
		}
	}
}

void ModernDIBBuffer::FixZeroAlphaPixels(const CRect& rcIn, BYTE alpha)
{
	if (!IsValid())
	{
		return;
	}

	CRect rc(0, 0, m_width, m_height);
	rc.IntersectRect(rc, rcIn);
	if (rc.IsRectEmpty())
	{
		return;
	}

	const DWORD alphaMask = static_cast<DWORD>(alpha) << 24;
	DWORD* pixels = static_cast<DWORD*>(m_pBits);
	for (int y = rc.top; y < rc.bottom; ++y)
	{
		DWORD* row = pixels + static_cast<size_t>(y) * static_cast<size_t>(m_width);
		for (int x = rc.left; x < rc.right; ++x)
		{
			if ((row[x] & 0xFF000000) == 0)
			{
				row[x] |= alphaMask;
			}
		}
	}
}

void ModernDIBBuffer::BlitTo(HDC targetDC, int dstX, int dstY) const
{
	if (!IsValid() || targetDC == NULL)
	{
		return;
	}

	::BitBlt(targetDC, dstX, dstY, m_width, m_height, m_memDC, 0, 0, SRCCOPY);
}

ModernGraphicsScope::ModernGraphicsScope(ModernDIBBuffer& buf)
{
	if (!buf.IsValid())
	{
		return;
	}

	m_bitmap = std::make_unique<Gdiplus::Bitmap>(
		buf.Width(),
		buf.Height(),
		buf.Width() * 4,
		PixelFormat32bppPARGB,
		static_cast<BYTE*>(buf.Bits()));

	if (m_bitmap != nullptr && m_bitmap->GetLastStatus() == Gdiplus::Ok)
	{
		m_graphics = std::make_unique<Gdiplus::Graphics>(m_bitmap.get());
		if (m_graphics != nullptr && m_graphics->GetLastStatus() == Gdiplus::Ok)
		{
			m_graphics->SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
			m_graphics->SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
			m_graphics->SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
			m_graphics->SetCompositingMode(Gdiplus::CompositingModeSourceOver);
		}
		else
		{
			m_graphics.reset();
		}
	}
}

ModernGraphicsScope::~ModernGraphicsScope()
{
	if (m_graphics != nullptr)
	{
		m_graphics->Flush(Gdiplus::FlushIntentionSync);
		m_graphics.reset();
	}
	m_bitmap.reset();
}

namespace ModernUI
{
	void ApplyAppDarkMenuMode(bool isDark)
	{
		HMODULE hUxTheme = ::GetModuleHandleW(L"uxtheme.dll");
		if (hUxTheme == NULL)
		{
			hUxTheme = ::LoadLibraryW(L"uxtheme.dll");
		}
		if (hUxTheme == NULL)
		{
			return;
		}

		auto pSetPreferredAppMode = reinterpret_cast<FnSetPreferredAppMode>(
			::GetProcAddress(hUxTheme, MAKEINTRESOURCEA(135)));
		if (pSetPreferredAppMode != nullptr)
		{
			pSetPreferredAppMode(isDark ? PAM_ForceDark : PAM_ForceLight);
		}

		auto pFlushMenuThemes = reinterpret_cast<FnFlushMenuThemes>(
			::GetProcAddress(hUxTheme, MAKEINTRESOURCEA(136)));
		if (pFlushMenuThemes != nullptr)
		{
			pFlushMenuThemes();
		}
	}

	void ApplyWindowThemeEffects(HWND hWnd, const CTheme& theme, bool forceOpaqueClient)
	{
		if (!::IsWindow(hWnd))
		{
			return;
		}

		if (theme.IsModernStyle())
		{
			BOOL darkMode = theme.IsDarkTheme() ? TRUE : FALSE;
			::DwmSetWindowAttribute(hWnd, MODERN_DWMWA_USE_IMMERSIVE_DARK_MODE, &darkMode, sizeof(darkMode));

			int cornerPref = (theme.CornerRadius() > 0) ? MODERN_DWMWCP_ROUND : MODERN_DWMWCP_DONOTROUND;
			::DwmSetWindowAttribute(hWnd, MODERN_DWMWA_WINDOW_CORNER_PREFERENCE, &cornerPref, sizeof(cornerPref));

			COLORREF borderColor = theme.Border();
			::DwmSetWindowAttribute(hWnd, MODERN_DWMWA_BORDER_COLOR, &borderColor, sizeof(borderColor));

			int backdrop = MODERN_DWMSBT_NONE;
			MARGINS margins = { 0, 0, 0, 1 };

			if (!forceOpaqueClient && theme.HasGlassBackdrop() && IsWindows11BuildOrGreater(22621))
			{
				switch (theme.GlassMode())
				{
				case ThemeGlassMode::Mica:
					backdrop = MODERN_DWMSBT_MAINWINDOW;
					break;
				case ThemeGlassMode::Acrylic:
					backdrop = MODERN_DWMSBT_TRANSIENTWINDOW;
					break;
				case ThemeGlassMode::MicaAlt:
					backdrop = MODERN_DWMSBT_TABBEDWINDOW;
					break;
				default:
					backdrop = MODERN_DWMSBT_NONE;
					break;
				}
				margins = { -1, -1, -1, -1 };
			}

			::DwmSetWindowAttribute(hWnd, MODERN_DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
			::DwmExtendFrameIntoClientArea(hWnd, &margins);
		}
		else
		{
			BOOL darkMode = FALSE;
			::DwmSetWindowAttribute(hWnd, MODERN_DWMWA_USE_IMMERSIVE_DARK_MODE, &darkMode, sizeof(darkMode));

			int cornerPref = MODERN_DWMWCP_DONOTROUND;
			::DwmSetWindowAttribute(hWnd, MODERN_DWMWA_WINDOW_CORNER_PREFERENCE, &cornerPref, sizeof(cornerPref));

			COLORREF borderColor = MODERN_DWMWA_COLOR_DEFAULT;
			::DwmSetWindowAttribute(hWnd, MODERN_DWMWA_BORDER_COLOR, &borderColor, sizeof(borderColor));

			int backdrop = MODERN_DWMSBT_NONE;
			::DwmSetWindowAttribute(hWnd, MODERN_DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));

			MARGINS margins = { 0, 0, 0, 0 };
			::DwmExtendFrameIntoClientArea(hWnd, &margins);
		}
	}

	Gdiplus::Color ToGdipColor(COLORREF c, BYTE alpha)
	{
		return Gdiplus::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
	}

	Gdiplus::RectF ToRectF(const CRect& rc)
	{
		return Gdiplus::RectF(
			static_cast<float>(rc.left),
			static_cast<float>(rc.top),
			static_cast<float>(rc.Width()),
			static_cast<float>(rc.Height()));
	}

	void AddRoundedRectPath(Gdiplus::GraphicsPath& path, const Gdiplus::RectF& rect, float radius)
	{
		if (rect.Width <= 0.0f || rect.Height <= 0.0f)
		{
			return;
		}

		const float maxRadius = (std::min)(rect.Width, rect.Height) * 0.5f;
		const float r = (std::min)(radius, maxRadius);

		if (r <= 0.5f)
		{
			path.AddRectangle(rect);
			return;
		}

		const float d = r * 2.0f;
		path.AddArc(rect.X, rect.Y, d, d, 180.0f, 90.0f);
		path.AddArc(rect.GetRight() - d, rect.Y, d, d, 270.0f, 90.0f);
		path.AddArc(rect.GetRight() - d, rect.GetBottom() - d, d, d, 0.0f, 90.0f);
		path.AddArc(rect.X, rect.GetBottom() - d, d, d, 90.0f, 90.0f);
		path.CloseFigure();
	}

	void FillRoundedRect(Gdiplus::Graphics& g, const Gdiplus::RectF& rect, float radius, Gdiplus::Color fill)
	{
		if (rect.Width <= 0.0f || rect.Height <= 0.0f)
		{
			return;
		}

		Gdiplus::GraphicsPath path;
		AddRoundedRectPath(path, rect, radius);
		Gdiplus::SolidBrush brush(fill);
		g.FillPath(&brush, &path);
	}

	void StrokeRoundedRect(Gdiplus::Graphics& g, const Gdiplus::RectF& rect, float radius, Gdiplus::Color stroke, float penWidth)
	{
		if (rect.Width <= 0.0f || rect.Height <= 0.0f)
		{
			return;
		}

		const float half = penWidth * 0.5f;
		Gdiplus::RectF inset(rect.X + half, rect.Y + half, (std::max)(0.0f, rect.Width - penWidth), (std::max)(0.0f, rect.Height - penWidth));
		Gdiplus::GraphicsPath path;
		AddRoundedRectPath(path, inset, (std::max)(0.0f, radius - half));
		Gdiplus::Pen pen(stroke, penWidth);
		pen.SetAlignment(Gdiplus::PenAlignmentCenter);
		g.DrawPath(&pen, &path);
	}

	void DrawGdipText(
		Gdiplus::Graphics& g,
		const CString& text,
		const Gdiplus::RectF& rect,
		const CString& fontName,
		float fontSizePx,
		bool bold,
		Gdiplus::Color color,
		Gdiplus::StringAlignment hAlign,
		Gdiplus::StringAlignment vAlign,
		bool singleLine,
		bool ellipsis,
		bool onGlass)
	{
		if (text.IsEmpty() || rect.Width <= 1.0f || rect.Height <= 1.0f)
		{
			return;
		}

		auto font = CreateResolvedFont(fontName, fontSizePx, bold);
		Gdiplus::StringFormat fmt(Gdiplus::StringFormatFlagsNoClip);
		fmt.SetAlignment(hAlign);
		fmt.SetLineAlignment(vAlign);
		if (singleLine)
		{
			fmt.SetFormatFlags(fmt.GetFormatFlags() | Gdiplus::StringFormatFlagsNoWrap);
		}
		if (ellipsis)
		{
			fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
		}

		const auto prevHint = g.GetTextRenderingHint();
		g.SetTextRenderingHint(onGlass
			? Gdiplus::TextRenderingHintAntiAliasGridFit
			: Gdiplus::TextRenderingHintClearTypeGridFit);

		Gdiplus::SolidBrush brush(color);
		g.DrawString(text, text.GetLength(), font.get(), rect, &fmt, &brush);
		g.SetTextRenderingHint(prevHint);
	}

	float MeasureGdipTextWidth(
		Gdiplus::Graphics& g,
		const CString& text,
		const CString& fontName,
		float fontSizePx,
		bool bold)
	{
		if (text.IsEmpty())
		{
			return 0.0f;
		}

		auto font = CreateResolvedFont(fontName, fontSizePx, bold);
		Gdiplus::StringFormat fmt(Gdiplus::StringFormat::GenericTypographic());
		fmt.SetFormatFlags(fmt.GetFormatFlags() | Gdiplus::StringFormatFlagsMeasureTrailingSpaces | Gdiplus::StringFormatFlagsNoWrap);

		Gdiplus::RectF layout(0.0f, 0.0f, 4096.0f, 512.0f);
		Gdiplus::RectF bounds;
		g.MeasureString(text, text.GetLength(), font.get(), layout, &fmt, &bounds);
		return bounds.Width;
	}

	void DrawTrafficLights(
		Gdiplus::Graphics& g,
		const CRect& rcClose,
		const CRect& rcMin,
		const CRect& rcPin,
		bool windowActive,
		bool groupHovered,
		int hoveredIndex,
		bool isPinned,
		bool isDark,
		float scale)
	{
		struct DotDef
		{
			CRect rect;
			Gdiplus::Color fill;
			Gdiplus::Color stroke;
			Gdiplus::Color glyph;
			int buttonId;
		};

		const DotDef dots[3] = {
			{ rcClose, Gdiplus::Color(255, 255, 95, 86),  Gdiplus::Color(255, 224, 68, 62),  Gdiplus::Color(220, 77, 0, 0),   1 },
			{ rcMin,   Gdiplus::Color(255, 255, 189, 46), Gdiplus::Color(255, 222, 161, 35), Gdiplus::Color(220, 105, 65, 0), 2 },
			{ rcPin,   Gdiplus::Color(255, 39, 201, 63),  Gdiplus::Color(255, 26, 171, 41),  Gdiplus::Color(220, 0, 75, 12),  3 }
		};

		const Gdiplus::Color inactiveFill = isDark
			? Gdiplus::Color(125, 120, 120, 128)
			: Gdiplus::Color(165, 190, 190, 196);
		const Gdiplus::Color inactiveStroke = isDark
			? Gdiplus::Color(150, 95, 95, 102)
			: Gdiplus::Color(180, 165, 165, 172);

		const float diameter = 12.0f * scale;

		for (int i = 0; i < 3; ++i)
		{
			const auto& dot = dots[i];
			if (dot.rect.IsRectEmpty())
			{
				continue;
			}

			const float cx = (dot.rect.left + dot.rect.right) * 0.5f;
			const float cy = (dot.rect.top + dot.rect.bottom) * 0.5f;
			const float x = cx - diameter * 0.5f;
			const float y = cy - diameter * 0.5f;

			const bool showColor = windowActive || groupHovered || (dot.buttonId == 3 && isPinned);
			const Gdiplus::Color fill = showColor ? dot.fill : inactiveFill;
			const Gdiplus::Color stroke = showColor ? dot.stroke : inactiveStroke;

			if (dot.buttonId == 3 && isPinned)
			{
				const float ringExpand = 2.2f * scale;
				Gdiplus::Pen pinRing(Gdiplus::Color(180, 39, 201, 63), 1.4f * scale);
				g.DrawEllipse(&pinRing, x - ringExpand, y - ringExpand, diameter + ringExpand * 2.0f, diameter + ringExpand * 2.0f);
			}

			Gdiplus::SolidBrush fillBrush(fill);
			g.FillEllipse(&fillBrush, x, y, diameter, diameter);

			Gdiplus::Pen strokePen(stroke, 0.75f * scale);
			g.DrawEllipse(&strokePen, x, y, diameter, diameter);

			if (groupHovered || hoveredIndex == dot.buttonId)
			{
				Gdiplus::Pen glyphPen(dot.glyph, (std::max)(1.1f, 1.3f * scale));
				glyphPen.SetStartCap(Gdiplus::LineCapRound);
				glyphPen.SetEndCap(Gdiplus::LineCapRound);

				const float r = 2.5f * scale;
				if (dot.buttonId == 1)
				{
					g.DrawLine(&glyphPen, cx - r, cy - r, cx + r, cy + r);
					g.DrawLine(&glyphPen, cx + r, cy - r, cx - r, cy + r);
				}
				else if (dot.buttonId == 2)
				{
					g.DrawLine(&glyphPen, cx - r - 0.3f * scale, cy, cx + r + 0.3f * scale, cy);
				}
				else
				{
					// Plus / Pin indicator inside green traffic light
					g.DrawLine(&glyphPen, cx - r, cy, cx + r, cy);
					g.DrawLine(&glyphPen, cx, cy - r, cx, cy + r);
				}
			}
		}
	}

	void DrawVectorIcon(Gdiplus::Graphics& g, ModernIcon icon, const Gdiplus::RectF& r, Gdiplus::Color color, float strokeWidth)
	{
		if (r.Width <= 1.0f || r.Height <= 1.0f)
		{
			return;
		}

		const float s = (std::min)(r.Width, r.Height);
		const float cx = r.X + r.Width * 0.5f;
		const float cy = r.Y + r.Height * 0.5f;

		Gdiplus::Pen pen(color, strokeWidth);
		pen.SetStartCap(Gdiplus::LineCapRound);
		pen.SetEndCap(Gdiplus::LineCapRound);
		pen.SetLineJoin(Gdiplus::LineJoinRound);

		switch (icon)
		{
		case ModernIcon::Search:
		{
			const float rad = s * 0.28f;
			const float ox = cx - s * 0.08f;
			const float oy = cy - s * 0.08f;
			g.DrawEllipse(&pen, ox - rad, oy - rad, rad * 2.0f, rad * 2.0f);
			g.DrawLine(&pen, ox + rad * 0.72f, oy + rad * 0.72f, cx + s * 0.34f, cy + s * 0.34f);
			break;
		}
		case ModernIcon::Clear:
		case ModernIcon::Close:
		{
			const float d = s * 0.26f;
			g.DrawLine(&pen, cx - d, cy - d, cx + d, cy + d);
			g.DrawLine(&pen, cx + d, cy - d, cx - d, cy + d);
			break;
		}
		case ModernIcon::Minimize:
		{
			const float d = s * 0.30f;
			g.DrawLine(&pen, cx - d, cy, cx + d, cy);
			break;
		}
		case ModernIcon::ChevronDown:
		{
			const float w = s * 0.28f;
			const float h = s * 0.16f;
			g.DrawLine(&pen, cx - w, cy - h * 0.5f, cx, cy + h);
			g.DrawLine(&pen, cx, cy + h, cx + w, cy - h * 0.5f);
			break;
		}
		case ModernIcon::Back:
		{
			const float w = s * 0.16f;
			const float h = s * 0.28f;
			g.DrawLine(&pen, cx + w * 0.6f, cy - h, cx - w * 0.6f, cy);
			g.DrawLine(&pen, cx - w * 0.6f, cy, cx + w * 0.6f, cy + h);
			break;
		}
		case ModernIcon::Menu:
		{
			Gdiplus::SolidBrush dotBrush(color);
			const float dr = (std::max)(1.3f, s * 0.075f);
			const float spacing = s * 0.26f;
			for (int i = -1; i <= 1; ++i)
			{
				const float dx = cx + i * spacing;
				g.FillEllipse(&dotBrush, dx - dr, cy - dr, dr * 2.0f, dr * 2.0f);
			}
			break;
		}
		case ModernIcon::Groups:
		{
			// Clean minimalist folder outline
			const float l = cx - s * 0.34f;
			const float t = cy - s * 0.26f;
			const float w = s * 0.68f;
			const float h = s * 0.52f;
			Gdiplus::PointF pts[6] = {
				Gdiplus::PointF(l, t + h * 0.16f),
				Gdiplus::PointF(l + w * 0.36f, t + h * 0.16f),
				Gdiplus::PointF(l + w * 0.48f, t + h * 0.30f),
				Gdiplus::PointF(l + w, t + h * 0.30f),
				Gdiplus::PointF(l + w, t + h),
				Gdiplus::PointF(l, t + h)
			};
			g.DrawPolygon(&pen, pts, 6);
			break;
		}
		case ModernIcon::Palette:
		{
			// Four-circle theme/swatch grid
			Gdiplus::SolidBrush b(color);
			const float rad = s * 0.12f;
			const float off = s * 0.17f;
			g.DrawEllipse(&pen, cx - off - rad, cy - off - rad, rad * 2.0f, rad * 2.0f);
			g.FillEllipse(&b, cx + off - rad, cy - off - rad, rad * 2.0f, rad * 2.0f);
			g.FillEllipse(&b, cx - off - rad, cy + off - rad, rad * 2.0f, rad * 2.0f);
			g.DrawEllipse(&pen, cx + off - rad, cy + off - rad, rad * 2.0f, rad * 2.0f);
			break;
		}
		case ModernIcon::Pin:
		{
			// Minimalist vertical pushpin
			const float topY = cy - s * 0.30f;
			const float midY = cy + s * 0.04f;
			g.DrawLine(&pen, cx - s * 0.16f, topY, cx + s * 0.16f, topY);
			g.DrawLine(&pen, cx - s * 0.11f, topY, cx - s * 0.15f, midY);
			g.DrawLine(&pen, cx + s * 0.11f, topY, cx + s * 0.15f, midY);
			g.DrawLine(&pen, cx - s * 0.24f, midY, cx + s * 0.24f, midY);
			g.DrawLine(&pen, cx, midY, cx, cy + s * 0.34f);
			break;
		}
		case ModernIcon::Star:
		{
			const float outerR = s * 0.34f;
			const float innerR = s * 0.15f;
			Gdiplus::PointF pts[10];
			for (int i = 0; i < 10; ++i)
			{
				const float angle = (-90.0f + i * 36.0f) * 3.14159265f / 180.0f;
				const float rad = (i % 2 == 0) ? outerR : innerR;
				pts[i] = Gdiplus::PointF(cx + cosf(angle) * rad, cy + sinf(angle) * rad);
			}
			g.DrawPolygon(&pen, pts, 10);
			break;
		}
		}
	}
}
