#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/OceanFeature.h> // OceanParamsHeaderGpu / OceanForwardInputs / OceanSlotParamsGpu(川は海と同じ params 形式)
#include <ZnRenderer/FrameGate.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/RiverFlowBake.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/SlotMap.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	class RenderGraph;
	class ShaderLibrary;
	class PsoCache;
	class GpuUploadManager;
	class MaterialShaderCache;
	class MaterialSystem;
	class TaskSystem;
	struct RenderMeshData;
	struct RiverFlowBakeJob;

	/** 川 1 本の物性(Docs/Design/River.md §2-5。TerrainSplineComponent の川欄から binder が写す)。 */
	struct RiverSettings final
	{
		float scatterColor[3]{ 0.02f, 0.07f, 0.06f };
		float roughness{ 0.08f };
		float absorption[3]{ 0.45f, 0.12f, 0.08f }; // 1/m
		float flowSpeed{ 1.0f };                     // m/s
		float rippleScale{ 1.0f };
		float rippleStrength{ 0.6f };
		float foamBankWidth{ 0.18f };                // across の正規化幅(0..1)
		float foamStrength{ 1.0f };
		float refractionStrength{ 1.0f };
		float sssStrength{ 0.5f };
		float rapidsSpeed{ 1.5f };                   // この流速以上で全面に泡(m/s)

		[[nodiscard]] bool operator==(const RiverSettings&) const noexcept = default;
	};

	/** 帯メッシュの断面 1 つ(ワールド)。position = 水面の中心(y は水面高さ)、flowDir = 単位流向(XZ)、halfWidth = 水面の半幅(m)。 */
	struct RiverRibbonSample final
	{
		Vector3f position{};
		Vector3f flowDir{ 1.0f, 0.0f, 0.0f };
		float halfWidth{ 3.0f };
		float distance{ 0.0f }; // 中心線の始点からの距離(m。uv.y)
	};

	/** GPU 側の川パラメータ(80B。ZnShaders.Shading.RiverWater の RiverParams と 1:1)。 */
	struct RiverParamsGpu final
	{
		float scatterR, scatterG, scatterB, roughness;
		float absorptionR, absorptionG, absorptionB, flowSpeed;
		float rippleScale, rippleStrength, foamBankWidth, foamStrength;
		float refractionStrength, sssStrength, rapidsSpeed;
		uint32_t flowSrv;                       // 焼いた流れ(RiverFlowTexture。無効 = 解析の流れ)
		float flowUScale, flowVScale, flowVBias; // 帯の座標 → テクスチャ座標(River.md §7)
		uint32_t debugView;                     // r.River.DebugView
	};
	static_assert(sizeof(RiverParamsGpu) == 80);

	struct RiverInstance final
	{
		RiverSettings settings{};
		std::vector<RiverRibbonSample> samples{};
		MeshHandle mesh{};
		StaticMeshRenderResource resource{};
		bool resourceValid{ false };
		uint32_t slot{ 0xFFFFFFFFu };
		uint32_t pickingId{ 0 };
		bool selected{ false };
		// ---- 焼いた流れ(River.md §7)----
		rhi::TextureHandle flowTexture{};
		uint32_t flowSrv{ 0xFFFFFFFFu };
		float flowUScale{ 0.5f };
		float flowVScale{ 0.0f };
		float flowVBias{ 0.0f };
		uint64_t flowHash{ 0 };                   // 表示中 / 焼いている入力の指紋(同じなら焼き直さない)
		std::shared_ptr<RiverFlowBakeJob> bake{}; // 走っている焼き(完了は UploadParams が拾う)
	};
	using RiverHandle = dod::slot_map_key64<RiverInstance>;

	/**
	* 川の水面 feature(Docs/Design/River.md)。スプラインの帯メッシュを MeshFeature の Water インスタンス
	* (水パス forward)として積み、海と同じ params 形式(ヘッダ 544B + 川 80B × kMaxRivers)を bindless で PS へ渡す。
	* 海(OceanFeature)と独立(海が無くても川だけで水パスが動く)。世代管理は無い = 帯は SetRibbon のたびに作り直す。
	*/
	class ZNRENDERER_API RiverFeature final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"RiverFeature" };
		static constexpr uint32_t kMaxRivers{ 64 };
		static constexpr uint32_t kAcrossSegments{ 8 }; // 断面の分割(頂点 9)
		static constexpr uint32_t kRiverSlotMagic{ 0x52564952u }; // 'RIVR'

		RiverFeature(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& psoCache,
			MaterialShaderCache& materialShaders, MaterialSystem& materials, MeshFeature& meshFeature);
		~RiverFeature();
		RiverFeature(const RiverFeature&) = delete;
		RiverFeature& operator=(const RiverFeature&) = delete;

		/**
		* 川を登録する(帯は samples から即作る。2 断面未満は空の川 = 描かない)。予算超過は無効ハンドル。
		* flowDomain = 流れの焼きの入力(PlanRiverFlowDomain + 川底。空 = 焼かない = 解析の流れ)。
		*/
		[[nodiscard]] RiverHandle Acquire(const RiverSettings& settings, Span<const RiverRibbonSample> samples, uint32_t pickingId,
			RiverFlowDomain flowDomain = {});
		void SetSettings(RiverHandle handle, const RiverSettings& settings);
		/**
		* 帯を作り直す(地形 / スプラインの変更)。同じ内容なら何もしない。flowDomain の指紋が変われば流れを焼き直す
		* (ワーカー。完成までは前の流れ(帯の座標なので形が少し違っても破綻しない)か解析の流れで描く)。
		*/
		void SetRibbon(RiverHandle handle, Span<const RiverRibbonSample> samples, RiverFlowDomain flowDomain = {});
		void SetSelected(RiverHandle handle, bool selected);
		void Release(RiverHandle handle);

		[[nodiscard]] bool IsEmpty() const noexcept { return _instances.empty(); }
		[[nodiscard]] const RiverInstance* GetInstance(RiverHandle handle) const { return _instances.get(handle); }
		[[nodiscard]] uint32_t RiverCount() const noexcept { return static_cast<uint32_t>(_instances.size()); }

		/** 流れの焼きの設定(binder の PlanRiverFlowDomain と焼きで同じものを使う)。 */
		[[nodiscard]] static const RiverFlowBakeSettings& FlowBakeSettings() noexcept;
		/** 焼きのワーカー(非所有。null = 同期で焼く)。EngineLoop が注入する。 */
		void SetTaskSystem(TaskSystem* tasks) noexcept { _tasks = tasks; }
		/** 焼いた流れを使うか(r.River.FlowBake。0 = 解析の流れで比較)。焼き自体は止めない。 */
		void SetFlowBakeEnabled(bool enabled) noexcept { _flowBakeEnabled = enabled; }
		/** r.River.DebugView(0 通常 / 1 流れ / 2 泡の元 / 3 焼きの被覆)。 */
		void SetDebugView(uint32_t view) noexcept { _debugView = view; }
		/** 完了した焼きをテクスチャにする(UploadParams が呼ぶ。テスト用に公開)。 */
		void PumpFlowBakes();
		/** 走っている焼きを全部待って取り込む(テスト用)。 */
		void WaitForFlowBakes();
		[[nodiscard]] bool HasFlowTexture(RiverHandle handle) const;

		/** forward の外部入力(海と同じ。WaterNode が view ごとに与える)。 */
		void SetForwardInputs(const OceanForwardInputs& inputs) noexcept { _forwardInputs = inputs; }
		/** ヘッダ + 全川のパラメータを upload する(グラフごと = 複数ペインで forward 入力が違うため)。川が無ければ no-op。 */
		void UploadParams();

		/**
		* 帯メッシュの純関数(テスト対象。River.md §2-1)。断面ごとに kAcrossSegments+1 頂点: 位置 = center + right × (u × halfWidth)
		* (u = −1..1。y は断面で一定)、normal = +Y、uv = (u, distance)、tangent = (flowDir, 1)。right = (flow.z, 0, −flow.x)。
		* index は +Y が表(巻きは地形格子と同じ規約)。2 断面未満は空。
		*/
		[[nodiscard]] static RenderMeshData BuildRibbon(Span<const RiverRibbonSample> samples);

	private:
		static constexpr uint32_t kParamsBufferBytes{ sizeof(OceanParamsHeaderGpu) + kMaxRivers * sizeof(RiverParamsGpu) };

		void RebuildMesh(RiverInstance& instance);
		void ReleaseMesh(RiverInstance& instance);
		void RequestFlowBake(RiverInstance& instance, RiverFlowDomain&& domain);
		void CancelFlowBake(RiverInstance& instance);
		void ReleaseFlowTexture(RiverInstance& instance);
		[[nodiscard]] uint32_t AcquireSlot();

		rhi::Device& _device;
		GpuUploadManager& _uploads;
		MaterialSystem& _materials;
		MeshFeature& _meshFeature;
		rhi::PipelineHandle _forwardPipeline{};
		rhi::BufferHandle _paramsBuffer{};
		uint32_t _paramsSrv{ 0xFFFFFFFFu };
		std::vector<uint32_t> _slotParamOffsets{}; // MaterialSystem のスロットブロック(生成時に全部登録)
		std::vector<bool> _slotUsed{};
		OceanForwardInputs _forwardInputs{};
		dod::slot_map<RiverInstance> _instances{};
		TaskSystem* _tasks{ nullptr };
		bool _flowBakeEnabled{ true };
		uint32_t _debugView{ 0 };
	};
}
