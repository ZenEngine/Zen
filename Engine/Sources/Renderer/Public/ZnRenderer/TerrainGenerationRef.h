#pragma once
#include <ZnRenderer/RendererApi.h>

namespace zen
{
	class RenderTerrainSystem;
	class TerrainRenderResource;

	/**
	* 地形 GPU 実体(1 世代)の **保持ハンドル**(ResourceGenerationSwap.md §2.6)。
	* 使っている世代を明示的に保持する = 保持している間その世代は破棄されない。保持者 = TerrainFeature のインスタンス /
	* 編集セッション / 侵食ベイク / 植生・バイオームの結線(WorldData テーブルを CS 定数へ写す)。
	* 破棄条件 = Supersede 済み かつ 保持 0(RenderTerrainSystem::DrainRetired が同期点で判定・翌フレーム末に実破棄)。
	*
	* コピー = 保持 +1、破棄/Reset = −1。**メインスレッド(結線層の同期点)専用**(カウントは非アトミック)。
	* 空のハンドル(既定構築)は何も保持しない = テスト/所有者管理の実体を渡すときに使う。
	*/
	class ZNRENDERER_API TerrainGenerationRef final
	{
	public:
		TerrainGenerationRef() = default;
		TerrainGenerationRef(const TerrainGenerationRef& other);
		TerrainGenerationRef(TerrainGenerationRef&& other) noexcept;
		TerrainGenerationRef& operator=(const TerrainGenerationRef& other);
		TerrainGenerationRef& operator=(TerrainGenerationRef&& other) noexcept;
		~TerrainGenerationRef();

		[[nodiscard]] const TerrainRenderResource* Get() const noexcept { return _resource; }
		[[nodiscard]] explicit operator bool() const noexcept { return _resource != nullptr; }
		/** 保持を手放す(空になる)。 */
		void Reset() noexcept;

	private:
		friend class RenderTerrainSystem;
		TerrainGenerationRef(RenderTerrainSystem& system, const TerrainRenderResource& resource) noexcept;

		RenderTerrainSystem* _system{ nullptr };
		const TerrainRenderResource* _resource{ nullptr };
	};
}
