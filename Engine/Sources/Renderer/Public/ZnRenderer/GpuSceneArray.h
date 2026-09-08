#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace zen
{
	/**
	* POD レコード配列の**永続 GPU シーンバッファ**(DEFAULT ヒープ常駐+差分アップロード)。
	* TGpuUploadArray(Upload ヒープ常駐・毎フレーム全量 memcpy・GPU は PCIe 越しに読む)の後継:
	* シェーダは VRAM を読み、CPU は変更されたレコードだけを流す(Nanite/RE ENGINE の GPU シーンと同型)。
	*
	* - `Set(index, record)`: CPU ミラーを更新し dirty 登録(同 index の多重 Set はフレーム内で自然に合体)。
	* - `Flush(graph)`: dirty を staging リング経由の CopyBuffer パスとして graph へ積む
	*   (**読みパスより前に呼ぶこと**)。dirty が過半なら全量 1 コピーへ縮退。dirty 0 ならパスを積まない。
	* - 成長: **CPU ミラーが正本**なので、バッファ再生成+全量アップロードで完結(GPU 間コピー不要)。
	*   旧バッファの破棄はデバイスの遅延解放(in-flight 安全)。SRV は変わるため、record 側は
	*   **Srv() を毎フレーム pull する規約**(TGpuUploadArray と同じ。キャッシュ禁止)。
	* - staging は MaxFramesInFlight 本のリング(BeginFrame のフェンスがスロット再利用の完了を保証)。
	*   Flush はフレームに 1 回まで(2 回目は dirty 空で no-op になる設計だが、リングはフレーム 1 回を前提)。
	*/
	template<typename TRecord>
	class TGpuSceneArray final
	{
	public:
		TGpuSceneArray(rhi::Device& device, const char8_t* debugName) noexcept
			: _device{ device }, _debugName{ debugName }
		{
		}

		~TGpuSceneArray()
		{
			if (_buffer.IsValid()) { _device.DestroyBuffer(_buffer); }
			for (Staging& staging : _staging)
			{
				if (staging.buffer.IsValid()) { _device.DestroyBuffer(staging.buffer); }
			}
		}

		TGpuSceneArray(const TGpuSceneArray&) = delete;
		TGpuSceneArray& operator=(const TGpuSceneArray&) = delete;

		/** index までミラーを自動拡張(ゼロ初期化)して書き込み、dirty 登録する。 */
		void Set(const uint32_t index, const TRecord& record)
		{
			if (index >= _mirror.size())
			{
				_mirror.resize(index + 1);
				_dirtyBits.resize(index + 1, false);
			}
			_mirror[index] = record;
			if (!_dirtyBits[index])
			{
				_dirtyBits[index] = true;
				_dirty.push_back(index);
			}
		}

		/** CPU ミラー読み(バケット参照カウントの巻き戻し等。GPU 内容と Flush 済みなら一致)。 */
		[[nodiscard]] const TRecord& At(const uint32_t index) const { return _mirror[index]; }

		/** ミラー要素数(= 穴込みの high water。シェーダの走査上限)。 */
		[[nodiscard]] uint32_t Count() const noexcept { return static_cast<uint32_t>(_mirror.size()); }

		/** 現バッファの SRV。**record 時に毎回 pull すること**(成長で変わる)。 */
		[[nodiscard]] uint32_t Srv() const noexcept { return _srv; }

		[[nodiscard]] bool HasPendingUploads() const noexcept
		{
			return !_dirty.empty() || _bufferCapacity < _mirror.size();
		}

		/** 差分(または全量)コピーの graph パスを積む。dirty 0 かつ成長なしなら何も積まない。 */
		void Flush(RenderGraph& graph)
		{
			if (_mirror.empty())
			{
				return;
			}
			bool fullUpload{ false };
			if (_bufferCapacity < _mirror.size())
			{
				// 成長: 再生成+全量(ミラーが正本なので GPU 間コピー不要)。旧バッファは遅延解放。
				if (_buffer.IsValid()) { _device.DestroyBuffer(_buffer); }
				_bufferCapacity = (std::max<uint32_t>)(64, static_cast<uint32_t>(_mirror.size() + _mirror.size() / 2));
				rhi::BufferDesc desc{};
				desc.sizeInBytes = static_cast<uint64_t>(_bufferCapacity) * sizeof(TRecord);
				// UnorderedAccess: GPU 生成(植生散布の compute)が範囲へ直接レコードを書く(Foliage.md M7)。
				desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst | rhi::BufferUsage::UnorderedAccess;
				desc.memory = rhi::MemoryAccess::GpuOnly;
				desc.debugName = _debugName;
				_buffer = _device.CreateBuffer(desc);
				_srv = _device.GetSrvIndex(_buffer);
				_bufferAccess = rhi::PipelineAccess::Undefined; // 新規バッファ = 未使用
				fullUpload = true;
			}
			// dirty が過半なら全量 1 コピーの方が安い(初回ロード/全再構築はここへ縮退)。
			fullUpload = fullUpload || _dirty.size() * 2 >= _mirror.size();
			if (!fullUpload && _dirty.empty())
			{
				return;
			}

			// ---- staging リングへ書く(スロットは MaxFramesInFlight 周期 = BeginFrame フェンスで再利用安全)。 ----
			const uint32_t recordCount{ fullUpload ? static_cast<uint32_t>(_mirror.size())
				: static_cast<uint32_t>(_dirty.size()) };
			const uint64_t bytes{ static_cast<uint64_t>(recordCount) * sizeof(TRecord) };
			_stagingCursor = (_stagingCursor + 1) % rhi::MaxFramesInFlight;
			Staging& staging{ _staging[_stagingCursor] };
			if (staging.capacityBytes < bytes)
			{
				if (staging.buffer.IsValid()) { _device.DestroyBuffer(staging.buffer); }
				rhi::BufferDesc desc{};
				desc.sizeInBytes = bytes + bytes / 2;
				desc.usage = rhi::BufferUsage::CopySrc;
				desc.memory = rhi::MemoryAccess::Upload;
				desc.debugName = _debugName;
				staging.buffer = _device.CreateBuffer(desc);
				staging.capacityBytes = static_cast<uint32_t>(desc.sizeInBytes);
			}
			auto* stagingBytes{ static_cast<uint8_t*>(_device.GetMappedAddress(staging.buffer)) };

			// コピー範囲(dst 要素 index の連続 run へ合体)。graph フレームメモリで execute へ運ぶ
			// (execute ラムダのキャプチャは小さく保つ規約)。
			struct CopyRun final
			{
				uint32_t dstFirst;
				uint32_t count;
				uint32_t stagingOffset;
			};
			Span<CopyRun> runs{};
			if (fullUpload)
			{
				std::memcpy(stagingBytes, _mirror.data(), static_cast<size_t>(bytes));
				runs = graph.AllocateFrameArray<CopyRun>(1);
				runs[0] = CopyRun{ 0, recordCount, 0 };
			}
			else
			{
				std::sort(_dirty.begin(), _dirty.end());
				// 連続 index を run に合体しつつ staging へ詰める。
				const Span<CopyRun> scratch{ graph.AllocateFrameArray<CopyRun>(_dirty.size()) };
				uint32_t runCount{ 0 };
				uint32_t written{ 0 };
				for (size_t i = 0; i < _dirty.size(); ++i)
				{
					const uint32_t index{ _dirty[i] };
					std::memcpy(stagingBytes + static_cast<size_t>(written) * sizeof(TRecord),
						&_mirror[index], sizeof(TRecord));
					if (runCount > 0 && scratch[runCount - 1].dstFirst + scratch[runCount - 1].count == index)
					{
						++scratch[runCount - 1].count;
					}
					else
					{
						scratch[runCount] = CopyRun{ index, 1, written * static_cast<uint32_t>(sizeof(TRecord)) };
						++runCount;
					}
					++written;
				}
				runs = Span<CopyRun>{ scratch.data(), runCount };
			}
			for (const uint32_t index : _dirty)
			{
				_dirtyBits[index] = false;
			}
			_dirty.clear();

			// ---- copy パス。永続バッファを import し、CopyDst 宣言で前後の読みと順序づける
			//      (エピローグが finalAccess = 読み側アクセスへ戻す。HistoryTexture と同じ契約)。 ----
			const RGBufferHandle dst{ TrackedHandle(graph) };
			struct UploadPassData final
			{
				RGBufferWriteAccess dst{};
			};
			graph.AddComputePass<UploadPassData>(u8"GpuSceneUpload",
				[&](ComputePassBuilder& builder, UploadPassData& data)
				{
					data.dst = builder.Write(dst, rhi::PipelineAccess::CopyDst);
				},
				[stagingBuffer = staging.buffer, runs](
					const RenderGraphRegistry& registry, const UploadPassData& data, rhi::CommandContext& ctx)
				{
					const rhi::BufferHandle dstBuffer{ registry.GetBuffer(data.dst) };
					for (const CopyRun& run : runs)
					{
						ctx.CopyBuffer(dstBuffer, static_cast<uint64_t>(run.dstFirst) * sizeof(TRecord),
							stagingBuffer, run.stagingOffset, static_cast<uint64_t>(run.count) * sizeof(TRecord));
					}
				});
		}

		/**
		* このグラフでの永続バッファの追跡ハンドル(**1 グラフ 1 import**)。Flush が積む upload copy と、
		* 読み側パス(bindless 直読みだが順序は要る)の `builder.Read(handle, SrvCompute)` の両方がこれを使う
		* = 読み側が **async compute でも** upload → 読みの wait edge が張られる。二重 import は
		* RenderGraph が検出しない(同一物理バッファに独立な追跡状態が 2 つできて壊れる)ため、
		* グラフ ID で 1 回に抑える。dirty 無し(copy パスなし)でも import する = 純粋な順序フック。
		*/
		[[nodiscard]] RGBufferHandle TrackedHandle(RenderGraph& graph) const
		{
			if (_trackedGraphId != graph.Id())
			{
				_trackedGraphId = graph.Id();
				_trackedHandle = graph.ImportBuffer(_debugName, _buffer, _device.GetBufferDesc(_buffer),
					_bufferAccess, kSteadyAccess);
				_bufferAccess = kSteadyAccess;
			}
			return _trackedHandle;
		}

	private:
		// 読み側の全アクセス(カリング CS / ラスタ MS = 非ピクセル / リゾルブ PS)。
		static constexpr rhi::PipelineAccess kSteadyAccess{
			rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::SrvNonPixel | rhi::PipelineAccess::SrvPixel };

		// 追跡登録はグラフ側の帳簿(論理的に非破壊)なので const 経路(読みパスの宣言)から更新できる。
		mutable uint64_t _trackedGraphId{ 0 };   // 0 = 未追跡(RenderGraph::Id は 1 始まり)
		mutable RGBufferHandle _trackedHandle{}; // _trackedGraphId のグラフでのみ有効

		struct Staging final
		{
			rhi::BufferHandle buffer{};
			uint32_t capacityBytes{ 0 };
		};

		rhi::Device& _device;
		const char8_t* _debugName;
		std::vector<TRecord> _mirror{};
		std::vector<uint32_t> _dirty{};
		std::vector<bool> _dirtyBits{};
		rhi::BufferHandle _buffer{};
		mutable rhi::PipelineAccess _bufferAccess{ rhi::PipelineAccess::Undefined }; // import 時に更新(TrackedHandle const 経路)
		uint32_t _bufferCapacity{ 0 };
		uint32_t _srv{ rhi::InvalidBindlessIndex };
		Staging _staging[rhi::MaxFramesInFlight]{};
		uint32_t _stagingCursor{ 0 };
	};
}
