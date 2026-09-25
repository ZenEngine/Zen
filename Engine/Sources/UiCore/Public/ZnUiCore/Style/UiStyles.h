#pragma once

#include <ZnCore/Math/Vector2.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnUiCore/Paint/UiVertexColor.h>

namespace zen::ui
{
	// 名前付きスタイル(値コピー適用)。
	//
	// UiStyleSet / カスケードは作らない — ゲーム側がスタイルを定数(または将来はアセット)として
	// 定義し、ビルダーの .Style() / ウィジェットの SetStyle() で値を写す。コピー適用なので
	// 寿命問題がなく、マークアップ資産化ではそのまま「スタイルアセット参照→適用」に載る。

	struct UiTextStyle final
	{
		float fontSize{ 16.0f };
		LinearColor color{ LinearColor{ 1.0f, 1.0f, 1.0f, 1.0f } };
	};

	/** ドロップシャドウ(SDF の距離場から出す。size=0 で無効)。 */
	ZNSTRUCT()
	struct UiShadowStyle final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY()
		float size{ 0.0f };
		ZNPROPERTY()
		Vector2f offset{};
		ZNPROPERTY()
		LinearColor color{ LinearColor::FromSrgb(0.0f, 0.0f, 0.0f, 0.5f) };
	};

	struct UiButtonStyle final
	{
		LinearColor normal{ LinearColor::FromSrgb(0.20f, 0.22f, 0.27f, 0.90f) };
		LinearColor hovered{ LinearColor::FromSrgb(0.30f, 0.34f, 0.42f, 0.95f) };
		LinearColor pressed{ LinearColor::FromSrgb(0.14f, 0.15f, 0.18f, 1.00f) };
		LinearColor disabled{ LinearColor::FromSrgb(0.16f, 0.17f, 0.19f, 0.55f) };
		LinearColor focusBorder{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.8f) };
		float cornerRadius{ 6.0f };
		UiShadowStyle shadow{};
	};

	struct UiProgressBarStyle final
	{
		LinearColor fill{ LinearColor::FromSrgb(0.35f, 0.75f, 1.0f, 1.0f) };
		LinearColor background{ LinearColor::FromSrgb(0.0f, 0.0f, 0.0f, 0.5f) };
		float cornerRadius{ 4.0f };
	};

	struct UiCheckBoxStyle final
	{
		LinearColor box{ LinearColor::FromSrgb(0.20f, 0.22f, 0.27f, 1.0f) };
		LinearColor boxHovered{ LinearColor::FromSrgb(0.30f, 0.34f, 0.42f, 1.0f) };
		LinearColor check{ LinearColor::FromSrgb(0.55f, 0.85f, 1.0f, 1.0f) };
		LinearColor disabled{ LinearColor::FromSrgb(0.16f, 0.17f, 0.19f, 0.55f) };
		float boxSize{ 20.0f };
		float cornerRadius{ 4.0f };
	};

	struct UiSliderStyle final
	{
		LinearColor track{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.15f) };
		LinearColor fill{ LinearColor::FromSrgb(0.55f, 0.85f, 1.0f, 1.0f) };
		LinearColor thumb{ LinearColor::FromSrgb(0.95f, 0.95f, 1.0f, 1.0f) };
		LinearColor disabled{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.25f) };
		float trackThickness{ 6.0f };
		float thumbRadius{ 9.0f };
	};
}
