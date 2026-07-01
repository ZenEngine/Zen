using System;
using System.Collections.Generic;
using Avalonia.Controls;
using ZenEditor.Core.Services;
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
        public IUndoService? Undo { get; init; }

        /// <summary>いずれかのプロパティ値が編集されたとき(構造の作り直しは伴わない)。ホストのライブ反映用。</summary>
        public Action? ValueChanged { get; init; }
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
                if (ctx.ValueChanged is { } onChanged)
                {
                    handle.Changed += onChanged; // 値編集をホストへライブ通知(子 struct の変更も親へ伝播済み)
                }
                catRow.Children.Add(BuildProperty(ctx, handle, depth: depth + 1, parentKey: catRow.Key));
            }

            return categories;
        }

        private static DetailRow BuildProperty(DetailRowContext ctx, PropertyHandle handle, int depth, string parentKey)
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
                IsExpanded = structExpandable, // 展開 struct は既定展開、配列は畳む
                Editor = editor,
            };

            // どのプロパティも「既定へ戻す」を持てる。既定値と異なるときだけ Reset を見せる。
            if (!handle.ReadOnly)
            {
                PropertyValue baseline = DefaultValues.ForType(ctx.Registry, handle.Desc.Type);
                void Recompute() => row.IsModified = !PropertyValueComparer.Equal(handle.Get(), baseline);
                Recompute();
                handle.Changed += Recompute;

                row.ResetAction = () =>
                {
                    handle.Set(DefaultValues.ForType(ctx.Registry, handle.Desc.Type));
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
                        change(av);
                        handle.CommitArray(av);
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
                    DetailRow elementRow = BuildProperty(ctx, child, depth + 1, key);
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
                    row.Children.Add(BuildProperty(ctx, child, depth + 1, key));
                }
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
    }
}
