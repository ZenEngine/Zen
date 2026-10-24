#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResStaticMesh.h> // TResourcePtr<ResStaticMesh> は kTypeId/基底に完全型が要る
#include <ZnEngine/Assets/ResTexture.h>    // 密度マップ
#include <cstdint>

namespace zen
{
	/**
	* 植生の散布(Foliage.md M7 第 1 版 = CPU 決定的生成)。entity 位置を中心とする半径内に StaticMesh を
	* 密度・seed から決定的に散布し、地形(World 内の最初の TerrainComponent)の高さへ接地する。
	* 描画は RenderSceneBinder → FoliageScatterRenderBinder が 1 本ずつ MeshFeature インスタンスとして積む
	* (メッシュレット経路 = カリング/連続 LOD/風は通常メッシュと同じ)。衝突は持たない(v1)。
	* 生成は (seed, ワールド格子セル) のハッシュだけの関数 = 中心を動かしても同じセルの木は同じ場所に残る。
	*/
	ZNCLASS(RequireComponent = TransformComponent, AddComponentMenu = "Landscape/Foliage Scatter")
	class ZNENGINE_API FoliageScatterComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const TResourcePtr<ResStaticMesh>& Mesh() const noexcept { return _mesh; }
		void SetMesh(TResourcePtr<ResStaticMesh> mesh) noexcept { _mesh = mesh; MarkChanged(); }

		[[nodiscard]] float Radius() const noexcept { return _radius; }
		void SetRadius(float radius) noexcept { _radius = radius; MarkChanged(); }
		[[nodiscard]] float Density() const noexcept { return _density; }
		void SetDensity(float density) noexcept { _density = density; MarkChanged(); }
		[[nodiscard]] int32_t Seed() const noexcept { return _seed; }
		void SetSeed(int32_t seed) noexcept { _seed = seed; MarkChanged(); }
		[[nodiscard]] float MinScale() const noexcept { return _minScale; }
		void SetMinScale(float value) noexcept { _minScale = value; MarkChanged(); }
		[[nodiscard]] float MaxScale() const noexcept { return _maxScale; }
		void SetMaxScale(float value) noexcept { _maxScale = value; MarkChanged(); }
		[[nodiscard]] bool RandomYaw() const noexcept { return _randomYaw; }
		void SetRandomYaw(bool value) noexcept { _randomYaw = value; MarkChanged(); }
		[[nodiscard]] bool AlignToTerrain() const noexcept { return _alignToTerrain; }
		void SetAlignToTerrain(bool value) noexcept { _alignToTerrain = value; MarkChanged(); }
		[[nodiscard]] float SlopeLimitDegrees() const noexcept { return _slopeLimitDegrees; }
		void SetSlopeLimitDegrees(float value) noexcept { _slopeLimitDegrees = value; MarkChanged(); }
		[[nodiscard]] float SinkDepth() const noexcept { return _sinkDepth; }
		void SetSinkDepth(float value) noexcept { _sinkDepth = value; MarkChanged(); }
		[[nodiscard]] int32_t MaxInstances() const noexcept { return _maxInstances; }
		void SetMaxInstances(int32_t value) noexcept { _maxInstances = value; MarkChanged(); }
		[[nodiscard]] const TResourcePtr<ResTexture>& DensityMap() const noexcept { return _densityMap; }
		void SetDensityMap(TResourcePtr<ResTexture> texture) noexcept { _densityMap = texture; MarkChanged(); }
		[[nodiscard]] float CullDistance() const noexcept { return _cullDistance; }
		void SetCullDistance(float value) noexcept { _cullDistance = value; MarkChanged(); }
		[[nodiscard]] float FadeWidth() const noexcept { return _fadeWidth; }
		void SetFadeWidth(float value) noexcept { _fadeWidth = value; MarkChanged(); }
		[[nodiscard]] float GenerationRadius() const noexcept { return _generationRadius; }
		void SetGenerationRadius(float value) noexcept { _generationRadius = value; MarkChanged(); }
		[[nodiscard]] float WindStrengthScale() const noexcept { return _windStrengthScale; }
		void SetWindStrengthScale(float value) noexcept { _windStrengthScale = value; MarkChanged(); }
		[[nodiscard]] float WindSpeedScale() const noexcept { return _windSpeedScale; }
		void SetWindSpeedScale(float value) noexcept { _windSpeedScale = value; MarkChanged(); }
		[[nodiscard]] float ImpostorDistance() const noexcept { return _impostorDistance; }
		void SetImpostorDistance(float value) noexcept { _impostorDistance = value; MarkChanged(); }
		[[nodiscard]] float ImpostorFadeWidth() const noexcept { return _impostorFadeWidth; }
		void SetImpostorFadeWidth(float value) noexcept { _impostorFadeWidth = value; MarkChanged(); }

	private:
		// 散布するメッシュ(木・低木・岩)。AggregateLod 付きの植生メッシュなら風も効く。
		ZNPROPERTY() TResourcePtr<ResStaticMesh> _mesh{ nullptr };
		// 散布半径(m)。
		ZNPROPERTY() float _radius{ 30.0f };
		// 密度(100 m² あたりの本数)。
		ZNPROPERTY() float _density{ 2.0f };
		// 乱数 seed(同じ seed・同じ場所 = 同じ配置)。
		ZNPROPERTY() int32_t _seed{ 1 };
		ZNPROPERTY() float _minScale{ 0.8f };
		ZNPROPERTY() float _maxScale{ 1.2f };
		// Y 軸まわりのランダム回転。
		ZNPROPERTY() bool _randomYaw{ true };
		// World 内の TerrainComponent の高さへ接地する(無ければ entity の高さの平面)。
		ZNPROPERTY() bool _alignToTerrain{ true };
		// 地形の傾斜がこの角度(度)を超える場所には置かない。
		ZNPROPERTY() float _slopeLimitDegrees{ 35.0f };
		// 接地の埋め込み(m)。根元の浮きを隠す。
		ZNPROPERTY() float _sinkDepth{ 0.05f };
		// 1 コンポーネントの上限本数(GPU 予約スロット数の安全弁。カメラ追従格子ではカメラ近傍の本数)。
		ZNPROPERTY() int32_t _maxInstances{ 4096 };
		// 密度マップ(R = 採用確率 0..1。散布正方 [中心±半径]² に貼る。無ければ一様)。
		// 密度マップは植生の配置シェーダがクランプを通らずに全 mip を読む = 依存解決の時点で全 mip の常駐を求める。
		ZNPROPERTY(FullMipResidency) TResourcePtr<ResTexture> _densityMap{ nullptr };
		// カメラからこの距離(m)を超えた個体は置かない(0 = 無制限)。内側 FadeWidth でディザフェード。
		ZNPROPERTY() float _cullDistance{ 0.0f };
		ZNPROPERTY() float _fadeWidth{ 10.0f };
		// カメラ追従の生成円(m。0 = 散布円全体を静的に生成)。大きな森はこれで近傍だけ実体化する。
		ZNPROPERTY() float _generationRadius{ 0.0f };
		// 風のプロファイル(M8): 強さ/速さの倍率(木 1.0 / 低木 0.6 / 草 1.5 のように種類で変える)。
		ZNPROPERTY() float _windStrengthScale{ 1.0f };
		ZNPROPERTY() float _windSpeedScale{ 1.0f };
		// 八面体インポスタ(M6): この距離(m)より遠い個体はビルボードで描く(0 = 使わない)。±FadeWidth/2 で補完ディザ。
		ZNPROPERTY() float _impostorDistance{ 0.0f };
		ZNPROPERTY() float _impostorFadeWidth{ 10.0f };
	};
}
