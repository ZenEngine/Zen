using System;
using Avalonia.Controls;
using ZenEditor.Reflection;

namespace ZenEditor.DetailPanel
{
    /// <summary>
    /// 型別の編集子を登録する口(<see cref="IPropertyEditorRegistration"/> が受け取る)。詳細パネルの基盤が知らない型
    /// (カーブ・グラデーション等、上位モジュールのドメイン型)の編集子を、そのモジュールが差す。
    /// <see cref="IPropertyEditorRegistry.Create"/> も持つので、子プロパティ(例: struct の中のアセット参照)の編集子を
    /// 組み込みと同じ規則で作れる。
    /// </summary>
    public interface IPropertyEditorRegistrar : IPropertyEditorRegistry
    {
        /// <summary>struct id に専用エディタを登録する(同じ id は後勝ち)。</summary>
        void RegisterStruct(TypeId structId, Func<PropertyHandle, Control> factory);

        /// <summary>型非依存のカスタム編集子を登録する(先勝ち・組み込み判定より先に試す)。</summary>
        void RegisterEditor(Func<PropertyHandle, Control?> factory);
    }

    /// <summary>
    /// 編集子の登録(各モジュールが RegisterServices で DI へ入れる = 宣言的)。詳細パネルのレジストリを組み立てるときに
    /// 組み込みの後で全件呼ばれる。IModuleContribution で後から入れる方式は不可(パネルの初回ビルドに間に合わない)。
    /// </summary>
    public interface IPropertyEditorRegistration
    {
        void Register(IPropertyEditorRegistrar registrar);
    }
}
