using System.Collections.Generic;
using Xunit;
using ZenEditor.Terrain;

namespace ZenEditor.Tests
{
    /// <summary>植生インスタンスブラシの純ロジック(ProceduralLandscape.md §13.9): 置く = 末尾へ足す、消す = スタンプ半径内を落とす。</summary>
    public sealed class FoliageInstanceEditTests
    {
        [Fact]
        public void Append_AddsWholeInstancesOnly()
        {
            var data = new List<float> { 1, 2, 3, 4, 5 };
            int added = FoliageInstanceEdit.Append(data, new float[] { 10, 11, 12, 13, 14, 20, 21, 22, 23, 24, 99, 99 }); // 端数 2 float は捨てる
            Assert.Equal(2, added);
            Assert.Equal(15, data.Count);
            Assert.Equal(20.0f, data[10]);
        }

        [Fact]
        public void Erase_RemovesInstancesWithinAnyStampRadius()
        {
            var data = new List<float>
            {
                0, 0, 0, 0, 1,     // (0,0)   消える(スタンプ A)
                3, 0, 0, 0, 1,     // (3,0)   半径 2 の外 = 残る
                10, 5, 10, 1, 1,   // (10,10) 消える(スタンプ B)
                10, 5, 12.5f, 1, 1 // (10,12.5) 残る(2.5 > 2)
            };
            int removed = FoliageInstanceEdit.Erase(data, new[] { (0.0f, 0.0f), (10.0f, 10.0f) }, 2.0f);
            Assert.Equal(2, removed);
            Assert.Equal(10, data.Count);
            Assert.Equal(3.0f, data[0]);
            Assert.Equal(12.5f, data[7]);
            Assert.Equal(0, FoliageInstanceEdit.Erase(data, new[] { (100.0f, 100.0f) }, 2.0f));
            Assert.Equal(0, FoliageInstanceEdit.Erase(data, System.Array.Empty<(float, float)>(), 2.0f));
        }
    }
}
