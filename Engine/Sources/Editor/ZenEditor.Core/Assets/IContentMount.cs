using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>仮想ルート(例: "/Game")と実フォルダ(例: "E:/Zen/Engine/Assets")の対応(マウント表エントリ)。</summary>
    public struct PathPair
    {
        /// <summary>仮想ルート(例: "/Game")。</summary>
        public string RootPath;

        /// <summary>実フォルダ(例: "E:/Zen/Engine/Assets")。</summary>
        public string ContentPath;
    }

    /// <summary>
    /// 仮想アセットパス("/Game/Foo") ⇔ 実ファイルパスのマウント表。起動時に一度だけ構成され、
    /// <b>FS バックドのコンテンツ層だけ</b>が「どの仮想ルートがディスク上のどこか」を知る。
    /// 仮想パス/AssetId しか扱わない consumer は本来これに触れる必要がない —
    /// 実 OS パスが要る箇所(実 FS 操作・cook・エクスプローラ表示)だけが使う。
    /// </summary>
    public interface IContentMount
    {
        /// <summary>登録済みコンテンツルート(仮想ルート⇔実フォルダ)。</summary>
        IReadOnlyList<PathPair> Roots { get; }

        /// <summary>
        /// 仮想アセットパスを実ファイルパスへ解決する。ルート境界で一致を判定し(/Game が /GameX を拾わない)、
        /// 解決後パスがルート配下に収まることを検証する(".." 等の脱出を拒否)。失敗時 false。
        /// </summary>
        bool TryResolve(string virtualPath, out string filePath);
    }
}
