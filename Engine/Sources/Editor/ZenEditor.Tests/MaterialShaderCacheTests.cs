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
    }
}
