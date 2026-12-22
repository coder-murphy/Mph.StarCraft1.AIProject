import Ajv2020 from 'ajv/dist/2020';
import type { ErrorObject } from 'ajv';
import planSchema from '@contract/plan.schema.json';
import { KNOWN_TECH_IDS, KNOWN_UNIT_TYPE_IDS } from './bwapiEnums';
import type { GenericNode, Plan, ValidationIssue } from './types';

const ajv = new Ajv2020({
  allErrors: true,
  strict: false,
});

const validateSchema = ajv.compile(planSchema);

function formatAjvError(err: ErrorObject): string {
  switch (err.keyword) {
    case 'required':
      return `缺少必填字段 "${String((err.params as { missingProperty?: string }).missingProperty ?? '')}"`;
    case 'additionalProperties':
      return `存在协议未定义的字段 "${String((err.params as { additionalProperty?: string }).additionalProperty ?? '')}"`;
    case 'enum':
      return `取值不在允许列表内（允许：${((err.params as { allowedValues?: unknown[] }).allowedValues || []).join(', ')}）`;
    case 'type':
      return `类型错误，应为 ${String((err.params as { type?: string }).type ?? '')}`;
    case 'minimum':
      return `数值不能小于 ${String((err.params as { limit?: number }).limit ?? '')}`;
    case 'maximum':
      return `数值不能大于 ${String((err.params as { limit?: number }).limit ?? '')}`;
    case 'minItems':
      return `至少需要 ${String((err.params as { limit?: number }).limit ?? 1)} 个子项`;
    case 'minLength':
      return `文本不能为空`;
    case 'oneOf':
      return `节点结构不匹配任何合法积木定义（检查 type 或参数）`;
    default:
      return err.message || 'Schema 校验失败';
  }
}

function lintNode(node: unknown, path: string, out: ValidationIssue[]): void {
  if (!node || typeof node !== 'object' || Array.isArray(node)) return;
  const n = node as GenericNode;

  if ((n.type === 'trainUnit' || n.type === 'ownCountAtLeast') && typeof n.unit === 'string') {
    if (n.unit && !KNOWN_UNIT_TYPE_IDS.has(n.unit)) {
      out.push({
        severity: 'warning',
        path,
        message: `单位名 "${n.unit}" 不在内置常用 BWAPI 枚举表中，请确认拼写与 BWAPI::UnitTypes 一致。`,
      });
    }
  }
  if (n.type === 'buildBuilding' && typeof n.building === 'string') {
    if (n.building && !KNOWN_UNIT_TYPE_IDS.has(n.building)) {
      out.push({
        severity: 'warning',
        path,
        message: `建筑名 "${n.building}" 不在内置常用 BWAPI 枚举表中，请确认拼写与 BWAPI::UnitTypes 一致。`,
      });
    }
  }
  if ((n.type === 'research' || n.type === 'hasTech') && typeof n.tech === 'string') {
    if (n.tech && !KNOWN_TECH_IDS.has(n.tech)) {
      out.push({
        severity: 'warning',
        path,
        message: `科技/升级名 "${n.tech}" 不在内置常用 BWAPI 枚举表中，请确认拼写（如 Stim_Packs）。`,
      });
    }
  }

  // Recurse into nested slots
  if (n.cond && typeof n.cond === 'object') lintNode(n.cond, `${path}/cond`, out);
  if (n.when && typeof n.when === 'object') lintNode(n.when, `${path}/when`, out);
  if (Array.isArray(n.conds)) {
    n.conds.forEach((c, i) => lintNode(c, `${path}/conds/${i}`, out));
  }
  if (Array.isArray(n.children)) {
    n.children.forEach((c, i) => lintNode(c, `${path}/children/${i}`, out));
  }
  if (Array.isArray(n.then)) {
    n.then.forEach((c, i) => lintNode(c, `${path}/then/${i}`, out));
  }
  if (Array.isArray(n.else)) {
    n.else.forEach((c, i) => lintNode(c, `${path}/else/${i}`, out));
  }
}

export function validatePlan(plan: Plan): ValidationIssue[] {
  const issues: ValidationIssue[] = [];
  const valid = validateSchema(plan);
  if (!valid && validateSchema.errors) {
    // Deduplicate noisy oneOf cascades on the same path by preferring specific errors over generic oneOf.
    const byPath = new Map<string, ErrorObject[]>();
    for (const err of validateSchema.errors) {
      const p = err.instancePath || '/';
      const arr = byPath.get(p) || [];
      arr.push(err);
      byPath.set(p, arr);
    }
    for (const [p, errs] of byPath.entries()) {
      const specific = errs.filter((e) => e.keyword !== 'oneOf' && e.keyword !== 'const');
      const chosen = specific.length > 0 ? specific.slice(0, 2) : errs.slice(0, 1);
      for (const e of chosen) {
        issues.push({
          severity: 'error',
          path: p,
          message: formatAjvError(e),
        });
      }
    }
  }

  lintNode(plan.decision, '/decision', issues);
  lintNode(plan.production, '/production', issues);

  return issues;
}
