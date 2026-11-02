#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderer/MaterialSystem.h> // MaterialBufferRef
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;
	class MeshletScene;
	struct MeshletCullOutputs;

	/** VisBuffer の可視 ID フォーマット(R32_UINT): `(visibleSlot << 7 | triangleIndex) + 1`。無効 = 0(クリア値)。 */
	inline constexpr rhi::TextureFormat kVisBufferFormat{ rhi::TextureFormat::R32_Uint };

	/** VisBuffer ラスタの出力(深度は G-Buffer と同じ D32 reverse-Z を共有する)。 */
	struct VisBufferOutput final
	{
		RGTextureHandle visBuffer{};
		RGTextureHandle depth{};
		// Overdraw デバッグビュー用の画素毎ラスタ回数(uint × w×h の raw バッファ)。AddPass(countOverdraw=true)
		// のときだけ確保・クリア・計上される(HW 経路の PS。相2 追記も同じバッファへ加算)。無効 = 未計上。
		RGBufferHandle overdraw{};
		uint32_t width{ 0 };         // VisBuffer の画素寸法(相2 専用 payload / 合流パスが同寸で作る)
		uint32_t height{ 0 };
		uint32_t overdrawWidth{ 0 }; // カウンタの行ストライド(画素)。追記パス(相2)が同じ幅で加算する
	};

	/**
	* VisBuffer ラスタパス(HW 経路): カリングの可視リストを非インデックス DrawIndirect(count buffer 付き)
	* 1 発で描き、payload を R32_UINT へ、深度を D32(reverse-Z)へ書く。マテリアル評価はしない。
	*/
	class ZNRENDERER_API VisBufferPass final
	{
	public:
		VisBufferPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~VisBufferPass();

		VisBufferPass(const VisBufferPass&) = delete;
		VisBufferPass& operator=(const VisBufferPass&) = delete;

		/**
		* useHybridClass=true(ハイブリッド)のとき、カリングが分類した SW スロット(cull.slotClass=1)を
		* HW で描かず SW に譲る(判定はカリングの1箇所 = HW/SW で食い違わない)。false = HW が全描画。
		* Masked バケットがあれば同一パス内で opaque の後に**バケット毎の masked dispatch**
		* (cook 産マスク評価 PS のメッシュ PSO・同一 args)を続けて記録する。
		* materials = 共有マテリアルパラメータバッファ(masked PS の params 引き先。masked 無しなら未使用)。
		*   パス内で Read を宣言する(MaterialSystem::Flush の copy と順序づけ)。
		* timeSeconds = 経過時間 秒(masked PS の SurfaceContext.time。primitive 経由で転写)。
		*/
		[[nodiscard]] VisBufferOutput AddPass(
			RenderGraph& graph, uint32_t width, uint32_t height,
			const MeshletScene& scene, const MeshletCullOutputs& cull, const Matrix44f& viewProj,
			bool useHybridClass = false, const MaterialBufferRef& materials = {},
			float timeSeconds = 0.0f, bool countOverdraw = false);

		/**
		* 出力だけを確保する。色・深度は未初期化なので、最初に書くパスで必ずクリアすること。
		* SW を先に合成する比較経路では、その合成がクリアし、HW は AddRasterToTargetPass で追記する。
		* countOverdraw=true のカウンタだけは、この関数でクリアパスまで積む。
		*/
		[[nodiscard]] VisBufferOutput CreateOutput(
			RenderGraph& graph, uint32_t width, uint32_t height, bool countOverdraw = false);

		/**
		* 既存出力へ HW ラスタを積む。clearTarget=false は初期化済みの色・深度を保持する。
		* 深度比較は Greater のままなので、同値の HW/SW 面は先に描いた側を保持する。
		*/
		void AddRasterToTargetPass(
			RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& cull,
			const VisBufferOutput& target, const Matrix44f& viewProj,
			bool useHybridClass = false, const MaterialBufferRef& materials = {},
			float timeSeconds = 0.0f, bool clearTarget = false);

		/**
		* 二相 render-once の相2: 既存の VisBuffer/深度(相1 の描画結果)へ **追記描画**する(Load_Store)。
		* 密リスト(相1の visibleList = 復活分が [n1, n1+n2) に追記詰め済み)を、相2 専用 dispatch args
		* (グループ数 = 復活数)+ slotBase = counters[byte8](= n1)で描く。
		* 深度テスト(Greater)で相1 の手前/奥が正しく合成される(= 各クラスタ 1 回描き)。
		* Masked バケットも同構造で追記される。
		* separatePayload=true(インターリーブ順: 相1→レガシー→相2→リゾルブ)は、相2 を **専用のクリア済み
		* payload テクスチャ**へ描き(深度は本体へ Load_Store)、その後 CsMergePayload で非 0 画素だけ本体
		* VisBuffer へ合流させる。戻り値 = その相2 専用 payload(リゾルブの分類がこれを読む = 深度が変わった画素の
		* うち相2 が勝った画素はレガシーではない。MPH p51 の PatchVIS 相当)。本体 VisBuffer は
		* 相1+相2 の最終状態を保つので、ピッキング / デバッグビュー等の後段契約はそのまま。
		* false なら本体へ Load_Store で直接追記し、無効ハンドルを返す。
		*/
		[[nodiscard]] RGTextureHandle AddAppendPass(
			RenderGraph& graph, const MeshletScene& scene,
			RGBufferHandle compactedList, RGBufferHandle meshDispatchArgs, RGBufferHandle counters,
			uint32_t capacity, const VisBufferOutput& target, const Matrix44f& viewProj,
			const MaterialBufferRef& materials = {}, float timeSeconds = 0.0f,
			bool separatePayload = false);

		/**
		* Masked バケットだけを既存ターゲットへ追記描画する(Load_Store)。全 SW ラスタモード
		* (r.VisBuffer.SwRaster 1)用: SW は masked スロットを描かない契約なので、materialize 後に
		* この HW dispatch がマスク付きで描く。masked バケットが無ければ何も積まない。
		*/
		void AddMaskedPass(
			RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& cull,
			const VisBufferOutput& target, const Matrix44f& viewProj, const MaterialBufferRef& materials,
			float timeSeconds = 0.0f);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		rhi::PipelineHandle _pipelineTwoSided{};     // 同 MS/PS で cull None(TwoSided バケット専用 dispatch。Foliage.md M1)
		rhi::PipelineHandle _overdrawClearPipeline{}; // CsOverdrawClear(Overdraw デバッグビュー時のみ使用)
		rhi::PipelineHandle _mergePayloadPipeline{};  // CsMergePayload(相2 専用 payload → 本体合流)
	};
}
