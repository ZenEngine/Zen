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
	class MaterialSystem;

	/**
	* materialSlot 1 つ分のマテリアル結線。結線層(RenderSceneBinder)が ResMaterial から解決する:
	*  - pipeline    : マテリアルシェーダの PSO(MaterialShaderCache 所有。既定マテリアルは DefaultPipeline)
	*  - paramOffset : 共有マテリアルパラメータバッファ内のブロック先頭(bytes)
	*/
	struct MeshMaterialBinding final
	{
		rhi::PipelineHandle pipeline{};
		uint32_t paramOffset{ 0 };
		/**
		* レイトレースのヒットシェーディング用アルベドテクスチャ(bindless SRV。無効=定数色)。
		* ラスタの正確なマテリアル評価(生成シェーダ)はレイでは実行できないため、近似として持つ。
		*/
		uint32_t rtAlbedoTextureSrv{ 0xFFFFFFFFu };
		/**
		* paramOffset のブロックが既定マテリアルレイアウト(DefaultMaterialParams=GpuMaterial 32B)か。
		* true ならレイのヒットシェーディング(パストレーサ)がフル PBR パラメータを読める。
		* 生成シェーダのマテリアルはレイアウト不明のため false(albedo 近似のみ)。
		*/
		bool rtDefaultMaterialLayout{ false };
	};

	/** MeshFeature が保持する 1 インスタンス(POD レコード。GPUScene 化の際はこのままバッファレコードへ寄せる)。 */
	struct MeshInstance final
	{
		const StaticMeshRenderResource* mesh{ nullptr };   // 非所有(ResourceManager 側の資産が所有)
		std::vector<MeshMaterialBinding> slotMaterials{};  // materialSlot → {PSO, パラメータオフセット}
		Matrix44f transform{ Matrix44f::Identity };
		Matrix44f prevTransform{ Matrix44f::Identity };    // 前フレームの transform(TAA velocity 用。EndFrame で追従)
		bool prevValid{ false };                           // 初回 acquire 直後は prev 無し(velocity 0 扱い)
		// ピッキング/選択はインスタンス単位の永続データ(メッシュレット/GPUScene 化でもレコードごと移行できる)。
		uint32_t pickingId{ 0 };                           // GPU ピッキング ID(0 = ピック対象外。binder が採番)
		bool selected{ false };                            // 選択中(アウトラインのマスク描画対象)
	};

	/** MeshFeature 内の 1 インスタンスを指す安定ハンドル(index+version)。取得側(WorldRenderBinding)が保持する。 */
	using MeshHandle = dod::slot_map_key64<MeshInstance>;

	/**
	* メッシュ描画の FeatureProcessor(O3DE RPI 流)。view ごとに DrawPacket を提出する。
	* PSO はマテリアル由来(MeshMaterialBinding が持つ。所有は MaterialShaderCache)で、feature 自身は
	* 描画技術を持たない。インスタンスは**保持型**: Acquire/SetTransform/SetMesh/Release のハンドル API で
	* 増分更新される。毎フレームの仕事は保持データからの DrawPacket 収集のみ。
	* インスタンスは **render resource を参照**(geometry は所有しない)。資産とその寿命は上位(ResourceManager)が
	* 持つ。renderer は Asset(Engine 層)を知らず Resource(RenderCore/Renderer 層)だけ扱う(循環回避 +
	* 規約「app=Asset, renderer=Resource」)。
	*/
	class ZNRENDERER_API MeshFeature final : public IRenderFeature
	{
	public:
		explicit MeshFeature(rhi::Device& device);
		~MeshFeature() override;

		/**
		* mesh インスタンスを登録し、以後の更新/解除に使う安定ハンドルを返す。`mesh`(render resource)は
		* **非所有参照**(呼び側が寿命を保証)。`slotMaterials[materialSlot]` = マテリアル結線(PSO + パラメータ)。
		*/
		[[nodiscard]] MeshHandle AcquireMesh(
			const StaticMeshRenderResource& mesh, std::vector<MeshMaterialBinding> slotMaterials, const Matrix44f& transform);

		/** 変換だけを更新する(transform 編集の高頻度経路)。無効ハンドルは no-op。 */
		void SetTransform(MeshHandle handle, const Matrix44f& transform);

		/** 参照 mesh と slot 結線を差し替える(参照アセット/マテリアル変更)。無効ハンドルは no-op。 */
		void SetMesh(MeshHandle handle, const StaticMeshRenderResource& mesh, std::vector<MeshMaterialBinding> slotMaterials);

		/** インスタンスを外す(component 破棄/detach)。無効ハンドルは no-op(冪等)。 */
		void ReleaseMesh(MeshHandle handle);

		/** GPU ピッキング ID を設定する(0 = ピック対象外。binder が entity と対応づけて採番)。 */
		void SetPickingId(MeshHandle handle, uint32_t pickingId);

		/** 選択状態を設定する(アウトラインのマスク描画対象)。無効ハンドルは no-op。 */
		void SetSelected(MeshHandle handle, bool selected);

		/** 全インスタンスの選択を解除する(選択セット差し替えの起点)。 */
		void ClearSelection();

		/** 選択中のインスタンスが 1 つでもあるか(アウトラインパスの実行判定)。 */
		[[nodiscard]] bool HasSelection() const noexcept { return _selectedCount > 0; }

		/** 全インスタンスの読み取り走査(RayTracingScene の TLAS 収集用)。 */
		[[nodiscard]] const dod::slot_map<MeshInstance>& Instances() const noexcept { return _instances; }

		/**
		* 共有マテリアルパラメータバッファの所有者(MaterialSystem・非所有参照)。SRV index は **record 時に
		* 毎フレーム pull する**(index をキャッシュすると、バッファ再生成=SRV 変化で stale index を焼き込み
		* 無効 descriptor 読み → DEVICE_HUNG になる。ライトが RenderViewport から pull されるのと同じ規約)。
		*/
		void SetMaterialSystem(const MaterialSystem* materials) { _materials = materials; }

		void CollectDrawPackets(RenderView& view) override;

		/**
		* TAA velocity 用: transform が前フレームから変わったインスタンスの packet だけを提出する
		* (静的シーンでは 0 draw)。PSO は呼び側(VelocityPass)が持つため無効ハンドルで積む
		* (パス先頭で set-once。シャドウ深度パスと同じ規約)。push 定数は MeshVelocity.slang の専用 136B。
		*/
		void CollectVelocityPackets(RenderView& view) const;

		/**
		* GPU ピッキング用: 全インスタンスの packet を pickingId 付き push 定数(MeshPicking.slang の 80B)で
		* 提出する。PSO/b1 はパス側 set-once(packet は無効/0)。ピック要求のあるフレームだけ呼ばれる。
		*/
		void CollectPickingPackets(RenderView& view) const;

		/**
		* 選択アウトライン用: selected なインスタンスだけをマスク描画 packet(SelectionOutline.slang の 80B)で
		* 提出する。PSO/b1 はパス側 set-once。複数選択はマスクの合併としてそのまま表現される。
		*/
		void CollectSelectionMaskPackets(RenderView& view) const;

		/**
		* フレーム末に 1 回(EngineLoop::Tick。ビュー数非依存): prevTransform を現 transform へ追従させる。
		* これを呼ばないと velocity が出続ける/出ないので、呼び忘れは TAA のゴーストとして現れる。
		*/
		void EndFrame();

	private:
		rhi::Device& _device;
		const MaterialSystem* _materials{ nullptr }; // 共有マテリアルバッファ(非所有。SRV は毎フレーム pull)
		dod::slot_map<MeshInstance> _instances{};    // 保持型(handle で増分更新)
		uint32_t _selectedCount{ 0 };                // 選択中インスタンス数(HasSelection の O(1) 判定)
	};
}
