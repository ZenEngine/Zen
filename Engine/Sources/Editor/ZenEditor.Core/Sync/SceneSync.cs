using System;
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
    public sealed record SpawnEntity(ChangeStamp Stamp, EntityId Id, EntityId Parent, int Index, string Name) : SceneSyncMessage(Stamp);
    public sealed record DestroyEntity(ChangeStamp Stamp, EntityId Id) : SceneSyncMessage(Stamp);
    public sealed record RenameEntityMsg(ChangeStamp Stamp, EntityId Id, string Name) : SceneSyncMessage(Stamp);
    public sealed record ReparentEntityMsg(ChangeStamp Stamp, EntityId Id, EntityId Parent, int Index) : SceneSyncMessage(Stamp);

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
