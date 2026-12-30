'use strict';
'require view';
'require rpc';
'require poll';
'require ui';
'require dom';
'require missingtools.chart as nqchart';

var callStatus = rpc.declare({
	object: 'missingtools',
	method: 'wifi_status',
	expect: { '': {} }
});

var callSeries = rpc.declare({
	object: 'missingtools',
	method: 'wifi_series',
	params: [ 'range' ],
	expect: { '': {} }
});

var callScan = rpc.declare({
	object: 'missingtools',
	method: 'wifi_scan',
	params: [ 'band' ],
	expect: { '': {} }
});

var callScanResult = rpc.declare({
	object: 'missingtools',
	method: 'wifi_scan_result',
	params: [ 'band' ],
	expect: { '': {} }
});

var BANDS = [ '2.4', '5', '6' ];
var RANGES = [ '1h', '24h', '7d', '30d', '1y' ];
var isnum = nqchart.isnum, svgEl = nqchart.svgEl, drawChart = nqchart.drawChart;

var CSS = nqchart.CSS + '\n' + [
	'.lq .lq-band { margin-bottom:1.5em; }',
	'.lq .lq-diagram { overflow-x:auto; margin:.4em 0; }',
	'.lq .lq-diagram svg.lq-svg { min-width:600px; }',
	'.lq .lq-suggest { border:1px solid var(--lq-line); border-left:4px solid var(--lq-ok); border-radius:4px; padding:8px 12px; margin:.6em 0; }',
	'.lq .lq-suggest.lq-change { border-left-color:var(--lq-warn); }'
].join('\n');

/* network names are chosen by the neighbours: they only ever reach the page as text nodes */
function txt(s) {
	return document.createTextNode(String(s));
}

function dbm(v) {
	return isnum(v) ? v.toFixed(0) + ' dBm' : '–';
}

function pct(v) {
	return isnum(v) ? v.toFixed(v < 10 ? 1 : 0) + ' %' : '–';
}

function fmtDateTime(t) {
	return isnum(t) ? new Date(t * 1000).toLocaleString() : '–';
}

function kv(label, value) {
	return E('div', { 'class': 'lq-kv' }, [
		E('span', {}, [ txt(label) ]),
		E('span', {}, [ txt(value) ])
	]);
}

function bandName(b) {
	return b + ' GHz';
}

function reasonText(st) {
	switch (st.reason) {
	case 'disabled': return _('Wi-Fi channel analysis is turned off in the settings.');
	case 'no_iw': return _('Wi-Fi channel analysis needs the iw tool, which is not installed.');
	case 'no_ap': return _('No Wi-Fi access point is active on this router.');
	case 'timeout': return _('The Wi-Fi driver is not answering. The collector stopped asking it and will try again in %d s. The WAN monitoring is not affected.').format(st.retry_in || 0);
	case 'starting': return _('Waiting for the first data from the Wi-Fi driver.');
	}

	return _('The iw command returned an error.');
}

function scanError(res) {
	switch (res.error) {
	case 'busy': return _('A scan is already running.');
	case 'speedtest': return _('A speed test is running: scan again when it is over.');
	case 'rate_limited': return _('Only one scan per minute: try again in %d s.').format(res.retry_in || 0);
	case 'backoff': return _('The Wi-Fi driver is not answering: try again later.');
	case 'no_interface': return _('No access point is active on this band.');
	case 'no_channels': return _('The list of channels of this band could not be read.');
	case 'timeout': return _('The scan did not finish in time.');
	case 'failed': return _('The scan failed: %s').format(res.message || '');
	}

	return _('Scanning is not available.');
}

/* channels that can be named on the frequency axis of a band */
function axisChannels(band) {
	var out = [], i;

	if (band == '2.4') {
		for (i = 1; i <= 13; i++)
			out.push({ ch: i, f: 2407 + 5 * i });
	}
	else if (band == '5') {
		for (i = 36; i <= 177; i += 4)
			if (i <= 64 || (i >= 100 && i <= 144) || i >= 149)
				out.push({ ch: i, f: 5000 + 5 * i });
	}
	else {
		for (i = 1; i <= 233; i += 4)
			out.push({ ch: i, f: 5950 + 5 * i });
	}

	return out;
}

/* each network as a trapezoid over the MHz it occupies, as high as its signal */
function diagram(band, res) {
	var W = 900, H = 260, ml = 44, mr = 10, mt = 14, mb = 28,
	    pw = W - ml - mr, ph = H - mt - mb,
	    smin = -100, smax = -20,
	    cur = res.current, lo = Infinity, hi = -Infinity,
	    colors = [ 'var(--lq-c1)', 'var(--lq-c2)', 'var(--lq-c4)', 'var(--lq-c5)', 'var(--lq-c6)' ];

	function extend(a, b) {
		lo = Math.min(lo, a);
		hi = Math.max(hi, b);
	}

	(res.networks || []).forEach(function(n) {
		n.ranges.forEach(function(r) { extend(r[0], r[1]); });
	});
	(res.candidates || []).forEach(function(c) { extend(c.lo, c.hi); });

	if (cur)
		extend(cur.lo, cur.hi);

	if (band == '2.4')
		extend(2400, 2484);

	if (!(hi > lo))
		return '';

	lo -= 5;
	hi += 5;

	var X = function(f) { return ml + (f - lo) / (hi - lo) * pw; },
	    Y = function(s) { return mt + ph - (Math.max(smin, Math.min(smax, s)) - smin) / (smax - smin) * ph; },
	    svg = svgEl('svg', { 'class': 'lq-svg', viewBox: '0 0 ' + W + ' ' + H, role: 'img', 'aria-label': _('Channel occupancy') }),
	    s, lastX = -100;

	if (cur)
		svg.appendChild(svgEl('rect', { x: X(cur.lo), y: mt, width: X(cur.hi) - X(cur.lo), height: ph, fill: 'var(--lq-c3)', opacity: .1 }));

	for (s = smin; s <= smax; s += 20) {
		svg.appendChild(svgEl('line', { x1: ml, x2: W - mr, y1: Y(s), y2: Y(s), stroke: s == smin ? 'currentColor' : 'var(--lq-grid)', 'stroke-opacity': s == smin ? .5 : 1 }));
		svg.appendChild(svgEl('text', { x: ml - 6, y: Y(s) + 4, 'text-anchor': 'end' }, [ String(s) ]));
	}

	svg.appendChild(svgEl('text', { x: 2, y: 10 }, [ 'dBm' ]));

	axisChannels(band).forEach(function(c) {
		var x = X(c.f);

		if (c.f < lo || c.f > hi || x - lastX < 26)
			return;

		lastX = x;
		svg.appendChild(svgEl('line', { x1: x, x2: x, y1: mt + ph, y2: mt + ph + 4, stroke: 'currentColor', 'stroke-opacity': .5 }));
		svg.appendChild(svgEl('text', { x: x, y: mt + ph + 18, 'text-anchor': 'middle' }, [ String(c.ch) ]));
	});

	var labels = [];

	/* weakest first, so that the strong ones are drawn on top; our own last */
	(res.networks || []).slice().sort(function(a, b) {
		return (a.own ? 1 : 0) - (b.own ? 1 : 0) || a.signal - b.signal;
	}).forEach(function(n, i) {
		var color = n.own ? 'var(--lq-c3)' : colors[i % colors.length],
		    name = n.ssid || _('(hidden)'),
		    label = (name.length > 18 ? name.slice(0, 17) + '…' : name) + (n.own ? ' ★' : '');

		n.ranges.forEach(function(r) {
			var edge = Math.min(4, (r[1] - r[0]) / 8),
			    d = 'M' + X(r[0]) + ' ' + Y(smin) + 'L' + X(r[0] + edge) + ' ' + Y(n.signal) +
			        'L' + X(r[1] - edge) + ' ' + Y(n.signal) + 'L' + X(r[1]) + ' ' + Y(smin) + 'Z';

			svg.appendChild(svgEl('path', {
				d: d, fill: color, 'fill-opacity': n.own ? .3 : .1, stroke: color,
				'stroke-width': n.own ? 3 : 1.5, 'stroke-linejoin': 'round'
			}, [ svgEl('title', {}, [ name + ', ' + dbm(n.signal) ]) ]));
		});

		var x = X((n.ranges[0][0] + n.ranges[0][1]) / 2), y = Y(n.signal) - 3;

		while (labels.some(function(l) { return Math.abs(l.x - x) < 80 && Math.abs(l.y - y) < 11; }) && y > 11)
			y -= 11;

		labels.push({ x: x, y: y });
		svg.appendChild(svgEl('text', { x: x, y: y, 'text-anchor': 'middle', style: 'fill:' + color + ';opacity:1' }, [ label ]));
	});

	return E('div', { 'class': 'lq-diagram' }, [ svg ]);
}

function suggestionText(band, res) {
	var cur = res.current, s = res.suggested, out = [];

	if (!cur || !(res.candidates || []).length)
		return [ _('No suggestion: the list of usable channels could not be read.') ];

	var level = function(c) { return isnum(c.score) ? dbm(c.score) : _('none'); };

	if (s) {
		out.push(_('Channel %d would be better than channel %d.').format(s.channel, cur.channel));
		out.push(_('Interference from neighbouring networks: %s instead of %s, with %d overlapping networks instead of %d.')
			.format(level(s), level(cur), s.networks, cur.networks));

		if (s.dfs)
			out.push(_('This channel needs radar detection (DFS): the radio listens for at least a minute before transmitting on it, and has to leave it if radar shows up.'));

		out.push(_('The channel is not changed automatically.'));
	}
	else if (!cur.networks) {
		out.push(_('No change needed: no other network overlaps channel %d.').format(cur.channel));
	}
	else {
		out.push(_('No change needed: no other channel is at least 6 dB better than channel %d (interference %s, %d overlapping networks).')
			.format(cur.channel, level(cur), cur.networks));
	}

	if (band == '2.4')
		out.push(_('On 2.4 GHz only channels 1, 6 and 11 with 20 MHz are compared.'));

	return out;
}

function networkTable(res) {
	var list = (res.networks || []).slice().sort(function(a, b) { return b.signal - a.signal; });

	if (!list.length)
		return E('div', { 'class': 'lq-empty' }, _('No network found.'));

	return E('div', { 'class': 'lq-tablewrap' }, E('table', { 'class': 'table' }, [
		E('tr', { 'class': 'tr table-titles' }, [
			E('th', { 'class': 'th' }, _('Network')), E('th', { 'class': 'th lq-num' }, _('Channel')),
			E('th', { 'class': 'th lq-num' }, _('Width')), E('th', { 'class': 'th lq-num' }, _('Signal')),
			E('th', { 'class': 'th lq-num' }, _('Utilisation')), E('th', { 'class': 'th' }, _('Own'))
		])
	].concat(list.map(function(n) {
		return E('tr', { 'class': 'tr' }, [
			E('td', { 'class': 'td' }, [ txt(n.ssid || _('(hidden)')) ]),
			E('td', { 'class': 'td lq-num' }, [ txt(n.channel) ]),
			E('td', { 'class': 'td lq-num' }, [ txt(n.width + ' MHz') ]),
			E('td', { 'class': 'td lq-num' }, [ txt(dbm(n.signal)) ]),
			E('td', { 'class': 'td lq-num' }, [ txt(isnum(n.util) ? n.util + ' %' : '–') ]),
			E('td', { 'class': 'td' }, [ txt(n.own ? _('yes') : '') ])
		]);
	}))));
}

function candidateTable(res) {
	var list = res.candidates || [];

	if (!list.length)
		return '';

	return E('details', {}, [
		E('summary', {}, _('Comparison of the channels')),
		E('div', { 'class': 'lq-tablewrap' }, E('table', { 'class': 'table' }, [
			E('tr', { 'class': 'tr table-titles' }, [
				E('th', { 'class': 'th' }, _('Channel')), E('th', { 'class': 'th lq-num' }, _('Interference')),
				E('th', { 'class': 'th lq-num' }, _('Networks')), E('th', { 'class': 'th lq-num' }, _('Utilisation')),
				E('th', { 'class': 'th lq-num' }, _('Busy during the scan')), E('th', { 'class': 'th' }, _('DFS'))
			])
		].concat(list.map(function(c) {
			return E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td' }, [ txt(c.channel + (c.width > 20 ? ' (' + c.first + '–' + c.last + ')' : '') + (c.current ? ' · ' + _('current') : '')) ]),
				E('td', { 'class': 'td lq-num' }, [ txt(isnum(c.score) ? dbm(c.score) : _('none')) ]),
				E('td', { 'class': 'td lq-num' }, [ txt(c.networks) ]),
				E('td', { 'class': 'td lq-num' }, [ txt(isnum(c.util) ? c.util + ' %' : '–') ]),
				E('td', { 'class': 'td lq-num' }, [ txt(isnum(c.busy) ? c.busy + ' %' : '–') ]),
				E('td', { 'class': 'td' }, [ txt(c.dfs ? _('yes') : '') ])
			]);
		}))))
	]);
}

return view.extend({
	load: function() {
		return Promise.all([
			callStatus().catch(function() { return null; }),
			callSeries('24h').catch(function() { return null; })
		]);
	},

	render: function(data) {
		var self = this;

		this.range = '24h';
		this.stat = data[0];
		this.ser = data[1];
		this.results = {};
		this.sections = {};
		this.timer = null;

		this.noticeEl = E('div');
		this.toolbar = E('div', { 'class': 'lq-toolbar' });
		this.bandsEl = E('div');

		var root = E('div', { 'class': 'lq' }, [
			E('style', {}, CSS),
			E('h2', {}, _('Wi-Fi channels')),
			this.noticeEl,
			this.toolbar,
			this.bandsEl
		]);

		this.renderToolbar();
		this.update();
		this.updateCharts();
		this.fetchResults();

		poll.add(function() {
			return self.refresh();
		}, 10);

		poll.add(function() {
			return self.refreshSeries();
		}, 60);

		return root;
	},

	refresh: function() {
		var self = this;

		return callStatus().then(function(s) {
			self.stat = s;
			self.update();

			return self.fetchResults();
		}).catch(function() {});
	},

	refreshSeries: function() {
		var self = this, range = this.range;

		return callSeries(range).then(function(s) {
			if (self.range == range) {
				self.ser = s;
				self.update();
				self.updateCharts();
			}
		}).catch(function() {});
	},

	/* fetch the scan results that are newer than the ones on screen */
	fetchResults: function() {
		var self = this, bands = (this.stat || {}).bands || {};

		return Promise.all(Object.keys(bands).map(function(b) {
			var scan = bands[b].scan || {};

			if (!isnum(scan.t) || (self.results[b] && self.results[b].t == scan.t))
				return null;

			return callScanResult(b).then(function(res) {
				self.results[b] = res;
				self.updateResult(b);
			});
		}));
	},

	renderToolbar: function() {
		var self = this;

		dom.content(this.toolbar, [
			E('span', {}, _('Range') + ':')
		].concat(RANGES.map(function(r) {
			return E('button', {
				'class': 'cbi-button' + (r == self.range ? ' cbi-button-action lq-active' : ''),
				click: function(ev) {
					ev.preventDefault();
					self.range = r;
					self.renderToolbar();
					self.refreshSeries();
				}
			}, r);
		})));
	},

	section: function(b) {
		var s = this.sections[b];

		if (s)
			return s;

		s = this.sections[b] = { card: E('div', { 'class': 'lq-cards' }), chart: E('div'), result: E('div') };
		s.root = E('div', { 'class': 'cbi-section lq-band' }, [ E('h3', {}, bandName(b)), s.card, s.chart, s.result ]);

		/* keep the bands in order whenever one shows up later */
		var self = this;
		dom.content(this.bandsEl, BANDS.filter(function(x) { return self.sections[x]; }).map(function(x) { return self.sections[x].root; }));

		return s;
	},

	update: function() {
		var self = this, st = this.stat, bands = (st || {}).bands || {},
		    hist = (this.ser || {}).bands || {};

		if (!st || st.available === undefined)
			dom.content(this.noticeEl, E('div', { 'class': 'lq-empty' }, _('No data from the collector. Is the missingtools service running?')));
		else if (!st.available)
			dom.content(this.noticeEl, E('div', { 'class': 'lq-empty' + (st.reason == 'timeout' ? ' lq-warn' : '') }, [ txt(reasonText(st)) ]));
		else
			dom.content(this.noticeEl, '');

		BANDS.forEach(function(b) {
			if (bands[b] || hist[b])
				self.updateCard(b);
		});
	},

	updateCard: function(b) {
		var self = this, s = this.section(b), st = this.stat || {}, info = (st.bands || {})[b];

		if (!info) {
			dom.content(s.card, E('div', { 'class': 'lq-card' }, E('div', { 'class': 'lq-empty' }, _('No access point is active on this band.'))));
			return;
		}

		var live = info.live || {}, scan = info.scan || {}, occ;

		if (info.occupancy === false)
			occ = [ E('div', { 'class': 'lq-hint' }, _('The driver of this radio does not report how busy the channel is.')) ];
		else if (!info.live)
			occ = [ E('div', { 'class': 'lq-empty' }, _('No data yet')) ];
		else
			occ = [
				E('div', { 'class': 'lq-big' }, [ txt(pct(live.busy)) ]),
				E('div', { 'class': 'lq-sep' }),
				kv(_('Transmitted'), pct(live.tx)),
				kv(_('Received'), pct(live.rx)),
				kv(_('Rest of the busy time'), pct(live.other)),
				E('div', { 'class': 'lq-hint' }, _('Share of time over %d s, measured on the primary 20 MHz channel only.').format(Math.round(live.secs || 60)))
			];

		var running = !!scan.running, btn = E('button', {
			'class': 'cbi-button cbi-button-action',
			click: function(ev) {
				ev.preventDefault();
				self.confirmScan(b);
			}
		}, running ? _('Scanning\u2026') : _('Scan'));

		btn.disabled = running || !st.available || !!st.scanning;

		dom.content(s.card, [
			E('div', { 'class': 'lq-card' }, [
				E('h3', {}, _('Channel in use')),
				E('div', { 'class': 'lq-big' }, [ txt(info.channel) ]),
				E('div', { 'class': 'lq-sep' }),
				kv(_('Width'), info.width + ' MHz'),
				kv(_('Frequencies'), info.lo + '–' + info.hi + ' MHz'),
				kv(_('Noise'), dbm(info.noise)),
				kv(_('Interface'), info.interfaces.join(', '))
			]),
			E('div', { 'class': 'lq-card' }, [ E('h3', {}, _('Channel busy now')) ].concat(occ)),
			E('div', { 'class': 'lq-card' }, [
				E('h3', {}, _('Neighbouring networks')),
				E('div', {}, _('A scan lists the networks around and compares the channels. It only runs when you ask for it.')),
				E('div', { 'class': 'lq-sep' }),
				btn
			])
		]);
	},

	confirmScan: function(b) {
		var self = this;

		ui.showModal(_('Scan the %s band').format(bandName(b)), [
			E('p', {}, _('Wi-Fi on this band may pause for a few seconds while the radio listens on the other channels.')),
			E('p', {}, _('On a DFS channel the clients may briefly disconnect.')),
			E('div', { 'class': 'right' }, [
				E('button', { 'class': 'cbi-button', click: ui.hideModal }, _('Cancel')),
				' ',
				E('button', {
					'class': 'cbi-button cbi-button-action',
					click: function(ev) {
						ev.preventDefault();
						ui.hideModal();
						self.startScan(b);
					}
				}, _('Scan'))
			])
		]);
	},

	startScan: function(b) {
		var self = this;

		var follow = function() {
			return self.refresh().then(function() {
				if ((self.stat || {}).scanning == b)
					window.setTimeout(follow, 2000);
			});
		};

		return callScan(b).then(function(res) {
			if (res && res.error)
				ui.addNotification(null, E('p', {}, [ txt(scanError(res)) ]), 'danger');

			return follow();
		}).catch(function(e) {
			ui.addNotification(null, E('p', {}, [ txt(_('Unable to start the scan: %s').format(e.message || e)) ]), 'danger');
		});
	},

	updateResult: function(b) {
		var s = this.section(b), res = this.results[b];

		if (!res || !isnum(res.t)) {
			dom.content(s.result, '');
			return;
		}

		if (res.error) {
			dom.content(s.result, E('div', { 'class': 'lq-empty lq-bad' }, [ txt(scanError(res) + ' (' + fmtDateTime(res.t) + ')') ]));
			return;
		}

		dom.content(s.result, [
			E('h4', {}, [ txt(_('Scan of %s').format(fmtDateTime(res.t))) ]),
			E('div', { 'class': 'lq-suggest' + (res.suggested ? ' lq-change' : '') },
				suggestionText(b, res).map(function(line) { return E('div', {}, [ txt(line) ]); })),
			diagram(b, res),
			E('div', { 'class': 'lq-hint' }, _('★ marks your own networks; the shaded area is the channel in use.')),
			candidateTable(res),
			networkTable(res)
		]);
	},

	updateCharts: function() {
		var self = this, bands = (this.ser || {}).bands || {}, step = (this.ser || {}).step || 300;

		BANDS.forEach(function(b) {
			var rows = bands[b], info = (((self.stat || {}).bands) || {})[b];

			if (!rows && !self.sections[b])
				return;

			var s = self.section(b);

			if (!rows || !rows.some(function(r) { return isnum(r.busy); })) {
				dom.content(s.chart, (info && info.occupancy === false) ? '' :
					E('div', { 'class': 'lq-empty' }, _('No data collected yet for this range.')));
				return;
			}

			var series = [
				{ key: 'busy', label: _('Busy'), color: 'var(--lq-c1)' },
				{ key: 'tx', label: _('Transmitted'), color: 'var(--lq-c2)' },
				{ key: 'rx', label: _('Received'), color: 'var(--lq-c3)' }
			];
			var lines = series.map(function(l) {
				return { color: l.color, width: 2, vals: rows.map(function(r) { return r[l.key]; }) };
			});

			lines.push({ color: 'var(--lq-c1)', width: 1, opacity: .4, nodot: true, vals: rows.map(function(r) { return r.busy_max; }) });

			dom.content(s.chart, drawChart({
				title: _('Channel occupancy') + ' (%)', rows: rows, step: step, range: self.range,
				now: Math.floor(Date.now() / 1000), yScale: { step: 25, max: 100, digits: 0 },
				lines: lines,
				legend: series.map(function(l) { return { color: l.color, label: l.label }; })
					.concat([ { color: 'var(--lq-c1)', label: _('Busy peak'), faint: true } ]),
				tip: function(i) {
					var r = rows[i];

					return { title: fmtDateTime(r.t), items: series.map(function(l) {
						return { color: l.color, label: l.label, value: pct(r[l.key]) };
					}).concat([
						{ color: 'var(--lq-c1)', label: _('Busy peak'), value: pct(r.busy_max) },
						{ color: 'currentColor', label: _('Channel'), value: isnum(r.channel) ? String(r.channel) : '–' },
						{ color: 'currentColor', label: _('Noise'), value: dbm(r.noise) }
					]) };
				}
			}));
		});
	},

	handleSaveApply: null,
	handleSave: null,
	handleReset: null
});
