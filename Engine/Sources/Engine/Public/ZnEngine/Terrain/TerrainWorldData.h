#pragma once
// 地形 WorldData の CPU 側サンプラ(Docs/Design/ProceduralLandscape.md §4.2 ITerrainWorldData::Sample)。
// GPU 側 = ZnShaders/Terrain/WorldData.slang(同じノード探索・同じ双一次・同じ境界規則)。
// cook が量子化した整数(u16/u8)をそのまま返す口と、双一次の float を返す口の両方を持つ。
// ノード bulk は遅延読み(初回アクセスでノード単位に常駐)。
#include <ZnEngine/EngineApi.h>
#include <ZnTerrainCook/WorldDataBuild.h>
#include <ZnCore/Math/Vector3.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace zen
{
	class ResTerrain;

	/**
	* 読み出す層(GPU 側の行スロット = ZnShaders.Terrain.WorldData の kTerrainWorldDataSlot* と同じ並び。
	* PlacementWorldDataLayer(PlacementCook)とも同値)。Height 以外は u8。
	*/
	enum class TerrainWorldDataSlot : uint32_t
	{
		Height = 0,     // u16(R16_UNORM)
		Slope = 1,      // u8
		Curvature = 2,  // u8
		MaterialId = 3, // u8
		Flow = 4,
		Occlusion = 5,
		DistanceWater = 6,
		DistanceRoad = 7,
		DistanceObject = 8,
		Occupancy = 9,
		Paint0 = 10,
		Paint1 = 11,
		Paint2 = 12,
		Paint3 = 13,
		BiomeId = 14,
		BiomeWeight = 15,
		Relief = 16,      // u8(128 中心)
		SunExposure = 17, // u8
		Count = 18,
	};
	inline constexpr uint32_t kTerrainWorldDataSlotCount{ static_cast<uint32_t>(TerrainWorldDataSlot::Count) };

	/** u8 スロット → cook 層(TerrainNodeRecord の chunk)。Height / MaterialId は該当なし = false。 */
	[[nodiscard]] constexpr bool TerrainWorldDataLayerForSlot(TerrainWorldDataSlot slot, TerrainWorldDataLayer& out) noexcept
	{
		switch (slot)
		{
		case TerrainWorldDataSlot::Slope: out = TerrainWorldDataLayer::Slope; return true;
		case TerrainWorldDataSlot::Curvature: out = TerrainWorldDataLayer::Curvature; return true;
		case TerrainWorldDataSlot::Flow: out = TerrainWorldDataLayer::Flow; return true;
		case TerrainWorldDataSlot::Occlusion: out = TerrainWorldDataLayer::Occlusion; return true;
		case TerrainWorldDataSlot::DistanceWater: out = TerrainWorldDataLayer::DistanceWater; return true;
		case TerrainWorldDataSlot::DistanceRoad: out = TerrainWorldDataLayer::DistanceRoad; return true;
		case TerrainWorldDataSlot::DistanceObject: out = TerrainWorldDataLayer::DistanceObject; return true;
		case TerrainWorldDataSlot::Occupancy: out = TerrainWorldDataLayer::Occupancy; return true;
		case TerrainWorldDataSlot::Paint0: out = TerrainWorldDataLayer::Paint0; return true;
		case TerrainWorldDataSlot::Paint1: out = TerrainWorldDataLayer::Paint1; return true;
		case TerrainWorldDataSlot::Paint2: out = TerrainWorldDataLayer::Paint2; return true;
		case TerrainWorldDataSlot::Paint3: out = TerrainWorldDataLayer::Paint3; return true;
		case TerrainWorldDataSlot::BiomeId: out = TerrainWorldDataLayer::BiomeId; return true;
		case TerrainWorldDataSlot::BiomeWeight: out = TerrainWorldDataLayer::BiomeWeight; return true;
		case TerrainWorldDataSlot::Relief: out = TerrainWorldDataLayer::Relief; return true;
		case TerrainWorldDataSlot::SunExposure: out = TerrainWorldDataLayer::SunExposure; return true;
		default: return false;
		}
	}

	class ZNENGINE_API TerrainWorldData final
	{
	public:
		TerrainWorldData(const ResTerrain& terrain, const Vector3f& terrainTranslation);
		[[nodiscard]] bool IsValid() const noexcept { return _valid; }
		[[nodiscard]] bool HasSlot(TerrainWorldDataSlot slot) const noexcept;

		/**
		* ワールド XZ を段 lod のノードとノード内テクセル([0,256])へ写す。範囲外は false。
		* GPU の TerrainWorldDataLocate と同値。
		*/
		[[nodiscard]] bool Locate(float x, float z, uint32_t lod, uint32_t& outNodeIndex, float& outTexelX, float& outTexelZ) const noexcept;

		/** 整数テクセル読み(最近傍。u16 は高さ、u8 は各層の量子化値)。層無し/範囲外は false。 */
		[[nodiscard]] bool LoadTexel(TerrainWorldDataSlot slot, uint32_t nodeIndex, uint32_t i, uint32_t j, uint32_t& outValue) const;
		/** UNORM 双一次(0..1)。GPU の SampleTerrainWorldDataUnorm と同値。 */
		[[nodiscard]] bool SampleUnorm(TerrainWorldDataSlot slot, float x, float z, uint32_t lod, float& outValue) const;
		/** 高さ(m。entity の平行移動込み)。 */
		[[nodiscard]] bool SampleHeight(float x, float z, uint32_t lod, float& outY) const;
		/** 傾斜(度)。 */
		[[nodiscard]] bool SampleSlopeDegrees(float x, float z, uint32_t lod, float& outDegrees) const;
		/** 曲率(WorldDataBuild.h の単位)。 */
		[[nodiscard]] bool SampleCurvature(float x, float z, uint32_t lod, float& outCurvature) const;

		[[nodiscard]] uint32_t NodeIndex(uint32_t lod, uint32_t gx, uint32_t gz) const noexcept;

	private:
		const std::vector<uint8_t>* NodeBytes(TerrainWorldDataSlot slot, uint32_t nodeIndex) const;

		const ResTerrain& _terrain;
		Vector3f _translation;
		uint32_t _sectorsX{ 0 };
		uint32_t _sectorsZ{ 0 };
		uint32_t _lodCount{ 0 };
		uint32_t _nodeCount{ 0 };
		float _spacing{ 0.5f };
		float _sectorSize{ 128.0f };
		float _originX{ 0.0f };
		float _originZ{ 0.0f };
		float _heightOffset{ 0.0f };
		float _heightScale{ 1.0f };
		bool _valid{ false };
		mutable std::unordered_map<uint64_t, std::vector<uint8_t>> _cache{}; // (slot << 32 | node) → bulk(空 = 無し)
	};
}
