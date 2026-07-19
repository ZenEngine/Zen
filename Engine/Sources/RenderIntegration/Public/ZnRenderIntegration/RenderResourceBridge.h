#pragma once
#include <ZnRenderIntegration/RenderIntegrationApi.h>
#include <ZnRenderer/MeshFeature.h> // MeshMaterialBinding(結線レコード)
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Misc/Guid.h>
#include <memory>

namespace zen
{
	class GpuUploadManager;
	class MaterialBindingCache;
	class MeshRenderCache;
	class RenderScene;
	class ResMaterial;
	class ResSkinnedMesh;
	class ResStaticMesh;
	class ResTexture;
	class ResourceManager;
	class SkinnedMeshRenderCache;
	class SkinnedMeshRenderResource;
	class StaticMeshRenderResource;
	class TextureRenderCache;
	class TextureRenderResource;

	/**
	* **Guid→GPU 実体のブリッジ**(結線層の中核)。Engine の Res* は純 CPU データで Renderer を知らず、
	* GPU 化(頂点/インデックスバッファ・テクスチャ+SRV・マテリアル結線)は全てここが担う。
	* 同じアセットのインスタンスは 1 GPU 実体を共有する。
	*
	* hot-reload: `Invalidate*` はエントリを retire 列へ移すだけ(即破棄しない)。呼び側(binder)が
	* 同一呼び出し内で使用箇所を再バインドし、旧実体は `EndFrame`(フレーム末)で Destroy される
	* (GPU 実体の解放はさらに RHI の遅延破棄がフェンスで守る=インフライト安全)。
	*
	* 所有は EngineLoop(device より先に破棄)。RenderSceneBinder(コンポーネント同期)と
	* DevContent(fallback 合成)が消費する。
	*/
	class ZNRENDERINTEGRATION_API RenderResourceBridge final
	{
	public:
		RenderResourceBridge(ResourceManager& resources, RenderScene& scene,
			rhi::Device& device, GpuUploadManager& uploads);
		~RenderResourceBridge();

		RenderResourceBridge(const RenderResourceBridge&) = delete;
		RenderResourceBridge& operator=(const RenderResourceBridge&) = delete;

		/** メッシュ CPU データ → GPU 実体(Guid キャッシュ)。データ無し/生成失敗は nullptr。 */
		[[nodiscard]] const StaticMeshRenderResource* ResolveMesh(const ResStaticMesh& mesh);

		/** スキンメッシュ CPU データ → GPU 実体(Guid キャッシュ)。データ無し/生成失敗は nullptr。 */
		[[nodiscard]] const SkinnedMeshRenderResource* ResolveSkinnedMesh(const ResSkinnedMesh& mesh);

		/** テクスチャ CPU ピクセル → GPU 実体+bindless SRV(Guid キャッシュ)。失敗は nullptr。 */
		[[nodiscard]] const TextureRenderResource* ResolveTexture(const ResTexture& texture);

		/** マテリアル → 描画結線 {PSO, パラメータオフセット, RT 近似}(Guid キャッシュ・SRV 焼き込み込み)。 */
		[[nodiscard]] MeshMaterialBinding ResolveMaterial(const Guid& guid, const ResMaterial& material);

		/** 既定マテリアル結線(未割当/未解決 slot 用)。 */
		[[nodiscard]] MeshMaterialBinding FallbackMaterial() const;

		//--- hot-reload(retire へ移すのみ。true = エントリがあった=呼び側が使用箇所を再バインドする)。
		bool InvalidateMesh(const Guid& guid);
		bool InvalidateSkinnedMesh(const Guid& guid);
		bool InvalidateTexture(const Guid& guid);
		bool InvalidateMaterialBinding(const Guid& guid);

		/** retire 済みの旧 GPU 実体を破棄する(フレーム末に 1 回。EngineLoop が呼ぶ)。 */
		void EndFrame();

	private:
		std::unique_ptr<MeshRenderCache> _meshes;
		std::unique_ptr<SkinnedMeshRenderCache> _skinnedMeshes;
		std::unique_ptr<TextureRenderCache> _textures;
		std::unique_ptr<MaterialBindingCache> _materials;
	};
}
