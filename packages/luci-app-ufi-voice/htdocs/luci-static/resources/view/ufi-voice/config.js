'use strict';
'require view';
'require form';
'require uci';
'require ui';
'require fs';

function good(text) {
	return E('strong', { 'style': 'color:#2e7d32' }, text);
}

function bad(text) {
	return E('strong', { 'style': 'color:#c62828' }, text);
}

function dim(text) {
	return E('span', { 'style': 'color:#888' }, text);
}

function field(label, value) {
	return E('div', { 'class': 'cbi-value' }, [
		E('div', { 'class': 'cbi-value-title' }, label),
		E('div', { 'class': 'cbi-value-field' }, [ value ])
	]);
}

/* Render the modem signal strength (0-100) as a phone-style signal icon:
 * four ascending bars, bottom-aligned, with the numeric percentage after it.
 * The number of lit bars follows the strength and the colour shifts from red
 * (weak) through amber to green (strong), matching how phones colour the
 * status-bar icon. */
function signalBar(pct) {
	pct = Math.max(0, Math.min(100, parseInt(pct, 10) || 0));
	var filled = pct >= 80 ? 4 : pct >= 60 ? 3 : pct >= 40 ? 2 : pct >= 20 ? 1 : 0;
	var color = pct >= 80 ? '#2e7d32' : pct >= 40 ? '#f9a825' : '#c62828';
	var bars = [];
	for (var i = 0; i < 4; i++) {
		var on = i < filled;
		bars.push(E('span', {
			'style': 'display:inline-block;width:4px;height:' + (5 + i * 3) + 'px;' +
				'margin-right:1px;vertical-align:bottom;border-radius:1px 1px 0 0;' +
				'background:' + (on ? color : '#ffffff') + ';' +
				'box-shadow:' + (on ? 'none' : 'inset 0 0 0 1px #bbbbbb') + ';'
		}));
	}
	return E('span', { 'style': 'white-space:nowrap;display:inline-flex;align-items:flex-end' }, [
		E('span', { 'style': 'display:inline-flex;align-items:flex-end' }, bars),
		' ' + pct + '%'
	]);
}

/* ---- live call status ---------------------------------------------------
 * The status script reports each ModemManager voice call (state, direction,
 * number) and the epoch when the active call started. This renders that as a
 * small live block: 空闲 when idle, otherwise per-call state (通话中/来电/呼出
 * 中/已保持/等待/已挂断), the remote number (来电号码 for an incoming call),
 * and a duration that ticks once a second. A lightweight `--calls` poll keeps
 * the block current without re-running the slow IMS/Asterisk probes. */

var _callSince = 0;
var _callActiveIds = [];

function fmtDur(sec) {
	sec = Math.max(0, Math.floor(sec));
	var m = Math.floor(sec / 60), s = sec % 60;
	return m + ':' + (s < 10 ? '0' : '') + s;
}

function callStateLabel(state) {
	var map = {
		'active':      _('In call'),
		'dialing':     _('Dialing'),
		'ringing-out': _('Ringing out'),
		'ringing-in':  _('Incoming call'),
		'held':        _('On hold'),
		'waiting':     _('Call waiting'),
		'terminated':  _('Ended')
	};
	return map[state] || state;
}

function renderCallStatus(st) {
	var calls = (st && st.call_list) ? st.call_list : [];
	_callSince = (st && st.call_active_since > 0) ? st.call_active_since : 0;
	_callActiveIds = [];

	var el = E('span', { 'id': 'ufi-call-status' });

	if (!calls.length) {
		el.appendChild(E('span', { 'style': 'color:#888' }, _('Idle')));
		return el;
	}

	calls.forEach(function(c) {
		var stl = callStateLabel(c.state);
		var color = (c.state === 'active') ? '#2e7d32'
			: (c.state === 'terminated') ? '#888' : '#c62828';
		var parts = [ E('span', { 'style': 'color:' + color + ';font-weight:600' }, stl) ];

		if (c.number)
			parts.push(' \u2014 ' + (c.direction === 'incoming' ? _('from') : _('to')) + ' ' + c.number);

		if (c.state === 'active' && _callSince > 0) {
			_callActiveIds.push(c.id);
			parts.push(' \u00b7 ' + _('Duration') + ' ');
			parts.push(E('span', { 'id': 'ufi-call-dur-' + c.id, 'class': 'ufi-call-dur' },
				fmtDur(Date.now() / 1000 - _callSince)));
		}

		el.appendChild(E('div', { 'style': 'padding:2px 0' }, parts));
	});

	return el;
}

function tickCallDuration() {
	if (!_callActiveIds.length || _callSince <= 0)
		return;
	var now = Date.now() / 1000;
	_callActiveIds.forEach(function(id) {
		var n = document.getElementById('ufi-call-dur-' + id);
		if (n) n.textContent = fmtDur(now - _callSince);
	});
}

function pollCallStatus() {
	if (pollCallStatus._busy)
		return;
	pollCallStatus._busy = true;
	L.resolveDefault(fs.exec('/usr/sbin/ufi-voice-status', [ '--calls' ]), null)
		.then(function(res) {
			var st = null;
			try {
				if (res && res.stdout)
					st = JSON.parse(res.stdout);
			}
			catch (e) {}
			var el = document.getElementById('ufi-call-status');
			if (el && st)
				el.parentNode.replaceChild(renderCallStatus(st), el);
		})
		.then(function() { pollCallStatus._busy = false; },
		      function() { pollCallStatus._busy = false; });
}

return view.extend({
	load: function() {
		return Promise.all([
			uci.load('ufivoice'),
			uci.load('network'),
			L.resolveDefault(fs.exec('/usr/sbin/ufi-voice-status', []), null),
			/* 已配对的蓝牙设备，供"耳机地址"下拉建议。bluetoothctl 退出码非零
			 * (蓝牙关闭/无适配器) 时容错为 null，页面照常渲染。 */
			L.resolveDefault(fs.exec('/usr/bin/bluetoothctl', ['devices']), null),
			/* 通话记录（data[4]）：ufi-voiced 写的 JSONL，脚本包成数组。 */
			L.resolveDefault(fs.exec('/usr/sbin/ufi-voice-calllog', []), null),
			/* 网络接口（data[5]）：供"移动网络接口"可编辑下拉。 */
			L.resolveDefault(fs.exec('ls', ['/sys/class/net']), null)
		]);
	},

	render: function(data) {
		var st = null;

		// load() 返回 Promise.all([uci.load('ufivoice'), uci.load('network'), fs.exec(...)]),
		// 所以 fs.exec 的结果在 data[2] —— 不是 data[1](那是 uci.load('network') 的返回值,
		// 没有 .stdout 字段)。取错索引会让 st 恒为 null、Registered 列恒显 "—"。
		try {
			if (data[2] && data[2].stdout)
				st = JSON.parse(data[2].stdout);
		}
		catch (e) {
			st = null;
		}

		var m, s, o;

		// 已配对的蓝牙设备（data[3] = bluetoothctl devices 的 stdout），
		// 供"耳机地址"下拉栏默认列出。格式 "Device AA:BB:CC:DD:EE:FF 名称"，
		// 去掉 ANSI 色码、去重后取 MAC + 名称。
		var paired = [];
		try {
			if (data[3] && data[3].stdout) {
				var seen = {};
				data[3].stdout.split('\n').forEach(function(line) {
					var clean = line.replace(/\x1b\[[0-9;]*m/g, '');
					var pm = clean.match(/^Device\s+([0-9A-Fa-f:]{17})\s+(.*)$/);
					if (!pm) return;
					var mac = pm[1].toUpperCase();
					if (seen[mac]) return;
					seen[mac] = true;
					paired.push({ mac: mac, name: pm[2].trim() });
				});
			}
		}
		catch (e) {
			paired = [];
		}

		// 通话记录（data[4] = ufi-voice-calllog 的 stdout，JSON 数组）。
		// 每条: { ts, dir: in|out, number, state: answered|missed|failed, dur }
		var callLog = [];
		try {
			if (data[4] && data[4].stdout)
				callLog = JSON.parse(data[4].stdout) || [];
		}
		catch (e) {
			callLog = [];
		}

		// 网络接口（data[5] = ls /sys/class/net 的 stdout），供"移动网络接口"
		// 可编辑下拉列出实际存在的接口（wwan0-7、eth0、br-lan 等）。
		var ifaces = [];
		try {
			if (data[5] && data[5].stdout) {
				data[5].stdout.split('\n').forEach(function(l) {
					l = l.trim();
					if (l) ifaces.push(l);
				});
			}
		}
		catch (e) {
			ifaces = [];
		}

		m = new form.Map('ufivoice', _('Phone'),
			_('Calls are carried by the mobile network (VoLTE) and handed to a ' +
			  'Bluetooth headset on this device. This page configures where calls ' +
			  'go and the audio path. Changes take effect as soon as they are ' +
			  'applied; a call in progress is not interrupted.'));

		/* ---------------------------------------------------------------- */
		/* Status                                                           */
		/* ---------------------------------------------------------------- */

		s = m.section(form.NamedSection, 'status', '_status');
		s.render = function() {
			var rows = [];

			if (st == null) {
				rows.push(field(_('Status helper'), bad(_('not available'))));
			}
			else {
				var mstate = st.modem_state || 'unknown';
				var modem_up = (mstate === 'registered' || mstate === 'connected');
				var modem = modem_up ? good(mstate) : bad(mstate);

				if (st.modem_operator)
					modem = E('span', {}, [
						modem, ' \u2014 ', st.modem_operator,
						st.modem_signal ? ' ' + signalBar(st.modem_signal) : '',
						st.modem_tech ? ' \u00b7 ' + st.modem_tech : ''
					]);

				rows.push(field(_('Modem'), modem));
				/* This modem's firmware does not answer the IMSA query on
				 * either transport (qrtr:// -> Internal, /dev/wwan0qmi0 ->
				 * InvalidServiceType), so "unavailable" means "we cannot
				 * know", not "VoLTE is broken". Show it neutrally instead of
				 * painting it red. */
				rows.push(field(_('IMS registration'),
					(st.ims === 'registered') ? good(st.ims) :
					(st.ims === 'not-registered') ? bad(st.ims) :
					E('span', {}, [
						dim(st.ims || _('unavailable')),
						' \u2014 ',
						_('the modem does not answer the IMS status query')
					])));

				/* The audio services live in the modem's firmware and stop
				 * answering for good if they ever time out; the kernel logs
				 * "failed -110" and only a reboot brings them back. */
				if (st.dsp === 'hung')
					rows.push(field(_('Audio DSP'), E('span', {}, [
						bad(_('not responding')),
						' \u2014 ',
						_('calls connect but carry no audio; reboot the device')
					])));

				var svcs = [];

				[
					['ufi_voiced', _('Call daemon')],
					['imsdcm', _('IMS data service')],
					['hfp_ag', _('Bluetooth HFP')]
				].forEach(function(p) {
					svcs.push(E('span', { 'style': 'margin-right:1.2em;white-space:nowrap' }, [
						p[1] + ': ',
						(st[p[0]] === 'running') ? good(_('running')) : dim(_('stopped'))
					]));
				});

				rows.push(field(_('Services'), E('span', {}, svcs)));
				rows.push(field(_('Active calls'), String(st.calls || 0)));
				rows.push(field(_('Call status'), renderCallStatus(st)));
			}

			return E('div', { 'class': 'cbi-section' }, [
				E('h3', {}, _('Status')),
				E('div', { 'class': 'cbi-section-node' }, rows)
			]);
		};

		/* ---------------------------------------------------------------- */
		/* Call control                                                     */
		/* ---------------------------------------------------------------- */

		s = m.section(form.NamedSection, 'status', '_status');
		s.render = function() {
			/* Dial / answer / hang up through ufi-voice-call (mmcli behind
			 * the scenes). On success reload so the Status section shows the
			 * new call state; on failure keep the page and report. */
			var call = function(args, label) {
				return fs.exec('/usr/sbin/ufi-voice-call', args).then(function(res) {
					if (res.code !== 0) {
						ui.addNotification(null,
							E('p', label + ': ' + (res.stderr || res.stdout || 'failed')),
							'danger');
						return;
					}
					window.location.reload();
				}).catch(function(err) {
					ui.addNotification(null, E('p', label + ': ' + (err || '')), 'danger');
				});
			};

			var num = E('input', { 'type': 'text', 'placeholder': '10086',
				'style': 'width:14em' });

			var dialBtn = E('button', { 'class': 'btn', 'click': function() {
				var v = (num.value || '').trim();
				if (!v) {
					ui.addNotification(null, E('p', _('Enter a number to dial')), 'warning');
					return;
				}
				dialBtn.disabled = true;
				call([v], _('Dial'));
			}}, _('Dial'));

			var ansBtn = E('button', { 'class': 'btn', 'click': function() {
				ansBtn.disabled = true;
				call(['--answer'], _('Answer'));
			}}, _('Answer'));

			var hangBtn = E('button', { 'class': 'btn', 'click': function() {
				hangBtn.disabled = true;
				call(['--hangup'], _('Hang up'));
			}}, _('Hang up'));

			return E('div', { 'class': 'cbi-section' }, [
				E('h3', {}, _('Call control')),
				E('div', { 'class': 'cbi-section-node' }, [
					field(_('Dial'), E('span', {}, [ num, ' ', dialBtn ])),
					field('', E('span', {}, [
						ansBtn, ' ', hangBtn,
						E('span', { 'style': 'color:#888;margin-left:1em' },
							_('Incoming calls ring on the headset; the active call is shown above.'))
					]))
				])
			]);
		};

		/* ---------------------------------------------------------------- */
		/* Call history                                                     */
		/* ---------------------------------------------------------------- */

		s = m.section(form.NamedSection, 'status', '_status');
		s.render = function() {
			var rows = [];

			var dirLabel = function(d) {
				return d === 'in' ? _('Incoming') : _('Outgoing');
			};
			var stateLabel = function(sv) {
				if (sv === 'answered') return good(_('Answered'));
				if (sv === 'missed') return bad(_('Missed'));
				return bad(_('Failed'));     // outgoing, never connected
			};

			if (!callLog.length) {
				rows.push(field(_('Call history'), dim(_('no calls'))));
			}
			else {
				/* newest first: the log is append-order, so show it reversed */
				var head = E('tr', {}, [
					E('th', {}, _('Time')),
					E('th', {}, _('Direction')),
					E('th', {}, _('Number')),
					E('th', {}, _('State')),
					E('th', {}, _('Duration'))
				]);
				var body = callLog.slice().reverse().map(function(c) {
					return E('tr', {}, [
						E('td', {}, c.ts || ''),
						E('td', {}, dirLabel(c.dir)),
						E('td', {}, c.number || ''),
						E('td', {}, stateLabel(c.state)),
						E('td', {}, c.dur ? (c.dur + 's') : '\u2014')
					]);
				});
				rows.push(E('table', { 'class': 'table', 'style': 'width:100%' },
					[head].concat(body)));
			}

			var clearBtn = E('button', { 'class': 'btn', 'click': function() {
				clearBtn.disabled = true;
				fs.exec('/usr/sbin/ufi-voice-calllog', ['clear']).then(function() {
					window.location.reload();
				}).catch(function() {
					clearBtn.disabled = false;
				});
			}}, _('Clear'));

			return E('div', { 'class': 'cbi-section' }, [
				E('h3', {}, _('Call history')),
				E('div', { 'class': 'cbi-section-node' }, rows),
				E('div', { 'style': 'margin-top:8px' }, [ clearBtn ])
			]);
		};

		/* ---------------------------------------------------------------- */
		/* Service                                                          */
		/* ---------------------------------------------------------------- */

		s = m.section(form.NamedSection, 'main', 'ufivoice', _('Service'));

		o = s.option(form.Flag, 'volte', _('Run the IMS data service'),
			_('Lets the modem register for VoLTE. Without it the modem has no IMS ' +
			  'data connection and calls fall back to the circuit-switched network ' +
			  '(which this device does not have on 4G).'));
		o.default = '1';
		o.rmempty = false;

		o = s.option(form.ListValue, 'mode', _('Where calls go'));
		o.value('bt', _('Bluetooth headset'));
		o.value('none', _('Answer on the device, no audio routing'));
		o.default = 'bt';
		o.rmempty = false;

		o = s.option(form.Value, 'autoanswer', _('Auto-answer after (seconds)'),
			_('0 never answers by itself.'));
		o.datatype = 'range(0,60)';
		o.placeholder = '0';

		o = s.option(form.Flag, 'manage_answer', _('Manage auto-answer'),
			_('Stops the ModemManager auto-answer service while this daemon runs, ' +
			  'so the two cannot both answer a call.'));

		/* ---------------------------------------------------------------- */
		/* Notifications                                                    */
		/* ---------------------------------------------------------------- */

		s = m.section(form.NamedSection, 'main', 'ufivoice', _('Incoming call notifications'),
			_('A phone that is asleep (or an app suspended by the system) misses ' +
			  'the ring; a push notification wakes it so the call can be picked up ' +
			  'on the headset. Messages are sent through ntfy, which needs no ' +
			  'account.'));

		o = s.option(form.Flag, 'notify', _('Send a notification'),
			_('Sends one message per incoming call, with the caller\'s number.'));
		o.default = '0';
		o.rmempty = false;

		o = s.option(form.Value, 'ntfy_url', _('ntfy server'),
			_('The server to post to. Use https://ntfy.sh, or your own if you run one.'));
		o.placeholder = 'https://ntfy.sh';
		o.depends('notify', '1');

		o = s.option(form.Value, 'ntfy_topic', _('Topic'),
			_('The topic your phone subscribes to in the ntfy app. Anyone who knows ' +
			  'it can read the messages, so pick something unguessable.'));
		o.placeholder = 'ufi-7f3c9a1e';
		o.depends('notify', '1');

		o = s.option(form.Value, 'ntfy_token', _('Access token'),
			_('Only for a server with access control. Left empty, no token is sent.'));
		o.password = true;
		o.depends('notify', '1');

		o = s.option(form.Value, 'ntfy_click', _('Open on tap'),
			_('A link to open when the notification is tapped, instead of the ntfy ' +
			  'app. Leave empty to keep opening the ntfy app.'));
		o.placeholder = 'https://';
		o.depends('notify', '1');

		o = s.option(form.Value, 'ntfy_password', _('Topic password'),
			_('Encrypts the message end to end, so the server only stores ' +
			  'ciphertext. Set the same password on the topic in the app ' +
			  '(topic menu, End-to-end encryption). Left empty, the message is ' +
			  'sent in the clear and anyone who knows the topic can read it.'));
		o.password = true;
		o.depends('notify', '1');

		/* ---------------------------------------------------------------- */
		/* Bluetooth                                                        */
		/* ---------------------------------------------------------------- */

		s = m.section(form.NamedSection, 'main', 'ufivoice', _('Bluetooth headset'));

		/* 耳机地址：可编辑下拉栏。已配对设备(bluetoothctl devices)作为候选，
		 * 用户可点选，也可手输任意 MAC。form.Value 一旦有 choices 就渲染成
		 * ui.Combobox(create:true, 允许自定义值)；无配对设备时退化为文本框。 */
		var bt_desc = _('MAC address of the headset to connect to, e.g. ' +
			'00:11:22:33:44:55. Pick a paired device from the list or type the ' +
			'address manually; pair it first with bluetoothctl.');
		if (!paired.length)
			bt_desc += ' ' + _('No paired Bluetooth device was found on this device.');

		o = s.option(form.Value, 'bt_headset', _('Headset address'), bt_desc);
		o.placeholder = '00:11:22:33:44:55';

		/* 可编辑下拉：有 choices 时 form.Value 渲染成 ui.Combobox(create:true)，
		 * 既可选已配对设备也可手输任意 MAC。为让"无配对设备"时也渲染成下拉，
		 * 至少提供一项（当前配置值或占位）。 */
		var added = {};
		paired.forEach(function(d) {
			o.value(d.mac, d.name + ' (' + d.mac + ')');
			added[d.mac] = true;
		});
		/* 未设置 bt_headset 时，ufi-voiced 回退到第一个已配对设备；这里让下拉
		 * 默认选中它，直接显示已配对耳机的名称和地址（而非占位符）。 */
		if (!uci.get('ufivoice', 'main', 'bt_headset') && paired.length)
			o.default = paired[0].mac;
		var curMac = (uci.get('ufivoice', 'main', 'bt_headset') || '').toUpperCase();
		if (curMac && !added[curMac]) {
			o.value(curMac, curMac + ' (' + _('current') + ')');
			added[curMac] = true;
		}
		if (!added[''])
			o.value('', _('\u2014 type a MAC address \u2014'));

		o = s.option(form.Value, 'bt_reconnect_max', _('Reconnect backoff (seconds)'),
			_('How long to keep paging a disconnected headset, doubling from 60 s. ' +
			  'Each page briefly blinds the Wi-Fi station (shared 2.4 GHz radio). ' +
			  '0 never pages.'));
		o.datatype = 'range(0,3600)';
		o.placeholder = '900';

		/* ---------------------------------------------------------------- */
		/* Advanced                                                         */
		/* ---------------------------------------------------------------- */

		s = m.section(form.NamedSection, 'main', 'ufivoice', _('Advanced'));

		o = s.option(form.ListValue, 'session', _('Voice session'),
			_('DSP voice path used for call audio. Auto picks VoLTE while IMS is ' +
			  'registered and the circuit-switched session otherwise.'));
		o.value('auto', _('Auto'));
		o.value('volte', _('VoLTE'));
		o.value('cs', _('Circuit switched'));
		o.default = 'auto';

		o = s.option(form.Value, 'wan_iface', _('Mobile interface'),
			_('netifd interface of the mobile data connection. Pick an interface ' +
			  'or type one.'));
		o.placeholder = 'modem';
		/* 可编辑下拉：列出实际接口 + 常用名 modem，create:true 可手输。 */
		var wan_seen = {};
		ifaces.forEach(function(i) {
			if (wan_seen[i]) return;
			wan_seen[i] = true;
			o.value(i, i);
		});
		if (!wan_seen['modem'])
			o.value('modem', 'modem');

		o = s.option(form.Value, 'ims_kick_after', _('Restart IMS after (seconds)'),
			_('Restarts the IMS data service when IMS has had no connection for this ' +
			  'long, doubling up to one hour while that does not help. 0 never.'));
		o.datatype = 'range(0,3600)';
		o.placeholder = '180';

		/* ---------------------------------------------------------------- */
		/* Apply                                                            */
		/* ---------------------------------------------------------------- */

		/* The JS form API has no on_after_commit hook, so the page footer
		 * button is overridden: save, commit, apply the changes (ufi-voice-apply),
		 * then reload the page.
		 *
		 * The commit is a "checked" apply, which rolls back unless it is
		 * confirmed within a few seconds; confirm it before reloading, or
		 * the page reload would cancel the rollback timer's confirmation
		 * and the changes would be reverted behind the user's back. */
		this.handleSaveApply = function(ev, mode) {
			return this.handleSave(ev).then(function() {
				return uci.apply();
			}).catch(function(err) {
				/* rpcd answers uci/apply with "No data received" when the
				 * save already committed the section, so there is nothing
				 * left for apply to do. The configuration is on disk, so
				 * carry on instead of reporting a failure that did not
				 * happen. Anything else is a real error. */
				if (String(err).indexOf('No data') === -1)
					throw err;
			}).then(function() {
				return new Promise(function(resolve) {
					window.setTimeout(resolve, 2000);
				});
			}).then(function() {
				return L.resolveDefault(uci.callConfirm(), null);
			}).then(function() {
				return fs.exec('/usr/sbin/ufi-voice-apply', []);
			}).then(function() {
				window.location.reload();
			}).catch(function(err) {
				ui.addNotification(null,
					E('p', _('Saved, but applying failed: ') + (err || '')),
					'danger');
			});
		};

		var node = m.render();

		/* Live call status: refresh the block every few seconds with the cheap
		 * `--calls` probe and tick the duration once a second between refreshes.
		 * Started after the form is in the DOM. */
		window.setTimeout(function() {
			pollCallStatus();
			setInterval(pollCallStatus, 5000);
			setInterval(tickCallDuration, 1000);
		}, 300);

		return node;
	}
});
