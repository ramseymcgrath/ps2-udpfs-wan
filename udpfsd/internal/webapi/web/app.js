// udpfsd admin UI: server status, live sessions, the game library, devices
// and recent log lines, read from /api/v1. No build step: React and the
// Switchyard components are loaded as plain scripts by index.html.
(function () {
  'use strict';

  var S = window.Switchyard;
  var h = React.createElement;
  var useState = React.useState, useEffect = React.useEffect, useRef = React.useRef, useCallback = React.useCallback;

  var TOKEN_KEY = 'udpfsd.token';
  var THEME_KEY = 'udpfsd.theme';
  var PAGES = ['overview', 'sessions', 'library', 'devices', 'logs'];

  // ---------- storage ----------

  function load(key) {
    try { return localStorage.getItem(key) || ''; } catch (e) { return ''; }
  }
  function save(key, value) {
    try {
      if (value) localStorage.setItem(key, value); else localStorage.removeItem(key);
    } catch (e) { /* storage blocked: the value lasts until the page closes */ }
  }

  // ---------- API ----------

  function ApiError(status, message) {
    this.status = status;
    this.message = message;
  }
  ApiError.prototype = Object.create(Error.prototype);

  function api(token, method, path) {
    var headers = { Accept: 'application/json' };
    if (token) headers.Authorization = 'Bearer ' + token;
    return fetch(path, { method: method, headers: headers, cache: 'no-store', credentials: 'omit' }).then(function (res) {
      if (res.status === 204) return null;
      return res.json().catch(function () { return {}; }).then(function (body) {
        if (!res.ok) throw new ApiError(res.status, (body && body.error) || ('HTTP ' + res.status));
        return body;
      });
    }, function () {
      throw new ApiError(0, 'udpfsd is not answering');
    });
  }

  // usePoll fetches path every ms milliseconds while the tab is visible.
  // It returns [data, error, reload].
  function usePoll(token, path, ms, onAuth, enabled) {
    var st = useState(null), data = st[0], setData = st[1];
    var et = useState(null), err = et[0], setErr = et[1];
    var tick = useState(0), bump = tick[1];
    var reload = useCallback(function () { bump(function (n) { return n + 1; }); }, []);
    useEffect(function () {
      if (enabled === false) return undefined;
      var alive = true, timer = null;
      function run() {
        if (document.hidden) { timer = setTimeout(run, ms); return; }
        api(token, 'GET', path).then(function (body) {
          if (!alive) return;
          setData(body);
          setErr(null);
        }, function (e) {
          if (!alive) return;
          if (e.status === 401) onAuth();
          setErr(e.message);
        }).then(function () {
          if (alive && ms > 0) timer = setTimeout(run, ms);
        });
      }
      run();
      return function () { alive = false; clearTimeout(timer); };
    }, [token, path, ms, enabled, tick[0]]);
    return [data, err, reload];
  }

  // ---------- formatting ----------

  function bytes(n) {
    if (n == null || isNaN(n)) return '-';
    var units = ['B', 'KB', 'MB', 'GB', 'TB'], i = 0;
    while (n >= 1024 && i < units.length - 1) { n /= 1024; i++; }
    return (i === 0 ? n : n.toFixed(n >= 100 ? 0 : 1)) + ' ' + units[i];
  }
  function splitBytes(n) {
    var s = bytes(n).split(' ');
    return { value: s[0], unit: s[1] || '' };
  }
  function rate(bps) {
    if (bps == null) return '-';
    return bytes(bps) + '/s';
  }
  function duration(sec) {
    if (sec == null || isNaN(sec)) return '-';
    sec = Math.max(0, Math.round(sec));
    var d = Math.floor(sec / 86400), hr = Math.floor(sec % 86400 / 3600), m = Math.floor(sec % 3600 / 60), s = sec % 60;
    if (d) return d + 'd ' + hr + 'h';
    if (hr) return hr + 'h ' + m + 'm';
    if (m) return m + 'm ' + s + 's';
    return s + 's';
  }
  function ago(ts, now) {
    if (!ts) return '-';
    var t = Date.parse(ts);
    if (isNaN(t) || t <= 0) return '-';
    return duration(((now || Date.now()) - t) / 1000) + ' ago';
  }
  function clock(ts) {
    var d = new Date(ts);
    if (isNaN(d.getTime())) return '';
    function p(n, w) { n = String(n); while (n.length < (w || 2)) n = '0' + n; return n; }
    return p(d.getHours()) + ':' + p(d.getMinutes()) + ':' + p(d.getSeconds()) + '.' + p(d.getMilliseconds(), 3);
  }
  function versionText(v) { return !v || v === 'unknown' ? 'development build' : 'udpfsd ' + v; }
  function num(n) { return n == null ? '-' : Number(n).toLocaleString(); }
  function plural(n, one, many) { return n + ' ' + (n === 1 ? one : many); }

  var STATE_TONE = { active: 'success', idle: 'neutral', unreachable: 'warning', displaced: 'danger' };
  var STATE_HELP = {
    active: 'Heard from the console in the last 10 seconds.',
    idle: 'Connected, nothing heard for a while.',
    unreachable: 'No ACKs for the dead-peer time. Kept so the console can resume.',
    displaced: 'Another session took this address. It closes once its replies are done.'
  };

  // ---------- throughput tracking ----------

  // useRates turns each session's cumulative tx_bytes into bytes per second
  // between two polls.
  function useRates(sessions) {
    var memo = useRef({ sessions: null, at: 0, tx: {}, rates: {} });
    var m = memo.current;
    if (sessions && sessions !== m.sessions) {
      var now = Date.now(), tx = {}, rates = {};
      sessions.forEach(function (s) {
        tx[s.id] = s.tx_bytes;
        var p = m.tx[s.id];
        if (p != null && m.at && now > m.at && s.tx_bytes >= p) rates[s.id] = (s.tx_bytes - p) * 1000 / (now - m.at);
      });
      memo.current = { sessions: sessions, at: now, tx: tx, rates: rates };
    }
    return memo.current.rates;
  }

  // ---------- small pieces ----------

  function Meter(props) {
    var pct = props.total > 0 ? Math.min(100, Math.max(0, props.used / props.total * 100)) : 0;
    var cls = 'ud-bar' + (pct >= 95 ? ' ud-bar-danger' : pct >= 85 ? ' ud-bar-warn' : '');
    return h('div', { className: cls, role: 'meter', 'aria-valuemin': 0, 'aria-valuemax': 100, 'aria-valuenow': Math.round(pct), 'aria-label': props.label },
      h('span', { style: { width: pct + '%' } }));
  }

  function KV(props) {
    return h('dl', { className: 'ud-kv' }, props.rows.filter(Boolean).map(function (r) {
      return [h('dt', { key: r[0] + ':k' }, r[0]), h('dd', { key: r[0] + ':v', className: r[2] ? 'ud-mono' : undefined }, r[1])];
    }));
  }

  function ErrorNote(props) {
    if (!props.error) return null;
    return h('div', { className: 'ud-section' }, h(S.Toast, { tone: 'danger', title: props.title || 'Could not load this page', description: props.error }));
  }

  function playingText(s) {
    var games = (s.playing || []).filter(function (p) { return p.kind === 'game'; });
    if (games.length) return games.map(function (g) { return g.title; }).join(', ');
    if ((s.playing || []).length) return plural(s.playing.length, 'file open', 'files open');
    return '';
  }

  // ---------- pages ----------

  function Overview(props) {
    var st = props.status, sessions = props.sessions || [], lib = props.library;
    if (!st) return h(EmptyLoading, { error: props.error });
    var srv = st.server, c = st.counters;
    var active = sessions.filter(function (s) { return s.state === 'active'; }).length;
    var total = 0;
    Object.keys(props.rates).forEach(function (k) { total += props.rates[k]; });
    var tp = splitBytes(total);
    var store = st.storage;
    var storeVal = store && !store.error ? splitBytes(store.free_bytes) : null;

    var stats = h('div', { className: 'ud-grid ud-grid-4' },
      h(S.StatCard, { label: 'Sessions', value: String(c.sessions), hint: active + ' active, ' + (c.sessions - active) + ' waiting' }),
      h(S.StatCard, { label: 'Sending', value: tp.value, unit: tp.unit + '/s', hint: 'to all consoles' }),
      h(S.StatCard, { label: 'Games', value: lib && lib.available ? num(lib.games.length) : '-',
        hint: lib && lib.available ? bytes(lib.game_bytes) + ' of disc images' : (st.fs.block_device ? 'block device only' : 'scanning') }),
      storeVal
        ? h(S.StatCard, { label: 'Free space', value: storeVal.value, unit: storeVal.unit, hint: 'of ' + bytes(store.total_bytes) })
        : h(S.StatCard, { label: 'Free space', value: '-', hint: store && store.error ? store.error : 'no file root' }));

    var server = h(S.Card, { title: 'Server', description: versionText(st.version) + ', up ' + duration(st.uptime_s) },
      h(KV, { rows: [
        ['Discovery', srv.discovery_addr + ' (UDP)', true],
        ['Data', srv.data_addr + ' (UDP)', true],
        srv.nstat_addr ? ['NSTAT', srv.nstat_addr + ' (UDP)', true] : null,
        ['Max payload', srv.max_payload + ' bytes'],
        ['Max sessions', srv.max_sessions > 0 ? String(srv.max_sessions) : 'no limit'],
        ['Queued replies', String(srv.queued_replies)],
        ['Max burst', srv.max_burst < 0 ? 'no cap' : srv.max_burst + ' packets'],
        ['Dead peer', duration(srv.dead_peer_s)],
        ['Idle timeout', duration(srv.idle_ttl_s)],
        ['Device keys', srv.keys_required ? 'required' : 'off: any console can connect']
      ] }));

    var fs = st.fs;
    var files = h(S.Card, { title: 'Files' },
      h(KV, { rows: [
        fs.root ? ['Root', fs.root, true] : null,
        fs.block_device ? ['Block device', fs.block_device, true] : null,
        ['Writes', fs.read_only ? 'read-only' : fs.writable.length ? 'only ' + fs.writable.join(', ') : 'anywhere under the root'],
        ['Decompression', fs.compression.length ? fs.compression.join(', ') : 'off']
      ] }),
      store && !store.error ? h('div', { style: { marginTop: 'var(--space-4)' } },
        h('div', { className: 'ud-muted', style: { fontSize: '12px' } }, bytes(store.used_bytes) + ' used of ' + bytes(store.total_bytes)),
        h(Meter, { used: store.used_bytes, total: store.total_bytes, label: 'Disk used' })) : null);

    var counters = h(S.Card, { title: 'Since start', description: 'Counters reset when udpfsd restarts.' },
      h(KV, { rows: [
        ['Writes applied', num(c.writes_applied)],
        ['Resumed sessions', num(c.resumes)],
        ['Address changes', num(c.rebinds)],
        ['Session resets', num(c.resets)],
        ['Unreachable consoles', num(c.dead_peers)],
        ['Evicted sessions', num(c.evicted)],
        srv.keys_required ? ['Refused connections', num(c.auth_rejected)] : null,
        srv.keys_required ? ['Address lockouts', num(c.auth_lockouts)] : null
      ] }));

    return h(React.Fragment, null,
      h(S.PageHeader, { title: 'Overview', description: 'What udpfsd is serving right now.' }),
      h(ErrorNote, { error: props.error }),
      stats,
      h('div', { className: 'ud-grid ud-grid-2' }, server, h('div', { className: 'sy-stack' }, files, counters)));
  }

  function EmptyLoading(props) {
    if (props.error) return h(S.EmptyState, { icon: 'alert-triangle', title: 'Could not reach udpfsd', description: props.error });
    return h(S.EmptyState, { icon: 'loader', title: 'Loading' });
  }

  function Sessions(props) {
    var sel = useState(null);
    var busy = useState(false);
    var sessions = props.sessions;
    if (!sessions) return h(React.Fragment, null, h(S.PageHeader, { title: 'Sessions' }), h(EmptyLoading, { error: props.error }));
    var now = Date.now();
    var picked = sessions.filter(function (s) { return s.id === sel[0]; })[0] || null;

    function disconnect(s) {
      var what = playingText(s);
      if (!window.confirm('Disconnect session ' + s.id + ' from ' + s.addr + '?' + (what ? '\n\nIt has open: ' + what + '.' : '') +
        '\n\nThe console loses its open files. It can connect again on its own.')) return;
      busy[1](true);
      api(props.token, 'DELETE', '/api/v1/sessions/' + encodeURIComponent(s.id)).then(function () {
        props.toast('success', 'Session ' + s.id + ' disconnected');
        sel[1](null);
        props.reload();
      }, function (e) {
        if (e.status === 401) props.onAuth();
        props.toast('danger', 'Could not disconnect ' + s.id, e.message);
      }).then(function () { busy[1](false); });
    }

    var table = h(S.DataTable, {
      caption: 'Sessions', rows: sessions, rowKey: 'id', selectedKey: sel[0] || undefined,
      onRowClick: function (r) { sel[1](r.id === sel[0] ? null : r.id); },
      defaultSort: { key: 'last_rx', dir: 'desc' },
      empty: 'No consoles connected. Sessions show up here when a PS2 connects.',
      columns: [
        { key: 'id', header: 'Session', mono: true, sortable: true },
        { key: 'state', header: 'State', sortable: true, render: function (r) {
          return h(S.Badge, { tone: STATE_TONE[r.state] || 'neutral', dot: r.state === 'active', title: STATE_HELP[r.state] }, r.state);
        } },
        { key: 'addr', header: 'Address', mono: true, sortable: true, render: function (r) {
          return h('span', null, r.addr, r.device ? h('span', { className: 'ud-sub' }, r.device) : null);
        } },
        { key: 'playing', header: 'Playing', sortValue: playingText, sortable: true, render: function (r) {
          var t = playingText(r);
          return t ? h('span', { className: 'ud-title' }, t) : h('span', { className: 'ud-muted' }, 'nothing open');
        } },
        { key: 'rate', header: 'Sending', align: 'right', mono: true, sortable: true,
          sortValue: function (r) { return props.rates[r.id] || 0; },
          render: function (r) { return props.rates[r.id] != null ? rate(props.rates[r.id]) : '-'; } },
        { key: 'srtt_ms', header: 'RTT', align: 'right', mono: true, sortable: true, render: function (r) { return r.srtt_ms.toFixed(1) + ' ms'; } },
        { key: 'retransmits', header: 'Resent', align: 'right', mono: true, sortable: true,
          sortValue: function (r) { return r.data_sent ? r.retransmits / r.data_sent : 0; },
          render: function (r) { return r.data_sent ? (r.retransmits / r.data_sent * 100).toFixed(1) + '%' : '-'; } },
        { key: 'last_rx', header: 'Last heard', sortable: true, sortValue: function (r) { return Date.parse(r.last_rx) || 0; },
          render: function (r) { return ago(r.last_rx, now); } }
      ]
    });

    var detail = picked ? h(S.Card, { className: 'ud-detail', title: 'Session ' + picked.id, description: STATE_HELP[picked.state],
      actions: h(S.IconButton, { icon: 'x', label: 'Close details', onClick: function () { sel[1](null); } }) },
      h('div', { className: 'ud-grid ud-grid-2', style: { marginBottom: 0 } },
        h(KV, { rows: [
          ['Address', picked.addr, true],
          picked.device ? ['Device', picked.device, true] : null,
          ['Connected', ago(picked.created, now)],
          ['Last heard', ago(picked.last_rx, now)],
          ['Epoch', String(picked.epoch)],
          ['Payload', picked.max_payload + ' bytes'],
          ['Open', (picked.playing || []).length ? h('ul', { className: 'ud-list' }, picked.playing.map(function (p) {
            return h('li', { key: p.path }, p.kind === 'game' ? h('span', null, h('span', { className: 'ud-title' }, p.title), p.title_id ? ' ' + p.title_id : '') : p.title);
          })) : 'nothing']
        ] }),
        h(KV, { rows: [
          ['Sent', bytes(picked.tx_bytes)],
          ['RTT / RTO', picked.srtt_ms.toFixed(1) + ' ms / ' + picked.rto_ms.toFixed(0) + ' ms'],
          ['Window', picked.cwnd + ' packets'],
          ['Packets', num(picked.data_sent) + ' sent, ' + num(picked.retransmits) + ' resent, ' + num(picked.timeouts) + ' timeouts'],
          ['ACKs', num(picked.acks_recv)],
          ['Requests', num(picked.completed) + ' done, ' + picked.queue_depth + ' queued, ' + picked.outstanding + ' sending'],
          ['Duplicates', num(picked.dup_data) + ' data, ' + num(picked.stale_epoch) + ' old epoch'],
          ['Address changes', num(picked.rebinds)]
        ] })),
      h('div', { className: 'ud-actions' },
        h(S.Button, { variant: 'danger', icon: 'stop', loading: busy[0], onClick: function () { disconnect(picked); } }, 'Disconnect session'))) : null;

    return h(React.Fragment, null,
      h(S.PageHeader, { title: 'Sessions', description: 'Consoles connected over UDPRDMA v2. Select one for details.',
        actions: h(S.Button, { icon: 'refresh', onClick: props.reload }, 'Refresh') }),
      h(ErrorNote, { error: props.error }),
      table, detail);
  }

  function Library(props) {
    var tab = useState('DVD');
    var filter = useState('');
    var lib = props.library;
    var header = h(S.PageHeader, { title: 'Library', description: 'Disc images under DVD/ and CD/, and memory cards under VMC/.',
      actions: h(S.Button, { icon: 'refresh', loading: props.refreshing, onClick: props.refresh }, 'Rescan') });
    if (!lib) return h(React.Fragment, null, header, h(EmptyLoading, { error: props.error }));
    if (!lib.available) {
      return h(React.Fragment, null, header, h(S.EmptyState, { icon: 'database', title: 'No file root',
        description: 'udpfsd is serving a block device only, so there is no folder to list.' }));
    }
    var q = filter[0].trim().toLowerCase();
    var inUse = lib.in_use || {};
    var dvd = lib.games.filter(function (g) { return g.media === 'DVD'; });
    var cd = lib.games.filter(function (g) { return g.media === 'CD'; });
    var cards = lib.memory_cards;

    function match(text) { return !q || text.toLowerCase().indexOf(q) !== -1; }
    function useBadge(path) {
      var ids = inUse[path];
      return ids && ids.length ? h(S.Badge, { tone: 'success', dot: true, title: 'Session ' + ids.join(', ') }, 'in use') : null;
    }

    var table;
    if (tab[0] === 'VMC') {
      table = h(S.DataTable, {
        caption: 'Memory cards', rowKey: 'path', rows: cards.filter(function (c) { return match(c.name); }),
        defaultSort: { key: 'name', dir: 'asc' },
        empty: q ? 'No memory cards match "' + filter[0] + '".' : 'No memory cards in VMC/.',
        columns: [
          { key: 'name', header: 'Card', sortable: true, render: function (r) { return h('span', null, h('span', { className: 'ud-title' }, r.name), ' ', useBadge(r.path)); } },
          { key: 'path', header: 'File', mono: true },
          { key: 'size', header: 'Size', align: 'right', mono: true, sortable: true, render: function (r) { return bytes(r.size); } },
          { key: 'modified', header: 'Changed', sortable: true, sortValue: function (r) { return Date.parse(r.modified) || 0; },
            render: function (r) { return ago(r.modified); } }
        ]
      });
    } else {
      var rows = (tab[0] === 'DVD' ? dvd : cd).filter(function (g) { return match(g.title) || match(g.title_id || '') || match(g.path); });
      table = h(S.DataTable, {
        caption: tab[0] + ' games', rowKey: 'path', rows: rows,
        defaultSort: { key: 'title', dir: 'asc' },
        empty: q ? 'No games match "' + filter[0] + '".' : 'No disc images in ' + tab[0] + '/.',
        columns: [
          { key: 'title', header: 'Game', sortable: true, render: function (r) {
            return h('span', null, h('span', { className: 'ud-title' }, r.title), ' ', useBadge(r.path), h('span', { className: 'ud-sub ud-mono' }, r.path));
          } },
          { key: 'title_id', header: 'Title ID', mono: true, sortable: true, render: function (r) { return r.title_id || h('span', { className: 'ud-muted' }, 'none'); } },
          { key: 'format', header: 'Format', sortable: true, render: function (r) {
            return r.playable ? r.format : h(S.Badge, { tone: 'warning', title: 'This udpfsd build does not decompress ' + r.format + ', or decompression is off.' }, r.format + ' not served');
          } },
          { key: 'size', header: 'Size', align: 'right', mono: true, sortable: true, render: function (r) { return bytes(r.size); } },
          { key: 'modified', header: 'Added', sortable: true, sortValue: function (r) { return Date.parse(r.modified) || 0; },
            render: function (r) { return ago(r.modified); } }
        ]
      });
    }

    return h(React.Fragment, null, header,
      h(ErrorNote, { error: props.error }),
      lib.errors.length ? h(ErrorNote, { title: 'Some folders could not be read', error: lib.errors.join('; ') }) : null,
      h('div', { className: 'ud-toolbar' },
        h(S.Tabs, { label: 'Library sections', value: tab[0], onChange: tab[1], items: [
          { id: 'DVD', label: 'DVD', count: dvd.length },
          { id: 'CD', label: 'CD', count: cd.length },
          { id: 'VMC', label: 'Memory cards', count: cards.length }] }),
        h(S.Input, { icon: 'search', placeholder: 'Filter by name or title ID', value: filter[0], 'aria-label': 'Filter',
          onChange: function (e) { filter[1](e.target.value); } })),
      table,
      h('p', { className: 'ud-muted', style: { fontSize: '12px', marginTop: 'var(--space-2)' } },
        'Scanned ' + ago(lib.scanned_at) + ' in ' + lib.scan_ms + ' ms.'));
  }

  function Devices(props) {
    var busy = useState('');
    var dv = props.devices;
    var header = h(S.PageHeader, { title: 'Devices', description: 'Consoles allowed in by the keys file.' });
    if (!dv) return h(React.Fragment, null, header, h(EmptyLoading, { error: props.error }));
    if (!dv.keys_required) {
      return h(React.Fragment, null, header, h(S.EmptyState, { icon: 'lock', title: 'Device keys are off',
        description: 'Any console that finds udpfsd can connect. Start it with -keys to allow only listed devices. Do this whenever the UDP ports are reachable from the internet.' }));
    }
    function forget(d) {
      if (!window.confirm('Forget ' + d.mac + '?\n\nIt frees a shared-key slot. The console is let back in if it connects again while a slot is free.')) return;
      busy[1](d.mac);
      api(props.token, 'DELETE', '/api/v1/devices/' + encodeURIComponent(d.mac)).then(function () {
        props.toast('success', d.mac + ' forgotten');
        props.reload();
      }, function (e) {
        if (e.status === 401) props.onAuth();
        props.toast('danger', 'Could not forget ' + d.mac, e.message);
      }).then(function () { busy[1](''); });
    }
    var shared = dv.devices.filter(function (d) { return d.kind === 'shared'; }).length;
    var cap = dv.shared_key
      ? (dv.max_devices > 0 ? shared + ' of ' + dv.max_devices + ' shared-key slots used' : 'Shared key on, no device limit') +
        (dv.remembered ? '' : '. Shared-key devices are forgotten when udpfsd restarts.')
      : 'No shared key: only devices with a key line of their own.';
    return h(React.Fragment, null, header,
      h(ErrorNote, { error: props.error }),
      h('p', { className: 'ud-muted', style: { marginTop: 0 } }, cap),
      h(S.DataTable, {
        caption: 'Devices', rowKey: 'mac', rows: dv.devices,
        empty: 'No devices yet.',
        columns: [
          { key: 'mac', header: 'MAC address', mono: true, sortable: true },
          { key: 'kind', header: 'Key', sortable: true, render: function (r) {
            return r.kind === 'own_key' ? h(S.Badge, { tone: 'accent' }, 'own key') : h(S.Badge, null, 'shared key');
          } },
          { key: 'sessions', header: 'Connected', sortable: true, sortValue: function (r) { return r.sessions.length; }, render: function (r) {
            return r.sessions.length ? h(S.Badge, { tone: 'success', dot: true }, plural(r.sessions.length, 'session', 'sessions')) : h('span', { className: 'ud-muted' }, 'no');
          } },
          { key: 'note', header: 'Note', render: function (r) { return r.note || ''; } },
          { key: 'act', header: '', align: 'right', render: function (r) {
            if (r.kind !== 'shared' || r.note) return null;
            return h(S.Button, { size: 'sm', variant: 'ghost', icon: 'trash', loading: busy[0] === r.mac, onClick: function (e) { e.stopPropagation(); forget(r); } }, 'Forget');
          } }
        ]
      }),
      h('p', { className: 'ud-muted', style: { fontSize: '12px', marginTop: 'var(--space-2)' } },
        'Devices with a key of their own are managed in the keys file.'));
  }

  // Log lines from Go's log package start with a date and time; the UI shows
  // its own time column, so that prefix is dropped.
  var LOG_PREFIX = /^\d{4}\/\d{2}\/\d{2} \d{2}:\d{2}:\d{2}(\.\d+)? /;
  var LOG_SOURCE = /^([a-z0-9_.-]+): /i;
  function logLevel(msg) {
    var m = msg.toLowerCase();
    if (/panic|failed|fatal|error|could not/.test(m)) return 'error';
    if (/ignored|refused|unreachable|displaced|evicting|lockout|ignoring|warning/.test(m)) return 'warn';
    return 'info';
  }
  function toLogLine(l) {
    var msg = l.msg.replace(LOG_PREFIX, '');
    var src = '';
    var m = LOG_SOURCE.exec(msg);
    if (m) { src = m[1]; msg = msg.slice(m[0].length); }
    return { id: l.seq, ts: clock(l.ts), level: logLevel(msg), source: src, msg: msg };
  }

  function Logs(props) {
    var lines = useState([]);
    var last = useRef(0);
    var err = useState(null);
    var paused = useState(false);
    var filter = useState('');
    var token = props.token, onAuth = props.onAuth;
    useEffect(function () {
      var alive = true, timer = null;
      function run() {
        if (paused[0] || document.hidden) { timer = setTimeout(run, 2000); return; }
        api(token, 'GET', '/api/v1/logs?after=' + last.current + '&limit=1000').then(function (body) {
          if (!alive) return;
          err[1](null);
          if (body.last < last.current) last.current = 0; // udpfsd restarted
          if (body.lines.length) {
            last.current = body.lines[body.lines.length - 1].seq;
            var add = body.lines.map(toLogLine);
            lines[1](function (prev) {
              var next = prev.concat(add);
              return next.length > 2000 ? next.slice(next.length - 2000) : next;
            });
          }
        }, function (e) {
          if (!alive) return;
          if (e.status === 401) onAuth();
          err[1](e.message);
        }).then(function () { if (alive) timer = setTimeout(run, 2000); });
      }
      run();
      return function () { alive = false; clearTimeout(timer); };
    }, [token, paused[0]]);
    var q = filter[0].trim().toLowerCase();
    var shown = q ? lines[0].filter(function (l) { return (l.source + ': ' + l.msg).toLowerCase().indexOf(q) !== -1; }) : lines[0];
    return h(React.Fragment, null,
      h(S.PageHeader, { title: 'Logs', description: 'The most recent lines udpfsd logged, newest last.',
        actions: h(React.Fragment, null,
          h(S.Button, { icon: paused[0] ? 'play' : 'stop', onClick: function () { paused[1](!paused[0]); } }, paused[0] ? 'Resume' : 'Pause'),
          h(S.Button, { icon: 'trash', variant: 'ghost', onClick: function () { lines[1]([]); } }, 'Clear')) }),
      h(ErrorNote, { error: err[0] }),
      h('div', { className: 'ud-toolbar' },
        h(S.Input, { icon: 'search', placeholder: 'Filter lines', value: filter[0], 'aria-label': 'Filter lines',
          onChange: function (e) { filter[1](e.target.value); } }),
        h('span', { className: 'ud-muted', style: { fontSize: '12px' } }, plural(shown.length, 'line', 'lines'))),
      h(S.LogViewer, { lines: shown, height: 'calc(100vh - 260px)', follow: !paused[0] }));
  }

  // ---------- token gate ----------

  function TokenGate(props) {
    var v = useState('');
    var show = useState(false);
    return h('div', { className: 'ud-gate' },
      h(S.Card, { title: 'udpfsd admin', description: props.wrong ? 'That token was not accepted.' : 'Enter the token udpfsd was started with (-http-token or HTTP_TOKEN).' },
        h('form', { onSubmit: function (e) { e.preventDefault(); if (v[0].trim()) props.onToken(v[0].trim()); } },
          h(S.Field, { label: 'Token', error: props.wrong ? 'Check the token and try again.' : undefined },
            h(S.Input, { type: show[0] ? 'text' : 'password', mono: true, autoFocus: true, autoComplete: 'current-password',
              value: v[0], onChange: function (e) { v[1](e.target.value); } })),
          h('div', { className: 'sy-row' },
            h(S.Button, { type: 'submit', variant: 'primary', icon: 'key', disabled: !v[0].trim() }, 'Open'),
            h(S.Button, { type: 'button', variant: 'ghost', icon: show[0] ? 'eye-off' : 'eye', onClick: function () { show[1](!show[0]); } }, show[0] ? 'Hide' : 'Show')),
          h('p', { className: 'ud-muted', style: { fontSize: '12px', margin: 0 } }, 'The token is kept in this browser until you sign out.'))));
  }

  // ---------- app ----------

  function pageFromHash() {
    var p = (location.hash || '').replace(/^#\/?/, '');
    return PAGES.indexOf(p) !== -1 ? p : 'overview';
  }

  function App() {
    var tk = useState(load(TOKEN_KEY)), token = tk[0];
    var gate = useState(null); // null, 'need' or 'wrong'
    var page = useState(pageFromHash());
    var theme = useState(document.documentElement.getAttribute('data-theme') || '');
    var toasts = useState([]);
    var toastSeq = useRef(0);
    var libRefreshing = useState(false);

    useEffect(function () {
      function onHash() { page[1](pageFromHash()); }
      window.addEventListener('hashchange', onHash);
      return function () { window.removeEventListener('hashchange', onHash); };
    }, []);

    var onAuth = useCallback(function () { gate[1](function (g) { return g || (load(TOKEN_KEY) ? 'wrong' : 'need'); }); }, []);
    var paused = gate[0] != null;

    var statusP = usePoll(token, '/api/v1/status', 2000, onAuth, !paused);
    var sessionsP = usePoll(token, '/api/v1/sessions', 2000, onAuth, !paused);
    var libraryP = usePoll(token, '/api/v1/library', 30000, onAuth, !paused);
    var status = statusP[0];
    var keys = status && status.server.keys_required;
    var devicesP = usePoll(token, '/api/v1/devices', 10000, onAuth, !paused && (page[0] === 'devices' || !!keys));
    var sessions = sessionsP[0] ? sessionsP[0].sessions : null;
    var rates = useRates(sessions);

    function toast(tone, title, description) {
      var id = ++toastSeq.current;
      toasts[1](function (t) { return t.concat({ id: id, tone: tone, title: title, description: description }); });
      setTimeout(function () { toasts[1](function (t) { return t.filter(function (x) { return x.id !== id; }); }); }, 6000);
    }

    function setToken(t) {
      save(TOKEN_KEY, t);
      tk[1](t);
      gate[1](null);
    }
    function signOut() {
      save(TOKEN_KEY, '');
      tk[1]('');
      gate[1]('need');
    }
    function cycleTheme() {
      // follow the OS -> dark -> light -> follow the OS
      var next = theme[0] === '' ? 'dark' : theme[0] === 'dark' ? 'light' : '';
      if (next) document.documentElement.setAttribute('data-theme', next); else document.documentElement.removeAttribute('data-theme');
      save(THEME_KEY, next);
      theme[1](next);
    }
    function refreshLibrary() {
      libRefreshing[1](true);
      api(token, 'GET', '/api/v1/library?refresh=1').then(function () {
        libraryP[2]();
      }, function (e) {
        if (e.status === 401) onAuth();
        toast('danger', 'Rescan failed', e.message);
      }).then(function () { libRefreshing[1](false); });
    }

    if (gate[0]) return h(TokenGate, { wrong: gate[0] === 'wrong', onToken: setToken });

    function go(id) { location.hash = '#/' + id; page[1](id); }
    var sessionCount = sessions ? sessions.length : undefined;
    var lib = libraryP[0];
    var sidebar = h(S.Sidebar, { brand: 'udpfsd', value: page[0], onSelect: go, label: 'udpfsd',
      sections: [
        { items: [
          { id: 'overview', label: 'Overview', icon: 'home' },
          { id: 'sessions', label: 'Sessions', icon: 'activity', count: sessionCount },
          { id: 'library', label: 'Library', icon: 'layers', count: lib && lib.available ? lib.games.length : undefined }] },
        { label: 'Server', items: [
          { id: 'devices', label: 'Devices', icon: 'key', count: keys && devicesP[0] ? devicesP[0].devices.length : undefined },
          { id: 'logs', label: 'Logs', icon: 'terminal' }] }],
      footer: status ? h('div', { className: 'sy-nav-label', style: { padding: 'var(--space-2) var(--space-3)' } }, versionText(status.version)) : null });

    var online = !statusP[1];
    var themeLabel = theme[0] === 'dark' ? 'Theme: dark' : theme[0] === 'light' ? 'Theme: light' : 'Theme: follow the system';
    var topbar = h(S.TopBar, {
      crumbs: ['udpfsd', page[0].charAt(0).toUpperCase() + page[0].slice(1)],
      env: status ? { label: online ? 'Online' : 'Offline', tone: online ? 'success' : 'danger' } : undefined,
      actions: h(React.Fragment, null,
        h(S.IconButton, { icon: 'eye', label: themeLabel, onClick: cycleTheme }),
        token ? h(S.IconButton, { icon: 'lock', label: 'Sign out', onClick: signOut }) : null)
    });

    var body;
    switch (page[0]) {
      case 'sessions':
        body = h(Sessions, { token: token, sessions: sessions, rates: rates, error: sessionsP[1], reload: sessionsP[2], toast: toast, onAuth: onAuth });
        break;
      case 'library':
        body = h(Library, { library: lib, error: libraryP[1], refresh: refreshLibrary, refreshing: libRefreshing[0] });
        break;
      case 'devices':
        body = h(Devices, { token: token, devices: devicesP[0], error: devicesP[1], reload: devicesP[2], toast: toast, onAuth: onAuth });
        break;
      case 'logs':
        body = h(Logs, { token: token, onAuth: onAuth });
        break;
      default:
        body = h(Overview, { status: status, sessions: sessions, library: lib, rates: rates, error: statusP[1] });
    }

    return h(React.Fragment, null,
      h(S.AppShell, { sidebar: sidebar, topbar: topbar }, body),
      h('div', { className: 'ud-toasts', 'aria-live': 'polite' }, toasts[0].map(function (t) {
        return h(S.Toast, { key: t.id, tone: t.tone, title: t.title, description: t.description,
          onClose: function () { toasts[1](function (all) { return all.filter(function (x) { return x.id !== t.id; }); }); } });
      })));
  }

  ReactDOM.createRoot(document.getElementById('root')).render(h(App));
})();
