#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphDebugSnapshot.h>

namespace zen
{
	/**
	* RenderGraph の実機 introspection ウィンドウ(コンソール `rendergraph.debug` でトグル)。
	* パス一覧(**culled の可視化** = 「宣言したのに実行されないパス」を目で見つける)・リソース一覧・
	* トランジェントヒープレイアウト(横=ヒープオフセット/縦=パス寿命。エイリアスの重なりが図で分かる)を
	* 表示する。データは前フレームの Compile 結果のスナップショット(ImGui はグラフ構築より前に走るため、
	* 同フレームのグラフは参照できない)。
	*/
	class RenderGraphDebugWindow final
	{
	public:
		void Draw(bool* pOpen);

		/** UiRenderer が Compile 直後に充填する(ウィンドウ表示中のみ)。 */
		[[nodiscard]] RenderGraphDebugSnapshot& Snapshot() noexcept { return _snapshot; }

	private:
		void DrawPassesTab();
		void DrawResourcesTab();
		void DrawHeapsTab();

		RenderGraphDebugSnapshot _snapshot{};
		char _passFilter[128]{};
		char _resourceFilter[128]{};
		bool _culledOnly{ false };
		int _selectedPass{ -1 };
	};
}
