#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/EngineApi.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Containers/Array.h>
#include <cstdint>

namespace zen
{
	/**
	* 地形スプラインの用途(Docs/Design/ProceduralLandscape.md §13.1)。エディタ側 C# `TerrainSplineKind` と値一致
	* (Generic=0 / Road=1 / River=2 = cook の Water)。Road / River は WorldData の DistanceRoad / DistanceWater の種になる。
	*/
	ZNENUM()
	enum class TerrainSplineKind : uint8_t
	{
		/** 尾根・土手など、高さだけを決める汎用の帯。 */
		Generic = 0,
		/** 道路: 曲線の高さへ均し、法肩で周囲へつなぐ。DistanceRoad の種。 */
		Road = 1,
		/** 川: 曲線の高さ(= 水面)から depth だけ掘り、法肩で土手へ上がる。DistanceWater の種。 */
		River = 2,
	};

	/** 高さの合成方法(Auto = 種類から決める: Road/Generic = Alpha、River = Min)。値 1..4 は C# `TerrainPatchBlend` + 1。 */
	ZNENUM()
	enum class TerrainSplineBlend : uint8_t
	{
		Auto = 0,
		Alpha = 1,
		Additive = 2,
		Min = 3,
		Max = 4,
	};

	/**
	* 地形に道・川・尾根を刻むスプライン(Docs/Design/ProceduralLandscape.md §13)。UE の Landscape Splines /
	* WaterBodyRiver、Decima の Road Layer / River Layer に相当する「スプラインが真実で、地形の高さ層は生成物」の形。
	*
	* - 形は同じ Entity の `SplineComponent`(RequireComponent)。この Entity のワールド TRS で世界へ置く。
	* - ここは**帯の断面**(幅・法肩・深さ)と用途だけを持つ純データ。ランタイムの描画/物理には関与しない。
	* - エディタが `TerrainAsset.Splines`(Tag = "spline:<entity>/<component>")へ折れ線として書き戻し、
	*   種類別の Splines 編集層("Road" / "River" / "Spline")として cook する(ライブ cook で保存なしに反映)。
	* - 同じ Entity に複数付けてよい(個体 = コンポーネント id。断面違いの重ね掛け)。
	*/
	ZNCLASS(RequireComponent = SplineComponent, AddComponentMenu = "Landscape/Terrain Spline")
	class ZNENGINE_API TerrainSplineComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] TerrainSplineKind Kind() const noexcept { return _kind; }
		void SetKind(TerrainSplineKind kind) noexcept { _kind = kind; MarkChanged(); }
		[[nodiscard]] float HalfWidth() const noexcept { return _halfWidth; }
		void SetHalfWidth(float value) noexcept { _halfWidth = value; MarkChanged(); }
		[[nodiscard]] float Shoulder() const noexcept { return _shoulder; }
		void SetShoulder(float value) noexcept { _shoulder = value; MarkChanged(); }
		[[nodiscard]] float EmbankmentDrop() const noexcept { return _embankmentDrop; }
		void SetEmbankmentDrop(float value) noexcept { _embankmentDrop = value; MarkChanged(); }
		[[nodiscard]] float Depth() const noexcept { return _depth; }
		void SetDepth(float value) noexcept { _depth = value; MarkChanged(); }
		[[nodiscard]] float BankHeight() const noexcept { return _bankHeight; }
		void SetBankHeight(float value) noexcept { _bankHeight = value; MarkChanged(); }
		[[nodiscard]] int32_t MaterialId() const noexcept { return _materialId; }
		void SetMaterialId(int32_t value) noexcept { _materialId = value; MarkChanged(); }
		[[nodiscard]] TerrainSplineBlend Blend() const noexcept { return _blend; }
		void SetBlend(TerrainSplineBlend value) noexcept { _blend = value; MarkChanged(); }
		[[nodiscard]] int32_t Priority() const noexcept { return _priority; }
		void SetPriority(int32_t value) noexcept { _priority = value; MarkChanged(); }
		[[nodiscard]] bool AffectsHeight() const noexcept { return _affectHeight; }
		void SetAffectsHeight(bool value) noexcept { _affectHeight = value; MarkChanged(); }
		[[nodiscard]] float SampleSpacing() const noexcept { return _sampleSpacing; }
		void SetSampleSpacing(float value) noexcept { _sampleSpacing = value; MarkChanged(); }
		[[nodiscard]] bool FollowsTerrain() const noexcept { return _followTerrain; }
		void SetFollowsTerrain(bool value) noexcept { _followTerrain = value; MarkChanged(); }
		[[nodiscard]] const TArray<float>& PointWidthScale() const noexcept { return _pointWidthScale; }

	private:
		ZNPROPERTY() TerrainSplineKind _kind{ TerrainSplineKind::Road };
		/** 帯の半幅(m)。この内側は曲線の高さ(River は川底)に均す。 */
		ZNPROPERTY() float _halfWidth{ 3.0f };
		/** 半幅の外側の減衰帯(m)。0 = 硬い縁。 */
		ZNPROPERTY() float _shoulder{ 2.0f };
		/** 法肩の外縁での高さ変化(m。負 = 下がる)。Generic / Road 用。River は depth + bankHeight を使う。 */
		ZNPROPERTY() float _embankmentDrop{ 0.0f };
		/** River: 曲線(水面)から川底までの深さ(m)。 */
		ZNPROPERTY() float _depth{ 1.0f };
		/** River: 法肩の外縁が水面より何 m 高いか(土手)。 */
		ZNPROPERTY() float _bankHeight{ 0.5f };
		/** 帯の内側に塗る地表マテリアル ID(0..254)。255 = 変えない。 */
		ZNPROPERTY() int32_t _materialId{ 255 };
		ZNPROPERTY() TerrainSplineBlend _blend{ TerrainSplineBlend::Auto };
		/** 重なったスプラインの適用順(大きいほど後勝ち)。 */
		ZNPROPERTY() int32_t _priority{ 0 };
		/** false = 高さを変えない(マテリアルと距離場だけ。Decima の「塗るだけの道」)。 */
		ZNPROPERTY() bool _affectHeight{ true };
		/** 曲線を折れ線にする間隔(m)。地形格子は 0.5 m。 */
		ZNPROPERTY() float _sampleSpacing{ 1.0f };
		/**
		* true = 高さは曲線の Y ではなく、その場所の地形の高さ(下位層の合成結果)に従う(道 = 横方向だけ均す、
		* River = その高さから depth 掘る)。UE の「地形に沿う」/Decima の既定。false = 曲線の Y を目標高さにする(切土・盛土)。
		*/
		ZNPROPERTY() bool _followTerrain{ true };
		/**
		* 制御点ごとの幅の倍率(index = SplineComponent の点。無い点は 1)。区間内は線形補間(UE の制御点幅・Decima の川ノード幅と同形)。
		*/
		ZNPROPERTY() TArray<float> _pointWidthScale{};
	};
}
