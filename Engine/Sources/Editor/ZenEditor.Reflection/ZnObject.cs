using System;
using System.ComponentModel;

namespace ZenEditor.Reflection
{
    /// <summary>
    /// スキーマ駆動の動的オブジェクト。コンパイル時の C# 型を持たないランタイム/データ駆動型を、
    /// エディタ側で実体化する carrier。同一性(<see cref="Id"/>)+ 型(<see cref="Class"/>)+
    /// 値ストレージ(<see cref="Values"/>)を持つ。
    ///
    /// 値(<see cref="PropertyValue"/>/<see cref="StructValue"/>)は Clone/比較/直列化される純データなので
    /// 観測(<see cref="INotifyPropertyChanged"/>)は値ではなく**このオブジェクト側**に置く。
    /// 書き込みは必ず <see cref="Set"/> を通し、ここで一元的に通知する(<see cref="Values"/> 直書きは通知漏れ)。
    /// </summary>
    public class ZnObject : INotifyPropertyChanged
    {
        /// <summary>型定義。継承チェーンを辿れば全フィールドを列挙できる。</summary>
        public ZnClass Class { get; }

        /// <summary>同一性(参照解決 / ランタイム proxy 対応用)。</summary>
        public ObjectId Id { get; }

        /// <summary>フィールド名→値のストレージ(純データ。直列化/詳細パネルの土台)。</summary>
        public StructValue Values { get; }

        public event PropertyChangedEventHandler? PropertyChanged;

        protected ZnObject(ZnClass cls, StructValue values, ObjectId id)
        {
            Class = cls;
            Values = values;
            Id = id;
        }

        /// <summary>通知の発火点(派生はここをフックできる)。</summary>
        protected void RaisePropertyChanged(string field) =>
            PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(field));

        /// <summary>仮想プロパティの読み取り(未設定なら null)。</summary>
        public PropertyValue? Get(string field) => Values.Field(field);

        /// <summary>
        /// 仮想プロパティの書き込み。値が変わったときだけ <see cref="PropertyChanged"/> を発火する
        /// (束縛している全ビューが同期=write-through)。無駄な通知は <see cref="PropertyValueComparer"/> で抑制。
        /// </summary>
        public void Set(string field, PropertyValue value)
        {
            if (PropertyValueComparer.Equal(Values.Field(field), value))
            {
                return;
            }
            Values.Fields[field] = value;
            RaisePropertyChanged(field);
        }

        /// <summary>Avalonia から <c>{Binding [Field]}</c>(インデクサ束縛)で読み書きできるようにする。</summary>
        public PropertyValue? this[string field]
        {
            get => Get(field);
            set => Set(field, value ?? throw new ArgumentNullException(nameof(value)));
        }

        /// <summary>
        /// スキーマから実体化する。デフォルトはスキーマ既定(<see cref="DefaultValues.ForClass"/>)。
        /// 常駐 CDO は持たず、生成のたびにスキーマから既定値を組む。
        /// </summary>
        public static ZnObject NewObject(TypeRegistry registry, ZnClass cls) =>
            new(cls, DefaultValues.ForClass(registry, cls), ObjectId.New());

        /// <summary>既存の値ストレージから実体化する(直列化からの復元 / proxy ミラー用)。</summary>
        public static ZnObject FromValues(ZnClass cls, StructValue values) =>
            new(cls, values, ObjectId.New());
    }
}
