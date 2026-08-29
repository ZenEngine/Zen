#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Paint/UiDrawList.h>

#include <cmath>

namespace zen::ui
{
	namespace
	{
		[[nodiscard]] float Min4(const float a, const float b, const float c, const float d) noexcept
		{
			const float ab{ a < b ? a : b };
			const float cd{ c < d ? c : d };
			return ab < cd ? ab : cd;
		}

		[[nodiscard]] float Max4(const float a, const float b, const float c, const float d) noexcept
		{
			const float ab{ a > b ? a : b };
			const float cd{ c > d ? c : d };
			return ab > cd ? ab : cd;
		}
	}

	UiTransform2D UiTransform2D::FromPivot(
		const Vector2f pivot, const float radians, const Vector2f scale, const Vector2f offset) noexcept
	{
		const float cos{ std::cos(radians) };
		const float sin{ std::sin(radians) };
		UiTransform2D transform{};
		// R*S(pivot 中心) → 平行移動で pivot を戻し offset を足す。
		transform.m00 = cos * scale.GetX();
		transform.m01 = -sin * scale.GetY();
		transform.m10 = sin * scale.GetX();
		transform.m11 = cos * scale.GetY();
		transform.translation = pivot + offset - Vector2f{
			transform.m00 * pivot.GetX() + transform.m01 * pivot.GetY(),
			transform.m10 * pivot.GetX() + transform.m11 * pivot.GetY() };
		return transform;
	}

	UiTransform2D UiTransform2D::ComposedWith(const UiTransform2D& outer) const noexcept
	{
		UiTransform2D result{};
		result.m00 = outer.m00 * m00 + outer.m01 * m10;
		result.m01 = outer.m00 * m01 + outer.m01 * m11;
		result.m10 = outer.m10 * m00 + outer.m11 * m10;
		result.m11 = outer.m10 * m01 + outer.m11 * m11;
		result.translation = outer.Apply(translation);
		return result;
	}

	void UiDrawList::Reset(const UiRect& fullRect)
	{
		Reset(fullRect, UiTransform2D::Identity());
	}

	void UiDrawList::Reset(const UiRect& fullRect, const UiTransform2D& initialTransform)
	{
		_vertices.Reset();
		_indices.Reset();
		_commands.Reset();
		_shapes.Reset();
		_clipStack.Reset();
		_transformStack.Reset();
		_currentClip = fullRect;
		_currentTransform = initialTransform;
	}

	void UiDrawList::Append(const UiDrawList& other)
	{
		if (other._commands.IsEmpty())
		{
			return;
		}
		const uint32_t vertexBase{ static_cast<uint32_t>(_vertices.Num()) };
		const uint32_t indexBase{ static_cast<uint32_t>(_indices.Num()) };
		const uint32_t shapeBase{ static_cast<uint32_t>(_shapes.Num()) };

		_vertices.Reserve(_vertices.Num() + other._vertices.Num());
		for (const UiVertex& vertex : other._vertices)
		{
			UiVertex copy{ vertex };
			if (copy.shapeIndex != kUiShapeNone)
			{
				copy.shapeIndex += shapeBase;
			}
			_vertices.Add(copy);
		}
		_indices.Reserve(_indices.Num() + other._indices.Num());
		for (const uint32_t index : other._indices)
		{
			_indices.Add(index + vertexBase);
		}
		for (const UiShapeParams& shape : other._shapes)
		{
			_shapes.Add(shape);
		}
		for (std::size_t i{ 0 }; i < other._commands.Num(); ++i)
		{
			const UiDrawCommand& source{ other._commands[i] };
			if (i == 0 && !_commands.IsEmpty())
			{
				UiDrawCommand& last{ _commands[_commands.Num() - 1] };
				if (last.texture == source.texture && last.clipRect == source.clipRect
					&& last.indexOffset + last.indexCount == indexBase)
				{
					last.indexCount += source.indexCount;
					continue;
				}
			}
			UiDrawCommand copy{ source };
			copy.indexOffset += indexBase;
			_commands.Add(copy);
		}
	}

	void UiDrawList::PushClipRect(const UiRect& rect)
	{
		_clipStack.Add(_currentClip);
		// クリップはシザー(軸平行)なので、変換中は外接矩形で近似する。
		_currentClip = _currentClip.Intersect(
			_currentTransform.IsIdentity() ? rect : [&]
			{
				const Vector2f corners[4]{
					_currentTransform.Apply(Vector2f{ rect.Left(), rect.Top() }),
					_currentTransform.Apply(Vector2f{ rect.Right(), rect.Top() }),
					_currentTransform.Apply(Vector2f{ rect.Right(), rect.Bottom() }),
					_currentTransform.Apply(Vector2f{ rect.Left(), rect.Bottom() }) };
				const float left{ Min4(corners[0].GetX(), corners[1].GetX(), corners[2].GetX(), corners[3].GetX()) };
				const float top{ Min4(corners[0].GetY(), corners[1].GetY(), corners[2].GetY(), corners[3].GetY()) };
				const float right{ Max4(corners[0].GetX(), corners[1].GetX(), corners[2].GetX(), corners[3].GetX()) };
				const float bottom{ Max4(corners[0].GetY(), corners[1].GetY(), corners[2].GetY(), corners[3].GetY()) };
				return UiRect::FromMinMax(Vector2f{ left, top }, Vector2f{ right, bottom });
			}());
	}

	void UiDrawList::PopClipRect()
	{
		ZEN_ASSERT(!_clipStack.IsEmpty());
		_currentClip = _clipStack[_clipStack.Num() - 1];
		_clipStack.SwapRemove(_clipStack.Num() - 1);
	}

	void UiDrawList::PushTransform(const UiTransform2D& transform)
	{
		_transformStack.Add(_currentTransform);
		// 内側の変換を先に、外側(現在)を後に適用する。
		_currentTransform = transform.ComposedWith(_currentTransform);
	}

	void UiDrawList::PopTransform()
	{
		ZEN_ASSERT(!_transformStack.IsEmpty());
		_currentTransform = _transformStack[_transformStack.Num() - 1];
		_transformStack.SwapRemove(_transformStack.Num() - 1);
	}

	bool UiDrawList::IsCulled(const UiRect& rect) const noexcept
	{
		if (rect.IsEmpty())
		{
			return true;
		}
		if (_currentTransform.IsIdentity())
		{
			return !rect.Overlaps(_currentClip);
		}
		// 回転/スケール後の外接矩形で判定する(保守的=切りすぎない)。
		const Vector2f corners[4]{
			_currentTransform.Apply(Vector2f{ rect.Left(), rect.Top() }),
			_currentTransform.Apply(Vector2f{ rect.Right(), rect.Top() }),
			_currentTransform.Apply(Vector2f{ rect.Right(), rect.Bottom() }),
			_currentTransform.Apply(Vector2f{ rect.Left(), rect.Bottom() }) };
		const UiRect bounds{ UiRect::FromMinMax(
			Vector2f{
				Min4(corners[0].GetX(), corners[1].GetX(), corners[2].GetX(), corners[3].GetX()),
				Min4(corners[0].GetY(), corners[1].GetY(), corners[2].GetY(), corners[3].GetY()) },
			Vector2f{
				Max4(corners[0].GetX(), corners[1].GetX(), corners[2].GetX(), corners[3].GetX()),
				Max4(corners[0].GetY(), corners[1].GetY(), corners[2].GetY(), corners[3].GetY()) }) };
		return !bounds.Overlaps(_currentClip);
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

	void UiDrawList::AddQuad(
		const uint32_t texture, const UiRect& rect, const UiRect& uvRect,
		const uint32_t topLeft, const uint32_t topRight, const uint32_t bottomRight, const uint32_t bottomLeft,
		const uint32_t shapeIndex)
	{
		if (IsCulled(rect))
		{
			return;
		}
		UiDrawCommand& command{ CurrentCommand(texture) };

		// 頂点は記録時に変換する(GPU 側は素の座標だけを見る)。
		const UiTransform2D& transform{ _currentTransform };
		const uint32_t base{ static_cast<uint32_t>(_vertices.Num()) };
		_vertices.Add(UiVertex{ transform.Apply(Vector2f{ rect.Left(), rect.Top() }),
			Vector2f{ uvRect.Left(), uvRect.Top() }, topLeft, shapeIndex });
		_vertices.Add(UiVertex{ transform.Apply(Vector2f{ rect.Right(), rect.Top() }),
			Vector2f{ uvRect.Right(), uvRect.Top() }, topRight, shapeIndex });
		_vertices.Add(UiVertex{ transform.Apply(Vector2f{ rect.Right(), rect.Bottom() }),
			Vector2f{ uvRect.Right(), uvRect.Bottom() }, bottomRight, shapeIndex });
		_vertices.Add(UiVertex{ transform.Apply(Vector2f{ rect.Left(), rect.Bottom() }),
			Vector2f{ uvRect.Left(), uvRect.Bottom() }, bottomLeft, shapeIndex });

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

	void UiDrawList::AddGradientRect(const UiRect& rect, const UiGradient& gradient)
	{
		const uint32_t start{ gradient.startColor };
		const uint32_t end{ gradient.endColor };
		if (gradient.vertical)
		{
			AddQuad(kUiTextureNone, rect, UiRect{}, start, start, end, end);
		}
		else
		{
			AddQuad(kUiTextureNone, rect, UiRect{}, start, end, end, start);
		}
	}

	void UiDrawList::AddRoundedBox(
		const UiRect& rect, const UiCornerRadii& radii, const uint32_t fillColor, const UiBoxEffects& effects)
	{
		if (rect.IsEmpty())
		{
			return;
		}

		// 半径は辺の半分でクランプ(潰れた形状を作らない)。
		const float maxRadius{ (rect.Width() < rect.Height() ? rect.Width() : rect.Height()) * 0.5f };
		const auto clampRadius{ [maxRadius](const float r) noexcept
		{
			return r < 0.0f ? 0.0f : (r > maxRadius ? maxRadius : r);
		} };

		// クアッドは形状+装飾(シャドウ/グロー)を覆うぶんだけ広げる(距離場は外側まで評価される)。
		const float outset{ [&]
		{
			const float shadow{ effects.shadowSize > 0.0f
				? effects.shadowSize + std::abs(effects.shadowOffset.GetX()) + std::abs(effects.shadowOffset.GetY())
				: 0.0f };
			const float glow{ effects.glowSize > 0.0f ? effects.glowSize : 0.0f };
			const float largest{ shadow > glow ? shadow : glow };
			return largest + 1.0f;	// +1 = AA 用の余白
		}() };

		const Vector2f halfSize{ rect.Width() * 0.5f, rect.Height() * 0.5f };
		const Vector2f center{ rect.Center() };
		const UiRect quad{ UiRect::FromMinMax(
			center - halfSize - Vector2f{ outset, outset },
			center + halfSize + Vector2f{ outset, outset }) };

		if (IsCulled(quad))
		{
			return;	// 形状パラメータも積まない(AddQuad より前に判定する)
		}

		const uint32_t shapeIndex{ static_cast<uint32_t>(_shapes.Num()) };
		UiShapeParams& shape{ _shapes.Emplace() };
		shape.halfSize = halfSize;
		shape.cornerRadii[0] = clampRadius(radii.topLeft);
		shape.cornerRadii[1] = clampRadius(radii.topRight);
		shape.cornerRadii[2] = clampRadius(radii.bottomRight);
		shape.cornerRadii[3] = clampRadius(radii.bottomLeft);
		shape.borderThickness = effects.borderThickness;
		shape.borderColor = effects.borderColor;
		shape.shadowSize = effects.shadowSize;
		shape.shadowOffset = effects.shadowOffset;
		shape.shadowColor = effects.shadowColor;
		shape.glowSize = effects.glowSize;
		shape.glowColor = effects.glowColor;

		// uv には「形状ローカル座標」(中心原点・変換前)を入れる。PS が距離場を評価する空間。
		const float halfQuadWidth{ quad.Width() * 0.5f };
		const float halfQuadHeight{ quad.Height() * 0.5f };
		const UiRect localRect{ UiRect::FromMinMax(
			Vector2f{ -halfQuadWidth, -halfQuadHeight }, Vector2f{ halfQuadWidth, halfQuadHeight }) };

		AddQuad(kUiTextureNone, quad, localRect, fillColor, shapeIndex);
	}

	void UiDrawList::AddBorder(
		const UiRect& rect, const float thickness, const uint32_t color, const UiCornerRadii& radii)
	{
		if (thickness <= 0.0f)
		{
			return;
		}
		// 塗り無し + 枠線の角丸ボックス(SDF なので AA が効き、角丸にも追従する)。
		UiBoxEffects effects{};
		effects.borderThickness = thickness;
		effects.borderColor = color;
		AddRoundedBox(rect, radii, /*fillColor*/ 0x00000000u, effects);
	}

	void UiDrawList::AddLine(const Vector2f from, const Vector2f to, const float thickness, const uint32_t color)
	{
		if (thickness <= 0.0f)
		{
			return;
		}
		const Vector2f delta{ to - from };
		const float length{ std::sqrt(delta.GetX() * delta.GetX() + delta.GetY() * delta.GetY()) };
		if (length <= 0.0001f)
		{
			return;
		}
		// 線分に沿ったローカル矩形を、回転変換を積んで積む(任意角度の線=変換の再利用)。
		const float angle{ std::atan2(delta.GetY(), delta.GetX()) };
		const UiTransform2D lineTransform{ UiTransform2D::FromPivot(from, angle, Vector2f{ 1.0f, 1.0f }) };
		PushTransform(lineTransform);
		AddRect(UiRect{ from.GetX(), from.GetY() - thickness * 0.5f, length, thickness }, color);
		PopTransform();
	}

	void UiDrawList::AddImage(const UiRect& rect, const uint32_t texture, const UiRect& uvRect, const uint32_t tint)
	{
		AddQuad(texture, rect, uvRect, tint);
	}

	void UiDrawList::AddNineSlice(
		const UiRect& rect, const uint32_t texture, const Vector2f textureSize, const UiMargin& slice, const uint32_t tint)
	{
		if (textureSize.GetX() <= 0.0f || textureSize.GetY() <= 0.0f)
		{
			return;
		}
		// 角が伸びないよう、矩形が小さいときは分割幅を縮める。
		const float horizontal{ slice.Horizontal() };
		const float vertical{ slice.Vertical() };
		const float shrinkX{ horizontal > rect.Width() && horizontal > 0.0f ? rect.Width() / horizontal : 1.0f };
		const float shrinkY{ vertical > rect.Height() && vertical > 0.0f ? rect.Height() / vertical : 1.0f };
		const float left{ slice.left * shrinkX };
		const float right{ slice.right * shrinkX };
		const float top{ slice.top * shrinkY };
		const float bottom{ slice.bottom * shrinkY };

		// 列/行の境界(画面座標)と、対応する UV(テクスチャピクセル→0..1)。
		const float xs[4]{ rect.Left(), rect.Left() + left, rect.Right() - right, rect.Right() };
		const float ys[4]{ rect.Top(), rect.Top() + top, rect.Bottom() - bottom, rect.Bottom() };
		const float us[4]{
			0.0f, slice.left / textureSize.GetX(),
			1.0f - slice.right / textureSize.GetX(), 1.0f };
		const float vs[4]{
			0.0f, slice.top / textureSize.GetY(),
			1.0f - slice.bottom / textureSize.GetY(), 1.0f };

		for (int32_t row{ 0 }; row < 3; ++row)
		{
			for (int32_t column{ 0 }; column < 3; ++column)
			{
				const UiRect cell{ UiRect::FromMinMax(
					Vector2f{ xs[column], ys[row] }, Vector2f{ xs[column + 1], ys[row + 1] }) };
				if (cell.IsEmpty())
				{
					continue;	// 縮退したセル(分割幅0など)は積まない
				}
				const UiRect uv{ UiRect::FromMinMax(
					Vector2f{ us[column], vs[row] }, Vector2f{ us[column + 1], vs[row + 1] }) };
				AddQuad(texture, cell, uv, tint);
			}
		}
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
