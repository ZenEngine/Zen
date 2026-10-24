using Xunit;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Tests
{
    /// <summary>[FilePath] は string の値を変えず、UI 用メタ(FilePath/FilePathFilter/FilePathTitle)だけを足す。</summary>
    public class ConfigReflectorFilePathTests
    {
        private sealed class Holder
        {
            [FilePath(Extensions = "exe", Title = "実行ファイルを選択")]
            public string Exe { get; set; } = string.Empty;

            [FilePath(Kind = FilePathKind.Folder)]
            public string OutputDir { get; set; } = string.Empty;

            public string Plain { get; set; } = string.Empty;
        }

        [Fact]
        public void FilePathAttribute_BecomesMeta()
        {
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(Holder));
            ZnClass root = schema.Root;

            Property exe = Assert.Single(root.Fields, f => f.Name == "Exe");
            Assert.Equal("File", exe.GetMeta("FilePath"));
            Assert.Equal("exe", exe.GetMeta("FilePathFilter"));
            Assert.Equal("実行ファイルを選択", exe.GetMeta("FilePathTitle"));
            Assert.Equal(TypeKind.String, exe.Type.Kind); // 値の型は string のまま

            Property dir = Assert.Single(root.Fields, f => f.Name == "OutputDir");
            Assert.Equal("Folder", dir.GetMeta("FilePath"));
            Assert.Null(dir.GetMeta("FilePathFilter"));

            Property plain = Assert.Single(root.Fields, f => f.Name == "Plain");
            Assert.Null(plain.GetMeta("FilePath"));
        }
    }
}
