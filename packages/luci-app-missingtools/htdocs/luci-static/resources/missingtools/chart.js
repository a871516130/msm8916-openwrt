'use strict';
'require baseclass';
'require dom';

/* SVG charts and styles shared by the missingtools views */

var RANGE_SECONDS = { '1h': 3600, '24h': 86400, '7d': 7 * 86400, '30d': 30 * 86400, '1y': 365 * 86400 };
var SVGNS = 'http://www.w3.org/2000/svg';

var CSS = [
	'.lq { --lq-c1:#2563eb; --lq-c2:#d97706; --lq-c3:#0d9488; --lq-c4:#9333ea; --lq-c5:#db2777; --lq-c6:#65a30d;',
	'  --lq-bad:#dc2626; --lq-ok:#16a34a; --lq-warn:#d97706; --lq-grid:rgba(128,128,128,.28); --lq-line:rgba(128,128,128,.4); }',
	'@media (prefers-color-scheme: dark) { :root:not([data-darkmode="false"]) .lq {',
	'  --lq-c1:#60a5fa; --lq-c2:#fbbf24; --lq-c3:#2dd4bf; --lq-c4:#c084fc; --lq-c5:#f472b6; --lq-c6:#a3e635;',
	'  --lq-bad:#f87171; --lq-ok:#4ade80; --lq-warn:#fbbf24; } }',
	':root[data-darkmode="true"] .lq {',
	'  --lq-c1:#60a5fa; --lq-c2:#fbbf24; --lq-c3:#2dd4bf; --lq-c4:#c084fc; --lq-c5:#f472b6; --lq-c6:#a3e635;',
	'  --lq-bad:#f87171; --lq-ok:#4ade80; --lq-warn:#fbbf24; }',
	'.lq .lq-cards { display:grid; grid-template-columns:repeat(auto-fit,minmax(250px,1fr)); gap:12px; margin-bottom:1em; }',
	'.lq .lq-card { border:1px solid var(--lq-line); border-radius:6px; padding:10px 14px; min-width:0; }',
	'.lq .lq-card h3 { margin:0 0 .5em 0; padding:0; font-size:.95em; opacity:.75; font-weight:600; text-transform:none; border:0; }',
	'.lq .lq-kv { display:flex; justify-content:space-between; gap:12px; padding:2px 0; }',
	'.lq .lq-kv > span:first-child { opacity:.7; }',
	'.lq .lq-kv > span:last-child { text-align:right; font-variant-numeric:tabular-nums; }',
	'.lq .lq-big { font-size:1.6em; font-weight:600; line-height:1.2; }',
	'.lq .lq-dot { display:inline-block; width:.7em; height:.7em; border-radius:50%; margin-right:.4em; background:currentColor; }',
	'.lq .lq-ok { color:var(--lq-ok); } .lq .lq-warn { color:var(--lq-warn); } .lq .lq-bad { color:var(--lq-bad); }',
	'.lq .lq-sep { border-top:1px solid var(--lq-grid); margin:6px 0; }',
	'.lq .lq-hint { opacity:.7; font-size:.9em; margin-top:6px; }',
	'.lq .lq-sub { opacity:.7; font-size:.85em; }',
	'.lq table.lq-mini { width:100%; border-collapse:collapse; }',
	'.lq table.lq-mini th { text-align:right; font-weight:600; opacity:.7; font-size:.85em; padding:1px 0 1px 8px; }',
	'.lq table.lq-mini td { text-align:right; padding:2px 0 2px 8px; font-variant-numeric:tabular-nums; }',
	'.lq table.lq-mini th:first-child, .lq table.lq-mini td:first-child { text-align:left; padding-left:0; }',
	'.lq .lq-sw { display:inline-block; width:.9em; height:.25em; border-radius:2px; margin-right:.4em; vertical-align:middle; }',
	'.lq .lq-toolbar { display:flex; flex-wrap:wrap; gap:6px; align-items:center; margin:.5em 0; }',
	'.lq .lq-toolbar .cbi-button.lq-active { font-weight:700; text-decoration:underline; }',
	'.lq .lq-legend { display:flex; flex-wrap:wrap; gap:4px 16px; font-size:.85em; margin:2px 0 4px 0; }',
	'.lq .lq-chartbox { position:relative; margin-bottom:1.2em; }',
	'.lq .lq-chartbox h4 { margin:.4em 0 .2em 0; font-size:1em; }',
	'.lq svg.lq-svg { width:100%; height:auto; display:block; color:inherit; touch-action:pan-y; }',
	'.lq svg.lq-svg text { fill:currentColor; font-size:11px; opacity:.75; }',
	'.lq .lq-tip { position:absolute; top:28px; pointer-events:none; z-index:5; padding:6px 9px; border-radius:5px; font-size:.85em;',
	'  background:var(--background-color-high, #fff); color:var(--text-color-high, #222); border:1px solid var(--lq-line);',
	'  box-shadow:0 2px 8px rgba(0,0,0,.25); white-space:nowrap; display:none; }',
	'.lq .lq-tip b { display:block; margin-bottom:2px; }',
	'.lq .lq-empty { opacity:.65; padding:1.5em 0; text-align:center; }',
	'.lq tr.lq-ongoing td { font-weight:700; color:var(--lq-bad); }',
	'.lq .lq-tablewrap { overflow-x:auto; }',
	'.lq .lq-num { text-align:right; font-variant-numeric:tabular-nums; }',
	'.lq .lq-chips { display:flex; flex-wrap:wrap; gap:4px; align-items:center; margin:2px 0 4px 0; font-size:.85em; }',
	'.lq .lq-chips .cbi-button { padding:0 .7em; min-height:0; line-height:1.8; }',
	'.lq .lq-ramp { display:inline-block; width:5em; height:.7em; vertical-align:middle; margin:0 .4em; border:1px solid var(--lq-line);',
	'  background:linear-gradient(to right, transparent, var(--lq-c1)); }',
	'.lq details { margin-top:3px; }',
	'.lq details summary { cursor:pointer; opacity:.8; font-size:.9em; }',
	'.lq details pre { margin:3px 0 0 0; padding:4px 8px; font-size:.85em; white-space:pre-wrap; border:1px solid var(--lq-grid); border-radius:4px; background:transparent; }'
].join('\n');

function isnum(v) {
	return typeof(v) == 'number' && isFinite(v);
}

function fmtTick(t, range) {
	var d = new Date(t * 1000);

	if (range == '1y')
		return d.toLocaleDateString(undefined, { month: 'short', year: '2-digit' });

	if (range == '7d' || range == '30d')
		return d.toLocaleDateString(undefined, { day: 'numeric', month: 'short' });

	return d.toLocaleTimeString(undefined, { hour: '2-digit', minute: '2-digit' });
}

/* round axis for data up to v: a 1/2/5 step giving 3-5 intervals */
function niceScale(v) {
	if (!(v > 0))
		v = 1;

	var raw = v / 4,
	    p = Math.pow(10, Math.floor(Math.log(raw) / Math.LN10)),
	    n = raw / p,
	    step = (n <= 1 ? 1 : n <= 2 ? 2 : n <= 5 ? 5 : 10) * p;

	return { step: step, max: step * Math.ceil(v / step), digits: step >= 1 ? 0 : Math.ceil(-Math.log(step) / Math.LN10) };
}

function svgEl(name, attrs, children) {
	var el = document.createElementNS(SVGNS, name), k;

	for (k in (attrs || {}))
		if (attrs[k] != null)
			el.setAttribute(k, attrs[k]);

	(children || []).forEach(function(c) {
		el.appendChild(typeof(c) == 'string' ? document.createTextNode(c) : c);
	});

	return el;
}

/* ---------- chart ---------- */

/*
 * cfg: rows, step, range, now, yMax (data maximum) or yScale {step,max,digits}, lines[{label,color,vals,width,opacity,dash}],
 *      bars[{i,frac}], cols[{i,segs:[{v,color}]}], shades[i], marks[i], tip(i) -> { title, items:[{color,label,value}] },
 *      heat { cells[{i,b,a}], nb, ticks[{pos,label}], map(v) } replaces the numeric y axis,
 *      extra (nodes under the title), foot (nodes under the chart)
 */
function drawChart(cfg) {
	var W = 900, H = 230, ml = 56, mr = 12, mt = 10, mb = 24,
	    pw = W - ml - mr, ph = H - mt - mb,
	    rows = cfg.rows, step = cfg.step,
	    /* always show the whole range, so missing data reads as a gap */
	    t1 = Math.max(rows[rows.length - 1].t + step, cfg.now || 0),
	    t0 = Math.min(rows[0].t, t1 - (RANGE_SECONDS[cfg.range] || 0)),
	    span = t1 - t0,
	    yscale = cfg.yScale || niceScale(cfg.yMax),
	    ymax = yscale.max,
	    heat = cfg.heat,
	    X = function(t) { return ml + (t - t0) / span * pw; },
	    Y = heat ? function(v) { return mt + ph - Math.max(0, Math.min(1, heat.map(v))) * ph; }
	             : function(v) { return mt + ph - Math.min(v, ymax) / ymax * ph; },
	    svg = svgEl('svg', { 'class': 'lq-svg', viewBox: '0 0 ' + W + ' ' + H, role: 'img', 'aria-label': cfg.title }),
	    tip = E('div', { 'class': 'lq-tip' }),
	    box = E('div', { 'class': 'lq-chartbox' }),
	    i, k;

	/* shaded outage periods */
	(cfg.shades || []).forEach(function(idx) {
		svg.appendChild(svgEl('rect', {
			x: X(rows[idx].t), y: mt, width: Math.max(2, pw * step / span), height: ph,
			fill: 'var(--lq-bad)', opacity: .18
		}));
	});

	/* heat map cells, drawn under the grid */
	if (heat) {
		var cellH = ph / heat.nb, cellW = Math.max(1, pw * step / span + .5);

		heat.cells.forEach(function(c) {
			svg.appendChild(svgEl('rect', {
				x: X(rows[c.i].t), y: mt + ph - (c.b + 1) * cellH, width: cellW, height: cellH + .4,
				fill: 'var(--lq-c1)', 'fill-opacity': c.a
			}));
		});

		heat.ticks.forEach(function(tk) {
			var yy = mt + ph - tk.pos * cellH;

			svg.appendChild(svgEl('line', { x1: ml - 3, x2: ml, y1: yy, y2: yy, stroke: 'currentColor', 'stroke-opacity': .5 }));
			svg.appendChild(svgEl('text', { x: ml - 6, y: yy + 4, 'text-anchor': 'end' }, [ tk.label ]));
		});

		svg.appendChild(svgEl('rect', { x: ml, y: mt, width: pw, height: ph, fill: 'none', stroke: 'var(--lq-grid)' }));
	}

	/* grid and y axis */
	for (k = 0; !heat && k * yscale.step <= ymax + 1e-9; k++) {
		var yv = k * yscale.step, yy = Y(yv);

		svg.appendChild(svgEl('line', { x1: ml, x2: W - mr, y1: yy, y2: yy, stroke: k == 0 ? 'currentColor' : 'var(--lq-grid)', 'stroke-opacity': k == 0 ? .5 : 1, 'stroke-width': 1 }));
		svg.appendChild(svgEl('text', { x: ml - 6, y: yy + 4, 'text-anchor': 'end' }, [ yv.toFixed(yscale.digits) ]));
	}

	/* x axis ticks */
	var nt = 6;
	for (k = 0; k < nt; k++) {
		var tt = t0 + span * (k + .5) / nt, xx = X(tt);

		svg.appendChild(svgEl('line', { x1: xx, x2: xx, y1: mt + ph, y2: mt + ph + 4, stroke: 'currentColor', 'stroke-opacity': .5 }));
		svg.appendChild(svgEl('text', { x: xx, y: H - 6, 'text-anchor': 'middle' }, [ fmtTick(tt, cfg.range) ]));
	}

	/* bars along the bottom (loss) */
	var bw = Math.max(1, pw * step / span - 1);
	(cfg.bars || []).forEach(function(b) {
		var h = Math.max(2, b.frac * ph * .25);

		svg.appendChild(svgEl('rect', {
			x: X(rows[b.i].t), y: mt + ph - h, width: bw, height: h,
			fill: 'var(--lq-bad)', opacity: .75, rx: 1
		}));
	});

	/* stacked columns (errors and drops) */
	var cw = Math.max(1, pw * step / span - 1);
	(cfg.cols || []).forEach(function(c) {
		var acc = 0;

		c.segs.forEach(function(sg) {
			if (!(sg.v > 0))
				return;

			var y1 = Y(acc), y2 = Y(acc + sg.v), h = Math.max(1.5, y1 - y2);

			svg.appendChild(svgEl('rect', { x: X(rows[c.i].t), y: y1 - h, width: cw, height: h, fill: sg.color, opacity: .9 }));
			acc += sg.v;
		});
	});

	/* lines, broken at gaps */
	(cfg.lines || []).forEach(function(ln) {
		var d = '', prev = null, pts = [];

		ln.vals.forEach(function(v, idx) {
			if (!isnum(v)) {
				prev = null;
				return;
			}

			var x = X(rows[idx].t + step / 2), y = Y(v);

			if (prev == null || rows[idx].t - rows[prev].t > step * 2)
				d += 'M' + x.toFixed(1) + ' ' + y.toFixed(1);
			else
				d += 'L' + x.toFixed(1) + ' ' + y.toFixed(1);

			prev = idx;
			pts.push([ x, y ]);
		});

		if (d)
			svg.appendChild(svgEl('path', {
				d: d, fill: 'none', stroke: ln.color, 'stroke-width': ln.width || 2,
				'stroke-opacity': ln.opacity || 1, 'stroke-linejoin': 'round', 'stroke-linecap': 'round',
				'stroke-dasharray': ln.dash || null
			}));

		/* isolated points would be invisible as lines */
		if (pts.length == 1)
			svg.appendChild(svgEl('circle', { cx: pts[0][0], cy: pts[0][1], r: 3, fill: ln.color }));
	});

	/* markers (speed tests) */
	(cfg.marks || []).forEach(function(idx) {
		var x = X(rows[idx].t + step / 2);

		svg.appendChild(svgEl('path', {
			d: 'M' + (x - 5) + ' ' + (mt + 1) + 'L' + (x + 5) + ' ' + (mt + 1) + 'L' + x + ' ' + (mt + 10) + 'Z',
			fill: 'currentColor', opacity: .8
		}));
	});

	/* hover layer */
	var cross = svgEl('line', { y1: mt, y2: mt + ph, stroke: 'currentColor', 'stroke-opacity': .6, 'stroke-width': 1, visibility: 'hidden' }),
	    dots = svgEl('g', {}),
	    hit = svgEl('rect', { x: ml, y: 0, width: pw, height: H, fill: 'transparent' });

	svg.appendChild(cross);
	svg.appendChild(dots);
	svg.appendChild(hit);

	function hide() {
		cross.setAttribute('visibility', 'hidden');
		tip.style.display = 'none';
		while (dots.firstChild)
			dots.removeChild(dots.firstChild);
	}

	function show(ev) {
		var rect = svg.getBoundingClientRect();

		if (!rect.width)
			return;

		var px = (ev.clientX - rect.left) / rect.width * W,
		    t = t0 + (px - ml) / pw * span,
		    best = 0, bd = Infinity;

		for (i = 0; i < rows.length; i++) {
			var dd = Math.abs(rows[i].t + step / 2 - t);

			if (dd < bd) {
				bd = dd;
				best = i;
			}
		}

		/* no read-out over the empty part of the range */
		if (bd > step * 1.5)
			return hide();

		var x = X(rows[best].t + step / 2), info = cfg.tip(best);

		cross.setAttribute('x1', x);
		cross.setAttribute('x2', x);
		cross.setAttribute('visibility', 'visible');

		while (dots.firstChild)
			dots.removeChild(dots.firstChild);

		(cfg.lines || []).forEach(function(ln) {
			if (ln.nodot || !isnum(ln.vals[best]))
				return;

			dots.appendChild(svgEl('circle', {
				cx: x, cy: Y(ln.vals[best]), r: 4, fill: ln.color,
				stroke: 'var(--background-color-high, #fff)', 'stroke-width': 2
			}));
		});

		dom.content(tip, [
			E('b', {}, info.title),
			info.items.map(function(it) {
				return E('div', {}, [
					E('span', { 'class': 'lq-sw', style: 'background:' + it.color }),
					it.label + ': ' + it.value
				]);
			})
		]);

		tip.style.display = 'block';

		var frac = x / W, bw2 = box.clientWidth;
		if (frac > .55)
			tip.style.left = Math.max(0, frac * bw2 - tip.offsetWidth - 12) + 'px';
		else
			tip.style.left = Math.min(bw2 - tip.offsetWidth, frac * bw2 + 12) + 'px';
	}

	hit.addEventListener('pointermove', show);
	hit.addEventListener('pointerdown', show);
	hit.addEventListener('pointerleave', hide);

	var legend = E('div', { 'class': 'lq-legend' }, (cfg.legend || []).map(function(it) {
		return E('span', {}, [ E('span', { 'class': 'lq-sw', style: 'background:' + it.color + (it.faint ? ';opacity:.45' : '') }), it.label ]);
	}));

	dom.content(box, [ E('h4', {}, cfg.title), cfg.extra || '', legend, svg, tip, cfg.foot || '' ]);

	return box;
}

return baseclass.extend({
	CSS: CSS,
	isnum: isnum,
	svgEl: svgEl,
	drawChart: drawChart
});
