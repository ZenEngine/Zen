using System;

namespace ZenEditor.Reflection
{
    /// <summary>
    /// 1 つの値スロット(プロパティ/フィールド/配列要素)への読み書き + 子への降下を抽象化する。
    /// 詳細パネル(<c>PropertyHandle</c>)はこれ越しに値を扱い、裏取り(C# リフレクション or スキーマ)を意識しない。
    /// </summary>
    public interface IValueSlot
    {
        /// <summary>表示用に値を読む(裏取りに応じて変換済みの <see cref="PropertyValue"/>)。</summary>
        PropertyValue? Get();

        /// <summary>値を書く(write-through。native ならその場でオブジェクトへ反映)。</summary>
        void Set(PropertyValue value);

        /// <summary>struct フィールドへ降りた子スロット。</summary>
        IValueSlot Child(Property field);

        /// <summary>配列/リスト要素へ降りた子スロット。</summary>
        IValueSlot Element(int index);
    }

    /// <summary>編集対象オブジェクト 1 つ。トップレベルのフィールドごとに <see cref="IValueSlot"/> を供給する。</summary>
    public interface IPropertyTarget
    {
        IValueSlot Slot(Property field);
    }

    /// <summary>
    /// <see cref="PropertyValue"/> ツリー(<see cref="StructValue"/>/<see cref="ArrayValue"/>)を裏取りにするスロット。
    /// スキーマ由来オブジェクト・既定値ドキュメント・選択ペイロード等に使う。
    /// </summary>
    public sealed class PropertyValueSlot : IValueSlot
    {
        private readonly Func<PropertyValue?> _get;
        private readonly Action<PropertyValue> _set;

        public PropertyValueSlot(Func<PropertyValue?> get, Action<PropertyValue> set)
        {
            _get = get;
            _set = set;
        }

        public PropertyValue? Get() => _get();
        public void Set(PropertyValue value) => _set(value);

        public IValueSlot Child(Property field) => new PropertyValueSlot(
            () => (_get() as StructValue)?.Field(field.Name),
            v => { if (_get() is StructValue sv) { sv.Fields[field.Name] = v; } });

        public IValueSlot Element(int index) => new PropertyValueSlot(
            () => _get() is ArrayValue a && index >= 0 && index < a.Items.Count ? a.Items[index] : null,
            v => { if (_get() is ArrayValue a && index >= 0 && index < a.Items.Count) { a.Items[index] = v; } });
    }

    /// <summary><see cref="StructValue"/> ドキュメントを直接編集する対象(既定値・デモ・選択ペイロード)。</summary>
    public sealed class DocumentTarget : IPropertyTarget
    {
        public DocumentTarget(StructValue document) => Document = document;

        public StructValue Document { get; }

        public IValueSlot Slot(Property field) => new PropertyValueSlot(
            () => Document.Field(field.Name),
            v => Document.Fields[field.Name] = v);
    }

    /// <summary>スキーマ駆動オブジェクト(<see cref="ZnObject"/>)を編集する対象。書き込みは INPC 経由。</summary>
    public sealed class ZnObjectTarget : IPropertyTarget
    {
        private readonly ZnObject _object;

        public ZnObjectTarget(ZnObject obj) => _object = obj;

        public IValueSlot Slot(Property field) => new PropertyValueSlot(
            () => _object.Get(field.Name),
            v => _object.Set(field.Name, v));
    }
}
