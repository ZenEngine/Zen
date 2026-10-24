#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace zen
{
	class MaterialSystem;
	class RenderGraph;
	class ShaderLibrary;
	struct MeshMaterialBinding;

	/** グラフが Time を読む(MeshMaterialBinding::rtSurfaceContextReads の bit。Engine の kMaterialSurfaceReadTime と同じ値)。 */
	inline constexpr uint8_t kRtSurfaceReadTime{ 1u << 0 };
	/** グラフが UV1 を読む / UV0 を読む(同 kMaterialSurfaceReadUv1 / Uv0)。ヒット点で引く UV セットの選択に使う。 */
	inline constexpr uint8_t kRtSurfaceReadUv0{ 1u << 5 };
	inline constexpr uint8_t kRtSurfaceReadUv1{ 1u << 6 };

	/** 焼いたヒット面(3 枚の mip 付きテクスチャの bindless SRV。RtSurfaceBake.md §3.4)。 */
	struct RtBakedSurface final
	{
		uint32_t baseSrv{ 0xFFFFFFFFu };       // A: RGBA8 リニアのベースカラー + 不透明度
		uint32_t emissiveSrv{ 0xFFFFFFFFu };   // B: RGBA16F 発光
		uint32_t roughMetalSrv{ 0xFFFFFFFFu }; // C: RGBA8 粗さ・金属・AO
	};

	/**
	* レイトレのヒット面のマテリアルを UV 空間に焼く(Docs/Design/RtSurfaceBake.md §3.2〜3.4)。RenderSystem が所有する
	* (パラメータブロックの位置 = MeshMaterialBinding::paramOffset は全シーン共有なので、焼いた結果も共有)。
	*
	* - RT のシーンが毎フレーム、使うマテリアルを Request で知らせる。焼けていれば SRV が返る(焼けるまでは null = 解析の値)。
	* - Record が、焼いていない・ブロックが書き換わった(Dynamic Material Instance・再結線)・Time の周期が来たものを、
	*   1 フレームに r.RtSurfaceBake.MaxPerFrame 個まで焼いて mip を作るパスを積む(書き換えが GPU へ写るまでは待つ)。
	* - 長く要求されないエントリはテクスチャを解放する。
	* テクスチャは graph 管理外(bindless で RT の各パスが読む)。焼く間だけ import し、終わりは全シェーダの読みの状態へ戻す。
	*/
	class ZNRENDERER_API RtSurfaceBakeCache final
	{
	public:
		RtSurfaceBakeCache(rhi::Device& device, ShaderLibrary& shaders, MaterialSystem& materials);
		~RtSurfaceBakeCache();

		RtSurfaceBakeCache(const RtSurfaceBakeCache&) = delete;
		RtSurfaceBakeCache& operator=(const RtSurfaceBakeCache&) = delete;

		/**
		* このフレームに RT で使うマテリアルを知らせる。焼いた結果があれば返す(無ければ null。焼く CS が無い binding も null)。
		* 返したポインタは次の Request / Record までしか有効でない。
		* outPending(任意): 焼く対象なのにまだ焼けていない(= このフレームは解析の値で描く)とき true を書く(それ以外は触らない)。
		*/
		[[nodiscard]] const RtBakedSurface* Request(const MeshMaterialBinding& binding, bool* outPending = nullptr);

		/**
		* 焼き(直し)の要るものを graph へ積む。上限(r.RtSurfaceBake.MaxPerFrame)は graph ごと(同じ graph で複数のシーンが
		* 呼んでも共有し、同じエントリを 1 つの graph で 2 回焼かない = 同じテクスチャを 2 回 import しない)。
		*/
		void Record(RenderGraph& graph);

		/**
		* RT の需要が無くて Request / Record を呼ばないフレーム(RT の消費者ゲート。Docs/Design/RayTracing.md §1.1)に、長く要求されない
		* エントリの解放だけを Record と同じ数え方で進める。パスは積まない(要求が 0 件の Record と同じ)。
		*/
		void AdvanceWithoutRequests();

		/**
		* 1 フレームに要求した面とその時点の結果(RT シーンの据え置き。Docs/Design/RayTracing.md §1.2)。CaptureRequests が Record の前に
		* 取り、据え置くフレームは ReplayRequests で同じ要求を繰り返して結果が変わっていないか(焼き上がり・焼き先の作り直し・
		* 結線の差し替え・r.RtSurfaceBake の切り替え)を確かめる。
		*/
		struct RequestRecord final
		{
			uint32_t paramOffset{ 0 };
			rhi::PipelineHandle pipeline{};
			bool readsTime{ false };
			bool baked{ false };   // Request が焼いた結果を返した(= 表は bakedSrvs を指した)
			RtBakedSurface srvs{}; // baked のときだけ意味を持つ
		};
		struct RequestSnapshot final
		{
			bool enabled{ false }; // r.RtSurfaceBake(0 の間は Request が何も記録しない)
			std::vector<RequestRecord> records{};
		};

		/** このフレームに Request された面(重複なし・要求順)とその結果を out へ写す。Record の前に呼ぶ。 */
		void CaptureRequests(RequestSnapshot& out) const;

		/**
		* snapshot と同じ要求をもう一度出す(Request と同じ記録 = 要求の印・焼き直しの候補・解放の猶予)。どれかの結果が snapshot と
		* 違えば false(そこで止める = 呼び側は収集し直して Request を出し直す。同じフレームの重複要求は無視される)。
		*/
		[[nodiscard]] bool ReplayRequests(const RequestSnapshot& snapshot);

		/** Time を読むマテリアルを焼く時刻(秒。描画の view の時刻)。焼き直しの周期もこの時刻で数える。 */
		void SetTimeSeconds(float seconds) noexcept { _timeSeconds = seconds; }

		struct Stats final
		{
			uint32_t entryCount{ 0 };      // テクスチャを持っているエントリ
			uint32_t bakedLastFrame{ 0 };  // 直近の Record で焼いた数
			uint32_t pendingLastFrame{ 0 }; // 直近の Record で上限のため次へ回した数
			/**
			* 直近の Record の後も、焼いた結果がブロックの今の版より古いまま残った要求の数(上限で次へ回した・書き換えがまだ GPU へ
			* 写っていない = このフレームの RT は古い焼きで描く)。焼いたことの無い面は数えない(Request の outPending)。
			*/
			uint32_t staleLastFrame{ 0 };
			uint64_t totalBakes{ 0 };
		};
		[[nodiscard]] const Stats& LastStats() const noexcept { return _stats; }

		/** paramOffset のエントリを焼いた回数(テスト用。無ければ 0)。 */
		[[nodiscard]] uint32_t BakeCount(uint32_t paramOffset) const noexcept;

		/** 焼いたテクスチャの実体(テスト・診断の読み戻し用。焼いていなければ全て無効)。状態は全シェーダの読み。 */
		struct Textures final
		{
			rhi::TextureHandle base{};
			rhi::TextureHandle emissive{};
			rhi::TextureHandle roughMetal{};
			uint32_t resolution{ 0 };
		};
		[[nodiscard]] Textures TexturesOf(uint32_t paramOffset) const noexcept;

	private:
		struct Entry final
		{
			rhi::PipelineHandle pipeline{};
			rhi::TextureHandle base{};
			rhi::TextureHandle emissive{};
			rhi::TextureHandle roughMetal{};
			RtBakedSurface srvs{};
			uint32_t resolution{ 0 };
			uint64_t bakedRevision{ 0 };     // 焼いたときのブロックの版
			float bakedTimeSeconds{ 0.0f };
			uint64_t lastRequestSerial{ 0 };
			uint64_t lastBakeGraph{ 0 };     // 最後に焼いた RenderGraph::Id(1 始まり)
			uint32_t bakeCount{ 0 };
			bool readsTime{ false };
			bool baked{ false };             // 一度でも焼いた(SRV を返してよい)
			bool written{ false };           // テクスチャへ書いたことがある(import の初期状態を Undefined にしない)
		};

		void CreateTextures(Entry& entry, uint32_t resolution);
		void DestroyTextures(Entry& entry);
		void RecordBake(RenderGraph& graph, uint32_t paramOffset, Entry& entry);
		/** Record 1 回ぶん数えを進め、長く要求されないエントリを解放し、統計のエントリ数を数え直す。 */
		void AdvanceSerialAndEvict();

		rhi::Device& _device;
		MaterialSystem& _materials;
		rhi::PipelineHandle _downsamplePipeline{};
		std::unordered_map<uint32_t, Entry> _entries{}; // paramOffset → 焼いた結果
		std::vector<uint32_t> _requested{};             // このフレームに要求された paramOffset(Record で消費)
		uint64_t _requestSerial{ 1 };                   // Record ごとに進む(Request の重複除去と解放の判定)
		uint64_t _budgetGraph{ 0 };
		uint32_t _bakedInBudgetGraph{ 0 };
		float _timeSeconds{ 0.0f };
		Stats _stats{};
	};
}
