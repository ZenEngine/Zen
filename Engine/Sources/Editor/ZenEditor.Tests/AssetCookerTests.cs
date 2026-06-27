using System.IO;
using System.Text;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    public class AssetCookerTests
    {
        [Fact]
        public void Cook_WritesOutputToOutputPath()
        {
            var cooker = new TextCooker(new AssetTypeRegistry());
            var asset = new TextAsset { Text = "hello" };
            string outPath = Path.Combine(Path.GetTempPath(), Path.GetRandomFileName());

            try
            {
                // 型付き Cook(asset, ctx) は ctx.OutputPath へ書き、状態だけ返す(Payload は持たない)。
                AssetCookResult result = cooker.Cook(asset, new AssetCookContext
                {
                    AssetFilePath = "ignored.znasset",
                    OutputPath = outPath,
                });

                Assert.True(result.Success);
                Assert.Equal("hello", Encoding.UTF8.GetString(File.ReadAllBytes(outPath)));
            }
            finally
            {
                if (File.Exists(outPath)) File.Delete(outPath);
            }
        }

        [Fact]
        public void InProcessCooker_ImplementsInProcessInterface()
        {
            var cooker = new TextCooker(new AssetTypeRegistry());

            Assert.IsAssignableFrom<IInProcessAssetCooker>(cooker);
            Assert.IsNotAssignableFrom<IExternalAssetCooker>(cooker);
        }

        [Fact]
        public void Result_CanCarryWarnings()
        {
            AssetCookResult result = AssetCookResult.Ok("trimmed whitespace");

            Assert.True(result.Success);
            Assert.Equal("trimmed whitespace", Assert.Single(result.Warnings));
        }

        private sealed class TextAsset : IAsset
        {
            public int Version => 1;

            public string Text { get; init; } = string.Empty;
        }

        private sealed class TextCooker : AssetCooker<TextAsset>
        {
            public TextCooker(IAssetTypeRegistry types) : base(types) { }

            public override AssetCookResult Cook(TextAsset asset, AssetCookContext context)
            {
                File.WriteAllBytes(context.OutputPath, Encoding.UTF8.GetBytes(asset.Text));
                return AssetCookResult.Ok();
            }
        }
    }
}
