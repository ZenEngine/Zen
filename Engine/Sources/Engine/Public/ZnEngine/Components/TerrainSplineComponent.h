#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <algorithm>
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
		/**
		* 点 index の幅倍率を置く(§13.14 幅ハンドル)。配列が短ければ pointCount(スプラインの点数)まで 1.0 で埋めてから書く
		* (エディタの同期 WidthScaleAt / 川の binder と同じ「無い = 1」の規則を配列の中でも保つ)。
		*/
		void SetPointWidthScaleAt(uint32_t index, float scale, uint32_t pointCount)
		{
			const int32_t needed{ static_cast<int32_t>((std::max)(pointCount, index + 1u)) };
			while (_pointWidthScale.Num() < needed)
			{
				_pointWidthScale.Add(1.0f);
			}
			_pointWidthScale[static_cast<int32_t>(index)] = scale;
			MarkChanged();
		}

		// ---- 道路メッシュ(ProceduralLandscape.md §13.14。kind = Road のときだけ意味を持つ)----
		[[nodiscard]] bool HasRoadMesh() const noexcept { return _roadMesh; }
		[[nodiscard]] const TResourcePtr<ResMaterial>& RoadMaterial() const noexcept { return _roadMaterial; }
		[[nodiscard]] TResourcePtr<ResMaterial>& RoadMaterial() noexcept { return _roadMaterial; }
		[[nodiscard]] float RoadMeshLift() const noexcept { return _roadMeshLift; }
		[[nodiscard]] float RoadUvTile() const noexcept { return _roadUvTile; }

		// ---- 川の水面(Docs/Design/River.md。kind = River のときだけ意味を持つ)----
		[[nodiscard]] bool HasWaterSurface() const noexcept { return _waterSurface; }
		[[nodiscard]] float SurfaceDrop() const noexcept { return _surfaceDrop; }
		[[nodiscard]] float FlowSpeed() const noexcept { return _flowSpeed; }
		[[nodiscard]] float WaterColorR() const noexcept { return _waterColorR; }
		[[nodiscard]] float WaterColorG() const noexcept { return _waterColorG; }
		[[nodiscard]] float WaterColorB() const noexcept { return _waterColorB; }
		[[nodiscard]] float WaterRoughness() const noexcept { return _waterRoughness; }
		[[nodiscard]] float AbsorptionR() const noexcept { return _absorptionR; }
		[[nodiscard]] float AbsorptionG() const noexcept { return _absorptionG; }
		[[nodiscard]] float AbsorptionB() const noexcept { return _absorptionB; }
		[[nodiscard]] float RippleScale() const noexcept { return _rippleScale; }
		[[nodiscard]] float RippleStrength() const noexcept { return _rippleStrength; }
		[[nodiscard]] float FoamBankWidth() const noexcept { return _foamBankWidth; }
		[[nodiscard]] float FoamStrength() const noexcept { return _foamStrength; }
		/** 地形の高さが変わった(ブラシ / 差分 / 侵食 / 再 cook)= 帯メッシュを作り直す(River.md §2-2)。 */
		void NotifyTerrainHeightsChanged() { MarkChanged(); }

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
		// ---- 道路メッシュ(§13.14)----
		/** 道に帯メッシュを敷く(地形の物理高さに沿う。マテリアル未設定 = 既定マテリアル)。 */
		ZNPROPERTY() bool _roadMesh{ true };
		/** 帯メッシュのマテリアル(不透明 / マスク)。 */
		ZNPROPERTY() TResourcePtr<ResMaterial> _roadMaterial{};
		/** 地形からの浮かせ量(m。Z ファイト防止)。 */
		ZNPROPERTY() float _roadMeshLift{ 0.05f };
		/** uv.y が 1 進む弧長(m)= テクスチャの繰り返し周期。 */
		ZNPROPERTY() float _roadUvTile{ 4.0f };

		// ---- 川の水面(River.md §2-5)----
		/** River: 水面(帯メッシュ + 川シェーダ)を描く。false = 地形の掘り込みだけ。 */
		ZNPROPERTY() bool _waterSurface{ true };
		/** 水面が「掘る前の地形の高さ」から何 m 下か(0 = 岸と同じ高さ。深さより小さいこと)。 */
		ZNPROPERTY() float _surfaceDrop{ 0.15f };
		/** 流速(m/s。中心線の向き。1.5 以上で急流の泡)。 */
		ZNPROPERTY() float _flowSpeed{ 1.0f };
		/** 散乱色(水の色。線形 RGB)。 */
		ZNPROPERTY() float _waterColorR{ 0.02f };
		ZNPROPERTY() float _waterColorG{ 0.07f };
		ZNPROPERTY() float _waterColorB{ 0.06f };
		/** 水面の粗さ(0 = 鏡)。 */
		ZNPROPERTY() float _waterRoughness{ 0.08f };
		/** 吸収係数(1/m。大きいほど早く色が死ぬ。赤 > 緑 > 青)。 */
		ZNPROPERTY() float _absorptionR{ 0.45f };
		ZNPROPERTY() float _absorptionG{ 0.12f };
		ZNPROPERTY() float _absorptionB{ 0.08f };
		/** さざ波の波長の倍率(1 = 0.6 m 前後)。 */
		ZNPROPERTY() float _rippleScale{ 1.0f };
		/** さざ波の強さ(法線の傾き 0..1)。 */
		ZNPROPERTY() float _rippleStrength{ 0.6f };
		/** 岸の泡の幅(帯の半幅に対する比 0..1)。 */
		ZNPROPERTY() float _foamBankWidth{ 0.18f };
		/** 泡の量(0 = 無し)。 */
		ZNPROPERTY() float _foamStrength{ 1.0f };
	};
}
