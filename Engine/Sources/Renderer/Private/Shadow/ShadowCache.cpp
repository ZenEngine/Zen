#include "ShadowCache.h"
#include "../VisBuffer/MeshletScene.h"
#include "../Pipeline/PipelineCommon.h" // GCVarShadowMaskedTailMips
#include <ZnRenderer/MaterialCollectionBuffer.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/MeshStreamer.h>
#include <ZnRenderer/TextureStreamer.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <unordered_set>

namespace zen
{
	namespace
	{
		// 切り分け用(既定 0。ShadowCache.md §14.1): テクスチャの常駐 mip が変わっても Masked の静的なキャスターを描き直さない
		// (影は正しくなくなりうる)。マテリアルの版・コレクションの値の変化では今までどおり描き直す。
		CVarInt GCVarShadowCacheDebugSkipTextureMipInvalidation(u8"r.Shadow.Cache.Debug.SkipTextureMipInvalidation", 0,
			u8"切り分け用: テクスチャの常駐 mip の変化で Masked の静的なキャスターを描き直さない(影は正しくなくなりうる): 0=Off(既定) 1=On");
		// 粗い LOD がわずかに AABB をはみ出す分・ラスタの丸めの余白(テクセル。§4.1)。
		constexpr float kShadowCacheDirtyMarginTexels{ 2.0f };
		// 太陽が「動き続けている」とみなす変化の回数(直近 8 フレームのうち。§4.2)。
		constexpr int32_t kShadowCacheSunMovingChanges{ 2 };
		constexpr const char8_t* kShadowCacheTextureNames[kShadowClipmapLevels]{
			u8"ShadowCache0", u8"ShadowCache1", u8"ShadowCache2", u8"ShadowCache3" };

		[[nodiscard]] bool ShadowCacheSameBox(const float aMin[3], const float aMax[3], const float bMin[3], const float bMax[3])
		{
			return std::memcmp(aMin, bMin, sizeof(float) * 3) == 0 && std::memcmp(aMax, bMax, sizeof(float) * 3) == 0;
		}
	}

	ShadowClipmapCache::ShadowClipmapCache(rhi::Device& device)
		: _device{ device }
		, _layerBits{ device, u8"ShadowCacheLayerBits" }
	{
		_layerBits.Set(0, 0u); // 空のシーンでも追跡ハンドルが実体を持つように 1 語は置く
		_layerWords.assign(1, 0u);
	}

	ShadowClipmapCache::~ShadowClipmapCache()
	{
		for (rhi::TextureHandle& texture : _cache)
		{
			if (texture.IsValid())
			{
				_device.DestroyTexture(texture);
			}
		}
	}

	bool ShadowClipmapCache::IsStaticSlot(const uint32_t slot) const noexcept
	{
		return slot < _slots.size() && _slots[slot].kind == SlotKind::Static;
	}

	void ShadowClipmapCache::EnsureLayerWords(const uint32_t wordCount)
	{
		// GPU の配列のミラーを語数まで広げる(シェーダは走査上限 = InstanceCount まで読む。ミラーの外 = 未初期化を読ませない)。
		const size_t oldSize{ _layerWords.size() };
		if (wordCount <= oldSize)
		{
			return;
		}
		_layerWords.resize(wordCount, 0u);
		for (size_t i = oldSize; i < _layerWords.size(); ++i)
		{
			_layerBits.Set(static_cast<uint32_t>(i), 0u);
		}
	}

	void ShadowClipmapCache::SetStatic(const uint32_t slot, const bool isStatic)
	{
		const uint32_t word{ slot >> 5 };
		EnsureLayerWords(word + 1);
		const uint32_t bit{ 1u << (slot & 31u) };
		const bool was{ (_layerWords[word] & bit) != 0 };
		if (was == isStatic)
		{
			return;
		}
		_layerWords[word] = isStatic ? (_layerWords[word] | bit) : (_layerWords[word] & ~bit);
		_layerBits.Set(word, _layerWords[word]);
		_staticCount = isStatic ? _staticCount + 1 : _staticCount - 1;
	}

	void ShadowClipmapCache::DirtyBox(const SlotState& state)
	{
		_dirtyBoxes.push_back(state);
	}

	uint64_t ShadowClipmapCache::MaskRevisionOf(const MeshletScene& scene, const uint32_t slot) const
	{
		if (_materials == nullptr)
		{
			return 0;
		}
		uint64_t revision{ 0 };
		scene.ForEachMaskedParamOffset(slot, [&](const uint32_t paramOffset)
		{
			revision = (std::max)(revision, _materials->BlockRevision(paramOffset));
		});
		return revision;
	}

	void ShadowClipmapCache::ResetClassification(const MeshletScene& scene, const uint64_t frame)
	{
		_scene = &scene;
		_sceneSequence = scene.ChangeSequence();
		_residencySequence = scene.Streamer() != nullptr ? scene.Streamer()->ResidencyChangeSequence() : 0;
		for (uint32_t word{ 0 }; word < _layerWords.size(); ++word)
		{
			if (_layerWords[word] != 0)
			{
				_layerWords[word] = 0;
				_layerBits.Set(word, 0u);
			}
		}
		_staticCount = 0;
		_settling.clear();
		_slots.assign(scene.InstanceCount(), SlotState{});
		for (uint32_t slot{ 0 }; slot < scene.InstanceCount(); ++slot)
		{
			MeshletShadowCacheSlot info{};
			if (!scene.TryGetShadowCacheSlot(slot, info))
			{
				continue;
			}
			SlotState& state{ _slots[slot] };
			std::memcpy(state.aabbMin, info.aabbMin, sizeof(state.aabbMin));
			std::memcpy(state.aabbMax, info.aabbMax, sizeof(state.aabbMax));
			state.transformKey = info.transformKey;
			state.changeFrame = frame;
			state.streamIndex = info.streamIndex;
			state.masked = info.masked;
			if (info.volatileShape)
			{
				state.kind = SlotKind::Volatile;
				continue;
			}
			state.kind = SlotKind::Static;
			state.maskRevision = state.masked ? MaskRevisionOf(scene, slot) : 0;
			SetStatic(slot, true);
		}
	}

	void ShadowClipmapCache::ApplySlotChange(const MeshletScene& scene, const uint32_t slot, const uint64_t frame)
	{
		if (slot >= _slots.size())
		{
			_slots.resize(slot + 1);
		}
		SlotState& state{ _slots[slot] };
		const SlotKind previous{ state.kind };
		MeshletShadowCacheSlot info{};
		const bool live{ scene.TryGetShadowCacheSlot(slot, info) };
		if (!live || info.volatileShape)
		{
			// 解放・常に動的へ: 静的だったなら境界を汚す(静的層から消す)。
			if (previous == SlotKind::Static && !_faults.skipMoveInvalidation)
			{
				DirtyBox(state);
			}
			SetStatic(slot, false);
			if (!live)
			{
				state = SlotState{};
				return;
			}
			std::memcpy(state.aabbMin, info.aabbMin, sizeof(state.aabbMin));
			std::memcpy(state.aabbMax, info.aabbMax, sizeof(state.aabbMax));
			state.transformKey = info.transformKey;
			state.changeFrame = frame;
			state.streamIndex = info.streamIndex;
			state.masked = info.masked;
			state.kind = SlotKind::Volatile;
			return;
		}
		state.streamIndex = info.streamIndex;
		state.masked = info.masked;
		if (previous == SlotKind::Absent)
		{
			// 追加 = すぐ静的(境界を汚して静的層へ描き込む)。
			std::memcpy(state.aabbMin, info.aabbMin, sizeof(state.aabbMin));
			std::memcpy(state.aabbMax, info.aabbMax, sizeof(state.aabbMax));
			state.transformKey = info.transformKey;
			state.changeFrame = frame;
			state.kind = SlotKind::Static;
			state.maskRevision = state.masked ? MaskRevisionOf(scene, slot) : 0;
			SetStatic(slot, true);
			DirtyBox(state);
			return;
		}
		// 動いたかは transform で決める(境界の比較では、境界が対称な回転などを見落とす。Codex 実装レビュー 1 巡目)。
		const bool moved{ previous == SlotKind::Volatile || state.transformKey != info.transformKey };
		if (!moved)
		{
			if (previous == SlotKind::Static)
			{
				// transform が同じままの変化(マテリアルの結線・メッシュの世代の差し替えなど): 静的のまま、前と今の境界を描き直す。
				DirtyBox(state);
				if (!ShadowCacheSameBox(state.aabbMin, state.aabbMax, info.aabbMin, info.aabbMax))
				{
					std::memcpy(state.aabbMin, info.aabbMin, sizeof(state.aabbMin));
					std::memcpy(state.aabbMax, info.aabbMax, sizeof(state.aabbMax));
					DirtyBox(state);
				}
				state.maskRevision = state.masked ? MaskRevisionOf(scene, slot) : 0;
				return;
			}
			// 動いた後の待ち(moved の消灯などの再適用): 境界だけ追い、待ちは続ける(動的層が描くので汚さない)。
			std::memcpy(state.aabbMin, info.aabbMin, sizeof(state.aabbMin));
			std::memcpy(state.aabbMax, info.aabbMax, sizeof(state.aabbMax));
			return;
		}
		// 動いた(または常に動的から外れた): 静的だったなら変わる前の境界を汚す。settleFrames 動かなければ静的へ戻す。
		if (previous == SlotKind::Static && !_faults.skipMoveInvalidation)
		{
			DirtyBox(state);
		}
		std::memcpy(state.aabbMin, info.aabbMin, sizeof(state.aabbMin));
		std::memcpy(state.aabbMax, info.aabbMax, sizeof(state.aabbMax));
		state.transformKey = info.transformKey;
		state.changeFrame = frame;
		SetStatic(slot, false);
		if (previous != SlotKind::Settling)
		{
			_settling.push_back(slot);
		}
		state.kind = SlotKind::Settling;
	}

	void ShadowClipmapCache::EnsureTextures(const uint32_t resolution)
	{
		if (_cacheResolution == resolution && _cache[0].IsValid())
		{
			return;
		}
		for (uint32_t level{ 0 }; level < kShadowClipmapLevels; ++level)
		{
			if (_cache[level].IsValid())
			{
				_device.DestroyTexture(_cache[level]);
			}
			rhi::TextureCreateDesc desc{};
			desc.width = resolution;
			desc.height = resolution;
			desc.format = rhi::TextureFormat::R32_Float;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			desc.debugName = kShadowCacheTextureNames[level];
			_cache[level] = _device.CreateTexture(desc);
			_cacheAccess[level] = rhi::PipelineAccess::Undefined;
			_cacheValid[level] = false;
		}
		_cacheResolution = resolution;
	}

	RGTextureHandle ShadowClipmapCache::ImportCache(RenderGraph& graph, const uint32_t level)
	{
		if (level >= kShadowClipmapLevels || !_cache[level].IsValid())
		{
			return RGTextureHandle{};
		}
		// 最終状態 = 次のフレームの最初の使い方(展開の PS が読む)。
		const rhi::PipelineAccess steady{ rhi::PipelineAccess::SrvPixel };
		const RGTextureHandle handle{ graph.ImportTexture(kShadowCacheTextureNames[level], _cache[level], _device.GetTextureDesc(_cache[level]),
			_cacheAccess[level], steady) };
		_cacheAccess[level] = steady;
		return handle;
	}

	ShadowClipmapCache::FramePlan ShadowClipmapCache::BeginFrame(RenderGraph& graph, const FrameInputs& inputs)
	{
		FramePlan plan{};
		const ShadowLightBasis basis{ MakeShadowLightBasis(inputs.lightDirection) };
		if (!basis.valid)
		{
			return plan;
		}

		// ---- 全段を捨てる事象(§4.2)。 ----
		bool fullInvalidate{ !_hasLayout || inputs.forceRebuild };
		const bool sunChanged{ !_hasLayout || std::memcmp(&_lightDirection, &inputs.lightDirection, sizeof(Vector3f)) != 0 };
		_lightDirection = inputs.lightDirection;
		_sunChangeHistory = ((_sunChangeHistory << 1) | (sunChanged ? 1u : 0u)) & 0xFFu;
		// 太陽が動き続けている(直近 8 フレームで 2 回以上): キャッシュを止めて毎フレーム全部描く(SDSM へは戻さない)。
		const bool sunMoving{ std::popcount(_sunChangeHistory) >= kShadowCacheSunMovingChanges };
		const float cameraDepth{ Vector3f::Dot(basis.forward, inputs.cameraPosition) };
		if (sunChanged || ShadowClipmapNeedsDepthRecenter(_hasDepthCenter, _depthCenter, cameraDepth, inputs.settings))
		{
			_depthCenter = std::round(cameraDepth / 16.0f) * 16.0f; // 16 m の格子(同じ位置へ戻ったら同じ範囲)
			_hasDepthCenter = true;
			fullInvalidate = true;
		}
		fullInvalidate = fullInvalidate || sunChanged;
		const ShadowClipmapLayout layout{ FitShadowClipmap(basis, inputs.cameraPosition, _depthCenter, inputs.settings) };
		if (!layout.valid)
		{
			return plan;
		}
		if (inputs.shapeHash != _shapeHash || inputs.invalidateCounter != _invalidateCounter
			|| !_hasLayout || _layout.resolution != layout.resolution
			|| _layout.levels[0].texelWorldSize != layout.levels[0].texelWorldSize)
		{
			fullInvalidate = true;
		}
		_shapeHash = inputs.shapeHash;
		_invalidateCounter = inputs.invalidateCounter;

		const bool cacheEnabled{ inputs.cacheEnabled && inputs.scene != nullptr && !sunMoving };
		if (cacheEnabled && !_lastCacheEnabled)
		{
			fullInvalidate = true; // キャッシュを使っていなかった間は書き戻していない
		}
		_lastCacheEnabled = cacheEnabled;
		_dirtyBoxes.clear();

		// ---- 分類(§4.1)。キャッシュを使わない間は追わない(使い始めのフレームに数え直す)。 ----
		if (cacheEnabled)
		{
			const MeshletScene& scene{ *inputs.scene };
			_materials = inputs.materials;
			const uint64_t frame{ inputs.frameIndex };
			Span<const uint32_t> changes{};
			const bool changesRead{ scene.ReadChanges(_sceneSequence, changes) };
			if (_scene != &scene || (!changesRead && !_faults.skipLogOverflowRecovery))
			{
				ResetClassification(scene, frame);
				fullInvalidate = true;
			}
			else
			{
				for (const uint32_t slot : changes)
				{
					ApplySlotChange(scene, slot, frame);
				}
				_sceneSequence = scene.ChangeSequence();
			}
			plan.logOverflowed = _scene == &scene && !changesRead;
			if (_slots.size() < scene.InstanceCount())
			{
				_slots.resize(scene.InstanceCount());
			}
			EnsureLayerWords((scene.InstanceCount() + 31) / 32);

			// 動かなくなった物を静的へ戻す(今の境界を汚す)。
			size_t kept{ 0 };
			for (const uint32_t slot : _settling)
			{
				if (slot >= _slots.size() || _slots[slot].kind != SlotKind::Settling)
				{
					continue;
				}
				SlotState& state{ _slots[slot] };
				if (frame >= state.changeFrame + inputs.settleFrames)
				{
					state.kind = SlotKind::Static;
					state.maskRevision = state.masked ? MaskRevisionOf(scene, slot) : 0;
					SetStatic(slot, true);
					DirtyBox(state);
					continue;
				}
				_settling[kept++] = slot;
			}
			_settling.resize(kept);

			// メッシュのページ常駐の変化(§4.3): そのメッシュの静的なインスタンスを描き直す。
			if (const MeshStreamer* const streamer{ scene.Streamer() })
			{
				Span<const uint32_t> entries{};
				const bool complete{ streamer->ReadResidencyChanges(_residencySequence, entries) };
				_residencySequence = streamer->ResidencyChangeSequence();
				if (!_faults.skipStreamingInvalidation && (!complete || !entries.empty()))
				{
					std::unordered_set<uint32_t> changed{ entries.begin(), entries.end() };
					for (const SlotState& state : _slots)
					{
						if (state.kind == SlotKind::Static && state.streamIndex != 0xFFFFFFFFu
							&& (!complete || changed.contains(state.streamIndex)))
						{
							DirtyBox(state);
						}
					}
				}
			}

			// Masked の静的なキャスター: テクスチャの常駐 mip・コレクションの値が変わったら全部、パラメータブロックの版が
			// 進んだら該当するものを描き直す(§4.1・§4.3。段階 1 はテクスチャ・コレクションを個別に追わない)。
			const uint64_t textureSerial{ TextureStreamer::MinMipChangeSerial() };
			const uint64_t collectionSerial{ inputs.collections != nullptr ? inputs.collections->ValueChangeSerial() : 0 };
			const uint64_t materialRevision{ _materials != nullptr ? _materials->FlushedRevision() : 0 };
			// 影の Masked を mip tail でクランプしている(r.Shadow.Masked.TailMips)なら、影は常駐 mip に左右されない = 描き直さない。
			const bool textureChanged{ textureSerial != _textureSerial && GCVarShadowCacheDebugSkipTextureMipInvalidation.Get() == 0
				&& GCVarShadowMaskedTailMips.Get() == 0 };
			const bool maskAll{ textureChanged || collectionSerial != _collectionSerial };
			const bool maskRevisions{ materialRevision != _materialRevision };
			_textureSerial = textureSerial;
			_collectionSerial = collectionSerial;
			_materialRevision = materialRevision;
			if ((maskAll || maskRevisions) && !_faults.skipMaskInvalidation)
			{
				for (uint32_t slot{ 0 }; slot < _slots.size(); ++slot)
				{
					SlotState& state{ _slots[slot] };
					if (state.kind != SlotKind::Static || !state.masked)
					{
						continue;
					}
					const uint64_t revision{ MaskRevisionOf(scene, slot) };
					if (maskAll || revision != state.maskRevision)
					{
						state.maskRevision = revision;
						DirtyBox(state);
					}
				}
			}
			EnsureTextures(layout.resolution);
		}
		else
		{
			_scene = nullptr; // 次にキャッシュを使うときは数え直す
		}

		// ---- 汚れたタイル(§4.4)。 ----
		plan.fullInvalidate = fullInvalidate;
		for (uint32_t level{ 0 }; level < kShadowClipmapLevels; ++level)
		{
			ShadowClipmapTileMask& mask{ plan.dirty[level] };
			if (!cacheEnabled || fullInvalidate || !_cacheValid[level])
			{
				mask.SetAll();
				continue;
			}
			if (!_faults.skipScrollInvalidation)
			{
				MarkShadowClipmapScroll(mask, _layout.levels[level], layout.levels[level], layout.tileTexels);
			}
			for (const SlotState& box : _dirtyBoxes)
			{
				MarkShadowClipmapAabb(mask, layout, level, box.aabbMin, box.aabbMax, kShadowCacheDirtyMarginTexels);
			}
		}
		for (uint32_t level{ 0 }; level < kShadowClipmapLevels; ++level)
		{
			_cacheValid[level] = cacheEnabled; // このフレームで汚れたタイルは全部書き戻す
		}
		plan.dirtyAabbs = static_cast<uint32_t>(_dirtyBoxes.size());
		_layout = layout;
		_hasLayout = true;
		plan.layout = layout;
		plan.useCache = cacheEnabled;
		plan.staticInstances = _staticCount;
		plan.dynamicInstances = static_cast<uint32_t>(_settling.size());

		if (cacheEnabled)
		{
			_layerBits.Flush(graph);
			plan.layerBits = _layerBits.TrackedHandle(graph);
			plan.layerBitsSrv = _layerBits.Srv();
		}
		return plan;
	}
}
