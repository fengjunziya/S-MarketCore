const paths = {
  columns: 'M3 4h18v16H3z M8 4v16',
  grid: 'M3 3h7v7H3z M14 3h7v7h-7z M3 14h7v7H3z M14 14h7v7h-7z',
  layers: 'm3 8 9-5 9 5-9 5z M3 12l9 5 9-5 M3 16l9 5 9-5',
  list: 'M8 6h13 M8 12h13 M8 18h13 M3 6h.2 M3 12h.2 M3 18h.2',
  archive: 'M3 4h18v5H3z M5 9v11h14V9 M9 13h6',
  radio: 'M9 8a6 6 0 0 0 0 8 M15 8a6 6 0 0 1 0 8 M6 5a10 10 0 0 0 0 14 M18 5a10 10 0 0 1 0 14 M12 12h.1',
  terminal: 'm4 6 5 5-5 5 M12 17h7',
  menu: 'M3 6h18 M3 12h18 M3 18h18',
  download: 'M12 3v12 m-5-5 5 5 5-5 M4 16v4h16v-4',
  upload: 'M12 16V4 m-5 5 5-5 5 5 M4 16v4h16v-4',
  sliders: 'M3 7h8 m4 0h6 M3 17h3 m4 0h11 M11 4v6 M7 14v6',
  play: 'm7 4 13 8-13 8z',
  pause: 'M8 5v14 M16 5v14',
  stop: 'M6 6h12v12H6z',
  chart: 'M3 4v16h18 M6 15l5-6 4 3 5-7',
  wallet: 'M3 6h17v14H3z M3 6l13-3v3 M15 11h6v5h-6z',
  receipt: 'M5 3l3 2 4-2 4 2 3-2v18l-3-2-4 2-4-2-3 2z M8 9h8 M8 13h6',
  x: 'm6 6 12 12 M18 6 6 18',
  right: 'm9 5 7 7-7 7',
  left: 'm15 5-7 7 7 7',
  arrow: 'M4 12h15 m-6-6 6 6-6 6',
  clock: 'M21 12a9 9 0 1 1-18 0 9 9 0 0 1 18 0 M12 7v5l3 2',
  pulse: 'M2 12h5l3-7 4 14 3-7h5',
  pie: 'M11 3a9 9 0 1 0 10 10H11z M15 3v6h6a8 8 0 0 0-6-6',
};
export const $ = (q, root = document) => root.querySelector(q);
export const $$ = (q, root = document) => [...root.querySelectorAll(q)];
export const esc = (value) =>
  String(value ?? '').replace(
    /[&<>"']/g,
    (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c],
  );
export const icon = (name) =>
  '<svg class="icon" aria-hidden="true" viewBox="0 0 24 24"><path d="' +
  (paths[name] || paths.list) +
  '"/></svg>';
function icons(root = document) {
  for (const node of $$('i[data-icon]', root)) node.innerHTML = icon(node.dataset.icon);
}
export const num = (value, min = 2, max = min) =>
  value == null || value === '' || !Number.isFinite(Number(value))
    ? '—'
    : Number(value).toLocaleString('en-US', { minimumFractionDigits: min, maximumFractionDigits: max });
export const elapsed = (seconds) => {
  if (seconds == null) return '—';
  const n = Math.max(0, seconds);
  return String(Math.floor(n / 60)).padStart(2, '0') + ':' + String(Math.floor(n % 60)).padStart(2, '0');
};
export const micros = (us) => (us == null ? '—' : (us / 1e6).toFixed(3) + ' s');
export const tag = (value, cls = '') => '<span class="tag ' + cls + '">' + esc(value) + '</span>';
export function segments(items, active, attr) {
  return (
    '<div class="seg" role="group">' +
    items
      .map(
        ([key, label]) =>
          '<button type="button" ' +
          attr +
          '="' +
          key +
          '" class="' +
          (key === active ? 'on' : '') +
          '" aria-pressed="' +
          (key === active) +
          '">' +
          label +
          '</button>',
      )
      .join('') +
    '</div>'
  );
}
export function field(name, label, value, { type = 'number', min, max, step = 'any', items } = {}) {
  const input = items
    ? '<select name="' +
      name +
      '" id="f-' +
      name +
      '">' +
      items
        .map(
          ([v, t]) =>
            '<option value="' +
            esc(v) +
            '"' +
            (String(v) === String(value) ? ' selected' : '') +
            '>' +
            esc(t) +
            '</option>',
        )
        .join('') +
      '</select>'
    : '<input required id="f-' +
      name +
      '" name="' +
      name +
      '" type="' +
      type +
      '" value="' +
      esc(value) +
      '" step="' +
      step +
      '"' +
      (min != null ? ' min="' + min + '"' : '') +
      (max != null ? ' max="' + max + '"' : '') +
      '>';
  return (
    '<div class="form-block"><label class="field-label" for="f-' +
    name +
    '">' +
    label +
    '</label>' +
    input +
    '</div>'
  );
}
function geometry(canvas) {
  const box = canvas.getBoundingClientRect(),
    ratio = Math.min(window.devicePixelRatio || 1, 2);
  if (box.width < 2 || box.height < 2) return null;
  const width = Math.round(box.width * ratio),
    height = Math.round(box.height * ratio);
  if (canvas.width !== width || canvas.height !== height) {
    canvas.width = width;
    canvas.height = height;
  }
  const ctx = canvas.getContext('2d');
  ctx.setTransform(ratio, 0, 0, ratio, 0, 0);
  ctx.clearRect(0, 0, box.width, box.height);
  return { ctx, w: box.width, h: box.height };
}
const sparkSeries = new WeakMap();
const sparkObserver = new ResizeObserver((entries) => {
  for (const { target: canvas } of entries) {
    const data = sparkSeries.get(canvas);
    const area = geometry(canvas);
    if (!data || !area) continue;
    const { values, color } = data;
    const { ctx, w, h } = area;
    const low = Math.min(...values);
    const high = Math.max(...values);
    ctx.strokeStyle = getComputedStyle(document.body).getPropertyValue(color);
    ctx.lineWidth = 1.5;
    ctx.beginPath();
    values.forEach((value, index) => {
      const x = 1 + ((w - 2) * index) / (values.length - 1);
      const y = high === low ? h / 2 : h - 2 - ((h - 4) * (value - low)) / (high - low);
      if (index) ctx.lineTo(x, y);
      else ctx.moveTo(x, y);
    });
    ctx.stroke();
  }
});

export function metrics(items) {
  sparkObserver.disconnect();
  const target = $('#metrics');
  target.innerHTML = items
    .map(
      ([label, value, note, cls, series]) =>
        '<div class="metric"><label>' +
        esc(label) +
        '</label><strong class="' +
        (cls || '') +
        '">' +
        esc(value) +
        '</strong><small>' +
        esc(note) +
        '</small>' +
        (series ? '<canvas aria-hidden="true" class="spark"></canvas>' : '') +
        '</div>',
    )
    .join('');
  items.forEach((item, i) => {
    const canvas = target.children[i].querySelector('canvas');
    const values = (item[4] || []).filter((value) => value != null).map(Number);
    if (canvas && values.length > 1) {
      sparkSeries.set(canvas, { values, color: item[3] === 'loss' ? '--loss' : '--plot' });
      sparkObserver.observe(canvas);
    }
  });
}
export class SeriesChart {
  constructor(frame, onPick) {
    this.frame = frame;
    this.canvas = $('canvas', frame);
    this.tip = $('.chart-tip', frame);
    this.empty = $('.chart-empty', frame);
    this.onPick = onPick;
    this.options = {};
    this.points = [];
    this.hover = null;
    this.resize = new ResizeObserver(() => this.draw());
    this.resize.observe(frame);
    this.canvas.addEventListener('pointermove', (e) => {
      this.hover = e.offsetX;
      this.draw();
    });
    this.canvas.addEventListener('pointerleave', () => {
      this.hover = null;
      this.draw();
    });
    this.canvas.addEventListener('click', (event) => {
      if (!this.onPick) return;
      this.hover = event.offsetX;
      this.draw();
      if (this.near) this.onPick(this.near);
    });
  }
  set(points, options) {
    this.points = points;
    this.options = options;
    this.draw();
  }
  close() {
    this.resize.disconnect();
  }
  draw() {
    const g = geometry(this.canvas);
    if (!g) return;
    const { ctx, w, h } = g,
      o = this.options,
      style = getComputedStyle(document.body),
      tone = (n) => style.getPropertyValue(n).trim();
    const data = this.points,
      valid = data.filter((p) => p.v != null && Number.isFinite(p.v));
    this.near = null;
    this.tip.hidden = true;
    this.empty.hidden = valid.length > 0;
    if (!valid.length) return;
    const left = 9,
      right = w - (w < 390 ? 68 : 76),
      top = 15,
      bottom = h - 29,
      hasBars = !!o.bars;
    const plotBottom = hasBars ? bottom - Math.max(21, h * 0.14) - 10 : bottom - 5;
    const first = data[0].t,
      last = data[data.length - 1].t;
    let lo = Infinity,
      hi = -Infinity;
    for (const p of valid) {
      lo = Math.min(lo, p.v);
      hi = Math.max(hi, p.v);
    }
    const pad = (hi - lo) * 0.13 || Math.max(Math.abs(lo) * 0.000001, 0.001);
    lo -= pad;
    hi += pad;
    const X = (t) => left + ((t - first) / (last - first || 1)) * (right - left),
      Y = (v) => top + ((hi - v) / (hi - lo)) * (plotBottom - top);
    const vf = o.format || ((x) => num(x, 2)),
      tf = o.time || elapsed;
    ctx.font = '10px "Cascadia Mono",Consolas,monospace';
    ctx.textBaseline = 'middle';
    ctx.lineWidth = 1;
    const ticks = w < 420 ? 3 : 5;
    for (let i = 0; i < 5; i++) {
      const y = top + ((plotBottom - top) * i) / 4;
      ctx.strokeStyle = tone('--border');
      ctx.setLineDash([3, 5]);
      ctx.beginPath();
      ctx.moveTo(left, y);
      ctx.lineTo(right, y);
      ctx.stroke();
      ctx.fillStyle = tone('--dim');
      ctx.textAlign = 'left';
      ctx.fillText(vf(hi - ((hi - lo) * i) / 4), right + 6, y);
    }
    for (let i = 0; i < ticks; i++) {
      const t = first + ((last - first) * i) / (ticks - 1),
        x = left + ((right - left) * i) / (ticks - 1);
      ctx.strokeStyle = tone('--soft');
      ctx.beginPath();
      ctx.moveTo(x, top);
      ctx.lineTo(x, bottom);
      ctx.stroke();
      ctx.fillStyle = tone('--dim');
      ctx.textAlign = i === 0 ? 'left' : i === ticks - 1 ? 'right' : 'center';
      ctx.fillText(tf(t), x, bottom + 16);
    }
    ctx.setLineDash([]);
    const line = tone('--plot');
    const gradient = ctx.createLinearGradient(0, top, 0, plotBottom);
    gradient.addColorStop(0, line + '35');
    gradient.addColorStop(1, line + '03');
    let segment = [];
    const paint = () => {
      if (!segment.length) return;
      ctx.beginPath();
      segment.forEach((p, i) => {
        if (!i) ctx.moveTo(X(p.t), Y(p.v));
        else {
          if (o.step) ctx.lineTo(X(p.t), Y(segment[i - 1].v));
          ctx.lineTo(X(p.t), Y(p.v));
        }
      });
      ctx.strokeStyle = line;
      ctx.lineWidth = 1.8;
      ctx.lineJoin = 'round';
      ctx.stroke();
      ctx.lineTo(X(segment.at(-1).t), plotBottom);
      ctx.lineTo(X(segment[0].t), plotBottom);
      ctx.closePath();
      ctx.fillStyle = gradient;
      ctx.fill();
      segment = [];
    };
    for (const p of data) {
      if (p.v == null) paint();
      else segment.push(p);
    }
    paint();
    if (hasBars) {
      const bins = Array(Math.max(12, Math.floor((right - left) / 5))).fill(0);
      for (const p of data) {
        const i = Math.max(
          0,
          Math.min(bins.length - 1, Math.floor(((X(p.t) - left) / (right - left)) * bins.length)),
        );
        bins[i] += p.bar || 0;
      }
      const peak = Math.max(1, ...bins),
        bw = (right - left) / bins.length;
      ctx.fillStyle = line + '46';
      bins.forEach((v, i) => {
        const height = ((bottom - plotBottom - 7) * v) / peak;
        ctx.fillRect(left + i * bw, bottom - height, Math.max(1, bw - 1), height);
      });
    }
    const end = valid.at(-1),
      ey = Y(end.v);
    ctx.fillStyle = line;
    ctx.beginPath();
    ctx.arc(X(end.t), ey, 2.8, 0, 2 * Math.PI);
    ctx.fill();
    const mark = o.selected;
    let selected = mark == null ? null : data.find((p) => p.index === mark && p.v != null);
    if (this.hover != null && this.hover >= left - 4 && this.hover <= right + 5) {
      selected = valid.reduce(
        (a, p) => (Math.abs(X(p.t) - this.hover) < Math.abs(X(a.t) - this.hover) ? p : a),
        valid[0],
      );
      this.near = selected;
    }
    if (selected && (this.hover != null || selected !== end)) {
      const x = X(selected.t),
        y = Y(selected.v);
      ctx.strokeStyle = tone('--muted');
      ctx.lineWidth = 1;
      ctx.setLineDash([3, 4]);
      ctx.beginPath();
      ctx.moveTo(x, top);
      ctx.lineTo(x, bottom);
      ctx.stroke();
      ctx.setLineDash([]);
      ctx.fillStyle = line;
      ctx.beginPath();
      ctx.arc(x, y, 3.5, 0, 2 * Math.PI);
      ctx.fill();
      if (this.near) {
        this.tip.textContent = tf(selected.t) + '  ·  ' + vf(selected.v) + (o.unit ? ' ' + o.unit : '');
        this.tip.hidden = false;
        this.tip.style.left = Math.max(0, Math.min(w - this.tip.offsetWidth - 4, x + 9)) + 'px';
        this.tip.style.top = Math.max(0, Math.min(h - 30, y - 35)) + 'px';
      }
    }
  }
}
export const chartFrame = (label, empty = '暂无可用估值') =>
  '<div class="chart-frame"><canvas role="img" aria-label="' +
  esc(label) +
  '"></canvas><div class="chart-empty">' +
  esc(empty) +
  '</div><div class="chart-tip" hidden></div></div>';
export function table(headers, rows, empty = '暂无记录') {
  return (
    '<div class="table-wrap"><table><thead><tr>' +
    headers.map((h) => '<th scope="col">' + esc(h) + '</th>').join('') +
    '</tr></thead><tbody>' +
    (rows.length
      ? rows
          .map(
            (r) =>
              '<tr>' +
              r.map(([v, cls]) => '<td class="' + (cls || '') + '">' + v + '</td>').join('') +
              '</tr>',
          )
          .join('')
      : '<tr><td colspan="' + headers.length + '" class="table-empty">' + esc(empty) + '</td></tr>') +
    '</tbody></table></div>'
  );
}
export function pages(total, page, size) {
  return (
    '<div class="pager"><span>' +
    num(total, 0) +
    ' 条 · ' +
    (page + 1) +
    ' / ' +
    Math.max(1, Math.ceil(total / size)) +
    '</span><button class="icon-btn" data-page="-1" aria-label="上一页" ' +
    (page <= 0 ? 'disabled' : '') +
    '>' +
    icon('left') +
    '</button><button class="icon-btn" data-page="1" aria-label="下一页" ' +
    ((page + 1) * size >= total ? 'disabled' : '') +
    '>' +
    icon('right') +
    '</button></div>'
  );
}
async function api(url, options) {
  const r = await fetch(url, options);
  const payload = await r.json();
  if (!r.ok) throw Error(payload.error || r.statusText);
  return payload;
}
const post = (url, data) =>
  api(url, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(data) });
export function boot(app) {
  const desk = {
    rows: [],
    run: null,
    info: null,
    view: app.nav[0][0],
    offset: 0,
    redraw: () => app.render(desk, false),
  };
  const nav = $('#navigation'),
    dlg = $('#config-dialog'),
    form = $('#config-form');
  let timer,
    version = 0,
    editing = {},
    editMode = 'replay',
    sending = false,
    uploading = false;
  const banner = (message) => {
    const el = $('#alert');
    el.textContent = message || '';
    el.hidden = !message;
  };
  const formError = (message) => {
    const el = $('#form-error');
    el.textContent = message || '';
    el.hidden = !message;
  };
  const narrow = matchMedia('(max-width:560px)');
  function formState() {
    $('#form-run').disabled = sending || uploading || desk.run?.state === 'running';
  }
  function showNav(open) {
    $('#sidebar').inert = narrow.matches && !open;
    $('#sidebar').classList.toggle('open', open);
    $('#nav-back').hidden = !open;
    $('#nav-toggle').setAttribute('aria-expanded', String(open));
  }
  narrow.addEventListener('change', () => showNav(false));
  nav.innerHTML = app.nav
    .map(
      ([id, label, symbol]) =>
        '<button class="nav-item" data-view="' +
        id +
        '" aria-label="' +
        label +
        '" title="' +
        label +
        '">' +
        icon(symbol) +
        '<span class="nav-label">' +
        label +
        '</span></button>',
    )
    .join('');
  function go(id) {
    const row = app.nav.find((x) => x[0] === id);
    if (!row) return;
    desk.view = id;
    for (const el of $$('[data-view]', nav)) {
      el.classList.toggle('active', el.dataset.view === id);
      if (el.dataset.view === id) el.setAttribute('aria-current', 'page');
      else el.removeAttribute('aria-current');
    }
    $('#crumb-current').textContent = row[1];
    showNav(false);
    app.mount(desk);
    app.render(desk, false);
  }
  desk.go = go;
  function options() {
    const select = $('#source');
    select.replaceChildren(...desk.info.sources.map((s) => new Option(s.name, s.id)));
    select.value = desk.info.sources.some((s) => s.id === editing.source)
      ? editing.source
      : desk.info.defaults.source;
  }
  function fields(remember) {
    if (remember) Object.assign(editing, Object.fromEntries(new FormData(form)));
    $('#source-block').hidden = editMode !== 'replay';
    $('#config-fields').innerHTML = app.fields(editing, editMode);
    for (const el of $$('[data-mode]', form)) {
      const active = el.dataset.mode === editMode;
      el.classList.toggle('on', active);
      el.setAttribute('aria-pressed', String(active));
    }
    $('#form-run span').textContent = editMode === 'live' ? app.liveAction : app.runAction;
  }
  async function setup(mode) {
    if (!desk.info) return;
    showNav(false);
    editing = { ...desk.info.defaults, ...desk.run?.config };
    editMode = mode || editing.mode;
    formError('');
    options();
    fields(false);
    if (!dlg.open) dlg.showModal();
    formState();
    if (desk.run?.state === 'running') formError('请先结束当前会话，再运行新配置。');
    const draft = editing;
    try {
      const latest = await api('/api/info');
      if (dlg.open && editing === draft && !uploading) {
        desk.info = latest;
        editing.source = $('#source').value;
        options();
      }
    } catch (e) {
      formError(e.message);
    }
  }
  desk.setup = setup;
  $('#configure').addEventListener('click', () => setup());
  for (const el of $$('[data-setup]')) el.addEventListener('click', () => setup(el.dataset.setup));
  for (const el of $$('[data-mode]'))
    el.addEventListener('click', () => {
      editMode = el.dataset.mode;
      fields(true);
    });
  for (const el of $$('[data-close]')) el.addEventListener('click', () => dlg.close());
  dlg.addEventListener('click', (e) => {
    if (e.target === dlg) {
      const r = dlg.getBoundingClientRect();
      if (e.clientX < r.left || e.clientX > r.right || e.clientY < r.top || e.clientY > r.bottom) dlg.close();
    }
  });
  $('#nav-toggle').addEventListener('click', () => showNav(!$('#sidebar').classList.contains('open')));
  $('#nav-back').addEventListener('click', () => showNav(false));
  document.addEventListener('keydown', (e) => {
    if (e.key === 'Escape') showNav(false);
  });
  nav.addEventListener('click', (e) => {
    const el = e.target.closest('[data-view]');
    if (el) go(el.dataset.view);
  });
  $('#upload-file').addEventListener('change', async (e) => {
    const input = e.target,
      file = input.files[0],
      draft = editing;
    if (!file) return;
    formError('');
    uploading = true;
    input.disabled = true;
    formState();
    $('#upload-label').textContent = '正在导入…';
    try {
      if (!file.size || file.size > 64 * 1024 * 1024) throw Error('请选择不超过 64 MiB 的非空录制文件');
      const result = await api('/api/upload?name=' + encodeURIComponent(file.name), {
        method: 'POST',
        body: file,
      });
      desk.info = await api('/api/info');
      if (dlg.open && editing === draft) {
        editing.source = result.source;
        options();
      }
    } catch (err) {
      if (dlg.open && editing === draft) formError(err.message);
    } finally {
      uploading = false;
      input.disabled = false;
      input.value = '';
      $('#upload-label').textContent = '导入 JSONL';
      formState();
    }
  });
  $('#export').addEventListener('click', () => {
    if (desk.run?.count) location.assign('/api/export?id=' + encodeURIComponent(desk.run.id));
  });
  async function action(config) {
    if (sending || (config && uploading)) return;
    sending = true;
    $('#run').disabled = true;
    $('#form-run').disabled = true;
    try {
      if (config) await post('/api/run', config);
      else await post('/api/stop', { id: desk.run.id });
      if (dlg.open) dlg.close();
      banner('');
      if (config) go(app.nav[0][0]);
    } catch (e) {
      if (dlg.open) formError(e.message);
      else banner(e.message);
    } finally {
      sending = false;
      kick();
    }
  }
  form.addEventListener('submit', (e) => {
    e.preventDefault();
    action({ ...Object.fromEntries(new FormData(form)), mode: editMode });
  });
  $('#run').addEventListener('click', () => {
    if (desk.run) action(desk.run.state === 'running' ? null : desk.run.config);
  });
  function header() {
    const r = desk.run,
      s = r.state,
      live = r.config.mode === 'live',
      replayName = app.replayName || '回放';
    const statuses = {
      running: live ? '实时运行中' : '正在' + replayName,
      done: live ? '实时会话已结束' : replayName + '已完成',
      error: live ? '订阅失败' : '回放失败',
      stopped: '会话已停止',
    };
    const last = desk.rows.at(-1),
      detail = live && s === 'running' ? app.liveStatus?.(last) : null;
    const badge = $('#session-status');
    badge.className = 'status ' + (detail?.tone || s);
    badge.lastElementChild.textContent = detail?.text || statuses[s];
    badge.title = detail && last?.reason ? last.reason : '';
    const history = $('#history-note');
    history.hidden = desk.offset <= desk.rows.length;
    if (!history.hidden)
      history.textContent = '页面保留最近 ' + num(desk.rows.length, 0) + ' 条事件，导出日志可查看整场记录。';
    $('#run').disabled = sending;
    $('#run').innerHTML =
      icon(s === 'running' ? 'stop' : 'play') +
      '<span>' +
      (s === 'running'
        ? '结束会话'
        : live
          ? s === 'error'
            ? app.retryAction
            : app.liveAction
          : app.runAction) +
      '</span>';
    $('#export').disabled = !r.count;
    $('#configure').disabled = false;
    if (dlg.open) formState();
    if (r.error) banner(app.errorMessage(r.error));
    else banner('');
  }
  function kick() {
    clearTimeout(timer);
    version++;
    poll(version);
  }
  async function poll(token) {
    let delay = 1300;
    try {
      if (!desk.info) {
        const info = await api('/api/info');
        if (token !== version) return;
        desk.info = info;
        $('#engine-name').textContent = info.engine;
      }
      const next = await api(
        '/api/state?id=' + encodeURIComponent(desk.run?.id || '') + '&after=' + desk.offset,
      );
      if (token !== version) return;
      const changed = next.reset || next.rows.length || desk.run?.state !== next.state;
      if (next.reset) desk.rows = [];
      desk.rows.push(...next.rows);
      if (desk.rows.length > 6000) desk.rows.splice(0, desk.rows.length - 6000);
      desk.offset = next.next;
      desk.run = next;
      $('#engine-dot').classList.add('online');
      header();
      if (changed) app.render(desk, next.reset);
      delay = next.next < next.count ? 0 : next.state === 'running' ? 250 : 1500;
    } catch (e) {
      if (token !== version) return;
      $('#engine-dot').classList.remove('online');
      banner('工作台服务连接失败 · ' + e.message);
      $('#session-status').lastElementChild.textContent = '服务离线';
      $('#run').disabled = true;
    }
    if (token === version) timer = setTimeout(() => poll(token), delay);
  }
  icons();
  go(desk.view);
  kick();
  return desk;
}
