using System;
using System.IO;
using Xunit;
using ZenEditor.App.Config;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection.Config;
using ZenEditor.Settings;

namespace ZenEditor.Tests
{
    /// <summary>
    /// プレビュー環境設定(PreviewEnvironmentSettings)の永続化契約: 既定値 / ユーザー層へのスパース保存 /
    /// 再読込での復元。値は専用アセットではなく設定(TOML)に置く方針(ユーザー決定)の回帰ガード。
    /// </summary>
    public sealed class PreviewEnvironmentSettingsTests : IDisposable
    {
        private readonly string _dir;
        private readonly string _userFile;

        public PreviewEnvironmentSettingsTests()
        {
            _dir = Path.Combine(Path.GetTempPath(), "zen-preview-env-tests-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(_dir);
            _userFile = Path.Combine(_dir, "UserEditor.toml");
            ConfigReflector.RegisterAdapter(new AssetIdTypeAdapter()); // 本番は ContentModule が登録(冪等)
        }

        public void Dispose()
        {
            try { Directory.Delete(_dir, recursive: true); } catch { /* best effort */ }
        }

        [Fact]
        public void Defaults_MatchRuntimeReset()
        {
            // ランタイムはセッション Open のたびに 向き0/強度1/背景ON/ぼかし0 へ戻す。設定の既定も同じ。
            var cfg = new ConfigService(_userFile).Load<PreviewEnvironmentSettings>();
            Assert.False(cfg.CubeAsset.IsValid);
            Assert.Equal(0.0, cfg.RotationDegrees);
            Assert.Equal(1.0, cfg.Intensity);
            Assert.True(cfg.ShowBackground);
            Assert.Equal(0.0, cfg.BackgroundBlur);
        }

        [Fact]
        public void Save_IsSparseAndRoundTrips()
        {
            var svc = new ConfigService(_userFile);
            var cfg = svc.Load<PreviewEnvironmentSettings>();
            cfg.RotationDegrees = 135.0;
            cfg.ShowBackground = false;
            cfg.CubeAsset = new SoftAssetId<TextureCubeAsset>(new AssetId(0x1111, 0x2222));
            svc.Save(cfg);

            string toml = File.ReadAllText(_userFile);
            Assert.Contains("RotationDegrees", toml);
            Assert.Contains("ShowBackground", toml);
            Assert.Contains("CubeAsset", toml);
            Assert.DoesNotContain("Intensity", toml); // 既定値のままのメンバは書かれない(スパース)

            var reloaded = new ConfigService(_userFile).Load<PreviewEnvironmentSettings>();
            Assert.Equal(135.0, reloaded.RotationDegrees);
            Assert.False(reloaded.ShowBackground);
            Assert.Equal(new AssetId(0x1111, 0x2222), reloaded.CubeAsset.Value); // Guid スカラとして往復
            Assert.Equal(1.0, reloaded.Intensity);
            Assert.Equal(0.0, reloaded.BackgroundBlur);
        }

        [Fact]
        public void Save_RealGuidAsset_DoesNotOverflow()
        {
            // 回帰: 実際の AssetId は 64bit 上位ビットが立つ(= ulong)。以前は TOML 化で
            // Convert.ToInt64 に通していたため「Int64 に対して値が大きすぎる」で保存が落ちた。
            var svc = new ConfigService(_userFile);
            var cfg = svc.Load<PreviewEnvironmentSettings>();
            var id = new AssetId(0xF0B1C2D3E4F50607UL, 0x8899AABBCCDDEEFFUL);
            cfg.CubeAsset = new SoftAssetId<TextureCubeAsset>(id);
            svc.Save(cfg);

            // 保存形は**ハイフン付き Guid 文字列**(人が読める・TOML の符号付き 64bit 整数を経由しない)。
            string toml = File.ReadAllText(_userFile);
            Assert.Contains($"CubeAsset = \"{id}\"", toml);
            Assert.Matches("CubeAsset = \"[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\"", toml);

            var reloaded = new ConfigService(_userFile).Load<PreviewEnvironmentSettings>();
            Assert.Equal(id, reloaded.CubeAsset.Value);
        }
    }
}
