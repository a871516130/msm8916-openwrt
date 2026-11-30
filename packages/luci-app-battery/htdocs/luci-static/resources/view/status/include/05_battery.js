'use strict';
'require baseclass';
'require dom';

/*
	Battery panel for the system overview page.

	LuCI dropped the CPU/battery temperature from the status overview, and
	this device's whole value proposition is the pack, so surface the gauge
	here as well as on the dedicated battery page.  The panel is picked up
	automatically: status/index.js lists every file in this directory and
	loads it as view.status.include.<name>, so shipping the script in a
	different package is enough to add the panel.

	The data comes from the same endpoint the battery page polls
	(admin/status/battery/data), so the two views can never disagree.
*/

return baseclass.extend({
	title: _('Battery'),

	load: function() {
		return L.resolveDefault(
			L.request(L.url('admin/status/battery/data')), {}
		);
	},

	render: function(d) {
		// The battery page ships its own bat-ok/bat-warn/bat-crit colour
		// classes via status.css, which the overview page does not load.
		// Map onto the theme's generic label colours instead.
		var tempclass = d.tempclass === 'bat-crit' ? 'error' :
			d.tempclass === 'bat-warn' ? 'warning' : 'success';

		var fields = [
			_('Capacity'),            (d.cappct != null) ? d.cappct + ' %' : null,
			_('Battery temperature'), (d.temp && d.temp != '-') ?
				E('span', { 'class': 'label ' + tempclass }, d.temp) : null,
			_('Power input'),         d.chgtext,
			_('Charge current'),      d.curr,
			_('Pack voltage'),        d.vnow,
			_('Thermal state'),       d.thstate,
			_('Health'),              d.health
		];

		var table = E('table', { 'class': 'table' });

		for (var i = 0; i < fields.length; i += 2) {
			var value = fields[i + 1];

			table.appendChild(E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td left', 'width': '33%' }, [ fields[i] ]),
				E('td', { 'class': 'td left' },
					[(value != null && value !== '') ? value : '?'])
			]));
		}

		return table;
	}
});