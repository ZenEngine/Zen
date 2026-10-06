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

    /// <summary>
    /// 値の変更を自分の編集入口で確定させる持ち主(例: エンティティの文書。Docs/Design/SceneEditModel.md §3.2)。
    /// 持ち主付きのスロット(<see cref="IOwnedValueSlot"/>)を編集する <see cref="PropertyEditSession"/> は、記録を自分で持たずにここへ委ねる。
    /// </summary>
    public interface IValueSlotOwner
    {
        /// <summary>ライブ編集(スクラブ等)を 1 操作にまとめるトランザクションを開く履歴。</summary>
        UndoRedo.IUndoRedo History { get; }

        /// <summary>
        /// <paramref name="slots"/>(全部この持ち主のもの)へ <paramref name="writeLive"/> で書いた結果を、持ち主の編集入口で確定する。
        /// <paramref name="writeLive"/> はスロットへ直接書く処理。前後の値の写しと Undo・dirty・通知は持ち主が受け持つ。
        /// <paramref name="notify"/>(編集したハンドルの観測者)は持ち主の記録に添え、適用・Undo・Redo・取り消しのたびに呼ぶ
        /// (記録を 1 つにしておくと、ライブ編集の連続した確定が 1 つにまとまる)。
        /// 戻り値 = 何か適用したか(対象が外れていた・値が変わらなかったなら false。そのとき <paramref name="notify"/> は呼ばない)。
        /// </summary>
        bool Commit(string label, System.Collections.Generic.IReadOnlyList<IOwnedValueSlot> slots, Action writeLive,
            Action<UndoRedo.UndoOrigin>? notify);
    }

    /// <summary>持ち主付きのスロット。<see cref="Child"/> / <see cref="Element"/> も同じ持ち主・同じ対象を引き継ぐ。</summary>
    public interface IOwnedValueSlot : IValueSlot
    {
        IValueSlotOwner Owner { get; }

        /// <summary>このスロットが属する対象(持ち主が確定の単位を決めるための鍵。例: コンポーネント)。</summary>
        object Target { get; }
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
