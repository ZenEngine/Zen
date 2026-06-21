using System;
using System.Collections;

namespace ZenEditor.Reflection.Config
{
    /// <summary>
    /// C# オブジェクトを System.Reflection で直接 read/write するスロット(古典的 PropertyGrid 流)。
    /// 値は葉で <see cref="PropertyValue"/> に変換する。値型 struct の子は read-modify-write で親へ書き戻す。
    /// </summary>
    public sealed class NativeSlot : IValueSlot
    {
        private readonly Func<object?> _get;
        private readonly Action<object?> _set;
        private readonly Type _type;

        public NativeSlot(Func<object?> get, Action<object?> set, Type type)
        {
            _get = get;
            _set = set;
            _type = type;
        }

        public PropertyValue? Get() => ConfigReflector.ToValue(_type, _get());

        public void Set(PropertyValue value) => _set(ConfigReflector.FromValue(_type, value, _get()));

        public IValueSlot Child(Property field)
        {
            ConfigReflector.Member m = ConfigReflector.StructMember(_type, field.Name)
                ?? throw new InvalidOperationException($"メンバ '{field.Name}' が型 {_type} に見つかりません。");
            // 値型 struct は box を読み出し → メンバを書き換え → 親へ書き戻す(RMW)。
            return new NativeSlot(
                () => m.Get(_get()!),
                v =>
                {
                    object? owner = _get();
                    if (owner == null) { return; }
                    m.Set(owner, v);
                    _set(owner);
                },
                m.Type);
        }

        public IValueSlot Element(int index)
        {
            Type elem = ConfigReflector.ElementClrType(_type) ?? typeof(object);
            return new NativeSlot(
                () => _get() is IList list && index >= 0 && index < list.Count ? list[index] : null,
                v => { if (_get() is IList list && index >= 0 && index < list.Count) { list[index] = v; } },
                elem);
        }
    }

    /// <summary>
    /// C# オブジェクト 1 つを編集対象にする。トップレベルの書き込みだけを <paramref name="writeGuard"/> で
    /// 括れる(詳細編集起点の INPC を、ホストの「外部変更→再表示」と区別するため)。
    /// </summary>
    public sealed class NativeTarget : IPropertyTarget
    {
        private readonly object _instance;
        private readonly Action<bool>? _writeGuard;

        public NativeTarget(object instance, Action<bool>? writeGuard = null)
        {
            _instance = instance;
            _writeGuard = writeGuard;
        }

        public object Instance => _instance;

        public IValueSlot Slot(Property field)
        {
            ConfigReflector.Member m = ConfigReflector.StructMember(_instance.GetType(), field.Name)
                ?? throw new InvalidOperationException($"メンバ '{field.Name}' が型 {_instance.GetType()} に見つかりません。");

            // トップレベルの set だけがインスタンスへ書く=ここが INPC 発火点。ガードで括る。
            // (入れ子の子 set は最終的にこの set を呼ぶので、ガードはここ 1 箇所で足りる)
            return new NativeSlot(
                () => m.Get(_instance),
                v =>
                {
                    _writeGuard?.Invoke(true);
                    try { m.Set(_instance, v); }
                    finally { _writeGuard?.Invoke(false); }
                },
                m.Type);
        }
    }
}
