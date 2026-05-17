import { useEffect, useRef, useCallback } from 'react';
import * as signalR from '@microsoft/signalr';

type Handler = (runId: string, ...args: unknown[]) => void;

/**
 * SignalR を使って特定のランの更新を購読するフック。
 * `onRunUpdated` と `onRunStatusChanged` が呼ばれる。
 */
export function useTestRunHub(
  runId: string | undefined,
  onRunUpdated: Handler,
  onRunStatusChanged: Handler,
) {
  const connectionRef = useRef<signalR.HubConnection | null>(null);

  const stableRunUpdated = useCallback(onRunUpdated, []);
  const stableStatusChanged = useCallback(onRunStatusChanged, []);

  useEffect(() => {
    if (!runId) { return; }

    const connection = new signalR.HubConnectionBuilder()
      .withUrl('/hubs/testrun')
      .withAutomaticReconnect()
      .build();

    connection.on('RunUpdated', (id: string) => stableRunUpdated(id));
    connection.on('RunStatusChanged', (id: string, status: string) => stableStatusChanged(id, status));

    connection.start()
      .then(() => connection.invoke('JoinRunGroup', runId))
      .catch((err) => console.warn('[SignalR] 接続エラー:', err));

    connectionRef.current = connection;

    return () => {
      connection.invoke('LeaveRunGroup', runId).catch(() => {});
      connection.stop().catch(() => {});
    };
  }, [runId]);
}
