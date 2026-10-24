using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.UndoRedo;
using ZenEditor.Reflection;

namespace ZenEditor.DetailPanel
{
    /// <summary>
    /// 1プロパティの編集ハンドル。複数選択に対応し、N 個の対象スロット(<see cref="IValueSlot"/>)を束ねる。
    /// 裏取り(C# リフレクション or スキーマ)はスロットが吸収するので、ここは値の読み書き・Undo・子展開だけを担う。
    /// <see cref="Set"/> はスナップショット(Clone)で Undo を記録する(<see cref="IUndoRedo"/> 注入時)。
    /// </summary>
    public sealed class PropertyHandle
    {
        private readonly IValueSlot[] _slots;
        private readonly PropertyHandle? _parent;
        private readonly IUndoRedo? _undo;
        private readonly Action? _refresh;
        private readonly PropertyEditSession _edit;

        public PropertyHandle(
            TypeRegistry registry, Property desc, IValueSlot[] slots,
            IUndoRedo? undo = null, Action? refresh = null, PropertyHandle? parent = null)
        {
            Registry = registry;
            Desc = desc;
            _slots = slots;
            _undo = undo;
            _refresh = refresh;
            _parent = parent;
            _edit = new PropertyEditSession(slots, undo, "Edit " + desc.EffectiveDisplayName,
                origin => Notify(origin == UndoOrigin.Edit ? null : refresh));
        }

        /// <summary>単一対象用の簡易コンストラクタ。</summary>
        public PropertyHandle(TypeRegistry registry, Property desc, IValueSlot slot)
            : this(registry, desc, new[] { slot })
        {
        }

        public TypeRegistry Registry { get; }
        public Property Desc { get; }

        /// <summary>
        /// 対象(コンポーネント等)の直下フィールドからこのハンドルまでの**葉のパス**(<c>_translation._x</c> /
        /// <c>_materials[0]</c>)。配列要素のハンドルは名前が <c>[i]</c> なので区切りなしで連結する。
        /// ホストが「このプロパティは上書きされているか」を引くためのキー。
        /// </summary>
        public string Path => _parent == null
            ? Desc.Name
            : Desc.Name.StartsWith('[') ? _parent.Path + Desc.Name : _parent.Path + "." + Desc.Name;

        /// <summary>束ねている対象の数(複数選択数)。</summary>
        public int TargetCount => _slots.Length;

        /// <summary>編集ジェスチャを束ねるための Undo サービス(注入されていれば)。</summary>
        public IUndoRedo? Undo => _undo;

        /// <summary>値が変わったとき(自分の Set もしくは子の変更)。</summary>
        public event Action? Changed;

        /// <summary>
        /// モデル(文書)側で値が変わったとき(ギズモ・Undo / Redo・外からの操作・このハンドル自身の編集の確定後の再読込)。
        /// 編集子はスロットを読み直して表示だけ更新する(モデル駆動。値が同じでも来るので重い処理は値で比べて守る)。
        /// <see cref="Changed"/> は「このハンドルからのユーザー編集」の合図で、ホストへのライブ通知に使う。
        /// </summary>
        public event Action? ExternalChanged;

        /// <summary>外部変更を編集子へ通知する(行ツリーは作り直さない)。発火元は DetailPanelViewModel.RefreshValues。</summary>
        public void NotifyExternalChanged() => ExternalChanged?.Invoke();

        public bool ReadOnly => Desc.HasFlag(PropertyFlags.ReadOnly) || Desc.HasFlag(PropertyFlags.EditConst);

        public PropertyValue? Get() => _slots.Length > 0 ? _slots[0].Get() : null;

        /// <summary>
        /// **いずれかの**対象が基準値と異なるか。行の変更マーク(IsModified)/Reset 表示の判定に使う。
        /// <see cref="Get"/> は代表値(先頭対象)しか返さないため、複数選択で 2 番目以降だけが
        /// 変更されているケースは Get 比較では検出できない — こちらを使うこと。
        /// </summary>
        public bool AnyDiffersFrom(PropertyValue origin)
        {
            foreach (IValueSlot slot in _slots)
            {
                if (!PropertyValueComparer.Equal(slot.Get(), origin))
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>複数対象で値が一致しない(「複数の値」表示)。最初の相違で早期終了。</summary>
        public bool HasMultipleValues()
        {
            if (_slots.Length <= 1)
            {
                return false;
            }
            PropertyValue? first = _slots[0].Get();
            for (int i = 1; i < _slots.Length; i++)
            {
                if (!PropertyValueComparer.Equal(first, _slots[i].Get()))
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>共通の値編集セッションで適用・記録・通知を行う。</summary>
        public void Set(PropertyValue value) => _edit.Set(value);

        /// <summary>スクラブ等を開始する。変更は即時記録され、確定時に1操作にまとまる。</summary>
        public void BeginLiveEdit() => _edit.BeginLiveEdit();

        /// <summary>ライブ編集を1操作として確定する。</summary>
        public void EndLiveEdit() => _edit.EndLiveEdit();

        /// <summary>ライブ編集を開始時の値へ戻す。既存のRedo履歴も維持する。</summary>
        public void CancelLiveEdit() => _edit.CancelLiveEdit();

        private void Notify(Action? refresh = null)
        {
            List<Exception>? failures = null;
            for (PropertyHandle? handle = this; handle != null; handle = handle._parent)
            {
                Dispatch(handle.Changed);
            }
            Dispatch(refresh);
            if (failures != null)
            {
                throw new AggregateException("Property change observer failed.", failures);
            }

            void Dispatch(Action? observers)
            {
                if (observers == null)
                {
                    return;
                }
                foreach (Action observer in observers.GetInvocationList())
                {
                    try
                    {
                        observer();
                    }
                    catch (Exception error)
                    {
                        (failures ??= new List<Exception>()).Add(error);
                    }
                }
            }
        }

        // ---- スカラ型付きアクセサ(代表値 get / 全対象 set) ----
        public bool GetBool() => (Get() as ScalarValue)?.AsBool() ?? false;
        public void SetBool(bool v) => Set(new ScalarValue(v));

        public double GetDouble() => (Get() as ScalarValue)?.AsDouble() ?? 0;
        public void SetDouble(double v) => Set(new ScalarValue(v));

        public long GetInt() => (Get() as ScalarValue)?.AsInt() ?? 0;
        public void SetInt(long v) => Set(new ScalarValue(v));

        public string GetString() => (Get() as ScalarValue)?.AsString() ?? string.Empty;
        public void SetString(string v) => Set(new ScalarValue(v));

        public long GetEnum() => (Get() as EnumValue)?.Underlying ?? 0;
        public void SetEnum(long v) => Set(new EnumValue(v));

        // ---- 配列の構造操作(要素 add/remove/move)。スロット越しに read-modify-write する ----

        /// <summary>現在の配列値(無ければ null)。</summary>
        public ArrayValue? AsArray() => Get() as ArrayValue;

        /// <summary>struct の子フィールド / array の要素ハンドルを列挙する(複数対象対応)。</summary>
        public IEnumerable<PropertyHandle> Children()
        {
            switch (Desc.Type.Kind)
            {
                case TypeKind.Struct:
                    if (Desc.Type.StructId is { } sid && Registry.FindStruct(sid) is { } st)
                    {
                        foreach (Property f in st.Fields)
                        {
                            var childSlots = new IValueSlot[_slots.Length];
                            for (int i = 0; i < _slots.Length; i++)
                            {
                                childSlots[i] = _slots[i].Child(f);
                            }
                            yield return new PropertyHandle(Registry, f, childSlots, _undo, _refresh, this);
                        }
                    }
                    break;

                case TypeKind.Array:
                case TypeKind.Set:
                    // 配列の要素編集は単一対象のときだけ(複数対象では展開しない)。
                    if (_slots.Length == 1 && AsArray() is { } av && Desc.Type.Element is { } elem)
                    {
                        // 要素見出し(メタ TitleProperty = 要素 struct のフィールド名。UE の TitleProperty と同じ役割)。
                        Property? titleField = null;
                        if (Desc.GetMeta("TitleProperty") is { Length: > 0 } titleName
                            && elem.Kind == TypeKind.Struct && elem.StructId is { } esid && Registry.FindStruct(esid) is { } est)
                        {
                            titleField = est.Fields.FirstOrDefault(f => f.Name == titleName);
                        }
                        for (int i = 0; i < av.Items.Count; i++)
                        {
                            // 見出しは名前列に番号 [i]、タイトルは値の列(空いている)に出す(UE と同じ配置。名前列で切れない)。
                            string? title = titleField != null ? TitleText(_slots[0].Element(i).Child(titleField).Get()) : null;
                            var desc = new Property
                            {
                                Name = $"[{i}]",
                                Type = elem,
                                Meta = string.IsNullOrEmpty(title)
                                    ? new Dictionary<string, string>()
                                    : new Dictionary<string, string> { [ElementTitleMeta] = title },
                            };
                            yield return new PropertyHandle(Registry, desc,
                                new[] { _slots[0].Element(i) }, _undo, _refresh, this);
                        }
                    }
                    break;
            }
        }

        /// <summary>配列要素の <see cref="Property.Meta"/> キー: 要素のタイトル(親配列のメタ TitleProperty が指すフィールドの値)。</summary>
        public const string ElementTitleMeta = "ElementTitle";

        /// <summary>要素見出しに出す値(文字列 / 数値 / 列挙の生値)。空・未知 = null。</summary>
        private static string? TitleText(PropertyValue? value) => value switch
        {
            ScalarValue s when s.Boxed is string str => str.Length > 0 ? str : null,
            ScalarValue s when s.Boxed != null => s.ToString(),
            _ => null,
        };
    }
}
