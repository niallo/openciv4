# Clean-room regression tests for city screen UI fixes in oc4screens.py:
# 1) Cancel queued build: moveToFront/moveToBack z-order vs negative-z widgets & widget recreation
# 2) Worked tiles: Panel_City_Top_Style / PANEL_STYLE_CITY_TOP height clamping unblocks BFC center
# 3) Turn-advance focus: CyInterface().isFocused() / isFocusedWidget() delegation to oc4host
# 4) MultiList: selectMultiList, enableMultiListPulse, clearMultiList, upper 16-bit listId packing
# 5) Slider: addSlider preserves widget type and data1/data2

import os
import sys
import types

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'apps', 'oc4core', 'python'))


class _EnumStub(object):
	def __init__(self, **kw):
		self.values = {}
		for k, v in kw.items():
			setattr(self, k, v)
			self.values[v] = k


def _install_stubs():
	cpe = types.ModuleType('CvPythonExtensions')
	cpe.PanelStyles = _EnumStub(
		PANEL_STYLE_STANDARD=0,
		PANEL_STYLE_CITY_TOP=12,
		PANEL_STYLE_EMPTY=1,
	)
	cpe.TableStyles = _EnumStub(TABLE_STYLE_STANDARD=0, TABLE_STYLE_EMPTY=1)
	cpe.ButtonStyles = _EnumStub(BUTTON_STYLE_STANDARD=0)
	cpe.WidgetTypes = _EnumStub(
		WIDGET_GENERAL=0,
		WIDGET_HELP_SELECTED=55,
	)
	cpe.FontTypes = _EnumStub(GAME_FONT=1, SMALL_FONT=2)
	cpe.FontSymbols = _EnumStub()
	cpe.CyUserProfile = type('CyUserProfile', (object,), {})
	class _UnitInfo(object):
		def getButton(self): return 'art/unit.dds'
	class _GC(object):
		def getUnitInfo(self, i): return _UnitInfo()
	cpe.CyGlobalContext = _GC
	cpe.NiColorA = lambda r, g, b, a: (r, g, b, a)
	sys.modules['CvPythonExtensions'] = cpe

	state = {'focused': False, 'focused_widget': False}
	host = types.ModuleType('oc4host')
	host.screen_size = lambda: (1024, 768)
	host.ui_text_width = lambda text, font=1: len(text) * 8
	host.ui_text_measured = lambda: True
	host.ui_focused = lambda: state['focused']
	host.ui_focused_widget = lambda: state['focused_widget']
	host.ui_changed = lambda: None
	host.measure_text = lambda text, font: (len(text) * 8, 16)
	sys.modules['oc4host'] = host
	csi = types.ModuleType('CvScreensInterface')
	csi.onClose = lambda args: None
	sys.modules['CvScreensInterface'] = csi
	return cpe, state


def test_cancel_build_z_order(oc4screens, cpe):
	s = oc4screens.CyGInterfaceScreen('MainInterface', 99)
	s.setDimensions(0, 0, 1024, 768)
	s.showScreen(0, False)

	# Simulate an overlapping model widget and a negative-z overlay widget
	s.addPanel('NegativeZOverlay', u'', u'', False, False, 10, 629, 183, 128, cpe.PanelStyles.PANEL_STYLE_STANDARD)
	s.moveItem('NegativeZOverlay', 10, 629, -2.0)

	s.addUnitGraphicGFC('InterfaceUnitModel', 0, 175, 630, 123, 132, cpe.WidgetTypes.WIDGET_HELP_SELECTED, 0, -1, 0, 0, 1.0, False)

	# Create SelectedCityText build queue table with 2 queued items
	s.addTableControlGFC('SelectedCityText', 3, 10, 629, 183, 128, False, False, 24, 24, cpe.TableStyles.TABLE_STYLE_STANDARD)
	s.setTableColumnHeader('SelectedCityText', 0, u'', 121)
	s.setTableColumnHeader('SelectedCityText', 1, u'', 54)
	s.setTableColumnHeader('SelectedCityText', 2, u'', 10)
	s.appendTableRow('SelectedCityText')
	s.setTableText('SelectedCityText', 0, 0, u'Warrior', '', cpe.WidgetTypes.WIDGET_HELP_SELECTED, 0, -1, 0)
	s.appendTableRow('SelectedCityText')
	s.setTableText('SelectedCityText', 0, 1, u'Worker', '', cpe.WidgetTypes.WIDGET_HELP_SELECTED, 1, -1, 0)
	s.moveToFront('SelectedCityText')

	items = oc4screens.display()
	names = [it[0][1] for it in items]
	assert 'SelectedCityText' in names, 'SelectedCityText missing from display list'
	last_table_idx = max(i for i, n in enumerate(names) if n == 'SelectedCityText')
	neg_z_idx = names.index('NegativeZOverlay')
	model_idx = names.index('InterfaceUnitModel')
	assert last_table_idx > neg_z_idx, 'moveToFront must place SelectedCityText in front of negative-z widgets'
	assert last_table_idx > model_idx, 'moveToFront must place SelectedCityText in front of InterfaceUnitModel'

	# Verify widget data1 carries the orderIndex for WIDGET_HELP_SELECTED
	cells = [it for it in items if it[0][1] == 'SelectedCityText' and it[1] == 'cell']
	assert len(cells) == 2, 'Expected 2 build queue cells, got %d' % len(cells)
	assert (cells[0][17], cells[0][18], cells[0][19]) == (cpe.WidgetTypes.WIDGET_HELP_SELECTED, 0, -1)
	assert (cells[1][17], cells[1][18], cells[1][19]) == (cpe.WidgetTypes.WIDGET_HELP_SELECTED, 1, -1)

	# Recreating SelectedCityText (as updateCityScreen does) must preserve its front z-level
	s.addTableControlGFC('SelectedCityText', 3, 10, 629, 183, 128, False, False, 24, 24, cpe.TableStyles.TABLE_STYLE_STANDARD)
	s.setTableColumnHeader('SelectedCityText', 0, u'', 121)
	s.appendTableRow('SelectedCityText')
	s.setTableText('SelectedCityText', 0, 0, u'Worker', '', cpe.WidgetTypes.WIDGET_HELP_SELECTED, 0, -1, 0)
	items2 = oc4screens.display()
	names2 = [it[0][1] for it in items2]
	assert names2.index('SelectedCityText') > names2.index('NegativeZOverlay'), 'Recreated table lost moveToFront z-order'

	# moveToBack must place behind positive-z widgets
	s.addPanel('PositiveZBack', u'', u'', False, False, 0, 0, 50, 50, cpe.PanelStyles.PANEL_STYLE_STANDARD)
	s.moveItem('PositiveZBack', 0, 0, 3.0)
	s.moveToBack('SelectedCityText')
	items3 = oc4screens.display()
	names3 = [it[0][1] for it in items3]
	assert names3.index('SelectedCityText') < names3.index('PositiveZBack'), 'moveToBack must place behind positive-z widgets'


def test_city_top_panel_unblocks_bfc(oc4screens, cpe):
	s = oc4screens.CyGInterfaceScreen('CityPanelTest', 100)
	s.setDimensions(0, 0, 1024, 768)
	s.showScreen(0, False)

	# Retail CvMainInterface.py:159-160
	s.addPanel('InterfaceTopLeftBackgroundWidget', u'', u'', True, False, 258, 0, 1024 - 516, 768 - 149, cpe.PanelStyles.PANEL_STYLE_STANDARD)
	s.setStyle('InterfaceTopLeftBackgroundWidget', 'Panel_City_Top_Style')

	# Also verify enum-based PANEL_STYLE_CITY_TOP without explicit setStyle
	s.addPanel('CityTopEnumPanel', u'', u'', True, False, 258, 0, 508, 619, cpe.PanelStyles.PANEL_STYLE_CITY_TOP)

	items = oc4screens.display()
	by_name = dict((it[0][1], it) for it in items)
	top_item = by_name['InterfaceTopLeftBackgroundWidget']
	enum_item = by_name['CityTopEnumPanel']
	assert top_item[3] == 0 and top_item[5] == 144, 'Expected Panel_City_Top_Style y1==144, got %d' % top_item[5]
	assert enum_item[3] == 0 and enum_item[5] == 144, 'Expected PANEL_STYLE_CITY_TOP y1==144, got %d' % enum_item[5]


def test_focus_and_turn_guard_bindings(oc4screens, state):
	iface = oc4screens.CyInterface()
	state['focused'] = False
	state['focused_widget'] = False
	assert iface.isFocused() is False
	assert iface.isFocusedWidget() is False

	state['focused'] = True
	state['focused_widget'] = True
	assert iface.isFocused() is True
	assert iface.isFocusedWidget() is True


def test_multilist_and_slider(oc4screens, cpe):
	s = oc4screens.CyGInterfaceScreen('MultiListTest', 101)
	s.setDimensions(0, 0, 1024, 768)
	s.showScreen(0, False)

	s.addMultiListControlGFC('BuildList', u'', 300, 640, 400, 100, 2, 48, 48, cpe.TableStyles.TABLE_STYLE_STANDARD)
	s.appendMultiListButton('BuildList', 'art/unit0.dds', 0, 10, 1, -1, False)
	s.appendMultiListButton('BuildList', 'art/unit1.dds', 0, 10, 2, -1, False)
	s.appendMultiListButton('BuildList', 'art/bldg0.dds', 1, 11, 3, -1, False)

	s.selectMultiList('BuildList', 1)
	s.enableMultiListPulse('BuildList', True, 0, 1)

	items = [it for it in oc4screens.display() if it[0][1] == 'BuildList']
	assert len(items) == 3, 'Expected 3 multilist buttons'
	parts = [it[0][2] for it in items]
	assert parts == [(0 << 16) | 0, (0 << 16) | 1, (1 << 16) | 0], 'Unexpected multilist part encoding: %r' % (parts,)
	states = [it[13] for it in items]
	assert states == [False, True, True], 'Expected [False, True, True] for select+pulse, got %r' % (states,)

	s.enableMultiListPulse('BuildList', False, 0, 1)
	items2 = [it for it in oc4screens.display() if it[0][1] == 'BuildList']
	assert [it[13] for it in items2] == [False, False, True], 'Disabling pulse did not clear state'

	s.clearMultiList('BuildList')
	items3 = [it for it in oc4screens.display() if it[0][1] == 'BuildList']
	assert len(items3) == 0, 'clearMultiList did not clear items'

	# Slider preserves widget type & data1/data2
	s.addSlider('CitySlider', 10, 10, 120, 20, 50, 0, 100, 42, 7, 9, True)
	sliders = [it for it in oc4screens.display() if it[0][1] == 'CitySlider']
	assert len(sliders) == 1
	assert (sliders[0][17], sliders[0][18], sliders[0][19]) == (42, 7, 9), 'Slider widget metadata not preserved'


def test_military_advisor_redraw_z_order(oc4screens, cpe):
	s = oc4screens.CyGInterfaceScreen('MilitaryAdvisor', 102)
	s.setDimensions(0, 0, 1024, 768)
	s.showScreen(0, False)

	# Initial draw: unique-named panels + fixed-name leader portraits, unit toggle button/label, unit listbox
	s.addPanel('MilPanel0', u'', u'', True, True, 480, 200, 300, 400, cpe.PanelStyles.PANEL_STYLE_STANDARD)
	s.addPanel('MilPanel1', u'', u'', False, True, 20, 80, 600, 80, cpe.PanelStyles.PANEL_STYLE_STANDARD)
	s.addCheckBoxGFC('MilLeader0', 'a.dds', 'h.dds', 30, 90, 64, 64, cpe.WidgetTypes.WIDGET_GENERAL, 2, 0, 0)
	s.setButtonGFC('MilUnitBtn', u'', '', 490, 210, 20, 20, cpe.WidgetTypes.WIDGET_GENERAL, -1, -1, 0)
	s.setLabel('MilUnitLabel', '', u'Show Individual Units', 1, 515, 212, 0.0, 1, cpe.WidgetTypes.WIDGET_GENERAL, -1, -1)
	s.addListBoxGFC('MilUnitList', u'', 490, 235, 280, 350, cpe.TableStyles.TABLE_STYLE_STANDARD)
	s.appendListBoxString('MilUnitList', u'ALL UNITS', cpe.WidgetTypes.WIDGET_GENERAL, 1, 1, 1)

	# Portrait click redraw (CvMilitaryAdvisor.refresh / CvBUGMilitaryAdvisor.UL_refresh):
	# adds new panels with fresh widget names, then recreates the fixed-name controls on top
	s.addPanel('MilPanel2', u'', u'', True, True, 480, 200, 300, 400, cpe.PanelStyles.PANEL_STYLE_STANDARD)
	s.addPanel('MilPanel3', u'', u'', False, True, 20, 80, 600, 80, cpe.PanelStyles.PANEL_STYLE_STANDARD)
	s.addCheckBoxGFC('MilLeader0', 'a.dds', 'h.dds', 30, 90, 64, 64, cpe.WidgetTypes.WIDGET_GENERAL, 2, 0, 0)
	s.setButtonGFC('MilUnitBtn', u'', '', 490, 210, 20, 20, cpe.WidgetTypes.WIDGET_GENERAL, -1, -1, 0)
	s.setLabel('MilUnitLabel', '', u'Show Individual Units', 1, 515, 212, 0.0, 1, cpe.WidgetTypes.WIDGET_GENERAL, -1, -1)
	s.addListBoxGFC('MilUnitList', u'', 490, 235, 280, 350, cpe.TableStyles.TABLE_STYLE_STANDARD)
	s.appendListBoxString('MilUnitList', u'ALL UNITS', cpe.WidgetTypes.WIDGET_GENERAL, 1, 1, 1)

	names = [it[0][1] for it in oc4screens.display() if it[0][0] == 102]
	assert names.index('MilPanel3') < names.index('MilLeader0'), 'Recreated leader portrait buried behind new panel: %r' % (names,)
	assert names.index('MilPanel2') < names.index('MilUnitBtn'), 'Recreated unit toggle button buried behind new panel: %r' % (names,)
	assert names.index('MilPanel2') < names.index('MilUnitLabel'), 'Recreated unit toggle label buried behind new panel: %r' % (names,)
	assert names.index('MilPanel2') < names.index('MilUnitList'), 'Recreated unit listbox buried behind new panel: %r' % (names,)


def main():
	cpe, state = _install_stubs()
	import oc4screens
	test_cancel_build_z_order(oc4screens, cpe)
	test_city_top_panel_unblocks_bfc(oc4screens, cpe)
	test_focus_and_turn_guard_bindings(oc4screens, state)
	test_multilist_and_slider(oc4screens, cpe)
	test_military_advisor_redraw_z_order(oc4screens, cpe)
	print('city_screen_ui_test.py: all passed')


if __name__ == '__main__':
	main()
