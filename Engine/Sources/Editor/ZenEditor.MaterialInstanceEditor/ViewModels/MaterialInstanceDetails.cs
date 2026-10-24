using System;
using System.Collections.Generic;
using System.Linq;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Assets;
using ZenEditor.Material;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.Mathematics;
using ZenEditor.Reflection;

namespace ZenEditor.MaterialInstanceEditor.ViewModels
{
    /// <summary>
    /// get/set デリゲートを裏取りにする <see cref="IValueSlot"/>。Child/Element は
    /// read-modify-write(取得した複合値へ書いて親スロットへ書き戻す)なので、
    /// 「Get のたびに新しい値を実体化する」スロットでも子編集が失われない。
    /// </summary>
    internal sealed class DelegateValueSlot : IValueSlot
    {
        private readonly Func<PropertyValue?> _get;
        private readonly Action<PropertyValue> _set;

        public DelegateValueSlot(Func<PropertyValue?> get, Action<PropertyValue> set)
        {
            _get = get;
            _set = set;
        }

        public PropertyValue? Get() => _get();

        public void Set(PropertyValue value) => _set(value);

        public IValueSlot Child(Property field) => new DelegateValueSlot(
            () => (_get() as StructValue)?.Field(field.Name),
            v =>
            {
                if (_get() is StructValue sv)
                {
                    sv.Fields[field.Name] = v;
                    _set(sv);
                }
            });

        public IValueSlot Element(int index) => new DelegateValueSlot(
            () => _get() is ArrayValue a && index >= 0 && index < a.Items.Count ? a.Items[index] : null,
            v =>
            {
                if (_get() is ArrayValue a && index >= 0 && index < a.Items.Count)
                {
                    a.Items[index] = v;
                    _set(a);
                }
            });
    }

    /// <summary>
    /// フィールド名 → スロットの写像で <see cref="IPropertyTarget"/> を満たす編集対象。
    /// Material Instance のパラメータ表(reflection スキーマ由来でない動的集合)を
    /// 詳細パネルに乗せるための裏取り — スロット実体は <see cref="MaterialInstanceRows.Build"/> が組む。
    /// </summary>
    public sealed class MaterialInstanceOverrideTarget : IPropertyTarget
    {
        private readonly Dictionary<string, IValueSlot> _slots = new(StringComparer.Ordinal);

        /// <summary>編集対象(leaf)の id。親ピッカーの customization が「自分自身/循環」を除外するのに使う。</summary>
        public AssetId SelfId { get; internal set; }

        /// <summary>
        /// 親を同期に辿る関数(VM のキャッシュ→ .znasset ヘッダ)。無効 id = 親なし。
        /// 親ピッカーの循環除外(<see cref="MaterialInstanceRows.WouldCreateCycle"/>)に渡す。
        /// </summary>
        public Func<AssetId, AssetId>? ResolveParent { get; internal set; }

        internal void Add(string fieldName, IValueSlot slot) => _slots[fieldName] = slot;

        public IValueSlot Slot(Property field) =>
            _slots.TryGetValue(field.Name, out IValueSlot? slot) ? slot : NullSlot.Instance;

        /// <summary>未登録フィールド(あり得ないが fail-safe)。読みは null・書きは無視。</summary>
        private sealed class NullSlot : IValueSlot
        {
            public static readonly NullSlot Instance = new();

            public PropertyValue? Get() => null;

            public void Set(PropertyValue value)
            {
            }

            public IValueSlot Child(Property field) => this;

            public IValueSlot Element(int index) => this;
        }
    }

    /// <summary>
    /// 孤立 override 行(leaf の override の Guid が実効パラメータ集合に無い = 親側で削除/作り直し)。
    /// cook は警告して無視する(名前で拾い直さない)ので、UI では見せて手で消せるようにする。
    /// </summary>
    public sealed partial class OrphanOverrideRowViewModel : ObservableObject
    {
        private readonly Action _remove;

        public OrphanOverrideRowViewModel(string kind, Guid parameterId, string name, Action remove)
        {
            Kind = kind;
            ParameterId = parameterId;
            Name = name;
            _remove = remove;
        }

        /// <summary>"scalar" / "vector" / "texture"(IParameterNode.ParameterKind と同じ語彙)。</summary>
        public string Kind { get; }

        public Guid ParameterId { get; }

        /// <summary>保存時点の名前コピー(非権威 — 診断表示のためだけに出す)。</summary>
        public string Name { get; }

        [RelayCommand]
        private void Remove() => _remove();
    }

    /// <summary>
    /// 詳細パネル用のパラメータ表の構築(純ロジック・UI 非依存 = ヘッドレステスト可能)。
    /// 実効パラメータ集合は**根マテリアルのグラフ**が定義し、継承値(= 詳細パネルの baseline)は
    /// 「祖先チェーン(leaf を除く)の leaf-wins マージ」。
    ///
    /// <para>
    /// override の表現は UE の Material Instance エディタ同等の「変更行 + Reset」モデル:
    ///  - スロットの Get = leaf の override 実体(あれば)、なければ継承値
    ///  - スロットの Set = 継承値と**異なる**値なら override を upsert、継承値と**同値**なら override を削除
    /// これにより詳細パネルの標準機構(baseline と異なる行 = 変更マーク、Reset = baseline へ Set)だけで
    /// 「override 行の可視化」と「Reset = override 解除(親値へ戻る)」が成立する。checkbox は持たない。
    /// </para>
    /// </summary>
    public static class MaterialInstanceRows
    {
        /// <summary>
        /// 詳細パネルの解決キー(クラス Id)。フィールド集合はアセットごとに動的だが、customization
        /// (<see cref="MaterialInstanceDetailsCustomization"/>)はこの Id に紐づけて 1 回だけ登録する。
        /// </summary>
        public const string ClassId = "MaterialInstance";

        /// <summary>アセットピッカー編集子を差すフィールドの目印(値 = <see cref="ParentPicker"/> 等)。</summary>
        public const string AssetPickerMeta = "AssetPicker";

        public const string ParentPicker = "parent";
        public const string TexturePicker = "texture";

        /// <summary>親参照フィールド名(パラメータではない特別行。VM が組み込む)。</summary>
        public const string ParentFieldName = "Parent";

        private const string ScalarCategory = "Scalars";
        private const string VectorCategory = "Vectors";
        private const string TextureCategory = "Textures";

        /// <summary>フィールド名 = kind + Guid(安定キー)。表示名(DisplayName)は親の現在名に追従する。</summary>
        public static string ScalarFieldName(Guid id) => "scalar:" + id.ToString("N");

        public static string VectorFieldName(Guid id) => "vector:" + id.ToString("N");

        public static string TextureFieldName(Guid id) => "texture:" + id.ToString("N");

        /// <summary>
        /// 詳細パネルへ渡す型カタログ。LinearColor 構造体だけを持つ
        /// (組み込みの LinearColor 編集子が子フィールド R/G/B/A をここから引く)。
        /// </summary>
        public static TypeRegistry Registry { get; } = new("materialinstance", new ZnType[]
        {
            new ZnStruct
            {
                Id = "LinearColor",
                Name = "LinearColor",
                Fields = new[]
                {
                    new Property { Name = "R", Type = ZnTypeRef.Float },
                    new Property { Name = "G", Type = ZnTypeRef.Float },
                    new Property { Name = "B", Type = ZnTypeRef.Float },
                    new Property { Name = "A", Type = ZnTypeRef.Float },
                },
            },
        });

        /// <summary>構築結果。フィールド表 + 編集対象 + baseline(継承値)+ 孤立 override。</summary>
        public sealed class Result
        {
            /// <summary>詳細パネルに出すフィールド(カテゴリ = Scalars/Vectors/Textures)。</summary>
            public List<Property> Fields { get; } = new();

            /// <summary>フィールドの読み書き(override リストへの write-through)。</summary>
            public MaterialInstanceOverrideTarget Target { get; } = new();

            /// <summary>フィールド名 → 継承値(詳細パネルの baseline。変更マーク/Reset の基準)。</summary>
            public Dictionary<string, PropertyValue> Baselines { get; } = new(StringComparer.Ordinal);

            public List<OrphanOverrideRowViewModel> Orphans { get; } = new();
        }

        /// <summary>
        /// <paramref name="chainRootToLeaf"/> は <see cref="MaterialInstanceChain.TryResolve"/> の出力
        /// (根に近い順・末尾 = 編集対象 leaf)。マージ規則を別実装しないため、継承値の計算も
        /// <see cref="MaterialInstanceChain.MergeOverrides"/> を祖先部分列に対して使う。
        /// <paramref name="changed"/> は override リストが実際に変化したときだけ呼ばれる
        /// (所有 VM の dirty + AutoApply の唯一の出口)。
        /// </summary>
        public static Result Build(
            MaterialAsset root, IReadOnlyList<MaterialInstanceAsset> chainRootToLeaf, Action changed)
        {
            MaterialInstanceAsset leaf = chainRootToLeaf[chainRootToLeaf.Count - 1];
            var ancestors = chainRootToLeaf.Take(chainRootToLeaf.Count - 1).ToList();
            MaterialInstanceChain.MergedOverrides inherited = MaterialInstanceChain.MergeOverrides(ancestors);

            var result = new Result();
            MaterialGraph graph = root.ToGraph();

            // カテゴリの並び(Scalars → Vectors → Textures)を固定するため kind 別に集めてから足す。
            var scalars = new List<Property>();
            var vectors = new List<Property>();
            var textures = new List<Property>();

            foreach (MaterialNode node in graph.Nodes)
            {
                switch (node)
                {
                    case ScalarParameterNode scalar:
                        scalars.Add(AddScalar(
                            result, leaf, scalar.ParameterId, scalar.ParameterName,
                            inherited.Scalars.TryGetValue(scalar.ParameterId, out MaterialScalarOverride? s)
                                ? s.Value : scalar.Value,
                            changed));
                        break;
                    case VectorParameterNode vector:
                        vectors.Add(AddVector(
                            result, leaf, vector.ParameterId, vector.ParameterName,
                            inherited.Vectors.TryGetValue(vector.ParameterId, out MaterialVectorOverride? v)
                                ? v.Value : vector.Value,
                            changed));
                        break;
                    case TextureSampleNode texture:
                        textures.Add(AddTexture(
                            result, leaf, texture.ParameterId, texture.ParameterName,
                            inherited.Textures.TryGetValue(texture.ParameterId, out MaterialTextureOverride? t)
                                ? t.Texture.Value : texture.Texture.Value,
                            changed));
                        break;
                }
            }

            // Masked のときだけ生える暗黙スカラ(出力ノードのプロパティ由来・well-known Guid)。
            // cook のパラメータ表と同じ規則なので、Opaque では行を出さない(override しても効かないため)。
            if (graph.Output.BlendMode == MaterialBlendMode.Masked)
            {
                scalars.Add(AddScalar(
                    result, leaf,
                    MaterialParameterIds.OpacityMaskClipValueId, MaterialParameterIds.OpacityMaskClipValueName,
                    inherited.Scalars.TryGetValue(MaterialParameterIds.OpacityMaskClipValueId,
                        out MaterialScalarOverride? clip)
                        ? clip.Value : graph.Output.OpacityMaskClipValue,
                    changed));
            }

            result.Fields.AddRange(scalars);
            result.Fields.AddRange(vectors);
            result.Fields.AddRange(textures);

            CollectOrphans(leaf, result, changed);
            return result;
        }

        // ===== フィールド + スロットの組み立て(kind 別)=====

        private static Property AddScalar(
            Result result, MaterialInstanceAsset leaf, Guid id, string name, float inheritedValue, Action changed)
        {
            string fieldName = ScalarFieldName(id);
            var field = new Property
            {
                Name = fieldName,
                DisplayName = name,
                Category = ScalarCategory,
                Type = ZnTypeRef.Float,
            };
            result.Baselines[fieldName] = new ScalarValue((double)inheritedValue);
            result.Target.Add(fieldName, new DelegateValueSlot(
                () => new ScalarValue(
                    (double)(leaf.ScalarOverrides.FirstOrDefault(o => o.ParameterId == id)?.Value
                             ?? inheritedValue)),
                value =>
                {
                    if (value is not ScalarValue scalar)
                    {
                        return;
                    }
                    float v = (float)scalar.AsDouble();
                    MaterialScalarOverride? entry =
                        leaf.ScalarOverrides.FirstOrDefault(o => o.ParameterId == id);
                    if (v == inheritedValue)
                    {
                        // 継承値と同値 = override 不要(Reset はここを通る)。
                        if (entry != null)
                        {
                            leaf.ScalarOverrides.Remove(entry);
                            changed();
                        }
                        return;
                    }
                    if (entry == null)
                    {
                        leaf.ScalarOverrides.Add(new MaterialScalarOverride
                        {
                            ParameterId = id,
                            ParameterName = name,
                            Value = v,
                        });
                    }
                    else
                    {
                        if (entry.Value == v && entry.ParameterName == name)
                        {
                            return;
                        }
                        entry.Value = v;
                        entry.ParameterName = name; // 非権威コピーを現在名へ(親のリネーム追従)
                    }
                    changed();
                }));
            return field;
        }

        private static Property AddVector(
            Result result, MaterialInstanceAsset leaf, Guid id, string name, LinearColor inheritedValue,
            Action changed)
        {
            string fieldName = VectorFieldName(id);
            var field = new Property
            {
                Name = fieldName,
                DisplayName = name,
                Category = VectorCategory,
                Type = ZnTypeRef.Struct("LinearColor"),
            };
            result.Baselines[fieldName] = ColorStruct(inheritedValue);

            LinearColor Effective() =>
                leaf.VectorOverrides.FirstOrDefault(o => o.ParameterId == id)?.Value ?? inheritedValue;

            result.Target.Add(fieldName, new DelegateValueSlot(
                () => ColorStruct(Effective()),
                value =>
                {
                    if (value is not StructValue sv)
                    {
                        return;
                    }
                    // 欠けた成分(部分的なペースト等)は現在の実効値で補う。
                    LinearColor v = ColorFrom(sv, Effective());
                    MaterialVectorOverride? entry =
                        leaf.VectorOverrides.FirstOrDefault(o => o.ParameterId == id);
                    if (v == inheritedValue)
                    {
                        if (entry != null)
                        {
                            leaf.VectorOverrides.Remove(entry);
                            changed();
                        }
                        return;
                    }
                    if (entry == null)
                    {
                        leaf.VectorOverrides.Add(new MaterialVectorOverride
                        {
                            ParameterId = id,
                            ParameterName = name,
                            Value = v,
                        });
                    }
                    else
                    {
                        if (entry.Value == v && entry.ParameterName == name)
                        {
                            return;
                        }
                        entry.Value = v;
                        entry.ParameterName = name;
                    }
                    changed();
                }));
            return field;
        }

        private static Property AddTexture(
            Result result, MaterialInstanceAsset leaf, Guid id, string name, AssetId inheritedValue, Action changed)
        {
            string fieldName = TextureFieldName(id);
            var field = new Property
            {
                Name = fieldName,
                DisplayName = name,
                Category = TextureCategory,
                Type = ZnTypeRef.String, // 値 = AssetId 文字列(編集子はメタでアセットピッカーに差し替わる)
                Meta = new Dictionary<string, string> { [AssetPickerMeta] = TexturePicker },
            };
            result.Baselines[fieldName] = new ScalarValue(IdString(inheritedValue));
            result.Target.Add(fieldName, new DelegateValueSlot(
                () => new ScalarValue(IdString(
                    leaf.TextureOverrides.FirstOrDefault(o => o.ParameterId == id)?.Texture.Value
                    ?? inheritedValue)),
                value =>
                {
                    if (value is not ScalarValue scalar)
                    {
                        return;
                    }
                    AssetId v = AssetId.TryParse(scalar.AsString(), out AssetId parsed) ? parsed : AssetId.Empty;
                    MaterialTextureOverride? entry =
                        leaf.TextureOverrides.FirstOrDefault(o => o.ParameterId == id);
                    if (v == inheritedValue)
                    {
                        if (entry != null)
                        {
                            leaf.TextureOverrides.Remove(entry);
                            changed();
                        }
                        return;
                    }
                    if (entry == null)
                    {
                        leaf.TextureOverrides.Add(new MaterialTextureOverride
                        {
                            ParameterId = id,
                            ParameterName = name,
                            Texture = (HardAssetId<Texture2DAsset>)v,
                        });
                    }
                    else
                    {
                        if (entry.Texture.Value == v && entry.ParameterName == name)
                        {
                            return;
                        }
                        entry.Texture = (HardAssetId<Texture2DAsset>)v;
                        entry.ParameterName = name;
                    }
                    changed();
                }));
            return field;
        }

        // ===== 値変換 =====

        private static string IdString(AssetId id) => id.IsValid ? id.ToString() : string.Empty;

        /// <summary>LinearColor → StructValue(R/G/B/A)。スロット/baseline/テストの共通表現。</summary>
        public static StructValue ColorStruct(LinearColor c)
        {
            var sv = new StructValue();
            sv.Fields["R"] = new ScalarValue((double)c.R);
            sv.Fields["G"] = new ScalarValue((double)c.G);
            sv.Fields["B"] = new ScalarValue((double)c.B);
            sv.Fields["A"] = new ScalarValue((double)c.A);
            return sv;
        }

        internal static LinearColor ColorFrom(StructValue sv, LinearColor fallback)
        {
            float Read(string name, float def) =>
                sv.Field(name) is ScalarValue s ? (float)s.AsDouble() : def;
            return new LinearColor(
                Read("R", fallback.R), Read("G", fallback.G), Read("B", fallback.B), Read("A", fallback.A));
        }

        // 実効集合(kind 別 — 同じ Guid でも kind が違えば別物。cook の kind 照合と同じ扱い)に
        // 無い leaf override を孤立として列挙する。Remove はリストから実体を消すだけ。
        private static void CollectOrphans(MaterialInstanceAsset leaf, Result result, Action changed)
        {
            var known = new HashSet<string>(result.Fields.Select(f => f.Name), StringComparer.Ordinal);

            foreach (MaterialScalarOverride over in
                leaf.ScalarOverrides.Where(o => !known.Contains(ScalarFieldName(o.ParameterId))))
            {
                Guid id = over.ParameterId;
                result.Orphans.Add(new OrphanOverrideRowViewModel("scalar", id, over.ParameterName, () =>
                {
                    leaf.ScalarOverrides.RemoveAll(o => o.ParameterId == id);
                    changed();
                }));
            }
            foreach (MaterialVectorOverride over in
                leaf.VectorOverrides.Where(o => !known.Contains(VectorFieldName(o.ParameterId))))
            {
                Guid id = over.ParameterId;
                result.Orphans.Add(new OrphanOverrideRowViewModel("vector", id, over.ParameterName, () =>
                {
                    leaf.VectorOverrides.RemoveAll(o => o.ParameterId == id);
                    changed();
                }));
            }
            foreach (MaterialTextureOverride over in
                leaf.TextureOverrides.Where(o => !known.Contains(TextureFieldName(o.ParameterId))))
            {
                Guid id = over.ParameterId;
                result.Orphans.Add(new OrphanOverrideRowViewModel("texture", id, over.ParameterName, () =>
                {
                    leaf.TextureOverrides.RemoveAll(o => o.ParameterId == id);
                    changed();
                }));
            }
        }

        /// <summary>
        /// 親ピッカーの循環判定: <paramref name="candidateParent"/> から親を遡って自分に到達するか。
        /// <paramref name="parentOf"/> は「その id の親(無ければ <see cref="AssetId.Empty"/>)」。
        /// 上限超過は循環扱い(保守的 — 選ばせてから cook で失敗させるより弾く)。
        /// </summary>
        public static bool WouldCreateCycle(
            AssetId candidateParent, AssetId selfId, Func<AssetId, AssetId> parentOf, int depthCap = 64)
        {
            AssetId current = candidateParent;
            for (int depth = 0; current.IsValid; ++depth)
            {
                if (current == selfId)
                {
                    return true;
                }
                if (depth >= depthCap)
                {
                    return true;
                }
                current = parentOf(current);
            }
            return false;
        }
    }
}
