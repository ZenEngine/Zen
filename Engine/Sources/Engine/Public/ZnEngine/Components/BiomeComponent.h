#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResBiome.h> // TResourcePtr<ResBiome> は kTypeId/基底に完全型が要る
#include <cstdint>

namespace zen
{
	/**
	* 植生セットの実行時生成(Docs/Design/ProceduralLandscape.md §5.1 / §7 Runtime tier = 草・落葉・小石・フィラー)。
	* 型名 BiomeComponent / ResBiome は保存互換のため据え置き(中身は植生セット = エディタの VegetationSetAsset。
	* 「バイオーム」= 空間の意味はプロジェクトのバイオーム表で、植生セットがどのバイオームに生えるかを名前で指す)。
	* 参照する植生セットの Runtime tier レイヤーを、World 内の地形(最初の TerrainComponent)の WorldData に対して
	* カメラ周辺(GenerationRadius)で GPU 生成する(結線層 BiomeRuntimeRenderBinder → FoliageFeature の viability モード。
	* 1 レイヤー × 1 種 = 1 範囲。CPU に個体は無い)。Baked tier の層は zen bake-placement の入力で、ここでは無視する。
	* 焼き個体との排他は WorldData の Occupancy 層(焼きが書く)を viability に掛ける近似(§7)。
	*/
	ZNCLASS(RequireComponent = TransformComponent, AddComponentMenu = "Landscape/Vegetation Set (Runtime)")
	class ZNENGINE_API BiomeComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const TResourcePtr<ResBiome>& Biome() const noexcept { return _biome; }
		void SetBiome(TResourcePtr<ResBiome> biome) noexcept { _biome = biome; MarkChanged(); }

		[[nodiscard]] float GenerationRadius() const noexcept { return _generationRadius; }
		void SetGenerationRadius(float value) noexcept { _generationRadius = value; MarkChanged(); }
		[[nodiscard]] float CullDistance() const noexcept { return _cullDistance; }
		void SetCullDistance(float value) noexcept { _cullDistance = value; MarkChanged(); }
		[[nodiscard]] float FadeWidth() const noexcept { return _fadeWidth; }
		void SetFadeWidth(float value) noexcept { _fadeWidth = value; MarkChanged(); }
		[[nodiscard]] int32_t MaxInstancesPerLayer() const noexcept { return _maxInstancesPerLayer; }
		void SetMaxInstancesPerLayer(int32_t value) noexcept { _maxInstancesPerLayer = value; MarkChanged(); }
		[[nodiscard]] int32_t Seed() const noexcept { return _seed; }
		void SetSeed(int32_t value) noexcept { _seed = value; MarkChanged(); }
		[[nodiscard]] float WindStrengthScale() const noexcept { return _windStrengthScale; }
		[[nodiscard]] float WindSpeedScale() const noexcept { return _windSpeedScale; }
		[[nodiscard]] float ImpostorDistance() const noexcept { return _impostorDistance; }
		[[nodiscard]] float ImpostorFadeWidth() const noexcept { return _impostorFadeWidth; }

	private:
		ZNPROPERTY() TResourcePtr<ResBiome> _biome{ nullptr };
		/** カメラ追従の生成円(m)。 */
		ZNPROPERTY() float _generationRadius{ 96.0f };
		ZNPROPERTY() float _cullDistance{ 0.0f };
		ZNPROPERTY() float _fadeWidth{ 10.0f };
		/** 1 レイヤー(× 種)あたりの予約セル上限(格子の一辺を縮めて守る)。 */
		ZNPROPERTY() int32_t _maxInstancesPerLayer{ 16384 };
		ZNPROPERTY() int32_t _seed{ 1 };
		ZNPROPERTY() float _windStrengthScale{ 1.0f };
		ZNPROPERTY() float _windSpeedScale{ 1.0f };
		ZNPROPERTY() float _impostorDistance{ 0.0f };
		ZNPROPERTY() float _impostorFadeWidth{ 10.0f };
	};
}
