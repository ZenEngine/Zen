using System;
using System.Collections.Generic;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection.Entities;
using ZenEditor.UndoRedo;

namespace ZenEditor.Operations.Headless
{
    /// <summary>
    /// 編集のために開いたエンティティのアセット(レベル / Prefab)1 つ(Docs/Design/SceneEditModel.md §4・§5、Operations.md §6f)。
    /// ハンドラは <see cref="Apply"/> で変更を当て、<see cref="CommitAsync"/> で確定する。
    /// 実行ホストの違い(どの文書を使い、どう保存するか)はこの実装だけが知る。開いてから確定までの間に await しない。
    /// </summary>
    public abstract class EntityAssetEdit
    {
        protected EntityAssetEdit(EntityDocument document, string virtualPath)
        {
            Document = document;
            VirtualPath = virtualPath;
        }

        /// <summary>編集する文書。エディタでそのアセットが開いていれば GUI と同じ文書(Undo・dirty・ランタイム同期が乗る)。</summary>
        public EntityDocument Document { get; }

        public string VirtualPath { get; }

        /// <summary>エディタで開いている文書へ当てているか(応答の表示用)。</summary>
        public abstract bool IsOpenInEditor { get; }

        /// <summary>
        /// 文書の拡張(Prefab の配置など)のデータがあるのに読み込んでいない(ファイルから組んだ文書)。このとき拡張が持つ個体
        /// (配置された Prefab の派生個体)は文書に現れないので、親を消すと配置の記録が残り、次に開いたときルートへ復活する。
        /// 構造を壊しうる操作(削除)はこれが真なら拒否する。
        /// </summary>
        public virtual bool HasUnloadedExtensions => false;

        /// <summary>
        /// 計画した変更を 1 回で当てる(<see cref="EntityEdits.Apply"/>)。エディタで開いている文書では、消える個体を同じ Undo の中で
        /// 選択から外す(GUI の削除と同じ)。
        /// </summary>
        public virtual void Apply(IReadOnlyList<ISceneChange> changes, string label) => EntityEdits.Apply(Document, changes, label);

        /// <summary>確定する。<paramref name="save"/> = ファイルへ保存する。戻り値 = 保存したか。</summary>
        public abstract Task<bool> CommitAsync(bool save, CancellationToken cancellation = default);
    }

    /// <summary>
    /// 読むために開いたエンティティのアセット(<see cref="IEntityAssetEditHost.ReadAsync"/>)。<see cref="Document"/> は読むだけ(変更を当てない・確定しない)。
    /// <see cref="HasUnloadedExtensions"/> = ファイルから組んだので Prefab の配置の派生個体が載っていない。
    /// </summary>
    public sealed record EntityAssetView(EntityDocument Document, string VirtualPath, bool IsOpenInEditor, bool HasUnloadedExtensions);

    /// <summary>
    /// エンティティのアセット(レベル / Prefab)を読み書きする op の窓口。実装は zen.exe(ファイル)とエディタ(開いている文書 / ファイル + 差し替え)。
    /// 今開けるのは <see cref="LevelAsset"/> だけ(Prefab と、エディタで開いている Prefab のタブの文書は Operations.md §6f の段 2 で広げる)。
    /// </summary>
    public interface IEntityAssetEditHost
    {
        /// <summary><see cref="OperationHosts"/> の値(応答に載せる)。</summary>
        string Name { get; }

        /// <summary>アセットを編集のために開く。無い・型違い・スキーマが無い場合は <see cref="OperationException"/>。</summary>
        Task<EntityAssetEdit> OpenAsync(string levelPath, CancellationToken cancellation = default);

        /// <summary>
        /// アセットを読むために開く(一覧など)。編集と違い、エディタでの操作の途中(ドラッグ・ストローク)でも拒否しない
        /// (何も当てないので Undo の単位に混ざらない)。失敗の条件は <see cref="OpenAsync"/> と同じ。
        /// </summary>
        Task<EntityAssetView> ReadAsync(string levelPath, CancellationToken cancellation = default);
    }

    /// <summary>
    /// ファイルからエンティティのアセットを読み、実体モデルへ組み直して一時的な文書を作る(両ホストの「開いていないアセット」の共通の組み方)。
    /// 拡張(Prefab の配置など)は載せない = 派生個体は現れず、拡張のブロブは触らずにそのまま保存し直す。
    /// </summary>
    public static class EntityAssetFiles
    {
        private static readonly AssetOpenOptions Options = new()
        {
            Kind = "Level",
            NotFoundHint = "Use `zen assets find <name> --type Level` to look up the level path.",
        };

        public sealed record OpenedLevel(LevelAsset Level, string VirtualPath, string RealPath, AssetFileHeader Header, EntityDocument Document)
        {
            /// <summary>拡張のデータ(ブロブ)を持っている = この文書には載っていない個体がある(<see cref="EntityAssetEdit.HasUnloadedExtensions"/>)。</summary>
            public bool HasExtensionData => Level.Extensions.Count > 0;
        }

        public static OpenedLevel Open(IContentMount mount, AssetSerializer serializer, EntityFactory? factory, string levelPath)
        {
            if (factory == null)
            {
                throw new OperationException("the reflection schema is not available, so level components cannot be read")
                    { Hint = SchemaHint.Missing };
            }
            (string path, string real, AssetFileHeader header) = Resolve(mount, levelPath);
            if (serializer.Read(real) is not LevelAsset level)
            {
                throw AssetEditPaths.WrongType(levelPath, typeof(LevelAsset), Options);
            }
            EntityAssetPersistence.Hydrate(level, factory);
            // 履歴は捨てる(この文書の Undo は誰も使わない)。編集入口と変更の形は開いている文書と同じ。
            var document = new EntityDocument(level, new UndoRedoHistory());
            return new OpenedLevel(level, path, real, header, document);
        }

        public static (string VirtualPath, string RealPath, AssetFileHeader Header) Resolve(IContentMount mount, string levelPath) =>
            AssetEditPaths.Resolve(mount, levelPath, typeof(LevelAsset), Options);

        /// <summary>保存の直前処理(拡張のブロブの退避など)を済ませて、同じ id・エディタメタデータで直列化する。</summary>
        public static byte[] Serialize(AssetSerializer serializer, OpenedLevel opened)
        {
            opened.Document.Session.PrepareForSave();
            return serializer.Write(opened.Level, opened.Header.AssetId, opened.Header.EditorMetadata);
        }
    }

    /// <summary>zen.exe の確定の窓口: ファイルから組んだ文書へ当て、ファイルへ書く。</summary>
    public sealed class HeadlessEntityAssetEditHost(IContentMount mount, AssetSerializer serializer, EntityFactory? factory = null) : IEntityAssetEditHost
    {
        public string Name => OperationHosts.Headless;

        public Task<EntityAssetEdit> OpenAsync(string levelPath, CancellationToken cancellation = default) =>
            Task.FromResult<EntityAssetEdit>(new FileLevelEdit(EntityAssetFiles.Open(mount, serializer, factory, levelPath), serializer));

        public Task<EntityAssetView> ReadAsync(string levelPath, CancellationToken cancellation = default)
        {
            EntityAssetFiles.OpenedLevel opened = EntityAssetFiles.Open(mount, serializer, factory, levelPath);
            return Task.FromResult(new EntityAssetView(opened.Document, opened.VirtualPath, IsOpenInEditor: false, opened.HasExtensionData));
        }

        private sealed class FileLevelEdit(EntityAssetFiles.OpenedLevel opened, AssetSerializer serializer)
            : EntityAssetEdit(opened.Document, opened.VirtualPath)
        {
            public override bool IsOpenInEditor => false;

            public override bool HasUnloadedExtensions => opened.HasExtensionData;

            public override Task<bool> CommitAsync(bool save, CancellationToken cancellation = default)
            {
                if (!save)
                {
                    return Task.FromResult(false);
                }
                File.WriteAllBytes(opened.RealPath, EntityAssetFiles.Serialize(serializer, opened));
                return Task.FromResult(true);
            }
        }
    }
}
