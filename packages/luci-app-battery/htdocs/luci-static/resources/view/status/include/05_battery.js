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

	Two things that look obvious are load-bearing here:

	- L.request() does not exist.  The LuCI object exposes the Request class
	  as L.Request, not a request() method, and every panel that calls
	  L.request() takes the whole overview page down with it.
	- a panel whose load() throws synchronously is fatal.  status/index.js
	  calls load() directly, so the TypeError escapes into the page's promise
	  chain and LuCI renders an error instead of the overview.  Guard the
	  request and let render() tolerate missing data rather than guessing.
*/

return baseclass.extend({
	title: _('Battery'),

	load: function() {
		// L.Request is a class instance, not a function: testing the method
		// is the only way to distinguish "present" from "this older LuCI".
		if (!L.Request || typeof L.Request.get !== 'function') {
			return Promise.resolve(null);
		}

		return L.Request.get(L.url('admin/status/battery/data'))
			.then(function(res) {
				return (res && res.json) ? res.json() : null;
			})
			.catch(function() {
				return null;
			});
	},

	render: function(d) {
		d = d || {};

		// No cell connected.  The BMS keeps answering with a stale or empty
		// reading in that state (it reported 79 % with the battery removed), so
		// the panel says so outright instead of listing values that are not
		// measurements.  lbc-chgr/present is what the PMIC sets correctly.
		if (d.absent === '1') {
			return E('table', { 'class': 'table' }, [
				E('tr', { 'class': 'tr' }, [
					E('td', { 'class': 'td left', 'width': '33%' }, [ _('Battery') ]),
					E('td', { 'class': 'td left' },
						[E('span', { 'class': 'label warning' }, _('No battery'))])
				])
			]);
		}

		// The battery page ships its own bat-ok/bat-warn/bat-crit colour
		// classes via status.css, which the overview page does not load.
		// Map onto the theme's generic label colours instead.
		var tempclass = d.tempclass === 'bat-crit' ? 'error' :
			d.tempclass === 'bat-warn' ? 'warning' : 'success';

		// Colour a thermal-zone reading.  Those are millidegrees, unlike the
		// battery's tenths, which is why the thresholds are three orders of
		// magnitude apart.
		var zoneclass = function(milli, warn, crit) {
			if (milli == null) {
				return 'success';
			}
			return (milli >= crit) ? 'error' :
				(milli >= warn) ? 'warning' : 'success';
		};

		var temp_span = function(text, cls) {
			return E('span', { 'class': 'label ' + cls }, text);
		};

		var fields = [
			_('Capacity'),            (d.cappct != null) ? d.cappct + ' %' : null,
			_('Battery temperature'), (d.temp && d.temp != '-') ?
				temp_span(d.temp, tempclass) : null,
			_('SoC temperature'),     (d.soc && d.soc != '-') ?
				temp_span(d.soc, zoneclass(d.socn, 70000, 90000)) : null,
			_('Modem temperature'),   (d.modem && d.modem != '-') ?
				temp_span(d.modem, zoneclass(d.modemn, 75000, 95000)) : null,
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