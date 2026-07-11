#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Paint/UiDrawList.h>

#include <cmath>

namespace zen::ui
{
	namespace
	{
		constexpr float kPi{ 3.14159265358979323846f };

		/** 角丸の弧の分割数(半径に応じて増やす)。 */
		int32_t ArcSegments(const float radius) noexcept
		{
			const int32_t segments{ static_cast<int32_t>(radius * 0.5f) };
			return segments < 3 ? 3 : (segments > 12 ? 12 : segments);
		}
	}

	void UiDrawList::Reset(const UiRect& fullRect)
	{
		_vertices.Reset();
		_indices.Reset();
		_commands.Reset();
		_clipStack.Reset();
		_currentClip = fullRect;
	}

	void UiDrawList::PushClipRect(const UiRect& rect)
	{
		_clipStack.Add(_currentClip);
		_currentClip = _currentClip.Intersect(rect);
	}

	void UiDrawList::PopClipRect()
	{
		ZEN_ASSERT(!_clipStack.IsEmpty());
		_currentClip = _clipStack[_clipStack.Num() - 1];
		_clipStack.SwapRemove(_clipStack.Num() - 1);
	}

	UiDrawCommand& UiDrawList::CurrentCommand(const uint32_t texture)
	{
		if (!_commands.IsEmpty())
		{
			UiDrawCommand& last{ _commands[_commands.Num() - 1] };
			if (last.texture == texture && last.clipRect == _currentClip)
			{
				return last;
			}
		}
		UiDrawCommand& command{ _commands.Emplace() };
		command.clipRect = _currentClip;
		command.texture = texture;
		command.indexOffset = static_cast<uint32_t>(_indices.Num());
		command.indexCount = 0;
		return command;
	}

	void UiDrawList::AddQuad(const uint32_t texture, const UiRect& rect, const UiRect& uvRect, const uint32_t color)
	{
		if (rect.IsEmpty() || !rect.Overlaps(_currentClip))
		{
			return;
		}
		UiDrawCommand& command{ CurrentCommand(texture) };

		const uint32_t base{ static_cast<uint32_t>(_vertices.Num()) };
		_vertices.Add(UiVertex{ Vector2f{ rect.Left(), rect.Top() }, Vector2f{ uvRect.Left(), uvRect.Top() }, color });
		_vertices.Add(UiVertex{ Vector2f{ rect.Right(), rect.Top() }, Vector2f{ uvRect.Right(), uvRect.Top() }, color });
		_vertices.Add(UiVertex{ Vector2f{ rect.Right(), rect.Bottom() }, Vector2f{ uvRect.Right(), uvRect.Bottom() }, color });
		_vertices.Add(UiVertex{ Vector2f{ rect.Left(), rect.Bottom() }, Vector2f{ uvRect.Left(), uvRect.Bottom() }, color });

		const uint32_t quadIndices[6]{ base, base + 1, base + 2, base, base + 2, base + 3 };
		for (const uint32_t index : quadIndices)
		{
			_indices.Add(index);
		}
		command.indexCount += 6;
	}

	void UiDrawList::AddRect(const UiRect& rect, const uint32_t color)
	{
		AddQuad(kUiTextureNone, rect, UiRect{}, color);
	}

	void UiDrawList::AddRoundedRect(const UiRect& rect, const float radius, const uint32_t color)
	{
		const float maxRadius{ (rect.Width() < rect.Height() ? rect.Width() : rect.Height()) * 0.5f };
		const float r{ radius > maxRadius ? maxRadius : radius };
		if (r <= 0.5f)
		{
			AddRect(rect, color);
			return;
		}
		if (rect.IsEmpty() || !rect.Overlaps(_currentClip))
		{
			return;
		}

		// 凸多角形(4隅の弧)を中心からのファンで三角形分割する。
		const int32_t segments{ ArcSegments(r) };
		const Vector2f corners[4]{
			Vector2f{ rect.Right() - r, rect.Top() + r },		// 右上(弧: -90°→0°)
			Vector2f{ rect.Right() - r, rect.Bottom() - r },	// 右下(0°→90°)
			Vector2f{ rect.Left() + r, rect.Bottom() - r },		// 左下(90°→180°)
			Vector2f{ rect.Left() + r, rect.Top() + r } };		// 左上(180°→270°)

		UiDrawCommand& command{ CurrentCommand(kUiTextureNone) };
		const uint32_t centerIndex{ static_cast<uint32_t>(_vertices.Num()) };
		_vertices.Add(UiVertex{ rect.Center(), Vector2f{}, color });

		uint32_t vertexCount{ 0 };
		for (int32_t corner{ 0 }; corner < 4; ++corner)
		{
			const float startAngle{ (-90.0f + 90.0f * static_cast<float>(corner)) * (kPi / 180.0f) };
			for (int32_t s{ 0 }; s <= segments; ++s)
			{
				const float angle{ startAngle + (90.0f * (kPi / 180.0f)) * (static_cast<float>(s) / static_cast<float>(segments)) };
				const Vector2f point{ corners[corner] + Vector2f{ std::cos(angle), std::sin(angle) } * r };
				_vertices.Add(UiVertex{ point, Vector2f{}, color });
				++vertexCount;
			}
		}
		for (uint32_t i{ 0 }; i < vertexCount; ++i)
		{
			_indices.Add(centerIndex);
			_indices.Add(centerIndex + 1 + i);
			_indices.Add(centerIndex + 1 + ((i + 1) % vertexCount));
			command.indexCount += 3;
		}
	}

	void UiDrawList::AddBorder(const UiRect& rect, const float thickness, const uint32_t color)
	{
		if (thickness <= 0.0f)
		{
			return;
		}
		// 上・下・左・右の4本(内側に厚み)。
		AddRect(UiRect{ rect.Left(), rect.Top(), rect.Width(), thickness }, color);
		AddRect(UiRect{ rect.Left(), rect.Bottom() - thickness, rect.Width(), thickness }, color);
		AddRect(UiRect{ rect.Left(), rect.Top() + thickness, thickness, rect.Height() - thickness * 2.0f }, color);
		AddRect(UiRect{ rect.Right() - thickness, rect.Top() + thickness, thickness, rect.Height() - thickness * 2.0f }, color);
	}

	void UiDrawList::AddImage(const UiRect& rect, const uint32_t texture, const UiRect& uvRect, const uint32_t tint)
	{
		AddQuad(texture, rect, uvRect, tint);
	}

	void UiDrawList::AddGlyphRun(
		const Span<const UiGlyphQuad> glyphs, const Vector2f origin, const uint32_t color, const uint32_t texture)
	{
		for (const UiGlyphQuad& glyph : glyphs)
		{
			AddQuad(texture, glyph.rect.Offset(origin), glyph.uv, color);
		}
	}
}
