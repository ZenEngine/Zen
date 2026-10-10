#include "WorldPartitionDebugMap.h"

#include <ZnCore/Console/Console.h>
#include <ZnCore/Memory/Memory.h>
#include <ZnCore/Strings/String.h>
#include <ZnEngine/Entity/World.h>
#include <ZnWorldPartition/WorldPartitionSubsystem.h>

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace zen
{
	namespace
	{
		CVarInt GCVarDebugMap(u8"wp.Debug.Map", 0,
			u8"1 = World Partition のセルを真上から見た格子で表示する(読み込み済み = 青・アクティブ = 緑・準備中 = 黄・失敗 = 赤)");

		struct MapState final
		{
			float metersPerPixel{ 2.0f };
			bool follow{ true };           // 最初の source を中心にする
			bool showUnloaded{ true };     // 未ロードのセルの枠も描く
			bool showRanges{ true };       // ロード距離の円
			int32_t grid{ -1 };            // -1 = 全部の格子
			float centerX{ 0.0f };
			float centerZ{ 0.0f };
		};
		MapState g_map{};

		[[nodiscard]] ImU32 StateColor(const CellState state, const uint8_t alpha)
		{
			switch (state)
			{
			case CellState::Preparing: return IM_COL32(230, 200, 40, alpha);
			case CellState::Prepared: return IM_COL32(60, 120, 230, alpha);
			case CellState::Active: return IM_COL32(60, 200, 90, alpha);
			case CellState::Failed: return IM_COL32(230, 60, 60, alpha);
			case CellState::Unloaded: break;
			}
			return IM_COL32(110, 110, 110, alpha);
		}

		[[nodiscard]] bool Reached(const CellState state, const wp::CellTargetState target)
		{
			switch (target)
			{
			case wp::CellTargetState::Unloaded: return state == CellState::Unloaded;
			case wp::CellTargetState::Loaded: return state == CellState::Prepared;
			case wp::CellTargetState::Activated: return state == CellState::Active;
			}
			return true;
		}

		void BindImGui(ImGuiContext* context)
		{
			// ImGui の GImGui とアロケータはモジュールごと(UiRenderer::SetWindowImGuiDraw の注記)。この DLL へ束ね直す。
			ImGui::SetCurrentContext(context);
			static bool allocatorReady{ false };
			if (!allocatorReady)
			{
				allocatorReady = true;
				ImGui::SetAllocatorFunctions(
					[](size_t size, void*) -> void* { return Memory::Allocate(size, __STDCPP_DEFAULT_NEW_ALIGNMENT__, Memory::Tag::Ui); },
					[](void* pointer, void*) { Memory::Deallocate(pointer); },
					nullptr);
			}
		}
	}

	void DrawWorldPartitionDebugMap(ImGuiContext* context, World* world)
	{
		if (GCVarDebugMap.Get() == 0 || context == nullptr)
		{
			return;
		}
		BindImGui(context);

		ImGui::SetNextWindowSize(ImVec2{ 520.0f, 600.0f }, ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowPos(ImVec2{ 40.0f, 40.0f }, ImGuiCond_FirstUseEver);
		bool open{ true };
		if (!ImGui::Begin("World Partition", &open))
		{
			ImGui::End();
			return;
		}
		const WorldPartitionSubsystem* partition{ world != nullptr ? world->Subsystems().Get<WorldPartitionSubsystem>() : nullptr };
		const WorldPartitionManifest* manifest{ partition != nullptr ? partition->GetManifest() : nullptr };
		if (manifest == nullptr)
		{
			ImGui::TextUnformatted("World Partition の目録がありません(分割しないレベル)");
			ImGui::End();
			if (!open)
			{
				GCVarDebugMap.Set(0);
			}
			return;
		}
		const WorldStreamer& streamer{ partition->GetStreamer() };
		const wp::StreamingStats& stats{ streamer.GetStats() };
		const Span<const StreamingSource> sources{ streamer.GetSources() };

		// 統計と操作
		ImGui::Text("セル %u | 未ロード %u  準備中 %u  読み込み済み %u  アクティブ %u  失敗 %u", streamer.CellCount(),
			stats.cells[static_cast<uint32_t>(CellState::Unloaded)], stats.cells[static_cast<uint32_t>(CellState::Preparing)],
			stats.cells[static_cast<uint32_t>(CellState::Prepared)], stats.cells[static_cast<uint32_t>(CellState::Active)],
			stats.cells[static_cast<uint32_t>(CellState::Failed)]);
		ImGui::Text("待ち %u | このフレーム 公開 %u / 取り外し %u | 止められた source %u | 受け手なしの静的ジオメトリ %u",
			stats.pending, stats.activated, stats.deactivated, stats.blockedSources, partition->GetStaticGeometryWithoutSink());
		{
			const WorldPartitionSubsystem::AssetStats assets{ partition->GetAssetStats() };
			const std::string unloaded{ std::to_string(assets.unloadedTotal) };
			ImGui::Text("資産 借りている %u | 外す待ち %u | 外した累計 %s | 依存を読めなかったセル %u", assets.leasedAssets,
				assets.pendingUnloads, unloaded.c_str(), assets.failedLoads);
		}
		{
			const char* preview{ g_map.grid < 0 ? "全部の格子" : AsChar(manifest->grids[static_cast<size_t>(g_map.grid)].name.c_str()) };
			ImGui::SetNextItemWidth(160.0f);
			if (ImGui::BeginCombo("格子", preview))
			{
				if (ImGui::Selectable("全部の格子", g_map.grid < 0))
				{
					g_map.grid = -1;
				}
				for (size_t grid{ 0 }; grid < manifest->grids.size(); ++grid)
				{
					char label[128]{};
					std::snprintf(label, sizeof(label), "%s (%.0f m / 距離 %.0f m)", AsChar(manifest->grids[grid].name.c_str()),
						manifest->grids[grid].cellSize, manifest->grids[grid].loadingRange);
					if (ImGui::Selectable(label, g_map.grid == static_cast<int32_t>(grid)))
					{
						g_map.grid = static_cast<int32_t>(grid);
					}
				}
				ImGui::EndCombo();
			}
			ImGui::SameLine();
			ImGui::SetNextItemWidth(120.0f);
			ImGui::SliderFloat("m/px", &g_map.metersPerPixel, 0.25f, 64.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
			ImGui::Checkbox("source を追う", &g_map.follow);
			ImGui::SameLine();
			ImGui::Checkbox("未ロードの枠", &g_map.showUnloaded);
			ImGui::SameLine();
			ImGui::Checkbox("ロード距離", &g_map.showRanges);
		}

		// 地図(真上から。右 = +X・上 = +Z)
		const ImVec2 origin{ ImGui::GetCursorScreenPos() };
		ImVec2 size{ ImGui::GetContentRegionAvail() };
		size.x = (std::max)(size.x, 64.0f);
		size.y = (std::max)(size.y, 64.0f);
		ImGui::InvisibleButton("map", size, ImGuiButtonFlags_MouseButtonLeft);
		if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
		{
			const ImVec2 delta{ ImGui::GetIO().MouseDelta };
			g_map.follow = false;
			g_map.centerX -= delta.x * g_map.metersPerPixel;
			g_map.centerZ += delta.y * g_map.metersPerPixel;
		}
		if (ImGui::IsItemHovered() && ImGui::GetIO().MouseWheel != 0.0f)
		{
			g_map.metersPerPixel = std::clamp(g_map.metersPerPixel * std::pow(0.85f, ImGui::GetIO().MouseWheel), 0.25f, 64.0f);
		}
		if (g_map.follow && !sources.empty())
		{
			g_map.centerX = sources[0].position.GetX();
			g_map.centerZ = sources[0].position.GetZ();
		}
		const float scale{ 1.0f / g_map.metersPerPixel };
		const ImVec2 middle{ origin.x + size.x * 0.5f, origin.y + size.y * 0.5f };
		const auto toScreen = [&](const float x, const float z)
		{
			return ImVec2{ middle.x + (x - g_map.centerX) * scale, middle.y - (z - g_map.centerZ) * scale };
		};
		ImDrawList* draw{ ImGui::GetWindowDrawList() };
		draw->PushClipRect(origin, ImVec2{ origin.x + size.x, origin.y + size.y }, true);
		draw->AddRectFilled(origin, ImVec2{ origin.x + size.x, origin.y + size.y }, IM_COL32(20, 22, 26, 255));

		// 細かい格子を上に重ねる(粗い格子から描く)。
		for (int32_t grid{ static_cast<int32_t>(manifest->grids.size()) - 1 }; grid >= 0; --grid)
		{
			if (g_map.grid >= 0 && g_map.grid != grid)
			{
				continue;
			}
			for (uint32_t cell{ 0 }; cell < manifest->cells.size(); ++cell)
			{
				const wp::CellDesc& desc{ manifest->cells[cell] };
				if (desc.key.grid != grid)
				{
					continue;
				}
				const wp::Aabb square{ wp::CellSquare(*manifest, desc.key) };
				const ImVec2 a{ toScreen(square.min.GetX(), square.max.GetZ()) };
				const ImVec2 b{ toScreen(square.max.GetX(), square.min.GetZ()) };
				if (b.x < origin.x || a.x > origin.x + size.x || b.y < origin.y || a.y > origin.y + size.y)
				{
					continue;
				}
				const CellState state{ streamer.GetState(cell) };
				if (state != CellState::Unloaded)
				{
					draw->AddRectFilled(a, b, StateColor(state, 110));
				}
				if (state != CellState::Unloaded || g_map.showUnloaded)
				{
					draw->AddRect(a, b, StateColor(state, 220));
				}
				if (!Reached(state, streamer.GetTarget(cell)) && state != CellState::Failed)
				{
					draw->AddRect(ImVec2{ a.x + 1.0f, a.y + 1.0f }, ImVec2{ b.x - 1.0f, b.y - 1.0f }, IM_COL32(255, 255, 255, 230), 0.0f, 0, 2.0f);
				}
			}
		}

		// source: 位置・速度(1 秒ぶん)・格子ごとのロード距離
		for (const StreamingSource& source : sources)
		{
			const ImVec2 at{ toScreen(source.position.GetX(), source.position.GetZ()) };
			if (g_map.showRanges)
			{
				for (size_t grid{ 0 }; grid < manifest->grids.size(); ++grid)
				{
					if (g_map.grid >= 0 && static_cast<size_t>(g_map.grid) != grid)
					{
						continue;
					}
					const float radius{ manifest->grids[grid].loadingRange * source.rangeScale * scale };
					draw->AddCircle(at, radius, IM_COL32(200, 200, 255, 120), 64, 1.0f);
				}
			}
			const ImVec2 to{ toScreen(source.position.GetX() + source.velocity.GetX(), source.position.GetZ() + source.velocity.GetZ()) };
			draw->AddLine(at, to, IM_COL32(255, 160, 40, 255), 2.0f);
			draw->AddCircleFilled(at, 4.0f, source.blockOnSlowStreaming ? IM_COL32(255, 80, 80, 255) : IM_COL32(255, 255, 255, 255));
		}

		// 縮尺(左下)と凡例
		{
			const float meters{ std::pow(10.0f, std::floor(std::log10((std::max)(size.x * 0.25f * g_map.metersPerPixel, 1.0f)))) };
			const ImVec2 left{ origin.x + 10.0f, origin.y + size.y - 14.0f };
			draw->AddLine(left, ImVec2{ left.x + meters * scale, left.y }, IM_COL32(255, 255, 255, 255), 2.0f);
			char label[32]{};
			std::snprintf(label, sizeof(label), "%.0f m", meters);
			draw->AddText(ImVec2{ left.x, left.y - 16.0f }, IM_COL32(255, 255, 255, 255), label);
			draw->AddText(ImVec2{ origin.x + 8.0f, origin.y + 6.0f }, IM_COL32(220, 220, 220, 255),
				"緑 アクティブ / 青 読み込み済み / 黄 準備中 / 赤 失敗 / 白枠 目標と違う");
		}
		draw->PopClipRect();
		ImGui::End();
		if (!open)
		{
			GCVarDebugMap.Set(0);
		}
	}
}
