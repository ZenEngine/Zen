#pragma once
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnRenderer/SkinnedMeshRenderResource.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	class GpuUploadManager;

	/**
	* Guid → スキンメッシュ GPU 実体(`SkinnedMeshRenderResource`)のブリッジキャッシュ。
	* MeshRenderCache と同形(Resolve=Guid キャッシュ / Invalidate=retire / DrainRetired=フレーム末破棄)。
	*/
	class SkinnedMeshRenderCache final
	{
	public:
		SkinnedMeshRenderCache(rhi::Device& device, GpuUploadManager& uploads)
			: _device{ device }, _uploads{ uploads }
		{
		}
		~SkinnedMeshRenderCache();

		SkinnedMeshRenderCache(const SkinnedMeshRenderCache&) = delete;
		SkinnedMeshRenderCache& operator=(const SkinnedMeshRenderCache&) = delete;

		[[nodiscard]] const SkinnedMeshRenderResource* Resolve(const ResSkinnedMesh& mesh);

		bool Invalidate(const Guid& guid);
		void DrainRetired();

	private:
		rhi::Device& _device;
		GpuUploadManager& _uploads;
		std::unordered_map<Guid, std::unique_ptr<SkinnedMeshRenderResource>> _entries{};
		std::vector<std::unique_ptr<SkinnedMeshRenderResource>> _retired{};
	};
}
