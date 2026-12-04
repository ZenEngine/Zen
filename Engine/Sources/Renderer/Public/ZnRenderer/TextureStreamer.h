#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace OffsetAllocator
{
	class Allocator;
}

namespace zen
{
	class DecalFeature;
	class GpuUploadManager;
	class MeshFeature;
	struct MeshInstance;
	class RenderView;
	class TaskSystem;

	/** mip の取り出し結果。 */
	enum class MipAcquireResult : uint8_t
	{
		Ready,   // outData が有効(ReleaseMip まで)
		Pending, // 読み込み中(次のフレーム以降にもう一度呼ぶ)
		Failed,  // 読めない(以後この mip は読めない = 要求は明示的に失敗させる)
	};

	/**
	* ストリーミング中のテクスチャの mip をあとから取り出す口(Renderer は Engine の資産を知らないので、
	* 結線層が cooked の mip ごとのチャンクを非同期に読む実装を渡す。§8)。
	* 所有権は TextureStreamer(共有ポインタ)。呼び出しは全て描画側の所有スレッドから。
	*/
	class ITextureMipSource
	{
	public:
		virtual ~ITextureMipSource() = default;
		/**
		* mip の密パックピクセルを取り出す。Ready なら outData(ReleaseMip まで有効)。
		* Pending なら非同期の読み込みを始めている(次のフレーム以降にもう一度呼ぶ)。
		*/
		[[nodiscard]] virtual MipAcquireResult TryAcquireMip(uint32_t mip, Span<const std::byte>& outData) = 0;
		/** TryAcquireMip で取り出したデータを使い終えた(CPU コピーを捨ててよい)。 */
		virtual void ReleaseMip(uint32_t mip) = 0;
	};

	/** 常駐要求の識別子(TextureStreamer::RequestResidency が返す。0 = 無効)。 */
	struct TextureResidencyRequest final
	{
		uint32_t id{ 0 };
		[[nodiscard]] bool IsValid() const noexcept { return id != 0; }
		[[nodiscard]] bool operator==(const TextureResidencyRequest&) const noexcept = default;
	};

	/** 常駐要求の状態。 */
	enum class TextureResidencyState : uint8_t
	{
		Pending, // 受け入れ済み・まだ揃っていない
		Ready,   // 求めた mip まで GPU で読める(転送完了済み・描画キューはその後に並ぶ)
		Failed,  // 揃わない(理由は TextureResidencyFailure)。自動では再試行しない
	};

	/** 常駐要求の失敗理由(明示的な失敗。呼び出し側は代替テクスチャ等で扱う)。 */
	enum class TextureResidencyFailure : uint8_t
	{
		None,
		OverBudget,      // 受け入れ判定: 受け入れ済みの要求と合わせると予算を超える
		ReadFailed,      // mip の読み出しに失敗した(ファイル欠落・破損)
		OutOfTileMemory, // タイルヒープを確保できない
		TextureReleased, // 揃う前にテクスチャが破棄された
		InvalidTexture,  // 無効な SRV
	};

	/** 常駐要求の束の集計(ゲート・先読みの待ち合わせ用)。 */
	struct TextureResidencySummary final
	{
		uint32_t pending{ 0 };
		uint32_t ready{ 0 };
		uint32_t failed{ 0 };
		/** 待つものが無い(全て Ready か Failed)。 */
		[[nodiscard]] bool IsSettled() const noexcept { return pending == 0; }
	};

	/**
	* テクスチャストリーミング(mip 単位の常駐管理)。真実 = Docs/Design/VideoMemoryBudget.md §4〜§8。
	*
	* - GPU 実体は**予約(タイル)テクスチャ**。SRV の bindless index は生存中ずっと同じなので、マテリアルの
	*   パラメータブロック(SRV を焼き込み済み)は触らない。mip は 64 KB タイルのヒープへ mip 単位でマップする。
	* - mip tail(64 KB 未満の末尾 mip)は常に常駐。それより細かい mip を要求に応じて足し引きする。
	* - シェーダは**常駐下限 mip 表**(bindless の固定番号 WellKnownSrv::TextureMinMip。SRV index ごとに 1 バイト)で
	*   サンプルをクランプし、未マップの mip を読まない(ZnShaders/Scene/ZenMaterial.slang)。
	* - 要求は CPU の見積もり(AccumulateView: インスタンスの距離 × 画面解像度 × テクスチャ寸法)。1 フレーム遅れで
	*   BeginFrame が決定する: 読み込み(マップ → 部分アップロード → 表を下げる)と、追い出し(表を上げる →
	*   そのフレームが GPU で終わってからアンマップ・タイル解放)。
	* - ピクセルは今は CPU に全 mip を持つ(cooked 形式に mip ごとの配置表が入るまで。§6 段 4)。GPU メモリだけを
	*   出し入れする段(§6 段 3 の発展)。
	* - 常駐要求(RequestResidency): 「この mip まで読めること」を求める識別子つきの要求。受け入れ時に予算で判定し、
	*   入らなければ明示的に失敗させる(OverBudget)。受け入れた要求の mip は、予算超過中の追い出しでも他の要求の
	*   優先度でも落とさない(解放されるまで守る)。状態(Pending/Ready/Failed)はフレームの先頭で進み、変化は
	*   TakeResidencyChanges で知る。同期で揃える経路は持たない(バインドで I/O しない)。
	*/
	class ZNRENDERER_API TextureStreamer final
	{
	public:
		/**
		* 画面上の UV 1 単位のピクセル数 → 要る mip(最も細かい mip の番号。floor(log2(最大辺 / pixelsPerUvUnit) + mipBias)を
		* [0, mipCount − 1] に丸める)。ストリーミングの見積もりの式そのもの(RendererTests SamplerFeedbackMip が
		* GPU の Sampler Feedback = 実際にサンプルが触れた mip と突き合わせる)。
		*/
		[[nodiscard]] static uint8_t MipForPixelsPerUv(uint32_t width, uint32_t height, uint32_t mipCount, float pixelsPerUvUnit,
			float mipBias) noexcept;

		TextureStreamer(rhi::Device& device, GpuUploadManager& uploads);
		~TextureStreamer();

		TextureStreamer(const TextureStreamer&) = delete;
		TextureStreamer& operator=(const TextureStreamer&) = delete;

		struct CreateDesc final
		{
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			uint32_t mipCount{ 1 };
			rhi::TextureFormat format{ rhi::TextureFormat::Undefined };
			bool srgb{ false };
			Span<const std::byte> pixels{}; // mip firstMip..mipCount-1 の密パック連結(RenderTextureSystem::Desc と同じ規約)
			uint32_t firstMip{ 0 };          // pixels の先頭 mip(= mipCount ならピクセル無し = 全て mipSource から読む)
			const char8_t* debugName{ nullptr };
			/**
			* mip を後からディスクから取り出す口(あれば CPU には mip tail だけを残し、細かい mip は要求時に読む。
			* 無ければ pixels の全 mip をコピーして持つ = 手続き生成・旧形式)。
			*/
			std::shared_ptr<ITextureMipSource> mipSource{};
			/** 資産由来なら資産の identity(診断の一覧 CollectTextureInfos に出す。手続き生成などは既定 = 無効のまま)。 */
			Guid assetId{};
		};

		struct Created final
		{
			rhi::TextureHandle texture{};
			uint32_t srvIndex{ rhi::InvalidBindlessIndex };
		};

		/**
		* ストリーミングが有効か(r.Streaming.Enabled)。無効 = **全 mip を求めるポリシー**(別の経路ではない): 予約テクスチャ・
		* 非同期の読み込みはそのまま、全テクスチャの目標を mip 0 にし、落とさない(予算超過でも)。切り替えは即座に効く。
		*/
		[[nodiscard]] static bool IsEnabled() noexcept;
		/**
		* 常駐下限 mip 表のどこかが変わった回数(プロセスの全ストリーマの通算。単調増加)。影のキャッシュが Masked の静的な
		* キャスターを描き直す契機(粗い mip はマスクの細部を消しうる。Docs/Design/ShadowCache.md §4.3)。
		*/
		[[nodiscard]] static uint64_t MinMipChangeSerial() noexcept;

		/**
		* ストリーミング対象として作る(予約テクスチャ + mip tail を常駐)。対象外(形式・寸法・mip 数・無効化)なら
		* texture が無効の Created を返す = 呼び出し側は通常のテクスチャで作る。
		* 初期常駐 = GPU のタイリングが決める mip tail。pixels が mip tail を含めば作成時に書く(すぐ表示できる)。
		* 含まなければ mipSource から**非同期に**読み、書き終えたフレームで表示できるようになる(IsDisplayable /
		* TakeDisplayChanges。それまで SRV を使ってはいけない)。同期の読み込みはしない。
		*/
		[[nodiscard]] Created TryCreate(const CreateDesc& desc);

		/** ストリーミング中のテクスチャか(srv で引く)。 */
		[[nodiscard]] bool IsStreamed(uint32_t srvIndex) const noexcept;
		/** SRV を読んでよいか(mip tail が GPU で書き終わった。ストリーミング対象外 = 常に true)。 */
		[[nodiscard]] bool IsDisplayable(uint32_t srvIndex) const noexcept;
		/** mip tail を読めなかった(以後も表示できない。資産の再ロードまで)。 */
		[[nodiscard]] bool HasFailed(uint32_t srvIndex) const noexcept;
		/** 前回から表示できるようになった / 失敗が確定したテクスチャ(srv)を取り出す(結線層の引き直し用)。 */
		[[nodiscard]] std::vector<uint32_t> TakeDisplayChanges();

		/**
		* 常駐要求: srv のテクスチャを finestMip(0 = 全 mip)まで GPU で読める状態にする。非同期(このフレームでは揃わない)。
		*  - 受け入れ判定: 受け入れ済みの全要求が守る mip のタイルと合わせて予算(ResidencyBudgetBytes)に入らなければ
		*    即座に Failed(OverBudget)。受け入れたら Pending → 揃ったフレームの先頭で Ready。
		*  - 受け入れた要求の mip は解放(ReleaseResidency)まで落とさない(予算超過中の追い出しも、見積もりの要求が
		*    途絶えても)。後から来た要求が優先度で押しのけることもない。
		*  - ストリーミング対象外(通常テクスチャ = 全 mip 常駐)は即座に Ready。無効な SRV は Failed(InvalidTexture)。
		* 返した識別子は呼び出し側が ReleaseResidency で返す(Failed でも記録は残るので返すこと)。
		*/
		[[nodiscard]] TextureResidencyRequest RequestResidency(uint32_t srvIndex, uint8_t finestMip);
		/** 要求を返す(守っていた mip は通常の見積もりの管理へ戻る)。無効・返却済みは何もしない。 */
		void ReleaseResidency(TextureResidencyRequest request);
		/** 状態(返却済み・無効 = Failed)。 */
		[[nodiscard]] TextureResidencyState GetResidencyState(TextureResidencyRequest request) const noexcept;
		[[nodiscard]] TextureResidencyFailure GetResidencyFailure(TextureResidencyRequest request) const noexcept;
		/** 要求のテクスチャの SRV(返却済み・無効 = InvalidBindlessIndex)。 */
		[[nodiscard]] uint32_t GetResidencySrv(TextureResidencyRequest request) const noexcept;
		/** 前回から Pending → Ready / Failed へ変わった要求を取り出す(結線層が再解決の通知に使う)。 */
		[[nodiscard]] std::vector<TextureResidencyRequest> TakeResidencyChanges();
		/** 要求の束を集計する(返却済み・無効は Failed に数える)。 */
		[[nodiscard]] TextureResidencySummary SummarizeResidency(Span<const TextureResidencyRequest> requests) const noexcept;

		/**
		* 先読み: view から見えるマテリアルのテクスチャ(AccumulateView と同じ見積もり)について、要る mip までの常駐要求を
		* 出して outRequests へ足す(次のカメラカット・シーケンスのショット・暗転明けの見た目を先に揃える)。要求は
		* RequestFittedResidency で受け入れ予算に収めてから出す(プール上限より多くは求めない)。待つかどうかは呼び出し側が決める
		* (TextureResidencyGate)。返却は呼び出し側。
		*/
		void PrefetchView(const RenderView& view, const MeshFeature& meshes, std::vector<TextureResidencyRequest>& outRequests);

		/** まとめて出す常駐要求の 1 件(RequestFittedResidency)。 */
		struct ResidencyWish final
		{
			uint32_t srvIndex{ rhi::InvalidBindlessIndex };
			uint8_t finestMip{ 0 };          // 求める最も細かい mip
			float pixelsPerUvUnit{ 0.0f };   // 見積もりの元(画面上の UV 1 単位のピクセル数。0 = 不明)。収めるとき、どれを先に粗くするかに使う
		};
		/**
		* 常駐要求をまとめて出す。合計が受け入れ予算(ResidencyBudgetBytes − 受け入れ済み)を超えるなら、先に FitTargetsToPool と同じ順で
		* 求める mip を粗くして収めてから出す = 先着順に OverBudget で失敗させない(どれが粗くなるかは要求の中身で決まる)。
		* 予算が無制限・合計が収まるなら、求めたとおりに出す。同じテクスチャが複数あれば細かい方へまとめる。返した識別子は呼び出し側が返す。
		*/
		void RequestFittedResidency(Span<const ResidencyWish> wishes, std::vector<TextureResidencyRequest>& outRequests);

		/**
		* 受け入れ判定に使う予算[bytes](mip tail を除いた、要求が守れるタイルの上限)。
		* OS の予算 − ストリーミング以外の使用量(不明なら上限なし)。r.Streaming.PoolSizeMB > 0 なら、それとの小さい方。
		*/
		[[nodiscard]] uint64_t ResidencyBudgetBytes() const noexcept;

		/**
		* 登録を外して破棄する(テクスチャ・タイルは GPU 完了後に解放。呼び出し側は texture を DestroyTexture しない)。
		* 表の値はすぐ 0 に戻す(同じ SRV index を後で別テクスチャが使ってもクランプが残らないように)。
		*/
		void Release(rhi::TextureHandle texture);

		/**
		* 要求: このテクスチャの UV 1 単位が画面上で pixelsPerUvUnit ピクセルを占める(= 必要な mip は
		* log2(テクスチャ寸法 / pixelsPerUvUnit))。同じフレームの要求は最も細かい mip を取る。
		*/
		void RequestByScreenSize(uint32_t srvIndex, float pixelsPerUvUnit);

		/**
		* 1 view ぶんの見積もり(インスタンスの距離と画面解像度 → マテリアルのテクスチャへ要求)。
		* 既定(r.Streaming.EstimateMode 1)はインスタンスをチャンクに分けてワーカーで集め、テクスチャごとに「画面上の UV 1 単位の
		* ピクセル数」の最大だけを残してから mip を 1 回求める(MipForPixelsPerUv は ppu について単調 = 要求ごとに求めて最小を取る
		* 従来の結果と同じ。VideoMemoryBudget.md §8.7)。0 = 従来の逐次(要求ごとに mip を求める。比較・計測用)。
		*/
		/**
		* occludedInstanceBits(省略可): bit = MeshHandle の index。立っているインスタンスは、視錐台の内側でも「箱が Hi-Z に隠れている」
		* (他の物に隠れている)として、視錐台の外と同じ倍率(r.Streaming.HiddenScale)で粗く要求する。空 = 視錐台だけを見る。
		* 出どころは ViewState::instanceVisibility(数フレーム遅れ)。
		*/
		void AccumulateView(const RenderView& view, const MeshFeature& meshes, Span<const uint64_t> occludedInstanceBits = {});

		/**
		* 1 view ぶんのデカールの見積もり: デカールの箱(向きのある箱)の一番近い点までの距離と画面解像度から、マテリアルのテクスチャへ
		* 要求を出す。UV の 1 単位は箱の幅・高さ(投影の面)に広がる = 画面上の UV 1 単位のピクセル数 = 画面上の 1 m × 幅と高さの大きい方
		* (マテリアルが UV に掛けている倍率 = タイリングで割る。メッシュと同じ)。視錐台の外は r.Streaming.HiddenScale 倍(メッシュと同じ)。
		* 遮蔽は見ない(デカールは GPU のカリングに載らない)。AccumulateView と同じフレームの要求として最大を取る。
		*/
		void AccumulateDecals(const RenderView& view, const DecalFeature& decals);

		/**
		* 見積もりを分けるのに使う TaskSystem(非所有。RenderSystem::SetTaskSystem 経由で EngineLoop が注入。null = 逐次)。
		* ワーカー上から呼ばれたとき(ネスト)も逐次。結果は分け方に依らない(テクスチャごとの最大 = 順序に依らない)。
		*/
		void SetTaskSystem(TaskSystem* taskSystem) noexcept { _taskSystem = taskSystem; }

		/**
		* 1 描画フレームに 1 回(RenderSystem::BeginRenderFrame)。前フレームの要求から読み込み/追い出しを決め、
		* マップ更新(キューへ即時)とアップロード(GpuUploadManager へ積む)と表の更新を行う。
		*/
		void BeginFrame();

		struct Stats final
		{
			uint32_t streamedTextures{ 0 };
			uint32_t requestedTextures{ 0 };   // 受け入れ済みの常駐要求があるテクスチャ
			uint32_t residencyRequests{ 0 };   // 生きている常駐要求(Failed を含む)
			uint64_t committedBytes{ 0 };      // 受け入れ済みの要求が守るタイル(mip tail を除く)
			uint64_t residentBytes{ 0 };   // マップ中のタイル(mip tail を含む)
			uint64_t tileHeapBytes{ 0 };
			uint32_t tileHeapCount{ 0 };
			uint32_t mipsStreamedInLastFrame{ 0 };
			uint32_t mipsDroppedLastFrame{ 0 };
			uint32_t pendingReleases{ 0 };
			// 診断(gpu.memdump の撮影条件): 決定に効く設定の今の値。
			bool enabled{ true };              // r.Streaming.Enabled(false = 全 mip を求めるポリシー)
			uint64_t poolLimitBytes{ 0 };      // r.Streaming.PoolSizeMB(既定 1000 MB。0 = 上限なし = OS の VRAM 予算にだけ従う)
			int32_t forceTopMip{ -1 };         // r.Streaming.ForceTopMip(-1 = 無効)
			// プール上限に収めるために目標を粗くした結果(直近の決定)。0 = 要求が上限に収まっている。
			uint32_t budgetLimitedTextures{ 0 }; // 目標を粗くしたテクスチャの数
			uint64_t budgetShortfallBytes{ 0 };  // 粗くしたことで諦めた量(収める前の目標の量 − 収めた後の量)
			// 直近の決定の目標より細かく常駐している量(residentBytes の内数)。keepCachedMips = true ならキャッシュ(場所が要るまで残す)、
			// false なら追い出し待ち。residentBytes − cachedBytes = 今要る量(+ 転送中)。
			uint64_t cachedBytes{ 0 };
			bool keepCachedMips{ false };      // 直近の決定がキャッシュを残したか(プール上限あり・OS の予算内・r.Streaming.DropCachedMips 0)
			// 直近の決定が実際に使った上限(0 = 上限なし)。r.Streaming.LimitPoolSizeToVRAM 1 のときは poolLimitBytes と
			// 「OS の予算 − ストリーミング以外の使用量 − 余裕」の小さい方 = poolLimitBytes より小さければ、VRAM の空きがプールを絞っている。
			uint64_t effectivePoolLimitBytes{ 0 };
			uint32_t pendingTails{ 0 };        // mip tail を読み込み中(まだ表示できない)
			// 収束の観測(自動検証が「落ち着いてから撮る」ため): 直近の決定の目標 mip と常駐 mip が違うテクスチャ
			// (細かくする読み込み待ち = 取り出し口の I/O・転送・予算による保留 / 粗くする追い出し待ち)と、転送中の mip。
			uint32_t unsettledTextures{ 0 };
			uint32_t inFlightMips{ 0 };
		};
		[[nodiscard]] Stats GetStats() const noexcept;

		/** 診断: テクスチャの常駐状態(IsStreamed の srv のみ有効)。 */
		/** 見積もりを分ける区画の数の上限(r.Streaming.FramesForFullUpdate の上限)。 */
		static constexpr uint32_t kMaxEstimateSlices{ 8 };

		struct TextureState final
		{
			uint8_t residentTopMip{ 0 }; // 常駐している最も細かい mip
			uint8_t wantedTopMip{ 0 };   // 直近の要求(最も細かい mip)
			uint8_t firstPackedMip{ 0 }; // mip tail の先頭(これ以上は常に常駐)
			uint8_t mipCount{ 0 };
		};
		[[nodiscard]] TextureState GetTextureState(uint32_t srvIndex) const noexcept;

		/**
		* 診断: ストリーミング中のテクスチャ 1 枚(gpu.memdump の streaming.textures。Docs/Design/GpuMemoryView.md §4)。
		* バイト数はどちらもタイル単位(64 KB)の GPU メモリ = 同じ物差しで「全 mip を置いた場合」と「今置いている分」を比べられる。
		*/
		/**
		* 診断(r.Streaming.TrackRequesters = 1 のときだけ集める): テクスチャの見積もりの要求のうち、一番細かいものを出した
		* インスタンスとその入力。「なぜこの mip を要求しているか」を 1 回のダンプで追う。
		*/
		struct RequesterInfo final
		{
			bool valid{ false };
			Guid meshAssetId{};          // メッシュの資産(資産由来でなければ無効)
			uint32_t viewIndex{ 0 };     // LastFrameViews の番号
			uint32_t subMesh{ 0 };
			uint32_t materialSlot{ 0 };
			float worldX{ 0.0f };        // インスタンスの箱の中心(ワールド)
			float worldY{ 0.0f };
			float worldZ{ 0.0f };
			float boxSizeX{ 0.0f };      // メッシュのローカルの箱の大きさ(拡大前)
			float boxSizeY{ 0.0f };
			float boxSizeZ{ 0.0f };
			float maxScale{ 0.0f };      // インスタンスの最大の拡大率
			float distance{ 0.0f };      // カメラから箱までの距離(下限 0.05 を掛けた後)
			float uvDensity{ 0.0f };     // 使った UV 密度(uvSetMask で UV0 / UV1 / 低い方を選んだ後。0 = 不明 = 直径の近似)
			uint8_t uvSetMask{ 0 };      // マテリアルがこのテクスチャを読む UV(1 = UV0・2 = UV1・4 = メッシュの UV でない。和。0 = 不明)
			float uvScale{ 1.0f };       // マテリアルが UV に掛けている倍率(タイリング。1 = なし / 不明)。要求の値はこれで割ってある
			bool subMeshBox{ false };    // 距離と視錐台をサブメッシュの箱で取ったか(false = メッシュ全体の箱)
			float pixelsPerUvUnit{ 0.0f }; // 要求の値(視錐台の外の倍率と UV の倍率を掛けた後 = テクスチャ 1 枚が画面上で何ピクセルか)
			bool inFrustum{ true };
			bool occluded{ false };      // 視錐台の内側だが、箱が Hi-Z に隠れている(r.Streaming.OcclusionHidden。数フレーム遅れの判定)
			uint32_t requestCount{ 0 };  // このテクスチャへ要求を出した(インスタンス × サブメッシュ)の数
			uint32_t inFrustumCount{ 0 }; // そのうち視錐台に掛かっていた数
		};

		struct TextureInfo final
		{
			String name{};               // 作成時の debugName(無ければ空)
			Guid assetId{};              // 資産の identity(CreateDesc::assetId。資産由来でなければ無効)
			uint32_t srvIndex{ rhi::InvalidBindlessIndex };
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			rhi::TextureFormat format{ rhi::TextureFormat::Undefined };
			uint8_t mipCount{ 0 };
			uint8_t tailMip{ 0 };        // mip tail の先頭(これ以上は常に常駐)
			uint8_t residentMip{ 0 };    // 常駐している最も細かい mip
			uint8_t wantedMip{ 0xFF };   // 直近の見積もりの要求(最も細かい mip。0xFF = 要求なし = どのビューからも見えていない)
			// 直近の決定の目標(最も細かい mip)。見積もり(wantedMip)に加えて、常駐要求が守る mip・ストリーミング無効・
			// ForceTopMip・読めない mip で決まる。まだ決めていない(mip tail の表示前)なら residentMip と同じ。
			uint8_t targetMip{ 0 };
			uint8_t requiredMip{ 0xFF }; // 受け入れ済みの常駐要求が守る最も細かい mip(0xFF = 要求なし)
			uint64_t fullBytes{ 0 };     // 全 mip を常駐させた場合のタイル(mip tail を含む)
			uint64_t residentBytes{ 0 }; // 今マップしているタイル(mip tail と転送中の mip を含む。合計 = Stats::residentBytes)
			uint64_t wantedBytes{ 0 };   // wantedMip までだけ常駐させた場合のタイル(要求なし = mip tail だけ)
			// targetMip までだけ常駐させた場合のタイル。residentBytes − targetBytes が正 = 追い出し待ち(落とせる)、負 = 読み込み待ち。
			// targetBytes − wantedBytes = 見積もりより多く持たせている分(常駐要求・ポリシー)。
			uint64_t targetBytes{ 0 };
			RequesterInfo requester{};   // r.Streaming.TrackRequesters = 1 のときだけ valid
		};
		/** ストリーミング中の全テクスチャ(residentBytes の大きい順。同じなら SRV index の小さい順 = 並びは決まる)。 */
		[[nodiscard]] std::vector<TextureInfo> CollectTextureInfos() const;

		/**
		* 診断: 見積もり(AccumulateView)に使ったビュー 1 つ(gpu.memdump の capture.views)。wantedMip はこの入力で決まるので、
		* 2 つのダンプを比べるときに「同じ条件で撮ったか」をこれで確かめる。見積もりは距離だけを見る(視錐台・遮蔽は見ない)。
		*/
		struct ViewInfo final
		{
			uint32_t width{ 0 };         // 内部解像度
			uint32_t height{ 0 };
			uint32_t outputWidth{ 0 };   // 出力解像度(見積もりに使うのはこの高さ)
			uint32_t outputHeight{ 0 };
			float cameraX{ 0.0f };
			float cameraY{ 0.0f };
			float cameraZ{ 0.0f };
			float projectionScaleY{ 0.0f }; // 投影行列の縦の倍率(透視なら 1 / tan(縦 FOV / 2))
			bool orthographic{ false };
		};
		/** 直近の BeginFrame が決定に使った見積もりのビュー(= その前のフレームに AccumulateView へ渡されたもの。wantedMip と同じ世代)。 */
		[[nodiscard]] Span<const ViewInfo> LastFrameViews() const noexcept { return _viewsLastFrame; }

		/**
		* 常駐下限 mip 表の値: bit 0..6 = 常駐している最も細かい mip(シェーダのクランプ)、bit 7 = ストリーミング中の印
		* (デバッグ表示が「対象外(0)」と「mip 0 まで常駐(0x80)」を見分ける)。シェーダは & 0x7F で読む。
		*/
		static constexpr uint8_t kMinMipStreamedFlag{ 0x80 };
		/** 表のバッファの後半(この位置 + SRV index)= mip tail の先頭(常に常駐する最も細かい mip。対象外は 0)。
		* シェーダ ZnShaders.Scene.TextureStreaming の kTextureTailMipTableOffset と同じ値(影の Masked のクランプ。ShadowCache.md §14.2)。 */
		static constexpr uint32_t kTailMipTableOffset{ rhi::BindlessResourceCapacity };

		/** 常駐下限 mip 表の GPU バッファ(テスト/診断用)。 */
		[[nodiscard]] rhi::BufferHandle MinMipTableBuffer() const noexcept { return _minMipBuffer; }

		/**
		* tileCount タイルを 1 範囲で置くために新しく作るヒープのタイル数(テスト用に公開)。OffsetAllocator は要求を
		* 浮動小数風のビン(有効桁 4 bit)へ切り上げて探すので、ヒープをちょうど tileCount にすると 197 → 208 のように
		* 切り上がった要求が入らない。切り上げたビンの値で作る(無駄は最大 12.5%)。
		*/
		[[nodiscard]] static uint32_t TileHeapSizeFor(uint32_t tileCount) noexcept;

		/** プール上限に収める計算の入力 1 件(テクスチャ 1 枚の目標。FitTargetsToPool)。 */
		struct PoolFitItem final
		{
			const rhi::ReservedTextureTiling* tiling{ nullptr }; // mip ごとのタイル数と mip tail の先頭
			uint32_t srvIndex{ 0 };
			Guid assetId{};                // 同点の決着(資産の identity。無効なら SRV の番号)
			uint8_t target{ 0 };           // 目標(入出力。FitTargetsToPool が粗くする)
			uint8_t unbudgeted{ 0 };       // 出力: 上限に収める前の目標
			uint8_t coarsestTarget{ 0 };   // これより粗くしない(mip tail の先頭と、常駐要求が守る mip の細かい方)
			uint8_t residentTop{ 0 };      // 今常駐している最も細かい mip(揺れ止め)
			bool hasExactMip{ false };     // 見積もりの端数つきの mip があるか
			float exactMip{ 0.0f };        // 見積もりの端数つきの mip(log2(寸法 / ppu) + 補正。丸める前)
		};
		struct PoolFitResult final
		{
			uint64_t totalBytes{ 0 };      // 収めた後の合計(fixedBytes を含む)。上限を超えたまま = これ以上粗くできるものが無い
			uint32_t limitedTextures{ 0 }; // 目標を粗くしたテクスチャの数
			uint64_t shortfallBytes{ 0 };  // 粗くしたことで諦めた量
		};
		/** 今常駐している mip を落とす段の「失う細かさ」に掛ける倍率(FitTargetsToPool の揺れ止めの既定)。 */
		static constexpr float kPoolResidentStickiness{ 1.25f };
		/**
		* 目標の合計(fixedBytes = mip tail など動かせない分を含む)がプール上限に収まるまで、目標を粗くする(テスト用に公開。デバイスに依らない)。
		* 結果は入力(要求・今の常駐・上限)だけで決まり、items の並びには依らない。coarsestTarget より粗くはしないので、
		* それだけで上限を超えるなら超えたまま返る。粗くする順は .cpp の説明(Docs/Design/VideoMemoryBudget.md §8.2)。
		*/
		/**
		* プール上限を OS の VRAM 予算に収める: poolCap と「予算 − ストリーミング以外の使用量 − 余裕」の小さい方。
		* ストリーミング以外の使用量 = プロセスの使用量 − tileHeapBytes(タイルヒープはストリーマが出し入れする分)。
		* 予算が不明(memory.IsKnown() が false)なら poolCap のまま。poolCap = 0(上限なし)は 0 のまま(OS の予算超過の経路だけが働く)。
		* 予算を超えてから落とす(キャッシュを一斉に落として読み直す = 引っかかりと不足)のではなく、超える前にキャッシュの追い出しと
		* 目標の調整で収めるための値。結果は入力だけで決まる(状態を持たない)。
		*/
		[[nodiscard]] static uint64_t PoolCapWithinOsBudget(uint64_t poolCap, const rhi::VideoMemoryStatus& memory, uint64_t tileHeapBytes,
			uint64_t marginBytes) noexcept;

		static PoolFitResult FitTargetsToPool(Span<PoolFitItem> items, uint64_t fixedBytes, uint64_t poolCap,
			float residentStickiness = kPoolResidentStickiness);

	private:
		// タイルヒープ 1 個 = 4 MB(Snowdrop は 64 MB。確保済みで使っていない領域 = 端数を小さくする。
		// VidMM にとっても小さいブロックのほうが VRAM に置きやすい)。1 枚の mip は複数のヒープ/範囲に分けて置ける
		// (kMaxRangesPerMip まで)ので、大きい mip もこの単位で足りる。それでも足りない残りは専用の大きさで作る。
		static constexpr uint32_t kTilesPerHeap{ 64 };
		static constexpr uint32_t kMaxRangesPerMip{ 8 };
		static constexpr uint16_t kInvalidHeap{ 0xFFFF };

		struct TileRange final
		{
			uint16_t heapIndex{ kInvalidHeap };
			uint32_t offset{ 0 };
			uint32_t metadata{ 0 }; // OffsetAllocator の解放用
			uint32_t count{ 0 };
			[[nodiscard]] bool IsValid() const noexcept { return heapIndex != kInvalidHeap; }
		};

		/** 1 枚の mip(または mip tail)のタイル。先頭から順に ranges[0], ranges[1]… の線形タイル列に対応する。 */
		struct TileAllocation final
		{
			TileRange ranges[kMaxRangesPerMip]{};
			uint8_t rangeCount{ 0 };
			[[nodiscard]] bool IsValid() const noexcept { return rangeCount > 0; }
			[[nodiscard]] uint32_t TileCount() const noexcept
			{
				uint32_t count{ 0 };
				for (uint8_t index{ 0 }; index < rangeCount; ++index)
				{
					count += ranges[index].count;
				}
				return count;
			}
		};

		struct TileHeap final
		{
			rhi::HeapHandle heap{};
			std::unique_ptr<OffsetAllocator::Allocator> allocator{};
			uint32_t tileCount{ 0 };
			uint32_t usedTiles{ 0 };
			uint32_t idleFrames{ 0 };
		};

		struct Entry final
		{
			rhi::TextureHandle texture{};
			uint32_t srvIndex{ rhi::InvalidBindlessIndex };
			String name{}; // 診断用(CollectTextureInfos)
			Guid assetId{}; // 診断用(同上)
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			rhi::TextureFormat format{ rhi::TextureFormat::Undefined };
			uint8_t mipCount{ 0 };
			rhi::ReservedTextureTiling tiling{};
			// CPU のピクセル: mipSource があれば mip tail(firstPackedMip 以降)だけ、無ければ全 mip。
			// mipOffsets は pixels 内の位置(pixels に無い mip は使わない)。
			std::shared_ptr<ITextureMipSource> mipSource{};
			std::vector<std::byte> pixels{};
			size_t mipOffsets[rhi::MaxReservedTextureMips]{};
			size_t mipBytes[rhi::MaxReservedTextureMips]{};
			uint8_t residentTop{ 0 };
			uint8_t requestedTop{ 0xFF }; // 今フレームに集めている要求(0xFF = 要求なし)
			// 見積もりの「画面上の UV 1 単位のピクセル数」の最大(今フレーム分 / 前フレーム分。0 = 見積もりの要求なし)。
			// プールに収めるとき、どれを先に粗くするかの判断に使う(端数のぶんだけ余裕がある = 失う細かさが小さい)。
			float requestedPpu{ 0.0f };
			float wantedPpu{ 0.0f };
			// メッシュの見積もりの要求(r.Streaming.FramesForFullUpdate で分けた区画ごと)。区画 s には「インスタンスの番号 % 区画数 == s」の
			// インスタンスの要求が入り、その区画を見積もったフレームに上書きされる(= 各インスタンスの要求は区画数フレームぶん残る)。
			// 決定(BeginFrame)は全区画と requestedTop / requestedPpu(その場の要求: デカール・RequestByScreenSize)を合わせる。
			uint8_t sliceTop[kMaxEstimateSlices]{ 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
			float slicePpu[kMaxEstimateSlices]{};
			uint8_t wantedTop{ 0xFF };    // 前フレームの要求(決定に使う)
			uint32_t coarserFrames{ 0 };  // 要求が常駐より粗い状態が続いたフレーム数(追い出しの遅延)
			// 統計(stats.TextureStreaming。ShadowCache.md §14.4): 最後に mip を上げた / 下げたフレーム(行ったり来たりの検出)。
			uint64_t lastUpFrame{ 0 };
			uint64_t lastDownFrame{ 0 };
			uint8_t targetTop{ 0xFF };    // 直近の決定の目標 mip(0xFF = まだ決めていない = mip tail の表示前。Stats の収束観測用)
			// 受け入れ済みの常駐要求が守る最も細かい mip(0xFF = 要求なし)。これより粗い mip は落とさない。
			uint8_t requiredTop{ 0xFF };
			// 読み込める最も細かい mip(読み出しに失敗した mip より粗い側)。見積もりもこれより細かくは求めない。
			uint8_t loadableTop{ 0 };
			TileAllocation mipTiles[rhi::MaxReservedTextureMips]{};
			TileAllocation tailTiles{};
			// コピーキューで転送中の mip(1 テクスチャ 1 枚まで)。フェンス完了を見てから常駐に数え、表を下げる。
			uint8_t inFlightMip{ 0xFF };
			rhi::SyncPoint inFlightSync{};
			TileAllocation inFlightTiles{};
			uint8_t acquiredMip{ 0xFF }; // mipSource から取り出し中(コピー提出後に ReleaseMip)
			// mip tail: 作成時に書けなかったものは mipSource から非同期に読む。書き終えて(コピー完了)表示できる。
			bool tailReady{ false };
			bool tailInFlight{ false };
			bool tailFailed{ false };
			rhi::SyncPoint tailSync{};
		};

		struct ResidencyRecord final
		{
			uint32_t srvIndex{ rhi::InvalidBindlessIndex };
			uint8_t finestMip{ 0 };
			TextureResidencyState state{ TextureResidencyState::Pending };
			TextureResidencyFailure failure{ TextureResidencyFailure::None };
		};

		enum class StreamInResult : uint8_t
		{
			Started,
			Waiting,    // 取り出し口の読み込み中
			ReadFailed, // 取り出し口が読めない / 大きさが規約と違う
			OutOfTiles, // タイルを確保できない
		};

		/** GPU 完了待ちの解放(アンマップ + タイル解放)。 */
		struct PendingRelease final
		{
			rhi::TextureHandle texture{}; // 無効 = テクスチャごと破棄済み(アンマップ不要)
			uint8_t mip{ 0 };
			bool tail{ false };
			TileAllocation tiles{};
			uint64_t frame{ 0 };
			// コピーキューの転送がまだ終わっていないかもしれないタイル(破棄したテクスチャの転送中 mip)。
			bool hasCopySync{ false };
			rhi::SyncPoint copySync{};
		};

		/** コピーキューへ積む 1 件(mip 1 枚を丸ごと。data は密に詰めた行)。 */
		struct CopyItem final
		{
			rhi::TextureHandle texture{};
			uint8_t mip{ 0 };
			Span<const std::byte> data{};
		};

		/** count 枚のタイルを確保する(連続範囲を優先。無ければ空きの断片を大きい順に埋め、足りない分は新しいヒープ)。 */
		[[nodiscard]] TileAllocation AllocateTiles(uint32_t count);
		[[nodiscard]] TileRange AllocateRange(uint32_t count, bool allowNewHeap);
		void FreeTiles(const TileAllocation& allocation);
		void FreeRange(const TileRange& range);
		/** allocation のタイルを mip(または mip tail)へマップする(範囲ごとに 1 件)。 */
		void MapTiles(rhi::TextureHandle texture, uint8_t mip, bool tail, const TileAllocation& allocation);
		/**
		* 追い出し待ち(表は上げ済み・アンマップ前)の mip を、そのタイルのまま常駐へ戻す。マップも中身も生きているので
		* 再マップしない = 古い表で読みうる実行中の描画と競合しない(新しいタイルへの再マップは、読みうる描画が終わるまで
		* してはいけない)。戻せたら true。
		*/
		[[nodiscard]] bool TryRestorePending(Entry& entry, uint8_t mip);
		/**
		* view から見えるマテリアルのテクスチャごとに fn(srv, 画面上の UV 1 単位のピクセル数)(逐次。PrefetchView と
		* r.Streaming.EstimateMode 0 の AccumulateView。ppu の式は AccumulateViewDense と共通の関数 = 同じ値)。
		*/
		/** sliceCount > 1 なら「インスタンスの番号 % sliceCount == slice」のインスタンスだけ(1 = 全部)。 */
		template<typename Fn>
		void ForEachViewTexture(const RenderView& view, const MeshFeature& meshes, Span<const uint64_t> occludedInstanceBits,
			uint32_t sliceCount, uint32_t slice, Fn&& fn) const;
		/** 見積もりの要求を区画へ入れる(同じフレームの複数のビューは最大を取る)。 */
		void RequestIntoSlice(Entry& entry, uint32_t slice, float pixelsPerUvUnit, float mipBias) noexcept;
		/** AccumulateView の既定の経路(密な番号の表 + チャンク並列。上の AccumulateView の説明)。 */
		void AccumulateViewDense(const RenderView& view, const MeshFeature& meshes, Span<const uint64_t> occludedInstanceBits);
		/** 密な番号の表から srv の登録を外す(末尾と入れ替える。Release から)。 */
		void RemoveDense(uint32_t srvIndex);
		/** 画面上の UV 1 単位のピクセル数 → 要る mip。 */
		[[nodiscard]] uint8_t MipForScreenSize(const Entry& entry, float pixelsPerUvUnit) const noexcept;
		/** mip の読み込みを始める(タイル確保 + マップ + コピー要求)。常駐に数えるのはコピー完了後(PublishCompleted)。 */
		[[nodiscard]] StreamInResult StreamIn(Entry& entry, uint8_t mip, std::vector<CopyItem>& copies);
		/** mip top から mip tail の手前までのタイル(要求が守るバイト数。top が 0xFF / mip tail 以上なら 0)。 */
		[[nodiscard]] uint64_t RequiredBytes(const Entry& entry, uint8_t top) const noexcept;
		/** entry の受け入れ済み要求から requiredTop を引き直し、_committedBytes を合わせる。 */
		void RecomputeRequired(Entry& entry);
		/** entry の Pending の要求のうち mip 以上を求めるものを失敗させる(明示的な失敗)。 */
		void FailRequests(Entry& entry, uint8_t mip, TextureResidencyFailure failure);
		/** Pending の要求のうち揃ったものを Ready にする。 */
		void UpdateReadyRequests();
		/** mip tail を待っているテクスチャ: 取り出し口が全て読み終えていればコピーを積む(失敗なら確定させる)。 */
		void LoadPendingTails(std::vector<CopyItem>& copies, std::vector<Entry*>& started);
		/** コピーキューで転送が終わった mip を常駐に数え、表を下げる。 */
		void PublishCompleted();
		/** コピーをまとめてコピーキューへ提出する(ステージングは 1 本。空なら無効な SyncPoint)。 */
		[[nodiscard]] rhi::SyncPoint SubmitCopies(Span<const CopyItem> copies);
		void DropFinestMip(Entry& entry);
		void SetMinMip(uint32_t srvIndex, uint8_t mip);
		void FlushMinMipTable();
		/** 表の 1 バイトを書く(mip の通し番号は進めない。mip tail の先頭の表 = 後半に使う)。 */
		void SetTableByte(uint32_t index, uint8_t value);
		void ProcessPendingReleases(bool force);
		[[nodiscard]] uint8_t FirstPackedMip(const Entry& entry) const noexcept;

		rhi::Device& _device;
		GpuUploadManager& _uploads;
		rhi::BufferHandle _minMipBuffer{};
		std::vector<uint8_t> _minMipTable{};
		uint32_t _dirtyBegin{ 0xFFFFFFFFu };
		uint32_t _dirtyEnd{ 0 };
		std::unordered_map<uint32_t, Entry> _entries{}; // srv index → 状態
		// 見積もりの密な番号(ストリーミング中のテクスチャに 0.. を振る。登録順ではない = Release で末尾と入れ替える)。
		// unordered_map の要素は再ハッシュでも動かないので Entry* を持てる(消すのは Release だけで、先に RemoveDense する)。
		static constexpr uint16_t kNoDense{ 0xFFFF };
		std::vector<Entry*> _denseEntries{};   // 密な番号 → 登録
		std::vector<uint16_t> _denseBySrv{};   // srv index → 密な番号(kNoDense = 対象外)。BindlessResourceCapacity 個
		std::vector<float> _estimateScratch{}; // チャンク × 密な番号 の ppu の最大(フレームをまたいで使い回す)
		std::vector<uint8_t> _estimateNanScratch{}; // チャンク × 密な番号 の「NaN の要求があった」印(同上)
		/** 見積もるインスタンス 1 つ(アドレスと、遮蔽のビットを引くハンドルの番号)。 */
		struct EstimateRef final
		{
			const MeshInstance* instance{ nullptr };
			uint32_t handleIndex{ 0 };
		};
		// 区画ごとのインスタンスの一覧(r.Streaming.FramesForFullUpdate)。全インスタンスを毎フレーム数え直さない: 作ったときの
		// MeshFeature・その InstanceSetVersion・区画数が同じ間は使い回す(インスタンスの増減か区画数の変更で作り直す)。
		// シーンが複数あって毎フレーム交互に来ると毎回作り直しになる(= 分ける前と同じ手間)。
		std::vector<EstimateRef> _estimateSliceInstances[kMaxEstimateSlices]{};
		const MeshFeature* _estimateListFeature{ nullptr };
		uint64_t _estimateListVersion{ 0 };
		uint32_t _estimateListSliceCount{ 0 };
		TaskSystem* _taskSystem{ nullptr };
		std::vector<TileHeap> _heaps{};
		std::vector<PendingRelease> _pendingReleases{};
		std::vector<uint32_t> _displayChanges{};
		std::unordered_map<uint32_t, ResidencyRecord> _residency{}; // 要求 id → 記録
		std::vector<TextureResidencyRequest> _residencyChanges{};
		uint32_t _nextResidencyId{ 1 };
		uint64_t _committedBytes{ 0 };
		uint32_t _mipsStreamedInLastFrame{ 0 };
		uint32_t _mipsDroppedLastFrame{ 0 };
		// 診断(LastFrameViews): AccumulateView が積み、BeginFrame で前フレーム分へ入れ替える。
		std::vector<ViewInfo> _viewsThisFrame{};
		std::vector<ViewInfo> _viewsLastFrame{};
		bool _keepCachedLastFrame{ false }; // 直近の BeginFrame がキャッシュを残したか(GetStats の未収束・cachedBytes の意味)
		// 見積もりの区画(r.Streaming.FramesForFullUpdate)。_estimateSlice = 今のフレームの AccumulateView が見積もる区画。
		// BeginFrame が次の区画へ進め、その区画の前回の要求を消す。区画数が変わったら全区画を消して 0 から。
		uint32_t _estimateSliceCount{ 1 };
		uint32_t _estimateSlice{ 0 };
		// OS の VRAM 予算から決めた、プールの実効の上限(PoolCapWithinOsBudget の結果をならしたもの。UINT64_MAX = まだ決めていない)。
		uint64_t _osPoolCapBytes{ UINT64_MAX };
		uint64_t _effectivePoolCapLastFrame{ 0 }; // 直近の BeginFrame が使った上限(0 = 上限なし)
		// 診断(r.Streaming.TrackRequesters): srv index → 一番細かい要求を出したインスタンス。ビューと同じく BeginFrame で入れ替える。
		std::unordered_map<uint32_t, RequesterInfo> _requestersThisFrame{};
		std::unordered_map<uint32_t, RequesterInfo> _requestersLastFrame{};
		void TrackRequesters(const RenderView& view, const MeshFeature& meshes, Span<const uint64_t> occludedInstanceBits);
		uint32_t _mipsRestoredLastFrame{ 0 }; // 追い出し待ちのタイルを戻した(stats.TextureStreaming)
		uint32_t _flipsLastFrame{ 0 };        // 30 フレーム以内に上げ下げの向きが反転した mip の数(stats.TextureStreaming)
		bool _overBudgetLastFrame{ false };
		// プールに収めるために目標を粗くしたテクスチャの数と、それで諦めた量(直近の決定。Stats)。
		uint32_t _budgetLimitedLastFrame{ 0 };
		uint64_t _budgetShortfallLastFrame{ 0 };
		void NoteMipChange(Entry& entry, bool up);
		void LogFrameStats();
	};

	/**
	* 常駐要求の束の待ち合わせ(ゲート)。ロード画面・暗転を**必須にしない**: ゲートは描画を止めない。呼び出し側が
	* 「開くまでフェードを保つ / カットを遅らせる / 待たずに進む」を決める。上限フレームを過ぎたら開く(TimedOut)。
	* 束の要求は Release で返す(返すまで受け入れた mip は守られる)。
	*/
	class ZNRENDERER_API TextureResidencyGate final
	{
	public:
		enum class State : uint8_t
		{
			Waiting,  // Pending が残っている
			Ready,    // 全て Ready
			Degraded, // 待つものは無いが Failed がある(予算・読み出し。粗いまま進む)
			TimedOut, // 上限フレームを過ぎた(Pending が残っていても開く)
		};

		TextureResidencyGate() = default;
		TextureResidencyGate(std::vector<TextureResidencyRequest> requests, uint32_t maxWaitFrames)
			: _requests{ std::move(requests) }, _maxWaitFrames{ maxWaitFrames } {}

		/** 1 フレームに 1 回呼ぶ(待ったフレームを数える)。 */
		[[nodiscard]] State Poll(const TextureStreamer& streamer);
		/** 束の要求を返す(以後は通常の見積もりの管理)。 */
		void Release(TextureStreamer& streamer);
		[[nodiscard]] Span<const TextureResidencyRequest> Requests() const noexcept
		{
			return Span<const TextureResidencyRequest>{ _requests.data(), _requests.size() };
		}

	private:
		std::vector<TextureResidencyRequest> _requests{};
		uint32_t _maxWaitFrames{ 0 };
		uint32_t _waitedFrames{ 0 };
	};
}
