#include <ZnEngine/Animation/AnimSampling.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/AssertionMacros.h>
#include <cmath>
#include <unordered_map>

namespace zen
{
	namespace
	{
		[[nodiscard]] Quaternion Nlerp(const Quaternion& a, const Quaternion& b, const float alpha)
		{
			// 最短経路(dot<0 は反転)+正規化。ベイク時に隣接反転済みだが、remap 越しの安全のため常に判定。
			const float dot{ a.GetX() * b.GetX() + a.GetY() * b.GetY() + a.GetZ() * b.GetZ() + a.GetW() * b.GetW() };
			const float sign{ dot >= 0.0f ? 1.0f : -1.0f };
			const float x{ a.GetX() + (b.GetX() * sign - a.GetX()) * alpha };
			const float y{ a.GetY() + (b.GetY() * sign - a.GetY()) * alpha };
			const float z{ a.GetZ() + (b.GetZ() * sign - a.GetZ()) * alpha };
			const float w{ a.GetW() + (b.GetW() * sign - a.GetW()) * alpha };
			const float length{ std::sqrt(x * x + y * y + z * z + w * w) };
			if (length < 1e-8f)
			{
				return Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f };
			}
			return Quaternion{ x / length, y / length, z / length, w / length };
		}
	}

	AnimFrameTime MakeFrameTime(const AnimClipData& clip, const float timeSeconds, const bool loop)
	{
		AnimFrameTime result{};
		if (clip.frameCount <= 1 || clip.duration <= 0.0f)
		{
			return result;
		}
		float time{ timeSeconds };
		if (loop)
		{
			time = std::fmod(time, clip.duration);
			if (time < 0.0f)
			{
				time += clip.duration;
			}
		}
		else
		{
			time = time < 0.0f ? 0.0f : (time > clip.duration ? clip.duration : time);
		}
		const float framePosition{ time * clip.frameRate };
		result.frame = static_cast<uint32_t>(framePosition);
		if (result.frame >= clip.frameCount - 1)
		{
			result.frame = clip.frameCount - 2;
			result.alpha = 1.0f;
		}
		else
		{
			result.alpha = framePosition - static_cast<float>(result.frame);
		}
		return result;
	}

	std::vector<int32_t> BuildClipRemap(const AnimClipData& clip, const SkeletonData& skeleton)
	{
		std::unordered_map<uint64_t, int32_t> pathToJoint{};
		pathToJoint.reserve(skeleton.joints.size());
		for (size_t j = 0; j < skeleton.joints.size(); ++j)
		{
			pathToJoint.emplace(skeleton.joints[j].pathHash, static_cast<int32_t>(j));
		}
		std::vector<int32_t> remap(clip.jointPathHashes.size(), -1);
		for (size_t track = 0; track < clip.jointPathHashes.size(); ++track)
		{
			if (const auto it{ pathToJoint.find(clip.jointPathHashes[track]) }; it != pathToJoint.end())
			{
				remap[track] = it->second;
			}
		}
		return remap;
	}

	void SampleBindPose(const SkeletonData& skeleton, AnimPose& outPose)
	{
		outPose.model.clear();
		outPose.local.resize(skeleton.joints.size());
		for (size_t j = 0; j < skeleton.joints.size(); ++j)
		{
			const SkeletonJointData& joint{ skeleton.joints[j] };
			outPose.local[j].translation = joint.bindTranslation;
			outPose.local[j].rotation = joint.bindRotation;
			outPose.local[j].scale =
				(joint.bindScale.GetX() + joint.bindScale.GetY() + joint.bindScale.GetZ()) / 3.0f;
		}
	}

	void SampleClip(const AnimClipData& clip, const SkeletonData& skeleton,
		const std::vector<int32_t>& remap, const AnimFrameTime time, AnimPose& outPose)
	{
		SampleBindPose(skeleton, outPose); // 欠損トラック=bind local
		if (clip.frameCount == 0 || clip.jointPathHashes.empty())
		{
			return;
		}
		ZEN_EXPECTS(remap.size() == clip.jointPathHashes.size());

		const uint32_t frame0{ clip.frameCount == 1 ? 0u : time.frame };
		const uint32_t frame1{ clip.frameCount == 1 ? 0u : time.frame + 1 };
		const float alpha{ clip.frameCount == 1 ? 0.0f : time.alpha };
		const size_t jointCount{ clip.jointPathHashes.size() };
		const size_t base0{ static_cast<size_t>(frame0) * jointCount };
		const size_t base1{ static_cast<size_t>(frame1) * jointCount };

		for (size_t track = 0; track < jointCount; ++track)
		{
			const int32_t joint{ remap[track] };
			if (joint < 0)
			{
				continue;
			}
			const size_t s0{ base0 + track };
			const size_t s1{ base1 + track };
			AnimTransform& local{ outPose.local[static_cast<size_t>(joint)] };
			local.translation = Vector3f{
				clip.translations[s0 * 3 + 0] + (clip.translations[s1 * 3 + 0] - clip.translations[s0 * 3 + 0]) * alpha,
				clip.translations[s0 * 3 + 1] + (clip.translations[s1 * 3 + 1] - clip.translations[s0 * 3 + 1]) * alpha,
				clip.translations[s0 * 3 + 2] + (clip.translations[s1 * 3 + 2] - clip.translations[s0 * 3 + 2]) * alpha };
			const Quaternion r0{ clip.rotations[s0 * 4 + 0], clip.rotations[s0 * 4 + 1],
				clip.rotations[s0 * 4 + 2], clip.rotations[s0 * 4 + 3] };
			const Quaternion r1{ clip.rotations[s1 * 4 + 0], clip.rotations[s1 * 4 + 1],
				clip.rotations[s1 * 4 + 2], clip.rotations[s1 * 4 + 3] };
			local.rotation = Nlerp(r0, r1, alpha);
			local.scale = clip.scales[s0] + (clip.scales[s1] - clip.scales[s0]) * alpha;
		}
	}

	void BlendPoses(const AnimPose& a, const AnimPose& b, const float alpha, AnimPose& outPose)
	{
		ZEN_EXPECTS(a.local.size() == b.local.size());
		outPose.local.resize(a.local.size()); // in-place(outPose==a/b)ではサイズ不変=再確保なし
		for (size_t j = 0; j < a.local.size(); ++j)
		{
			const AnimTransform& ta{ a.local[j] };
			const AnimTransform& tb{ b.local[j] };
			AnimTransform& to{ outPose.local[j] };
			to.translation = ta.translation + (tb.translation - ta.translation) * alpha;
			to.rotation = Nlerp(ta.rotation, tb.rotation, alpha); // 正規化込み
			to.scale = ta.scale + (tb.scale - ta.scale) * alpha;
		}
		outPose.model.clear();
	}

	void ComposeModelPose(const SkeletonData& skeleton, AnimPose& pose)
	{
		ZEN_EXPECTS(pose.local.size() == skeleton.joints.size());
		pose.model.resize(pose.local.size());
		for (size_t j = 0; j < pose.local.size(); ++j)
		{
			const int32_t parent{ skeleton.joints[j].parentIndex };
			const AnimTransform& local{ pose.local[j] };
			if (parent < 0)
			{
				pose.model[j] = local;
			}
			else
			{
				const AnimTransform& parentModel{ pose.model[static_cast<size_t>(parent)] };
				AnimTransform& model{ pose.model[j] };
				model.translation = parentModel.translation
					+ parentModel.rotation.RotateVector(local.translation * parentModel.scale);
				model.rotation = parentModel.rotation * local.rotation;
				model.scale = parentModel.scale * local.scale;
			}
		}
	}

	void ModelTransformToMatrix3x4(const AnimTransform& model, float out12[12])
	{
		// R(quat)·scale を row-major 3x3 に展開し、右端列 = translation。
		const float x{ model.rotation.GetX() };
		const float y{ model.rotation.GetY() };
		const float z{ model.rotation.GetZ() };
		const float w{ model.rotation.GetW() };
		const float s{ model.scale };
		out12[0] = (1.0f - 2.0f * (y * y + z * z)) * s;
		out12[1] = (2.0f * (x * y - z * w)) * s;
		out12[2] = (2.0f * (x * z + y * w)) * s;
		out12[3] = model.translation.GetX();
		out12[4] = (2.0f * (x * y + z * w)) * s;
		out12[5] = (1.0f - 2.0f * (x * x + z * z)) * s;
		out12[6] = (2.0f * (y * z - x * w)) * s;
		out12[7] = model.translation.GetY();
		out12[8] = (2.0f * (x * z - y * w)) * s;
		out12[9] = (2.0f * (y * z + x * w)) * s;
		out12[10] = (1.0f - 2.0f * (x * x + y * y)) * s;
		out12[11] = model.translation.GetZ();
	}

	void MulMatrix3x4(const float a[12], const float b[12], float out12[12])
	{
		for (int row = 0; row < 3; ++row)
		{
			for (int col = 0; col < 3; ++col)
			{
				out12[row * 4 + col] = a[row * 4 + 0] * b[0 * 4 + col]
					+ a[row * 4 + 1] * b[1 * 4 + col]
					+ a[row * 4 + 2] * b[2 * 4 + col];
			}
			out12[row * 4 + 3] = a[row * 4 + 0] * b[0 * 4 + 3]
				+ a[row * 4 + 1] * b[1 * 4 + 3]
				+ a[row * 4 + 2] * b[2 * 4 + 3]
				+ a[row * 4 + 3];
		}
	}
}
