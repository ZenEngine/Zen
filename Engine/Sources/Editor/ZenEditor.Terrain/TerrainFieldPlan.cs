using System;
using System.Collections.Generic;
using System.Globalization;
using System.Security.Cryptography;
using System.Text;
using ZenEditor.Core.Assets;

namespace ZenEditor.Terrain
{
    /// <summary>参照の行が読める組み込みの Field(Docs/Design/TerrainFields.md §3.1)。名前 = 安定 ID(改名しない)。</summary>
    public static class TerrainFieldSources
    {
        public const string Height = "Height";
        public const string Slope = "Slope";

        public sealed record Source(string Name, string Unit, string Description);

        public static readonly IReadOnlyList<Source> All = new[]
        {
            new Source(Slope, "度", "傾斜(0 = 平ら、90 = 垂直)"),
            new Source(Height, "m", "高さ(編集層を合成した後)"),
        };

        public static Source? Find(string? name)
        {
            foreach (Source s in All)
            {
                if (string.Equals(s.Name, name, StringComparison.Ordinal))
                {
                    return s;
                }
            }
            return null;
        }
    }

    /// <summary>
    /// cook ホストへ渡す Field の計画(Docs/Design/TerrainFields.md §2・§7)。Field ID → 格納先(ペイントスロット)・型・既定値・
    /// 行の合成順・参照元をここで解決し、cook ホストは ID を解釈しない(テキストの側入力 = 「--fields」)。
    /// 形式(1 行 1 レコード・空白区切り):
    /// <code>
    /// zenfields 1
    /// field &lt;slot&gt; &lt;kind 0=Weight 1=Id 2=Vector2&gt; &lt;default 0..255&gt; &lt;rows: 行の添字 | v = 暗黙のボリューム&gt;...
    /// source &lt;行の添字&gt; &lt;組み込みの参照元名&gt;
    /// </code>
    /// ボリューム: その Field のスロットを塗るパッチがあり、明示のボリュームの行が無ければ最上段に暗黙の行(v)を置く(黙って消えない)。
    /// </summary>
    public static class TerrainFieldPlan
    {
        public const string Header = "zenfields 1";

        public sealed record Result(string Text, IReadOnlyList<string> Errors);

        public static Result Build(TerrainAsset asset, TerrainAttributeTable table)
        {
            var sb = new StringBuilder();
            var errors = new List<string>();
            sb.Append(Header).Append('\n');
            var known = new HashSet<Guid>();
            foreach (TerrainAttribute attribute in TerrainAttributeChoices.Choices(table))
            {
                known.Add(attribute.Id);
                List<int> rows = asset.FieldRowIndices(attribute.Id);
                bool hasVolumesRow = rows.Exists(i => asset.FieldRows[i].Kind == TerrainFieldRowKind.Volumes);
                bool paintedByVolumes = asset.Patches.Exists(p => p.PaintSlot >= attribute.Slot && p.PaintSlot < attribute.Slot + attribute.SlotCount);
                bool implicitVolumes = paintedByVolumes && !hasVolumesRow;
                if (rows.Count == 0 && !implicitVolumes && attribute.Default == 0)
                {
                    continue; // 何も無い Field は層を作らない(既定 0 = 層なしと同じ)
                }
                sb.Append("field ").Append(attribute.Slot).Append(' ').Append((int)attribute.Kind).Append(' ')
                    .Append(Math.Clamp(attribute.Default, 0, 255));
                foreach (int i in rows)
                {
                    TerrainFieldRow row = asset.FieldRows[i];
                    if (row.Kind == TerrainFieldRowKind.Reference && attribute.Kind == TerrainAttributeKind.Vector2)
                    {
                        errors.Add($"Field \"{attribute.Name}\"(Vector2)に参照の行 \"{row.Name}\" は置けません");
                        continue;
                    }
                    sb.Append(' ').Append(i.ToString(CultureInfo.InvariantCulture));
                }
                if (implicitVolumes)
                {
                    sb.Append(" v");
                }
                sb.Append('\n');
                foreach (int i in rows)
                {
                    TerrainFieldRow row = asset.FieldRows[i];
                    if (row.Kind != TerrainFieldRowKind.Reference || attribute.Kind == TerrainAttributeKind.Vector2)
                    {
                        continue;
                    }
                    if (TerrainFieldSources.Find(row.Source) == null)
                    {
                        errors.Add($"参照の行 \"{row.Name}\" の参照元 \"{row.Source}\" がありません");
                        continue;
                    }
                    sb.Append("source ").Append(i.ToString(CultureInfo.InvariantCulture)).Append(' ').Append(row.Source).Append('\n');
                }
            }
            foreach (TerrainFieldRow row in asset.FieldRows)
            {
                if (!known.Contains(row.FieldId))
                {
                    errors.Add($"行 \"{row.Name}\" の Field がプロジェクトの属性表にありません(無視します)");
                }
            }
            return new Result(sb.ToString(), errors);
        }

        /// <summary>
        /// .znasset(地形)を読んで計画を一時ファイルへ書き、パスを返す(Field が 1 つも無ければ null = 側入力なし)。
        /// cook / in-proc cook / ライブ差分の旧・新が同じ手順で作る(内容のハッシュがファイル名 = 同じ計画は同じファイル)。
        /// </summary>
        public static string? WriteSideInput(string assetPath, TerrainAttributeTable table)
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TerrainAsset), DisplayName = "Terrain" });
            if (new AssetSerializer(types).Read(assetPath) is not TerrainAsset asset)
            {
                return null;
            }
            Result plan = Build(asset, table);
            if (!plan.Text.Contains("\nfield ", StringComparison.Ordinal))
            {
                return null;
            }
            string path = System.IO.Path.Combine(System.IO.Path.GetTempPath(), "ZenTerrainFields_" +
                Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(plan.Text)))[..16] + ".txt");
            if (!System.IO.File.Exists(path))
            {
                System.IO.File.WriteAllText(path, plan.Text);
            }
            return path;
        }

        /// <summary>計画の中身のうちアセットに依らない部分(属性表)の指紋。cook のキャッシュキーに入れる。</summary>
        public static string TableStamp(TerrainAttributeTable table)
        {
            var sb = new StringBuilder();
            foreach (TerrainAttribute a in table.Attributes)
            {
                sb.Append(a.Id.ToString("N")).Append(':').Append(a.Slot).Append(':').Append((int)a.Kind).Append(':').Append(a.Default).Append(';');
            }
            return Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(sb.ToString())))[..16];
        }
    }
}
