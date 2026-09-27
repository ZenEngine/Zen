#pragma once
#include <ZnCore/CoreApi.h>
#include <ZnCore/CoreTypes.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Containers/StringView.h>
#include <ZnCore/Math/Hash.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>
#include <algorithm>
#include <utility>

/*
* シード付き乱数ストリーム(Docs/Design/Random.md)。アルゴリズムは PCG32(XSH RR・状態 64bit・ストリーム選択 64bit)。
* - 値型。所有者が 1 つ。スレッド安全ではない。並列は Derive(index) で仕事ごとに分ける。
* - グローバルな生成器は無い。再現しなくてよい用途だけ Random::Entropy32/64()。
* - 同じ (seed, stream) → C# ZnRandom と同じ列(NextU32 / NextU64 / NextInt / NextFloat / NextDouble / Derive / Advance は
*   言語・プラットフォームを跨いでビット一致。sin/cos を含む導出値は同一ビルド内のみ)。
* - 導出関数が引く回数と順序は契約(変えると golden が変わる)。
*/
namespace zen
{
	struct RandomStream final
	{
		struct State final
		{
			uint64_t state{ 0 };
			uint64_t increment{ 1 };
			uint64_t seed{ 0 };
			uint64_t draws{ 0 };
		};

		/** 既定 = seed 0 / stream 0 の固定列(エディタ・未初期化でも決定的)。 */
		constexpr RandomStream() noexcept
			: RandomStream{ 0, 0 }
		{
		}

		/** PCG32 標準の seeding: inc = stream*2+1、state = 0 → step → +seed → step。 */
		constexpr RandomStream(uint64_t seed, uint64_t stream = 0) noexcept
			: _state{ 0 }
			, _increment{ (stream << 1) | 1ull }
			, _seed{ seed }
			, _draws{ 0 }
		{
			Step();
			_state += seed;
			Step();
			_draws = 0;
		}

		[[nodiscard]] static constexpr RandomStream FromSeed(uint64_t seed, uint64_t stream = 0) noexcept { return RandomStream{ seed, stream }; }

		/** OS エントロピーで種を作る。再現不要な用途だけ(ゲームプレイ・cook では使わない)。 */
		[[nodiscard]] ZNCORE_API static RandomStream FromEntropy() noexcept;

		/**
		* 名前付きの派生ストリーム。同じ親(seed, stream)・同じ名前なら同じ列(親の引いた回数に依存しない)。
		* 親の seed と stream の両方を混ぜるので、seed が違えば同名の子も違う列になる(Random.md §5-2)。
		*/
		[[nodiscard]] constexpr RandomStream Derive(const Utf8StringView name) const noexcept
		{
			return DeriveKey(Hash::Fnv1a64(name));
		}

		/** 安定な整数 id(永続 EntityId・コンポーネント key・仕事 index)からの派生。 */
		[[nodiscard]] constexpr RandomStream Derive(uint64_t key) const noexcept
		{
			return DeriveKey(Hash::Mix64(key ^ kIntKeySalt));
		}

		/** [0, 2^32) の一様乱数。 */
		constexpr uint32_t NextU32() noexcept
		{
			const uint64_t old{ _state };
			Step();
			const uint32_t xorShifted{ static_cast<uint32_t>(((old >> 18u) ^ old) >> 27u) };
			const uint32_t rot{ static_cast<uint32_t>(old >> 59u) };
			return (xorShifted >> rot) | (xorShifted << ((0u - rot) & 31u));
		}

		/** [0, 2^64)。上位 32bit を先に引く。 */
		constexpr uint64_t NextU64() noexcept
		{
			const uint64_t hi{ NextU32() };
			const uint64_t lo{ NextU32() };
			return (hi << 32) | lo;
		}

		/** [0, bound) の一様整数(偏りなし。Lemire の乗算+閾値法)。bound == 0 なら 0(引かない)。 */
		constexpr uint32_t NextU32(uint32_t bound) noexcept
		{
			if (bound == 0)
			{
				return 0;
			}
			uint32_t r{ NextU32() };
			uint64_t m{ static_cast<uint64_t>(r) * bound };
			uint32_t low{ static_cast<uint32_t>(m) };
			if (low < bound)
			{
				const uint32_t threshold{ (0u - bound) % bound };
				while (low < threshold)
				{
					r = NextU32();
					m = static_cast<uint64_t>(r) * bound;
					low = static_cast<uint32_t>(m);
				}
			}
			return static_cast<uint32_t>(m >> 32);
		}

		/** [0, maxExclusive) の一様整数。maxExclusive <= 0 なら 0(引かない)。 */
		constexpr int32_t NextInt(int32_t maxExclusive) noexcept
		{
			return maxExclusive <= 0 ? 0 : static_cast<int32_t>(NextU32(static_cast<uint32_t>(maxExclusive)));
		}

		/** [minInclusive, maxExclusive) の一様整数。空区間なら minInclusive(引かない)。 */
		constexpr int32_t NextInt(int32_t minInclusive, int32_t maxExclusive) noexcept
		{
			const int64_t range{ static_cast<int64_t>(maxExclusive) - static_cast<int64_t>(minInclusive) };
			if (range <= 0)
			{
				return minInclusive;
			}
			return static_cast<int32_t>(static_cast<int64_t>(minInclusive) + NextU32(static_cast<uint32_t>(range)));
		}

		/** [0, 1) の一様 float(24bit)。 */
		constexpr float NextFloat() noexcept
		{
			return static_cast<float>(NextU32() >> 8) * (1.0f / 16777216.0f);
		}

		/** [min, max) の一様 float。 */
		constexpr float NextFloat(float min, float max) noexcept
		{
			return min + (max - min) * NextFloat();
		}

		/** [0, 1) の一様 double(53bit・2 回引く)。 */
		constexpr double NextDouble() noexcept
		{
			const uint64_t hi{ NextU32() };
			const uint64_t lo{ NextU32() };
			return static_cast<double>(((hi << 21) ^ lo) & ((1ull << 53) - 1)) * (1.0 / 9007199254740992.0);
		}

		/** 確率 probability で true(1 回引く)。 */
		constexpr bool NextBool(float probability = 0.5f) noexcept
		{
			return NextFloat() < probability;
		}

		/** 単位円内の一様な点(棄却法)。 */
		constexpr Vector2f NextInsideUnitCircle() noexcept
		{
			while (true)
			{
				const float x{ NextFloat(-1.0f, 1.0f) };
				const float y{ NextFloat(-1.0f, 1.0f) };
				if (x * x + y * y <= 1.0f)
				{
					return Vector2f{ x, y };
				}
			}
		}

		/** 単位球内の一様な点(棄却法)。 */
		Vector3f NextInsideUnitSphere() noexcept
		{
			while (true)
			{
				const float x{ NextFloat(-1.0f, 1.0f) };
				const float y{ NextFloat(-1.0f, 1.0f) };
				const float z{ NextFloat(-1.0f, 1.0f) };
				if (x * x + y * y + z * z <= 1.0f)
				{
					return Vector3f{ x, y, z };
				}
			}
		}

		/** 単位球面上の一様な方向(z 一様 → 方位角。2 回引く)。 */
		Vector3f NextUnitVector() noexcept
		{
			const float z{ NextFloat(-1.0f, 1.0f) };
			const float a{ NextFloat(0.0f, Math::TwoPi) };
			const float r{ Math::Sqrt(std::max(0.0f, 1.0f - z * z)) };
			const auto [s, c] { Math::SinCos(a) };
			return Vector3f{ r * c, r * s, z };
		}

		/** axis(正規化済み)を中心に半頂角 halfAngleRad の円錐内で一様な方向(2 回引く)。 */
		Vector3f NextCone(const Vector3f& axis, float halfAngleRad) noexcept
		{
			const float cosTheta{ 1.0f - NextFloat() * (1.0f - Math::Cos(halfAngleRad)) };
			const float phi{ NextFloat(0.0f, Math::TwoPi) };
			const float sinTheta{ Math::Sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta)) };
			const auto [s, c] { Math::SinCos(phi) };
			const Vector3f helper{ Math::Abs(axis.GetX()) < 0.9f ? Vector3f{ 1.0f, 0.0f, 0.0f } : Vector3f{ 0.0f, 1.0f, 0.0f } };
			const Vector3f t{ Vector3f::Cross(axis, helper).NormalizedUnsafe() };
			const Vector3f b{ Vector3f::Cross(axis, t) };
			return t * (sinTheta * c) + b * (sinTheta * s) + axis * cosTheta;
		}

		/** 一様な回転(Shoemake。3 回引く)。 */
		Quaternion NextRotation() noexcept
		{
			const float u1{ NextFloat() };
			const float u2{ NextFloat() };
			const float u3{ NextFloat() };
			const float a{ Math::Sqrt(1.0f - u1) };
			const float b{ Math::Sqrt(u1) };
			const auto [s2, c2] { Math::SinCos(Math::TwoPi * u2) };
			const auto [s3, c3] { Math::SinCos(Math::TwoPi * u3) };
			return Quaternion{ a * s2, a * c2, b * s3, b * c3 };
		}

		/** Fisher–Yates(末尾から i = n-1..1、j = NextInt(i+1))。 */
		template <class T>
		constexpr void Shuffle(Span<T> items) noexcept
		{
			for (size_t i = items.size(); i > 1; --i)
			{
				const size_t j{ NextU32(static_cast<uint32_t>(i)) };
				if (j != i - 1)
				{
					std::swap(items[i - 1], items[j]);
				}
			}
		}

		/** delta 回分先送り(O(log delta))。NextU32 を delta 回呼んだのと同じ状態になる。 */
		constexpr void Advance(uint64_t delta) noexcept
		{
			uint64_t accMult{ 1 };
			uint64_t accPlus{ 0 };
			uint64_t curMult{ kMultiplier };
			uint64_t curPlus{ _increment };
			uint64_t remaining{ delta };
			while (remaining > 0)
			{
				if (remaining & 1ull)
				{
					accMult *= curMult;
					accPlus = accPlus * curMult + curPlus;
				}
				curPlus = (curMult + 1) * curPlus;
				curMult *= curMult;
				remaining >>= 1;
			}
			_state = accMult * _state + accPlus;
			_draws += delta;
		}

		/** この列を作った seed(派生の識別にも使う)。 */
		[[nodiscard]] constexpr uint64_t Seed() const noexcept { return _seed; }
		/** ストリーム選択(increment。奇数)。 */
		[[nodiscard]] constexpr uint64_t Increment() const noexcept { return _increment; }
		/** これまでに引いた回数(Advance 分を含む)。 */
		[[nodiscard]] constexpr uint64_t DrawCount() const noexcept { return _draws; }

		[[nodiscard]] constexpr State GetState() const noexcept { return State{ _state, _increment, _seed, _draws }; }
		constexpr void SetState(const State& state) noexcept
		{
			_state = state.state;
			_increment = state.increment | 1ull;
			_seed = state.seed;
			_draws = state.draws;
		}

		[[nodiscard]] constexpr bool operator==(const RandomStream& other) const noexcept
		{
			return _state == other._state && _increment == other._increment && _seed == other._seed;
		}

	private:
		static constexpr uint64_t kMultiplier{ 6364136223846793005ull };
		static constexpr uint64_t kStreamSalt{ 0xD1B54A32D192ED03ull };
		static constexpr uint64_t kIntKeySalt{ 0xA0761D6478BD642Full };

		constexpr void Step() noexcept
		{
			_state = _state * kMultiplier + _increment;
			++_draws;
		}

		[[nodiscard]] constexpr RandomStream DeriveKey(uint64_t key) const noexcept
		{
			uint64_t h{ Hash::Mix64(_seed ^ Hash::GoldenRatio64) };
			h = Hash::Mix64(h ^ _increment);
			h = Hash::Mix64(h ^ key);
			return RandomStream{ h, Hash::Mix64(h ^ kStreamSalt) };
		}

		uint64_t _state;
		uint64_t _increment;
		uint64_t _seed;
		uint64_t _draws;
	};

	static_assert(sizeof(RandomStream) == 32);

	/** 再現しなくてよい乱数(Guid・一時名・ジッタ)。thread_local・OS 種。ゲームプレイ・cook から呼ばない。 */
	namespace Random
	{
		[[nodiscard]] ZNCORE_API uint32_t Entropy32() noexcept;
		[[nodiscard]] ZNCORE_API uint64_t Entropy64() noexcept;
	}
}
