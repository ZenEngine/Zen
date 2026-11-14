#pragma once
#include <cstdint>

namespace zen
{
	/**
	* メッシュアセットの**既定コリジョン方針**(Collision.md §3-1。product は uint32 で持つ=wire 値凍結)。
	* 配置側(MeshCollider)が何も指定しない(AssetDefault)ときにこれが効く。
	*  - Auto    : 現行の解決順そのまま(凸包があれば Simple → 無く complexFallback なら Complex → None)
	*  - None    : 当てない
	*  - Simple  : 凸包(データが無ければ NoShapeData = cook 警告)
	*  - Complex : トライメッシュ(Static 限定。データが無ければ NoShapeData)
	*/
	enum class CollisionDefaultPolicy : uint32_t
	{
		Auto = 0,
		None = 1,
		Simple = 2,
		Complex = 3,
	};

	/**
	* 配置側の要求(MeshColliderComponent::_mode と同値・同番号。Collision.md §3-4)。
	* AssetDefault = アセットの CollisionDefaultPolicy に従う。それ以外はその配置だけ上書き。
	*/
	enum class MeshCollisionRequest : uint8_t
	{
		AssetDefault = 0,
		None = 1,
		Simple = 2,
		Complex = 3,
	};

	/** 解決後の形状種別(「どのデータで当てるか」の答え。データの有無は別問題)。 */
	enum class CollisionShapeKind : uint8_t
	{
		None = 0,
		Simple = 1,  // 凸包(動的ボディ可)
		Complex = 2, // トライメッシュ(Static 限定)
	};

	/**
	* **`Auto` の解決順は 1 関数**(Collision.md §3-1・§7)。cook 側の警告判定と結線層の形状選択は必ずここを通す
	* (片方だけ変えるとエディタ表示と実機で当たりが違う)。
	*  - complexFallback = kCollisionFlagUseComplexAsSimple(凸包が無いときだけトライメッシュへ落ちる指定)。
	*  - 明示(Simple/Complex)はデータ有無に関わらずその種別を返す。データが無いことは呼び出し側が
	*    NoShapeData として扱う(黙って別種別へ倒さない=意図と違う当たりを作らない)。
	*/
	[[nodiscard]] constexpr CollisionShapeKind ResolveCollisionShapeKind(
		CollisionDefaultPolicy assetDefault, MeshCollisionRequest request,
		bool hasHulls, bool hasComplex, bool complexFallback) noexcept
	{
		CollisionDefaultPolicy effective{ assetDefault };
		switch (request)
		{
		case MeshCollisionRequest::AssetDefault: break;
		case MeshCollisionRequest::None:    effective = CollisionDefaultPolicy::None; break;
		case MeshCollisionRequest::Simple:  effective = CollisionDefaultPolicy::Simple; break;
		case MeshCollisionRequest::Complex: effective = CollisionDefaultPolicy::Complex; break;
		}
		switch (effective)
		{
		case CollisionDefaultPolicy::None:    return CollisionShapeKind::None;
		case CollisionDefaultPolicy::Simple:  return CollisionShapeKind::Simple;
		case CollisionDefaultPolicy::Complex: return CollisionShapeKind::Complex;
		case CollisionDefaultPolicy::Auto:
		default:
			if (hasHulls) { return CollisionShapeKind::Simple; }
			if (complexFallback && hasComplex) { return CollisionShapeKind::Complex; }
			return CollisionShapeKind::None;
		}
	}

	/** 解決後の種別に対応するデータが揃っているか(NoShapeData 判定。None は常に true)。 */
	[[nodiscard]] constexpr bool HasCollisionShapeData(CollisionShapeKind kind, bool hasHulls, bool hasComplex) noexcept
	{
		switch (kind)
		{
		case CollisionShapeKind::Simple:  return hasHulls;
		case CollisionShapeKind::Complex: return hasComplex;
		case CollisionShapeKind::None:
		default: return true;
		}
	}

	//--- MeshProduct.productFlags(Collision.md §3-2)---
	/** 描画データ無し(Server profile の strip)。頂点/index/meshlet/植生の bulk が空で、物理と bounds だけ持つ。 */
	inline constexpr uint32_t kMeshProductFlagNoRenderData{ 1u << 0 };
	/** ページ化メッシュ(Docs/Design/MeshStreaming.md)。LOD0 の頂点/index/メッシュレット群は持たず、根ブロック・ページ・代用形状を持つ。 */
	inline constexpr uint32_t kMeshProductFlagPaged{ 1u << 1 };
	/**
	* 非ページ化メッシュの頂点の bulk が fp32(48 B)ではなく、GPU に置く形そのまま(頂点ヘッダ 32 B + 16 B × 頂点 + 植生 8 B × 頂点 +
	* 追加属性 8 B × 頂点。MeshVertexPack.h の BuildPackedMeshVertexStream)。植生・追加属性の bulk は空(数と flags は product に残る)。
	* MeshProduct::vertexStride は kPackedMeshVertexStride。Docs/Design/MeshVertexCompression.md 段 A。
	*/
	inline constexpr uint32_t kMeshProductFlagPackedVertexStream{ 1u << 2 };
}
