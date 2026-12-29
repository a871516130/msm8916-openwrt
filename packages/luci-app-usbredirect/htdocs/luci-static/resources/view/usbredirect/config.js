'use strict';
'require view';
'require ui';
'require fs';

function ok(text) {
	return E('strong', { 'style': 'color:#2e7d32' }, text);
}
function bad(text) {
	return E('strong', { 'style': 'color:#c62828' }, text);
}
function dim(text) {
	return E('span', { 'style': 'color:#888' }, text);
}
function mono(text) {
	return E('pre', { 'style': 'font-family:monospace;font-size:11px;margin:0' }, text);
}

function field(label, value) {
	return E('div', { 'class': 'cbi-value' }, [
		E('div', { 'class': 'cbi-value-title' }, label),
		E('div', { 'class': 'cbi-value-field' }, [ value ])
	]);
}

/* 解析 vhci status: hub port sta spd dev sockfd local_busid */
function parseVhci(statusText) {
	var rows = [];
	(statusText || '').split('\n').forEach(function (line) {
		var m = line.trim().split(/\s+/);
		if (m.length >= 6 && m[0] === 'hs' || m.length >= 6 && m[0] === 'ss') {
			rows.push(m);
		}
	});
	return rows;
}

/* 解析 usbip port 输出，取 "Port NN: ... busid -> usbip://ip:port/busid" */
function parseUsbipPort(text) {
	var rows = [];
	(text || '').split('\n').forEach(function (line) {
		var m = line.match(/Port\s+(\d+):\s*(.*)/);
		if (m)
			rows.push([ m[1], m[2] ]);
	});
	return rows;
}

return view.extend({
	load: function() {
		return Promise.all([
			L.resolveDefault(fs.exec('pgrep', [ '-f', 'op-server' ]), null),
			L.resolveDefault(fs.exec('cat', [ '/sys/devices/platform/vhci_hcd.0/status' ]), null),
			L.resolveDefault(fs.exec('/usr/sbin/usbip', [ 'port' ]), null),
			L.resolveDefault(fs.exec('tail', [ '-n', '40', '/tmp/op-server.log' ]), null),
			L.resolveDefault(fs.exec('test', [ '-d', '/sys/devices/platform/vhci_hcd.0' ]), null),
			L.resolveDefault(fs.exec('cat', [ '/tmp/op-server.status' ]), null)
		]);
	},

	render: function(data) {
		var self = this;
		var pgrepOut  = data[0] ? (data[0].stdout || '') : '';
		var vhciTxt   = data[1] ? (data[1].stdout || '') : '';
		var usbipTxt  = data[2] ? (data[2].stdout || '') : '';
		var logTxt    = data[3] ? (data[3].stdout || '') : '';
		var platTxt   = data[4] ? (data[4].stdout || '') : '';
		var statusTxt = data[5] ? (data[5].stdout || '') : '';
		/* vhci_hcd.0 是否加载：用 test -d 的返回码判断（比解析 ls 输出可靠） */
		var hasVhci   = !!(data[4] && data[4].code === 0);

		var running = pgrepOut.trim() !== '';
		var statusLine = running ? ok('运行中 (' + pgrepOut.trim().split('\n').pop() + ')')
		                         : bad('未运行');
		var vhciLine = hasVhci ? ok('vhci_hcd.0 已加载（虚拟 USB 控制器）')
		                       : bad('vhci_hcd.0 未加载（请装 kmod-usbip-client）');

		/* 剩余槽位（op-server 每 5s 写 /tmp/op-server.status，max_slots=vhci nports） */
		var remainLine = '（未知）';
		var mRem = statusTxt.match(/remaining_slots=(\d+)/);
		var mMax = statusTxt.match(/max_slots=(\d+)/);
		if (mRem)
			remainLine = ok('剩余槽位 ' + mRem[1] + '/' + (mMax ? mMax[1] : '16') + '（心跳 PONG 更新）');

		/* 模式 + relay-only 转发会话（status 文件：mode= / relay_<busid>=Di:<di> pc2:<port> pid:<pid>） */
		var mMode = statusTxt.match(/mode=(\S+)/);
		var modeVal = mMode ? mMode[1] : 'vhci';
		var isRelay = modeVal === 'relay-only';
		var relayRows = [];
		(statusTxt || '').split('\n').forEach(function(line) {
			var m = line.match(/^relay_(\S+)=Di:(\d+) pc2:(\d+) pid:(\d+)$/);
			if (m) relayRows.push([ m[1], m[2], m[3], m[4] ]);
		});
		/* 打洞会话（status：punch_<idx>=key:<key> role:<r> state:<st> peer:<ip> di:<d> rp:<p> pid:<w>） */
		var punchRows = [];
		(statusTxt || '').split('\n').forEach(function(line) {
			var m = line.match(/^punch_(\d+)=key:(\S+) role:(\S+) state:(\S+) peer:(\S+) di:(\d+) rp:(\d+) pid:(\d+)$/);
			if (m) punchRows.push([ m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8] ]);
		});
		var modeLine = isRelay ? ok('relay-only（OP 转发/打洞，不挂 vhci）')
		                       : ok('vhci（反向重定向，OP vhci 呈现设备）');

		/* vhci 端口表 */
		var vhciRows = parseVhci(vhciTxt);
		/* 设备友好名：status 文件里的 dev_<busid>=厂商 产品 vid:pid */
		var devNames = {};
		(statusTxt || '').split('\n').forEach(function(line) {
			var m = line.match(/^dev_(\S+)=(.*)$/);
			if (m) devNames[m[1]] = m[2];
		});
		/* vhci 端口表：末列 local_busid 为 '0-0' 表示空闲，否则已 attach。
		 * 设备名独立成列，每行一个"断开"按钮（按 local_busid 单独断开）。 */
		var portRows = vhciRows.map(function(r) {
			var busy = r[6] && r[6] !== '0-0';
			var name = busy ? (devNames[r[6]] || '') : '';
			var btnDetachRow = busy ? E('button', {
				'class': 'btn cbi-button cbi-button-negative',
				'style': 'padding:1px 6px;font-size:11px',
				'click': function() {
					fs.exec('/etc/init.d/usbredirect', [ 'detach_device', r[6] ]).then(function() {
						ui.addNotification(null, E('p', {}, '已请求断开设备 ' + r[6]));
						location.reload();
					});
				}
			}, '断开') : '';
			return E('tr', {}, [
				E('td', {}, r[0]),
				E('td', {}, r[1]),
				E('td', {}, r[2]),
				E('td', {}, r[3]),
				E('td', {}, r[4]),
				E('td', {}, r[5]),
				E('td', {}, busy ? ok(r[6]) : dim('-')),
				E('td', {}, name ? E('span', { 'style': 'font-size:12px;color:#555' }, name) : dim('-')),
				E('td', {}, btnDetachRow)
			]);
		});
		var portTable = E('table', { 'class': 'table', 'width': '100%' }, [
			E('thead', {}, E('tr', {}, [
				E('th', {}, 'hub'), E('th', {}, 'port'), E('th', {}, 'sta'),
				E('th', {}, 'spd'), E('th', {}, 'dev'), E('th', {}, 'sockfd'),
				E('th', {}, 'local_busid'), E('th', {}, '设备名称'), E('th', {}, '操作')
			])),
			E('tbody', {}, portRows.length ? portRows : [ E('tr', {}, E('td', { 'colspan': 9 }, dim('无端口'))) ])
		]);

		/* usbip 已导入设备 */
		var usbipRows = parseUsbipPort(usbipTxt);
		var usbipTbl = E('table', { 'class': 'table', 'width': '100%' }, [
			E('thead', {}, E('tr', {}, [
				E('th', {}, '端口'), E('th', {}, '设备')
			])),
			E('tbody', {}, usbipRows.length ? usbipRows.map(function(r) {
				return E('tr', {}, [
					E('td', {}, r[0]),
					E('td', {}, mono(r[1]))
				]);
			}) : [ E('tr', {}, E('td', { 'colspan': 2 }, dim('无已导入设备'))) ])
		]);

		/* relay-only 转发会话表（busid / PC1 Di / PC2 端口 / worker pid / 断开） */
		var relayTbl = E('table', { 'class': 'table', 'width': '100%' }, [
			E('thead', {}, E('tr', {}, [
				E('th', {}, 'busid'), E('th', {}, 'PC1 数据端口(Di)'),
				E('th', {}, 'PC2 接入端口'), E('th', {}, 'worker pid'), E('th', {}, '操作')
			])),
			E('tbody', {}, relayRows.length ? relayRows.map(function(r) {
				var busid = r[0];
				var btn = E('button', {
					'class': 'btn cbi-button cbi-button-negative',
					'style': 'padding:1px 6px;font-size:11px',
					'click': function() {
						fs.exec('/etc/init.d/usbredirect', [ 'detach_device', busid ]).then(function() {
							ui.addNotification(null, E('p', {}, '已请求断开转发 ' + busid));
							location.reload();
						});
					}
				}, '断开');
				return E('tr', {}, [
					E('td', {}, busid),
					E('td', {}, r[1]),
					E('td', {}, mono('usbip attach -r <OP_IP> -p ' + r[2] + ' -b <busid>')),
					E('td', {}, r[3]),
					E('td', {}, btn)
				]);
			}) : [ E('tr', {}, E('td', { 'colspan': 5 }, dim('无活跃转发会话'))) ])
		]);

		/* 打洞会话表（密钥配对：key / 角色 / 状态 / 对端 / PC1 Di / PC2 端口 / worker / 断开） */
		function stateCell(st) {
			if (st === 'p2p') return ok('p2p 直连');
			if (st === 'fallback') return ok('回落 OP 转发');
			if (st === 'punching') return ok('打洞中');
			return dim('等待对端');
		}
		var punchTbl = E('table', { 'class': 'table', 'width': '100%' }, [
			E('thead', {}, E('tr', {}, [
				E('th', {}, '密钥'), E('th', {}, '角色'), E('th', {}, '状态'),
				E('th', {}, '对端'), E('th', {}, 'PC1 数据端口(Di)'),
				E('th', {}, 'PC2 接入端口'), E('th', {}, 'worker pid'), E('th', {}, '操作')
			])),
			E('tbody', {}, punchRows.length ? punchRows.map(function(r) {
				var idx = r[0], key = r[1], role = r[2], st = r[3];
				var btn = E('button', {
					'class': 'btn cbi-button cbi-button-negative',
					'style': 'padding:1px 6px;font-size:11px',
					'click': function() {
						fs.exec('/etc/init.d/usbredirect', [ 'detach_key', key ]).then(function() {
							ui.addNotification(null, E('p', {}, '已请求断开打洞会话 ' + key));
							location.reload();
						});
					}
				}, '断开');
				return E('tr', {}, [
					E('td', {}, key),
					E('td', {}, role),
					E('td', {}, stateCell(st)),
					E('td', {}, r[4]),
					E('td', {}, r[5]),
					E('td', {}, r[6] === '0' ? dim('-')
					     : mono('usbip attach -r <OP_IP> -p ' + r[6] + ' -b <busid>')),
					E('td', {}, r[7]),
					E('td', {}, btn)
				]);
			}) : [ E('tr', {}, E('td', { 'colspan': 8 }, dim('无打洞会话'))) ])
		]);

		/* 操作按钮 */
		var btnStart = E('button', {
			'class': 'btn cbi-button cbi-button-positive',
			'click': function() {
				fs.exec('/etc/init.d/usbredirect', [ 'start' ]).then(function() {
					ui.addNotification(null, E('p', {}, 'op-server 启动中'));
					self.refresh();
				});
			}
		}, '启动服务');
		var btnStop = E('button', {
			'class': 'btn cbi-button cbi-button-negative',
			'click': function() {
				fs.exec('/etc/init.d/usbredirect', [ 'stop' ]).then(function() {
					ui.addNotification(null, E('p', {}, 'op-server 已停止'));
					self.refresh();
				});
			}
		}, '停止服务');
		var btnRefresh = E('button', {
			'class': 'btn cbi-button',
			'click': function() { self.refresh(); }
		}, '刷新');
		var btnDetach = E('button', {
			'class': 'btn cbi-button cbi-button-negative',
			'click': function() {
				fs.exec('/etc/init.d/usbredirect', [ 'detach_all' ]).then(function() {
					ui.addNotification(null, E('p', {}, '已通知 op-server 断开所有设备'));
					location.reload();
				});
			}
		}, '断开全部设备');

		return E('div', { 'class': 'cbi-section' }, [
			E('h3', {}, 'USB Redirect 服务'),
			E('div', { 'class': 'cbi-section-node' }, [
				field('op-server 状态', statusLine),
				field('运行模式', modeLine),
				field('虚拟控制器', vhciLine),
				field('剩余槽位', remainLine),
				field('控制端口', dim('20800')),
				E('div', { 'class': 'cbi-value' }, [
					E('div', { 'class': 'cbi-value-title' }, '操作'),
					E('div', { 'class': 'cbi-value-field' }, [ btnStart, btnStop, btnDetach, btnRefresh ])
				])
			]),

			isRelay ? E('h3', {}, '转发会话（relay-only，OP 中间人）')
			        : E('h3', {}, '虚拟 Hub 端口表（vhci_hcd.0）'),
			E('div', { 'class': 'cbi-section-node' }, [ isRelay ? relayTbl : portTable ]),

			isRelay ? E('h3', {}, '打洞会话（密钥配对，P2P 直连优先 / 回落 OP 转发）')
			        : null,
			isRelay ? E('div', { 'class': 'cbi-section-node' }, [ punchTbl ]) : null,

			isRelay ? E('h3', {}, '提示')
			        : E('h3', {}, '已导入设备（usbip port）'),
			isRelay ? E('div', { 'class': 'cbi-section-node' }, [
				dim('OP 仅作字节中转，不挂 vhci。PC1（设备端）用 pc-agent-v2 连控制通道，'
				    + 'PC2（消费端）用 usbip attach -r <OP_IP> -p <上表 PC2 端口> -b <busid> 接入。')
			]) : E('div', { 'class': 'cbi-section-node' }, [ usbipTbl ]),

			E('h3', {}, '日志（/tmp/op-server.log 尾部）'),
			E('div', { 'class': 'cbi-section-node' }, [ mono(logTxt || dim('（空）')) ])
		]);
	}
});
