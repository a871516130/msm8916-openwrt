'use strict';
'require view';
'require poll';

/*
 * Cellular data plan dashboard.
 *
 * The controller exposes a JSON endpoint at /admin/status/dataplan/data which
 * carries both the live usage reading and the result of a submitted action
 * (POST).  Polling is registered through the framework poll registry so the
 * interval is torn down automatically when the view is left.
 */

var dash = '\u2014';

function fmtBytes(b) {
	if (b == null || b === '')
		return dash;
	b = Number(b);
	if (!isFinite(b) || b < 0)
		return dash;
	if (b >= 1073741824)
		return (b / 1073741824).toFixed(2) + ' GB';
	if (b >= 1048576)
		return (b / 1048576).toFixed(1) + ' MB';
	return Math.round(b / 1024) + ' KB';
}

return view.extend({
	dataUrl: null,
	root: null,

	load: function() {
		this.dataUrl = L.url('admin/status/dataplan/data');
	},

	render: function() {
		this.root = document.createElement('div');
		this.root.innerHTML = this.renderMarkup();

		this.bindPlanForm();
		this.bindReset();

		var self = this;
		setTimeout(function() { self.refresh(); }, 0);
		poll.add(function() { self.refresh(); }, 10);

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
			'<style>' +
			'.dp-wrap{max-width:680px;font-size:13px}' +
			'.dp-hero{background:#1f2430;border-radius:8px;padding:16px 18px;color:#e6e9ef;margin-bottom:14px}' +
			'.dp-hero-top{display:flex;justify-content:space-between;align-items:baseline;margin-bottom:10px}' +
			'.dp-hero-pct{font-size:34px;font-weight:600;color:#7fd6a2}' +
			'.dp-hero-pct.warn{color:#e8b339}' +
			'.dp-hero-pct.crit{color:#e06c5a}' +
			'.dp-hero-meta{text-align:right;font-size:12px;color:#aab2c0}' +
			'.dp-pill{display:inline-block;padding:2px 10px;border-radius:10px;font-size:11px;margin-left:6px;background:#2a3242;color:#aab2c0}' +
			'.dp-pill.dp-ok{background:#25402f;color:#7fd6a2}' +
			'.dp-pill.dp-warn{background:#443a1f;color:#e8b339}' +
			'.dp-pill.dp-crit{background:#4a2a24;color:#e06c5a}' +
			'.dp-barwrap{height:10px;background:#2a3242;border-radius:5px;overflow:hidden}' +
			'.dp-bar{display:block;height:100%;background:#3a8a5c;transition:width .4s}' +
			'.dp-bar.dp-warn{background:#c9a13a}' +
			'.dp-bar.dp-crit{background:#c75a45}' +
			'.dp-row{display:flex;justify-content:space-between;padding:7px 2px;border-bottom:1px solid #e8e8e8}' +
			'.dp-row .lbl{color:#666}' +
			'.dp-note{font-size:11px;color:#888;margin:10px 0 0}' +
			'.dp-toast{position:fixed;bottom:20px;right:20px;padding:10px 16px;border-radius:6px;color:#fff;opacity:0;transition:opacity .3s;pointer-events:none;z-index:1000}' +
			'.dp-toast.dp-show{opacity:1}' +
			'</style>' +

			'<div class="cbi-map dp-wrap">' +

			'<div class="dp-hero">' +
				'<div class="dp-hero-top">' +
					'<div class="dp-hero-pct" id="dp-pct">' + dash + '</div>' +
					'<div class="dp-hero-meta">' +
						'<span class="dp-pill" id="dp-state-pill"></span>' +
						'<span class="dp-pill" id="dp-cycle-pill"></span>' +
						'<div style="margin-top:4px">' + _('Used') + ' <span id="dp-used">' + dash + '</span> / <span id="dp-limit">' + dash + '</span></div>' +
					'</div>' +
				'</div>' +
				'<div class="dp-barwrap"><span class="dp-bar" id="dp-bar" style="width:0%"></span></div>' +
			'</div>' +

			'<fieldset class="cbi-section">' +
				'<legend>' + _('Plan settings') + '</legend>' +
				'<form id="dp-plan-form" method="post" action="">' +
					'<div class="cbi-value">' +
						'<label class="cbi-value-title" for="dp_enabled">' + _('Enable') + '</label>' +
						'<div class="cbi-value-field">' +
							'<input type="checkbox" id="dp_enabled" name="enabled" value="1" /> ' +
							'<span class="hint">' + _('monitor cellular usage and drop the data when the plan is exhausted') + '</span>' +
						'</div>' +
					'</div>' +
					'<div class="cbi-value">' +
						'<label class="cbi-value-title" for="dp_limit_mb">' + _('Plan size') + '</label>' +
						'<div class="cbi-value-field"><input id="dp_limit_mb" type="text" name="limit_mb" value="0" size="6" /> MiB <span class="hint">' + _('0 = monitor only, no limit') + '</span></div>' +
					'</div>' +
					'<div class="cbi-value">' +
						'<label class="cbi-value-title" for="dp_soft_pct">' + _('Warn at') + '</label>' +
						'<div class="cbi-value-field"><input id="dp_soft_pct" type="text" name="soft_pct" value="90" size="3" /> %</div>' +
					'</div>' +
					'<div class="cbi-value">' +
						'<label class="cbi-value-title" for="dp_hard_pct">' + _('Drop data at') + '</label>' +
						'<div class="cbi-value-field"><input id="dp_hard_pct" type="text" name="hard_pct" value="100" size="3" /> %</div>' +
					'</div>' +
					'<div class="cbi-value">' +
						'<label class="cbi-value-title" for="dp_cycle_day">' + _('Cycle resets on day') + '</label>' +
						'<div class="cbi-value-field"><input id="dp_cycle_day" type="text" name="cycle_day" value="1" size="3" /> <span class="hint">' + _('of each month, 1-31') + '</span></div>' +
					'</div>' +
					'<div class="cbi-value">' +
						'<label class="cbi-value-title" for="dp_iface">' + _('Interface') + '</label>' +
						'<div class="cbi-value-field"><input id="dp_iface" type="text" name="iface" value="" size="12" /> <span class="hint">' + _('empty = auto (usb0 + wwan*)') + '</span></div>' +
					'</div>' +
					'<div class="cbi-page-actions">' +
						'<button type="submit" class="cbi-button cbi-button-apply">' + _('Save & Apply') + '</button>' +
						'<button type="button" id="dp-reset" class="cbi-button">' + _('Reset usage') + '</button>' +
					'</div>' +
				'</form>' +
			'</fieldset>' +

			'<div id="dp-toast" class="dp-toast" role="status"></div>' +
			'</div>';
	},

	apply: function(d) {
		var used = d.used_bytes || 0;
		var limitMb = d.limit_mb || 0;
		var limitBytes = limitMb * 1048576;

		var pct = limitBytes > 0 ? (used / limitBytes * 100) : 0;
		pct = Math.max(0, Math.min(100, pct));

		var pctEl = this.q('dp-pct');
		if (pctEl) {
			pctEl.textContent = (limitBytes > 0) ? (pct.toFixed(1) + '%') : '—';
			pctEl.className = 'dp-hero-pct' +
				(d.limited ? ' crit' : (pct >= (d.soft_pct || 90) ? ' warn' : ''));
		}

		var bar = this.q('dp-bar');
		if (bar) {
			bar.style.width = pct + '%';
			bar.className = 'dp-bar' + (d.limited ? ' dp-crit' : (pct >= (d.soft_pct || 90) ? ' dp-warn' : ''));
		}

		this.setText('dp-used', fmtBytes(used));
		this.setText('dp-limit', limitMb > 0 ? (limitMb + ' MiB') : dash);

		var sp = this.q('dp-state-pill');
		if (sp) {
			if (d.limited) {
				sp.textContent = _('Data dropped (limit reached)');
				sp.className = 'dp-pill dp-crit';
			} else if (limitBytes > 0 && pct >= (d.soft_pct || 90)) {
				sp.textContent = _('Near limit');
				sp.className = 'dp-pill dp-warn';
			} else {
				sp.textContent = _('Within plan');
				sp.className = 'dp-pill dp-ok';
			}
		}

		var cp = this.q('dp-cycle-pill');
		if (cp) {
			if (d.cycle_start)
				cp.textContent = _('Cycle since') + ' ' + d.cycle_start;
			else
				cp.textContent = '';
		}

		// Sync the form fields without clobbering an in-progress edit.
		var f = this.q('dp_enabled');
		if (f && d.enabled != null)
			f.checked = (d.enabled === '1');
		var g = this.q('dp_limit_mb');
		if (g && d.limit_mb != null && document.activeElement !== g)
			g.value = d.limit_mb;
		var s = this.q('dp_soft_pct');
		if (s && d.soft_pct != null && document.activeElement !== s)
			s.value = d.soft_pct;
		var h = this.q('dp_hard_pct');
		if (h && d.hard_pct != null && document.activeElement !== h)
			h.value = d.hard_pct;
		var c = this.q('dp_cycle_day');
		if (c && d.cycle_day != null && document.activeElement !== c)
			c.value = d.cycle_day;
		var i = this.q('dp_iface');
		if (i && d.iface != null && document.activeElement !== i)
			i.value = d.iface;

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

	bindPlanForm: function() {
		var self = this;
		var form = this.q('dp-plan-form');
		if (!form)
			return;

		form.addEventListener('submit', function(ev) {
			ev.preventDefault();

			var limitMb = parseInt(self.q('dp_limit_mb').value, 10);
			var soft = parseInt(self.q('dp_soft_pct').value, 10);
			var hard = parseInt(self.q('dp_hard_pct').value, 10);
			var day = parseInt(self.q('dp_cycle_day').value, 10);

			if (!(limitMb >= 0)) {
				self.toast(_('Invalid plan size (MiB), enter 0 or a positive number'), false);
				return;
			}
			if (!(soft >= 1 && soft <= 100 && hard >= 1 && hard <= 100 && hard > soft)) {
				self.toast(_('Invalid thresholds: 1 <= soft_pct < hard_pct <= 100'), false);
				return;
			}
			if (!(day >= 1 && day <= 31)) {
				self.toast(_('Invalid cycle day, enter 1-31'), false);
				return;
			}

			var btn = form.querySelector('button[type="submit"]');
			if (btn)
				btn.disabled = true;

			self.post({
				act: 'apply',
				enabled: self.q('dp_enabled').checked ? '1' : '0',
				limit_mb: limitMb,
				soft_pct: soft,
				hard_pct: hard,
				cycle_day: day,
				iface: self.q('dp_iface').value.trim()
			}, function(ok) {
				if (btn)
					btn.disabled = false;
				if (!ok)
					self.toast(_('Request failed'), false);
			});
		});
	},

	bindReset: function() {
		var self = this;
		var b = this.q('dp-reset');
		if (!b)
			return;
		b.addEventListener('click', function(ev) {
			ev.preventDefault();
			if (b.disabled)
				return;
			b.disabled = true;
			self.post({ act: 'reset' }, function(ok) {
				b.disabled = false;
				if (!ok)
					self.toast(_('Request failed'), false);
			});
		});
	},

	toast: function(msg, ok) {
		var t = this.q('dp-toast');
		if (!t || !msg)
			return;
		t.textContent = msg;
		t.style.background = ok ? '#2f8f45' : '#c0392b';
		t.className = 'dp-toast dp-show';
		if (this.toastTimer)
			clearTimeout(this.toastTimer);
		var self = this;
		this.toastTimer = setTimeout(function() {
			t.className = 'dp-toast';
		}, 3000);
	}
});
