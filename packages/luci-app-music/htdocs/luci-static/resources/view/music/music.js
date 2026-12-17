'use strict';

'require view';
'require ui';
'require rpc';
'require poll';
'require dom';

const getStatus = rpc.declare({
	object: 'luci.music',
	method: 'status',
	expect: { '': {} }
});

const getProgress = rpc.declare({
	object: 'luci.music',
	method: 'progress',
	expect: { '': {} }
});

const getDir = rpc.declare({
	object: 'luci.music',
	method: 'browse',
	expect: { '': {} },
	params: ['path']
});

const playPath = rpc.declare({
	object: 'luci.music',
	method: 'play',
	expect: { '': {} },
	params: ['path', 'all']
});

const pausePlay = rpc.declare({
	object: 'luci.music',
	method: 'pause',
	expect: { '': {} }
});

const resumePlay = rpc.declare({
	object: 'luci.music',
	method: 'resume',
	expect: { '': {} }
});

const stopPlay = rpc.declare({
	object: 'luci.music',
	method: 'stop',
	expect: { '': {} }
});

const setVolume = rpc.declare({
	object: 'luci.music',
	method: 'volume',
	expect: { '': {} },
	params: ['volume']
});

const seekTo = rpc.declare({
	object: 'luci.music',
	method: 'seek',
	expect: { '': {} },
	params: ['seconds']
});

const setMode = rpc.declare({
	object: 'luci.music',
	method: 'mode',
	expect: { '': {} },
	params: ['mode']
});

/* view-local state (not part of the RPC result) */
const st = {
	dir: '/root',
	listing: {},
	status: {},
	prog: {},
	source: 'local',
	url: '',
	dragging: false
};

let redraw = () => {};
let lastSig = '';

/* the page is polled, so only rebuild when something actually changed */
const signature = () => {
	const s = st.status || {};
	const p = st.prog || {};
	const v = s.volume || {};
	return [
		p.state,
		Math.round(Number(p.position) || 0),
		Math.round(Number(p.duration) || 0),
		p.file,
		s.mode,
		v.left,
		v.right,
		(st.listing || {}).path,
		st.source
	].join('/');
};

const maybeRedraw = () => {
	if (st.dragging || is_range_active())
		return;
	const s = signature();
	if (s === lastSig)
		return;
	lastSig = s;
	redraw();
};

const is_range_active = () => {
	const a = document.activeElement;
	return !!(a && a.type === 'range');
};

const refreshStatus = () => getStatus().then((s) => {
	st.status = s || {};
	maybeRedraw();
}, () => {});

const refreshProgress = () => getProgress().then((p) => {
	st.prog = p || {};
	maybeRedraw();
}, () => {});

const human_size = (n) => {
	const v = Number(n) || 0;
	if (v < 1024)
		return v + ' B';
	if (v < 1024 * 1024)
		return (v / 1024).toFixed(1) + ' KB';
	return (v / 1024 / 1024).toFixed(2) + ' MB';
};

const basename = (p) => {
	const s = String(p || '');
	const i = s.lastIndexOf('/');
	return i >= 0 ? s.substring(i + 1) : s;
};

const fmt_time = (sec) => {
	const t = Math.max(0, Math.floor(Number(sec) || 0));
	const m = Math.floor(t / 60);
	const r = t % 60;
	return m + ':' + (r < 10 ? '0' : '') + r;
};

const is_url = (s) => String(s || '').indexOf('http') === 0;

const goto = (path) => getDir(path).then((d) => {
	if (!d || d.error) {
		ui.notify('目录', (d && d.error) || '读取失败');
		return;
	}
	st.dir = d.path;
	st.listing = d;
	lastSig = '';
	redraw();
}, (e) => ui.notify('目录读取失败', String(e)));

const play = (p, all) => {
	if (!p) {
		ui.notify('提示', '请先选择本地文件，或在网络源中填写 URL。');
		return;
	}
	playPath(p, all || '').then((r) => {
		if (r && r.error)
			ui.notify('播放失败', r.error);
		refreshStatus();
		refreshProgress();
	}, (e) => ui.notify('播放失败', String(e)));
};

/* replay whatever is currently loaded, keeping the playlist behaviour */
const replayCurrent = () => {
	const cur = String((st.prog && st.prog.file) || '');
	if (!cur) {
		ui.notify('提示', '请先选择本地文件，或在网络源中填写 URL。');
		return;
	}
	play(cur, is_url(cur) ? '' : 'yes');
};

const setVol = (v) => setVolume(v).then(() => refreshStatus(), () => {});

const setLoop = (m) => setMode(m).then(() => refreshStatus(), () => {});

const doSeek = (sec) => seekTo(sec).then(() => refreshProgress(), () => {});

const build = () => {
	const s = st.status || {};
	const p = st.prog || {};
	const vol = s.volume || {};
	const lv = Number(vol.left) || 0;
	const rv = Number(vol.right) || 0;
	const mid = Math.round((lv + rv) / 2);
	const pct = Math.round(mid / 127 * 100);

	const state = String(p.state || s.state || 'stopped');
	const isPlaying = state === 'playing';
	const isPaused = state === 'paused';

	const pos = Number(p.position) || 0;
	const dur = Number(p.duration) || 0;
	const title = String(p.title || s.current || '');
	const curLabel = title ? (is_url(title) ? title : basename(title)) : '（未选曲）';

	const stateMap = {
		playing: '▶ 正在播放',
		paused: '⏸ 已暂停',
		ended: '✔ 已播完',
		stopped: '⏹ 已停止'
	};
	const stateLabel = stateMap[state] || '⏹ 已停止';

	/* --- 当前播放 + 进度条 --- */
	const durMax = Math.max(1, Math.round(dur));
	const posClamp = Math.max(0, Math.min(durMax, Math.round(pos)));

	const pslider = E('input', {
		type: 'range', min: '0', max: String(durMax), step: '1',
		value: String(posClamp),
		disabled: dur > 0 ? false : true,
		style: 'flex:1;min-width:200px;max-width:460px;accent-color:#1e824c',
		title: fmt_time(pos) + ' / ' + fmt_time(dur),
		mousedown: () => { st.dragging = true; },
		touchstart: () => { st.dragging = true; },
		input: () => { st.dragging = true; },
		change: (ev) => {
			st.dragging = false;
			doSeek(Number((ev.target || pslider).value) || 0);
		}
	});

	const progSec = E('div', { 'class': 'cbi-section cbi-section-node music-sec' }, [
		E('h3', {}, '当前播放'),
		E('table', { 'class': 'table cbi-section-table' }, [
			E('tr', { 'class': 'cbi-section-table-row' }, [
				E('td', { 'class': 'cbi-section-table-cell' }, stateLabel),
				E('td', { 'class': 'cbi-section-table-cell', style: 'word-break:break-all' }, curLabel)
			])
		]),
		dur > 0 ? E('div', {
			style: 'display:flex;align-items:center;gap:10px;margin-top:6px'
		}, [
			E('span', { style: 'min-width:42px;text-align:right' }, fmt_time(pos)),
			pslider,
			E('span', { style: 'min-width:42px' }, fmt_time(dur))
		]) : E('div', { style: 'margin-top:6px;color:#888' }, '播放后可拖动进度条调整位置')
	]);

	/* --- 控制 + 音量 --- */
	let btnPlay;
	if (isPlaying)
		btnPlay = E('button', {
			'class': 'btn cbi-button cbi-button-action',
			click: () => pausePlay().then(() => refreshProgress(), () => refreshProgress())
		}, '⏸ 暂停');
	else if (isPaused)
		btnPlay = E('button', {
			'class': 'btn cbi-button cbi-button-action',
			click: () => resumePlay().then(() => refreshProgress(), () => refreshProgress())
		}, '▶ 继续');
	else
		btnPlay = E('button', {
			'class': 'btn cbi-button cbi-button-action',
			click: replayCurrent
		}, state === 'ended' ? '↻ 重播' : (title ? '▶ 播放' : '▶ 播放当前'));

	const btnStop = E('button', {
		'class': 'btn cbi-button cbi-button-negative',
		click: () => stopPlay().then(() => refreshProgress(), () => refreshProgress())
	}, '⏹ 停止');

	const slider = E('input', {
		type: 'range', min: '0', max: '127', step: '1', value: mid,
		style: 'flex:1;min-width:160px;max-width:260px;accent-color:#1e824c',
		mousedown: () => { st.dragging = true; },
		touchstart: () => { st.dragging = true; },
		input: () => { st.dragging = true; },
		change: (ev) => {
			st.dragging = false;
			setVol(Number((ev.target || slider).value));
		}
	});

	const volSec = E('div', {
		'class': 'cbi-section cbi-section-node music-sec',
		style: 'display:flex;align-items:center;gap:10px;flex-wrap:wrap'
	}, [
		E('label', {}, '音量'),
		E('button', { 'class': 'btn cbi-button cbi-button-reset', click: () => setVol(Math.max(0, mid - 10)) }, '−'),
		E('button', { 'class': 'btn cbi-button cbi-button-reset', click: () => setVol(Math.min(127, mid + 10)) }, '+'),
		slider,
		E('span', {}, pct + '%'),
		E('div', { style: 'flex:1' }, []),
		btnPlay,
		btnStop
	]);

	/* --- 循环方式 --- */
	const mode = String(s.mode || 'none');
	const loopNames = [ 'none', 'one', 'all' ];
	const loopText = { none: '不循环', one: '单曲循环', all: '列表循环' };

	const loopBtns = loopNames.map((k) => E('button', {
		'class': 'btn cbi-button ' + (mode === k ? 'cbi-button-action' : 'cbi-button-reset'),
		click: () => setLoop(k)
	}, loopText[k]));

	const loopSec = E('div', {
		'class': 'cbi-section cbi-section-node music-sec',
		style: 'display:flex;align-items:center;gap:10px;flex-wrap:wrap'
	}, [
		E('label', {}, '循环'),
		...loopBtns,
		E('span', { style: 'color:#888' },
			mode === 'all' ? '（按所选目录内文件顺序播放）' : (mode === 'one' ? '（播完重播当前曲目）' : '（播完即停）'))
	]);

	/* --- 音乐源 --- */
	const tabCls = (k) => 'btn cbi-button ' + (st.source === k ? 'cbi-button-action' : 'cbi-button-reset');

	const tabs = E('div', { style: 'display:flex;gap:8px;margin-bottom:8px' }, [
		E('button', { 'class': tabCls('local'), click: () => { st.source = 'local'; lastSig = ''; redraw(); } }, '本地文件'),
		E('button', { 'class': tabCls('net'), click: () => { st.source = 'net'; lastSig = ''; redraw(); } }, '网络 URL')
	]);

	let panel;
	if (st.source === 'net') {
		const inp = E('input', {
			type: 'text',
			'class': 'cbi-input-text cbi-input-file',
			style: 'flex:1;min-width:220px',
			placeholder: 'http://192.168.x.x/music.mp3',
			value: st.url || ''
		});
		panel = E('div', { style: 'display:flex;gap:8px;align-items:center' }, [
			inp,
			E('button', {
				'class': 'btn cbi-button cbi-button-action',
				click: () => {
					const u = String(inp.value || '').trim();
					st.url = u;
					play(u, '');
				}
			}, '播放')
		]);
	} else {
		const l = st.listing || {};
		const entries = [ E('div', { style: 'display:flex;gap:8px;align-items:center;margin-bottom:6px' }, [
			E('span', {}, '目录: ' + (l.path || '/')),
			l.parent ? E('button', { 'class': 'btn cbi-button cbi-button-reset', click: () => goto(l.parent) }, '↑ 上级') : null
		].filter(Boolean)) ];

		(l.dirs || []).forEach((d) => entries.push(E('div', {
			'class': 'music-entry',
			click: () => goto(d.path)
		}, [ E('span', {}, '📁 ' + d.name) ])));

		(l.files || []).forEach((f) => entries.push(E('div', {
			'class': 'music-entry',
			click: () => play(f.path, 'yes')
		}, [
			E('span', { style: 'flex:1' }, '🎵 ' + f.name),
			E('span', { 'class': 'music-size' }, human_size(f.size))
		])));

		if (!(l.dirs || []).length && !(l.files || []).length)
			entries.push(E('div', {}, '（该目录没有子目录或音频文件）'));

		panel = E('div', { 'class': 'music-browse' }, entries);
	}

	const srcSec = E('div', { 'class': 'cbi-section cbi-section-node music-sec' }, [
		E('h3', {}, '音乐源'),
		tabs,
		panel
	]);

	return [ progSec, volSec, loopSec, srcSec ];
};

return view.extend({
	load: function() {
		const safe = (p) => p.then((r) => r, () => ({}));
		return Promise.all([ safe(getStatus()), safe(getProgress()), safe(getDir('/root')) ]).then((res) => {
			st.status = res[0] || {};
			st.prog = res[1] || {};
			st.listing = res[2] || {};
			return res;
		});
	},

	render: function() {
		const container = E('div', { 'class': 'music-view' });
		redraw = () => { dom.content(container, build()); };
		redraw();
		lastSig = signature();

		/* a drag released outside the slider still has to end it */
		if (typeof window !== 'undefined' && window.addEventListener)
			window.addEventListener('mouseup', () => { st.dragging = false; });

		poll.add(() => { refreshStatus(); refreshProgress(); }, 3);
		return container;
	},

	/*
	 * No form here - the page is driven entirely by RPC calls.  View.addFooter()
	 * renders the Save / Save & Apply / Reset bar whenever any of these handlers
	 * exists, so all three are silenced to drop the whole footer.
	 */
	handleSaveApply: null,
	handleSave: null,
	handleReset: null
});