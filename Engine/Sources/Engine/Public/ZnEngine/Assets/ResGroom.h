#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/Products/GroomProduct.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

namespace zen
{
	/**
	* ストランドの髪(Docs/Design/StrandHair.md §2.2)のランタイム資産。product blob を保持し、検証済みの view を返す純 CPU データ。
	* 描画側(HairFeature)がここから GPU バッファを作る。
	*
	* ロード時に参照の整合を全部確かめる(点の範囲・クラスタの並び・ガイド番号・重みの和)。通ったものは、以後
	* 無検査で読んでよい(描画側・シミュレーション側が範囲外を踏まない)。壊れた product はロード失敗 = 再 cook。
	*/
	class ResGroom final : public Resource
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.Groom");

		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;
		/** product blob から立ち上げる(LoadProduct の本体。テストの合成 blob もここを通す)。 */
		ZNENGINE_API bool LoadFromBlob(ProductStorage&& blob);

		[[nodiscard]] bool IsLoaded() const noexcept { return !_strands.empty(); }

		/** 頂点 LOD ごとの点(lod < kGroomProductVertexLodCount)。 */
		[[nodiscard]] Span<const GroomProductPoint> Points(uint32_t lod) const noexcept { return _points[lod]; }
		[[nodiscard]] Span<const GroomProductStrand> Strands() const noexcept { return _strands; }
		[[nodiscard]] Span<const GroomProductCluster> Clusters() const noexcept { return _clusters; }
		[[nodiscard]] Span<const uint32_t> Guides() const noexcept { return _guides; }
		/** 半径の量子化の基準(m)。ロード前は 0。 */
		[[nodiscard]] float MaxRadius() const noexcept { return _root != nullptr ? _root->maxRadius : 0.0f; }
		/** グルーム全体の境界箱(m)。ロード前は 0。 */
		[[nodiscard]] Vector3f BoundsMin() const noexcept
		{
			return _root != nullptr ? Vector3f{ _root->boundsMinX, _root->boundsMinY, _root->boundsMinZ } : Vector3f{ 0.0f };
		}
		[[nodiscard]] Vector3f BoundsMax() const noexcept
		{
			return _root != nullptr ? Vector3f{ _root->boundsMaxX, _root->boundsMaxY, _root->boundsMaxZ } : Vector3f{ 0.0f };
		}

	private:
		// どれも保持した product blob(Resource::AdoptProduct)の中を指す view。値の写しは持たない。
		const GroomProduct* _root{ nullptr };
		Span<const GroomProductPoint> _points[kGroomProductVertexLodCount]{};
		Span<const GroomProductStrand> _strands{};
		Span<const GroomProductCluster> _clusters{};
		Span<const uint32_t> _guides{};
	};
}
