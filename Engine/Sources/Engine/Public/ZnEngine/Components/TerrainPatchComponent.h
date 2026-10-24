#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnCore/Strings/String.h>
#include <cstdint>

namespace zen
{
	/** パッチの形(C++ TerrainPatchShape / C# TerrainPatchShape と値一致)。 */
	ZNENUM()
	enum class TerrainVolumeShape : uint8_t
	{
		/** 楕円(半サイズ X × Z)。 */
		Ellipse = 0,
		/** 角丸矩形。 */
		RoundedRect = 1,
	};

	/** 合成方法(C++ TerrainPatchBlend / C# TerrainPatchBlend と値一致)。高さにも属性にも使う。 */
	ZNENUM()
	enum class TerrainVolumeBlend : uint8_t
	{
		/** 目標値へ被覆率でブレンド(Set)。 */
		Alpha = 0,
		/** 加算(高さ = 差分 m、属性 = 値 × 被覆率を足す)。 */
		Additive = 1,
		/** 下げるだけ。 */
		Min = 2,
		/** 上げるだけ。 */
		Max = 3,
	};

	/**
	* **地形ボリューム**(ProceduralLandscape.md §13.15 = 配置の入力語彙「ボリューム」。UE PCG の Volume / Landscape の Patch、
	* Decima の Placement Volume に相当)。Entity の Transform(平行移動 = 中心・Y 回転 = 向き)で地形の上に置く足跡 = パッチ。
	* - 高さ(`_affectHeight`): 目標高さ = Entity の Y(Alpha/Min/Max)、Additive = `_heightOffset` を足す。
	* - 地表マテリアル(`_materialId` ≠ 255)。
	* - **属性ペイント**(`_paintAttribute` = 名前付き属性 §13.11。空 = 塗らない): 足跡の被覆率で `_paintValue` を `_paintBlend` で塗る
	*   = 「この範囲は密度 0(木を生やさない)」「ここは Ecotope 3」を手描きせずに置ける。配置グラフは属性を名前で読む。
	* - 純データ。エディタが `TerrainAsset.Patches`(Tag = "patch:<entity>/<component>")へ写し、cook が高さ/マテリアル/属性へ焼く
	*   (ライブ cook / セクタ差分で保存なしに反映)。ランタイムの描画/物理には関与しない。
	*/
	ZNCLASS(AddComponentMenu = "Landscape/Terrain Volume")
	class ZNENGINE_API TerrainPatchComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] TerrainVolumeShape Shape() const noexcept { return _shape; }
		void SetShape(TerrainVolumeShape value) noexcept { _shape = value; MarkChanged(); }
		[[nodiscard]] float HalfSizeX() const noexcept { return _halfSizeX; }
		void SetHalfSizeX(float value) noexcept { _halfSizeX = value; MarkChanged(); }
		[[nodiscard]] float HalfSizeZ() const noexcept { return _halfSizeZ; }
		void SetHalfSizeZ(float value) noexcept { _halfSizeZ = value; MarkChanged(); }
		[[nodiscard]] float CornerRadius() const noexcept { return _cornerRadius; }
		void SetCornerRadius(float value) noexcept { _cornerRadius = value; MarkChanged(); }
		[[nodiscard]] float Falloff() const noexcept { return _falloff; }
		void SetFalloff(float value) noexcept { _falloff = value; MarkChanged(); }
		[[nodiscard]] int32_t Priority() const noexcept { return _priority; }
		void SetPriority(int32_t value) noexcept { _priority = value; MarkChanged(); }
		[[nodiscard]] bool AffectsHeight() const noexcept { return _affectHeight; }
		void SetAffectsHeight(bool value) noexcept { _affectHeight = value; MarkChanged(); }
		[[nodiscard]] TerrainVolumeBlend HeightBlend() const noexcept { return _heightBlend; }
		void SetHeightBlend(TerrainVolumeBlend value) noexcept { _heightBlend = value; MarkChanged(); }
		[[nodiscard]] float HeightOffset() const noexcept { return _heightOffset; }
		void SetHeightOffset(float value) noexcept { _heightOffset = value; MarkChanged(); }
		[[nodiscard]] int32_t MaterialId() const noexcept { return _materialId; }
		void SetMaterialId(int32_t value) noexcept { _materialId = value; MarkChanged(); }
		[[nodiscard]] float WeightScale() const noexcept { return _weightScale; }
		void SetWeightScale(float value) noexcept { _weightScale = value; MarkChanged(); }
		[[nodiscard]] const String& PaintAttribute() const noexcept { return _paintAttribute; }
		void SetPaintAttribute(const String& value) { _paintAttribute = value; MarkChanged(); }
		[[nodiscard]] int32_t PaintValue() const noexcept { return _paintValue; }
		void SetPaintValue(int32_t value) noexcept { _paintValue = value; MarkChanged(); }
		[[nodiscard]] TerrainVolumeBlend PaintBlend() const noexcept { return _paintBlend; }
		void SetPaintBlend(TerrainVolumeBlend value) noexcept { _paintBlend = value; MarkChanged(); }

	private:
		ZNPROPERTY() TerrainVolumeShape _shape{ TerrainVolumeShape::Ellipse };
		/** 半サイズ(m。Entity のローカル X / Z)。 */
		ZNPROPERTY() float _halfSizeX{ 16.0f };
		ZNPROPERTY() float _halfSizeZ{ 16.0f };
		/** 角丸矩形の角半径(m)。 */
		ZNPROPERTY() float _cornerRadius{ 4.0f };
		/** 外縁の減衰帯(半サイズに対する比率 0..1)。 */
		ZNPROPERTY() float _falloff{ 0.25f };
		/** 重なったときの適用順(大きいほど後勝ち)。 */
		ZNPROPERTY() int32_t _priority{ 0 };
		/** 高さを変える(目標 = Entity の Y。Additive は _heightOffset)。 */
		ZNPROPERTY() bool _affectHeight{ false };
		ZNPROPERTY() TerrainVolumeBlend _heightBlend{ TerrainVolumeBlend::Alpha };
		/** Additive のときの差分(m)。 */
		ZNPROPERTY() float _heightOffset{ 0.0f };
		/** 地表マテリアル ID(255 = 変えない)。 */
		ZNPROPERTY() int32_t _materialId{ 255 };
		/** マテリアル重みの倍率(0..1)。 */
		ZNPROPERTY() float _weightScale{ 1.0f };
		/** 塗る属性の名前(§13.11 の表。空 = 塗らない)。 */
		ZNPROPERTY() String _paintAttribute{};
		/** 塗る値(0..255)。 */
		ZNPROPERTY() int32_t _paintValue{ 0 };
		ZNPROPERTY() TerrainVolumeBlend _paintBlend{ TerrainVolumeBlend::Alpha };
	};
}
