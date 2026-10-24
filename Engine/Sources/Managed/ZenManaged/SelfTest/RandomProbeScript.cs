using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests / ScriptRandomTest)用: <see cref="ZnRandom"/> の言語境界 golden。
/// C++ 側(CoreTests/RandomStreamTest.cpp)と同じ期待値を持つ。変えるときは両方を同時に更新する(Docs/Design/Random.md §7)。
/// 毎 Update で全チェックを走らせ、transform.X = 通った数、transform.Y = チェック総数 を書く。
/// </summary>
[Component]
public sealed class RandomProbeScript : Component
{
    private int _passed;
    private int _total;

    [Update]
    internal void Update(in TickContext context)
    {
        _passed = 0;
        _total = 0;
        RunChecks();
        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(_passed, _total, 0.0f), rotation, scale);
        }
    }

    private void Check(bool ok)
    {
        _total++;
        if (ok)
        {
            _passed++;
        }
    }

    private void RunChecks()
    {
        // PCG32 公式デモ(seed 42 / stream 54)の先頭 6 個。
        {
            var rng = new ZnRandom(42, 54, "ref");
            uint[] expected = [0xa15c02b7u, 0x7b47f409u, 0xba1d3330u, 0x83d2f293u, 0xbfa4784bu, 0xcbed606eu];
            foreach (uint value in expected)
            {
                Check(rng.Next32() == value);
            }
            Check(rng.DrawCount == 6);
        }
        {
            var rng = new ZnRandom(42, 0, "g");
            int[] expected = [1, 7, 5, 2, 9, 6, 7, 0];
            foreach (int value in expected)
            {
                Check(rng.NextInt(10) == value);
            }
        }
        {
            var rng = new ZnRandom(42, 0, "g");
            int[] expected = [131, 755, 583, 210];
            foreach (int value in expected)
            {
                Check(rng.NextInt(1000) == value);
            }
        }
        {
            var rng = new ZnRandom(42, 0, "g");
            float[] expected = [0.13170373439788818f, 0.7553552985191345f, 0.583139955997467f, 0.21037685871124268f];
            foreach (float value in expected)
            {
                Check(rng.NextFloat() == value);
            }
        }
        {
            var rng = new ZnRandom(42, 0, "g");
            Check(rng.NextDouble() == 0.13170343008071406);
            Check(rng.NextDouble() == 0.5831399010149468);
        }
        {
            var rng = new ZnRandom(42, 0, "g");
            Check(rng.Next64() == 0x21b756eec15ef750ul);
            Check(rng.Next64() == 0x9548a9bd35db428dul);
        }
        {
            var rng = new ZnRandom(42, 0, "g");
            Check(rng.NextInt(0x7FFFFFFF) == 282831734);
            Check(rng.NextInt(-5) == 0);
            Check(rng.NextInt(3, 3) == 3);
            Check(rng.DrawCount == 1);
        }
        {
            ZnRandom child = new ZnRandom(42, 0, "g").Derive("weapon.spread");
            Check(child.Seed == 0x0a8a1d6764a07f01ul);
            Check(child.Increment == 0x1b1760e3cb16c4e7ul);
            Check(child.Next32() == 0x3391fddfu);
            Check(child.Next32() == 0x9ad9e255u);
            Check(child.Next32() == 0x7f7feedeu);
            Check(child.Name == "g/weapon.spread");
        }
        {
            ZnRandom child = new ZnRandom(42, 0, "g").Derive(7ul);
            Check(child.Seed == 0xcfbab58f94c40397ul);
            Check(child.Increment == 0x596b42da3b7f3181ul);
            Check(child.Next32() == 0x8383875cu);
            Check(child.Next32() == 0x2f2963bcu);
            Check(child.Next32() == 0xebca7a48u);
        }
        {
            ZnRandom other = new ZnRandom(43, 0, "g").Derive("weapon.spread");
            Check(other.Next32() == 0x8ab5612bu);
        }
        {
            // 派生は親の位置に依存しない。
            var a = new ZnRandom(42, 0, "g");
            var b = new ZnRandom(42, 0, "g");
            for (int i = 0; i < 17; i++)
            {
                b.Next32();
            }
            Check(a.Derive("x").Next32() == b.Derive("x").Next32());
            Check(a.Derive("x").Next32() != a.Derive("y").Next32());
        }
        {
            var jumped = new ZnRandom(42, 0, "g");
            jumped.Advance(1000);
            var walked = new ZnRandom(42, 0, "g");
            for (int i = 0; i < 1000; i++)
            {
                walked.Next32();
            }
            Check(jumped.DrawCount == 1000);
            Check(jumped.Snapshot() == walked.Snapshot());
            Check(jumped.Next32() == 0x8583b158u);
        }
        {
            int[] items = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9];
            var rng = new ZnRandom(5, 0, "g");
            rng.Shuffle(items.AsSpan());
            Check(rng.DrawCount == 9);
            bool[] seen = new bool[10];
            bool permutation = true;
            foreach (int v in items)
            {
                if (v < 0 || v >= 10 || seen[v])
                {
                    permutation = false;
                    break;
                }
                seen[v] = true;
            }
            Check(permutation);
        }
        {
            // 根: Visual は Gameplay と別の列(seed も stream も違う)。
            Check(ZnRandom.Gameplay.Increment != ZnRandom.Visual.Increment);
            Check(ZnRandom.Gameplay.Seed != ZnRandom.Visual.Seed);
        }
    }
}
