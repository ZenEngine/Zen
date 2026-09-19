#include <ZnMeshCook/ImportedAnimation.h>
#include <ZnAsset/AssetFile.h>
#include <ZnCore/AssertionMacros.h>

#include <cmath>
#include <cstring>
#include <optional>

namespace zen
{
	namespace
	{
		//--- 書き込み(追記 memcpy)/ 読み取り(境界チェック付きカーソル)— ImportedMeshGeometry と同型 ---

		void AnimAppendBytes(std::vector<std::byte>& out, const void* data, size_t size)
		{
			const size_t at{ out.size() };
			out.resize(at + size);
			if (size > 0)
			{
				std::memcpy(out.data() + at, data, size);
			}
		}

		template <typename T>
		void AnimAppendPod(std::vector<std::byte>& out, const T& value)
		{
			AnimAppendBytes(out, &value, sizeof(T));
		}

		template <typename T>
		void AnimAppendArray(std::vector<std::byte>& out, const std::vector<T>& values)
		{
			AnimAppendBytes(out, values.data(), values.size() * sizeof(T));
		}

		struct AnimCursor final
		{
			const std::byte* p{ nullptr };
			const std::byte* end{ nullptr };
			bool err{ false };

			explicit AnimCursor(Span<const std::byte> s) noexcept : p{ s.data() }, end{ s.data() + s.size() } {}

			[[nodiscard]] size_t Remaining() const noexcept { return static_cast<size_t>(end - p); }

			bool Read(void* out, size_t size) noexcept
			{
				if (err || Remaining() < size)
				{
					err = true;
					return false;
				}
				std::memcpy(out, p, size);
				p += size;
				return true;
			}

			template <typename T>
			[[nodiscard]] T Pod() noexcept
			{
				T value{};
				(void)Read(&value, sizeof(T));
				return value;
			}

			template <typename T>
			bool Array(std::vector<T>& out, size_t count) noexcept
			{
				const size_t bytes{ count * sizeof(T) };
				if (err || Remaining() < bytes)
				{
					err = true;
					return false;
				}
				out.resize(count);
				return Read(out.data(), bytes);
			}
		};

		// source .znasset の bulk[0] を取り出す(payload=C# ZTFS は読まない・触らない)。
		bool AnimReadSourceBulk(const char8_t* path, AssetTypeId expectedTypeId, std::vector<std::byte>& outBlob)
		{
			const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path) };
			if (!header || header->assetTypeId != expectedTypeId || header->bulkChunks.empty())
			{
				return false;
			}
			return ReadAssetBulkChunk(path, header->bulkChunks[0], outBlob);
		}

		//--- 素の float quat ヘルパ(ヨー分解用。列ベクトル規約: R(AnimQMul(a,b)) = R(a)·R(b))。
		//    Fbx2Asset の抽出コードと同じ式(移設)= 旧ツール出力とビット一致の抽出結果になる。---
		struct AnimQuat final { float x, y, z, w; };

		[[nodiscard]] AnimQuat AnimQMul(const AnimQuat& a, const AnimQuat& b) noexcept
		{
			return AnimQuat{
				a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
				a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
				a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
				a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
		}
		[[nodiscard]] AnimQuat AnimQConjugate(const AnimQuat& q) noexcept { return AnimQuat{ -q.x, -q.y, -q.z, q.w }; }
		[[nodiscard]] AnimQuat AnimQNormalize(const AnimQuat& q) noexcept
		{
			const float length{ std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w) };
			if (length < 1e-8f)
			{
				return AnimQuat{ 0.0f, 0.0f, 0.0f, 1.0f };
			}
			return AnimQuat{ q.x / length, q.y / length, q.z / length, q.w / length };
		}
		[[nodiscard]] AnimQuat AnimLoadQuat(const float* p) noexcept { return AnimQuat{ p[0], p[1], p[2], p[3] }; }
		void AnimStoreQuat(float* p, const AnimQuat& q) noexcept { p[0] = q.x; p[1] = q.y; p[2] = q.z; p[3] = q.w; }
	}

	//==================================================================
	// Skeleton
	//==================================================================

	std::vector<std::byte> BuildImportedSkeleton(const SkeletonData& skeleton)
	{
		std::vector<ImportedSkeletonJoint> joints{};
		joints.reserve(skeleton.joints.size());
		std::u8string names{};
		for (size_t i = 0; i < skeleton.joints.size(); ++i)
		{
			const SkeletonJointData& joint{ skeleton.joints[i] };
			ImportedSkeletonJoint out{};
			out.pathHash = joint.pathHash;
			out.parentIndex = joint.parentIndex;
			out.translation[0] = joint.bindTranslation.GetX();
			out.translation[1] = joint.bindTranslation.GetY();
			out.translation[2] = joint.bindTranslation.GetZ();
			out.rotation[0] = joint.bindRotation.GetX();
			out.rotation[1] = joint.bindRotation.GetY();
			out.rotation[2] = joint.bindRotation.GetZ();
			out.rotation[3] = joint.bindRotation.GetW();
			out.scale[0] = joint.bindScale.GetX();
			out.scale[1] = joint.bindScale.GetY();
			out.scale[2] = joint.bindScale.GetZ();
			joints.push_back(out);
			if (i > 0)
			{
				names.push_back(u8'\n');
			}
			names.append(joint.name.ToView().GetData(), joint.name.ToView().Len());
		}

		std::vector<std::byte> blob{};
		blob.reserve(16 + joints.size() * sizeof(ImportedSkeletonJoint) + names.size());
		AnimAppendPod(blob, kImportedSkeletonMagic);
		AnimAppendPod(blob, kImportedSkeletonVersion);
		AnimAppendPod(blob, static_cast<uint16_t>(0));
		AnimAppendPod(blob, static_cast<uint32_t>(joints.size()));
		AnimAppendPod(blob, static_cast<uint32_t>(names.size()));
		AnimAppendArray(blob, joints);
		AnimAppendBytes(blob, names.data(), names.size());
		return blob;
	}

	bool ParseImportedSkeleton(const Span<const std::byte> blob, SkeletonData& outSkeleton)
	{
		outSkeleton = SkeletonData{};
		AnimCursor c{ blob };
		if (c.Pod<uint32_t>() != kImportedSkeletonMagic) { return false; }
		if (c.Pod<uint16_t>() != kImportedSkeletonVersion) { return false; }
		(void)c.Pod<uint16_t>();
		const uint32_t jointCount{ c.Pod<uint32_t>() };
		const uint32_t namesBytes{ c.Pod<uint32_t>() };
		std::vector<ImportedSkeletonJoint> joints{};
		if (!c.Array(joints, jointCount)) { return false; }
		std::vector<char8_t> names{};
		if (!c.Array(names, namesBytes)) { return false; }
		if (c.err || c.Remaining() != 0) { return false; }

		// 名前列('\n' 連結)を joint 順に切り出す(個数不一致 = 破損)。
		std::vector<std::u8string_view> nameViews{};
		{
			const std::u8string_view all{ names.data(), names.size() };
			size_t start{ 0 };
			while (start <= all.size() && (jointCount > 0))
			{
				const size_t sep{ all.find(u8'\n', start) };
				nameViews.push_back(all.substr(start, sep == std::u8string_view::npos ? std::u8string_view::npos : sep - start));
				if (sep == std::u8string_view::npos) { break; }
				start = sep + 1;
			}
		}
		if (jointCount > 0 && nameViews.size() != jointCount) { return false; }

		outSkeleton.joints.reserve(jointCount);
		for (size_t i = 0; i < joints.size(); ++i)
		{
			const ImportedSkeletonJoint& in{ joints[i] };
			// 親→子順(親は自分より前)の不変量を検証(ランタイムの 1 パス合成が前提にする)。
			if (in.parentIndex >= static_cast<int32_t>(i)) { return false; }
			SkeletonJointData joint{};
			joint.pathHash = in.pathHash;
			joint.parentIndex = in.parentIndex;
			joint.bindTranslation = Vector3f{ in.translation[0], in.translation[1], in.translation[2] };
			joint.bindRotation = Quaternion{ in.rotation[0], in.rotation[1], in.rotation[2], in.rotation[3] };
			joint.bindScale = Vector3f{ in.scale[0], in.scale[1], in.scale[2] };
			joint.name = String{ nameViews[i].data(), nameViews[i].size() };
			outSkeleton.joints.push_back(std::move(joint));
		}
		return true;
	}

	bool ReadImportedSkeletonFromAsset(const char8_t* path, SkeletonData& outSkeleton)
	{
		std::vector<std::byte> blob{};
		if (!AnimReadSourceBulk(path, AssetTypeIds::kSkeleton, blob)) { return false; }
		return ParseImportedSkeleton(Span<const std::byte>{ blob.data(), blob.size() }, outSkeleton);
	}

	//==================================================================
	// AnimClip
	//==================================================================

	std::vector<std::byte> BuildImportedAnimClip(const ImportedAnimClipData& clip)
	{
		const size_t samples{ clip.SampleCount() };
		ZEN_EXPECTS(clip.rotations.size() == samples * 4);
		ZEN_EXPECTS(clip.translations.size() == samples * 3);
		ZEN_EXPECTS(clip.scales.size() == samples * 3);

		std::vector<std::byte> blob{};
		blob.reserve(32 + clip.jointPathHashes.size() * sizeof(uint64_t) + samples * 10 * sizeof(float));
		AnimAppendPod(blob, kImportedAnimClipMagic);
		AnimAppendPod(blob, kImportedAnimClipVersion);
		AnimAppendPod(blob, static_cast<uint16_t>(0));
		AnimAppendPod(blob, static_cast<uint32_t>(clip.jointPathHashes.size()));
		AnimAppendPod(blob, clip.frameCount);
		AnimAppendPod(blob, clip.sampleRate);
		AnimAppendPod(blob, clip.rootJoint);
		AnimAppendArray(blob, clip.jointPathHashes);
		AnimAppendArray(blob, clip.rotations);
		AnimAppendArray(blob, clip.translations);
		AnimAppendArray(blob, clip.scales);
		return blob;
	}

	bool ParseImportedAnimClip(const Span<const std::byte> blob, ImportedAnimClipData& outClip)
	{
		outClip = ImportedAnimClipData{};
		AnimCursor c{ blob };
		if (c.Pod<uint32_t>() != kImportedAnimClipMagic) { return false; }
		if (c.Pod<uint16_t>() != kImportedAnimClipVersion) { return false; }
		(void)c.Pod<uint16_t>();
		const uint32_t jointCount{ c.Pod<uint32_t>() };
		outClip.frameCount = c.Pod<uint32_t>();
		outClip.sampleRate = c.Pod<float>();
		outClip.rootJoint = c.Pod<uint32_t>();
		if (c.err) { return false; }
		if (outClip.frameCount == 0 || !(outClip.sampleRate > 0.0f)) { return false; }
		if (outClip.rootJoint != kImportedAnimClipNoRootJoint && outClip.rootJoint >= jointCount) { return false; }
		const size_t samples{ static_cast<size_t>(outClip.frameCount) * jointCount };
		if (!c.Array(outClip.jointPathHashes, jointCount)) { return false; }
		if (!c.Array(outClip.rotations, samples * 4)) { return false; }
		if (!c.Array(outClip.translations, samples * 3)) { return false; }
		if (!c.Array(outClip.scales, samples * 3)) { return false; }
		return !c.err && c.Remaining() == 0;
	}

	bool ReadImportedAnimClipFromAsset(const char8_t* path, ImportedAnimClipData& outClip)
	{
		std::vector<std::byte> blob{};
		if (!AnimReadSourceBulk(path, AssetTypeIds::kAnimClip, blob)) { return false; }
		return ParseImportedAnimClip(Span<const std::byte>{ blob.data(), blob.size() }, outClip);
	}

	bool ExtractRootMotionInPlace(AnimClipData& clip, const uint32_t rootJoint)
	{
		const size_t jointCount{ clip.jointPathHashes.size() };
		if (rootJoint >= jointCount || clip.frameCount == 0)
		{
			return false;
		}
		// 移動量の検出(水平 1cm / ヨー ~0.5° 以上で「ルートモーション有り」)。
		float maxHorizontal{ 0.0f };
		float maxYawDeviation{ 0.0f };
		const size_t sample0{ static_cast<size_t>(rootJoint) };
		const float baseX{ clip.translations[sample0 * 3 + 0] };
		const float baseZ{ clip.translations[sample0 * 3 + 2] };
		const AnimQuat q0{ AnimLoadQuat(clip.rotations.data() + sample0 * 4) };
		const AnimQuat yaw0{ AnimQNormalize(AnimQuat{ 0.0f, q0.y, 0.0f, q0.w }) };
		for (uint32_t frame = 0; frame < clip.frameCount; ++frame)
		{
			const size_t sample{ static_cast<size_t>(frame) * jointCount + rootJoint };
			const float dx{ clip.translations[sample * 3 + 0] - baseX };
			const float dz{ clip.translations[sample * 3 + 2] - baseZ };
			const float horizontal{ std::sqrt(dx * dx + dz * dz) };
			maxHorizontal = horizontal > maxHorizontal ? horizontal : maxHorizontal;
			const AnimQuat q{ AnimLoadQuat(clip.rotations.data() + sample * 4) };
			const AnimQuat yaw{ AnimQNormalize(AnimQuat{ 0.0f, q.y, 0.0f, q.w }) };
			const AnimQuat deltaYaw{ AnimQMul(AnimQConjugate(yaw0), yaw) };
			maxYawDeviation = std::abs(deltaYaw.y) > maxYawDeviation ? std::abs(deltaYaw.y) : maxYawDeviation;
		}
		if (!(maxHorizontal > 0.01f || maxYawDeviation > 0.005f))
		{
			return false;
		}
		clip.rootMotion.resize(clip.frameCount);
		for (uint32_t frame = 0; frame < clip.frameCount; ++frame)
		{
			const size_t sample{ static_cast<size_t>(frame) * jointCount + rootJoint };
			const AnimQuat q{ AnimLoadQuat(clip.rotations.data() + sample * 4) };
			const AnimQuat yaw{ AnimQNormalize(AnimQuat{ 0.0f, q.y, 0.0f, q.w }) };
			const AnimQuat rest{ AnimQMul(AnimQConjugate(yaw), q) }; // q = yaw · rest

			AnimRootMotionKey& key{ clip.rootMotion[frame] };
			key.translationX = clip.translations[sample * 3 + 0];
			key.translationY = 0.0f;
			key.translationZ = clip.translations[sample * 3 + 2];
			key.rotationX = yaw.x; key.rotationY = yaw.y; key.rotationZ = yaw.z; key.rotationW = yaw.w;

			// ポーズ側からは水平移動+ヨーを除去(in-place)。
			clip.translations[sample * 3 + 0] = 0.0f;
			clip.translations[sample * 3 + 2] = 0.0f;
			AnimStoreQuat(clip.rotations.data() + sample * 4, rest);
		}
		const AnimRootMotionKey& first{ clip.rootMotion.front() };
		const AnimRootMotionKey& last{ clip.rootMotion.back() };
		const float dx{ last.translationX - first.translationX };
		const float dz{ last.translationZ - first.translationZ };
		clip.averageLinearVelocity = clip.duration > 0.0f ? std::sqrt(dx * dx + dz * dz) / clip.duration : 0.0f;
		return true;
	}

	void CookAnimClip(const ImportedAnimClipData& clip, const AnimClipCookOptions& options, AnimClipData& outClip)
	{
		const size_t samples{ clip.SampleCount() };
		ZEN_EXPECTS(clip.rotations.size() == samples * 4);
		ZEN_EXPECTS(clip.translations.size() == samples * 3);
		ZEN_EXPECTS(clip.scales.size() == samples * 3);

		outClip = AnimClipData{};
		outClip.frameRate = clip.sampleRate;
		outClip.frameCount = clip.frameCount;
		outClip.duration = clip.frameCount > 0 ? static_cast<float>(clip.frameCount - 1) / clip.sampleRate : 0.0f;
		outClip.jointPathHashes = clip.jointPathHashes;
		outClip.rotations = clip.rotations;
		outClip.translations = clip.translations;
		// product v1 は uniform スケール(3 軸平均へ縮退。非一様は authoring 側に残る)。
		outClip.scales.resize(samples);
		for (size_t s = 0; s < samples; ++s)
		{
			outClip.scales[s] = (clip.scales[s * 3 + 0] + clip.scales[s * 3 + 1] + clip.scales[s * 3 + 2]) / 3.0f;
		}
		if (options.extractRootMotion && clip.rootJoint != kImportedAnimClipNoRootJoint)
		{
			(void)ExtractRootMotionInPlace(outClip, clip.rootJoint);
		}
	}

	ImportedAnimClipData ImportedAnimClipFromCooked(const AnimClipData& cooked)
	{
		ImportedAnimClipData out{};
		out.sampleRate = cooked.frameRate;
		out.frameCount = cooked.frameCount;
		out.jointPathHashes = cooked.jointPathHashes;
		out.rotations = cooked.rotations;
		out.translations = cooked.translations;
		const size_t samples{ out.SampleCount() };
		out.scales.resize(samples * 3);
		for (size_t s = 0; s < samples && s < cooked.scales.size(); ++s)
		{
			out.scales[s * 3 + 0] = out.scales[s * 3 + 1] = out.scales[s * 3 + 2] = cooked.scales[s];
		}
		const size_t jointCount{ out.jointPathHashes.size() };
		if (!cooked.rootMotion.empty() && cooked.rootMotion.size() == cooked.frameCount && jointCount > 0)
		{
			// 抽出の逆操作: root トラックへ水平移動+ヨーを戻す(q = yaw · rest)。
			out.rootJoint = 0;
			for (uint32_t frame = 0; frame < cooked.frameCount; ++frame)
			{
				const size_t sample{ static_cast<size_t>(frame) * jointCount };
				const AnimRootMotionKey& key{ cooked.rootMotion[frame] };
				out.translations[sample * 3 + 0] = key.translationX;
				out.translations[sample * 3 + 2] = key.translationZ;
				const AnimQuat yaw{ key.rotationX, key.rotationY, key.rotationZ, key.rotationW };
				const AnimQuat rest{ AnimLoadQuat(out.rotations.data() + sample * 4) };
				AnimStoreQuat(out.rotations.data() + sample * 4, AnimQMul(yaw, rest));
			}
		}
		return out;
	}
}
