import { useState, useRef, useEffect } from 'react';
import { Plus, Search } from 'lucide-react';
import type { BlockDef } from '../model/types';

interface BlockPickerProps {
  label?: string;
  blocks: BlockDef[];
  onPick: (blockId: string) => void;
  compact?: boolean;
}

const CATEGORY_LABELS: Record<string, string> = {
  ctrl: '控制流',
  order: '决策动作',
  prod: '生产行动',
  cond: '条件判断',
};

export function BlockPicker({ label = '添加积木', blocks, onPick, compact }: BlockPickerProps) {
  const [open, setOpen] = useState(false);
  const [query, setQuery] = useState('');
  const wrapRef = useRef<HTMLDivElement>(null);

  useEffect(() => {
    if (!open) return;
    const onDocClick = (e: MouseEvent) => {
      if (wrapRef.current && !wrapRef.current.contains(e.target as Node)) {
        setOpen(false);
      }
    };
    const onKey = (e: KeyboardEvent) => {
      if (e.key === 'Escape') setOpen(false);
    };
    document.addEventListener('mousedown', onDocClick);
    document.addEventListener('keydown', onKey);
    return () => {
      document.removeEventListener('mousedown', onDocClick);
      document.removeEventListener('keydown', onKey);
    };
  }, [open]);

  const q = query.trim().toLowerCase();
  const filtered = q
    ? blocks.filter(
        (b) =>
          b.id.toLowerCase().includes(q) ||
          b.title.toLowerCase().includes(q) ||
          b.summary.toLowerCase().includes(q)
      )
    : blocks;

  const grouped = new Map<string, BlockDef[]>();
  for (const b of filtered) {
    const arr = grouped.get(b.category) || [];
    arr.push(b);
    grouped.set(b.category, arr);
  }

  return (
    <div className="picker-wrap" ref={wrapRef}>
      <button
        type="button"
        className={`btn-add-block ${compact ? 'btn-add-compact' : ''}`}
        onClick={() => {
          setOpen((v) => !v);
          setQuery('');
        }}
      >
        <Plus size={13} />
        <span>{label}</span>
      </button>

      {open && (
        <div className="picker-popover">
          <div className="picker-search">
            <Search size={13} />
            <input
              type="text"
              autoFocus
              value={query}
              placeholder="搜索积木名称或 ID..."
              onChange={(e) => setQuery(e.target.value)}
            />
          </div>
          <div className="picker-list">
            {filtered.length === 0 && <div className="picker-empty">没有匹配的积木</div>}
            {Array.from(grouped.entries()).map(([cat, list]) => (
              <div key={cat} className="picker-group">
                <div className={`picker-group-title cat-text-${cat}`}>
                  {CATEGORY_LABELS[cat] || cat}
                </div>
                {list.map((b) => (
                  <button
                    key={b.id}
                    type="button"
                    className="picker-item"
                    onClick={() => {
                      onPick(b.id);
                      setOpen(false);
                    }}
                  >
                    <div className="picker-item-head">
                      <span className={`cat-dot cat-bg-${b.category}`} />
                      <span className="picker-item-title">{b.title}</span>
                      <code className="picker-item-id">{b.id}</code>
                    </div>
                    <div className="picker-item-summary">{b.summary}</div>
                  </button>
                ))}
              </div>
            ))}
          </div>
        </div>
      )}
    </div>
  );
}
