#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Animation/AnimSampling.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <array>
#include <cstdint>

namespace zen
{
	struct SkeletonData; // ZnMeshCook/SkinnedMesh.h

	/*
	* IK(Docs/Design/AnimationLayersIk.md §2-5〜2-8)。段の順は固定: Foot IK → Look-at → 2 ボーン IK(slot 順)。
	* ここにあるのは
	*  - Controller の要求の型(C# / gameplay が joint の名前のハッシュと目標で書く)
	*  - **純関数**のソルバ(joint 番号に解決済みの入力で model 空間のポーズを書き換える。World を参照しない)
	* 要求 → 解決済みの入力への変換(joint の解決・ワールド目標の変換・接地レイ・重みのフェード)は
	* WorldAnimationAttachment の IK Gather が行う。
	*/

	inline constexpr uint32_t kMaxAnimTwoBoneIks{ 4 };    // 2 ボーン IK の slot 数(0..3)
	inline constexpr uint32_t kMaxAnimLookAtJoints{ 4 };  // Look-at の鎖の長さの上限
	inline constexpr uint32_t kMaxAnimFootIkLegs{ 4 };    // Foot IK の脚の数の上限

	/** IK の目標の空間(§2-5)。 */
	enum class AnimIkSpace : uint8_t
	{
		Model, // メッシュ(スケルトン)の空間。ソケットと同じ
		World, // ワールド座標(IK Gather が entity のワールド TRS の逆で model へ写す)
		Joint, // jointPathHash の joint の空間での offset(その IK の直前のポーズから解決する)
	};

	/** IK の目標(位置+回転)。Joint 空間の rotation は joint の model 回転に右から掛かる offset。 */
	struct AnimIkTarget final
	{
		AnimIkSpace space{ AnimIkSpace::Model };
		uint64_t jointPathHash{ 0 }; // space = Joint のときの基準の joint
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		Quaternion rotation{ Quaternion::Identity };
	};

	//--- Controller の要求(joint は HashJointPath。0 = 既定)---

	/** 2 ボーン IK の要求(§2-6)。slot ごとに 1 本。 */
	struct AnimTwoBoneIkRequest final
	{
		uint32_t slot{ 0 };          // 0..kMaxAnimTwoBoneIks-1(番号順に解く)
		uint64_t endJoint{ 0 };      // 端(手首・足首)。必須
		uint64_t midJoint{ 0 };      // 中(肘・膝)。0 = endJoint の親
		uint64_t rootJoint{ 0 };     // 根(肩・股)。0 = midJoint の親
		AnimIkTarget target{};
		bool useTargetRotation{ false }; // false = 端の IK 前の model 回転を保つ
		bool usePole{ false };
		AnimIkTarget pole{};             // 中関節を向ける点(position のみ使う)
		Vector3f bendHint{ 0.0f, 0.0f, 0.0f }; // model 空間。まっすぐな鎖を曲げる向き(pole が無いとき)
		float weight{ 1.0f };
		float blendTime{ 0.0f };     // 重みの追従(秒。0 = 即時)
	};

	/** Look-at の要求(§2-7)。 */
	struct AnimLookAtRequest final
	{
		std::array<uint64_t, kMaxAnimLookAtJoints> joints{}; // 根 → 先(例 spine_03, neck, head)
		std::array<float, kMaxAnimLookAtJoints> shares{};    // joint ごとの分担(合計で正規化。全部 0 なら等分)
		uint32_t jointCount{ 0 };
		Vector3f aimAxis{ 0.0f, 0.0f, 1.0f };  // 最後の joint の local 空間で「前」の軸
		AnimIkTarget target{};                  // position のみ使う
		float maxAngleRadians{ Math::DegreesToRadians(70.0f) };
		float weight{ 1.0f };
		float blendTime{ 0.0f };
	};

	/** Foot IK の脚 1 本。 */
	struct AnimFootIkLeg final
	{
		uint64_t ankleJoint{ 0 }; // 必須
		uint64_t kneeJoint{ 0 };  // 0 = 足首の親
		uint64_t hipJoint{ 0 };   // 0 = 膝の親
	};

	/** Foot IK の設定(§2-8)。長さはメートル、角度はラジアン。 */
	struct AnimFootIkSettings final
	{
		std::array<AnimFootIkLeg, kMaxAnimFootIkLegs> legs{};
		uint32_t legCount{ 0 };
		uint64_t pelvisJoint{ 0 };   // 必須(下げる joint。脚の根より上)
		float traceUp{ 0.5f };       // 足首から上へ伸ばしたレイの始点
		float traceDown{ 0.75f };    // 足首から下へのレイの長さ
		float maxPelvisDrop{ 0.4f };
		float maxFootRaise{ 0.5f };
		float maxFootAngleRadians{ Math::DegreesToRadians(30.0f) };
		float smoothingSeconds{ 0.08f }; // 地面の高さ・法線の追従の時定数(0 = 即時)
		float groundHeight{ 0.0f };      // 平らな地面の高さ(model 空間の上方向の座標。0 = model の原点が足元)
		int32_t traceChannel{ -1 };      // CollisionChannels.md(-1 = チャネルで絞らない)
		uint32_t objectTypeMask{ ~(1u << 2) }; // 既定 = Pawn(2)以外
		float weight{ 1.0f };
		float blendTime{ 0.0f };
	};

	//--- 純関数(model 空間。pose は local と model の両方が有効なこと。書き換えた joint の local と子孫の model を更新する)---

	/** 2 ボーン IK の鎖(joint 番号。mid は root の子孫、end は mid の子孫)。 */
	struct AnimTwoBoneIkChain final
	{
		int32_t root{ -1 };
		int32_t mid{ -1 };
		int32_t end{ -1 };
	};

	/** 2 ボーン IK の目標(model 空間に解決済み)。 */
	struct AnimTwoBoneIkGoal final
	{
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		bool useRotation{ false };
		Quaternion rotation{ Quaternion::Identity }; // 端の model 回転(useRotation のとき)
		bool usePole{ false };
		Vector3f polePosition{ 0.0f, 0.0f, 0.0f };
		Vector3f bendHint{ 0.0f, 0.0f, 0.0f };
		float weight{ 1.0f };
	};

	/**
	* 2 ボーン IK(§2-6)。中関節の蝶番(今の曲がる面)を保って長さを合わせ → 根で端を目標へ向け → pole があれば
	* 根 → 目標の軸まわりにひねる → 端の回転を決める → 3 関節の local 回転を IK 前と後で重み補間する。
	* 骨の長さは変えない。届かない目標は伸び切る手前で止まる。鎖が退化(骨の長さ 0・番号が不正)なら false で何もしない。
	*/
	/** 2 ボーン IK の鎖が解けるか(番号が範囲内・根が中の / 中が端の真の祖先・骨の長さ > ε)。 */
	[[nodiscard]] ZNENGINE_API bool IsValidTwoBoneIkChain(const SkeletonData& skeleton, const AnimPose& pose,
		const AnimTwoBoneIkChain& chain);

	ZNENGINE_API bool SolveTwoBoneIk(const SkeletonData& skeleton, AnimPose& pose,
		const AnimTwoBoneIkChain& chain, const AnimTwoBoneIkGoal& goal);

	/** Look-at の鎖(joint 番号。根 → 先。各 joint は前の joint の子孫)。 */
	struct AnimLookAtChain final
	{
		std::array<int32_t, kMaxAnimLookAtJoints> joints{ -1, -1, -1, -1 };
		std::array<float, kMaxAnimLookAtJoints> shares{};
		uint32_t jointCount{ 0 };
		Vector3f aimAxis{ 0.0f, 0.0f, 1.0f };
	};

	/**
	* Look-at(§2-7)。最後の joint の aimAxis を targetModel へ向ける回転(maxAngle で頭打ち・重み付き)を、
	* 根から順に「残りの回転 × share / 残りの share」ずつ受け持つ。ロールは制御しない(最小回転)。
	* upModel は目標が真後ろで軸が定まらないときの回転軸。鎖が空・目標が aim の原点に重なるときは false。
	*/
	/** Look-at の鎖が使えるか(1 本以上・番号が範囲内・各 joint が前の joint の真の子孫・aimAxis がゼロでない)。 */
	[[nodiscard]] ZNENGINE_API bool IsValidLookAtChain(const SkeletonData& skeleton, const AnimLookAtChain& chain);

	ZNENGINE_API bool ApplyLookAt(const SkeletonData& skeleton, AnimPose& pose, const AnimLookAtChain& chain,
		const Vector3f& targetModel, float maxAngleRadians, float weight, const Vector3f& upModel);

	/** 接地レイの結果(model 空間)。 */
	struct AnimFootIkGroundSample final
	{
		bool hit{ false };
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		Vector3f normal{ 0.0f, 1.0f, 0.0f };
	};

	/** Foot IK の解決済みの入力(joint 番号・model 空間)。 */
	struct AnimFootIkInput final
	{
		std::array<AnimTwoBoneIkChain, kMaxAnimFootIkLegs> legs{};
		uint32_t legCount{ 0 };
		int32_t pelvis{ -1 };
		float maxPelvisDrop{ 0.4f };
		float maxFootRaise{ 0.5f };
		float maxFootAngleRadians{ Math::DegreesToRadians(30.0f) };
		float smoothingSeconds{ 0.08f };
		float groundHeight{ 0.0f };
		Vector3f upModel{ 0.0f, 1.0f, 0.0f };               // 足・骨盤を動かす向き(ワールド鉛直の変位を model へ写したもの)
		Vector3f flatGroundNormalModel{ 0.0f, 1.0f, 0.0f }; // 水平な地面の model での法線(非一様スケールでは upModel と違う)
		float weight{ 1.0f };
	};

	/** Foot IK の平滑化の状態(entity ごと。初回は平滑化せず目標値から)。 */
	struct AnimFootIkState final
	{
		std::array<float, kMaxAnimFootIkLegs> height{};
		std::array<Vector3f, kMaxAnimFootIkLegs> normal{};
		bool valid{ false };
	};

	/** 直近の Foot IK の結果(デバッグ表示・テスト用)。 */
	struct AnimFootIkDebug final
	{
		std::array<float, kMaxAnimFootIkLegs> height{};
		float pelvisOffset{ 0.0f };
	};

	/**
	* Foot IK(§2-8)。ground[i] = 脚 i の足首の真下の接地(IK 前の足首から撃ったもの)。
	* 1. 脚ごとの地面の高さ h = dot(地面の点, 上) − groundHeight を [−maxPelvisDrop, maxFootRaise] に収め(外れは 0)、
	*    法線を「上」から maxFootAngle 以内に収める(外れは「上」)。
	* 2. 状態で時定数の平滑化(初回は目標値)。
	* 3. 骨盤を上方向へ min(0, min h) × weight だけ動かす(下げるだけ)。
	* 4. 脚ごとに 2 ボーン IK: 目標 = IK 前の足首 + 上 × h × weight、端の回転 = (上 → 法線)^weight × IK 前の足首の回転。
	* ground の数は legCount 以上であること。
	* 戻り = false: 鎖が不正(骨盤が脚の根の祖先でない・脚の鎖が不正)。**ポーズも状態も変えない**(骨盤だけ下がらない)。
	*/
	ZNENGINE_API bool ApplyFootIk(const SkeletonData& skeleton, AnimPose& pose, const AnimFootIkInput& input,
		Span<const AnimFootIkGroundSample> ground, float deltaSeconds, AnimFootIkState& state, AnimFootIkDebug* outDebug = nullptr);

	//--- IK の段全体(§2-1 の段 5)---

	/** 解決済みの目標。joint ≥ 0 なら IK の直前のポーズのその joint の空間の offset、-1 なら model 空間そのもの。 */
	struct AnimIkResolvedTarget final
	{
		int32_t joint{ -1 };
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		Quaternion rotation{ Quaternion::Identity };
	};

	/** 目標を今のポーズの model 空間へ(Joint 空間 = joint の model TRS で offset を写す)。 */
	[[nodiscard]] ZNENGINE_API AnimTransform ResolveIkTarget(const AnimPose& pose, const AnimIkResolvedTarget& target);

	/** 2 ボーン IK 1 本の解決済みの入力。 */
	struct AnimTwoBoneIkInput final
	{
		bool enabled{ false };
		AnimTwoBoneIkChain chain{};
		AnimIkResolvedTarget target{};
		bool useTargetRotation{ false };
		bool usePole{ false };
		AnimIkResolvedTarget pole{};
		Vector3f bendHint{ 0.0f, 0.0f, 0.0f };
		float weight{ 1.0f };
	};

	/** Look-at の解決済みの入力。 */
	struct AnimLookAtInput final
	{
		bool enabled{ false };
		AnimLookAtChain chain{};
		AnimIkResolvedTarget target{};
		float maxAngleRadians{ Math::DegreesToRadians(70.0f) };
		float weight{ 1.0f };
	};

	/** IK の段の入力(IK Gather が作る。World を参照しない純データ)。 */
	struct AnimIkEvalInput final
	{
		const SkeletonData* skeleton{ nullptr }; // 非 null
		float deltaSeconds{ 0.0f };
		Vector3f upModel{ 0.0f, 1.0f, 0.0f };    // model 空間の上(Look-at の真後ろの軸)

		bool footEnabled{ false };
		AnimFootIkInput foot{};
		Span<const AnimFootIkGroundSample> ground{}; // foot.legCount 個
		AnimFootIkState* footState{ nullptr };       // footEnabled なら非 null
		AnimFootIkDebug* footDebug{ nullptr };       // 任意

		AnimLookAtInput lookAt{};
		std::array<AnimTwoBoneIkInput, kMaxAnimTwoBoneIks> twoBone{};
	};

	/** IK の段の結果: 鎖が不正で掛けなかったもの(呼び出し側が warning を出す。そのポーズは変えていない)。 */
	struct AnimIkEvalResult final
	{
		bool footInvalid{ false };
		bool lookAtInvalid{ false };
		std::array<bool, kMaxAnimTwoBoneIks> twoBoneInvalid{};
	};

	/**
	* IK の段(§2-1 の段 5)= **純関数**。固定の順: Foot IK → Look-at → 2 ボーン IK(slot 0 → 3)。Joint 空間の目標は
	* それぞれの IK の直前のポーズで解決する。pose は local と model が有効なこと(どちらも更新する)。
	*/
	[[nodiscard]] ZNENGINE_API AnimIkEvalResult EvaluateIk(const AnimIkEvalInput& input, AnimPose& pose);

	//--- 小さな部品(テストからも使う)---

	/** joint の model 回転へ左から delta を掛ける(joint の位置は動かない。子孫ごと回る)。local と子孫の model を更新する。 */
	ZNENGINE_API void RotateJointInModel(const SkeletonData& skeleton, AnimPose& pose, size_t joint, const Quaternion& delta);

	/** joint を model 空間で delta だけ動かす(子孫ごと)。local と子孫の model を更新する。 */
	ZNENGINE_API void TranslateJointInModel(const SkeletonData& skeleton, AnimPose& pose, size_t joint, const Vector3f& delta);

	/** 回転の角だけを fraction 倍する(同じ軸。fraction 0 = 単位回転・1 = そのまま)。最短側で扱う。 */
	[[nodiscard]] ZNENGINE_API Quaternion ScaleRotation(const Quaternion& rotation, float fraction);
}
