using System.Collections.Generic;
using System.IO;
using ZenEditor.Core.Assets;
using ZenEditor.Generated.Cpp;

namespace ZenEditor.ScriptData.Cook
{
    /// <summary>
    /// プロジェクト設定(ゲーム)の cook(Docs/Design/GameFramework.md §3)。<see cref="GameProjectSettings"/> を
    /// <c>ProjectSettingsProduct</c>(アセット型 <c>Zen.ProjectSettings</c>)へ焼き、固定の AssetId で cooked ディレクトリへ置く。
    /// スタンドアロン起動(ResProjectSettings)が読む。参照する Experience は Hard の依存 = cook の閉包の起点になる。
    /// ソース資産を持たない(設定ファイルから作る)ので AssetCooker ではなく、<c>zen cook --runtime</c> が毎回書く。
    /// </summary>
    public static class ProjectSettingsCook
    {
        /// <summary>アセット型の正典名(C++ ResProjectSettings と一致)。</summary>
        public const string AssetTypeName = "Zen.ProjectSettings";

        /// <summary>固定の AssetId("ZENPROJ1" / "SETTINGS" の ASCII。C++ ResProjectSettings::kAssetId と一致させる)。</summary>
        public static readonly AssetId AssetId = new(0x314A4F52504E455AUL, 0x53474E4954544553UL);

        public static AssetTypeId AssetTypeId => AssetTypeId.Hash(AssetTypeName);

        /// <summary>cooked ディレクトリ内の出力先(<c>&lt;dir&gt;/&lt;固定 id&gt;.znasset</c>)。</summary>
        public static string OutputPath(string cookedDirectory) =>
            Path.Combine(cookedDirectory, AssetId.ToString() + AssetFile.Extension);

        /// <summary>産物のバイト列(ヘッダ + payload)。依存 = 既定の Experience(Hard)。</summary>
        public static byte[] Build(GameProjectSettings settings, out IReadOnlyList<AssetId> dependencies) =>
            Build(settings, null, out dependencies);

        /// <summary>
        /// 衝突チャネル設定(Config/Collision.toml。Docs/Design/CollisionChannels.md)込み。null = 衝突設定なし
        /// (product の表は空。ランタイムは既定 = チャネル 0・全 Block で結線する)。
        /// </summary>
        public static byte[] Build(GameProjectSettings settings, CollisionProjectSettings? collision, out IReadOnlyList<AssetId> dependencies)
        {
            AssetId experience = settings.DefaultExperience.Value;
            var writer = new ProjectSettingsProductWriter
            {
                DefaultExperience = experience,
                DefaultGameRules = settings.DefaultGameRules,
            };
            if (collision != null)
            {
                foreach (CollisionChannelInfo channel in collision.ToChannelInfos())
                {
                    writer.CollisionChannels.Add(new ProjectSettingsCollisionChannelData
                    {
                        Name = channel.Name,
                        Bit = channel.Bit,
                        DefaultResponse = channel.DefaultResponse,
                    });
                }
                foreach (CollisionPresetInfo preset in collision.ToPresetInfos())
                {
                    writer.CollisionPresets.Add(new ProjectSettingsCollisionPresetData
                    {
                        Name = preset.Name,
                        ObjectChannel = preset.ObjectChannel,
                        Responses = preset.Responses,
                    });
                }
            }
            byte[] payload = writer.Build();
            var header = new AssetFileHeader
            {
                AssetId = AssetId,
                AssetTypeId = AssetTypeId,
                SchemaVersion = ProjectSettingsProductWriter.ProductVersion,
                IsProduct = true,
            };
            var deps = new List<AssetId>();
            if (experience.IsValid)
            {
                deps.Add(experience);
                header.Imports.Add(new AssetImport(experience, AssetRefKind.Hard));
            }
            dependencies = deps;
            return AssetFile.ToBytes(header, payload);
        }

        /// <summary>cooked ディレクトリへ書く。戻り値 = 書いたファイル。</summary>
        /// <summary>
        /// このクラスが焼く設定の型(<see cref="WriteFromConfig"/> が読むもの)= <c>[SettingsUsage(Game)]</c> を宣言した型の集合と一致させる
        /// (Docs/Design/EditorSettings.md §2。テストで突き合わせる)。
        /// </summary>
        public static IReadOnlyList<System.Type> BakedTypes { get; } = new[] { typeof(GameProjectSettings), typeof(CollisionProjectSettings) };

        /// <summary>
        /// プロジェクト設定(ゲーム)を設定サービスから読んで cooked ディレクトリへ焼く = **焼く経路の唯一の入口**(CLI の cook もこれを呼ぶ)。
        /// 読む型 = <see cref="BakedTypes"/>。戻り値 = 書いたファイルと、読んだ値(ログ用)。
        /// </summary>
        public static (string Path, GameProjectSettings Game, CollisionProjectSettings Collision) WriteFromConfig(
            ZenEditor.Settings.IConfigService config, string cookedDirectory)
        {
            GameProjectSettings game = config.Load<GameProjectSettings>();
            CollisionProjectSettings collision = config.Load<CollisionProjectSettings>();
            return (Write(game, cookedDirectory, collision), game, collision);
        }

        public static string Write(GameProjectSettings settings, string cookedDirectory, CollisionProjectSettings? collision = null)
        {
            Directory.CreateDirectory(cookedDirectory);
            string path = OutputPath(cookedDirectory);
            File.WriteAllBytes(path, Build(settings, collision, out _));
            return path;
        }
    }
}
