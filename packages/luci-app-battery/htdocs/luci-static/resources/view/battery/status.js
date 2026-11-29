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
 */

var dash = '\u2014';

function row(label, id, cls) {
	return '<div class="bat-row"><span class="lbl">' + label +
	       '</span><span class="val' + (cls ? ' ' + cls : '') +
	       '" id="' + id + '">' + dash + '</span></div>';
}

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

		this.bindChargeButtons();
		this.bindCurrentForm();
		this.bindLimitForm();
		this.bindLedForm();

		var self = this;
		setTimeout(function() { self.refresh(); }, 0);
		poll.add(function() { self.refresh(); }, 5);

		return this.root;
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

			'<div class="bat-hero">' +
				'<div class="bat-hero-top">' +
					'<div class="bat-hero-pct"><span id="bat-cappct">' + dash + '</span><span class="sign">%</span></div>' +
					'<div class="bat-hero-meta">' +
						'<span class="bat-pill" id="bat-status-pill"></span>' +
						'<span class="bat-pill" id="bat-charger-pill"></span>' +
						'<span class="bat-pill" id="bat-limit-pill"></span>' +
						'<span class="bat-updated">' + _('Updated') + ' <span id="bat-upd">' + dash + '</span></span>' +
					'</div>' +
				'</div>' +
				'<div class="bat-barwrap" id="bat-barwrap"><div class="bat-bar"><span id="bat-barfill" style="width:0%"></span></div></div>' +
			'</div>' +

			'<div class="bat-cols">' +

				'<fieldset class="cbi-section bat-col">' +
					'<legend>' + _('Live status') + '</legend>' +
					row(_('Battery status'), 'bat-status') +
					row(_('Health'), 'bat-health') +
					row(_('Battery voltage'), 'bat-voltage') +
					'<div class="bat-row"><span class="lbl">' + _('Battery temperature') + '</span>' +
						'<span class="val" id="bat-temp-cell"><span id="bat-temp">' + dash + '</span></span></div>' +
					row(_('Charger'), 'bat-charger') +
					row(_('Charge current'), 'bat-curr') +
					row(_('Charge enabled'), 'bat-ce') +
					row(_('Charge voltage max'), 'bat-cvmax') +
					row(_('Design capacity'), 'bat-design') +
					row(_('Full capacity'), 'bat-fullcap') +
				'</fieldset>' +

				'<fieldset class="cbi-section bat-col">' +
					'<legend>' + _('Runtime on battery') + '</legend>' +
					row(_('On battery for'), 'bat-uptime') +
					row(_('Estimated remaining'), 'bat-remain') +
					row(_('Discharge rate'), 'bat-rate') +
					row(_('Estimated full runtime'), 'bat-full') +
					row(_('Estimated time to full'), 'bat-chgfull') +
					'<div class="bat-row"><span class="lbl">' + _('Session start') + '</span>' +
						'<span class="val" id="bat-startcell">' + dash + '</span></div>' +
					row(_('Last session'), 'bat-lastsess') +
					'<p class="bat-note">' + _('The estimate is derived from the capacity drop since the charger was unplugged, because the PM8916 gauge exposes no current_now.') + '</p>' +
				'</fieldset>' +

			'</div>' +

			'<div class="bat-lower">' +

				'<fieldset class="cbi-section">' +
					'<legend>' + _('Charging control') + '</legend>' +

					'<form id="bat-charge-form" method="post" action="">' +
						'<input type="hidden" name="act" value="charge" />' +
						'<div class="bat-actions">' +
							'<button type="submit" class="cbi-button cbi-button-positive" name="val" value="1" id="bat-btn-on">' + _('Enable charging') + '</button>' +
							'<button type="submit" class="cbi-button cbi-button-negative" name="val" value="0" id="bat-btn-off">' + _('Disable charging') + '</button>' +
						'</div>' +
					'</form>' +

					'<form id="bat-curr-form" method="post" action="">' +
						'<input type="hidden" name="act" value="curr" />' +
						'<div class="cbi-value">' +
							'<label class="cbi-value-title" for="bat_cctrl">' + _('Charge current control') + '</label>' +
							'<div class="cbi-value-field">' +
								'<select id="bat_cctrl" name="cctrl">' +
									'<option value="0">' + _('Default') + '</option>' +
									'<option value="1">' + _('Custom') + '</option>' +
								'</select>' +
							'</div>' +
						'</div>' +
						'<div class="cbi-value" id="bat-currow" style="display:none">' +
							'<label class="cbi-value-title" for="bat_curr_ma">' + _('Charge current') + '</label>' +
							'<div class="cbi-value-field">' +
								'<input type="range" id="bat_curr_ma" name="curr_ma" min="90" max="1440" step="10" value="1000" />' +
								'<span id="bat_curr_val" style="margin-left:8px">1000 mA</span>' +
							'</div>' +
						'</div>' +
						'<div class="cbi-page-actions">' +
							'<button type="submit" class="cbi-button cbi-button-apply">' + _('Apply') + '</button>' +
						'</div>' +
					'</form>' +

					'<p class="bat-note">' + _('Disabling charging only clears the charger enable bit; with the charger offline the PMIC ignores it. The charge limit below re-asserts the bit on its own schedule.') + '</p>' +
				'</fieldset>' +

				'<fieldset class="cbi-section">' +
					'<legend>' + _('Charge limit') + '</legend>' +

					'<form id="bat-limit-form" method="post" action="">' +
						'<input type="hidden" name="act" value="apply" />' +
						row(_('Limit state'), 'bat-lstate') +
						row(_('Top-off state'), 'bat-tstate') +
						row(_('Thermal state'), 'bat-thstate') +
						'<div class="cbi-value">' +
							'<label class="cbi-value-title" for="bat_enabled">' + _('Enabled') + '</label>' +
							'<div class="cbi-value-field">' +
								'<select id="bat_enabled" name="enabled">' +
									'<option value="1">' + _('Yes') + '</option>' +
									'<option value="0">' + _('No') + '</option>' +
								'</select>' +
							'</div>' +
						'</div>' +
						'<div class="cbi-value">' +
							'<label class="cbi-value-title" for="bat_limit">' + _('Stop charging at') + '</label>' +
							'<div class="cbi-value-field"><input id="bat_limit" type="text" name="limit" value="85" size="4" /> %</div>' +
						'</div>' +
						'<div class="cbi-value">' +
							'<label class="cbi-value-title" for="bat_resume">' + _('Resume at') + '</label>' +
							'<div class="cbi-value-field"><input id="bat_resume" type="text" name="resume" value="80" size="4" /> %</div>' +
						'</div>' +
						'<div class="cbi-value">' +
							'<label class="cbi-value-title" for="bat_trickle">' + _('Top-off trickle') + '</label>' +
							'<div class="cbi-value-field"><input id="bat_trickle" type="text" name="trickle" value="20" size="4" /> <span class="hint">' + _('minutes at 90 mA before stopping (0 = off)') + '</span></div>' +
						'</div>' +
						'<div class="cbi-value">' +
							'<label class="cbi-value-title" for="bat_tmin">' + _('Derate below') + '</label>' +
							'<div class="cbi-value-field"><input id="bat_tmin" type="text" name="temp_derate_min" value="35" size="4" /> <span class="hint">' + _('C, full current below this') + '</span></div>' +
						'</div>' +
						'<div class="cbi-value">' +
							'<label class="cbi-value-title" for="bat_tmax">' + _('Derate above') + '</label>' +
							'<div class="cbi-value-field"><input id="bat_tmax" type="text" name="temp_derate_max" value="45" size="4" /> <span class="hint">' + _('C, 90 mA floor at/above this') + '</span></div>' +
						'</div>' +
						'<div class="cbi-value">' +
							'<label class="cbi-value-title" for="bat_tstop">' + _('Stop above') + '</label>' +
							'<div class="cbi-value-field"><input id="bat_tstop" type="text" name="temp_stop" value="50" size="4" /> <span class="hint">' + _('C, disable charging (0 = off)') + '</span></div>' +
						'</div>' +
						'<div class="cbi-page-actions">' +
							'<button type="submit" class="cbi-button cbi-button-apply">' + _('Save & Apply') + '</button>' +
						'</div>' +
					'</form>' +
				'</fieldset>' +

				'<fieldset class="cbi-section">' +
					'<legend>' + _('LED power save') + '</legend>' +
					'<form id="bat-led-form" method="post" action="">' +
						'<input type="hidden" name="act" value="led_apply" />' +
						'<div class="cbi-value">' +
							'<label class="cbi-value-title" for="bat_led_enabled">' + _('Enable') + '</label>' +
							'<div class="cbi-value-field">' +
								'<input type="checkbox" id="bat_led_enabled" name="led_enabled" value="1" />' +
								'<span class="hint">' + _('unchecked: lamps always show their real state; checked: blank after the timeout on battery, stay lit on external power') + '</span>' +
							'</div>' +
						'</div>' +
						'<div class="cbi-value">' +
							'<label class="cbi-value-title" for="bat_led_time">' + _('Boot light duration') + '</label>' +
							'<div class="cbi-value-field">' +
								'<input id="bat_led_time" type="text" name="led_time" value="10" size="4" /> <span class="hint">' + _('seconds the lamps stay lit at boot') + '</span>' +
							'</div>' +
						'</div>' +
						'<div class="cbi-value">' +
							'<label class="cbi-value-title" for="bat_led_waketime">' + _('Wake light duration') + '</label>' +
							'<div class="cbi-value-field">' +
								'<input id="bat_led_waketime" type="text" name="led_waketime" value="15" size="4" /> <span class="hint">' + _('seconds the lamps stay lit after the power key') + '</span>' +
							'</div>' +
						'</div>' +
						'<div class="cbi-page-actions">' +
							'<button type="submit" class="cbi-button cbi-button-apply">' + _('Save & Apply') + '</button>' +
						'</div>' +
					'</form>' +
				'</fieldset>' +

			'</div>' +

			'<div id="bat-toast" class="bat-toast" role="status"></div>' +
			'</div>';
	},

	apply: function(d) {
		this.setText('bat-cappct', (d.cappct != null) ? String(d.cappct) : null);

		var fill = this.q('bat-barfill');
		if (fill)
			fill.style.width = (d.cappct || 0) + '%';

		var wrap = this.q('bat-barwrap');
		if (wrap && d.capclass)
			wrap.className = 'bat-barwrap ' + d.capclass;

		var sp = this.q('bat-status-pill');
		if (sp) {
			if (d.status != null)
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
		this.setText('bat-voltage', d.vnow);
		this.setVal('bat-temp', d.temp, undefined);

		var tc = this.q('bat-temp-cell');
		if (tc && d.tempclass)
			tc.className = 'val ' + d.tempclass;

		this.setVal('bat-charger', d.chgtext, d.chgclass);
		this.setText('bat-curr', d.curr);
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

		var cc = this.q('bat-cctrl');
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
		var cctrl = this.q('bat-cctrl');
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
					cctrl: self.q('bat-cctrl').value,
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
				temp_stop: self.q('bat_tstop').value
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
		t.style.background = ok ? '#2f8f45' : '#c0392b';
		t.className = 'bat-toast bat-toast-show';
		if (this.toastTimer)
			clearTimeout(this.toastTimer);
		this.toastTimer = setTimeout(function() {
			t.className = 'bat-toast';
		}, 2800);
	}
});
