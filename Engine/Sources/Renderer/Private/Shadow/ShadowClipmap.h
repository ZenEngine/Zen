#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <bit>
#include <cstdint>

namespace zen
{
	/**
	* 太陽の影の世界固定クリップマップ(Docs/Design/ShadowCache.md §3)の形の計算。描画やグローバル状態から切り離した純関数群
	* (CascadedShadowRenderer と影のキャッシュが使い、RendererTests/ShadowClipmapTest が単体で検査する)。
	*
	* - 段 k(0..3)= 太陽の光空間で、カメラを含む正方形(半幅 R_k = R_0 · 2^k・解像度は全段同じ)。縮尺は固定。
	* - 座標は「世界テクセル」: gx = dot(right, p) / texel_k、gy = -dot(up, p) / texel_k(画像の v と同じ向き)。窓の画素 (u, v) は
	*   世界テクセル (originX + u, originY + v)。原点はタイル(解像度の 1/16)の格子に乗り、カメラはタイル 7 の中に入る
	*   (= 窓の中心から最大 1 タイル。§3.1)。
	* - 光の軸の深度は世界固定(depthNear..depthFar。カメラの光の軸の位置で稀に置き直す。置き直したら全段を捨てる)。
	*   それより太陽側のキャスターは今と同じくパンケーキング(深度 0 に潰す)で拾う。
	*/
	inline constexpr uint32_t kShadowClipmapLevels{ 4 };
	inline constexpr uint32_t kShadowClipmapTilesPerSide{ 16 }; // Passes/ShadowCache.slang の kShadowCacheTilesPerSide と同じ値
	inline constexpr uint32_t kShadowClipmapTileCount{ kShadowClipmapTilesPerSide * kShadowClipmapTilesPerSide };

	/** 太陽の光空間の基底(FitCascades と同じ作り方 = 右手系: right × up = back = -forward)。 */
	struct ShadowLightBasis final
	{
		Vector3f right{ 1.0f, 0.0f, 0.0f };
		Vector3f up{ 0.0f, 1.0f, 0.0f };
		Vector3f forward{ 0.0f, 0.0f, -1.0f }; // 光の進行方向(単位)
		bool valid{ false };
	};
	[[nodiscard]] ZNRENDERER_API ShadowLightBasis MakeShadowLightBasis(const Vector3f& lightDirection);

	struct ShadowClipmapSettings final
	{
		uint32_t resolution{ 2048 };       // 段 1 枚の解像度(2 冪・16 の倍数)
		float distance{ 60.0f };           // r.Shadow.Distance(カメラからこの距離の点は必ずどこかの段の選択の範囲に入る)
		float selectMarginTexels{ 5.0f };  // 影の参照が横へ届く分(法線オフセット 1.5 + PCF 2 + 双線形 1)。選択の範囲 = 半幅 − これ
		float depthBack{ 320.0f };         // 深度の範囲: 置き直した中心から太陽側へ(m)。それより先のキャスターはパンケーキング
		float depthFront{ 192.0f };        // 同: 太陽と反対側へ(m)。受光面がここより奥なら影は付かない
		float depthRecenter{ 64.0f };      // カメラの光の軸の位置が中心からこれ以上ずれたら置き直す(全段を捨てる)
	};

	/** 1 段の形。 */
	struct ShadowClipmapLevel final
	{
		float texelWorldSize{ 0.0f };   // ワールドのテクセルの大きさ(法線オフセット・LOD の lodScale = 1 / これ)
		float halfWidth{ 0.0f };        // R_k(光空間の半幅)
		int32_t originX{ 0 };           // 窓の原点(世界テクセル。タイルの格子の上)
		int32_t originY{ 0 };
		Matrix44f viewProj{ Matrix44f::Identity }; // world → 段の clip(正射影・標準 Z)
		float selectLimit{ 1.0f };      // ライティングの段の選択: clip の max(|x|, |y|) がこれ以下なら選べる(= H_k / R_k)
	};

	struct ShadowClipmapLayout final
	{
		ShadowLightBasis basis{};
		float depthNear{ 0.0f };  // 光の軸の深度の範囲(dot(forward, p))。clip.z = (dot(forward, p) − depthNear) / (depthFar − depthNear)
		float depthFar{ 0.0f };
		uint32_t resolution{ 0 };
		uint32_t tileTexels{ 0 };
		ShadowClipmapLevel levels[kShadowClipmapLevels]{};
		bool valid{ false };
	};

	/** 最も外の段の半幅 R_3(カメラと中心のずれ 1 タイル・選択の余白を引いても distance を覆う最小値。§3.1)。 */
	[[nodiscard]] ZNRENDERER_API float ShadowClipmapOuterHalfWidth(const ShadowClipmapSettings& settings);

	/** 光の軸の深度の中心を置き直すか(未設定 = true)。 */
	[[nodiscard]] ZNRENDERER_API bool ShadowClipmapNeedsDepthRecenter(bool hasCenter, float depthCenter, float cameraDepth,
		const ShadowClipmapSettings& settings);

	/** 段の形(窓の原点・行列)を作る。cameraPosition が窓を決め、depthCenter が深度の範囲を決める。 */
	[[nodiscard]] ZNRENDERER_API ShadowClipmapLayout FitShadowClipmap(const ShadowLightBasis& basis, const Vector3f& cameraPosition,
		float depthCenter, const ShadowClipmapSettings& settings);

	/** タイルのビット(窓のタイル t = y × 16 + x)。 */
	struct ShadowClipmapTileMask final
	{
		uint32_t words[kShadowClipmapTileCount / 32]{};

		void Set(const uint32_t tile) noexcept { words[tile >> 5] |= 1u << (tile & 31u); }
		[[nodiscard]] bool Test(const uint32_t tile) const noexcept { return ((words[tile >> 5] >> (tile & 31u)) & 1u) != 0; }
		void SetAll() noexcept
		{
			for (uint32_t& word : words)
			{
				word = 0xFFFFFFFFu;
			}
		}
		[[nodiscard]] uint32_t Count() const noexcept
		{
			uint32_t count{ 0 };
			for (const uint32_t word : words)
			{
				count += static_cast<uint32_t>(std::popcount(word));
			}
			return count;
		}
		[[nodiscard]] bool Any() const noexcept { return Count() != 0; }
		[[nodiscard]] bool All() const noexcept { return Count() == kShadowClipmapTileCount; }
	};

	/**
	* ワールドの AABB が段 level の窓で触るタイルを印す(光空間 XY へ投影した矩形 + marginTexels テクセルの余白。光の軸方向は
	* 見ない = タイルは深度全体の列)。窓の外は無視する。
	*/
	ZNRENDERER_API void MarkShadowClipmapAabb(ShadowClipmapTileMask& mask, const ShadowClipmapLayout& layout, uint32_t level,
		const float aabbMin[3], const float aabbMax[3], float marginTexels);

	/** 新しい窓のタイルのうち、古い窓に無かったもの(スクロールで入った列)を印す。 */
	ZNRENDERER_API void MarkShadowClipmapScroll(ShadowClipmapTileMask& mask, const ShadowClipmapLevel& previous,
		const ShadowClipmapLevel& current, uint32_t tileTexels);

	/** 窓の原点(世界テクセル)の物理テクセルのずれ(= 原点 mod 解像度。トーラスの折り返し)。 */
	[[nodiscard]] ZNRENDERER_API uint32_t ShadowClipmapPhysicalOffset(int32_t origin, uint32_t resolution) noexcept;
}
