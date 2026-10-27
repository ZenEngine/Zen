#pragma once
#include <ZnEngine/Entity/World.h>
#include <ZnRenderCore/DebugDraw.h>

namespace zen
{
	/**
	* World を最初に受けるデバッグ描画(線・球・箱・視錐台・矢印)。線はその World の描画シーンのキュー
	* (World::DebugDrawSink = WorldRenderAttachment が付けた RenderScene のキュー)へ積まれ、そのシーンを描くビューにだけ出る。
	* = ゲーム / PIE / 編集 / プレビュー / サムネイルの World は互いに混ざらない。描画の添付が無い World では何もしない。
	* duration 秒(0 = そのフレーム限り)。呼び出しはゲームスレッド(DebugDrawQueue の契約)。
	*/
	namespace DebugDraw
	{
		inline void Line(const World& world, const Vector3f& a, const Vector3f& b, const LinearColor& color,
			const float duration = 0.0f, const bool depthTest = true)
		{
			if (DebugDrawQueue* const queue{ world.DebugDrawSink() })
			{
				queue->Line(a, b, color, duration, depthTest);
			}
		}

		inline void Sphere(const World& world, const Vector3f& center, const float radius, const LinearColor& color,
			const float duration = 0.0f, const bool depthTest = true)
		{
			if (DebugDrawQueue* const queue{ world.DebugDrawSink() })
			{
				queue->Sphere(center, radius, color, duration, depthTest);
			}
		}

		inline void Box(const World& world, const Vector3f& center, const Vector3f& halfExtents, const Quaternion& rotation,
			const LinearColor& color, const float duration = 0.0f, const bool depthTest = true)
		{
			if (DebugDrawQueue* const queue{ world.DebugDrawSink() })
			{
				queue->Box(center, halfExtents, rotation, color, duration, depthTest);
			}
		}

		inline void Frustum(const World& world, const Matrix44f& invViewProj, const LinearColor& color,
			const float duration = 0.0f, const bool depthTest = true)
		{
			if (DebugDrawQueue* const queue{ world.DebugDrawSink() })
			{
				queue->Frustum(invViewProj, color, duration, depthTest);
			}
		}

		inline void Arrow(const World& world, const Vector3f& from, const Vector3f& to, const LinearColor& color,
			const float duration = 0.0f, const bool depthTest = true)
		{
			if (DebugDrawQueue* const queue{ world.DebugDrawSink() })
			{
				queue->Arrow(from, to, color, duration, depthTest);
			}
		}
	}
}
