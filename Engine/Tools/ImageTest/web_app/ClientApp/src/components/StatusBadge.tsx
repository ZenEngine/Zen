import styles from './StatusBadge.module.css';

type Status = 'pending' | 'approved' | 'rejected' | 'pass' | 'fail';

interface Props {
  status: Status;
}

const labelMap: Record<Status, string> = {
  pending: '⏳ Pending',
  approved: '✅ Approved',
  rejected: '❌ Rejected',
  pass: '✓ 合格',
  fail: '✗ 不合格',
};

export function StatusBadge({ status }: Props) {
  return (
    <span className={`${styles.badge} ${styles[status]}`}>
      {labelMap[status]}
    </span>
  );
}
