import { useState } from 'react';
import {
  ArrowDown,
  ArrowUp,
  ChevronDown,
  ChevronRight,
  Copy,
  Filter,
  GripVertical,
  Plus,
  Trash2,
} from 'lucide-react';
import {
  blockById,
  createDefaultCond,
  createDefaultNode,
  getBlocksForContext,
  getOptionLabel,
  nodeUsesWeight,
} from '../model/catalog';
import type { Expr, GenericNode, Profile, TreeContext, WeightId } from '../model/types';
import { BlockPicker } from './BlockPicker';
import { BwapiSelect } from './BwapiSelect';
import { CondEditor } from './CondEditor';
import { ExprEditor } from './ExprEditor';

interface BlockNodeCardProps {
  node: GenericNode;
  context: TreeContext;
  profile: Profile;
  race?: string;
  path: string;
  errorPaths: Set<string>;
  highlightedWeight?: WeightId | null;
  isRoot?: boolean;
  index?: number;
  siblingCount?: number;
  onChange: (next: GenericNode) => void;
  onDelete?: () => void;
  onDuplicate?: () => void;
  onMove?: (delta: -1 | 1) => void;
  onDragStartItem?: (index: number) => void;
  onDropItem?: (targetIndex: number) => void;
}

const decisionBlocks = getBlocksForContext('decision');
const prodBlocks = getBlocksForContext('production');

function deepClone<T>(v: T): T {
  return JSON.parse(JSON.stringify(v));
}

export function BlockNodeCard({
  node,
  context,
  profile,
  race,
  path,
  errorPaths,
  highlightedWeight,
  isRoot,
  index,
  siblingCount,
  onChange,
  onDelete,
  onDuplicate,
  onMove,
  onDragStartItem,
  onDropItem,
}: BlockNodeCardProps) {
  const [collapsed, setCollapsed] = useState(false);
  const [dragIndex, setDragIndex] = useState<number | null>(null);
  const [dragOverList, setDragOverList] = useState<string | null>(null);

  const def = blockById.get(node.type);
  const category = def?.category || (context === 'decision' ? 'order' : 'prod');
  const availableBlocks = context === 'decision' ? decisionBlocks : prodBlocks;
  const hasError = errorPaths.has(path);
  const weightHit = highlightedWeight ? nodeUsesWeight(node, highlightedWeight) : false;

  const isContainer =
    node.type === 'priority' ||
    node.type === 'if' ||
    node.type === 'seq' ||
    node.type === 'every' ||
    node.type === 'cooldown';

  const setField = (key: string, val: unknown) => {
    const next: GenericNode = { ...node };
    if (val === undefined) delete next[key];
    else next[key] = val;
    onChange(next);
  };

  const renderNodeList = (slotKey: 'children' | 'then' | 'else', slotLabel?: string) => {
    const raw = node[slotKey];
    const items: GenericNode[] = Array.isArray(raw) ? (raw as GenericNode[]) : [];

    const updateList = (nextItems: GenericNode[]) => setField(slotKey, nextItems);

    const handleDrop = (targetIdx: number) => {
      if (dragIndex === null || dragIndex === targetIdx) {
        setDragIndex(null);
        setDragOverList(null);
        return;
      }
      const copy = [...items];
      const [moved] = copy.splice(dragIndex, 1);
      copy.splice(targetIdx, 0, moved);
      updateList(copy);
      setDragIndex(null);
      setDragOverList(null);
    };

    return (
      <div className={`slot-section ${dragOverList === slotKey ? 'slot-dragover' : ''}`}>
        {slotLabel && (
          <div className="slot-header">
            <span className="slot-title">{slotLabel}</span>
            <span className="slot-count">{items.length}</span>
            {slotKey === 'else' && (
              <button
                type="button"
                className="icon-btn-xs danger"
                title="移除 else 分支"
                onClick={() => setField('else', undefined)}
              >
                <Trash2 size={12} />
              </button>
            )}
          </div>
        )}
        <div className="slot-list">
          {items.length === 0 && (
            <div className="slot-empty">（空列表 — 点击下方按钮添加积木）</div>
          )}
          {items.map((child, idx) => (
            <BlockNodeCard
              key={idx}
              node={child}
              context={context}
              profile={profile}
              race={race}
              path={`${path}/${slotKey}/${idx}`}
              errorPaths={errorPaths}
              highlightedWeight={highlightedWeight}
              index={idx}
              siblingCount={items.length}
              onChange={(nextChild) => {
                const copy = [...items];
                copy[idx] = nextChild;
                updateList(copy);
              }}
              onDelete={() => {
                updateList(items.filter((_, i) => i !== idx));
              }}
              onDuplicate={() => {
                const copy = [...items];
                copy.splice(idx + 1, 0, deepClone(child));
                updateList(copy);
              }}
              onMove={(delta) => {
                const to = idx + delta;
                if (to < 0 || to >= items.length) return;
                const copy = [...items];
                const [moved] = copy.splice(idx, 1);
                copy.splice(to, 0, moved);
                updateList(copy);
              }}
              onDragStartItem={(fromIdx) => {
                setDragIndex(fromIdx);
                setDragOverList(slotKey);
              }}
              onDropItem={handleDrop}
            />
          ))}
        </div>
        <div className="slot-footer">
          <BlockPicker
            compact
            label={slotKey === 'else' ? '添加否则积木' : '添加积木'}
            blocks={availableBlocks}
            onPick={(blockId) => {
              updateList([...items, createDefaultNode(blockId, context)]);
            }}
          />
        </div>
      </div>
    );
  };

  // Inline params excluding child lists (`node[]`), `cond`, and `when`
  const inlineParams = (def?.params || []).filter(
    (p) => p.type !== 'node[]' && p.type !== 'cond' && p.name !== 'when'
  );
  const supportsWhen = Boolean(def?.params.some((p) => p.name === 'when'));
  const hasWhen = node.when !== undefined && node.when !== null;

  return (
    <div
      className={`block-card cat-border-${category} ${hasError ? 'node-error' : ''} ${
        weightHit && !isContainer ? 'weight-matched' : ''
      }`}
      draggable={!isRoot}
      onDragStart={(e) => {
        if (isRoot || index === undefined || !onDragStartItem) return;
        e.stopPropagation();
        e.dataTransfer.effectAllowed = 'move';
        onDragStartItem(index);
      }}
      onDragOver={(e) => {
        if (isRoot || index === undefined || !onDropItem) return;
        e.preventDefault();
        e.stopPropagation();
      }}
      onDrop={(e) => {
        if (isRoot || index === undefined || !onDropItem) return;
        e.preventDefault();
        e.stopPropagation();
        onDropItem(index);
      }}
    >
      <div className="block-head">
        <div className="block-head-left">
          {!isRoot && (
            <span className="drag-handle" title="拖拽调整顺序">
              <GripVertical size={14} />
            </span>
          )}
          {isContainer && (
            <button
              type="button"
              className="collapse-btn"
              onClick={() => setCollapsed((c) => !c)}
              title={collapsed ? '展开' : '折叠'}
            >
              {collapsed ? <ChevronRight size={14} /> : <ChevronDown size={14} />}
            </button>
          )}
          <span className={`block-badge cat-badge-${category}`} title={def?.summary}>
            {def?.title || node.type}
          </span>
          <code className="block-id-tag">{node.type}</code>

          {/* Inline parameters */}
          <div className="block-params">
            {inlineParams.map((p) => {
              // Hide target / minArmySupply when order kind is 'none'
              if (node.type === 'order' && node.kind === 'none' && p.name !== 'kind') {
                return null;
              }

              const val = node[p.name];

              if (p.type === 'expr') {
                const isOptionalMissing = !p.required && val === undefined;
                if (isOptionalMissing) {
                  return (
                    <button
                      key={p.name}
                      type="button"
                      className="btn-opt-param"
                      onClick={() =>
                        setField(p.name, typeof p.default === 'number' ? p.default : 1)
                      }
                    >
                      + {p.label}
                    </button>
                  );
                }
                return (
                  <span key={p.name} className="param-group">
                    <span className="param-label">{p.label}</span>
                    <ExprEditor
                      value={(val as Expr) ?? (typeof p.default === 'number' ? p.default : 0)}
                      profile={profile}
                      unit={p.unit}
                      highlightedWeight={highlightedWeight}
                      onChange={(next) => setField(p.name, next)}
                    />
                    {!p.required && (
                      <button
                        type="button"
                        className="icon-btn-xs"
                        title={`清除可选参数 ${p.label}`}
                        onClick={() => setField(p.name, undefined)}
                      >
                        ×
                      </button>
                    )}
                  </span>
                );
              }

              if (p.type === 'number') {
                return (
                  <span key={p.name} className="param-group">
                    <span className="param-label">{p.label}</span>
                    <input
                      type="number"
                      className="input-num input-num-sm"
                      min={p.min}
                      step={p.min && p.min < 1 ? 0.5 : 1}
                      value={typeof val === 'number' ? val : Number(p.default ?? 0)}
                      onChange={(e) => {
                        const num = Number(e.target.value);
                        setField(p.name, Number.isFinite(num) ? num : 0);
                      }}
                    />
                    {p.unit && <span className="param-unit">{p.unit}</span>}
                  </span>
                );
              }

              if (p.type === 'enum') {
                return (
                  <span key={p.name} className="param-group">
                    <span className="param-label">{p.label}</span>
                    <select
                      className="input-select"
                      value={String(val ?? '')}
                      onChange={(e) => {
                        const nextVal = e.target.value;
                        if (node.type === 'order' && p.name === 'kind' && nextVal === 'none') {
                          onChange({ type: 'order', kind: 'none' });
                        } else if (!p.required && nextVal === '') {
                          setField(p.name, undefined);
                        } else {
                          setField(p.name, nextVal);
                        }
                      }}
                    >
                      {!p.required && <option value="">（默认/不指定）</option>}
                      {(p.options || []).map((opt) => (
                        <option key={String(opt)} value={String(opt)}>
                          {getOptionLabel(p.name, opt)}
                        </option>
                      ))}
                    </select>
                  </span>
                );
              }

              if (p.type === 'unitType') {
                return (
                  <span key={p.name} className="param-group">
                    <span className="param-label">{p.label}</span>
                    <BwapiSelect
                      kind={p.name === 'building' ? 'building' : 'unit'}
                      race={race}
                      value={typeof val === 'string' ? val : ''}
                      placeholder={p.example}
                      onChange={(next) => setField(p.name, next)}
                    />
                  </span>
                );
              }

              if (p.type === 'techId') {
                return (
                  <span key={p.name} className="param-group">
                    <span className="param-label">{p.label}</span>
                    <BwapiSelect
                      kind="tech"
                      race={race}
                      value={typeof val === 'string' ? val : ''}
                      placeholder={p.example}
                      onChange={(next) => setField(p.name, next)}
                    />
                  </span>
                );
              }

              if (p.type === 'string') {
                return (
                  <span key={p.name} className="param-group">
                    <span className="param-label">{p.label}</span>
                    <input
                      type="text"
                      className="input-text input-text-sm"
                      value={typeof val === 'string' ? val : ''}
                      onChange={(e) => setField(p.name, e.target.value)}
                    />
                  </span>
                );
              }

              if (p.type === 'scalar') {
                return (
                  <span key={p.name} className="param-group">
                    <span className="param-label">{p.label}</span>
                    <input
                      type="text"
                      className="input-text input-text-sm"
                      value={val === undefined ? '' : String(val)}
                      onChange={(e) => {
                        const s = e.target.value;
                        if (s === 'true') setField(p.name, true);
                        else if (s === 'false') setField(p.name, false);
                        else if (s !== '' && !Number.isNaN(Number(s))) setField(p.name, Number(s));
                        else setField(p.name, s);
                      }}
                    />
                  </span>
                );
              }

              return null;
            })}

            {supportsWhen && !hasWhen && (
              <button
                type="button"
                className="btn-opt-param"
                title="为此生产积木添加可选的 when 门控条件"
                onClick={() => setField('when', createDefaultCond('mineralsAtLeast'))}
              >
                <Filter size={11} /> + when 条件
              </button>
            )}
          </div>
        </div>

        {/* Actions */}
        <div className="block-actions">
          {!isRoot && onMove && index !== undefined && siblingCount !== undefined && (
            <>
              <button
                type="button"
                className="icon-btn"
                disabled={index === 0}
                title="上移（提高优先级）"
                onClick={() => onMove(-1)}
              >
                <ArrowUp size={13} />
              </button>
              <button
                type="button"
                className="icon-btn"
                disabled={index === siblingCount - 1}
                title="下移（降低优先级）"
                onClick={() => onMove(1)}
              >
                <ArrowDown size={13} />
              </button>
            </>
          )}
          {!isRoot && onDuplicate && (
            <button type="button" className="icon-btn" title="复制积木" onClick={onDuplicate}>
              <Copy size={13} />
            </button>
          )}
          {!isRoot && onDelete && (
            <button type="button" className="icon-btn danger" title="删除积木" onClick={onDelete}>
              <Trash2 size={13} />
            </button>
          )}
        </div>
      </div>

      {/* Optional `when` gate on production leaf */}
      {supportsWhen && hasWhen && (
        <div className="block-cond-bar">
          <span className="cond-bar-tag">当 (when)</span>
          <CondEditor
            node={node.when as GenericNode}
            profile={profile}
            race={race}
            path={`${path}/when`}
            errorPaths={errorPaths}
            highlightedWeight={highlightedWeight}
            onChange={(nextCond) => setField('when', nextCond)}
            onRemove={() => setField('when', undefined)}
          />
        </div>
      )}

      {/* Body for container blocks */}
      {!collapsed && isContainer && (
        <div className="block-body">
          {node.type === 'if' && (
            <>
              <div className="block-cond-bar">
                <span className="cond-bar-tag">如果 (cond)</span>
                <CondEditor
                  node={(node.cond as GenericNode) || { type: 'always' }}
                  profile={profile}
                  race={race}
                  path={`${path}/cond`}
                  errorPaths={errorPaths}
                  highlightedWeight={highlightedWeight}
                  onChange={(nextCond) => setField('cond', nextCond)}
                />
              </div>
              {renderNodeList('then', '满足时 (then)')}
              {node.else !== undefined ? (
                renderNodeList('else', '否则 (else)')
              ) : (
                <div className="add-else-row">
                  <button
                    type="button"
                    className="btn-opt-param"
                    onClick={() => setField('else', [])}
                  >
                    <Plus size={12} /> 添加 else 分支
                  </button>
                </div>
              )}
            </>
          )}

          {(node.type === 'priority' ||
            node.type === 'seq' ||
            node.type === 'every' ||
            node.type === 'cooldown') &&
            renderNodeList('children')}
        </div>
      )}
    </div>
  );
}
