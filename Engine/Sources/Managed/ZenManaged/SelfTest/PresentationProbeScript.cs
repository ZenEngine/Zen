using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests / ScriptPresentationTest)用: 画面フェードと見え方の先読み(interop v37)が native の
/// IViewPresentation まで届くか。1 回目の Update で呼び、結果を transform に書く:
/// X = 通ったチェック数、Y = チェック総数、Z = 先読みの状態(CameraPrefetchState)。
/// </summary>
[Component]
public sealed class PresentationProbeScript : Component
{
    private bool _done;

    [Update]
    internal void Update(in TickContext context)
    {
        if (_done)
        {
            return;
        }
        _done = true;
        int passed = 0;
        int total = 0;
        void Check(bool ok)
        {
            total++;
            if (ok)
            {
                passed++;
            }
        }

        Screen.FadeOut(0.0f);
        ScreenFade black = Screen.GetFade();
        Check(black.Alpha == 1.0f && black.Phase == ScreenFadePhase.Black);
        Screen.FadeIn(0.5f, waitForTextures: true, maxWaitSeconds: 2.0f);
        Check(Screen.GetFade().Phase == ScreenFadePhase.WaitingForTextures);
        // 在らないビュー(フェードの無いビュー 3)への操作は例外。
        Check(Throws(() => Screen.GetFade(View.ForPlayer(3))));
        // カメラ添付の無い World = ビューが無い = 先読みは例外(出さない)。
        Check(!View.Main.Exists && Throws(() => Camera.TryPrefetchTarget(Entity, out _, 1.0f)));
        // 先読みの状態と打ち切りは native の口へそのまま届く(テストの偽物が 7 番を Degraded と答える)。
        var prefetch = new CameraPrefetch(7u);
        CameraPrefetchState state = prefetch.State;
        Check(state == CameraPrefetchState.Degraded);
        prefetch.Cancel();
        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(passed, total, (float)state), rotation, scale);
        }
    }

    private static bool Throws(System.Action action)
    {
        try
        {
            action();
            return false;
        }
        catch (InvalidOperationException)
        {
            return true;
        }
    }
}
