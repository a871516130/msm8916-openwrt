'use strict';
'require view';
'require rpc';
'require poll';
'require ui';
'require dom';
'require missingtools.chart as nqchart';

var callStatus = rpc.declare({
	object: 'missingtools',
	method: 'status',
	expect: { '': {} }
});

var callSeries = rpc.declare({
	object: 'missingtools',
	method: 'series',
	params: [ 'range' ],
	expect: { '': {} }
});

var callEvents = rpc.declare({
	object: 'missingtools',
	method: 'events',
	params: [ 'limit', 'since' ],
	expect: { '': {} }
});

var callSpeedtests = rpc.declare({
	object: 'missingtools',
	method: 'speedtests',
	params: [ 'limit' ],
	expect: { '': {} }
});

var callSpeedtestRun = rpc.declare({
	object: 'missingtools',
	method: 'speedtest_run',
	expect: { '': {} }
});

var RANGES = [ '1h', '24h', '7d', '30d', '1y' ];
var CSS = nqchart.CSS, isnum = nqchart.isnum, svgEl = nqchart.svgEl, drawChart = nqchart.drawChart;

/* ---------- formatting helpers ---------- */

function dash(v, fn) {
	return isnum(v) ? fn(v) : '–';
}

function fmtBytes(b) {
	if (!isnum(b))
		return '–';

	var units = [ 'B', 'KB', 'MB', 'GB', 'TB' ], i = 0;

	while (b >= 1000 && i < units.length - 1) {
		b /= 1000;
		i++;
	}

	return (i == 0 ? Math.round(b) : (b >= 100 ? b.toFixed(0) : b >= 10 ? b.toFixed(1) : b.toFixed(2))) + ' ' + units[i];
}

function fmtRate(bps) {
	if (!isnum(bps))
		return '–';

	var units = [ 'bit/s', 'kbit/s', 'Mbit/s', 'Gbit/s' ], i = 0;

	while (bps >= 1000 && i < units.length - 1) {
		bps /= 1000;
		i++;
	}

	return (i == 0 ? Math.round(bps) : (bps >= 100 ? bps.toFixed(0) : bps >= 10 ? bps.toFixed(1) : bps.toFixed(2))) + ' ' + units[i];
}

function fmtMbit(m) {
	return isnum(m) ? fmtRate(m * 1e6) : '–';
}

function fmtDur(s) {
	if (!isnum(s))
		return '–';

	s = Math.round(s);

	if (s < 1)
		return _('%d s').format(0);

	var d = Math.floor(s / 86400),
	    h = Math.floor((s % 86400) / 3600),
	    m = Math.floor((s % 3600) / 60),
	    x = s % 60;

	if (d > 0)
		return _('%d d').format(d) + (h ? ' ' + _('%d h').format(h) : '');

	if (h > 0)
		return _('%d h').format(h) + (m ? ' ' + _('%d min').format(m) : '');

	if (m > 0)
		return _('%d min').format(m) + (x ? ' ' + _('%d s').format(x) : '');

	return _('%d s').format(x);
}

function fmtPct(p, digits) {
	return isnum(p) ? p.toFixed(digits == null ? 2 : digits) + ' %' : '–';
}

function fmtMs(v) {
	return isnum(v) ? (v >= 100 ? v.toFixed(0) : v.toFixed(1)) + ' ms' : '–';
}

function fmtDateTime(t) {
	return isnum(t) ? new Date(t * 1000).toLocaleString() : '–';
}

function fmtDate(t) {
	return isnum(t) ? new Date(t * 1000).toLocaleDateString() : '–';
}

function kv(label, value, cls) {
	return E('div', { 'class': 'lq-kv' }, [
		E('span', {}, label),
		E('span', { 'class': cls || '' }, value)
	]);
}

function arrows(down, up) {
	return '↓ ' + down + ' ↑ ' + up;
}

/* ---------- data helpers ---------- */

function referenceLabels(labels) {
	var ref = labels.filter(function(l) { return l != 'gateway'; });

	return ref.length ? ref : labels;
}

function rowLabels(rows) {
	var seen = {}, out = [];

	rows.forEach(function(r) {
		Object.keys(r.p || {}).forEach(function(l) {
			if (!seen[l]) {
				seen[l] = true;
				out.push(l);
			}
		});
	});

	return out;
}

function rowLoss(r, ref) {
	var sent = 0, recv = 0;

	ref.forEach(function(l) {
		var p = (r.p || {})[l];

		if (p) {
			sent += p[0] || 0;
			recv += p[1] || 0;
		}
	});

	return sent > 0 ? 100 * (1 - recv / sent) : null;
}

function rowRtt(r, label) {
	var p = (r.p || {})[label];

	return (p && p[1] > 0 && isnum(p[2])) ? p[2] / p[1] : null;
}

function rowRate(r, bytes) {
	var secs = r.mon_s > 0 ? r.mon_s : 0;

	return (secs > 0 && isnum(bytes)) ? bytes * 8 / secs : null;
}

function sumArr(a, b) {
	if (!b)
		return a;

	a = a || [];
	b.forEach(function(v, i) { a[i] = (a[i] || 0) + (v || 0); });

	return a;
}

/* ---------- latency histogram ---------- */

/* upper edges in ms of the 18 bins; the open last bin is capped at 800 ms */
var HEDGES = [ 1, 2, 3, 4, 6, 8, 10, 15, 20, 30, 40, 60, 80, 100, 150, 200, 400, 800 ];

function histPercentile(h, q) {
	if (!h)
		return null;

	var total = 0, i;

	for (i = 0; i < HEDGES.length; i++)
		total += h[i] || 0;

	if (total <= 0)
		return null;

	var rank = q * total, cum = 0;

	for (i = 0; i < HEDGES.length; i++) {
		var c = h[i] || 0;

		if (c > 0 && cum + c >= rank) {
			var lo = i == 0 ? 0 : HEDGES[i - 1];

			return lo + (rank - cum) / c * (HEDGES[i] - lo);
		}

		cum += c;
	}

	return HEDGES[HEDGES.length - 1];
}

/* sum of the histograms of the given labels in one or more rows */
function rowsHist(rows, labels) {
	var acc = null;

	rows.forEach(function(r) {
		labels.forEach(function(l) {
			var h = (r.h || {})[l];

			if (h)
				acc = sumArr(acc || [], h);
		});
	});

	return acc;
}

function histLabels(rows) {
	var seen = {}, out = [];

	rows.forEach(function(r) {
		Object.keys(r.h || {}).forEach(function(l) {
			if (!seen[l]) {
				seen[l] = true;
				out.push(l);
			}
		});
	});

	return out;
}

function sumField(rows, f) {
	var v = null;

	rows.forEach(function(r) {
		if (isnum(r[f]))
			v = (v || 0) + r[f];
	});

	return v;
}

function rowCpu(r) {
	return (r.cpu && r.cpu[1] > 0) ? r.cpu[0] / r.cpu[1] : null;
}

function rowDns(r) {
	var d = r.dns;

	return d && d[0] > 0 ? { sent: d[0], ok: d[1] || 0, avg: d[1] > 0 ? d[2] / d[1] : null, max: d[3], fail: 100 * (1 - (d[1] || 0) / d[0]) } : null;
}

function causeLabel(c) {
	switch (c) {
	case 'peer_hangup': return _('Line hang-up');
	case 'peer_terminated': return _('Closed by the provider');
	case 'echo_timeout': return _('No reply to keepalive');
	case 'local_restart': return _('Restarted locally');
	case 'auth_failed': return _('Authentication failed');
	case 'no_pado': return _('No answer from the provider (PADO)');
	case 'link_lost': return _('Physical link lost');
	case 'system_update': return _('System update');
	case 'other': return _('Other');
	}

	return c || '';
}

/* ---------- view ---------- */

return view.extend({
	load: function() {
		return Promise.all([
			callStatus().catch(function() { return null; }),
			callSeries('24h').catch(function() { return null; }),
			callEvents(200, 0).catch(function() { return null; }),
			callSpeedtests(50).catch(function() { return null; }),
			callSeries('1y').catch(function() { return null; })
		]);
	},

	colorFor: function(label) {
		this.colors = this.colors || {};

		if (!(label in this.colors))
			this.colors[label] = 'var(--lq-c' + ((Object.keys(this.colors).length % 6) + 1) + ')';

		return this.colors[label];
	},

	render: function(data) {
		var self = this;

		this.range = '24h';
		this.stat = data[0];
		this.ser = data[1];
		this.ev = data[2];
		this.st = data[3];
		this.daily = data[4];
		this.stRequested = false;

		this.cardsEl = E('div', { 'class': 'lq-cards' });
		this.chartsEl = E('div');
		this.eventsEl = E('div', { 'class': 'lq-tablewrap' });
		this.testsEl = E('div', { 'class': 'lq-tablewrap' });
		this.dailyEl = E('div', { 'class': 'lq-tablewrap' });
		this.ipsEl = E('div', { 'class': 'lq-tablewrap' });
		this.toolbar = E('div', { 'class': 'lq-toolbar' });

		var root = E('div', { 'class': 'lq' }, [
			E('style', {}, CSS),
			E('h2', {}, _('Line quality')),
			this.cardsEl,
			E('div', { 'class': 'cbi-section' }, [
				E('h3', {}, _('History')),
				this.toolbar,
				this.chartsEl
			]),
			E('div', { 'class': 'cbi-section' }, [ E('h3', {}, _('Outages and disconnections')), this.eventsEl ]),
			E('div', { 'class': 'cbi-section' }, [ E('h3', {}, _('Public IP history')), this.ipsEl ]),
			E('div', { 'class': 'cbi-section' }, [ E('h3', {}, _('Speed tests')), this.testsEl ]),
			E('div', { 'class': 'cbi-section' }, [ E('h3', {}, _('Daily summary, last 30 days')), this.dailyEl ])
		]);

		this.renderToolbar();
		this.updateCards();
		this.updateCharts();
		this.updateEvents();
		this.updateIps();
		this.updateTests();
		this.updateDaily();

		poll.add(function() {
			return callStatus().then(function(s) {
				self.stat = s;
				self.updateCards();
			}).catch(function() {});
		}, 5);

		poll.add(function() {
			return self.refreshSlow();
		}, 60);

		return root;
	},

	refreshSlow: function() {
		var self = this;

		return Promise.all([
			callSeries(this.range).catch(function() { return null; }),
			callEvents(200, 0).catch(function() { return null; }),
			callSpeedtests(50).catch(function() { return null; }),
			callSeries('1y').catch(function() { return null; })
		]).then(function(r) {
			self.ser = r[0] || self.ser;
			self.ev = r[1] || self.ev;
			self.st = r[2] || self.st;
			self.daily = r[3] || self.daily;
			self.updateCharts();
			self.updateEvents();
			self.updateIps();
			self.updateTests();
			self.updateDaily();
		});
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
					callSeries(r).then(function(s) {
						if (self.range == r) {
							self.ser = s;
							self.updateCharts();
						}
					});
				}
			}, r);
		})));
	},

	/* ----- cards ----- */

	updateCards: function() {
		var s = this.stat, self = this;

		if (!s || !s.interface) {
			dom.content(this.cardsEl, E('div', { 'class': 'lq-card' }, [
				E('h3', {}, _('Line quality')),
				E('div', { 'class': 'lq-empty' }, _('No data from the collector. Is the missingtools service running?'))
			]));
			return;
		}

		var iface = s.interface, live = s.live || {}, sum = s.summary || {},
		    targets = live.targets || [],
		    ref = referenceLabels(targets.map(function(t) { return t.label; })),
		    refT = targets.filter(function(t) { return ref.indexOf(t.label) >= 0; }),
		    openInternet = (s.open_events || []).some(function(e) { return e.type == 'internet_down'; }),
		    worstLoss = refT.reduce(function(m, t) { return isnum(t.loss_pct) ? Math.max(m, t.loss_pct) : m; }, 0),
		    state, stateCls;

		if (!iface.up || openInternet) {
			state = _('Offline');
			stateCls = 'lq-bad';
		}
		else if (worstLoss >= 2) {
			state = _('Degraded');
			stateCls = 'lq-warn';
		}
		else {
			state = _('Online');
			stateCls = 'lq-ok';
		}

		var cards = [];

		/* line state */
		cards.push(E('div', { 'class': 'lq-card' }, [
			E('h3', {}, _('Line state')),
			E('div', { 'class': 'lq-big ' + stateCls }, [ E('span', { 'class': 'lq-dot' }), state ]),
			E('div', { 'class': 'lq-sep' }),
			kv(_('Interface'), (iface.name || '–') + (iface.l3_device ? ' (' + iface.l3_device + ')' : '')),
			kv(_('Connection uptime'), iface.up ? fmtDur(iface.uptime) : '–'),
			kv(_('Public IP'), iface.ipv4 || '–'),
			iface.ipv6_prefix ? kv(_('IPv6 prefix'), iface.ipv6_prefix) : '',
			kv(_('Gateway'), iface.gateway || '–'),
			iface.last_cause ? kv(_('Last disconnect cause'), causeLabel(iface.last_cause)) : '',
			iface.carrier === false || iface.carrier === 0 ? kv(_('Link'), _('No carrier'), 'lq-bad') : ''
		]));

		/* uptime */
		var upRows = [ E('h3', {}, _('Availability')) ];
		[ [ '24h', _('Last 24 hours') ], [ '7d', _('Last 7 days') ], [ '30d', _('Last 30 days') ] ].forEach(function(p) {
			var x = sum[p[0]] || {};

			upRows.push(E('div', { 'class': 'lq-kv' }, [
				E('span', {}, p[1]),
				E('span', {}, [
					E('b', {}, fmtPct(x.uptime_pct)),
					E('span', { 'class': 'lq-sub' }, ' · ' + fmtDur(x.down_s) + ' · ' + _('%d disconnects').format(x.disconnects || 0))
				])
			]));
		});
		cards.push(E('div', { 'class': 'lq-card' }, upRows));

		/* traffic */
		cards.push(E('div', { 'class': 'lq-card' }, [
			E('h3', {}, _('Traffic')),
			kv(_('Today'), arrows(fmtBytes((sum.today || {}).rx), fmtBytes((sum.today || {}).tx))),
			kv(_('This month'), arrows(fmtBytes((sum.month || {}).rx), fmtBytes((sum.month || {}).tx)))
		]));

		/* speed */
		var d24 = sum['24h'] || {};
		cards.push(E('div', { 'class': 'lq-card' }, [
			E('h3', {}, _('Speed')),
			kv(_('Live'), arrows(fmtRate(live.rx_bps), fmtRate(live.tx_bps))),
			kv(_('Average, 24 h'), arrows(fmtRate(d24.rx_avg_bps), fmtRate(d24.tx_avg_bps))),
			kv(_('Peak, 24 h'), arrows(fmtRate(d24.rx_peak_bps), fmtRate(d24.tx_peak_bps)))
		]));

		/* targets */
		var hasP95 = targets.some(function(t) { return isnum(t.p95); }),
		    dns = live.dns && live.dns.server ? live.dns : null;

		cards.push(E('div', { 'class': 'lq-card' }, [
			E('h3', {}, _('Latency, last 5 minutes')),
			targets.length ? E('table', { 'class': 'lq-mini' }, [
				E('tr', {}, [ E('th', {}, _('Target')), E('th', {}, _('RTT')), hasP95 ? E('th', {}, _('p95')) : '', E('th', {}, _('Loss')), E('th', {}, _('Jitter')) ])
			].concat(targets.map(function(t) {
				return E('tr', {}, [
					E('td', {}, [
						E('span', { 'class': 'lq-sw', style: 'background:' + self.colorFor(t.label) }),
						t.label == 'gateway' ? _('Gateway') : t.label
					]),
					E('td', {}, fmtMs(t.rtt_avg)),
					hasP95 ? E('td', {}, fmtMs(t.p95)) : '',
					E('td', { 'class': isnum(t.loss_pct) && t.loss_pct >= 2 ? 'lq-bad' : '' }, fmtPct(t.loss_pct, 1)),
					E('td', {}, fmtMs(t.jitter))
				]);
			}).concat(dns ? [ E('tr', {}, [
				E('td', {}, [ E('span', { 'class': 'lq-sw', style: 'background:currentColor;opacity:.5' }), _('DNS') + ' ' + dns.server ]),
				E('td', {}, fmtMs(dns.rtt_avg)),
				hasP95 ? E('td', {}, '–') : '',
				E('td', { 'class': isnum(dns.fail_pct) && dns.fail_pct > 0 ? 'lq-bad' : '' }, fmtPct(dns.fail_pct, 1)),
				E('td', {}, '–')
			]) ] : []))) : E('div', { 'class': 'lq-empty' }, _('No data yet'))
		]));

		/* router */
		var cpu = live.cpu || {};

		if (isnum(cpu.busy) || isnum(d24.cpu_avg) || isnum(d24.crc) || isnum(d24.err))
			cards.push(E('div', { 'class': 'lq-card' }, [
				E('h3', {}, _('Router')),
				kv(_('CPU now'), isnum(cpu.busy) ? fmtPct(cpu.busy, 0) + (isnum(cpu.core_max) ? ' · ' + _('busiest core') + ' ' + fmtPct(cpu.core_max, 0) : '') : '–'),
				kv(_('CPU average, 24 h'), fmtPct(d24.cpu_avg, 0)),
				kv(_('Peak core, 24 h'), fmtPct(d24.core_max, 0), isnum(d24.core_max) && d24.core_max >= 90 ? 'lq-warn' : ''),
				E('div', { 'class': 'lq-sep' }),
				kv(_('Errors, 24 h'), dash(d24.err, String), d24.err > 0 ? 'lq-warn' : ''),
				kv(_('Drops, 24 h'), dash(d24.drop, String), d24.drop > 0 ? 'lq-warn' : ''),
				kv(_('CRC errors, 24 h'), dash(d24.crc, String), d24.crc > 0 ? 'lq-bad' : '')
			]));

		cards.push(this.speedtestCard());

		dom.content(this.cardsEl, cards);
	},

	speedtestCard: function() {
		var self = this, st = (this.stat || {}).speedtest || {}, last = st.last,
		    body = [ E('h3', {}, _('Last speed test')) ];

		if (last && last.ok) {
			var delta = (isnum(last.loaded_rtt) && isnum(last.idle_rtt)) ? last.loaded_rtt - last.idle_rtt : null;

			body.push(
				E('div', { 'class': 'lq-big' }, arrows(fmtMbit(last.down), fmtMbit(last.up))),
				E('div', { 'class': 'lq-sep' }),
				kv(_('Ping'), fmtMs(last.ping)),
				kv(_('Jitter'), fmtMs(last.jitter)),
				kv(_('Bufferbloat'), delta == null ? '–' : '+' + fmtMs(Math.max(0, delta)),
					delta != null && delta > 100 ? 'lq-bad' : delta != null && delta > 30 ? 'lq-warn' : ''),
				isnum(last.down_pct) || isnum(last.up_pct) ? kv(_('Of contracted speed'), arrows(fmtPct(last.down_pct, 0), fmtPct(last.up_pct, 0))) : '',
				isnum(last.cpu_avg) ? kv(_('Router CPU during the test'), fmtPct(last.cpu_avg, 0) + ' · ' + _('busiest core') + ' ' + fmtPct(last.core_max, 0)) : '',
				kv(_('Server'), last.server || '–'),
				kv(_('When'), fmtDateTime(last.t))
			);
		}
		else if (last) {
			body.push(
				E('div', { 'class': 'lq-bad' }, _('The last speed test failed') + (last.error ? ': ' + last.error : '')),
				kv(_('When'), fmtDateTime(last.t))
			);
		}
		else
			body.push(E('div', { 'class': 'lq-empty' }, _('No speed test yet')));

		if (st.available === false) {
			body.push(E('div', { 'class': 'lq-hint' },
				_('Speed tests need the librespeed-cli package. Install it (opkg install librespeed-cli, or apk add librespeed-cli) to enable them.')));
		}
		else if (st.available) {
			var running = !!st.running || this.stRequested;

			body.push(E('div', { 'class': 'lq-sep' }));
			var btn = E('button', {
				'class': 'cbi-button cbi-button-action',
				click: function(ev) {
					ev.preventDefault();
					self.runSpeedtest();
				}
			}, running ? _('Speed test running\u2026') : _('Run speed test'));

			btn.disabled = running;
			body.push(btn);

			if (st.running && isnum(st.started_at) && isnum(this.stat.now))
				body.push(E('div', { 'class': 'lq-hint' }, _('Running for %s').format(fmtDur(this.stat.now - st.started_at))));
		}

		return E('div', { 'class': 'lq-card' }, body);
	},

	runSpeedtest: function() {
		var self = this;

		this.stRequested = true;
		this.updateCards();

		return callSpeedtestRun().then(function(res) {
			if (res && res.error) {
				self.stRequested = false;

				ui.addNotification(null, E('p', {},
					res.error == 'running' ? _('A speed test is already running.') :
					res.error == 'not_available' ? _('Speed tests are not available: librespeed-cli is not installed.') :
					_('Unable to start the speed test: %s').format(res.error)), 'danger');
			}

			return callStatus();
		}).then(function(s) {
			self.stRequested = false;
			if (s) self.stat = s;
			self.updateCards();
		}).catch(function(e) {
			self.stRequested = false;
			ui.addNotification(null, E('p', {}, _('Unable to start the speed test: %s').format(e.message || e)), 'danger');
			self.updateCards();
		});
	},

	/* ----- charts ----- */

	updateCharts: function() {
		var s = this.ser, self = this;

		if (!s || !s.rows || !s.rows.length) {
			dom.content(this.chartsEl, E('div', { 'class': 'lq-empty' }, _('No data collected yet for this range.')));
			return;
		}

		var rows = s.rows, step = s.step || 60,
		    labels = rowLabels(rows), ref = referenceLabels(labels);

		/* latency */
		var lines = labels.map(function(l) {
			return {
				label: l == 'gateway' ? _('Gateway') : l, key: l, color: self.colorFor(l), width: 2,
				vals: rows.map(function(r) { return rowRtt(r, l); })
			};
		});
		var maxRtt = 0;
		lines.forEach(function(ln) { ln.vals.forEach(function(v) { if (isnum(v) && v > maxRtt) maxRtt = v; }); });

		var losses = rows.map(function(r) { return rowLoss(r, ref); }),
		    bars = [], shades = [];

		rows.forEach(function(r, i) {
			if (isnum(losses[i]) && losses[i] > 0)
				bars.push({ i: i, frac: losses[i] / 100 });

			if (r.down_s > 0)
				shades.push(i);
		});

		var latLegend = lines.map(function(ln) { return { color: ln.color, label: ln.label }; });
		latLegend.push({ color: 'var(--lq-bad)', label: _('Packet loss') });
		if (shades.length)
			latLegend.push({ color: 'var(--lq-bad)', label: _('Outage'), faint: true });

		var latency = drawChart({
			title: _('Latency'), rows: rows, step: step, range: this.range,
			now: this.stat && this.stat.now, yMax: maxRtt * 1.1,
			lines: lines, bars: bars, shades: shades, legend: latLegend,
			tip: function(i) {
				var items = lines.map(function(ln) {
					return { color: ln.color, label: ln.label, value: fmtMs(ln.vals[i]) };
				});

				items.push({ color: 'var(--lq-bad)', label: _('Loss'), value: fmtPct(losses[i], 1) });

				if (rows[i].down_s > 0)
					items.push({ color: 'var(--lq-bad)', label: _('Outage'), value: fmtDur(rows[i].down_s) });

				return { title: fmtDateTime(rows[i].t), items: items };
			}
		});

		/* throughput */
		var rx = rows.map(function(r) { return rowRate(r, r.rx); }),
		    tx = rows.map(function(r) { return rowRate(r, r.tx); }),
		    maxBps = 0, marks = [];

		rows.forEach(function(r, i) {
			[ r.rx_peak, rx[i], r.tx_peak, tx[i] ].forEach(function(v) { if (isnum(v) && v > maxBps) maxBps = v; });

			if (r.st)
				marks.push(i);
		});

		var unit = maxBps >= 1e9 ? 1e9 : maxBps >= 1e6 ? 1e6 : 1e3,
		    unitName = unit == 1e9 ? 'Gbit/s' : unit == 1e6 ? 'Mbit/s' : 'kbit/s',
		    sc = function(v) { return isnum(v) ? v / unit : null; },
		    c1 = 'var(--lq-c1)', c2 = 'var(--lq-c2)',
		    tLegend = [
			{ color: c1, label: _('Download') }, { color: c2, label: _('Upload') },
			{ color: c1, label: _('Download peak'), faint: true }, { color: c2, label: _('Upload peak'), faint: true }
		    ];

		if (marks.length)
			tLegend.push({ color: 'currentColor', label: _('Speed test'), faint: true });

		var throughput = drawChart({
			title: _('Throughput') + ' (' + unitName + ')', rows: rows, step: step, range: this.range,
			now: this.stat && this.stat.now, yMax: maxBps / unit * 1.05,
			lines: [
				{ color: c1, opacity: .4, width: 1, nodot: true, vals: rows.map(function(r) { return sc(r.rx_peak); }) },
				{ color: c2, opacity: .4, width: 1, nodot: true, vals: rows.map(function(r) { return sc(r.tx_peak); }) },
				{ color: c1, width: 2, vals: rx.map(sc) },
				{ color: c2, width: 2, vals: tx.map(sc) }
			],
			marks: marks, legend: tLegend,
			tip: function(i) {
				var r = rows[i], items = [
					{ color: c1, label: _('Download'), value: fmtRate(rx[i]) },
					{ color: c2, label: _('Upload'), value: fmtRate(tx[i]) },
					{ color: c1, label: _('Download peak'), value: fmtRate(r.rx_peak) },
					{ color: c2, label: _('Upload peak'), value: fmtRate(r.tx_peak) },
					{ color: c1, label: _('Volume'), value: arrows(fmtBytes(r.rx), fmtBytes(r.tx)) }
				];

				if (r.st)
					items.push({ color: 'currentColor', label: _('Speed test'), value: _('yes') });

				return { title: fmtDateTime(r.t), items: items };
			}
		});

		var charts = [ latency, throughput ];

		this.extraCharts(rows, step, charts, ref);

		dom.content(this.chartsEl, charts);
	},

	extraCharts: function(rows, step, charts, ref) {
		var self = this, now = this.stat && this.stat.now, range = this.range;

		/* latency distribution heat map */
		var hl = histLabels(rows);

		if (hl.length) {
			var href = referenceLabels(hl), nb = HEDGES.length, i;

			if (!this.heatTarget || hl.indexOf(this.heatTarget) < 0)
				this.heatTarget = href[0];

			var tg = this.heatTarget, cells = [], med = [], p95 = [], hs = [], tots = [];

			rows.forEach(function(r, ri) {
				var h = (r.h || {})[tg], total = 0;

				hs.push(h || null);

				if (h)
					h.forEach(function(c) { total += c || 0; });

				tots.push(total);

				if (total > 0) {
					for (var b = 0; b < nb; b++)
						if (h[b] > 0)
							cells.push({ i: ri, b: b, a: .1 + .9 * Math.sqrt(h[b] / total) });
				}

				med.push(total > 0 ? histPercentile(h, .5) : null);
				p95.push(total > 0 ? histPercentile(h, .95) : null);
			});

			var ticks = [ 1, 2, 4, 8, 15, 30, 60, 100, 200, 800 ].map(function(e) {
				return { pos: HEDGES.indexOf(e) + 1, label: String(e) };
			});

			var chips = hl.length > 1 ? E('div', { 'class': 'lq-chips' }, [ E('span', {}, _('Target') + ':') ].concat(hl.map(function(l) {
				return E('button', {
					'class': 'cbi-button' + (l == tg ? ' cbi-button-action lq-active' : ''),
					click: function(ev) {
						ev.preventDefault();
						self.heatTarget = l;
						self.updateCharts();
					}
				}, l == 'gateway' ? _('Gateway') : l);
			}))) : '';

			var ramp = E('span', { 'class': 'lq-legend' }, [
				E('span', {}, [ _('Share of replies'), E('span', { 'class': 'lq-ramp' }), _('low to high') ]),
				E('span', {}, [ E('span', { 'class': 'lq-sw', style: 'background:var(--lq-c2)' }), _('Median') ]),
				E('span', {}, [ E('span', { 'class': 'lq-sw', style: 'background:var(--lq-c2);opacity:.5' }), _('95th percentile') ])
			]);

			charts.push(drawChart({
				title: _('Latency distribution') + ' (ms)', rows: rows, step: step, range: range, now: now, yMax: 1,
				heat: {
					cells: cells, nb: nb, ticks: ticks,
					map: function(ms) {
						for (i = 0; i < nb; i++)
							if (ms <= HEDGES[i]) {
								var lo = i == 0 ? 0 : HEDGES[i - 1];

								return (i + (ms - lo) / (HEDGES[i] - lo)) / nb;
							}

						return 1;
					}
				},
				lines: [
					{ color: 'var(--lq-c2)', width: 2, vals: med },
					{ color: 'var(--lq-c2)', width: 1.5, opacity: .6, dash: '4 3', nodot: true, vals: p95 }
				],
				extra: chips, legend: [], foot: ramp,
				tip: function(i) {
					var items = [
						{ color: 'var(--lq-c2)', label: _('Median'), value: fmtMs(med[i]) },
						{ color: 'var(--lq-c2)', label: _('95th percentile'), value: fmtMs(p95[i]) },
						{ color: 'var(--lq-c1)', label: _('Replies'), value: String(tots[i]) }
					], h = hs[i], top = -1;

					if (h)
						h.forEach(function(c, b) { if (top < 0 || c > h[top]) top = b; });

					if (top >= 0 && tots[i] > 0)
						items.push({ color: 'var(--lq-c1)', label: _('Most common'),
							value: (top == 0 ? '0' : HEDGES[top - 1]) + '–' + (top == nb - 1 ? '∞' : HEDGES[top]) + ' ms (' + (100 * h[top] / tots[i]).toFixed(0) + ' %)' });

					return { title: fmtDateTime(rows[i].t), items: items };
				}
			}));
		}

		/* errors and drops */
		if (rows.some(function(r) { return isnum(r.err) || isnum(r.drop) || isnum(r.crc); })) {
			var cE = 'var(--lq-c2)', cD = 'var(--lq-c1)', cC = 'var(--lq-c4)', cols = [], mx = 4, tot = 0;

			rows.forEach(function(r, ri) {
				var sum = (r.err || 0) + (r.drop || 0) + (r.crc || 0);

				tot += sum;
				mx = Math.max(mx, sum);

				if (sum > 0)
					cols.push({ i: ri, segs: [ { v: r.err, color: cE }, { v: r.drop, color: cD }, { v: r.crc, color: cC } ] });
			});

			charts.push(drawChart({
				title: _('Errors and drops'), rows: rows, step: step, range: range, now: now, yMax: mx * 1.05,
				cols: cols, lines: [],
				legend: [ { color: cE, label: _('Errors') }, { color: cD, label: _('Drops') }, { color: cC, label: _('CRC errors') } ],
				foot: tot == 0 ? E('div', { 'class': 'lq-hint' }, _('No errors or drops in this range.')) : '',
				tip: function(i) {
					var r = rows[i];

					return { title: fmtDateTime(r.t), items: [
						{ color: cE, label: _('Errors'), value: dash(r.err, String) },
						{ color: cD, label: _('Drops'), value: dash(r.drop, String) },
						{ color: cC, label: _('CRC errors'), value: dash(r.crc, String) }
					] };
				}
			}));
		}

		/* router CPU */
		if (rows.some(function(r) { return rowCpu(r) != null; })) {
			var cAvg = 'var(--lq-c1)', cCore = 'var(--lq-c2)',
			    avg = rows.map(rowCpu),
			    core = rows.map(function(r) { return (r.cpu && r.cpu[1] > 0 && isnum(r.cpu[3])) ? r.cpu[3] : null; });

			charts.push(drawChart({
				title: _('Router CPU') + ' (%)', rows: rows, step: step, range: range, now: now,
				yScale: { step: 25, max: 100, digits: 0 },
				lines: [
					{ color: cAvg, width: 2, vals: avg },
					{ color: cCore, width: 2, vals: core }
				],
				legend: [ { color: cAvg, label: _('Average') }, { color: cCore, label: _('Busiest core (peak)') } ],
				tip: function(i) {
					return { title: fmtDateTime(rows[i].t), items: [
						{ color: cAvg, label: _('Average'), value: fmtPct(avg[i], 0) },
						{ color: cCore, label: _('Busiest core (peak)'), value: fmtPct(core[i], 0) }
					] };
				}
			}));
		}

		/* DNS */
		var dr = rows.map(rowDns);

		if (dr.some(function(d) { return d; })) {
			var cDns = 'var(--lq-c3)', dv = dr.map(function(d) { return d ? d.avg : null; }), dm = 0, dbars = [];

			dv.forEach(function(v) { if (isnum(v) && v > dm) dm = v; });
			dr.forEach(function(d, ri) { if (d && d.fail > 0) dbars.push({ i: ri, frac: d.fail / 100 }); });

			charts.push(drawChart({
				title: _('DNS response time') + ' (ms)', rows: rows, step: step, range: range, now: now, yMax: Math.max(dm * 1.1, 1),
				lines: [ { color: cDns, width: 2, vals: dv } ], bars: dbars,
				legend: [ { color: cDns, label: _('Average response time') }, { color: 'var(--lq-bad)', label: _('Failed lookups') } ],
				tip: function(i) {
					var d = dr[i];

					if (!d)
						return { title: fmtDateTime(rows[i].t), items: [ { color: cDns, label: _('Lookups'), value: '0' } ] };

					return { title: fmtDateTime(rows[i].t), items: [
						{ color: cDns, label: _('Average response time'), value: fmtMs(d.avg) },
						{ color: cDns, label: _('Slowest'), value: fmtMs(d.max) },
						{ color: 'var(--lq-bad)', label: _('Failed lookups'), value: d.sent - d.ok + ' / ' + d.sent + ' (' + d.fail.toFixed(1) + ' %)' }
					] };
				}
			}));
		}
	},

	/* ----- tables ----- */

	eventLabel: function(type) {
		switch (type) {
		case 'internet_down': return _('Internet outage');
		case 'wan_down': return _('WAN disconnected');
		case 'link_down': return _('Link down');
		case 'loss': return _('Packet loss');
		case 'monitor_gap': return _('Monitoring gap');
		}

		return type;
	},

	/* the cause is recorded on the wan_down event; an internet outage borrows it from an overlapping one */
	eventCause: function(e, all) {
		if (e.type == 'wan_down')
			return (e.detail || {}).cause || null;

		if (e.type != 'internet_down')
			return null;

		var end = e.end != null ? e.end : Infinity, found = null;

		all.forEach(function(w) {
			if (found || w.type != 'wan_down' || !(w.detail || {}).cause)
				return;

			var wend = w.end != null ? w.end : Infinity;

			if (w.start <= end + 60 && wend >= e.start - 60)
				found = w.detail.cause;
		});

		return found;
	},

	eventDetail: function(e) {
		var d = e.detail || {}, out = [];

		if (e.type == 'internet_down') {
			if (d.gateway_ok === true)
				out.push(_('gateway reachable'));
			else if (d.gateway_ok === false)
				out.push(_('gateway unreachable'));

			if (d.wan_up === true)
				out.push(_('WAN up'));
			else if (d.wan_up === false)
				out.push(_('WAN down'));
		}

		if (e.type == 'loss') {
			if (isnum(d.max_loss_pct))
				out.push(_('peak loss %s').format(fmtPct(d.max_loss_pct, 1)));

			if (d.targets && typeof d.targets == 'object')
				out.push(Object.keys(d.targets).map(function(k) {
					return k + ' ' + (isnum(d.targets[k]) ? fmtPct(d.targets[k], 1) : '–');
				}).join(' · '));

			if (d.speedtest)
				out.push(_('speed test ran meanwhile'));
		}

		if (d.old_ip || d.new_ip)
			out.push(_('IP changed') + ': ' + (d.old_ip || '?') + ' → ' + (d.new_ip || '?'));

		if (e.type == 'monitor_gap')
			out.push(d.clean ? _('clean shutdown') : _('unclean shutdown'));

		return out.join(', ');
	},

	eventExtras: function(e) {
		var d = e.detail || {}, out = [];

		if (Array.isArray(d.trace) && d.trace.length)
			out.push(E('details', {}, [
				E('summary', {}, _('Traceroute (%d hops)').format(d.trace.length) + (d.trace_target ? ' → ' + d.trace_target : '')),
				E('pre', {}, d.trace.map(function(h) {
					return String(h.hop).padStart(2, ' ') + '  ' + (h.ip || '*') + (isnum(h.rtt) ? '  ' + fmtMs(h.rtt) : '');
				}).join('\n'))
			]));

		if ((Array.isArray(d.log) && d.log.length) || d.evidence)
			out.push(E('details', {}, [
				E('summary', {}, _('PPP log')),
				E('pre', {}, (d.evidence ? [ d.evidence, '…' ] : []).concat(d.log || []).join('\n'))
			]));

		return out;
	},

	updateEvents: function() {
		var self = this, all = (this.ev || {}).events || [],
		    list = all.filter(function(e) { return e.type != 'ip_change'; });

		if (!list.length) {
			dom.content(this.eventsEl, E('div', { 'class': 'lq-empty' }, _('No outages recorded.')));
			return;
		}

		dom.content(this.eventsEl, E('table', { 'class': 'table' }, [
			E('tr', { 'class': 'tr table-titles' }, [
				E('th', { 'class': 'th' }, _('Type')), E('th', { 'class': 'th' }, _('Start')), E('th', { 'class': 'th' }, _('End')),
				E('th', { 'class': 'th' }, _('Duration')), E('th', { 'class': 'th' }, _('Cause')), E('th', { 'class': 'th' }, _('Details'))
			])
		].concat(list.map(function(e) {
			var open = e.end == null,
			    dur = open ? (self.stat && isnum(self.stat.now) ? self.stat.now - e.start : null) : e.duration,
			    cause = self.eventCause(e, all);

			return E('tr', { 'class': 'tr' + (open ? ' lq-ongoing' : '') }, [
				E('td', { 'class': 'td' }, self.eventLabel(e.type)),
				E('td', { 'class': 'td' }, fmtDateTime(e.start)),
				E('td', { 'class': 'td' }, open ? _('ongoing') : fmtDateTime(e.end)),
				E('td', { 'class': 'td' }, fmtDur(dur)),
				E('td', { 'class': 'td' }, cause ? causeLabel(cause) : '–'),
				E('td', { 'class': 'td' }, [ self.eventDetail(e) ].concat(self.eventExtras(e)))
			]);
		}))));
	},

	updateIps: function() {
		var list = ((this.ev || {}).events || []).filter(function(e) { return e.type == 'ip_change'; });

		if (!list.length) {
			dom.content(this.ipsEl, E('div', { 'class': 'lq-empty' }, _('No address changes recorded.')));
			return;
		}

		dom.content(this.ipsEl, E('table', { 'class': 'table' }, [
			E('tr', { 'class': 'tr table-titles' }, [
				E('th', { 'class': 'th' }, _('Date')), E('th', { 'class': 'th' }, _('Address')),
				E('th', { 'class': 'th' }, _('Previous')), E('th', { 'class': 'th' }, _('New'))
			])
		].concat(list.map(function(e) {
			var d = e.detail || {};

			return E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td' }, fmtDateTime(e.start)),
				E('td', { 'class': 'td' }, d.family == 'ipv6-prefix' ? _('IPv6 prefix') : _('IPv4 address')),
				E('td', { 'class': 'td' }, d.old || '–'),
				E('td', { 'class': 'td' }, d.new || '–')
			]);
		}))));
	},

	updateTests: function() {
		var list = (this.st || {}).results || [];

		if (!list.length) {
			dom.content(this.testsEl, E('div', { 'class': 'lq-empty' }, _('No speed test yet')));
			return;
		}

		dom.content(this.testsEl, E('table', { 'class': 'table' }, [
			E('tr', { 'class': 'tr table-titles' }, [
				E('th', { 'class': 'th' }, _('Date')), E('th', { 'class': 'th' }, _('Trigger')),
				E('th', { 'class': 'th lq-num' }, _('Download')), E('th', { 'class': 'th lq-num' }, _('Upload')),
				E('th', { 'class': 'th lq-num' }, _('% of plan')),
				E('th', { 'class': 'th lq-num' }, _('Ping')), E('th', { 'class': 'th lq-num' }, _('Jitter')),
				E('th', { 'class': 'th lq-num' }, _('Bufferbloat')),
				E('th', { 'class': 'th lq-num' }, _('CPU avg / peak core')), E('th', { 'class': 'th' }, _('Server'))
			])
		].concat(list.map(function(r) {
			var delta = (isnum(r.loaded_rtt) && isnum(r.idle_rtt)) ? r.loaded_rtt - r.idle_rtt : null,
			    low = (isnum(r.down_pct) && r.down_pct < 80) || (isnum(r.up_pct) && r.up_pct < 80);

			if (!r.ok)
				return E('tr', { 'class': 'tr' }, [
					E('td', { 'class': 'td' }, fmtDateTime(r.t)),
					E('td', { 'class': 'td' }, r.trigger == 'schedule' ? _('Scheduled') : _('Manual')),
					E('td', { 'class': 'td lq-bad', colspan: 8 }, _('Failed') + (r.error ? ': ' + r.error : ''))
				]);

			return E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td' }, fmtDateTime(r.t)),
				E('td', { 'class': 'td' }, r.trigger == 'schedule' ? _('Scheduled') : _('Manual')),
				E('td', { 'class': 'td lq-num' }, fmtMbit(r.down)),
				E('td', { 'class': 'td lq-num' }, fmtMbit(r.up)),
				E('td', { 'class': 'td lq-num' + (low ? ' lq-warn' : '') },
					(isnum(r.down_pct) || isnum(r.up_pct)) ? arrows(fmtPct(r.down_pct, 0), fmtPct(r.up_pct, 0)) : '–'),
				E('td', { 'class': 'td lq-num' }, fmtMs(r.ping)),
				E('td', { 'class': 'td lq-num' }, fmtMs(r.jitter)),
				E('td', { 'class': 'td lq-num' }, delta == null ? '–' : '+' + fmtMs(Math.max(0, delta))),
				E('td', { 'class': 'td lq-num' }, isnum(r.cpu_avg) ? fmtPct(r.cpu_avg, 0) + ' / ' + fmtPct(r.core_max, 0) : '–'),
				E('td', { 'class': 'td' }, r.server || '–')
			]);
		}))));
	},

	updateDaily: function() {
		var rows = ((this.daily || {}).rows || []).slice(-30).reverse();

		if (!rows.length) {
			dom.content(this.dailyEl, E('div', { 'class': 'lq-empty' }, _('No data collected yet for this range.')));
			return;
		}

		var ref = referenceLabels(rowLabels(rows));

		dom.content(this.dailyEl, E('table', { 'class': 'table' }, [
			E('tr', { 'class': 'tr table-titles' }, [
				E('th', { 'class': 'th' }, _('Date')),
				E('th', { 'class': 'th lq-num' }, _('Downloaded')), E('th', { 'class': 'th lq-num' }, _('Uploaded')),
				E('th', { 'class': 'th lq-num' }, _('Average speed')), E('th', { 'class': 'th lq-num' }, _('Peak speed')),
				E('th', { 'class': 'th lq-num' }, _('Uptime')), E('th', { 'class': 'th lq-num' }, _('Loss')),
				E('th', { 'class': 'th lq-num' }, _('Average RTT')), E('th', { 'class': 'th lq-num' }, _('RTT p95')),
				E('th', { 'class': 'th lq-num' }, _('DNS avg / failed')),
				E('th', { 'class': 'th lq-num' }, _('Errors / drops / CRC'))
			])
		].concat(rows.map(function(r) {
			var up = r.mon_s > 0 ? 100 * (1 - (r.down_s || 0) / r.mon_s) : null,
			    sent = 0, recv = 0, sum = 0,
			    p95 = histPercentile(rowsHist([ r ], ref), .95),
			    dns = rowDns(r);

			ref.forEach(function(l) {
				var p = (r.p || {})[l];

				if (p) {
					sent += p[0] || 0;
					recv += p[1] || 0;
					sum += p[2] || 0;
				}
			});

			return E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td' }, r.d || fmtDate(r.t)),
				E('td', { 'class': 'td lq-num' }, fmtBytes(r.rx)),
				E('td', { 'class': 'td lq-num' }, fmtBytes(r.tx)),
				E('td', { 'class': 'td lq-num' }, arrows(fmtRate(rowRate(r, r.rx)), fmtRate(rowRate(r, r.tx)))),
				E('td', { 'class': 'td lq-num' }, arrows(fmtRate(r.rx_peak), fmtRate(r.tx_peak))),
				E('td', { 'class': 'td lq-num ' + (isnum(up) && up < 99.9 ? 'lq-warn' : '') }, fmtPct(up)),
				E('td', { 'class': 'td lq-num' }, sent > 0 ? fmtPct(100 * (1 - recv / sent)) : '–'),
				E('td', { 'class': 'td lq-num' }, recv > 0 ? fmtMs(sum / recv) : '–'),
				E('td', { 'class': 'td lq-num' }, fmtMs(p95)),
				E('td', { 'class': 'td lq-num' }, dns ? fmtMs(dns.avg) + ' / ' + fmtPct(dns.fail, 1) : '–'),
				E('td', { 'class': 'td lq-num' }, (isnum(r.err) || isnum(r.drop) || isnum(r.crc)) ?
					(r.err || 0) + ' / ' + (r.drop || 0) + ' / ' + (r.crc || 0) : '–')
			]);
		}))));
	},

	handleSaveApply: null,
	handleSave: null,
	handleReset: null
});
