import { Sliders, Hash } from 'lucide-react';
import { catalog, evalExpr, isWeightExpr, weightById } from '../model/catalog';
import type { Expr, Profile, WeightId } from '../model/types';

interface ExprEditorProps {
  value: Expr;
  profile: Profile;
  unit?: string;
  highlightedWeight?: WeightId | null;
  onChange: (next: Expr) => void;
}

export function ExprEditor({
  value,
  profile,
  unit,
  highlightedWeight,
  onChange,
}: ExprEditorProps) {
  const weighted = isWeightExpr(value);
  const effective = evalExpr(value, profile);
  const isHighlighted = weighted && highlightedWeight === value.weight;

  const toggleMode = () => {
    if (weighted) {
      onChange(effective);
    } else {
      const n = typeof value === 'number' && Number.isFinite(value) ? value : 10;
      onChange({
        weight: 'economy',
        min: Math.max(0, Math.round(n * 0.7)),
        max: Math.max(1, Math.round(n * 1.4)),
      });
    }
  };

  if (!weighted) {
    return (
      <span className="expr-inline">
        <button
          type="button"
          className="expr-mode-btn"
          title="切换为权重映射表达式 {weight, min, max}"
          onClick={toggleMode}
        >
          <Hash size={12} />
        </button>
        <input
          type="number"
          className="input-num"
          value={typeof value === 'number' ? value : 0}
          onChange={(e) => {
            const v = Number(e.target.value);
            onChange(Number.isFinite(v) ? v : 0);
          }}
        />
        {unit && <span className="param-unit">{unit}</span>}
      </span>
    );
  }

  const wDef = weightById.get(value.weight);

  return (
    <span className={`expr-inline expr-weighted ${isHighlighted ? 'expr-highlight' : ''}`}>
      <button
        type="button"
        className="expr-mode-btn active"
        title="当前为权重映射，点击切回固定数值"
        onClick={toggleMode}
      >
        <Sliders size={12} />
      </button>
      <select
        className="input-select expr-weight-select"
        value={value.weight}
        onChange={(e) =>
          onChange({
            ...value,
            weight: e.target.value as WeightId,
          })
        }
        title={wDef?.description}
      >
        {catalog.weights.map((w) => (
          <option key={w.id} value={w.id}>
            {w.title} ({profile[w.id]})
          </option>
        ))}
      </select>
      <input
        type="number"
        className="input-num input-num-sm"
        value={value.min}
        title="权重=0 时的最小值"
        onChange={(e) => {
          const v = Number(e.target.value);
          onChange({ ...value, min: Number.isFinite(v) ? v : 0 });
        }}
      />
      <span className="expr-tilde">~</span>
      <input
        type="number"
        className="input-num input-num-sm"
        value={value.max}
        title="权重=100 时的最大值"
        onChange={(e) => {
          const v = Number(e.target.value);
          onChange({ ...value, max: Number.isFinite(v) ? v : 0 });
        }}
      />
      <span className="expr-preview" title="当前发育权重下的实际生效值（与 C++ 运行时一致）">
        = {effective}
        {unit ? ` ${unit}` : ''}
      </span>
    </span>
  );
}
