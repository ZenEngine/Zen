using System;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;

namespace ZenEditor.Operations.Headless
{
    /// <summary><see cref="IAssetEditHost.OpenAsync{T}"/> の指定。</summary>
    public sealed record AssetOpenOptions
    {
        /// <summary>エラー文に出す種類名("Terrain" など。null = 型名)。</summary>
        public string? Kind { get; init; }

        /// <summary>見つからないときの hint(null = assets.find の案内)。</summary>
        public string? NotFoundHint { get; init; }

        /// <summary>
        /// エディタでそのアセットの編集タブ(セッション)が開いていても、開いている実体へ直接当ててよい。
        /// 既定 false = 拒否する(タブの編集モデルが op の変更を知らず、タブの保存で op の変更が消えるため)。
        /// true にするのは、実体を直接書き換えても表示・保存が追従する型だけ。
        /// </summary>
        public bool AllowOpenSession { get; init; }

        /// <summary>編集タブが開いていて拒否するときの hint(null = タブを閉じる案内)。開いている文書向けの op があるならそれを案内する。</summary>
        public string? OpenSessionHint { get; init; }
    }

    /// <summary>変更の確定の指定。<see cref="Undo"/> / <see cref="Redo"/> は両方あるときだけ履歴へ積む(エディタ。ヘッドレスは捨てる)。</summary>
    public sealed record AssetCommit(string Label)
    {
        /// <summary>false = メモリの変更だけ(エディタ)/ ファイルへ書かない(ヘッドレス)。</summary>
        public bool Save { get; init; } = true;

        /// <summary>変更前へ戻す(アセットの中身だけ。dirty・表示への通知は確定の窓口が行う)。</summary>
        public Action? Undo { get; init; }

        /// <summary>変更後へ進める。</summary>
        public Action? Redo { get; init; }
    }

    /// <summary>
    /// 編集のために開いたアセット 1 つ。<see cref="Asset"/> を書き換えてから <see cref="CommitAsync"/> で確定する。
    /// **開いてから確定を呼ぶまでの間に await しない**(エディタでは UI スレッドの 1 区間で「検査 → 書き換え → 確定」を済ませることで、
    /// ブラシなど他の編集と直列になる。画像の読み込みなど時間のかかる準備は開く前に済ませる)。
    /// </summary>
    public abstract class AssetEdit<T> where T : Asset
    {
        protected AssetEdit(T asset, string virtualPath, string realPath, AssetFileHeader header)
        {
            Asset = asset;
            VirtualPath = virtualPath;
            RealPath = realPath;
            Header = header;
        }

        /// <summary>エディタ = 開いている(ロード済みの)共有実体。ヘッドレス = ファイルから読んだ実体。</summary>
        public T Asset { get; }

        public AssetId Id => Header.AssetId;

        public string VirtualPath { get; }

        public string RealPath { get; }

        public AssetFileHeader Header { get; }

        /// <summary>変更を確定する。戻り値 = 保存したか。</summary>
        public abstract Task<bool> CommitAsync(AssetCommit commit, CancellationToken cancellation = default);
    }

    /// <summary>エディタで op がアセットを書き換えたときの通知先(表示・派生物の追従。型ごとに登録する)。ヘッドレスには無い。</summary>
    public interface IAssetEditObserver
    {
        /// <summary>中身が変わった(op の確定・その Undo / Redo)。UI スレッド。</summary>
        void OnAssetEdited(Asset asset);
    }

    /// <summary>
    /// アセットを書く op の確定の窓口(Docs/Design/Operations.md §3.1)。ハンドラは実行ホストを知らずにこれだけを使う。
    /// 実装は 2 つ: ヘッドレス(<see cref="HeadlessAssetEditHost"/> = ファイル)とエディタ(開いている実体・dirty・Undo・通知・保存)。
    /// </summary>
    public interface IAssetEditHost
    {
        /// <summary><see cref="OperationHosts"/> の値(応答に載せる)。</summary>
        string Name { get; }

        /// <summary>既存のアセットを編集のために開く。無い・型違い・(エディタで)編集中で触れない場合は <see cref="OperationException"/>。</summary>
        Task<AssetEdit<T>> OpenAsync<T>(string virtualPath, AssetOpenOptions? options = null, CancellationToken cancellation = default) where T : Asset;

        /// <summary>
        /// 既存のアセットのファイルを、同じ id の**新しい実体**で置き換える(中身を作り直す op 用)。エディタはロード済みの実体を差し替える。
        /// 編集タブが開いている・未保存の変更がある場合は拒否する(<see cref="OperationException"/>)。
        /// </summary>
        Task ReplaceAsync<T>(string virtualPath, T asset, AssetId id, string? editorMetadata, CancellationToken cancellation = default) where T : Asset;
    }

    /// <summary>仮想パス → 実パスとヘッダ(両ホスト共通の解決とエラー文)。</summary>
    public static class AssetEditPaths
    {
        public const string DefaultNotFoundHint = "Use assets.find to look up the virtual path.";

        /// <summary>拡張子の省略を補って解決する。無ければ <see cref="OperationException"/>(InvalidArguments)。</summary>
        public static (string VirtualPath, string RealPath, AssetFileHeader Header) Resolve(IContentMount mount, string virtualPath, Type assetType, AssetOpenOptions? options)
        {
            string path = virtualPath.Trim().Replace('\\', '/');
            foreach (string candidate in path.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase)
                         ? new[] { path }
                         : new[] { path, path + AssetFile.Extension })
            {
                if (mount.TryResolve(candidate, out string real) && !string.IsNullOrEmpty(real) && File.Exists(real)
                    && AssetFile.TryReadHeader(real, out AssetFileHeader header))
                {
                    return (candidate, real, header);
                }
            }
            throw new OperationException($"{KindOf(assetType, options)} asset not found: {virtualPath}", OperationExitCode.InvalidArguments)
                { Hint = options?.NotFoundHint ?? DefaultNotFoundHint };
        }

        public static OperationException WrongType(string virtualPath, Type assetType, AssetOpenOptions? options) =>
            new($"not a {KindOf(assetType, options)} asset: {virtualPath}", OperationExitCode.InvalidArguments);

        private static string KindOf(Type assetType, AssetOpenOptions? options) =>
            options?.Kind ?? (assetType.Name.EndsWith("Asset", StringComparison.Ordinal) ? assetType.Name[..^"Asset".Length] : assetType.Name);
    }

    /// <summary>ヘッドレス(zen.exe)の確定の窓口: ファイルから読み、同じ id・エディタメタデータで書き戻す。Undo は捨てる。</summary>
    public sealed class HeadlessAssetEditHost(IContentMount mount, AssetSerializer serializer) : IAssetEditHost
    {
        public string Name => OperationHosts.Headless;

        public Task<AssetEdit<T>> OpenAsync<T>(string virtualPath, AssetOpenOptions? options = null, CancellationToken cancellation = default) where T : Asset
        {
            (string path, string real, AssetFileHeader header) = AssetEditPaths.Resolve(mount, virtualPath, typeof(T), options);
            if (serializer.Read(real) is not T asset)
            {
                throw AssetEditPaths.WrongType(virtualPath, typeof(T), options);
            }
            return Task.FromResult<AssetEdit<T>>(new FileEdit<T>(asset, path, real, header, serializer));
        }

        public Task ReplaceAsync<T>(string virtualPath, T asset, AssetId id, string? editorMetadata, CancellationToken cancellation = default) where T : Asset
        {
            (_, string real, _) = AssetEditPaths.Resolve(mount, virtualPath, typeof(T), null);
            File.WriteAllBytes(real, serializer.Write(asset, id, editorMetadata));
            return Task.CompletedTask;
        }

        private sealed class FileEdit<T>(T asset, string virtualPath, string realPath, AssetFileHeader header, AssetSerializer serializer)
            : AssetEdit<T>(asset, virtualPath, realPath, header) where T : Asset
        {
            public override Task<bool> CommitAsync(AssetCommit commit, CancellationToken cancellation = default)
            {
                if (!commit.Save)
                {
                    return Task.FromResult(false);
                }
                // bulk は Read で遅延束縛されている = Write の中で読み終えてから書き出す。
                File.WriteAllBytes(RealPath, serializer.Write(Asset, Header.AssetId, Header.EditorMetadata));
                return Task.FromResult(true);
            }
        }
    }
}
