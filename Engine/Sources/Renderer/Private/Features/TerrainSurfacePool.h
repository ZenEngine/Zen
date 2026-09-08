#pragma once
#include <ZnRenderer/TerrainSurfaceComposeRef.h> // kTerrainSurface* 定数
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* ノード 1 個ぶんの地表合成テクスチャ(Docs/Design/TerrainSurfaceComposite.md §2.2)。
	* 514² × 3 面(Albedo RGBA8 / Normal RG8 / Surface RGBA8)。段階 A1 は mip 0 のみ(SPD mip は A3)。
	*/
	struct TerrainSurfaceSet final
	{
		rhi::TextureHandle albedo{};
		rhi::TextureHandle normal{};
		rhi::TextureHandle params{};
		uint32_t albedoSrv{ 0xFFFFFFFFu };
		uint32_t normalSrv{ 0xFFFFFFFFu };
		uint32_t paramsSrv{ 0xFFFFFFFFu };
		bool initialized{ false }; // 一度でも合成 CS が書いた(RenderGraph import の現在状態 = SrvPixel)

		[[nodiscard]] bool IsValid() const noexcept { return albedo.IsValid(); }
	};

	/** 合成テクスチャの貸与プール(頂点バッファ pool と同じ: cut から外れたノードのセットを再利用)。 */
	class TerrainSurfacePool final
	{
	public:
		explicit TerrainSurfacePool(rhi::Device& device) : _device{ device } {}
		~TerrainSurfacePool();
		TerrainSurfacePool(const TerrainSurfacePool&) = delete;
		TerrainSurfacePool& operator=(const TerrainSurfacePool&) = delete;

		[[nodiscard]] TerrainSurfaceSet Acquire();
		void Release(TerrainSurfaceSet& set);
		[[nodiscard]] uint32_t CreatedCount() const noexcept { return _created; }

	private:
		rhi::Device& _device;
		std::vector<TerrainSurfaceSet> _free{};
		uint32_t _created{ 0 };
	};
}
