import { useEffect, useRef, useState, useCallback } from 'react';
import styles from './ImageSlider.module.css';

interface Props {
  referenceUrl: string | null;
  testUrl: string | null;
}

/**
 * スライダーで参照画像とテスト画像をオーバーレイ比較するコンポーネント。
 */
export function ImageSlider({ referenceUrl, testUrl }: Props) {
  const containerRef = useRef<HTMLDivElement>(null);
  const [sliderPos, setSliderPos] = useState(50); // パーセント
  const [dragging, setDragging] = useState(false);
  const [bgHeight, setBgHeight] = useState<number | undefined>(undefined);

  const updatePos = useCallback((clientX: number) => {
    const container = containerRef.current;
    if (!container) { return; }
    const rect = container.getBoundingClientRect();
    const x = Math.max(0, Math.min(clientX - rect.left, rect.width));
    setSliderPos((x / rect.width) * 100);
  }, []);

  const onMouseDown = useCallback((e: React.MouseEvent) => {
    setDragging(true);
    updatePos(e.clientX);
    e.preventDefault();
  }, [updatePos]);

  const onTouchStart = useCallback((e: React.TouchEvent) => {
    setDragging(true);
    updatePos(e.touches[0].clientX);
  }, [updatePos]);

  useEffect(() => {
    if (!dragging) { return; }

    const onMove = (e: MouseEvent) => updatePos(e.clientX);
    const onTouchMove = (e: TouchEvent) => updatePos(e.touches[0].clientX);
    const onUp = () => setDragging(false);

    window.addEventListener('mousemove', onMove);
    window.addEventListener('mouseup', onUp);
    window.addEventListener('touchmove', onTouchMove);
    window.addEventListener('touchend', onUp);
    return () => {
      window.removeEventListener('mousemove', onMove);
      window.removeEventListener('mouseup', onUp);
      window.removeEventListener('touchmove', onTouchMove);
      window.removeEventListener('touchend', onUp);
    };
  }, [dragging, updatePos]);

  if (!referenceUrl && !testUrl) {
    return <p className={styles.placeholder}>画像がありません</p>;
  }

  return (
    <div className={styles.wrapper}>
      <div className={styles.labels}>
        <span>◀ 参照</span>
        <span>テスト ▶</span>
      </div>
      <div
        ref={containerRef}
        className={styles.container}
        onMouseDown={onMouseDown}
        onTouchStart={onTouchStart}
        style={{ cursor: dragging ? 'col-resize' : 'col-resize' }}
      >
        {/* ベース: テスト画像 */}
        {testUrl && (
          <img
            src={testUrl}
            alt="テスト画像"
            className={styles.baseImage}
            onLoad={(e) => setBgHeight((e.target as HTMLImageElement).offsetHeight)}
          />
        )}

        {/* オーバーレイ: 参照画像 (左側を表示) */}
        {referenceUrl && (
          <div
            className={styles.overlay}
            style={{ width: `${sliderPos}%`, height: bgHeight }}
          >
            <img
              src={referenceUrl}
              alt="参照画像"
              className={styles.overlayImage}
              style={{ width: containerRef.current?.offsetWidth ?? '100%' }}
            />
          </div>
        )}

        {/* 仕切り線とハンドル */}
        <div className={styles.divider} style={{ left: `${sliderPos}%` }} />
        <div className={styles.handle} style={{ left: `${sliderPos}%` }}>⇔</div>
      </div>
    </div>
  );
}
