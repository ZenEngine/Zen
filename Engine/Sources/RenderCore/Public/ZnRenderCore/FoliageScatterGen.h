#pragma once
// 植生の決定的な散布(Foliage.md M7)。**CPU 参照実装** = GPU 生成(Passes/FoliageScatterGen.slang)の正本。
// 出力契約は「位置 + ヨー + スケール」の列で、供給元(CPU / GPU / 手置き)に依らず同じ形。
// 決定性: 結果は (seed, ワールド格子セル) のハッシュだけの関数。カメラ・フレーム・呼び出し順・スレッドを混ぜない
// (同じパラメータなら何度呼んでも同じ木が同じ場所 = 局所安定)。RenderCore に置く理由: Engine(結線層の
// 高さサンプラ)と Renderer(GPU 生成・テスト)の両方から同じ格子/ハッシュを参照するため。
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnCore/Math/Vector3.h>

#include <cstdint>
#include <vector>

namespace zen
{
	struct FoliageScatterParams final
	{
		Vector3f center{ 0.0f, 0.0f, 0.0f }; // 散布中心(ワールド)。高さサンプラ無しなら y をそのまま使う
		float radius{ 30.0f };               // 散布半径(m)
		float density{ 2.0f };               // 100 m² あたりの本数
		uint32_t seed{ 1 };
		float minScale{ 0.8f };
		float maxScale{ 1.2f };
		bool randomYaw{ true };
		float slopeLimitDegrees{ 35.0f };    // 地形法線の傾きがこれを超える場所には置かない
		float sinkDepth{ 0.05f };            // 接地の埋め込み(m)。根元の浮きを隠す
		uint32_t maxInstances{ 4096 };       // セル数の上限(格子の一辺を縮めて守る)
		/**
		* カメラ追従の生成円(m。0 = 無し = 散布円全体を静的に生成)。>0 なら格子は generationCenter を中心に
		* この半径で切られ、散布円と生成円の**両方**に入るセルだけを置く(Horizon 型のカメラ近傍生成)。
		*/
		float generationRadius{ 0.0f };
		Vector3f generationCenter{ 0.0f, 0.0f, 0.0f };
	};

	/** 密度の問い合わせ(0..1 = 採用確率)。無ければ 1。 */
	class IDensitySampler
	{
	public:
		virtual ~IDensitySampler() = default;
		[[nodiscard]] virtual float Density(float x, float z) const = 0;
	};

	struct FoliageScatterInstance final
	{
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		float yawRadians{ 0.0f };
		float scale{ 1.0f };
	};

	/** 高さ場の問い合わせ(地形。無ければ平面)。 */
	class ZNRENDERCORE_API ITerrainHeightSampler
	{
	public:
		virtual ~ITerrainHeightSampler() = default;
		/** (x,z) の高さと法線。範囲外・穴は false。 */
		[[nodiscard]] virtual bool Sample(float x, float z, float& outY, Vector3f& outNormal) const = 0;
	};

	/**
	* 散布のセル格子(CPU/GPU 共通)。1 セル = 1 候補 = GPU では 1 スロット。セル index = (cz - firstCellZ) *
	* cellsPerSide + (cx - firstCellX)。セル座標はワールド格子(中心に依らない)= 中心を少し動かしても同じセルの木は
	* 同じ場所に残る(局所安定)。
	*/
	struct FoliageScatterGrid final
	{
		float cellSize{ 1.0f };      // sqrt(100 / density)
		uint32_t cellsPerSide{ 0 };  // 奇数(中心セルを含む)。maxInstances で縮む
		int32_t firstCellX{ 0 };
		int32_t firstCellZ{ 0 };
		[[nodiscard]] uint32_t CellCount() const noexcept { return cellsPerSide * cellsPerSide; }
	};
	[[nodiscard]] ZNRENDERCORE_API FoliageScatterGrid ComputeFoliageScatterGrid(const FoliageScatterParams& params) noexcept;

	/** (seed, セル, salt) → 32bit。決定性の唯一の源(シェーダ HashCell と同一)。 */
	[[nodiscard]] ZNRENDERCORE_API uint32_t FoliageHashCell(uint32_t seed, int32_t cx, int32_t cz, uint32_t salt) noexcept;
	/** ハッシュ → [0,1)(上位 24bit。シェーダ Unit と同一)。 */
	[[nodiscard]] ZNRENDERCORE_API float FoliageHashUnit(uint32_t h) noexcept;

	/**
	* 散布を生成する(決定的)。sampler が非 null なら高さ・法線を地形から取り、傾斜制限を適用する。
	* out の並びはセル index 順(棄却セルは出さない)。outCellIndices(非 null)には各要素のセル index を入れる
	* (GPU 生成との突き合わせ用)。
	*/
	ZNRENDERCORE_API void GenerateFoliageScatter(const FoliageScatterParams& params, const ITerrainHeightSampler* sampler,
		std::vector<FoliageScatterInstance>& out, std::vector<uint32_t>* outCellIndices = nullptr,
		const IDensitySampler* density = nullptr);
}
