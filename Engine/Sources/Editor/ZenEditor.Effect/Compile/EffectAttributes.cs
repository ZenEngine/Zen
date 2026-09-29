using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Mathematics;

namespace ZenEditor.Effect.Compile
{
    /// <summary>
    /// 属性の分類(EffectSystem.md §2-2「いつの値か」)。
    /// </summary>
    public enum EffectAttributeClass : byte
    {
        /// <summary>出生情報: Init だけが書き、寿命中は不変で保持する。</summary>
        Birth = 0,

        /// <summary>更新状態: Update が書き、次フレームへ渡す。</summary>
        State = 1,

        /// <summary>表示値: Evaluate だけが書く。毎フレーム作り直し、保存しない。</summary>
        Display = 2,

        /// <summary>誰も書かない: 既定値の定数(保存しない)。</summary>
        Constant = 3,
    }

    /// <summary>属性の定義(標準属性、またはモジュールの <c>[ParticleAttribute]</c>)。</summary>
    public sealed record EffectAttributeDef(
        string Name,
        EffectValueType Type,
        Vector4 Default,
        bool FrameworkManaged = false,
        string? DeclaredBy = null,
        string? Description = null);

    /// <summary>標準属性のレジストリ(単位はメートル・秒)。</summary>
    public static class EffectStandardAttributes
    {
        public const string Position = "Position";
        public const string Velocity = "Velocity";
        public const string InitialVelocity = "InitialVelocity";
        public const string Color = "Color";
        public const string Size = "Size";
        public const string SpriteRotation = "SpriteRotation";
        public const string Lifetime = "Lifetime";
        public const string Age = "Age";
        public const string BirthTime = "BirthTime";
        public const string UniqueId = "UniqueId";
        public const string Mass = "Mass";
        public const string SubUVIndex = "SubUVIndex";
        public const string RibbonId = "RibbonId";
        public const string LitColor = "LitColor";

        /// <summary>骨格(EffectSimulation.slang)が読み書きするので、常に保存する属性。</summary>
        public static readonly IReadOnlyList<string> AlwaysStored = new[] { UniqueId, BirthTime, Age, Lifetime };

        public static readonly IReadOnlyList<EffectAttributeDef> All = new EffectAttributeDef[]
        {
            new(UniqueId, EffectValueType.Uint, default, FrameworkManaged: true, Description: "粒の通し番号(乱数の鍵)"),
            new(BirthTime, EffectValueType.Float, default, FrameworkManaged: true, Description: "誕生時刻(Effect 時刻・秒)"),
            new(Age, EffectValueType.Float, default, FrameworkManaged: true, Description: "年齢(秒)。骨格が毎フレーム進める"),
            new(Lifetime, EffectValueType.Float, new Vector4(1f, 0f, 0f, 0f), Description: "寿命(秒)。Age が超えたら消える"),
            new(Position, EffectValueType.Float3, default, Description: "ワールド位置(m)"),
            new(Velocity, EffectValueType.Float3, default, Description: "ワールド速度(m/s)"),
            new(InitialVelocity, EffectValueType.Float3, default, Description: "出生時の速度(Velocity とは別に保持する)"),
            new(Color, EffectValueType.Float4, new Vector4(1f, 1f, 1f, 1f), Description: "リニア RGBA"),
            new(Size, EffectValueType.Float2, new Vector4(0.1f, 0.1f, 0f, 0f), Description: "スプライトの幅・高さ(m)"),
            new(SpriteRotation, EffectValueType.Float, default, Description: "スプライトの回転(ラジアン)"),
            new(Mass, EffectValueType.Float, new Vector4(1f, 0f, 0f, 0f), Description: "質量(kg)"),
            new(SubUVIndex, EffectValueType.Float, default, Description: "フリップブックのコマ(小数は補間)"),
            new(RibbonId, EffectValueType.Uint, default, Description: "帯の番号(Ribbon Renderer。同じ番号の粒を出生順に結ぶ。無ければ全部 1 本)"),
            new(LitColor, EffectValueType.Float4, new Vector4(1f, 1f, 1f, 1f), FrameworkManaged: true,
                Description: "粒ごとの照明の結果(Color × 放射照度。ランタイムの照明カーネルが書く)"),
        };

        private static readonly Dictionary<string, EffectAttributeDef> ByName = BuildIndex();

        public static bool TryGet(string name, out EffectAttributeDef def) => ByName.TryGetValue(name, out def!);

        private static Dictionary<string, EffectAttributeDef> BuildIndex()
        {
            var map = new Dictionary<string, EffectAttributeDef>(StringComparer.Ordinal);
            foreach (EffectAttributeDef def in All)
            {
                map.Add(def.Name, def);
            }
            return map;
        }

        /// <summary>
        /// Part の Renderer が表示値として読む属性(表示バッファに詰める順)。複数の Renderer の要求の和 = Evaluate は 1 回だけ書き、
        /// 各 Renderer はその中から自分の分を読む(Renderer を足しても更新処理は増えない)。無効な Renderer は数えない。
        /// Position / Color / Size / SpriteRotation は常に(統計の読み戻しと組み込みスプライトが使う)。
        /// </summary>
        public static IReadOnlyList<string> RendererAttributes(EffectPart part)
        {
            var list = new List<string> { Position, Color, Size, SpriteRotation };
            List<EffectRenderer> active = part.Renderers.Where(r => r.Enabled).ToList();
            if (active.Any(r => r.Kind == EffectRendererKind.Sprite ? r.Facing == EffectSpriteFacing.Velocity
                : r.Kind == EffectRendererKind.Mesh && r.Orientation == EffectMeshOrientation.Velocity))
            {
                list.Add(Velocity);
            }
            if (active.Any(r => r.Kind == EffectRendererKind.Sprite && r.SubUVColumns * r.SubUVRows > 1))
            {
                list.Add(SubUVIndex); // フリップブックのコマ(書くモジュールが無ければ 0 = 最初のコマ)
            }
            if (active.Any(r => r.Lighting == EffectLightingMode.PerParticle))
            {
                list.Add(LitColor); // 粒ごとの照明の書き先(ランタイムの照明カーネル)
            }
            return list;
        }
    }
}
