#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

/**
* RenderGraphのコンパイル結果をJSONに書き出す。
*
* スキーマ(version 1):
* - passes / resources / edges が基本。edgesはResourceGraph(パス→リソース版→パス)の意味を持つ。
* - barriers / lifetimes / aliases / queueSyncs は派生情報として別セクション。
* - 座標情報は持たない(レイアウトはビューア側で計算する)。
* - "id" は機械可読な識別子(P0/T0/B0/batch0)、"name" は表示名で、常に分離される。
*/
namespace zen
{
	namespace
	{
		void AppendEscaped(std::string& out, const char* text)
		{
			if (!text)
			{
				return;
			}
			for (const char* p{ text }; *p; ++p)
			{
				switch (*p)
				{
				case '"': out += "\\\""; break;
				case '\\': out += "\\\\"; break;
				case '\n': out += "\\n"; break;
				case '\t': out += "\\t"; break;
				default: out += *p; break;
				}
			}
		}

		[[nodiscard]] std::string AccessToString(rhi::PipelineAccess access)
		{
			if (access == rhi::PipelineAccess::Undefined)
			{
				return "Undefined";
			}

			struct FlagName final
			{
				rhi::PipelineAccess flag;
				const char* name;
			};
			static constexpr FlagName flagNames[]
			{
				{ rhi::PipelineAccess::Present, "Present" },
				{ rhi::PipelineAccess::SrvCompute, "SrvCompute" },
				{ rhi::PipelineAccess::SrvPixel, "SrvPixel" },
				{ rhi::PipelineAccess::SrvNonPixel, "SrvNonPixel" },
				{ rhi::PipelineAccess::CopySrc, "CopySrc" },
				{ rhi::PipelineAccess::DsvRead, "DsvRead" },
				{ rhi::PipelineAccess::IndexRead, "IndexRead" },
				{ rhi::PipelineAccess::IndirectArgs, "IndirectArgs" },
				{ rhi::PipelineAccess::Rtv, "Rtv" },
				{ rhi::PipelineAccess::CopyDst, "CopyDst" },
				{ rhi::PipelineAccess::DsvWrite, "DsvWrite" },
				{ rhi::PipelineAccess::UavCompute, "UavCompute" },
				{ rhi::PipelineAccess::UavGraphics, "UavGraphics" },
			};

			std::string result{};
			for (const FlagName& flagName : flagNames)
			{
				if (EnumContainsFlags(access, flagName.flag))
				{
					if (!result.empty())
					{
						result += '|';
					}
					result += flagName.name;
				}
			}
			return result;
		}

		[[nodiscard]] const char* QueueToString(rhi::CommandQueueType queue)
		{
			switch (queue)
			{
			case rhi::CommandQueueType::Compute: return "Compute";
			case rhi::CommandQueueType::Copy: return "Copy";
			case rhi::CommandQueueType::Graphics:
			default: return "Graphics";
			}
		}

		[[nodiscard]] const char* PassTypeToString(RGPassType type)
		{
			switch (type)
			{
			case RGPassType::Compute: return "Compute";
			case RGPassType::Copy: return "Copy";
			case RGPassType::Raster:
			default: return "Raster";
			}
		}

		[[nodiscard]] const char* FormatToString(rhi::TextureFormat format)
		{
			static constexpr const char* names[]
			{
				"Undefined",
				"R8_Unorm", "R8_Uint", "R8_Sint",
				"R16_Uint", "R16_Sint", "R16_Float",
				"R8G8_Unorm", "R8G8_Uint",
				"R32_Uint", "R32_Sint", "R32_Float",
				"R16G16_Uint", "R16G16_Sint", "R16G16_Float",
				"R8G8B8A8_Unorm", "R8G8B8A8_Uint", "R8G8B8A8_Snorm",
				"B8G8R8A8_Unorm",
				"R9G9B9E5_Ufloat",
				"R10G10B10A2_Unorm", "R11G11B10_Float",
				"R16G16B16A16_Float",
				"R32G32_Uint", "R32G32_Float", "R32G32B32A32_Float",
				"D16_Unorm", "D32_Float", "D32_Float_S8_Uint",
				"Bc1Rgba_Unorm", "Bc2Rgba_Unorm", "Bc3Rgba_Unorm",
				"Bc4R_Unorm", "Bc5Rg_Unorm", "Bc6HRgb_Float", "Bc7Rgba_Unorm",
			};
			static_assert(std::size(names) == static_cast<size_t>(rhi::TextureFormat::Count), "TextureFormat name table mismatch");
			return names[static_cast<size_t>(format)];
		}
	}

	bool RenderGraph::ExportJson(const char* filePath) const
	{
		ZEN_EXPECTS(_compiled);

		std::string json{};
		json.reserve(64 * 1024);

		const auto passId = [](size_t index) { return "P" + std::to_string(index); };
		const auto textureId = [](size_t index) { return "T" + std::to_string(index); };
		const auto bufferId = [](size_t index) { return "B" + std::to_string(index); };
		const auto batchId = [](size_t index) { return "batch" + std::to_string(index); };

		// 物理テクスチャハンドル → リソースID(バリアの解決用)。
		const auto findTextureIdByPhysical = [&](rhi::TextureHandle physical) -> std::string
		{
			for (size_t i{ 0 }; i < _textures.size(); ++i)
			{
				if (_textures[i].physical == physical)
				{
					return textureId(i);
				}
			}
			return "unknown";
		};

		json += "{\n\"version\": 1,\n";

		//------------------------------------------------------------------
		// passes
		//------------------------------------------------------------------
		json += "\"passes\": [\n";
		for (size_t i{ 0 }; i < _passes.size(); ++i)
		{
			const RenderGraphPass& pass{ *_passes[i] };
			json += "  {\"id\": \"" + passId(i) + "\", \"name\": \"";
			AppendEscaped(json, pass._name);
			json += "\", \"type\": \"";
			json += PassTypeToString(pass._type);
			json += "\", \"queue\": \"";
			json += pass._asyncCompute ? "Compute" : "Graphics";
			json += "\", \"async\": ";
			json += pass._asyncCompute ? "true" : "false";
			json += ", \"culled\": ";
			json += pass._culled ? "true" : "false";
			if (pass._batchIndex != InvalidIndex16)
			{
				json += ", \"batch\": \"" + batchId(pass._batchIndex) + "\"";
			}
			json += "}";
			json += (i + 1 < _passes.size()) ? ",\n" : "\n";
		}
		json += "],\n";

		//------------------------------------------------------------------
		// resources
		//------------------------------------------------------------------
		json += "\"resources\": [\n";
		{
			const size_t total{ _textures.size() + _buffers.size() };
			size_t written{ 0 };
			for (size_t i{ 0 }; i < _textures.size(); ++i)
			{
				const TextureRecord& record{ _textures[i] };
				json += "  {\"id\": \"" + textureId(i) + "\", \"name\": \"";
				AppendEscaped(json, record.name);
				json += "\", \"kind\": \"texture\", \"imported\": ";
				json += record.imported ? "true" : "false";
				json += ", \"format\": \"";
				json += FormatToString(record.desc.format);
				json += "\", \"width\": " + std::to_string(record.desc.width);
				json += ", \"height\": " + std::to_string(record.desc.height);
				json += "}";
				json += (++written < total) ? ",\n" : "\n";
			}
			for (size_t i{ 0 }; i < _buffers.size(); ++i)
			{
				const BufferRecord& record{ _buffers[i] };
				json += "  {\"id\": \"" + bufferId(i) + "\", \"name\": \"";
				AppendEscaped(json, record.name);
				json += "\", \"kind\": \"buffer\", \"imported\": ";
				json += record.imported ? "true" : "false";
				json += ", \"sizeInBytes\": " + std::to_string(record.desc.sizeInBytes);
				json += "}";
				json += (++written < total) ? ",\n" : "\n";
			}
		}
		json += "],\n";

		//------------------------------------------------------------------
		// edges (ResourceGraph: 書き込み = パス→リソース版、読み取り = リソース版→パス)
		//------------------------------------------------------------------
		json += "\"edges\": [\n";
		{
			std::vector<std::string> edges{};
			for (size_t i{ 0 }; i < _passes.size(); ++i)
			{
				const RenderGraphPass& pass{ *_passes[i] };
				for (const RenderGraphPass::TextureAccess& access : pass._textureAccesses)
				{
					std::string edge{ "  {" };
					if (access.write)
					{
						edge += "\"from\": \"" + passId(i) + "\", \"to\": \"" + textureId(access.handle.index) + "\", \"kind\": \"write\"";
					}
					else
					{
						edge += "\"from\": \"" + textureId(access.handle.index) + "\", \"to\": \"" + passId(i) + "\", \"kind\": \"read\"";
					}
					edge += ", \"version\": " + std::to_string(access.handle.version);
					edge += ", \"access\": \"" + AccessToString(access.access) + "\"}";
					edges.push_back(std::move(edge));
				}
				for (const RenderGraphPass::BufferAccess& access : pass._bufferAccesses)
				{
					std::string edge{ "  {" };
					if (access.write)
					{
						edge += "\"from\": \"" + passId(i) + "\", \"to\": \"" + bufferId(access.handle.index) + "\", \"kind\": \"write\"";
					}
					else
					{
						edge += "\"from\": \"" + bufferId(access.handle.index) + "\", \"to\": \"" + passId(i) + "\", \"kind\": \"read\"";
					}
					edge += ", \"version\": " + std::to_string(access.handle.version);
					edge += ", \"access\": \"" + AccessToString(access.access) + "\"}";
					edges.push_back(std::move(edge));
				}
			}
			for (size_t i{ 0 }; i < edges.size(); ++i)
			{
				json += edges[i];
				json += (i + 1 < edges.size()) ? ",\n" : "\n";
			}
		}
		json += "],\n";

		//------------------------------------------------------------------
		// barriers
		//------------------------------------------------------------------
		json += "\"barriers\": [\n";
		{
			std::vector<std::string> entries{};

			const auto textureBarrierJson = [&](const rhi::TextureBarrier& barrier, const char* split)
			{
				std::string text{ "{\"resource\": \"" + findTextureIdByPhysical(barrier.texture) + "\"" };
				text += ", \"before\": \"" + AccessToString(barrier.before) + "\"";
				text += ", \"after\": \"" + AccessToString(barrier.after) + "\"";
				text += ", \"discard\": ";
				text += (barrier.discard || barrier.before == rhi::PipelineAccess::Undefined) ? "true" : "false";
				text += ", \"split\": \"";
				text += split;
				text += "\"}";
				return text;
			};

			const auto buildBarrierEntry = [&](const std::string& scopeFields, const RenderGraphPass* pass,
				const std::pmr::vector<rhi::TextureBarrier>* handoffTextures,
				const rhi::GlobalBarrier* handoffGlobal)
			{
				std::vector<std::string> textures{};
				if (pass)
				{
					for (const rhi::TextureBarrier& barrier : pass->_splitEndTextureBarriers)
					{
						textures.push_back(textureBarrierJson(barrier, "end"));
					}
					for (const rhi::TextureBarrier& barrier : pass->_compiledTextureBarriers)
					{
						textures.push_back(textureBarrierJson(barrier, "none"));
					}
					for (const rhi::TextureBarrier& barrier : pass->_splitBeginTextureBarriers)
					{
						textures.push_back(textureBarrierJson(barrier, "begin"));
					}
				}
				if (handoffTextures)
				{
					for (const rhi::TextureBarrier& barrier : *handoffTextures)
					{
						textures.push_back(textureBarrierJson(barrier, "none"));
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

				std::string entry{ "  {" + scopeFields + ", \"textures\": [" };
				for (size_t i{ 0 }; i < textures.size(); ++i)
				{
					entry += textures[i];
					if (i + 1 < textures.size())
					{
						entry += ", ";
					}
				}
				entry += "], \"global\": ";
				if (global)
				{
					entry += "{\"before\": \"" + AccessToString(global->before) + "\", \"after\": \"" + AccessToString(global->after) + "\"}";
				}
				else
				{
					entry += "null";
				}
				entry += "}";
				entries.push_back(std::move(entry));
			};

			for (size_t i{ 0 }; i < _passes.size(); ++i)
			{
				if (!_passes[i]->_culled)
				{
					buildBarrierEntry("\"scope\": \"pass\", \"pass\": \"" + passId(i) + "\"", _passes[i], nullptr, nullptr);
				}
			}
			for (size_t i{ 0 }; i < _batches.size(); ++i)
			{
				const Batch& batch{ _batches[i] };
				buildBarrierEntry("\"scope\": \"handoff\", \"batch\": \"" + batchId(i) + "\"", nullptr,
					&batch.handoffTextureBarriers,
					batch.hasHandoffGlobalBarrier ? &batch.handoffGlobalBarrier : nullptr);
			}
			buildBarrierEntry("\"scope\": \"epilogue\"", nullptr,
				&_epilogueTextureBarriers,
				_hasEpilogueGlobalBarrier ? &_epilogueGlobalBarrier : nullptr);

			for (size_t i{ 0 }; i < entries.size(); ++i)
			{
				json += entries[i];
				json += (i + 1 < entries.size()) ? ",\n" : "\n";
			}
		}
		json += "],\n";

		//------------------------------------------------------------------
		// lifetimes
		//------------------------------------------------------------------
		json += "\"lifetimes\": [\n";
		{
			std::vector<std::string> entries{};
			const auto addLifetime = [&](const std::string& resourceId, const ResourceTrackingState& state, bool transient)
			{
				if (state.firstUsePassIndex == InvalidIndex16)
				{
					return;
				}
				std::string entry{ "  {\"resource\": \"" + resourceId + "\"" };
				entry += ", \"firstUsePass\": \"" + passId(state.firstUsePassIndex) + "\"";
				entry += ", \"lastUsePass\": \"" + passId(state.lastUsePassIndex) + "\"";
				entry += ", \"transient\": ";
				entry += transient ? "true" : "false";
				entry += "}";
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
				json += (i + 1 < entries.size()) ? ",\n" : "\n";
			}
		}
		json += "],\n";

		//------------------------------------------------------------------
		// aliases (同一ヒープ上の配置。範囲が重なるリソース同士はメモリをエイリアスしている)
		//------------------------------------------------------------------
		json += "\"aliases\": [\n";
		{
			std::vector<std::string> entries{};
			for (size_t i{ 0 }; i < _textures.size(); ++i)
			{
				const TextureRecord& record{ _textures[i] };
				if (!record.placement.valid)
				{
					continue;
				}
				std::string entry{ "  {\"resource\": \"" + textureId(i) + "\"" };
				entry += ", \"heap\": " + std::to_string(record.placement.heapIndex);
				entry += ", \"offset\": " + std::to_string(record.placement.offsetInBytes);
				entry += ", \"size\": " + std::to_string(record.placement.sizeInBytes);
				entry += "}";
				entries.push_back(std::move(entry));
			}
			for (size_t i{ 0 }; i < entries.size(); ++i)
			{
				json += entries[i];
				json += (i + 1 < entries.size()) ? ",\n" : "\n";
			}
		}
		json += "],\n";

		//------------------------------------------------------------------
		// gpuTimings (MaxFramesInFlight前のフレームの計測値。パスとは表示名で対応付ける)
		//------------------------------------------------------------------
		if (_profiler)
		{
			json += "\"gpuTimings\": [\n";
			const std::vector<RenderGraphProfiler::PassTiming>& timings{ _profiler->GetLatestTimings() };
			for (size_t i{ 0 }; i < timings.size(); ++i)
			{
				char milliseconds[32];
				std::snprintf(milliseconds, sizeof(milliseconds), "%.4f", timings[i].milliseconds);
				json += "  {\"name\": \"";
				AppendEscaped(json, timings[i].passName.c_str());
				json += "\", \"queue\": \"";
				json += QueueToString(timings[i].queue);
				json += "\", \"milliseconds\": ";
				json += milliseconds;
				json += "}";
				json += (i + 1 < timings.size()) ? ",\n" : "\n";
			}
			json += "],\n";
		}

		//------------------------------------------------------------------
		// queueSyncs
		//------------------------------------------------------------------
		json += "\"queueSyncs\": {\n  \"batches\": [\n";
		for (size_t i{ 0 }; i < _batches.size(); ++i)
		{
			const Batch& batch{ _batches[i] };
			json += "    {\"id\": \"" + batchId(i) + "\", \"queue\": \"";
			json += QueueToString(batch.queue);
			json += "\", \"passes\": [";
			for (size_t p{ 0 }; p < batch.passIndices.size(); ++p)
			{
				json += "\"" + passId(batch.passIndices[p]) + "\"";
				if (p + 1 < batch.passIndices.size())
				{
					json += ", ";
				}
			}
			json += "], \"waitsOn\": [";
			for (size_t w{ 0 }; w < batch.waitBatches.size(); ++w)
			{
				json += "\"" + batchId(batch.waitBatches[w]) + "\"";
				if (w + 1 < batch.waitBatches.size())
				{
					json += ", ";
				}
			}
			json += "]}";
			json += (i + 1 < _batches.size()) ? ",\n" : "\n";
		}
		json += "  ]\n}\n";

		json += "}\n";

		std::ofstream file{ filePath, std::ios::binary };
		if (!file)
		{
			return false;
		}
		file.write(json.data(), static_cast<std::streamsize>(json.size()));
		return true;
	}
}
