#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Color.h>
#include <ZnCore/Containers/Array.h>
#include <cstdint>

namespace zen
{
	struct Matrix44f;
	struct Quaternion;

	/**
	* デバッグ描画 1 本の線分(ワールド空間)。Sphere/Box/Frustum/Arrow はここへ来る前に線分へ分解済み。
	* secondsRemaining==0 は「そのフレーム限り」(one-shot)、>0 は EndFrame で減衰し期限切れで消える。
	*/
	struct DebugLineSegment final
	{
		Vector3f a{};
		Vector3f b{};
		LinearColor color{ 1.0f, 1.0f, 1.0f, 1.0f };
		float secondsRemaining{ 0.0f };
		bool depthTest{ true };
		/**
		* 描画先チャネル(0 = 全ビューで描く)。シーン固有の可視化(コリジョン等)は積む側が
		* SetActiveChannel(シーン識別値)のスコープ内で積み、flush パスが自ビューのチャネルと
		* 照合する — プレビューの線がメインビューへ漏れない(per-world LineBatcher 相当)。
		*/
		uint64_t channel{ 0 };
	};

	/**
	* 即時モードのデバッグ描画キュー(CPU のみ・device 非依存)。**グローバルサービス**。
	*
	* 生産者(gameplay/component・editor・renderer feature)が Draw* で線分/形状を積み、Renderer の
	* flush パス(DebugDrawPass)が <see cref="Segments"/> を読んで 1 本のラインパスで描く。RenderCore に
	* 置くのは、生産者(Engine→RenderCore)も消費者(Renderer→RenderCore)も共通して届く最下層だから。
	*
	* ライフサイクル: 生産者はフレーム中に積む → 各ビューポートの flush が読む(消さない)→ エンジンループが
	* フレーム末に <see cref="EndFrame"/> を 1 回呼び、one-shot を消し timed を減衰させる。単一スレッド前提。
	*/
	class ZNRENDERCORE_API DebugDrawQueue final
	{
	public:
		[[nodiscard]] static DebugDrawQueue& Get() noexcept;

		void Line(const Vector3f& a, const Vector3f& b, const LinearColor& color,
			float duration = 0.0f, bool depthTest = true);

		/** 3 つの大円(XY/YZ/XZ)で球を近似する。 */
		void Sphere(const Vector3f& center, float radius, const LinearColor& color,
			float duration = 0.0f, bool depthTest = true, uint32_t segments = 24);

		/** 中心 + 半径ベクトル(各軸の半分)+ 回転の直方体(12 辺)。 */
		void Box(const Vector3f& center, const Vector3f& halfExtents, const Quaternion& rotation,
			const LinearColor& color, float duration = 0.0f, bool depthTest = true);

		/** invViewProj の 8 隅を逆投影して視錐台を描く(reverse-Z 無限遠 far はクランプ)。 */
		void Frustum(const Matrix44f& invViewProj, const LinearColor& color,
			float duration = 0.0f, bool depthTest = true);

		/** from→to の線 + 先端の矢じり。 */
		void Arrow(const Vector3f& from, const Vector3f& to, const LinearColor& color,
			float duration = 0.0f, bool depthTest = true);

		/**
		* 以降に積む線分のチャネル(0 = 全ビュー)。シーン固有の発行区間で設定し、抜けたら戻すこと
		* (RAII は <see cref="DebugDrawChannelScope"/>)。単一スレッド前提。
		*/
		void SetActiveChannel(const uint64_t channel) noexcept { _activeChannel = channel; }
		[[nodiscard]] uint64_t ActiveChannel() const noexcept { return _activeChannel; }

		/** 全消去。 */
		void Clear() noexcept { _segments.Reset(); }

		/** エンジンフレーム末に 1 回: one-shot を消し、timed を減衰させる(期限切れは削除)。 */
		void EndFrame(float deltaSeconds);

		/** flush(DebugDrawPass)が読む現在の線分群。 */
		[[nodiscard]] const TArray<DebugLineSegment>& Segments() const noexcept { return _segments; }

	private:
		DebugDrawQueue() = default;

		TArray<DebugLineSegment> _segments{};
		uint64_t _activeChannel{ 0 };
	};

	/** アクティブチャネルのスコープ設定(シーン固有の可視化発行区間を囲む)。 */
	class DebugDrawChannelScope final
	{
	public:
		explicit DebugDrawChannelScope(const uint64_t channel) noexcept
			: _previous{ DebugDrawQueue::Get().ActiveChannel() }
		{
			DebugDrawQueue::Get().SetActiveChannel(channel);
		}
		~DebugDrawChannelScope() noexcept { DebugDrawQueue::Get().SetActiveChannel(_previous); }
		DebugDrawChannelScope(const DebugDrawChannelScope&) = delete;
		DebugDrawChannelScope& operator=(const DebugDrawChannelScope&) = delete;

	private:
		uint64_t _previous;
	};

	/** 呼び出し側を短く書くための薄いラッパ(zen::DebugDraw::Line(...) など)。 */
	namespace DebugDraw
	{
		inline void Line(const Vector3f& a, const Vector3f& b, const LinearColor& color,
			float duration = 0.0f, bool depthTest = true)
		{
			DebugDrawQueue::Get().Line(a, b, color, duration, depthTest);
		}
		inline void Sphere(const Vector3f& center, float radius, const LinearColor& color,
			float duration = 0.0f, bool depthTest = true)
		{
			DebugDrawQueue::Get().Sphere(center, radius, color, duration, depthTest);
		}
		inline void Box(const Vector3f& center, const Vector3f& halfExtents, const Quaternion& rotation,
			const LinearColor& color, float duration = 0.0f, bool depthTest = true)
		{
			DebugDrawQueue::Get().Box(center, halfExtents, rotation, color, duration, depthTest);
		}
		inline void Frustum(const Matrix44f& invViewProj, const LinearColor& color,
			float duration = 0.0f, bool depthTest = true)
		{
			DebugDrawQueue::Get().Frustum(invViewProj, color, duration, depthTest);
		}
		inline void Arrow(const Vector3f& from, const Vector3f& to, const LinearColor& color,
			float duration = 0.0f, bool depthTest = true)
		{
			DebugDrawQueue::Get().Arrow(from, to, color, duration, depthTest);
		}
	}
}
