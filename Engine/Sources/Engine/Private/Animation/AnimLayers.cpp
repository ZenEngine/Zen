#include <ZnEngine/Animation/AnimLayers.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/AssertionMacros.h>
#include <algorithm>

namespace zen
{
	void BuildBoneMaskWeights(const SkeletonData& skeleton, const Span<const AnimBoneMaskEntry> entries,
		std::vector<float>& outWeights, uint32_t& outUnknownEntries)
	{
		const size_t jointCount{ skeleton.joints.size() };
		outUnknownEntries = 0;
		if (entries.empty())
		{
			outWeights.assign(jointCount, 1.0f); // エントリ 0 個 = 全身
			return;
		}

		// joint ごとの「自分のエントリ」(-1 = 無し)。後のエントリが勝つ。
		constexpr float kNoEntry{ -1.0f };
		outWeights.assign(jointCount, kNoEntry);
		for (const AnimBoneMaskEntry& entry : entries)
		{
			bool found{ false };
			for (size_t j = 0; j < jointCount; ++j)
			{
				if (skeleton.joints[j].pathHash == entry.jointPathHash)
				{
					outWeights[j] = std::clamp(entry.weight, 0.0f, 1.0f);
					found = true;
					break;
				}
			}
			if (!found)
			{
				++outUnknownEntries;
			}
		}

		// 親 → 子の順(スケルトンの不変量)なので、親の確定値を 1 パスで子へ流せる:
		// 自分のエントリが無い joint は親の値(親も無ければルートまで遡った値 = 無ければ 0)。
		for (size_t j = 0; j < jointCount; ++j)
		{
			if (outWeights[j] != kNoEntry)
			{
				continue;
			}
			const int32_t parent{ skeleton.joints[j].parentIndex };
			outWeights[j] = parent >= 0 ? outWeights[static_cast<size_t>(parent)] : 0.0f;
		}
	}

	void ApplyAnimLayer(const AnimPose& layer, const AnimPose* const reference, const Span<const float> mask,
		const AnimLayerMode mode, const float weight, AnimPose& inOutBase)
	{
		const size_t jointCount{ inOutBase.local.size() };
		ZEN_EXPECTS(layer.local.size() == jointCount && mask.size() == jointCount);
		ZEN_EXPECTS(mode != AnimLayerMode::Additive || (reference != nullptr && reference->local.size() == jointCount));
		const float layerWeight{ std::clamp(weight, 0.0f, 1.0f) };
		inOutBase.model.clear();
		if (layerWeight <= 0.0f)
		{
			return;
		}

		for (size_t j = 0; j < jointCount; ++j)
		{
			const float w{ layerWeight * mask[j] };
			if (w <= 0.0f)
			{
				continue;
			}
			AnimTransform& base{ inOutBase.local[j] };
			const AnimTransform& source{ layer.local[j] };
			if (mode == AnimLayerMode::Override)
			{
				base.translation = base.translation + (source.translation - base.translation) * w;
				base.rotation = Quaternion::Nlerp(base.rotation, source.rotation, w);
				base.scale = base.scale + (source.scale - base.scale) * w;
				continue;
			}

			// Additive: 参照ポーズとの差分(回転は r_l · r_ref⁻¹ = 親空間で左から掛ける差分)。
			const AnimTransform& ref{ reference->local[j] };
			const Quaternion deltaRotation{ (source.rotation * ref.rotation.Conjugated()).NormalizedOr(Quaternion::Identity) };
			base.translation = base.translation + (source.translation - ref.translation) * w;
			base.rotation = (Quaternion::Nlerp(Quaternion::Identity, deltaRotation, w) * base.rotation)
				.NormalizedOr(base.rotation);
			const float scaleRatio{ ref.scale != 0.0f ? source.scale / ref.scale : 1.0f };
			base.scale = base.scale * (1.0f + (scaleRatio - 1.0f) * w);
		}
	}

	void BlendLayerSnapshot(const AnimPose& snapshot, const Span<const uint8_t> affected, const float snapshotWeight,
		AnimPose& inOut)
	{
		const size_t jointCount{ inOut.local.size() };
		ZEN_EXPECTS(snapshot.local.size() == jointCount && affected.size() == jointCount);
		inOut.model.clear();
		const float w{ std::clamp(snapshotWeight, 0.0f, 1.0f) };
		if (w <= 0.0f)
		{
			return;
		}
		for (size_t j = 0; j < jointCount; ++j)
		{
			if (affected[j] == 0)
			{
				continue;
			}
			AnimTransform& out{ inOut.local[j] };
			const AnimTransform& frozen{ snapshot.local[j] };
			out.translation = out.translation + (frozen.translation - out.translation) * w;
			out.rotation = Quaternion::Nlerp(out.rotation, frozen.rotation, w);
			out.scale = out.scale + (frozen.scale - out.scale) * w;
		}
	}
}
