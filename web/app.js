import {
  $,
  esc,
  icon,
  num,
  elapsed,
  tag,
  segments,
  field,
  metrics,
  SeriesChart,
  chartFrame,
  table,
  pages,
  boot,
} from './ui.js';

const names = {
  session_start: '连接开始',
  subscribed: '已发送订阅',
  ready: '盘口就绪',
  sample: '状态采样',
  update_limit: '达到批数上限',
  session_end: '连接结束',
  recording_end: '录制校验',
  recording_error: '录制错误',
  view_error: '处理失败',
};
const bookStates = { live: '有效', stale: '已过期', waiting_for_snapshot: '等待快照' };
const reasons = {
  'requested updates received': '已收到指定批数',
  'invalid exchange JSON': '行情消息解析失败',
  interrupted: '手动结束',
};
function reasonText(reason) {
  if (!reason) return '';
  const exhausted = /^connection attempts exhausted \((\d+)\): (.+)$/.exec(reason);
  if (exhausted) return `连续 ${exhausted[1]} 次未能同步盘口，订阅已停止。${reasonText(exhausted[2])}`;
  if (reason.startsWith('TLS certificate verification failed')) return '交易所的 TLS 证书验证失败。';
  if (reason.startsWith('TLS handshake:')) {
    if (/stream truncated|unexpected eof|reset/i.test(reason))
      return '连接在 TLS 握手时被中断，订阅请求尚未发出。';
    return 'TLS 握手失败。' + reason.slice('TLS handshake:'.length).trim();
  }
  const stages = {
    'DNS resolution:': '域名解析失败',
    'TCP connect:': 'TCP 连接失败',
    'HTTP proxy CONNECT:': 'HTTP 代理未能建立到交易所的连接',
    'WebSocket handshake:': 'WebSocket 握手失败',
    'subscription write:': '发送订阅请求失败',
  };
  for (const [prefix, label] of Object.entries(stages)) {
    if (reason.startsWith(prefix)) return label + ' · ' + reason.slice(prefix.length).trim();
  }
  return reasons[reason] || reason;
}

function errorMessage(error) {
  const line = error.trim().split('\n').at(-1).trim();
  if (!line.startsWith('marketcore-feed: ')) return error;
  const detail = line.slice('marketcore-feed: '.length);
  return (
    reasonText(detail) +
    (detail.startsWith('connection attempts exhausted') ? ' 网络恢复后可点击「重新订阅」。' : '')
  );
}
let chart = null,
  windowSize = 'all',
  depth = 5,
  selected = 0,
  manual = false,
  player = null,
  filter = 'all',
  page = 0,
  runId = '';

function quoteCurrency(product) {
  return product.split('-').at(-1) || 'USD';
}
function priceDigits(row) {
  const step = row?.price_increment;
  if (!step) return 2;
  return (step.split('.')[1] || '').replace(/0+$/, '').length;
}
function liveStatus(row) {
  const pending = {
    connecting: '连接 Coinbase 中',
    syncing: '等待盘口快照',
    disconnected: '连接中断 · 等待重连',
    closing: '正在关闭连接',
  };
  if (!row) return { text: pending.connecting, tone: 'waiting' };
  return row.connection_state === 'ready'
    ? { text: '实时行情已同步', tone: 'running' }
    : { text: pending[row.connection_state] || '等待行情', tone: 'waiting' };
}
function stopPlay() {
  if (player) {
    clearInterval(player);
    player = null;
  }
}
function bookPanel(expand = false) {
  return (
    '<section class="panel book-panel' +
    (expand ? ' expand' : '') +
    '"><div class="panel-head"><h2 class="panel-title">' +
    icon('layers') +
    '买卖盘口</h2><div id="depth-control"></div></div><div class="book-body" id="book-body"></div><div id="book-note" class="panel-note"></div></section>'
  );
}
function chartPanel() {
  return (
    '<section class="panel chart-panel"><div class="panel-head"><h2 class="panel-title">' +
    icon('chart') +
    '中间价走势</h2><div id="span-control"></div></div>' +
    '<div class="chart-head"><div class="legend"><span class="legend-item"><b class="key"></b><span id="price-legend">中间价 · USD</span></span><span class="legend-item"><b class="bars"></b>更新批数</span></div><span class="mono-note toolbar-time">mm:ss</span></div>' +
    chartFrame('中间价与采样期间的更新批数，点击图线查看对应盘口', '等待有效盘口') +
    '<div class="playback"><button class="icon-btn" id="play-series" aria-label="播放历史切片">' +
    icon('play') +
    '</button><label class="clock-label" for="cursor"><span id="cursor-label">历史选点</span> <span class="num" id="position">00:00</span></label><input type="range" id="cursor" min="0" max="0" value="0" aria-label="选择历史时刻"><span id="duration" class="mono-note">00:00</span></div></section>'
  );
}
function logPanel(solo) {
  return (
    '<section class="panel ledger' +
    (solo ? ' solo' : '') +
    '"><div class="panel-head"><h2 class="panel-title">' +
    icon('list') +
    '会话日志</h2>' +
    (solo ? '' : '<button class="quiet more" data-open-log>完整日志 ' + icon('arrow') + '</button>') +
    '</div>' +
    (solo
      ? '<div class="ledger-tools"><label for="log-filter">事件类型</label><select id="log-filter"><option value="all">全部事件</option><option value="key">连接与状态变化</option><option value="error">异常记录</option></select></div>'
      : '') +
    '<div id="log-data"></div></section>'
  );
}
function mount(d) {
  stopPlay();
  if (chart) chart.close();
  chart = null;
  const view = d.view;
  $('#content').innerHTML =
    view === 'overview'
      ? '<div class="dash-grid">' + chartPanel() + bookPanel() + '</div>' + logPanel(false)
      : view === 'book'
        ? bookPanel(true)
        : logPanel(true);
  if (view === 'overview') {
    chart = new SeriesChart($('.chart-frame'), (p) => {
      if (d.run?.config.mode === 'replay') {
        manual = true;
        selected = p.index;
        stopPlay();
        d.redraw();
      }
    });
    $('#cursor').oninput = (e) => {
      manual = true;
      selected = Number(e.target.value);
      stopPlay();
      d.redraw();
    };
    $('#play-series').onclick = () => {
      if (player) {
        stopPlay();
        d.redraw();
        return;
      }
      if (d.rows.length < 2) return;
      manual = true;
      if (selected >= d.rows.length - 1 || selected >= d.rows.findLastIndex((r) => r.available)) selected = 0;
      player = setInterval(() => {
        if (selected < d.rows.length - 1) selected++;
        else stopPlay();
        d.redraw();
      }, 135);
      d.redraw();
    };
    $('[data-open-log]').onclick = () => d.go('log');
  }
  if (view === 'log') {
    $('#log-filter').value = filter;
    $('#log-filter').onchange = (e) => {
      filter = e.target.value;
      page = 0;
      d.redraw();
    };
  }
  $('#content').onclick = (e) => {
    const el = e.target.closest('button');
    if (!el) return;
    if (el.dataset.span) {
      windowSize = el.dataset.span;
      d.redraw();
    }
    if (el.dataset.depth) {
      depth = Number(el.dataset.depth);
      d.redraw();
    }
    if (el.dataset.page) {
      page += Number(el.dataset.page);
      d.redraw();
    }
  };
}
function levels(row) {
  const root = $('#book-body');
  if (!root) return;
  $('#depth-control').innerHTML = segments(
    [
      ['5', '五档'],
      ['10', '十档'],
    ],
    String(depth),
    'data-depth',
  );
  const bids = row?.bids ?? [],
    asks = row?.asks ?? [];
  const product = row?.product || 'BTC-USD',
    digits = priceDigits(row);
  const heading =
    '<div class="book-labels"><span>价格 / ' +
    esc(quoteCurrency(product)) +
    '</span><span>数量 / ' +
    esc(product.split('-')[0]) +
    '</span><span>累计数量</span></div>';
  if (!bids.length && !asks.length) {
    root.innerHTML =
      heading +
      '<div class="empty">' +
      (row?.book_state === 'stale' ? '本次连接没有可用报价' : '等待盘口快照') +
      '</div>';
    $('#book-note').textContent = '';
    return;
  }
  const toLevels = (arr) => {
    let total = 0;
    return arr.slice(0, depth).map((q, i) => ({
      price: q.price,
      quantity: q.quantity,
      total: (total += Number(q.quantity)),
      n: i + 1,
    }));
  };
  const buy = toLevels(bids),
    sell = toLevels(asks),
    max = Math.max(buy.at(-1)?.total || 0, sell.at(-1)?.total || 0, 1e-9);
  const line = (s, type) =>
    '<div class="book-row ' +
    type +
    '" style="--depth:' +
    num((s.total / max) * 100, 2) +
    '%"><span><small class="side-n">' +
    (type === 'ask' ? '卖' : '买') +
    s.n +
    '</small>' +
    num(s.price, digits) +
    '</span><span>' +
    num(s.quantity, 2, 8) +
    '</span><span>' +
    num(s.total, 2, 8) +
    '</span></div>';
  root.innerHTML =
    heading +
    sell
      .reverse()
      .map((s) => line(s, 'ask'))
      .join('') +
    '<div class="book-mid"><span>中间价</span><strong>' +
    num(row.mid_price, digits, digits + 1) +
    '</strong></div>' +
    buy.map((s) => line(s, 'bid')).join('');
  $('#book-note').textContent =
    (row.book_state === 'stale' ? '最后报价 · ' : '') +
    '买盘 ' +
    num(row.bid_count, 0) +
    ' 档  /  卖盘 ' +
    num(row.ask_count, 0) +
    ' 档';
}
function logs(d) {
  const target = $('#log-data');
  if (!target) return;
  const solo = d.view === 'log',
    f = solo ? filter : 'key';
  const all = d.rows
    .filter(
      (r) =>
        f === 'all' ||
        (f === 'error'
          ? ['recording_error', 'view_error'].includes(r.event) ||
            (r.event === 'session_end' &&
              r.reason &&
              r.reason !== 'requested updates received' &&
              r.reason !== 'interrupted')
          : r.event !== 'sample'),
    )
    .toReversed();
  const size = solo ? 16 : 5;
  page = Math.min(Math.max(0, page), Math.max(0, Math.ceil(all.length / size) - 1));
  const visible = all.slice(solo ? page * size : 0, solo ? (page + 1) * size : size);
  target.innerHTML =
    table(
      ['回放 / 会话时间', '事件', '盘口', '已处理更新', '详情'],
      visible.map((r) => [
        [(r.elapsed_us / 1e6).toFixed(3) + ' s', 'num'],
        [
          tag(
            names[r.event] || r.event,
            r.event === 'ready' ? 'green' : r.event.includes('error') ? 'amber' : '',
          ),
        ],
        [esc(bookStates[r.book_state] || r.book_state)],
        [num(r.updates_applied, 0), 'num'],
        [
          esc(
            r.recording_state === 'verified'
              ? '文件校验通过'
              : r.recording_error ||
                  reasonText(r.reason) ||
                  (r.event === 'ready' ? '快照已应用' : '会话 ' + r.session),
          ),
        ],
      ]),
      '本次会话暂无这类事件',
    ) + (solo ? pages(all.length, page, size) : '');
}
function render(d, reset) {
  const r = d.run,
    rows = d.rows;
  if (!r) {
    metrics([
      ['中间价', '—', 'USD'],
      ['买卖价差', '—', 'USD'],
      ['盘口不平衡度', '—', '买一 / 卖一'],
      ['已处理更新', '—', '批次'],
    ]);
    levels(null);
    logs(d);
    return;
  }
  if (runId !== r.id || reset) {
    runId = r.id;
    manual = false;
    selected = 0;
    page = 0;
    stopPlay();
  }
  const historical = r.config.mode === 'replay';
  if (!manual) {
    const last = historical ? rows.findLastIndex((x) => x.available) : rows.length - 1;
    selected = last >= 0 ? last : rows.length - 1;
  }
  selected = Math.max(0, Math.min(selected, rows.length - 1));
  const row = rows[selected],
    last = rows.at(-1);
  const liveEnded = !historical && r.state !== 'running';
  const valid = row?.available && !liveEnded;
  const product = row?.product || r.config.product || 'BTC-USD';
  const digits = priceDigits(row),
    quote = quoteCurrency(product),
    base = product.split('-')[0];
  $('#heading').textContent = product.replace('-', ' / ');
  $('.coin').textContent = base === 'BTC' ? '₿' : base === 'ETH' ? 'Ξ' : base.slice(0, 1);
  $('.coin').classList.toggle('ether', base === 'ETH');
  const stamp = row?.last_received_us,
    day = stamp ? new Date(stamp / 1000).toISOString().slice(0, 10) : '';
  const sourceLabel = historical && r.config.source !== 'btc-5000' ? r.config.label : '';
  $('#subtitle').innerHTML =
    'Coinbase Exchange <span class="sep">/</span> ' +
    esc(historical ? '录制回放' : '实时行情') +
    (sourceLabel
      ? ' <span class="sep">/</span> <span class="source-name" title="' +
        esc(sourceLabel) +
        '">' +
        esc(sourceLabel) +
        '</span>'
      : '') +
    (day && !(historical && r.config.source === 'reconnect')
      ? ' <span class="sep">/</span> <span class="num">' + day + ' UTC</span>'
      : '');
  const recent = rows.slice(Math.max(0, selected - 33), selected + 1);
  const imb = valid ? Number(row.imbalance) : null;
  metrics([
    [
      '中间价',
      valid ? num(row.mid_price, digits, digits + 1) : '—',
      quote + ' · ' + (historical ? '所选切片' : '当前报价'),
      '',
      recent.map((x) => x.mid_price),
    ],
    [
      '买卖价差',
      valid ? num(row.spread, digits) : '—',
      quote + ' · 卖一减买一',
      '',
      recent.map((x) => x.spread),
    ],
    [
      '盘口不平衡度',
      imb == null ? '—' : (imb > 0 ? '+' : '') + num(imb * 100, 2) + '%',
      imb == null ? '等待有效报价' : imb === 0 ? '买卖一挂量相等' : imb > 0 ? '买一挂量较多' : '卖一挂量较多',
      imb == null || imb === 0 ? '' : imb > 0 ? 'gain' : 'loss',
      recent.map((x) => x.imbalance),
    ],
    [
      '已处理更新',
      num(row?.updates_applied, 0),
      '批 · 接收 ' + num(row?.frames_received, 0) + ' 帧',
      '',
      recent.map((x) => x.updates_applied),
    ],
  ]);
  if (chart) {
    $('#span-control').innerHTML = segments(
      [
        ['30', '30 秒'],
        ['120', '2 分'],
        ['all', '全程'],
      ],
      windowSize,
      'data-span',
    );
    const end = last?.elapsed_us / 1e6 || 0,
      cut =
        windowSize === 'all'
          ? -1
          : Math.max(0, Math.min(end, (row?.elapsed_us || 0) / 1e6) - Number(windowSize));
    const until = windowSize === 'all' ? Infinity : cut + Number(windowSize);
    const pts = rows
      .map((v, i) => ({
        index: i,
        t: v.elapsed_us / 1e6,
        v: v.available ? Number(v.mid_price) : null,
        bar: Math.max(0, (v.updates_applied || 0) - (rows[i - 1]?.updates_applied || 0)),
      }))
      .filter((v) => v.t >= cut && v.t <= until);
    const short = end > 0 && end < 10,
      displayTime = short ? (t) => t.toFixed(3) + ' s' : elapsed;
    $('#price-legend').textContent = '中间价 · ' + quote;
    $('.toolbar-time').textContent = short ? '秒' : 'mm:ss';
    chart.set(pts, {
      format: (v) => num(v, digits, digits + 1),
      time: displayTime,
      bars: true,
      selected,
      unit: quote,
    });
    const input = $('#cursor');
    input.max = Math.max(0, rows.length - 1);
    input.value = selected;
    input.disabled = !historical || !rows.length;
    const play = $('#play-series');
    play.disabled = input.disabled;
    play.innerHTML = icon(player ? 'pause' : 'play');
    play.setAttribute('aria-label', player ? '暂停切片播放' : '播放历史切片');
    $('#position').textContent = displayTime((row?.elapsed_us ?? 0) / 1e6);
    $('#duration').textContent = displayTime(end);
    $('#cursor-label').textContent = historical ? '历史选点' : '当前时刻';
  }
  levels(liveEnded && row ? { ...row, mid_price: null, book_state: 'stale' } : row);
  logs(d);
}
boot({
  nav: [
    ['overview', '行情总览', 'grid'],
    ['book', '盘口深度', 'layers'],
    ['log', '会话日志', 'list'],
  ],
  runAction: '重新回放',
  liveAction: '开始订阅',
  retryAction: '重新订阅',
  errorMessage,
  liveStatus,
  mount,
  render,
  fields(c, mode) {
    return (
      '<div class="form-grid">' +
      (mode === 'live'
        ? field('product', '交易对', c.product, {
            items: [
              ['BTC-USD', 'BTC / USD'],
              ['ETH-USD', 'ETH / USD'],
            ],
          }) + field('updates', '接收更新批数', c.updates, { min: 1, max: 100000, step: 1 })
        : '') +
      field('interval', '采样间隔（毫秒）', c.interval, { min: 50, max: 5000, step: 1 }) +
      (mode === 'live'
        ? field('route', '网络连接', c.route || 'system', {
            items: [
              ['system', '跟随系统设置'],
              ['direct', '直连 Coinbase'],
              ['proxy', '指定 HTTP 代理'],
            ],
          })
        : '') +
      '</div>' +
      (mode === 'live'
        ? '<div class="form-block proxy-address"><label class="field-label" for="f-proxy">HTTP 代理地址</label>' +
          '<input id="f-proxy" name="proxy" type="text" spellcheck="false" autocomplete="off" ' +
          'placeholder="例如 http://127.0.0.1:7897" value="' +
          esc(c.proxy) +
          '"></div>'
        : '')
    );
  },
});
