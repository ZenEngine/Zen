using System;
using System.Collections.Generic;
using Xunit;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 保存できないコレクション型([ZnProperty] の Dictionary / HashSet / IReadOnlyList など)は例外で止まる。
    /// 以前は「入れ子の struct」として書かれ、中身が黙って空になっていた(読み戻すと空)。
    /// </summary>
    public sealed class FieldTaggedUnsupportedCollectionTests
    {
        private sealed class WithDictionary
        {
            [ZnProperty]
            public Dictionary<string, int> Scores { get; set; } = new() { ["a"] = 1 };
        }

        private sealed class WithHashSet
        {
            [ZnProperty]
            public HashSet<int> Ids { get; set; } = new() { 1, 2 };
        }

        private sealed class WithReadOnlyList
        {
            [ZnProperty]
            public IReadOnlyList<int> Values { get; set; } = new[] { 1, 2 };
        }

        private sealed class WithListOfDictionaries
        {
            [ZnProperty]
            public List<Dictionary<string, int>> Tables { get; set; } = new() { new() { ["a"] = 1 } };
        }

        private sealed class WithSupportedCollections
        {
            [ZnProperty]
            public int[] Array { get; set; } = { 1, 2 };

            [ZnProperty]
            public List<string> Names { get; set; } = new() { "a", "b" };

            [ZnProperty]
            public byte[] Blob { get; set; } = { 1, 2, 3 };

            [ZnProperty]
            public string Text { get; set; } = "string は IEnumerable だがコレクションではない";
        }

        [Fact]
        public void Dictionary_ThrowsOnSerializeAndDeserialize()
        {
            var serializer = new FieldTaggedSerializer();
            InvalidOperationException write = Assert.Throws<InvalidOperationException>(() => serializer.Serialize(new WithDictionary()));
            Assert.Contains("Scores", write.Message);
            Assert.Contains("Dictionary<String, Int32>", write.Message);
            // 読む側も同じ型を集めるので止まる(古いファイルの空の struct を黙って空の辞書として読まない)。
            byte[] empty = ZtfsTestData.Document();
            Assert.Throws<InvalidOperationException>(() => serializer.Deserialize<WithDictionary>(empty));
        }

        [Fact]
        public void OtherNonListCollections_Throw()
        {
            var serializer = new FieldTaggedSerializer();
            Assert.Throws<InvalidOperationException>(() => serializer.Serialize(new WithHashSet()));
            Assert.Throws<InvalidOperationException>(() => serializer.Serialize(new WithReadOnlyList()));
            Assert.Throws<InvalidOperationException>(() => serializer.Serialize(new WithListOfDictionaries())); // 要素の型も見る
        }

        [Fact]
        public void CollectionAsDocumentRoot_Throws()
        {
            // 最上位は record だけ。コレクションを直接渡すと record として書かれて中身が空になっていた。
            var serializer = new FieldTaggedSerializer();
            Assert.Throws<InvalidOperationException>(() => serializer.Serialize(new Dictionary<string, int> { ["a"] = 1 }));
            Assert.Throws<InvalidOperationException>(() => serializer.SerializeRuntime(new Dictionary<string, int> { ["a"] = 1 }));
            Assert.Throws<InvalidOperationException>(() => serializer.Serialize(new List<int> { 1 }));
            Assert.Throws<InvalidOperationException>(() => serializer.Deserialize<Dictionary<string, int>>(ZtfsTestData.Document()));
        }

        [Fact]
        public void ArraysListsBytesAndStrings_StillRoundTrip()
        {
            var serializer = new FieldTaggedSerializer();
            // 宣言既定値と違う値・個数にする(既定と同じ値は省略されるので、往復しても要素の読み書きを通らない)。
            var source = new WithSupportedCollections
            {
                Array = new[] { 7, 8, 9 },
                Names = new() { "x" },
                Blob = new byte[] { 4, 5 },
                Text = "changed",
            };
            WithSupportedCollections loaded = serializer.Deserialize<WithSupportedCollections>(serializer.Serialize(source));
            Assert.Equal(source.Array, loaded.Array);
            Assert.Equal(source.Names, loaded.Names);
            Assert.Equal(source.Blob, loaded.Blob);
            Assert.Equal(source.Text, loaded.Text);
        }
    }
}
