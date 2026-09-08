#pragma once
// 植生散布の Engine 側(Foliage.md M7): 地形(ResTerrain)を高さ場として問い合わせるサンプラ。
// 生成そのもの(格子・ハッシュ・CPU 参照実装)は RenderCore の FoliageScatterGen.h(GPU 生成と共有)。
#include <ZnEngine/EngineApi.h>
#include <ZnRenderCore/FoliageScatterGen.h>
#include <ZnCore/Math/Vector3.h>

#include <cstdint>
#include <vector>

namespace zen
{
	class ResTerrain;

	/**
	* ResTerrain の物理高さ(LOD0 全セクタ float32 257²)を双一次補間するサンプラ。座標系は
	* WorldPhysicsAttachment::TryBindTerrain と同じ(x = translation.x + originX + (gridX*256 + i)·spacing)。
	*/
	class ZNENGINE_API TerrainHeightSampler final : public ITerrainHeightSampler
	{
	public:
		TerrainHeightSampler(const ResTerrain& terrain, const Vector3f& terrainTranslation);
		[[nodiscard]] bool IsValid() const noexcept { return _valid; }
		[[nodiscard]] bool Sample(float x, float z, float& outY, Vector3f& outNormal) const override;
		/** 高さだけ(法線不要のとき。範囲外・穴は false)。 */
		[[nodiscard]] bool Height(float x, float z, float& outY) const;

	private:
		const ResTerrain& _terrain;
		Vector3f _translation;
		std::vector<int32_t> _sectorOrdinal{}; // gridZ * sectorsX + gridX → physics bulk のセクタ番号(-1 = 無し)
		uint32_t _sectorsX{ 0 };
		uint32_t _sectorsZ{ 0 };
		float _spacing{ 0.5f };
		float _originX{ 0.0f };
		float _originY{ 0.0f };
		float _originZ{ 0.0f };
		bool _valid{ false };
	};
}
