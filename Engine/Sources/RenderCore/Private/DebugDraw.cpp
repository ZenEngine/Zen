#include <ZnRenderCore/DebugDraw.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Quaternion.h>
#include <cmath>
#include <cstring>
#include <utility>

namespace zen
{
	DebugDrawQueue& DebugDrawQueue::Get() noexcept
	{
		static DebugDrawQueue instance{};
		return instance;
	}

	void DebugDrawQueue::Line(const Vector3f& a, const Vector3f& b, const LinearColor& color,
		float duration, bool depthTest)
	{
		_segments.Add(DebugLineSegment{ a, b, color, duration, depthTest, _activeChannel, _activeCategory });
	}

	void DebugDrawQueue::Sphere(const Vector3f& center, float radius, const LinearColor& color,
		float duration, bool depthTest, uint32_t segments)
	{
		if (segments < 4)
		{
			segments = 4;
		}
		// 3 つの大円(XY / YZ / XZ 平面)。各円は segments 本の線分。
		const float step{ 2.0f * Math::Pi / static_cast<float>(segments) };
		for (uint32_t i{ 0 }; i < segments; ++i)
		{
			const float t0{ static_cast<float>(i) * step };
			const float t1{ static_cast<float>(i + 1) * step };
			const float c0{ std::cos(t0) * radius };
			const float s0{ std::sin(t0) * radius };
			const float c1{ std::cos(t1) * radius };
			const float s1{ std::sin(t1) * radius };

			// XY 平面(法線 Z)
			Line(center + Vector3f{ c0, s0, 0.0f }, center + Vector3f{ c1, s1, 0.0f }, color, duration, depthTest);
			// YZ 平面(法線 X)
			Line(center + Vector3f{ 0.0f, c0, s0 }, center + Vector3f{ 0.0f, c1, s1 }, color, duration, depthTest);
			// XZ 平面(法線 Y)
			Line(center + Vector3f{ c0, 0.0f, s0 }, center + Vector3f{ c1, 0.0f, s1 }, color, duration, depthTest);
		}
	}

	void DebugDrawQueue::Box(const Vector3f& center, const Vector3f& halfExtents, const Quaternion& rotation,
		const LinearColor& color, float duration, bool depthTest)
	{
		const float hx{ halfExtents.GetX() };
		const float hy{ halfExtents.GetY() };
		const float hz{ halfExtents.GetZ() };

		// 8 隅(ローカル → 回転 → 平行移動)。ビット: x=1, y=2, z=4。
		Vector3f corners[8];
		for (uint32_t i{ 0 }; i < 8; ++i)
		{
			const Vector3f local{
				(i & 1u) ? hx : -hx,
				(i & 2u) ? hy : -hy,
				(i & 4u) ? hz : -hz };
			corners[i] = center + rotation.RotateVector(local);
		}

		// 12 辺(下面 4・上面 4・柱 4)。隣接は 1 ビットだけ違う隅同士。
		static const uint32_t edges[12][2]{
			{ 0, 1 }, { 1, 3 }, { 3, 2 }, { 2, 0 }, // z-
			{ 4, 5 }, { 5, 7 }, { 7, 6 }, { 6, 4 }, // z+
			{ 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 }, // 柱
		};
		for (const auto& e : edges)
		{
			Line(corners[e[0]], corners[e[1]], color, duration, depthTest);
		}
	}

	void DebugDrawQueue::Frustum(const Matrix44f& invViewProj, const LinearColor& color,
		float duration, bool depthTest)
	{
		float m[16];
		std::memcpy(m, &invViewProj, sizeof(m));

		// clip 空間の点 (x,y,z,1) を world へ(列ベクトル規約: result = M * v)。/w で射影を戻す。
		const auto unproject = [&m](float x, float y, float z) -> Vector3f
		{
			const float rx{ m[0] * x + m[4] * y + m[8] * z + m[12] };
			const float ry{ m[1] * x + m[5] * y + m[9] * z + m[13] };
			const float rz{ m[2] * x + m[6] * y + m[10] * z + m[14] };
			const float rw{ m[3] * x + m[7] * y + m[11] * z + m[15] };
			const float invW{ (rw != 0.0f) ? (1.0f / rw) : 0.0f };
			return Vector3f{ rx * invW, ry * invW, rz * invW };
		};

		// reverse-Z: near=1, far=0(無限遠)。far は小さな値でクランプして有限化する。
		constexpr float kNearZ{ 1.0f };
		constexpr float kFarZ{ 1.0e-4f };
		// 隅: near 面 0..3、far 面 4..7(x,y ∈ {-1,+1})。
		const Vector3f c[8]{
			unproject(-1.0f, -1.0f, kNearZ), unproject(1.0f, -1.0f, kNearZ),
			unproject(1.0f,  1.0f, kNearZ), unproject(-1.0f,  1.0f, kNearZ),
			unproject(-1.0f, -1.0f, kFarZ),  unproject(1.0f, -1.0f, kFarZ),
			unproject(1.0f,  1.0f, kFarZ),  unproject(-1.0f,  1.0f, kFarZ),
		};
		for (uint32_t i{ 0 }; i < 4; ++i)
		{
			const uint32_t next{ (i + 1) % 4 };
			Line(c[i], c[next], color, duration, depthTest);             // near 面
			Line(c[i + 4], c[next + 4], color, duration, depthTest);     // far 面
			Line(c[i], c[i + 4], color, duration, depthTest);            // 稜線
		}
	}

	void DebugDrawQueue::Arrow(const Vector3f& from, const Vector3f& to, const LinearColor& color,
		float duration, bool depthTest)
	{
		Line(from, to, color, duration, depthTest);

		const Vector3f dir{ to - from };
		const float length{ dir.Length() };
		if (length <= 1.0e-5f)
		{
			return;
		}
		const Vector3f forward{ dir * (1.0f / length) };

		// forward に直交する基底を 1 つ選ぶ(forward が Y 近傍なら X を種にする)。
		const Vector3f seed{ (std::abs(forward.GetY()) > 0.99f) ? Vector3f{ 1.0f, 0.0f, 0.0f } : Vector3f{ 0.0f, 1.0f, 0.0f } };
		const Vector3f right{ Vector3f::Cross(forward, seed).NormalizedUnsafe() };
		const Vector3f up{ Vector3f::Cross(right, forward) };

		const float headLength{ length * 0.2f };
		const float headWidth{ headLength * 0.5f };
		const Vector3f base{ to - forward * headLength };
		Line(to, base + right * headWidth, color, duration, depthTest);
		Line(to, base - right * headWidth, color, duration, depthTest);
		Line(to, base + up * headWidth, color, duration, depthTest);
		Line(to, base - up * headWidth, color, duration, depthTest);
	}

	void DebugDrawQueue::PublishFrame(float deltaSeconds)
	{
		// 公開と寿命の前進を 1 か所で行う。one-shot(大多数)は公開と同時に消費されるので、コピーせず
		// 配列ごと入れ替える(swap)= 公開コストは線分数に依らずほぼゼロ。timed だけを減衰させて積みかけ側へ
		// 戻す。公開より後に積まれた線分は積みかけ側に残り、次の公開に載る(描画中/PostRender の発行も失われない)。
		_published.Reset(); // 容量は保持(次の積みかけ側として使い回す)
		std::swap(_segments, _published);
		const int32_t count{ static_cast<int32_t>(_published.Num()) };
		for (int32_t read{ 0 }; read < count; ++read)
		{
			const DebugLineSegment& published{ _published[read] };
			if (published.secondsRemaining <= 0.0f)
			{
				continue; // one-shot: 今回の公開で消費
			}
			DebugLineSegment seg{ published };
			seg.secondsRemaining -= deltaSeconds;
			if (seg.secondsRemaining <= 0.0f)
			{
				continue; // 期限切れ(今回の公開が最後の 1 フレーム)
			}
			_segments.Add(seg); // 順序は問わない描画なので追記でよい
		}
	}
}
