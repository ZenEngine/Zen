using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;

namespace ZenEditor.Core.Sync
{
    /// <summary>変更の発生元。echo 抑止と適用方向の判定に使う。</summary>
    public enum ChangeOrigin
    {
        Editor,
        Runtime,
    }

    /// <summary>
    /// 同期メッセージに付ける刻印。<see cref="SessionId"/> で自分のコマンド列を識別し(echo 抑止)、
    /// <see cref="Origin"/> で適用方向を、<see cref="Sequence"/> で順序を判断する。
    /// </summary>
    public readonly record struct ChangeStamp(Guid SessionId, ulong Sequence, ChangeOrigin Origin);

    /// <summary>同期方向のモード。Edit=Editor authoritative、Play=sim 受信(dirty にしない)、Possess=Runtime 反映+dirty。</summary>
    public enum SceneSyncMode
    {
        /// <summary>編集モード: Editor が真。Runtime 発の変更は受けない。</summary>
        Edit,

        /// <summary>再生モード: sim を観るが編集モデルへは戻さない(preview 扱い)。</summary>
        Play,

        /// <summary>憑依モード: Runtime 発の変更を編集モデルへ反映する(dirty 化)。</summary>
        Possess,
    }

    /// <summary>Editor ⇄ Runtime の Level スケール同期メッセージ。EntityId を越境キーにする。</summary>
    public abstract record SceneSyncMessage(ChangeStamp Stamp);

    // ---- スナップショット(Level ロード)。Begin..(Spawn)*..End で括り、Runtime は間 suspend する ----
    public sealed record BeginLoadLevel(ChangeStamp Stamp, AssetId Level) : SceneSyncMessage(Stamp);
    public sealed record EndLoadLevel(ChangeStamp Stamp) : SceneSyncMessage(Stamp);

    // ---- 差分コマンド(編集 1 つ = メッセージ 1 つ)。Spawn は親+index を持つので attach 不要 ----
    public sealed record SpawnEntity(ChangeStamp Stamp, EntityId Id, EntityId Parent, int Index, string Name, bool Visible = true) : SceneSyncMessage(Stamp);
    public sealed record DestroyEntity(ChangeStamp Stamp, EntityId Id) : SceneSyncMessage(Stamp);
    public sealed record RenameEntityMsg(ChangeStamp Stamp, EntityId Id, string Name) : SceneSyncMessage(Stamp);
    public sealed record ReparentEntityMsg(ChangeStamp Stamp, EntityId Id, EntityId Parent, int Index) : SceneSyncMessage(Stamp);
    /// <summary>
    /// 可視性(Docs/Design/EntityVisibility.md)。<paramref name="Visible"/> = 永続(Details の Visible in Game)、
    /// <paramref name="EditorHidden"/> = 一時(Outliner の目アイコン。保存しない・PIE に影響しない)。
    /// 2 ビットを 1 op で送り順序問題を無くす。階層合成はランタイム(World)が行う=子は送らない。
    /// </summary>
    public sealed record SetEntityVisibilityMsg(ChangeStamp Stamp, EntityId Id, bool Visible, bool EditorHidden) : SceneSyncMessage(Stamp);

    /// <summary>
    /// エンティティへコンポーネントを付ける(Spawn 後/追加時)。<paramref name="Fields"/> は
    /// <c>StructValueTaggedCodec</c> が書いた ZTFS v2 の完全 document(フィールド名がランタイム reflection との契約)。
    /// ランタイムは型名 → TypeInfo → 生成 → reflection でフィールドを適用する。
    /// <paramref name="ComponentId"/> = セッションのコンポーネント id(オブジェクト参照の解決キー。ランタイムは
    /// これを実行時ハンドルへ対応付ける。0 = 参照されない)。
    /// </summary>
    public sealed record AttachComponentMsg(
        ChangeStamp Stamp, EntityId Id, string ComponentTypeName, byte[] Fields, ulong ComponentId = 0) : SceneSyncMessage(Stamp);

    /// <summary>
    /// エンティティからコンポーネントを取り除く(detail panel の Remove Component 等)。ランタイムは
    /// 型名 → TypeInfo で実型一致の既存コンポーネントを探して破棄する(次フレームの走査で mesh/light も消える)。
    /// 1 エンティティに同型は 1 つ想定なので型名で一意に特定できる。
    /// </summary>
    /// <summary><paramref name="ComponentId"/> = 外す個体(セッションのコンポーネント id)。同じ Entity に同型が複数あっても取り違えない。</summary>
    public sealed record DetachComponentMsg(
        ChangeStamp Stamp, EntityId Id, string ComponentTypeName, ulong ComponentId = 0) : SceneSyncMessage(Stamp);

    /// <summary>
    /// エンティティ完成(Spawn + 全 AttachComponent の後)。ランタイムは World::NotifyEntityReady を発火し、
    /// 物理/アニメーション/描画の結線が cooked 実体化と同じ契約で追従する。既存エンティティへの
    /// AddComponent では送らない。
    /// </summary>
    public sealed record EntityReadyMsg(ChangeStamp Stamp, EntityId Id) : SceneSyncMessage(Stamp);

    /// <summary>
    /// アセット参照 Guid → ファイル絶対パスの対応をランタイムへ供給する(dev: エディタ組込みランタイム前提。
    /// wire にはパス文字列のみ=軽量。ランタイムはマッピングをキャッシュし、実ロードは初回参照時に遅延)。
    /// </summary>
    public sealed record RegisterAssetPathMsg(ChangeStamp Stamp, AssetId Asset, string AbsolutePath) : SceneSyncMessage(Stamp);

    /// <summary>
    /// 起動構成(Docs/Design/GameFramework.md §3): レベル設定・プロジェクト設定の既定の Experience と、プロジェクトの既定の
    /// GameRules。全状態の再送(差分ではない)。スナップショットのたびと、どちらかの設定が変わったときに送る。
    /// ランタイムはエディタの World の起動構成へ書き、Play 開始時に game world へ写す。
    /// </summary>
    public sealed record GameSettingsMsg(
        ChangeStamp Stamp, ExperienceChoice LevelChoice, AssetId LevelExperience, AssetId ProjectExperience, string ProjectDefaultRules,
        IReadOnlyList<CollisionChannelInfo> CollisionChannels, IReadOnlyList<CollisionPresetInfo> CollisionPresets)
        : SceneSyncMessage(Stamp)
    {
        public GameSettingsMsg(
            ChangeStamp stamp, ExperienceChoice levelChoice, AssetId levelExperience, AssetId projectExperience, string projectDefaultRules)
            : this(stamp, levelChoice, levelExperience, projectExperience, projectDefaultRules,
                Array.Empty<CollisionChannelInfo>(), Array.Empty<CollisionPresetInfo>())
        {
        }
    }

    /// <summary>
    /// アセット参照 Guid → ランタイムが読める実ファイル絶対パスの解決(App の IAssetRegistry+IContentMount が実装)。
    /// ランタイムがソースを読めない型(material/texture)は cook 出力のパスを返し(cook-on-resolve)、
    /// cooked が参照する他アセット(material→albedo テクスチャ等)を <paramref name="dependencies"/> で報告する
    /// (SceneSync が依存の RegisterAssetPath も送る)。
    /// </summary>
    public interface ISyncAssetPathResolver
    {
        bool TryResolve(AssetId id, out string absolutePath, out IReadOnlyList<AssetId> dependencies);

        /// <summary>
        /// この id の解決に重い cook(material の Slang コンパイル / texture の BC7 等)が必要か。
        /// false(メッシュ等のソース直読み型、または cook キャッシュが有効)なら <see cref="TryResolve"/> は
        /// 軽量(索引引きのみ)なので、SceneSync は UI スレッドで即時解決してよい。
        /// 既定 false = 常に即時解決(テスト/ヘッドレスの互換動作)。
        /// </summary>
        bool RequiresCook(AssetId id) => false;

        /// <summary>
        /// 非同期版(cook-on-resolve の並列探索が使う)。cook 中の同じアセットを別の要求が待つときに**スレッドを止めない**
        /// 実装を想定する(EditorPerfMeasurement.md §11)。失敗(未登録・cook 失敗・循環)は null。
        /// 既定は <see cref="TryResolve"/> を呼び出し元のスレッドで同期に呼んで包む(テスト・軽量実装用)。
        /// </summary>
        Task<ResolvedAssetPath?> ResolveAsync(AssetId id) =>
            Task.FromResult(TryResolve(id, out string absolutePath, out IReadOnlyList<AssetId> dependencies)
                ? new ResolvedAssetPath(absolutePath, dependencies) : null);

        /// <summary>
        /// <paramref name="id"/> を**cook の入力として読んだ**(Include 依存の記録がある)、このセッションで解決済みの資産。
        /// ランタイムの参照(<see cref="ResolvedAssetPath.Dependencies"/>)には現れない依存(例: マテリアルインスタンスの中間の親)
        /// を保存したとき、作り直して送り直す相手を引くのに使う(Docs/Design/MaterialInstance.md §4)。既定は空。
        /// </summary>
        IReadOnlyList<AssetId> CookedDependentsOf(AssetId id) => Array.Empty<AssetId>();
    }

    /// <summary>解決結果: ランタイムが読む実ファイルの絶対パスと、product が実行時に参照する他アセット。</summary>
    public sealed record ResolvedAssetPath(string AbsolutePath, IReadOnlyList<AssetId> Dependencies);

    /// <summary>
    /// Editor ⇄ Runtime のトランスポート seam。実体は gRPC(将来)、テストは fake のループバック。
    /// </summary>
    public interface ISceneSyncBridge
    {
        /// <summary>メッセージを相手側へ送る。</summary>
        void Send(SceneSyncMessage message);

        /// <summary>相手側からメッセージを受け取る。</summary>
        event Action<SceneSyncMessage>? Received;
    }
}
