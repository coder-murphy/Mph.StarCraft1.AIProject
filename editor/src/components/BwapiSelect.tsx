import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { createPortal } from 'react-dom';
import { Check, ChevronDown, X } from 'lucide-react';
import {
  BWAPI_ALL_UNIT_TYPES,
  BWAPI_BUILDINGS,
  BWAPI_TECHS,
  BWAPI_UNITS,
  type BwapiOption,
} from '../model/bwapiEnums';

interface BwapiSelectProps {
  kind: 'unit' | 'building' | 'unitOrBuilding' | 'tech';
  race?: string;
  value: string;
  placeholder?: string;
  onChange: (next: string) => void;
}

interface MenuPos {
  left: number;
  width: number;
  maxHeight: number;
  flipUp: boolean;
  top?: number;
  bottom?: number;
}

function subsequenceScore(needle: string, haystack: string): number {
  if (!needle) return 0;
  let hi = 0;
  let first = -1;
  let last = -1;
  for (let ni = 0; ni < needle.length; ni++) {
    const ch = needle[ni];
    const idx = haystack.indexOf(ch, hi);
    if (idx === -1) return 0;
    if (first === -1) first = idx;
    last = idx;
    hi = idx + 1;
  }
  const span = last - first + 1;
  const tightness = needle.length / Math.max(needle.length, span);
  return Math.round(80 + tightness * 100);
}

function fuzzyScore(rawQuery: string, opt: BwapiOption): number {
  const q = rawQuery.trim().toLowerCase();
  if (!q) return 1;

  const tokens = q.split(/\s+/).filter(Boolean);
  if (tokens.length === 0) return 1;

  const idLower = opt.id.toLowerCase();
  const idWords = idLower.split('_').filter(Boolean);
  const idSpaced = idWords.join(' ');
  const acronym = idWords.map((w) => w[0]).join('');
  const labelLower = opt.label.toLowerCase();
  const aliasesLower = (opt.aliases ?? '').toLowerCase();
  const raceZh = opt.race === 'Terran' ? '人族 t' : opt.race === 'Protoss' ? '神族 p' : '虫族 z';
  const raceLower = `${opt.race.toLowerCase()} ${raceZh}`;
  const textPool = `${labelLower} ${aliasesLower}`;

  let total = 0;
  for (const tok of tokens) {
    if (idLower === tok) {
      total += 1000;
      continue;
    }
    if (idLower.startsWith(tok) || idWords.some((w) => w.startsWith(tok))) {
      total += 500;
      continue;
    }
    const idIdx = idLower.indexOf(tok);
    const spacedIdx = idSpaced.indexOf(tok);
    const labelIdx = labelLower.indexOf(tok);
    const aliasIdx = aliasesLower.indexOf(tok);
    if (idIdx >= 0 || spacedIdx >= 0 || labelIdx >= 0 || aliasIdx >= 0) {
      total += 300;
      if (idIdx === 0 || spacedIdx === 0 || labelIdx === 0 || aliasIdx === 0) total += 60;
      continue;
    }
    if (acronym.includes(tok)) {
      total += 220;
      continue;
    }
    if (raceLower.includes(tok)) {
      total += 120;
      continue;
    }
    const sub = Math.max(subsequenceScore(tok, idLower), subsequenceScore(tok, textPool));
    if (sub > 0) {
      total += sub;
      continue;
    }
    return 0;
  }
  return total;
}

const RACE_BADGE_MAP: Record<BwapiOption['race'], { text: string; cls: string }> = {
  Terran: { text: 'T', cls: 'race-terran' },
  Protoss: { text: 'P', cls: 'race-protoss' },
  Zerg: { text: 'Z', cls: 'race-zerg' },
};

export function BwapiSelect({ kind, race, value, placeholder, onChange }: BwapiSelectProps) {
  const options = useMemo<BwapiOption[]>(() => {
    if (kind === 'unit') return BWAPI_UNITS;
    if (kind === 'building') return BWAPI_BUILDINGS;
    if (kind === 'tech') return BWAPI_TECHS;
    return BWAPI_ALL_UNIT_TYPES;
  }, [kind]);

  const [open, setOpen] = useState(false);
  const [inputText, setInputText] = useState(value);
  const [hasTyped, setHasTyped] = useState(false);
  const [activeIndex, setActiveIndex] = useState(0);
  const [menuPos, setMenuPos] = useState<MenuPos>({ left: 0, width: 320, maxHeight: 260, flipUp: false, top: 0 });

  const wrapRef = useRef<HTMLSpanElement>(null);
  const inputRef = useRef<HTMLInputElement>(null);
  const menuRef = useRef<HTMLDivElement>(null);
  const listRef = useRef<HTMLDivElement>(null);

  useEffect(() => {
    if (!open) setInputText(value);
  }, [value, open]);

  const matched = useMemo(() => options.find((o) => o.id === value), [options, value]);

  const filtered = useMemo(() => {
    const query = hasTyped ? inputText : '';
    const raceLow = race?.toLowerCase();
    const scored = options
      .map((opt, idx) => ({
        opt,
        idx,
        score: fuzzyScore(query, opt),
        raceRank: raceLow && opt.race.toLowerCase() === raceLow ? 0 : 1,
      }))
      .filter((x) => x.score > 0);

    scored.sort((a, b) => {
      if (hasTyped && query.trim()) {
        if (b.score !== a.score) return b.score - a.score;
      }
      if (a.raceRank !== b.raceRank) return a.raceRank - b.raceRank;
      return a.idx - b.idx;
    });
    return scored.map((x) => x.opt);
  }, [options, hasTyped, inputText, race]);

  const trimmedQuery = inputText.trim();
  const hasExactId = useMemo(
    () => options.some((o) => o.id.toLowerCase() === trimmedQuery.toLowerCase()),
    [options, trimmedQuery],
  );
  const showCustom =
    hasTyped && trimmedQuery.length > 0 && !hasExactId && /^[A-Za-z][A-Za-z0-9_]*$/.test(trimmedQuery);
  const totalItems = filtered.length + (showCustom ? 1 : 0);

  const computeMenuPos = useCallback(() => {
    const el = wrapRef.current;
    if (!el) return;
    const rect = el.getBoundingClientRect();
    const vw = window.innerWidth;
    const vh = window.innerHeight;
    const width = Math.min(Math.max(rect.width, 320), vw - 16);
    const left = Math.max(8, Math.min(rect.left, vw - width - 8));
    const spaceBelow = vh - rect.bottom - 8;
    const spaceAbove = rect.top - 8;
    const flipUp = spaceBelow < 210 && spaceAbove > spaceBelow;
    const maxHeight = Math.max(120, Math.min(272, flipUp ? spaceAbove - 4 : spaceBelow - 4));
    setMenuPos(
      flipUp
        ? { left, width, maxHeight, flipUp: true, bottom: vh - rect.top + 4 }
        : { left, width, maxHeight, flipUp: false, top: rect.bottom + 4 },
    );
  }, []);

  const openMenu = useCallback(() => {
    computeMenuPos();
    setHasTyped(false);
    setOpen(true);
    const raceLow = race?.toLowerCase();
    const ordered = [...options].sort((a, b) => {
      const ra = raceLow && a.race.toLowerCase() === raceLow ? 0 : 1;
      const rb = raceLow && b.race.toLowerCase() === raceLow ? 0 : 1;
      return ra - rb;
    });
    const curIdx = ordered.findIndex((o) => o.id === value);
    setActiveIndex(curIdx >= 0 ? curIdx : 0);
  }, [computeMenuPos, options, race, value]);

  const closeAndRevert = useCallback(() => {
    setOpen(false);
    setHasTyped(false);
    setInputText(value);
  }, [value]);

  const pick = useCallback(
    (nextId: string) => {
      onChange(nextId);
      setInputText(nextId);
      setHasTyped(false);
      setOpen(false);
      inputRef.current?.blur();
    },
    [onChange],
  );

  // Outside click closes & reverts.
  useEffect(() => {
    if (!open) return;
    const onDocMouseDown = (e: MouseEvent) => {
      const target = e.target as Node;
      if (wrapRef.current?.contains(target) || menuRef.current?.contains(target)) return;
      closeAndRevert();
    };
    const onScrollOrResize = (e: Event) => {
      if (e.type === 'scroll' && menuRef.current && e.target instanceof Node && menuRef.current.contains(e.target)) {
        return;
      }
      const el = wrapRef.current;
      if (!el) return;
      const rect = el.getBoundingClientRect();
      if (rect.bottom < 0 || rect.top > window.innerHeight) {
        closeAndRevert();
        return;
      }
      computeMenuPos();
    };
    document.addEventListener('mousedown', onDocMouseDown);
    window.addEventListener('scroll', onScrollOrResize, true);
    window.addEventListener('resize', onScrollOrResize);
    return () => {
      document.removeEventListener('mousedown', onDocMouseDown);
      window.removeEventListener('scroll', onScrollOrResize, true);
      window.removeEventListener('resize', onScrollOrResize);
    };
  }, [open, closeAndRevert, computeMenuPos]);

  // Keep active item visible inside dropdown.
  useEffect(() => {
    if (!open || !listRef.current) return;
    const item = listRef.current.querySelector<HTMLElement>(`[data-idx="${activeIndex}"]`);
    if (item) item.scrollIntoView({ block: 'nearest' });
  }, [open, activeIndex]);

  const handleKeyDown = (e: React.KeyboardEvent<HTMLInputElement>) => {
    if (e.key === 'ArrowDown') {
      e.preventDefault();
      if (!open) {
        openMenu();
        return;
      }
      if (totalItems > 0) setActiveIndex((i) => (i + 1) % totalItems);
    } else if (e.key === 'ArrowUp') {
      e.preventDefault();
      if (!open) {
        openMenu();
        return;
      }
      if (totalItems > 0) setActiveIndex((i) => (i - 1 + totalItems) % totalItems);
    } else if (e.key === 'Enter') {
      e.preventDefault();
      if (!open) {
        openMenu();
        return;
      }
      if (activeIndex >= 0 && activeIndex < filtered.length) {
        pick(filtered[activeIndex].id);
      } else if (showCustom) {
        pick(trimmedQuery);
      } else if (filtered.length > 0) {
        pick(filtered[0].id);
      } else if (trimmedQuery && /^[A-Za-z][A-Za-z0-9_]*$/.test(trimmedQuery)) {
        pick(trimmedQuery);
      }
    } else if (e.key === 'Escape') {
      e.preventDefault();
      e.stopPropagation();
      closeAndRevert();
      inputRef.current?.blur();
    } else if (e.key === 'Tab') {
      if (open) closeAndRevert();
    }
  };

  return (
    <span className="bwapi-select-wrap" ref={wrapRef}>
      <span className={`bwapi-input-shell${open ? ' open' : ''}`}>
        <input
          ref={inputRef}
          type="text"
          role="combobox"
          aria-expanded={open}
          aria-autocomplete="list"
          className="input-text input-bwapi bwapi-combobox-input"
          value={inputText}
          placeholder={placeholder || '搜索中/英文或缩写...'}
          onFocus={(e) => {
            openMenu();
            e.currentTarget.select();
          }}
          onChange={(e) => {
            setInputText(e.target.value);
            setHasTyped(true);
            setActiveIndex(0);
            if (!open) {
              computeMenuPos();
              setOpen(true);
            }
          }}
          onKeyDown={handleKeyDown}
        />
        {open && inputText.length > 0 && (
          <button
            type="button"
            className="bwapi-clear-btn"
            tabIndex={-1}
            title="清空搜索"
            onMouseDown={(e) => {
              e.preventDefault();
              setInputText('');
              setHasTyped(true);
              setActiveIndex(0);
              inputRef.current?.focus();
            }}
          >
            <X size={12} />
          </button>
        )}
        <button
          type="button"
          className="bwapi-chevron-btn"
          tabIndex={-1}
          title={open ? '收起列表' : '展开搜索列表'}
          onMouseDown={(e) => {
            e.preventDefault();
            if (open) {
              closeAndRevert();
              inputRef.current?.blur();
            } else {
              inputRef.current?.focus();
            }
          }}
        >
          <ChevronDown size={13} className={open ? 'bwapi-chevron-rot' : ''} />
        </button>
      </span>
      {matched && <span className="bwapi-cn-hint">{matched.label.split(' (')[0]}</span>}

      {open &&
        createPortal(
          <div
            ref={menuRef}
            className="bwapi-dropdown"
            style={{
              left: menuPos.left,
              width: menuPos.width,
              maxHeight: menuPos.maxHeight,
              ...(menuPos.flipUp ? { bottom: menuPos.bottom } : { top: menuPos.top }),
            }}
          >
            <div ref={listRef} className="bwapi-dropdown-list" role="listbox">
              {filtered.length === 0 && !showCustom && (
                <div className="bwapi-empty">无匹配项（可试中文简称、英文或首字母缩写）</div>
              )}
              {filtered.map((opt, idx) => {
                const isActive = idx === activeIndex;
                const isSelected = opt.id === value;
                const badge = RACE_BADGE_MAP[opt.race];
                return (
                  <div
                    key={opt.id}
                    data-idx={idx}
                    role="option"
                    aria-selected={isSelected}
                    className={`bwapi-option${isActive ? ' bwapi-option-active' : ''}${isSelected ? ' bwapi-option-selected' : ''}`}
                    onMouseEnter={() => setActiveIndex(idx)}
                    onMouseDown={(e) => {
                      e.preventDefault();
                      pick(opt.id);
                    }}
                  >
                    <span className={`bwapi-race-pill ${badge.cls}`}>{badge.text}</span>
                    <span className="bwapi-opt-main">
                      <span className="bwapi-opt-id">{opt.id}</span>
                      <span className="bwapi-opt-label">{opt.label}</span>
                    </span>
                    {isSelected && <Check size={13} className="bwapi-opt-check" />}
                  </div>
                );
              })}
              {showCustom && (
                <div
                  data-idx={filtered.length}
                  role="option"
                  aria-selected={false}
                  className={`bwapi-option bwapi-option-custom${activeIndex === filtered.length ? ' bwapi-option-active' : ''}`}
                  onMouseEnter={() => setActiveIndex(filtered.length)}
                  onMouseDown={(e) => {
                    e.preventDefault();
                    pick(trimmedQuery);
                  }}
                >
                  使用自定义枚举：<code>{trimmedQuery}</code>
                </div>
              )}
            </div>
          </div>,
          document.body,
        )}
    </span>
  );
}
