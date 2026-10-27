using System;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;

namespace ZenEditor.Operations.Headless
{
    /// <summary><see cref="AssetEditing.OpenAsync{T}"/> の指定。</summary>
    public sealed record AssetOpenOptions
    {
        /// <summary>エラー文に出す種類名("Terrain" など。null = 型名)。</summary>
        public string? Kind { get; init; }

        /// <summary>見つからないときの hint(null = assets.find の案内)。</summary>
        public string? NotFoundHint { get; init; }
    }

    /// <summary>変更の確定の指定。<see cref="Undo"/> / <see cref="Redo"/> は両方あるときだけ履歴へ積む。</summary>
    public sealed record AssetCommit(string Label)
    {
        /// <summary>false = メモリの変更だけ(ファイルへ書かない)。</summary>
        public bool Save { get; init; } = true;

        /// <summary>変更前へ戻す(アセットの中身だけ。dirty・表示への通知は <see cref="AssetEditCommitter"/> が行う)。</summary>
        public Action? Undo { get; init; }

        /// <summary>変更後へ進める。</summary>
        public Action? Redo { get; init; }
    }

    /// <summary>
    /// 編集のために開いたアセット 1 つ(<see cref="IAssetManager"/> がロードした共有実体)。<see cref="Asset"/> を書き換えてから
    /// <see cref="CommitAsync"/> で確定する。**開いてから確定を呼ぶまでの間に await しない**(メインスレッドの 1 区間で
    /// 「検査 → 書き換え → 確定」を済ませることで、ブラシなど他の編集と直列になる。画像の読み込みなど時間のかかる準備は開く前に済ませる)。
    /// </summary>
    public sealed class AssetEdit<T> where T : Asset
    {
        private readonly AssetEditCommitter _committer;

        internal AssetEdit(AssetEditCommitter committer, T asset, string virtualPath, string realPath, AssetFileHeader header)
        {
            _committer = committer;
            Asset = asset;
            VirtualPath = virtualPath;
            RealPath = realPath;
            Header = header;
        }

        /// <summary>ロード済みの共有実体(エディタのタブが開いていればそれと同じもの)。</summary>
        public T Asset { get; }

        public AssetId Id => Header.AssetId;

        public string VirtualPath { get; }

        public string RealPath { get; }

        public AssetFileHeader Header { get; }

        /// <summary>変更を確定する。戻り値 = 保存したか。</summary>
        public Task<bool> CommitAsync(AssetCommit commit, CancellationToken cancellation = default) =>
            _committer.CommitAsync(Asset, commit, Header.EditorMetadata);
    }

    /// <summary>エディタで op がアセットを書き換えたときの通知先(表示・派生物の追従。型ごとに登録する)。zen.exe には無い。</summary>
    public interface IAssetEditObserver
    {
        /// <summary>中身が変わった(op の確定・その Undo / Redo)。メインスレッド。</summary>
        void OnAssetEdited(Asset asset);
    }

    /// <summary>この実行ホストの名前(<see cref="OperationHosts"/> の値。応答の <c>host</c> に載せる)。zen.exe とエディタの合成ルートが登録する。</summary>
    public sealed record OperationHostName(string Value);

    /// <summary>
    /// アセットを書く op の入口(Docs/Design/Operations.md §6f.3)。zen.exe とエディタで同じ 1 つ: <see cref="IAssetManager"/> の共有実体を開き、
    /// 保護(<see cref="AssetEditGuard"/>)を通し、後始末(<see cref="AssetEditCommitter"/>)で確定する。メインスレッドで呼ぶ。
    /// </summary>
    public sealed class AssetEditing(IContentMount mount, IAssetManager assets, AssetEditGuard guard, AssetEditCommitter committer, OperationHostName host)
    {
        /// <summary>応答の <c>host</c>(zen.exe = headless / エディタ = editor)。</summary>
        public string HostName => host.Value;

        /// <summary>既存のアセットを編集のために開く。無い・型違い・ストローク中で触れない場合は <see cref="OperationException"/>。</summary>
        public async Task<AssetEdit<T>> OpenAsync<T>(string virtualPath, AssetOpenOptions? options = null, CancellationToken cancellation = default) where T : Asset
        {
            (string path, string real, AssetFileHeader header) = AssetEditPaths.Resolve(mount, virtualPath, typeof(T), options);
            AssetHandle<T> handle = await assets.LoadAssetAsync<T>(header.AssetId, cancellation).ConfigureAwait(true);
            if (!assets.TryGet(handle, out T asset))
            {
                throw AssetEditPaths.WrongType(virtualPath, typeof(T), options);
            }
            // ロードの await の後で検査する(待っている間にストロークが始まりうる)。ここから確定までは同じメインスレッドの 1 区間。
            guard.ThrowIfBusy(header.AssetId, virtualPath);
            return new AssetEdit<T>(committer, asset, path, real, header);
        }

        /// <summary>
        /// 既存のアセットを、同じ id の**新しい実体**で置き換える(中身を作り直す op 用)。ロード済みの実体も差し替える。
        /// 編集タブが開いている・未保存の変更がある・ストローク中なら拒否する(<see cref="OperationException"/>)。
        /// </summary>
        public async Task ReplaceAsync<T>(string virtualPath, T asset, AssetId id, string? editorMetadata, CancellationToken cancellation = default) where T : Asset
        {
            AssetEditPaths.Resolve(mount, virtualPath, typeof(T), null);
            // 先にロードを済ませる(進行中のロードがあれば合流する)。ロードの途中でファイルを書き換えると、置換前の実体が後から登録され、
            // その保存で置換が戻る。ロード済みにしておけば Replace が確実に実体を差し替える。検査は await の後。
            await assets.LoadAssetAsync<T>(id, cancellation).ConfigureAwait(true);
            guard.ThrowIfReplaceBlocked(id, virtualPath);
            assets.Replace(id, asset, editorMetadata); // 検査からここまで await 無し。書いた直後なので dirty は付かない
            committer.NotifyObservers(asset);
        }
    }

    /// <summary>仮想パス → 実パスとヘッダ(解決とエラー文)。</summary>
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
}
