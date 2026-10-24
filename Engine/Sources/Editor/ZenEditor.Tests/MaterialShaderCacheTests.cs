using Xunit;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Cook;
using ZenEditor.Material.Model;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Material の中間キャッシュ(DXIL)が外側の再 cook 判定に依存せず、自分の入力(生成ソース+エントリ+stamp)で
    /// 正しく無効化されること(キャッシュ監査 2026-09-27)。実 slangc を使う(MaterialCookerTests と同じ前提)。
    /// </summary>
    public sealed class MaterialShaderCacheTests
    {
        [Fact]
        public void WarmL1_ThenChangeOnlyStamp_DoesNotReturnOldDxil()
        {
            var compiled = new SlangMaterialCompiler().Compile(new MaterialGraph());
            Assert.False(compiled.HasErrors);

            byte[]? first = MaterialCooker.CompilePixelShaderCached(compiled, "stamp-A", out string log1);
            Assert.NotNull(first);
            Assert.True(first!.Length > 0, log1);

            // 同じ入力・同じ stamp → L1 命中(同一インスタンス)
            byte[]? again = MaterialCooker.CompilePixelShaderCached(compiled, "stamp-A", out _);
            Assert.Same(first, again);

            // 生成ソースとエントリは同じまま stamp だけ変える(= シェーダモジュール/コンパイラが変わった)→
            // L1 の旧 DXIL を返してはいけない(再コンパイル or 新 stamp の L2 から読む = 別インスタンス)。
            byte[]? afterChange = MaterialCooker.CompilePixelShaderCached(compiled, "stamp-B", out string log2);
            Assert.NotNull(afterChange);
            Assert.True(afterChange!.Length > 0, log2);
            Assert.NotSame(first, afterChange);

            // 新 stamp でも 2 回目は L1 命中
            Assert.Same(afterChange, MaterialCooker.CompilePixelShaderCached(compiled, "stamp-B", out _));
        }

        /// <summary>
        /// 同じ鍵のコンパイルが並行に来ても、実際のコンパイルは 1 回(進行中のものに合流する。Docs/Design/MaterialInstance.md §3-3)。
        /// 合流していれば全員が**同じ配列**を受け取る。各自がコンパイルすると別々の配列になる(起動回数の計数は他のテストと
        /// 並行に走ると揺れるので、配列の同一性で見る)。
        /// </summary>
        [Fact]
        public void ConcurrentMissesOfTheSameKey_CompileOnce()
        {
            var compiled = new SlangMaterialCompiler().Compile(new MaterialGraph());
            Assert.False(compiled.HasErrors);
            string stamp = "stamp-concurrent-" + System.Guid.NewGuid().ToString("N"); // L1/L2 とも未命中から始める
            const int callers = 8;
            using var start = new System.Threading.Barrier(callers);
            var results = new byte[]?[callers];
            System.Threading.Tasks.Parallel.For(0, callers, new System.Threading.Tasks.ParallelOptions { MaxDegreeOfParallelism = callers }, i =>
            {
                start.SignalAndWait();
                results[i] = MaterialCooker.CompilePixelShaderCached(compiled, stamp, out _);
            });
            Assert.NotNull(results[0]);
            Assert.All(results, r => Assert.Same(results[0], r));
        }
    }
}
