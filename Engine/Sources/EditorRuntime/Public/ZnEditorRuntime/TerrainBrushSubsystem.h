#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnEngine/Terrain/WorldTerrainGenerationAdoption.h> // 地形の世代切り替え: 編集中は採用を待たせる(従属消費者)
#include <ZnEngine/ViewportContext.h> // ViewportContextRegistry / ViewportId
#include <ZnTerrainCook/BrushApply.h>  // TerrainBrushParams / TerrainBrushStamp
#include <ZnTerrainCook/Erosion.h>      // TerrainErosionParams(侵食ベイクの要求)
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	class EditorLinkSubsystem;
	class SceneSyncSubsystem;
	class IViewportClient;
	class RenderSceneBinder;
	class ResourceManager;
	class TerrainHeightSampler;
	struct TerrainComposedReadback;
	class World;

	/** TerrainBrushToolMsg::target の値: 5 = 植生インスタンスブラシ(§13.9)。1..4 = WorldData Paint0..3、0 = 高さ。 */
	inline constexpr uint8_t kTerrainBrushTargetFoliage{ 5 };

	/**
	* 地形ブラシのランタイム側(ProceduralLandscape.md §3.3 L1-c)。
	* - エディタの TerrainBrushToolMsg(宣言的全量)で有効化。有効な間は担当ビューポートの素の LMB ドラッグを
	*   ツールとして捕捉(IViewportClient::SetToolCapture)し、毎フレームのポインタからカーソルレイ →
	*   ハイトフィールド交点(TerrainWorldData のレイマーチ)→ スタンプ列を RenderScene の TerrainEditSession へ積む。
	* - ストローク終了(release)で、触ったセクタの Paint 層差分を読み戻して TerrainEditSectorDeltaMsg で
	*   エディタへ返し(保存/Undo の正本はエディタ)、合成済み高さで ResTerrain の物理高さと Jolt Body を更新する。
	* - TerrainEditUploadDeltaMsg(Undo/Redo・復元)でセクタ差分を上書きする。
	* - 書き込み先(ProceduralLandscape.md §8.2): 編集セッションは (地形, layerId, heightAlpha, heightUnit) に束縛する
	*   (α/単位の変更はエディタが先に base 補正を送るので、読み戻し後に張り直せば表示は変わらない)。
	*   ツール状態の層が変わってもドラッグ中・読み戻し待ちの間は保留し、終わってから張り直す(返す差分は常にセッションの層)。
	*   canWrite=0 の間はストロークを始めない。
	* - ツール有効中はホバー位置にブラシ円を描く(外周 = 半径 = 重み 0、内周 = 半径×硬さ = 平坦部の端。スタンプと同じ値)。
	* - TerrainErosionBakeMsg で侵食ベイク(RenderScene の TerrainErosionBake)を回し、完了後に全セクタの差分を
	*   strokeId 最上位ビット付きの TerrainEditSectorDeltaMsg で返す(エディタが Procedural 層 "Erosion" へ書く)。
	*   物理高さと Jolt Body を侵食後で更新し、編集セッションを張り直して表示も更新する。
	* 対象 = 選択中のエンティティに TerrainComponent があればそれ(選択が別の地形へ移ったらドラッグ・読み戻し待ちが無いときに
	* 張り直す)、無ければ World 内の最初の TerrainComponent。cooked/ResTerrain は変えない。
	*/
	ZNCLASS()
	class ZNEDITORRUNTIME_API TerrainBrushSubsystem final : public EditorSubsystem, public ITerrainGenerationConsumer
	{
		ZEN_REFLECT_BODY()
	public:
		TerrainBrushSubsystem(EditorEngine& editor, World& world, ResourceManager& resources,
			RenderSceneBinder& renderBinding, IViewportClient& client, ViewportContextRegistry& viewports,
			TickScheduler& tickScheduler) noexcept;
		~TerrainBrushSubsystem() override;

		void DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const override;
		void Initialize(EditorSubsystemCollection& collection) override;
		void Deinitialize() override;

		//--- 地形の世代切り替えの従属消費者(ResourceGenerationSwap.md §2.5 暫定条件): 準備するものは無い(Ready)。
		//    ストローク中 / 読み戻し待ち / ペイント中 / 侵食ベイク中は採用を待たせる(確定してアイドルになってから採用)。
		[[nodiscard]] TerrainGenerationPrepareState PrepareTerrainGeneration(EntityHandle, const ResTerrain&) override
		{
			return TerrainGenerationPrepareState::Ready;
		}
		[[nodiscard]] bool CanAdoptTerrainGeneration(EntityHandle id) const override;

	private:
		struct Tool final
		{
			bool enabled{ false };
			bool canWrite{ false };
			bool invert{ false };          // 反転(Shift と排他的論理和。パネルの「消す」道具)
			bool flattenFromStart{ true }; // 均す = ストローク開始地点の高さへ
			Guid layerId{};
			TerrainBrushParams params{};
			/** 0 = 高さ(GPU で彫る)/ 1..4 = WorldData Paint0..3(スタンプをエディタへ返す。§13.5)。 */
			uint8_t target{ 0 };
			/** 1 = ペンの筆圧をスタンプの pressure に載せる(強さ×筆圧)。0 = 常に 1。 */
			uint8_t penPressure{ 0 };
			/** 1 = ブラシ OFF でも編集セッションを張る(セクタ差分ライブ反映の宛先。§13.10)。 */
			bool liveSession{ false };
		};
		[[nodiscard]] bool EnsureSession();  // 地形を見つけてセッションを開始(済みなら true)
		void EndSession();
		void Update();                      // PreRender: ポインタ → 交点 → スタンプ / release → 読み戻し
		/**
		* 触ったセクタの差分をエディタへ返し、writePhysics なら合成済み高さで物理高さ/Body を更新する。
		* writePhysics=false = 地形の GPU 実体が差し替わった後(物理高さは新しい実体の物なので書かない)。
		*/
		void FinishStroke(bool writePhysics = true);
		/** 物理高さが変わった(ストローク / base 補正 / 侵食)ことを川の水面(TerrainSplineComponent River)へ伝える(River.md §2-2)。 */
		void NotifyRiversTerrainChanged();
		/** WorldData ペイント(target ≠ 0)のスタンプ列を送る(phase 0 = 今フレームぶん / 1 = ストローク終了)。 */
		void SendPaintStamps(uint32_t phase);
		/** 植生ブラシ(target = 5): 置く = 個体を生成して送る / 消す = スタンプを送る(§13.9)。 */
		void SendFoliageBrush(uint32_t phase);
		/** WorldData ペイントのストローク終了(phase 1 を送って状態を戻す。GPU の読み戻し/物理更新は無い)。 */
		void FinishPaintStroke();
		/** TerrainWorldDataUploadMsg: 地形 guid の常駐実体の 1 ノードへ u8 層を上書きする。 */
		void UploadWorldData(const Guid& terrainGuid, uint32_t slot, uint32_t lod, uint32_t gridX, uint32_t gridZ, Span<const uint8_t> data);
		/**
		* ドラッグ中: 触ったセクタの合成高さを非同期で読み戻し、届いた分を CPU 高さ(当たりのレイマーチが読む物理高さの配列)
		* へ書く = カーソルの当たりと円の中心が盛った面に追従する。Body の作り直しはしない(確定は FinishStroke)。
		*/
		void TrackStrokeHeights();
		void ServiceProbe();                // terrain.probe コンソール要求を主スレッドで処理
		void ServiceErosion();              // 侵食ベイク(TerrainErosionBakeMsg)の開始・進行通知・完了後の書き戻し
		void FinishErosion();
		void SendErosionStatus(uint32_t state, float progress);
		/**
		* 地形の GPU 実体が差し替わった(レベル再オープン・hot-reload・entity 削除)なら、それを掴んでいる編集セッション /
		* 侵食ベイクを閉じる。旧実体はフレーム末に破棄されるので、毎フレーム PreRender の先頭で確かめる。
		* 比較はポインタではなく TerrainRenderResource::Serial(解放済みアドレスの再利用で取り違えない)。
		*/
		void ValidateTerrainBindings();
		[[nodiscard]] uint64_t CurrentTerrainSerial(EntityHandle entity) const;
		void UploadDelta(const Guid& layerId, uint32_t sectorX, uint32_t sectorZ, Span<const uint8_t> bytes, bool initial);
		[[nodiscard]] bool IntersectTerrain(float px, float py, Vector3f& outHit) const;
		/** セッションの束縛(層・alpha・単位)がツール状態と一致するか(不一致 = 張り直し待ち)。 */
		[[nodiscard]] bool SessionMatchesTool() const noexcept;
		/** 選択中のエンティティのうち、ロード済みの TerrainComponent を持つ最初のもの(無ければ無効)。 */
		[[nodiscard]] EntityHandle SelectedTerrainEntity() const;
		/** entity の地形がロード済みで GPU 実体が解決できるか。 */
		[[nodiscard]] bool IsUsableTerrain(EntityHandle entity) const;
		/** 今ストロークを始めてよいか(書ける層がセッションに束縛済みで、ツールもそれを指している)。 */
		[[nodiscard]] bool CanStartStroke() const noexcept;
		/** ブラシ円(ホバー位置。painting = ストローク中、writable = 書ける)を GPU プレビューとして置く。 */
		void DrawBrushRing(const Vector3f& center, bool painting, bool writable) const;
		/** ブラシ円のプレビューを消す(ツール OFF・ホバー外)。 */
		void ClearBrushPreview() const;

		World& _world;
		ResourceManager& _resources;
		RenderSceneBinder& _renderBinding;
		IViewportClient& _client;
		ViewportContextRegistry& _viewports;
		TickScheduler& _tickScheduler;
		EditorLinkSubsystem* _link{ nullptr };
		SceneSyncSubsystem* _sceneSync{ nullptr };
		TickFunction _updateTick{};

		Tool _tool{};
		bool _sessionActive{ false };
		bool _wasDragging{ false };
		bool _haveLastStamp{ false };
		bool _strokeBlocked{ false };
		bool _strokeInvert{ false };         // 押した時点で Shift = 盛る ⇄ 削る(離すまで変えない)
		float _strokeTargetLocal{ 0.0f };    // 均すの目標(地形ローカルの高さ。押した時点で決める)        // 押した時点で書けなかった(離すまでスタンプしない。途中で書けるようになっても始めない)
		bool _blockedLogged{ false };        // 書けない旨のログをドラッグ 1 回につき 1 回に抑える
		uint32_t _pendingReadbackFrames{ 0 }; // UploadDelta 後の読み戻し待ち(フレーム数)
		uint32_t _liveSessionRetryFrames{ 0 }; // liveSession でセッションが張れないとき(地形未ロード等)の再試行間隔
		EntityHandle _terrainEntity{};
		Guid _terrainGuid{};
		uint64_t _sessionTerrainSerial{ 0 }; // 編集セッションが掴んでいる GPU 実体の Serial
		uint32_t _sessionId{ 0 };            // EnsureSession がセッションを張るたびに増やす(0 = 未開始。SessionBegan で送る)
		Guid _sessionLayerId{};              // セッションが束縛している層(空 = 書き込み先なし)
		float _sessionHeightAlpha{ 1.0f };
		float _sessionHeightUnit{ 0.01f };
		Vector3f _terrainTranslation{ 0.0f, 0.0f, 0.0f };
		Vector3f _lastStamp{ 0.0f, 0.0f, 0.0f };
		uint32_t _strokeId{ 0 };
		bool _paintStroke{ false };             // WorldData ペイントのストローク中(target ≠ 0 で押した)
		uint32_t _paintTarget{ 0 };             // 押した時点の target(離すまで変えない)
		TerrainBrushParams _paintParams{};      // 押した時点のブラシ値
		std::unique_ptr<TerrainHeightSampler> _sampler{}; // 交点計算用(物理高さ = ストローク終了ごとに合成結果で更新)
		std::vector<TerrainBrushStamp> _frameStamps{};
		std::vector<TerrainComposedReadback> _asyncHeights{}; // TrackStrokeHeights の受け皿(毎フレーム使い回す)
		std::vector<uint8_t> _maskBytes{};   // ブラシのマスク画像(§13.13。TerrainBrushMaskMsg。植生ブラシの受け入れ確率に使う)
		uint32_t _maskWidth{ 0 };
		uint32_t _maskHeight{ 0 };

		// ---- 侵食ベイク(ProceduralLandscape.md §9 L7)----
		TerrainErosionParams _erosionParams{};
		float _erosionHeightUnit{ 0.01f };
		bool _erosionRequested{ false };
		bool _erosionActive{ false };
		uint32_t _erosionId{ 0 };
		uint32_t _erosionWaitFrames{ 0 };   // 完了後、最後の GPU パスが実行されるまで待つフレーム数
		float _erosionLastProgress{ 0.0f };
		EntityHandle _erosionEntity{};
		Guid _erosionTerrainGuid{};
		uint64_t _erosionTerrainSerial{ 0 };
		bool _erosionBlockLogged{ false };  // ベイク中にブラシ/Undo 上書きを無視した旨のログを 1 ベイク 1 回に抑える
		WorldTerrainGenerationAdoption* _adoption{ nullptr }; // 非所有(World の採用判断。無ければ null)
	};
}
