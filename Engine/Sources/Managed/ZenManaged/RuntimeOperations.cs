using System.Globalization;
using System.Text;
using System.Text.Json;

namespace ZenManaged;

/// <summary>
/// ランタイム側の operation ハンドラ(C# が持つもの。Docs/Design/GameVerificationLoop.md §7.1)。
/// native(GameControlOperations)が名前と params JSON を渡し、応答は <c>Native.Api.RuntimeOperationReply</c>(requestId 相関)で返す。
/// 同期で返すもの(game.state / game.hash / input.inject / playtest.list)と、後で返すもの(playtest.run)がある。
/// </summary>
internal static class RuntimeOperations
{
    private static ulong _sessionId;

    /// <summary>game.reset ごとのセッション番号(native と揃えるため params で受け取る)。</summary>
    internal static ulong SessionId => _sessionId;

    /// <summary>戻り値 1 = 受け付けた / 0 = 無い名前。</summary>
    internal static int Dispatch(ulong requestId, string name, string paramsJson)
    {
        JsonDocument? document = null;
        try
        {
            if (!string.IsNullOrWhiteSpace(paramsJson))
            {
                document = JsonDocument.Parse(paramsJson);
            }
        }
        catch (JsonException e)
        {
            Reply(requestId, false, "{}", "invalid params JSON: " + e.Message);
            return 1;
        }
        using (document)
        {
            JsonElement root = document?.RootElement ?? default;
            if (root.ValueKind == JsonValueKind.Object && root.TryGetProperty("sessionId", out JsonElement session) && session.TryGetUInt64(out ulong sid))
            {
                _sessionId = sid; // ランタイム(GameControlOperations)が転送時に注入する値
            }
            if (root.ValueKind == JsonValueKind.Object && root.TryGetProperty("_tick", out JsonElement tickElement) && tickElement.TryGetUInt64(out ulong tick))
            {
                ZTime.Tick = tick; // 同期点の完了 tick(native ScriptHost::InvokeRuntimeOperation が注入。Update 中に写した値は 1 つ古い)
            }
            switch (name)
            {
                case "game.state":
                {
                    bool design = root.ValueKind == JsonValueKind.Object && root.TryGetProperty("includeDesign", out JsonElement d) && d.ValueKind == JsonValueKind.True;
                    string? select = root.ValueKind == JsonValueKind.Object && root.TryGetProperty("select", out JsonElement s) && s.ValueKind == JsonValueKind.String ? s.GetString() : null;
                    int max = root.ValueKind == JsonValueKind.Object && root.TryGetProperty("maxEntities", out JsonElement m) && m.TryGetInt32(out int mv) && mv > 0 ? mv : 5000;
                    Reply(requestId, true, GameStateSnapshot.WriteJson(_sessionId, design, string.IsNullOrEmpty(select) ? null : select, max), "");
                    return 1;
                }
                case "game.hash":
                {
                    string json = "{\"sessionId\":" + _sessionId.ToString(CultureInfo.InvariantCulture)
                        + ",\"tick\":" + ZTime.Tick.ToString(CultureInfo.InvariantCulture)
                        + ",\"hash\":\"" + GameStateSnapshot.ComputeHash().ToString("x16", CultureInfo.InvariantCulture) + "\"}";
                    Reply(requestId, true, json, "");
                    return 1;
                }
                case "input.inject":
                {
                    if (root.ValueKind != JsonValueKind.Object || !root.TryGetProperty("action", out JsonElement action) || action.ValueKind != JsonValueKind.String)
                    {
                        Reply(requestId, false, "{}", "params.action is required (action name)");
                        return 1;
                    }
                    int player = root.TryGetProperty("player", out JsonElement p) && p.TryGetInt32(out int pv) ? pv : 0;
                    uint hold = root.TryGetProperty("holdTicks", out JsonElement h) && h.TryGetUInt32(out uint hv) && hv > 0 ? hv : 1u;
                    bool pressed = root.TryGetProperty("pressed", out JsonElement pr) && pr.ValueKind == JsonValueKind.True;
                    // atTick: 適用開始 tick(省略 = 次の tick)。過去は失敗(§4.2)。
                    uint delay = 0;
                    if (root.TryGetProperty("atTick", out JsonElement at) && at.TryGetUInt64(out ulong atTick))
                    {
                        if (atTick <= ZTime.Tick)
                        {
                            Reply(requestId, false, "{}", $"tickPassed: atTick {atTick} <= current tick {ZTime.Tick}");
                            return 1;
                        }
                        delay = (uint)(atTick - ZTime.Tick - 1);
                    }
                    float x = 0, y = 0, z = 0;
                    if (root.TryGetProperty("value", out JsonElement value))
                    {
                        switch (value.ValueKind)
                        {
                            case JsonValueKind.True: x = 1.0f; break;
                            case JsonValueKind.False: x = 0.0f; break;
                            case JsonValueKind.Number: x = (float)value.GetDouble(); break;
                            case JsonValueKind.Array:
                            {
                                int i = 0;
                                foreach (JsonElement e in value.EnumerateArray())
                                {
                                    float f = (float)e.GetDouble();
                                    if (i == 0) x = f; else if (i == 1) y = f; else if (i == 2) z = f;
                                    ++i;
                                }
                                break;
                            }
                            default:
                                Reply(requestId, false, "{}", "params.value must be bool, number or [x,y,z]");
                                return 1;
                        }
                    }
                    bool accepted;
                    unsafe
                    {
                        string actionName = action.GetString() ?? "";
                        accepted = Native.Api.InputInject != null
                            && Native.WithUtf8(actionName, ptr => Native.Api.InputInject(player, (byte*)ptr, x, y, z, delay, hold, pressed ? 1 : 0)) != 0;
                    }
                    if (!accepted)
                    {
                        Reply(requestId, false, "{}", "unknown action or player (check the InputAction name and the player index)");
                        return 1;
                    }
                    ulong from = ZTime.Tick + 1 + delay;
                    Reply(requestId, true, "{\"accepted\":true,\"appliedFrom\":" + from.ToString(CultureInfo.InvariantCulture)
                        + ",\"appliedTo\":" + (from + hold - 1).ToString(CultureInfo.InvariantCulture) + "}", "");
                    return 1;
                }
                case "playtest.list":
                    Reply(requestId, true, PlayTestRunner.ListJson(), "");
                    return 1;
                case "playtest.cancel":
                {
                    string? running = PlayTestRunner.Running;
                    bool cancelled = PlayTestRunner.Cancel();
                    Reply(requestId, true, "{\"cancelled\":" + (cancelled ? "true" : "false") + ",\"name\":\"" + (running ?? "") + "\"}", "");
                    return 1;
                }
                case "playtest.run":
                {
                    string? testName = root.ValueKind == JsonValueKind.Object && root.TryGetProperty("name", out JsonElement n) && n.ValueKind == JsonValueKind.String ? n.GetString() : null;
                    if (string.IsNullOrEmpty(testName))
                    {
                        Reply(requestId, false, "{}", "params.name is required (see playtest.list)");
                        return 1;
                    }
                    if (!PlayTestRunner.Start(testName, (ok, json) => Reply(requestId, ok, json, ok ? "" : "play test reported failures (see result.failures)"), out string error))
                    {
                        Reply(requestId, false, "{}", error);
                    }
                    return 1;
                }
                case "settings.describe":
                case "settings.get":
                case "settings.set":
                case "settings.reset":
                {
                    // ユーザー設定(Docs/Design/UserSettings.md §3.4 の 5)。Play していなくても使える。
                    (bool ok, string json, string error) = SettingsOperations.Handle(name, root);
                    Reply(requestId, ok, json, error);
                    return 1;
                }
                default:
                    return 0;
            }
        }
    }

    private static unsafe void Reply(ulong requestId, bool ok, string resultJson, string error)
    {
        if (Native.Api.RuntimeOperationReply == null)
        {
            return;
        }
        byte[] json = Encoding.UTF8.GetBytes(resultJson + "\0");
        byte[] err = Encoding.UTF8.GetBytes(error + "\0");
        fixed (byte* j = json)
        fixed (byte* e = err)
        {
            Native.Api.RuntimeOperationReply(requestId, ok ? 1 : 0, j, e);
        }
    }
}
