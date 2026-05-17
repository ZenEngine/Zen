using Microsoft.AspNetCore.SignalR;

namespace ImageTest.WebApp.Hubs;

/// <summary>
/// テストラン結果のリアルタイム通知を配信する SignalR ハブ。
/// クライアントは特定の runId グループに参加することで、
/// そのランの更新のみを受信できる。
/// </summary>
public sealed class TestRunHub : Hub
{
    /// <summary>特定のランの更新グループに参加する。</summary>
    public async Task JoinRunGroup(string runId)
    {
        await Groups.AddToGroupAsync(Context.ConnectionId, RunGroupName(runId));
    }

    /// <summary>特定のランの更新グループから離脱する。</summary>
    public async Task LeaveRunGroup(string runId)
    {
        await Groups.RemoveFromGroupAsync(Context.ConnectionId, RunGroupName(runId));
    }

    public static string RunGroupName(string runId) => $"run-{runId}";
}
