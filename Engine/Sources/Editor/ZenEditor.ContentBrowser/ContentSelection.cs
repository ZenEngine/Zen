using System.Collections.Generic;
using System.Linq;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Extensibility;

namespace ZenEditor.ContentBrowser
{
    /// <summary>
    /// コンテンツブラウザの右クリックメニュー述語(<c>IsVisible</c> / <c>CanExecute</c>)の共通判定。
    /// 選択(<see cref="AssetViewItem"/> = グリッド / <see cref="TreeItem"/> = フォルダツリー)から
    /// 「フォルダかアセットか・単一か複数か・型は何か」の判定を 1 か所へ集約し、各 contribution が
    /// <c>o is AssetViewItem {...}</c> を手書きしないで済むようにする。型固有アクションを別モジュールが
    /// 足すときも、ここの述語を使えばスコープ判定が一行で書ける。
    /// </summary>
    public static class ContentSelection
    {
        /// <summary>グリッド(アセットビュー)が文脈か。作成系はここでのみ意味を持つ。</summary>
        public static bool InGrid(this CommandContext c) => c.Source is AssetViewModel;

        /// <summary>フォルダツリーが文脈か。</summary>
        public static bool InTree(this CommandContext c) => c.Source is DirectoryTreeViewModel;

        /// <summary>何か選択されているか。</summary>
        public static bool HasSelection(this CommandContext c) => c.Selection.Count > 0;

        /// <summary>単一選択か(リネーム等)。</summary>
        public static bool IsSingle(this CommandContext c) => c.Selection.Count == 1;

        /// <summary>複数選択か。</summary>
        public static bool IsMulti(this CommandContext c) => c.Selection.Count > 1;

        /// <summary>選択にフォルダ(グリッドのフォルダ or フォルダツリー項目)が含まれるか。</summary>
        public static bool AnyFolder(this CommandContext c) => c.Selection.Any(IsFolderItem);

        /// <summary>選択にアセット(非フォルダ)が含まれるか。</summary>
        public static bool AnyAsset(this CommandContext c) => c.Selection.Any(IsAssetItem);

        /// <summary>選択がすべてアセット(フォルダを含まない・1 件以上)か。複製対象などの判定。</summary>
        public static bool AllAssets(this CommandContext c) =>
            c.Selection.Count > 0 && c.Selection.All(IsAssetItem);

        /// <summary>
        /// 選択がすべて指定の型 ID(.znasset ヘッダ由来)のアセットか。型固有アクションのスコープ用。
        /// </summary>
        public static bool AllAssetsOfType(this CommandContext c, uint typeId) =>
            c.Selection.Count > 0 &&
            c.Selection.All(o => o is AssetViewItem { IsFolder: false } a && a.TypeId == typeId);

        /// <summary>選択中のアセット(非フォルダ)を列挙する。</summary>
        public static IEnumerable<AssetViewItem> Assets(this CommandContext c) =>
            c.Selection.OfType<AssetViewItem>().Where(a => !a.IsFolder);

        /// <summary>選択に未保存(dirty)のアセットが含まれるか。保存メニューの表示可否に使う。</summary>
        public static bool AnyDirty(this CommandContext c) => c.Assets().Any(a => a.IsDirty);

        private static bool IsFolderItem(object o) => o is AssetViewItem { IsFolder: true } or TreeItem;

        private static bool IsAssetItem(object o) => o is AssetViewItem { IsFolder: false };
    }
}
