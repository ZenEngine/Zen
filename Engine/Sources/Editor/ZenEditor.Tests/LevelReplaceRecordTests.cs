using System;
using System.IO;
using Xunit;
using ZenEditor.Operations.Headless.Handlers;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// <c>level.import-scene --replace</c> の復旧記録(<see cref="LevelReplaceRecord"/>。Docs/Design/GltfFeatureTests.md §4)の契約:
    /// 対象レベルごとのファイル・別レベルの記録は採用しない・壊れた記録は例外・書き込みは置換(一時ファイルを残さない)。
    /// </summary>
    public sealed class LevelReplaceRecordTests : IDisposable
    {
        private readonly string _dir = Path.Combine(Path.GetTempPath(), "ZenLevelReplaceRecordTests_" + Guid.NewGuid().ToString("N"));

        public LevelReplaceRecordTests() => Directory.CreateDirectory(_dir);

        public void Dispose() => Directory.Delete(_dir, recursive: true);

        [Fact]
        public void WriteThenReadReturnsTheIdForTheSameLevelOnly()
        {
            string path = LevelReplaceRecord.PathFor(_dir, "PL_A");
            AssetId id = AssetId.New();
            LevelReplaceRecord.Write(path, "/Game/T/PL_A.znasset", id);

            Assert.Equal(id, LevelReplaceRecord.Read(path, "/Game/T/PL_A.znasset"));
            Assert.False(LevelReplaceRecord.Read(path, "/Game/T/PL_B.znasset").IsValid); // 別レベルの記録は採用しない
            Assert.False(File.Exists(path + ".tmp"));
        }

        [Fact]
        public void RecordsAreSeparatePerLevelName()
        {
            Assert.NotEqual(LevelReplaceRecord.PathFor(_dir, "PL_A"), LevelReplaceRecord.PathFor(_dir, "PL_B"));
        }

        [Fact]
        public void MissingRecordIsInvalidAndDeleteIsIdempotent()
        {
            string path = LevelReplaceRecord.PathFor(_dir, "PL_A");
            Assert.False(LevelReplaceRecord.Read(path, "/Game/T/PL_A.znasset").IsValid);
            LevelReplaceRecord.Delete(path);
            LevelReplaceRecord.Write(path, "/Game/T/PL_A.znasset", AssetId.New());
            LevelReplaceRecord.Delete(path);
            Assert.False(File.Exists(path));
        }

        [Fact]
        public void CorruptOrIncompleteRecordThrows()
        {
            string path = LevelReplaceRecord.PathFor(_dir, "PL_A");
            File.WriteAllText(path, "{ \"levelAssetId\": ");
            Assert.Throws<InvalidDataException>(() => LevelReplaceRecord.Read(path, "/Game/T/PL_A.znasset"));
            File.WriteAllText(path, "{ \"levelAssetId\": \"not-a-guid\", \"levelPath\": \"/Game/T/PL_A.znasset\" }");
            Assert.Throws<InvalidDataException>(() => LevelReplaceRecord.Read(path, "/Game/T/PL_A.znasset"));
        }

        [Fact]
        public void WriteReplacesAnExistingRecord()
        {
            string path = LevelReplaceRecord.PathFor(_dir, "PL_A");
            LevelReplaceRecord.Write(path, "/Game/T/PL_A.znasset", AssetId.New());
            AssetId second = AssetId.New();
            LevelReplaceRecord.Write(path, "/Game/T/PL_A.znasset", second);
            Assert.Equal(second, LevelReplaceRecord.Read(path, "/Game/T/PL_A.znasset"));
        }
    }
}
