#pragma once
#include <ZnGroomCook/GroomCook.h>
#include <ZnCore/Strings/String.h>
#include <cstdint>

// Alembic(.abc。Ogawa)の曲線をグルームのソースへ読む(Docs/Design/StrandHair.md §2.3)。
// DCC(Houdini / Maya XGen・Ornatrix / Blender)が書き出すグルームの交換形式。
namespace zen
{
	struct GroomAlembicImportSettings final
	{
		/** Alembic の 1 単位 = 何 m か(Houdini / Blender = 1、Maya の既定 = 0.01)。位置と幅の両方に掛かる。 */
		float unitScale{ 1.0f };
		/** 幅(widths)の無い曲線の半径(m)。 */
		float defaultRadius{ 0.00004f };
		/** 読む時刻(秒)。アニメーションのある資産の静止形を選ぶ。 */
		double sampleTime{ 0.0 };
	};

	struct GroomAlembicImportResult final
	{
		bool ok{ false };
		String error{};            // ok == false の理由(開けない・曲線が 1 本も無い・Alembic の例外の文)
		GroomSource source{};      // 読んだ曲線(ワールド = 親の変換を掛けた位置。根 → 先の順は資産のまま)
		uint32_t curveObjects{ 0 };    // 読んだ ICurves の数
		uint32_t skippedStrands{ 0 };  // 点が 2 未満などで捨てた曲線の数
		uint32_t cubicCurveObjects{ 0 }; // 3 次(B スプライン等)の曲線。制御点を折れ線として読んだ(既知の近似)
		bool hasWidths{ false };       // どれかの曲線が幅を持っていた
		bool hasGroupIds{ false };     // groom_group_id(曲線ごとの整数)があった
		bool hasRootUvs{ false };      // groom_root_uv(曲線ごとの 2 次元)があった
	};

	/**
	* .abc を開き、全ての ICurves を(親の Xform を掛けて)1 つの GroomSource に集める。
	* 幅(widths。直径)は頂点・曲線・定数のどのスコープでもよい。属性の規約(groom_group_id / groom_root_uv)は任意。
	* path は UTF-8(日本語のパスも開ける: ストリームで渡す)。例外は外へ出さない(error に入れて ok = false)。
	*/
	[[nodiscard]] GroomAlembicImportResult ImportGroomAlembic(StringView path, const GroomAlembicImportSettings& settings);
}
