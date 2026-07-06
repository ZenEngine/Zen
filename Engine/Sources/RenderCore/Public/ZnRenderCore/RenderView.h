#pragma once

#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderCoreApi.h>

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Misc/StringId.h>

#include <cstdint>

namespace zen
{
	struct RenderViewDesc final
	{
		StringId name{};
		rhi::Viewport viewport{};
		rhi::ScissorRect scissor{};
		bool useViewport{ false };
		bool useScissor{ false };
	};

	// O3DE RPI::View 相当の view 単位の描画情報。1フレームのカメラ view 変換 + 寸法と、
	// その view を対象とする draw list(DrawPacket 収集)を1つにまとめる。
	// IRenderFeature::AddPasses はこの RenderView を受け取り、view 変換/寸法を読む。
	// (DrawPacket 収集は RPI 型提出への布石。現状の描画は AddPasses の graph pass 内で行う。)
	class ZNRENDERCORE_API RenderView final
	{
	public:
		RenderView();
		~RenderView();

		explicit RenderView(RenderViewDesc desc);

		RenderView(const RenderView&) = delete;
		RenderView& operator=(const RenderView&) = delete;
		RenderView(RenderView&&) noexcept;
		RenderView& operator=(RenderView&&) noexcept;

		[[nodiscard]] const RenderViewDesc& GetDesc() const noexcept;
		void SetDesc(RenderViewDesc desc) noexcept;

		[[nodiscard]] StringId GetName() const noexcept;
		void SetName(StringId name) noexcept;

		//--- view 変換 + 寸法(旧 simple RenderView struct を統合)。feature が viewProj/aspect に使う。
		/** レンダーターゲット寸法(aspect 算出/情報用)。 */
		void SetDimensions(uint32_t width, uint32_t height) noexcept { _width = width; _height = height; }
		[[nodiscard]] uint32_t Width() const noexcept { return _width; }
		[[nodiscard]] uint32_t Height() const noexcept { return _height; }

		/** カメラ near 平面(Clustered の froxel Z 分布に使う)。RenderViewBuilder が camera から設定。 */
		void SetNearPlane(float nearPlane) noexcept { _nearPlane = nearPlane; }
		[[nodiscard]] float NearPlane() const noexcept { return _nearPlane; }

		/** world→view と view→clip を設定し、合成 world→clip(= viewProj)を更新する。 */
		void SetViewTransforms(const Matrix44f& worldToView, const Matrix44f& viewToClip) noexcept
		{
			_worldToView = worldToView;
			_viewToClip = viewToClip;
			_worldToClip = viewToClip * worldToView;
		}
		[[nodiscard]] const Matrix44f& WorldToView() const noexcept { return _worldToView; }
		[[nodiscard]] const Matrix44f& ViewToClip() const noexcept { return _viewToClip; }
		/** 合成 world→clip 行列(GPU の PerView CBV / シェーダ viewProj に供給する値)。 */
		[[nodiscard]] const Matrix44f& ViewProj() const noexcept { return _worldToClip; }

		//--- per-view 定数(ViewSrg 相当)。RenderViewport が毎フレーム upload し GpuVirtualAddress をここに置く。
		//    feature は CollectDrawPackets でこれを読むだけ(GPU upload は feature でなく view 準備側)。
		void SetViewConstants(rhi::GpuVirtualAddress va) noexcept { _viewConstants = va; }
		[[nodiscard]] rhi::GpuVirtualAddress ViewConstants() const noexcept { return _viewConstants; }

		//--- view の同一性/時刻(テンポラルリソース用)。RenderViewport が ViewportContext から詰める。
		//    履歴テクスチャ等の視点依存リソースをパスがビューごとに引くためのキー(ViewportId.raw 等)。0 = 無効。
		//    素の uint64 で運ぶのは、RenderCore/Renderer を Engine 層(ViewportId)に依存させないため。
		void SetViewId(uint64_t viewId) noexcept { _viewId = viewId; }
		[[nodiscard]] uint64_t ViewId() const noexcept { return _viewId; }

		/** Engine フレーム番号(履歴テクスチャのパリティ/ノイズ index 用。単調増加)。 */
		void SetFrameIndex(uint64_t frameIndex) noexcept { _frameIndex = frameIndex; }
		[[nodiscard]] uint64_t FrameIndex() const noexcept { return _frameIndex; }

		void SetViewport(const rhi::Viewport& viewport) noexcept;
		void ClearViewport() noexcept;

		void SetScissor(const rhi::ScissorRect& scissor) noexcept;
		void ClearScissor() noexcept;

		[[nodiscard]] size_t GetDrawPacketCount() const noexcept;
		[[nodiscard]] bool HasDrawPackets() const noexcept;

		void ReserveDrawPackets(size_t count);
		void ResetDrawPackets() noexcept;

		void AddDrawPacket(const DrawPacket& packet);
		void AddDrawPacket(DrawPacket&& packet);

		[[nodiscard]] zen::Span<const DrawPacket> GetDrawPackets() const noexcept;
		[[nodiscard]] zen::Span<DrawPacket> GetMutableDrawPackets() noexcept;

		void SortDrawPackets();
		void ExecuteDrawPackets(rhi::CommandContext& commandContext) const;

	private:
		RenderViewDesc _desc{};
		uint32_t _width{ 0 };
		uint32_t _height{ 0 };
		float _nearPlane{ 0.1f };
		Matrix44f _worldToView{ Matrix44f::Identity };
		Matrix44f _viewToClip{ Matrix44f::Identity };
		Matrix44f _worldToClip{ Matrix44f::Identity };
		rhi::GpuVirtualAddress _viewConstants{ 0 };
		uint64_t _viewId{ 0 };
		uint64_t _frameIndex{ 0 };
		TArray<DrawPacket> _drawPackets{};
	};
}
