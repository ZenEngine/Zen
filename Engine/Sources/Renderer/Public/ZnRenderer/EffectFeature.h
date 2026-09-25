#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Containers/SlotMap.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	class GpuUploadManager;
	class MaterialSystem;
	class PsoCache;
	class RenderGraph;
	class RenderView;
	class ShaderLibrary;

	/** Part 1 つの記述(binder が ResEffect から詰める。Span の中身は Acquire / Rebuild の間だけ有効であればよい)。 */
	struct EffectPartDesc final
	{
		uint32_t capacity{ 0 };
		uint32_t particleBufferBytes{ 0 };
		uint32_t displayBufferBytes{ 0 };
		uint32_t listBufferBytes{ 0 };
		Span<const std::byte> params{};
		Span<const std::byte> updateKernel{};
		Span<const std::byte> initKernel{};
		Span<const std::byte> evaluateKernel{};
		uint32_t displayPosition{ 0xFFFFFFFFu };
		uint32_t displayColor{ 0xFFFFFFFFu };
		uint32_t displaySize{ 0xFFFFFFFFu };
		uint32_t displayRotation{ 0xFFFFFFFFu };
		uint32_t displayVelocity{ 0xFFFFFFFFu };
		uint32_t facing{ 0 };
		float softFadeDistance{ 0.25f }; // m。0 = しない
		// SubUV フリップブック(1×1 = しない)。コマ番号は表示属性 SubUVIndex(displaySubUV)。
		uint32_t subUVColumns{ 1 };
		uint32_t subUVRows{ 1 };
		uint32_t displaySubUV{ 0xFFFFFFFFu };
		// マテリアル(binder が解決して入れる。無効 = 組み込みの丸いスプライト)。解決が遅れたら SetPartMaterial で後から入れる。
		rhi::PipelineHandle materialPipeline{};
		uint32_t materialParamOffset{ 0 };
		// 別 Effect の参照から展開した Part の置き場所(EffectSystem.md §1-1)。直接の Part は単位変換・salt 0・先頭 0。
		Matrix44f placement{ Matrix44f::Identity }; // Part の変換 = インスタンスの変換 × これ
		uint32_t seedSalt{ 0 };                     // 0 以外ならインスタンスの seed に混ぜる
		uint32_t inputBase{ 0 };                    // この Part が読む Input ブロックの先頭(バイト)
	};

	/** Effect の記述(cook 産物の中身。Renderer は Res* を知らない)。 */
	struct EffectDesc final
	{
		Span<const EffectPartDesc> parts{};
		uint32_t inputBlockBytes{ 16 };
		Span<const std::byte> inputDefaults{}; // Input 領域の初期内容(inputBlockBytes 以下。参照の Input ブロックを含む)
		Vector3f boundsMin{ -1.0f, -1.0f, -1.0f };
		Vector3f boundsMax{ 1.0f, 1.0f, 1.0f };
		uint32_t channelCount{ 0 };    // Channel(EffectSystem.md §4)。0 = 使わない
		uint32_t channelCapacity{ 0 };
		uint32_t maxGeneration{ 4 };
	};

	/** インスタンスの毎フレーム状態(binder が変更時に送る)。 */
	struct EffectInstanceState final
	{
		Matrix44f localToWorld{ Matrix44f::Identity };
		uint32_t seed{ 1 };
		bool playing{ true };
	};

	/** Part 1 つの統計(GPU から読み戻した値。数フレーム遅れ)。 */
	struct EffectPartStats final
	{
		uint32_t capacity{ 0 };
		uint32_t alive{ 0 };
		uint32_t dead{ 0 };
		uint32_t spawned{ 0 };    // そのフレームに生まれた数
		uint32_t nanCount{ 0 };   // 位置が NaN / Inf の粒
		bool hasBounds{ false };  // 有限な位置の粒が 1 つ以上ある
		Vector3f boundsMin{};
		Vector3f boundsMax{};
	};

	/** Channel 1 本の統計(そのフレームに書かれた分)。 */
	struct EffectChannelStats final
	{
		uint32_t written{ 0 };             // 書こうとした件数(容量を超えた分を含む)
		uint32_t overflow{ 0 };            // 容量超過で捨てた件数
		uint32_t droppedByGeneration{ 0 }; // 連鎖の深さの上限で捨てた件数
	};

	/** インスタンス 1 つの統計。step = そのインスタンスの何回目のシミュレーションか(0 始まり)。 */
	struct EffectStats final
	{
		uint64_t instance{ 0 };
		uint32_t step{ 0 };
		float time{ 0.0f };
		std::vector<EffectPartStats> parts{};
		std::vector<EffectChannelStats> channels{};
	};

	struct EffectEntry;
	using EffectHandle = dod::slot_map_key64<std::unique_ptr<EffectEntry>>;

	/**
	* GPU パーティクルのエフェクト(Docs/Design/EffectSystem.md §3)。
	* - Acquire で GPU 実体(Part ごとの保存属性 / 表示 / リスト / 引数バッファ、パラメータと Input の読み取り専用バッファ、PSO)を作る。
	* - AddSimulationPasses(1 フレーム 1 回)で Spawn → Update → Init → Finalize → Evaluate を積み、最後に
	*   「描画で読む状態へ遷移させるだけのパス」を置く(半透明パスはこれらのバッファを宣言しないため。§3-1 / TranslucencyPass.md §6)。
	* - CollectDrawPackets で Part ごとに DrawIndirect を Translucent リストへ出す。
	*/
	class ZNRENDERER_API EffectFeature final : public IRenderFeature
	{
	public:
		static constexpr const char8_t* kFeatureName{ u8"EffectFeature" };

		EffectFeature(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& psoCache);
		~EffectFeature() override;

		EffectFeature(const EffectFeature&) = delete;
		EffectFeature& operator=(const EffectFeature&) = delete;

		[[nodiscard]] EffectHandle Acquire(const EffectDesc& desc, const EffectInstanceState& state);
		/** 資産が差し替わった(ホットリロード)とき: GPU 実体を作り直して最初から再生する。 */
		void Rebuild(EffectHandle handle, const EffectDesc& desc);
		void UpdateState(EffectHandle handle, const EffectInstanceState& state);
		/** Input 領域の 16B スロット 1 つを書く(offset は cook が決めた位置)。 */
		void SetInput(EffectHandle handle, uint32_t offset, const float (&value)[4]);
		/**
		* Part をマテリアルで描く(ParticleSprite PSO + パラメータブロック)。無効 PSO で組み込みスプライトへ戻す。
		* シミュレーションは作り直さない(マテリアルの解決が資産のロードより遅れても再生は続く)。
		*/
		void SetPartMaterial(EffectHandle handle, uint32_t partIndex, rhi::PipelineHandle pipeline, uint32_t paramOffset);

		/** マテリアルのパラメータバッファ(粒をマテリアルで描くときの b0)。RenderScene が結ぶ。 */
		void SetMaterialSystem(const MaterialSystem* materials) noexcept { _materials = materials; }

		/** 無効ハンドルは no-op(冪等)。 */
		void Release(EffectHandle handle);

		/**
		* シミュレーションを積む。device のフレーム番号で 1 フレーム 1 回に絞る(view が増えても 1 回)。
		* sceneDepth は深度衝突用(無効ハンドルなら衝突しない)。
		*/
		void AddSimulationPasses(RenderGraph& graph, const RenderView& view, RGTextureHandle sceneDepth, uint64_t frameIndex);

		/**
		* view の露出の取得元(自動露出の常駐状態バッファ SRV と Manual 値)。スプライトの色は表示基準なので露出で割り戻す。
		* 描画パケットは収集段(このノードより前)で作るので、記録した値は次フレームから効く(状態バッファは常駐 = SRV は不変)。
		*/
		void SetViewExposure(uint64_t viewId, uint32_t exposureStateSrv, float manualExposure);

		void CollectDrawPackets(RenderView& view) override;

		[[nodiscard]] uint32_t InstanceCount() const noexcept;

		/**
		* 統計の読み戻し(effect.simulate / 指標表示用)。有効な間だけ毎フレーム GPU → CPU のコピーを積む。
		* 結果は MaxFramesInFlight フレーム後に届く。CollectStats は各インスタンスの「届いた最新」を返す。
		*/
		void SetStatsEnabled(bool enabled) noexcept { _statsEnabled = enabled; }
		void CollectStats(std::vector<EffectStats>& out) const;

	private:
		void CreateGpu(EffectEntry& entry, const EffectDesc& desc);
		void DestroyGpu(EffectEntry& entry);
		void PollStats(EffectEntry& entry, uint64_t frameIndex);

		rhi::Device& _device;
		const MaterialSystem* _materials{ nullptr };
		GpuUploadManager& _uploads;
		PsoCache& _psoCache;
		rhi::PipelineHandle _resetPipeline{};
		rhi::PipelineHandle _spawnPipeline{};
		rhi::PipelineHandle _finalizePipeline{};
		rhi::PipelineHandle _channelBeginPipeline{};
		rhi::PipelineHandle _spritePipeline{};
		dod::slot_map<std::unique_ptr<EffectEntry>> _entries{};
		uint64_t _simulatedFrame{ 0 };  // frameIndex + 1(0 = 未実施)
		double _lastTimeSeconds{ -1.0 };
		uint32_t _frameCounter{ 0 };
		struct ViewExposure final
		{
			uint64_t viewId{ 0 };
			uint32_t stateSrv{ 0xFFFFFFFFu };
			float manual{ 1.0f };
		};
		std::vector<ViewExposure> _viewExposures{};
		bool _statsEnabled{ false };
	};
}
