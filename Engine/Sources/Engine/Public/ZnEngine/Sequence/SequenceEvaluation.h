#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/ResSequence.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>

#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* シーケンスの純関数評価(Docs/Design/CutsceneModel.md §2-5 の Evaluate 段・§3 手順 3)。
	* 入力 = ロード済み(検証済み)の ResSequence と tick、出力 = 書き込み記録。World には触らない(Gather / Commit は
	* WorldSequenceAttachment = 手順 4 の仕事)。カーブは共有評価器(curves::Evaluate)で評価する = カーブ資産と同じ規則。
	* 前回区間のヒントは持たない(二分探索のみ。§2-9 の「前回キーのキャッシュ」は採らない = 評価は状態を持たず seek 決定的)。
	*/

	/** Transform トラックの結果(TransformComponent へ書く値)。回転は ZXY オイラー角(度)→ クォータニオン。 */
	struct SequenceTransformWrite final
	{
		uint16_t slot{ 0 };
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		Vector3f rotationDegrees{ 0.0f, 0.0f, 0.0f };
		Quaternion rotation{ Quaternion::Identity };
		Vector3f scale{ 1.0f, 1.0f, 1.0f };
	};

	/** Property トラックの結果。values の意味は valueKind(0 Float / 1 Vector3 / 2 Bool(≠0) / 3 Enum(丸め) / 4 Color)。 */
	struct SequenceFieldWrite final
	{
		uint16_t slot{ 0 };
		uint32_t componentTypeId{ 0 };
		uint32_t fieldId{ 0 };
		uint8_t valueKind{ 0 };
		uint8_t channelCount{ 0 };
		float values[4]{};
	};

	/** 可視トラックの結果(区間内 = 可視)。 */
	struct SequenceVisibilityWrite final
	{
		uint16_t slot{ 0 };
		bool visible{ false };
	};

	/** AnimClip 区間の駆動(シーケンスの tick がクリップ時刻を決める。ループはアニメ側がクリップ長で折り返す)。 */
	struct SequenceAnimDrive final
	{
		uint16_t slot{ 0 };
		Guid clip{};
		float clipSeconds{ 0.0f };
		bool loop{ false };
	};

	/** 1 回の評価の出力(使い回して確保を避ける。EvaluateSequence が先頭で Clear する)。 */
	struct SequenceEvalOutput final
	{
		std::vector<SequenceTransformWrite> transforms{};
		std::vector<SequenceFieldWrite> fields{};
		std::vector<SequenceVisibilityWrite> visibility{};
		std::vector<SequenceAnimDrive> animations{};
		/** 有効なカメラの slot(カット区間外 = ResSequence::kNoSlot)。 */
		uint16_t cameraSlot{ ResSequence::kNoSlot };

		void Clear() noexcept
		{
			transforms.clear();
			fields.clear();
			visibility.clear();
			animations.clear();
			cameraSlot = ResSequence::kNoSlot;
		}
	};

	/** 発火したイベント。 */
	struct SequenceEventRecord final
	{
		uint32_t nameHash{ 0 };
		uint16_t slot{ ResSequence::kNoSlot };
		int64_t tick{ 0 };
	};

	/** tick(実数可)での評価。ロード済みでない資産は空の出力。 */
	ZNENGINE_API void EvaluateSequence(const ResSequence& sequence, double tick, SequenceEvalOutput& out);

	/**
	* 掃引区間 prev → cur で通過したイベントを時系列順に集める(AnimPlayback の CollectAnimEvents と同じ規則を tick で):
	* - 順再生 [prev, cur) / 逆再生 (cur, prev]。端ちょうどは inclusiveEnd(非ループで端に到達したフレーム)のときだけ含める
	* - ループ = 再生範囲 [rangeStart, rangeEnd) を周回ごとに展開して判定(大きな dt で複数周しても全部・時系列順)
	* - prev == cur(seek 直後・停止中)は何も出さない = seek は発火しない
	* prev / cur はループ時は折り返し前の連続した値(SequencePlaybackState::Advance が返す)。
	*/
	ZNENGINE_API void CollectSequenceEvents(Span<const SequenceProductEvent> events, double prevTick, double currentTick,
		int64_t rangeStart, int64_t rangeEnd, bool loop, bool inclusiveEnd, std::vector<SequenceEventRecord>& out);

	/** 1 回の Advance の結果(イベントの掃引区間)。 */
	struct SequenceStep final
	{
		double prevTick{ 0.0 };
		double currentTick{ 0.0 };
		/** 非ループで範囲の端に到達した(このフレームで停止した)。端ちょうどのイベントを含める合図。 */
		bool reachedEnd{ false };
	};

	/**
	* 再生状態(時刻・速度・範囲・ループ)。純データ + 進め方だけで、World も資産も持たない。
	* Advance の戻り値をそのまま CollectSequenceEvents に渡す。Seek は掃引しない(イベント非発火)。
	*/
	struct SequencePlaybackState final
	{
		double tick{ 0.0 };
		double playRate{ 1.0 };
		bool loop{ false };
		bool playing{ true };
		int64_t rangeStart{ 0 };
		int64_t rangeEnd{ 0 };

		/** 範囲をシーケンス全体(0 .. duration)にして先頭へ置く。 */
		ZNENGINE_API void Reset(const ResSequence& sequence) noexcept;

		/** dt 秒進める(rate = シーケンスの tick レート)。停止中・速度 0 は掃引なし。 */
		ZNENGINE_API SequenceStep Advance(double deltaSeconds, curves::Rate rate) noexcept;

		/** 時刻を直接置く(範囲へクランプ。掃引しない = イベントは発火しない)。 */
		ZNENGINE_API void Seek(double newTick) noexcept;
	};
}
