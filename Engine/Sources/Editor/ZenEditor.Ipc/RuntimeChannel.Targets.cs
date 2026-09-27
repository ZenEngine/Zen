using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Net.Sockets;
using ZenEditor.Generated.Cpp;

namespace ZenEditor.Ipc
{
    // 接続ごとのターゲット管理(Docs/Design/RuntimeTargets.md §5/§8)。
    //  - 接続 1 本 = 1 RuntimeTarget。最初の 1 通(TargetHello)で身元を確定する。
    //  - LaunchId が「編集ビューポート用に発行した値」なら固定の接続先(= 既存 API の宛先。On<T>/SendXxx/RuntimeConnected)。
    //  - それ以外は操作対象の候補。操作対象はユーザーが選ぶ。このエディタが起動したゲームだけは接続時に自動で選ぶ。
    //  - 対象が落ちても別の候補へは切り替えない(切断のまま一覧に残す)。
    public sealed partial class RuntimeChannel
    {
        private readonly object _targetGate = new();
        private readonly List<RuntimeTarget> _targets = new();
        private RuntimeTarget? _editorViewport;
        private RuntimeTarget? _activeTarget;
        private string? _editorViewportLaunchId;
        private readonly ConcurrentDictionary<string, string> _gameLaunches = new(); // LaunchId → 枠
        private long _nextSessionId;

        // 全ターゲットから受けるハンドラ(ログ・コンソール応答・キャプチャ等)。On<T> は編集ビューポートからだけ。
        private readonly ConcurrentDictionary<uint, Action<RuntimeTarget, byte[]>> _targetHandlers = new();

        /// <summary>ターゲット一覧(接続・切断・身元確定)が変わった。どのスレッドからも届く。</summary>
        public event Action? TargetsChanged;

        /// <summary>操作対象が変わった。どのスレッドからも届く。</summary>
        public event Action? ActiveTargetChanged;

        /// <summary>接続中の編集ビューポート(無ければ null)。</summary>
        public RuntimeTarget? EditorViewportTarget => Volatile.Read(ref _editorViewport);

        /// <summary>
        /// ユーザーが選んだ操作対象。null = 編集ビューポート(既定)。切断済みでも選択は保持する
        /// (勝手に別の候補へ切り替えない)。
        /// </summary>
        public RuntimeTarget? ActiveTarget => Volatile.Read(ref _activeTarget);

        /// <summary>操作(コンソール・キャプチャ・Pause/Step)の実際の宛先。</summary>
        public RuntimeTarget? OperationTarget => ActiveTarget ?? EditorViewportTarget;

        /// <summary>接続中のターゲット+切断済みの操作対象(選択中のものだけ残る)。</summary>
        public IReadOnlyList<RuntimeTarget> Targets
        {
            get
            {
                lock (_targetGate)
                {
                    return _targets.ToArray();
                }
            }
        }

        /// <summary>
        /// 編集ビューポート用の起動を登録し、ランタイムへ渡す LaunchId(--launch=)を返す。
        /// 以後この値で名乗った接続が固定の接続先になる(前の登録は置き換え)。
        /// </summary>
        public string RegisterEditorViewportLaunch()
        {
            string launchId = Guid.NewGuid().ToString("N");
            Volatile.Write(ref _editorViewportLaunchId, launchId);
            return launchId;
        }

        /// <summary>
        /// ゲーム実行の起動を登録し LaunchId を返す。<paramref name="slot"/> は起動設定内の枠
        /// (再起動しても同じ枠 = 同じ名前で一覧に出る)。この値で名乗った接続は自動で操作対象になる。
        /// </summary>
        public string RegisterGameLaunch(string slot)
        {
            string launchId = Guid.NewGuid().ToString("N");
            _gameLaunches[launchId] = slot;
            return launchId;
        }

        /// <summary>操作対象を選ぶ(null / 編集ビューポート = 既定に戻す)。</summary>
        public void SetActiveTarget(RuntimeTarget? target)
        {
            if (target != null && target.IsEditorViewport)
            {
                target = null;
            }
            lock (_targetGate)
            {
                RuntimeTarget? previous = _activeTarget;
                if (ReferenceEquals(previous, target))
                {
                    return;
                }
                Volatile.Write(ref _activeTarget, target);
                // 切断済みで残していた旧選択は、選択が外れた時点で一覧から落とす。
                if (previous is { IsConnected: false })
                {
                    _targets.Remove(previous);
                }
            }
            ActiveTargetChanged?.Invoke();
            TargetsChanged?.Invoke();
        }

        /// <summary>
        /// メッセージ型 <typeparamref name="T"/> を**全ターゲットから**受けるハンドラ(送り手付き)。
        /// <see cref="On{T}"/>(編集ビューポートからだけ)と同じ型に両方登録しないこと(二重に処理される)。
        /// 1 型 1 ハンドラ(後勝ち)。ソケット読みスレッドで呼ばれる。
        /// </summary>
        public void OnTarget<T>(Action<RuntimeTarget, T> handler) where T : IZenIpcMessage<T>
        {
            _targetHandlers[T.TypeKey] = (target, payload) =>
            {
                if (T.TryRead(payload, out T message))
                {
                    handler(target, message);
                }
            };
        }

        /// <summary>型 <typeparamref name="T"/> の全ターゲット用ハンドラを外す。</summary>
        public void OffTarget<T>() where T : IZenIpcMessage<T> => _targetHandlers.TryRemove(T.TypeKey, out _);

        /// <summary>
        /// ランタイムのコンソールコマンドを指定ターゲットで実行する(null = 編集ビューポート)。
        /// 切断済み・未接続なら何もしない。
        /// </summary>
        public Task SendConsoleCommandAsync(RuntimeTarget? target, string commandLine, ulong requestId = 0) =>
            SendToAsync(target ?? EditorViewportTarget, ConsoleCommandMsgWriter.TypeKey,
                new ConsoleCommandMsgWriter { CommandLine = commandLine, RequestId = requestId }.Build());

        /// <summary>
        /// operation をランタイムへ委譲する(RuntimeOperationMsg。Docs/Design/GameVerificationLoop.md §7.1)。応答は
        /// RuntimeOperationResultMsg(同じ requestId)。切断済み・未接続なら何もしない。
        /// </summary>
        public Task SendRuntimeOperationAsync(RuntimeTarget? target, ulong requestId, string name, string paramsJson) =>
            SendToAsync(target ?? EditorViewportTarget, RuntimeOperationMsgWriter.TypeKey,
                new RuntimeOperationMsgWriter { RequestId = requestId, Name = name, ParamsJson = paramsJson }.Build());

        /// <summary>指定ターゲットのビューポート PNG を要求する(null = 編集ビューポート。引数は同名の既存版と同じ)。</summary>
        public Task SendCaptureViewportAsync(RuntimeTarget? target, ulong requestId, ulong sessionId, uint maxWidth,
            uint maxHeight, bool assetPreview = false) =>
            SendToAsync(target ?? EditorViewportTarget, CaptureViewportMsgWriter.TypeKey, new CaptureViewportMsgWriter
            {
                RequestId = requestId,
                SessionId = sessionId,
                MaxWidth = maxWidth,
                MaxHeight = maxHeight,
                Source = assetPreview ? 1u : 0u,
            }.Build());

        //--- 接続 1 本の寿命 ---

        private async Task RunSessionAsync(TcpClient client, CancellationToken ct)
        {
            NetworkStream stream = client.GetStream();
            var header = new byte[8];
            RuntimeTarget? target = null;
            try
            {
                // 最初の 1 通は身元でなければならない(名乗らない接続は相手を決められない=受けない)。
                (uint typeKey, byte[] payload)? first = await ReadFrameAsync(stream, header, ct);
                if (first == null)
                {
                    return;
                }
                if (first.Value.typeKey != TargetHelloMsgReader.TypeKey
                    || !TargetHelloMsgReader.TryRead(first.Value.payload, out TargetHelloMsgReader hello))
                {
                    FrameRejected?.Invoke(
                        $"connection closed: the first frame (0x{first.Value.typeKey:X8}) is not a valid TargetHello " +
                        "(runtime too old / protocol mismatch)");
                    return;
                }

                target = AddTarget(stream, hello);
                while (!ct.IsCancellationRequested)
                {
                    (uint typeKey, byte[] payload)? frame = await ReadFrameAsync(stream, header, ct);
                    if (frame == null)
                    {
                        break;
                    }
                    DispatchFrom(target, frame.Value.typeKey, frame.Value.payload);
                }
            }
            catch
            {
                // 切断 / キャンセル。
            }
            finally
            {
                if (target != null)
                {
                    RemoveTarget(target);
                }
                client.Dispose();
            }
        }

        /// <summary>1 フレーム読む。切断・不正長なら null(不正長は <see cref="FrameRejected"/> を出して切る)。</summary>
        private async Task<(uint typeKey, byte[] payload)?> ReadFrameAsync(NetworkStream stream, byte[] header,
            CancellationToken ct)
        {
            await stream.ReadExactlyAsync(header, ct);
            int length = BinaryPrimitives.ReadInt32LittleEndian(header.AsSpan(0, 4));
            int type = BinaryPrimitives.ReadInt32LittleEndian(header.AsSpan(4, 4));
            if (length < 0 || length > MaxFrameBytes)
            {
                // 不正長は切断(無検証で配列確保すると巨大長で OOM、負数で例外)。
                FrameRejected?.Invoke($"inbound frame length {length} out of range");
                return null;
            }
            byte[] payload = length > 0 ? new byte[length] : Array.Empty<byte>();
            if (length > 0)
            {
                await stream.ReadExactlyAsync(payload, ct);
            }
            return (unchecked((uint)type), payload);
        }

        private RuntimeTarget AddTarget(NetworkStream stream, TargetHelloMsgReader hello)
        {
            var target = new RuntimeTarget(Interlocked.Increment(ref _nextSessionId), stream)
            {
                RuntimeInstanceId = hello.RuntimeInstanceId,
                LaunchId = hello.LaunchId,
                Purpose = Enum.IsDefined((RuntimeTargetPurpose)hello.Purpose)
                    ? (RuntimeTargetPurpose)hello.Purpose : RuntimeTargetPurpose.Unknown,
                InstanceName = hello.InstanceName,
                ProcessId = unchecked((int)hello.ProcessId),
                ProjectDir = hello.ProjectDir,
            };

            // 照合は LaunchId だけで行う(ポート番号・用途・「最初に来た接続」で決めない)。
            string? editorLaunch = Volatile.Read(ref _editorViewportLaunchId);
            bool isEditorViewport = target.LaunchId.Length > 0 && target.LaunchId == editorLaunch;
            bool isOwnGame = false;
            if (!isEditorViewport && target.LaunchId.Length > 0
                && _gameLaunches.TryGetValue(target.LaunchId, out string? slot))
            {
                isOwnGame = true;
                target.LaunchSlot = slot;
            }
            target.IsEditorViewport = isEditorViewport;
            target.LaunchedByThisEditor = isEditorViewport || isOwnGame;

            lock (_targetGate)
            {
                _targets.Add(target);
                if (isEditorViewport)
                {
                    target.Epoch = Interlocked.Increment(ref _connectionEpoch);
                    Volatile.Write(ref _editorViewport, target);
                }
            }

            if (isEditorViewport)
            {
                RuntimeConnected?.Invoke();
            }
            TargetsChanged?.Invoke();
            if (isOwnGame)
            {
                SetActiveTarget(target); // 自分が起動したゲームは起動した時点で操作したい対象
            }
            return target;
        }

        private void RemoveTarget(RuntimeTarget target)
        {
            target.MarkDisconnected();
            lock (_targetGate)
            {
                if (ReferenceEquals(_editorViewport, target))
                {
                    Volatile.Write(ref _editorViewport, null);
                }
                // 選択中の対象は切断状態のまま残す(別の候補へ勝手に切り替えない)。
                if (!ReferenceEquals(_activeTarget, target))
                {
                    _targets.Remove(target);
                }
            }
            TargetsChanged?.Invoke();
        }

        private void DispatchFrom(RuntimeTarget target, uint typeKey, byte[] payload)
        {
            if (_targetHandlers.TryGetValue(typeKey, out Action<RuntimeTarget, byte[]>? targetHandler))
            {
                targetHandler(target, payload);
            }
            // 既存の登録(On<T>)は編集ビューポートからだけ受ける(別のランタイムのピック/ギズモ/地形編集を
            // 編集中のレベルへ混ぜない)。受け手がいなければ無視(送り手が新しい = このエディタが知らないメッセージ)。
            if (target.IsEditorViewport && _handlers.TryGetValue(typeKey, out Action<byte[]>? handler))
            {
                // Dispatch は同期(ハンドラはこのスレッドで走る)なので、その間だけエポックを立てる。
                t_dispatchEpoch = target.Epoch;
                try
                {
                    handler(payload);
                }
                finally
                {
                    t_dispatchEpoch = 0;
                }
            }
        }

        //--- 送信 ---

        private Task SendToAsync(RuntimeTarget? target, uint typeKey, byte[] payload)
        {
            // 破棄後(終了処理中の遅れた送信)・未接続・切断済みは完了済みタスクを返す(ベストエフォート)。
            if (_disposed || target == null || !target.IsConnected)
            {
                return Task.CompletedTask;
            }
            return SendCoreAsync(target, typeKey, payload);
        }

        private async Task SendCoreAsync(RuntimeTarget target, uint typeKey, byte[] payload)
        {
            if (payload.Length > MaxFrameBytes)
            {
                FrameRejected?.Invoke($"outbound frame 0x{typeKey:X8} rejected: {payload.Length} bytes exceeds {MaxFrameBytes}");
                return;
            }

            var frame = new byte[8 + payload.Length];
            BinaryPrimitives.WriteInt32LittleEndian(frame.AsSpan(0, 4), payload.Length);
            BinaryPrimitives.WriteInt32LittleEndian(frame.AsSpan(4, 4), unchecked((int)typeKey));
            payload.CopyTo(frame.AsSpan(8));

            await target.WriteLock.WaitAsync();
            try
            {
                await target.Stream.WriteAsync(frame);
                await target.Stream.FlushAsync();
            }
            catch
            {
                // 切断 / 送信中の破棄。
            }
            finally
            {
                target.WriteLock.Release();
            }
        }

        private void CloseAllTargets()
        {
            RuntimeTarget[] targets;
            lock (_targetGate)
            {
                targets = _targets.ToArray();
            }
            foreach (RuntimeTarget target in targets)
            {
                try { target.Stream.Dispose(); } catch { /* ignore */ }
            }
        }
    }
}
