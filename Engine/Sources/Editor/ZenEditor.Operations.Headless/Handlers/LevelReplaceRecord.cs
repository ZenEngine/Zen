using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using ZenEditor.Core.Assets;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>level.import-scene --replace</c> の復旧記録(引き継ぐレベルの AssetId。Docs/Design/GltfFeatureTests.md §4)。
    /// 対象レベルごとに 1 ファイル(<c>_replace_&lt;レベル名&gt;.json</c>)で、中身にも対象のレベルパスを持ち、読むときに一致を確かめる
    /// (別レベルの id を採用しない)。書き込みは一時ファイル → 置換(途中で止まっても既存の記録を壊さない)。
    /// 壊れた記録は黙って捨てず例外にする(唯一の id の記録なので、手で確かめてもらう)。
    /// </summary>
    internal static class LevelReplaceRecord
    {
        public static string PathFor(string realFolder, string levelName) =>
            Path.Combine(realFolder, "_replace_" + levelName + ".json");

        /// <summary>記録の id(無い・別レベルの記録 = 無効)。壊れていれば <see cref="InvalidDataException"/>。</summary>
        public static AssetId Read(string path, string levelVirtualPath)
        {
            if (!File.Exists(path))
            {
                return default;
            }
            Dictionary<string, string>? record;
            try
            {
                record = JsonSerializer.Deserialize<Dictionary<string, string>>(File.ReadAllText(path));
            }
            catch (JsonException e)
            {
                throw new InvalidDataException($"The replace record {path} is corrupt; check the level id by hand ({e.Message})", e);
            }
            if (record == null
                || !record.TryGetValue("levelPath", out string? level)
                || !record.TryGetValue("levelAssetId", out string? text)
                || !AssetId.TryParse(text, out AssetId id))
            {
                throw new InvalidDataException($"The replace record {path} is incomplete; check the level id by hand");
            }
            return string.Equals(level, levelVirtualPath, StringComparison.OrdinalIgnoreCase) ? id : default;
        }

        /// <summary>一時ファイルへ書いてから置換する(既存の記録は書き込み完了まで残る)。</summary>
        public static void Write(string path, string levelVirtualPath, AssetId id)
        {
            string temp = path + ".tmp";
            File.WriteAllText(temp, JsonSerializer.Serialize(new Dictionary<string, string>
            {
                ["levelPath"] = levelVirtualPath,
                ["levelAssetId"] = id.ToString(),
            }));
            File.Move(temp, path, overwrite: true);
        }

        public static void Delete(string path)
        {
            if (File.Exists(path))
            {
                File.Delete(path);
            }
        }
    }
}
