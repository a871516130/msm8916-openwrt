'use strict';
'require view';
'require form';
'require fs';
'require uci';
'require ui';
'require poll';

function api(path) {
	return fetch('/cgi-bin/dongie-api?path=' + encodeURIComponent(path) + '&_=' + Date.now(), {
		credentials: 'same-origin'
	}).then(function (r) {
		if (!r.ok)
			throw new Error('HTTP ' + r.status);
		return r.json();
	});
}

function row(label, value) {
	return E('div', { 'class': 'cbi-value' }, [
		E('label', { 'class': 'cbi-value-title' }, label),
		E('div', { 'class': 'cbi-value-field' }, value)
	]);
}

function badge(ok, text) {
	return E('strong', { 'style': 'color:' + (ok ? '#2e7d32' : '#c62828') }, text);
}

function statusCard() {
	var card = E('div', { 'class': 'cbi-section' }, [
		E('h3', {}, _('IMS 运行状态')),
		E('div', { id: 'dongie-ims-status-body' }, _('正在读取...'))
	]);

	function render() {
		var body = card.querySelector('#dongie-ims-status-body');
		if (!body)
			return;

		Promise.all([
			api('/v1/status').catch(function (e) { return { error: String(e) }; }),
			api('/v1/sip').catch(function (e) { return { error: String(e) }; }),
			api('/v1/calls').catch(function (e) { return { error: String(e) }; }),
			api('/v1/messages').catch(function (e) { return { error: String(e) }; })
		]).then(function (res) {
			var st = res[0], sip = res[1], calls = res[2], msgs = res[3];
			var rows = [];

			if (st.error) {
				rows.push(row(_('状态'), badge(false, _('服务未运行或无法读取'))));
				body.innerHTML = '';
				body.appendChild(E('div', {}, rows));
				return;
			}

			rows.push(row(_('IMS 注册'), badge(!!st.registered,
				st.registered ? _('已注册') : (st.status || _('未注册')))));
			rows.push(row(_('接入方式'), E('span', {}, st.access || '-')));
			rows.push(row(_('模式'), E('span', {}, st.mode || '-')));
			rows.push(row(_('本机号码 / 公网身份'), E('code', {}, st.msisdn || '-')));
			rows.push(row(_('内网 IP'), E('code', {}, st.inner_ip || '-')));
			rows.push(row(_('P-CSCF'), E('code', {}, (st.pcscf || []).join(', ') || '-')));
			rows.push(row(_('注册次数'), E('span', {}, String(st.registrations || 0))));
			rows.push(row(_('最近错误'), E('span', {}, st.last_error || '-')));
			rows.push(row(_('SIP 服务器'), badge(!!sip.listening,
				sip.listening ? _('监听端口 %s').format(sip.port || '5060') : _('未启动'))));
			if (sip.apps && sip.apps.length)
				rows.push(row(_('已注册分机'), E('code', {}, sip.apps.map(function (a) {
					return a.user + ' (' + a.addr + ')';
				}).join(', '))));

			var clist = calls.calls || [];
			if (clist.length) {
				var crows = clist.slice(0, 8).map(function (c) {
					return E('li', {}, [
						E('span', {}, (c.dir || '') + ' ' + (c.from || '') + ' · ' +
							(c.state || '') + (c.codec ? ' · ' + c.codec : '') +
							(c.ended_at ? ' · ' + c.ended_at : ''))
					]);
				});
				rows.push(row(_('最近通话'), E('ul', { 'style': 'margin:0;padding-left:18px' }, crows)));
			}

			var mlist = msgs.messages || [];
			if (mlist.length) {
				var mrows = mlist.slice(-5).reverse().map(function (m) {
					return E('li', {}, E('span', {}, (m.from || '') + ': ' + (m.text || '')));
				});
				rows.push(row(_('IMS 短信'), E('ul', { 'style': 'margin:0;padding-left:18px' }, mrows)));
			}

			body.innerHTML = '';
			body.appendChild(E('div', {}, rows));
		});
	}

	poll.add(render, 10);
	render();
	return card;
}

return view.extend({
	render: function () {
		var m, s;

		m = new form.Map('dongie-ims', _('VoLTE / IMS'),
			_('基于用户态 IMS 的 VoLTE 通话与内置 SIP 服务端，供手机 SIP 客户端注册接打。'));

		s = m.section(form.NamedSection, 'main', 'dongie-ims', _('服务配置'));

		s.option(form.Flag, 'enabled', _('启用服务'))
			.description(_('开机自动启动 dongie-ims 并注册 IMS。'));

		s.option(form.ListValue, 'mode', _('接入模式'))
			.value('volte', _('VoLTE（推荐，当前可用）'))
			.value('vowifi', _('VoWiFi'))
			.value('volte+vowifi', _('VoLTE 优先，失败回退 VoWiFi'))
			.value('vowifi+volte', _('VoWiFi 优先，失败回退 VoLTE'));

		s.option(form.Value, 'volte_iface', _('VoLTE 网卡'))
			.description(_('固定为 wwan1，避免与 wwan0 主上行竞争。'));

		s.option(form.ListValue, 'volte_pdn_type', _('IMS PDN 地址族'))
			.value('ipv4v6', _('双栈 ipv4v6（自动回退）'))
			.value('ipv4', _('仅 IPv4'))
			.value('ipv6', _('仅 IPv6'));

		s.option(form.Flag, 'sip_enabled', _('启用内置 SIP 服务端'))
			.description(_('供手机 SIP 客户端注册接打，realm 为 dongie，digest MD5。'));
		s.option(form.Value, 'sip_port', _('SIP 监听端口'));
		s.option(form.Value, 'sip_user', _('SIP 账号'));
		s.option(form.Value, 'sip_password', _('SIP 密码'))
			.password(true);
		s.option(form.Value, 'sip_allow', _('SIP 允许网段'))
			.description(_('允许访问 SIP 服务的客户端 CIDR，例如 192.168.1.0/24。'));

		s.option(form.ListValue, 'on_call', _('来电策略'))
			.value('ring', _('振铃'))
			.value('reject', _('忙线拒绝 (486)'));
		s.option(form.ListValue, 'log_level', _('日志级别'))
			.value('debug', 'debug')
			.value('info', 'info')
			.value('warn', 'warn')
			.value('error', 'error');

		return Promise.all([ m.render() ]).then(function (nodes) {
			var container = E('div', {}, [ statusCard() ].concat(nodes));

			container.appendChild(E('div', { 'class': 'cbi-section' }, [
				E('h3', {}, _('操作')),
				E('div', { 'class': 'cbi-value' }, [
					E('div', { 'class': 'cbi-value-field' }, [
						E('button', {
							'class': 'btn',
							'click': function () {
								return ui.showModal(_('重启服务'), [
									E('p', {}, _('重启 dongie-ims 会中断当前 VoLTE 通话，确定继续？')),
									E('div', { 'class': 'right' }, [
										E('button', {
											'class': 'btn',
											'click': ui.hideModal
										}, _('取消')),
										' ',
										E('button', {
											'class': 'btn danger',
											'click': function () {
												return fs.exec('/etc/init.d/dongie-ims', [ 'restart' ])
													.then(function () {
														ui.hideModal();
														ui.showNotice(_('服务已重启'));
													})
													.catch(function (e) {
														ui.showAlert(_('重启失败'), String(e));
													});
											}
										}, _('重启'))
									])
								]);
							}
						}, _('重启 IMS 服务'))
					])
				])
			]));

			return container;
		});
	}
});
