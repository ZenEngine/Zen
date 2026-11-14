#pragma once

// メッシュの簡約(クラスタ LOD の cook)の、資産から見える設定。設計 = Docs/Design/MeshReduction.md。
// - ここにあるのは「何を作るか」(残す量・品質の段・形の種類)だけ。「どう作るか」(簡約器・グループ化・誤差の式の摘み)は
//   MeshletBuildOptions(RenderMesh.h)の中で、資産からは触らない。
// - 資産の設定 → MeshletBuildOptions の入口は MakeMeshletBuildOptions の 1 つ(cook ホスト・テスト・計測が同じ関数を通る)。
// - 実験の印(ApplyMeshletBuildVariant)は計測専用の上書きで、この関数の結果に後から掛ける。
#include <ZnMeshCook/RenderMesh.h>

#include <cstdint>
#include <string_view>

namespace zen
{
	/**
	* 品質の段(= 簡約器と、その検証済みの構成の組)。wire 値は C# の StaticMeshReductionQuality と同番号(凍結)。
	* - Standard: 構造体の既定(MeshletBuildOptions{})。速い。
	* - High: ウェッジごとの二次形式 + 最適配置の簡約器。同じ許容誤差でより少ない三角形・より良い陰影になるが、cook の CPU 時間が数倍。
	*   頂点を動かして足すので、製品の頂点は増える。構成の中身は kMeshReductionHighPreset。
	*/
	enum class MeshReductionQuality : uint8_t
	{
		Standard = 0,
		High = 1,
	};
	inline constexpr uint32_t kMeshReductionQualityCount{ 2 };

	/** High の構成(実験の印の列。意味は ApplyMeshletBuildVariantToken と MeshletCookQuality.md §117〜§118)。定義はここ 1 か所。 */
	inline constexpr std::string_view kMeshReductionHighPreset{ "SN+H+HWD+HA0+HM+HWG+HSU+HLR+HOL2+HEM+G16" };

	/** 残す割合の下限(これ未満・非有限・1 以上は「全部残す」として扱う。C# の MeshCookInterop.Lod0KeepRatioMin と同じ値)。 */
	inline constexpr float kMeshReductionKeepTriangleRatioMin{ 0.05f };

	/** 資産ごとの簡約の設定(cook の入力)。既定 = 何も減らさない最細段 + Standard。 */
	struct MeshReductionSettings final
	{
		MeshReductionQuality quality{ MeshReductionQuality::Standard };
		// 最も細かい段に残す元の三角形の割合(kMeshReductionKeepTriangleRatioMin 以上 1 未満で効く)。細かすぎる元メッシュを最細段ごと軽くする。
		// 集合体(aggregate)では無視する。
		float keepTriangleRatio{ 1.0f };
		// 集合体(葉・小枝のように互いに頂点を共有しない小要素の集まり)として、辺縮約ではなく近い要素の統合(面積保存)で粗くする。
		bool aggregate{ false };
	};

	/** quality が定義済みの値か(wire から来た値の検査)。 */
	[[nodiscard]] constexpr bool IsValidMeshReductionQuality(const uint32_t value) noexcept { return value < kMeshReductionQualityCount; }

	/** 実際に使う残す割合(範囲外・集合体は 1)。 */
	[[nodiscard]] float EffectiveKeepTriangleRatio(const MeshReductionSettings& settings) noexcept;

	/**
	* 資産の設定から cook の内部設定を作る(入口は 1 つ)。Standard は MeshletBuildOptions{} に資産の欄を入れただけ = 従来の cook と同じ。
	* 診断・計測の欄(diagnostics など)は呼び出し側が結果に入れる。
	*/
	[[nodiscard]] MeshletBuildOptions MakeMeshletBuildOptions(const MeshReductionSettings& settings);
}
