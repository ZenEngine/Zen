#pragma once
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/RhiFwd.h>

namespace zen
{
	class RenderGraph;
	class RenderView;

	/**
	* エディタ開発アイコンの LDR 合成パス(editorOverlays パイプラインのみ)。EditorIcon リスト
	* (EditorIconFeature が奥→手前の sortKey 付きで提出・PSO は packet が運ぶ)を、tonemap 後の
	* LDR へ合成する。深度は PS の手動 reverse-Z テスト(DebugDrawPass と同じ規約)なので、
	* パスはシーン深度を SRV で読むだけ = パス定数(b2)に SRV index を 1 回だけ供給する。
	* ON/OFF の真実は per-view 設定(RenderViewSettings.showEditorIcons)で、mask 構築側がゲートする
	* (OFF = リスト未収集 = 空 span でパス自体を積まない)。
	*/
	class EditorIconPass final
	{
	public:
		explicit EditorIconPass(rhi::Device& device);
		~EditorIconPass();

		EditorIconPass(const EditorIconPass&) = delete;
		EditorIconPass& operator=(const EditorIconPass&) = delete;

		/**
		* アイコン合成を graph へ積み、合成後の LDR ハンドルを返す。`packets` は EditorIcon リスト
		* (graph フレームメモリ上)。空なら何もしない(ldrColor をそのまま返す)。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle ldrColor,
			RGTextureHandle sceneDepth, RenderView& view, Span<const DrawPacket> packets);

	private:
		rhi::Device& _device;
	};
}
