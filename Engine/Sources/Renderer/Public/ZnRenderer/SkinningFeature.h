#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/GpuSceneArray.h>
#include <ZnRenderer/SkinnedMeshRenderResource.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/SlotMap.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class ShaderLibrary;
	class PsoCache;
	class GpuUploadManager;

	/** palette 1 joint ぶん(row-major 3x4。Skinning.slang の 48B レコードと 1:1)。 */
	struct SkinningPaletteRecord final
	{
		float rows[12];
	};
	static_assert(sizeof(SkinningPaletteRecord) == 48);

	/** スキンインスタンス(スキン済み VB ×2 ping-pong の所有単位)。 */
	struct SkinnedInstance final
	{
		const SkinnedMeshRenderResource* source{ nullptr }; // 非所有(RenderMeshSystem が所有)
		rhi::BufferHandle skinnedVb[2]{}; // 各: 32B ヘッダ + 頂点容量×16B(UAV|SRV)
		uint32_t vertexCount{ 0 };        // バッファ容量(全 LOD の最大頂点数=切替で再確保しない)
		uint32_t lodVertexCount{ 0 };     // 現 LOD の dispatch 頂点数(≦ vertexCount)
		uint32_t lodIndex{ 0 };           // 現在の離散 LOD(0 = 最詳細。SetLod で切替)
		uint32_t paletteOffset{ 0 };      // _palettes 内の先頭 joint index
		uint32_t jointCount{ 0 };         // 現 LOD の skin joint 数
		uint32_t paletteCapacity{ 0 };    // palette 区画の確保数(全 LOD の最大 joint 数)
		float quantBias[3]{};             // dst ヘッダと同値(再量子化定数。生成時 1 回固定・全 LOD 共通)
		float quantStep{ 0.0f };
		uint8_t curIndex{ 0 };            // ping-pong(BeginFrame で flip)
		bool firstFrame{ true };          // prev 未確定 = prev として cur を提出する(LOD 切替でも立て直す)
		bool paletteValid{ false };       // SetPalette 済み(未設定はバインドポーズ=identity で埋め済み)
	};
	using SkinningHandle = dod::slot_map_key64<SkinnedInstance>;

	/**
	* コンピュートスキニング(pre-skinning cache)の feature。per-instance のスキン済み頂点バッファ
	* (ソースと同一 16B パック+32B ヘッダ)×2 と palette 配列を所有し、SkinningPass(CS)を積む。
	*
	* **フレームグローバル契約**(RenderPipeline::Render は view ごとに呼ばれる):
	*  - `AddPasses(graph, frameIndex)` は同一 frameIndex での再呼び出しを no-op にする =
	*    そのシーンをそのフレームで最初に描く RenderGraph だけが flip+dispatch する。
	*    後続 view / プローブキャプチャの graph は完成済み SRV を読むだけ。
	*  - 複数 RenderGraph 間の順序は**同一 Graphics キューへの submit 順(FIFO)**が保証する。
	*    async compute 化する場合はフェンス設計が必要(現状は同一キュー前提)。
	*/
	class ZNRENDERER_API SkinningFeature final
	{
	public:
		SkinningFeature(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& psoCache);
		~SkinningFeature();
		SkinningFeature(const SkinningFeature&) = delete;
		SkinningFeature& operator=(const SkinningFeature&) = delete;

		/** インスタンス確保(VB×2 生成+ヘッダ書き込み+palette を bind=identity 相当で初期化)。 */
		[[nodiscard]] SkinningHandle Acquire(const SkinnedMeshRenderResource* source);
		void Release(SkinningHandle handle);

		/**
		* フレーム冒頭に 1 回だけ ping-pong を flip する(同 frameIndex の再呼び出しは no-op)。
		* binder の SyncSkinnedPoses が GetFrameState を読む**前**に呼ぶこと(描画より前=CPU 側)。
		*/
		void BeginFrame(uint64_t frameIndex);

		/** palette(row-major 3x4 × jointCount)を設定する(毎フレーム。単位は m・シーングローバル)。 */
		void SetPalette(SkinningHandle handle, Span<const SkinningPaletteRecord> palette);

		/**
		* 離散 LOD の切替(SkinnedMeshLod.md)。skin joint 集合と dispatch 頂点数が変わる。
		* 切替フレームは prev が別 LOD の頂点なので firstFrame に戻す(velocity ゼロ=1 フレームだけ)。
		* palette は呼び出し側(binder)が同フレーム内に新 LOD の組で SetPalette し直す契約。
		*/
		void SetLod(SkinningHandle handle, uint32_t lodIndex);

		/** フレームで最初のグラフだけが実処理(palette Flush+全インスタンス dispatch)。 */
		void AddPasses(RenderGraph& graph, uint64_t frameIndex);

		/** 現フレームの cur/prev SRV(BeginFrame 後に有効。MeshFeature::SetSkinnedFrameState へ渡す)。 */
		struct FrameState final
		{
			uint32_t curSrv{ 0 };
			uint32_t prevSrv{ 0 };
		};
		[[nodiscard]] FrameState GetFrameState(SkinningHandle handle) const;

		[[nodiscard]] bool IsEmpty() const noexcept { return _instances.empty(); }

		/** インスタンスの読み取り(テスト/将来の RT refit 用。無効ハンドルは null)。 */
		[[nodiscard]] const SkinnedInstance* GetInstance(SkinningHandle handle) const { return _instances.get(handle); }

	private:
		void ReleaseBuffers(SkinnedInstance& instance);

		rhi::Device& _device;
		GpuUploadManager& _uploads;
		rhi::PipelineHandle _pipeline{};
		TGpuSceneArray<SkinningPaletteRecord> _palettes;
		rhi::BufferHandle _overflowCounter{}; // uint 1 個(量子化範囲超過の頂点数。診断用)
		dod::slot_map<SkinnedInstance> _instances{};
		uint32_t _paletteHighWater{ 0 }; // 単純 bump(解放は再利用しない。キャラ数規模では十分 @TODO 圧縮)
		uint64_t _lastBeginFrame{ ~0ull };
		uint64_t _lastPassFrame{ ~0ull };
	};
}
