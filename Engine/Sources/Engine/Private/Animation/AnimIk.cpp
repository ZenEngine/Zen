#include <ZnEngine/Animation/AnimIk.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/AssertionMacros.h>
#include <algorithm>
#include <cmath>

namespace zen
{
	namespace
	{
		constexpr float kLengthEpsilon{ 1.0e-5f };

		[[nodiscard]] bool IsValidJoint(const SkeletonData& skeleton, const int32_t joint)
		{
			return joint >= 0 && static_cast<size_t>(joint) < skeleton.joints.size();
		}

		/** ancestor が descendant の真の祖先か(親をたどる。番号の大小だけでは別の枝を弾けない)。 */
		[[nodiscard]] bool IsAncestor(const SkeletonData& skeleton, const int32_t ancestor, const int32_t descendant)
		{
			int32_t joint{ skeleton.joints[static_cast<size_t>(descendant)].parentIndex };
			while (joint >= 0)
			{
				if (joint == ancestor)
				{
					return true;
				}
				joint = skeleton.joints[static_cast<size_t>(joint)].parentIndex;
			}
			return false;
		}

		/** v の n に垂直な成分。 */
		[[nodiscard]] Vector3f RejectFrom(const Vector3f& v, const Vector3f& unitN)
		{
			return v - unitN * Vector3f::Dot(v, unitN);
		}

		/** (c − a) に垂直な固定の向き(+X、平行なら +Y との外積)。まっすぐな鎖の最後の手段。 */
		[[nodiscard]] Vector3f AnyPerpendicular(const Vector3f& direction)
		{
			Vector3f result{ Vector3f::Cross(direction, Vector3f{ 1.0f, 0.0f, 0.0f }) };
			if (result.LengthSquared() < 1.0e-6f * direction.LengthSquared())
			{
				result = Vector3f::Cross(direction, Vector3f{ 0.0f, 1.0f, 0.0f });
			}
			return result;
		}
	}

	Quaternion ScaleRotation(const Quaternion& rotation, const float fraction)
	{
		// 最短側(w ≥ 0)にそろえてから軸と角へ分ける。
		const float sign{ rotation.GetW() >= 0.0f ? 1.0f : -1.0f };
		const Vector3f vector{ rotation.GetX() * sign, rotation.GetY() * sign, rotation.GetZ() * sign };
		const float sinHalf{ vector.Length() };
		if (sinHalf < 1.0e-8f)
		{
			return Quaternion::Identity;
		}
		const float angle{ 2.0f * Math::Atan2(sinHalf, rotation.GetW() * sign) };
		return Quaternion::FromAxisAngle(vector / sinHalf, angle * fraction);
	}

	void RotateJointInModel(const SkeletonData& skeleton, AnimPose& pose, const size_t joint, const Quaternion& delta)
	{
		ZEN_EXPECTS(joint < pose.local.size() && pose.model.size() == pose.local.size());
		const Quaternion newModel{ (delta * pose.model[joint].rotation).NormalizedOr(pose.model[joint].rotation) };
		const int32_t parent{ skeleton.joints[joint].parentIndex };
		pose.local[joint].rotation = parent >= 0
			? (pose.model[static_cast<size_t>(parent)].rotation.Conjugated() * newModel).NormalizedOr(pose.local[joint].rotation)
			: newModel;
		ComposeModelPoseFrom(skeleton, pose, joint);
	}

	void TranslateJointInModel(const SkeletonData& skeleton, AnimPose& pose, const size_t joint, const Vector3f& delta)
	{
		ZEN_EXPECTS(joint < pose.local.size() && pose.model.size() == pose.local.size());
		const int32_t parent{ skeleton.joints[joint].parentIndex };
		if (parent >= 0)
		{
			// model.t = parent.t + parent.r · (local.t · parent.s) なので、local.t へは parent.r⁻¹ · delta / parent.s。
			const AnimTransform& parentModel{ pose.model[static_cast<size_t>(parent)] };
			const float parentScale{ parentModel.scale != 0.0f ? parentModel.scale : 1.0f };
			pose.local[joint].translation = pose.local[joint].translation
				+ parentModel.rotation.Conjugated().RotateVector(delta) * (1.0f / parentScale);
		}
		else
		{
			pose.local[joint].translation = pose.local[joint].translation + delta;
		}
		ComposeModelPoseFrom(skeleton, pose, joint);
	}

	bool IsValidTwoBoneIkChain(const SkeletonData& skeleton, const AnimPose& pose, const AnimTwoBoneIkChain& chain)
	{
		if (!IsValidJoint(skeleton, chain.root) || !IsValidJoint(skeleton, chain.mid) || !IsValidJoint(skeleton, chain.end)
			|| !IsAncestor(skeleton, chain.root, chain.mid) || !IsAncestor(skeleton, chain.mid, chain.end)
			|| pose.model.size() != skeleton.joints.size())
		{
			return false;
		}
		const Vector3f a{ pose.model[static_cast<size_t>(chain.root)].translation };
		const Vector3f b{ pose.model[static_cast<size_t>(chain.mid)].translation };
		const Vector3f c{ pose.model[static_cast<size_t>(chain.end)].translation };
		return (b - a).Length() >= kLengthEpsilon && (c - b).Length() >= kLengthEpsilon;
	}

	bool IsValidLookAtChain(const SkeletonData& skeleton, const AnimLookAtChain& chain)
	{
		const uint32_t count{ std::min(chain.jointCount, kMaxAnimLookAtJoints) };
		if (count == 0 || !chain.aimAxis.TryNormalized().has_value())
		{
			return false;
		}
		for (uint32_t i = 0; i < count; ++i)
		{
			if (!IsValidJoint(skeleton, chain.joints[i])
				|| (i > 0 && !IsAncestor(skeleton, chain.joints[i - 1], chain.joints[i])))
			{
				return false;
			}
		}
		return true;
	}

	bool SolveTwoBoneIk(const SkeletonData& skeleton, AnimPose& pose, const AnimTwoBoneIkChain& chain, const AnimTwoBoneIkGoal& goal)
	{
		if (!IsValidTwoBoneIkChain(skeleton, pose, chain))
		{
			return false;
		}
		const float weight{ std::clamp(goal.weight, 0.0f, 1.0f) };
		if (weight <= 0.0f)
		{
			return true;
		}
		const size_t root{ static_cast<size_t>(chain.root) };
		const size_t mid{ static_cast<size_t>(chain.mid) };
		const size_t end{ static_cast<size_t>(chain.end) };

		const Vector3f a{ pose.model[root].translation };
		const Vector3f b{ pose.model[mid].translation };
		const Vector3f c{ pose.model[end].translation };
		const float upperLength{ (b - a).Length() };
		const float lowerLength{ (c - b).Length() };

		// 重み補間の元(IK 前の local 回転)と、端の IK 前の model 回転。
		const Quaternion rootBefore{ pose.local[root].rotation };
		const Quaternion midBefore{ pose.local[mid].rotation };
		const Quaternion endModelBefore{ pose.model[end].rotation };

		// 1. 長さ: 中関節の内角を余弦定理の角へ。届かない目標は伸び切る手前・近すぎる目標は畳み切る手前で止める。
		const Vector3f target{ goal.position };
		// 上限は「伸び切る手前」だが、今の長さがそれより長い(アニメで伸び切っている)なら今の長さまでは許す
		// (目標 = 今の端のときに鎖を曲げない)。下限が上限を超える退化(長さが極端に違う骨)は上限にそろえる。
		const float reach{ upperLength + lowerLength };
		const float currentLength{ (c - a).Length() };
		const float maxLength{ std::max(reach * (1.0f - 1.0e-4f), std::min(currentLength, reach)) };
		const float minLength{ std::min(Math::Abs(upperLength - lowerLength) + kLengthEpsilon, maxLength) };
		const float length{ std::clamp((target - a).Length(), minLength, maxLength) };
		{
			const Vector3f toRoot{ a - b };
			const Vector3f toEnd{ c - b };
			const float cosDesired{ std::clamp(
				(upperLength * upperLength + lowerLength * lowerLength - length * length) / (2.0f * upperLength * lowerLength),
				-1.0f, 1.0f) };
			const float desired{ Math::Acos(cosDesired) };
			const float current{ Vector3f::AngleBetween(toRoot, toEnd) };
			// 蝶番 = 今の鎖の面の法線(アニメの曲がる向きを保つ)。この軸の正の回転は内角を広げる。
			Vector3f axis{ Vector3f::Cross(toRoot, toEnd) };
			if (axis.LengthSquared() < 1.0e-10f * upperLength * upperLength * lowerLength * lowerLength)
			{
				// まっすぐ: 曲げる向き h(pole → bendHint → 固定)へ中関節が出るよう、端を −h 側へ振る軸 = toEnd × h⊥。
				const Vector3f chainDirection{ (c - a).NormalizedOr(Vector3f{ 0.0f, 1.0f, 0.0f }) };
				Vector3f hint{ goal.usePole ? RejectFrom(goal.polePosition - a, chainDirection) : Vector3f::Zero };
				if (hint.LengthSquared() < 1.0e-10f)
				{
					hint = RejectFrom(goal.bendHint, chainDirection);
				}
				if (hint.LengthSquared() < 1.0e-10f)
				{
					hint = AnyPerpendicular(chainDirection);
				}
				axis = Vector3f::Cross(toEnd, hint);
				if (axis.LengthSquared() < 1.0e-10f * lowerLength * lowerLength)
				{
					// 畳み切った鎖(端が根に重なる)では鎖の向きが定まらず、hint が下の骨と平行になりうる。
					// 下の骨に垂直な固定の軸で開く(向きは定まらないので、pole か bendHint を渡すこと)。
					axis = AnyPerpendicular(toEnd);
				}
			}
			const std::optional<Vector3f> unitAxis{ axis.TryNormalized() };
			if (unitAxis.has_value() && Math::Abs(desired - current) > 1.0e-6f)
			{
				RotateJointInModel(skeleton, pose, mid, Quaternion::FromAxisAngle(*unitAxis, desired - current));
			}
		}

		// 2. 向け: 根まわりの最小回転で端を目標の向きへ。
		const Vector3f toTarget{ target - a };
		if (toTarget.LengthSquared() > kLengthEpsilon * kLengthEpsilon)
		{
			const Vector3f toEnd{ pose.model[end].translation - a };
			if (toEnd.LengthSquared() > kLengthEpsilon * kLengthEpsilon)
			{
				RotateJointInModel(skeleton, pose, root, Quaternion::FromTo(toEnd, toTarget));
			}

			// 3. pole: 根 → 目標の軸まわりにひねり、中関節を pole 側へ。
			if (goal.usePole)
			{
				const Vector3f axis{ toTarget.NormalizedUnsafe() };
				const Vector3f midOffset{ RejectFrom(pose.model[mid].translation - a, axis) };
				const Vector3f poleOffset{ RejectFrom(goal.polePosition - a, axis) };
				if (midOffset.LengthSquared() > 1.0e-10f && poleOffset.LengthSquared() > 1.0e-10f)
				{
					const float angle{ Math::Atan2(Vector3f::Dot(axis, Vector3f::Cross(midOffset, poleOffset)),
						Vector3f::Dot(midOffset, poleOffset)) };
					RotateJointInModel(skeleton, pose, root, Quaternion::FromAxisAngle(axis, angle));
				}
			}
		}

		// 4. 端の回転: 目標の回転、無ければ IK 前の model 回転を保つ。
		const Quaternion endModelGoal{ goal.useRotation ? goal.rotation.NormalizedOr(endModelBefore) : endModelBefore };
		RotateJointInModel(skeleton, pose, end, endModelGoal * pose.model[end].rotation.Conjugated());

		// 5. 重み: 根と中は local 回転を IK 前と後で補間し、端は model 回転を補間して local を逆算する
		// (local を個別に補間すると親の補間の積と一致せず、端の向きが崩れる)。
		if (weight < 1.0f)
		{
			pose.local[root].rotation = Quaternion::Nlerp(rootBefore, pose.local[root].rotation, weight);
			pose.local[mid].rotation = Quaternion::Nlerp(midBefore, pose.local[mid].rotation, weight);
			ComposeModelPoseFrom(skeleton, pose, root);
			const Quaternion endModelBlended{ Quaternion::Nlerp(endModelBefore, endModelGoal, weight) };
			RotateJointInModel(skeleton, pose, end, endModelBlended * pose.model[end].rotation.Conjugated());
		}
		return true;
	}

	bool ApplyLookAt(const SkeletonData& skeleton, AnimPose& pose, const AnimLookAtChain& chain,
		const Vector3f& targetModel, const float maxAngleRadians, const float weight, const Vector3f& upModel)
	{
		if (!IsValidLookAtChain(skeleton, chain))
		{
			return false;
		}
		const uint32_t count{ std::min(chain.jointCount, kMaxAnimLookAtJoints) };
		const float clampedWeight{ std::clamp(weight, 0.0f, 1.0f) };
		const std::optional<Vector3f> aimAxis{ chain.aimAxis.TryNormalized() };
		if (clampedWeight <= 0.0f)
		{
			return true;
		}
		const size_t last{ static_cast<size_t>(chain.joints[count - 1]) };

		// 分担(全部 0 なら等分)。
		std::array<float, kMaxAnimLookAtJoints> shares{};
		float shareSum{ 0.0f };
		for (uint32_t i = 0; i < count; ++i)
		{
			shares[i] = std::max(chain.shares[i], 0.0f);
			shareSum += shares[i];
		}
		if (shareSum <= 0.0f)
		{
			shares.fill(1.0f);
		}

		const Vector3f aimBefore{ pose.model[last].rotation.RotateVector(*aimAxis) };

		// 今の aim の原点から見た「向けたい向き」= IK 前の aim から目標への最小回転を maxAngle で頭打ちし、重みを掛けた向き。
		// 背骨を回すと aim の原点も動くので、joint ごとに測り直す(視差を残さない)。
		const auto desiredDirection{ [&](Vector3f& outDirection)
		{
			const Vector3f toTarget{ targetModel - pose.model[last].translation };
			if (toTarget.LengthSquared() < 1.0e-10f)
			{
				return false;
			}
			Quaternion total{ Quaternion::FromTo(aimBefore, toTarget) };
			const float angle{ total.AngleRadians() };
			if (angle > Math::Pi - 1.0e-3f)
			{
				// 真後ろ: 最小回転の軸が定まらないので上方向の軸まわりに回す。
				const std::optional<Vector3f> up{ RejectFrom(upModel, aimBefore).TryNormalized() };
				total = Quaternion::FromAxisAngle(up.value_or(AnyPerpendicular(aimBefore).NormalizedUnsafe()), angle);
			}
			const float limited{ std::min(angle, std::max(maxAngleRadians, 0.0f)) };
			const float fraction{ angle > 1.0e-6f ? limited / angle * clampedWeight : 0.0f };
			outDirection = ScaleRotation(total, fraction).RotateVector(aimBefore);
			return true;
		} };

		float remaining{ 0.0f };
		for (uint32_t i = 0; i < count; ++i)
		{
			remaining += shares[i];
		}
		for (uint32_t i = 0; i < count; ++i)
		{
			Vector3f desired{};
			if (!desiredDirection(desired))
			{
				return i > 0;
			}
			const Vector3f aimNow{ pose.model[last].rotation.RotateVector(*aimAxis) };
			const float fraction{ remaining > 0.0f ? shares[i] / remaining : 1.0f };
			RotateJointInModel(skeleton, pose, static_cast<size_t>(chain.joints[i]),
				ScaleRotation(Quaternion::FromTo(aimNow, desired), fraction));
			remaining -= shares[i];
		}
		return true;
	}

	bool ApplyFootIk(const SkeletonData& skeleton, AnimPose& pose, const AnimFootIkInput& input,
		const Span<const AnimFootIkGroundSample> ground, const float deltaSeconds, AnimFootIkState& state,
		AnimFootIkDebug* const outDebug)
	{
		const uint32_t legCount{ std::min(input.legCount, kMaxAnimFootIkLegs) };
		ZEN_EXPECTS(ground.size() >= legCount);
		// 鎖の検証はポーズを変える前に全部済ませる(骨盤だけ下がって脚が付いてこない、を作らない)。
		bool valid{ legCount > 0 && IsValidJoint(skeleton, input.pelvis) };
		for (uint32_t i = 0; i < legCount && valid; ++i)
		{
			valid = IsValidTwoBoneIkChain(skeleton, pose, input.legs[i])
				&& (input.legs[i].root == input.pelvis || IsAncestor(skeleton, input.pelvis, input.legs[i].root));
		}
		if (!valid)
		{
			return false;
		}
		const Vector3f up{ input.upModel.NormalizedOr(Vector3f{ 0.0f, 1.0f, 0.0f }) };
		Vector3f flat{ input.flatGroundNormalModel.NormalizedOr(up) };
		if (Vector3f::Dot(flat, up) < 1.0e-3f)
		{
			flat = up; // 退化(上と基準平面が直交)は一様スケールの扱いへ
		}
		const float upAlongFlat{ Vector3f::Dot(up, flat) };
		const float weight{ std::clamp(input.weight, 0.0f, 1.0f) };

		// 1. 脚ごとの目標の高さと法線(上限で収める。外れは 0 と基準平面の法線)。
		// 高さ = 基準平面(法線 flat・upModel × groundHeight を通る)から地面の点まで、upModel 方向に測った距離。
		// 一様スケールなら flat = up で dot(p, up) − groundHeight と同じ。非一様でも平地なら 0 になる。
		const Vector3f planePoint{ up * input.groundHeight };
		std::array<float, kMaxAnimFootIkLegs> targetHeight{};
		std::array<Vector3f, kMaxAnimFootIkLegs> targetNormal{};
		for (uint32_t i = 0; i < legCount; ++i)
		{
			targetHeight[i] = 0.0f;
			targetNormal[i] = flat;
			if (!ground[i].hit)
			{
				continue;
			}
			targetHeight[i] = std::clamp(Vector3f::Dot(ground[i].position - planePoint, flat) / upAlongFlat,
				-std::max(input.maxPelvisDrop, 0.0f), std::max(input.maxFootRaise, 0.0f));
			const std::optional<Vector3f> normal{ ground[i].normal.TryNormalized() };
			if (normal.has_value() && Vector3f::Dot(*normal, flat) > 0.0f)
			{
				const Quaternion tilt{ Quaternion::FromTo(flat, *normal) };
				const float angle{ tilt.AngleRadians() };
				const float limit{ std::max(input.maxFootAngleRadians, 0.0f) };
				targetNormal[i] = angle > limit ? ScaleRotation(tilt, limit / angle).RotateVector(flat) : *normal;
			}
		}

		// 2. 平滑化(初回は目標値から)。
		const float alpha{ !state.valid || input.smoothingSeconds <= 0.0f
			? 1.0f
			: 1.0f - std::exp(-std::max(deltaSeconds, 0.0f) / input.smoothingSeconds) };
		for (uint32_t i = 0; i < legCount; ++i)
		{
			const float previousHeight{ state.valid ? state.height[i] : targetHeight[i] };
			const Vector3f previousNormal{ state.valid ? state.normal[i] : targetNormal[i] };
			state.height[i] = previousHeight + (targetHeight[i] - previousHeight) * alpha;
			state.normal[i] = Vector3f::Lerp(previousNormal, targetNormal[i], alpha).NormalizedOr(flat);
		}
		state.valid = true;

		if (outDebug != nullptr)
		{
			*outDebug = AnimFootIkDebug{};
		}
		if (weight <= 0.0f)
		{
			return true; // 重み 0 = 骨盤も脚も IK 前のまま(平滑化の状態だけ進める)
		}

		// IK 前の足首(目標の基準)。骨盤を下げる前に取る。
		std::array<Vector3f, kMaxAnimFootIkLegs> ankleBefore{};
		std::array<Quaternion, kMaxAnimFootIkLegs> ankleRotationBefore{};
		for (uint32_t i = 0; i < legCount; ++i)
		{
			const size_t end{ static_cast<size_t>(input.legs[i].end) }; // 検証済み
			ankleBefore[i] = pose.model[end].translation;
			ankleRotationBefore[i] = pose.model[end].rotation;
		}

		// 3. 骨盤: いちばん低い足に届くまで下げる(上げない)。
		float pelvisOffset{ 0.0f };
		for (uint32_t i = 0; i < legCount; ++i)
		{
			pelvisOffset = std::min(pelvisOffset, state.height[i]);
		}
		pelvisOffset *= weight;
		if (pelvisOffset < 0.0f)
		{
			TranslateJointInModel(skeleton, pose, static_cast<size_t>(input.pelvis), up * pelvisOffset);
		}

		// 4. 脚ごとの 2 ボーン IK(pole 無し = アニメの膝の向きを保つ)。鎖は検証済みなので失敗しない。
		for (uint32_t i = 0; i < legCount; ++i)
		{
			const float height{ state.height[i] * weight };
			const Quaternion tilt{ ScaleRotation(Quaternion::FromTo(flat, state.normal[i]), weight) };
			if (pelvisOffset >= 0.0f && Math::Abs(height) < 1.0e-6f && tilt.AngleRadians() < 1.0e-6f)
			{
				continue; // 補正が無い脚は解かない(伸び切った脚を伸び切る手前へ曲げない)
			}
			AnimTwoBoneIkGoal goal{};
			goal.position = ankleBefore[i] + up * height;
			goal.useRotation = true;
			goal.rotation = tilt * ankleRotationBefore[i];
			goal.weight = 1.0f; // 重みは目標へ掛け済み
			(void)SolveTwoBoneIk(skeleton, pose, input.legs[i], goal);
		}

		if (outDebug != nullptr)
		{
			for (uint32_t i = 0; i < legCount; ++i)
			{
				outDebug->height[i] = state.height[i] * weight;
			}
			outDebug->pelvisOffset = pelvisOffset;
		}
		return true;
	}
}

namespace zen
{
	AnimTransform ResolveIkTarget(const AnimPose& pose, const AnimIkResolvedTarget& target)
	{
		AnimTransform result{};
		if (target.joint < 0 || static_cast<size_t>(target.joint) >= pose.model.size())
		{
			result.translation = target.position;
			result.rotation = target.rotation;
			return result;
		}
		const AnimTransform& joint{ pose.model[static_cast<size_t>(target.joint)] };
		result.translation = joint.translation + joint.rotation.RotateVector(target.position * joint.scale);
		result.rotation = (joint.rotation * target.rotation).NormalizedOr(joint.rotation);
		return result;
	}

	AnimIkEvalResult EvaluateIk(const AnimIkEvalInput& input, AnimPose& pose)
	{
		ZEN_EXPECTS(input.skeleton != nullptr);
		AnimIkEvalResult result{};
		const SkeletonData& skeleton{ *input.skeleton };
		if (pose.model.size() != pose.local.size() || pose.local.size() != skeleton.joints.size())
		{
			return result; // 合成済みのポーズでなければ掛けない(呼び出し側の契約違反は ApplyX の EXPECTS より手前で弾く)
		}

		// 1. Foot IK(骨盤を下げる = 上半身ごと動くので最初)。
		if (input.footEnabled && input.footState != nullptr)
		{
			result.footInvalid = !ApplyFootIk(skeleton, pose, input.foot, input.ground, input.deltaSeconds,
				*input.footState, input.footDebug);
		}

		// 2. Look-at(背骨を回す = 腕ごと回るので手より先)。目標が aim の原点に重なるだけの false は失敗にしない。
		if (input.lookAt.enabled)
		{
			result.lookAtInvalid = !IsValidLookAtChain(skeleton, input.lookAt.chain);
			if (!result.lookAtInvalid)
			{
				const AnimTransform target{ ResolveIkTarget(pose, input.lookAt.target) };
				(void)ApplyLookAt(skeleton, pose, input.lookAt.chain, target.translation, input.lookAt.maxAngleRadians,
					input.lookAt.weight, input.upModel);
			}
		}

		// 3. 2 ボーン IK(slot 順。Joint 空間の目標は直前の slot までの結果で解決する)。
		for (uint32_t slot = 0; slot < kMaxAnimTwoBoneIks; ++slot)
		{
			const AnimTwoBoneIkInput& ik{ input.twoBone[slot] };
			if (!ik.enabled)
			{
				continue;
			}
			if (!IsValidTwoBoneIkChain(skeleton, pose, ik.chain))
			{
				result.twoBoneInvalid[slot] = true;
				continue;
			}
			const AnimTransform target{ ResolveIkTarget(pose, ik.target) };
			AnimTwoBoneIkGoal goal{};
			goal.position = target.translation;
			goal.useRotation = ik.useTargetRotation;
			goal.rotation = target.rotation;
			goal.usePole = ik.usePole;
			goal.polePosition = ik.usePole ? ResolveIkTarget(pose, ik.pole).translation : Vector3f::Zero;
			goal.bendHint = ik.bendHint;
			goal.weight = ik.weight;
			(void)SolveTwoBoneIk(skeleton, pose, ik.chain, goal); // 鎖は上で検証済み
		}
		return result;
	}
}
