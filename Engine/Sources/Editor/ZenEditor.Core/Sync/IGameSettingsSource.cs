using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Sync
{
    /// <summary>
    /// プロジェクト設定(ゲーム)の読み口(Docs/Design/GameFramework.md §3)。実体はプロジェクトの Config/Game.toml を読む設定クラス
    /// (ZenEditor.ScriptData の GameProjectSettings)。SceneSyncService がランタイムへ送る起動構成に使う。
    /// </summary>
    public interface IGameSettingsSource
    {
        /// <summary>プロジェクトの既定の Experience(無効 = 指定なし)。</summary>
        AssetId ProjectExperience { get; }

        /// <summary>プロジェクトの既定の GameRules(C# の型の正典名。空 = エンジン標準)。</summary>
        string ProjectDefaultRules { get; }

        /// <summary>衝突チャネル(Config/Collision.toml。空 = 設定なし)。</summary>
        IReadOnlyList<CollisionChannelInfo> CollisionChannels { get; }

        /// <summary>衝突プリセット。</summary>
        IReadOnlyList<CollisionPresetInfo> CollisionPresets { get; }

        /// <summary>設定が変わった(保存された)とき。</summary>
        event Action? Changed;
    }
}
