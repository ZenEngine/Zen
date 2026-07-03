#pragma once
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Matrix44.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class ShaderLibrary;

	/**
	* メッシュ描画の FeatureProcessor(O3DE RPI 流)。view ごとに DrawPacket を提出する。描画技術(pipeline)のみ自前。
	* インスタンスは **render resource を参照**(geometry は所有しない)。資産(`StaticMeshAsset`)とその寿命は
	* 上位(合成ルート/将来の ResourceManager)が持ち、合成ルートが `asset->RenderResource()` を `AddMeshInstance` に渡す。
	* renderer は Asset(Engine 層)を知らず Resource(RenderCore/Renderer 層)だけ扱う(循環回避 + 規約「app=Asset, renderer=Resource」)。
	*/
	class MeshFeature final : public IRenderFeature
	{
	public:
		MeshFeature(rhi::Device& device, ShaderLibrary& shaders);
		~MeshFeature() override;

		/**
		* mesh インスタンスを登録する。`mesh`(render resource)は**非所有参照**(呼び側が寿命を保証)。
		* `slotMaterialIds[materialSlot]` = 共有バッファ内の materialId(slot→material の結線)。
		* マテリアルは共有バッファ(`SetMaterialBuffer`)を materialId で bindless 引きする(feature は非所有)。
		*/
		void AddMeshInstance(const StaticMeshRenderResource& mesh, std::vector<uint32_t> slotMaterialIds, const Matrix44f& transform);

		/** 共有 GpuMaterial バッファの bindless SRV index(MaterialSystem が所有・合成ルートが設定)。 */
		void SetMaterialBuffer(uint32_t srvIndex) { _materialBufferSrv = srvIndex; }

		void CollectDrawPackets(RenderView& view) override;

	private:
		struct MeshInstance final
		{
			const StaticMeshRenderResource* mesh{ nullptr };  // 非所有(asset が所有)
			std::vector<uint32_t> slotMaterialIds{};          // materialSlot → 共有バッファの materialId
			Matrix44f transform{ Matrix44f::Identity };
		};

		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		uint32_t _materialBufferSrv{ rhi::InvalidBindlessIndex }; // 共有マテリアルバッファ(MaterialSystem 所有)
		std::vector<MeshInstance> _instances{};
	};
}
