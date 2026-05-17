import { useState } from 'react';
import { api, type TestResultItem } from '../api/client';
import { StatusBadge } from './StatusBadge';
import { ImageSlider } from './ImageSlider';
import styles from './TestCard.module.css';

interface Props {
  runId: string;
  result: TestResultItem;
}

/**
 * 1テストケースの比較結果カード。
 * 参照画像・テスト画像・FLIP差分の3枚表示とスライダー比較を提供する。
 */
export function TestCard({ runId, result }: Props) {
  const [collapsed, setCollapsed] = useState(!result.passed);
  const [referenceUrl, setReferenceUrl] = useState<string | null>(null);
  const [testUrl, setTestUrl] = useState<string | null>(null);
  const [diffUrl, setDiffUrl] = useState<string | null>(null);
  const [imagesLoaded, setImagesLoaded] = useState(false);
  const [expandedImage, setExpandedImage] = useState<string | null>(null);

  const handleToggle = async () => {
    const next = !collapsed;
    setCollapsed(next);
    if (!next && !imagesLoaded) {
      try {
        const urls = await api.getImageUrls(runId, result.test_name);
        setReferenceUrl(urls.reference);
        setTestUrl(urls.test);
        setDiffUrl(urls.diff);
        setImagesLoaded(true);
      } catch (e) {
        console.warn('[TestCard] 画像URL取得エラー:', e);
      }
    }
  };

  const fmt = (v: number) => v.toFixed(4);

  return (
    <>
      <div className={`${styles.card} ${result.passed ? '' : styles.cardFail}`}>
        {/* ヘッダー */}
        <button className={styles.header} onClick={handleToggle} type="button">
          <div className={styles.title}>
            <span className={`${styles.collapseIcon} ${collapsed ? styles.collapsed : ''}`}>▼</span>
            <StatusBadge status={result.passed ? 'pass' : 'fail'} />
            <span className={styles.testName}>{result.test_name}</span>
          </div>
          <div className={styles.stats}>
            <span className={styles.statItem}>
              <span className={styles.statLabel}>mean</span>
              <span className={styles.statValue}>{fmt(result.mean_error)}</span>
            </span>
            <span className={styles.statItem}>
              <span className={styles.statLabel}>max</span>
              <span className={styles.statValue}>{fmt(result.max_error)}</span>
            </span>
            <span className={styles.statItem}>
              <span className={styles.statLabel}>p95</span>
              <span className={styles.statValue}>{fmt(result.percentile_p95)}</span>
            </span>
            <span className={styles.statItem}>
              <span className={styles.statLabel}>threshold</span>
              <span className={styles.statValue}>{fmt(result.threshold)}</span>
            </span>
          </div>
        </button>

        {/* ボディ */}
        {!collapsed && (
          <div className={styles.body}>
            {/* 3枚並列表示 */}
            <div className={styles.imageGrid}>
              <ImagePanel
                label="参照画像 (Reference)"
                url={referenceUrl}
                loading={!imagesLoaded}
                onExpand={setExpandedImage}
              />
              <ImagePanel
                label="テスト画像 (Test)"
                url={testUrl}
                loading={!imagesLoaded}
                onExpand={setExpandedImage}
              />
              <ImagePanel
                label="FLIP 差分 (Diff)"
                url={diffUrl}
                loading={!imagesLoaded}
                onExpand={setExpandedImage}
              />
            </div>

            {/* スライダー比較 */}
            <div className={styles.sliderSection}>
              <p className={styles.sliderLabel}>スライダー比較 (参照 ← → テスト)</p>
              <ImageSlider referenceUrl={referenceUrl} testUrl={testUrl} />
            </div>
          </div>
        )}
      </div>

      {/* 画像拡大モーダル */}
      {expandedImage && (
        <div className={styles.modal} onClick={() => setExpandedImage(null)}>
          <div className={styles.modalOverlay} />
          <div className={styles.modalContent} onClick={(e) => e.stopPropagation()}>
            <button
              className={styles.modalClose}
              onClick={() => setExpandedImage(null)}
              type="button"
            >
              ✕
            </button>
            <img src={expandedImage} alt="拡大画像" />
          </div>
        </div>
      )}
    </>
  );
}

// ----------------------------------------------------------------
// ImagePanel
// ----------------------------------------------------------------

interface ImagePanelProps {
  label: string;
  url: string | null;
  loading: boolean;
  onExpand: (url: string) => void;
}

function ImagePanel({ label, url, loading, onExpand }: ImagePanelProps) {
  return (
    <div className={styles.imagePanel}>
      <p className={styles.imagePanelLabel}>{label}</p>
      <div className={styles.imagePanelBox}>
        {loading ? (
          <p className={styles.imagePlaceholder}>読み込み中...</p>
        ) : url ? (
          <img
            src={url}
            alt={label}
            className={styles.imagePanelImg}
            onClick={() => onExpand(url)}
          />
        ) : (
          <p className={styles.imagePlaceholder}>画像なし</p>
        )}
      </div>
    </div>
  );
}
