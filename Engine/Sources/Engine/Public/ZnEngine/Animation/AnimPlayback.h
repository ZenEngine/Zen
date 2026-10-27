#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Animation/AnimSampling.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnEngine/Assets/ResAnimBlendSpace.h>
#include <ZnCore/Containers/SlotMap.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>
#include <cstdint>
#include <vector>

namespace zen
{
	struct AnimClipData;   // ZnMeshCook/SkinnedMesh.h
	struct SkeletonData;

	/*
	* 実行位相契約(Docs/Design/AnimationModel.md §2-4)と TickGroup の対応。
	* 現段階は全段メインスレッド直列(Worker 化は計測後=同 §3-7)だが、境界の契約は今から固定する:
	*
	*   C# コマンド適用  → TickGroup::Update
	*       Play/Stop/SetRate はハンドル即返し・適用は次の Gather(遅延適用)。World を書く位相。
	*   Gather           → TickGroup::PreRender(AnimationEvaluate tick 冒頭)
	*       リソース解決と入力スナップショット(AnimEvalInput 構築)。World/ResourceManager 参照はここまで。
	*   Evaluate         → TickGroup::PreRender(同 tick 内・Gather 直後)
	*       純関数 EvaluateAnimation(EvalInput → EvalOutput)。World/RM 非参照=そのまま Worker へ移せる。
	*   Commit           → TickGroup::PreRender(同 tick 内・Evaluate 直後)
	*       ポーズ確定・ハンドル状態更新。描画反映は EngineLoop の UpdateSkinnedFrames
	*       (PreRender tick 後・描画発行前)が BuildPalette で pull する。
	*   イベント配送(AnimEventRecord → C#)の位相は §3-6(Dispatcher 実装)で決める。
	*/

	/** AnimPlaybackHandle の世代キー(slot_map_key64 の型安全 alias。§2 決定=slot_map 式世代管理)。 */
	struct AnimPlaybackKeyTag;
	using AnimPlaybackKey = dod::slot_map_key64<AnimPlaybackKeyTag>;

	/**
	* gameplay が保持する再生ハンドル(世代付き)。stale(Stop 済み・上位 priority で置換済み・
	* entity 破棄済み)なハンドルへの操作は全て no-op(世代不一致で弾く)。
	*/
	struct AnimPlaybackHandle final
	{
		AnimPlaybackKey key{ AnimPlaybackKey::invalid() };
		[[nodiscard]] bool IsValid() const noexcept { return !(key == AnimPlaybackKey::invalid()); }
	};

	/**
	* Play コマンド 1 件(C# Update 位相で発行され、Gather が適用する)。clip は未ロードでよい
	* (Gather が ResourceManager で解決するまで現行再生を維持)。
	* priority の意味論は最小(§2 決定): 同一 entity への新規 Play が現行再生を置換するかの判定のみ
	* (現行より低い priority の Play は無視=無効ハンドル。複数レイヤ合成の前段ではない)。
	*/
	struct AnimPlayRequest final
	{
		/** 再生源はクリップかブレンドスペースのどちらか一方(Docs/Design/AnimBlendSpace.md §5)。 */
		TResourcePtr<ResAnimClip> clip{ nullptr };
		TResourcePtr<ResAnimBlendSpace> blendSpace{ nullptr };
		float blendParameter{ 0.0f }; // ブレンドスペースのパラメータの初期値
		bool loop{ false };
		float rate{ 1.0f };
		float fade{ 0.0f };      // クロスフェード秒(0=即切替)
		int32_t priority{ 0 };
		float startTime{ 0.0f }; // クリップ秒(再生開始オフセット)。ブレンドスペースでは位相(1 周 = 1.0)
	};

	/** GetStatus の戻り(最小。完了通知・残り時間等は需要が出た時点で足す)。 */
	struct AnimPlaybackStatus final
	{
		bool playing{ false };
		float time{ 0.0f };
		float rate{ 1.0f };
		bool fading{ false };
		float blendParameter{ 0.0f }; // ブレンドスペースの再生の軸の目標値(クリップの再生は 0)
	};

	/**
	* ClipMarker 発火 1 件(**型のみ**。Evaluator がバッファへ書き、Dispatcher が C# へ配送するのは
	* §3-6。発火条件の定義は §2-6)。
	*/
	struct AnimEventRecord final
	{
		uint64_t markerHash{ 0 }; // マーカー名 hash
		float clipTime{ 0.0f };   // 発火時刻(クリップ秒)
		float weight{ 1.0f };     // 発火時のブレンド重み
	};

	/**
	* ルートモーションの評価出力(**記録済み・未消費**=§2-7。型と出力スロットのみで算出は将来。
	* 消費する場合も CharacterController が物理前に受け取る契約)。
	*/
	struct RootMotionDelta final
	{
		Vector3f translation{ 0.0f, 0.0f, 0.0f };
		Quaternion rotation{ 0.0f, 0.0f, 0.0f, 1.0f };
	};

	class PlaybackState;

	/**
	* Gather 済みの評価入力=**純データ**。全ポインタは Gather がリソース解決済みで、
	* Evaluate は World / ResourceManager を一切参照しない(=Worker へ移せる)。
	*/
	struct AnimEvalInput final
	{
		const SkeletonData* skeleton{ nullptr }; // 非 null 契約(Gather が保証)
		PlaybackState* playback{ nullptr };      // 進行状態(時間・フェード)。Evaluate が前進させる
		float deltaSeconds{ 0.0f };
	};

	/** 評価出力。バッファは呼び側所有(フレーム間で再利用=毎フレーム確保しない)。 */
	struct AnimEvalOutput final
	{
		AnimPose pose{};                       // local+model(ComposeModelPose 済み)
		RootMotionDelta rootMotion{};          // 未消費(§2-7)。算出は将来
		std::vector<AnimEventRecord> events{}; // §3-6 で Evaluator が書く(現状は常に空)

		[[nodiscard]] Span<const AnimEventRecord> Events() const noexcept
		{
			return Span<const AnimEventRecord>{ events.data(), events.size() };
		}
	};

	struct AnimClipMarker; // ZnMeshCook/SkinnedMesh.h(product/CPU 共用の 16B フラット)

	/**
	* アニメーション評価の本体=**純関数**(EvalInput → EvalOutput)。触るのは引数が指すデータのみで
	* World / ResourceManager / グローバル状態を参照しない(→ §3-7 でそのまま Worker 化できる)。
	* playback の時間・フェードを deltaSeconds ぶん前進させ、pose(local+model)と
	* AnimEventRecord(ClipMarker 発火。§2-6)を出力する。rootMotion は出力スロットのみ(§2-7)。
	*/
	ZNENGINE_API void EvaluateAnimation(const AnimEvalInput& input, AnimEvalOutput& output);

	/**
	* ClipMarker 発火判定=**純関数**(発火条件は AnimationModel.md §2-6):
	*  - 掃引区間はループ展開して判定: 順再生は [prevTime, currentTime)、逆再生は (currentTime, prevTime]
	*    (時刻は単調な非折り返し秒。loop はクリップ長で展開し、複数周は複数回発火)。
	*  - 大 deltaTime: 区間内の複数マーカーを**時系列順**(逆再生は降順)に全発火。
	*  - 非 loop の末端到達(inclusiveEnd=true): 端(duration / 0)ちょうどのマーカーも 1 回だけ発火。
	*  - seek は呼び出し側が区間を作らないことで表現する(PlaybackState::Play の時刻ジャンプは掃引しない)。
	*  - weight は記録に添える(ブレンド中の発火判定は呼び出し側=フェードアウト側は評価されない)。
	* markers は time 昇順・[0, duration] 内が契約。out へは追記する。
	*/
	ZNENGINE_API void CollectAnimEvents(Span<const AnimClipMarker> markers,
		float prevTime, float currentTime, float duration, bool loop, bool inclusiveEnd,
		float weight, std::vector<AnimEventRecord>& outEvents);

	/**
	* ブレンドスペースのサンプル 1 件(Gather が資産とクリップを解決して作る。クリップは非所有 = 寿命は Gather 側の
	* TResourcePtr が保証)。samples は position 昇順・同位置なし(資産のロードが検証済み)。
	*/
	struct AnimBlendSampleInput final
	{
		const AnimClipData* clip{ nullptr };
		float position{ 0.0f };
		float rate{ 1.0f };
	};

	/** ブレンドスペースの評価設定(資産の値 + 再生要求のパラメータ。AnimBlendSpace.md §4)。 */
	struct AnimBlendSettings final
	{
		float parameter{ 0.0f };           // 目標値(以後は SetBlendParameter で更新)
		float parameterSmoothing{ 0.0f };  // 追従の時定数(秒。0 = 即時)
		bool scaleRateToMatchSpeed{ false };
		float rateScaleMin{ 0.5f };
		float rateScaleMax{ 2.0f };
	};

	/** 1D の重み。lower と upper を upperWeight で混ぜる(lower == upper なら単独 = 重み 1)。 */
	struct AnimBlendWeights1D final
	{
		uint32_t lower{ 0 };
		uint32_t upper{ 0 };
		float upperWeight{ 0.0f };
	};

	/**
	* 1D の重み = **純関数**(AnimBlendSpace.md §4): parameter をサンプルの両端でクランプし、挟む 2 点の間で線形。
	* サンプル 1 つなら lower = upper = 0。samples は空でないこと(position 昇順・同位置なし)。
	*/
	[[nodiscard]] ZNENGINE_API AnimBlendWeights1D ComputeBlendWeights1D(Span<const AnimBlendSampleInput> samples, float parameter);

	/** 直近の評価でのブレンドの内訳(デバッグ表示用。AnimBlendSpace.md §7)。 */
	struct AnimBlendDebugInfo final
	{
		AnimBlendWeights1D weights{};
		float targetParameter{ 0.0f };
		float smoothedParameter{ 0.0f };
		float rateScale{ 1.0f };
		float cycleSeconds{ 0.0f }; // 重みで混ぜた 1 周の長さ(rate 込み)
	};

	/** PlaybackState への再生指示(Gather が AnimPlayRequest から作る。クリップは解決済み前提)。 */
	struct AnimPlaySettings final
	{
		bool loop{ false };
		float rate{ 1.0f };
		float fade{ 0.0f };
		float startTime{ 0.0f };
	};

	/**
	* 単一クリップ再生+**割り込み可能クロスフェード**の進行状態(純データ=World/RM 非依存)。
	* クリップは非所有ポインタ(寿命は Gather 側の TResourcePtr が保証)。
	*
	* クロスフェード規則(§2-5): フェード中に新しい Play が来たら「現在の混合結果」を静止ポーズへ
	* snapshot し、snapshot → 新 clip をフェードする。2 スロットの単純差し替えは閾値付近で
	* ポップするため不採用。snapshot は以後時間進行しない。
	*/
	class ZNENGINE_API PlaybackState final
	{
	public:
		/**
		* クリップ再生(clip=null は bind ポーズへの遷移=Stop 相当)。fade>0 かつ直前の評価結果が
		* あれば snapshot クロスフェード。まだ一度も評価していなければ即切替。
		*/
		void Play(const AnimClipData* clip, const AnimPlaySettings& settings);

		/**
		* ブレンドスペースの再生(AnimBlendSpace.md §4)。samples はコピーする(クリップは非所有)。時間は位相
		* (1 周 = 1.0。settings.startTime が初期位相)で、全サンプルがこの位相に揃って進む。クロスフェードの規則は
		* クリップの Play と同じ(直前の混合結果の snapshot → ブレンド)。samples が空なら bind ポーズへの遷移。
		*/
		void PlayBlend(Span<const AnimBlendSampleInput> samples, const AnimBlendSettings& blend, const AnimPlaySettings& settings);

		/** ブレンドスペースのパラメータの目標値(クリップ再生中は no-op)。 */
		void SetBlendParameter(const float value) noexcept { _blendTarget = value; }

		/** 停止=bind ポーズへのフェード(fadeOut=0 は即時)。 */
		void Stop(const float fadeOut) { Play(nullptr, AnimPlaySettings{ .fade = fadeOut }); }

		void SetRate(const float rate) noexcept { _rate = rate; }
		void SetLoop(const bool loop) noexcept { _loop = loop; }

		/** クリップ再生中のクリップ(ブレンド中・停止中は null)。 */
		[[nodiscard]] const AnimClipData* Clip() const noexcept { return _clip; }
		[[nodiscard]] bool IsPlaying() const noexcept { return _clip != nullptr || _isBlend; }
		[[nodiscard]] bool IsBlend() const noexcept { return _isBlend; }
		[[nodiscard]] float BlendParameter() const noexcept { return _blendTarget; }
		[[nodiscard]] const AnimBlendDebugInfo& BlendDebug() const noexcept { return _blendDebug; }
		[[nodiscard]] Span<const AnimBlendSampleInput> BlendSamples() const noexcept
		{
			return Span<const AnimBlendSampleInput>{ _blendSamples.data(), _blendSamples.size() };
		}
		/** クリップ秒(ブレンド中は位相 = 1 周 1.0)。 */
		[[nodiscard]] float Time() const noexcept { return _time; }
		[[nodiscard]] float Rate() const noexcept { return _rate; }
		[[nodiscard]] bool Loop() const noexcept { return _loop; }
		[[nodiscard]] bool IsFading() const noexcept { return _fading; }

	private:
		friend ZNENGINE_API void EvaluateAnimation(const AnimEvalInput& input, AnimEvalOutput& output);

		/** 再生源の切り替え共通部: フェード指定があれば直前の混合結果を snapshot する(§2-5)。 */
		void BeginTransition(float fade);

		const AnimClipData* _clip{ nullptr }; // 非所有(所有=Gather 側の TResourcePtr)
		float _time{ 0.0f };                  // クリップ秒(loop は Sample 側で折り返し=単調増加のまま)
		float _rate{ 1.0f };
		bool _loop{ false };

		// クロスフェード(実時間=rate 非依存)
		bool _fading{ false };
		float _fadeDuration{ 0.0f };
		float _fadeElapsed{ 0.0f };
		AnimPose _snapshot{};        // 割り込み時点の混合結果(静止。local のみ)
		bool _snapshotValid{ false };

		// 直前評価の混合結果(次の割り込み snapshot 元。local のみ)
		AnimPose _lastLocal{};
		bool _lastLocalValid{ false };

		// remap キャッシュ(clip×skeleton の組が変わったら再構築。純データなので Evaluate 内で可)
		std::vector<int32_t> _remap{};
		const AnimClipData* _remapClip{ nullptr };
		const SkeletonData* _remapSkeleton{ nullptr };

		// ブレンドスペース(_isBlend の間。_time は位相)
		bool _isBlend{ false };
		std::vector<AnimBlendSampleInput> _blendSamples{};
		AnimBlendSettings _blend{};
		float _blendTarget{ 0.0f };
		float _blendSmoothed{ 0.0f };
		bool _blendSmoothedValid{ false };
		AnimBlendDebugInfo _blendDebug{};
		AnimPose _blendScratch{};                       // 2 つ目のサンプルの一時ポーズ(フレーム間で再利用)
		std::vector<std::vector<int32_t>> _blendRemaps{}; // サンプルごとの remap(skeleton が変わったら再構築)
		const SkeletonData* _blendRemapSkeleton{ nullptr };
	};

	/**
	* ハンドル台帳(handle → entityRaw)。世代管理は dod::slot_map そのまま: Unregister で
	* スロット世代が進み、旧ハンドルは即 stale(IsValid=false / Resolve=null)。World 非依存の
	* 純データ=単体テスト可能。Entity 破棄時の無効化は WorldAnimationAttachment(WorldObserver)が
	* 該当ハンドルを Unregister する(binder と同じ RAII 流儀)。
	*/
	class ZNENGINE_API AnimPlaybackTable final
	{
	public:
		[[nodiscard]] AnimPlaybackHandle Register(uint64_t entityRaw);
		void Unregister(AnimPlaybackHandle handle);
		[[nodiscard]] bool IsValid(AnimPlaybackHandle handle) const noexcept;
		/** 有効なら entityRaw、stale なら null。 */
		[[nodiscard]] const uint64_t* Resolve(AnimPlaybackHandle handle) const noexcept;

	private:
		dod::slot_map<uint64_t, AnimPlaybackKey> _map{};
	};
}
