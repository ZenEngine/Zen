using System;
using System.Collections.Generic;
using ZenEditor.Reflection;

namespace ZenEditor.DetailPanel
{
    /// <summary>
    /// 1プロパティの編集ハンドル(UE の IPropertyHandle 相当)。複数選択に対応し、N 個の対象
    /// (ドキュメント)へのアクセサを束ねる。<see cref="Get"/> は代表値(先頭)、
    /// <see cref="Set"/> は全対象へ適用、<see cref="HasMultipleValues"/> で値の割れを判定する。
    /// </summary>
    public sealed class PropertyHandle
    {
        private readonly Func<PropertyValue?>[] _gets;
        private readonly Action<PropertyValue>[] _sets;
        private readonly PropertyHandle? _parent;

        public PropertyHandle(
            TypeRegistry registry, Property desc,
            Func<PropertyValue?>[] gets, Action<PropertyValue>[] sets, PropertyHandle? parent = null)
        {
            Registry = registry;
            Desc = desc;
            _gets = gets;
            _sets = sets;
            _parent = parent;
        }

        /// <summary>単一対象用の簡易コンストラクタ。</summary>
        public PropertyHandle(TypeRegistry registry, Property desc, Func<PropertyValue?> get, Action<PropertyValue> set)
            : this(registry, desc, new[] { get }, new[] { set })
        {
        }

        public TypeRegistry Registry { get; }
        public Property Desc { get; }

        /// <summary>束ねている対象の数(複数選択数)。</summary>
        public int TargetCount => _gets.Length;

        /// <summary>値が変わったとき(自分の Set もしくは子の変更)。</summary>
        public event Action? Changed;

        public bool ReadOnly => Desc.HasFlag(PropertyFlags.ReadOnly) || Desc.HasFlag(PropertyFlags.EditConst);

        public PropertyValue? Get() => _gets.Length > 0 ? _gets[0]() : null;

        /// <summary>複数対象で値が一致しない(「複数の値」表示)。最初の相違で早期終了。</summary>
        public bool HasMultipleValues()
        {
            if (_gets.Length <= 1)
            {
                return false;
            }
            PropertyValue? first = _gets[0]();
            for (int i = 1; i < _gets.Length; i++)
            {
                if (!PropertyValueComparer.Equal(first, _gets[i]()))
                {
                    return true;
                }
            }
            return false;
        }

        public void Set(PropertyValue value)
        {
            foreach (Action<PropertyValue> set in _sets)
            {
                set(value);
            }
            // TODO(runtime): ここでランタイムへ一方向 push(ApplyEdit)。
            Changed?.Invoke();
            _parent?.Changed?.Invoke();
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

        /// <summary>struct の子フィールド / array の要素ハンドルを列挙する(複数対象対応)。</summary>
        public IEnumerable<PropertyHandle> Children()
        {
            switch (Desc.Type.Kind)
            {
                case TypeKind.Struct:
                    if (Desc.Type.StructId is { } sid && Registry.FindStruct(sid) is { } st)
                    {
                        // 各対象の StructValue を集めて、フィールドごとに多対象の子ハンドルを作る。
                        var structs = new List<StructValue>(_gets.Length);
                        foreach (Func<PropertyValue?> g in _gets)
                        {
                            if (g() is StructValue sv)
                            {
                                structs.Add(sv);
                            }
                        }
                        if (structs.Count == 0)
                        {
                            break;
                        }
                        foreach (Property f in st.Fields)
                        {
                            string name = f.Name;
                            var gets = new Func<PropertyValue?>[structs.Count];
                            var sets = new Action<PropertyValue>[structs.Count];
                            for (int i = 0; i < structs.Count; i++)
                            {
                                StructValue sv = structs[i];
                                gets[i] = () => sv.Field(name);
                                sets[i] = v => sv.Fields[name] = v;
                            }
                            yield return new PropertyHandle(Registry, f, gets, sets, this);
                        }
                    }
                    break;

                case TypeKind.Array:
                case TypeKind.Set:
                    // 配列の要素編集は単一対象のときだけ(複数対象では展開しない)。
                    if (_gets.Length == 1 && _gets[0]() is ArrayValue av && Desc.Type.Element is { } elem)
                    {
                        for (int i = 0; i < av.Items.Count; i++)
                        {
                            int idx = i;
                            var desc = new Property { Name = $"[{idx}]", Type = elem };
                            yield return new PropertyHandle(Registry, desc,
                                new Func<PropertyValue?>[] { () => idx < av.Items.Count ? av.Items[idx] : null },
                                new Action<PropertyValue>[] { v => { if (idx < av.Items.Count) { av.Items[idx] = v; } } },
                                this);
                        }
                    }
                    break;
            }
        }
    }
}
