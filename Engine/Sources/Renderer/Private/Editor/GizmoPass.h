#pragma once
#include <ZnRenderer/Pipeline/LdrOutput.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/**
	* TransformGizmo(RenderCore)のフラッシュ。view 確定後に gizmo.Update(ホバー/ドラッグ解決)を駆動し、
	* ハンドル群(矢印×3・平面×3・中心ディスク・ドラッグ中のガイド線)を CPU テッセレート →
	* フレームリングの transient バッファ → 1 draw(GizmoHandles.slang)で tonemap 後の LDR へ常に手前で合成する。
	* 非表示なら何もしない(表示制御は TransformGizmo::SetVisible = 選択結合層が SetVisible/SetPosition を駆動)。
	*/
	class GizmoPass final
	{
	public:
		GizmoPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~GizmoPass();

		GizmoPass(const GizmoPass&) = delete;
		GizmoPass& operator=(const GizmoPass&) = delete;

		/** gizmo を更新して描画パスを積み、合成後の LDR カラー(入力と同じハンドル)を返す。 */
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle ldrColor, RenderView& view);

	private:
		rhi::Device& _device;
		LdrPipelines _pipeline{}; // 描く先(FinalColor)の形式で選ぶ
	};
}
