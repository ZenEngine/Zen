using System.Threading.Tasks;
using Avalonia.Input;

namespace ZenEditor.ContentBrowser
{
    /// <summary>
    /// コンテンツブラウザへの**アプリ内ドロップ**の受け口(外部ファイルのインポートとは別経路)。
    ///
    /// <para>
    /// 例: アウトライナーのエンティティをドロップして Prefab を作る。ContentBrowser 自身は Entity も
    /// Prefab も知らない —— ペイロードの解釈と作成処理は、それを所有するモジュールがここへ差す
    /// (依存は下向きのみ)。
    /// </para>
    ///
    /// <para>DI へ複数登録でき、<see cref="CanAccept"/> が true を返した**最初のひとつ**が処理する。</para>
    /// </summary>
    public interface IContentDropHandler
    {
        /// <summary>このペイロードを受け取れるか(ドラッグ中の可否表示にも使う。副作用を持たないこと)。</summary>
        bool CanAccept(IDataObject data);

        /// <summary>
        /// ドロップを処理する。<paramref name="targetFolder"/> は現在のフォルダ(仮想パス。例 <c>/Game/Props</c>)。
        /// 成功したら true(コンテンツブラウザは再スキャンする)。
        /// </summary>
        Task<bool> DropAsync(IDataObject data, string targetFolder);
    }
}
