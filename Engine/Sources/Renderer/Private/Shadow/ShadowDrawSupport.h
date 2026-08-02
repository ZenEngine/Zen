#pragma once
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	/**
	* シャドウ深度/距離パスの共有ヘルパ(CSM・スポット・ポイントが使う)。
	*
	* packet は MeshFeature が ShadowDepth リストへ「洗い済み」(pipeline 無効/viewConstants=0)で提出する。
	* パス先頭で depth-only PSO とライト viewProj を **一度だけ** 設定する規約
	* (DrawPacket::Execute は pipeline 無効/viewConstants=0 をスキップするので pass 側設定が生きる)。
	*/

	/**
	* シャドウビュー 1 枚ぶんの per-view 定数(b1 = ライト viewProj)を transient で確保し VA を返す。
	* CSM・スポット・ポイント面で共有する。
	*/
	[[nodiscard]] rhi::GpuVirtualAddress AllocateShadowViewConstants(rhi::Device& device, const Matrix44f& viewProj);

	struct DrawPacket;

	/** ExecuteShadowPackets の Masked packet(自前 PSO 持ち)の扱い。 */
	enum class ShadowPacketMode : uint8_t
	{
		/**
		* packet PSO を尊重し、次の「洗い済み」packet の前に basePipeline へ**復帰**する
		* (Execute は無効 PSO をスキップするため、復帰しないと Masked PSO が居座る)。
		* 深度パス(CSM/スポット)と Masked 距離リスト(ShadowDistance)で使う。
		*/
		HonorMasked,
		/**
		* PSO 持ち packet を**スキップ**する(ポイントライト距離マップが ShadowDepth リストを
		* 流用するとき: Masked は専用 ShadowDistance リスト側で描くため、二重描画を防ぐ)。
		*/
		SkipMasked,
	};

	/**
	* シャドウの packet 実行ループ。呼び出し側が事前に basePipeline(共通 PSO)と b1 を
	* set-once した後に呼ぶ。b1/b2(root CBV)はルートシグネチャ共通のため PSO 差し替えを跨いで保持される。
	*/
	void ExecuteShadowPackets(rhi::CommandContext& commandContext, rhi::PipelineHandle basePipeline,
		Span<const DrawPacket> packets, ShadowPacketMode mode);
}
