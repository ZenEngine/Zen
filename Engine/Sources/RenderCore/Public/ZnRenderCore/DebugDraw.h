#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Color.h>
#include <ZnCore/Containers/Array.h>
#include <ZnRenderCore/DebugDrawCategory.h>
#include <cstdint>

namespace zen
{
	struct Matrix44f;
	struct Quaternion;

	/**
	* デバッグ描画 1 本の線分(ワールド空間)。Sphere/Box/Frustum/Arrow はここへ来る前に線分へ分解済み。
	* secondsRemaining==0 は「そのフレーム限り」(one-shot)、>0 は PublishFrame で減衰し期限切れで消える。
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
		/**
		* 用途分類(Default = 分類なし = ショーフラグで消えない)。コリジョン等の配置ギズモは積む側が
		* SetActiveCategory のスコープ内で積み、flush パスがビューのショーフラグと照合する
		* — 「このビューポートだけコリジョンを消す」が成立する。
		*/
		DebugDrawCategory category{ DebugDrawCategory::Default };
	};

	/**
	* 即時モードのデバッグ描画キュー(CPU のみ・device 非依存)。**グローバルサービス**。
	*
	* 生産者(gameplay/component・editor・renderer feature)が Draw* で線分/形状を積み、Renderer の
	* flush パス(DebugDrawPass)が <see cref="Segments"/> を読んで 1 本のラインパスで描く。RenderCore に
	* 置くのは、生産者(Engine→RenderCore)も消費者(Renderer→RenderCore)も共通して届く最下層だから。
	*
	* ライフサイクル: 生産者はフレーム中に積む → エンジンループが同期点で <see cref="PublishFrame"/> を 1 回呼ぶ
	* (公開 + one-shot 消去 + timed 減衰)→ 各ビューポートの flush が公開済み配列を読む(消さない)。
	* 生産者 API と PublishFrame はゲームスレッド専用、公開済み配列は次の PublishFrame まで不変。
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

		/**
		* 以降に積む線分の用途分類(Default = 分類なし)。ビューのショーフラグで切りたい発行区間を
		* 囲む(RAII は <see cref="DebugDrawCategoryScope"/>)。単一スレッド前提。
		*/
		void SetActiveCategory(const DebugDrawCategory category) noexcept { _activeCategory = category; }
		[[nodiscard]] DebugDrawCategory ActiveCategory() const noexcept { return _activeCategory; }

		/** 全消去(積みかけ + 公開済み。ゲームスレッドから・描画中でないこと)。 */
		void Clear() noexcept
		{
			_segments.Reset();
			_published.Reset();
		}

		/** 生産者側の現在の線分群(積みかけ。診断/テスト用 — 描画は <see cref="PublishedSegments"/> を読む)。 */
		[[nodiscard]] const TArray<DebugLineSegment>& Segments() const noexcept { return _segments; }

		/**
		* 今の線分群を**描画入力として公開**し(配列ごと入れ替え = コピーなし)、寿命を 1 フレーム進める
		* (公開した one-shot は積みかけ側から消え、timed は減衰して積みかけ側へ戻る = 旧 EndFrame)。フレーム駆動側が同期点(今フレームの生産者の発行より後・描画発行より前)で
		* 1 回呼ぶ。描画は公開済みの配列だけを読むので、描画中に生産者が積んでも(sim と描画を重ねても)
		* 描いている配列は動かない。公開より後に積まれた線分は次の公開に載る(失われない・1 フレーム遅れる)。
		*/
		void PublishFrame(float deltaSeconds);

		/** flush(DebugDrawPass)が読む公開済みの線分群。 */
		[[nodiscard]] const TArray<DebugLineSegment>& PublishedSegments() const noexcept { return _published; }

	private:
		DebugDrawQueue() = default;

		TArray<DebugLineSegment> _segments{};
		TArray<DebugLineSegment> _published{}; // PublishFrame の公開先(描画側が読む。_segments と入れ替えて使い回す)
		uint64_t _activeChannel{ 0 };
		DebugDrawCategory _activeCategory{ DebugDrawCategory::Default };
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

	/** アクティブ分類のスコープ設定(ショーフラグで切りたい可視化の発行区間を囲む)。 */
	class DebugDrawCategoryScope final
	{
	public:
		explicit DebugDrawCategoryScope(const DebugDrawCategory category) noexcept
			: _previous{ DebugDrawQueue::Get().ActiveCategory() }
		{
			DebugDrawQueue::Get().SetActiveCategory(category);
		}
		~DebugDrawCategoryScope() noexcept { DebugDrawQueue::Get().SetActiveCategory(_previous); }
		DebugDrawCategoryScope(const DebugDrawCategoryScope&) = delete;
		DebugDrawCategoryScope& operator=(const DebugDrawCategoryScope&) = delete;

	private:
		DebugDrawCategory _previous;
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
