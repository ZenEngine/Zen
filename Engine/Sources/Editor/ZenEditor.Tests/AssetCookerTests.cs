using System.Text;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    public class AssetCookerTests
    {
        [Fact]
        public void Cook_WithMatchingAsset_ProducesRuntimePayload()
        {
            var cooker = new TextCooker();
            var asset = new TextAsset { Text = "hello" };

            AssetCookResult result = cooker.Cook(new AssetCookContext { Asset = asset });

            Assert.True(result.Success);
            Assert.Equal("Runtime.Text", result.RuntimeResourceType);
            Assert.Equal("hello", Encoding.UTF8.GetString(result.Payload));
        }

        [Fact]
        public void Cook_WithWrongAssetType_Fails()
        {
            var cooker = new TextCooker();

            AssetCookResult result = cooker.Cook(new AssetCookContext { Asset = new WorldAsset() });

            Assert.False(result.Success);
            Assert.NotEmpty(result.Errors);
        }

        [Fact]
        public void Cook_CanReturnWarnings()
        {
            AssetCookResult result = AssetCookResult.Ok(
                "Runtime.Text",
                Encoding.UTF8.GetBytes("hello"),
                "trimmed whitespace");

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
            public override string RuntimeResourceType => "Runtime.Text";

            public override AssetCookResult Cook(TextAsset asset, AssetCookContext context) =>
                AssetCookResult.Ok(RuntimeResourceType, Encoding.UTF8.GetBytes(asset.Text));
        }
    }
}
