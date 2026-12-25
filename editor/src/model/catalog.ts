import rawBlocks from '@contract/blocks.json';
import type {
  BlockCategory,
  BlockDef,
  BlocksCatalog,
  Expr,
  GenericNode,
  Plan,
  Profile,
  TreeContext,
  WeightExpr,
  WeightId,
} from './types';

export const catalog = rawBlocks as unknown as BlocksCatalog;

export const blockById = new Map<string, BlockDef>(catalog.blocks.map((b) => [b.id, b]));
export const weightById = new Map(catalog.weights.map((w) => [w.id, w]));

export const optionTitleMap: Record<string, string> = {};
for (const m of catalog.modes) optionTitleMap[`mode:${m.id}`] = m.title;
for (const k of catalog.orderKinds) optionTitleMap[`orderKind:${k.id}`] = k.title;
for (const t of catalog.orderTargets) optionTitleMap[`orderTarget:${t.id}`] = t.title;
optionTitleMap['who:self'] = '己方基地';
optionTitleMap['who:ally'] = '盟友基地';
optionTitleMap['playerOrder:none'] = '无指令';
optionTitleMap['playerOrder:attack'] = '进攻';
optionTitleMap['playerOrder:defend'] = '防守';
optionTitleMap['playerOrder:follow'] = '跟随';
optionTitleMap['playerOrder:hold'] = '待命/停';
optionTitleMap['threat:1'] = '1 · 发现敌情';
optionTitleMap['threat:2'] = '2 · 部队受损';
optionTitleMap['threat:3'] = '3 · 基地受袭';
optionTitleMap['race:Terran'] = '人族 (Terran)';
optionTitleMap['race:Protoss'] = '神族 (Protoss)';
optionTitleMap['race:Zerg'] = '虫族 (Zerg)';

export function getOptionLabel(paramName: string, val: string | number): string {
  const s = String(val);
  if (paramName === 'mode') return optionTitleMap[`mode:${s}`] || s;
  if (paramName === 'kind') return optionTitleMap[`orderKind:${s}`] || s;
  if (paramName === 'target') return optionTitleMap[`orderTarget:${s}`] || s;
  if (paramName === 'who') return optionTitleMap[`who:${s}`] || s;
  if (paramName === 'level') return optionTitleMap[`threat:${s}`] || s;
  if (paramName === 'race') return optionTitleMap[`race:${s}`] || s;
  if (paramName === 'value' && optionTitleMap[`playerOrder:${s}`]) {
    return optionTitleMap[`playerOrder:${s}`];
  }
  return s;
}

export function isWeightExpr(v: unknown): v is WeightExpr {
  return (
    typeof v === 'object' &&
    v !== null &&
    'weight' in v &&
    'min' in v &&
    'max' in v
  );
}

/** Exact mirror of C++ Runtime::evalExpr */
export function evalExpr(expr: Expr | unknown, profile: Profile): number {
  if (typeof expr === 'number' && Number.isFinite(expr)) return expr;
  if (isWeightExpr(expr)) {
    const rawW = profile[expr.weight] ?? 50;
    const w = Math.max(0, Math.min(100, rawW));
    const v = expr.min + ((expr.max - expr.min) * w) / 100;
    return Math.floor(v + 0.5);
  }
  return 0;
}

export function getBlocksForContext(context: TreeContext): BlockDef[] {
  return catalog.blocks.filter((b) => {
    if (b.category === 'cond') return false;
    if (b.category === 'ctrl') {
      return !b.contexts || b.contexts.includes(context);
    }
    if (context === 'decision') return b.category === 'order';
    return b.category === 'prod';
  });
}

export function getCondBlocks(): BlockDef[] {
  return catalog.blocks.filter((b) => b.category === 'cond');
}

export function getBlocksByCategory(category: BlockCategory): BlockDef[] {
  return catalog.blocks.filter((b) => b.category === category);
}

export function createDefaultCond(blockId = 'always'): GenericNode {
  const def = blockById.get(blockId);
  if (!def || def.category !== 'cond') return { type: 'always' };
  const node: GenericNode = { type: blockId };
  for (const p of def.params) {
    if (!p.required) continue;
    switch (p.type) {
      case 'cond':
        node[p.name] = { type: 'always' };
        break;
      case 'cond[]':
        node[p.name] = [{ type: 'always' }];
        break;
      case 'expr':
        node[p.name] = typeof p.default === 'number' ? p.default : 10;
        break;
      case 'number':
        node[p.name] = typeof p.default === 'number' ? p.default : p.min ?? 1;
        break;
      case 'enum':
        node[p.name] = p.options?.[0] ?? '';
        break;
      case 'unitType':
        node[p.name] = p.example || 'Terran_Marine';
        break;
      case 'techId':
        node[p.name] = p.example || 'Stim_Packs';
        break;
      case 'string':
        node[p.name] = 'flag';
        break;
      case 'scalar':
        node[p.name] = 1;
        break;
      case 'boolean':
        node[p.name] = p.default ?? true;
        break;
    }
  }
  return node;
}

export function createDefaultNode(blockId: string, context: TreeContext): GenericNode {
  const def = blockById.get(blockId);
  if (!def) return { type: blockId };
  if (def.category === 'cond') return createDefaultCond(blockId);

  const node: GenericNode = { type: blockId };
  for (const p of def.params) {
    if (!p.required) continue;
    switch (p.type) {
      case 'node[]': {
        if (blockId === 'priority') {
          node[p.name] = [
            context === 'decision'
              ? { type: 'setMode', mode: 'develop' }
              : { type: 'ensureSupply', buffer: 2 },
          ];
        } else {
          node[p.name] = [];
        }
        break;
      }
      case 'cond':
        node[p.name] = createDefaultCond('always');
        break;
      case 'expr':
        if (blockId === 'trainWorker') node[p.name] = { weight: 'economy', min: 12, max: 20 };
        else if (blockId === 'trainUnit') node[p.name] = { weight: 'army', min: 8, max: 20 };
        else node[p.name] = typeof p.default === 'number' ? p.default : 1;
        break;
      case 'number':
        node[p.name] = typeof p.default === 'number' ? p.default : p.min ?? 1;
        break;
      case 'enum':
        node[p.name] = p.options?.[0] ?? '';
        break;
      case 'unitType':
        node[p.name] =
          p.example || (p.name === 'building' ? 'Terran_Barracks' : 'Terran_Marine');
        break;
      case 'techId':
        node[p.name] = p.example || 'Stim_Packs';
        break;
      case 'string':
        node[p.name] = 'var1';
        break;
      case 'scalar':
        node[p.name] = 1;
        break;
      case 'boolean':
        node[p.name] = p.default ?? true;
        break;
    }
  }
  // Convenient sensible optional defaults for common blocks
  if (blockId === 'ensureSupply') node.buffer = 2;
  if (blockId === 'buildBuilding') node.count = 1;
  if (blockId === 'ensureGas') {
    node.refineries = 1;
    node.workers = 3;
  }
  if (blockId === 'expand') {
    node.targetCount = 2;
    node.minMinerals = 400;
  }
  if (blockId === 'order') {
    node.kind = 'attack';
    node.target = 'enemyBase';
  }
  if (blockId === 'if' && !node.then) {
    node.then = [];
  }
  return node;
}

export function createBlankPlan(name = 'new_plan'): Plan {
  const defaultProfile = {} as Profile;
  for (const w of catalog.weights) {
    defaultProfile[w.id as WeightId] = w.default;
  }
  return {
    $schema: '../contract/plan.schema.json',
    meta: {
      name,
      title: '新建人族方案',
      description: '由 SC AI 积木编辑器创建',
      version: 1,
      race: 'Terran',
      evalEveryFrames: 12,
    },
    profile: defaultProfile,
    decision: {
      type: 'priority',
      children: [
        {
          type: 'if',
          cond: { type: 'baseUnderAttack', who: 'self', withinSeconds: 5 },
          then: [
            { type: 'setMode', mode: 'defend' },
            { type: 'order', kind: 'defend', target: 'selfBase' },
          ],
        },
        {
          type: 'if',
          cond: { type: 'always' },
          then: [
            { type: 'setMode', mode: 'develop' },
            { type: 'order', kind: 'none' },
          ],
        },
      ],
    },
    production: {
      type: 'priority',
      children: [
        { type: 'ensureSupply', buffer: 2 },
        { type: 'trainWorker', target: { weight: 'economy', min: 12, max: 18 } },
        { type: 'buildBuilding', building: 'Terran_Barracks', count: 2 },
        { type: 'trainUnit', unit: 'Terran_Marine', count: { weight: 'army', min: 10, max: 20 } },
      ],
    },
  };
}

/** Check if a node or any descendant references a given weight id */
export function nodeUsesWeight(node: unknown, weightId: WeightId): boolean {
  if (!node || typeof node !== 'object') return false;
  if (isWeightExpr(node)) return node.weight === weightId;
  if (Array.isArray(node)) return node.some((item) => nodeUsesWeight(item, weightId));
  return Object.values(node).some((val) => nodeUsesWeight(val, weightId));
}
