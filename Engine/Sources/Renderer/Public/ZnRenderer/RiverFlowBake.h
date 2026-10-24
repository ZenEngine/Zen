#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnCore/Containers/Span.h>
#include <atomic>
#include <cstdint>
#include <vector>

/**
* 川の流れの焼き込み(Docs/Design/River.md §7)。I/O なしの純関数。
*  1. PlanDomain(メインスレッド): 帯メッシュの断面列から世界 XZ 格子(16×16 タイルの疎格子)を張り、
*     帯の中のセルに水面高さ・中心線の距離・向き・across を与える。川底は呼び出し側が bed[] を埋める(地形の物理高さ)。
*  2. SolveFlow(ワーカー可): 浅水方程式の格子ボルツマン法(LBM-SWE。D2Q9 + BGK。Zhou 2004)で流速場を解き、
*     後半を時間平均した場の上で泡の濃度を生成・移流・拡散・減衰させる(空気の巻き込み = 流速の勾配 / 砕け = 水面の勾配)。
*  3. ResampleFlow(ワーカー可): 帯の座標(across × 中心線の距離)のテクスチャへ写す。値は**帯の向き基準**
*     (along = 中心線方向・across = right 方向)で、内部の平均流速で正規化 = 流速の倍率・川の剛体移動に依存しない。
* 水面は縦断方向に平らへ「伸ばした」座標で解く(川底 = −静水深)。流れは上流端の流入と下流端の水深固定で駆動する
* = 急勾配の帯でも発散しない(実際の落差は描画の帯が持つ)。
*/
namespace zen
{
	struct RiverRibbonSample;

	struct RiverFlowBakeSettings final
	{
		float cellsAcross{ 16.0f };        // 最も広い断面の水面幅に並べる格子数
		float minCellSize{ 0.25f };        // m
		float maxCellSize{ 4.0f };         // m
		uint32_t maxCells{ 16384 };        // 帯の面積 / セル面積の上限(超えたら格子を粗く。Profile で 1 本 3〜4 s 以内)
		float minDepth{ 0.05f };           // m。これより浅いセルは岸(固体)
		float depthFloor{ 0.2f };          // m。流体セルの静水深の下限(浅瀬のフルード数を抑える)
		float relaxationTau{ 0.515f };      // BGK 緩和時間(> 0.5。小さいほど低粘性 = 渦が出る)
		float inflowSpeed{ 0.12f };        // 格子単位の流入速度(格子音速 1 に対して十分小さく)
		float inflowFroude{ 0.3f };        // 最深部の流入フルード数(重力の格子値を決める)
		float bedFriction{ 0.003f };       // 底面摩擦 Cb(τb/ρ = Cb u|u|)
		float transitWidths{ 10.0f };      // 何川幅ぶん流すか(ステップ数 = transitWidths × 幅 / 流入速度)
		float transitLengths{ 1.5f };      // 川の全長を何回流すか(ステップ数の下限 = transitLengths × 全長 / 流入速度。長い川で下流が過渡のまま平均しない)
		float shallowViscosity{ 0.1f };    // 浅い所ほど足す緩和時間(τ_i = τ + この値 × (1 − 静水深 / 最深)。水際の非物理な加速と逆流を抑える)
		bool normalizeBySpeed{ true };    // 出力の正規化 = 流速の大きさの平均(false = 中心線方向の成分の平均。逆流が多いと芯が持ち上がる)
		uint32_t minSteps{ 400 };
		uint32_t maxSteps{ 4000 };
		// 泡(GDC 2023 Photon Water の格子泡)。生成 = clamp(空気の巻き込み) + 重み × clamp(砕け)。
		float foamShearMin{ 0.3f };        // 空気の巻き込み = 流れの枠の加減速・横の収束発散(正規化流速 / m。せん断は含まない)。
		float foamShearMax{ 1.0f };        // 実地形の急な S 字(曲率半径 ≈ 川幅 1.4 倍)で泡の平均 ≈ 0.24(値は RiverFlowBake.DumpedDomain で比較)
		float foamSteepMin{ 0.05f };       // 水面勾配(無次元)。曲がりの片勾配(~0.01)は越えない。障害物の前の盛り上がり(~0.05)から砕け始める
		float foamSteepMax{ 0.15f };
		float foamSteepWeight{ 1.0f };
		float foamRiseLength{ 2.0f };      // 生成源で泡が 1 − 1/e に達するまでに流れる距離(m)
		float foamDecayWidths{ 1.5f };     // 泡が流下して 1/e になる距離(川幅の倍数)
		float foamDiffusion{ 0.05f };      // 1 ステップの拡散係数(≤ 0.25)
		bool foamSmoothGeneration{ true }; // 生成を 3×3 でならした平均場で測る(低粘性の 2 セル縞を拾わない)
		float averageStartFraction{ 0.5f }; // 出力と泡に使う時間平均を始めるステップ(全体の割合)
		uint32_t textureColumns{ 0 };      // 0 = 格子から自動(8..64)
	};

	enum class RiverFlowCell : uint8_t
	{
		Solid = 0,
		Fluid = 1,
		Inflow = 2,
		Outflow = 3,
	};

	/** 世界 XZ の疎格子(16×16 タイル)。格納セル i = タイル番号 × 256 + タイル内 (z × 16 + x)。 */
	struct ZNRENDERER_API RiverFlowDomain final
	{
		static constexpr uint32_t kTileShift{ 4 };
		static constexpr uint32_t kTileSize{ 1u << kTileShift };
		static constexpr uint32_t kTileCells{ kTileSize * kTileSize };

		float originX{ 0.0f };             // セル (0, 0) の角(ワールド m)
		float originZ{ 0.0f };
		float cellSize{ 1.0f };
		uint32_t cellsX{ 0 };
		uint32_t cellsZ{ 0 };
		uint32_t tilesX{ 0 };
		uint32_t tilesZ{ 0 };
		std::vector<int32_t> tileSlot{};   // tilesX × tilesZ。-1 = 格納なし
		std::vector<uint32_t> tileCoord{}; // 格納タイル → (tz << 16) | tx
		std::vector<float> surface{};      // 水面高さ(NaN = 帯の外)
		std::vector<float> bed{};          // 川底(NaN = 不明 → fallbackDepth)。呼び出し側が埋める
		std::vector<float> along{};        // 中心線の始点からの距離(m)
		std::vector<float> dirX{};         // 中心線の向き(単位 XZ)
		std::vector<float> dirZ{};
		float length{ 0.0f };              // 中心線の長さ(m)
		float maxHalfWidth{ 0.0f };        // m
		float fallbackDepth{ 1.0f };       // 川底が不明なセルの水深(m)

		[[nodiscard]] bool Empty() const noexcept { return surface.empty(); }
		[[nodiscard]] uint32_t CellCount() const noexcept { return static_cast<uint32_t>(surface.size()); }
		/** 格納セルの中心(ワールド XZ)。 */
		void CellCenter(uint32_t cell, float& outX, float& outZ) const noexcept;
		/** 格子座標 → 格納セル(無ければ -1)。 */
		[[nodiscard]] int32_t CellAt(int32_t x, int32_t z) const noexcept;
		/** 入力(格子・水面・川底)の指紋。同じなら焼き直さない。 */
		[[nodiscard]] uint64_t Hash() const noexcept;
	};

	/** 解いた場(格納セルごと。内部の平均流速で正規化した流速(平均 ≈ 1)と泡の濃度 0..1)。 */
	struct RiverFlowField final
	{
		std::vector<float> velocityX{};
		std::vector<float> velocityZ{};
		std::vector<float> foam{};
		std::vector<float> foamShear{};     // 最終ステップの生成の内訳(診断): 空気の巻き込み |∇U|
		std::vector<float> foamSteep{};     // 同: 水面勾配
		std::vector<float> depth{};        // 静水深(m。固体は 0)
		std::vector<float> elevation{};    // 平均水面の盛り上がり η·g/U²(無次元 = 流速に依らない形。実際の高さ = × 流速² / g)
		std::vector<RiverFlowCell> cells{};
		uint32_t fluidCells{ 0 };
		uint32_t steps{ 0 };
		bool cancelled{ false };
		bool unstable{ false };            // 発散を検出してセルを初期化した回数が多すぎた
		// 診断(端を除く流体セル・平均場): 泡の平均と、生成の各項がしきい値(min)を越えたセルの割合・最大値。
		float meanFoam{ 0.0f };
		float shearActive{ 0.0f };
		float steepActive{ 0.0f };
		float maxShear{ 0.0f };
		float maxSteep{ 0.0f };
		float clampedFraction{ 0.0f };     // 平均区間でフルード数 / 格子音速の上限に当たったセルの割合(1 ステップあたり)

		[[nodiscard]] bool Empty() const noexcept { return fluidCells == 0; }
	};

	/**
	* 帯の座標のテクスチャ(RGBA32F。幅 = across の列・高さ = 中心線の距離の行)。値は被覆 A で乗算済み:
	* R = along × A、G = across × A、B = 泡 × A、A = 流体の被覆(0 = 焼けていない = PS は解析の流れへ戻る)。
	* elevation = 別テクスチャ(R32F・同じ座標)に η·g/U² × A(水面の盛り上がりの形。講演の焼いた Height map)。
	* 座標: u' = u × uScale + 0.5(u = −1..1)、v' = distance × vScale + vBias。
	*/
	struct RiverFlowTexture final
	{
		uint32_t columns{ 0 };
		uint32_t rows{ 0 };
		std::vector<float> texels{};
		std::vector<float> elevation{};
		float uScale{ 0.5f };
		float vScale{ 0.0f };
		float vBias{ 0.0f };

		[[nodiscard]] bool Empty() const noexcept { return texels.empty(); }
	};

	/** 断面列から格子を張る(bed は NaN で確保)。2 断面未満 / 幅 0 は空。 */
	[[nodiscard]] ZNRENDERER_API RiverFlowDomain PlanRiverFlowDomain(Span<const RiverRibbonSample> samples,
		const RiverFlowBakeSettings& settings, float fallbackDepth);

	/** LBM-SWE + 格子泡。cancel が立ったら途中で返す(cancelled = true)。 */
	[[nodiscard]] ZNRENDERER_API RiverFlowField SolveRiverFlow(const RiverFlowDomain& domain, const RiverFlowBakeSettings& settings,
		const std::atomic<bool>* cancel = nullptr);

	/** 場を帯の座標のテクスチャへ写す。 */
	[[nodiscard]] ZNRENDERER_API RiverFlowTexture ResampleRiverFlow(const RiverFlowDomain& domain, const RiverFlowField& field,
		Span<const RiverRibbonSample> samples, const RiverFlowBakeSettings& settings);

	/**
	* 焼きの入力(格子 + 断面列)をファイルへ保存 / 読み込み(診断用。実地形の入力をテストで再現する。
	* `r.River.DumpFlowDomain <path>` で次の焼きの入力が書かれる)。形式は版つきの素のバイナリ。
	*/
	ZNRENDERER_API bool SaveRiverFlowDomain(const char8_t* path, const RiverFlowDomain& domain, Span<const RiverRibbonSample> samples);
	ZNRENDERER_API bool LoadRiverFlowDomain(const char8_t* path, RiverFlowDomain& outDomain, std::vector<RiverRibbonSample>& outSamples);

	/** 場をワールド XZ で双一次サンプル(固体セルは重み 0)。流体が無ければ false。テスト・再標本化用。 */
	[[nodiscard]] ZNRENDERER_API bool SampleRiverFlow(const RiverFlowDomain& domain, const RiverFlowField& field, float x, float z,
		float& outVelocityX, float& outVelocityZ, float& outFoam, float& outCoverage, float* outElevation = nullptr);
}
