using System;
using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Reflection;

namespace ZenEditor.DetailPanel
{
    /// <summary>行ビルドに必要な依存と、変更時の再構築要求(任意で展開させたいキー付き)。</summary>
    public sealed class DetailRowContext
    {
        public required TypeRegistry Registry { get; init; }
        public required IPropertyEditorRegistry Editors { get; init; }

        /// <summary>ドキュメント変更後に全体を作り直す。引数のキーは強制展開したい行(配列追加時など)。</summary>
        public required Action<string?> RequestRebuild { get; init; }

        /// <summary>Undo/Redo サービス(注入されていれば編集を記録)。</summary>
        public IUndoRedo? Undo { get; init; }

        /// <summary>いずれかのプロパティ値が編集されたとき(構造の作り直しは伴わない)。ホストのライブ反映用。</summary>
        public Action? ValueChanged { get; init; }

        /// <summary>
        /// 「元の値」の供給元(トップレベルのフィールド単位)。<c>IsModified</c>(= 変更マーク)と Reset の基準になる。
        ///
        /// <para>
        /// 未注入なら基準は**スキーマ既定**(C++ の初期化子)。Prefab インスタンスを編集しているときは
        /// **テンプレートの値**を返す実装を挿すことで、行が「上書きされている」ことを示し、Reset が
        /// "Revert to Prefab" になる(基盤は Prefab を知らないまま)。
        /// </para>
        ///
        /// <para>ネストした struct / 配列要素の基準は、返した値を同じ経路で辿って導出する。
        /// 複数選択では基準が定まらないので呼ばれない。</para>
        /// </summary>
        public Func<IPropertyTarget, Property, PropertyValue?>? Baseline { get; init; }

        /// <summary>
        /// 「このプロパティは**上書きとして記録されているか**」の供給元(パスは <see cref="PropertyHandle.Path"/>)。
        /// 非 null を返す対象では、変更マークは値の比較ではなくこの答えで決まる ── 値を元と同じに戻しても、明示的に
        /// 戻す(<see cref="Revert"/>)まで上書きは上書きのまま。null = 上書きの概念を持たない対象(従来どおり値比較)。
        /// </summary>
        public Func<IPropertyTarget, string, bool?>? IsOverridden { get; init; }

        /// <summary>
        /// Reset(元の値へ戻す)の実行をホストに包ませる。第 3 引数が「値を基準へ書き戻す」本体で、ホストはその前後で
        /// 上書きの記録を外す。未設定なら本体だけが走る。
        /// </summary>
        public Action<IPropertyTarget, string, Action>? Revert { get; init; }

        /// <summary>
        /// 行を出すかの絞り込み(null = 全部出す)。トップレベルにも struct の子にも効く。判定はパス
        /// (<see cref="PropertyHandle.Path"/>、例 <c>_layoutParams.gridRow</c>)で行えばよい。
        /// 「親によって意味が変わるフィールド」を文脈で隠す用途(UI レイアウトの Slot 等)。基盤は文脈を知らない。
        /// </summary>
        public Func<PropertyHandle, bool>? PropertyFilter { get; init; }
    }

    /// <summary>
    /// クラス + ドキュメントから DetailRow ツリーを組む。カテゴリでグルーピングし、
    /// struct/array は子行へ展開する。配列は Add/要素 Remove、各プロパティは Reset を持つ。
    /// </summary>
    public static class DetailRowBuilder
    {
        /// <summary>単一オブジェクト用(その全フィールドを表示)。</summary>
        public static List<DetailRow> Build(DetailRowContext ctx, ZnClass cls, IPropertyTarget target) =>
            Build(ctx, ctx.Registry.GetAllFields(cls), new[] { target });

        /// <summary>複数オブジェクト用。共通フィールド + N 個の対象から組む。
        /// <paramref name="keyPrefix"/> は展開状態の復元キーの名前空間(コンポーネント別にカテゴリ名の衝突を避ける)。
        /// <paramref name="depth"/> はカテゴリ見出しの深さ(コンポーネント見出しの下にネストするとき +1)。</summary>
        public static List<DetailRow> Build(
            DetailRowContext ctx, IReadOnlyList<Property> fields, IReadOnlyList<IPropertyTarget> targets,
            string keyPrefix = "", int depth = 0)
        {
            var categories = new List<DetailRow>();
            var byCategory = new Dictionary<string, DetailRow>();

            foreach (Property p in fields)
            {
                string cat = string.IsNullOrEmpty(p.Category) ? "General" : p.Category;
                if (!byCategory.TryGetValue(cat, out DetailRow? catRow))
                {
                    catRow = new DetailRow
                    {
                        Kind = DetailRowKind.CategoryHeader,
                        Depth = depth,
                        Header = cat,
                        IsExpandable = true,
                        IsExpanded = true,
                        Key = keyPrefix + "#" + cat,
                    };
                    byCategory[cat] = catRow;
                    categories.Add(catRow);
                }

                var slots = new IValueSlot[targets.Count];
                for (int i = 0; i < targets.Count; i++)
                {
                    slots[i] = targets[i].Slot(p);
                }
                var handle = new PropertyHandle(ctx.Registry, p, slots,
                    ctx.Undo, () => ctx.RequestRebuild(null));
                if (ctx.PropertyFilter is { } filter && !filter(handle))
                {
                    continue;
                }
                if (ctx.ValueChanged is { } onChanged)
                {
                    handle.Changed += onChanged; // 値編集をホストへライブ通知(子 struct の変更も親へ伝播済み)
                }
                // 基準値は単一選択のときだけ意味を持つ(複数選択では「元の値」が定まらない)。
                // **その都度引く**(行を組んだ時点の値を抱えない): Prefab のテンプレート値は行が生きている間に変わる
                // (テンプレート編集の伝播は値の再読込だけで行を作り直さない)。抱えると Reset が古い値へ戻してしまう。
                Func<PropertyValue?>? baseline = null;
                if (targets.Count == 1 && ctx.Baseline is { } resolve)
                {
                    IPropertyTarget baselineTarget = targets[0];
                    baseline = () => resolve(baselineTarget, p);
                }
                catRow.Children.Add(BuildProperty(
                    ctx, handle, depth: depth + 1, parentKey: catRow.Key, baseline: baseline,
                    target: targets.Count == 1 ? targets[0] : null));
            }
            // 絞り込みで行が 1 つも残らなかったカテゴリは見出しごと出さない(customization 経路と同じ扱い)。
            categories.RemoveAll(catRow => catRow.Children.Count == 0);
            foreach (DetailRow catRow in categories)
            {
                ApplyEditConditions(catRow.Children);
            }

            return categories;
        }

        /// <summary>
        /// 兄弟行の編集条件(EditCondition)を結ぶ。条件の bool が InlineEditConditionToggle なら、その bool の行を消して
        /// 値の行の左へチェックボックスとして埋め込む(UE の InlineEditConditionToggle)。そうでなければ値の行の
        /// 編集子を条件で有効/無効にするだけ(bool の行は残る)。条件は**同じ親の兄弟**に限る(スキーマの契約と同じ)。
        /// </summary>
        private static void ApplyEditConditions(List<DetailRow> siblings)
        {
            var byName = new Dictionary<string, DetailRow>(StringComparer.Ordinal);
            foreach (DetailRow row in siblings)
            {
                if (row.Handle is { } h)
                {
                    byName[h.Desc.Name] = row;
                }
            }
            var consumed = new HashSet<DetailRow>();
            foreach (DetailRow row in siblings)
            {
                if (row.Handle is not { } handle || handle.Desc.EditCondition is not { } conditionName)
                {
                    continue;
                }
                if (!byName.TryGetValue(conditionName, out DetailRow? conditionRow) || conditionRow.Handle is not { } condition
                    || condition.Desc.Type.Kind != TypeKind.Bool)
                {
                    continue; // 参照先が無い / bool でない(HeaderTool が弾くのでスキーマ経由では来ないが、C# 側の型でも守る)
                }
                bool inline = (condition.Desc.Flags & PropertyFlags.InlineEditConditionToggle) != 0;
                row.ConditionHandle = condition;

                void Recompute() => row.IsConditionMet = condition.HasMultipleValues() || condition.GetBool();
                Recompute();
                condition.Changed += Recompute;
                condition.ExternalChanged += Recompute;

                if (inline && !condition.ReadOnly)
                {
                    row.ConditionToggle = MakeConditionToggle(condition);
                    consumed.Add(conditionRow); // 埋め込んだ bool の行は出さない
                }
            }
            siblings.RemoveAll(consumed.Contains);
        }

        /// <summary>埋め込みチェックボックス(条件の bool 行の編集子と同じ結線: Set は Undo 付き、外部変更で再読込)。</summary>
        private static Control MakeConditionToggle(PropertyHandle condition)
        {
            bool multi = condition.HasMultipleValues();
            var checkBox = new CheckBox
            {
                IsThreeState = multi,
                IsChecked = multi ? (bool?)null : condition.GetBool(),
                Classes = { "editor" },
                VerticalAlignment = VerticalAlignment.Center,
                Margin = new Thickness(0, 0, 4, 0),
            };
            ToolTip.SetTip(checkBox, condition.Desc.EffectiveDisplayName);
            checkBox.IsCheckedChanged += (_, _) =>
            {
                if (checkBox.IsChecked is bool b)
                {
                    condition.SetBool(b);
                    checkBox.IsThreeState = false;
                }
            };
            condition.ExternalChanged += () =>
            {
                bool m = condition.HasMultipleValues();
                checkBox.IsThreeState = m;
                checkBox.IsChecked = m ? null : condition.GetBool();
            };
            return new LayoutTransformControl { Child = checkBox, Classes = { "editor" } };
        }

        /// <summary>
        /// customization 適用済みレイアウト(<see cref="Customization.DetailLayout"/>)から組む。
        /// カテゴリの Key は<b>内部名</b>・Header は表示名(改名しても展開状態が保たれる)。
        /// プロパティのハンドルはレイアウトの共有表から引く(customization の GetProperty と同一インスタンス)。
        /// customization が何も編集していなければ、既存オーバーロードと同一のツリーになる。
        /// </summary>
        public static List<DetailRow> Build(
            DetailRowContext ctx, Customization.DetailLayout layout, string keyPrefix = "", int depth = 0)
        {
            var categories = new List<DetailRow>();
            foreach (Customization.CategorySpec spec in layout.Categories)
            {
                var catRow = new DetailRow
                {
                    Kind = DetailRowKind.CategoryHeader,
                    Depth = depth,
                    Header = spec.DisplayName,
                    IsExpandable = true,
                    IsExpanded = spec.InitiallyExpanded,
                    Key = keyPrefix + "#" + spec.Name, // 内部名(表示名の変更で展開状態を失わない)
                };

                foreach (Customization.LayoutItem item in spec.Items)
                {
                    if (item.Property is { } p)
                    {
                        // ハンドルはレイアウトの共有表から(Freeze 済みなので可視プロパティは必ず在る)。
                        PropertyHandle handle = layout.GetHandle(p.Name)
                            ?? throw new InvalidOperationException($"layout に '{p.Name}' のハンドルがありません。");
                        if (ctx.PropertyFilter is { } filter && !filter(handle))
                        {
                            continue;
                        }
                        Func<PropertyValue?>? baseline = null;
                        if (layout.Targets.Count == 1 && ctx.Baseline is { } resolve)
                        {
                            IPropertyTarget baselineTarget = layout.Targets[0];
                            baseline = () => resolve(baselineTarget, p);
                        }
                        catRow.Children.Add(BuildProperty(
                            ctx, handle, depth: depth + 1, parentKey: catRow.Key, baseline: baseline,
                            target: layout.Targets.Count == 1 ? layout.Targets[0] : null));
                    }
                    else if (item.Custom is { } custom)
                    {
                        catRow.Children.Add(new DetailRow
                        {
                            Kind = DetailRowKind.Custom,
                            Depth = depth + 1,
                            Header = custom.Header,
                            // "@custom:" 接頭辞はプロパティ名と衝突しない(展開キーの名前空間分離)。
                            Key = catRow.Key + "/@custom:" + custom.Key,
                            NameContent = custom.NameContent,
                            Editor = custom.ValueContent, // 値列は既存の Editor スロットを流用
                            WholeRowContent = custom.WholeRowContent,
                            FilterText = custom.FilterText,
                            Handle = custom.Handle,
                        });
                    }
                }

                if (catRow.Children.Count > 0)
                {
                    ApplyEditConditions(catRow.Children);
                    categories.Add(catRow);
                }
            }
            return categories;
        }

        private static DetailRow BuildProperty(
            DetailRowContext ctx, PropertyHandle handle, int depth, string parentKey, Func<PropertyValue?>? baseline = null,
            IPropertyTarget? target = null)
        {
            TypeKind kind = handle.Desc.Type.Kind;
            bool isArray = kind is TypeKind.Array or TypeKind.Set;
            // 配列の要素編集・展開は単一選択時のみ(複数選択では曖昧なため畳む)。
            bool singleArray = isArray && handle.TargetCount == 1;

            // 専用エディタを持つ struct(Vector3/Color 等)はインライン葉。無ければ container は展開行。
            Control? editor = ctx.Editors.Create(handle);
            bool structExpandable = kind == TypeKind.Struct && editor == null;
            bool expandable = singleArray || structExpandable;
            string key = parentKey + "/" + handle.Desc.Name;

            var row = new DetailRow
            {
                Kind = DetailRowKind.Property,
                Depth = depth,
                Header = handle.Desc.EffectiveDisplayName,
                Handle = handle,
                Key = key,
                IsExpandable = expandable,
                IsExpanded = expandable, // 展開 struct も配列も既定展開(UE/Unity 同形: 後から開く手間を省く)
                Editor = editor ?? ElementTitle(handle),
            };

            // どのプロパティも「元の値へ戻す」を持てる。元の値と異なるときだけ Reset を見せる。
            // 基準は ①ホストが注入した baseline(Prefab のテンプレート値など)→ ②スキーマ既定(C++ の初期化子)
            // → ③型のゼロ値、の順。②を飛ばすと scale の Reset が (1,1,1) ではなく (0,0,0) になる。
            PropertyValue fallback = handle.Desc.Default?.Clone()
                ?? DefaultValues.ForType(ctx.Registry, handle.Desc.Type);
            PropertyValue Origin() => baseline?.Invoke() ?? fallback;

            if (!handle.ReadOnly)
            {
                // 「いずれかの対象が基準と異なる」で判定する。Get()(先頭対象の代表値)との比較だと、
                // 複数選択で 2 番目以降だけが変更されているとき変更マーク/Reset が出ない。
                // 上書きを明示的に記録するホスト(Prefab インスタンス)では、その記録が真実。無ければ値の比較。
                void Recompute() => row.IsModified =
                    (target != null ? ctx.IsOverridden?.Invoke(target, handle.Path) : null)
                    ?? handle.AnyDiffersFrom(Origin());
                Recompute();
                handle.Changed += Recompute;
                handle.ExternalChanged += Recompute;

                row.ResetAction = () =>
                {
                    void WriteBack() => handle.Set(Origin().Clone());
                    if (target != null && ctx.Revert is { } revert)
                    {
                        revert(target, handle.Path, WriteBack);
                    }
                    else
                    {
                        WriteBack();
                    }
                    ctx.RequestRebuild(null);
                };
            }

            if (singleArray)
            {
                ZnTypeRef elemType = handle.Desc.Type.Element!;

                // 配列を取得 → 変更 → スロットへ書き戻す(native でも document でも正しく反映)。
                void Mutate(Action<ArrayValue> change, string? expandKey)
                {
                    if (handle.AsArray() is { } av)
                    {
                        var edited = (ArrayValue)av.Clone();
                        change(edited);
                        handle.Set(edited);
                        ctx.RequestRebuild(expandKey);
                    }
                }

                row.AddAction = () => Mutate(
                    av => av.Items.Add(DefaultValues.ForType(ctx.Registry, elemType)), key);
                row.ClearAction = () => Mutate(av => av.Items.Clear(), null);

                // 同配列内の from→to 移動(insert-before セマンティクス)。全要素行で共有。
                void Move(int from, int to) => Mutate(av =>
                {
                    if (from < 0 || from >= av.Items.Count) { return; }
                    PropertyValue item = av.Items[from];
                    av.Items.RemoveAt(from);
                    int dest = to > from ? to - 1 : to;
                    av.Items.Insert(System.Math.Clamp(dest, 0, av.Items.Count), item);
                }, key);

                int index = 0;
                foreach (PropertyHandle child in handle.Children())
                {
                    int captured = index++;
                    // 要素の基準は「元の配列の同じ位置」。長さが違えば基準なし(= スキーマ既定へ縮退)。
                    Func<PropertyValue?>? elementBaseline = baseline == null
                        ? null
                        : () => baseline() is ArrayValue baseArray && captured < baseArray.Items.Count
                            ? baseArray.Items[captured]
                            : null;
                    DetailRow elementRow = BuildProperty(ctx, child, depth + 1, key, elementBaseline, target);
                    elementRow.IsArrayElement = true;
                    elementRow.ElementIndex = captured;
                    elementRow.ArrayKey = key;
                    elementRow.MoveElement = Move;
                    elementRow.RemoveAction = () => Mutate(av =>
                    {
                        if (captured < av.Items.Count) { av.Items.RemoveAt(captured); }
                    }, key);
                    elementRow.InsertAction = () => Mutate(av =>
                    {
                        int at = System.Math.Clamp(captured, 0, av.Items.Count);
                        av.Items.Insert(at, DefaultValues.ForType(ctx.Registry, elemType));
                    }, key);
                    elementRow.DuplicateAction = () => Mutate(av =>
                    {
                        if (captured < av.Items.Count) { av.Items.Insert(captured + 1, av.Items[captured].Clone()); }
                    }, key);
                    elementRow.RowMenu = BuildElementMenu(elementRow);
                    row.Children.Add(elementRow);
                }
            }
            else if (structExpandable)
            {
                foreach (PropertyHandle child in handle.Children())
                {
                    if (ctx.PropertyFilter is { } filter && !filter(child))
                    {
                        continue;
                    }
                    // struct の子の基準は「元の struct の同名フィールド」。
                    string childName = child.Desc.Name;
                    Func<PropertyValue?>? childBaseline = baseline == null
                        ? null
                        : () => (baseline() as StructValue)?.Field(childName);
                    row.Children.Add(BuildProperty(ctx, child, depth + 1, key, childBaseline, target));
                }
                ApplyEditConditions(row.Children);
            }

            return row;
        }

        /// <summary>配列要素行の「⋯」ボタン。押すと 挿入/複製/削除 のメニューを出す。</summary>
        private static Control BuildElementMenu(DetailRow elementRow)
        {
            var insert = new MenuItem { Header = "挿入" };
            insert.Click += (_, _) => elementRow.InsertAction?.Invoke();

            var duplicate = new MenuItem { Header = "複製" };
            duplicate.Click += (_, _) => elementRow.DuplicateAction?.Invoke();

            var delete = new MenuItem { Header = "削除" };
            delete.Click += (_, _) => elementRow.RemoveAction?.Invoke();

            var flyout = new MenuFlyout();
            flyout.Items.Add(new ZenEditor.UI.MenuSectionHeader("配列の要素")); // 右クリックメニュー共通の見出し
            flyout.Items.Add(insert);
            flyout.Items.Add(duplicate);
            flyout.Items.Add(delete);

            var button = new Button
            {
                Content = "⋯", // ⋯
                Flyout = flyout,
            };
            button.Classes.Add("rowbtn");
            return button;
        }
        /// <summary>
        /// 配列要素(struct)のタイトル(親配列のメタ TitleProperty = [TitleProperty])を値の列に薄く出す。
        /// 名前列は番号 [i] のまま = 名前列の幅で切れない(UE の TitleProperty と同じ配置)。
        /// </summary>
        private static Control? ElementTitle(PropertyHandle handle)
        {
            if (handle.Desc.GetMeta(PropertyHandle.ElementTitleMeta) is not { Length: > 0 } title)
            {
                return null;
            }
            var text = new TextBlock
            {
                Text = title,
                VerticalAlignment = Avalonia.Layout.VerticalAlignment.Center,
                TextTrimming = Avalonia.Media.TextTrimming.CharacterEllipsis,
                IsHitTestVisible = false,
            };
            text.Classes.Add("dim");
            if (Avalonia.Application.Current?.TryFindResource("ZenTextDimBrush", out object? brush) == true && brush is Avalonia.Media.IBrush dim)
            {
                text.Foreground = dim;
            }
            return text;
        }
    }
}
