#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Text/UiFontProvider.h>
#include <ZnUiCore/UiCoreApi.h>

#include <cstdint>

namespace zen::ui
{
	/**
	* 頂点(24バイト)。描画統合層の vertex pulling と一致させること。
	*
	* shapeIndex != kUiShapeNone の頂点は SDF 形状(角丸ボックス)として塗られる。その場合 uv は
	* テクスチャ座標ではなく **形状ローカル座標**(形状中心からの相対・変換前の論理px)を運び、
	* ピクセルシェーダが距離場を評価して AA・枠線・シャドウ・グローを出す。
	*/
	struct UiVertex final
	{
		Vector2f position;	// 論理px(スクリーン座標。レンダートランスフォーム適用後)
		Vector2f uv;		// テクスチャUV、または SDF 形状のローカル座標
		uint32_t color;		// RGBA8(RtoLSBパック)
		uint32_t shapeIndex;
	};

	/** テクスチャ id は UiCore には不透明(0 = なし=単色。解決は描画統合層の規約)。 */
	inline constexpr uint32_t kUiTextureNone{ 0 };

	/** SDF 形状ではない(通常の三角形塗り)ことを表す番兵。 */
	inline constexpr uint32_t kUiShapeNone{ 0xFFFFFFFFu };

	/** 角ごとの半径(左上から時計回り)。単一値からも作れる。 */
	struct UiCornerRadii final
	{
		float topLeft{ 0.0f };
		float topRight{ 0.0f };
		float bottomRight{ 0.0f };
		float bottomLeft{ 0.0f };

		constexpr UiCornerRadii() noexcept = default;

		constexpr UiCornerRadii(const float uniform) noexcept	// 暗黙変換を許す(radius 1個の呼び出しを素直に書ける)
			: topLeft{ uniform }
			, topRight{ uniform }
			, bottomRight{ uniform }
			, bottomLeft{ uniform }
		{
		}

		constexpr UiCornerRadii(const float topLeft, const float topRight, const float bottomRight, const float bottomLeft) noexcept
			: topLeft{ topLeft }
			, topRight{ topRight }
			, bottomRight{ bottomRight }
			, bottomLeft{ bottomLeft }
		{
		}

		[[nodiscard]] constexpr float Max() const noexcept
		{
			const float a{ topLeft > topRight ? topLeft : topRight };
			const float b{ bottomRight > bottomLeft ? bottomRight : bottomLeft };
			return a > b ? a : b;
		}

		[[nodiscard]] constexpr bool IsZero() const noexcept
		{
			return topLeft == 0.0f && topRight == 0.0f && bottomRight == 0.0f && bottomLeft == 0.0f;
		}
	};

	/** ボックスの装飾(距離場から出す枠線・ドロップシャドウ・グロー。0 なら無し)。 */
	struct UiBoxEffects final
	{
		float borderThickness{ 0.0f };
		uint32_t borderColor{ 0xFFFFFFFFu };
		/** ドロップシャドウ: size=ぼかし幅、offset=ずらし量。 */
		float shadowSize{ 0.0f };
		Vector2f shadowOffset{};
		uint32_t shadowColor{ 0x80000000u };
		/** 外周グロー(形状の外へ滲む光)。 */
		float glowSize{ 0.0f };
		uint32_t glowColor{ 0xFFFFFFFFu };
	};

	/**
	* SDF 形状のパラメータ(GPU の構造化バッファへそのまま送る。64B・シェーダ側と同一レイアウト)。
	* 座標は全て形状ローカル(中心原点・変換前の論理px)。
	*/
	struct UiShapeParams final
	{
		Vector2f halfSize{};		// 8
		float cornerRadii[4]{};		// 24: TL, TR, BR, BL
		float borderThickness{ 0.0f };	// 28
		uint32_t borderColor{ 0 };	// 32
		float shadowSize{ 0.0f };	// 36
		Vector2f shadowOffset{};	// 44
		uint32_t shadowColor{ 0 };	// 48
		float glowSize{ 0.0f };		// 52
		uint32_t glowColor{ 0 };	// 56
		uint32_t padding{ 0 };		// 60
		uint32_t padding2{ 0 };		// 64
	};

	/** 1回の DrawIndexed に対応する範囲(クリップ・テクスチャが同じ連続プリミティブ)。 */
	struct UiDrawCommand final
	{
		UiRect clipRect{};
		uint32_t texture{ kUiTextureNone };
		uint32_t indexOffset{ 0 };
		uint32_t indexCount{ 0 };
	};

	/**
	* 2D アフィン変換(回転・スケール・平行移動)。頂点は記録時に変換して積む
	* (GPU 側は素の頂点だけを見る=描画統合層は変換を知らない)。
	*/
	struct UiTransform2D final
	{
		// | m00 m01 |  行優先の 2x2 + 平行移動。
		// | m10 m11 |
		float m00{ 1.0f };
		float m01{ 0.0f };
		float m10{ 0.0f };
		float m11{ 1.0f };
		Vector2f translation{};

		[[nodiscard]] static UiTransform2D Identity() noexcept { return UiTransform2D{}; }

		/** pivot を中心に回転(ラジアン)+スケールし、offset だけ動かす(UI演出の基本形)。 */
		[[nodiscard]] ZNUICORE_API static UiTransform2D FromPivot(
			Vector2f pivot, float radians, Vector2f scale, Vector2f offset = Vector2f{}) noexcept;

		[[nodiscard]] Vector2f Apply(const Vector2f point) const noexcept
		{
			return Vector2f{
				m00 * point.GetX() + m01 * point.GetY() + translation.GetX(),
				m10 * point.GetX() + m11 * point.GetY() + translation.GetY() };
		}

		/** this の後に outer を適用する合成(= outer * this)。 */
		[[nodiscard]] ZNUICORE_API UiTransform2D ComposedWith(const UiTransform2D& outer) const noexcept;

		[[nodiscard]] bool IsIdentity() const noexcept
		{
			return m00 == 1.0f && m01 == 0.0f && m10 == 0.0f && m11 == 1.0f
				&& translation == Vector2f{};
		}
	};

	/** 線形グラデーション(矩形塗りの色補間)。方向は矩形内の正規化ベクトル。 */
	struct UiGradient final
	{
		uint32_t startColor{ 0xFFFFFFFFu };
		uint32_t endColor{ 0xFFFFFFFFu };
		bool vertical{ true };	// true=上→下、false=左→右
	};

	/**
	* UI描画の記録先(純データ。RHI を知らない)。
	*
	* - 記録は UiRoot の paint が dirty フレームでのみ全再記録する。バッファは容量を保持するので
	*   再記録もヒープアロケゼロ、無変化フレームは前回の内容をそのまま描画側が再利用する。
	* - クリップ/テクスチャが直前と同じプリミティブは1つの UiDrawCommand に併合される。
	*/
	class ZNUICORE_API UiDrawList final
	{
	public:
		UiDrawList() = default;

		UiDrawList(const UiDrawList&) = delete;
		UiDrawList& operator=(const UiDrawList&) = delete;

		/** 記録をやり直す(容量は保持)。fullRect は初期クリップ(通常はビューポート)。 */
		void Reset(const UiRect& fullRect);

		/**
		* 記録をやり直し、初期変換も与える(部分木 paint cache 用。境界の外側で積まれている変換を
		* 引き継いで記録するので、再生時は頂点をそのまま連結できる)。
		*/
		void Reset(const UiRect& fullRect, const UiTransform2D& initialTransform);

		/**
		* 別の DrawList の記録内容を末尾へ連結する(頂点はそのまま、インデックス/形状/コマンドの
		* オフセットだけ付け替える)。other は自分と同じ座標系(画面・変換適用済み)で記録済みであること。
		* 先頭コマンドが末尾コマンドとクリップ/テクスチャ一致なら併合する。
		*/
		void Append(const UiDrawList& other);

		//--- クリップ

		/** 現在のクリップと交差した矩形をスタックに積む。 */
		void PushClipRect(const UiRect& rect);
		void PopClipRect();
		[[nodiscard]] const UiRect& CurrentClipRect() const noexcept { return _currentClip; }

		//--- レンダートランスフォーム(回転/スケールのUI演出)
		//
		// 積んでいる間の全プリミティブは頂点座標が変換される。クリップ矩形は軸平行のままなので
		// (シザーの制約)、回転したサブツリーのクリップは外接矩形で近似される。

		void PushTransform(const UiTransform2D& transform);
		void PopTransform();
		[[nodiscard]] const UiTransform2D& CurrentTransform() const noexcept { return _currentTransform; }

		//--- プリミティブ

		void AddRect(const UiRect& rect, uint32_t color);

		/**
		* SDF の角丸ボックス。**アンチエイリアス・枠線・ドロップシャドウ・グローはピクセルシェーダが
		* 距離場から出す**(CPU テッセレーションはしない=常に 1 クアッド・解像度非依存で滑らか)。
		* 角丸描画の本命 API で、AddRoundedRect / AddBorder はこれの薄い包み。
		*/
		void AddRoundedBox(
			const UiRect& rect, const UiCornerRadii& radii, uint32_t fillColor, const UiBoxEffects& effects = {});

		void AddRoundedRect(const UiRect& rect, float radius, uint32_t color)
		{
			AddRoundedBox(rect, UiCornerRadii{ radius }, color);
		}

		/** 線形グラデーションの矩形(角丸なし)。 */
		void AddGradientRect(const UiRect& rect, const UiGradient& gradient);

		/** 枠線(内側に thickness。塗り無しの角丸ボックス=SDF で AA が効く)。 */
		void AddBorder(const UiRect& rect, float thickness, uint32_t color, const UiCornerRadii& radii = {});
		/** 線分(太さ thickness の矩形として積む。任意角度=変換で回すのではなく直接生成)。 */
		void AddLine(Vector2f from, Vector2f to, float thickness, uint32_t color);
		void AddImage(const UiRect& rect, uint32_t texture, const UiRect& uvRect, uint32_t tint);
		/**
		* 9-slice 画像。slice はテクスチャの分割幅(**テクスチャピクセル単位**)、
		* textureSize はテクスチャの寸法(UV 換算に使う)。角は原寸のまま、辺と中央だけ伸びる。
		*/
		void AddNineSlice(
			const UiRect& rect, uint32_t texture, Vector2f textureSize, const UiMargin& slice, uint32_t tint);
		/** 整形済みグリフ列(rect はテキスト原点相対)を origin に置く。 */
		void AddGlyphRun(Span<const UiGlyphQuad> glyphs, Vector2f origin, uint32_t color, uint32_t texture);

		//--- 描画側の消費用

		[[nodiscard]] Span<const UiVertex> Vertices() const noexcept { return { _vertices.GetData(), _vertices.Num() }; }
		[[nodiscard]] Span<const uint32_t> Indices() const noexcept { return { _indices.GetData(), _indices.Num() }; }
		[[nodiscard]] Span<const UiDrawCommand> Commands() const noexcept { return { _commands.GetData(), _commands.Num() }; }
		/** SDF 形状のパラメータ列(頂点の shapeIndex が指す。GPU の構造化バッファへ送る)。 */
		[[nodiscard]] Span<const UiShapeParams> Shapes() const noexcept { return { _shapes.GetData(), _shapes.Num() }; }
		[[nodiscard]] bool IsEmpty() const noexcept { return _commands.IsEmpty(); }

	private:
		/** クリップ・テクスチャが現在の状態と一致するコマンドを用意する(違えば新規)。 */
		UiDrawCommand& CurrentCommand(uint32_t texture);

		/** 4頂点のクアッドを積む(頂点は現在の変換を通す。角ごとに色指定=グラデーション用)。 */
		void AddQuad(
			uint32_t texture, const UiRect& rect, const UiRect& uvRect,
			uint32_t topLeft, uint32_t topRight, uint32_t bottomRight, uint32_t bottomLeft,
			uint32_t shapeIndex = kUiShapeNone);

		/** 単色クアッド。 */
		void AddQuad(
			uint32_t texture, const UiRect& rect, const UiRect& uvRect, uint32_t color,
			uint32_t shapeIndex = kUiShapeNone)
		{
			AddQuad(texture, rect, uvRect, color, color, color, color, shapeIndex);
		}

		/** 変換後の矩形が現在のクリップと交差するか(回転時は外接矩形で判定)。 */
		[[nodiscard]] bool IsCulled(const UiRect& rect) const noexcept;

		TArray<UiVertex> _vertices;
		TArray<uint32_t> _indices;
		TArray<UiDrawCommand> _commands;
		TArray<UiShapeParams> _shapes;
		TArray<UiRect> _clipStack;
		TArray<UiTransform2D> _transformStack;
		UiRect _currentClip{};
		UiTransform2D _currentTransform{};
	};
}
