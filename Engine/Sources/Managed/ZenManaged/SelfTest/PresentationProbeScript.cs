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

        Check(Screen.FadeOut(0.0f));
        Check(Screen.TryGetFade(out float alpha, out ScreenFadePhase phase) && alpha == 1.0f && phase == ScreenFadePhase.Black);
        Check(Screen.FadeIn(0.5f, waitForTextures: true, maxWaitSeconds: 2.0f));
        Check(Screen.TryGetFade(out _, out ScreenFadePhase waiting) && waiting == ScreenFadePhase.WaitingForTextures);
        // カメラ添付の無い World = 次のショットのカメラを引けない = 0(出せない)。
        Check(Camera.PrefetchTarget(Entity, 1.0f) == 0u);
        // チケットの状態と打ち切りは native の口へそのまま届く(テストの偽物が 7 番を Degraded と答える)。
        CameraPrefetchState state = Camera.GetPrefetchState(7u);
        Check(state == CameraPrefetchState.Degraded);
        Camera.CancelPrefetch(7u);
        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(passed, total, (float)state), rotation, scale);
        }
    }
}
