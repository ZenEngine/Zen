#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>

namespace zen
{
	class ResStaticMesh;
	struct WorldTransform;

	/**
	* StaticMesh 内包コリジョンのワイヤ描画(DebugDraw キューへ積む)。
	* cooked 凸包があればハルの三角形エッジ、無ければ complex(トライメッシュ)のエッジを描く
	* (三角形が多すぎるメッシュは bounds ボックスへフォールバック)。
	* コンポーネント可視化(viz.MeshCollision)とメッシュプレビュー(preview.collision)の共通実装。
	*/
	ZNENGINE_API void DrawStaticMeshCollision(DebugDrawQueue& draw, const ResStaticMesh& mesh, const WorldTransform& transform,
		const LinearColor& hullColor, const LinearColor& trimeshColor);

	/**
	* 生の凸包群(カウント形式)のワイヤ描画。cooked を経ない未保存データの表示用
	* (エディタの Generate 直後プレビュー等。レイアウトは生成 API= ハル順連結の
	* float3 点列 + ハルごとの点数/インデックス数、index はハルローカル)。
	* index が無いハルは AABB ボックスで代替(cooked 経路と同じ fail-soft)。
	*/
	ZNENGINE_API void DrawCollisionHullWires(DebugDrawQueue& draw, Span<const float> pointsXyz,
		Span<const uint32_t> hullPointCounts, Span<const uint32_t> indices,
		Span<const uint32_t> hullIndexCounts, const WorldTransform& transform,
		const LinearColor& color);
}
