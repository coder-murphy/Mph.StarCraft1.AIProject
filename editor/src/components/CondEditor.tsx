import { Plus, Trash2, Layers } from 'lucide-react';
import {
  blockById,
  createDefaultCond,
  getCondBlocks,
  getOptionLabel,
} from '../model/catalog';
import type { Expr, GenericNode, Profile, WeightId } from '../model/types';
import { BwapiSelect } from './BwapiSelect';
import { ExprEditor } from './ExprEditor';

interface CondEditorProps {
  node: GenericNode;
  profile: Profile;
  race?: string;
  path: string;
  errorPaths: Set<string>;
  highlightedWeight?: WeightId | null;
  onChange: (next: GenericNode) => void;
  onRemove?: () => void;
}

const condBlocks = getCondBlocks();

export function CondEditor({
  node,
  profile,
  race,
  path,
  errorPaths,
  highlightedWeight,
  onChange,
  onRemove,
}: CondEditorProps) {
  const def = blockById.get(node.type);
  const hasError = errorPaths.has(path);

  const changeType = (nextType: string) => {
    if (nextType === node.type) return;
    // Preserve existing condition when wrapping into all/any/not
    if ((nextType === 'all' || nextType === 'any') && node.type !== 'all' && node.type !== 'any') {
      onChange({ type: nextType, conds: [node] });
      return;
    }
    if (nextType === 'not' && node.type !== 'not') {
      onChange({ type: 'not', cond: node });
      return;
    }
    if ((node.type === 'all' || node.type === 'any') && (nextType === 'all' || nextType === 'any')) {
      onChange({ ...node, type: nextType });
      return;
    }
    onChange(createDefaultCond(nextType));
  };

  const setField = (key: string, val: unknown) => {
    const next: GenericNode = { ...node };
    if (val === undefined) delete next[key];
    else next[key] = val;
    onChange(next);
  };

  const isComposite = node.type === 'all' || node.type === 'any' || node.type === 'not';

  return (
    <div className={`cond-chip ${isComposite ? 'cond-composite' : ''} ${hasError ? 'node-error' : ''}`}>
      <div className="cond-row">
        <select
          className="cond-type-select"
          value={node.type}
          title={def?.summary || '条件积木'}
          onChange={(e) => changeType(e.target.value)}
        >
          {!def && <option value={node.type}>未知: {node.type}</option>}
          <optgroup label="逻辑组合">
            {condBlocks
              .filter((b) => ['always', 'all', 'any', 'not'].includes(b.id))
              .map((b) => (
                <option key={b.id} value={b.id}>
                  {b.title} ({b.id})
                </option>
              ))}
          </optgroup>
          <optgroup label="资源与人口">
            {condBlocks
              .filter((b) =>
                [
                  'mineralsAtLeast',
                  'gasAtLeast',
                  'supplyLeftAtMost',
                  'supplyUsedAtLeast',
                  'workersAtLeast',
                  'armySupplyAtLeast',
                ].includes(b.id)
              )
              .map((b) => (
                <option key={b.id} value={b.id}>
                  {b.title}
                </option>
              ))}
          </optgroup>
          <optgroup label="单位、科技与状态">
            {condBlocks
              .filter((b) =>
                ['ownCountAtLeast', 'hasTech', 'modeIs', 'varAtLeast', 'varEquals'].includes(b.id)
              )
              .map((b) => (
                <option key={b.id} value={b.id}>
                  {b.title}
                </option>
              ))}
          </optgroup>
          <optgroup label="战情、时间与玩家指令">
            {condBlocks
              .filter((b) =>
                [
                  'baseUnderAttack',
                  'threatAtLeast',
                  'enemyArmySupplyAtLeast',
                  'enemyAirSupplyAtLeast',
                  'enemyRaceIs',
                  'gameSecondsAtLeast',
                  'playerOrderIs',
                ].includes(b.id)
              )
              .map((b) => (
                <option key={b.id} value={b.id}>
                  {b.title}
                </option>
              ))}
          </optgroup>
        </select>

        {/* Inline scalar/expr/enum/bwapi params */}
        {def?.params
          .filter((p) => p.type !== 'cond' && p.type !== 'cond[]')
          .map((p) => {
            const val = node[p.name];
            if (p.type === 'expr') {
              return (
                <span key={p.name} className="param-inline">
                  <ExprEditor
                    value={(val as Expr) ?? 0}
                    profile={profile}
                    unit={p.unit}
                    highlightedWeight={highlightedWeight}
                    onChange={(next) => setField(p.name, next)}
                  />
                </span>
              );
            }
            if (p.type === 'number') {
              return (
                <span key={p.name} className="param-inline">
                  <span className="param-label-xs">{p.label}</span>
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
              const isNumEnum = typeof p.options?.[0] === 'number';
              return (
                <span key={p.name} className="param-inline">
                  <select
                    className="input-select"
                    value={String(val ?? p.options?.[0] ?? '')}
                    onChange={(e) =>
                      setField(p.name, isNumEnum ? Number(e.target.value) : e.target.value)
                    }
                  >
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
                <span key={p.name} className="param-inline">
                  <BwapiSelect
                    kind="unitOrBuilding"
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
                <span key={p.name} className="param-inline">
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
            if (p.type === 'boolean') {
              const checked = typeof val === 'boolean' ? val : Boolean(p.default ?? true);
              return (
                <label key={p.name} className="param-check">
                  <input
                    type="checkbox"
                    checked={checked}
                    onChange={(e) => setField(p.name, e.target.checked)}
                  />
                  <span>{p.label}</span>
                </label>
              );
            }
            if (p.type === 'string') {
              return (
                <span key={p.name} className="param-inline">
                  <input
                    type="text"
                    className="input-text input-text-sm"
                    placeholder={p.label}
                    value={typeof val === 'string' ? val : ''}
                    onChange={(e) => setField(p.name, e.target.value)}
                  />
                </span>
              );
            }
            if (p.type === 'scalar') {
              return (
                <span key={p.name} className="param-inline">
                  <span className="param-label-xs">=</span>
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

        {!isComposite && (
          <button
            type="button"
            className="icon-btn-xs"
            title="包裹为「全部满足 (all)」以便追加更多条件"
            onClick={() => onChange({ type: 'all', conds: [node, createDefaultCond('mineralsAtLeast')] })}
          >
            <Layers size={12} />
          </button>
        )}

        {onRemove && (
          <button type="button" className="icon-btn-xs danger" title="删除此条件" onClick={onRemove}>
            <Trash2 size={12} />
          </button>
        )}
      </div>

      {/* Composite child conditions */}
      {(node.type === 'all' || node.type === 'any') && (
        <div className="cond-children">
          {(Array.isArray(node.conds) ? (node.conds as GenericNode[]) : []).map((child, idx) => (
            <CondEditor
              key={idx}
              node={child}
              profile={profile}
              race={race}
              path={`${path}/conds/${idx}`}
              errorPaths={errorPaths}
              highlightedWeight={highlightedWeight}
              onChange={(nextChild) => {
                const list = Array.isArray(node.conds) ? [...(node.conds as GenericNode[])] : [];
                list[idx] = nextChild;
                setField('conds', list);
              }}
              onRemove={
                Array.isArray(node.conds) && node.conds.length > 1
                  ? () => {
                      const list = (node.conds as GenericNode[]).filter((_, i) => i !== idx);
                      setField('conds', list);
                    }
                  : undefined
              }
            />
          ))}
          <button
            type="button"
            className="btn-add-cond"
            onClick={() => {
              const list = Array.isArray(node.conds) ? [...(node.conds as GenericNode[])] : [];
              list.push(createDefaultCond('gameSecondsAtLeast'));
              setField('conds', list);
            }}
          >
            <Plus size={12} /> 添加子条件
          </button>
        </div>
      )}

      {node.type === 'not' && (
        <div className="cond-children">
          <CondEditor
            node={(node.cond as GenericNode) || { type: 'always' }}
            profile={profile}
            race={race}
            path={`${path}/cond`}
            errorPaths={errorPaths}
            highlightedWeight={highlightedWeight}
            onChange={(nextChild) => setField('cond', nextChild)}
          />
        </div>
      )}
    </div>
  );
}
