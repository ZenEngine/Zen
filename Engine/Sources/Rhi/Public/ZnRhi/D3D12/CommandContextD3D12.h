#pragma once
#include <ZnRhi/RhiApi.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Memory/RefCountPtr.h>
#include <ZnCore/AssertionMacros.h>
#include <d3d12.h>
#include <ZnCore/Containers/Span.h>

using ID3D12GraphicsCommandListX = ID3D12GraphicsCommandList7;

namespace zen::rhi
{
	class DeviceD3D12;
	class CommandAllocatorD3D12;

	/**
	* コマンド記録コンテキスト。Device::AcquireContextで取得し、CommandQueueD3D12::Submitで提出する。
	*
	* - ステートはほぼすべてPSOに焼かれている。Set系はパイプライン・ルート定数・IB・ビューポートのみ。
	* - リソースバインドAPIは存在しない。SRV/UAVはbindlessインデックス、バッファはGPU VAをルート定数で渡す。
	* - バリアのbefore/afterは呼び出し側の責任(RHIはステートを追跡しない)。
	* - 複数コンテキストの並列記録は可能だが、1つのコンテキストは単一スレッドからのみ記録すること。
	*/
	class ZNRHI_API CommandContextD3D12 final
	{
	public:
		CommandContextD3D12(DeviceD3D12& device, CommandQueueType queueType);

		CommandContextD3D12(const CommandContextD3D12&) = delete;
		CommandContextD3D12& operator=(const CommandContextD3D12&) = delete;

		//------------------------------------------------------------------
		// パイプライン・バインディング
		//------------------------------------------------------------------

		void SetPipeline(PipelineHandle pipeline);

		/** ルート定数を設定する。SetPipelineの後に呼ぶこと(バインドポイントが決まるため)。 */
		void SetPushConstants(const void* data, uint32_t sizeInDwords, uint32_t offsetInDwords = 0);

		template<typename T>
		void SetPushConstants(const T& data)
		{
			static_assert(sizeof(T) % 4 == 0, "Push constants must be 4-byte aligned.");
			// 実際の予算はGlobalRootSignatureDesc由来なので実行時検査(non-template版)。ここではハード上限のみ。
			static_assert(sizeof(T) <= MaxRootSignatureDwords * 4, "Push constants exceed the root signature budget.");
			SetPushConstants(&data, sizeof(T) / 4);
		}

		/** ルートCBV(b1+slot)をGPU VAで設定する。slotの意味付けはZnRenderCore/ShaderConstantSlot.hが正典。Open中は設定が維持される。 */
		void SetRootConstantBuffer(uint32_t slot, GpuVirtualAddress va);

		/**
		* 外部 SDK(XeSS/FSR 等)が ID3D12GraphicsCommandList へ直接記録した後に呼ぶ: bindless ディスクリプタヒープと
		* グローバルルートシグネチャを張り直す(SDK は自分のヒープ/ルートシグネチャ/PSO を設定して戻る)。
		* ルート CBV(SetRootConstantBuffer)の値は失われるので、続けて描くパスは自分で設定し直すこと(通常のパスは
		* 先頭で SetPipeline → 定数設定を行うので満たされる)。
		*/
		void RestoreGlobalBindings();

		void SetIndexBuffer(GpuVirtualAddress va, uint64_t sizeInBytes, IndexFormat format)
		{
			const D3D12_INDEX_BUFFER_VIEW view
			{
				.BufferLocation = va,
				.SizeInBytes = static_cast<UINT>(sizeInBytes),
				.Format = (format == IndexFormat::Uint16) ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT
			};
			_commandList->IASetIndexBuffer(&view);
		}

		void SetViewport(const Viewport& viewport)
		{
			const D3D12_VIEWPORT d3d12Viewport
			{
				viewport.x, viewport.y, viewport.width, viewport.height, viewport.minDepth, viewport.maxDepth
			};
			_commandList->RSSetViewports(1, &d3d12Viewport);
		}

		void SetScissorRect(const ScissorRect& rect)
		{
			const D3D12_RECT d3d12Rect{ rect.left, rect.top, rect.right, rect.bottom };
			_commandList->RSSetScissorRects(1, &d3d12Rect);
		}

		/** ステンシル参照値(StencilOp::Replace の書き込み値・比較の基準)。PSO に焼かず動的に与える。 */
		void SetStencilReference(uint8_t reference)
		{
			_commandList->OMSetStencilRef(reference);
		}

		//------------------------------------------------------------------
		// レンダリング
		//------------------------------------------------------------------

		/** アタッチメント全域のビューポート/シザーも自動設定される。 */
		void BeginRendering(const RenderingInfo& info);
		void EndRendering();

		void Draw(uint32_t vertexCount, uint32_t instanceCount = 1, uint32_t firstVertex = 0, uint32_t firstInstance = 0)
		{
			_commandList->DrawInstanced(vertexCount, instanceCount, firstVertex, firstInstance);
		}

		void DrawIndexed(uint32_t indexCount, uint32_t instanceCount = 1, uint32_t firstIndex = 0, int32_t vertexOffset = 0, uint32_t firstInstance = 0)
		{
			_commandList->DrawIndexedInstanced(indexCount, instanceCount, firstIndex, vertexOffset, firstInstance);
		}

		void Dispatch(uint32_t groupCountX, uint32_t groupCountY = 1, uint32_t groupCountZ = 1)
		{
			_commandList->Dispatch(groupCountX, groupCountY, groupCountZ);
		}

		/** メッシュシェーダの起動(要 Graphics キュー + メッシュ PSO)。1 グループ = 1 メッシュレットが標準的な使い方。 */
		void DispatchMesh(uint32_t groupCountX, uint32_t groupCountY = 1, uint32_t groupCountZ = 1)
		{
			_commandList->DispatchMesh(groupCountX, groupCountY, groupCountZ);
		}

		//------------------------------------------------------------------
		// GPU-driven(間接実行)。countBufferが無効ハンドルの場合はmaxCount回実行される。
		//------------------------------------------------------------------

		void DrawIndirect(BufferHandle argsBuffer, uint64_t argsOffset, uint32_t maxCount, BufferHandle countBuffer = {}, uint64_t countOffset = 0);
		void DrawIndexedIndirect(BufferHandle argsBuffer, uint64_t argsOffset, uint32_t maxCount, BufferHandle countBuffer = {}, uint64_t countOffset = 0);
		void DispatchIndirect(BufferHandle argsBuffer, uint64_t argsOffset);
		/** args = D3D12_DISPATCH_MESH_ARGUMENTS(グループ数 xyz)。GPU がグループ数を書く経路で使う。 */
		void DispatchMeshIndirect(BufferHandle argsBuffer, uint64_t argsOffset, uint32_t maxCount = 1);

		//------------------------------------------------------------------
		// レイトレース加速構造のビルド(Graphics/Compute キューで記録可能)
		//
		// 同期は呼び出し側の責任(グローバルバリア):
		//   頂点/インデックス書き込み → BLAS ビルド : Barrier(CopyDst 等, AccelStructBuild)
		//   BLAS ビルド → TLAS ビルド              : Barrier(AccelStructBuild, AccelStructBuild)
		//   TLAS ビルド → RayQuery 参照            : Barrier(AccelStructBuild, AccelStructRead)
		//------------------------------------------------------------------

		/**
		* BLAS をビルドする(ジオメトリは Device::CreateBlas で解決済み)。再ビルドも同じ呼び出し。
		* vertexSources を渡すとジオメトリの頂点バッファをこの呼び出しに限り差し替える(件数 = ジオメトリ数)。
		*/
		void BuildBlas(AccelStructHandle handle, zen::Span<const BlasVertexSource> vertexSources = {});
		/**
		* BLAS を更新(refit)する(BlasDesc::allowUpdate で作ったもののみ。先に 1 回 BuildBlas 済みであること)。
		* 頂点位置だけが変わった前提で、トポロジ・頂点数・形式は生成時のまま。vertexSources は BuildBlas と同じ。
		* 同期は BuildBlas と同じ(頂点の書き込み → AccelStructBuild、更新 → 参照側)。
		*/
		void UpdateBlas(AccelStructHandle handle, zen::Span<const BlasVertexSource> vertexSources = {});
		/**
		* source(ビルド済み・allowCompaction)を dst(Device::CreateCompactedBlas)へ詰めてコピーする。
		* 同期: source のビルド → コピーは AccelStructBuild → AccelStructBuild、コピー → 参照は AccelStructBuild → 参照側。
		*/
		void CopyBlasCompacted(AccelStructHandle dst, AccelStructHandle source);

		/**
		* TLAS をインスタンス列でビルドする。インスタンス記述子はこのフレームのトランジェントへ
		* 書かれる(呼び出しごとに全件を渡す=毎フレーム再ビルドが基本形)。
		* instances.size() は CreateTlas の maxInstances 以下であること。
		*/
		void BuildTlas(AccelStructHandle handle, zen::Span<const TlasInstance> instances);

		//------------------------------------------------------------------
		// バリア
		//------------------------------------------------------------------

		void Barrier(zen::Span<const GlobalBarrier> barriers);
		void Barrier(const GlobalBarrier& barrier) { Barrier(Span{ &barrier, 1 }); }
		void Barrier(PipelineAccess before, PipelineAccess after) { Barrier(GlobalBarrier{ before, after }); }

		/** レイアウト遷移を伴うテクスチャバリア。beforeがUndefinedなら内容は破棄される。 */
		void TextureLayoutBarrier(zen::Span<const TextureBarrier> barriers);
		void TextureLayoutBarrier(const TextureBarrier& barrier) { TextureLayoutBarrier(Span{ &barrier, 1 }); }

		/**
		* Split Barrier。Beginを遷移元の直後、Endを遷移先の直前に置くことで、
		* 間のパスとバリアの完了を重ねられる。Begin/Endは同一キューで、同じ内容のバリアを渡すこと。
		*/
		void TextureLayoutBarrierBegin(zen::Span<const TextureBarrier> barriers);
		void TextureLayoutBarrierEnd(zen::Span<const TextureBarrier> barriers);

		//------------------------------------------------------------------
		// コピー
		//------------------------------------------------------------------

		void CopyBuffer(BufferHandle dst, uint64_t dstOffset, BufferHandle src, uint64_t srcOffset, uint64_t sizeInBytes);

		/**
		* バッファからテクスチャのサブリソースへコピーする。
		* srcOffset以降のデータはDevice::GetTextureUploadLayoutが返すレイアウトに従っていること。
		*/
		void CopyBufferToTexture(TextureHandle dst, uint32_t mipLevel, uint32_t arraySlice, BufferHandle src, uint64_t srcOffset);

		/**
		* テクスチャのサブリソースをバッファへコピーする(リードバック用)。
		* dst内のレイアウトはDevice::GetTextureUploadLayout(src, mip)に従う(行ピッチは256アライン)。
		*/
		void CopyTextureToBuffer(BufferHandle dst, uint64_t dstOffset, TextureHandle src, uint32_t mipLevel, uint32_t arraySlice);

		/**
		* フィードバックマップを「どこも触れていない」(MinMip = 0xFF)にする。直後のシェーダ書き込みとの順序はこの中で付ける
		* (クリア → 全シェーダ段の UAV)。
		*/
		void ClearSamplerFeedback(SamplerFeedbackHandle feedback);
		/**
		* フィードバックマップを R8_UINT テクスチャ dst(寸法 = Device::GetSamplerFeedbackResolvedSize)へデコードする。
		* 値 = 領域ごとに触れた最も細かい mip(0xFF = 触れていない)。dst は全体を上書きする(前の内容は捨てる)が、
		* dstBefore = 直前の使い方(コピー元など)とは同期する(初回は Undefined)。終わったら dstAfter へ遷移する。
		* フィードバックマップは UNORDERED_ACCESS へ戻る。
		*/
		void ResolveSamplerFeedback(SamplerFeedbackHandle feedback, TextureHandle dst, PipelineAccess dstBefore, PipelineAccess dstAfter);

		void CopyTexture(TextureHandle dst, TextureHandle src);

		//------------------------------------------------------------------
		// 部分領域コピー。region の「0 = 残り」は Device の TextureDesc で解決される。
		// バッファ側のレイアウトは Device::GetTextureUploadLayout(texture, region) に従うこと
		// (行ピッチ 256 整列・バッファオフセットとスライス間隔は 512 整列)。
		//------------------------------------------------------------------

		/** バッファ → テクスチャの部分領域(タイル更新・アトラス書き込み・配列スライス一括アップロード等)。 */
		void CopyBufferToTexture(TextureHandle dst, const TextureCopyRegion& dstRegion, BufferHandle src, uint64_t srcOffset);

		/** テクスチャの部分領域 → バッファ(部分リードバック)。 */
		void CopyTextureToBuffer(BufferHandle dst, uint64_t dstOffset, TextureHandle src, const TextureCopyRegion& srcRegion);

		/**
		* テクスチャ間の部分領域コピー。寸法(width/height/depth)と slice 数は srcRegion 側で決まり、
		* dstRegion は mip / firstSlice / x,y,z(配置先)だけを使う。両者は同一フォーマットであること。
		*/
		void CopyTextureRegion(TextureHandle dst, const TextureCopyRegion& dstRegion, TextureHandle src, const TextureCopyRegion& srcRegion);

		//------------------------------------------------------------------
		// デバッグ・プロファイル(PIX等のツールに表示される)
		//------------------------------------------------------------------

		void BeginEvent(const char8_t* name);
		void EndEvent();

		/** GPUタイムスタンプを書く。indexはDevice::AllocateTimestampで確保したもの。Copyキューでは使えない。 */
		void WriteTimestamp(uint32_t timestampIndex);

		//------------------------------------------------------------------
		// 内部用
		//------------------------------------------------------------------

		/** プールから取得された際にDeviceから呼ばれます。 */
		void Open(CommandAllocatorD3D12* allocator);

		/** Submit時にQueueから呼ばれます。クローズしてアロケータの所有を手放します。 */
		[[nodiscard]] CommandAllocatorD3D12* CloseAndDetachAllocator();

		[[nodiscard]] ID3D12GraphicsCommandListX* GetD3D12CommandList() const { return _commandList.Get(); }
		[[nodiscard]] CommandQueueType GetQueueType() const { return _queueType; }
		[[nodiscard]] DeviceD3D12& GetDevice() const noexcept { return _device; }

	private:
		DeviceD3D12& _device;
		TRefCountPtr<ID3D12GraphicsCommandListX> _commandList{};
		CommandAllocatorD3D12* _allocator{ nullptr };
		CommandQueueType _queueType;
		bool _currentPipelineIsCompute{ false };
		bool _isOpen{ false };
	};
}
