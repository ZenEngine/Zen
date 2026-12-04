#pragma once
#include <ZnRenderer/Pipeline/LdrOutput.h>
#include <ZnRenderCore/DebugDraw.h> // DebugLineSegment
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/**
	* RenderScene の DebugDrawQueue(RenderCore)が積んだ線分を LineList で 1 パス描くフラッシュ。頂点はフレームリングの
	* transient バッファへ毎フレーム詰め、raw SRV から SV_VertexID で pull する(DebugPrimitives.slang)。
	* tonemap 後の LDR へ合成し、深度テスト有り/無しを 2 draw に分けて出す(有り=シーン深度で隠れる)。
	* CVar は持たない(キューが空なら何も描かない=それ自体がトグル)。
	*/
	class DebugDrawPass final
	{
	public:
		DebugDrawPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~DebugDrawPass();

		DebugDrawPass(const DebugDrawPass&) = delete;
		DebugDrawPass& operator=(const DebugDrawPass&) = delete;

		/**
		* このビューに描く線分(segments = view.GetDebugLines()。その view のシーンの公開済みの線分)を graph へ積み、合成後の
		* LDR カラー(入力と同じハンドル)を返す。空なら ldrColor をそのまま返す(パスを積まない)。sceneDepth は reverse-Z 深度(SRV)。
		* 他のシーンの線分はここへ来ない(線分はシーンごとに公開される)。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle ldrColor,
			RGTextureHandle sceneDepth, RenderView& view, Span<const DebugLineSegment> segments);

	private:
		rhi::Device& _device;
		LdrPipelines _pipeline{}; // 描く先(FinalColor)の形式で選ぶ
	};
}
