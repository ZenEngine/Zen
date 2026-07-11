#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	/**
	* レンダラのグローバルサービス(device 寿命で1個)。**device と、シーン非依存の共有資源の所有者**:
	* - <see cref="rhi::Device"/>       : RHI デバイス(生成は合成ルート=EngineLoop、所有をここへ移譲)
	* - <see cref="GpuUploadManager"/>  : GpuOnly リソースへのバッチ転送(staging。Retire/Flush はループが駆動)
	* - <see cref="ShaderLibrary"/>     : コンパイル済みシェーダの供給元
	* - <see cref="MaterialSystem"/>    : 共有 GpuMaterial レコードバッファ(materialId で bindless 引き)
	* - <see cref="RenderPipeline"/>    : 1 view を描くパス構成(現状 Deferred 固定)とライティング PSO
	* 「device 寿命で1個」の不変条件を所有で構造化する(O3DE の RHISystem/RPISystem が device を所有するのと同型)。
	* シーンの中身(mesh/light の features)は <see cref="RenderScene"/> が持つ。
	* ループ(EngineLoop)は本クラスを1つ持つだけでよく、device は GetDevice() で引く。
	* **破棄順**: 本クラスは全 GPU リソース所有者(scene/ResourceManager 等)より後に破棄すること(device が死ぬ)。
	*/
	class ZNRENDERER_API RenderSystem final
	{
	public:
		explicit RenderSystem(std::unique_ptr<rhi::Device> device);
		~RenderSystem(); // out-of-line(unique_ptr<Device> の完全型は .cpp 側)

		RenderSystem(const RenderSystem&) = delete;
		RenderSystem& operator=(const RenderSystem&) = delete;

		[[nodiscard]] rhi::Device& GetDevice() const noexcept { return *_device; }

		[[nodiscard]] GpuUploadManager& GetUploads() noexcept { return _uploads; }
		[[nodiscard]] ShaderLibrary& GetShaderLibrary() noexcept { return _shaders; }
		[[nodiscard]] const ShaderLibrary& GetShaderLibrary() const noexcept { return _shaders; }
		[[nodiscard]] MaterialSystem& GetMaterialSystem() noexcept { return _materials; }
		[[nodiscard]] const MaterialSystem& GetMaterialSystem() const noexcept { return _materials; }
		[[nodiscard]] MaterialShaderCache& GetMaterialShaderCache() noexcept { return _materialShaders; }
		[[nodiscard]] RenderPipeline& GetRenderPipeline() noexcept { return _pipeline; }
		[[nodiscard]] const RenderPipeline& GetRenderPipeline() const noexcept { return _pipeline; }

		/**
		* dev 用の既定(fallback)マテリアルを登録する(**一時的**: 将来レベル/ワールドのロードに置き換える)。
		* 中立グレー(GpuMaterial 既定 baseColor=0.8)+ albedo テクスチャでレコードを合成し、
		* MaterialSystem へ登録 → fallback 宣言 → Upload まで行う。登録したレコードを返す
		* (呼び側=結線層が ResMaterial として ResourceManager へ所有登録する用)。
		* 本物のマテリアルは cook-on-resolve(エディタ→RegisterAssetPath)経路のみで、ここでは合成 fallback だけを扱う。
		* アセットのロード/所有(ResourceManager)は Engine 側の関心なので**ここではやらない**(Renderer は Engine を知らない)。
		*/
		GpuMaterial RegisterDevFallbackMaterial(uint32_t albedoSrvIndex);

	private:
		// 宣言順が初期化順・破棄は逆順: device を先頭に置き、サービス群より後に破棄されるようにする
		// (pipeline は shaders に依存)。
		std::unique_ptr<rhi::Device> _device;
		GpuUploadManager _uploads; // staging 転送(利用者=scene/ブリッジより後・device より前に死ぬ)
		ShaderLibrary _shaders;
		MaterialSystem _materials;
		MaterialShaderCache _materialShaders;
		RenderPipeline _pipeline;
	};
}
