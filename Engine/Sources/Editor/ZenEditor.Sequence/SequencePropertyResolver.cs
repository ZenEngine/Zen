using System;
using System.Collections.Generic;
using ZenEditor.Reflection;

namespace ZenEditor.Sequence
{
    /// <summary>Property トラックの参照先(コンポーネント型 / フィールド)がスキーマと照合してどうだったか。</summary>
    public enum SequencePropertyStatus
    {
        /// <summary>現行名で存在し、型も一致。</summary>
        Ok,
        /// <summary>alias(旧名)で解決した = 現行名へ書き換えて保存すべき。</summary>
        Renamed,
        /// <summary>コンポーネント型がスキーマに無い。</summary>
        ComponentMissing,
        /// <summary>フィールドが無い(alias にも無い)。</summary>
        FieldMissing,
        /// <summary>名前はあるが値の型(<see cref="SequenceValueKind"/>)が変わっている。</summary>
        KindMismatch,
    }

    /// <summary>照合結果。<see cref="ComponentType"/>/<see cref="Field"/> は解決後の現行名(解決できなければ入力のまま)。</summary>
    public readonly record struct SequencePropertyResolution(
        SequencePropertyStatus Status,
        string ComponentType,
        string Field,
        SequenceValueKind Kind,
        string? Message)
    {
        public bool IsResolved => Status is SequencePropertyStatus.Ok or SequencePropertyStatus.Renamed;
        /// <summary>cook / 評価に使えるか(型不一致は使えない)。</summary>
        public bool IsUsable => IsResolved;
    }

    /// <summary>
    /// Property トラックの名前をスキーマ(<see cref="TypeRegistry"/>)へ照合する純関数。UI 非依存で、エディタ(行の状態表示・
    /// ロード時の書き換え)と cook(ハッシュ前の解決・警告・脱落)が同じ規則を共有する。
    /// <list type="bullet">
    ///   <item>同一性は名前(エンジンの規約)。リネームは <c>ZNPROPERTY(Alias = 旧名)</c> の alias で読み互換し、現行名へ書き換える。</item>
    ///   <item>型の照合は値の型(float / Vector3 / bool / enum / Color)。名前が同じでも型が変われば不一致 = 使えない。</item>
    /// </list>
    /// </summary>
    public static class SequencePropertyResolver
    {
        public static SequencePropertyResolution Resolve(TypeRegistry registry, string componentType, string field, SequenceValueKind kind)
        {
            if (registry.FindClass(componentType) is not { } cls)
            {
                return new SequencePropertyResolution(SequencePropertyStatus.ComponentMissing, componentType, field, kind,
                    $"コンポーネント '{componentType}' がスキーマにありません。");
            }
            Property? match = null;
            bool renamed = false;
            foreach (Property p in registry.GetAllFields(cls))
            {
                if (p.Name == field) { match = p; renamed = false; break; }
                if (match == null && p.MatchesName(field)) { match = p; renamed = true; }
            }
            if (match == null)
            {
                return new SequencePropertyResolution(SequencePropertyStatus.FieldMissing, componentType, field, kind,
                    $"フィールド '{componentType}.{field}' がありません(alias にも無い)。");
            }
            SequenceValueKind? actual = KindOf(match.Type);
            if (actual == null)
            {
                return new SequencePropertyResolution(SequencePropertyStatus.KindMismatch, componentType, match.Name, kind,
                    $"'{componentType}.{match.Name}' はシーケンスで書ける型ではありません。");
            }
            if (actual.Value != kind)
            {
                return new SequencePropertyResolution(SequencePropertyStatus.KindMismatch, componentType, match.Name, actual.Value,
                    $"'{componentType}.{match.Name}' の型が {kind} から {actual.Value} に変わっています。");
            }
            return new SequencePropertyResolution(renamed ? SequencePropertyStatus.Renamed : SequencePropertyStatus.Ok, componentType, match.Name, kind,
                renamed ? $"'{field}' は '{match.Name}' へ改名されました(保存で確定)。" : null);
        }

        public static SequencePropertyResolution Resolve(TypeRegistry registry, SequencePropertyTrack track) =>
            Resolve(registry, track.ComponentType, track.Field, track.Kind);

        /// <summary>alias で解決した名前をトラックへ書き戻す。書き換えたら true。</summary>
        public static bool ApplyRename(SequencePropertyTrack track, in SequencePropertyResolution resolution)
        {
            if (resolution.Status != SequencePropertyStatus.Renamed) { return false; }
            bool changed = track.ComponentType != resolution.ComponentType || track.Field != resolution.Field;
            track.ComponentType = resolution.ComponentType;
            track.Field = resolution.Field;
            return changed;
        }

        /// <summary>スキーマの型記述 → シーケンスで書ける値の型(書けない型は null)。</summary>
        public static SequenceValueKind? KindOf(ZnTypeRef type)
        {
            switch (type.Kind)
            {
                case TypeKind.Float: return SequenceValueKind.Float;
                case TypeKind.Bool: return SequenceValueKind.Bool;
                case TypeKind.Enum: return SequenceValueKind.Enum;
                case TypeKind.Struct:
                    string id = type.StructId?.Value ?? string.Empty;
                    if (id.Contains("Vector3", StringComparison.Ordinal)) { return SequenceValueKind.Vector3; }
                    if (id.Contains("Color", StringComparison.Ordinal)) { return SequenceValueKind.Color; }
                    return null;
                default:
                    return null;
            }
        }
    }
}
