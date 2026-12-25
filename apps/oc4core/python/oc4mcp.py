## openciv4: embedded MCP bridge serializer & order dispatcher (Python 2.7).
##
## Runs strictly on the main thread when TurnWorker is idle, invoked by ControlServer.
## Uses only standard CvPythonExtensions (Cy*) and oc4host bindings so it stays
## 100% ABI-compatible across vanilla BtS and modded DLLs (BULL, MNAI/FFH2, AND2, CoM).

import json
import os
import re
import traceback

import CvPythonExtensions as _cpe
import oc4host


_TAG_RE = re.compile(r'<[^>]*>')
_ICON_MAP = {
	u'[ICON_FOOD]': u'F',
	u'[ICON_PRODUCTION]': u'P',
	u'[ICON_COMMERCE]': u'C',
	u'[ICON_GOLD]': u'G',
	u'[ICON_RESEARCH]': u'Sci',
	u'[ICON_CULTURE]': u'Cul',
	u'[ICON_ESPIONAGE]': u'Esp',
	u'[ICON_HAPPY]': u'+Hap',
	u'[ICON_UNHAPPY]': u'-Hap',
	u'[ICON_HEALTHY]': u'+Hlt',
	u'[ICON_UNHEALTHY]': u'-Hlt',
	u'[ICON_GREATPEOPLE]': u'GP',
	u'[ICON_STRENGTH]': u'Str',
	u'[ICON_MOVES]': u'Mov',
	u'[ICON_DEFENSE]': u'Def',
	u'[ICON_BULLET]': u'* ',
	u'[ICON_STAR]': u'*',
	u'[ICON_SILVER_STAR]': u'*',
	u'[ICON_RELIGION]': u'Rel',
	u'[ICON_TRADE]': u'Trd',
	u'[ICON_POWER]': u'Pwr',
	u'[ICON_ANGRYPOP]': u'Angry',
	u'[ICON_EATENFOOD]': u'Eaten',
	u'[ICON_BAD_FOOD]': u'-F',
	u'[ICON_BAD_GOLD]': u'-G',
	u'[ICON_OCCUPATION]': u'Occ',
	u'[NEWLINE]': u'\n',
	u'[TAB]': u'  ',
	u'[SPACE]': u' ',
}
_ICON_RE = re.compile(r'\[[A-Z0-9_]+\]')


def _gc():
	return _cpe.CyGlobalContext()


def _game():
	return _cpe.CyGame()


def _map():
	return _cpe.CyMap()


def _textmgr():
	return _cpe.CyGameTextMgr()


def _u(s):
	if s is None:
		return u''
	if isinstance(s, unicode):
		return s
	if isinstance(s, str):
		try:
			return s.decode('utf-8')
		except UnicodeDecodeError:
			return s.decode('cp1252', 'replace')
	return unicode(s)


def _clean_text(s):
	t = _u(s)
	if not t:
		return u''
	t = _TAG_RE.sub(u'', t)
	def _sub(m):
		k = m.group(0)
		return _ICON_MAP.get(k, k)
	t = _ICON_RE.sub(_sub, t)
	lines = [ln.strip() for ln in t.replace(u'\r\n', u'\n').split(u'\n')]
	out = []
	for ln in lines:
		if ln or (out and out[-1] != u''):
			out.append(ln)
	return u'\n'.join(out).strip()


def _to_utf8_json(obj):
	return json.dumps(obj, ensure_ascii=False, separators=(',', ':')).encode('utf-8')


def _safe_type(getter, idx):
	if idx is None or idx < 0:
		return None
	try:
		info = getter(idx)
		if info:
			return _u(info.getType())
	except Exception:
		pass
	return None


def _safe_desc(getter, idx):
	if idx is None or idx < 0:
		return None
	try:
		info = getter(idx)
		if info:
			return _clean_text(info.getDescription())
	except Exception:
		pass
	return None


def _type_name(s, prefix):
	if not s:
		return ''
	u = str(_u(s).encode('utf-8')).strip().upper()
	if not u:
		return ''
	return u if u.startswith(prefix) else prefix + u


def _active_player_id():
	game = _game()
	if game.isNone():
		return -1
	return game.getActivePlayer()


def _can_see_espionage_passive(me_player, me_team, target_id, attr_name):
	gc = _gc()
	if me_player.getID() == target_id:
		return True
	target = gc.getPlayer(target_id)
	if target.isNone() or not target.isAlive():
		return False
	target_team_id = target.getTeam()
	if me_team.getID() == target_team_id:
		return True
	if not me_team.isHasMet(target_team_id):
		return False
	pts = me_team.getEspionagePointsAgainstTeam(target_team_id)
	for i in range(gc.getNumEspionageMissionInfos()):
		info = gc.getEspionageMissionInfo(i)
		if info and info.isPassive() and getattr(info, attr_name, lambda: False)():
			try:
				cost = me_player.getEspionageMissionCost(i, target_id, None, -1)
				if cost >= 0 and pts >= cost:
					return True
			except Exception:
				pass
	return False


def _allow_omniscient(params):
	if not params or not params.get('omniscient'):
		return False
	try:
		if oc4host.mcp_is_multiplayer():
			return False
	except Exception:
		pass
	return True


# ---------------------------------------------------------------- NewGameSettings JSON parser

def parse_new_game_json(raw_text):
	"""Parses and normalizes a JSON NewGameSettings object for C++ GameSession."""
	data = json.loads(_u(raw_text))
	if not isinstance(data, dict):
		raise ValueError('new game JSON must be an object')
	out = {}

	def _pick_str(*keys):
		for k in keys:
			if k in data and data[k] is not None and _u(data[k]).strip():
				return str(_u(data[k]).strip().encode('utf-8'))
		return None

	v = _pick_str('map_script', 'mapScript', 'map')
	if v:
		out['map'] = v
	v = _pick_str('world_size', 'worldSize', 'size')
	if v:
		out['size'] = _type_name(v, 'WORLDSIZE_')
	v = _pick_str('climate')
	if v:
		out['climate'] = _type_name(v, 'CLIMATE_')
	v = _pick_str('sea_level', 'seaLevel', 'sea')
	if v:
		out['sea'] = _type_name(v, 'SEALEVEL_')
	v = _pick_str('era')
	if v:
		out['era'] = _type_name(v, 'ERA_')
	v = _pick_str('game_speed', 'gameSpeed', 'speed')
	if v:
		out['speed'] = _type_name(v, 'GAMESPEED_')
	v = _pick_str('handicap', 'difficulty')
	if v:
		out['handicap'] = _type_name(v, 'HANDICAP_')
	v = _pick_str('civilization', 'civ')
	if v:
		out['civ'] = _type_name(v, 'CIVILIZATION_')
	v = _pick_str('leader')
	if v:
		out['leader'] = _type_name(v, 'LEADER_')

	if 'seed' in data and data['seed'] is not None:
		out['seed'] = int(data['seed'])
	if 'players' in data and data['players'] is not None:
		out['players'] = int(data['players'])
	for k in ('advanced_start_points', 'advancedStartPoints'):
		if k in data and data[k] is not None:
			out['advancedStartPoints'] = int(data[k])

	if 'options' in data and data['options'] is not None:
		opts = {}
		raw_opts = data['options']
		if isinstance(raw_opts, dict):
			for ok, ov in raw_opts.items():
				opts[_type_name(ok, 'GAMEOPTION_')] = bool(ov)
		elif isinstance(raw_opts, list):
			for item in raw_opts:
				opts[_type_name(item, 'GAMEOPTION_')] = True
		out['options'] = opts

	if 'victories' in data and data['victories'] is not None:
		vics = []
		for item in data['victories']:
			s = str(_u(item).strip().encode('utf-8'))
			if s.upper() == 'NONE':
				vics = ['NONE']
				break
			if s:
				vics.append(_type_name(s, 'VICTORY_'))
		out['victories'] = vics

	for k in ('map_options', 'mapOptions'):
		if k in data and isinstance(data[k], dict):
			mo = {}
			for mk, mv in data[k].items():
				mo[int(mk)] = int(mv)
			out['mapOptions'] = mo

	if 'slots' in data and isinstance(data['slots'], dict):
		slots = {}
		for sk, sv in data['slots'].items():
			if not isinstance(sv, dict):
				continue
			slot_out = {}
			slot_out['status'] = str(_u(sv.get('status', 'ai')).lower().encode('utf-8'))
			if sv.get('civ') or sv.get('civilization'):
				slot_out['civ'] = _type_name(sv.get('civ') or sv.get('civilization'), 'CIVILIZATION_')
			if sv.get('leader'):
				slot_out['leader'] = _type_name(sv.get('leader'), 'LEADER_')
			if sv.get('team') is not None:
				slot_out['team'] = int(sv['team'])
			slots[int(sk)] = slot_out
		out['slots'] = slots

	return out


# ---------------------------------------------------------------- Catalog dump (setup + mod rules)

def _inspect_map_options(script_name):
	opts = []
	try:
		mod = __import__(str(script_name))
		num = mod.getNumCustomMapOptions() if hasattr(mod, 'getNumCustomMapOptions') else 0
		for i in range(int(num)):
			name_key = mod.getCustomMapOptionName((i,)) if hasattr(mod, 'getCustomMapOptionName') else ''
			name = _clean_text(oc4host.get_text(_u(name_key), ())) if name_key else u'Option %d' % i
			default_val = int(mod.getCustomMapOptionDefault((i,))) if hasattr(mod, 'getCustomMapOptionDefault') else 0
			nvals = int(mod.getNumCustomMapOptionValues((i,))) if hasattr(mod, 'getNumCustomMapOptionValues') else 0
			values = []
			for j in range(nvals):
				vk = mod.getCustomMapOptionDescAt((i, j)) if hasattr(mod, 'getCustomMapOptionDescAt') else ''
				vd = _clean_text(oc4host.get_text(_u(vk), ())) if vk else u'%d' % j
				values.append({'index': j, 'name': vd})
			opts.append({'index': i, 'name': name, 'default': default_val, 'values': values})
	except Exception:
		pass
	return opts


def _list_saves(save_folders):
	out = []
	seen = set()
	for folder, label in (save_folders or ()):
		folder_u = _u(folder)
		if not folder_u or not os.path.isdir(folder_u):
			continue
		try:
			for fn in os.listdir(folder_u):
				if not fn.lower().endswith('.civbeyondswordsave'):
					continue
				full = os.path.join(folder_u, fn)
				norm = os.path.normcase(os.path.abspath(full))
				if norm in seen or not os.path.isfile(full):
					continue
				seen.add(norm)
				try:
					mtime = int(os.path.getmtime(full))
				except Exception:
					mtime = 0
				out.append({
					'path': full,
					'name': os.path.splitext(fn)[0],
					'category': _u(label),
					'modified': mtime,
				})
		except Exception:
			pass
	out.sort(key=lambda e: e['modified'], reverse=True)
	return out[:80]


def build_catalog(map_scripts=None, mod_folder='', save_folders=None, other_mods=None, include_rules=True, map_script_filter=None):
	gc = _gc()

	def _collect_infos(count, getter, extra=None):
		res = []
		for i in range(count):
			info = getter(i)
			if not info:
				continue
			entry = {'type': _u(info.getType()), 'name': _clean_text(info.getDescription())}
			if extra:
				extra(i, info, entry)
			res.append(entry)
		return res

	# Leaders & playable civilizations (with traits, starting techs, UU/UB)
	civs = []
	leaders = []
	for c in range(gc.getNumCivilizationInfos()):
		civ = gc.getCivilizationInfo(c)
		if not civ or not civ.isPlayable():
			continue
		start_techs = []
		for t in range(gc.getNumTechInfos()):
			if civ.isCivilizationFreeTechs(t):
				start_techs.append(_u(gc.getTechInfo(t).getType()))
		uus = []
		for uc in range(gc.getNumUnitClassInfos()):
			u_idx = civ.getCivilizationUnits(uc)
			def_idx = gc.getUnitClassInfo(uc).getDefaultUnitIndex()
			if u_idx >= 0 and u_idx != def_idx:
				uus.append({'type': _u(gc.getUnitInfo(u_idx).getType()), 'name': _clean_text(gc.getUnitInfo(u_idx).getDescription()),
					'replaces': _u(gc.getUnitInfo(def_idx).getType()) if def_idx >= 0 else None})
		ubs = []
		for bc in range(gc.getNumBuildingClassInfos()):
			b_idx = civ.getCivilizationBuildings(bc)
			def_idx = gc.getBuildingClassInfo(bc).getDefaultBuildingIndex()
			if b_idx >= 0 and b_idx != def_idx:
				ubs.append({'type': _u(gc.getBuildingInfo(b_idx).getType()), 'name': _clean_text(gc.getBuildingInfo(b_idx).getDescription()),
					'replaces': _u(gc.getBuildingInfo(def_idx).getType()) if def_idx >= 0 else None})
		civ_leaders = []
		for l in range(gc.getNumLeaderHeadInfos()):
			if civ.isLeaders(l):
				linfo = gc.getLeaderHeadInfo(l)
				traits = []
				for tr in range(gc.getNumTraitInfos()):
					if linfo.hasTrait(tr):
						traits.append(_clean_text(gc.getTraitInfo(tr).getDescription()))
				civ_leaders.append(_u(linfo.getType()))
				leaders.append({
					'type': _u(linfo.getType()),
					'name': _clean_text(linfo.getDescription()),
					'civ': _u(civ.getType()),
					'civ_name': _clean_text(civ.getShortDescription(0)),
					'traits': traits,
					'starting_techs': start_techs,
					'unique_units': [x['name'] for x in uus],
					'unique_buildings': [x['name'] for x in ubs],
				})
		civs.append({
			'type': _u(civ.getType()),
			'name': _clean_text(civ.getShortDescription(0)),
			'leaders': civ_leaders,
			'starting_techs': start_techs,
			'unique_units': uus,
			'unique_buildings': ubs,
		})
	leaders.sort(key=lambda e: (e['name'], e['civ_name']))

	maps_list = sorted([_u(m) for m in (map_scripts or [])], key=lambda m: m.lower())
	map_options = {}
	if map_script_filter:
		map_options[_u(map_script_filter)] = _inspect_map_options(map_script_filter)
	else:
		# Inspect options for common/all scripts (fast in BtS)
		for m in maps_list:
			mo = _inspect_map_options(m)
			if mo:
				map_options[m] = mo

	def _world_extra(i, info, entry):
		entry['default_players'] = info.getDefaultPlayers()
		entry['grid'] = [info.getGridWidth() * 4, info.getGridHeight() * 4]

	def _option_extra(i, info, entry):
		entry['default'] = bool(info.getDefault())
		entry['visible'] = bool(info.getVisible())

	catalog = {
		'mod': _u(mod_folder),
		'max_civ_players': gc.getMAX_CIV_PLAYERS(),
		'maps': maps_list,
		'map_options': map_options,
		'world_sizes': _collect_infos(gc.getNumWorldInfos(), gc.getWorldInfo, _world_extra),
		'climates': _collect_infos(gc.getNumClimateInfos(), gc.getClimateInfo),
		'sea_levels': _collect_infos(gc.getNumSeaLevelInfos(), gc.getSeaLevelInfo),
		'eras': _collect_infos(gc.getNumEraInfos(), gc.getEraInfo),
		'game_speeds': _collect_infos(gc.getNumGameSpeedInfos(), gc.getGameSpeedInfo),
		'handicaps': _collect_infos(gc.getNumHandicapInfos(), gc.getHandicapInfo),
		'options': [x for x in _collect_infos(gc.getNumGameOptionInfos(), gc.getGameOptionInfo, _option_extra) if x.get('visible', True)],
		'victories': _collect_infos(gc.getNumVictoryInfos(), gc.getVictoryInfo),
		'civilizations': civs,
		'leaders': leaders,
		'other_mods': [_u(m) for m in (other_mods or [])],
		'saves': _list_saves(save_folders),
	}

	if include_rules:
		rules = {}
		techs = []
		for i in range(gc.getNumTechInfos()):
			ti = gc.getTechInfo(i)
			and_p = []
			for j in range(gc.getDefineINT('NUM_AND_TECH_PREREQS')):
				p = ti.getPrereqAndTechs(j)
				if p >= 0:
					and_p.append(_u(gc.getTechInfo(p).getType()))
			or_p = []
			for j in range(gc.getDefineINT('NUM_OR_TECH_PREREQS')):
				p = ti.getPrereqOrTechs(j)
				if p >= 0:
					or_p.append(_u(gc.getTechInfo(p).getType()))
			techs.append({
				'type': _u(ti.getType()),
				'name': _clean_text(ti.getDescription()),
				'era': _safe_type(gc.getEraInfo, ti.getEra()),
				'cost': ti.getResearchCost(),
				'and': and_p,
				'or': or_p,
			})
		rules['techs'] = techs

		units = []
		for i in range(gc.getNumUnitInfos()):
			ui = gc.getUnitInfo(i)
			units.append({
				'type': _u(ui.getType()),
				'name': _clean_text(ui.getDescription()),
				'combat': ui.getCombat(),
				'moves': ui.getMoves(),
				'cost': ui.getProductionCost(),
				'tech': _safe_type(gc.getTechInfo, ui.getPrereqAndTech()),
				'combat_class': _safe_type(gc.getUnitCombatInfo, ui.getUnitCombatType()),
			})
		rules['units'] = units

		buildings = []
		for i in range(gc.getNumBuildingInfos()):
			bi = gc.getBuildingInfo(i)
			buildings.append({
				'type': _u(bi.getType()),
				'name': _clean_text(bi.getDescription()),
				'cost': bi.getProductionCost(),
				'tech': _safe_type(gc.getTechInfo, bi.getPrereqAndTech()),
			})
		rules['buildings'] = buildings

		civics = []
		for i in range(gc.getNumCivicInfos()):
			ci = gc.getCivicInfo(i)
			civics.append({
				'type': _u(ci.getType()),
				'name': _clean_text(ci.getDescription()),
				'category': _safe_type(gc.getCivicOptionInfo, ci.getCivicOptionType()),
				'tech': _safe_type(gc.getTechInfo, ci.getTechPrereq()),
			})
		rules['civics'] = civics

		improvements = []
		for i in range(gc.getNumImprovementInfos()):
			ii = gc.getImprovementInfo(i)
			improvements.append({
				'type': _u(ii.getType()),
				'name': _clean_text(ii.getDescription()),
				'yields': [ii.getYieldChange(y) for y in range(3)],
			})
		rules['improvements'] = improvements

		resources = []
		for i in range(gc.getNumBonusInfos()):
			bi = gc.getBonusInfo(i)
			resources.append({
				'type': _u(bi.getType()),
				'name': _clean_text(bi.getDescription()),
				'reveal_tech': _safe_type(gc.getTechInfo, bi.getTechReveal()),
				'trade_tech': _safe_type(gc.getTechInfo, bi.getTechCityTrade()),
				'yields': [bi.getYieldChange(y) for y in range(3)],
				'happy': bi.getHappiness(),
				'health': bi.getHealth(),
			})
		rules['resources'] = resources
		catalog['rules'] = rules

	return catalog


def dump_catalog_json(map_scripts, mod_folder, save_folders, other_mods):
	return _to_utf8_json(build_catalog(map_scripts, mod_folder, save_folders, other_mods, include_rules=True))


# ---------------------------------------------------------------- Game state helpers

def _date_str(turn):
	game = _game()
	return _clean_text(_textmgr().getDateStr(turn, False, game.getCalendar(), game.getStartYear(), game.getGameSpeedType()))


def _iter_cities(player):
	c, it = player.firstCity(False)
	while c:
		if not c.isNone():
			yield c
		c, it = player.nextCity(it, False)


def _iter_units(player):
	u, it = player.firstUnit(False)
	while u:
		if not u.isNone():
			yield u
		u, it = player.nextUnit(it, False)


def _city_summary(city, full=False):
	gc = _gc()
	prod_turns = city.getProductionTurnsLeft()
	prod_name = _clean_text(city.getProductionName())
	food_rate = city.foodDifference(True)
	happy = city.happyLevel()
	unhappy = city.unhappyLevel(0)
	good_h = city.goodHealth()
	bad_h = city.badHealth(False)
	cplot = city.plot()
	c_team = gc.getPlayer(city.getOwner()).getTeam()
	entry = {
		'id': city.getID(),
		'name': _clean_text(city.getName()),
		'x': city.getX(),
		'y': city.getY(),
		'capital': bool(city.isCapital()),
		'terrain': _terrain_short(cplot),
		'coastal': _is_salt_coastal(cplot, c_team, False),
		'fresh_water': bool(cplot.isFreshWater()),
		'pop': city.getPopulation(),
		'food_diff': food_rate,
		'grow_turns': city.getFoodTurnsLeft() if food_rate > 0 else None,
		'yields': [city.getYieldRate(0), city.getYieldRate(1), city.getYieldRate(2)],
		'happy_net': happy - unhappy,
		'health_net': good_h - bad_h,
		'disorder': bool(city.isDisorder()),
		'production': prod_name or None,
		'prod_turns': prod_turns if prod_name else None,
		'queue_len': city.getOrderQueueLength(),
		'defense': city.getDefenseModifier(False),
	}
	if full:
		entry['happy'] = [happy, unhappy]
		entry['health'] = [good_h, bad_h]
		entry['food_stored'] = [city.getFood(), city.growthThreshold()]
		entry['prod_stored'] = [city.getProduction(), city.getProductionNeeded()]
		entry['culture'] = [city.getCulture(city.getOwner()), city.getCultureThreshold()]
		entry['maintenance'] = city.getMaintenance()
		entry['commerce'] = {
			'gold': city.getCommerceRate(0),
			'science': city.getCommerceRate(1),
			'culture': city.getCommerceRate(2),
			'espionage': city.getCommerceRate(3),
		}
		entry['gp_rate'] = city.getGreatPeopleRate()
		entry['gp_progress'] = city.getGreatPeopleProgress()
		hurries = []
		for h in range(gc.getNumHurryInfos()):
			if city.canHurry(h, False):
				hi = gc.getHurryInfo(h)
				hurries.append({
					'type': _u(hi.getType()),
					'name': _clean_text(hi.getDescription()),
					'pop_cost': city.hurryPopulation(h),
					'gold_cost': city.hurryGold(h),
				})
		entry['can_hurry'] = hurries
		buildings = []
		for b in range(gc.getNumBuildingInfos()):
			if city.getNumRealBuilding(b) > 0:
				buildings.append(_u(gc.getBuildingInfo(b).getType()))
		entry['buildings'] = buildings
		religions = []
		for r in range(gc.getNumReligionInfos()):
			if city.isHasReligion(r):
				religions.append(_u(gc.getReligionInfo(r).getType()))
		entry['religions'] = religions
		# Available builds (compact)
		can_train = []
		for u in range(gc.getNumUnitInfos()):
			if city.canTrain(u, False, False):
				ui = gc.getUnitInfo(u)
				can_train.append({'type': _u(ui.getType()), 'name': _clean_text(ui.getDescription()), 'turns': city.getUnitProductionTurnsLeft(u, 0)})
		can_construct = []
		for b in range(gc.getNumBuildingInfos()):
			if city.canConstruct(b, False, False, False):
				bi = gc.getBuildingInfo(b)
				can_construct.append({'type': _u(bi.getType()), 'name': _clean_text(bi.getDescription()), 'turns': city.getBuildingProductionTurnsLeft(b, 0)})
		entry['can_train'] = can_train
		entry['can_construct'] = can_construct
		# Specialists
		specs = {}
		for s in range(gc.getNumSpecialistInfos()):
			cnt = city.getSpecialistCount(s)
			if cnt > 0:
				specs[_u(gc.getSpecialistInfo(s).getType())] = cnt
		if specs:
			entry['specialists'] = specs
	return entry


def _unit_available_actions(unit):
	"""Dynamically introspects every action/spell/mission available to a unit (mod-safe!)."""
	gc = _gc()
	out = []
	try:
		prev_head = oc4host.ui_head_unit()
		oc4host.ui_select_unit(unit.getOwner(), unit.getID(), True, False)
		for a in range(gc.getNumActionInfos()):
			ai = gc.getActionInfo(a)
			if ai.getControlType() != -1:
				continue
			if oc4host.mcp_can_handle_action(a, -1, -1):
				txt = ''
				try:
					txt = _clean_text(oc4host.mcp_widget_help(int(_cpe.WidgetTypes.WIDGET_ACTION), a, -1, False))
				except Exception:
					pass
				first_line = txt.split(u'\n')[0] if txt else _clean_text(ai.getDescription())
				out.append({
					'action_id': a,
					'name': first_line,
					'mission': _safe_type(gc.getMissionInfo, ai.getMissionType()),
					'command': _safe_type(gc.getCommandInfo, ai.getCommandType()),
					'build': _safe_type(gc.getBuildInfo, ai.getMissionData()) if ai.getMissionType() == int(_cpe.MissionTypes.MISSION_BUILD) else None,
					'promotion': _safe_type(gc.getPromotionInfo, ai.getCommandData()) if ai.getCommandType() == int(_cpe.CommandTypes.COMMAND_PROMOTION) else None,
				})
		if prev_head and prev_head[0] >= 0 and prev_head[1] >= 0:
			oc4host.ui_select_unit(prev_head[0], prev_head[1], True, False)
	except Exception:
		pass
	return out


def _unit_summary(unit, full=False, include_actions=False):
	gc = _gc()
	uinfo = gc.getUnitInfo(unit.getUnitType())
	denom = float(gc.getDefineINT('MOVE_DENOMINATOR') or 60)
	hp = unit.currHitPoints()
	max_hp = unit.maxHitPoints()
	entry = {
		'id': unit.getID(),
		'type': _u(uinfo.getType()),
		'name': _clean_text(unit.getName()),
		'x': unit.getX(),
		'y': unit.getY(),
		'moves': round(unit.movesLeft() / denom, 2),
		'max_moves': unit.baseMoves(),
		'str': round(unit.baseCombatStr() * (float(hp) / float(max_hp)), 2) if max_hp > 0 else 0,
		'hp': hp,
		'max_hp': max_hp,
		'xp': unit.getExperience(),
		'lvl': unit.getLevel(),
		'can_promote': bool(unit.isPromotionReady()),
		'idle': bool(unit.movesLeft() > 0 and not unit.getGroup().isAutomated() and unit.getGroup().getLengthMissionQueue() == 0 and not unit.isFortifyable() or (unit.movesLeft() > 0 and unit.getGroup().getActivityType() == int(_cpe.ActivityTypes.ACTIVITY_AWAKE))),
	}
	# More accurate idle check
	grp = unit.getGroup()
	entry['idle'] = bool(unit.canMove() and grp.readyToMove(False))
	entry['automated'] = bool(grp.isAutomated())
	entry['fortified'] = bool(unit.getFortifyTurns() > 0)
	if full:
		promos = []
		for p in range(gc.getNumPromotionInfos()):
			if unit.isHasPromotion(p):
				promos.append(_u(gc.getPromotionInfo(p).getType()))
		entry['promotions'] = promos
		can_promos = []
		if unit.isPromotionReady():
			for p in range(gc.getNumPromotionInfos()):
				if unit.canPromote(p, -1):
					can_promos.append({'type': _u(gc.getPromotionInfo(p).getType()), 'name': _clean_text(gc.getPromotionInfo(p).getDescription())})
		entry['available_promotions'] = can_promos
		entry['combat_class'] = _safe_type(gc.getUnitCombatInfo, unit.getUnitCombatType())
		entry['cargo'] = unit.getCargo()
		entry['cargo_space'] = unit.cargoSpace()
		if include_actions:
			entry['available_actions'] = _unit_available_actions(unit)
	return entry


def _active_popup():
	try:
		p = oc4host.mcp_popup_info()
		if not p:
			return None
		p['header'] = _clean_text(p.get('header', u''))
		items = []
		for it in p.get('items', []):
			items.append({
				'index': it['index'],
				'kind': it['kind'],
				'text': _clean_text(it.get('text', u'')),
				'help': _clean_text(it.get('help', u''))[:180] if it.get('help') else u'',
				'id': it.get('id', -1),
				'checked': it.get('checked', False),
			})
		p['items'] = items
		return p
	except Exception:
		return None


def _active_diplomacy():
	try:
		who = oc4host.diplo_who()
		if who < 0:
			return None
		gc = _gc()
		p = gc.getPlayer(who)
		trading, show_all, show_current = oc4host.diplo_trading()
		comments = []
		for idx, (cid, d1, d2, txt) in enumerate(oc4host.diplo_user()):
			comments.append({'index': idx, 'comment': cid, 'data1': d1, 'data2': d2, 'text': _clean_text(txt)})
		res = {
			'who': who,
			'leader': _clean_text(p.getName()) if not p.isNone() else u'',
			'civ': _clean_text(p.getCivilizationShortDescription(0)) if not p.isNone() else u'',
			'ai_text': _clean_text(oc4host.diplo_ai_text()),
			'trading': bool(trading),
			'at_war': bool(oc4host.diplo_at_war()),
			'is_ai_offer': bool(oc4host.diplo_is_ai_offer()),
			'user_comments': comments,
		}
		if trading:
			def _fmt_items(raw):
				out = []
				for (itype, idata, txt, icon, heading, denied) in raw:
					if heading:
						continue
					out.append({'type': itype, 'data': idata, 'text': _clean_text(txt), 'denied': bool(denied)})
				return out
			res['our_offer'] = _fmt_items(oc4host.diplo_items(False, True))
			res['their_offer'] = _fmt_items(oc4host.diplo_items(True, True))
			res['our_inventory'] = _fmt_items(oc4host.diplo_items(False, False))
			res['their_inventory'] = _fmt_items(oc4host.diplo_items(True, False))
			res['max_gold'] = {
				'ours': oc4host.diplo_max_gold(False, False),
				'ours_gpt': oc4host.diplo_max_gold(False, True),
				'theirs': oc4host.diplo_max_gold(True, False),
				'theirs_gpt': oc4host.diplo_max_gold(True, True),
			}
		return res
	except Exception:
		return None


# ---------------------------------------------------------------- Turn Brief (Tier 0)

def _rpc_turn_brief(params, host_ctx):
	gc = _gc()
	game = _game()
	me = _active_player_id()
	if me < 0:
		return {'phase': 'menu', 'state_version': host_ctx.get('state_version', 'menu.v0')}
	player = gc.getPlayer(me)
	team = gc.getTeam(player.getTeam())
	turn = game.getGameTurn()
	since_turn = params.get('since_turn')
	include_log = params.get('include_log', True)

	cur_tech = player.getCurrentResearch()
	tech_info = None
	if cur_tech >= 0:
		ti = gc.getTechInfo(cur_tech)
		tech_info = {
			'type': _u(ti.getType()),
			'name': _clean_text(ti.getDescription()),
			'turns_left': player.getResearchTurnsLeft(cur_tech, True),
			'progress': team.getResearchProgress(cur_tech),
			'cost': team.getResearchCost(cur_tech),
		}

	# Score & rank among met/known civs
	my_score = game.getPlayerScore(me)
	rank = 1
	alive_civs = 0
	for pid in range(gc.getMAX_CIV_PLAYERS()):
		op = gc.getPlayer(pid)
		if op.isNone() or not op.isAlive():
			continue
		alive_civs += 1
		if pid != me and game.getPlayerScore(pid) > my_score:
			rank += 1

	# Pending decisions & alerts
	alerts = []
	idle_cities = []
	city_count = 0
	total_pop = 0
	for c in _iter_cities(player):
		city_count += 1
		total_pop += c.getPopulation()
		cname = _clean_text(c.getName())
		if not _clean_text(c.getProductionName()):
			idle_cities.append({'id': c.getID(), 'name': cname, 'x': c.getX(), 'y': c.getY()})
		if c.isDisorder():
			alerts.append({'kind': 'city_disorder', 'city': cname, 'x': c.getX(), 'y': c.getY()})
		elif c.happyLevel() < c.unhappyLevel(0):
			alerts.append({'kind': 'unhappy', 'city': cname, 'net': c.happyLevel() - c.unhappyLevel(0), 'x': c.getX(), 'y': c.getY()})
		elif c.happyLevel() == c.unhappyLevel(0) and c.foodDifference(True) > 0 and c.getFoodTurnsLeft() <= 2:
			alerts.append({'kind': 'approaching_happy_cap', 'city': cname, 'grow_turns': c.getFoodTurnsLeft(), 'x': c.getX(), 'y': c.getY()})
		if c.foodDifference(True) < 0:
			alerts.append({'kind': 'starving', 'city': cname, 'food_diff': c.foodDifference(True), 'x': c.getX(), 'y': c.getY()})

	idle_units = []
	unit_count = 0
	for u in _iter_units(player):
		unit_count += 1
		grp = u.getGroup()
		if u.canMove() and grp.readyToMove(False):
			idle_units.append({
				'id': u.getID(),
				'type': _u(gc.getUnitInfo(u.getUnitType()).getType()),
				'name': _clean_text(u.getName()),
				'x': u.getX(),
				'y': u.getY(),
				'can_promote': bool(u.isPromotionReady()),
			})

	# Visible enemy units near our cities or units (strictly visible!)
	m = _map()
	me_team_id = player.getTeam()
	threat_plots = {}
	for c in _iter_cities(player):
		cx, cy = c.getX(), c.getY()
		for dy in range(-4, 5):
			for dx in range(-4, 5):
				p = m.plot(cx + dx, cy + dy)
				if p and not p.isNone() and p.isVisible(me_team_id, False) and p.isVisibleEnemyUnit(me):
					key = (p.getX(), p.getY())
					if key not in threat_plots:
						enemies = 0
						for idx in range(p.getNumUnits()):
							eu = p.getUnit(idx)
							if eu and not eu.isNone() and not eu.isInvisible(me_team_id, False) and team.isAtWar(gc.getPlayer(eu.getOwner()).getTeam()):
								enemies += 1
						if enemies > 0:
							threat_plots[key] = {'kind': 'visible_enemy', 'x': p.getX(), 'y': p.getY(), 'near_city': _clean_text(c.getName()), 'count': enemies}
	for t in list(threat_plots.values())[:8]:
		alerts.append(t)

	if cur_tech < 0 and city_count > 0:
		alerts.append({'kind': 'no_research_selected'})
	if player.isAnarchy():
		alerts.append({'kind': 'anarchy', 'turns': player.getAnarchyTurns()})

	# Civics & religion
	civics = [_safe_type(gc.getCivicInfo, player.getCivics(i)) for i in range(gc.getNumCivicOptionInfos())]
	state_rel = _safe_type(gc.getReligionInfo, player.getStateReligion())

	# Turn log (filtered by since_turn if given)
	turn_log = []
	if include_log:
		try:
			msgs = oc4host.turnlog_messages()
			min_t = since_turn if since_turn is not None else max(0, turn - 2)
			for (t_num, txt, px, py, kind) in msgs:
				if t_num >= min_t:
					entry = {'turn': t_num, 'text': _clean_text(txt)}
					if px >= 0 and py >= 0:
						entry['x'] = px
						entry['y'] = py
					turn_log.append(entry)
			turn_log = turn_log[-25:]
		except Exception:
			pass

	popup = _active_popup()
	diplo = _active_diplomacy()

	waiting_on = []
	if popup:
		waiting_on.append('popup')
	if diplo:
		waiting_on.append('diplomacy')
	if idle_cities:
		waiting_on.append('cities')
	if idle_units:
		waiting_on.append('units')
	if not waiting_on and player.isTurnActive():
		waiting_on.append('end_turn')

	brief = {
		'state_version': host_ctx.get('state_version', 't%d.v0' % turn),
		'phase': host_ctx.get('phase', 'human_turn' if player.isTurnActive() else 'ai_turn'),
		'turn': turn,
		'year': _date_str(turn),
		'era': _safe_type(gc.getEraInfo, player.getCurrentEra()),
		'game_speed': _safe_type(gc.getGameSpeedInfo, game.getGameSpeedType()),
		'handicap': _safe_type(gc.getHandicapInfo, player.getHandicapType()),
		'map_seed': game.getMapRand().getSeed() if hasattr(game.getMapRand(), 'getSeed') else 0,
		'player': {
			'id': me,
			'leader': _safe_type(gc.getLeaderHeadInfo, player.getLeaderType()),
			'leader_name': _clean_text(player.getName()),
			'civ': _safe_type(gc.getCivilizationInfo, player.getCivilizationType()),
			'civ_name': _clean_text(player.getCivilizationShortDescription(0)),
			'score': my_score,
			'rank': rank,
			'alive_civs': alive_civs,
			'cities': city_count,
			'pop': total_pop,
			'units': unit_count,
			'golden_age_turns': player.getGoldenAgeTurns(),
		},
		'economy': {
			'gold': player.getGold(),
			'gpt': player.calculateGoldRate(),
			'research_rate': player.calculateResearchRate(cur_tech),
			'sliders': {
				'gold': player.getCommercePercent(0),
				'research': player.getCommercePercent(1),
				'culture': player.getCommercePercent(2),
				'espionage': player.getCommercePercent(3),
			},
		},
		'research': tech_info,
		'civics': civics,
		'state_religion': state_rel,
		'waiting_on': waiting_on,
		'active_popup': popup,
		'active_diplomacy': diplo,
		'idle_cities': idle_cities,
		'idle_units': idle_units[:25],
		'idle_units_total': len(idle_units),
		'alerts': alerts[:20],
		'turn_log': turn_log,
	}

	# Optional single-round-trip bundles for low-latency voice / turn advice
	includes = set(params.get('include') or [])
	if includes:
		if 'cities' in includes:
			brief['cities'] = [_city_summary(c, full=False) for c in _iter_cities(player)]
		if 'tech_options' in includes:
			brief['tech_options'] = _rpc_research({'mode': 'available'}, host_ctx).get('available', [])[:10]
		if 'local_map' in includes:
			brief['local_map'] = _rpc_map({'mode': 'region', 'radius': 4, 'omniscient': params.get('omniscient')}, host_ctx)
		if 'worker_tasks' in includes:
			brief['worker_tasks'] = _rpc_map({'mode': 'worker_tasks', 'omniscient': params.get('omniscient')}, host_ctx).get('tasks', [])[:10]
		if 'diplomacy' in includes:
			brief['met_civs'] = _rpc_diplomacy({'omniscient': params.get('omniscient')}, host_ctx).get('met_civs', [])

	return brief


# ---------------------------------------------------------------- Empire inspection

def _rpc_empire(params, host_ctx):
	gc = _gc()
	game = _game()
	me = _active_player_id()
	if me < 0:
		raise ValueError('no active game')
	player = gc.getPlayer(me)
	team = gc.getTeam(player.getTeam())
	scope = params.get('scope', 'cities')
	detail = params.get('detail', 'summary')
	full = (detail == 'full')
	ids = set(params.get('ids') or [])
	flt = params.get('filter')

	out = {'state_version': host_ctx.get('state_version'), 'turn': game.getGameTurn(), 'scope': scope}

	if scope == 'cities':
		cities = []
		for c in _iter_cities(player):
			if ids and c.getID() not in ids:
				continue
			cities.append(_city_summary(c, full=full))
		out['cities'] = cities
	elif scope == 'units':
		units = []
		explicit_actions = params.get('include_actions')
		# Keep main-thread drain fast on late-game empires: only scan all ActionInfos when
		# explicitly requested, filtered by ids, or total matching units <= 8.
		matched_units = []
		for u in _iter_units(player):
			if ids and u.getID() not in ids:
				continue
			matched_units.append(u)
		want_actions = bool(explicit_actions) if explicit_actions is not None else (full and (bool(ids) or len(matched_units) <= 8))
		for u in matched_units:
			us = _unit_summary(u, full=full, include_actions=want_actions)
			if flt == 'idle' and not us['idle']:
				continue
			if flt == 'damaged' and us['hp'] >= us['max_hp']:
				continue
			if flt == 'workers' and gc.getUnitInfo(u.getUnitType()).getWorkRate() <= 0:
				continue
			if flt == 'settlers' and not u.isFound():
				continue
			if flt == 'military' and u.baseCombatStr() <= 0:
				continue
			units.append(us)
		out['units'] = units
	elif scope == 'civics_religion':
		cats = []
		for opt in range(gc.getNumCivicOptionInfos()):
			cur = player.getCivics(opt)
			avail = []
			for ci in range(gc.getNumCivicInfos()):
				cinfo = gc.getCivicInfo(ci)
				if cinfo.getCivicOptionType() == opt and player.canDoCivics(ci):
					avail.append({'type': _u(cinfo.getType()), 'name': _clean_text(cinfo.getDescription())})
			cats.append({
				'category': _u(gc.getCivicOptionInfo(opt).getType()),
				'current': _safe_type(gc.getCivicInfo, cur),
				'available': avail,
			})
		rels = []
		for r in range(gc.getNumReligionInfos()):
			rinfo = gc.getReligionInfo(r)
			if game.getReligionGameTurnFounded(r) >= 0:
				rels.append({
					'type': _u(rinfo.getType()),
					'name': _clean_text(rinfo.getDescription()),
					'can_convert': bool(player.canConvert(r)),
					'is_state': (player.getStateReligion() == r),
					'cities': player.getHasReligionCount(r),
				})
		out['civic_categories'] = cats
		out['can_revolution'] = bool(player.canRevolution(None)) if hasattr(player, 'canRevolution') else (player.getCivicAnarchyLength([player.getCivics(i) for i in range(gc.getNumCivicOptionInfos())]) >= 0)
		out['anarchy_turns'] = player.getAnarchyTurns()
		out['state_religion'] = _safe_type(gc.getReligionInfo, player.getStateReligion())
		out['religions'] = rels
	elif scope == 'economy':
		out['gold'] = player.getGold()
		out['gpt'] = player.calculateGoldRate()
		out['inflated_costs'] = player.calculateInflatedCosts()
		out['unit_cost'] = player.calculateUnitCost()
		out['unit_supply'] = player.calculateUnitSupply()
		out['civic_upkeep'] = player.getCivicUpkeep([], False)
		out['total_maintenance'] = player.getTotalMaintenance()
		out['commerce_rates'] = {
			'gold': player.getCommerceRate(0),
			'science': player.getCommerceRate(1),
			'culture': player.getCommerceRate(2),
			'espionage': player.getCommerceRate(3),
		}
		out['sliders'] = {
			'gold': player.getCommercePercent(0),
			'research': player.getCommercePercent(1),
			'culture': player.getCommercePercent(2),
			'espionage': player.getCommercePercent(3),
		}
		res_avail = {}
		for b in range(gc.getNumBonusInfos()):
			cnt = player.getNumAvailableBonuses(b)
			if cnt > 0:
				res_avail[_u(gc.getBonusInfo(b).getType())] = cnt
		out['available_resources'] = res_avail
	elif scope == 'victory':
		vics = []
		for v in range(gc.getNumVictoryInfos()):
			if not game.isVictoryValid(v):
				continue
			vi = gc.getVictoryInfo(v)
			vics.append({
				'type': _u(vi.getType()),
				'name': _clean_text(vi.getDescription()),
				'land_pct': vi.getLandPercent(),
				'pop_pct': vi.getPopulationPercentTarget(),
				'total_culture': vi.getTotalCultureRatio(),
			})
		out['valid_victories'] = vics
		out['max_turns'] = game.getMaxTurns()
		out['my_land_pct'] = round(100.0 * team.getTotalLand(False) / max(1, _map().getLandPlots()), 1)
		out['my_pop_pct'] = round(100.0 * team.getTotalPopulation(False) / max(1, game.getTotalPopulation()), 1)
	elif scope == 'demographics':
		# Fair-play: own values + ranks among alive civs (matching BtS F9 Demographics screen)
		metrics = [
			('gnp', lambda p: p.calculateTotalCommerce()),
			('mfg', lambda p: p.calculateTotalYield(1)),
			('crop', lambda p: p.calculateTotalYield(0)),
			('soldiers', lambda p: p.getPower()),
			('land', lambda p: p.getTotalLand()),
			('pop', lambda p: p.getRealPopulation()),
		]
		demo = {}
		for name, fn in metrics:
			vals = []
			my_v = fn(player)
			for pid in range(gc.getMAX_CIV_PLAYERS()):
				op = gc.getPlayer(pid)
				if not op.isNone() and op.isAlive():
					vals.append(fn(op))
			vals.sort(reverse=True)
			rank = vals.index(my_v) + 1 if my_v in vals else len(vals)
			demo[name] = {
				'value': my_v,
				'rank': rank,
				'best': vals[0] if vals else my_v,
				'avg': int(sum(vals) / max(1, len(vals))),
				'worst': vals[-1] if vals else my_v,
			}
		out['demographics'] = demo
	else:
		raise ValueError('unknown empire scope: %s' % scope)

	return out


# ---------------------------------------------------------------- Research inspection

def _tech_unlocks(tech_id):
	gc = _gc()
	unlocks = []
	for i in range(gc.getNumUnitInfos()):
		ui = gc.getUnitInfo(i)
		if ui.getPrereqAndTech() == tech_id:
			unlocks.append(u'Unit:' + _clean_text(ui.getDescription()))
	for i in range(gc.getNumBuildingInfos()):
		bi = gc.getBuildingInfo(i)
		if bi.getPrereqAndTech() == tech_id:
			unlocks.append(u'Bldg:' + _clean_text(bi.getDescription()))
	for i in range(gc.getNumCivicInfos()):
		ci = gc.getCivicInfo(i)
		if ci.getTechPrereq() == tech_id:
			unlocks.append(u'Civic:' + _clean_text(ci.getDescription()))
	for i in range(gc.getNumReligionInfos()):
		ri = gc.getReligionInfo(i)
		if ri.getTechPrereq() == tech_id:
			unlocks.append(u'Rel:' + _clean_text(ri.getDescription()))
	for i in range(gc.getNumBonusInfos()):
		bi = gc.getBonusInfo(i)
		if bi.getTechReveal() == tech_id:
			unlocks.append(u'Reveal:' + _clean_text(bi.getDescription()))
	return unlocks[:10]


def _rpc_research(params, host_ctx):
	gc = _gc()
	game = _game()
	me = _active_player_id()
	if me < 0:
		raise ValueError('no active game')
	player = gc.getPlayer(me)
	team = gc.getTeam(player.getTeam())
	mode = params.get('mode', 'available')

	cur = player.getCurrentResearch()
	out = {
		'state_version': host_ctx.get('state_version'),
		'turn': game.getGameTurn(),
		'current': _safe_type(gc.getTechInfo, cur),
		'current_turns': player.getResearchTurnsLeft(cur, True) if cur >= 0 else None,
		'research_rate': player.calculateResearchRate(cur),
	}

	if mode == 'available':
		avail = []
		for t in range(gc.getNumTechInfos()):
			if team.isHasTech(t) or not player.canResearch(t, False):
				continue
			ti = gc.getTechInfo(t)
			avail.append({
				'type': _u(ti.getType()),
				'name': _clean_text(ti.getDescription()),
				'era': _safe_type(gc.getEraInfo, ti.getEra()),
				'turns': player.getResearchTurnsLeft(t, True),
				'progress': team.getResearchProgress(t),
				'cost': team.getResearchCost(t),
				'unlocks': _tech_unlocks(t),
			})
		avail.sort(key=lambda e: (e['turns'], e['cost']))
		out['available'] = avail
	elif mode == 'completed':
		done = []
		for t in range(gc.getNumTechInfos()):
			if team.isHasTech(t):
				done.append(_u(gc.getTechInfo(t).getType()))
		out['completed'] = done
	elif mode == 'path_to':
		target_key = _type_name(params.get('target_tech', ''), 'TECH_')
		target_id = gc.getInfoTypeForString(target_key)
		if target_id < 0:
			raise ValueError('unknown tech: %s' % target_key)
		# Compute missing prereq DAG (AND prereqs + cheapest OR prereq)
		needed = []
		visited = set()

		def _walk(tid):
			if tid < 0 or tid in visited or team.isHasTech(tid):
				return
			visited.add(tid)
			ti = gc.getTechInfo(tid)
			for j in range(gc.getDefineINT('NUM_AND_TECH_PREREQS')):
				p = ti.getPrereqAndTechs(j)
				if p >= 0:
					_walk(p)
			or_list = []
			for j in range(gc.getDefineINT('NUM_OR_TECH_PREREQS')):
				p = ti.getPrereqOrTechs(j)
				if p >= 0:
					or_list.append(p)
			if or_list and not any(team.isHasTech(p) for p in or_list):
				best_or = min(or_list, key=lambda p: team.getResearchCost(p) - team.getResearchProgress(p))
				_walk(best_or)
			needed.append(tid)

		_walk(target_id)
		total_rem = 0
		steps = []
		for tid in needed:
			ti = gc.getTechInfo(tid)
			rem = max(0, team.getResearchCost(tid) - team.getResearchProgress(tid))
			total_rem += rem
			steps.append({
				'type': _u(ti.getType()),
				'name': _clean_text(ti.getDescription()),
				'remaining_beakers': rem,
				'turns_alone': player.getResearchTurnsLeft(tid, False),
			})
		rate = max(1, player.calculateResearchRate(cur))
		out['target'] = target_key
		out['steps'] = steps
		out['total_remaining_beakers'] = total_rem
		out['est_total_turns'] = (total_rem + rate - 1) // rate
	elif mode == 'great_people':
		# Check Great People cities & threshold
		out['threshold'] = player.greatPeopleThreshold(False)
		gps = []
		for c in _iter_cities(player):
			r = c.getGreatPeopleRate()
			if r > 0:
				rem = max(0, player.greatPeopleThreshold(False) - c.getGreatPeopleProgress())
				gps.append({
					'city': _clean_text(c.getName()),
					'city_id': c.getID(),
					'progress': c.getGreatPeopleProgress(),
					'rate': r,
					'turns': (rem + r - 1) // r,
				})
		gps.sort(key=lambda e: e['turns'])
		out['cities'] = gps
	else:
		raise ValueError('unknown research mode: %s' % mode)

	return out


# ---------------------------------------------------------------- Diplomacy inspection

def _rpc_diplomacy(params, host_ctx):
	gc = _gc()
	game = _game()
	me = _active_player_id()
	if me < 0:
		raise ValueError('no active game')
	player = gc.getPlayer(me)
	team = gc.getTeam(player.getTeam())
	omni = _allow_omniscient(params)
	only_pid = params.get('player_id')
	tm = _textmgr()

	att_names = {
		int(_cpe.AttitudeTypes.ATTITUDE_FURIOUS): 'furious',
		int(_cpe.AttitudeTypes.ATTITUDE_ANNOYED): 'annoyed',
		int(_cpe.AttitudeTypes.ATTITUDE_CAUTIOUS): 'cautious',
		int(_cpe.AttitudeTypes.ATTITUDE_PLEASED): 'pleased',
		int(_cpe.AttitudeTypes.ATTITUDE_FRIENDLY): 'friendly',
	}

	civs = []
	for pid in range(gc.getMAX_CIV_PLAYERS()):
		if pid == me:
			continue
		if only_pid is not None and pid != int(only_pid):
			continue
		op = gc.getPlayer(pid)
		if op.isNone() or not op.isAlive():
			continue
		ot_id = op.getTeam()
		ot = gc.getTeam(ot_id)
		if not omni and not team.isHasMet(ot_id):
			continue
		att = int(op.AI_getAttitude(me))
		att_str = _clean_text(tm.getAttitudeString(pid, me))
		entry = {
			'player_id': pid,
			'leader': _safe_type(gc.getLeaderHeadInfo, op.getLeaderType()),
			'leader_name': _clean_text(op.getName()),
			'civ': _safe_type(gc.getCivilizationInfo, op.getCivilizationType()),
			'civ_name': _clean_text(op.getCivilizationShortDescription(0)),
			'score': game.getPlayerScore(pid),
			'cities': op.getNumCities(),
			'state_religion': _safe_type(gc.getReligionInfo, op.getStateReligion()),
			'attitude': att_names.get(att, str(att)),
			'attitude_breakdown': [ln for ln in att_str.split(u'\n') if ln],
			'at_war': bool(team.isAtWar(ot_id)),
			'open_borders': bool(team.isOpenBorders(ot_id)),
			'defensive_pact': bool(team.isDefensivePact(ot_id)),
			'vassal': bool(ot.isAVassal()),
			'gold_available': op.AI_maxGoldTrade(me) if hasattr(op, 'AI_maxGoldTrade') else None,
			'gpt_available': op.AI_maxGoldPerTurnTrade(me) if hasattr(op, 'AI_maxGoldPerTurnTrade') else None,
		}
		# Espionage-gated intel
		if omni or _can_see_espionage_passive(player, team, pid, 'isSeeDemographics'):
			entry['power_ratio'] = round(float(op.getPower()) / max(1.0, float(player.getPower())), 2)
		if omni or _can_see_espionage_passive(player, team, pid, 'isSeeResearch'):
			cur_r = op.getCurrentResearch()
			entry['researching'] = _safe_type(gc.getTechInfo, cur_r)
			entry['research_turns'] = op.getResearchTurnsLeft(cur_r, True) if cur_r >= 0 else None

		# Techs they have that we don't & trade eligibility
		they_offer_techs = []
		we_offer_techs = []
		if team.isTechTrading() or ot.isTechTrading():
			for t in range(gc.getNumTechInfos()):
				td = _cpe.TradeData()
				td.ItemType = _cpe.TradeableItems.TRADE_TECHNOLOGIES
				td.iData = t
				if ot.isHasTech(t) and not team.isHasTech(t) and op.canTradeItem(me, td, False):
					denial = int(op.getTradeDenial(me, td))
					item = {'type': _u(gc.getTechInfo(t).getType()), 'name': _clean_text(gc.getTechInfo(t).getDescription())}
					if denial != int(_cpe.DenialTypes.NO_DENIAL):
						item['denied'] = True
					they_offer_techs.append(item)
				if team.isHasTech(t) and not ot.isHasTech(t) and player.canTradeItem(pid, td, False):
					we_offer_techs.append({'type': _u(gc.getTechInfo(t).getType()), 'name': _clean_text(gc.getTechInfo(t).getDescription())})
		entry['they_can_trade_techs'] = they_offer_techs
		entry['we_can_trade_techs'] = we_offer_techs

		# Resources they will trade
		they_res = []
		for b in range(gc.getNumBonusInfos()):
			td = _cpe.TradeData()
			td.ItemType = _cpe.TradeableItems.TRADE_RESOURCES
			td.iData = b
			if op.canTradeItem(me, td, False):
				denial = int(op.getTradeDenial(me, td))
				they_res.append({'type': _u(gc.getBonusInfo(b).getType()), 'denied': denial != int(_cpe.DenialTypes.NO_DENIAL)})
		entry['they_can_trade_resources'] = they_res
		civs.append(entry)

	# Active deals involving us
	deals = []
	for i in range(game.getNumDeals()):
		d = game.getDeal(i)
		if d and not d.isNone():
			fp = d.getFirstPlayer()
			sp = d.getSecondPlayer()
			if fp == me or sp == me:
				other = sp if fp == me else fp
				deals.append({
					'id': i,
					'with': other,
					'with_name': _clean_text(gc.getPlayer(other).getName()),
					'initial_turn': d.getInitialGameTurn(),
					'text': _clean_text(tm.getDealString(d, me)),
				})

	return {
		'state_version': host_ctx.get('state_version'),
		'turn': game.getGameTurn(),
		'met_civs': civs,
		'active_deals': deals,
		'active_talk': _active_diplomacy(),
	}


# ---------------------------------------------------------------- Spatial / Map inspection

def _terrain_short(plot):
	tt = _safe_type(_gc().getTerrainInfo, plot.getTerrainType())
	if not tt:
		return None
	return tt.replace('TERRAIN_', '')


def _water_type(plot):
	if not plot.isWater():
		return None
	if plot.isLake():
		return 'lake'
	tt = _safe_type(_gc().getTerrainInfo, plot.getTerrainType()) or ''
	return 'coast' if 'COAST' in tt else 'ocean'


def _is_salt_coastal(plot, me_team_id=-1, omni=False):
	"""True iff land plot is adjacent to non-lake saltwater (not just a freshwater lake)."""
	if plot.isWater():
		return False
	m = _map()
	w, h = m.getGridWidth(), m.getGridHeight()
	x, y = plot.getX(), plot.getY()
	for dy in (-1, 0, 1):
		ny = y + dy
		if ny < 0 or ny >= h:
			if m.isWrapY():
				ny %= h
			else:
				continue
		for dx in (-1, 0, 1):
			if dx == 0 and dy == 0:
				continue
			nx = x + dx
			if nx < 0 or nx >= w:
				if m.isWrapX():
					nx %= w
				else:
					continue
			np = m.plot(nx, ny)
			if not np or np.isNone():
				continue
			if not omni and me_team_id >= 0 and not np.isRevealed(me_team_id, False):
				continue
			if np.isWater() and not np.isLake():
				return True
	return False


def _attach_plot_terrain(info, plot, me_team_id, omni):
	ts = _terrain_short(plot)
	if ts:
		info['terrain'] = ts
	if plot.isWater():
		is_lake = bool(plot.isLake())
		info['water'] = True
		info['water_type'] = _water_type(plot)
		info['lake'] = is_lake
		info['fresh_water'] = is_lake
	else:
		if plot.isPeak():
			info['peak'] = True
		elif plot.isHills():
			info['hills'] = True
		if _is_salt_coastal(plot, me_team_id, omni):
			info['coastal'] = True
		if plot.isFreshWater():
			info['fresh_water'] = True


def _terrain_char(plot):
	if plot.isPeak():
		return '^'
	if plot.isWater():
		if plot.isLake():
			return 'L'
		gc = _gc()
		tt = _safe_type(gc.getTerrainInfo, plot.getTerrainType()) or ''
		return '~' if 'COAST' in tt else '.'
	gc = _gc()
	tt = _safe_type(gc.getTerrainInfo, plot.getTerrainType()) or ''
	if 'GRASS' in tt:
		ch = 'g'
	elif 'PLAINS' in tt:
		ch = 'p'
	elif 'DESERT' in tt:
		ch = 'd'
	elif 'TUNDRA' in tt:
		ch = 't'
	elif 'SNOW' in tt:
		ch = 's'
	else:
		ch = 'x'
	if plot.isHills():
		ch = ch.upper()
	return ch


def _feature_tag(plot):
	ft = _safe_type(_gc().getFeatureInfo, plot.getFeatureType())
	if not ft:
		return None
	if 'FOREST' in ft:
		return 'for'
	if 'JUNGLE' in ft:
		return 'jng'
	if 'FLOOD' in ft:
		return 'fp'
	if 'OASIS' in ft:
		return 'oas'
	if 'ICE' in ft:
		return 'ice'
	return ft.replace('FEATURE_', '').lower()[:4]


def _plot_touches_fog(plot, me_team_id, omni):
	if omni or me_team_id < 0:
		return False
	m = _map()
	w, h = m.getGridWidth(), m.getGridHeight()
	x, y = plot.getX(), plot.getY()
	for dy in (-1, 0, 1):
		ny = y + dy
		if ny < 0 or ny >= h:
			if m.isWrapY():
				ny %= h
			else:
				continue
		for dx in (-1, 0, 1):
			if dx == 0 and dy == 0:
				continue
			nx = x + dx
			if nx < 0 or nx >= w:
				if m.isWrapX():
					nx %= w
				else:
					continue
			np = m.plot(nx, ny)
			if np and not np.isNone() and not np.isRevealed(me_team_id, False):
				return True
	return False


def _build_dynamic_legend(present):
	parts = []
	if '?' in present:
		parts.append('?=fog')
	if '.' in present:
		parts.append('.=ocean(salt)')
	if '~' in present:
		parts.append('~=coast(salt)')
	if 'L' in present:
		parts.append('L=lake(fresh)')
	for lo, hi, name in (
		('g', 'G', 'grass'),
		('p', 'P', 'plains'),
		('d', 'D', 'desert'),
		('t', 'T', 'tundra'),
		('s', 'S', 'snow'),
		('x', 'X', 'other'),
	):
		has_lo = lo in present
		has_hi = hi in present
		if has_lo and has_hi:
			parts.append('%s/%s=%s/hill' % (lo, hi, name))
		elif has_lo:
			parts.append('%s=%s' % (lo, name))
		elif has_hi:
			parts.append('%s=%s_hill' % (hi, name))
	if '^' in present:
		parts.append('^=peak')
	if 'C' in present:
		parts.append('C=our_city')
	if 'E' in present:
		parts.append('E=other_city')
	if '*' in present:
		parts.append('*=worked')
	return ' '.join(parts)


def _dir_label(avg_dx, avg_dy):
	ns = 'N' if avg_dy >= 0.75 else ('S' if avg_dy <= -0.75 else '')
	ew = 'E' if avg_dx >= 0.75 else ('W' if avg_dx <= -0.75 else '')
	return (ns + ew) or 'C'


def _summarize_water_bodies(water_cells, me_team_id, omni):
	"""Fair-play 8-connected components over revealed water tiles in the region, split by lake vs salt."""
	visited = set()
	bodies = []
	for key in water_cells:
		if key in visited:
			continue
		is_lake = water_cells[key][3]
		stack = [key]
		visited.add(key)
		comp = []
		while stack:
			cdx, cdy = stack.pop()
			comp.append((cdx, cdy) + water_cells[(cdx, cdy)])
			for ndy in (cdy - 1, cdy, cdy + 1):
				for ndx in (cdx - 1, cdx, cdx + 1):
					nk = (ndx, ndy)
					if nk not in visited and nk in water_cells and water_cells[nk][3] == is_lake:
						visited.add(nk)
						stack.append(nk)
		count = len(comp)
		avg_dx = sum(c[0] for c in comp) / float(count)
		avg_dy = sum(c[1] for c in comp) / float(count)
		min_dx_cell = min(comp, key=lambda c: c[0])
		max_dx_cell = max(comp, key=lambda c: c[0])
		min_dy_cell = min(comp, key=lambda c: c[1])
		max_dy_cell = max(comp, key=lambda c: c[1])
		bbox = [min_dx_cell[2], min_dy_cell[3], max_dx_cell[2], max_dy_cell[3]]
		touches_fog = any(_plot_touches_fog(c[4], me_team_id, omni) for c in comp)
		if is_lake:
			kind = 'lake'
		else:
			wtypes = set(c[6] for c in comp)
			if 'coast' in wtypes and 'ocean' in wtypes:
				kind = 'sea'
			elif 'ocean' in wtypes:
				kind = 'ocean'
			else:
				kind = 'coast'
		entry = {
			'kind': kind,
			'lake': bool(is_lake),
			'fresh_water': bool(is_lake),
			'tiles': count,
			'dir': _dir_label(avg_dx, avg_dy),
			'bbox': bbox,
			'touches_fog': touches_fog,
		}
		if is_lake and count <= 4:
			entry['coords'] = sorted([[c[2], c[3]] for c in comp])
		bodies.append(entry)
	bodies.sort(key=lambda b: (1 if b['lake'] else 0, -b['tiles'], b['bbox']))
	return bodies


def _pack_tile(plot, me_team_id, omni, worked):
	gc = _gc()
	is_water = bool(plot.isWater())
	is_lake = bool(plot.isLake()) if is_water else False
	is_fresh = is_lake if is_water else bool(plot.isFreshWater())
	is_coastal = _is_salt_coastal(plot, me_team_id, omni) if not is_water else False
	vis = bool(omni or plot.isVisible(me_team_id, False))
	if plot.isPeak():
		ptype = 'peak'
	elif plot.isHills():
		ptype = 'hills'
	elif is_water:
		ptype = 'water'
	else:
		ptype = 'land'
	flags = []
	if is_water:
		flags.append('w')
	if is_lake:
		flags.append('l')
	if is_fresh:
		flags.append('f')
	if is_coastal:
		flags.append('c')
	if plot.isRiver():
		flags.append('r')
	if vis:
		flags.append('v')
	if worked:
		flags.append('k')
	bonus = plot.getBonusType(me_team_id if not omni else -1)
	res = _u(gc.getBonusInfo(bonus).getType()).replace('BONUS_', '') if bonus >= 0 else None
	imp_id = plot.getImprovementType()
	imp = _u(gc.getImprovementInfo(imp_id).getType()).replace('IMPROVEMENT_', '') if imp_id >= 0 else None
	rt_id = plot.getRouteType()
	rt = _u(gc.getRouteInfo(rt_id).getType()).replace('ROUTE_', '') if rt_id >= 0 else None
	ft = _feature_tag(plot)
	owner = plot.getOwner() if plot.getOwner() >= 0 else None
	ylds = [plot.calculateYield(0, True), plot.calculateYield(1, True), plot.calculateYield(2, True)]
	city_name = _clean_text(plot.getPlotCity().getName()) if plot.isCity() else None
	units = None
	if vis and plot.getNumUnits() > 0:
		ulist = []
		for i in range(plot.getNumUnits()):
			u = plot.getUnit(i)
			if u and not u.isNone() and (omni or not u.isInvisible(me_team_id, False)):
				ulist.append('%d:%s' % (u.getOwner(), _u(gc.getUnitInfo(u.getUnitType()).getType()).replace('UNIT_', '')))
		if ulist:
			units = ulist[:6]
	return [
		plot.getX(),
		plot.getY(),
		_terrain_short(plot),
		ptype,
		ft,
		res,
		imp,
		rt,
		owner,
		ylds,
		''.join(flags),
		city_name,
		units,
	]


def _plot_notable(plot, me, me_team_id, omni):
	"""Returns high-signal notable dict (cities, resources, units, improvements, routes, rivers, special features, foreign borders)."""
	gc = _gc()
	info = {}
	vis = omni or plot.isVisible(me_team_id, False)
	high_signal = False
	if plot.isCity():
		c = plot.getPlotCity()
		info['city'] = _clean_text(c.getName())
		info['city_owner'] = c.getOwner()
		info['city_pop'] = c.getPopulation()
		high_signal = True
	bonus = plot.getBonusType(me_team_id if not omni else -1)
	if bonus >= 0:
		info['res'] = _u(gc.getBonusInfo(bonus).getType()).replace('BONUS_', '')
		high_signal = True
	imp = plot.getImprovementType()
	if imp >= 0:
		info['imp'] = _u(gc.getImprovementInfo(imp).getType()).replace('IMPROVEMENT_', '')
		high_signal = True
	rt = plot.getRouteType()
	if rt >= 0:
		info['route'] = _u(gc.getRouteInfo(rt).getType()).replace('ROUTE_', '')
		high_signal = True
	ft = _feature_tag(plot)
	if ft:
		info['feat'] = ft
		if ft not in ('for', 'jng'):
			high_signal = True
	if plot.isRiver():
		info['river'] = True
		high_signal = True
	owner = plot.getOwner()
	if owner >= 0:
		info['owner'] = owner
		if owner != me:
			info['foreign'] = True
			high_signal = True
	if vis and plot.getNumUnits() > 0:
		units = []
		for i in range(plot.getNumUnits()):
			u = plot.getUnit(i)
			if u and not u.isNone() and (omni or not u.isInvisible(me_team_id, False)):
				units.append('%d:%s' % (u.getOwner(), _u(gc.getUnitInfo(u.getUnitType()).getType()).replace('UNIT_', '')))
		if units:
			info['units'] = units[:6]
			if len(units) > 6:
				info['units_more'] = len(units) - 6
			high_signal = True
	if high_signal:
		info['x'] = plot.getX()
		info['y'] = plot.getY()
		_attach_plot_terrain(info, plot, me_team_id, omni)
		info['ylds'] = [plot.calculateYield(0, True), plot.calculateYield(1, True), plot.calculateYield(2, True)]
		info['vis'] = bool(vis)
		return info
	return None


def _rpc_map(params, host_ctx):
	gc = _gc()
	game = _game()
	m = _map()
	me = _active_player_id()
	if me < 0:
		raise ValueError('no active game')
	player = gc.getPlayer(me)
	me_team_id = player.getTeam()
	team = gc.getTeam(me_team_id)
	omni = _allow_omniscient(params)
	mode = params.get('mode', 'region')
	w, h = m.getGridWidth(), m.getGridHeight()

	if mode in ('region', 'city_cross'):
		target_city = None
		if mode == 'city_cross':
			cid = params.get('city_id')
			target_city = player.getCity(int(cid)) if cid is not None else None
			if not target_city or target_city.isNone():
				raise ValueError('city not found')
			cx, cy, rad = target_city.getX(), target_city.getY(), 2
		else:
			rad = max(1, min(12, int(params.get('radius', 6))))
			if params.get('x') is not None and params.get('y') is not None:
				cx, cy = int(params['x']), int(params['y'])
			else:
				cap = player.getCapitalCity()
				if cap and not cap.isNone():
					cx, cy = cap.getX(), cap.getY()
				else:
					u, _ = player.firstUnit(False)
					cx, cy = (u.getX(), u.getY()) if (u and not u.isNone()) else (w // 2, h // 2)

		# Pass 1: gather revealed tiles, water bodies, cover counts, and bounding box
		cell_chars = {}
		water_cells = {}
		cover = {}
		notables = []
		packed_tiles = []
		min_dx, max_dx = rad, -rad
		min_dy, max_dy = rad, -rad
		any_revealed = False

		valid_dys = []
		for dy in range(rad, -rad - 1, -1):
			y = cy + dy
			if y < 0 or y >= h:
				if m.isWrapY():
					y %= h
				else:
					continue
			valid_dys.append((dy, y))

		valid_dxs = []
		for dx in range(-rad, rad + 1):
			x = cx + dx
			if x < 0 or x >= w:
				if m.isWrapX():
					x %= w
				else:
					continue
			valid_dxs.append((dx, x))

		for dy, y in valid_dys:
			for dx, x in valid_dxs:
				p = m.plot(x, y)
				if not p or p.isNone() or (not omni and not p.isRevealed(me_team_id, False)):
					cell_chars[(dx, dy)] = '?'
					continue
				any_revealed = True
				if dx < min_dx:
					min_dx = dx
				if dx > max_dx:
					max_dx = dx
				if dy < min_dy:
					min_dy = dy
				if dy > max_dy:
					max_dy = dy
				worked = bool(target_city and target_city.isWorkingPlot(p) and not p.isCity())
				if p.isCity():
					ch = 'C' if p.getOwner() == me else 'E'
				elif worked:
					ch = '*'
				else:
					ch = _terrain_char(p)
				cell_chars[(dx, dy)] = ch
				if p.isWater():
					water_cells[(dx, dy)] = (x, y, p, bool(p.isLake()), _water_type(p))
				ft = _feature_tag(p)
				if ft in ('for', 'jng'):
					cover[ft] = cover.get(ft, 0) + 1
				packed_tiles.append(_pack_tile(p, me_team_id, omni, worked))
				n = _plot_notable(p, me, me_team_id, omni)
				if worked:
					if n is None:
						n = {
							'x': p.getX(), 'y': p.getY(),
							'ylds': [p.calculateYield(0, True), p.calculateYield(1, True), p.calculateYield(2, True)],
							'vis': True,
						}
						if ft:
							n['feat'] = ft
						if p.getOwner() >= 0:
							n['owner'] = p.getOwner()
						_attach_plot_terrain(n, p, me_team_id, omni)
					n['worked'] = True
				if n:
					notables.append(n)

		# Crop all-fog outer rows/cols for region mode (keep full 5x5 for city_cross)
		if mode == 'region' and any_revealed:
			crop_dys = [(dy, y) for dy, y in valid_dys if min_dy <= dy <= max_dy]
			crop_dxs = [(dx, x) for dx, x in valid_dxs if min_dx <= dx <= max_dx]
		else:
			crop_dys = valid_dys
			crop_dxs = valid_dxs

		rows = []
		present_chars = set()
		for dy, y in crop_dys:
			chars = []
			for dx, x in crop_dxs:
				ch = cell_chars.get((dx, dy), '?')
				chars.append(ch)
				present_chars.add(ch)
			rows.append('%2d: %s' % (y, ''.join(chars)))

		x_coords = [x for _, x in crop_dxs]
		y_coords = [y for _, y in crop_dys]
		bounds = [x_coords[0], y_coords[-1], x_coords[-1], y_coords[0]] if (x_coords and y_coords) else [cx, cy, cx, cy]
		water_bodies = _summarize_water_bodies(water_cells, me_team_id, omni)

		res = {
			'state_version': host_ctx.get('state_version'),
			'mode': mode,
			'map_size': [w, h],
			'center': [cx, cy],
			'radius': rad,
			'bounds': bounds,
			'x_coords': x_coords,
			'legend': _build_dynamic_legend(present_chars),
			'grid': rows,
			'water_bodies': water_bodies,
			'notables': notables,
			'_tiles': packed_tiles,
		}
		if cover:
			res['cover'] = cover
		return res

	if mode == 'worker_tasks':
		# Ranked unimproved tiles inside our cities' fat crosses (high-signal worker advisor)
		tasks = []
		seen_plots = set()
		for c in _iter_cities(player):
			cname = _clean_text(c.getName())
			cx, cy = c.getX(), c.getY()
			for dy in range(-2, 3):
				for dx in range(-2, 3):
					if (dx == 0 and dy == 0) or (abs(dx) == 2 and abs(dy) == 2):
						continue
					p = m.plot(cx + dx, cy + dy)
					if not p or p.isNone() or p.isWater() or p.isPeak() or p.isCity():
						continue
					key = (p.getX(), p.getY())
					if key in seen_plots:
						continue
					if p.getOwner() != me:
						continue
					if p.getImprovementType() >= 0:
						continue
					seen_plots.add(key)
					score = 0
					reasons = []
					b = p.getBonusType(me_team_id)
					if b >= 0:
						score += 100
						reasons.append('res:' + _u(gc.getBonusInfo(b).getType()).replace('BONUS_', ''))
					ft = _feature_tag(p)
					if ft == 'fp':
						score += 45
						reasons.append('flood_plains')
					elif ft == 'for':
						score += 20
						reasons.append('forest_chop')
					elif ft == 'jng':
						score += 15
						reasons.append('jungle_clear')
					if p.isRiver():
						score += 25
						reasons.append('river')
					if p.isHills():
						score += 20
						reasons.append('hill_mine')
					if c.isWorkingPlot(p):
						score += 30
						reasons.append('worked')
					if score > 0:
						t_entry = {
							'x': p.getX(),
							'y': p.getY(),
							'city': cname,
							'terrain': _terrain_short(p),
							'priority': score,
							'ylds': [p.calculateYield(0, True), p.calculateYield(1, True), p.calculateYield(2, True)],
							'reasons': reasons,
						}
						if p.isHills():
							t_entry['hills'] = True
						if p.isFreshWater():
							t_entry['fresh_water'] = True
						tasks.append(t_entry)
		tasks.sort(key=lambda e: e['priority'], reverse=True)
		return {'state_version': host_ctx.get('state_version'), 'mode': 'worker_tasks', 'tasks': tasks[:20]}

	if mode == 'settle_sites':
		sites = []
		for i in range(m.numPlots()):
			p = m.plotByIndex(i)
			if not p or p.isNone():
				continue
			if not omni and not p.isRevealed(me_team_id, False):
				continue
			if p.isWater() or p.isPeak() or p.isCity() or p.getOwner() >= 0:
				continue
			fv = p.getFoundValue(me)
			if fv <= 0:
				continue
			# Gather revealed resources in fat cross
			res = []
			for dy in range(-2, 3):
				for dx in range(-2, 3):
					if abs(dx) == 2 and abs(dy) == 2:
						continue
					np = m.plot(p.getX() + dx, p.getY() + dy)
					if np and not np.isNone() and (omni or np.isRevealed(me_team_id, False)):
						b = np.getBonusType(me_team_id if not omni else -1)
						if b >= 0:
							res.append(_u(gc.getBonusInfo(b).getType()).replace('BONUS_', ''))
			s_entry = {
				'x': p.getX(),
				'y': p.getY(),
				'terrain': _terrain_short(p),
				'found_value': fv,
				'coastal': _is_salt_coastal(p, me_team_id, omni),
				'river': bool(p.isRiver()),
				'hills': bool(p.isHills()),
				'fresh_water': bool(p.isFreshWater()),
				'resources': sorted(list(set(res))),
			}
			ft = _feature_tag(p)
			if ft:
				s_entry['feat'] = ft
			sites.append(s_entry)
		sites.sort(key=lambda e: e['found_value'], reverse=True)
		return {'state_version': host_ctx.get('state_version'), 'mode': 'settle_sites', 'sites': sites[:15]}

	if mode == 'threats':
		threats = []
		for i in range(m.numPlots()):
			p = m.plotByIndex(i)
			if not p or p.isNone():
				continue
			if not omni and not p.isVisible(me_team_id, False):
				continue
			if p.getNumUnits() == 0:
				continue
			hostiles = []
			for ui in range(p.getNumUnits()):
				u = p.getUnit(ui)
				if u and not u.isNone() and (omni or not u.isInvisible(me_team_id, False)):
					ot = gc.getPlayer(u.getOwner()).getTeam()
					if ot != me_team_id and team.isAtWar(ot):
						hostiles.append({
							'owner': u.getOwner(),
							'type': _u(gc.getUnitInfo(u.getUnitType()).getType()),
							'str': u.baseCombatStr(),
							'hp': u.currHitPoints(),
						})
			if hostiles:
				th_entry = {
					'x': p.getX(),
					'y': p.getY(),
					'owner': p.getOwner(),
					'defense_modifier': p.defenseModifier(gc.getPlayer(hostiles[0]['owner']).getTeam(), False, False),
					'units': hostiles,
				}
				_attach_plot_terrain(th_entry, p, me_team_id, omni)
				ft = _feature_tag(p)
				if ft:
					th_entry['feat'] = ft
				threats.append(th_entry)
		return {'state_version': host_ctx.get('state_version'), 'mode': 'threats', 'threats': threats[:30]}

	if mode == 'resources':
		found = []
		for i in range(m.numPlots()):
			p = m.plotByIndex(i)
			if not p or p.isNone():
				continue
			if not omni and not p.isRevealed(me_team_id, False):
				continue
			b = p.getBonusType(me_team_id if not omni else -1)
			if b < 0:
				continue
			owner = p.getOwner()
			if owner != me and owner >= 0 and not params.get('include_foreign', False):
				continue
			r_entry = {
				'x': p.getX(),
				'y': p.getY(),
				'resource': _u(gc.getBonusInfo(b).getType()),
				'owner': owner,
				'improvement': _safe_type(gc.getImprovementInfo, p.getImprovementType()),
				'route': _safe_type(gc.getRouteInfo, p.getRouteType()),
			}
			_attach_plot_terrain(r_entry, p, me_team_id, omni)
			ft = _feature_tag(p)
			if ft:
				r_entry['feat'] = ft
			found.append(r_entry)
		return {'state_version': host_ctx.get('state_version'), 'mode': 'resources', 'resources': found[:60]}

	if mode == 'borders':
		# Compact summary of revealed cities of all civs
		cities = []
		for pid in range(gc.getMAX_PLAYERS()):
			op = gc.getPlayer(pid)
			if op.isNone() or not op.isAlive():
				continue
			for c in _iter_cities(op):
				p = c.plot()
				if omni or p.isRevealed(me_team_id, False):
					cities.append({
						'owner': pid,
						'civ': _clean_text(op.getCivilizationShortDescription(0)),
						'name': _clean_text(c.getName()),
						'x': c.getX(),
						'y': c.getY(),
						'pop': c.getPopulation(),
						'visible': bool(p.isVisible(me_team_id, False)),
					})
		return {'state_version': host_ctx.get('state_version'), 'mode': 'borders', 'map_size': [w, h], 'cities': cities}

	raise ValueError('unknown map mode: %s' % mode)


# ---------------------------------------------------------------- Simulate / Query (combat odds, path, plot_help, pedia)

def _rpc_simulate(params, host_ctx):
	gc = _gc()
	me = _active_player_id()
	kind = params.get('kind', 'pedia')

	if kind == 'plot_help':
		x, y = int(params['x']), int(params['y'])
		p = _map().plot(x, y)
		if not p or p.isNone():
			raise ValueError('plot out of bounds')
		omni = _allow_omniscient(params)
		me_team_id = gc.getPlayer(me).getTeam() if me >= 0 else -1
		if me >= 0 and not omni:
			if not p.isRevealed(me_team_id, False):
				return {'x': x, 'y': y, 'revealed': False, 'help': u'Unrevealed tile'}
		txt = _clean_text(oc4host.mcp_plot_help(x, y))
		tt_full = _safe_type(gc.getTerrainInfo, p.getTerrainType())
		tt_name = _safe_desc(gc.getTerrainInfo, p.getTerrainType())
		is_water = bool(p.isWater())
		is_lake = bool(p.isLake()) if is_water else False
		is_fresh = is_lake if is_water else bool(p.isFreshWater())
		is_coastal = _is_salt_coastal(p, me_team_id, omni) if not is_water else False
		if p.isPeak():
			plot_type = 'peak'
		elif p.isHills():
			plot_type = 'hills'
		elif is_water:
			plot_type = 'water'
		else:
			plot_type = 'land'
		res = {
			'x': x,
			'y': y,
			'revealed': True,
			'terrain': tt_full,
			'terrain_name': tt_name,
			'plot_type': plot_type,
			'feature': _safe_type(gc.getFeatureInfo, p.getFeatureType()),
			'is_water': is_water,
			'is_lake': is_lake,
			'is_fresh_water': is_fresh,
			'is_coastal_land': is_coastal,
			'is_river': bool(p.isRiver()),
			'yields': [p.calculateYield(0, True), p.calculateYield(1, True), p.calculateYield(2, True)],
			'owner': p.getOwner() if p.getOwner() >= 0 else None,
			'bonus': _safe_type(gc.getBonusInfo, p.getBonusType(me_team_id if (me >= 0 and not omni) else -1)),
			'improvement': _safe_type(gc.getImprovementInfo, p.getImprovementType()),
			'route': _safe_type(gc.getRouteInfo, p.getRouteType()),
			'help': txt,
		}
		if is_water:
			res['water_type'] = _water_type(p)
		if me >= 0:
			res['defense_modifier'] = p.defenseModifier(me_team_id, False, False)
		return res

	if kind == 'combat_odds':
		if me < 0:
			raise ValueError('no active game')
		player = gc.getPlayer(me)
		me_team_id = player.getTeam()
		uid = int(params['unit_id'])
		tx, ty = int(params['target_x']), int(params['target_y'])
		u = player.getUnit(uid)
		if not u or u.isNone():
			raise ValueError('unit not found')
		p = _map().plot(tx, ty)
		if not p or p.isNone():
			raise ValueError('target plot out of bounds')
		if not _allow_omniscient(params) and not p.isVisible(me_team_id, False):
			return {'visible': False, 'error': 'target plot is not currently visible'}
		# Find best visible defender
		defender = None
		for pid in range(gc.getMAX_PLAYERS()):
			if pid == me:
				continue
			d = p.getBestDefender(pid, me, u, False, True, False)
			if d and not d.isNone() and (_allow_omniscient(params) or not d.isInvisible(me_team_id, False)):
				defender = d
				break
		if not defender:
			return {'visible': True, 'has_defender': False, 'target': [tx, ty]}
		# Use engine's exact combat odds string via CyGameTextMgr or plotHelp with unit selected
		odds_text = u''
		try:
			prev_head = oc4host.ui_head_unit()
			oc4host.ui_select_unit(me, uid, True, False)
			odds_text = _clean_text(oc4host.mcp_plot_help(tx, ty))
			if prev_head and prev_head[0] >= 0 and prev_head[1] >= 0:
				oc4host.ui_select_unit(prev_head[0], prev_head[1], True, False)
		except Exception:
			pass
		return {
			'visible': True,
			'has_defender': True,
			'attacker': {'id': uid, 'type': _u(gc.getUnitInfo(u.getUnitType()).getType()), 'hp': u.currHitPoints(), 'base_str': u.baseCombatStr()},
			'defender': {
				'owner': defender.getOwner(),
				'type': _u(gc.getUnitInfo(defender.getUnitType()).getType()),
				'hp': defender.currHitPoints(),
				'base_str': defender.baseCombatStr(),
				'curr_str': round(defender.currCombatStrFloat(p, u), 2),
			},
			'plot_defense_pct': p.defenseModifier(defender.getTeam(), False, False),
			'help': odds_text,
		}

	if kind == 'path':
		if me < 0:
			raise ValueError('no active game')
		uid = int(params['unit_id'])
		dx, dy = int(params['dest_x']), int(params['dest_y'])
		res = oc4host.mcp_generate_path(me, uid, dx, dy)
		if res is None:
			return {'reachable': False, 'unit_id': uid, 'dest': [dx, dy]}
		turns, plots = res
		return {'reachable': True, 'unit_id': uid, 'dest': [dx, dy], 'turns': turns, 'steps': len(plots), 'plots': plots[:40]}

	if kind == 'pedia':
		q = _u(params.get('query', '')).strip().lower()
		cat = params.get('category')
		if not q:
			raise ValueError('query required')
		tm = _textmgr()
		matches = []
		tables = [
			('tech', gc.getNumTechInfos(), gc.getTechInfo, lambda i: tm.getTechHelp(i, True, False, False, False, -1)),
			('unit', gc.getNumUnitInfos(), gc.getUnitInfo, lambda i: tm.getUnitHelp(i, True, False, False, None)),
			('building', gc.getNumBuildingInfos(), gc.getBuildingInfo, lambda i: tm.getBuildingHelp(i, True, False, False, None)),
			('civic', gc.getNumCivicInfos(), gc.getCivicInfo, lambda i: tm.parseCivicInfo(i, True, False, False) if hasattr(tm, 'parseCivicInfo') else u''),
			('promotion', gc.getNumPromotionInfos(), gc.getPromotionInfo, lambda i: tm.getPromotionHelp(i, True)),
			('improvement', gc.getNumImprovementInfos(), gc.getImprovementInfo, lambda i: tm.getImprovementHelp(i, True)),
			('resource', gc.getNumBonusInfos(), gc.getBonusInfo, lambda i: tm.getBonusHelp(i, True)),
			('leader', gc.getNumLeaderHeadInfos(), gc.getLeaderHeadInfo, lambda i: u''),
		]
		for tname, count, getter, helper in tables:
			if cat and cat != tname:
				continue
			for i in range(count):
				info = getter(i)
				if not info:
					continue
				tkey = _u(info.getType())
				desc = _clean_text(info.getDescription())
				if q == tkey.lower() or q == desc.lower() or q in tkey.lower() or q in desc.lower():
					exact = (q == tkey.lower() or q == desc.lower())
					help_txt = u''
					try:
						help_txt = _clean_text(helper(i))
					except Exception:
						pass
					matches.append((0 if exact else 1, {
						'category': tname,
						'type': tkey,
						'name': desc,
						'help': help_txt[:900],
					}))
		matches.sort(key=lambda e: e[0])
		return {'query': q, 'results': [m[1] for m in matches[:6]]}

	raise ValueError('unknown simulate kind: %s' % kind)


# ---------------------------------------------------------------- Order Execution (Copilot)

def _resolve_order_info(gc, key, prefix):
	k = _type_name(key, prefix)
	idx = gc.getInfoTypeForString(k)
	if idx < 0:
		raise ValueError('unknown %s: %s' % (prefix, key))
	return idx, k


def _rpc_execute_orders(params, host_ctx):
	gc = _gc()
	game = _game()
	me = _active_player_id()
	if me < 0:
		raise ValueError('no active game')
	player = gc.getPlayer(me)
	if not player.isTurnActive() and not _active_diplomacy():
		return {'ok': False, 'error': 'not_human_turn', 'state_version': host_ctx.get('state_version')}

	expected = params.get('expected_state_version')
	actual = host_ctx.get('state_version')
	if expected and actual and expected != actual:
		return {'ok': False, 'error': 'STATE_VERSION_MISMATCH', 'expected': expected, 'actual': actual}

	dry_run = bool(params.get('dry_run', False))
	orders = params.get('orders') or []
	if not isinstance(orders, list):
		raise ValueError('orders must be a list')

	mc = _cpe.CyMessageControl()
	results = []
	mutated = False

	for idx, o in enumerate(orders):
		kind = o.get('kind')
		res = {'index': idx, 'kind': kind, 'valid': True, 'executed': False}
		try:
			if kind == 'set_research':
				tid, tkey = _resolve_order_info(gc, o['tech'], 'TECH_')
				shift = bool(o.get('queue', False))
				if not player.canResearch(tid, False) and not shift:
					raise ValueError('cannot research %s right now' % tkey)
				if not dry_run:
					mc.sendResearch(tid, shift)
					res['executed'] = True
					mutated = True
				res['tech'] = tkey

			elif kind == 'city_order':
				cid = int(o['city_id'])
				city = player.getCity(cid)
				if not city or city.isNone():
					raise ValueError('city %d not found' % cid)
				action = o.get('action', 'push')
				if action == 'pop':
					pos = int(o.get('position', 0))
					if not dry_run:
						mc.sendPopOrder(cid, pos)
						res['executed'] = True
						mutated = True
				else:
					item_kind = o.get('item_kind', 'unit')
					if item_kind == 'unit':
						iid, ikey = _resolve_order_info(gc, o['item'], 'UNIT_')
						otype = int(_cpe.OrderTypes.ORDER_TRAIN)
						if not city.canTrain(iid, False, False):
							raise ValueError('city cannot train %s' % ikey)
					elif item_kind == 'building':
						iid, ikey = _resolve_order_info(gc, o['item'], 'BUILDING_')
						otype = int(_cpe.OrderTypes.ORDER_CONSTRUCT)
						if not city.canConstruct(iid, False, False, False):
							raise ValueError('city cannot construct %s' % ikey)
					elif item_kind == 'project':
						iid, ikey = _resolve_order_info(gc, o['item'], 'PROJECT_')
						otype = int(_cpe.OrderTypes.ORDER_CREATE)
					elif item_kind == 'process':
						iid, ikey = _resolve_order_info(gc, o['item'], 'PROCESS_')
						otype = int(_cpe.OrderTypes.ORDER_MAINTAIN)
					else:
						raise ValueError('unknown item_kind: %s' % item_kind)
					alt = bool(o.get('repeat', False))
					shift = bool(o.get('append', False))
					ctrl = bool(o.get('front', False))
					if not dry_run:
						mc.sendPushOrder(cid, otype, iid, alt, shift, ctrl)
						res['executed'] = True
						mutated = True
					res['item'] = ikey

			elif kind == 'city_task':
				cid = int(o['city_id'])
				city = player.getCity(cid)
				if not city or city.isNone():
					raise ValueError('city %d not found' % cid)
				task_key = _type_name(o['task'], 'TASK_')
				task_id = getattr(_cpe.TaskTypes, task_key, None)
				if task_id is None:
					raise ValueError('unknown task: %s' % task_key)
				d1 = int(o.get('data1', -1))
				d2 = int(o.get('data2', -1))
				if task_key == 'TASK_HURRY' and isinstance(o.get('hurry'), basestring):
					d1, _ = _resolve_order_info(gc, o['hurry'], 'HURRY_')
				if task_key == 'TASK_CHANGE_SPECIALIST' and isinstance(o.get('specialist'), basestring):
					d1, _ = _resolve_order_info(gc, o['specialist'], 'SPECIALIST_')
				if not dry_run:
					mc.sendDoTask(cid, int(task_id), d1, d2, bool(o.get('option', False)), bool(o.get('alt', False)), bool(o.get('shift', False)), bool(o.get('ctrl', False)))
					res['executed'] = True
					mutated = True

			elif kind == 'unit_mission':
				uid = int(o['unit_id'])
				u = player.getUnit(uid)
				if not u or u.isNone():
					raise ValueError('unit %d not found' % uid)
				mkey = _type_name(o['mission'], 'MISSION_')
				mid = gc.getInfoTypeForString(mkey)
				if mid < 0:
					mid = int(getattr(_cpe.MissionTypes, mkey, -1))
				if mid < 0:
					raise ValueError('unknown mission: %s' % mkey)
				d1 = int(o.get('x', o.get('data1', u.getX())))
				d2 = int(o.get('y', o.get('data2', u.getY())))
				if mkey == 'MISSION_BUILD' and o.get('build'):
					d1, _ = _resolve_order_info(gc, o['build'], 'BUILD_')
					d2 = -1
				flags = int(o.get('flags', 0))
				append = bool(o.get('append', False))
				if not dry_run:
					ok = oc4host.mcp_push_mission(me, uid, mid, d1, d2, flags, append)
					if not ok:
						raise ValueError('mission %s failed for unit %d' % (mkey, uid))
					res['executed'] = True
					mutated = True

			elif kind == 'unit_action':
				uid = int(o['unit_id'])
				u = player.getUnit(uid)
				if not u or u.isNone():
					raise ValueError('unit %d not found' % uid)
				aid = int(o['action_id'])
				if not dry_run:
					oc4host.ui_select_unit(me, uid, True, False)
					ok = oc4host.mcp_handle_action(aid, bool(o.get('shift', False)), bool(o.get('ctrl', False)), bool(o.get('alt', False)))
					if not ok:
						raise ValueError('action %d cannot be handled for unit %d' % (aid, uid))
					res['executed'] = True
					mutated = True

			elif kind == 'unit_promote':
				uid = int(o['unit_id'])
				u = player.getUnit(uid)
				if not u or u.isNone():
					raise ValueError('unit %d not found' % uid)
				pid, pkey = _resolve_order_info(gc, o['promotion'], 'PROMOTION_')
				if not u.canPromote(pid, -1):
					raise ValueError('unit %d cannot take %s' % (uid, pkey))
				if not dry_run:
					u.promote(pid, -1)
					res['executed'] = True
					mutated = True
				res['promotion'] = pkey

			elif kind == 'set_sliders':
				# Change commerce percentages using Civ4's changeCommercePercent (via CyPlayer)
				for cname, cid in (('research', 1), ('culture', 2), ('espionage', 3)):
					if cname in o and o[cname] is not None:
						target_pct = int(o[cname])
						if target_pct < 0 or target_pct > 100 or target_pct % 10 != 0:
							raise ValueError('%s slider must be 0..100 in steps of 10' % cname)
						cur_pct = player.getCommercePercent(cid)
						delta = target_pct - cur_pct
						if delta != 0 and not dry_run:
							player.changeCommercePercent(_cpe.CommerceTypes(cid), delta)
							res['executed'] = True
							mutated = True

			elif kind == 'change_civics':
				civics_in = o.get('civics') or []
				new_civics = [player.getCivics(i) for i in range(gc.getNumCivicOptionInfos())]
				for ckey in civics_in:
					cid, full_key = _resolve_order_info(gc, ckey, 'CIVIC_')
					if not player.canDoCivics(cid):
						raise ValueError('cannot adopt %s' % full_key)
					cat = gc.getCivicInfo(cid).getCivicOptionType()
					new_civics[cat] = cid
				if not dry_run:
					mc.sendUpdateCivics(new_civics)
					res['executed'] = True
					mutated = True

			elif kind == 'convert_religion':
				if o.get('religion') in (None, '', 'NONE', 'NO_RELIGION'):
					rid = -1
				else:
					rid, rkey = _resolve_order_info(gc, o['religion'], 'RELIGION_')
					if not player.canConvert(rid):
						raise ValueError('cannot convert to %s' % rkey)
				if not dry_run:
					mc.sendConvert(rid)
					res['executed'] = True
					mutated = True

			elif kind == 'answer_popup':
				if not _active_popup():
					raise ValueError('no popup active')
				if not dry_run:
					if o.get('dismiss'):
						oc4host.mcp_popup_dismiss()
					else:
						oc4host.mcp_popup_answer(
							int(o.get('item', -1)),
							[int(x) for x in (o.get('radio_items') or [])],
							[int(x) for x in (o.get('checked_items') or [])],
							[(int(k), _u(v)) for k, v in (o.get('edits') or {}).items()],
						)
					res['executed'] = True
					mutated = True

			elif kind == 'diplomacy_action':
				if oc4host.diplo_who() < 0:
					raise ValueError('no active diplomacy screen')
				dact = o.get('action')
				if not dry_run:
					if dact == 'close':
						oc4host.diplo_close()
					elif dact == 'offer':
						res['accepted'] = bool(oc4host.diplo_offer())
					elif dact == 'counter':
						res['proposed'] = bool(oc4host.diplo_counter())
					elif dact == 'implement':
						oc4host.diplo_implement()
					elif dact == 'declare_war':
						oc4host.diplo_declare_war()
					elif dact == 'toggle':
						oc4host.diplo_toggle(bool(o.get('theirs', False)), bool(o.get('from_offer', False)), int(o['type']), int(o['data']), int(o.get('amount', 0)))
					elif dact == 'comment':
						idx_c = int(o['index'])
						comments = oc4host.diplo_user()
						if idx_c < 0 or idx_c >= len(comments):
							raise ValueError('comment index out of range')
						cid_c, d1_c, d2_c, _ = comments[idx_c]
						import CvDiplomacyInterface
						CvDiplomacyInterface.handleUserResponse((cid_c, d1_c, d2_c))
					else:
						raise ValueError('unknown diplomacy action: %s' % dact)
					res['executed'] = True
					mutated = True

			elif kind == 'end_turn':
				if not dry_run:
					mc.sendTurnComplete()
					res['executed'] = True
					mutated = True

			else:
				raise ValueError('unknown order kind: %s' % kind)
		except Exception as e:
			res['valid'] = False
			res['error'] = _u(str(e))
		results.append(res)

	if mutated:
		oc4host.mcp_bump_version()

	return {
		'ok': all(r['valid'] for r in results),
		'dry_run': dry_run,
		'mutated': mutated,
		'state_version': oc4host.mcp_state_version(),
		'results': results,
	}


# ---------------------------------------------------------------- UI & Session RPCs

def _rpc_annotate_map(params, host_ctx):
	action = params.get('action', 'add_sign')
	if params.get('clear_previous'):
		oc4host.mcp_clear_advisor()
	if action == 'clear':
		oc4host.mcp_clear_advisor()
	elif action == 'add_sign':
		x, y = int(params['x']), int(params['y'])
		label = _u(params.get('label', u'Advisor'))
		oc4host.engine_sign(x, y, -42, label)
		if params.get('highlight'):
			color = params.get('color') or [0.2, 0.9, 1.0, 0.85]
			r, g, b = float(color[0]), float(color[1]), float(color[2])
			a = float(color[3]) if len(color) > 3 else 0.85
			oc4host.engine_mark(x, y, r, g, b, a, 9001, bool(params.get('border', False)))
		if params.get('focus'):
			oc4host.mcp_focus_camera(x, y)
	elif action == 'highlight':
		x, y = int(params['x']), int(params['y'])
		color = params.get('color') or [0.2, 0.9, 1.0, 0.85]
		r, g, b = float(color[0]), float(color[1]), float(color[2])
		a = float(color[3]) if len(color) > 3 else 0.85
		border = bool(params.get('border', False))
		oc4host.engine_mark(x, y, r, g, b, a, 9001, border)
		if params.get('focus'):
			oc4host.mcp_focus_camera(x, y)
	else:
		raise ValueError('unknown annotate_map action: %s' % action)

	toast = params.get('toast')
	if toast:
		me = _active_player_id()
		if me >= 0:
			# MESSAGE_TYPE_DISPLAY_ONLY (=2) shows a HUD toast without polluting turn log
			oc4host.ui_add_message(me, True, 6, _u(toast), None, 2, None, -1, -1, -1, False, False)
	return {'ok': True, 'action': action}


def _rpc_focus_camera(params, host_ctx):
	x, y = params.get('x'), params.get('y')
	if x is None or y is None:
		ek = params.get('entity_kind')
		eid = params.get('entity_id')
		me = _active_player_id()
		if me >= 0 and ek and eid is not None:
			p = _gc().getPlayer(me)
			if ek == 'city':
				c = p.getCity(int(eid))
				if c and not c.isNone():
					x, y = c.getX(), c.getY()
			elif ek == 'unit':
				u = p.getUnit(int(eid))
				if u and not u.isNone():
					x, y = u.getX(), u.getY()
	if x is None or y is None:
		raise ValueError('provide x/y or valid entity_kind + entity_id')
	oc4host.mcp_focus_camera(int(x), int(y))
	return {'ok': True, 'x': int(x), 'y': int(y)}


# ---------------------------------------------------------------- Main JSON-RPC dispatcher

def handle_rpc(raw_line, host_ctx):
	req_id = None
	try:
		req = json.loads(_u(raw_line))
		req_id = req.get('id')
		method = req.get('method', '')
		params = req.get('params') or {}

		if method == 'catalog.dump':
			res = build_catalog(
				host_ctx.get('maps'),
				host_ctx.get('mod', ''),
				host_ctx.get('save_folders'),
				host_ctx.get('other_mods'),
				include_rules=bool(params.get('include_rules', True)),
				map_script_filter=params.get('map_script'),
			)
		elif method == 'game.turn_brief':
			res = _rpc_turn_brief(params, host_ctx)
		elif method == 'game.empire':
			res = _rpc_empire(params, host_ctx)
		elif method == 'game.research':
			res = _rpc_research(params, host_ctx)
		elif method == 'game.diplomacy':
			res = _rpc_diplomacy(params, host_ctx)
		elif method == 'game.map':
			res = _rpc_map(params, host_ctx)
		elif method == 'game.simulate':
			res = _rpc_simulate(params, host_ctx)
		elif method == 'game.execute_orders':
			res = _rpc_execute_orders(params, host_ctx)
		elif method == 'ui.annotate_map':
			res = _rpc_annotate_map(params, host_ctx)
		elif method == 'ui.focus_camera':
			res = _rpc_focus_camera(params, host_ctx)
		elif method == 'popup.get':
			res = {'popup': _active_popup(), 'state_version': host_ctx.get('state_version')}
		elif method == 'diplomacy.active':
			res = {'diplomacy': _active_diplomacy(), 'state_version': host_ctx.get('state_version')}
		elif method == 'session.save':
			path = oc4host.mcp_save_game(str(_u(params.get('path', '')).encode('utf-8')))
			res = {'ok': True, 'path': _u(path)}
		elif method == 'session.load':
			oc4host.mcp_request_load(str(_u(params['path']).encode('utf-8')))
			res = {'ok': True, 'relaunching': True}
		elif method == 'session.validate_new_game':
			cfg_json = json.dumps(params.get('config') or {})
			err = oc4host.mcp_check_new_game(cfg_json)
			res = {'valid': not bool(err), 'errors': [_u(err)] if err else []}
		elif method == 'session.start_new_game':
			cfg_json = json.dumps(params.get('config') or {})
			headless = bool(params.get('headless', False))
			oc4host.mcp_request_new_game(cfg_json, headless)
			res = {'ok': True, 'relaunching': True}
		elif method == 'session.quit':
			oc4host.mcp_request_quit()
			res = {'ok': True}
		else:
			return _to_utf8_json({'id': req_id, 'error': {'code': 'UNKNOWN_METHOD', 'message': 'unknown method: %s' % method}})

		return _to_utf8_json({'id': req_id, 'result': res})
	except Exception as e:
		return _to_utf8_json({
			'id': req_id,
			'error': {
				'code': 'RPC_ERROR',
				'message': _u(str(e)),
				'trace': _u(traceback.format_exc()[-600:]),
			},
		})
