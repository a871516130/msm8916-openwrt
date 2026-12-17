#!/usr/bin/env ucode
/*
 * luci-app-music: RPC backend for the music playback page.
 *
 * One mpg123 process runs forever in remote-control mode (-R) with a FIFO
 * command channel, writing audio to a bluealsa A2DP device:
 *
 *   mpg123 -R --keep-open --fifo /tmp/music.fifo \
 *          -o alsa -a "bluealsa:DEV=<mac>" -r 48000
 *
 * -r 48000 forces the negotiated transport format (this bluealsa build does no
 * resampling).  --keep-open keeps the process alive after a track ends, which
 * is what makes switching tracks a LOAD command instead of a process restart.
 *
 * The subset of the "@R" protocol we use:
 *   LOAD <path>     load and play a file or URL (with -R this must be a command,
 *                   multiple file arguments on the command line are refused)
 *   PAUSE           toggle, replies "@P 1" paused / "@P 2" playing
 *   STOP            stop and close the track, replies "@P 0"
 *   SEEK <sample>  jump to an absolute output sample position
 *   SAMPLE          report "<decoded samples> <total samples>"
 *   FORMAT          report "<rate> <channels>"
 *   "@P 3"         the track finished decoding (with --keep-open, then "@P 1")
 *
 * All of that was verified on the device with mpg123 1.32.6 before use.
 *
 * The end-of-track decision lives in progress(), not in a background watcher:
 * the daemon cannot know which loop mode is wanted, and a second shell loop
 * would only add another thing to go wrong.  The view therefore has to keep
 * polling progress() while a track is playing.
 *
 * Methods:
 *   play(path, all)  load a track; all='yes' turns the whole containing
 *                    directory into a playlist so 'all' mode can advance
 *   progress()       player state plus position/duration in seconds
 *   seek(seconds)    jump to a position (progress-bar scrubbing)
 *   mode(m)          what happens when a track ends: none | one | all
 *   pause() resume() stop() volume(n) status() browse(path) list()
 */
'use strict';

import { popen, readfile, writefile, dirname, basename, stat } from 'fs';

const MAC = '84:0F:2A:01:48:95';
const PIDFILE = '/tmp/music.pid';
const FIFO = '/tmp/music.fifo';
const CMDFILE = '/tmp/music.cmd';
const LOGFILE = '/tmp/music.log';
const STATEFILE = '/tmp/music.state';
const CURFILE = '/tmp/music.current';
const LISTFILE = '/tmp/music.list';
const IDXFILE = '/tmp/music.idx';
const MODEFILE = '/tmp/music.mode';
const P3SEEN = '/tmp/music.p3seen';
const RATEFILE = '/tmp/music.rate';
const BPATH = '/org/bluealsa/hci0/dev_84_0F_2A_01_48_95/a2dpsrc/sink';
const DIRS = [ '/root', '/srv/music', '/tmp/music' ];

const sh = (cmd) => {
	try {
		const h = popen(cmd + ' 2>&1', 'r');
		if (!h)
			return '';
		const o = h.read('all');
		h.close();
		return o;
	}
	catch (e) {
		return '';
	}
};

const q = (s) => `'${replace(s, "'", "'\\''")}'`;

/*
 * int() yields NaN on a string it cannot parse, and NaN silently poisons every
 * comparison that follows, so anything that comes from the outside world goes
 * through here instead.
 */
const to_int = (v, dflt) => {
	// ucode has NO string subscript operator - s[0] raises instead of returning a
	// character - so digit scanning by index is impossible here.  (Subscripting an
	// ARRAY is fine; match() results such as m[1] are used freely below.)  One
	// regex does the whole validation at once.
	const s = trim(v + '');
	if (match(s, /^[+-]?[0-9]+$/) == null)
		return dflt;
	return int(s);
};

/*
 * A shell can say a lot of things on stdout besides the number we asked for, so
 * the PID is only accepted when some line of the output is nothing but digits.
 * Anything else comes back empty, which the callers treat as "not started".
 */
const parse_pid = (s) => {
	const lines = split(s || '', '\n');
	for (let i = 0; i < length(lines); i++) {
		const t = trim(lines[i]);
		if (match(t, /^[0-9]+$/) != null)
			return t;
	}
	return '';
};

/* readfile() raises when the file is missing, so swallow that: an absent
 * state file simply means "no value yet". */
const rd = (f) => {
	try {
		return trim(readfile(f) || '');
	}
	catch (e) {
		return '';
	}
};

const wr = (f, s) => writefile(f, s);

const alive = (p) => {
	if (!p)
		return false;
	return trim(sh(`kill -0 ${p} 2>/dev/null && echo yes`)) === 'yes';
};

/*
 * mpg123 appends to its protocol transcript forever, so reading the whole
 * file would get slower and slower the longer the page stays open.  The log
 * is therefore always looked at through 'tail', and counted through 'grep -c'.
 */
const log_lines = (n) => split(sh(`tail -n ${n} ${q(LOGFILE)} 2>/dev/null`), '\n');

const count_p3 = () => to_int(sh(`grep -c '^@P 3$' ${q(LOGFILE)} 2>/dev/null`), 0);

/*
 * File sizes come from stat(), not from a shell: sh() appends " 2>&1" to every
 * command, which cancels out any " 2>/dev/null" a caller put in front of it, so
 * a failing "wc -c" would have leaked its error message into the size field.
 */
const file_size = (p) => {
	try {
		const s = stat(p);
		return s ? s.size : 0;
	}
	catch (e) {
		return 0;
	}
};

// ---------------------------------------------------------------------------
// mpg123 remote command channel
// ---------------------------------------------------------------------------

/*
 * Send one line (or a few) of remote commands.  The command text goes through
 * a file rather than being quoted twice, and 'timeout' guards the FIFO write:
 * if mpg123 is gone nobody holds the read end and opening the FIFO would
 * otherwise block this RPC call forever.  'wait' seconds gives mpg123 time to
 * print its reply into the log before we read it; 0 means fire and forget.
 */
const send = (text, wait) => {
	if (!text)
		return '';
	wr(CMDFILE, text);
	const w = to_int(wait, 0);
	const tail = w > 0 ? '; sleep ' + w : '';
	return trim(sh(`timeout 4 sh -c "cat ${q(CMDFILE)} > ${q(FIFO)}" 2>/dev/null${tail}`));
};

/*
 * mpg123 keeps its whole protocol transcript in LOGFILE and never truncates
 * it, so "the track finished" is detected by counting "@P 3" lines we have
 * not seen yet.  Before playing something new we must remember how many are
 * already there, otherwise an old finish would look like a fresh one.
 *
 * Ordering matters: ucode has no function hoisting and no forward references,
 * so every helper must be defined above its callers.  start_daemon() below
 * calls this, which is why it lives here and not with the other log readers.
 */
const reset_p3 = () => wr(P3SEEN, count_p3() + '');

const start_daemon = () => {
	const old = rd(PIDFILE);
	if (old)
		sh(`kill -9 ${old} 2>/dev/null`);
	sh(`rm -f ${q(FIFO)}`);
	sh(`mkfifo ${q(FIFO)}`);
	sh(`> ${q(LOGFILE)}`);
	// No file argument: in -R mode the process just waits for LOAD commands,
	// and the audio device is only opened when a track is actually loaded.
	const cmd = `mpg123 -R --keep-open --fifo ${q(FIFO)} -o alsa -a "bluealsa:DEV=${MAC}" -r 48000`;
	/*
	 * sh() reads the pipe until EOF, so the forked player must not inherit it:
	 * '< /dev/null' drops that end for good.
	 *
	 * 'setsid' - not 'set -m' - is what detaches the player.  On this box
	 * 'set -m' cannot enable job control (there is no tty) and busybox prints
	 * "can't access tty; job control turned off" to STDOUT, where echo $! would
	 * capture it and store the warning message as the PID.  setsid() moves the
	 * process into a new session, so neither job-control stops nor a SIGHUP from
	 * this shell's teardown can reach it.
	 */
	const p = parse_pid(sh(`( setsid ${cmd} < /dev/null > ${q(LOGFILE)} 2>&1 & echo $! )`));
	if (!p || p == '0')
		return false;
	wr(PIDFILE, p);
	wr(STATEFILE, 'stopped');
	// Wait until mpg123 has opened the FIFO read end; without it every command
	// send would block in the open() of /tmp/music.fifo.
	sh('sleep 2');
	reset_p3();
	return alive(p);
};

const ensure_daemon = () => {
	if (alive(rd(PIDFILE)))
		return true;
	return start_daemon();
};

/* newest line starting with 'prefix', scanned from the tail of the log.
 * toggle_pause() and sync_state() both read it, so it is defined above them. */
const last_line = (lines, prefix) => {
	const re = regexp('^' + prefix);
	for (let i = length(lines) - 1; i >= 0; i--)
		if (match(trim(lines[i]), re))
			return trim(lines[i]);
	return '';
};

/*
 * mpg123 announces every mode change as "@P n"; reading it back makes our state
 * file a copy of reality instead of a hope.  PAUSE is a toggle, so sending it
 * blindly from a stale state would silently undo what the user asked for.
 */
const toggle_pause = () => {
	send('PAUSE');
	sh('sleep 1');
	const m = match(last_line(log_lines(20), '@P'), /^@P ([0-9]+)/);
	const v = m ? m[1] : '';
	const s = (v == '1') ? 'paused' : 'playing';
	wr(STATEFILE, s);
	return s;
};

const sync_state = () => {
	const m = match(last_line(log_lines(20), '@P'), /^@P ([0-9]+)/);
	const v = m ? m[1] : '';
	if (v == '0')
		wr(STATEFILE, 'stopped');
	else if (v == '1')
		wr(STATEFILE, 'paused');
	else if (v == '2')
		wr(STATEFILE, 'playing');
};

/*
 * A LOAD that cannot open the audio device kills mpg123, but not instantly:
 * poll for it instead of trusting a single snapshot right after the send.
 */
const exited = (p, tries) => {
	for (let i = 0; i < to_int(tries, 1); i++) {
		if (!alive(p))
			return true;
		sh('sleep 1');
	}
	return !alive(p);
};

/* last few non-empty log lines: a human-readable error hint */
const log_tail = (n) => {
	const out = [];
	const lines = log_lines(n);
	for (let i = length(lines) - 1; i >= 0 && length(out) < n; i--)
		if (trim(lines[i]))
			out[0] = trim(lines[i]);
	return join(out, ' | ');
};

// ---------------------------------------------------------------------------
// Directory browsing (used by the local source picker in the LuCI view).
// ---------------------------------------------------------------------------

const norm_path = (s) => {
	let r = trim(s || '');
	if (r == '' || r == '/')
		return '/';
	// POSIX ERE has no character escapes, so strip trailing slashes by hand.
	// ucode has no string subscript operator, so the last character is fetched
	// with substr() rather than r[length(r) - 1].
	while (length(r) > 1 && substr(r, length(r) - 1, 1) == '/')
		r = substr(r, 0, length(r) - 1);
	return r;
};

const parent_of = (p) => {
	const d = trim(dirname(trim(p || '/')));
	return (d == '' || d == '.') ? '/' : d;
};

const AUDIO_FIND = `-maxdepth 1 -type f \\( -iname '*.mp3' -o -iname '*.flac' -o -iname '*.wav' -o -iname '*.m4a' -o -iname '*.ogg' \\)`;

const browse_dir = (path) => {
	const p = norm_path(path);

	if (trim(sh(`test -d ${q(p)} && echo yes`)) != 'yes')
		return { error: 'Not a directory: ' + p };

	const dirs = [];
	const dlines = split(sh(`find ${q(p)} -maxdepth 1 -type d ! -path ${q(p)} 2>/dev/null`), '\n');
	for (let i = 0; i < length(dlines); i++) {
		const d = trim(dlines[i]);
		if (!d || match(d, /^find:/))
			continue;
		dirs[length(dirs)] = { name: basename(d), path: d };
	}

	const files = [];
	const flines = split(sh(`find ${q(p)} ${AUDIO_FIND} 2>/dev/null`), '\n');
	for (let i = 0; i < length(flines); i++) {
		const t = trim(flines[i]);
		if (!t || match(t, /^find:/))
			continue;
		files[length(files)] = { path: t, name: basename(t), size: file_size(t) };
	}

	return { path: p, parent: parent_of(p), dirs, files };
};

const is_url = (s) => match(trim(s || ''), /^[Hh][Tt][Tt][Pp][Ss]?:/);

const list_files = () => {
	const out = [];
	for (let i = 0; i < length(DIRS); i++) {
		const d = DIRS[i];
		const files = split(sh(`find ${q(d)} -maxdepth 2 ${AUDIO_FIND} 2>/dev/null`), '\n');
		for (let j = 0; j < length(files); j++) {
			const f = files[j];
			const t = trim(f);
			if (!t || match(t, /^find:/))
				continue;
			out[length(out)] = { path: t, name: basename(t), size: file_size(t) };
		}
	}
	return out;
};

// ---------------------------------------------------------------------------
// Playlist
// ---------------------------------------------------------------------------

const read_list = () => {
	const out = [];
	const ls = split(rd(LISTFILE), '\n');
	for (let i = 0; i < length(ls); i++) {
		const v = trim(ls[i]);
		if (v)
			out[length(out)] = v;
	}
	return out;
};

const write_list = (arr) => {
	let s = '';
	for (let i = 0; i < length(arr); i++)
		s += arr[i] + '\n';
	wr(LISTFILE, s);
};

const load_track = (list, i) => {
	const path = list[i];
	wr(IDXFILE, i + '');
	wr(CURFILE, path);
	wr(STATEFILE, 'playing');
	send('LOAD ' + path, 2);
};

/* paths of the audio files directly in 'dir', no sizes (used for playlists) */
const audio_paths = (dir) => {
	const out = [];
	const lines = split(sh(`find ${q(dir)} ${AUDIO_FIND} 2>/dev/null`), '\n');
	for (let i = 0; i < length(lines); i++) {
		const t = trim(lines[i]);
		if (t && !match(t, /^find:/))
			out[length(out)] = t;
	}
	return out;
};

/* What to do after a track finished ("@P 3"). */
const load_next = () => {
	const list = read_list();
	if (!length(list)) {
		wr(STATEFILE, 'ended');
		return;
	}
	const cur = to_int(rd(IDXFILE), 0);
	const n = length(list);
	if (rd(MODEFILE) == 'one')
		load_track(list, cur);
	else if (cur + 1 >= n)
		load_track(list, 0);
	else
		load_track(list, cur + 1);
};

// ---------------------------------------------------------------------------
// Operations
// ---------------------------------------------------------------------------

const do_play = (path, all) => {
	if (!path)
		return { success: false, error: 'No file or URL given.' };

	// Local file or network URL (http/https); mpg123 streams both directly.
	if (!is_url(path)) {
		const isfile = trim(sh(`test -f ${q(path)} && echo yes`));
		if (isfile != 'yes')
			return { success: false, error: 'File not found.' };
	}

	let list = [ path ];
	let idx = 0;
	// 'all' turns the whole containing directory into the playlist, so the
	// "list" loop mode has something to advance through.
	if (all && !is_url(path)) {
		const paths = audio_paths(parent_of(path));
		if (length(paths) > 1) {
			list = paths;
			for (let i = 0; i < length(paths); i++)
				if (paths[i] == path)
					idx = i;
		}
	}
	write_list(list);
	wr(IDXFILE, idx + '');
	wr(CURFILE, path);

	if (!ensure_daemon())
		return { success: false, error: 'Player failed to start.' };

	// Remember the transcript so far only once the daemon is up, so that a
	// stale "@P 3" cannot be mistaken for the end of the new track.
	reset_p3();
	send('LOAD ' + path, 2);

	// The audio device is opened here; with no reachable headset mpg123 prints
	// "failed to open device" and exits, which is our error signal.  A fresh
	// daemon gets one retry before we give up.
	if (exited(rd(PIDFILE), 3)) {
		if (start_daemon()) {
			reset_p3();
			send('LOAD ' + path, 2);
		}
		if (exited(rd(PIDFILE), 3)) {
			wr(STATEFILE, 'stopped');
			return {
				success: false,
				error: 'Cannot open Bluetooth audio. Is the headset connected?',
				detail: log_tail(3)
			};
		}
	}

	wr(STATEFILE, 'playing');
	return { success: true, pid: rd(PIDFILE), list: length(list) };
};

const do_pause = () => {
	if (!alive(rd(PIDFILE)))
		return { success: false, error: 'Nothing playing.' };
	if ((rd(STATEFILE) || 'stopped') != 'playing')
		return { success: false, error: 'Not playing.' };
	return { success: true, state: toggle_pause() };
};

const do_resume = () => {
	if (!alive(rd(PIDFILE)))
		return { success: false, error: 'Nothing playing.' };
	if ((rd(STATEFILE) || 'stopped') != 'paused')
		return { success: false, error: 'Not paused.' };
	return { success: true, state: toggle_pause() };
};

const do_stop = () => {
	if (!alive(rd(PIDFILE))) {
		wr(STATEFILE, 'stopped');
		return { success: true, state: 'stopped' };
	}
	send('STOP');
	sync_state();
	return { success: true, state: rd(STATEFILE) };
};

const do_volume = (n) => {
	n = to_int(n, -1);
	if (n < 0 || n > 127)
		return { success: false, error: 'Volume must be 0-127.' };
	const out = sh(`bluealsactl volume ${q(BPATH)} ${n} 2>&1`);
	return { success: trim(out) == '', error: trim(out) || null };
};

const do_mode = (m) => {
	if (m != 'none' && m != 'one' && m != 'all')
		return { success: false, error: 'Mode must be none, one or all.' };
	wr(MODEFILE, m);
	return { success: true, mode: m };
};

const current_rate = () => {
	let rate = to_int(rd(RATEFILE), 0);
	if (rate > 0)
		return rate;
	const m = match(last_line(log_lines(40), '@FORMAT'), /^@FORMAT (-?[0-9]+)[[:space:]]/);
	if (m)
		return to_int(m[1], 0);
	return 44100;
};

const do_seek = (sec) => {
	if (!alive(rd(PIDFILE)))
		return { success: false, error: 'Nothing playing.' };
	const s = to_int(sec, -1);
	if (s < 0)
		return { success: false, error: 'Invalid position.' };
	// SEEK takes an absolute output sample position; int() keeps the number out
	// of ucode's %.14g double formatting, which would spell it in exponent form.
	send('SEEK ' + int(s * current_rate()));
	return { success: true };
};

/*
 * Report position and duration, and act as the loop trigger: when a track
 * reaches the end mpg123 prints "@P 3", which we count against the last seen
 * value to decide whether to advance, repeat or stop.
 */
const do_progress = () => {
	const p = rd(PIDFILE);
	if (!alive(p))
		return { state: 'stopped', position: 0, duration: 0, rate: 44100, file: rd(CURFILE), title: basename(rd(CURFILE)) };

	send('SAMPLE\nFORMAT\n', 1);
	const lines = log_lines(200);

	let pos = 0;
	let total = 0;
	let rate = 0;
	// "@SAMPLE <decoded samples> <total samples>"
	const s = split(last_line(lines, '@SAMPLE'), ' ');
	if (length(s) >= 3) {
		pos = to_int(s[1], 0);
		total = to_int(s[2], 0);
	}
	// "@FORMAT <rate> <channels>"
	const f = split(last_line(lines, '@FORMAT'), ' ');
	if (length(f) >= 2) {
		const r = to_int(f[1], 0);
		if (r > 0) {
			rate = r;
			wr(RATEFILE, r + '');
		}
	}
	if (rate <= 0)
		rate = current_rate();

	const p3 = count_p3();
	const seen = to_int(rd(P3SEEN), 0);
	let state = rd(STATEFILE) || 'stopped';
	if (p3 > seen) {
		wr(P3SEEN, p3 + '');
		if (rd(MODEFILE) == 'none') {
			wr(STATEFILE, 'ended');
			state = 'ended';
		} else {
			load_next();
			state = rd(STATEFILE) || 'playing';
		}
	}

	return {
		state: state,
		position: pos / rate,
		duration: total / rate,
		rate: rate,
		file: rd(CURFILE),
		title: basename(rd(CURFILE)),
	};
};

const do_status = () => {
	const p = rd(PIDFILE);
	let volume = null;
	const v = trim(sh(`bluealsactl volume ${q(BPATH)} 2>&1`));
	// POSIX ERE only: no \d and no \s, they would match the letters literally.
	const m = match(v, /([0-9]+)[[:space:]]+([0-9]+)/);
	if (m)
		volume = { left: to_int(m[1], 0), right: to_int(m[2], 0) };

	let state = rd(STATEFILE) || 'stopped';
	if (!alive(p) && state != 'stopped')
		state = 'stopped';

	return {
		state: state,
		pid: p,
		current: rd(CURFILE),
		mode: rd(MODEFILE) || 'none',
		list: length(read_list()),
		volume: volume,
		has_bluealsa: trim(sh('command -v bluealsactl >/dev/null 2>&1 && echo yes')) === 'yes',
	};
};

const methods = {
	list: { call: () => ({ files: list_files() }) },
	browse: { args: { path: '' }, call: (req) => browse_dir(trim(req.args.path || '')) },
	play: { args: { path: '', all: '' }, call: (req) => do_play(trim(req.args.path || ''), trim(req.args.all || '')) },
	pause: { call: () => do_pause() },
	resume: { call: () => do_resume() },
	stop: { call: () => do_stop() },
	volume: { args: { volume: 0 }, call: (req) => do_volume(req.args.volume) },
	seek: { args: { seconds: 0 }, call: (req) => do_seek(req.args.seconds) },
	mode: { args: { mode: '' }, call: (req) => do_mode(trim(req.args.mode || 'none')) },
	status: { call: () => do_status() },
	progress: { call: () => do_progress() },
};

return { 'luci.music': methods };