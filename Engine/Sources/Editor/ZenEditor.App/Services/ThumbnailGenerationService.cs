using System;
using System.Collections.Generic;
using Avalonia.Threading;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;
using ZenEditor.Ipc;
using ZenEditor.RuntimePreview;
using ZenEditor.AssetTools;
using ZenEditor.Mesh;
using ZenEditor.Material;
using ZenEditor.Prefab;

namespace ZenEditor.App.Services
{
    /// <summary>
    /// ランタイム描画サムネイル生成の実装。要求側(ContentBrowser の自動要求・右クリックコマンド)と
    /// ランタイム(AssetThumbnailSubsystem)の間を取り持つ:
    ///  - 送信前に <see cref="SceneSyncService.EnsureAssetPathRegistered"/> で Guid → cooked パスを
    ///    ランタイムへ登録する(シーン外アセットはこれが無いと解決できずタイムアウトする)
    ///  - 返信(RGBA8)を JPEG 化して .znasset の Thumbnail セクションへアトミックに後書きし、
    ///    IThumbnailService.Invalidate で表示側に取り直させる(payload/bulk はバイト保存 = cook 鮮度不変)
    ///  - 自動要求はアセット×ランタイムセッション単位で dedupe(失敗=無応答でも要求スパムしない。
    ///    ランタイム再接続でクリア = 再起動ごとに 1 回だけ再試行)
    ///  - 未接続中の要求はキューし、接続時にまとめて送る
    /// </summary>
    internal sealed class ThumbnailGenerationService : IThumbnailGenerationService
    {
        // ランタイム側 AssetThumbnailSubsystem が対応する型。ID は宣言型から引く(値を複写しない)。
        private static readonly AssetTypeId[] SupportedTypes =
        {
            AssetTypeId.Of(typeof(StaticMeshAsset)),
            AssetTypeId.Of(typeof(SkinnedMeshAsset)), // バインドポーズ表示。StaticMesh と同じステージ
            AssetTypeId.Of(typeof(PrefabAsset)),
            AssetTypeId.Of(typeof(MaterialAsset)),
            AssetTypeId.Of(typeof(MaterialInstanceAsset)), // cook 産物は Material なのでランタイムは同経路
            AssetTypeId.Of(typeof(AnimClipAsset)), // 骨格/見た目メッシュはエディタが解決して要求に同梱。時刻 0 のポーズ
        };

        private static readonly AssetTypeId AnimClipTypeId = AssetTypeId.Of(typeof(AnimClipAsset));

        private readonly RuntimeChannel _channel;
        private readonly SceneSyncService _sync;
        private readonly IRuntimeHost _runtime;
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly IThumbnailService _thumbnails;
        private readonly AnimationPreviewResolver _animResolver;
        private readonly ILogService _log;

        // UI スレッド限定(SceneSyncService と同じ制約)。
        private readonly HashSet<AssetId> _sessionRequested = new();
        private readonly List<(AssetId Id, AssetTypeId TypeId)> _pendingWhileDisconnected = new();

        public ThumbnailGenerationService(
            RuntimeChannel channel,
            SceneSyncService sync,
            IRuntimeHost runtime,
            IAssetRegistry registry,
            IContentMount mount,
            IThumbnailService thumbnails,
            AnimationPreviewResolver animResolver,
            ILogService log)
        {
            _channel = channel;
            _sync = sync;
            _runtime = runtime;
            _registry = registry;
            _mount = mount;
            _thumbnails = thumbnails;
            _animResolver = animResolver;
            _log = log;

            // 受信は IPC スレッド。ファイル IO と JPEG エンコードはそのまま背景で行い、UI へは
            // Invalidate 経由(表示側が自分でマーシャリング)でしか触れない。
            _channel.On<ZenEditor.Generated.Cpp.AssetThumbnailReadyMsgReader>(OnThumbnailReady);
            // 接続イベントは accept スレッド。dedupe/キューは UI スレッド所有なのでマーシャリングする。
            _channel.RuntimeConnected += () => Dispatcher.UIThread.Post(FlushOnConnect);
        }

        public bool IsAvailable => _runtime.IsRunning;

        public bool CanGenerate(AssetTypeId typeId) => Array.IndexOf(SupportedTypes, typeId) >= 0;

        public void Request(AssetId id, AssetTypeId typeId, bool userInitiated = false)
        {
            if (!id.IsValid || !CanGenerate(typeId))
            {
                return;
            }
            // 自動要求はセッション内 1 回まで(失敗はランタイム無応答なので、これが再試行の唯一の抑止)。
            // userInitiated も Add はする(以後の自動要求を吸収)が、既登録でも送る=明示的な再生成。
            if (!_sessionRequested.Add(id) && !userInitiated)
            {
                return;
            }
            if (!IsAvailable)
            {
                if (!_pendingWhileDisconnected.Contains((id, typeId)))
                {
                    _pendingWhileDisconnected.Add((id, typeId));
                }
                return;
            }
            Send(id, typeId);
        }

        private void Send(AssetId id, AssetTypeId typeId)
        {
            // シーン外アセットでもランタイムが Guid を解決できるよう、cooked パス(+依存)を先に登録する。
            // cook-on-resolve が非同期に走った場合、登録は要求より遅れて届くが、ランタイム側の
            // Loading フェーズが毎フレーム再試行して拾う契約。
            _sync.EnsureAssetPathRegistered(id);
            if (typeId == AnimClipTypeId)
            {
                // cooked クリップは骨格参照を持たない(ImportMap 空)ため、骨格と見た目メッシュは
                // ここで解決してパス登録し、要求に同梱する(プレビュー窓と同じ規則)。
                AssetId skeleton = _animResolver.ResolveSkeleton(id);
                if (!skeleton.IsValid)
                {
                    // 骨格未設定のクリップは描けない(想定内の状態。起動時のバックフィルで結べなかったもの=
                    // 同一ソースの骨格が 0 または複数)。警告で埋めず Info で 1 行だけ。
                    _log.Log(LogLevel.Info,
                        $"サムネイル: AnimClip {id} は Skeleton 未設定のため生成しません(ビューアの詳細で骨格を指定するか、由来 FBX を再インポート)",
                        category: "Thumbnail");
                    return;
                }
                AssetId mesh = _animResolver.ResolvePreviewMesh(skeleton);
                _sync.EnsureAssetPathRegistered(skeleton);
                if (mesh.IsValid)
                {
                    _sync.EnsureAssetPathRegistered(mesh);
                }
                _ = _channel.SendRenderAssetThumbnailAsync(id, typeId.Value, skeleton: skeleton, skinnedMesh: mesh);
                return;
            }
            _ = _channel.SendRenderAssetThumbnailAsync(id, typeId.Value);
        }

        // ランタイム(再)接続: 新しいランタイムセッションなので dedupe を張り直し、未接続中に
        // 溜まった要求をまとめて送る。
        private void FlushOnConnect()
        {
            _sessionRequested.Clear();
            if (_pendingWhileDisconnected.Count == 0)
            {
                return;
            }
            var pending = _pendingWhileDisconnected.ToArray();
            _pendingWhileDisconnected.Clear();
            foreach ((AssetId id, AssetTypeId typeId) in pending)
            {
                _sessionRequested.Add(id);
                Send(id, typeId);
            }
        }

        // 返信: JPEG 化 → Thumbnail セクション差し替え → 表示側へ無効化通知(IPC スレッド)。
        private void OnThumbnailReady(ZenEditor.Generated.Cpp.AssetThumbnailReadyMsgReader ready)
        {
            AssetId id = ready.AssetGuid;
            try
            {
                if (!_registry.TryGetAsset(id, out AssetRecord record)
                    || !_mount.TryResolve(record.Path, out string filePath))
                {
                    _log.Log(LogLevel.Warning,
                        $"サムネイル書き込み先が見つかりません: {id}", category: "Thumbnail");
                    return;
                }
                // RGBA8 → JPEG(長辺 256 へ縮小。ランタイム出力が 256 ならそのままエンコード)。
                byte[] jpeg = Image.Thumbnail.FromRgba(
                    ready.Rgba, (int)ready.Width, (int)ready.Height);
                if (!AssetFile.ReplaceThumbnail(filePath, jpeg))
                {
                    _log.Log(LogLevel.Warning,
                        $"サムネイルの書き込みに失敗しました: {record.Path}", category: "Thumbnail");
                    return;
                }
                _thumbnails.Invalidate(id); // タイル/詳細パネルが取り直す(Invalidated イベント)
                _log.Log(LogLevel.Info,
                    $"サムネイルを更新しました: {record.Path} ({ready.Width}x{ready.Height})",
                    category: "Thumbnail");
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Error, $"サムネイル書き込みで例外: {e.Message}", category: "Thumbnail");
            }
        }
    }
}
