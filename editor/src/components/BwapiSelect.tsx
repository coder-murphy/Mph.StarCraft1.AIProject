import { useId } from 'react';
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

export function BwapiSelect({ kind, race, value, placeholder, onChange }: BwapiSelectProps) {
  const listId = useId();
  let options: BwapiOption[] = BWAPI_ALL_UNIT_TYPES;
  if (kind === 'unit') options = BWAPI_UNITS;
  else if (kind === 'building') options = BWAPI_BUILDINGS;
  else if (kind === 'tech') options = BWAPI_TECHS;

  // Put current race options first for quick picking, while still allowing any race/custom enum.
  const sorted = [...options].sort((a, b) => {
    const aMatch = race && a.race.toLowerCase() === race.toLowerCase() ? 0 : 1;
    const bMatch = race && b.race.toLowerCase() === race.toLowerCase() ? 0 : 1;
    return aMatch - bMatch;
  });

  const matched = options.find((o) => o.id === value);

  return (
    <span className="bwapi-select-wrap">
      <input
        type="text"
        list={listId}
        className="input-text input-bwapi"
        value={value}
        placeholder={placeholder || 'BWAPI 枚举名'}
        onChange={(e) => onChange(e.target.value)}
      />
      <datalist id={listId}>
        {sorted.map((o) => (
          <option key={o.id} value={o.id}>
            {o.label} [{o.race}]
          </option>
        ))}
      </datalist>
      {matched && <span className="bwapi-cn-hint">{matched.label.split(' (')[0]}</span>}
    </span>
  );
}
