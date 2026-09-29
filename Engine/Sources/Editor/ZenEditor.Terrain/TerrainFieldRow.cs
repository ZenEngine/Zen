using System;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>Field のスタックの行の種類(Docs/Design/TerrainFields.md §3.1)。値は C++ TerrainCookHost の読み取りと一致。</summary>
    public enum TerrainFieldRowKind : byte
    {
        /// <summary>手描き(目標 + 強さの上書き)。ブラシの書き込み先。</summary>
        Paint = 0,

        /// <summary>参照: 他の Field の値を範囲変換して書く(強さ 100% の上書き)。</summary>
        Reference = 1,

        /// <summary>地形ボリューム(TerrainPatch の属性ペイント。生成物)。</summary>
        Volumes = 2,
    }

    /// <summary>
    /// Field のスタックの 1 行(Docs/Design/TerrainFields.md §3)。<see cref="TerrainAsset.FieldRows"/> に全 Field の行が並び、
    /// 同じ <see cref="FieldId"/> の行どうしの並び = 合成順(先 = 下)。手描きの目標 / 強さは <see cref="TerrainAsset.FieldRowTargets"/> /
    /// <see cref="TerrainAsset.FieldRowStrengths"/> の**同じ添字**(編集層と 3 つの bulk 配列と同じ規則)。
    /// </summary>
    public sealed class TerrainFieldRow
    {
        /// <summary>行の安定 id(並べ替え / Undo で添字が動くため)。</summary>
        [ZnProperty] public Guid Id { get; set; } = Guid.NewGuid();

        /// <summary>書き込む Field(プロジェクトの属性表の <c>TerrainAttribute.Id</c>)。</summary>
        [ZnProperty] public Guid FieldId { get; set; }

        [ZnProperty] public TerrainFieldRowKind Kind { get; set; } = TerrainFieldRowKind.Paint;

        [ZnProperty] public string Name { get; set; } = string.Empty;

        /// <summary>false = 合成に入れない(cook / ライブ差分とも)。</summary>
        [ZnProperty] public bool Visible { get; set; } = true;

        /// <summary>true = ブラシで描けない(手描きの行だけ意味がある)。</summary>
        [ZnProperty] public bool Locked { get; set; }

        // ---- 参照(Kind = Reference)----

        /// <summary>参照元(組み込みの Field 名 = <see cref="Terrain.TerrainFieldSources"/>)。</summary>
        [ZnProperty] public string Source { get; set; } = string.Empty;

        /// <summary>参照元の値の範囲(物理単位。傾斜 = 度・高さ = m)。InMin → OutMin、InMax → OutMax へ線形(両端で clamp)。</summary>
        [ZnProperty] public float InMin { get; set; }
        [ZnProperty] public float InMax { get; set; } = 1.0f;
        [ZnProperty] public float OutMin { get; set; }
        [ZnProperty] public float OutMax { get; set; } = 1.0f;

        public TerrainFieldRow Clone() => (TerrainFieldRow)MemberwiseClone();
    }
}
