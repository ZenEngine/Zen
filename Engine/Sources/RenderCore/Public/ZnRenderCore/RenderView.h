#pragma once

#include <ZnRenderCore/DrawList.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/TemporalHistoryKey.h>

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Misc/StringId.h>

#include <cstdint>

namespace zen
{
	class PostProcessSnapshot; // ZnRenderer/PostProcess/PostProcessSnapshot.h(Renderer。RenderCore は指すだけ)
	struct RenderViewDesc final
	{
		StringId name{};
		rhi::Viewport viewport{};
		rhi::ScissorRect scissor{};
		bool useViewport{ false };
		bool useScissor{ false };
	};

	// O3DE RPI::View 相当の view 単位の描画情報。1フレームのカメラ view 変換 + 寸法と、
	// その view を対象とするタグ別 draw list(DrawListTag ごとの DrawPacket リスト)を1つにまとめる。
	// パイプラインが DrawListMask で「このフレームに必要なリスト」を宣言し、feature は
	// NeedsDrawList が真のリストへだけ候補を提出する。パスは自タグのリストを消費する。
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
		/**
		* **内部(レンダー)解像度**: シーンを描く寸法(G-Buffer/ライティング/TAA 等の全パスがこれで確保する)。
		* 出力解像度と違えば(r.RenderScale < 1)、Output 段でアップスケール(アップスケーラノード or フォールバック)される。
		*/
		void SetDimensions(uint32_t width, uint32_t height) noexcept { _width = width; _height = height; }
		[[nodiscard]] uint32_t Width() const noexcept { return _width; }
		[[nodiscard]] uint32_t Height() const noexcept { return _height; }
		/**
		* **出力解像度**: 最終画像(LDR・エディタオーバーレイ・ピッキング座標)の寸法。未設定(0)= 内部解像度と同じ。
		* 結線層(ViewportRenderer)が viewport サイズを設定し、内部解像度はその r.RenderScale 倍で決める。
		*/
		void SetOutputDimensions(uint32_t width, uint32_t height) noexcept { _outputWidth = width; _outputHeight = height; }
		[[nodiscard]] uint32_t OutputWidth() const noexcept { return _outputWidth != 0 ? _outputWidth : _width; }
		[[nodiscard]] uint32_t OutputHeight() const noexcept { return _outputHeight != 0 ? _outputHeight : _height; }
		/** 内部 / 出力 の比(1 = 等倍)。 */
		[[nodiscard]] float RenderScale() const noexcept
		{
			return OutputWidth() > 0 ? static_cast<float>(_width) / static_cast<float>(OutputWidth()) : 1.0f;
		}
		[[nodiscard]] bool IsUpscaled() const noexcept { return OutputWidth() != _width || OutputHeight() != _height; }

		/** カメラ near 平面(Clustered の froxel Z 分布に使う)。RenderViewBuilder が camera から設定。 */
		void SetNearPlane(float nearPlane) noexcept { _nearPlane = nearPlane; }
		[[nodiscard]] float NearPlane() const noexcept { return _nearPlane; }

		/** world→view と view→clip を設定し、合成 world→clip(= viewProj)を更新する。 */
		void SetViewTransforms(const Matrix44f& worldToView, const Matrix44f& viewToClip) noexcept
		{
			_worldToView = worldToView;
			_viewToClip = viewToClip;
			_worldToClip = viewToClip * worldToView;
			_unjitteredWorldToClip = _worldToClip; // ジッタ注入側が後から明示上書きする(既定 = 同値)
		}
		[[nodiscard]] const Matrix44f& WorldToView() const noexcept { return _worldToView; }
		[[nodiscard]] const Matrix44f& ViewToClip() const noexcept { return _viewToClip; }
		/** 合成 world→clip 行列(GPU の PerView CBV / シェーダ viewProj に供給する値)。 */
		[[nodiscard]] const Matrix44f& ViewProj() const noexcept { return _worldToClip; }

		//--- 前フレームの unjittered world→clip(テンポラルリプロジェクション用)。GPU オクルージョン
		//    カリングが前フレームの Hi-Z を引くために、メッシュレット球を前フレームのクリップ空間へ投影する。
		//    RenderViewport が ViewportContext::History から詰める。初回/カメラカットは現在値と一致(恒等再投影)。
		void SetPrevViewProj(const Matrix44f& prevViewProj) noexcept { _prevWorldToClip = prevViewProj; }
		[[nodiscard]] const Matrix44f& PrevViewProj() const noexcept { return _prevWorldToClip; }

		//--- 現フレームの unjittered world→clip。SetViewTransforms が viewProj と同値へ更新し、
		//    TAA ジッタ注入側(RenderViewport)が注入後に注入前の値で上書きする。テンポラル再投影
		//    (TAA フォールバック/SSR/雲)は prevViewProj(unjittered 規約)とこの逆行列を組で使う
		//    (ジッタ入り invViewProj と混ぜると再投影誤差がジッタ位相で毎フレーム振動する)。
		void SetUnjitteredViewProj(const Matrix44f& viewProj) noexcept { _unjitteredWorldToClip = viewProj; }
		[[nodiscard]] const Matrix44f& UnjitteredViewProj() const noexcept { return _unjitteredWorldToClip; }

		//--- TAA ジッタ(NDC 単位。注入側が viewToClip の列 2 x/y から減算した値)。GPU カリング等が
		//    ジッタ無しの行列を復元するために保持する(可視判定にサブピクセルジッタを入れない)。既定 0。
		void SetJitter(float x, float y) noexcept { _jitterX = x; _jitterY = y; }
		[[nodiscard]] float JitterX() const noexcept { return _jitterX; }
		[[nodiscard]] float JitterY() const noexcept { return _jitterY; }

		//--- per-view 定数(ViewSrg 相当)。RenderViewport が毎フレーム upload し GpuVirtualAddress をここに置く。
		//    feature は CollectDrawPackets でこれを読むだけ(GPU upload は feature でなく view 準備側)。
		void SetViewConstants(rhi::GpuVirtualAddress va) noexcept { _viewConstants = va; }
		[[nodiscard]] rhi::GpuVirtualAddress ViewConstants() const noexcept { return _viewConstants; }

		//--- **unjittered** の per-view 定数(viewProj/invViewProj がジッタ無し・jitter=0。他は同値)。
		//    TAA の**後**に LDR へ乗せるオーバーレイ(グリッド/ギズモ/アイコン/デバッグ線/選択アウトライン)は
		//    テンポラル蓄積を受けないので、ジッタ入り行列で描くと毎フレーム ±0.5px 揺れて見える(正射影の
		//    軸平行なグリッド線で顕著)。ジッタ注入側が用意する。未設定(0)= ViewConstants と同じ(ジッタ無し view)。
		void SetViewConstantsUnjittered(rhi::GpuVirtualAddress va) noexcept { _viewConstantsUnjittered = va; }
		[[nodiscard]] rhi::GpuVirtualAddress ViewConstantsUnjittered() const noexcept
		{
			return _viewConstantsUnjittered != 0 ? _viewConstantsUnjittered : _viewConstants;
		}

		//--- メッシュレット(VisBuffer)経路が有効な view か。true のとき MeshFeature はメッシュレット
		//    対応インスタンスの **GBuffer リスト提出だけをスキップ**する(GPU 駆動経路が描くため。
		//    ShadowDepth/Velocity/Picking/SelectionMask は従来通り)。per-view なのは、プローブ面など
		//    VisBuffer を持たない view はレガシー経路で全インスタンスを描く必要があるため。
		void SetMeshletGBufferSkip(bool skip) noexcept { _meshletGBufferSkip = skip; }
		[[nodiscard]] bool MeshletGBufferSkip() const noexcept { return _meshletGBufferSkip; }

		//--- メッシュレットシャドウ(GPU 駆動のライト空間カリング+MS 深度ラスタ)が有効な view か。
		//    true のとき MeshFeature はメッシュレット対応インスタンスの **ShadowDepth リスト提出**を
		//    スキップする(判定は GBuffer 側と同じ MeshletPathSupported を共有 = 二重描画/欠けを防ぐ)。
		void SetMeshletShadowSkip(bool skip) noexcept { _meshletShadowSkip = skip; }
		[[nodiscard]] bool MeshletShadowSkip() const noexcept { return _meshletShadowSkip; }

		//--- view の同一性/時刻(テンポラルリソース用)。RenderViewport が ViewportContext から詰める。
		//    履歴テクスチャ等の視点依存リソースをパスがビューごとに引くためのキー(ViewportId.raw 等)。0 = 無効。
		//    素の uint64 で運ぶのは、RenderCore/Renderer を Engine 層(ViewportId)に依存させないため。
		void SetViewId(uint64_t viewId) noexcept { _viewId = viewId; }
		[[nodiscard]] uint64_t ViewId() const noexcept { return _viewId; }

		/** Engine フレーム番号(履歴テクスチャのパリティ/ノイズ index 用。単調増加)。 */
		void SetFrameIndex(uint64_t frameIndex) noexcept { _frameIndex = frameIndex; }
		[[nodiscard]] uint64_t FrameIndex() const noexcept { return _frameIndex; }

		/** テンポラル履歴の世代(ViewportContext::ViewHistory::epoch のコピー。カメラカット等で進む)。 */
		void SetTemporalEpoch(uint32_t epoch) noexcept { _temporalEpoch = epoch; }
		[[nodiscard]] uint32_t TemporalEpoch() const noexcept { return _temporalEpoch; }
		/** 履歴テクスチャ/露出適応へ渡すキー(フレーム番号 + 世代)。 */
		[[nodiscard]] TemporalHistoryKey HistoryKey() const noexcept { return TemporalHistoryKey{ .frameIndex = _frameIndex, .epoch = _temporalEpoch }; }

		/** Engine 経過時間 秒(マテリアル Time ノード用。ViewportContext::TimeSeconds のコピー)。 */
		void SetTimeSeconds(double timeSeconds) noexcept { _timeSeconds = timeSeconds; }
		[[nodiscard]] float TimeSeconds() const noexcept { return static_cast<float>(_timeSeconds); }
		[[nodiscard]] double TimeSecondsPrecise() const noexcept { return _timeSeconds; }

		//--- view 単位の描画設定(ViewMode/露出)。所有者は ViewportContext(Engine)で、結線層が
		//    毎フレームここへコピーする。パイプラインは読むだけ(描画中の真実はこれ。CVar ではない)。
		void SetSettings(const RenderViewSettings& settings) noexcept { _settings = settings; }
		[[nodiscard]] const RenderViewSettings& Settings() const noexcept { return _settings; }

		/**
		* この view の解決済みポストプロセス(Renderer の PostProcessSnapshot。RenderCore は中身を知らない = 前方宣言)。
		* 結線層が同期点で組んだものを指す。null = 未設定(ミニ view / テスト)で、読み手(Renderer の PostProcessOf)は登録既定値へ倒す。
		*/
		void SetPostProcess(const PostProcessSnapshot* snapshot) noexcept { _postProcess = snapshot; }
		[[nodiscard]] const PostProcessSnapshot* PostProcessOrNull() const noexcept { return _postProcess; }

		void SetViewport(const rhi::Viewport& viewport) noexcept;
		void ClearViewport() noexcept;

		void SetScissor(const rhi::ScissorRect& scissor) noexcept;
		void ClearScissor() noexcept;

		//--- draw list(タグ別)。feature は NeedsDrawList が真のリストへだけ候補を提出する。
		void SetDrawListMask(DrawListMask mask) noexcept { _collectMask = mask; }
		[[nodiscard]] DrawListMask GetDrawListMask() const noexcept { return _collectMask; }
		[[nodiscard]] bool NeedsDrawList(DrawListTag tag) const noexcept { return _collectMask.Has(tag); }

		[[nodiscard]] size_t GetDrawPacketCount(DrawListTag tag) const noexcept;
		[[nodiscard]] bool HasDrawPackets(DrawListTag tag) const noexcept;
		void ReserveDrawPackets(DrawListTag tag, size_t count);
		void ResetDrawPackets() noexcept; // 全リストをクリア(desc/変換は保持)

		void AddDrawPacket(DrawListTag tag, const DrawPacket& packet);
		void AddDrawPacket(DrawListTag tag, DrawPacket&& packet);

		[[nodiscard]] zen::Span<const DrawPacket> GetDrawList(DrawListTag tag) const noexcept;
		void SortDrawList(DrawListTag tag); // sortKey 昇順(GBuffer=materialSlot。深度系は順序不問)
		void ExecuteDrawList(DrawListTag tag, rhi::CommandContext& commandContext) const;

	private:
		RenderViewDesc _desc{};
		uint32_t _width{ 0 };
		uint32_t _height{ 0 };
		uint32_t _outputWidth{ 0 };  // 0 = 内部解像度と同じ
		uint32_t _outputHeight{ 0 };
		float _nearPlane{ 0.1f };
		Matrix44f _worldToView{ Matrix44f::Identity };
		Matrix44f _viewToClip{ Matrix44f::Identity };
		Matrix44f _worldToClip{ Matrix44f::Identity };
		Matrix44f _prevWorldToClip{ Matrix44f::Identity }; // 前フレーム unjittered viewProj(GPU オクルージョン用)
		Matrix44f _unjitteredWorldToClip{ Matrix44f::Identity }; // 現フレーム unjittered viewProj(テンポラル再投影用)
		float _jitterX{ 0.0f }; // TAA ジッタ(NDC。viewToClip 注入済み値の控え)
		float _jitterY{ 0.0f };
		rhi::GpuVirtualAddress _viewConstants{ 0 };
		rhi::GpuVirtualAddress _viewConstantsUnjittered{ 0 }; // 0 = _viewConstants と同じ(ジッタ無し)
		uint64_t _viewId{ 0 };
		bool _meshletGBufferSkip{ false }; // VisBuffer 経路の view のみ true(既定 false = プローブ等はレガシー)
		bool _meshletShadowSkip{ false };  // メッシュレットシャドウ有効の view のみ true(GPU 駆動側が影を描く)
		uint64_t _frameIndex{ 0 };
		uint32_t _temporalEpoch{ 0 };
		double _timeSeconds{ 0.0 };
		RenderViewSettings _settings{}; // 既定 = Lit(probe capture 等のミニ view はこの既定のまま)
		const PostProcessSnapshot* _postProcess{ nullptr };
		// 既定マスクは GBuffer のみ(probe capture 等のミニ view が明示設定なしで従来動作)。
		DrawListMask _collectMask{ DrawListMask::Bit(DrawListTags::GBuffer) };
		// リストは registry 容量ぶん静的に持つ(タグ数は起動後に増えないが、view 生成時点の
		// Count に依存しない=順序フリー。空リストのコストは TArray ヘッダのみ)。
		TArray<DrawPacket> _drawLists[kDrawListTagCapacity]{};
	};
}
