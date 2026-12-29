'use strict';
/* LuCI 配置页：弱电资产台账 (asset-ledger)
 * 依赖 C 包 asset-ledger（提供 /usr/sbin/asset-ledger、/etc/init.d/asset-ledger、
 * /etc/config/asset-ledger）。本页只改 uci 配置 + 重启服务 + 跳转到台账界面。
 */
'require view';
'require form';
'require uci';
'require fs';
'require rpc';
'require ui';

/* rpcd 的 uci.changes 返回本会话对该配置的未提交更改（提交后为 {}） */
var callUciChanges = rpc.declare({
	object: 'uci',
	method: 'changes',
	params: [ 'config' ],
	expect: {}
});

function currentUrl() {
	var host = (window.location.hostname || '192.168.1.1').replace(/[^0-9A-Za-z.:\-]/g, '');
	var port = uci.get('asset-ledger', 'main', 'port') || '8080';
	return 'http://%s:%s/'.format(host, port);
}

return view.extend({
	load: function() {
		return uci.load('asset-ledger');
	},

	render: function() {
		var m, s, o;

		m = new form.Map('asset-ledger', _('资产台账'),
			_('弱电资产台账服务（C + SQLite，前端内嵌于二进制）。' +
			  '启用后可通过下方地址打开台账界面，进行设备/链路/机柜登记与 CSV 导入导出。'));

		s = m.section(form.TypedSection, 'asset-ledger', _('服务设置'),
			_('监听地址与端口需与防火墙放行规则一致；修改后点「保存并应用」会自动重启服务。'));
		s.anonymous = true;
		s.addremove = false;

		o = s.option(form.Flag, 'enabled', _('启用'),
			_('关闭后服务不再随开机启动，且立即停止。'));
		o.default = '1';
		o.rmempty = false;

		o = s.option(form.Value, 'listen', _('监听地址'),
			_('0.0.0.0 表示监听全部网卡；仅本机访问可填 127.0.0.1。'));
		o.datatype = 'ipaddr("nomask")';
		o.placeholder = '0.0.0.0';
		o.default = '0.0.0.0';

		o = s.option(form.Value, 'port', _('监听端口'));
		o.datatype = 'port';
		o.placeholder = '8080';
		o.default = '8080';

		o = s.option(form.Value, 'db', _('数据库路径'),
			_('SQLite 数据库文件；目录不存在时启动时自动创建。' +
			  '备份请用「导出」或直接复制本文件（含 -wal/-shm 时需一并处理）。'));
		o.placeholder = '/etc/asset-ledger/asset-ledger.db';
		o.default = '/etc/asset-ledger/asset-ledger.db';
		o.rmempty = false;

		o = s.option(form.DummyValue, '_url', _('台账界面'));
		o.rawhtml = true;
		o.cfgvalue = function() {
			var url = currentUrl();
			return '<a href="%s" target="_blank" rel="noopener">%s</a>'.format(url, url);
		};

		o = s.option(form.Button, '_open', _('打开'));
		o.inputtitle = _('打开台账界面');
		o.inputstyle = 'positive';
		o.onclick = function() {
			window.open(currentUrl(), '_blank', 'noopener');
		};

		return m.render();
	},

	/* 等待 rpcd 侧本配置的未提交更改清空（= uci 已提交落盘） */
	waitUciCommitted: function(timeout) {
		var deadline = Date.now() + (timeout || 20000);

		return new Promise(function(resolve) {
			(function tick() {
				callUciChanges('asset-ledger').then(function(changes) {
					if (!changes || Object.keys(changes).length === 0)
						return resolve(true);
					if (Date.now() >= deadline)
						return resolve(false);
					window.setTimeout(tick, 400);
				}).catch(function() { resolve(false); });
			})();
		});
	},

	/* 保存 + 应用后重启服务。
	 * 注意：ui.changes.apply() 是即发即忘（内部 request.request，不返回 Promise），
	 * 直接 .then(restart) 会在 uci 提交之前就重启，导致新配置不生效（实测端口改动不生效）。
	 * 因此先等提交完成（uci.changes 为空），再显式 restart。 */
	handleSaveApply: function(ev, mode) {
		var self = this;
		var disabled = false;

		return this.handleSave(ev).then(function() {
			disabled = (uci.get('asset-ledger', 'main', 'enabled') === '0');
			ui.changes.apply(mode == '0');

			return self.waitUciCommitted(20000).then(function(ok) {
				if (!ok)
					throw new Error(_('等待配置提交超时，未重启服务；请稍后手动执行 /etc/init.d/asset-ledger restart。'));
				return L.resolveDefault(fs.exec('/etc/init.d/asset-ledger', [ 'restart' ]), {});
			});
		}).then(function(res) {
			if (res && res.code)
				throw new Error(_('服务重启失败（exit %d）：%s')
					.format(res.code, (res.stderr || res.stdout || '').trim()));
			ui.addNotification(null, E('p', disabled
				? _('配置已应用，资产台账服务已停止（「启用」未勾选）。')
				: _('配置已应用，资产台账服务已重启。')));
		}).catch(function(err) {
			ui.addNotification(null, E('p', _('应用配置失败：%s').format(err.message || err)), 'error');
		});
	}
});
