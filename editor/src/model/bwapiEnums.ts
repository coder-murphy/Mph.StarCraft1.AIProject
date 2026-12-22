export interface BwapiOption {
  id: string;
  label: string;
  race: 'Terran' | 'Protoss' | 'Zerg';
  kind: 'unit' | 'building' | 'tech' | 'upgrade';
}

export const BWAPI_UNITS: BwapiOption[] = [
  // Terran units
  { id: 'Terran_SCV', label: 'SCV（农民）', race: 'Terran', kind: 'unit' },
  { id: 'Terran_Marine', label: '陆战队员 (Marine)', race: 'Terran', kind: 'unit' },
  { id: 'Terran_Firebat', label: '火焰兵 (Firebat)', race: 'Terran', kind: 'unit' },
  { id: 'Terran_Medic', label: '医疗兵 (Medic)', race: 'Terran', kind: 'unit' },
  { id: 'Terran_Ghost', label: '幽灵特工 (Ghost)', race: 'Terran', kind: 'unit' },
  { id: 'Terran_Vulture', label: '秃鹫战车 (Vulture)', race: 'Terran', kind: 'unit' },
  { id: 'Terran_Siege_Tank_Tank_Mode', label: '攻城坦克 (Tank)', race: 'Terran', kind: 'unit' },
  { id: 'Terran_Goliath', label: '机器人 (Goliath)', race: 'Terran', kind: 'unit' },
  { id: 'Terran_Wraith', label: '幽灵战机 (Wraith)', race: 'Terran', kind: 'unit' },
  { id: 'Terran_Dropship', label: '运输机 (Dropship)', race: 'Terran', kind: 'unit' },
  { id: 'Terran_Science_Vessel', label: '科学球 (Vessel)', race: 'Terran', kind: 'unit' },
  { id: 'Terran_Battlecruiser', label: '战列巡洋舰 (BC)', race: 'Terran', kind: 'unit' },
  { id: 'Terran_Valkyrie', label: '瓦尔基里 (Valkyrie)', race: 'Terran', kind: 'unit' },
  // Protoss units
  { id: 'Protoss_Probe', label: '探机 (Probe)', race: 'Protoss', kind: 'unit' },
  { id: 'Protoss_Zealot', label: '狂热者 (Zealot)', race: 'Protoss', kind: 'unit' },
  { id: 'Protoss_Dragoon', label: '龙骑士 (Dragoon)', race: 'Protoss', kind: 'unit' },
  { id: 'Protoss_High_Templar', label: '高阶圣堂武士 (HT)', race: 'Protoss', kind: 'unit' },
  { id: 'Protoss_Dark_Templar', label: '黑暗圣堂武士 (DT)', race: 'Protoss', kind: 'unit' },
  { id: 'Protoss_Shuttle', label: '穿梭机 (Shuttle)', race: 'Protoss', kind: 'unit' },
  { id: 'Protoss_Reaver', label: '金甲虫 (Reaver)', race: 'Protoss', kind: 'unit' },
  { id: 'Protoss_Observer', label: '叮当/侦测器 (Observer)', race: 'Protoss', kind: 'unit' },
  { id: 'Protoss_Corsair', label: '海盗船 (Corsair)', race: 'Protoss', kind: 'unit' },
  { id: 'Protoss_Carrier', label: '航母 (Carrier)', race: 'Protoss', kind: 'unit' },
  // Zerg units
  { id: 'Zerg_Drone', label: '工蜂 (Drone)', race: 'Zerg', kind: 'unit' },
  { id: 'Zerg_Zergling', label: '跳虫/小狗 (Zergling)', race: 'Zerg', kind: 'unit' },
  { id: 'Zerg_Hydralisk', label: '刺蛇 (Hydralisk)', race: 'Zerg', kind: 'unit' },
  { id: 'Zerg_Lurker', label: '地刺 (Lurker)', race: 'Zerg', kind: 'unit' },
  { id: 'Zerg_Mutalisk', label: '飞龙 (Mutalisk)', race: 'Zerg', kind: 'unit' },
  { id: 'Zerg_Scourge', label: '自杀蝠 (Scourge)', race: 'Zerg', kind: 'unit' },
  { id: 'Zerg_Ultralisk', label: '雷兽 (Ultralisk)', race: 'Zerg', kind: 'unit' },
  { id: 'Zerg_Defiler', label: '蝎子 (Defiler)', race: 'Zerg', kind: 'unit' },
  { id: 'Zerg_Overlord', label: '领主/房子 (Overlord)', race: 'Zerg', kind: 'unit' },
];

export const BWAPI_BUILDINGS: BwapiOption[] = [
  // Terran buildings
  { id: 'Terran_Command_Center', label: '指挥中心 (Command Center)', race: 'Terran', kind: 'building' },
  { id: 'Terran_Supply_Depot', label: '补给站 (Supply Depot)', race: 'Terran', kind: 'building' },
  { id: 'Terran_Refinery', label: '精炼厂 (Refinery)', race: 'Terran', kind: 'building' },
  { id: 'Terran_Barracks', label: '兵营 (Barracks)', race: 'Terran', kind: 'building' },
  { id: 'Terran_Academy', label: '学院 (Academy)', race: 'Terran', kind: 'building' },
  { id: 'Terran_Engineering_Bay', label: '工程湾 (Engineering Bay)', race: 'Terran', kind: 'building' },
  { id: 'Terran_Bunker', label: '地堡 (Bunker)', race: 'Terran', kind: 'building' },
  { id: 'Terran_Missile_Turret', label: '防空塔 (Missile Turret)', race: 'Terran', kind: 'building' },
  { id: 'Terran_Factory', label: '重工厂 (Factory)', race: 'Terran', kind: 'building' },
  { id: 'Terran_Armory', label: '军械库 (Armory)', race: 'Terran', kind: 'building' },
  { id: 'Terran_Starport', label: '星港 (Starport)', race: 'Terran', kind: 'building' },
  { id: 'Terran_Science_Facility', label: '科学设施 (Science Facility)', race: 'Terran', kind: 'building' },
  { id: 'Terran_Comsat_Station', label: '雷达站 (Comsat Station)', race: 'Terran', kind: 'building' },
  { id: 'Terran_Machine_Shop', label: '机械车间 (Machine Shop)', race: 'Terran', kind: 'building' },
  { id: 'Terran_Control_Tower', label: '控制塔 (Control Tower)', race: 'Terran', kind: 'building' },
  // Protoss buildings
  { id: 'Protoss_Nexus', label: '星灵枢纽 (Nexus)', race: 'Protoss', kind: 'building' },
  { id: 'Protoss_Pylon', label: '水晶塔 (Pylon)', race: 'Protoss', kind: 'building' },
  { id: 'Protoss_Assimilator', label: '吸收厂 (Assimilator)', race: 'Protoss', kind: 'building' },
  { id: 'Protoss_Gateway', label: '传送门 (Gateway)', race: 'Protoss', kind: 'building' },
  { id: 'Protoss_Forge', label: '锻炉 (Forge)', race: 'Protoss', kind: 'building' },
  { id: 'Protoss_Photon_Cannon', label: '光子炮台 (Cannon)', race: 'Protoss', kind: 'building' },
  { id: 'Protoss_Cybernetics_Core', label: '控制核心 (Cyber Core)', race: 'Protoss', kind: 'building' },
  { id: 'Protoss_Robotics_Facility', label: '机械台 (Robotics)', race: 'Protoss', kind: 'building' },
  { id: 'Protoss_Citadel_of_Adun', label: '阿顿圣殿 (Citadel)', race: 'Protoss', kind: 'building' },
  { id: 'Protoss_Templar_Archives', label: '圣堂档案馆 (Archives)', race: 'Protoss', kind: 'building' },
  { id: 'Protoss_Stargate', label: '星门 (Stargate)', race: 'Protoss', kind: 'building' },
  // Zerg buildings
  { id: 'Zerg_Hatchery', label: '孵化场 (Hatchery)', race: 'Zerg', kind: 'building' },
  { id: 'Zerg_Extractor', label: '萃取场 (Extractor)', race: 'Zerg', kind: 'building' },
  { id: 'Zerg_Spawning_Pool', label: '孵化池 (Spawning Pool)', race: 'Zerg', kind: 'building' },
  { id: 'Zerg_Evolution_Chamber', label: '进化腔 (Evo Chamber)', race: 'Zerg', kind: 'building' },
  { id: 'Zerg_Hydralisk_Den', label: '刺蛇巢 (Hydra Den)', race: 'Zerg', kind: 'building' },
  { id: 'Zerg_Spire', label: '龙塔 (Spire)', race: 'Zerg', kind: 'building' },
  { id: 'Zerg_Creep_Colony', label: '菌毯菌落 (Creep Colony)', race: 'Zerg', kind: 'building' },
];

export const BWAPI_TECHS: BwapiOption[] = [
  // Terran techs & upgrades
  { id: 'Stim_Packs', label: '兴奋剂 (Stim Packs)', race: 'Terran', kind: 'tech' },
  { id: 'U_238_Shells', label: '枪兵射程 (U-238 Shells)', race: 'Terran', kind: 'upgrade' },
  { id: 'Terran_Infantry_Weapons', label: '人族步兵攻击', race: 'Terran', kind: 'upgrade' },
  { id: 'Terran_Infantry_Armor', label: '人族步兵防御', race: 'Terran', kind: 'upgrade' },
  { id: 'Tank_Siege_Mode', label: '坦克架起模式 (Siege Mode)', race: 'Terran', kind: 'tech' },
  { id: 'Spider_Mines', label: '蜘蛛雷 (Spider Mines)', race: 'Terran', kind: 'tech' },
  { id: 'Ion_Thrusters', label: '秃鹫速度 (Ion Thrusters)', race: 'Terran', kind: 'upgrade' },
  { id: 'Charon_Boosters', label: '机器人对空射程', race: 'Terran', kind: 'upgrade' },
  { id: 'Terran_Vehicle_Weapons', label: '人族机械攻击', race: 'Terran', kind: 'upgrade' },
  { id: 'Terran_Vehicle_Plating', label: '人族机械防御', race: 'Terran', kind: 'upgrade' },
  { id: 'Terran_Ship_Weapons', label: '人族空军攻击', race: 'Terran', kind: 'upgrade' },
  { id: 'Terran_Ship_Plating', label: '人族空军防御', race: 'Terran', kind: 'upgrade' },
  { id: 'Yamato_Gun', label: '大和炮 (Yamato Gun)', race: 'Terran', kind: 'tech' },
  // Protoss
  { id: 'Leg_Enhancements', label: '狂热者提速', race: 'Protoss', kind: 'upgrade' },
  { id: 'Singularity_Charge', label: '龙骑士射程', race: 'Protoss', kind: 'upgrade' },
  { id: 'Psionic_Storm', label: '心灵风暴 (Storm)', race: 'Protoss', kind: 'tech' },
  { id: 'Protoss_Ground_Weapons', label: '神族地面攻击', race: 'Protoss', kind: 'upgrade' },
  { id: 'Protoss_Ground_Armor', label: '神族地面防御', race: 'Protoss', kind: 'upgrade' },
  { id: 'Protoss_Plasma_Shields', label: '神族护盾升级', race: 'Protoss', kind: 'upgrade' },
  // Zerg
  { id: 'Metabolic_Boost', label: '小狗提速', race: 'Zerg', kind: 'upgrade' },
  { id: 'Adrenal_Glands', label: '狂狗攻速', race: 'Zerg', kind: 'upgrade' },
  { id: 'Muscular_Augments', label: '刺蛇提速', race: 'Zerg', kind: 'upgrade' },
  { id: 'Grooved_Spines', label: '刺蛇射程', race: 'Zerg', kind: 'upgrade' },
  { id: 'Lurker_Aspect', label: '地刺科技', race: 'Zerg', kind: 'tech' },
  { id: 'Zerg_Melee_Attacks', label: '虫族近战攻击', race: 'Zerg', kind: 'upgrade' },
  { id: 'Zerg_Missile_Attacks', label: '虫族远程攻击', race: 'Zerg', kind: 'upgrade' },
  { id: 'Zerg_Carapace', label: '虫族地面防御', race: 'Zerg', kind: 'upgrade' },
];

export const BWAPI_ALL_UNIT_TYPES: BwapiOption[] = [...BWAPI_UNITS, ...BWAPI_BUILDINGS];

export const KNOWN_UNIT_TYPE_IDS = new Set(BWAPI_ALL_UNIT_TYPES.map((o) => o.id));
export const KNOWN_TECH_IDS = new Set(BWAPI_TECHS.map((o) => o.id));
