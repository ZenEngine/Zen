#include "TextureResidency.h"
#include "TextureMipReader.h"
#include <ZnRenderer/RenderAssetKey.h>
#include <ZnRenderer/RenderTextureSystem.h>

namespace zen
{
	TextureResidency::TextureResidency(RenderTextureSystem& textures)
		: _textures{ textures }
	{
	}

	TextureResidency::~TextureResidency() = default;

	uint32_t TextureResidency::Ensure(const ResTexture& texture, const MipUse use)
	{
		bool provisional{ false };
		const uint32_t srv{ EnsureWithFallback(texture, use, provisional) };
		return provisional ? rhi::InvalidBindlessIndex : srv; // 旧世代で代わりに描くかは呼び出し側が決める
	}

	uint32_t TextureResidency::EnsureWithFallback(const ResTexture& texture, const MipUse use, bool& outProvisional,
		RenderAssetKey* const outUsedKey)
	{
		outProvisional = false;
		const RenderAssetKey key{ texture.SourceGuid(), texture.Generation() };
		RenderTextureSystem::Desc desc{};
		desc.width = texture.Width();
		desc.height = texture.Height();
		desc.mipCount = texture.MipCount();
		desc.format = texture.Format();
		desc.srgb = texture.Srgb();
		desc.pixels = texture.Pixels();
		// どのアセットか追えるよう Guid を名前に入れる(C++ Guid::ToString 形式。gpu.memory の上位一覧で使う)。
		String debugName{ u8"Texture " };
		debugName += texture.SourceGuid().ToString();
		desc.debugName = debugName.c_str();
		desc.firstMip = texture.FirstLoadedMip(); // ロード時は小さい mip だけ読んでいる資産がある
		// ピクセルは cooked の mip チャンク(CAS)から非同期に読む(資産はメタデータだけを持つ。初期常駐は GPU のタイリングが
		// 決める)。既に常駐しているキーなら RenderTextureSystem は使わない(この時だけの小さな確保)。
		if (texture.CanReadMip())
		{
			if (!_mipReader)
			{
				_mipReader = std::make_shared<TextureMipReader>();
			}
			const Span<const std::shared_ptr<AssetChunkSource>> sources{ texture.MipSources() };
			desc.mipSource = std::make_shared<CookedTextureMipSource>(_mipReader,
				std::vector<std::shared_ptr<AssetChunkSource>>{ sources.begin(), sources.end() },
				std::u8string{ debugName.c_str() });
		}
		if (outUsedKey != nullptr)
		{
			*outUsedKey = key;
		}
		const uint32_t srv{ _textures.Resolve(key, desc) }; // 表示できるまでは Invalid(作成・読み込みは始まっている)
		// 全 mip の常駐要求は表示前でも結び付ける(受け入れ判定を先に済ませ、mip tail を書き終えたら続けて細かい mip を読む)。
		// 作成待ち(ストリーミング対象外)は作られた時点で全 mip = 次の引き直しで即 Ready。
		TextureResidencyRequest request{};
		if (use != MipUse::OnDemand)
		{
			const uint32_t registered{ _textures.FindRegisteredSrv(key) };
			if (registered != rhi::InvalidBindlessIndex)
			{
				request = _textures.AttachResidency(registered, 0);
			}
		}
		const bool usable{ srv != rhi::InvalidBindlessIndex
			&& (use != MipUse::AllMipsRequired || _textures.GetResidencyState(request) == TextureResidencyState::Ready) };
		if (usable)
		{
			return srv;
		}
		// 再ロード中: 新しい世代が使えるまで置き換え予定の旧世代で代わりに描く。全 mip が要る利用(クランプなし)は、
		// 旧世代の全 mip の常駐要求が Ready のときだけ(使えると確かめられる場合だけ)代わりにする。
		RenderAssetKey fallbackKey{};
		const uint32_t fallback{ _textures.ResolveWithFallback(key, desc, outProvisional, &fallbackKey) };
		if (outProvisional && use == MipUse::AllMipsRequired
			&& _textures.GetResidencyState(_textures.GetAttachedResidency(fallbackKey)) != TextureResidencyState::Ready)
		{
			outProvisional = false;
		}
		if (outProvisional)
		{
			if (outUsedKey != nullptr)
			{
				*outUsedKey = fallbackKey;
			}
			return fallback;
		}
		// 状態を見るだけ(同期の読み込みはしない)。使えるようになったら状態変化の通知で結線層が引き直す。
		return use == MipUse::AllMipsClamped ? srv : rhi::InvalidBindlessIndex;
	}

	void TextureResidency::AddGenerationHold(const RenderAssetKey& key)
	{
		_textures.AddGenerationHold(key);
	}

	void TextureResidency::RemoveGenerationHold(const RenderAssetKey& key)
	{
		_textures.RemoveGenerationHold(key);
	}

	uint32_t TextureResidency::PendingTextureCount() const noexcept
	{
		return _textures.PendingTextureCount();
	}

	void TextureResidency::RequestAllMipsClamped(const uint32_t srvIndex)
	{
		(void)_textures.AttachResidency(srvIndex, 0);
	}

	uint64_t TextureResidency::CollectResidencyChangesSince(const uint64_t sinceSequence, std::vector<Guid>& outIds) const
	{
		return _textures.CollectResidencyChangesSince(sinceSequence, outIds);
	}

	uint32_t TextureResidency::EnsureCube(const ResTextureCube& texture)
	{
		const RenderAssetKey key{ texture.SourceGuid(), texture.Generation() };
		RenderTextureSystem::CubeDesc desc{};
		desc.faceSize = texture.FaceSize();
		desc.mipCount = texture.MipCount();
		desc.format = texture.Format();
		desc.pixels = texture.Pixels();
		return _textures.ResolveCube(key, desc);
	}
}
