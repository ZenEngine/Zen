#pragma once
#include <ZnRenderer/GpuMaterial.h>
#include <ZnCore/Misc/Guid.h>
#include <cstdint>

namespace zen
{
	/** materialId(共有マテリアルバッファ内 index)の無効値。MaterialSystem 登録前。 */
	inline constexpr uint32_t kInvalidMaterialId{ 0xFFFFFFFFu };

	/**
	* 固定 PBR マテリアル資産(Asset 層)。per-material の **`GpuMaterial` レコード(1:1 resource)** を産出する。
	* 共有リソース(PSO / shader / sampler)は持たない。テクスチャ参照は後段(現状 invalid index)。
	* GPU 上のレコード実体は MaterialSystem の共有バッファに置かれ、その index が `_materialId`。
	* (今回は骨格。直列化/Load・テクスチャ Guid 解決・グラフ材質は次段。)
	*/
	class MaterialAsset final
	{
	public:
		/** GpuMaterial レコードから資産を作る(palette/cook データ等)。 */
		[[nodiscard]] static MaterialAsset FromRecord(const Guid& guid, const GpuMaterial& record)
		{
			MaterialAsset asset{};
			asset._guid = guid;
			asset._record = record;
			return asset;
		}

		[[nodiscard]] const GpuMaterial& Record() const { return _record; }
		[[nodiscard]] const Guid& SourceGuid() const { return _guid; }

		/** MaterialSystem 登録で得た materialId(共有バッファ index)。 */
		[[nodiscard]] uint32_t MaterialId() const { return _materialId; }
		void SetMaterialId(uint32_t id) { _materialId = id; }

	private:
		Guid _guid{};
		GpuMaterial _record{};
		uint32_t _materialId{ kInvalidMaterialId };
	};
}
