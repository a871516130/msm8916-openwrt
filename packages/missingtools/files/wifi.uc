// Wi-Fi channel analysis for missingtoolsd: parsers of the `iw` output, occupancy,
// channel suggestion, history rows and the collector state machine. See DESIGN.md.
//
// The Wi-Fi driver of the router may hang, and then every iw / ubus wireless call blocks
// forever. Nothing here runs iw synchronously: the daemon starts it in the background
// (hooks.spawn), one process at a time, and gives up on it after a timeout (runner()).
'use strict';

import * as math from 'math';

const COLLECT_TIMEOUT = 15;    // s, iw dev / survey dump / phy
const SCAN_TIMEOUT = 30;
const SCAN_INTERVAL = 60;      // s between two manual scans
const BACKOFF_MIN = 60;        // s after a timeout, doubled every time
const BACKOFF_MAX = 3600;
const NO_AP_RETRY = 600;       // s before looking for AP interfaces again
const PHY_MAX_AGE = 3600;
const LIVE_MAX_AGE = 180;
const HINT_MIN_ACTIVE = 50;    // ms of counters for a busy % hint of a channel not in use
const WINDOW_MIN = 500;        // ms of counters for a sample of their own (survey_occupancy)
const SUGGEST_DB = 6;          // a channel must be this much better than the current one
const DFS_DB = 3;              // a channel without radar detection within this of the best wins
const NO_SIGNAL = -120;        // dBm standing for "nobody there" in comparisons
export const STEP = 300;       // s, resolution of the history kept in RAM

function rnd(x, f) {
	return int(x * f + (x < 0 ? -0.5 : 0.5)) / (f * 1.0);
}

// ---------------------------------------------------------------- channels

export function band_of(freq) {
	return freq < 3000 ? '2.4' : freq < 5925 ? '5' : '6';
};

export function chan_of(freq) {
	if (freq == 2484)
		return 14;
	if (freq < 3000)
		return (freq - 2407) / 5;
	if (freq < 5925)
		return (freq - 5000) / 5;
	return freq == 5935 ? 2 : (freq - 5950) / 5;
};

// MHz of channel (or center segment) number ch in a band.
export function chan_freq(band, ch) {
	if (band == '2.4')
		return ch == 14 ? 2484 : 2407 + 5 * ch;
	return (band == '5' ? 5000 : 5950) + 5 * ch;
};

// ---------------------------------------------------------------- iw parsers

// Interfaces of `iw dev`; those without a channel line are not on the air.
export function parse_iw_dev(txt) {
	let out = [], wiphy = null, cur = null;
	for (let line in split(txt ?? '', '\n')) {
		let m;
		if ((m = match(line, /^phy#([0-9]+)/)))
			wiphy = +m[1];
		else if ((m = match(line, /^[ \t]+Interface (.+)$/)))
			push(out, cur = { wiphy, ifname: m[1], addr: null, type: null, freq: null, channel: null, width: 20, center: null });
		else if (cur && (m = match(line, /^[ \t]+addr ([0-9a-fA-F:]{17})/)))
			cur.addr = lc(m[1]);
		else if (cur && (m = match(line, /^[ \t]+type (.+)$/)))
			cur.type = m[1];
		else if (cur && (m = match(line, /^[ \t]+channel ([0-9]+) \(([0-9]+)(\.[0-9]+)? MHz\)(.*)$/))) {
			cur.channel = +m[1];
			cur.freq = +m[2];
			let w = match(m[4], /width: ([0-9]+)(\+80)? MHz/);
			cur.width = w ? +w[1] : 20;
			let c = match(m[4], /center1: ([0-9]+)/);
			cur.center = c ? +c[1] : cur.freq;
		}
	}
	return out;
};

// One radio per band out of the AP interfaces: { "<band>": { band, wiphy, freq, channel,
// width, center, interfaces } }. Interfaces of the same radio (guest networks) are merged.
export function radios_of(ifs) {
	let out = {};
	let aps = filter(ifs, i => i.type == 'AP' && i.freq);
	sort(aps, (a, b) => a.freq != b.freq ? a.freq - b.freq : (a.ifname < b.ifname ? -1 : 1));
	for (let i in aps) {
		let band = band_of(i.freq);
		let r = out[band] ??= { band, wiphy: i.wiphy, freq: i.freq, channel: i.channel,
		                        width: i.width, center: i.center, interfaces: [] };
		if (r.wiphy == i.wiphy && r.freq == i.freq)
			push(r.interfaces, i.ifname);
	}
	return out;
};

export function parse_survey(txt) {
	let out = [], cur = null;
	for (let line in split(txt ?? '', '\n')) {
		let m;
		if (index(line, 'Survey data from') == 0)
			cur = null;
		else if ((m = match(line, /^[ \t]+frequency:[ \t]+([0-9]+)(\.[0-9]+)? MHz(.*)$/)))
			push(out, cur = { freq: +m[1], in_use: index(m[3], '[in use]') >= 0, noise: null,
			                  active: null, busy: null, rx: null, tx: null });
		else if (cur && (m = match(line, /^[ \t]+noise:[ \t]+(-?[0-9]+) dBm/)))
			cur.noise = +m[1];
		else if (cur && (m = match(line, /^[ \t]+channel (active|busy|receive|transmit) time:[ \t]+([0-9]+) ms/)))
			cur[{ active: 'active', busy: 'busy', receive: 'rx', transmit: 'tx' }[m[1]]] = +m[2];
	}
	return out;
};

// Channels of `iw phy`: { "<wiphy index>": [ { freq, disabled, radar, no_ir } ] }.
export function parse_iw_phy(txt) {
	let out = {}, idx = null;
	for (let line in split(txt ?? '', '\n')) {
		let m;
		if (index(line, 'Wiphy ') == 0)
			idx = null;
		else if ((m = match(line, /^[ \t]+wiphy index: ([0-9]+)/))) {
			idx = m[1];
			out[idx] = [];
		}
		else if (idx != null && (m = match(line, /^[ \t]+\* ([0-9]+)(\.[0-9]+)? MHz \[[0-9]+\](.*)$/)))
			push(out[idx], { freq: +m[1], disabled: index(m[3], 'disabled') >= 0,
			                 radar: index(m[3], 'radar detection') >= 0, no_ir: index(m[3], 'no IR') >= 0 });
	}
	return out;
};

function utf8_valid(s) {
	let n = length(s);
	for (let i = 0; i < n;) {
		let c = ord(s, i), more;
		if (c < 0x80)
			more = 0;
		else if (c >= 0xc2 && c <= 0xdf)
			more = 1;
		else if (c >= 0xe0 && c <= 0xef)
			more = 2;
		else if (c >= 0xf0 && c <= 0xf4)
			more = 3;
		else
			return false;
		if (c < 0x20 || c == 0x7f || i + more >= n)
			return false;
		for (let k = 1; k <= more; k++)
			if ((ord(s, i + k) & 0xc0) != 0x80)
				return false;
		i += more + 1;
	}
	return true;
}

// SSID as printed by iw (bytes outside printable ASCII are \xNN). UTF-8 names are decoded,
// anything else stays escaped; '' is a hidden network. The result is untrusted text.
export function ssid_decode(s) {
	s ??= '';
	if (match(s, /^(\\x00)*$/))
		return '';
	let dec = replace(s, /\\x([0-9a-f][0-9a-f])/g, (all, h) => chr(hex(h)));
	return utf8_valid(dec) ? dec : s;
};

function absdiff(a, b) {
	return a > b ? a - b : b - a;
}

// Occupied MHz ranges of a network from the operation elements collected by parse_scan().
export function net_ranges(freq, o) {
	let band = band_of(freq);
	let seg = ch => chan_freq(band, ch);
	let span = (center, w) => [center - w / 2, center + w / 2];
	let pair = (width, s0, s1) => {
		// 160 MHz (s1 = center of the whole block) or 80+80
		if (s1 && absdiff(s1, s0) == 8)
			return [span(seg(s1), 160)];
		if (s1 && absdiff(s1, s0) > 16)
			return [span(seg(s0), 80), span(seg(s1), 80)];
		return [span(seg(s0), width)];
	};
	let r = null;
	let e = o.eht, h = o.he6, v = o.vht;
	if (e?.width && e.s0) {
		if (e.width >= 160)
			r = [span(seg(e.s1 || e.s0), e.width)];
		else
			r = [span(seg(e.s0), e.width)];
	}
	else if (band == '6' && h?.width && h.s0)
		r = h.width >= 160 ? pair(160, h.s0, h.s1) : [span(seg(h.s0), h.width)];
	else if (band == '5' && v?.width >= 1 && v.s1) {
		if (v.width == 1)
			r = pair(80, v.s1, v.s2);
		else if (v.width == 2)
			r = [span(seg(v.s1), 160)];
		else if (v.s2)
			r = [span(seg(v.s1), 80), span(seg(v.s2), 80)];
	}
	if (!r && (o.ht_offset == 'above' || o.ht_offset == 'below') && o.ht_width != '20')
		r = [span(freq + (o.ht_offset == 'above' ? 10 : -10), 40)];
	// an element that does not even cover the primary channel is wrong
	if (!r || !length(filter(r, x => freq > x[0] && freq < x[1])))
		r = [span(freq, 20)];
	return r;
};

// MHz from a "Channel Width: ..." value; "80+80 or 160 MHz" is 160.
function width_of(s) {
	let w = 0;
	for (let x in split(s, /[^0-9]+/))
		w = max(w, +x || 0);
	return w;
}

function network_of(n, own) {
	let ranges = net_ranges(n.freq, n);
	let width = 0;
	for (let r in ranges)
		width += r[1] - r[0];
	return { bssid: n.bssid, ssid: ssid_decode(n.ssid), freq: n.freq, channel: chan_of(n.freq), signal: n.signal,
	         width, ranges, util: n.util, stations: n.stations, own: n.bssid in own };
}

// Networks of an `iw scan` dump; own = BSSIDs of our own interfaces.
export function parse_scan(txt, own) {
	let out = [], cur = null, section = null;
	let flush = () => {
		if (cur?.freq && cur.signal != null)
			push(out, network_of(cur, own ?? []));
		cur = null;
	};
	for (let line in split(txt ?? '', '\n')) {
		let m;
		if ((m = match(line, /^BSS ([0-9a-fA-F:]{17})/))) {
			flush();
			cur = { bssid: lc(m[1]), ssid: null, freq: null, signal: null, util: null, stations: null };
			section = null;
			continue;
		}
		if (!cur)
			continue;
		if ((m = match(line, /^\t([^\t ][^:]*):(.*)$/))) {
			section = m[1];
			let v = substr(m[2], 1);
			if (section == 'freq')
				cur.freq ??= int(+v);
			else if (section == 'signal')
				cur.signal ??= +split(v, ' ')[0];
			else if (section == 'SSID')
				cur.ssid ??= v;
			continue;
		}
		if (section == 'BSS Load') {
			if ((m = match(line, /station count: ([0-9]+)/)))
				cur.stations = +m[1];
			else if ((m = match(line, /channel utilisation: ([0-9]+)\/255/)))
				cur.util = int(min(+m[1], 255) * 100.0 / 255 + 0.5);
		}
		else if (section == 'HT operation') {
			if ((m = match(line, /secondary channel offset: (above|below)/)))
				cur.ht_offset = m[1];
			else if (match(line, /STA channel width: 20 MHz/))
				cur.ht_width = '20';
		}
		else if (section == 'VHT operation') {
			cur.vht ??= {};
			if ((m = match(line, /channel width: ([0-9]+)/)))
				cur.vht.width = +m[1];
			else if ((m = match(line, /center freq segment ([12]): ([0-9]+)/)))
				cur.vht['s' + m[1]] = +m[2];
		}
		else if (section == 'HE Operation' || section == 'EHT Operation') {
			// HE only carries a width and center for 6 GHz; EHT when its information is present
			let o = section == 'HE Operation' ? (cur.he6 ??= {}) : (cur.eht ??= {});
			if ((m = match(line, /Channel Width: (.*)$/)))
				o.width = width_of(m[1]);
			else if ((m = match(line, /Center Frequency Segment ([01]): ([0-9]+)/)))
				o['s' + m[1]] = +m[2];
		}
	}
	flush();
	return out;
};

// ---------------------------------------------------------------- occupancy

// Busy/tx/rx % between two survey entries of the channel in use; null when they do not
// compare (other frequency, counters restarted, no time elapsed).
export function occupancy(prev, cur) {
	if (!prev || !cur || prev.freq != cur.freq || prev.active == null || cur.active == null || cur.busy == null)
		return null;
	let active = cur.active - prev.active;
	if (active <= 0)
		return null;
	let out = {};
	for (let k in ['busy', 'tx', 'rx']) {
		if (cur[k] == null || prev[k] == null) {
			out[k] = null;
			continue;
		}
		let d = cur[k] - prev[k];
		if (d < 0)
			return null;
		out[k] = rnd(min(100.0, 100.0 * d / active), 10);
	}
	if (out.busy == null)
		return null;
	out.secs = rnd(active / 1000.0, 10);
	out.other = (out.tx == null || out.rx == null) ? null : rnd(max(0.0, out.busy - out.tx - out.rx), 10);
	return out;
};

// Occupancy between two surveys taken `elapsed` s apart. Counters normally grow for as long
// as the radio is on, so their difference covers about the elapsed time. Some drivers
// (ath11k on 2.4 GHz) report short windows that restart every few seconds instead: there a
// difference is meaningless, but the counters are a sample of their own.
export function survey_occupancy(prev, cur, elapsed) {
	if (!prev || !cur || prev.freq != cur.freq || cur.active == null || cur.busy == null)
		return null;
	let ms = elapsed * 1000;
	if (prev.active != null && cur.active - prev.active >= ms / 2) {
		let o = occupancy(prev, cur);
		if (o)
			return o;
	}
	if (cur.active < WINDOW_MIN || cur.active > ms)
		return null;
	return occupancy({ freq: cur.freq, active: 0, busy: 0, tx: 0, rx: 0 }, cur);
};

// Busy % of the channels not in use that a scan has just listened to: { "<freq>": pct }.
export function survey_hints(entries) {
	let out = {};
	for (let e in entries)
		if (!e.in_use && e.busy != null && e.active >= HINT_MIN_ACTIVE)
			out['' + e.freq] = int(min(100.0, 100.0 * e.busy / e.active) + 0.5);
	return out;
};

// ---------------------------------------------------------------- suggestion

// Channel blocks of the given width: [ [first, ... last channel] ].
function blocks_of(band, width) {
	let n = width / 20, out = [];
	let block = first => {
		let b = [];
		for (let i = 0; i < n; i++)
			push(b, first + 4 * i);
		push(out, b);
	};
	if (band == '2.4') {
		for (let c in [1, 6, 11])
			push(out, [c]);
	}
	else if (band == '5') {
		if (width > 160)
			return out;
		let step = 4 * n;
		for (let g in [[36, 64], [100, 144], [149, 177]])
			for (let c = g[0]; c + step - 4 <= g[1]; c += step)
				block(c);
	}
	else {
		for (let c = 1; c + 4 * (n - 1) <= 233; c += 4 * n)
			block(c);
		// the second set of 320 MHz blocks, offset by 160 MHz
		if (width == 320)
			for (let c = 33; c + 60 <= 233; c += 64)
				block(c);
	}
	return out;
}

function psc(ch) {
	return ch % 16 == 5;
}

// Overlap of the range [lo, hi] with a network: share of the network's bandwidth inside it.
export function overlap_fraction(lo, hi, ranges) {
	let inside = 0, total = 0;
	for (let r in ranges) {
		total += r[1] - r[0];
		inside += max(0, min(hi, r[1]) - max(lo, r[0]));
	}
	return total > 0 ? inside * 1.0 / total : 0;
};

// Interference in [lo, hi] from the networks that are not ours: received power weighted by
// overlap, summed in mW and expressed in dBm (null when nothing overlaps).
export function block_score(lo, hi, networks) {
	let sum = 0.0, count = 0, util = null;
	for (let n in networks) {
		if (n.own)
			continue;
		let f = overlap_fraction(lo, hi, n.ranges);
		if (f <= 0)
			continue;
		sum += math.pow(10.0, n.signal / 10.0) * f;
		count++;
		if (n.util != null)
			util = max(util ?? 0, n.util);
	}
	return { score: count ? rnd(10 * math.log(sum) / math.log(10), 10) : null, networks: count, util };
};

function by_score(a, b) {
	let x = a.score ?? NO_SIGNAL, y = b.score ?? NO_SIGNAL;
	if (x != y)
		return x < y ? -1 : 1;
	if (a.dfs != b.dfs)
		return a.dfs ? 1 : -1;
	if (a.networks != b.networks)
		return a.networks - b.networks;
	return (a.util ?? 0) != (b.util ?? 0) ? (a.util ?? 0) - (b.util ?? 0) : a.first - b.first;
}

// s: { band, radio: { freq, width, center }, channels: iw phy channels of the wiphy,
//      networks, hints }. Returns { candidates (best first), current, suggested|null }.
// Without the channel list nothing can be ruled out, so there are no candidates.
export function suggest(s) {
	let band = s.band, r = s.radio;
	let width = band == '2.4' ? 20 : (r.width in [20, 40, 80, 160, 320] ? r.width : (r.width == 80 ? 80 : 20));
	let center = band == '2.4' ? r.freq : (r.center ?? r.freq);
	let usable = {};
	for (let c in s.channels ?? [])
		if (band_of(c.freq) == band && !c.disabled && (!c.no_ir || c.radar))
			usable['' + c.freq] = c;

	let describe = (lo, hi) => {
		let o = block_score(lo, hi, s.networks);
		let dfs = false, busy = null;
		for (let f = lo + 10; f < hi; f += 20) {
			if (usable['' + f]?.radar)
				dfs = true;
			let h = s.hints?.['' + f];
			if (h != null)
				busy = max(busy ?? 0, h);
		}
		return { lo, hi, ...o, dfs, busy };
	};

	let current = { channel: chan_of(r.freq), width, ...describe(center - width / 2, center + width / 2) };
	current.first = chan_of(current.lo + 10);

	let candidates = [];
	for (let b in blocks_of(band, width)) {
		if (length(filter(b, ch => !usable['' + chan_freq(band, ch)])))
			continue;
		let primary = b[0];
		if (band == '6') {
			let p = filter(b, psc);
			if (!length(p))
				continue;
			primary = p[0];
		}
		let lo = chan_freq(band, b[0]) - 10, hi = chan_freq(band, b[length(b) - 1]) + 10;
		let is_current = lo == current.lo && hi == current.hi;
		push(candidates, { channel: is_current ? current.channel : primary, first: b[0], last: b[length(b) - 1],
		                   width, ...describe(lo, hi), current: is_current });
	}
	sort(candidates, by_score);

	let better = filter(candidates, c => !c.current && (current.score ?? NO_SIGNAL) - (c.score ?? NO_SIGNAL) >= SUGGEST_DB);
	let pick = better[0] ?? null;
	if (pick?.dfs)
		pick = filter(better, c => !c.dfs && (c.score ?? NO_SIGNAL) <= (pick.score ?? NO_SIGNAL) + DFS_DB)[0] ?? pick;
	return { candidates, current, suggested: pick };
};

// ---------------------------------------------------------------- history

// A row is { t, b: { "<band>": [n, busy, tx, rx, busy_max, noise_sum, noise_n, channel] } }
// with sums, so that rows merge without weighting.
function new_acc() {
	return [0, 0.0, 0.0, 0.0, null, 0, 0, null];
}

function acc_merge(a, b) {
	for (let i in [0, 1, 2, 3, 5, 6])
		a[i] += b[i] ?? 0;
	if (b[4] != null && (a[4] == null || b[4] > a[4]))
		a[4] = b[4];
	a[7] = b[7] ?? a[7];
}

export function row_merge(a, b) {
	for (let band, v in b.b)
		acc_merge(a.b[band] ??= new_acc(), v);
	return a;
};

// Add one sample s = { busy, tx, rx (null when unknown), noise, channel } taken at t.
export function sample_add(rows, t, band, s) {
	let k = t - t % STEP;
	let row = rows[k] ??= { t: k, b: {} };
	let a = row.b[band] ??= new_acc();
	let has = s.busy != null;
	acc_merge(a, [has ? 1 : 0, has ? s.busy : 0, s.tx ?? 0, s.rx ?? 0, s.busy ?? null,
	              s.noise ?? 0, s.noise != null ? 1 : 0, s.channel ?? null]);
};

// Hour rows that are over (plus grace s), newer than `after`, from 5-minute rows.
export function hour_rows(rows, after, now, grace) {
	let groups = {};
	for (let k, r in rows) {
		let h = r.t - r.t % 3600;
		if (h > after && h + 3600 + grace <= now)
			row_merge(groups[h] ??= { t: h, b: {} }, r);
	}
	return map(sort(keys(groups)), k => groups[k]);
};

// Rows with t + step > from, grouped by key(t), as { "<band>": [ { t, busy, ... } ] }.
export function series(rows, from, step, key) {
	let groups = {};
	for (let r in rows)
		if (r.t + step > from) {
			let k = key(r.t);
			row_merge(groups[k] ??= { t: k, b: {} }, r);
		}
	let out = {};
	for (let r in sort(values(groups), (a, b) => a.t - b.t))
		for (let band, a in r.b) {
			out[band] ??= [];
			let avg = i => a[0] ? rnd(a[i] * 1.0 / a[0], 10) : null;
			push(out[band], { t: r.t, busy: avg(1), tx: avg(2), rx: avg(3), busy_max: a[4],
			                  noise: a[6] ? rnd(a[5] * 1.0 / a[6], 10) : null, channel: a[7] });
		}
	return out;
};

// ---------------------------------------------------------------- background processes

// Runs jobs one after the other, at most one process at a time. A job is
// { args: argv | () => argv, timeout, done(err, output) } with err null, 'error',
// 'timeout' or 'no_args'. After a timeout the process is killed, the queued jobs are
// dropped and nothing starts before the back-off has passed AND the process has exited
// (one stuck in uninterruptible sleep cannot be killed).
// hooks: now(), spawn(argv, on_exit) -> handle, kill(handle), output(), timer(ms, fn).
export function runner(hooks) {
	let proc = null, job = null, timer = null, timed_out = false;
	let queue = [], backoff = 0, next_try = 0;
	let next;

	let expired = () => {
		timed_out = true;
		backoff = backoff ? min(backoff * 2, BACKOFF_MAX) : BACKOFF_MIN;
		next_try = hooks.now() + backoff;
		let dropped = [job, ...queue];
		queue = [];
		hooks.kill(proc);
		for (let j in dropped)
			j.done('timeout', '');
	};

	let finished = code => {
		timer?.cancel();
		proc = null;
		let out = hooks.output();
		if (!timed_out) {
			backoff = 0;
			next_try = 0;
			job.done(code == 0 ? null : 'error', out);
		}
		next();
	};

	next = () => {
		while (!proc && length(queue)) {
			job = shift(queue);
			let argv = type(job.args) == 'function' ? job.args() : job.args;
			if (!argv) {
				job.done('no_args', '');
				continue;
			}
			timed_out = false;
			proc = hooks.spawn(argv, finished);
			if (!proc)
				job.done('error', '');
			else
				timer = hooks.timer(job.timeout * 1000, expired);
		}
	};

	return {
		submit: j => {
			push(queue, j);
			next();
		},
		busy: () => proc != null || length(queue) > 0,
		// hung: timed out and either still running or backing off
		hung: () => (proc != null && timed_out) || hooks.now() < next_try,
		retry_in: () => max(0, int(next_try - hooks.now())),
		// a run timed out and none has finished since
		failing: () => backoff > 0,
		stop: () => {
			queue = [];
			if (proc)
				hooks.kill(proc);
		}
	};
};

// ---------------------------------------------------------------- collector

// hooks: those of runner(), plus iw() -> path|null, enabled(), speedtest_running(),
// clock() (epoch s) and sample(t, band, s). now() is monotonic.
export function monitor(hooks) {
	let run = runner(hooks);
	let radios = {}, own = [], prev = {}, live = {}, noise = {}, supported = {};
	let phys = {}, phy_at = null;
	let seen = false, error = null, skip_until = 0;
	let results = {}, scanning = null, last_scan = null;

	let unavailable = () => {
		if (!hooks.enabled())
			return 'disabled';
		if (!hooks.iw())
			return 'no_iw';
		if (run.failing())
			return 'timeout';
		if (!seen)
			return 'starting';
		if (!length(radios))
			return error ?? 'no_ap';
		return null;
	};

	let survey_done = (wiphy, err, out) => {
		if (err)
			return;
		let entries = parse_survey(out);
		for (let band, r in radios) {
			if (r.wiphy != wiphy)
				continue;
			let cur = filter(entries, e => e.in_use && e.freq == r.freq)[0];
			if (!cur)
				continue;
			noise[band] = cur.noise;
			// some drivers never count the active time, or only now and then
			supported[band] = supported[band] || cur.active > 0;
			// after a long silence the difference would be an average of the whole gap
			let last = prev[band];
			let gap = last ? hooks.now() - last.at : 0;
			let occ = last && gap <= LIVE_MAX_AGE ? survey_occupancy(last, cur, gap) : null;
			prev[band] = { ...cur, at: hooks.now() };
			live[band] = occ ? { t: hooks.clock(), ...occ } : null;
			hooks.sample(hooks.clock(), band, { ...(occ ?? {}), noise: cur.noise, channel: r.channel });
		}
	};

	let phy_job = () => ({
		args: [hooks.iw(), 'phy'],
		timeout: COLLECT_TIMEOUT,
		done: (err, out) => {
			if (!err) {
				phys = parse_iw_phy(out);
				phy_at = hooks.now();
			}
		}
	});

	let survey_job = (ifname, done) => ({
		args: [hooks.iw(), 'dev', ifname, 'survey', 'dump'],
		timeout: COLLECT_TIMEOUT,
		done
	});

	let dev_done = (err, out) => {
		if (err == 'timeout')
			return;
		seen = true;
		error = err;
		let ifs = err ? [] : parse_iw_dev(out);
		radios = radios_of(ifs);
		own = filter(map(ifs, i => i.addr), a => a != null);
		for (let band in ['2.4', '5', '6'])
			if (!radios[band] || radios[band].freq != prev[band]?.freq) {
				delete prev[band];
				delete live[band];
				delete noise[band];
				delete supported[band];
			}
		if (!length(radios)) {
			skip_until = hooks.now() + (err ? 0 : NO_AP_RETRY);
			return;
		}
		let wiphys = {};
		for (let band, r in radios)
			wiphys[r.wiphy] ??= r.interfaces[0];
		for (let w, ifname in wiphys) {
			let n = +w;
			run.submit(survey_job(ifname, (e, o) => survey_done(n, e, o)));
		}
		if (phy_at == null || hooks.now() - phy_at >= PHY_MAX_AGE)
			run.submit(phy_job());
	};

	let poll = () => {
		if (!hooks.enabled() || !hooks.iw() || run.busy() || run.hung() || hooks.now() < skip_until)
			return;
		run.submit({ args: [hooks.iw(), 'dev'], timeout: COLLECT_TIMEOUT, done: dev_done });
	};

	let scan_end = (band, res) => {
		results[band] = { band, t: hooks.clock(), ...res };
		scanning = null;
	};

	let scan_finish = (band, r, networks, hints) => {
		scan_end(band, { error: null, networks, hints, channel: r.channel, width: r.width,
		                 ...suggest({ band, radio: r, channels: phys['' + r.wiphy], networks, hints }) });
	};

	let scan = band => {
		if (!(band in ['2.4', '5', '6']))
			return { error: 'invalid' };
		let why = unavailable();
		if (why)
			return { error: why == 'timeout' ? 'backoff' : 'unavailable', retry_in: run.retry_in() };
		let r = radios[band];
		if (!r)
			return { error: 'no_interface' };
		if (scanning)
			return { error: 'busy' };
		if (hooks.speedtest_running())
			return { error: 'speedtest' };
		if (last_scan != null && hooks.now() - last_scan < SCAN_INTERVAL)
			return { error: 'rate_limited', retry_in: int(SCAN_INTERVAL - (hooks.now() - last_scan)) };
		last_scan = hooks.now();
		scanning = band;

		let ifname = r.interfaces[0];
		let found = null;
		if (!phys['' + r.wiphy])
			run.submit(phy_job());
		run.submit({
			// the channels are listed: one wiphy may hold radios of several bands
			args: () => {
				let freqs = map(filter(phys['' + r.wiphy] ?? [], c => band_of(c.freq) == band && !c.disabled), c => '' + c.freq);
				return length(freqs) ? [hooks.iw(), 'dev', ifname, 'scan', 'freq', ...freqs, 'ap-force'] : null;
			},
			timeout: SCAN_TIMEOUT,
			done: (err, out) => {
				if (err == 'no_args')
					return scan_end(band, { error: 'no_channels' });
				if (err == 'timeout')
					return scan_end(band, { error: 'timeout' });
				if (err)
					return scan_end(band, { error: 'failed', message: substr(split(out, '\n')[0] ?? '', 0, 120) });
				found = parse_scan(out, own);
				run.submit(survey_job(ifname, (e, o) => scan_finish(band, r, found, e ? {} : survey_hints(parse_survey(o)))));
			}
		});
		return { started: true };
	};

	let status = () => {
		let why = unavailable();
		let bands = {};
		for (let band, r in radios) {
			let width = r.width, center = r.center ?? r.freq;
			let l = live[band];
			let res = results[band];
			bands[band] = {
				channel: r.channel, freq: r.freq, width, lo: center - width / 2, hi: center + width / 2,
				interfaces: r.interfaces, occupancy: supported[band] ?? null, noise: noise[band] ?? null,
				live: l && hooks.clock() - l.t <= LIVE_MAX_AGE ? l : null,
				scan: { running: scanning == band, t: res?.t ?? null, error: res?.error ?? null }
			};
		}
		return {
			available: why == null, reason: why, retry_in: why == 'timeout' ? run.retry_in() : null,
			bands, scanning,
			scan_in: last_scan == null ? 0 : max(0, int(SCAN_INTERVAL - (hooks.now() - last_scan)))
		};
	};

	let scan_result = band => results[band] ?? { band, t: null };

	return { poll, scan, status, scan_result, stop: run.stop };
};
