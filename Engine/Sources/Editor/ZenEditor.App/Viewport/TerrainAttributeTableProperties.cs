using System.Collections.Generic;
using System.ComponentModel;
using ZenEditor.Reflection.Config;
using ZenEditor.Terrain;

namespace ZenEditor.App.Viewport
{
    /// <summary>
    /// Terrain パネルで属性表(<see cref="TerrainAttributes.Current"/>。§13.11)を詳細パネルに出すための写し。
    /// 編集 → <see cref="ToTable"/> で検証・保存、表の差し替え → <see cref="CopyFrom"/> で写しへ。
    /// </summary>
    public sealed class TerrainAttributeTableProperties
    {
        // 節の見出しが「属性(プロジェクト共通)」なので、カテゴリ / 配列名で「属性」を繰り返さない。
        public const string CategoryName = "ペイントスロット 0..3";

        [Category(CategoryName)]
        [DisplayName("一覧")]
        [TitleProperty(nameof(TerrainAttribute.Name))] // 要素見出し = [i] 名前
        [Description("名前 / 型(Weight = 重み, Id = カテゴリ, Vector2 = 方向 2 スロット)/ スロット 0..3 / 既定値。名前は一意、スロットは重ならないこと")]
        public List<TerrainAttribute> Attributes { get; set; } = new();

        public void CopyFrom(TerrainAttributeTable table)
        {
            Attributes = new List<TerrainAttribute>();
            foreach (TerrainAttribute a in table.Attributes)
            {
                Attributes.Add(a.Clone());
            }
        }

        public TerrainAttributeTable ToTable()
        {
            var table = new TerrainAttributeTable();
            foreach (TerrainAttribute a in Attributes)
            {
                table.Attributes.Add(a.Clone());
            }
            return table;
        }
    }
}
