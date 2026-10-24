#pragma once

struct ImGuiContext;

namespace zen
{
	class World;

	/**
	* World Partition のセルを真上から見た格子の表示(`wp.Debug.Map 1`。Docs/Design/WorldPartition.md §14.7)。
	* セルの状態を色で塗る: 準備中 = 黄 / 読み込み済み(Prepared)= 青 / アクティブ = 緑 / 失敗 = 赤 / 未ロード = 灰の枠。
	* 目標と今の状態が違うセルは白い枠。source の位置・速度・格子ごとのロード距離の円、統計(状態ごとの数・待ち・止められた source)も出す。
	* world は表示する World(World Partition の目録が無ければ「無し」と出す)。ImGui のフレームの中で呼ぶ。
	*/
	void DrawWorldPartitionDebugMap(ImGuiContext* context, World* world);
}
