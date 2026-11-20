#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderObjectTable.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/WaterShading.h> // WaterShadingHeaderGpu / WaterForwardInputs / WaterSlotParamsGpu(水の共有 params 形式)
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
		float causticsStrength{ 1.0f };              // 水底のコースティクス(River.md §13。0 = なし)

		[[nodiscard]] bool operator==(const RiverSettings&) const noexcept = default;
	};

	/**
	* 帯メッシュの断面 1 つ(ワールド)。position = 水面の中心(y は水面高さ)、flowDir = 単位流向(XZ)、halfWidth = 水面の半幅(m)。
	* 岸の濡れ帯(River.md §10): bankWidth > 0 なら、水際の少し内側(水面下)から外へ bankWidth の帯を左右に張る。
	* 頂点は地形の上(bankHeights = 地形の物理高さ + 浮かせ量。[0] = −right 側 / [1] = +right 側、内 → 外)。
	*/
	struct RiverRibbonSample final
	{
		static constexpr uint32_t kBankVertices{ 6 };

		Vector3f position{};
		Vector3f flowDir{ 1.0f, 0.0f, 0.0f };
		float halfWidth{ 3.0f };
		float distance{ 0.0f }; // 中心線の始点からの距離(m。uv.y)
		float bankInset{ 0.0f }; // 岸の帯の内縁 = halfWidth − bankInset(水面下から始めて水際の継ぎ目を隠す)
		float bankWidth{ 0.0f }; // 岸の帯の幅(m。0 = 帯なし)
		float bankHeights[2][kBankVertices]{};
	};

	/** GPU 側の川パラメータ(128B。ZnShaders.Shading.RiverWater の RiverParams と 1:1)。 */
	struct RiverParamsGpu final
	{
		float scatterR, scatterG, scatterB, roughness;
		float absorptionR, absorptionG, absorptionB, flowSpeed;
		float rippleScale, rippleStrength, foamBankWidth, foamStrength;
		float refractionStrength, sssStrength, rapidsSpeed;
		uint32_t flowSrv;                       // 焼いた流れ(RiverFlowTexture。無効 = 解析の流れ)
		float flowUScale, flowVScale, flowVBias; // 帯の座標 → テクスチャ座標(River.md §7)
		uint32_t debugView;                     // r.River.DebugView
		uint32_t foamTextureSrv;                // 泡テクスチャ(flow map で流す。GDC 2023 Photon Water の格子泡の描画)
		float foamTileMeters;                   // 泡テクスチャ 1 枚が覆う長さ(m)
		float vertexSpacing;                    // 帯の頂点間隔の最大(m)= FBM 波のうち頂点を変位させるオクターブの下限
		uint32_t profileFlags;                  // r.River.ProfileDisable(計測用の要素別無効化)
		uint32_t elevationSrv;                  // 焼いた水面の盛り上がり η·g/U²(R32F・流れと同じ座標)
		uint32_t displacementSrv;               // 水面変位バッファ(§11。R16F の高さ m。無効 = 変位パーティクルなし)
		float displacementOriginX;              // 窓の (-x, -z) 角
		float displacementOriginZ;
		float displacementInvSize;              // 1 / 窓の辺長
		uint32_t profileSrv;                    // 断面の表(§13。RG32F: 水面の下り勾配 / 白波。無効 = 平ら)
		float profileInvLength;                 // 1 / 表の長さ(m)
		float causticsStrength;                 // 水底のコースティクスの強さ(§13)
	};
	static_assert(sizeof(RiverParamsGpu) == 128);

	/** 合流の混ざり(River.md §13): 流れ込まれる川の中心線の距離 distance から下流へ白波を足す。 */
	struct RiverJunctionFoam final
	{
		float distance{ 0.0f }; // 合流点(受け側の中心線の距離 m)
		float width{ 3.0f };    // 流れ込む川の水面幅(m)= 混ざる長さの目安
		float strength{ 0.7f };

		[[nodiscard]] bool operator==(const RiverJunctionFoam&) const noexcept = default;
	};

	/**
	* 断面の表(River.md §13。中心線の距離で引く 1 行の RG32F): R = 水面の下り勾配(流れの向きに下る = 正。±1 m の差分)、
	* G = 白波(段差の下の跳水 + 合流の混ざり + 端が他の川の中)。滝・段差・合流の見た目を PS が作る。
	*/
	struct RiverProfile final
	{
		float length{ 0.0f };        // 中心線の長さ(m)= 表の長さ
		uint32_t count{ 0 };
		std::vector<float> texels{}; // count × 2(slope, white)

		[[nodiscard]] bool Empty() const noexcept { return count == 0; }
	};

	struct RiverInstance final
	{
		RiverSettings settings{};
		std::vector<RiverRibbonSample> samples{};
		float vertexSpacing{ 1.0f };             // 帯の頂点間隔の最大(m。RebuildMesh が断面列から決める)
		MeshHandle mesh{};
		StaticMeshRenderResource resource{};
		bool resourceValid{ false };
		uint32_t slot{ 0xFFFFFFFFu };
		uint32_t pickingId{ 0 };
		bool selected{ false };
		// ---- 焼いた流れ(River.md §7)----
		rhi::TextureHandle flowTexture{};
		uint32_t flowSrv{ 0xFFFFFFFFu };
		rhi::TextureHandle elevationTexture{};
		uint32_t elevationSrv{ 0xFFFFFFFFu };
		float flowUScale{ 0.5f };
		float flowVScale{ 0.0f };
		float flowVBias{ 0.0f };
		uint64_t flowHash{ 0 };                   // 表示中 / 焼いている入力の指紋(同じなら焼き直さない)
		std::shared_ptr<RiverFlowBakeJob> bake{}; // 走っている焼き(完了は UploadParams が拾う)
		// ---- 断面の表・合流(River.md §13)----
		rhi::TextureHandle profileTexture{};
		uint32_t profileSrv{ 0xFFFFFFFFu };
		float profileInvLength{ 0.0f };
		std::vector<float> surfaceCap{};                // 断面ごとの水面の上限(端が他の川の中 = その水面の下へ沈める。NaN = なし)
		std::vector<RiverJunctionFoam> junctionFoams{}; // 他の川が流れ込む点(この川が受け側)
		float startWhite{ 0.0f };                       // 始点 / 終点が他の川の中 = 端に白波
		float endWhite{ 0.0f };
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
		static constexpr uint32_t kAcrossSegments{ 16 }; // 断面の分割(頂点 17。FBM 波の長波長オクターブで頂点を変位させる密度)
		static constexpr uint32_t kFoamTextureSize{ 256 };
		static constexpr float kBankWetHeight{ 0.35f };  // 水面からこの高さまで濡れる(m)
		static constexpr float kFoamTileMeters{ 3.0f };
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
		/**
		* r.River(0 = 描かない)。変化点で全川の帯メッシュを解放 / 作り直す(海の SetEnabled と同じ)。
		* 断面列・焼いた流れは保持する = 戻すと焼き直さずに出る。
		*/
		void SetEnabled(bool enabled);
		[[nodiscard]] bool IsEnabled() const noexcept { return _enabled; }
		/** r.River.ProfileDisable(計測用: 1 FBM 波 / 2 泡テクスチャ / 4 頂点変位 / 8 焼いた流れの参照)。 */
		void SetProfileFlags(uint32_t flags) noexcept { _profileFlags = flags; }
		/**
		* 水面変位バッファ(River.md §11。R16G16F = 高さ m・泡の濃度・WaterDisplacementWindow::kResolution²)。無ければ作る。EffectNode が変位パーティクルを
		* 描き(EffectFeature::AddWaterDisplacementPass)、SetDisplacementWindow で窓を渡す = 次のフレームの水パスが読む。
		* access = グラフへ import するときの現在の状態(グラフの終わりの状態を書き戻す)。
		*/
		[[nodiscard]] rhi::TextureHandle AcquireDisplacementTarget();
		[[nodiscard]] rhi::PipelineAccess& DisplacementAccess() noexcept { return _displacementAccess; }
		void SetDisplacementWindow(const WaterDisplacementWindow& window, bool valid) noexcept
		{
			_displacementWindow = window;
			_displacementValid = valid;
		}

		/** 完了した焼きをテクスチャにする(UploadParams が呼ぶ。テスト用に公開)。 */
		void PumpFlowBakes();
		/** 走っている焼きを全部待って取り込む(テスト用)。 */
		void WaitForFlowBakes();
		[[nodiscard]] bool HasFlowTexture(RiverHandle handle) const;

		/** forward の外部入力(海と同じ。WaterNode が view ごとに与える)。 */
		void SetForwardInputs(const WaterForwardInputs& inputs) noexcept { _forwardInputs = inputs; }
		/** ヘッダ + 全川のパラメータを upload する(グラフごと = 複数ペインで forward 入力が違うため)。川が無ければ no-op。 */
		void UploadParams();

		/**
		* 帯メッシュの純関数(テスト対象。River.md §2-1)。断面ごとに kAcrossSegments+1 頂点: 位置 = center + right × (u × halfWidth)
		* (u = −1..1。y は断面で一定)、normal = +Y、uv = (u, distance)、tangent = (flowDir, 1)。right = (flow.z, 0, −flow.x)。
		* 岸の濡れ帯(全断面で bankWidth > 0 のとき): 水の頂点の後ろに左右 kBankVertices 頂点ずつ。uv = (±(2 + t), 濡れ)
		* (t = 岸を横切る 0..1・濡れ = 水面からの高さと水際からの距離で 0..1。PS は |uv.x| ≥ 1.5 を岸として扱う)。
		* index は +Y が表(巻きは地形格子と同じ規約)。2 断面未満は空。
		*/
		[[nodiscard]] static RenderMeshData BuildRibbon(Span<const RiverRibbonSample> samples);

		/** 断面の表(§13。純関数・テスト用に公開)。水面の勾配は samples の y(沈める前)から。 */
		[[nodiscard]] static RiverProfile BuildProfile(Span<const RiverRibbonSample> samples, Span<const RiverJunctionFoam> junctions,
			float startWhite, float endWhite);
		/**
		* 点(XZ + 水面高さ y)が into の帯の水面の中(横は半幅 × 1.02、高さの差 3 m 以内)なら true と、into の中心線の距離・
		* その点の into の水面高さ(§13 の合流の判定。純関数)。
		*/
		[[nodiscard]] static bool FindRibbonPoint(Span<const RiverRibbonSample> into, float x, float y, float z,
			float& outDistance, float& outSurfaceY);
		static constexpr float kJunctionSink{ 0.05f }; // 合流で流れ込む側の水面を受け側の下へ沈める量(m。重なりの z ファイト防止)

		/**
		* 泡テクスチャの模様(size × size の u8。縦横に継ぎ目なく繰り返す)。大きな泡の穴 + 泡と泡の間の膜 + 濃淡のまだら。
		* GDC 2023 Photon Water の「流速場を flow map にして泡テクスチャを流し、泡の濃度 φ を透明度に」の泡テクスチャ
		* (資産が無いので手続きで作る)。純関数(テスト対象)。
		*/
		[[nodiscard]] static std::vector<uint8_t> GenerateFoamPattern(uint32_t size);

		//--- コマンド(RenderCommandList。§7-7)の宛先。ゲーム側(結線層)はハンドルの入口を呼ばず、ID と値をコマンドで送る ---
		/** その ID の描画物が無ければ作り、あれば置き換える(ID → ハンドルの表はこの Feature が持つ)。 */
		/** 川の水面 1 本(帯の断面列と、流れの焼きの入力を所有して受ける)。同じ帯なら何もしない。pickingId は作る時にだけ使う。 */
		void SetRiver(RiverObjectId id, const RiverSettings& settings, std::vector<RiverRibbonSample> samples,
			RiverFlowDomain flowDomain, uint32_t pickingId);
		/** 外す(無い ID・旧世代宛ては何もしない)。 */
		void RemoveRiver(RiverObjectId id);
		/** 選択の印(無い ID は何もしない。描画物ごとに覚えるので、作り直しても付いたまま)。 */
		void SetRiverSelected(RiverObjectId id, bool selected);
		/** packet 経路で作られて生きている描画物の数(テスト・診断用)。 */
		[[nodiscard]] size_t SceneObjectCount() const noexcept { return _sceneObjects.Count(); }

	private:
		RenderObjectTable<RiverObjectId, TSelectableRenderObject<RiverHandle>> _sceneObjects{};
		static constexpr uint32_t kParamsBufferBytes{ sizeof(WaterShadingHeaderGpu) + kMaxRivers * sizeof(RiverParamsGpu) };

		void RebuildMesh(RiverInstance& instance);
		void ReleaseMesh(RiverInstance& instance);
		void RequestFlowBake(RiverInstance& instance, RiverFlowDomain&& domain);
		void CancelFlowBake(RiverInstance& instance);
		void ReleaseFlowTexture(RiverInstance& instance);
		void UploadProfile(RiverInstance& instance);
		void ReleaseProfile(RiverInstance& instance);
		/** 川どうしの合流を求め直し、変わった川の帯と表を作り直す(§13。帯の増減・変化の同期点で呼ぶ。描画の途中では呼ばない)。 */
		void UpdateJunctions();
		[[nodiscard]] uint32_t AcquireSlot();

		rhi::Device& _device;
		GpuUploadManager& _uploads;
		MaterialSystem& _materials;
		MeshFeature& _meshFeature;
		rhi::PipelineHandle _forwardPipeline{};
		rhi::BufferHandle _paramsBuffer{};
		uint32_t _paramsSrv{ 0xFFFFFFFFu };
		rhi::TextureHandle _foamTexture{};
		uint32_t _foamSrv{ 0xFFFFFFFFu };
		rhi::TextureHandle _displacementTexture{};
		uint32_t _displacementSrv{ 0xFFFFFFFFu };
		rhi::PipelineAccess _displacementAccess{ rhi::PipelineAccess::Undefined };
		WaterDisplacementWindow _displacementWindow{};
		bool _displacementValid{ false };
		std::vector<uint32_t> _slotParamOffsets{}; // MaterialSystem のスロットブロック(生成時に全部登録)
		std::vector<bool> _slotUsed{};
		WaterForwardInputs _forwardInputs{};
		dod::slot_map<RiverInstance> _instances{};
		TaskSystem* _tasks{ nullptr };
		bool _flowBakeEnabled{ true };
		uint32_t _debugView{ 0 };
		uint32_t _profileFlags{ 0 };
		bool _enabled{ true };
	};
}
