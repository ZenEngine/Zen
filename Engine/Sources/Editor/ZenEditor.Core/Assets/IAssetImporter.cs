using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// ソースファイル → アセットへのインポータ(共通)。無状態(設定は引数)・ヘッドレス・UI なし。
    /// 設定はステートフルな自身のプロパティに持たず、<see cref="CreateDefaultOptions"/> が返す
    /// reflected な options オブジェクトとして外で編集される(UE の UFactory + モーダルを避ける)。
    /// 具象は in-proc(<see cref="IInProcessAssetImporter"/>)か外部ツール(<see cref="IExternalAssetImporter"/>)の
    /// いずれか一方を実装する。
    /// </summary>
    public interface IAssetImporter
    {
        /// <summary>
        /// 解決優先度。同じ拡張子を複数インポータが扱える時、<b>高いほど優先</b>(同値は後勝ち)。
        /// 既定インポータを上書きしたいプラグインは大きい値を返す。
        /// </summary>
        int Priority { get; }

        /// <summary>小文字・ドット付き拡張子(".png")を扱えるか。リインポートも拡張子で再解決する。</summary>
        bool CanImport(string fileExtension);

        /// <summary>このインポータの既定設定(reflected。Detail Panel で編集)。null は設定なし。</summary>
        object? CreateDefaultOptions();
    }

    /// <summary>インプロセスでインポートする。SourcePath を自分で開いてアセットを生成する。</summary>
    public interface IInProcessAssetImporter : IAssetImporter
    {
        AssetImportResult Import(AssetImportContext context);
    }

    /// <summary>外部ツールでインポートする。起動仕様を返すだけ(実行・manifest 読み戻しはドライバ)。</summary>
    public interface IExternalAssetImporter : IAssetImporter
    {
        ExternalImportCommand BuildCommand(AssetImportContext context);
    }

    /// <summary>外部 importer ツールの起動仕様。生成アセットはツールが <see cref="ManifestPath"/> へ書き、ドライバが読み戻す。</summary>
    /// <summary>
    /// 外部インポータの起動仕様。ツールは <paramref name="OutputDirectory"/> へ **1 個以上**の .znasset を書く
    /// (FBX のノード分割のように 1 ソース→複数アセットを自然に表せる)。ドライバはディレクトリ内の生成物を
    /// すべて対象フォルダへ採用する。成否は exit code + 生成物の有無で判定する。
    /// </summary>
    /// <remarks>
    /// <paramref name="InProcessRun"/> が非 null なら exe は起動せず、ドライバがそれをスレッドプール上で呼ぶ
    /// (native DLL への P/Invoke 等。<paramref name="OutputDirectory"/> へ書く契約は同じ)。**スレッドセーフであること**:
    /// 複数ファイルのインポートは並列に走る。ログはドライバが読まない(失敗理由は戻り値に載せる)。
    /// </remarks>
    public sealed record ExternalImportCommand(
        string ExecutablePath,
        IReadOnlyList<string> Arguments,
        string WorkingDirectory,
        string OutputDirectory,
        TimeSpan? Timeout = null,
        Func<AssetImportResult>? InProcessRun = null);
}
