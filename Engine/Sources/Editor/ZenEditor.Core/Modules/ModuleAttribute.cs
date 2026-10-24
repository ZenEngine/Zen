using System;

namespace ZenEditor.Core.Modules
{
    /// <summary>
    /// モジュールの対象(UE の .uplugin module <c>Type</c> 相当)。ホストは欲しい kind だけを走査して自己登録する。
    /// </summary>
    public enum ModuleKind
    {
        /// <summary>
        /// ヘッドレス(cook/import CLI)でも使うコンテンツドメイン(アセット型/cooker/importer)。**UI 非依存**。
        /// 編集者と CLI の両方が走査する。例: Material/Texture/Mesh/UiLayout。
        /// </summary>
        Runtime,

        /// <summary>エディタ(Avalonia UI)専用。編集者だけが走査する。例: パネル/ツール/アセットエディタ。</summary>
        Editor,
    }

    /// <summary>
    /// この <see cref="IModule"/> を**起動時の自己登録**対象として印付ける(UE の IMPLEMENT_MODULE + descriptor Type 相当)。
    /// ホストは <see cref="ModuleDiscovery.Discover"/> で読み込み済み <c>ZenEditor.*.dll</c> を走査し、
    /// <see cref="Kind"/> が欲しい集合に含まれるモジュールを発見して <c>RegisterServices</c> する。
    ///
    /// <para>
    /// **付けない所**: データ層(<see cref="DataModules"/> = 基盤・AOT ヘッドレス共有)。そちらは明示登録のまま。
    /// </para>
    /// </summary>
    [AttributeUsage(AttributeTargets.Class, Inherited = false)]
    public sealed class ModuleAttribute : Attribute
    {
        public ModuleKind Kind { get; }

        public ModuleAttribute(ModuleKind kind) => Kind = kind;
    }
}
