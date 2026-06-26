using System.Text;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    public class AssetCookerTests
    {
        [Fact]
        public void Cook_ProducesRuntimePayload()
        {
            var cooker = new TextCooker(new AssetTypeRegistry());
            var asset = new TextAsset { Text = "hello" };

            // 型付き Cook(asset, ctx) を直接検証(in-proc 経路のロードはここでは経由しない)。
            AssetCookResult result = cooker.Cook(asset, new AssetCookContext { AssetFilePath = "ignored.znasset" });

            Assert.True(result.Success);
            Assert.Equal("hello", Encoding.UTF8.GetString(result.Payload));
        }

        [Fact]
        public void CreateJob_DefaultsToInProcess()
        {
            var cooker = new TextCooker(new AssetTypeRegistry());

            AssetCookJob job = cooker.CreateJob(new AssetCookContext { AssetFilePath = "ignored.znasset" });

            Assert.IsType<InProcessAssetCookJob>(job);
        }

        [Fact]
        public void Cook_CanReturnWarnings()
        {
            AssetCookResult result = AssetCookResult.Ok(Encoding.UTF8.GetBytes("hello"), "trimmed whitespace");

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

            public override AssetCookResult Cook(TextAsset asset, AssetCookContext context) =>
                AssetCookResult.Ok(Encoding.UTF8.GetBytes(asset.Text));
        }
    }
}
