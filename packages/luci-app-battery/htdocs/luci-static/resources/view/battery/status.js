'use strict';
'require view';
'require poll';

/*
 * Battery status / charge-limit dashboard.
 *
 * Client-side view: the controller exposes a JSON endpoint at
 * /admin/status/battery/data which carries both the live readings and the
 * result of a submitted action (POST).  Polling is registered through the
 * framework poll registry so the interval is torn down automatically when the
 * view is left.
 *
 * Layout: a hero (battery glyph + headline percentage + status pills + key
 * stats), then modern cards for the detail groups.  The palette is driven by
 * CSS custom properties; JS only measures the rendered background once to
 * pick light or dark so the view matches the active LuCI theme.
 */

var dash = '\u2014';

function row(label, id, cls) {
	return '<div class="bat-row"><span class="lbl">' + label +
	       '</span><span class="val' + (cls ? ' ' + cls : '') +
	       '" id="' + id + '">' + dash + '</span></div>';
}

/* A labelled hero stat cell. */
function stat(label, id) {
	return '<div class="bat-stat"><span class="k">' + label +
	       '</span><span class="val" id="' + id + '">' + dash + '</span></div>';
}

/* Card shell with a stroke icon + translated title. */
function card(iconPath, title, body) {
	return '<div class="bat-card"><div class="bat-card-hd">' +
	       '<svg viewBox="0 0 24 24" aria-hidden="true">' + iconPath + '</svg>' +
	       '<h3>' + title + '</h3></div>' +
	       '<div class="bat-card-bd">' + body + '</div></div>';
}

/* Minimal stroke icons (24x24 grid, feather-style). */
var ICON = {
	pulse: '<path d="M3 12h4l3 8 4-16 3 8h4"/>',
	clock: '<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3 2"/>',
	controls: '<path d="M4 8h9M17 8h3M4 16h3M11 16h9"/><circle cx="15" cy="8" r="2"/><circle cx="9" cy="16" r="2"/>',
	shield: '<path d="M12 3l7 3v6c0 4.4-3 7.4-7 9-4-1.6-7-4.6-7-9V6z"/><path d="M9 12l2 2 4-4"/>',
	bulb: '<path d="M9 18h6M10 21h4"/><path d="M12 3a6 6 0 0 0-4 10.5c.7.7 1 1.5 1 2.5h6c0-1 .3-1.8 1-2.5A6 6 0 0 0 12 3z"/>'
};

return view.extend({
	dataUrl: null,
	root: null,

	load: function() {
		this.dataUrl = L.url('admin/status/battery/data');

		var link = document.createElement('link');
		link.rel = 'stylesheet';
		link.href = L.resource('view/battery/status.css');
		document.head.appendChild(link);
	},

	render: function() {
		this.root = document.createElement('div');
		this.root.innerHTML = this.renderMarkup();

		this.applyTheme();
		this.setupThemeObserver();

		this.bindChargeButtons();
		this.bindCurrentForm();
		this.bindLimitForm();
		this.bindLedForm();

		var self = this;
		setTimeout(function() { self.refresh(); }, 0);
		poll.add(function() { self.refresh(); }, 5);

		return this.root;
	},

	/*
	 * applyTheme() runs once at render, but the active LuCI theme can change
	 * while the view is open (theme selector / user preference).  Watch the
	 * body's class and inline style and re-measure the palette when they
	 * change, so the page follows the theme instead of freezing on whatever
	 * theme was active at load.
	 */
	setupThemeObserver: function() {
		var self = this;
		if (this._themeObs)
			return;
		this._themeObs = new MutationObserver(function() {
			if (self._themeTimer)
				clearTimeout(self._themeTimer);
			self._themeTimer = setTimeout(function() {
				self.applyTheme();
			}, 120);
		});
		this._themeObs.observe(document.body, {
			attributes: true,
			attributeFilter: ['class', 'style']
		});
	},

	/*
	 * This page renders its own submit button per card and posts through XHR,
	 * so the generic LuCI footer (Save / Save & Apply / Reset) has nothing to
	 * act on.  Null the handlers, as the other status pages do.
	 */
	handleSaveApply: null,
	handleSave: null,
	handleReset: null,

	/*
	 * Measure the page background once and flip .bat-dark on the root when it
	 * is dark, so the CSS palette follows the active theme (material is light,
	 * BootstrapDark is dark) instead of assuming a fixed scheme.
	 */
	applyTheme: function() {
		var dark = false;
		var el = document.body;
		while (el) {
			var bg = window.getComputedStyle(el).backgroundColor;
			var m = bg && bg.match(/rgba?\((\d+),\s*(\d+),\s*(\d+)/);
			if (m && bg.indexOf('rgba(') === 0 && parseFloat(bg.split(',')[3]) > 0.01) {
				var lum = (0.2126 * m[1] + 0.7152 * m[2] + 0.0722 * m[3]) / 255;
				dark = lum < 0.5;
				break;
			}
			if (m && bg.indexOf('rgb(') === 0) {
				var l2 = (0.2126 * m[1] + 0.7152 * m[2] + 0.0722 * m[3]) / 255;
				dark = l2 < 0.5;
				break;
			}
			el = el.parentElement;
		}
		if (this.root)
			this.root.className = dark ? 'cbi-map bat-page bat-dark' : 'cbi-map bat-page';
	},

	q: function(id) {
		return this.root ? this.root.querySelector('#' + id) : null;
	},

	setText: function(id, v) {
		var n = this.q(id);
		if (n)
			n.textContent = (v == null || v === '') ? dash : v;
	},

	setVal: function(id, v, cls) {
		var n = this.q(id);
		if (!n)
			return;
		n.textContent = (v == null || v === '') ? dash : v;
		if (cls !== undefined)
			n.className = 'val' + (cls ? ' ' + cls : '');
	},

	renderMarkup: function() {
		return '' +
			'<div class="cbi-map bat-page">' +

			/* ---- hero ---- */
			'<div class="bat-hero" id="bat-hero">' +
				'<div class="bat-hero-main">' +
					'<div class="bat-ico"><span class="fill" id="bat-ico-fill"></span><span class="bolt">&#9889;</span></div>' +
					'<div class="bat-pct"><span id="bat-cappct">' + dash + '</span><span class="sign">%</span></div>' +
					'<div class="bat-hero-meta">' +
						'<span class="bat-pill" id="bat-status-pill"></span>' +
						'<span class="bat-pill" id="bat-charger-pill"></span>' +
						'<span class="bat-pill" id="bat-limit-pill"></span>' +
						'<span class="bat-updated">' + _('Updated') + ' <span id="bat-upd">' + dash + '</span></span>' +
					'</div>' +
				'</div>' +
				'<div class="bat-barwrap" id="bat-barwrap"><div class="bat-bar"><span id="bat-barfill" style="width:0%"></span></div></div>' +
				'<div class="bat-stats">' +
					stat(_('Battery temperature'), 'bat-temp') +
					stat(_('Battery voltage'), 'bat-voltage') +
					stat(_('Charge current'), 'bat-curr') +
				'</div>' +
			'</div>' +

			/* ---- detail cards ---- */
			'<div class="bat-grid">' +
				card(ICON.pulse, _('Live status'),
					row(_('Battery status'), 'bat-status') +
					row(_('Health'), 'bat-health') +
					row(_('Charger'), 'bat-charger') +
					row(_('Charge enabled'), 'bat-ce') +
					row(_('Charge voltage max'), 'bat-cvmax') +
					row(_('Design capacity'), 'bat-design') +
					row(_('Full capacity'), 'bat-fullcap')
				) +

				card(ICON.clock, _('Runtime on battery'),
					row(_('On battery for'), 'bat-uptime') +
					row(_('Estimated remaining'), 'bat-remain') +
					row(_('Discharge rate'), 'bat-rate') +
					row(_('Estimated full runtime'), 'bat-full') +
					row(_('Estimated time to full'), 'bat-chgfull') +
					'<div class="bat-row"><span class="lbl">' + _('Session start') + '</span>' +
						'<span class="val" id="bat-startcell">' + dash + '</span></div>' +
					row(_('Last session'), 'bat-lastsess') +
					'<p class="bat-note">' + _('The estimate is derived from the capacity drop since the charger was unplugged, because the PM8916 gauge exposes no current_now.') + '</p>'
				) +
			'</div>' +

			'<div class="bat-grid">' +

				card(ICON.controls, _('Charging control'),
					'<form id="bat-charge-form" method="post" action="">' +
						'<input type="hidden" name="act" value="charge" />' +
						'<div class="bat-actions">' +
							'<button type="button" class="bat-btn pos" id="bat-btn-on">' + _('Enable charging') + '</button>' +
							'<button type="button" class="bat-btn neg" id="bat-btn-off">' + _('Disable charging') + '</button>' +
						'</div>' +
					'</form>' +

					'<form id="bat-curr-form" method="post" action="">' +
						'<input type="hidden" name="act" value="curr" />' +
						'<div class="bat-field">' +
							'<span class="lbl">' + _('Charge current control') + '</span>' +
							'<div class="bat-ctl">' +
								'<select id="bat_cctrl" name="cctrl">' +
									'<option value="0">' + _('Default') + '</option>' +
									'<option value="1">' + _('Custom') + '</option>' +
								'</select>' +
							'</div>' +
						'</div>' +
						'<div class="bat-field" id="bat-currow" style="display:none">' +
							'<span class="lbl">' + _('Charge current') + '</span>' +
							'<div class="bat-ctl">' +
								'<input type="range" id="bat_curr_ma" name="curr_ma" min="90" max="1440" step="10" value="1000" />' +
								'<span class="bat-rangeval" id="bat_curr_val">1000 mA</span>' +
							'</div>' +
						'</div>' +
						'<div class="bat-actions">' +
							'<button type="submit" class="bat-btn primary">' + _('Apply') + '</button>' +
						'</div>' +
					'</form>' +

					'<p class="bat-note">' + _('Disabling charging only clears the charger enable bit; with the charger offline the PMIC ignores it. The charge limit below re-asserts the bit on its own schedule.') + '</p>'
				) +

				card(ICON.shield, _('Charge limit'),
					'<form id="bat-limit-form" method="post" action="">' +
						'<input type="hidden" name="act" value="apply" />' +
						row(_('Limit state'), 'bat-lstate') +
						row(_('Top-off state'), 'bat-tstate') +
						row(_('Thermal state'), 'bat-thstate') +
						'<div class="bat-field">' +
							'<span class="lbl">' + _('Enabled') + '</span>' +
							'<div class="bat-ctl">' +
								'<select id="bat_enabled" name="enabled">' +
									'<option value="1">' + _('Yes') + '</option>' +
									'<option value="0">' + _('No') + '</option>' +
								'</select>' +
							'</div>' +
						'</div>' +
						'<div class="bat-field">' +
							'<span class="lbl">' + _('Stop charging at') + '</span>' +
							'<div class="bat-ctl"><input id="bat_limit" type="text" name="limit" value="85" size="4" /> %</div>' +
						'</div>' +
						'<div class="bat-field">' +
							'<span class="lbl">' + _('Resume at') + '</span>' +
							'<div class="bat-ctl"><input id="bat_resume" type="text" name="resume" value="80" size="4" /> %</div>' +
						'</div>' +
						'<div class="bat-field">' +
							'<span class="lbl">' + _('Top-off trickle') + '</span>' +
							'<div class="bat-ctl"><input id="bat_trickle" type="text" name="trickle" value="20" size="4" /></div>' +
							'<span class="hint block">' + _('minutes at 90 mA before stopping (0 = off)') + '</span>' +
						'</div>' +
						'<div class="bat-field">' +
							'<span class="lbl">' + _('Derate below') + '</span>' +
							'<div class="bat-ctl"><input id="bat_tmin" type="text" name="temp_derate_min" value="35" size="4" /></div>' +
							'<span class="hint block">' + _('C, full current below this') + '</span>' +
						'</div>' +
						'<div class="bat-field">' +
							'<span class="lbl">' + _('Derate above') + '</span>' +
							'<div class="bat-ctl"><input id="bat_tmax" type="text" name="temp_derate_max" value="45" size="4" /></div>' +
							'<span class="hint block">' + _('C, 90 mA floor at/above this') + '</span>' +
						'</div>' +
						'<div class="bat-field">' +
							'<span class="lbl">' + _('Stop above') + '</span>' +
							'<div class="bat-ctl"><input id="bat_tstop" type="text" name="temp_stop" value="50" size="4" /></div>' +
							'<span class="hint block">' + _('C, disable charging (0 = off)') + '</span>' +
						'</div>' +
						'<div class="bat-field">' +
							'<span class="lbl">' + _('Adaptive current') + '</span>' +
							'<div class="bat-ctl"><input id="bat_adaptive" type="checkbox" name="adaptive" value="1" /></div>' +
							'<span class="hint block">' + _('limit charge current by VBUS and die temperature (PC USB 450 mA, charger 900 mA)') + '</span>' +
						'</div>' +
						'<div class="bat-actions">' +
							'<button type="submit" class="bat-btn primary">' + _('Save & Apply') + '</button>' +
						'</div>' +
					'</form>'
				) +

				card(ICON.bulb, _('LED power save'),
					'<form id="bat-led-form" method="post" action="">' +
						'<input type="hidden" name="act" value="led_apply" />' +
						'<div class="bat-field">' +
							'<span class="lbl">' + _('Enable') + '</span>' +
							'<div class="bat-ctl">' +
								'<span class="bat-switch"><input type="checkbox" id="bat_led_enabled" name="led_enabled" value="1" /></span>' +
							'</div>' +
							'<span class="hint block">' + _('unchecked: lamps always show their real state; checked: blank after the timeout on battery, stay lit on external power') + '</span>' +
						'</div>' +
						'<div class="bat-field">' +
							'<span class="lbl">' + _('Boot light duration') + '</span>' +
							'<div class="bat-ctl"><input id="bat_led_time" type="text" name="led_time" value="10" size="4" /></div>' +
							'<span class="hint block">' + _('seconds the lamps stay lit at boot') + '</span>' +
						'</div>' +
						'<div class="bat-field">' +
							'<span class="lbl">' + _('Wake light duration') + '</span>' +
							'<div class="bat-ctl"><input id="bat_led_waketime" type="text" name="led_waketime" value="15" size="4" /></div>' +
							'<span class="hint block">' + _('seconds the lamps stay lit after the power key') + '</span>' +
						'</div>' +
						'<div class="bat-actions">' +
							'<button type="submit" class="bat-btn primary">' + _('Save & Apply') + '</button>' +
						'</div>' +
					'</form>'
				) +

			'</div>' +

			'<div id="bat-toast" class="bat-toast" role="status"></div>' +
			'</div>';
	},

	apply: function(d) {
		this.setText('bat-cappct', (d.cappct != null) ? String(d.cappct) : null);

		var fill = this.q('bat-barfill');
		if (fill)
			fill.style.width = (d.cappct || 0) + '%';

		var ifill = this.q('bat-ico-fill');
		if (ifill)
			ifill.style.width = (d.cappct || 0) + '%';

		var wrap = this.q('bat-barwrap');
		if (wrap && d.capclass)
			wrap.className = 'bat-barwrap ' + d.capclass;

		/* charging animation on the hero glyph */
		var hero = this.q('bat-hero');
		if (hero) {
			var chg = (d.ischarging === '1');
			var cls = 'bat-hero' + (chg ? ' bat-charging' : '');
			if (hero.className !== cls)
				hero.className = cls;
		}

		/* colour the hero glyph fill with the capacity class */
		if (ifill && d.capclass)
			ifill.className = 'fill ' + d.capclass;

		var sp = this.q('bat-status-pill');
		if (sp) {
			if (d.absent === '1')
				sp.textContent = _('No battery');
			else if (d.status != null)
				sp.textContent = d.status;
			sp.className = 'bat-pill ' + (d.stclass || '');
		}

		var cp = this.q('bat-charger-pill');
		if (cp) {
			if (d.chgtext != null)
				cp.textContent = d.chgtext;
			cp.className = 'bat-pill ' + (d.chgclass || '');
		}

		var lp = this.q('bat-limit-pill');
		if (lp && d.lstate != null) {
			lp.textContent = _('Limit state') + ': ' + d.lstate;
			lp.className = 'bat-pill ' + (d.lstateclass || '');
		}

		this.setVal('bat-status', d.status, d.stclass);
		this.setVal('bat-health', d.health, undefined);
		this.setVal('bat-voltage', d.vnow, undefined);
		this.setVal('bat-temp', d.temp, d.tempclass);
		this.setVal('bat-curr', d.curr, undefined);

		this.setVal('bat-charger', d.chgtext, d.chgclass);
		this.setVal('bat-ce', d.cetext, d.ceclass);
		this.setText('bat-cvmax', d.cvmax);
		this.setText('bat-design', d.design);
		this.setText('bat-fullcap', d.fullcap);

		this.setText('bat-uptime', d.onbat ? d.uptime : _('On AC power'));
		this.setVal('bat-remain', d.remain, d.remain ? d.capclass : undefined);
		this.setText('bat-rate', d.rate);
		this.setText('bat-full', d.full);
		this.setText('bat-chgfull', d.chgfull);
		this.setText('bat-lastsess', d.lastsess);

		var sc = this.q('bat-startcell');
		if (sc) {
			if (d.starttime != null && d.startcap != null)
				sc.textContent = d.starttime + ' \u00b7 ' + d.startcap + '% \u2192 ' + d.cappct + '%';
			else if (d.onbat)
				sc.textContent = _('needs about five minutes of discharge');
			else
				sc.textContent = dash;
		}

		var ls = this.q('bat-lstate');
		if (ls && d.lstate != null) {
			ls.textContent = d.lstate;
			ls.className = 'val ' + (d.lstateclass || '');
		}

		var ts = this.q('bat-tstate');
		if (ts && d.tstate != null) {
			ts.textContent = d.tstate;
			ts.className = 'val ' + (d.tstateclass || '');
		}

		var ths = this.q('bat-thstate');
		if (ths && d.thstate != null) {
			ths.textContent = d.thstate;
			ths.className = 'val ' + (d.thstateclass || '');
		}

		var cc = this.q('bat_cctrl');
		if (cc && d.cctrl != null && cc.value !== d.cctrl)
			cc.value = d.cctrl;
		var cm = this.q('bat_curr_ma');
		if (cm && d.currma != null && cm.value !== String(d.currma))
			cm.value = d.currma;
		var cv = this.q('bat_curr_val');
		if (cv && d.currma != null)
			cv.textContent = d.currma + ' mA';
		var cr = this.q('bat-currow');
		if (cr && d.cctrl != null)
			cr.style.display = (d.cctrl === '1') ? '' : 'none';

		this.setText('bat-upd', d.updated);

		var form = this.q('bat-limit-form');
		if (!form || !form.contains(document.activeElement)) {
			var en = this.q('bat_enabled');
			if (en && d.enabled != null && en.value !== d.enabled)
				en.value = d.enabled;
			var li = this.q('bat_limit');
			if (li && d.limit != null && document.activeElement !== li)
				li.value = d.limit;
			var rs = this.q('bat_resume');
			if (rs && d.resume != null && document.activeElement !== rs)
				rs.value = d.resume;
			var ad = this.q('bat_adaptive');
			if (ad && d.adaptive != null)
				ad.checked = (d.adaptive === '1');
		}

		var le = this.q('bat_led_enabled');
		if (le && d.led_enabled != null)
			le.checked = (d.led_enabled === '1');
		var lt = this.q('bat_led_time');
		if (lt && d.led_time != null && document.activeElement !== lt)
			lt.value = d.led_time;
		var lw = this.q('bat_led_waketime');
		if (lw && d.led_waketime != null && document.activeElement !== lw)
			lw.value = d.led_waketime;

		var bOn = this.q('bat-btn-on');
		if (bOn && d.ce != null)
			bOn.className = bOn.className.replace(/\s*bat-active\b/g, '') + (d.ce === '1' ? ' bat-active' : '');
		var bOff = this.q('bat-btn-off');
		if (bOff && d.ce != null)
			bOff.className = bOff.className.replace(/\s*bat-active\b/g, '') + (d.ce === '0' ? ' bat-active' : '');

		if (d.flash)
			this.toast(d.flash, d.flashclass !== 'bat-crit');
	},

	refresh: function() {
		var self = this;
		XHR.get(this.dataUrl, null, function(x, data) {
			if (data)
				self.apply(data);
		});
	},

	post: function(data, done) {
		var self = this;
		var finished = false;
		function finish(ok) {
			if (finished)
				return;
			finished = true;
			if (done)
				done(ok);
		}
		XHR.post(this.dataUrl, data, function(x, res) {
			if (res)
				self.apply(res);
			finish(!!res);
		});
		setTimeout(function() {
			finish(false);
		}, 8000);
	},

	bindChargeButtons: function() {
		var self = this;
		function bind(id, val) {
			var b = self.q(id);
			if (!b)
				return;
			b.addEventListener('click', function(ev) {
				ev.preventDefault();
				if (b.disabled)
					return;
				b.disabled = true;
				self.post({ act: 'charge', val: val }, function(ok) {
					b.disabled = false;
					if (!ok)
						self.toast(_('Request failed'), false);
				});
			});
		}
		bind('bat-btn-on', '1');
		bind('bat-btn-off', '0');
	},

	bindCurrentForm: function() {
		var self = this;
		var cctrl = this.q('bat_cctrl');
		var currow = this.q('bat-currow');
		var cslider = this.q('bat_curr_ma');
		var cval = this.q('bat_curr_val');

		if (cctrl && currow) {
			cctrl.addEventListener('change', function() {
				currow.style.display = (cctrl.value === '1') ? '' : 'none';
			});
		}

		if (cslider && cval) {
			cslider.addEventListener('input', function() {
				cval.textContent = cslider.value + ' mA';
			});
		}

		var cform = this.q('bat-curr-form');
		if (cform) {
			cform.addEventListener('submit', function(ev) {
				ev.preventDefault();
				var btn = cform.querySelector('button[type="submit"]');
				if (btn)
					btn.disabled = true;
				self.post({
					act: 'curr',
					cctrl: self.q('bat_cctrl').value,
					curr_ma: self.q('bat_curr_ma').value
				}, function(ok) {
					if (btn)
						btn.disabled = false;
					if (!ok)
						self.toast(_('Request failed'), false);
				});
			});
		}
	},

	bindLimitForm: function() {
		var self = this;
		var lform = this.q('bat-limit-form');
		if (!lform)
			return;

		lform.addEventListener('submit', function(ev) {
			ev.preventDefault();

			var lim = parseInt(self.q('bat_limit').value, 10);
			var res = parseInt(self.q('bat_resume').value, 10);
			if (!(lim >= 1 && lim <= 100 && res >= 1 && res <= 100 && res < lim)) {
				self.toast(_('Invalid values, enter numbers between 1 and 100, resume below limit'), false);
				return;
			}

			var btn = lform.querySelector('button[type="submit"]');
			if (btn)
				btn.disabled = true;

			self.post({
				act: 'apply',
				enabled: self.q('bat_enabled').value,
				limit: lim,
				resume: res,
				trickle: self.q('bat_trickle').value,
				temp_derate_min: self.q('bat_tmin').value,
				temp_derate_max: self.q('bat_tmax').value,
				temp_stop: self.q('bat_tstop').value,
				adaptive: self.q('bat_adaptive').checked ? '1' : '0'
			}, function(ok) {
				if (btn)
					btn.disabled = false;
				if (!ok)
					self.toast(_('Request failed'), false);
			});
		});
	},

	bindLedForm: function() {
		var self = this;
		var lform = this.q('bat-led-form');
		if (!lform)
			return;

		lform.addEventListener('submit', function(ev) {
			ev.preventDefault();

			var lt = parseInt(self.q('bat_led_time').value, 10);
			if (!(lt >= 1 && lt <= 3600)) {
				self.toast(_('Invalid LED time, enter 1-3600 seconds'), false);
				return;
			}
			var lwt = parseInt(self.q('bat_led_waketime').value, 10);
			if (!(lwt >= 1 && lwt <= 3600)) {
				self.toast(_('Invalid LED wake time, enter 1-3600 seconds'), false);
				return;
			}

			var btn = lform.querySelector('button[type="submit"]');
			if (btn)
				btn.disabled = true;

			self.post({
				act: 'led_apply',
				led_enabled: self.q('bat_led_enabled').checked ? '1' : '0',
				led_time: lt,
				led_waketime: lwt
			}, function(ok) {
				if (btn)
					btn.disabled = false;
				if (!ok)
					self.toast(_('Request failed'), false);
			});
		});
	},

	toast: function(msg, ok) {
		var t = this.q('bat-toast');
		if (!t || !msg)
			return;
		t.textContent = msg;
		/* colour from the theme palette (var --ok/--crit on .bat-page) so it
		 * follows the active LuCI theme instead of fixed RGB. */
		t.className = 'bat-toast bat-toast-show ' + (ok ? 'bat-toast-ok' : 'bat-toast-err');
		if (this.toastTimer)
			clearTimeout(this.toastTimer);
		this.toastTimer = setTimeout(function() {
			t.className = 'bat-toast';
		}, 2800);
	}
});
