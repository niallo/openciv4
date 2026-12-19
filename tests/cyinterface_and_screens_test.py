# Clean-room regression tests for w4-cyinterface-and-screen-stubs:
# 1) CyInterface.shouldDisplayEndTurnButton wired to oc4host.ui_should_display_end_turn_button
# 2) CyInterface.countEntities(iUnitType) returning unit type counts in active selection list
# 3) CyInterface.isScoresVisible / isScoresMinimized / toggleScoresMinimized / toggleScoresVisible
# 4) CyInterface.setBusy delegation to oc4host.ui_set_busy
# 5) CyGInterfaceScreen.enableSelect (prevent row selection/highlight when disabled)
# 6) CyGInterfaceScreen.showWindowBackground & setRenderInterfaceOnly (dim backdrop & modal blocking)
# 7) oc4options: Civ4Bloom checkbox + profile persistence + 4x MSAA dropdown exposure

import os
import sys
import tempfile
import types

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'apps', 'oc4core', 'python'))


class _EnumStub(object):
	def __init__(self, **kw):
		self.values = {}
		for k, v in kw.items():
			setattr(self, k, v)
			self.values[v] = k


def _install_stubs(profile_path):
	cpe = types.ModuleType('CvPythonExtensions')
	cpe.PanelStyles = _EnumStub(
		PANEL_STYLE_STANDARD=0,
		PANEL_STYLE_EMPTY=1,
		PANEL_STYLE_MAIN_BLACK50=2,
	)
	cpe.TableStyles = _EnumStub(TABLE_STYLE_STANDARD=0, TABLE_STYLE_EMPTY=1)
	cpe.ButtonStyles = _EnumStub(BUTTON_STYLE_STANDARD=0)
	cpe.WidgetTypes = _EnumStub(
		WIDGET_GENERAL=0,
		WIDGET_HELP_SELECTED=55,
	)
	cpe.FontTypes = _EnumStub(GAME_FONT=1, SMALL_FONT=2)
	cpe.FontSymbols = _EnumStub()
	cpe.TabGroupTypes = _EnumStub(
		TABGROUP_GAME=0,
		TABGROUP_GRAPHICS=1,
		TABGROUP_AUDIO=2,
		TABGROUP_CLOCK=3,
	)
	cpe.CyUserProfile = type('CyUserProfile', (object,), {})

	class _UnitStub(object):
		def __init__(self, utype):
			self._utype = utype
		def isNone(self): return False
		def getUnitType(self): return self._utype

	class _PlayerStub(object):
		def __init__(self, units):
			self._units = units
		def getUnit(self, uid):
			return self._units.get(uid)

	selection_units = {
		10: _UnitStub(1),
		11: _UnitStub(1),
		12: _UnitStub(2),
		13: _UnitStub(1),
	}
	players = {0: _PlayerStub(selection_units)}

	class _GC(object):
		def getPlayer(self, owner): return players.get(owner)
		def getNumGraphicOptions(self): return 0

	cpe.CyGlobalContext = _GC
	cpe.NiColorA = lambda r, g, b, a: (r, g, b, a)
	sys.modules['CvPythonExtensions'] = cpe

	state = {
		'end_turn_button': True,
		'scores_visible': True,
		'scores_minimized': False,
		'busy': False,
		'selection': [(0, 10), (0, 11), (0, 12), (0, 13)],
		'bloom_calls': [],
		'aa_calls': [],
		'graphic_options': {},
		'ui_scale': 0,
		'wasd_pan': False,
		'auto_end_turn': False,
		'edge_scroll': True,
		'keep_attacker': False,
	}

	host = types.ModuleType('oc4host')
	host.screen_size = lambda: (1280, 800)
	host.ui_changed = lambda: None
	host.screen_closed = lambda sid: None
	host.screen_opened = lambda sid: None
	host.measure_text = lambda text, font: (len(text) * 8, 16)
	host.ui_should_display_end_turn_button = lambda: state['end_turn_button']
	host.ui_selection_length = lambda: len(state['selection'])
	host.ui_selection_unit = lambda idx: state['selection'][idx] if 0 <= idx < len(state['selection']) else (-1, -1)
	host.ui_count_entities = lambda utype: sum(
		1 for owner, uid in state['selection']
		if players[owner].getUnit(uid).getUnitType() == utype
	)
	host.ui_scores_visible = lambda: state['scores_visible']
	host.ui_scores_minimized = lambda: state['scores_minimized']
	def _toggle_vis():
		state['scores_visible'] = not state['scores_visible']
	def _toggle_min():
		state['scores_minimized'] = not state['scores_minimized']
	host.ui_toggle_scores_visible = _toggle_vis
	host.ui_toggle_scores_minimized = _toggle_min
	def _set_busy(b):
		state['busy'] = bool(b)
	host.ui_set_busy = _set_busy
	host.ui_is_busy = lambda: state['busy']
	host.profile_path = lambda: profile_path
	host.reset_graphic_options = lambda: state['graphic_options'].clear()
	host.set_graphic_option = lambda i, on: state['graphic_options'].__setitem__(i, on)
	host.set_ui_scale = lambda s: state.__setitem__('ui_scale', s)
	host.set_wasd_pan = lambda v: state.__setitem__('wasd_pan', v)
	host.set_auto_end_turn = lambda v: state.__setitem__('auto_end_turn', v)
	host.set_edge_scroll = lambda v: state.__setitem__('edge_scroll', v)
	host.set_keep_attacker = lambda v: state.__setitem__('keep_attacker', v)
	host.set_bloom = lambda on: state['bloom_calls'].append(bool(on))
	host.set_anti_aliasing = lambda samples: state['aa_calls'].append(int(samples))
	host.set_volumes = lambda g: None
	sys.modules['oc4host'] = host

	csi = types.ModuleType('CvScreensInterface')
	csi.onClose = lambda args: None
	sys.modules['CvScreensInterface'] = csi
	return cpe, host, state


def test_cyinterface_bindings(oc4screens, host, state):
	iface = oc4screens.CyInterface()

	# 1) shouldDisplayEndTurnButton
	state['end_turn_button'] = True
	assert iface.shouldDisplayEndTurnButton() is True
	state['end_turn_button'] = False
	assert iface.shouldDisplayEndTurnButton() is False

	# 2) countEntities via oc4host.ui_count_entities
	assert iface.countEntities(1) == 3
	assert iface.countEntities(2) == 1
	assert iface.countEntities(99) == 0

	# Also verify pure-Python selection-list fallback when ui_count_entities is absent
	saved_fn = host.ui_count_entities
	delattr(host, 'ui_count_entities')
	try:
		assert iface.countEntities(1) == 3
		assert iface.countEntities(2) == 1
		assert iface.countEntities(99) == 0
	finally:
		host.ui_count_entities = saved_fn

	# 3) isScoresVisible / isScoresMinimized / toggleScoresVisible / toggleScoresMinimized
	assert iface.isScoresVisible() is True
	assert iface.isScoresMinimized() is False
	iface.toggleScoresMinimized()
	assert iface.isScoresMinimized() is True
	iface.toggleScoresVisible()
	assert iface.isScoresVisible() is False
	iface.toggleScoresMinimized()
	iface.toggleScoresVisible()
	assert iface.isScoresVisible() is True
	assert iface.isScoresMinimized() is False

	# 4) setBusy
	assert state['busy'] is False
	iface.setBusy(True)
	assert state['busy'] is True
	iface.setBusy(False)
	assert state['busy'] is False


def test_enable_select(oc4screens, cpe):
	s = oc4screens.CyGInterfaceScreen('EnableSelectTest', 201)
	s.setDimensions(0, 0, 1024, 768)
	s.showScreen(0, False)

	# Table with enableSelect(False)
	s.addTableControlGFC('T', 1, 10, 10, 200, 100, False, False, 24, 24, cpe.TableStyles.TABLE_STYLE_STANDARD)
	s.setTableColumnHeader('T', 0, u'Col', 200)
	s.appendTableRow('T')
	s.setTableText('T', 0, 0, u'Row0', '', cpe.WidgetTypes.WIDGET_GENERAL, -1, -1, 0)
	s.appendTableRow('T')
	s.setTableText('T', 0, 1, u'Row1', '', cpe.WidgetTypes.WIDGET_GENERAL, -1, -1, 0)

	# Selectable by default
	assert oc4screens.rowClicked(201, 'T', (0 << 8) | 0, False, False) == (0, 0)
	cells = [it for it in oc4screens.display() if it[0][1] == 'T' and it[1] == 'cell']
	assert [c[13] for c in cells] == [True, False]

	# Disabling selection clears existing highlight and blocks new clicks/selectRow
	s.enableSelect('T', False)
	cells = [it for it in oc4screens.display() if it[0][1] == 'T' and it[1] == 'cell']
	assert [c[13] for c in cells] == [False, False]
	assert oc4screens.rowClicked(201, 'T', (1 << 8) | 0, False, False) is None
	s.selectRow('T', 1, True)
	cells = [it for it in oc4screens.display() if it[0][1] == 'T' and it[1] == 'cell']
	assert [c[13] for c in cells] == [False, False]

	# Re-enabling selection allows row clicks again
	s.enableSelect('T', True)
	assert oc4screens.rowClicked(201, 'T', (1 << 8) | 0, False, False) == (1, 0)
	cells = [it for it in oc4screens.display() if it[0][1] == 'T' and it[1] == 'cell']
	assert [c[13] for c in cells] == [False, True]

	# Listbox with enableSelect(False)
	s.addListBoxGFC('L', u'', 250, 10, 200, 100, cpe.TableStyles.TABLE_STYLE_STANDARD)
	s.appendListBoxString('L', u'Item0', cpe.WidgetTypes.WIDGET_GENERAL, -1, -1, 0)
	s.appendListBoxString('L', u'Item1', cpe.WidgetTypes.WIDGET_GENERAL, -1, -1, 0)
	assert oc4screens.rowClicked(201, 'L', 0, False, False) == (0, 0)
	s.enableSelect('L', False)
	assert oc4screens.rowClicked(201, 'L', 1, False, False) is None
	lcells = [it for it in oc4screens.display() if it[0][1] == 'L' and it[1] == 'cell']
	assert [c[13] for c in lcells] == [False, False]

	s.hideScreen()


def test_window_background_and_render_interface_only(oc4screens, cpe):
	oc4screens.setResolution(1280, 800)
	s = oc4screens.CyGInterfaceScreen('AdvisorScreen', 202)
	s.setDimensions(128, 16, 1024, 768)
	s.addPanel('Body', u'', u'', False, False, 0, 0, 1024, 768, cpe.PanelStyles.PANEL_STYLE_STANDARD)
	s.showScreen(0, False)

	# Initially neither windowBackground nor renderInterfaceOnly is set -> no __backdrop
	assert s.getRenderInterfaceOnly() is False
	assert oc4screens.renderInterfaceOnly() is False
	items0 = [it for it in oc4screens.display() if it[0][0] == 202]
	assert not any(it[0][1] == '__backdrop' for it in items0)

	# showWindowBackground(True) emits full-screen backdrop before screen widgets
	s.showWindowBackground(True)
	items1 = [it for it in oc4screens.display() if it[0][0] == 202]
	assert items1[0][0][1] == '__backdrop'
	assert items1[0][1] == 'panel'
	assert (items1[0][2], items1[0][3], items1[0][4], items1[0][5]) == (0, 0, 1280, 800)
	assert items1[0][16][3] == 0.55

	# setRenderInterfaceOnly(True) deepens dim and flags renderInterfaceOnly() / modalUp()
	s.setRenderInterfaceOnly(True)
	assert s.getRenderInterfaceOnly() is True
	assert oc4screens.renderInterfaceOnly() is True
	assert oc4screens.modalUp() is True
	items2 = [it for it in oc4screens.display() if it[0][0] == 202]
	assert items2[0][0][1] == '__backdrop'
	assert items2[0][16][3] == 0.75

	# Hiding clears renderInterfaceOnly / windowBackground
	s.hideScreen()
	assert oc4screens.renderInterfaceOnly() is False
	assert s.getRenderInterfaceOnly() is False


def test_options_bloom_and_msaa(oc4options, cpe, state, profile_path):
	prof = cpe.CyUserProfile()

	# 4x MSAA dropdown exposure: indices 0, 1, 2 -> "0", "2", "4"
	assert prof.getAntiAliasingMaxMultiSamples() == 2
	assert oc4options.antiAliasingSamples(0) == 1
	assert oc4options.antiAliasingSamples(1) == 2
	assert oc4options.antiAliasingSamples(2) == 4
	assert oc4options.antiAliasingSamples(99) == 4

	prof.setAntiAliasing(2)
	assert prof.getAntiAliasing() == 2
	assert state['aa_calls'][-1] == 4

	# Clamping out-of-range AA index
	prof.setAntiAliasing(10)
	assert prof.getAntiAliasing() == 2
	prof.setAntiAliasing(-3)
	assert prof.getAntiAliasing() == 0
	assert state['aa_calls'][-1] == 1
	prof.setAntiAliasing(2)

	# Civ4Bloom option injected into Graphics tab GfxPanelVBox
	tab = cpe.CyGTabCtrl('Options', False, False)
	tab.attachTabItem('GraphicsForm', u'Graphics')
	tab.attachVBox('GraphicsForm', 'GraphicsVBox')
	tab.attachVBox('GraphicsVBox', 'GfxPanelVBox')
	tab.attachHSeparator('GraphicsVBox', 'GraphicsExitSeparator')
	assert oc4options.BLOOM_CHECKBOX in tab._byName

	# Toggle Civ4Bloom and verify persistence to profile.ini
	assert oc4options.getBloom() is False
	oc4options.handleBloomClicked((True,))
	assert oc4options.getBloom() is True
	assert state['bloom_calls'][-1] is True

	# Reload from disk and confirm both bloom=1 and antiAliasing=2 persisted
	oc4options._profile['bloom'] = False
	oc4options._profile['antiAliasing'] = 0
	prof.readFromFile('')
	assert oc4options.getBloom() is True
	assert prof.getAntiAliasing() == 2

	# Reset graphics options resets bloom and antiAliasing
	prof.resetOptions(cpe.TabGroupTypes.TABGROUP_GRAPHICS)
	assert oc4options.getBloom() is False
	assert prof.getAntiAliasing() == 0


def main():
	fd, profile_path = tempfile.mkstemp(prefix='oc4_profile_', suffix='.ini')
	os.close(fd)
	try:
		cpe, host, state = _install_stubs(profile_path)
		import oc4screens
		import oc4options
		test_cyinterface_bindings(oc4screens, host, state)
		test_enable_select(oc4screens, cpe)
		test_window_background_and_render_interface_only(oc4screens, cpe)
		test_options_bloom_and_msaa(oc4options, cpe, state, profile_path)
		print('cyinterface_and_screens_test.py: all passed')
	finally:
		if os.path.exists(profile_path):
			os.remove(profile_path)


if __name__ == '__main__':
	main()
