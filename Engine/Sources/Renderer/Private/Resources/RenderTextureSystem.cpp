#include <ZnRenderer/RenderTextureSystem.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/TextureRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/AssertionMacros.h>

#include <array>
#include <iterator>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderTextureSystem, Info, All);

	RenderTextureSystem::RenderTextureSystem(rhi::Device& device, GpuUploadManager& uploads)
		: _device{ device }
		, _uploads{ uploads }
		, _streamer{ device, uploads }
	{
		// 既定テクスチャ(ヘッダ参照)。アップロードは描画前のバッチ Flush で GPU へ届く(最初の描画より前)。
		struct DefaultTextureSpec final
		{
			DefaultTexture id;
			std::array<uint8_t, 4> rgba;
			const char8_t* name;
		};
		static constexpr DefaultTextureSpec kSpecs[]{
			{ DefaultTexture::Gray, { 128, 128, 128, 255 }, u8"DefaultTexture.Gray" },
			{ DefaultTexture::FlatNormal, { 128, 128, 255, 255 }, u8"DefaultTexture.FlatNormal" },
			{ DefaultTexture::Magenta, { 255, 0, 255, 255 }, u8"DefaultTexture.Magenta" },
		};
		for (const DefaultTextureSpec& spec : kSpecs)
		{
			TextureRenderResource resource{ TextureRenderResource::Create(_device, _uploads, 1, 1,
				rhi::TextureFormat::R8G8B8A8_Unorm,
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(spec.rgba.data()), spec.rgba.size() },
				/*srgb*/ false, spec.name) };
			_defaultTextures[static_cast<size_t>(spec.id)] = resource.Texture();
			_defaultTextureSrvs[static_cast<size_t>(spec.id)] = resource.SrvIndex();
		}
		// キューブの既定(マテリアルのキューブ欄。1x1 × 6 面、RGBA16F の半精度 = 0x3800 は 0.5、0x3C00 は 1.0)。
		struct DefaultCubeSpec final
		{
			DefaultTexture id;
			std::array<uint16_t, 4> rgba;
			const char8_t* name;
		};
		static constexpr DefaultCubeSpec kCubeSpecs[]{
			{ DefaultTexture::GrayCube, { 0x3800, 0x3800, 0x3800, 0x3C00 }, u8"DefaultTexture.GrayCube" },
			{ DefaultTexture::MagentaCube, { 0x3C00, 0x0000, 0x3C00, 0x3C00 }, u8"DefaultTexture.MagentaCube" },
		};
		static_assert(std::size(kSpecs) + std::size(kCubeSpecs) == static_cast<size_t>(DefaultTexture::Count));
		for (const DefaultCubeSpec& spec : kCubeSpecs)
		{
			std::array<uint16_t, 4 * 6> faces{};
			for (size_t face{ 0 }; face < 6; ++face)
			{
				std::copy(spec.rgba.begin(), spec.rgba.end(), faces.begin() + face * 4);
			}
			TextureRenderResource resource{ TextureRenderResource::CreateCube(_device, _uploads, 1, 1,
				rhi::TextureFormat::R16G16B16A16_Float,
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(faces.data()), sizeof(faces) }, spec.name) };
			_defaultTextures[static_cast<size_t>(spec.id)] = resource.Texture();
			_defaultTextureSrvs[static_cast<size_t>(spec.id)] = resource.SrvIndex();
		}
	}

	bool RenderTextureSystem::HasFailed(const RenderAssetKey& key) const noexcept
	{
		if (_failedKeys.contains(key))
		{
			return true;
		}
		const auto it{ _textures.find(key) };
		return it != _textures.end() && it->second.streamed && _streamer.HasFailed(it->second.srvIndex);
	}

	uint32_t RenderTextureSystem::GetDefaultTextureSrv(const DefaultTexture texture) const noexcept
	{
		ZEN_ASSERT(texture < DefaultTexture::Count);
		return _defaultTextureSrvs[static_cast<size_t>(texture)];
	}

	RenderTextureSystem::~RenderTextureSystem()
	{
		// 生存分も含めて解放(RenderSystem 破棄時=device より先)。
		DrainRetired();
		for (auto& [key, entry] : _textures)
		{
			ReleaseAttached(entry);
			if (entry.streamed)
			{
				_streamer.Release(entry.texture);
			}
			else if (entry.texture.IsValid())
			{
				_device.DestroyTexture(entry.texture);
			}
		}
		_textures.clear();
		for (const rhi::TextureHandle texture : _defaultTextures)
		{
			if (texture.IsValid())
			{
				_uploads.CancelPendingTexture(texture); // 一度も描かずに破棄されると転送が未実行のまま残る
				_device.DestroyTexture(texture);
			}
		}
	}

	void RenderTextureSystem::LogChange(const Guid& id)
	{
		_residencyChangeLog.push_back(ResidencyChangeRecord{ .sequence = ++_residencyChangeSequence, .id = id });
	}

	void RenderTextureSystem::BeginFrame()
	{
		_streamer.BeginFrame();
		for (const uint32_t srv : _streamer.TakeDisplayChanges())
		{
			if (const auto* const found{ FindBySrv(srv) })
			{
				LogChange(found->first.id);
			}
		}
		for (const TextureResidencyRequest request : _streamer.TakeResidencyChanges())
		{
			if (const auto* const found{ FindBySrv(_streamer.GetResidencySrv(request)) })
			{
				LogChange(found->first.id);
			}
		}
		ProcessPendingCreations();
		RetireSupersededGenerations();
		constexpr size_t kMaxLog{ 4096 };
		if (_residencyChangeLog.size() > kMaxLog)
		{
			_residencyChangeLog.erase(_residencyChangeLog.begin(), _residencyChangeLog.end() - static_cast<std::ptrdiff_t>(kMaxLog));
		}
	}

	void RenderTextureSystem::ProcessPendingCreations()
	{
		for (auto it{ _pendingCreations.begin() }; it != _pendingCreations.end();)
		{
			PendingCreation& pending{ it->second };
			// 足りない mip(0..firstMip-1)が全て読み終わっているか(読み込みはまとめて始めておく)。
			bool ready{ true };
			bool failed{ false };
			std::vector<Span<const std::byte>> mips(pending.firstMip);
			for (uint32_t mip{ 0 }; mip < pending.firstMip; ++mip)
			{
				const MipAcquireResult result{ pending.mipSource->TryAcquireMip(mip, mips[mip]) };
				failed = failed || result == MipAcquireResult::Failed;
				ready = ready && result == MipAcquireResult::Ready;
			}
			if (!failed && !ready)
			{
				++it;
				continue;
			}
			const RenderAssetKey key{ it->first };
			uint32_t srv{ rhi::InvalidBindlessIndex };
			if (!failed)
			{
				std::vector<std::byte> chain{};
				for (const Span<const std::byte> bytes : mips)
				{
					chain.insert(chain.end(), bytes.begin(), bytes.end());
				}
				chain.insert(chain.end(), pending.pixels.begin(), pending.pixels.end());
				const TextureRenderResource resource{ TextureRenderResource::Create(_device, _uploads, pending.width, pending.height,
					pending.format, Span<const std::byte>{ chain.data(), chain.size() }, pending.srgb, pending.debugName.c_str(),
					pending.mipCount) };
				if (resource.IsValid())
				{
					RenderSceneWriteGate::NoteSharedServiceUse(u8"RenderTextureSystem::ProcessPendingCreations(create)");
					_textures.emplace(key, RenderTexture{ resource.Texture(), resource.SrvIndex() });
					srv = resource.SrvIndex();
				}
			}
			for (uint32_t mip{ 0 }; mip < pending.firstMip; ++mip)
			{
				pending.mipSource->ReleaseMip(mip);
			}
			if (srv == rhi::InvalidBindlessIndex)
			{
				ZEN_LOG(LogRenderTextureSystem, Error, u8"テクスチャ {Name} の mip を読めません(表示できません)", pending.debugName.c_str());
				_failedKeys.insert(key);
			}
			LogChange(key.id); // 表示できる / 失敗が確定した = 結線層が引き直す
			it = _pendingCreations.erase(it);
		}
	}

	bool RenderTextureSystem::IsDisplayable(const RenderAssetKey& key) const noexcept
	{
		const auto it{ _textures.find(key) };
		return it != _textures.end() && (!it->second.streamed || _streamer.IsDisplayable(it->second.srvIndex));
	}

	void RenderTextureSystem::Supersede(const Guid& id)
	{
		for (auto& [key, entry] : _textures)
		{
			if (key.id == id)
			{
				entry.superseded = true;
				entry.successorDisplayableFrames = 0;
			}
		}
		// 作成待ち・失敗の記録は新しい世代で取り直す(旧世代の作成待ちは要らない)。
		std::erase_if(_pendingCreations, [&id](const auto& pair) { return pair.first.id == id; });
		std::erase_if(_failedKeys, [&id](const RenderAssetKey& key) { return key.id == id; });
	}

	void RenderTextureSystem::AddGenerationHold(const RenderAssetKey& key)
	{
		if (const auto it{ _textures.find(key) }; it != _textures.end())
		{
			++it->second.holders;
		}
	}

	void RenderTextureSystem::RemoveGenerationHold(const RenderAssetKey& key)
	{
		if (const auto it{ _textures.find(key) }; it != _textures.end() && it->second.holders > 0)
		{
			--it->second.holders;
		}
	}

	TextureResidencyRequest RenderTextureSystem::GetAttachedResidency(const RenderAssetKey& key) const noexcept
	{
		const auto it{ _textures.find(key) };
		return it != _textures.end() ? it->second.attachedResidency : TextureResidencyRequest{};
	}

	uint32_t RenderTextureSystem::ResolveWithFallback(const RenderAssetKey& key, const Desc& desc, bool& outProvisional,
		RenderAssetKey* const outUsedKey)
	{
		outProvisional = false;
		if (outUsedKey != nullptr)
		{
			*outUsedKey = key;
		}
		const uint32_t srv{ Resolve(key, desc) };
		if (srv != rhi::InvalidBindlessIndex)
		{
			return srv;
		}
		// 新しい世代はまだ表示できない = 置き換え予定の旧世代(最も新しい表示できるもの)で代わりに描く。
		const std::pair<const RenderAssetKey, RenderTexture>* best{ nullptr };
		for (const auto& pair : _textures)
		{
			if (pair.first.id == key.id && pair.first.generation != key.generation && pair.second.superseded
				&& IsDisplayable(pair.first) && (best == nullptr || pair.first.generation > best->first.generation))
			{
				best = &pair;
			}
		}
		if (best == nullptr)
		{
			return rhi::InvalidBindlessIndex;
		}
		outProvisional = true;
		if (outUsedKey != nullptr)
		{
			*outUsedKey = best->first;
		}
		return best->second.srvIndex;
	}

	void RenderTextureSystem::RetireSupersededGenerations()
	{
		// 結線層は状態変化の通知を次の同期点で読み、旧世代の SRV を新しい世代へ引き直す。その猶予を置いてから退役させる
		// (退役 = DrainRetired で破棄。GPU で使用中のものは RHI の遅延破棄が守る)。
		constexpr uint32_t kRebindGraceFrames{ 3 };
		for (auto it{ _textures.begin() }; it != _textures.end();)
		{
			RenderTexture& entry{ it->second };
			if (!entry.superseded)
			{
				++it;
				continue;
			}
			// 後継が「使える」= 表示できる、かつ旧世代に全 mip 等の常駐要求が結び付いていたなら後継も同じ要求が Ready
			// (全 mip が要る利用は後継が揃うまで旧世代を使い続けている)。
			bool successorUsable{ false };
			for (const auto& [key, other] : _textures)
			{
				if (key.id != it->first.id || other.superseded || !IsDisplayable(key))
				{
					continue;
				}
				const bool residencyMet{ !entry.attachedResidency.IsValid()
					|| (other.attachedResidency.IsValid() && other.attachedFinestMip <= entry.attachedFinestMip
						&& _streamer.GetResidencyState(other.attachedResidency) == TextureResidencyState::Ready) };
				if (residencyMet)
				{
					successorUsable = true;
					break;
				}
			}
			entry.successorDisplayableFrames = successorUsable ? entry.successorDisplayableFrames + 1 : 0;
			// 結線が保持している間(旧い材質の結線が新しい材質の採用を待っている等)は退役させない。
			if (entry.holders == 0 && entry.successorDisplayableFrames > kRebindGraceFrames)
			{
				ReleaseAttached(entry);
				_retired.push_back(entry);
				it = _textures.erase(it);
				continue;
			}
			++it;
		}
	}

	uint32_t RenderTextureSystem::PendingTextureCount() const noexcept
	{
		return static_cast<uint32_t>(_pendingCreations.size()) + _streamer.GetStats().pendingTails;
	}

	uint64_t RenderTextureSystem::CollectResidencyChangesSince(const uint64_t sinceSequence, std::vector<Guid>& outIds) const
	{
		for (const ResidencyChangeRecord& record : _residencyChangeLog)
		{
			if (record.sequence > sinceSequence)
			{
				outIds.push_back(record.id);
			}
		}
		return _residencyChangeSequence;
	}

	std::pair<const RenderAssetKey, RenderTexture>* RenderTextureSystem::FindBySrv(const uint32_t srvIndex)
	{
		if (srvIndex == rhi::InvalidBindlessIndex)
		{
			return nullptr;
		}
		for (auto& pair : _textures)
		{
			if (pair.second.srvIndex == srvIndex)
			{
				return &pair;
			}
		}
		return nullptr;
	}

	TextureResidencyRequest RenderTextureSystem::AttachResidency(const uint32_t srvIndex, const uint8_t finestMip)
	{
		auto* const found{ FindBySrv(srvIndex) };
		if (found == nullptr)
		{
			return {};
		}
		RenderTexture& entry{ found->second };
		if (entry.attachedResidency.IsValid() && entry.attachedFinestMip <= finestMip
			&& _streamer.GetResidencyState(entry.attachedResidency) != TextureResidencyState::Failed)
		{
			return entry.attachedResidency;
		}
		// 新しい要求(より細かい / 失敗済みの取り直し)を先に出し、受け入れられてから古い要求を返す
		// (返してから出すと、古い要求が守っていた範囲が一瞬守られなくなる)。
		const TextureResidencyRequest request{ _streamer.RequestResidency(srvIndex, finestMip) };
		if (_streamer.GetResidencyState(request) == TextureResidencyState::Failed && entry.attachedResidency.IsValid()
			&& _streamer.GetResidencyState(entry.attachedResidency) != TextureResidencyState::Failed)
		{
			_streamer.ReleaseResidency(request); // より細かい要求は入らなかった。守っている要求は残す
			return entry.attachedResidency;
		}
		ReleaseAttached(entry);
		entry.attachedResidency = request;
		entry.attachedFinestMip = finestMip;
		return request;
	}

	uint32_t RenderTextureSystem::FindRegisteredSrv(const RenderAssetKey& key) const noexcept
	{
		const auto it{ _textures.find(key) };
		return it != _textures.end() ? it->second.srvIndex : rhi::InvalidBindlessIndex;
	}

	TextureResidencyState RenderTextureSystem::GetResidencyState(const TextureResidencyRequest request) const noexcept
	{
		return _streamer.GetResidencyState(request);
	}

	void RenderTextureSystem::ReleaseAttached(RenderTexture& entry)
	{
		if (entry.attachedResidency.IsValid())
		{
			_streamer.ReleaseResidency(entry.attachedResidency);
			entry.attachedResidency = {};
			entry.attachedFinestMip = 0xFF;
		}
	}

	uint32_t RenderTextureSystem::Resolve(const RenderAssetKey& key, const Desc& desc)
	{
		if (const auto it{ _textures.find(key) }; it != _textures.end())
		{
			// ストリーミング中: mip tail を書き終えるまでは渡さない(未書き込みのタイルを読ませない)。
			return (!it->second.streamed || _streamer.IsDisplayable(it->second.srvIndex)) ? it->second.srvIndex : rhi::InvalidBindlessIndex;
		}
		if (_pendingCreations.contains(key) || _failedKeys.contains(key))
		{
			return rhi::InvalidBindlessIndex; // 読み込み中 / 読めなかった
		}
		if (desc.pixels.empty() && !desc.mipSource)
		{
			return rhi::InvalidBindlessIndex; // CPU ピクセルも取り出し口も無い(復号失敗/Evict 済み)= 未解決
		}
		// 予約テクスチャで作れるものは全て(対象外の形式・寸法・無効化はストリーマが断る)。全 mip が要る利用は
		// AttachResidency で求める(使われ方はテクスチャではなく要求が持つ)。
		{
			const TextureStreamer::Created streamed{ _streamer.TryCreate(TextureStreamer::CreateDesc{
				.width = desc.width, .height = desc.height, .mipCount = desc.mipCount, .format = desc.format,
				.srgb = desc.srgb, .pixels = desc.pixels, .firstMip = desc.firstMip, .debugName = desc.debugName,
				.mipSource = desc.mipSource, .assetId = key.id }) };
			if (streamed.texture.IsValid())
			{
				RenderSceneWriteGate::NoteSharedServiceUse(u8"RenderTextureSystem::Resolve(create streamed)");
				_textures.emplace(key, RenderTexture{ streamed.texture, streamed.srvIndex, /*streamed*/ true });
				return _streamer.IsDisplayable(streamed.srvIndex) ? streamed.srvIndex : rhi::InvalidBindlessIndex;
			}
		}
		// 通常テクスチャ(全 mip)。足りない mip がある(ピクセルを持たない資産で、ストリーマが引き受けない =
		// r.Streaming.Enabled 0・1 タイルに収まる小ささ・対象外の形式)なら、取り出し口から非同期に読んでから作る
		// (ProcessPendingCreations。それまで Invalid = 代替)。バインドで同期の読み込みはしない。
		if (desc.firstMip > 0)
		{
			if (!desc.mipSource)
			{
				return rhi::InvalidBindlessIndex;
			}
			PendingCreation pending{};
			pending.width = desc.width;
			pending.height = desc.height;
			pending.mipCount = desc.mipCount;
			pending.format = desc.format;
			pending.srgb = desc.srgb;
			pending.debugName = desc.debugName != nullptr ? std::u8string{ desc.debugName } : std::u8string{ u8"Texture" };
			pending.firstMip = desc.firstMip;
			pending.pixels.assign(desc.pixels.begin(), desc.pixels.end());
			pending.mipSource = desc.mipSource;
			_pendingCreations.emplace(key, std::move(pending));
			return rhi::InvalidBindlessIndex;
		}
		const Span<const std::byte> pixels{ desc.pixels };
		const TextureRenderResource resource{ TextureRenderResource::Create(
			_device, _uploads, desc.width, desc.height, desc.format, pixels, desc.srgb, desc.debugName != nullptr ? desc.debugName : u8"Texture",
			desc.mipCount) };
		if (!resource.IsValid())
		{
			return rhi::InvalidBindlessIndex; // GPU 生成失敗(登録しない=次回再試行)
		}
		RenderSceneWriteGate::NoteSharedServiceUse(u8"RenderTextureSystem::Resolve(create)"); // GPU 生成 + アップロード積み込み
		_textures.emplace(key, RenderTexture{ resource.Texture(), resource.SrvIndex() });
		return resource.SrvIndex();
	}

	uint32_t RenderTextureSystem::ResolveCube(const RenderAssetKey& key, const CubeDesc& desc)
	{
		if (const auto it{ _textures.find(key) }; it != _textures.end())
		{
			return it->second.srvIndex;
		}
		if (desc.pixels.empty() || desc.faceSize == 0)
		{
			return rhi::InvalidBindlessIndex;
		}
		const TextureRenderResource resource{ TextureRenderResource::CreateCube(
			_device, _uploads, desc.faceSize, desc.mipCount, desc.format, desc.pixels, u8"TextureCube") };
		if (!resource.IsValid())
		{
			return rhi::InvalidBindlessIndex;
		}
		RenderSceneWriteGate::NoteSharedServiceUse(u8"RenderTextureSystem::ResolveCube(create)");
		_textures.emplace(key, RenderTexture{ resource.Texture(), resource.SrvIndex() });
		return resource.SrvIndex();
	}

	void RenderTextureSystem::Invalidate(const Guid& id)
	{
		std::erase_if(_pendingCreations, [&id](const auto& pair) { return pair.first.id == id; });
		std::erase_if(_failedKeys, [&id](const RenderAssetKey& key) { return key.id == id; });
		for (auto it{ _textures.begin() }; it != _textures.end();)
		{
			if (it->first.id == id)
			{
				ReleaseAttached(it->second);
				// (読み込み中の作成・失敗の記録は下でまとめて捨てる)
				_retired.push_back(it->second);
				it = _textures.erase(it);
			}
			else
			{
				++it;
			}
		}
	}

	void RenderTextureSystem::DrainRetired()
	{
		for (const RenderTexture& retired : _retired)
		{
			if (retired.streamed)
			{
				_streamer.Release(retired.texture); // タイルの解放も GPU 完了後(TextureStreamer)
			}
			else if (retired.texture.IsValid())
			{
				_device.DestroyTexture(retired.texture); // in-flight は RHI の遅延破棄が守る
			}
		}
		_retired.clear();
	}
}
