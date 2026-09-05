#pragma once
#include <cstdint>

namespace zen
{
	/**
	* パイプライン内の**位相**(順序付き区間)。ノードは位相 + 優先度(offset)を「既定の並び」として宣言し、
	* 実行順の**真実は依存宣言**(Requires/Produces/After/Before)から compile で導出する(RenderPipeline.md §2)。
	* 位相は 100 刻み。依存が位相を逆走する宣言(AfterLighting のノードが BeforeGBuffer のノードを After に指定 等)は
	* compile が検証エラーにする。
	*
	* 「Before/After X」の意味は **X の成果の有無**:
	*  - AfterGBuffer 以降 = G-Buffer(baseColor/normal/rm/depth)が読める
	*  - AfterShadows 以降 = CSM/ローカルシャドウの出力が読める
	*  - AfterLighting 以降 = SceneColor(HDR)が存在する
	*  - AfterSky 以降 = 背景(大気/雲/HDR)合成済み
	*  - AfterTransparents 以降 = 水/半透明合成済み(TAA 前)
	*  - AfterPostProcess 以降 = TAA/DOF/MB/Bloom 済みの HDR
	*  - BeforeOutput/AfterOutput = トーンマップ前/後(AfterOutput は LDR の FinalColor を差し替えられ、
	*    置き換え表示(ワイヤフレーム/バッファ可視化)の分岐でも**必ず実行される** = 共通 finalizer)
	*/
	enum class RenderPhase : uint32_t
	{
		BeforeRendering = 0,      // 収集(draw list / feature の per-frame パス)より前
		BeforeGBuffer = 100,
		AfterGBuffer = 200,
		BeforeShadows = 300,
		AfterShadows = 400,
		BeforeLighting = 500,
		AfterLighting = 600,
		BeforeSky = 700,
		AfterSky = 800,
		BeforeTransparents = 900,
		AfterTransparents = 1000,
		BeforePostProcess = 1100,
		AfterPostProcess = 1200,
		BeforeOutput = 1300,
		AfterOutput = 1400,
	};

	/**
	* 既定の並びは (phase, priority) の **tuple 比較**(compile のタイブレーク)。priority は位相内の相対順で、
	* 値の大きさが次の位相へ食い込むことは無い(旧 RenderPhaseKey = phase + offset は priority >= 100 で位相を跨いだため廃止)。
	*/
	[[nodiscard]] constexpr bool RenderPhaseOrderLess(const RenderPhase phaseA, const uint32_t priorityA,
		const RenderPhase phaseB, const uint32_t priorityB) noexcept
	{
		return phaseA != phaseB ? phaseA < phaseB : priorityA < priorityB;
	}

	/** 実行分岐(view の表示モードから core が 1 つ選ぶ。ノードは対応する分岐を宣言する)。 */
	enum class RenderBranch : uint8_t
	{
		Main = 0,      // 通常描画
		Wireframe = 1, // 全パイプライン置換(線描画)
		DebugView = 2, // バッファ可視化(ポスト後に置き換え)
	};

	enum class RenderBranchMask : uint8_t
	{
		None = 0,
		Main = 1u << 0,
		Wireframe = 1u << 1,
		DebugView = 1u << 2,
		MainAndDebugView = Main | DebugView,
		All = Main | Wireframe | DebugView,
	};

	[[nodiscard]] constexpr RenderBranchMask operator|(const RenderBranchMask a, const RenderBranchMask b) noexcept
	{
		return static_cast<RenderBranchMask>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
	}

	[[nodiscard]] constexpr bool Includes(const RenderBranchMask mask, const RenderBranch branch) noexcept
	{
		return (static_cast<uint8_t>(mask) & (1u << static_cast<uint8_t>(branch))) != 0;
	}

	/** 2 つの分岐集合が 1 つでも共有するか(依存辺・producer 重複は同じ分岐を走るノード間にだけ意味を持つ)。 */
	[[nodiscard]] constexpr bool Overlaps(const RenderBranchMask a, const RenderBranchMask b) noexcept
	{
		return (static_cast<uint8_t>(a) & static_cast<uint8_t>(b)) != 0;
	}

	inline constexpr uint8_t kRenderBranchCount{ 3 };

	[[nodiscard]] constexpr RenderBranchMask ToMask(const RenderBranch branch) noexcept
	{
		return static_cast<RenderBranchMask>(1u << static_cast<uint8_t>(branch));
	}

	[[nodiscard]] constexpr const char8_t* RenderBranchName(const RenderBranch branch) noexcept
	{
		switch (branch)
		{
		case RenderBranch::Main: return u8"Main";
		case RenderBranch::Wireframe: return u8"Wireframe";
		case RenderBranch::DebugView: return u8"DebugView";
		}
		return u8"?";
	}
}
