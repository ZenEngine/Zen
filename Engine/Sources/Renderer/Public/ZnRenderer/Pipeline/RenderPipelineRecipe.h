#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/Pipeline/RenderPipelineDesc.h>
#include <ZnCore/Misc/StringId.h>
#include <vector>

namespace zen
{
	/** ノード要求のパラメータ(名前 → 値。ノードが生成時に BuildContext.request から読む)。 */
	struct RenderPipelineNodeParam final
	{
		StringId name{};
		float value{ 0.0f };
	};

	/**
	* **ノード要求**(Recipe の 1 行。O3DE の Pass Request に相当)。
	*  - typeId     : 登録簿の id(どの実装を作るか)
	*  - instanceId : このパイプライン内での名前(Recipe の Disable/InsertAfter や FindNode(id)、After/Before が参照する)。
	*                 既定 = typeId。同じ型を 2 回積むときは instanceId を分ける。
	*  - params     : 実装への構成値(任意)。
	*/
	struct ZNRENDERER_API RenderPipelineNodeRequest final
	{
		StringId instanceId{};
		StringId typeId{};
		std::vector<RenderPipelineNodeParam> params{};

		[[nodiscard]] const RenderPipelineNodeParam* FindParam(StringId name) const noexcept;
		[[nodiscard]] float ParamOr(StringId name, float fallback) const noexcept;
	};

	/**
	* **採用構成**(どのノードをこのパイプラインに積むか。O3DE の Pass Request 列に相当)。
	* 登録簿(RenderPipelineNodeRegistry)が「作れるノード」、Recipe が「使うノード」。
	* 順序は compile が依存宣言から導出するので、ここでの並びは同順位のタイブレークにしか使われない。
	*
	* 使い方:
	*   RenderPipelineRecipe recipe{ DefaultRenderPipelineRecipe(settings) };
	*   recipe.Disable(u8"Ssr");
	*   recipe.Replace(u8"Tonemap", u8"Game.FilmTonemap"); // FilmTonemap は FinalColor を Produces すること
	*   recipe.InsertAfter(u8"Sky", u8"Game.FogOfWar");
	*   recipe.Add(u8"Game.Blur", u8"Blur.Near").Add(u8"Game.Blur", u8"Blur.Far"); // 同型 2 インスタンス
	* 最初は C++ で十分。必要になったら同じモデルをアセット化する(契約は変えない)。
	*/
	class ZNRENDERER_API RenderPipelineRecipe final
	{
	public:
		/** 末尾へ追加(instanceId = typeId。既にあれば no-op)。 */
		RenderPipelineRecipe& Add(const char8_t* typeId);
		/** 末尾へ追加(明示 instanceId。既にあれば no-op)。 */
		RenderPipelineRecipe& Add(const char8_t* typeId, const char8_t* instanceId);
		/** 要求をそのまま追加(同じ instanceId があれば no-op)。 */
		RenderPipelineRecipe& Add(RenderPipelineNodeRequest request);
		/** 外す(instanceId。無ければ no-op)。 */
		RenderPipelineRecipe& Disable(const char8_t* instanceId);
		/** 同じ位置で別の型に差し替える(instanceId は newTypeId。oldInstanceId が無ければ末尾へ追加)。 */
		RenderPipelineRecipe& Replace(const char8_t* oldInstanceId, const char8_t* newTypeId);
		/** anchor の直後へ挿す(anchor が無ければ末尾)。 */
		RenderPipelineRecipe& InsertAfter(const char8_t* anchorInstanceId, const char8_t* typeId);
		/** anchor の直前へ挿す(anchor が無ければ先頭)。 */
		RenderPipelineRecipe& InsertBefore(const char8_t* anchorInstanceId, const char8_t* typeId);
		/** instanceId の要求へパラメータを設定する(無ければ no-op)。 */
		RenderPipelineRecipe& SetParam(const char8_t* instanceId, const char8_t* name, float value);

		[[nodiscard]] bool Contains(StringId instanceId) const noexcept;
		[[nodiscard]] const RenderPipelineNodeRequest* Find(StringId instanceId) const noexcept;
		[[nodiscard]] const std::vector<RenderPipelineNodeRequest>& Nodes() const noexcept { return _nodes; }

	private:
		std::vector<RenderPipelineNodeRequest> _nodes{};
	};

	/**
	* エンジン標準の Deferred 構成(settings で不要なノードを外した状態)。
	*  - editorOverlays=false → Picking / EditorHud を外す(SceneOverlay のグリッド/アイコンは settings を読んで持たない)
	*  - enableSsr=false → Ssr(SSS は独立。旧構成の抱き合わせは廃止)
	*/
	[[nodiscard]] ZNRENDERER_API RenderPipelineRecipe DefaultRenderPipelineRecipe(const RenderPipelineDesc& settings = {});
}
