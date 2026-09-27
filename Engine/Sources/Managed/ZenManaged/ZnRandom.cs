using System.Numerics;
using System.Text;

namespace ZenManaged;

/// <summary>
/// シード付き乱数ストリーム(Docs/Design/Random.md・GameVerificationLoop.md §6.2)。アルゴリズムは PCG32(状態 64bit・ストリーム選択 64bit)。
/// C++ の <c>zen::RandomStream</c> と同じ定義: 同じ (seed, stream) → 同じ列(Next32 / Next64 / NextInt / NextFloat / NextDouble / Derive / Advance は
/// 言語を跨いでビット一致。sin/cos を含む導出値は同一ビルド内のみ)。
/// <list type="bullet">
///   <item><see cref="Gameplay"/>: ゲームプレイ用の根。Play 開始時に起動構成の seed(<c>--seed</c> / <c>game.reset</c>)から作られ、
///     状態はスナップショットのハッシュ対象に入る。</item>
///   <item><see cref="Visual"/>: 見た目用の根(別の seed から派生)。何回引いてもゲームプレイ側の列は変わらない。ハッシュには入れない。</item>
///   <item>名前付きストリームは <see cref="Derive(string)"/>(親の seed と stream に名前のハッシュを混ぜる)。**呼び出し順ではなく名前で分ける**ので、
///     機能を足しても他のストリームの列が変わらない。個体ごとなら <see cref="Derive(ulong)"/> に永続 id を渡す。</item>
/// </list>
/// ゲームコードで <c>System.Random</c> は使わない(再現できない)。
/// </summary>
public sealed class ZnRandom
{
    private const ulong Multiplier = 6364136223846793005ul;
    private const ulong GoldenRatio64 = 0x9E3779B97F4A7C15ul;
    private const ulong StreamSalt = 0xD1B54A32D192ED03ul;
    private const ulong IntKeySalt = 0xA0761D6478BD642Ful;

    private ulong _state;
    private readonly ulong _increment; // 奇数(ストリーム選択)

    /// <summary>ストリームの名前(診断用。根は "gameplay" / "visual"。派生は "親/名前")。列の識別には使わない。</summary>
    public string Name { get; }

    /// <summary>この列を作った seed(派生の識別にも使う)。</summary>
    public ulong Seed { get; }

    /// <summary>ストリーム選択(increment・奇数)。</summary>
    public ulong Increment => _increment;

    /// <summary>これまでに引いた回数(Advance 分を含む。スナップショット・診断用)。</summary>
    public ulong DrawCount { get; private set; }

    public ZnRandom(ulong seed, ulong stream, string name)
    {
        Name = name;
        Seed = seed;
        _increment = (stream << 1) | 1ul;
        _state = 0;
        Next32();
        _state += seed;
        Next32();
        DrawCount = 0;
    }

    /// <summary>ゲームプレイ用の根(Play 中だけ有効。edit 中は seed 0 の固定列)。</summary>
    public static ZnRandom Gameplay { get; private set; } = new(0, 0, "gameplay");

    /// <summary>見た目用の根。ゲームプレイの判定に使わない。</summary>
    public static ZnRandom Visual { get; private set; } = new(Mix64(0 ^ GoldenRatio64), 1, "visual");

    /// <summary>Play 開始時に ScriptHost が呼ぶ(seed = 起動構成の seed)。</summary>
    internal static void ResetRoots(ulong seed)
    {
        Gameplay = new ZnRandom(seed, 0, "gameplay");
        Visual = new ZnRandom(Mix64(seed ^ GoldenRatio64), 1, "visual");
    }

    /// <summary>名前付きの派生ストリーム。同じ親(seed, stream)・同じ名前なら同じ列(親の引いた回数に依存しない)。</summary>
    public ZnRandom Derive(string name) => DeriveKey(Fnv1a64(name), Name + "/" + name);

    /// <summary>安定な整数 id(永続 EntityId・コンポーネント id・仕事 index)からの派生。</summary>
    public ZnRandom Derive(ulong key) => DeriveKey(Mix64(key ^ IntKeySalt), Name + "/#" + key.ToString(System.Globalization.CultureInfo.InvariantCulture));

    private ZnRandom DeriveKey(ulong key, string childName)
    {
        ulong h = Mix64(Seed ^ GoldenRatio64);
        h = Mix64(h ^ _increment);
        h = Mix64(h ^ key);
        return new ZnRandom(h, Mix64(h ^ StreamSalt), childName);
    }

    /// <summary>[0, 2^32) の一様乱数。</summary>
    public uint Next32()
    {
        ulong old = _state;
        _state = unchecked(old * Multiplier + _increment);
        uint xorShifted = (uint)(((old >> 18) ^ old) >> 27);
        int rot = (int)(old >> 59);
        DrawCount++;
        return (xorShifted >> rot) | (xorShifted << ((-rot) & 31));
    }

    /// <summary>[0, 2^64)。上位 32bit を先に引く。</summary>
    public ulong Next64()
    {
        ulong hi = Next32();
        ulong lo = Next32();
        return (hi << 32) | lo;
    }

    /// <summary>[0, bound) の一様整数(偏りなし。Lemire の乗算+閾値法)。bound == 0 なら 0(引かない)。</summary>
    public uint Next32(uint bound)
    {
        if (bound == 0)
        {
            return 0;
        }
        uint r = Next32();
        ulong m = (ulong)r * bound;
        uint low = (uint)m;
        if (low < bound)
        {
            uint threshold = unchecked((uint)(-bound) % bound);
            while (low < threshold)
            {
                r = Next32();
                m = (ulong)r * bound;
                low = (uint)m;
            }
        }
        return (uint)(m >> 32);
    }

    /// <summary>[0, maxExclusive) の一様整数(偏りなし)。maxExclusive が 0 以下なら 0(引かない)。</summary>
    public int NextInt(int maxExclusive) => maxExclusive <= 0 ? 0 : (int)Next32((uint)maxExclusive);

    /// <summary>[minInclusive, maxExclusive) の一様整数。空区間なら minInclusive(引かない)。</summary>
    public int NextInt(int minInclusive, int maxExclusive)
    {
        long range = (long)maxExclusive - minInclusive;
        return range <= 0 ? minInclusive : (int)(minInclusive + Next32((uint)range));
    }

    /// <summary>[0, 1) の一様 float(24bit)。</summary>
    public float NextFloat() => (Next32() >> 8) * (1.0f / 16777216.0f);

    /// <summary>[min, max) の一様 float。</summary>
    public float NextFloat(float min, float max) => min + (max - min) * NextFloat();

    /// <summary>[0, 1) の一様 double(53bit・2 回引く)。</summary>
    public double NextDouble() => ((((ulong)Next32() << 21) ^ Next32()) & ((1ul << 53) - 1)) * (1.0 / 9007199254740992.0);

    /// <summary>確率 p で true。</summary>
    public bool NextBool(float probability = 0.5f) => NextFloat() < probability;

    /// <summary>単位円内の一様な点(棄却法)。</summary>
    public Vector2 NextInsideUnitCircle()
    {
        while (true)
        {
            var v = new Vector2(NextFloat(-1.0f, 1.0f), NextFloat(-1.0f, 1.0f));
            if (v.LengthSquared() <= 1.0f)
            {
                return v;
            }
        }
    }

    /// <summary>単位球内の一様な点(棄却法)。</summary>
    public Vector3 NextInsideUnitSphere()
    {
        while (true)
        {
            var v = new Vector3(NextFloat(-1.0f, 1.0f), NextFloat(-1.0f, 1.0f), NextFloat(-1.0f, 1.0f));
            if (v.LengthSquared() <= 1.0f)
            {
                return v;
            }
        }
    }

    /// <summary>単位球面上の一様な方向(z 一様 → 方位角。2 回引く)。</summary>
    public Vector3 NextUnitVector()
    {
        float z = NextFloat(-1.0f, 1.0f);
        float a = NextFloat(0.0f, MathF.PI * 2.0f);
        float r = MathF.Sqrt(MathF.Max(0.0f, 1.0f - z * z));
        return new Vector3(r * MathF.Cos(a), r * MathF.Sin(a), z);
    }

    /// <summary>axis(正規化済み)を中心に半頂角 halfAngleRad の円錐内で一様な方向(2 回引く)。</summary>
    public Vector3 NextCone(Vector3 axis, float halfAngleRad)
    {
        float cosTheta = 1.0f - NextFloat() * (1.0f - MathF.Cos(halfAngleRad));
        float phi = NextFloat(0.0f, MathF.PI * 2.0f);
        float sinTheta = MathF.Sqrt(MathF.Max(0.0f, 1.0f - cosTheta * cosTheta));
        Vector3 helper = MathF.Abs(axis.X) < 0.9f ? Vector3.UnitX : Vector3.UnitY;
        Vector3 t = Vector3.Normalize(Vector3.Cross(axis, helper));
        Vector3 b = Vector3.Cross(axis, t);
        return t * (sinTheta * MathF.Cos(phi)) + b * (sinTheta * MathF.Sin(phi)) + axis * cosTheta;
    }

    /// <summary>一様な回転(Shoemake。3 回引く)。</summary>
    public Quaternion NextRotation()
    {
        float u1 = NextFloat();
        float u2 = NextFloat();
        float u3 = NextFloat();
        float a = MathF.Sqrt(1.0f - u1);
        float b = MathF.Sqrt(u1);
        return new Quaternion(a * MathF.Sin(MathF.PI * 2.0f * u2), a * MathF.Cos(MathF.PI * 2.0f * u2), b * MathF.Sin(MathF.PI * 2.0f * u3), b * MathF.Cos(MathF.PI * 2.0f * u3));
    }

    /// <summary>Fisher–Yates(末尾から i = n-1..1、j = NextInt(i+1))。</summary>
    public void Shuffle<T>(Span<T> items)
    {
        for (int i = items.Length; i > 1; --i)
        {
            int j = (int)Next32((uint)i);
            if (j != i - 1)
            {
                (items[i - 1], items[j]) = (items[j], items[i - 1]);
            }
        }
    }

    /// <summary>Fisher–Yates(<see cref="Shuffle{T}(Span{T})"/> と同じ列)。</summary>
    public void Shuffle<T>(IList<T> items)
    {
        for (int i = items.Count; i > 1; --i)
        {
            int j = (int)Next32((uint)i);
            if (j != i - 1)
            {
                (items[i - 1], items[j]) = (items[j], items[i - 1]);
            }
        }
    }

    /// <summary>delta 回分先送り(O(log delta))。Next32 を delta 回呼んだのと同じ状態になる。</summary>
    public void Advance(ulong delta)
    {
        ulong accMult = 1;
        ulong accPlus = 0;
        ulong curMult = Multiplier;
        ulong curPlus = _increment;
        ulong remaining = delta;
        unchecked
        {
            while (remaining > 0)
            {
                if ((remaining & 1ul) != 0)
                {
                    accMult *= curMult;
                    accPlus = accPlus * curMult + curPlus;
                }
                curPlus = (curMult + 1) * curPlus;
                curMult *= curMult;
                remaining >>= 1;
            }
            _state = accMult * _state + accPlus;
        }
        DrawCount += delta;
    }

    /// <summary>内部状態(スナップショット・ハッシュ用)。</summary>
    internal (ulong State, ulong Increment, ulong Draws) Snapshot() => (_state, _increment, DrawCount);

    /// <summary>splitmix64 の finalizer(C++ zen::Hash::Mix64 と同一)。</summary>
    internal static ulong Mix64(ulong z)
    {
        unchecked
        {
            z ^= z >> 30;
            z *= 0xBF58476D1CE4E5B9ul;
            z ^= z >> 27;
            z *= 0x94D049BB133111EBul;
            z ^= z >> 31;
            return z;
        }
    }

    private static ulong Fnv1a64(string text)
    {
        ulong hash = 14695981039346656037ul;
        foreach (byte b in Encoding.UTF8.GetBytes(text))
        {
            hash ^= b;
            hash = unchecked(hash * 1099511628211ul);
        }
        return hash;
    }
}
