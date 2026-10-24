#pragma once
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnRenderer/EffectFeature.h> // EffectSnapshot
#include <cstdint>
#include <vector>

namespace zen
{
	class IViewportClient;
	class PreviewScene;
	class ResourceManager;

	/** Effect プレビューの指標 1 回分(EffectPreviewStatsMsg の中身。送信はセッションの持ち主)。 */
	struct EffectPreviewStatsInfo final
	{
		struct Part final
		{
			uint32_t capacity{ 0 };
			uint32_t alive{ 0 };
			uint32_t spawnedPerSecond{ 0 };
			uint32_t nanCount{ 0 };
			uint32_t maxAlive{ 0 };
			bool hasBounds{ false };
			bool outOfBounds{ false };
			Vector3f boundsMin{};
			Vector3f boundsMax{};
		};
		struct Channel final
		{
			uint32_t written{ 0 };
			uint32_t overflow{ 0 };
			uint32_t droppedByGeneration{ 0 };
		};
		float time{ 0.0f };
		uint32_t restarts{ 0 };
		std::vector<Part> parts{};
		std::vector<Channel> channels{};
	};

	/** エディタから届く Effect プレビューの状態(SetEffectPreviewStateMsg の中身。宣言的全量)。 */
	struct EffectPreviewState final
	{
		uint32_t restartSeq{ 0 };
		bool loop{ true };
		bool floor{ true };
		bool move{ false };
		bool paused{ false };
		uint32_t snapshotSeq{ 0 }; // 変わったら粒を読み戻す
		std::vector<uint8_t> hiddenParts{}; // 描かない Part(Hide / Solo。空 = 全部描く)
	};

	/** 粒のスナップショット 1 回分(EffectPreviewSnapshotMsg の中身)。 */
	struct EffectPreviewSnapshotInfo final
	{
		uint32_t snapshotSeq{ 0 };
		EffectSnapshot snapshot{};
	};

	/**
	* Effect プレビューのアセット固有コントローラ(MaterialPreviewController と同格。EffectSystem.md §6)。
	* 汎用 PreviewScene の上に「原点の Effect 1 つ + 足元の床(任意)」を置き、EffectFeature の統計を読み戻して
	* 約 4 回 / 秒の指標にまとめる(送るのは PreviewSessionSubsystem)。
	*
	* 流し直し(restart)= エンティティを作り直す(binder が GPU 実体を取り直す = 時刻・乱数・粒が初期状態に戻る)。
	* 再 cook 後の Refresh も流し直す(編集の結果を最初から見る)。loop は粒が全部消えて 1 秒たったら流し直す。
	* 床は手続き生成の平面(プレビュー球と同じく Saved/Preview へ書き出して固定 Guid で登録。材質は既定の fallback)。
	*/
	class EffectPreviewController final
	{
	public:
		EffectPreviewController(PreviewScene& scene, ResourceManager& resources);

		/** 表示する Effect を差し替える(非同期ロードを起こす。requestId は呼び出し側の単調増加値)。 */
		void ShowEffect(const Guid& effectGuid, uint64_t requestId);

		/** 指定アセットを表示中か(再 cook 後のリロード対象判定)。 */
		[[nodiscard]] bool IsShowing(const Guid& effectGuid) const
		{
			return _effectGuid.IsValid() && _effectGuid == effectGuid;
		}

		/** 再 cook 後: 新しい世代で最初から流し直す(カメラは動かさない)。 */
		void Refresh();

		/**
		* エディタの状態(宣言的全量)。restartSeq が変わったら流し直す。move = 発生源を円で動かす。
		* paused = シミュレーションを止める。snapshotSeq が変わったら粒を読み戻す(ConsumeSnapshot で取り出す)。
		*/
		void SetState(const EffectPreviewState& state);

		/** 毎フレーム(描画発行前): ロード完了 → 初回フレーミング、統計の集計、loop の流し直し。 */
		void Update(IViewportClient* client, float deltaSeconds);

		/** 送る指標(約 4 回 / 秒で 1 回だけ true)。 */
		[[nodiscard]] bool ConsumeStats(EffectPreviewStatsInfo& out);

		/** 読み戻しが届いた粒のスナップショット(要求 1 回につき 1 回だけ true)。 */
		[[nodiscard]] bool ConsumeSnapshot(EffectPreviewSnapshotInfo& out);

		/** 表示物を片付ける(窓プールの再利用で別型を表示する前)。 */
		void Hide();

	private:
		void SpawnEffect();
		void DestroyEffect();
		void UpdateFloor();
		[[nodiscard]] Guid EnsureFloor();
		void CollectStats(float deltaSeconds);
		void CollectSnapshot();
		void UpdateMotion(float deltaSeconds);
		void RefitCamera(IViewportClient* client);

		PreviewScene& _scene;
		ResourceManager& _resources;
		Guid _effectGuid{};
		EntityHandle _effectEntity{};
		EntityHandle _floorEntity{};
		uint64_t _latestRequestId{ 0 };
		bool _refocusOnReady{ true };
		bool _ready{ false };

		// エディタの状態
		uint32_t _restartSeq{ 0 };
		bool _loop{ true };
		bool _floor{ true };
		bool _move{ false };
		bool _paused{ false };
		uint32_t _snapshotSeq{ 0 };
		uint32_t _snapshotWanted{ 0 };  // 読み戻しを待っている要求(0 = 無し)
		EffectPreviewSnapshotInfo _snapshot{};
		bool _snapshotPending{ false };
		float _moveAngle{ 0.0f };
		bool _refitPending{ false }; // 開いて 1 秒後に 1 回、実測の広がりへカメラを寄せ直す
		bool _floorReady{ false };
		Guid _floorGuid{};

		// 指標
		float _time{ 0.0f };
		float _sinceEmpty{ 0.0f };
		bool _sawParticles{ false };
		uint32_t _restarts{ 0 };
		uint32_t _lastStep{ UINT32_MAX };
		float _windowSeconds{ 0.0f };
		std::vector<uint32_t> _windowSpawned{};
		std::vector<uint32_t> _maxAlive{};
		std::vector<EffectPreviewStatsInfo::Channel> _windowChannels{};
		EffectPreviewStatsInfo _latest{};
		bool _hasLatest{ false };
		bool _statsPending{ false };
	};
}
