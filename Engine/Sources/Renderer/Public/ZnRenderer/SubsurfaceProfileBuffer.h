#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/SubsurfaceProfileTable.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class RenderGraph;

	/**
	* 分離型のぼかしの核の 1 タップ(GPU 表現。16B。シェーダ側 SubsurfaceKernelTap と同じ並び。
	* Docs/Design/SubsurfaceScattering.md §8.9)。
	*/
	struct SubsurfaceKernelTapGpu final
	{
		float offsetWs{ 0.0f };                 // 中心からの距離(ワールド・片側。Subsurface Scale 1 のとき)
		float weight[3]{ 0.0f, 0.0f, 0.0f };    // 色チャネルごとの重み(中心 + 2 × 片側の和 = 1)
	};
	static_assert(sizeof(SubsurfaceKernelTapGpu) == 16);

	/** 核の組(片側のタップ数ごと)。枠ごとに 2 組を並べて持つ = 品質段を切り替えても作り直しを待たない。 */
	inline constexpr uint32_t kSubsurfaceKernelTapsLow{ 5 };   // 品質段 0(11 タップ)
	inline constexpr uint32_t kSubsurfaceKernelTapsHigh{ 8 };  // 品質段 1 と、段 2・3 で分離型へ落ちるとき(17 タップ)
	inline constexpr uint32_t kSubsurfaceKernelBaseLow{ 0 };                           // 枠の中での先頭(要素 = 中心 + 片側 n 個)
	inline constexpr uint32_t kSubsurfaceKernelBaseHigh{ kSubsurfaceKernelTapsLow + 1 };
	inline constexpr uint32_t kSubsurfaceKernelStride{ (kSubsurfaceKernelTapsLow + 1) + (kSubsurfaceKernelTapsHigh + 1) }; // 15

	/**
	* 表の全枠ぶんの核を作る(枠ごとに kSubsurfaceKernelStride 要素。CPU で事前積分。純関数)。
	* 同じ拡散距離の枠(未使用の枠は全部既定値)は 1 回だけ積分して写す。
	*/
	ZNRENDERER_API void BuildSubsurfaceKernels(Span<const SubsurfaceProfileGpu> entries, float maxRadiusU,
		std::vector<SubsurfaceKernelTapGpu>& outKernels);

	/**
	* サブサーフェスのプロファイルの表(SubsurfaceProfileTable)と、その GPU バッファ(bindless raw SRV)の所有者
	* (シーンごと。Docs/Design/SubsurfaceScattering.md §8.1)。分離型の核のバッファ(§8.9)も一緒に持つ。
	*
	* - バッファは**固定容量**(表 = kCapacity × 80B = 20KB / 核 = kCapacity × 15 × 16B = 61KB)で ctor 時に作り、
	*   以後作り直さない = SRV index は変わらない。
	* - 表が変わったフレームだけ、Flush が全量を staging 経由でコピーする(範囲の追跡はしない)。核は表か裾切りが
	*   変わったときに作り直して同じ経路でコピーする。
	* - 一度も Flush していない間は SrvIndex / KernelSrvIndex が無効を返す(中身が未初期化のバッファを読ませない。
	*   読み手は「表なし = パス定数の既定のプロファイル」に落ちる)。
	* - Flush の順序は MaterialCollectionBuffer と同じ: CollectNode::PrepareScene が呼び、copy → 順序づけ専用パスで
	*   全読み手より前に CopyDst → SRV の遷移を確定する。ゲームスレッド専用。
	*/
	class ZNRENDERER_API SubsurfaceProfileBuffer final
	{
	public:
		explicit SubsurfaceProfileBuffer(rhi::Device& device);
		~SubsurfaceProfileBuffer();
		SubsurfaceProfileBuffer(const SubsurfaceProfileBuffer&) = delete;
		SubsurfaceProfileBuffer& operator=(const SubsurfaceProfileBuffer&) = delete;

		/** 枠の台帳(結線層が Acquire / Release / Update、パイプラインが SetDefault)。 */
		[[nodiscard]] SubsurfaceProfileTable& Table() noexcept { return _table; }
		[[nodiscard]] const SubsurfaceProfileTable& Table() const noexcept { return _table; }

		/**
		* 表が変わっていれば全量を GPU バッファへコピーするパスを graph へ積む(変わっていなければ何もしない)。
		* 核は表か maxRadiusU(円盤の裾切りと同じ値 = r.SSS.MaxRadiusU)が変わったときに作り直してコピーする。
		*/
		void Flush(RenderGraph& graph, float maxRadiusU);

		/** 表の bindless raw SRV index。一度も Flush していなければ無効(InvalidBindlessIndex)。 */
		[[nodiscard]] uint32_t SrvIndex() const;
		/** 核の bindless raw SRV index。一度も Flush していなければ無効。 */
		[[nodiscard]] uint32_t KernelSrvIndex() const;

		/** GPU へコピーした回数(テスト用。変わっていないフレームに転送していないことを確かめる)。 */
		[[nodiscard]] uint32_t UploadCount() const noexcept { return _tableGpu.uploadCount; }
		[[nodiscard]] uint32_t KernelUploadCount() const noexcept { return _kernelGpu.uploadCount; }

	private:
		/** GPU 専用バッファ 1 本と、その更新に使う staging のリング。 */
		struct GpuTable final
		{
			rhi::BufferHandle buffer{};  // DEFAULT ヒープ常駐(固定容量)
			rhi::PipelineAccess access{ rhi::PipelineAccess::Undefined };
			rhi::BufferHandle staging[rhi::MaxFramesInFlight]{};
			uint32_t stagingCursor{ 0 };
			uint32_t uploadCount{ 0 };
			uint64_t trackedGraphId{ 0 };
			RGBufferHandle trackedHandle{};
			size_t bytes{ 0 };
		};
		void Create(GpuTable& table, size_t bytes, const char8_t* name);
		void Destroy(GpuTable& table);
		void Upload(RenderGraph& graph, GpuTable& table, const void* data, const char8_t* name,
			const char8_t* uploadPassName, const char8_t* publishPassName, const char8_t* stagingName);

		rhi::Device& _device;
		SubsurfaceProfileTable _table{};
		GpuTable _tableGpu{};
		GpuTable _kernelGpu{};
		std::vector<SubsurfaceKernelTapGpu> _kernels{}; // CPU 側の核(kCapacity × kSubsurfaceKernelStride)
		float _kernelMaxRadiusU{ -1.0f };               // 核を作ったときの裾切り(負 = 未作成)
	};
}
