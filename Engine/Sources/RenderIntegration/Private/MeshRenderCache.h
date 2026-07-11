#pragma once
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	class GpuUploadManager; // ZnRenderCore/GpuUploadManager.h

	/**
	* Guid → メッシュ GPU 実体(`StaticMeshRenderResource`)のブリッジキャッシュ。
	* Engine の `ResStaticMesh` は CPU データのみを持ち、GPU 化はここが担う(Engine は Renderer を
	* 知らない)。同じアセットのインスタンスは 1 GPU 実体を共有する。
	*
	* hot-reload: `Invalidate(guid)` はエントリを retire 列へ移すだけ(即破棄しない)。呼び側(binder)が
	* 同一呼び出し内で全インスタンスを新実体へ再バインドし、旧実体は `DrainRetired`(フレーム末)で
	* Destroy される(GPU 実体の解放はさらに RHI の遅延破棄がフェンスで守る=インフライト安全)。
	*/
	class MeshRenderCache final
	{
	public:
		MeshRenderCache(rhi::Device& device, GpuUploadManager& uploads);
		~MeshRenderCache();

		MeshRenderCache(const MeshRenderCache&) = delete;
		MeshRenderCache& operator=(const MeshRenderCache&) = delete;

		/**
		* ResStaticMesh(CPU データ)から GPU 実体を解決する(Guid キャッシュ)。
		* CPU データ無し/GPU 生成失敗は nullptr(呼び側は未解決として扱う)。
		*/
		[[nodiscard]] const StaticMeshRenderResource* Resolve(const ResStaticMesh& mesh);

		/** エントリを retire 列へ移す(hot-reload)。true = エントリがあった(呼び側が再バインドする)。 */
		bool Invalidate(const Guid& guid);

		/** retire 済みの旧実体を破棄する(フレーム末に 1 回)。 */
		void DrainRetired();

	private:
		rhi::Device& _device;
		GpuUploadManager& _uploads;
		// 手続き資産(無効 Guid)は現状メッシュには無い。現れたら合成キーを導入する(Guid{} 衝突回避)。
		std::unordered_map<Guid, std::unique_ptr<StaticMeshRenderResource>> _entries{};
		std::vector<std::unique_ptr<StaticMeshRenderResource>> _retired{};
	};
}
