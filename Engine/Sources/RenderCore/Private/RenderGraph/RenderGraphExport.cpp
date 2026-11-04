#include <ZnCore/Misc/EnumBitFlags.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPass.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphDebugSnapshot.h>
#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <algorithm>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Strings/String.h>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <ios>
#include <string>
#include <utility>
#include <vector>

/**
* RenderGraphのコンパイル結果をJSONに書き出す。
*
* スキーマ(version 2):
* - passes / resources / views / edges が基本。edgesはResourceGraph(パス→リソース版→パス)の意味を持つ。
*   テクスチャの edge はビュー(V0..)とサブリソース範囲(baseMip/mipCount/baseSlice/sliceCount)を持つ。
* - barriers / lifetimes / aliases / queueSyncs は派生情報として別セクション。テクスチャバリアは
*   範囲指定時に subresources フィールドを持つ(無し = 全サブリソース)。
* - 座標情報は持たない(レイアウトはビューア側で計算する)。
* - "id" は機械可読な識別子(P0/T0/B0/V0/batch0)、"name" は表示名で、常に分離される。
*/
namespace zen
{
	namespace
	{
		// 整数→String(char8_t)。std::to_stringはchar列なのでビュー経由で橋渡しする。
		template<typename T>
		[[nodiscard]] String ToStr(T value)
		{
			return String{ AsUtf8(std::to_string(value).c_str()) };
		}

		void AppendEscaped(String& out, const char8_t* text)
		{
			if (!text)
			{
				return;
			}
			for (const char8_t* p{ text }; *p; ++p)
			{
				switch (*p)
				{
				case u8'"': out += u8"\\\""; break;
				case u8'\\': out += u8"\\\\"; break;
				case u8'\n': out += u8"\\n"; break;
				case u8'\t': out += u8"\\t"; break;
				default: out += *p; break;
				}
			}
		}

		[[nodiscard]] String AccessToString(rhi::PipelineAccess access)
		{
			if (access == rhi::PipelineAccess::Undefined)
			{
				return String{ u8"Undefined" };
			}

			struct FlagName final
			{
				rhi::PipelineAccess flag;
				const char8_t* name;
			};
			static constexpr FlagName flagNames[]
			{
				{ rhi::PipelineAccess::Present, u8"Present" },
				{ rhi::PipelineAccess::SrvCompute, u8"SrvCompute" },
				{ rhi::PipelineAccess::SrvPixel, u8"SrvPixel" },
				{ rhi::PipelineAccess::SrvNonPixel, u8"SrvNonPixel" },
				{ rhi::PipelineAccess::CopySrc, u8"CopySrc" },
				{ rhi::PipelineAccess::DsvRead, u8"DsvRead" },
				{ rhi::PipelineAccess::IndexRead, u8"IndexRead" },
				{ rhi::PipelineAccess::IndirectArgs, u8"IndirectArgs" },
				{ rhi::PipelineAccess::Rtv, u8"Rtv" },
				{ rhi::PipelineAccess::CopyDst, u8"CopyDst" },
				{ rhi::PipelineAccess::DsvWrite, u8"DsvWrite" },
				{ rhi::PipelineAccess::UavCompute, u8"UavCompute" },
				{ rhi::PipelineAccess::UavGraphics, u8"UavGraphics" },
				{ rhi::PipelineAccess::AccelStructBuild, u8"AccelStructBuild" },
				{ rhi::PipelineAccess::AccelStructRead, u8"AccelStructRead" },
				{ rhi::PipelineAccess::CbvGraphics, u8"CbvGraphics" },
			};

			String result{};
			for (const FlagName& flagName : flagNames)
			{
				if (EnumContainsFlags(access, flagName.flag))
				{
					if (!result.empty())
					{
						result += u8'|';
					}
					result += flagName.name;
				}
			}
			return result;
		}

		[[nodiscard]] const char8_t* QueueToString(rhi::CommandQueueType queue)
		{
			switch (queue)
			{
			case rhi::CommandQueueType::Compute: return u8"Compute";
			case rhi::CommandQueueType::Copy: return u8"Copy";
			case rhi::CommandQueueType::Graphics:
			default: return u8"Graphics";
			}
		}

		[[nodiscard]] const char8_t* PassTypeToString(RGPassType type)
		{
			switch (type)
			{
			case RGPassType::Compute: return u8"Compute";
			case RGPassType::Copy: return u8"Copy";
			case RGPassType::Raster:
			default: return u8"Raster";
			}
		}

		[[nodiscard]] const char8_t* FormatToString(rhi::TextureFormat format)
		{
			static constexpr const char8_t* names[]
			{
				u8"Undefined",
				u8"R8_Unorm", u8"R8_Uint", u8"R8_Sint",
				u8"R16_Uint", u8"R16_Sint", u8"R16_Float",
				u8"R8G8_Unorm", u8"R8G8_Uint",
				u8"R32_Uint", u8"R32_Sint", u8"R32_Float",
				u8"R16G16_Uint", u8"R16G16_Sint", u8"R16G16_Float",
				u8"R8G8B8A8_Unorm", u8"R8G8B8A8_Uint", u8"R8G8B8A8_Snorm",
				u8"B8G8R8A8_Unorm",
				u8"R9G9B9E5_Ufloat",
				u8"R10G10B10A2_Unorm", u8"R11G11B10_Float",
				u8"R16G16B16A16_Float",
				u8"R32G32_Uint", u8"R32G32_Float", u8"R32G32B32A32_Float",
				u8"D16_Unorm", u8"D32_Float", u8"D32_Float_S8_Uint",
				u8"Bc1Rgba_Unorm", u8"Bc2Rgba_Unorm", u8"Bc3Rgba_Unorm",
				u8"Bc4R_Unorm", u8"Bc5Rg_Unorm", u8"Bc6HRgb_Float", u8"Bc7Rgba_Unorm", u8"Bc6HRgb_Ufloat",
				u8"R32G32B32A32_Uint",
				u8"R16_Unorm",
			};
			static_assert(std::size(names) == static_cast<size_t>(rhi::TextureFormat::Count), "TextureFormat name table mismatch");
			return names[static_cast<size_t>(format)];
		}
	}

	bool RenderGraph::ExportJson(const char8_t* filePath) const
	{
		ZEN_EXPECTS(HasBeenCompiled());

		String json{};
		json.reserve(64 * 1024);

		const auto passId = [](size_t index) { return String{ u8"P" } + ToStr(index); };
		const auto textureId = [](size_t index) { return String{ u8"T" } + ToStr(index); };
		const auto bufferId = [](size_t index) { return String{ u8"B" } + ToStr(index); };
		const auto viewId = [](size_t index) { return String{ u8"V" } + ToStr(index); };
		const auto batchId = [](size_t index) { return String{ u8"batch" } + ToStr(index); };

		// 物理テクスチャハンドル → リソースID(バリアの解決用)。
		const auto findTextureIdByPhysical = [&](rhi::TextureHandle physical) -> String
		{
			for (size_t i{ 0 }; i < _textures.size(); ++i)
			{
				if (_textures[i].physical == physical)
				{
					return textureId(i);
				}
			}
			return String{ u8"unknown" };
		};

		json += u8"{\n\"version\": 2,\n";

		//------------------------------------------------------------------
		// passes
		//------------------------------------------------------------------
		json += u8"\"passes\": [\n";
		for (size_t i{ 0 }; i < _passes.size(); ++i)
		{
			const RenderGraphPass& pass{ *_passes[i] };
			json += String{ u8"  {\"id\": \"" } + passId(i) + u8"\", \"name\": \"";
			AppendEscaped(json, pass._name);
			json += u8"\", \"type\": \"";
			json += PassTypeToString(pass._type);
			json += u8"\", \"queue\": \"";
			json += pass._asyncCompute ? u8"Compute" : u8"Graphics";
			json += u8"\", \"async\": ";
			json += pass._asyncCompute ? u8"true" : u8"false";
			json += u8", \"culled\": ";
			json += pass._culled ? u8"true" : u8"false";
			if (pass._batchIndex != InvalidIndex16)
			{
				json += String{ u8", \"batch\": \"" } + batchId(pass._batchIndex) + u8"\"";
			}
			json += u8"}";
			json += (i + 1 < _passes.size()) ? u8",\n" : u8"\n";
		}
		json += u8"],\n";

		//------------------------------------------------------------------
		// resources
		//------------------------------------------------------------------
		json += u8"\"resources\": [\n";
		{
			const size_t total{ _textures.size() + _buffers.size() };
			size_t written{ 0 };
			for (size_t i{ 0 }; i < _textures.size(); ++i)
			{
				const TextureRecord& record{ _textures[i] };
				json += String{ u8"  {\"id\": \"" } + textureId(i) + u8"\", \"name\": \"";
				AppendEscaped(json, record.name);
				json += u8"\", \"kind\": \"texture\", \"imported\": ";
				json += record.imported ? u8"true" : u8"false";
				json += u8", \"format\": \"";
				json += FormatToString(record.desc.format);
				json += String{ u8"\", \"width\": " } + ToStr(record.desc.width);
				json += String{ u8", \"height\": " } + ToStr(record.desc.height);
				json += String{ u8", \"mipLevels\": " } + ToStr(record.desc.numMipLevels);
				json += String{ u8", \"arraySize\": " } + ToStr(record.desc.depthOrArraySize);
				json += u8"}";
				json += (++written < total) ? u8",\n" : u8"\n";
			}
			for (size_t i{ 0 }; i < _buffers.size(); ++i)
			{
				const BufferRecord& record{ _buffers[i] };
				json += String{ u8"  {\"id\": \"" } + bufferId(i) + u8"\", \"name\": \"";
				AppendEscaped(json, record.name);
				json += u8"\", \"kind\": \"buffer\", \"imported\": ";
				json += record.imported ? u8"true" : u8"false";
				json += String{ u8", \"sizeInBytes\": " } + ToStr(record.desc.sizeInBytes);
				json += u8"}";
				json += (++written < total) ? u8",\n" : u8"\n";
			}
		}
		json += u8"],\n";

		//------------------------------------------------------------------
		// views (テクスチャビュー: 元テクスチャ + 種別 + サブリソース範囲)
		//------------------------------------------------------------------
		json += u8"\"views\": [\n";
		for (size_t i{ 0 }; i < _textureViews.size(); ++i)
		{
			const TextureViewRecord& view{ _textureViews[i] };
			const char8_t* typeName{ u8"SRV" };
			switch (view.type)
			{
			case RGViewType::Uav: typeName = u8"UAV"; break;
			case RGViewType::Rtv: typeName = u8"RTV"; break;
			case RGViewType::Dsv: typeName = u8"DSV"; break;
			case RGViewType::Srv: default: break;
			}
			json += String{ u8"  {\"id\": \"" } + viewId(i) + u8"\", \"texture\": \"" + textureId(view.textureIndex) + u8"\"";
			json += String{ u8", \"type\": \"" } + typeName + u8"\"";
			json += String{ u8", \"baseMip\": " } + ToStr(view.baseMip);
			json += String{ u8", \"mipCount\": " } + ToStr(view.mipCount);
			json += String{ u8", \"baseSlice\": " } + ToStr(view.baseSlice);
			json += String{ u8", \"sliceCount\": " } + ToStr(view.sliceCount);
			json += u8"}";
			json += (i + 1 < _textureViews.size()) ? u8",\n" : u8"\n";
		}
		json += u8"],\n";

		//------------------------------------------------------------------
		// edges (ResourceGraph: 書き込み = パス→リソース版、読み取り = リソース版→パス)
		// テクスチャはビューとサブリソース範囲を持つ。version は write = 生成した版、
		// read = 範囲先頭サブリソースを最新被覆する版(部分読みでは代表値)。
		//------------------------------------------------------------------
		json += u8"\"edges\": [\n";
		{
			std::vector<String> edges{};
			for (size_t i{ 0 }; i < _passes.size(); ++i)
			{
				const RenderGraphPass& pass{ *_passes[i] };
				for (const RenderGraphPass::TextureAccess& access : pass._textureAccesses)
				{
					const TextureRecord& record{ _textures[access.textureIndex] };
					uint16_t version{ access.versionWatermark };
					if (!access.write)
					{
						// 範囲先頭サブリソースの被覆版(watermark 以前で範囲を含む最新の版)。
						version = 0;
						for (uint16_t v{ access.versionWatermark }; v-- > 0;)
						{
							const VersionInfo& info{ record.versions[v] };
							if (access.baseMip >= info.baseMip && access.baseMip < info.baseMip + info.mipCount
								&& access.baseSlice >= info.baseSlice && access.baseSlice < info.baseSlice + info.sliceCount)
							{
								version = v;
								break;
							}
						}
					}

					String edge{ u8"  {" };
					if (access.write)
					{
						edge += String{ u8"\"from\": \"" } + passId(i) + u8"\", \"to\": \"" + textureId(access.textureIndex) + u8"\", \"kind\": \"write\"";
					}
					else
					{
						edge += String{ u8"\"from\": \"" } + textureId(access.textureIndex) + u8"\", \"to\": \"" + passId(i) + u8"\", \"kind\": \"read\"";
					}
					edge += String{ u8", \"version\": " } + ToStr(version);
					edge += String{ u8", \"view\": \"" } + viewId(access.viewIndex) + u8"\"";
					edge += String{ u8", \"baseMip\": " } + ToStr(access.baseMip);
					edge += String{ u8", \"mipCount\": " } + ToStr(access.mipCount);
					edge += String{ u8", \"baseSlice\": " } + ToStr(access.baseSlice);
					edge += String{ u8", \"sliceCount\": " } + ToStr(access.sliceCount);
					edge += String{ u8", \"access\": \"" } + AccessToString(access.access) + u8"\"}";
					edges.push_back(std::move(edge));
				}
				for (const RenderGraphPass::BufferAccess& access : pass._bufferAccesses)
				{
					String edge{ u8"  {" };
					if (access.write)
					{
						edge += String{ u8"\"from\": \"" } + passId(i) + u8"\", \"to\": \"" + bufferId(access.bufferIndex) + u8"\", \"kind\": \"write\"";
					}
					else
					{
						edge += String{ u8"\"from\": \"" } + bufferId(access.bufferIndex) + u8"\", \"to\": \"" + passId(i) + u8"\", \"kind\": \"read\"";
					}
					edge += String{ u8", \"version\": " } + ToStr(access.version);
					edge += String{ u8", \"access\": \"" } + AccessToString(access.access) + u8"\"}";
					edges.push_back(std::move(edge));
				}
			}
			for (size_t i{ 0 }; i < edges.size(); ++i)
			{
				json += edges[i];
				json += (i + 1 < edges.size()) ? u8",\n" : u8"\n";
			}
		}
		json += u8"],\n";

		//------------------------------------------------------------------
		// barriers
		//------------------------------------------------------------------
		json += u8"\"barriers\": [\n";
		{
			std::vector<String> entries{};

			const auto textureBarrierJson = [&](const rhi::TextureBarrier& barrier, const char8_t* split)
			{
				String text{ String{ u8"{\"resource\": \"" } + findTextureIdByPhysical(barrier.texture) + u8"\"" };
				text += String{ u8", \"before\": \"" } + AccessToString(barrier.before) + u8"\"";
				text += String{ u8", \"after\": \"" } + AccessToString(barrier.after) + u8"\"";
				text += u8", \"discard\": ";
				text += (barrier.discard || barrier.before == rhi::PipelineAccess::Undefined) ? u8"true" : u8"false";
				if (!barrier.subresources.IsAllSubresources())
				{
					text += String{ u8", \"subresources\": {\"baseMip\": " } + ToStr(barrier.subresources.baseMip);
					text += String{ u8", \"mipCount\": " } + ToStr(barrier.subresources.mipCount);
					text += String{ u8", \"firstSlice\": " } + ToStr(barrier.subresources.firstSlice);
					text += String{ u8", \"sliceCount\": " } + ToStr(barrier.subresources.sliceCount);
					text += u8"}";
				}
				text += u8", \"split\": \"";
				text += split;
				text += u8"\"}";
				return text;
			};

			const auto buildBarrierEntry = [&](const String& scopeFields, const RenderGraphPass* pass,
				const std::pmr::vector<rhi::TextureBarrier>* handoffTextures,
				const rhi::GlobalBarrier* handoffGlobal)
			{
				std::vector<String> textures{};
				if (pass)
				{
					for (const rhi::TextureBarrier& barrier : pass->_splitEndTextureBarriers)
					{
						textures.push_back(textureBarrierJson(barrier, u8"end"));
					}
					for (const rhi::TextureBarrier& barrier : pass->_compiledTextureBarriers)
					{
						textures.push_back(textureBarrierJson(barrier, u8"none"));
					}
					for (const rhi::TextureBarrier& barrier : pass->_splitBeginTextureBarriers)
					{
						textures.push_back(textureBarrierJson(barrier, u8"begin"));
					}
				}
				if (handoffTextures)
				{
					for (const rhi::TextureBarrier& barrier : *handoffTextures)
					{
						textures.push_back(textureBarrierJson(barrier, u8"none"));
					}
				}

				const rhi::GlobalBarrier* global{ nullptr };
				if (pass && pass->_hasGlobalBarrier)
				{
					global = &pass->_compiledGlobalBarrier;
				}
				if (handoffGlobal)
				{
					global = handoffGlobal;
				}

				if (textures.empty() && !global)
				{
					return;
				}

				String entry{ String{ u8"  {" } + scopeFields + u8", \"textures\": [" };
				for (size_t i{ 0 }; i < textures.size(); ++i)
				{
					entry += textures[i];
					if (i + 1 < textures.size())
					{
						entry += u8", ";
					}
				}
				entry += u8"], \"global\": ";
				if (global)
				{
					entry += String{ u8"{\"before\": \"" } + AccessToString(global->before) + u8"\", \"after\": \"" + AccessToString(global->after) + u8"\"}";
				}
				else
				{
					entry += u8"null";
				}
				entry += u8"}";
				entries.push_back(std::move(entry));
			};

			for (size_t i{ 0 }; i < _passes.size(); ++i)
			{
				if (!_passes[i]->_culled)
				{
					buildBarrierEntry(String{ u8"\"scope\": \"pass\", \"pass\": \"" } + passId(i) + u8"\"", _passes[i], nullptr, nullptr);
				}
			}
			for (size_t i{ 0 }; i < _batches.size(); ++i)
			{
				const Batch& batch{ _batches[i] };
				buildBarrierEntry(String{ u8"\"scope\": \"handoff\", \"batch\": \"" } + batchId(i) + u8"\"", nullptr,
					&batch.handoffTextureBarriers,
					batch.hasHandoffGlobalBarrier ? &batch.handoffGlobalBarrier : nullptr);
			}
			buildBarrierEntry(String{ u8"\"scope\": \"epilogue\"" }, nullptr,
				&_epilogueTextureBarriers,
				_hasEpilogueGlobalBarrier ? &_epilogueGlobalBarrier : nullptr);
			// レーン別(記録先。RenderGraph::Execute: 振り分けのときの置き場所。合流済みのグラフでは全部が最後のグラフィックスへ入る)。
			constexpr const char8_t* kLaneNames[]{ u8"AfterGraphics", u8"AfterCompute", u8"AfterAll" };
			for (size_t lane{ 0 }; lane < static_cast<size_t>(EpilogueLane::Count); ++lane)
			{
				std::pmr::vector<rhi::TextureBarrier> laneTextures{}; // export は const(グラフのアリーナは使わない)
				for (size_t index{ 0 }; index < _epilogueTextureBarriers.size(); ++index)
				{
					if (static_cast<size_t>(_epilogueTextureLanes[index]) == lane)
					{
						laneTextures.push_back(_epilogueTextureBarriers[index]);
					}
				}
				// AfterAll は合流(フェンス待ち)の後に記録する = テクスチャはレイアウトだけ移し(externallySynchronized)、
				// グローバルバリアは発行しない(Execute と同じ内容を出す)。合流済みのグラフ(最後がグラフィックスで
				// コンピュートも合流)では全レーンが最後のグラフィックスへ入る — その判定は Execute 時なのでここでは表せない。
				const bool afterJoin{ lane == static_cast<size_t>(EpilogueLane::AfterAll) };
				const bool issuesGlobal{ _hasEpilogueLaneGlobal[lane] && !afterJoin };
				if (laneTextures.empty() && !issuesGlobal)
				{
					continue;
				}
				buildBarrierEntry(String{ u8"\"scope\": \"epilogueLane\", \"lane\": \"" } + kLaneNames[lane] + u8"\""
					+ (afterJoin ? u8", \"externallySynchronized\": true" : u8""), nullptr,
					&laneTextures, issuesGlobal ? &_epilogueLaneGlobal[lane] : nullptr);
			}

			for (size_t i{ 0 }; i < entries.size(); ++i)
			{
				json += entries[i];
				json += (i + 1 < entries.size()) ? u8",\n" : u8"\n";
			}
		}
		json += u8"],\n";

		//------------------------------------------------------------------
		// lifetimes
		//------------------------------------------------------------------
		json += u8"\"lifetimes\": [\n";
		{
			std::vector<String> entries{};
			const auto addLifetime = [&](const String& resourceId, const ResourceTrackingState& state, bool transient)
			{
				if (state.firstUsePassIndex == InvalidIndex16)
				{
					return;
				}
				String entry{ String{ u8"  {\"resource\": \"" } + resourceId + u8"\"" };
				entry += String{ u8", \"firstUsePass\": \"" } + passId(state.firstUsePassIndex) + u8"\"";
				entry += String{ u8", \"lastUsePass\": \"" } + passId(state.lastUsePassIndex) + u8"\"";
				entry += u8", \"transient\": ";
				entry += transient ? u8"true" : u8"false";
				entry += u8"}";
				entries.push_back(std::move(entry));
			};
			for (size_t i{ 0 }; i < _textures.size(); ++i)
			{
				addLifetime(textureId(i), _textures[i].state, !_textures[i].imported);
			}
			for (size_t i{ 0 }; i < _buffers.size(); ++i)
			{
				addLifetime(bufferId(i), _buffers[i].state, !_buffers[i].imported);
			}
			for (size_t i{ 0 }; i < entries.size(); ++i)
			{
				json += entries[i];
				json += (i + 1 < entries.size()) ? u8",\n" : u8"\n";
			}
		}
		json += u8"],\n";

		//------------------------------------------------------------------
		// aliases (同一ヒープ上の配置。範囲が重なるリソース同士はメモリをエイリアスしている)
		//------------------------------------------------------------------
		json += u8"\"aliases\": [\n";
		{
			std::vector<String> entries{};
			for (size_t i{ 0 }; i < _textures.size(); ++i)
			{
				const TextureRecord& record{ _textures[i] };
				if (!record.placement.valid)
				{
					continue;
				}
				String entry{ String{ u8"  {\"resource\": \"" } + textureId(i) + u8"\"" };
				entry += String{ u8", \"heap\": " } + ToStr(record.placement.heapIndex);
				entry += String{ u8", \"offset\": " } + ToStr(record.placement.offsetInBytes);
				entry += String{ u8", \"size\": " } + ToStr(record.placement.sizeInBytes);
				entry += u8"}";
				entries.push_back(std::move(entry));
			}
			for (size_t i{ 0 }; i < entries.size(); ++i)
			{
				json += entries[i];
				json += (i + 1 < entries.size()) ? u8",\n" : u8"\n";
			}
		}
		json += u8"],\n";

		//------------------------------------------------------------------
		// gpuTimings (MaxFramesInFlight前のフレームの計測値。パスとは表示名で対応付ける)
		// gpuFrameMs = 同じフレームの GPU 壁時計(グラフィックスキューの先頭→末尾タイムスタンプ。async compute で重なった分を
		// 二重に数えない。パスの和と比べて重なりの利得を見る)。
		//------------------------------------------------------------------
		if (_profiler)
		{
			{
				char milliseconds[32];
				std::snprintf(milliseconds, sizeof(milliseconds), "%.4f", _profiler->GetLatestGpuFrameMs());
				json += u8"\"gpuFrameMs\": ";
				json += AsUtf8(milliseconds);
				json += u8",\n";
			}
			json += u8"\"gpuTimings\": [\n";
			const std::vector<RenderGraphProfiler::PassTiming>& timings{ _profiler->GetLatestTimings() };
			for (size_t i{ 0 }; i < timings.size(); ++i)
			{
				char milliseconds[32];
				std::snprintf(milliseconds, sizeof(milliseconds), "%.4f", timings[i].milliseconds);
				json += u8"  {\"name\": \"";
				AppendEscaped(json, timings[i].passName.c_str());
				json += u8"\", \"queue\": \"";
				json += QueueToString(timings[i].queue);
				json += u8"\", \"milliseconds\": ";
				json += AsUtf8(milliseconds);
				char span[64];
				std::snprintf(span, sizeof(span), ", \"beginMs\": %.4f, \"endMs\": %.4f", timings[i].beginMs, timings[i].endMs);
				json += AsUtf8(span);
				json += u8"}";
				json += (i + 1 < timings.size()) ? u8",\n" : u8"\n";
			}
			json += u8"],\n";
		}

		//------------------------------------------------------------------
		// queueSyncs
		//  - waitsOn    = バッチが(どこかで)待つバッチの集合(従来互換)
		//  - waitPoints = 待つ位置: beforePass のパスの直前で waitBatch の完了を待つ(提出はここで分かれる)。
		//                 reason = 根拠(資源 id。alias は取得したテクスチャとその配置、handoff は預けた遷移の資源)
		//  - waitAtDependency = コンパイル時の r.RenderGraph.WaitAtDependency(0 なら全部の beforePass がバッチ先頭)
		//------------------------------------------------------------------
		json += u8"\"queueSyncs\": {\n  \"waitAtDependency\": ";
		json += _waitAtDependency ? u8"true" : u8"false";
		json += u8",\n  \"batches\": [\n";
		const auto waitReasonJson = [&](const Batch::WaitPoint& waitPoint) -> String
		{
			switch (waitPoint.reasonKind)
			{
			case WaitReasonKind::BufferDependency:
				return bufferId(waitPoint.reasonResource);
			case WaitReasonKind::BufferHandoff:
				return String{ u8"handoff " } + bufferId(waitPoint.reasonResource);
			case WaitReasonKind::TextureHandoff:
				return String{ u8"handoff " } + textureId(waitPoint.reasonResource);
			case WaitReasonKind::Alias:
			{
				String text{ String{ u8"alias " } + textureId(waitPoint.reasonResource) };
				if (waitPoint.reasonResource < _textures.size() && _textures[waitPoint.reasonResource].placement.valid)
				{
					const PlacementInfo& placement{ _textures[waitPoint.reasonResource].placement };
					text += String{ u8" heap " } + ToStr(placement.heapIndex);
					text += String{ u8" offset " } + ToStr(placement.offsetInBytes);
					text += String{ u8" size " } + ToStr(placement.sizeInBytes);
				}
				return text;
			}
			case WaitReasonKind::FrameOrder:
				return String{ u8"frame-order" }; // 宣言された依存は無い(前のフレームのグラフィックスとの順序付け)
			case WaitReasonKind::TextureDependency:
			default:
				return textureId(waitPoint.reasonResource);
			}
		};
		for (size_t i{ 0 }; i < _batches.size(); ++i)
		{
			const Batch& batch{ _batches[i] };
			json += String{ u8"    {\"id\": \"" } + batchId(i) + u8"\", \"queue\": \"";
			json += QueueToString(batch.queue);
			json += u8"\", \"passes\": [";
			for (size_t p{ 0 }; p < batch.passIndices.size(); ++p)
			{
				json += String{ u8"\"" } + passId(batch.passIndices[p]) + u8"\"";
				if (p + 1 < batch.passIndices.size())
				{
					json += u8", ";
				}
			}
			json += u8"], \"waitsOn\": [";
			for (size_t w{ 0 }; w < batch.waitBatches.size(); ++w)
			{
				json += String{ u8"\"" } + batchId(batch.waitBatches[w]) + u8"\"";
				if (w + 1 < batch.waitBatches.size())
				{
					json += u8", ";
				}
			}
			json += u8"], \"waitPoints\": [";
			for (size_t w{ 0 }; w < batch.waitPoints.size(); ++w)
			{
				const Batch::WaitPoint& waitPoint{ batch.waitPoints[w] };
				json += String{ u8"{\"waitBatch\": \"" } + batchId(waitPoint.waitBatch) + u8"\"";
				json += String{ u8", \"beforePass\": \"" } + passId(batch.passIndices[waitPoint.passOffset]) + u8"\"";
				json += String{ u8", \"reason\": \"" } + waitReasonJson(waitPoint) + u8"\"}";
				if (w + 1 < batch.waitPoints.size())
				{
					json += u8", ";
				}
			}
			// waitsPreviousGraphics = 先頭にグラフィックスが無いグラフのコンピュートバッチ(前のグラフのグラフィックスの末尾を先頭で待つ)
			json += u8"], \"waitsPreviousGraphics\": ";
			json += batch.waitsPreviousGraphics ? u8"true" : u8"false";
			json += u8"}";
			json += (i + 1 < _batches.size()) ? u8",\n" : u8"\n";
		}
		json += u8"  ]\n}\n";

		json += u8"}\n";

		std::ofstream file{ AsChar(filePath), std::ios::binary };
		if (!file)
		{
			return false;
		}
		file.write(AsChar(json.data()), static_cast<std::streamsize>(json.size()));
		return true;
	}

	// 実機デバッグ UI(RenderGraphDebugWindow)用スナップショット。JSON エクスポートと同じ内部情報を
	// 表示向けに平坦化・文字列化して out へコピーする(グラフはフレーム寿命 = 次フレームの ImGui 構築時に
	// 名前ポインタが死んでいるため、String 退避が必須)。
	void RenderGraph::BuildDebugSnapshot(RenderGraphDebugSnapshot& out) const
	{
		ZEN_EXPECTS(HasBeenCompiled());

		out.passes.clear();
		out.batches.clear();
		out.textures.clear();
		out.buffers.clear();
		out.heaps.clear();
		out.culledPassCount = 0;
		out.batchCount = static_cast<uint32_t>(_batches.size());
		out.validationErrors = _validationErrors;

		out.passes.reserve(_passes.size());
		for (const RenderGraphPass* pass : _passes)
		{
			RenderGraphDebugSnapshot::Pass& dst{ out.passes.emplace_back() };
			dst.name = pass->_name != nullptr ? String{ pass->_name } : String{ u8"<unnamed>" };
			dst.typeName = String{ PassTypeToString(pass->_type) };
			dst.asyncCompute = pass->_asyncCompute;
			dst.culled = pass->_culled;
			dst.hasSideEffect = pass->_hasSideEffect;
			dst.batchIndex = pass->_batchIndex;
			dst.barrierCount = static_cast<uint32_t>(pass->_compiledTextureBarriers.size())
				+ (pass->_hasGlobalBarrier ? 1u : 0u);
			if (pass->_hasGlobalBarrier)
			{
				dst.globalBarrierBefore = static_cast<uint32_t>(pass->_compiledGlobalBarrier.before);
				dst.globalBarrierAfter = static_cast<uint32_t>(pass->_compiledGlobalBarrier.after);
			}
			if (pass->_culled)
			{
				++out.culledPassCount;
			}
			dst.accesses.reserve(pass->_textureAccesses.size() + pass->_bufferAccesses.size());
			for (const RenderGraphPass::TextureAccess& access : pass->_textureAccesses)
			{
				RenderGraphDebugSnapshot::Access& a{ dst.accesses.emplace_back() };
				const char8_t* name{ _textures[access.textureIndex].name };
				a.resourceName = name != nullptr ? String{ name } : String{ u8"<unnamed>" };
				a.accessName = AccessToString(access.access);
				a.write = access.write;
				a.isBuffer = false;
			}
			for (const RenderGraphPass::BufferAccess& access : pass->_bufferAccesses)
			{
				RenderGraphDebugSnapshot::Access& a{ dst.accesses.emplace_back() };
				const char8_t* name{ _buffers[access.bufferIndex].name };
				a.resourceName = name != nullptr ? String{ name } : String{ u8"<unnamed>" };
				a.accessName = AccessToString(access.access);
				a.write = access.write;
				a.isBuffer = true;
			}
		}

		out.batches.reserve(_batches.size());
		for (const Batch& batch : _batches)
		{
			RenderGraphDebugSnapshot::Batch& dst{ out.batches.emplace_back() };
			dst.asyncCompute = batch.queue == rhi::CommandQueueType::Compute;
			dst.passIndices.assign(batch.passIndices.begin(), batch.passIndices.end());
			dst.waitBatches.assign(batch.waitBatches.begin(), batch.waitBatches.end());
		}

		out.textures.reserve(_textures.size());
		for (const TextureRecord& record : _textures)
		{
			RenderGraphDebugSnapshot::Texture& dst{ out.textures.emplace_back() };
			dst.name = record.name != nullptr ? String{ record.name } : String{ u8"<unnamed>" };
			dst.formatName = String{ FormatToString(record.desc.format) };
			dst.width = record.desc.width;
			dst.height = record.desc.height;
			dst.mips = record.desc.numMipLevels;
			dst.imported = record.imported;
			dst.placed = record.placement.valid;
			dst.heapIndex = record.placement.heapIndex;
			dst.offsetInBytes = record.placement.offsetInBytes;
			dst.sizeInBytes = record.placement.sizeInBytes;
			dst.firstUsePass = record.state.firstUsePassIndex;
			dst.lastUsePass = record.state.lastUsePassIndex;
		}

		out.buffers.reserve(_buffers.size());
		for (const BufferRecord& record : _buffers)
		{
			RenderGraphDebugSnapshot::Buffer& dst{ out.buffers.emplace_back() };
			dst.name = record.name != nullptr ? String{ record.name } : String{ u8"<unnamed>" };
			dst.sizeInBytes = record.desc.sizeInBytes;
			dst.imported = record.imported;
			dst.firstUsePass = record.state.firstUsePassIndex;
			dst.lastUsePass = record.state.lastUsePassIndex;
		}

		out.heaps.resize(_pool.DebugHeapCount());
		for (uint32_t i{ 0 }; i < out.heaps.size(); ++i)
		{
			out.heaps[i].sizeInBytes = _pool.DebugHeapSizeInBytes(i);
			out.heaps[i].peakUsedBytes = 0;
		}
		for (const RenderGraphDebugSnapshot::Texture& texture : out.textures)
		{
			if (texture.placed && texture.heapIndex < out.heaps.size())
			{
				RenderGraphDebugSnapshot::Heap& heap{ out.heaps[texture.heapIndex] };
				heap.peakUsedBytes = (std::max)(heap.peakUsedBytes, texture.offsetInBytes + texture.sizeInBytes);
			}
		}

		out.valid = true;
	}
}
