#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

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
	[[nodiscard]] ZNRENDERER_API rhi::GpuVirtualAddress AllocateShadowViewConstants(rhi::Device& device, const Matrix44f& viewProj);

	struct DrawPacket;
	class PsoCache;

	/**
	* シャドウ描画の面の扱い。**片面マテリアルは表面だけが影を落とす**(glTF の doubleSided = false と同じ意味)。
	* 両面マテリアルは裏表とも落とす。
	* レガシー経路では「洗い済み」packet の sortKey にこの値を入れ、パス側が 3 種の共通 PSO を切り替える。
	*/
	enum class ShadowCullVariant : uint8_t
	{
		SingleSided = 0,         // 片面・非鏡映インスタンス
		SingleSidedMirrored = 1, // 片面・鏡映(det<0)インスタンス(巻き順が逆)
		TwoSided = 2,            // 両面(cull None)
		Count = 3,
	};

	[[nodiscard]] constexpr ShadowCullVariant ShadowCullVariantOf(const bool twoSided, const bool mirroredInstance) noexcept
	{
		return twoSided ? ShadowCullVariant::TwoSided
			: (mirroredInstance ? ShadowCullVariant::SingleSidedMirrored : ShadowCullVariant::SingleSided);
	}

	/**
	* シャドウ用 PSO 記述へ面の扱いを設定する(CSM・スポット・ポイント・マテリアル別シャドウ PSO・メッシュレットの共通規約)。
	*
	* **ライト視点の基底は右手系**: MakeLightView に渡す (right, up, back) は right × up = back(CSM・スポット・ポイント 6 面の
	* すべて。基底は right = forward × seed、up = back × right の向き)。そのため画面上の巻き順は本描画と同じで、
	* 非鏡映インスタンスの表面は**反時計回り**(frontCounterClockwise = true)。鏡映インスタンスは反転して時計回り。
	* ライト基底の向きを変えるときは、ここの符号も反転すること(片面の影が「裏面だけ」になる)。
	*/
	void ApplyShadowCulling(rhi::GraphicsPipelineDesc& desc, ShadowCullVariant variant);
	void ApplyShadowCulling(rhi::MeshPipelineDesc& desc, ShadowCullVariant variant);

	/** 3 種(ShadowCullVariant)の共通 PSO の組。index = ShadowCullVariant。 */
	struct ShadowPipelineSet final
	{
		rhi::PipelineHandle pipelines[static_cast<size_t>(ShadowCullVariant::Count)]{};

		[[nodiscard]] rhi::PipelineHandle Get(const ShadowCullVariant variant) const noexcept
		{
			return pipelines[static_cast<size_t>(variant)];
		}
	};

	/** base(面の扱い以外を設定済み)から 3 種の PSO を作る。 */
	[[nodiscard]] ZNRENDERER_API ShadowPipelineSet CreateShadowPipelineSet(PsoCache& psoCache, const rhi::GraphicsPipelineDesc& base);

	/** 「洗い済み」packet の sortKey ⇔ ShadowCullVariant(MeshFeature が書き、ExecuteShadowPackets が読む)。 */
	[[nodiscard]] constexpr uint64_t ShadowPacketSortKey(const ShadowCullVariant variant) noexcept
	{
		return static_cast<uint64_t>(variant);
	}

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
	* シャドウの packet 実行ループ。呼び出し側が事前に b1(と必要なら b2)を設定した後に呼ぶ。
	* 「洗い済み」packet は sortKey の ShadowCullVariant に応じて basePipelines のどれかを設定してから描く
	* (PSO 持ちの packet は自前の PSO)。b1/b2(root CBV)はルートシグネチャ共通のため PSO 差し替えを跨いで保持される。
	*/
	ZNRENDERER_API void ExecuteShadowPackets(rhi::CommandContext& commandContext, const ShadowPipelineSet& basePipelines,
		Span<const DrawPacket> packets, ShadowPacketMode mode);
}
