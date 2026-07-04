#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/SlotMap.h>
#include <ZnCore/Math/Matrix44.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class ShaderLibrary;
	class MaterialSystem;

	/** MeshFeature が保持する 1 インスタンス(POD レコード。GPUScene 化の際はこのままバッファレコードへ寄せる)。 */
	struct MeshInstance final
	{
		const StaticMeshRenderResource* mesh{ nullptr };  // 非所有(ResourceManager 側の資産が所有)
		std::vector<uint32_t> slotMaterialIds{};          // materialSlot → 共有バッファの materialId
		Matrix44f transform{ Matrix44f::Identity };
	};

	/** MeshFeature 内の 1 インスタンスを指す安定ハンドル(index+version)。取得側(WorldRenderBinding)が保持する。 */
	using MeshHandle = dod::slot_map_key64<MeshInstance>;

	/**
	* メッシュ描画の FeatureProcessor(O3DE RPI 流)。view ごとに DrawPacket を提出する。描画技術(pipeline)のみ自前。
	* インスタンスは**保持型**: Acquire/SetTransform/SetMesh/Release のハンドル API で増分更新される
	* (旧 full-replace=毎フレーム Clear+全追加は廃止)。毎フレームの仕事は保持データからの DrawPacket 収集のみ。
	* インスタンスは **render resource を参照**(geometry は所有しない)。資産とその寿命は上位(ResourceManager)が
	* 持つ。renderer は Asset(Engine 層)を知らず Resource(RenderCore/Renderer 層)だけ扱う(循環回避 +
	* 規約「app=Asset, renderer=Resource」)。
	*/
	class ZNRENDERER_API MeshFeature final : public IRenderFeature
	{
	public:
		MeshFeature(rhi::Device& device, ShaderLibrary& shaders);
		~MeshFeature() override;

		/**
		* mesh インスタンスを登録し、以後の更新/解除に使う安定ハンドルを返す。`mesh`(render resource)は
		* **非所有参照**(呼び側が寿命を保証)。`slotMaterialIds[materialSlot]` = 共有バッファ内の materialId。
		*/
		[[nodiscard]] MeshHandle AcquireMesh(
			const StaticMeshRenderResource& mesh, std::vector<uint32_t> slotMaterialIds, const Matrix44f& transform);

		/** 変換だけを更新する(transform 編集の高頻度経路)。無効ハンドルは no-op。 */
		void SetTransform(MeshHandle handle, const Matrix44f& transform);

		/** 参照 mesh と slot 結線を差し替える(参照アセット変更)。無効ハンドルは no-op。 */
		void SetMesh(MeshHandle handle, const StaticMeshRenderResource& mesh, std::vector<uint32_t> slotMaterialIds);

		/** インスタンスを外す(component 破棄/detach)。無効ハンドルは no-op(冪等)。 */
		void ReleaseMesh(MeshHandle handle);

		/**
		* 共有 GpuMaterial バッファの所有者(MaterialSystem・非所有参照)。SRV index は **record 時に毎フレーム
		* pull する**(index をキャッシュすると、バッファ再生成=SRV 変化で stale index を焼き込み
		* 無効 descriptor 読み → DEVICE_HUNG になる。ライトが RenderViewport から pull されるのと同じ規約)。
		*/
		void SetMaterialSystem(const MaterialSystem* materials) { _materials = materials; }

		void CollectDrawPackets(RenderView& view) override;

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		const MaterialSystem* _materials{ nullptr }; // 共有マテリアルバッファ(非所有。SRV は毎フレーム pull)
		dod::slot_map<MeshInstance> _instances{};    // 保持型(handle で増分更新)
	};
}
