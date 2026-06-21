using System.Text.Json;
using System.Text.Json.Serialization;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.App.Config;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ObservableObject 化した編集モデルが System.Text.Json でも素直に往復できることを確認する
    /// (INPC のイベントは無視され、public プロパティだけが直列化される)。IPC/クリップボード等での利用前提。
    /// </summary>
    public class ConfigJsonSerializationTests
    {
        private static readonly JsonSerializerOptions Options = new()
        {
            // enum は文字列で(可読・安定)。
            Converters = { new JsonStringEnumConverter() },
            WriteIndented = false,
        };

        [Fact]
        public void TextureAsset_RoundTrips()
        {
            var src = new TextureAsset
            {
                Name = "rock_albedo",
                SRGB = false,
                MipGen = MipGenSettings.Sharpen,
                Compression = TextureCompression.NormalMap,
                CompressionQuality = 0.75,
                MaxTextureSize = 2048,
            };

            string json = JsonSerializer.Serialize(src, Options);
            TextureAsset dst = JsonSerializer.Deserialize<TextureAsset>(json, Options)!;

            Assert.False(dst.SRGB);
            Assert.Equal(MipGenSettings.Sharpen, dst.MipGen);
            Assert.Equal(TextureCompression.NormalMap, dst.Compression);
            Assert.Equal(0.75, dst.CompressionQuality);
            Assert.Equal(2048, dst.MaxTextureSize);
            Assert.Equal("rock_albedo", dst.Name);

            // enum が文字列で出ている(数値マジックナンバーでない)。
            Assert.Contains("Sharpen", json);
        }

        [Fact]
        public void EditorGeneralConfig_RoundTrips()
        {
            var src = new EditorGeneralConfig
            {
                FieldOfView = 110.0,
                ShowGrid = false,
                GizmoSpace = GizmoSpace.Local,
                AutoSaveMinutes = 5,
                Author = "kihoku",
            };

            string json = JsonSerializer.Serialize(src, Options);
            EditorGeneralConfig dst = JsonSerializer.Deserialize<EditorGeneralConfig>(json, Options)!;

            Assert.Equal(110.0, dst.FieldOfView);
            Assert.False(dst.ShowGrid);
            Assert.Equal(GizmoSpace.Local, dst.GizmoSpace);
            Assert.Equal(5, dst.AutoSaveMinutes);
            Assert.Equal("kihoku", dst.Author);
        }

        [Fact]
        public void Serialization_IgnoresInpcPlumbing()
        {
            // ObservableObject のイベント等は出ない(public プロパティのみ)。
            string json = JsonSerializer.Serialize(new TextureAsset(), Options);

            Assert.DoesNotContain("PropertyChanged", json);
            Assert.DoesNotContain("PropertyChanging", json);
        }
    }
}
