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
		* 用途分類(Default = 分類なし = ショーフラグで消えない)。コリジョン等の配置ギズモは積む側が
		* SetActiveCategory のスコープ内で積み、flush パスがビューのショーフラグと照合する
		* — 「このビューポートだけコリジョンを消す」が成立する。
		*/
		DebugDrawCategory category{ DebugDrawCategory::Default };
	};

	/**
	* 即時モードのデバッグ描画キュー(CPU のみ・device 非依存)。**RenderScene が 1 つずつ持つ**(グローバルではない)。
	* どのビューに出るかはキューの持ち主で決まる = そのシーンを描くビューだけに出る(プレビュー・サムネイル・
	* PIE・ゲームのシーンは互いに混ざらない)。World から積むときは Engine の `DebugDraw::Line(World&, …)`
	* (ZnEngine/Debug/WorldDebugDraw.h)を使う(World は自分の描画シーンのキューを参照する)。
	*
	* RenderCore に置くのは、持ち主(Renderer の RenderScene)も生産者(Engine 以上)も共通して届く最下層だから。
	*
	* ライフサイクル: 生産者はフレーム中に積む → 同期点で RenderSystem が全シーンの <see cref="PublishFrame"/> を 1 回ずつ呼ぶ
	* (公開 + one-shot 消去 + timed 減衰)→ そのシーンを描くビューの flush が公開済み配列を読む(消さない)。
	* 生産者 API と PublishFrame はゲームスレッド専用、公開済み配列は次の PublishFrame まで不変。
	*/
	class ZNRENDERCORE_API DebugDrawQueue final
	{
	public:
		DebugDrawQueue() = default;
		DebugDrawQueue(const DebugDrawQueue&) = delete;
		DebugDrawQueue& operator=(const DebugDrawQueue&) = delete;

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
		* (公開した one-shot は積みかけ側から消え、timed は減衰して積みかけ側へ戻る)。同期点(今フレームの生産者の
		* 発行より後・描画発行より前)で 1 回呼ぶ(RenderSystem::PublishDebugDraw が全シーンぶん回す)。描画は公開済みの
		* 配列だけを読むので、描画中に生産者が積んでも(sim と描画を重ねても)描いている配列は動かない。
		* 公開より後に積まれた線分は次の公開に載る(失われない・1 フレーム遅れる)。
		*/
		void PublishFrame(float deltaSeconds);

		/** flush(DebugDrawPass)が読む公開済みの線分群。 */
		[[nodiscard]] const TArray<DebugLineSegment>& PublishedSegments() const noexcept { return _published; }

	private:
		TArray<DebugLineSegment> _segments{};
		TArray<DebugLineSegment> _published{}; // PublishFrame の公開先(描画側が読む。_segments と入れ替えて使い回す)
		DebugDrawCategory _activeCategory{ DebugDrawCategory::Default };
	};

	/** アクティブ分類のスコープ設定(ショーフラグで切りたい可視化の発行区間を囲む)。queue=nullptr は何もしない。 */
	class DebugDrawCategoryScope final
	{
	public:
		DebugDrawCategoryScope(DebugDrawQueue* const queue, const DebugDrawCategory category) noexcept
			: _queue{ queue }
			, _previous{ queue != nullptr ? queue->ActiveCategory() : DebugDrawCategory::Default }
		{
			if (_queue != nullptr)
			{
				_queue->SetActiveCategory(category);
			}
		}
		~DebugDrawCategoryScope() noexcept
		{
			if (_queue != nullptr)
			{
				_queue->SetActiveCategory(_previous);
			}
		}
		DebugDrawCategoryScope(const DebugDrawCategoryScope&) = delete;
		DebugDrawCategoryScope& operator=(const DebugDrawCategoryScope&) = delete;

	private:
		DebugDrawQueue* _queue;
		DebugDrawCategory _previous;
	};
}
