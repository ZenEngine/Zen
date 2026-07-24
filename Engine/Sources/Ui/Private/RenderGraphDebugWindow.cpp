#include "RenderGraphDebugWindow.h"
#include <ZnCore/Strings/String.h>
#include <cstdint>
#include <algorithm>
#include <imgui.h>
#include <cstdio>
#include <cstring>

namespace zen
{
	namespace
	{
		[[nodiscard]] const char* Chars(const String& text)
		{
			return AsChar(text.c_str());
		}

		/** 大小無視の部分一致(フィルタ入力用。ASCII のみで十分 = リソース名は英数)。 */
		[[nodiscard]] bool PassesFilter(const String& name, const char* filter)
		{
			if (filter[0] == '\0')
			{
				return true;
			}
			const char* text{ Chars(name) };
			const size_t filterLength{ std::strlen(filter) };
			const size_t textLength{ std::strlen(text) };
			if (filterLength > textLength)
			{
				return false;
			}
			const auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
			for (size_t i{ 0 }; i + filterLength <= textLength; ++i)
			{
				size_t j{ 0 };
				while (j < filterLength && lower(text[i + j]) == lower(filter[j]))
				{
					++j;
				}
				if (j == filterLength)
				{
					return true;
				}
			}
			return false;
		}

		[[nodiscard]] float ToMegabytes(uint64_t bytes)
		{
			return static_cast<float>(static_cast<double>(bytes) / (1024.0 * 1024.0));
		}

		/** 名前ハッシュ → 識別しやすい不透明色(ヒープレイアウトの矩形用)。 */
		[[nodiscard]] ImU32 NameColor(const String& name)
		{
			uint32_t hash{ 2166136261u };
			for (const char8_t c : name)
			{
				hash = (hash ^ static_cast<uint8_t>(c)) * 16777619u;
			}
			// 明度を確保する(暗すぎる矩形はラベルが読めない)。
			const uint8_t r{ static_cast<uint8_t>(64 + (hash & 0x7F)) };
			const uint8_t g{ static_cast<uint8_t>(64 + ((hash >> 8) & 0x7F)) };
			const uint8_t b{ static_cast<uint8_t>(64 + ((hash >> 16) & 0x7F)) };
			return IM_COL32(r, g, b, 255);
		}
	}

	void RenderGraphDebugWindow::Draw(bool* pOpen)
	{
		ImGui::SetNextWindowSize(ImVec2{ 780.0f, 560.0f }, ImGuiCond_FirstUseEver);
		if (!ImGui::Begin("RenderGraph", pOpen))
		{
			ImGui::End();
			return;
		}
		if (!_snapshot.valid)
		{
			ImGui::TextUnformatted("(snapshot 未取得。次フレームから表示されます)");
			ImGui::End();
			return;
		}

		// サマリ行。validation エラーは赤(= 宣言バグが今フレーム起きている)。
		ImGui::Text("passes %d (culled %u) | batches %u | textures %d | buffers %d",
			static_cast<int>(_snapshot.passes.size()), _snapshot.culledPassCount, _snapshot.batchCount,
			static_cast<int>(_snapshot.textures.size()), static_cast<int>(_snapshot.buffers.size()));
		if (_snapshot.validationErrors > 0)
		{
			ImGui::SameLine();
			ImGui::TextColored(ImVec4{ 1.0f, 0.35f, 0.35f, 1.0f }, "| validation errors: %u (ログ参照)",
				_snapshot.validationErrors);
		}

		if (ImGui::BeginTabBar("RenderGraphTabs"))
		{
			if (ImGui::BeginTabItem("Passes"))
			{
				DrawPassesTab();
				ImGui::EndTabItem();
			}
			if (ImGui::BeginTabItem("Resources"))
			{
				DrawResourcesTab();
				ImGui::EndTabItem();
			}
			if (ImGui::BeginTabItem("Heaps"))
			{
				DrawHeapsTab();
				ImGui::EndTabItem();
			}
			ImGui::EndTabBar();
		}
		ImGui::End();
	}

	void RenderGraphDebugWindow::DrawPassesTab()
	{
		ImGui::SetNextItemWidth(240.0f);
		ImGui::InputTextWithHint("##PassFilter", "filter", _passFilter, sizeof(_passFilter));
		ImGui::SameLine();
		ImGui::Checkbox("culled のみ", &_culledOnly);

		// 左 = パス表、右 = 選択パスのアクセス詳細。
		const float detailWidth{ 300.0f };
		if (ImGui::BeginChild("PassTable", ImVec2{ -detailWidth, 0.0f }, ImGuiChildFlags_Borders))
		{
			constexpr ImGuiTableFlags tableFlags{ ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY
				| ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV };
			if (ImGui::BeginTable("Passes", 5, tableFlags))
			{
				ImGui::TableSetupScrollFreeze(0, 1);
				ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 34.0f);
				ImGui::TableSetupColumn("pass", ImGuiTableColumnFlags_WidthStretch, 3.0f);
				ImGui::TableSetupColumn("type", ImGuiTableColumnFlags_WidthFixed, 70.0f);
				ImGui::TableSetupColumn("batch", ImGuiTableColumnFlags_WidthFixed, 44.0f);
				ImGui::TableSetupColumn("barriers", ImGuiTableColumnFlags_WidthFixed, 56.0f);
				ImGui::TableHeadersRow();

				for (int i{ 0 }; i < static_cast<int>(_snapshot.passes.size()); ++i)
				{
					const RenderGraphDebugSnapshot::Pass& pass{ _snapshot.passes[static_cast<size_t>(i)] };
					if ((_culledOnly && !pass.culled) || !PassesFilter(pass.name, _passFilter))
					{
						continue;
					}
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::Text("%d", i);
					ImGui::TableNextColumn();
					// **culled は赤**(宣言したのに実行されないパスを目立たせるのがこのパネルの主目的)。
					if (pass.culled)
					{
						ImGui::PushStyleColor(ImGuiCol_Text, ImVec4{ 1.0f, 0.4f, 0.4f, 1.0f });
					}
					char label[192]{};
					std::snprintf(label, sizeof(label), "%s%s##p%d", Chars(pass.name), pass.culled ? " [culled]" : "", i);
					if (ImGui::Selectable(label, _selectedPass == i,
						ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap))
					{
						_selectedPass = i;
					}
					if (pass.culled)
					{
						ImGui::PopStyleColor();
					}
					ImGui::TableNextColumn();
					ImGui::Text("%s%s", Chars(pass.typeName), pass.asyncCompute ? " (async)" : "");
					ImGui::TableNextColumn();
					if (pass.batchIndex != 0xFFFF)
					{
						ImGui::Text("%u", pass.batchIndex);
					}
					ImGui::TableNextColumn();
					ImGui::Text("%u", pass.barrierCount);
				}
				ImGui::EndTable();
			}
		}
		ImGui::EndChild();

		ImGui::SameLine();
		if (ImGui::BeginChild("PassDetail", ImVec2{ 0.0f, 0.0f }, ImGuiChildFlags_Borders))
		{
			if (_selectedPass >= 0 && _selectedPass < static_cast<int>(_snapshot.passes.size()))
			{
				const RenderGraphDebugSnapshot::Pass& pass{ _snapshot.passes[static_cast<size_t>(_selectedPass)] };
				ImGui::TextUnformatted(Chars(pass.name));
				ImGui::Text("type: %s%s", Chars(pass.typeName), pass.asyncCompute ? " (async)" : "");
				if (pass.culled)
				{
					ImGui::TextColored(ImVec4{ 1.0f, 0.4f, 0.4f, 1.0f },
						"culled(出力が消費されていない)");
				}
				if (pass.hasSideEffect)
				{
					ImGui::TextUnformatted("side effect(カリング対象外)");
				}
				ImGui::Separator();
				ImGui::TextUnformatted("accesses:");
				for (const RenderGraphDebugSnapshot::Access& access : pass.accesses)
				{
					ImGui::PushStyleColor(ImGuiCol_Text, access.write
						? ImVec4{ 1.0f, 0.75f, 0.45f, 1.0f }   // write = オレンジ
						: ImVec4{ 0.6f, 0.85f, 1.0f, 1.0f });  // read = 水色
					ImGui::Text("%s %s%s", access.write ? "W" : "R", Chars(access.resourceName),
						access.isBuffer ? " (buffer)" : "");
					ImGui::PopStyleColor();
					ImGui::SameLine();
					ImGui::TextDisabled("%s", Chars(access.accessName));
				}
			}
			else
			{
				ImGui::TextDisabled("パスを選択");
			}
		}
		ImGui::EndChild();
	}

	void RenderGraphDebugWindow::DrawResourcesTab()
	{
		ImGui::SetNextItemWidth(240.0f);
		ImGui::InputTextWithHint("##ResourceFilter", "filter", _resourceFilter, sizeof(_resourceFilter));

		constexpr ImGuiTableFlags tableFlags{ ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY
			| ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV };
		if (ImGui::CollapsingHeader("Textures", ImGuiTreeNodeFlags_DefaultOpen))
		{
			if (ImGui::BeginTable("Textures", 6, tableFlags, ImVec2{ 0.0f, 260.0f }))
			{
				ImGui::TableSetupScrollFreeze(0, 1);
				ImGui::TableSetupColumn("texture", ImGuiTableColumnFlags_WidthStretch, 3.0f);
				ImGui::TableSetupColumn("size", ImGuiTableColumnFlags_WidthFixed, 96.0f);
				ImGui::TableSetupColumn("format", ImGuiTableColumnFlags_WidthStretch, 1.6f);
				ImGui::TableSetupColumn("memory", ImGuiTableColumnFlags_WidthFixed, 78.0f);
				ImGui::TableSetupColumn("placement", ImGuiTableColumnFlags_WidthStretch, 1.6f);
				ImGui::TableSetupColumn("life(pass)", ImGuiTableColumnFlags_WidthFixed, 76.0f);
				ImGui::TableHeadersRow();
				for (const RenderGraphDebugSnapshot::Texture& texture : _snapshot.textures)
				{
					if (!PassesFilter(texture.name, _resourceFilter))
					{
						continue;
					}
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(Chars(texture.name));
					ImGui::TableNextColumn();
					ImGui::Text("%ux%u m%u", texture.width, texture.height, texture.mips);
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(Chars(texture.formatName));
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(texture.imported ? "imported" : (texture.placed ? "placed" : "pooled"));
					ImGui::TableNextColumn();
					if (texture.placed)
					{
						ImGui::Text("h%u +%.1f MB (%.1f MB)", texture.heapIndex,
							ToMegabytes(texture.offsetInBytes), ToMegabytes(texture.sizeInBytes));
					}
					ImGui::TableNextColumn();
					if (texture.firstUsePass != 0xFFFF)
					{
						ImGui::Text("%u-%u", texture.firstUsePass, texture.lastUsePass);
					}
					else
					{
						ImGui::TextDisabled("未使用");
					}
				}
				ImGui::EndTable();
			}
		}
		if (ImGui::CollapsingHeader("Buffers", ImGuiTreeNodeFlags_DefaultOpen))
		{
			if (ImGui::BeginTable("Buffers", 4, tableFlags, ImVec2{ 0.0f, 200.0f }))
			{
				ImGui::TableSetupScrollFreeze(0, 1);
				ImGui::TableSetupColumn("buffer", ImGuiTableColumnFlags_WidthStretch, 3.0f);
				ImGui::TableSetupColumn("size", ImGuiTableColumnFlags_WidthFixed, 96.0f);
				ImGui::TableSetupColumn("memory", ImGuiTableColumnFlags_WidthFixed, 78.0f);
				ImGui::TableSetupColumn("life(pass)", ImGuiTableColumnFlags_WidthFixed, 76.0f);
				ImGui::TableHeadersRow();
				for (const RenderGraphDebugSnapshot::Buffer& buffer : _snapshot.buffers)
				{
					if (!PassesFilter(buffer.name, _resourceFilter))
					{
						continue;
					}
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(Chars(buffer.name));
					ImGui::TableNextColumn();
					if (buffer.sizeInBytes >= 1024 * 1024)
					{
						ImGui::Text("%.2f MB", ToMegabytes(buffer.sizeInBytes));
					}
					else
					{
						ImGui::Text("%llu B", static_cast<unsigned long long>(buffer.sizeInBytes));
					}
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(buffer.imported ? "imported" : "pooled");
					ImGui::TableNextColumn();
					if (buffer.firstUsePass != 0xFFFF)
					{
						ImGui::Text("%u-%u", buffer.firstUsePass, buffer.lastUsePass);
					}
					else
					{
						ImGui::TextDisabled("未使用");
					}
				}
				ImGui::EndTable();
			}
		}
	}

	void RenderGraphDebugWindow::DrawHeapsTab()
	{
		// ヒープレイアウト: 横 = ヒープ内オフセット、縦 = パス番号(寿命区間)。同じ X 範囲に別の Y 区間の
		// 矩形が重なっていれば = 同メモリのエイリアス(Activision REAC2023 のヒープビューと同じ読み方)。
		const int passCount{ static_cast<int>(_snapshot.passes.size()) };
		for (uint32_t heapIndex{ 0 }; heapIndex < _snapshot.heaps.size(); ++heapIndex)
		{
			const RenderGraphDebugSnapshot::Heap& heap{ _snapshot.heaps[heapIndex] };
			ImGui::Text("Heap %u : %.0f MB(peak %.1f MB)", heapIndex,
				ToMegabytes(heap.sizeInBytes), ToMegabytes(heap.peakUsedBytes));
			if (heap.sizeInBytes == 0 || passCount == 0)
			{
				continue;
			}

			const float canvasHeight{ 180.0f };
			const ImVec2 canvasPos{ ImGui::GetCursorScreenPos() };
			const float canvasWidth{ ImGui::GetContentRegionAvail().x };
			ImDrawList* drawList{ ImGui::GetWindowDrawList() };
			drawList->AddRectFilled(canvasPos,
				ImVec2{ canvasPos.x + canvasWidth, canvasPos.y + canvasHeight }, IM_COL32(28, 28, 32, 255));

			// peak 領域までを X に正規化(全域だと右側が空白だらけになる)。
			const double xRange{ static_cast<double>((std::max)(heap.peakUsedBytes, uint64_t{ 1 })) };
			for (const RenderGraphDebugSnapshot::Texture& texture : _snapshot.textures)
			{
				if (!texture.placed || texture.heapIndex != heapIndex || texture.firstUsePass == 0xFFFF)
				{
					continue;
				}
				const float x0{ canvasPos.x + static_cast<float>(texture.offsetInBytes / xRange) * canvasWidth };
				const float x1{ canvasPos.x + static_cast<float>(
					(std::min)(static_cast<double>(texture.offsetInBytes + texture.sizeInBytes), xRange) / xRange) * canvasWidth };
				const float y0{ canvasPos.y + (static_cast<float>(texture.firstUsePass) / passCount) * canvasHeight };
				const float y1{ canvasPos.y + (static_cast<float>(texture.lastUsePass + 1) / passCount) * canvasHeight };
				drawList->AddRectFilled(ImVec2{ x0, y0 }, ImVec2{ x1, y1 }, NameColor(texture.name));
				drawList->AddRect(ImVec2{ x0, y0 }, ImVec2{ x1, y1 }, IM_COL32(0, 0, 0, 160));
				// ホバーで詳細(矩形が小さすぎてラベルを入れられないため)。
				if (ImGui::IsMouseHoveringRect(ImVec2{ x0, y0 }, ImVec2{ x1, y1 }))
				{
					ImGui::SetTooltip("%s\n%ux%u %s / %.1f MB @ +%.1f MB\npass %u-%u",
						Chars(texture.name), texture.width, texture.height, Chars(texture.formatName),
						ToMegabytes(texture.sizeInBytes), ToMegabytes(texture.offsetInBytes),
						texture.firstUsePass, texture.lastUsePass);
				}
			}
			ImGui::Dummy(ImVec2{ canvasWidth, canvasHeight + 6.0f });
		}
		if (_snapshot.heaps.empty())
		{
			ImGui::TextDisabled("トランジェントヒープ未使用");
		}
		ImGui::TextDisabled("横 = ヒープオフセット(peak まで) / 縦 = パス実行順(寿命)。重なりの無い縦方向の同居 = エイリアス成功");
	}
}
