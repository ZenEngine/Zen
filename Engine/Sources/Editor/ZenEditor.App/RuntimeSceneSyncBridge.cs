using System;
using ZenEditor.Core.Sync;
using ZenEditor.Ipc;

namespace ZenEditor.App
{
    /// <summary>
    /// <see cref="ISceneSyncBridge"/> のランタイム実装。編集モデルの <see cref="SceneSyncMessage"/> を
    /// IPC の型付きシーン同期 op(C++ EditorLinkMessages.h の Scene*Msg。wire 直列化は生成 Writer)
    /// へ写すだけの薄い層 —— 手書きの wire codec は持たない。
    ///
    /// 受信方向は無い(シーン編集の真実はエディタ側で、ランタイムは適用先)ため
    /// <see cref="Received"/> は発火しない。
    /// </summary>
    internal sealed class RuntimeSceneSyncBridge : ISceneSyncBridge
    {
        private readonly RuntimeChannel _channel;

        public RuntimeSceneSyncBridge(RuntimeChannel channel)
        {
            _channel = channel;
        }

        // 片方向(エディタ → ランタイム)。インターフェース契約のため宣言だけ持つ。
#pragma warning disable CS0067
        public event Action<SceneSyncMessage>? Received;
#pragma warning restore CS0067

        public void Send(SceneSyncMessage message)
        {
            switch (message)
            {
                case BeginLoadLevel m:
                    _ = _channel.SendSceneBeginLoadAsync(m.Level);
                    break;
                case EndLoadLevel:
                    _ = _channel.SendSceneEndLoadAsync();
                    break;
                case SpawnEntity m:
                    _ = _channel.SendSceneSpawnAsync(m.Id.Value, m.Parent.Value, m.Index, m.Name, m.Visible);
                    break;
                case DestroyEntity m:
                    _ = _channel.SendSceneDestroyAsync(m.Id.Value);
                    break;
                case RenameEntityMsg m:
                    _ = _channel.SendSceneRenameAsync(m.Id.Value, m.Name);
                    break;
                case ReparentEntityMsg m:
                    _ = _channel.SendSceneReparentAsync(m.Id.Value, m.Parent.Value, m.Index);
                    break;
                case SetEntityVisibilityMsg m:
                    _ = _channel.SendSceneSetVisibilityAsync(m.Id.Value, m.Visible, m.EditorHidden);
                    break;
                case AttachComponentMsg m:
                    _ = _channel.SendSceneAttachComponentAsync(m.Id.Value, m.ComponentTypeName, m.Fields, m.ComponentId);
                    break;
                case DetachComponentMsg m:
                    _ = _channel.SendSceneDetachComponentAsync(m.Id.Value, m.ComponentTypeName, m.ComponentId);
                    break;
                case EntityReadyMsg m:
                    _ = _channel.SendSceneEntityReadyAsync(m.Id.Value);
                    break;
                case RegisterAssetPathMsg m:
                    _ = _channel.SendSceneRegisterAssetPathAsync(m.Asset, m.AbsolutePath);
                    break;
                case GameSettingsMsg m:
                    _ = _channel.SendSceneGameSettingsAsync(
                        (byte)m.LevelChoice, m.LevelExperience, m.ProjectExperience, m.ProjectDefaultRules,
                        m.CollisionChannels, m.CollisionPresets);
                    break;
                default:
                    throw new NotSupportedException($"Unknown sync message: {message.GetType().Name}");
            }
        }
    }
}
