/* 构建号：Makefile 编译时用源文件短哈希替换占位符，前端标题栏显示 v<id>。
   页面标题栏看不到版本号时，多半是浏览器还在跑缓存的旧 app.js。 */
const BUILD_ID = '15d2a9e3';

/* ============================================================
 * asset-ledger V2 · 以系统图为核心
 * 模型可复用（含容器型：机柜/配电箱）、参数自定义、端口手动
 * 系统图：楼栋级、每层一行、SVG 图标×个数、按系统着色、竖直干线
 * 交互：悬停显示 / 单击查看 / 双击进详情编辑
 * 无库存
 * ============================================================ */

/* ---------- 工具 ---------- */
const $ = (s, root) => (root || document).querySelector(s);
const $$ = (s, root) => [...(root || document).querySelectorAll(s)];
const STATUSES = ['在库', '在用', '维修', '报废', '备用'];
const LINK_TYPES = ['光纤', '网线', '无线', '未知'];
const PORT_STATUSES = ['空闲', '在用', '损坏', '预留'];

function esc(s) {
  return String(s == null ? '' : s).replace(/[&<>"']/g, (c) => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;',
  }[c]));
}
/* SVG 没有原生自动换行：按字符估宽（全角 1em / ASCII 0.56em）切行，用 <tspan> 输出多行。
   图标加宽后，标签不再靠 textLength 挤字形——全文按可用宽度自动换行，一行放不下就落到下一行。
   估宽只决定在哪断行，不缩放字形；所有字符都保留，不截断。 */
const svgCharW = (ch, size) => (ch.charCodeAt(0) > 255 ? size : size * 0.56);
function svgWrapLines(txt, maxW, size) {
  const t = String(txt == null ? '' : txt);
  const lines = [];
  let cur = '', w = 0;
  for (const ch of t) {
    const cw = svgCharW(ch, size);
    if (cur && w + cw > maxW) { lines.push(cur); cur = ''; w = 0; }
    cur += ch; w += cw;
  }
  if (cur) lines.push(cur);
  return lines.length ? lines : [''];
}
/* cx=水平中心，cy=文字块视觉中心；返回居中对齐、多行 <text><tspan> 的 markup */
function svgWrapTextCenter(txt, cx, cy, maxW, size, fill, lineH, extra) {
  const lines = svgWrapLines(txt, maxW, size);
  const lh = lineH || Math.round(size * 1.2);
  const y = cy + size * 0.35 - ((lines.length - 1) * lh) / 2;
  return `<text x="${cx}" y="${y}" fill="${fill}" font-size="${size}" text-anchor="middle"${extra || ''}>` +
    lines.map((ln, i) => `<tspan x="${cx}"${i ? ` dy="${lh}"` : ''}>${esc(ln)}</tspan>`).join('') + '</text>';
}
async function api(path, opts = {}) {
  const r = await fetch(path, { headers: { 'Content-Type': 'application/json' }, ...opts });
  const t = await r.text();
  let d = null;
  try { d = t ? JSON.parse(t) : null; } catch { d = { error: t }; }
  if (!r.ok) throw new Error((d && d.error) || ('HTTP ' + r.status));
  return d;
}
const apiGet = (p) => api(p);
const apiPost = (p, b) => api(p, { method: 'POST', body: JSON.stringify(b) });
const apiPut = (p, b) => api(p, { method: 'PUT', body: JSON.stringify(b) });
const apiDel = (p) => api(p, { method: 'DELETE' });

let _toastT = null;
function toast(msg, kind) {
  const el = $('#toast'); if (!el) return;
  el.textContent = msg; el.className = 'toast ' + (kind === 'error' ? 'err' : '');
  clearTimeout(_toastT); _toastT = setTimeout(() => el.classList.add('hidden'), 2600);
}

/* ---------- 模态框 ---------- */
let _modalOnSave = null;
let _modalOnCancel = null;          /* 仅「关闭」/「X」触发（保存/删除不触发）；如设备详情关闭后回机柜视图 */
let _detailAssetId = 0;
let _modalGen = 0;                    /* 模态内容代次：连点设备/编辑时丢弃过期请求，避免显示错误实体 */
let _modalToken = 0;
let _modalReturnFocus = null;       /* 关闭后焦点回归到打开模态的元素（可访问性） */
/* 保存中：按钮置灰 + 文案提示，防连点重复提交 */
function setSaving(on) {
  const save = $('#modal-save'); if (!save) return;
  if (on && !save.dataset.origText) save.dataset.origText = save.textContent || '保存';
  save.disabled = on;
  save.textContent = on ? '保存中…' : (save.dataset.origText || '保存');
}
function showModal(title, bodyHtml, onSave, opts = {}) {
  const m = $('#modal'); if (!m) return;
  /* 记录触发元素：关闭（含 Esc/遮罩/取消）后把焦点还回去，键盘用户不丢位置 */
  if (m.classList.contains('hidden')) _modalReturnFocus = document.activeElement;
  $('#modal-title').textContent = title;
  $('#modal-body').innerHTML = bodyHtml;
  const save = $('#modal-save');
  if (save) {
    save.style.display = onSave ? '' : 'none';
    save.disabled = false;
    save.textContent = opts.saveText || '保存';
  }
  $('#modal-cancel').textContent = opts.cancelText || '取消';
  /* 每次开模态换 token：关闭后返回的异步保存回调必须作废
     （修「点了保存又立刻取消，in-flight 请求仍写库并关窗」） */
  const tok = (_modalToken = (_modalToken || 0) + 1);
  _modalOnSave = onSave ? (async (...a) => {
    if (tok !== _modalToken || m.classList.contains('hidden')) return;
    setSaving(true);
    try { await onSave(...a); }
    finally { if (tok === _modalToken) setSaving(false); }
  }) : null;
  _modalOnCancel = opts.onCancel || null;
  m.classList.remove('hidden');
  /* 可访问性：dialog 语义 + 焦点圈定到首个可聚焦控件 */
  m.setAttribute('role', 'dialog');
  m.setAttribute('aria-modal', 'true');
  m.setAttribute('aria-labelledby', 'modal-title');
  if (opts.afterOpen) opts.afterOpen();
  const first = $('#modal-body').querySelector('input:not([type=hidden]),select,textarea');
  if (first) setTimeout(() => first.focus(), 0);
}
function closeModal() {
  const m = $('#modal'); if (!m) return;
  m.classList.add('hidden');
  _modalOnSave = null;
  _modalOnCancel = null;   /* 保存/删除等路径不触发取消回调（仅 cancelModal 触发） */
  _detailAssetId = 0;
  _modalToken = (_modalToken || 0) + 1;   /* 使 in-flight 保存回调作废 */
  const save = $('#modal-save');
  if (save) { save.disabled = false; save.textContent = save.dataset.origText || '保存'; }
  /* 焦点回归：关闭后还给打开者（若其仍在文档中且可聚焦） */
  const back = _modalReturnFocus; _modalReturnFocus = null;
  if (back && document.contains(back) && typeof back.focus === 'function') {
    setTimeout(() => { if (document.contains(back)) back.focus(); }, 0);
  }
}
/* Tab 焦点陷阱：模态打开时把 Tab/Shift+Tab 循环限制在模态内，避免焦点逃到背景页面。
   在 boot 的全局 keydown 里调用；仅在模态可见时生效。 */
function trapModalFocus(e) {
  if (e.key !== 'Tab') return false;
  const m = $('#modal');
  if (!m || m.classList.contains('hidden')) return false;
  const sel = 'a[href],button:not([disabled]),input:not([disabled]):not([type=hidden]),select:not([disabled]),textarea:not([disabled]),[tabindex]:not([tabindex="-1"])';
  const nodes = [...m.querySelectorAll(sel)].filter((el) => el.offsetParent !== null || el === document.activeElement);
  if (!nodes.length) return false;
  const first = nodes[0], last = nodes[nodes.length - 1];
  if (e.shiftKey && document.activeElement === first) { e.preventDefault(); last.focus(); return true; }
  if (!e.shiftKey && document.activeElement === last) { e.preventDefault(); first.focus(); return true; }
  return false;
}
/* 「关闭」/「X」：先触发模态取消回调（如设备详情关闭后回机柜视图），再关窗 */
function cancelModal() {
  const cb = _modalOnCancel; _modalOnCancel = null;
  closeModal();
  if (cb) cb();
}

/* ---------- 引用数据缓存 ---------- */
const refs = {};
/* ref 引用表缓存 TTL：设置页 CRUD 已各自 loadRef(x,true) 强制刷新，
   资产增删改已 invalidateAssetsCache()。TTL 兜底避免极端场景重复拉取。 */
const REF_TTL = 30000;
const _refT = {};
async function loadRef(name, force) {
  if (!force && refs[name] && Date.now() - (_refT[name] || 0) < REF_TTL) return refs[name];
  const d = await apiGet('/api/' + name + '?limit=100000');
  refs[name] = Array.isArray(d) ? d : [];
  _refT[name] = Date.now();
  return refs[name];
}
/* 资产全量缓存（30s TTL）：assetForm/机柜/端口表单多次打开不再重复拉 ~200KB */
let _assetsCache = null, _assetsCacheT = 0;
async function getAssetsCached(force) {
  if (!force && _assetsCache && Date.now() - _assetsCacheT < 30000) return _assetsCache;
  const d = await apiGet('/api/assets?limit=100000');
  _assetsCache = Array.isArray(d) ? d : []; _assetsCacheT = Date.now();
  return _assetsCache;
}
/* 资产增/删/改后失效缓存：新增设备需立即出现在对端/机柜候选（否则 30s 内不可见） */
function invalidateAssetsCache() { _assetsCache = null; _assetsCacheT = 0; }

/* 拓扑图端口/回路全量缓存（30s TTL）：进拓扑图不再重复拉全量端口（数千行）；
   拓扑数据随资产变更失效，避免设备选择面板与对端解析用陈旧行。 */
let _topoCache = {}, _topoCacheT = 0;
async function getTopoRows(tbl) {
  if (_topoCache[tbl] && Date.now() - _topoCacheT < 30000) return _topoCache[tbl];
  const d = await apiGet('/api/' + tbl + '?limit=100000').catch(() => []);
  _topoCache[tbl] = Array.isArray(d) ? d : []; _topoCacheT = Date.now();
  return _topoCache[tbl];
}
function invalidateTopoCache() { _topoCache = {}; _topoCacheT = 0; }
function refName(table, id) {
  const r = (refs[table] || []).find((x) => String(x.id) === String(id));
  return r ? (r.name || r.model_no || ('#' + id)) : (id ? '#' + id : '—');
}

/* 柜内判定（统一口径）：
   机柜「上架」写 cabinet_id（rack_unit=U位）；弱电箱/配电箱「装设备」写 parent_asset_id。
   两者任一即视为柜内。详情/台账/系统图提示必须共用此函数，
   否则上架后详情仍显示「柜外（独立安装）」——两条写入路径各自为政的显示分叉。 */
function rackInfo(a) {
  if (!a) return { inRack: false, label: '', u: '' };
  if (a.parent_asset_id) return { inRack: true, label: a.parent_asset_tag || ('#' + a.parent_asset_id), u: a.rack_unit || '' };
  if (a.cabinet_id) return { inRack: true, label: a.cabinet_name || ('#' + a.cabinet_id), u: a.rack_unit || '' };
  return { inRack: false, label: '', u: '' };
}

/* ---------- 系统配色（按 system_id 稳定着色） ---------- */
const SYS_COLORS = ['#4fc3f7', '#81c784', '#ffb74d', '#e57373', '#ba68c8', '#4dd0e1', '#fff176', '#a1887f', '#90a4ae', '#f06292'];
function sysColor(id) {
  const n = parseInt(id, 10) || 0;
  if (!n) return '#90a4ae';
  return SYS_COLORS[(n - 1) % SYS_COLORS.length];
}

/* ---------- 当前导航上下文 ---------- */
let currentView = 'sysdiagram';   // sysdiagram | ledger | settings
let ctx = {};                      // 视图内上下文
let topoFromView = 'sysdiagram';   // 进拓扑图前的主视图（返回时用）
let topoBackState = null;          // 点端口/回路进来时记住来源资产，返回后重开详情
let viewGen = 0;
/* 系统图「相同楼层折叠」：开关（工具栏可关）+ 手动展开的区间（键=buildingId|首层|末层）。
   用户 2026-12-16：27-37 层内容相同 → 折叠成一行，楼层显示 27-37，设备聚合成「非可视对讲 ×6」。 */
let sysCollapseOn = true;
const sysExpandedRuns = new Set();
function sysToggleFold() {
  sysCollapseOn = !sysCollapseOn;
  const b = $('#sd-fold');
  if (b) b.textContent = sysCollapseOn ? '⧉ 折叠相同楼层：开' : '⧉ 折叠相同楼层：关';
  if (ctx.buildingId || ctx.showUnowned) renderSysDiagram(ctx.buildingId);
}
function sdRunToggle(key) {
  if (!key) return;
  if (sysExpandedRuns.has(key)) sysExpandedRuns.delete(key); else sysExpandedRuns.add(key);
  if (ctx.buildingId || ctx.showUnowned) renderSysDiagram(ctx.buildingId);
}
let diagramGen = 0;                  /* 系统图楼栋切换/重绘代次（防快速切楼栋竞态） */
const view = () => $('#view');

async function go(viewName) {
  if (viewName === 'topology' && currentView !== 'topology') topoFromView = currentView;
  if (viewName !== 'topology') topoBackState = null;   /* 离开拓扑后不再保留「返回详情」目标 */
  currentView = viewName; viewGen++; const gen = viewGen;
  /* 视图切换不再清空 refs：设置页 CRUD 已各自 loadRef(x,true) 强制刷新，
     资产增删改已 invalidateAssetsCache()。保留 refs 缓存避免每次切视图/刷新全量重拉。 */
  $$('.nav-item').forEach((n) => n.classList.toggle('active', n.dataset.view === viewName));
  closeNav();
  /* 渲染失败统一兜底：避免骨架屏永久卡死（无重试入口），给出重试提示 */
  const guard = (p) => p.catch((err) => {
    if (gen !== viewGen) return;
    const box = view();
    if (box) box.innerHTML = `<div class="empty">加载失败：${esc((err && err.message) || '网络错误')}<br><br>
      <button class="btn primary" onclick="refreshCurrent()">↻ 重试</button></div>`;
  });
  if (viewName === 'sysdiagram') return guard(renderSysHome());
  if (viewName === 'topology') return guard(renderTopoHome());
  if (viewName === 'ledger') return guard(renderLedgerHome());
  if (viewName === 'assets') return guard(renderAssetTable());
  if (viewName === 'settings') return guard(renderSettingsHome());
  return guard(renderSysHome());
}
function closeNav() { $('#app') && $('#app').classList.remove('nav-open'); }

/* ============================================================
 * 拓扑图（链路拓扑）：点交换机/设备端口 → 显示整条关联链路。
 * 后端 /api/ports/:id/trace 返回连通分量 {nodes, links, start}；
 * 前端按 is_uplink（回退：设备角色）定向成树，根=链路顶点，上联在上、下联在下。
 * ============================================================ */
async function renderTopoHome() {
  const gen = viewGen;
  /* 配电拓扑复用端口链路拓扑：配电箱=交换机，回路=端口，前端设备=对端设备。
     ctx.topoCircuitId 有值 → 配电模式（点配电箱回路进入）；
     ctx.topoComponentId 有值 → 组件关联模式（点设备详情的自定义组件「链路」进入）。 */
  const isComp = !!ctx.topoComponentId;
  const isPower = !isComp && !!ctx.topoCircuitId;
  const tbl = isComp ? 'custom_components' : (isPower ? 'circuits' : 'ports');
  /* 链路入口 id：由 traceChain / traceCircuit / traceComponent 在点击端口/回路/组件时写入；
     rid=0（导航直接进/点「全网拓扑」按钮）→ 端口模式全网视图。渲染头部前先算好，
     用于聚焦时是否显示「🌐 全网拓扑」按钮。 */
  const rid = Number(isComp ? ctx.topoComponentId : (isPower ? ctx.topoCircuitId : ctx.topoPortId)) || 0;
  view().innerHTML = '<div class="sd-wrap"><h2>' + (isComp ? '🧩 组件关联拓扑' : (isPower ? '🔌 配电拓扑图' : '🕸 拓扑图')) + '</h2>' +
    '<div id="tp-shell">' +
    '<div class="tp-backbar"><button class="btn" id="tp-back" onclick="topoBack()">← 返回</button>' +
    (rid ? '<button class="btn primary" id="tp-full" onclick="topoFull()">🌐 全网拓扑</button>' : '') +
    '<button class="btn" id="tp-fs" onclick="topoFullscreen()" title="全屏查看（Esc 退出）">⛶ 全屏</button>' +
    '<span class="tp-zoom"><button class="btn" id="tp-zin" title="放大">＋</button>' +
    '<button class="btn" id="tp-zout" title="缩小">－</button>' +
    '<button class="btn" id="tp-zreset" title="复位（双击图内也可复位）">⟲</button></span>' +
    '<span class="muted sm">＋/－ 或 Ctrl+滚轮 缩放 · 图内空白处按住拖动平移 · 双击复位 · ⛶ 全屏看更全</span></div>' +
    '<div class="tp-legend" aria-label="图例"><span class="tp-lg lab muted">图例</span>' +
    '<span class="tp-lg"><i style="background:#f472b6"></i>核心层</span>' +
    '<span class="tp-lg"><i style="background:#60a5fa"></i>汇聚层</span>' +
    '<span class="tp-lg"><i style="background:#34d399"></i>接入层</span>' +
    '<span class="tp-lg"><i style="background:#a78bfa"></i>终端设备</span>' +
    '<span class="tp-lg"><em style="border-color:#60a5fa"></em>网线</span>' +
    '<span class="tp-lg"><em class="dash" style="border-color:#f59e0b"></em>光纤</span></div>' +
    '<p class="muted sm">' + (isComp
      ? '点设备详情的自定义组件「链路」→ 显示整条组件关联链路（组件关联到哪些设备）'
      : (isPower
      ? '点配电箱回路 → 显示整条配电链路（上级配电箱在顶点、下级配电箱/PDU 在末端）'
      : '直接进入显示全网拓扑（所有设备+链路）；点设备端口 → 聚焦显示该条链路（上联到顶点、下联到末端）')) + '</p>' +
    '<div id="tp-body"></div></div></div>';
  await Promise.all(['models', 'systems', 'manufacturers', 'locations', 'floors', 'buildings', 'device_types', 'cabinets'].map((n) => loadRef(n)));
  const box = $('#tp-body'); if (!box || gen !== viewGen) return;
  bindTopoPan();   /* 缩放/拖动：事件绑在 box（本次渲染的新元素），状态存 ctx 跨渲染保持 */
  /* 设备标签/安装位置：回路接口无 JOIN 字段，靠资产缓存解析（端口模式也加载，用于位置） */
  const assets = await getAssetsCached().catch(() => []);
  const aById = new Map(assets.map((y) => [String(y.id), y]));
  /* 链路入口：ctx.topoPortId / ctx.topoCircuitId / ctx.topoComponentId 由
     traceChain / traceCircuit / traceComponent 在点击端口/回路/组件时写入。
     导航栏直接进拓扑（rid=0，端口模式）→ 显示**全网拓扑**（所有设备+链路，
     按连通分量分组）；配电/组件模式没有「全网」概念，仍给入口提示。 */
  const rows = await getTopoRows(tbl);
  if (!(rows || []).length && rid) {
    box.innerHTML = '<div class="empty">' + (isComp
      ? '暂无自定义组件。请到设备详情「自定义组件」区添加，并填「关联设备」。'
      : (isPower
        ? '暂无回路。请到配电箱详情「＋ 添加回路」录入（配电箱只有回路、无设备，全部手动）。'
        : '暂无端口。请到设备详情「端口」添加，或建带端口模板的设备。')) + '</div>';
    return;
  }
  if (!rid) {
    if (isComp || isPower) {
      box.innerHTML = '<div class="empty">' + (isComp
        ? '暂无链路。点设备详情「自定义组件」行的「链路」→ 显示整条组件关联链路。'
        : '暂无链路。点配电箱/前端设备详情里的回路「链路」→ 显示整条配电链路。') + '</div>';
      return;
    }
    await renderFullTopo(box, aById);
    return;
  }
  await renderChain('/api/' + tbl + '/' + rid + '/trace', box, isComp
    ? { unit: '组件', up: '关联设备', down: '关联设备', aById }
    : isPower ? {
      unit: '回路', up: '上级回路', down: '下级回路', aById,
    } : { aById });
}
/* 全网拓扑：导航栏直接进拓扑（未点端口）时显示所有设备+链路。
   后端 /api/topology/full 返回全部 nodes/links（含孤立设备）；
   前端按设备级连通分量分组，每组复用单链路的 chainOrient/chainNodeHtml 渲染成树，
   无链路的孤立设备单独分组横排。 */
/* 理线架不参与拓扑：它只是走线/理线工具（无端口、无父子），只在统计列表/数据台账显示；
   配线架才是需要进拓扑的布线设备。按 device_type_name 或 asset_tag 里的「理线架」识别。 */
function isCableOrganizer(n) {
  if (!n) return false;
  const t = ((n.device_type_name || '') + ' ' + (n.asset_tag || '')).toLowerCase();
  return t.indexOf('理线架') >= 0;
}
/* 配线架 / 理线架：2026-12-10 起这两类**都不进系统图与拓扑图**——它们是整理线缆的无源附件，
   在图上只会占位不产生逻辑连接。识别口径与 deviceIconKey 一致（device_type_name 或
   asset_tag 含「配线架」/「理线架」）。台账、机柜 U 位视图、资产导出仍全部保留。 */
function isCableRack(a) {
  if (!a) return false;
  const t = (a.device_type_name || '') + ' ' + (a.asset_tag || '');
  return /配线架|理线架/.test(t);
}
/* 设备类型 → 拓扑层级（0核心/1汇聚/2接入/3终端），按名称关键词匹配 */
function topoLayer(typeName) {
  const t = (typeName || '') + '';
  if (t.indexOf('核心') >= 0) return 0;
  if (t.indexOf('汇聚') >= 0) return 1;
  if (t.indexOf('接入') >= 0) return 2;
  return 3;
}
const TOPO_LAYER_NAMES = ['核心层', '汇聚层', '接入层', '终端设备'];

/* 专业拓扑：按设备类型分层（核心→汇聚→接入→终端），每层横排，层间 SVG 曲线连线。
   板卡折叠进母卡片（bays）；每条链路画一条贝塞尔曲线 + 链路标注（纯文本，SVG 不支持 HTML span）。
   host：渲染目标（.tp-chain 容器），写入 host.innerHTML。 */
/* 链路按介质配色：网线=蓝、光纤=琥珀（虚线），其余=蓝。端点圆点同色。 */
function linkStroke(t) { return (t === '光纤') ? '#f59e0b' : '#60a5fa'; }
function linkDash(t) { return (t === '光纤') ? ' stroke-dasharray="5 3"' : ''; }
/* 正交折线转圆角路径（拐角二次贝塞尔）。pts=[[x,y],...]（垂直/水平交替）。 */
function roundedPolyPath(pts, r) {
  r = r || 8;
  if (!pts || pts.length < 2) return '';
  let d = `M ${pts[0][0]} ${pts[0][1]}`;
  for (let i = 1; i < pts.length - 1; i++) {
    const ax = pts[i - 1][0], ay = pts[i - 1][1];
    const bx = pts[i][0], by = pts[i][1];
    const cx2 = pts[i + 1][0], cy2 = pts[i + 1][1];
    const d1 = Math.hypot(bx - ax, by - ay), d2 = Math.hypot(cx2 - bx, cy2 - by);
    const rr = Math.min(r, d1 / 2, d2 / 2);
    if (rr <= 0.1) { d += ` L ${bx} ${by}`; continue; }
    const inx = bx - (bx - ax) / d1 * rr, iny = by - (by - ay) / d1 * rr;
    const outx = bx + (cx2 - bx) / d2 * rr, outy = by + (cy2 - by) / d2 * rr;
    d += ` L ${inx} ${iny} Q ${bx} ${by} ${outx} ${outy}`;
  }
  const last = pts[pts.length - 1];
  d += ` L ${last[0]} ${last[1]}`;
  return d;
}

/* 专业拓扑：按设备类型分层（核心→汇聚→接入→终端），每层**单行横排**（横向滚动），
   层间连线走「层间隙通道」的正交圆角折线——垂直段只在父/子卡片列、水平段只在层间隙，
   不会横穿层内其他卡片（修复：原 S 曲线在多层/多行时会与卡片重叠）。
   板卡折叠进母卡片（bays）；每条链路一条 path + 链路标注（SVG 纯文本）。 */
/* 专业拓扑：根居中的系统树形排布（用户 2026-12-10 定案）。
   层次 = 从根（核心交换机）出发的链路深度；卡片按内容实测宽高，子树不重叠地居中摆放；
   边线走 bus-and-spur（父底缘竖直干线 → 层间总线 → 各子竖直落线）：水平段只在层间（无卡区）、
   竖直段只在卡片中线 → 数学上保证不穿卡（同层链、跨层链、多子扇出都统一成树边）。
   板卡折叠进母卡片（bays）；每条边一个 path + 链路标注；卡片按设备类型（核心/汇聚/接入/终端）配色。 */
async function renderProTopo(host, nodes, links, nodeMap, aById) {
  const start = nodes[0] ? nodes[0].asset_id : 0;
  const co = chainOrient(nodes, links, start);
  const { children, edge } = co;
  const fb = foldBays(children, edge, nodeMap);
  const bayAids = new Set();
  Object.keys(fb.bays).forEach((p) => fb.bays[p].forEach((b) => bayAids.add(String(b.aid))));
  const layerNodes = nodes.filter((n) => !bayAids.has(String(n.asset_id)));
  const o = { aById, bays: fb.bays };
  /* 树根取 chainOrient 的 root（无父节点者，如核心交换机）；
     若 root 是折叠板卡/缺失，则取第一个非板卡设备（避免从叶子节点起 BFS 丢整片父树）。 */
  let treeRoot = String(co.root || start);
  if (bayAids.has(treeRoot) || !nodeMap[treeRoot]) treeRoot = layerNodes.length ? String(layerNodes[0].asset_id) : String(start);
  /* 树节点集合：BFS from root（fb.children 已含折叠后提升的子树） */
  const seen = new Set(), tnodes = [], level = {};
  const q = [treeRoot]; level[treeRoot] = 0;
  while (q.length) {
    const id = q.shift();
    if (seen.has(id) || !nodeMap[id]) continue;
    seen.add(id); tnodes.push(id);
    (fb.children[id] || []).forEach((c) => { if (!seen.has(c)) { level[c] = level[id] + 1; q.push(c); } });
  }
  /* 1. 两遍实测卡片宽高 + 标注（peer）高：隐藏容器真实布局；jsdom 下 offset*=0 → 回退。
     第一遍 nowrap（不换行）量「自然宽」= 最宽一行的宽，钳到 [170,260] 作为卡片宽；
     第二遍按该宽重渲染量「换行后高度」与标注高。
     不能一遍出结果：overflow-wrap 一旦塌缩 max-content（anywhere），实测宽会变成一条极窄竖条，
     卡片就被画成长条（2026-12-11 用户反馈「卡片还是长条」的根因）——两遍测量与换行模式解耦。 */
  const meas = document.createElement('div');
  meas.style.cssText = 'position:absolute;left:-9999px;top:0;visibility:hidden;';
  const cardBox = (id, style) =>
    `<div class="tp-tcell" style="${style}">${topoCardHtml(nodeMap[id], fb.children, fb.edge, Object.assign({}, o, { nodeMap }), {})}</div>`;
  meas.innerHTML = tnodes.map((id) => cardBox(id, 'width:auto;white-space:nowrap')).join('');
  document.body.appendChild(meas);
  const cw = {}, ch = {}, capH = {};
  const cells = meas.querySelectorAll('.tp-tcell');
  tnodes.forEach((id, i) => {
    const nEl = cells[i] ? cells[i].querySelector('.tp-node') : null;
    cw[id] = Math.min(260, Math.max(170, (nEl && nEl.offsetWidth) || 168));
  });
  meas.innerHTML = tnodes.map((id) => cardBox(id, 'width:' + cw[id] + 'px;white-space:normal')).join('');
  const cells2 = meas.querySelectorAll('.tp-tcell');
  tnodes.forEach((id, i) => {
    const nEl = cells2[i] ? cells2[i].querySelector('.tp-node') : null;
    ch[id] = (nEl && nEl.offsetHeight) || 92;
    capH[id] = (nEl && nEl.offsetTop) || 0;   /* 卡片上方的 peer 标注高 */
  });
  document.body.removeChild(meas);
  /* 2. 布局（横向树：根在左、子设备逐级向右、兄弟上下堆叠）。
     2026-12-15 用户定案「改成从左到右的横向布局」——横向排列彻底避开纵向「一条竖干分叉」的观感，
     父卡右缘连到子卡左缘，兄弟按 y 排序扇形分散起点 → 每条线独立、互不交叉。 */
  const maxCw = tnodes.reduce((m, id) => Math.max(m, cw[id] || 168), 0);
  const maxCap = tnodes.reduce((m, id) => Math.max(m, capH[id] || 0), 0);
  const GAP_X = 88, GAP_Y = Math.max(28, maxCap + 16), PAD = Math.max(36, maxCap + 20);
  const LEVEL_X = maxCw + GAP_X;              /* 层间水平间距（列对齐） */
  const kidsOf = (id) => (fb.children[id] || []).filter((k) => seen.has(k));
  const subH = {};
  const buildH = (id) => {
    const kids = kidsOf(id);
    const chI = ch[id] || 92;
    if (!kids.length) { subH[id] = chI; return chI; }
    let hh = 0;
    kids.forEach((k) => { hh += buildH(k); });
    hh += (kids.length - 1) * GAP_Y;
    subH[id] = Math.max(chI, hh);
    return subH[id];
  };
  buildH(treeRoot);
  const pos = {};
  const place = (id, yCenter) => {
    const lvl = level[id] || 0;
    const left = PAD + lvl * LEVEL_X;
    const top = yCenter - (ch[id] || 92) / 2;
    pos[id] = { left, top, cx: left + (cw[id] || 168) / 2, cy: yCenter };
    const kids = kidsOf(id);
    if (!kids.length) return;
    let blockH = (kids.length - 1) * GAP_Y;
    kids.forEach((k) => { blockH += subH[k]; });
    let yTop = yCenter - blockH / 2;
    kids.forEach((k) => { place(k, yTop + subH[k] / 2); yTop += subH[k] + GAP_Y; });
  };
  const maxLevel = tnodes.reduce((m, id) => Math.max(m, level[id] || 0), 0);
  const totalW = PAD * 2 + maxLevel * LEVEL_X + maxCw;
  const totalH = PAD * 2 + subH[treeRoot];
  place(treeRoot, PAD + subH[treeRoot] / 2);
  /* 3. 边线（横向：父卡右缘 → 子卡左缘；起点按子卡 y 排序扇形分散，互不交叉） + 卡片 */
  let svg = '';
  tnodes.forEach((id) => {
    const kids = kidsOf(id);
    if (!kids.length) return;
    const p = pos[id];
    const pxR = p.left + (cw[id] || 168);
    const chP = ch[id] || 92;
    const nk = kids.length;
    const sortedKids = kids.slice().sort((a, b) => pos[a].cy - pos[b].cy);
    kids.forEach((k) => {
      const e = fb.edge[k] || {};
      const st = linkStroke(e.linkType), da = linkDash(e.linkType);
      const cxL = pos[k].left, cyC = pos[k].cy;
      const fanIdx = sortedKids.indexOf(k);
      const startY = nk > 1 ? p.cy + (fanIdx / (nk - 1) - 0.5) * (chP * 0.6) : p.cy;
      const dx = Math.min(64, Math.max(16, (cxL - pxR) * 0.5));
      const d = `M ${pxR} ${startY} C ${pxR + dx} ${startY}, ${cxL - dx} ${cyC}, ${cxL} ${cyC}`;
      const labTxt = esc(e.linkType + (e.bayNote ? ' ' + e.bayNote : '') + (e.bayPort ? '-端口' + e.bayPort : ''));
      const labX = (pxR + cxL) / 2, labY = (startY + cyC) / 2 - 4;
      svg += `<path d="${d}" fill="none" stroke="${st}" stroke-width="1.6" opacity="0.9"${da}/>`;
      svg += `<circle cx="${pxR}" cy="${startY}" r="2.5" fill="${st}"/><circle cx="${cxL}" cy="${cyC}" r="2.5" fill="${st}"/>`;
      svg += `<text x="${labX}" y="${labY}" text-anchor="middle" class="tp-pro-lab">${labTxt}</text>`;
    });
  });
  let h = `<div class="tp-tree" style="width:${Math.ceil(totalW)}px;height:${Math.ceil(totalH)}px">`;
  h += `<svg class="tp-tree-links" width="${Math.ceil(totalW)}" height="${Math.ceil(totalH)}" style="position:absolute;top:0;left:0;pointer-events:none">${svg}</svg>`;
  tnodes.forEach((id) => {
    const n = nodeMap[id], p = pos[id], li = topoLayer(n.device_type_name);
    const top = p.top - (capH[id] || 0);   /* 卡片顶（标注悬在卡上方） */
    h += `<div class="tp-tcell tl-${li}" data-aid="${n.asset_id}" style="left:${Math.round(p.left)}px;top:${Math.round(top)}px;width:${Math.round(cw[id])}px">` +
      topoCardHtml(n, fb.children, fb.edge, Object.assign({}, o, { nodeMap }), {}) + '</div>';
  });
  h += '</div>';
  host.innerHTML = h;
}

async function renderFullTopo(box, aById) {
  box.innerHTML = '<div class="skeleton-wrap"><div class="skeleton-line"></div><div class="skeleton-line short"></div></div>';
  const tr = await apiGet('/api/topology/full').catch(() => null);
  if (!tr) { box.innerHTML = '<div class="empty">全网拓扑加载失败。</div>'; return; }
  /* 配线架/理线架不进拓扑（2026-12-10 起）：无源附件，线上它们参与的链路只有 42↔52 这
     一条冗余光纤，画出来只会误导。 */
  const nodes = (tr.nodes || []).filter((n) => !isCableRack(n));
  const nodeIds = new Set(nodes.map((n) => String(n.asset_id)));
  /* 只保留两端都可见的连线：隐藏节点参与的光纤（如 42↔52）不画也不计入台数/条数，
     否则头部「21 条连线」与实际画的边对不上。 */
  const links = (tr.links || []).filter((l) =>
    nodeIds.has(String(l.from_asset)) && nodeIds.has(String(l.to_asset)));
  if (!nodes.length) { box.innerHTML = '<div class="empty">暂无设备。请先在「数据台账」录入设备。</div>'; return; }
  /* 父子资产（板卡/主控板）内置边：核心交换机本体无端口连线也不该掉进「未接入链路」 */
  const allLinks = addBuiltInEdges(nodes, links, aById);
  const nodeMap = {};
  nodes.forEach((n) => { nodeMap[String(n.asset_id)] = n; });
  /* 设备级邻接 → 连通分量（无向） */
  const adj = {};
  allLinks.forEach((l) => {
    const a = String(l.from_asset), b = String(l.to_asset);
    if (a === b) return;
    (adj[a] = adj[a] || []).push(b);
    (adj[b] = adj[b] || []).push(a);
  });
  const seen = new Set(); const comps = [];
  nodes.forEach((n) => {
    const aid = String(n.asset_id);
    if (seen.has(aid)) return;
    const comp = []; const stack = [aid]; seen.add(aid);
    while (stack.length) {
      const c = stack.pop(); comp.push(c);
      (adj[c] || []).forEach((x) => { if (!seen.has(x)) { seen.add(x); stack.push(x); } });
    }
    comps.push(comp);
  });
  const linked = comps.filter((c) => (adj[c[0]] || []).length > 0);
  const singles = comps.filter((c) => (adj[c[0]] || []).length === 0);
  linked.sort((a, b) => b.length - a.length);   /* 核心网（大分量）在前 */
  let h = `<div class="muted sm" style="margin-bottom:4px">全网 ${nodes.length} 台设备 · ${links.length} 条连线`
    + (linked.length ? ` · ${linked.length} 个链路组` : '')
    + (singles.length ? ` · ${singles.length} 台未接入链路` : '')
    + '　<small>点设备卡片看详情；点设备端口的「链路」看单条链路</small></div>';
  box.innerHTML = h;
  /* 图放进 .tp-gzoom（缩放只缩图，画布 #tp-body 保持整块高度，缩小时不再连画布一起缩） */
  const zw = topoZoomHost(box);
  /* 链路组 → 专业分层拓扑（核心/汇聚/接入/终端，层间 SVG 曲线）；未接入组保持横排 */
  let gi = 0;
  for (const comp of linked) {
    gi++;
    const subNodes = comp.map((id) => nodeMap[id]);
    const subLinks = allLinks.filter((l) => comp.indexOf(String(l.from_asset)) >= 0);
    const subPortLinks = subLinks.filter((l) => l.link_type !== '板卡内置');
    const holder = document.createElement('div');
    holder.className = 'tp-chain';
    holder.innerHTML = `<div class="tp-group-head">链路组 ${gi} · ${comp.length} 台 / ${subPortLinks.length} 条连线</div><div class="tp-pro-host"></div>`;
    zw.appendChild(holder);
    await renderProTopo(holder.querySelector('.tp-pro-host'), subNodes, subLinks, nodeMap, aById);
  }
  if (singles.length) {
    const s = document.createElement('div');
    s.className = 'tp-chain';
    s.innerHTML = `<div class="tp-group-head">未接入链路（${singles.length} 台）</div><div class="tp-singles">`
      + singles.map((c) => {
        const aid = c[0];
        const node = chainNodeHtml(aid, nodeMap, {}, {}, 0, 0, '', 0, new Set(), { aById });
        /* 2026-12-15：经网桥接入的摄像头只在卡片上标角标，不再渲网桥卡+虚线
           （chainNodeHtml → topoCardHtml 已自动加 tpBridgeBadge） */
        return node;
      }).join('')
      + '</div>';
    zw.appendChild(s);
  }
  topoFitAll(box);
}

/* 缩放宿主：zoom 只作用在 .tp-gzoom（图本身），**不再打在 #tp-body（画布）上**。
   旧实现 zoom 直接写 #tp-body → 画布跟着缩：缩到 0.3 时整块画布也只剩 30%，
   图缩在左上角、右边一大片空白（用户 2026-12-16 截图反馈「缩小后画布不需要跟随缩小」）。 */
function topoZoomHost(box) {
  let z = box.querySelector('.tp-gzoom');
  if (!z) { z = document.createElement('div'); z.className = 'tp-gzoom'; box.appendChild(z); }
  z.style.zoom = String(ctx.topoZoom || 1);
  return z;
}
/* 全屏：把「工具栏 + 图」整体铺满屏幕（Esc 退出），进出都重新自适应 → 一屏看更多。
   真·全屏用 Fullscreen API；被浏览器拒绝（无手势/被策略禁用/WebView）时退回
   「铺满窗口」兜底（.tp-fs-mode，fixed 覆盖视口），按钮照样可用。 */
function topoFsFallback(el, on) {
  el.classList.toggle('tp-fs-mode', !!on);
  document.body.classList.toggle('tp-fs-lock', !!on);
  const b = $('#tp-fs');
  if (b) b.textContent = on ? '⛶ 退出全屏' : '⛶ 全屏';
  const box = $('#tp-body');
  if (box) { ctx.topoZoom = 0; topoFitAll(box); }
}
function topoFullscreen() {
  const el = $('#tp-shell'); if (!el) return;
  if (document.fullscreenElement) {
    (document.exitFullscreen || document.webkitExitFullscreen || function () {}).call(document);
    return;
  }
  const req = el.requestFullscreen || el.webkitRequestFullscreen;
  if (!req) { topoFsFallback(el, !el.classList.contains('tp-fs-mode')); return; }
  const r = req.call(el);
  if (r && r.catch) r.catch(() => topoFsFallback(el, !el.classList.contains('tp-fs-mode')));
}
document.addEventListener('fullscreenchange', () => {
  const b = $('#tp-fs');
  if (b) b.textContent = document.fullscreenElement ? '⛶ 退出全屏' : '⛶ 全屏';
  const box = $('#tp-body');
  if (box) { ctx.topoZoom = 0; topoFitAll(box); }   /* 视口变了：重新自适应 */
});
/* 兜底全屏下 Esc 退出（真全屏由浏览器自己处理 Esc） */
document.addEventListener('keydown', (e) => {
  if (e.key !== 'Escape') return;
  const el = $('#tp-shell');
  if (el && el.classList.contains('tp-fs-mode')) { e.preventDefault(); topoFsFallback(el, false); }
});
/* 自适应入口：专业树按宽高双适配（topoFitBox），链式视图按宽度适配 */
function topoFitAll(box) {
  if (!box || ctx.topoZoom) return;
  if (box.querySelector('.tp-tree')) { topoFitBox(box); return; }
  const z = box.querySelector('.tp-gzoom'); if (!z) return;
  const prev = z.style.zoom; z.style.zoom = '1';
  const w = z.scrollWidth || 0;
  z.style.zoom = prev;
  const vw = box.clientWidth || window.innerWidth || 0;
  if (!w || !vw) return;
  ctx.topoZoom = Math.round(Math.max(0.25, Math.min(1, vw / (w + 24))) * 100) / 100;
  z.style.zoom = String(ctx.topoZoom);
  box.scrollLeft = 0; box.scrollTop = 0;
}
/* 自适应缩放：全网拓扑树很宽（主干智能化专网 + 各分支横排），默认 100% 时只能看到局部——
   用户反馈「只看到非可视对讲」，主干其实在树的左侧。首次进全网视图按可视宽高缩放到整树可见；
   用户手动 ＋/－/⟲ 之后（ctx.topoZoom 已有值）不再覆盖，避免每次重绘把缩放抢回去。
   注意：测量必须在 zoom=1 时进行（此时才拿得到真实 offsetWidth/Height）；jsdom 无布局 offset*=0 → 跳过。 */
function topoFitBox(box) {
  if (!box || ctx.topoZoom) return;
  let maxW = 0, maxH = 0;
  box.querySelectorAll('.tp-tree').forEach((el) => {
    const w = el.offsetWidth || 0, h = el.offsetHeight || 0;
    if (w > maxW) maxW = w;
    if (h > maxH) maxH = h;
  });
  if (!maxW || !maxH) return;
  const vw = box.clientWidth || window.innerWidth || 0;
  const vh = box.clientHeight || window.innerHeight || 0;
  if (!vw || !vh) return;
  /* 宽高双适配：整树在视口内既无横向滚动也无纵向留白（卡片过宽时换行布局已把树收窄） */
  const z = Math.max(0.25, Math.min(1, Math.min(vw / maxW, vh / maxH)));
  ctx.topoZoom = Math.round(z * 100) / 100;
  const host = box.querySelector('.tp-gzoom');
  if (host) host.style.zoom = String(ctx.topoZoom);
  box.scrollLeft = 0; box.scrollTop = 0;   /* 重绘后回左上：适配后整树（主干+分支）都在视野内 */
}

/* 拓扑模式互斥：三种入口（端口链路/配电回路/组件关联）共用一张拓扑页，
   只清自己以外的那两个 ctx.*Id，否则点过组件「链路」后再点端口/回路链路，
   isComp 仍为真 → 端口链路永远画不出来，只能整页刷新。 */
function topoMode(which) {  ctx.topoPortId = which === 'port' ? ctx.topoPortId : 0;
  ctx.topoCircuitId = which === 'circuit' ? ctx.topoCircuitId : 0;
  ctx.topoComponentId = which === 'component' ? ctx.topoComponentId : 0;
}
/* 端口点击入口（设备详情前面板/端口列表）：跳拓扑图看整条链路。
   assetId 用于拓扑页「← 返回」时重新打开来源设备详情。 */
function traceChain(portId, assetId) {
  topoBackState = { assetId: Number(assetId) || 0, view: topoFromView || currentView || 'sysdiagram' };
  closeModal(); ctx.topoPortId = Number(portId); topoMode('port'); go('topology');
}
/* 回路点击入口（配电箱/PDU 详情回路列表）：跳配电拓扑图看整条配电链路。
   回路=配电箱的端口，逻辑与 traceChain 一致。 */
function traceCircuit(circuitId, assetId) {
  topoBackState = { assetId: Number(assetId) || 0, view: topoFromView || currentView || 'sysdiagram' };
  closeModal(); ctx.topoCircuitId = Number(circuitId); topoMode('circuit'); go('topology');
}
/* 组件关联点击入口（设备详情「自定义组件」行的「链路」）：跳拓扑图看整条组件关联链路。 */
function traceComponent(componentId, assetId) {
  topoBackState = { assetId: Number(assetId) || 0, view: topoFromView || currentView || 'sysdiagram' };
  closeModal(); ctx.topoComponentId = Number(componentId); topoMode('component'); go('topology');
}
/* 拓扑页「← 返回」：回到进来前的主视图，并把来源设备详情重新打开。
   若是从导航栏直接进拓扑（没有来源资产），就只回上一个主视图。 */
/* 拓扑缩放/拖动：
   缩放用 CSS zoom（影响 layout → 滚动条随内容缩放正确；旧 Firefox 不支持时仅失效不报错），
   状态存 ctx.topoZoom 跨渲染保持（聚焦单链路再回来仍是放大态）。
   拖动 = 空白处按住改 scrollLeft/scrollTop（卡片/按钮上不触发，保证点得动）。
   document 级 mousemove/mouseup 每次重绑前先移除旧 handler，避免泄漏与旧 box 闭包。 */
let _topoDrag = null, _topoHM = null, _topoHU = null;
function bindTopoPan() {
  const box = $('#tp-body'); if (!box) return;
  /* 缩放只作用于 .tp-gzoom（图），画布 #tp-body 尺寸不变 → 缩小时仍有整块画布可拖动 */
  const apply = () => { const z = box.querySelector('.tp-gzoom'); if (z) z.style.zoom = String(ctx.topoZoom || 1); };
  apply();
  /* 下限与 topoFitBox 的 0.25 对齐：自适应可能给出 0.25~0.4 的缩放，
     若这里下限仍是 0.4，点「－」/滚轮缩小会把 0.3 钳到 0.4 —— 反而放大。 */
  const setZ = (z) => { ctx.topoZoom = Math.min(3, Math.max(0.25, z)); apply(); };
  const zin = $('#tp-zin'), zout = $('#tp-zout'), zr = $('#tp-zreset');
  if (zin) zin.onclick = () => setZ((ctx.topoZoom || 1) * 1.25);
  if (zout) zout.onclick = () => setZ((ctx.topoZoom || 1) / 1.25);
  if (zr) zr.onclick = () => setZ(1);
  box.ondblclick = () => setZ(1);
  box.onwheel = (ev) => {
    if (!ev.ctrlKey && !ev.metaKey) return;   /* 普通滚轮留给页面/容器滚动 */
    ev.preventDefault();
    setZ((ctx.topoZoom || 1) * (ev.deltaY < 0 ? 1.15 : 1 / 1.15));
  };
  box.onmousedown = (ev) => {
    if (ev.button !== 0) return;
    if (ev.target.closest('button, a, input, select, .tp-node')) return;   /* 卡片/控件上不拖，保证点得动 */
    _topoDrag = { x: ev.clientX, y: ev.clientY, l: box.scrollLeft, t: box.scrollTop };
    ev.preventDefault();
  };
  if (_topoHM) document.removeEventListener('mousemove', _topoHM);
  if (_topoHU) document.removeEventListener('mouseup', _topoHU);
  _topoHM = (ev) => {
    if (!_topoDrag) return;
    box.scrollLeft = _topoDrag.l - (ev.clientX - _topoDrag.x);
    box.scrollTop = _topoDrag.t - (ev.clientY - _topoDrag.y);
  };
  _topoHU = () => { _topoDrag = null; };
  document.addEventListener('mousemove', _topoHM);
  document.addEventListener('mouseup', _topoHU);
}
/* 「🌐 全网拓扑」按钮：从单链路/配电/组件聚焦一键切回全网视图。
   清三个入口 id → 端口模式 rid=0 → renderFullTopo；不动 topoBackState，
   「← 返回」仍可回到来路（设备详情/上一视图）。 */
function topoFull() {
  ctx.topoPortId = 0; ctx.topoCircuitId = 0; ctx.topoComponentId = 0;
  renderTopoHome().catch((e) => toast('全网拓扑加载失败：' + ((e && e.message) || e), 'error'));
}
async function topoBack() {
  const b = topoBackState || { assetId: 0, view: topoFromView || 'sysdiagram' };
  topoBackState = null;
  await go(b.view && b.view !== 'topology' ? b.view : 'sysdiagram');
  if (b.assetId) { try { await showDeviceView(b.assetId); } catch (e) { /* 资产已删：只回主视图 */ } }
}
/* 拉 trace 并渲染。url=端口或回路 trace 接口，两者返回同构 {nodes,links,start}。
   opt={unit:'口'|'回路', up:'上联口'|'上级回路', down:'下联口'|'下级回路'} */
async function renderChain(url, box, opt) {
  const o = opt || {};
  const unit = o.unit || '口', upL = o.up || '上联口', downL = o.down || '下联口';
  box.innerHTML = '<div class="skeleton-wrap"><div class="skeleton-line"></div><div class="skeleton-line short"></div></div>';
  const tr = await apiGet(url).catch(() => null);
  if (!tr) { box.innerHTML = '<div class="empty">链路追踪失败。</div>'; return; }
  const nodes = tr.nodes || [], start = tr.start || {};
  let links = tr.links || [];
  /* 父子资产（板卡/主控板）内置边：点板卡端口进聚焦时，母设备也在链路上（母在顶点） */
  links = addBuiltInEdges(nodes, links, o.aById);
  if (!nodes.length) { box.innerHTML = '<div class="empty">该链路无关联节点。</div>'; return; }
  const nodeMap = {};
  nodes.forEach((n) => { nodeMap[String(n.asset_id)] = n; });
  const startAid = Number(start.asset_id) || 0;
  const startPortId = Number(start.port_id) || 0;
  const startPortNo = start.port_number || '';   /* 你点的端口号（回路号/组件名），非 id */
  /* 对端：当前选中端口 X 在链路另一端的设备/端口（点 A 的 X → 对端 B） */
  let peerAid = 0, peerPortId = 0, peerPortNo = '';
  (links || []).forEach((l) => {
    if (String(l.from_port_id) === String(startPortId)) { peerAid = Number(l.to_asset) || 0; peerPortId = Number(l.to_port_id) || 0; peerPortNo = l.to_port_no || ''; }
    else if (String(l.to_port_id) === String(startPortId)) { peerAid = Number(l.from_asset) || 0; peerPortId = Number(l.from_port_id) || 0; peerPortNo = l.from_port_no || ''; }
  });
  const { root, parent, children, edge } = chainOrient(nodes, links, peerAid || startAid);
  /* 从**当前选中端口的对端**开始往上渲染：
     点击设备 A 的端口 X（对端 = 设备 B），拓扑以 A、B 中较深者为起点，
     只渲染「起点 → 上联 → … → 顶点」这条上行链路（去分支聚焦），
     起点高亮 = 对端 B（用户关心的是点端口后上游往哪里去）。
     无对端（端口悬空）→ 回退整棵树、起点=点击设备。 */
  /* 深度（顶点=0）：用于取 A/B 中较深者为上行链起点 */
  const depth = {}; const dd = (aid, d) => { depth[String(aid)] = d; };
  const stack = [String(root)]; dd(root, 0);
  const seen = new Set([String(root)]);
  while (stack.length) {
    const cur = stack.pop();
    (children[cur] || []).forEach((c) => { if (!seen.has(String(c))) { seen.add(String(c)); dd(c, (depth[cur] || 0) + 1); stack.push(String(c)); } });
  }
  const focusAid = peerAid ? (depth[String(peerAid)] > depth[String(startAid)] ? peerAid : startAid) : startAid;
  const startNode = peerAid || startAid;   /* 高亮 = 对端（有对端时） */
  const fb = foldBays(children, edge, nodeMap);
  /* 无对端（端口悬空/未接线）：后端 trace 返回的是**整个连通分量**（线上 37层对讲 端口1
     返回 25 台 / 24 条），旧代码回退 chainNodeHtml(整棵树) → 25 张卡竖着叠、连线数还显示 0，
     图完全不能看。改为：明确提示「该端口无对端」+ 只画该设备的上联链路（与有对端时同一套横向卡片）。 */
  const noPeer = !peerAid;
  const html = noPeer
    ? chainPathHtml(String(startAid), nodeMap, parent, fb.edge, String(startAid), startPortId, '', startAid, startPortNo, Object.assign({}, o, { bays: fb.bays, noPeer: true }))
    : chainPathHtml(String(focusAid), nodeMap, parent, fb.edge, String(startNode), startPortId, peerPortNo, startAid, startPortNo, Object.assign({}, o, { bays: fb.bays }));
  /* 左上角「链路 N 台设备 / M 条连线」口径 = 实际渲染出来的这条链路，而不是整个连通分量：
     trace 返回整棵连通分量（交换机下所有分支设备），而拓扑只画聚焦的那条上行链路，
     用后端 end.text 会显示「12 台 / 11 条」但图上只有 5 台——数量对不上。
     这里按渲染结果统计：设备 = .tp-node 卡片数（板卡行 .tp-bay 只是母卡片里的 chip，
     不是独立设备，不再被 showDeviceView 正则多算一台）；连线 = .tp-edge 段数。 */
  const devCount = (html.match(/class="tp-node(?:\s|")/g) || []).length;
  const linkCount = (html.match(/class="tp-edge"/g) || []).length;
  /* 文案随模式走：端口模式说「上联链路」，配电/组件模式说「上级链路」 */
  const unitName = (o.unit === '回路') ? '回路' : (o.unit === '组件') ? '组件' : '端口';
  const pathName = (unitName === '端口') ? '上联链路' : '上级链路';
  const meta = devCount
    ? (noPeer ? `${pathName} ${devCount} 台设备 / ${linkCount} 条连线` : `链路 ${devCount} 台设备 / ${linkCount} 条连线`)
    : (tr.end && tr.end.text || '');
  const notice = noPeer
    ? (unitName === '端口'
      ? `<div class="tp-nopeer">端口 ${esc(String(startPortNo || startPortId))} 没有对端链路（未接线，或对端未登记）。下图是该设备的上联链路；要看整网请点「🌐 全网拓扑」。</div>`
      : `<div class="tp-nopeer">${unitName} ${esc(String(startPortNo || startPortId))} 没有关联任何设备。下图是上级链路。</div>`)
    : '';
  /* 链式视图默认 100%：链路本身是窄竖条，沿用上一次（专业树）的 0.3 缩放只会更小；
     画布也不跟着缩——zoom 只作用在 .tp-gzoom 上（见 topoZoomHost） */
  ctx.topoZoom = 0;
  box.innerHTML = `<div class="tp-meta muted">${esc(meta)}</div>` + notice;
  const zw = topoZoomHost(box);
  zw.innerHTML = `<div class="tp-chain">${html}</div>`;
  topoFitAll(box);
}
/* 连线标签：只显示连接方式（光纤/网线/无线/未知），端口号在各节点卡片的上联口/下联口上。
   连线之间不再标端口（「网线 5<->1」难读）；对端端口改标在子卡片上方（tp-peer 行）。 */
/* 点过的设备角标：「你点的口/回路/组件 N」——明确标出你点击的那台设备与端口。
   不再用「起点端口 · 对端口 N」这种双关词（N 常与下联口重复，起点/对端分不清）。 */
function chainClickBadge(n, clickAid, startPortNo, unit) {
  if (!clickAid || String(n.asset_id) !== String(clickAid)) return '';
  return `<div class="tp-start click muted">◎ 你点的${unit} ${esc(String(startPortNo || ''))}</div>`;
}
/* 对端角标（有 peer 时高亮那台）：蓝框 = 你点的端口连过去的那台设备。 */
function chainPeerBadge(isStart) {
  if (!isStart) return '';
  return `<div class="tp-start peer muted">◎ 对端</div>`;
}

/* 连线标签：只显示连接方式（光纤/网线/无线/未知）。
   端口对不再堆在标签上（「网线 5<->1」难读）——改为在子设备卡片上方标「对端口 N」
   （父侧端口号，见 chainNodeHtml/chainPathHtml 的 tp-peer 行）。 */
function edgeLabHtml(e) {
  const base = e && e.linkType ? esc(e.linkType) : '链路';
  /* 折叠板卡后的提升边：标注「· 板卡名」标明该连线从哪个板卡引出 */
  return (e && e.bayNote) ? base + ' <span class="tp-baynote">' + esc(e.bayNote) + '</span>' : base;
}

/* 上联/下联端口行：标签 + 端口号各自成 chip（多端口逗号串难分辨，chip 逐个可数）。
   dir='up'|'down' 决定箭头与配色（CSS .tp-iface.up/.down），ports 为单值或数组。 */
function ifaceHtml(dir, label, ports) {
  const arr = (Array.isArray(ports) ? ports : [ports]).filter((p) => p !== '' && p != null);
  if (!arr.length) return '';
  const arrow = dir === 'up' ? '▲' : '▼';
  return `<div class="tp-iface ${dir}"><span class="tp-iface-lab">${arrow} ${esc(label)}</span>`
    + arr.map((p) => `<span class="tp-pno">${esc(String(p))}</span>`).join('') + '</div>';
}

/* 渲染「起点 → 上联 → … → 顶点」单条上行链路（从对端往上）。
   fromAid=链路起点（A/B 较深者），root 在顶、fromAid 在底；高亮 startAid（对端）。
   只展开路径上的子节点，聚焦上游方向，避免全树分支刷屏。 */
function chainPathHtml(fromAid, nodeMap, parent, edge, startAid, startPortId, peerPortNo, clickAid, startPortNo, opt) {
  const o = opt || {};
  const unit = o.unit || '口', upL = o.up || '上联口', downL = o.down || '下联口';
  const chain = [];
  const seen = new Set();
  let cur = String(fromAid);
  while (cur && nodeMap[cur] && !seen.has(cur)) {
    /* 板卡已折叠进母卡片（插槽行）→ 不在路径里单独渲染 */
    const ce = edge[cur];
    if (ce && ce.linkType === '板卡内置') { seen.add(cur); cur = parent[cur] ? String(parent[cur]) : ''; continue; }
    chain.push(cur); seen.add(cur); cur = parent[cur] ? String(parent[cur]) : '';
  }
  const path = chain.slice().reverse();   /* [root, …, fromAid] */
  const build = (idx) => {
    const aid = path[idx];
    const n = nodeMap[aid]; if (!n) return '';
    const isStart = String(n.asset_id) === String(startAid);
    /* 2026-12-15：真实网桥资产不再渲一对虚拟卡，统一走普通卡片（卡片内角标标网桥） */
    const pe = edge[aid];
    const upPort = pe ? ((String(pe.fromAsset) === String(n.asset_id)) ? pe.fromPortNo : pe.toPortNo) : '';
    /* 对端端口 = 父侧端口号，标在卡片正上方（与 chainNodeHtml 同口径的完整链路标注） */
    const parentPort = pe ? ((String(pe.fromAsset) === String(n.asset_id)) ? pe.toPortNo : pe.fromPortNo) : '';
    const parentAid = pe ? ((String(pe.fromAsset) === String(n.asset_id)) ? String(pe.toAsset) : String(pe.fromAsset)) : '';
    const parentTag = (parentAid && nodeMap[parentAid]) ? (nodeMap[parentAid].asset_tag || ('#' + parentAid)) : '';
    /* 板卡折叠提升：父端显示板卡名 + 板卡端口（与 topoCardHtml 同口径） */
    const parentLabel = (pe && pe.bayTag) ? pe.bayTag : parentTag;
    const peerPort = (pe && pe.bayTag) ? (pe.bayPort || parentPort) : parentPort;
    /* 2026-12-15 用户定格式：本端设备*端口X > 对端设备*端口Y */
    const peerLine = (peerPort && upPort)
      ? `<div class="tp-peer">${esc(n.asset_tag || ('#' + n.asset_id))}*端口${esc(upPort)}>${esc(parentLabel)}*端口${esc(peerPort)}</div>`
      : '';
    const childAid = path[idx + 1];
    let downPort = '';
    if (childAid) { const e = edge[childAid]; if (e) downPort = (String(e.fromAsset) === String(n.asset_id)) ? e.fromPortNo : e.toPortNo; }
    const stub = downPort ? `<span class="tp-pno">${esc(downPort)}</span>` : '';
    const cardFull = (o.aById && o.aById.get) ? o.aById.get(String(n.asset_id)) : null;
    const card = peerLine + `<div class="tp-node ${isStart ? 'start' : ''}" onclick="showDeviceView(${n.asset_id})" role="button" tabindex="0">
      ${tpBridgeBadge(cardFull)}
      <div class="tp-tag">${esc(n.asset_tag || ('#' + n.asset_id))}</div>
      <div class="tp-sub muted">${esc(n.device_type_name || '')}${n.ip_address ? ' · ' + esc(n.ip_address) : ''}${(n.port_count || 0) ? ' · ' + (n.port_count || 0) + ' ' + unit : ''}</div>
      ${topoLocLine(n, o)}
      ${baysHtml(String(n.asset_id), o)}
      ${chainClickBadge(n, clickAid, startPortNo, unit)}${chainPeerBadge(isStart && !o.noPeer)}</div>`;
    if (idx + 1 < path.length) {
      const e = edge[childAid] || {};
      const portLab = edgeLabHtml(e);
      /* 2026-12-15：经网桥接入的摄像头只在自己卡片上显示角标，不再插网桥卡+虚线 */
      return `<div class="tp-level">${card}<div class="tp-ports" style="--n:1"><div class="tp-port-col">${stub}<div class="tp-edge"><div class="tp-edge-label muted">${portLab}</div><div class="tp-edge-line"></div>${build(idx + 1)}</div></div></div></div>`;
    }
    return `<div class="tp-level">${card}</div>`;
  };
  return build(0);
}
/* 虚拟网桥卡片：摄像头「使用网桥」时，在它与父设备（交换机）之间渲染的中间节点。
   网桥是示意节点（无真实资产、不点击），表示「该摄像头经无线网桥接入」。 */
function bridgeCardHtml(side) {
  return `<div class="tp-node bridge" role="presentation"><div class="tp-tag">📡 网桥</div><div class="tp-sub muted">无线桥接${side ? ' · ' + esc(side) : ''}</div></div>`;
}
/* 拓扑卡片上的网桥角标：经无线网桥接入的摄像头，卡片右上角一个蓝圆「📡 桥」。
   2026-12-15 用户定：只标图标，不再渲染虚拟网桥卡 + 虚线。 */
function tpBridgeBadge(a) {
  if (!a) return '';
  /* 经网桥接入的摄像头，或本身就是网桥资产 */
  if (!((viaBridgeOn(a) && isCameraAsset(a)) || isBridgeAsset(a))) return '';
  return '<span class="tp-bridge-badge" title="无线网桥">📡 桥</span>';
}
/* 网桥对：上端(接父/交换机实线) + 虚线(无线桥接) + 下端(接子/前端实线)。
   全部垂直堆叠（.tp-level 是纵向列），保证实线/虚线上下对齐连通。
   downHtml 是「网桥下端 → 子设备」的实线边 + 子内容。 */
function bridgePairHtml(bTop, bBot, wireLabel, downHtml) {
  return `${bTop}<div class="tp-edge"><div class="tp-edge-label muted">${wireLabel}</div><div class="tp-edge-line wireless"></div></div>
    <div class="tp-level">${bBot}${downHtml || ''}</div>`;
}
/* 节点是否为真实网桥资产（is_bridge=1）：trace 节点不含 is_bridge 字段，从资产缓存 o.aById 查。
   网桥资产在拓扑里渲染为「📡 网桥」节点，不显示上下联口（网桥无上/下联概念，点对点无线）。 */
function nodeIsBridge(n, o) {
  const a = (o && o.aById && o.aById.get) ? o.aById.get(String(n.asset_id)) : null;
  return isBridgeAsset(a);
}
/* 边 child→par 是否「无线侧」（虚线）：父端是网桥资产 → 这条边是网桥的下联（网桥↔摄像头/前端），
   无线桥接。网桥上联交换机时父是交换机（非网桥）→ 实线（有线）；网桥-网桥也视为无线（父是网桥）。 */
function edgeIsWireless(childAid, parAid, nodeMap, o) {
  const pp = nodeMap[String(parAid)];
  if (!pp) return false;
  return nodeIsBridge(pp, o);
}
/* 真实网桥资产节点卡片（可点击进详情）：📡 网桥 + 名称 + 位置，无上下联口标签。
   side 标注该端连接方向（至交换机 / 至前端），一对网桥共用同一资产、方向不同。 */
function bridgeNodeHtml(n, isStart, o, side) {
  return `<div class="tp-node bridge ${isStart ? 'start' : ''}" onclick="showDeviceView(${n.asset_id})" role="button" tabindex="0" title="点击查看设备详情">
    <div class="tp-tag">📡 ${esc(n.asset_tag || ('#' + n.asset_id))}</div>
    <div class="tp-sub muted">无线网桥${side ? ' · ' + esc(side) : ''}</div>
    ${topoLocLine(n, o)}${chainPeerBadge(isStart)}</div>`;
}
/* 拓扑节点卡片的安装位置行：楼栋·楼层·位置·机柜(U位)/容器。asset 缺失则不显示。 */
function topoLocLine(n, o) {
  const a = (o.aById && o.aById.get) ? o.aById.get(String(n.asset_id)) : null;
  const txt = assetLocText(a, o.aById);
  return txt ? `<div class="tp-loc muted">📍 ${esc(txt)}</div>` : '';
}
function assetLocText(a, assetById) {
  if (!a) return '';
  const loc = (refs.locations || []).find((x) => String(x.id) === String(a.location_id));
  const fl = loc && loc.floor_id ? (refs.floors || []).find((x) => String(x.id) === String(loc.floor_id)) : null;
  const bld = fl && fl.building_id ? (refs.buildings || []).find((x) => String(x.id) === String(fl.building_id)) : null;
  const parts = [];
  if (bld && bld.name) parts.push(bld.name);
  if (fl && fl.name) parts.push(fl.name);
  if (loc && loc.name) parts.push(loc.name);
  const cb = (refs.cabinets || []).find((x) => String(x.id) === String(a.cabinet_id));
  if (cb) parts.push(cb.name + (a.rack_unit ? ' · U' + esc(a.rack_unit) : ''));
  if (!cb && a.parent_asset_id && assetById && assetById.get) {
    const p = assetById.get(String(a.parent_asset_id));
    if (p) parts.push('容器:' + (p.asset_tag || ('#' + p.id)));
  }
  return parts.join(' · ');
}
/* 定向：上联口(is_uplink)指向父；两端都/都非上联 → 按端口数（设备角色）回退。 */
/* 父子资产边（板卡/主控板 parent_asset_id 指向母设备）：
   母设备常常本身没有端口连线（核心交换机本体不连线、插在里面的业务板卡才有端口），
   只按端口链路成树会让母设备掉进「未接入链路」分组、板卡反而成了拓扑顶点。
   这里为每个子资产补一条内置上联边（母=父、子=子资产；无端口号 → 连线只标「板卡内置」，
   子卡片不标对端口），父资产不在本次节点集时按资产缓存补占位节点并继续向上（支持多层嵌套）。
   标记用 __eb 前缀避免与真实 id 冲突（id 是纯数字串）。 */
/* 父是否为框架式机箱（chassis）。板卡/主控内置边只对 chassis 成立：
   弱电箱/机柜里用 parent_asset_id 挂的普通设备不是板卡，不应被折成插槽 chip。 */
function isChassisAsset(a) {
  if (!a) return false;
  const m = (refs.models || []).find((x) => String(x.id) === String(a.model_id));
  return !!(m && m.kind === 'chassis');
}
/* 是否为框架式机箱里的板卡/主控（不能单独上架机柜或放入其它容器）。
   判定：自身模型 icon=linecard/supervisor，或 parent 指向 chassis 资产。
   all（资产数组）可选：用于按 parent_asset_id 找父资产判定 chassis。 */
function isBayCard(a, all) {
  if (!a) return false;
  const m = (refs.models || []).find((x) => String(x.id) === String(a.model_id));
  if (m && (m.icon === 'linecard' || m.icon === 'supervisor')) return true;
  if (a.parent_asset_id && Array.isArray(all)) {
    const p = all.find((x) => String(x.id) === String(a.parent_asset_id));
    if (isChassisAsset(p)) return true;
  }
  return false;
}
function addBuiltInEdges(nodes, links, aById) {
  if (!aById || !aById.get) return links || [];
  const ids = new Set(nodes.map((n) => String(n.asset_id)));
  const out = (links || []).slice();
  for (;;) {
    let grew = false;
    nodes.slice().forEach((n) => {
      const aid = String(n.asset_id);
      if (ids.has('__eb' + aid)) return;
      const a = aById.get(aid);
      const pid = a ? String(a.parent_asset_id || '') : '';
      if (!pid || pid === aid) return;
      /* 仅父子且「父是 chassis 或 子是板卡/主控」才补内置边；
         否则跳过（弱电箱/机柜里用 parent 挂的普通设备不是板卡，不折成插槽 chip）。
         子判定用 device_type_name 兼容拓扑接口节点（无 model_id 也能识别板卡）。 */
      const pa = aById.get(pid);
      const childIsBay = /板卡|线卡|主控|管理板/.test(String(a.device_type_name || a.kind || ''));
      if (!isChassisAsset(pa) && !childIsBay) return;
      if (!ids.has(pid)) {
        nodes.push({ asset_id: Number(pid),
          asset_tag: (pa && pa.asset_tag) || (a.parent_asset_tag || ''),
          device_type_name: (pa && pa.device_type_name) || '',
          ip_address: (pa && pa.ip_address) || '', port_count: 0 });
        ids.add(pid);
      }
      out.push({ from_asset: Number(aid), to_asset: Number(pid), from_uplink: 1, to_uplink: 0,
        link_type: '板卡内置', from_port_no: '', to_port_no: '' });
      ids.add('__eb' + aid);
      grew = true;
    });
    if (!grew) break;
  }
  return out;
}
/* 折叠「板卡内置」子节点进母卡片（机柜插槽式显示）：
   板卡/主控板与母设备是父子资产（parent_asset_id），拓扑里作为母设备的子节点。
   若按横排总线渲染，板卡列会与母设备其他宽子树（如业务板卡下的汇聚→接入→摄像头）
   共享同一条超宽总线 → 板卡（尤其主控板）被甩到总线远端、离母设备极远。
   这里把内置子节点折叠成母卡片内的「插槽行」（.tp-bays），其子树（有端口连线的）
   提升为母设备的子节点（连线标签补「· 板卡名」）。返回新 children/edge 与 bays 映射。 */
function foldBays(children, edge, nodeMap) {
  const c2 = {}, e2 = {}, bays = {};
  const visited = new Set();   /* 环保护：脏数据里 A.parent=B、B.parent=A 时不致无限递归栈溢出 */
  const fold = (p) => {
    if (visited.has(p)) return;
    visited.add(p);
    const keep = [], seenKeep = new Set();   /* 去重：多张板卡上联同一对端时同一 gc 只保留一次 */
    (children[p] || []).forEach((child) => {
      const e = edge[child];
      const cn = nodeMap[child];
      if (e && e.linkType === '板卡内置' && cn) {
        (bays[p] = bays[p] || []).push({ aid: String(child), tag: cn.asset_tag || ('#' + child),
          type: cn.device_type_name || '', ports: cn.port_count || 0 });
        (children[child] || []).forEach((gc) => {
          const ge = edge[gc];
          if (ge) {
            /* 板卡侧端口：板卡在原边的 from 侧则取 fromPortNo，否则 toPortNo */
            const bayPort = (String(ge.fromAsset) === String(child)) ? ge.fromPortNo : ge.toPortNo;
            e2[gc] = Object.assign({}, ge, { fromAsset: Number(p),
              bayTag: cn.asset_tag || ('#' + child), bayPort: bayPort,
              bayNote: '· ' + (cn.asset_tag || '板卡') });
          }
          if (!seenKeep.has(gc)) { seenKeep.add(gc); keep.push(gc); }
        });
      } else if (!seenKeep.has(child)) { seenKeep.add(child); keep.push(child); }
    });
    c2[p] = keep;
    keep.forEach((c) => fold(c));   /* 提升后的节点里可能还有板卡（多层嵌套） */
  };
  Object.keys(children).forEach((p) => { if (!c2[p]) fold(p); });
  Object.keys(edge).forEach((ch) => { if (!e2[ch]) e2[ch] = edge[ch]; });
  return { children: c2, edge: e2, bays };
}
/* 母卡片内的插槽行（折叠的板卡/主控板）：小 chip，点它开板卡详情，不冒泡到母卡片 */
function baysHtml(aid, o) {
  const bays = (o && o.bays && o.bays[String(aid)]) || [];
  if (!bays.length) return '';
  const unit = (o && o.unit) || '口';
  return '<div class="tp-bays">' + bays.map((b) =>
    `<span class="tp-bay" onclick="event.stopPropagation();showDeviceView(${b.aid})">🔧 ${esc(b.tag)}${b.ports ? ' · ' + b.ports + unit : ''}</span>`
  ).join('') + '</div>';
}
function chainOrient(nodes, links, startAid) {
  const pc = {}, ly = {};
  nodes.forEach((n) => {
    const aid = String(n.asset_id);
    pc[aid] = n.port_count || 0;
    /* 设备层级是类型的客观属性（核心<汇聚<接入<终端），不随用户手选的上下行改变 */
    ly[aid] = topoLayer(n.device_type_name || n.kind || '');
  });
  /* 板卡/主控板继承机箱层级：topoLayer('业务板卡')=3（会被当成终端），但板卡是机箱的一部分，
     它下联的接入交换机仍是「下游」。不继承会把「板卡→接入」错误反向成「接入→板卡」，
     foldBays 就折不出插槽、母设备也补不到顶点。内置边 from=板卡/子、to=机箱/父。 */
  (links || []).forEach((l) => {
    if (l.link_type !== '板卡内置') return;
    const c = String(l.from_asset), p = String(l.to_asset);
    if (ly[c] !== undefined && ly[p] !== undefined) ly[c] = ly[p];
  });
  const parent = {}, children = {}, edge = {};
  /* 2026-12-16 用户定案：「上下联只是相对的，不应该影响拓扑关系」。
     所以 is_uplink 完全不参与定向——它由用户在端口表单手选，选错/两端都选上联会把树弄倒置、
     同一设备被两条边认作子（多父）、链路消失。拓扑关系只由「连线结构 + 设备层级」决定：
       1) 把链路当无向图；2) 每个连通分量从**根**做 BFS；
       3) 根 = 层级最小（核心0<汇聚1<接入2<终端3），同层取编号最小（确定性，与手选上下行无关）；
       4) BFS 树边即父子，回边（成环）自然被丢弃 → 每个节点恰好一个父，不再多父。
     板卡内置边 from=板卡/子、to=机箱/父；板卡层级已继承机箱，BFS 自然把板卡放机箱下。 */
  const adj = {};
  (links || []).forEach((l) => {
    const a = String(l.from_asset), b = String(l.to_asset);
    if (a === b || ly[a] === undefined || ly[b] === undefined) return;
    (adj[a] = adj[a] || []).push({ to: b, l });
    (adj[b] = adj[b] || []).push({ to: a, l });
  });
  const visited = new Set();
  let firstRoot = null;
  /* 节点按 (层级, 编号) 排：先处理高层级设备，保证其所在分量的根是它 */
  Object.keys(ly).sort((a, b) => (ly[a] - ly[b]) || (Number(a) - Number(b))).forEach((seed) => {
    if (visited.has(seed)) return;
    /* 求 seed 所在连通分量 */
    const comp = [], q = [seed]; visited.add(seed);
    while (q.length) {
      const x = q.shift(); comp.push(x);
      (adj[x] || []).forEach((e) => { if (!visited.has(e.to)) { visited.add(e.to); q.push(e.to); } });
    }
    /* 根 = 层级最小、编号最小者 */
    const root = comp.slice().sort((a, b) => (ly[a] - ly[b]) || (Number(a) - Number(b)))[0];
    if (firstRoot === null) firstRoot = root;
    /* BFS 定向：树边 = 父子，回边忽略（成环时不再多父/重复） */
    const seen = new Set([root]); const bq = [root];
    while (bq.length) {
      const x = bq.shift();
      (adj[x] || []).forEach((e) => {
        if (seen.has(e.to)) return;
        seen.add(e.to);
        parent[e.to] = x;
        (children[x] = children[x] || []).push(e.to);
        /* 端口标注沿用原始边的 from/to，供卡片取「本端端口/对端端口」与板卡端口 */
        const l = e.l;
        edge[e.to] = { fromPort: l.from_port_id, toPort: l.to_port_id, linkType: l.link_type,
          fromAsset: l.from_asset, toAsset: l.to_asset, fromPortNo: l.from_port_no, toPortNo: l.to_port_no };
        bq.push(e.to);
      });
    }
  });
  const root = firstRoot !== null ? firstRoot : (String(startAid) || Object.keys(pc)[0]);
  return { root, parent, children, edge };
}
/* 递归渲染设备节点 + 子链路（NetBox 风格：设备卡片标出上联口/下联口端口号）。
   visited 沿当前路径去重：端口互指可构成设备级环（A-B-C-A），成环时截断，
   否则无限递归卡死浏览器（上线审查 A1 修复）。 */
/* 单张拓扑卡片：完整链路标注（peerLine）+ tp-node（tag/类型/位置/bays/徽章）。
   showDown：true 时在卡片内渲染下联口 chip 行——仅旧分层图用；
   树形全网拓扑 2026-12-11 起**不再渲染卡片内端口**（用户「拓扑图内交换机卡片内的端口也不用渲染了」），
   端口对信息由各子卡片的完整链路标注「本端tag*端口X>对端tag*端口Y」承担——父卡的下联口数
   已在各子标注里逐条列出，卡片内 chip 行纯属重复，去掉后卡片更矮更干净、不再被端口行撑高。
   o.nodeMap 用于取父设备名（完整链路标注）。 */
function topoCardHtml(n, children, edge, o, opts) {
  opts = opts || {};
  const unit = (o && o.unit) || '口', upL = (o && o.up) || '上联口', downL = (o && o.down) || '下联口';
  const aid = String(n.asset_id);
  const pe = edge[aid];
  const upPort = pe ? ((String(pe.fromAsset) === aid) ? pe.fromPortNo : pe.toPortNo) : '';
  const parentPort = pe ? ((String(pe.fromAsset) === aid) ? pe.toPortNo : pe.fromPortNo) : '';
  const parentAid = pe ? ((String(pe.fromAsset) === aid) ? String(pe.toAsset) : String(pe.fromAsset)) : '';
  const parentTag = (parentAid && o && o.nodeMap && o.nodeMap[parentAid]) ? (o.nodeMap[parentAid].asset_tag || ('#' + parentAid)) : '';
  /* 板卡折叠提升：父端显示「板卡名」而非母设备名，端口显示板卡上的端口
     （汇聚交换机 → 框架式核心交换机：标出 核心交换机-卡2 端口1）。 */
  const parentLabel = (pe && pe.bayTag) ? pe.bayTag : parentTag;
  const peerPort = (pe && pe.bayTag) ? (pe.bayPort || parentPort) : parentPort;
  /* 对端标注：只标「本机端口 ➡️ 父设备 端口」，不再重复本机 tag（卡片标题已是 tag）。
     2026-12-11 缩短：原样把 tag 拼在开头让卡片被撑得很长（最宽一行的元凶）。 */
  /* 2026-12-15 用户定格式：本端设备*端口X > 对端设备*端口Y（含两端 tag）。
     CSS .tp-tcell .tp-peer 允许换行，不会把卡片撑成长条。 */
  const peerLine = (peerPort && upPort)
    ? `<div class="tp-peer">${esc(n.asset_tag || ('#' + n.asset_id))}*端口${esc(upPort)}>${esc(parentLabel)}*端口${esc(peerPort)}</div>`
    : '';
  /* 2026-12-15 用户「网桥只需要在对应设备的卡片上渲染一个网桥图标即可」：
     不再插入虚拟网桥卡 + 虚线，改为卡片右上角一个「📡 桥」角标（与系统图同口径）。
     o.aById 取完整资产（trace 节点不含 via_bridge）。 */
  const full = (o && o.aById && o.aById.get) ? o.aById.get(aid) : null;
  const downPorts = (children[aid] || []).map((c) => {
    const e = edge[c]; if (!e) return '';
    return (String(e.fromAsset) === aid) ? e.fromPortNo : e.toPortNo;
  }).filter(Boolean);
  const portCount = n.port_count || 0;
  return peerLine + `<div class="tp-node ${opts.isStart ? 'start' : ''}" onclick="showDeviceView(${n.asset_id})" role="button" tabindex="0">
    ${tpBridgeBadge(full)}
    <div class="tp-tag">${esc(n.asset_tag || ('#' + n.asset_id))}</div>
    <div class="tp-sub muted">${esc(n.device_type_name || '')}${n.ip_address ? ' · ' + esc(n.ip_address) : ''}${portCount ? ' · ' + portCount + ' ' + unit : ''}</div>
    ${topoLocLine(n, o)}
    ${opts.showDown ? ifaceHtml('down', downL, downPorts) : ''}
    ${baysHtml(aid, o)}
    ${chainClickBadge(n, opts.clickAid || opts.startAid || 0, opts.startPortNo || '', unit)}${chainPeerBadge(opts.isStart)}</div>`;
}
function chainNodeHtml(aid, nodeMap, children, edge, startAid, startPortId, startPortNo, depth, visited, opt) {
  if (visited && visited.has(String(aid))) return '';
  const n = nodeMap[aid]; if (!n) return '';
  if (visited) visited.add(String(aid));
  const o = opt || {};
  const unit = o.unit || '口', upL = o.up || '上联口', downL = o.down || '下联口';
  const isStart = String(n.asset_id) === String(startAid);
  /* 2026-12-15：真实网桥资产不再渲染一对虚拟卡 + 虚线，统一走普通卡片（卡片内由 tpBridgeBadge 标网桥） */
  const portCount = n.port_count || 0;
  const pe = edge[aid];   /* 本设备→父的边 */
  const downKids = children[aid] || [];
  /* 每个下联端口一个桩（.tp-pno），桩正下方直连线到对应子设备——
     线从「端口」出来，而不是全部从卡片底边的水平总线分叉。 */
  const downPorts = downKids.map((c) => {
    const e = edge[c]; if (!e) return '';
    return (String(e.fromAsset) === String(n.asset_id)) ? e.fromPortNo : e.toPortNo;
  });
  const card = topoCardHtml(n, children, edge, Object.assign({}, o, { nodeMap }), { isStart, startAid, startPortNo });
  const kids = downKids.length ? `<div class="tp-ports" style="--n:${downKids.length}">` + downKids.map((c, i) => {
    const e = edge[c] || {};
    const lab = edgeLabHtml(e);
    /* 2026-12-15：经网桥接入的摄像头只在自己卡片上显示角标，不再插网桥卡+虚线 */
    const stub = downPorts[i] ? `<span class="tp-pno">${esc(downPorts[i])}</span>` : '';
    return `<div class="tp-port-col">${stub}<div class="tp-edge-label muted">${lab}</div><div class="tp-edge-line"></div>${chainNodeHtml(String(c), nodeMap, children, edge, startAid, startPortId, startPortNo, depth + 1, visited, o)}</div>`;
  }).join('') + '</div>' : '';
  return `<div class="tp-level">${card}${kids}</div>`;
}

/* ============================================================
 * 系统图（默认落地页）
 * ============================================================ */
async function renderSysHome() {
  const gen = viewGen;
  view().innerHTML = '<div class="sd-wrap"><h2>🗺 系统图</h2><div id="sd-body"></div></div>';
  await Promise.all(['buildings', 'floors', 'locations', 'systems', 'models', 'manufacturers', 'device_types'].map((n) => loadRef(n)));
  const box = $('#sd-body'); if (!box || gen !== viewGen) return;
  const blds = refs.buildings || [];
  if (!blds.length) {
    box.innerHTML = '<div class="empty">暂无楼栋。请到「设置 → 楼栋」添加，或「数据导入」。</div>';
    return;
  }
  let h = '<div class="sd-toolbar"><label>楼栋：</label><select id="sd-bld" onchange="sysSelectBuilding(this.value)">' +
    '<option value="">📌 未归属设备（无安装位置）</option>' +
    blds.map((b) => `<option value="${b.id}">${esc(b.name)}</option>`).join('') + '</select>' +
    '<button class="btn primary" id="sd-addmenu" onclick="sysBldMenu()">＋ 添加</button>' +
    '<button class="btn" onclick="go(\'assets\')">数据台账</button>' +
    `<button class="btn" id="sd-fold" onclick="sysToggleFold()" title="把连续的相同楼层（如 27-37 层都是同一个设备）折叠成一行">⧉ 折叠相同楼层：${sysCollapseOn ? '开' : '关'}</button></div><div id="sd-diagram"></div>`;
  box.innerHTML = h;
  /* 恢复上次选中的楼栋；若该楼栋已被删除（如级联删项目），重置并自动选第一栋剩余楼栋，
     避免系统图因陈旧 buildingId 而空白。
     例外：显式选了「未归属设备」（ctx.showUnowned）时保持，不被默认楼栋覆盖。 */
  const wantUnowned = !!ctx.showUnowned;
  let bid = wantUnowned ? 0 : ctx.buildingId;
  if (bid && !blds.some((b) => String(b.id) === String(bid))) bid = 0;
  if (!bid && !wantUnowned && blds.length) bid = blds[0].id;
  ctx.showUnowned = !bid && wantUnowned;
  if (bid) {
    ctx.buildingId = bid;
    const sel = $('#sd-bld'); if (sel) sel.value = String(bid);
    sysSelectBuilding(bid);
  } else if (ctx.showUnowned) {
    ctx.buildingId = 0;
    const sel = $('#sd-bld'); if (sel) sel.value = '';
    sysSelectBuilding(0);
  }
}
/* 统计页「未归属」卡片/行 → 系统图的未归属设备视图 */
function goBuildingUnowned() {
  ctx.showUnowned = true;
  ctx.topoFocus = null;
  go('sysdiagram');
}
async function sysSelectBuilding(bid) {
  const n = parseInt(bid, 10) || 0;
  ctx.showUnowned = !n;          /* 楼栋下拉第一项 = 「未归属设备」视图 */
  ctx.buildingId = n;
  const box = $('#sd-diagram'); if (!box) return;
  const ab = $('#sd-addmenu'); if (ab) ab.disabled = !n;   /* 未归属视图/未选楼栋时禁用「＋ 添加」 */
  box.innerHTML = '<div class="skeleton-wrap"><div class="skeleton-line"></div><div class="skeleton-line"></div><div class="skeleton-line short"></div><div class="skeleton-line"></div></div>';
  await renderSysDiagram(ctx.buildingId);
}

/* ---------- 楼栋级「＋ 添加」：任意节点插入容器/设备（方案 A 灵活挂载） ---------- */
/* 系统图工具栏「＋ 添加」下拉：在当前楼栋插入 设备/机柜/箱体/楼层。
   设备/机柜/箱体自动落到该楼栋首个楼层+位置（无则建「未分区」），
   保证系统图能显示——用户不必先建楼层再建位置。 */
function sysBldMenu() {
  const bid = ctx.buildingId;
  if (!bid) { toast('请先选择楼栋', 'error'); return; }
  const bld = (refs.buildings || []).find((b) => String(b.id) === String(bid));
  const body = `<div class="floor-menu"><p class="muted">在「${esc(bld ? bld.name : '')}」添加：</p>
    <button class="btn primary" data-fn="bldAddDev">设备</button>
    <button class="btn" data-fn="bldAddCab">机柜</button>
    <button class="btn" data-fn="bldAddBox">箱体</button>
    <button class="btn" data-fn="bldAddFloor">楼层</button></div>`;
  showModal('添加到 ' + (bld ? bld.name : ''), body, null, {
    cancelText: '关闭',
    afterOpen: () => {
      const box = $('#modal-body'); if (!box) return;
      box.onclick = (e) => {
        const b = e.target.closest('[data-fn]'); if (!b || !b.dataset.fn) return;
        const fn = window[b.dataset.fn];
        if (typeof fn === 'function') fn(bid);
      };
    },
  });
}
/* 该楼栋首个楼层+位置（无则建「未分区」），返回位置 id */
async function ensureBldLoc(bid) {
  let fl = (refs.floors || []).find((x) => String(x.building_id) === String(bid));
  if (!fl) {
    fl = await apiPost('/api/floors', { name: '未分区', building_id: bid });
    await loadRef('floors', true);
  }
  let loc = (refs.locations || []).find((x) => String(x.floor_id) === String(fl.id));
  if (!loc) {
    loc = await apiPost('/api/locations', { name: '未分区', floor_id: fl.id });
    await loadRef('locations', true);
  }
  return loc.id;
}
/* 楼栋级插入：设备（kind=device 模型） */
async function bldAddDev(bid) {
  closeModal();
  const locId = await ensureBldLoc(bid);
  await assetForm(null, { location_id: locId }, 'device');
}
/* 楼栋级插入：机柜（cabinets 表实体） */
async function bldAddCab(bid) {
  closeModal();
  const locId = await ensureBldLoc(bid);
  await renderEntityForm('cabinets', null, { location_id: locId });
}
/* 楼栋级插入：箱体（kind=panel 模型） */
async function bldAddBox(bid) {
  closeModal();
  const locId = await ensureBldLoc(bid);
  await assetForm(null, { location_id: locId }, 'panel');
}
/* 楼栋级插入：楼层（复用 floorAddFloor） */
function bldAddFloor(bid) {
  closeModal();
  floorAddFloor(bid);
}

/* 从资产标签解析楼栋+楼层：THWTJ-S5735-BQ1D-38F-24POE → 1D / 38F */
function parseAssetTagFloor(tag) {
  const t = String(tag || '');
  const m = /-BQ(\d+D)-([A-Za-z0-9]+F)-/.exec(t) || /-NQ([A-Za-z0-9]+D)-([A-Za-z0-9]+F)-/.exec(t);
  if (m) return { bld: m[1], floor: normalizeFloor(m[2]) };
  return null;
}
function normalizeFloor(token) {
  const t = String(token || '').trim().toUpperCase();
  if (t === 'JF' || t === 'JC') return '夹层';
  if (/SHANGYE/.test(t)) return '商业' + (t.match(/\d+/) || [''])[0] + 'F';
  return t.replace('SHANGYE', '商业');
}
/* 楼层序号：阿拉伯数字优先，中文数字兜底（一…九、十、二十、三十七、一百…）。
   线上楼层叫「负一层/负二层/37层」——不带数字的中文楼层若一律 n=0，
   系统图倒序后整栋顺序会颠倒（屋顶沉底、负二层顶到最上）。 */
const CN_DIGIT = { '一': 1, '二': 2, '两': 2, '三': 3, '四': 4, '五': 5, '六': 6, '七': 7, '八': 8, '九': 9 };
function floorNum(f) {
  const t = String(f || '').replace(/[^0-9一二三四五六七八九十两百]/g, '');
  if (!t) return 0;
  const m = /^(\d+)/.exec(t);
  if (m) return parseInt(m[1], 10);
  if (!/^[一二三四五六七八九十两百]+$/.test(t)) return 0;
  let n = 0, unit = 0;
  for (let i = 0; i < t.length; i++) {
    const c = t[i];
    if (c === '十') { n += (unit || 1) * 10; unit = 0; }
    else if (c === '百') { n += (unit || 1) * 100; unit = 0; }
    else unit = CN_DIGIT[c];
  }
  return n + unit;
}
/* 楼层名归一到「系统主数据」的楼层名：系统图以主数据楼层的 name 为唯一行键，
   设备后录入时 tag/位置名写法可能不同（38F / 38层 / B1F / 负一层），必须收敛到主数据，
   否则同一层会拆成两行（空的「38层」+ 有设备的「38F」），即「幽灵楼层行」。
   匹配顺序：精确原名 → 归一化名精确 → 数值相等（floorNum）。都不匹配才用归一化名兜底建行。 */
function canonFloorName(raw, buildingId) {
  const norm = normalizeFloor(raw);
  const floors = (refs.floors || []).filter((f) => String(f.building_id) === String(buildingId));
  if (!floors.length) return norm;
  const hit = floors.find((f) => f.name === raw || f.name === norm) ||
              floors.find((f) => normalizeFloor(f.name) === norm) ||
              floors.find((f) => { const a = floorNum(f.name), b = floorNum(norm); return a > 0 && a === b; });
  return hit ? hit.name : norm;
}
function floorOrder(f) {
  // 楼层排序：地下(B/负/地下) → 夹层 → 商业 → 数字由低到高 → 屋顶/屋面（建筑剖面最高层）
  // 系统图从上到下=高到低（渲染时倒序）；地下层用 -深度 做键，倒序后「负一层」正好在「负二层」之上。
  const n = floorNum(f);
  if (/屋顶|屋面|天台/.test(f) || /^RF\b/i.test(f)) return { g: 4, n: n };
  if (/B\d/i.test(f) || /负|地下/.test(f)) return { g: 0, n: -(n || 1) };
  if (/夹层/.test(f)) return { g: 1, n: 0 };
  if (/商业/.test(f)) return { g: 2, n: n };
  return { g: 3, n: n };
}
/* 文字列表（统计页楼层分布）专用：地下层按深度由浅到深（负一层 在 负二层 之前），
   其余与 cmpFloor 同序。竖向剖面（系统图）仍用 cmpFloor。 */
function cmpFloorList(a, b) {
  const A = floorOrder(a), B = floorOrder(b);
  if (A.g !== B.g) return A.g - B.g;
  if (A.g === 0) return (-A.n) - (-B.n);
  return A.n - B.n;
}
function cmpFloor(a, b) {
  const A = floorOrder(a), B = floorOrder(b);
  return (A.g - B.g) || (A.n - B.n);
}
/* ---------- 系统图图标：柜内/柜外形态 + 摄像机枪机/半球 ---------- */
/* 是否已在真实机柜上架（cabinet_id 指向存在的机柜）。cabs 不传时现取 refs。 */
function inRealCabinet(a, cabs) {
  const list = cabs || (refs.cabinets || []);
  const ids = new Set(list.map((c) => String(c.id)));
  return !!a.cabinet_id && ids.has(String(a.cabinet_id));
}
/* 设备是否在「柜内」（机柜/弱电箱/配电箱等容器资产里）：
   看自己的 cabinet_id 或所在容器的 cabinet_id。系统图据此换成 19" 上架形态图标。 */
function isInCabinet(a, assetsById, cabs) {
  if (inRealCabinet(a, cabs)) return true;
  const p = a.parent_asset_id;
  if (!p || !assetsById) return false;
  const pa = assetsById.get(String(p));
  if (!pa) return false;
  return inRealCabinet(pa, cabs) || isContainerAsset(pa);
}
/* 摄像机形态：枪机（筒型/枪式）与半球（吸顶）是两种完全不同的安装形态，图标必须分开。
   识别口径：设备分类名 → 型号名 → 资产编号；都不带特征字时按半球（吸顶最常见）。
   「球机」是云台球机，形态是第三类，不当成半球画。 */
function camFormKey(a) {
  const m = (refs.models || []).find((x) => String(x.id) === String(a.model_id));
  const src = [String(a.device_type_name || ''), String(m && m.name || ''), String(a.asset_tag || '')].join('|');
  if (/枪机|枪式|筒型|枪型|枪形|BULLET/i.test(src)) return 'camera_bullet';
  if (/半球|吸顶|DOME/i.test(src)) return 'camera_dome';
  return 'camera_dome';
}
/* 楼栋名规范化：1栋→1D；系统图/统计页共用 */
function bkey(s) {
  return String(s || '').replace(/^南区|^北区/, '').replace(/([0-9]+)栋/, '$1D').toUpperCase();
}
/* 设备在系统图里的归属（楼栋+楼层）。
   优先用数据库真实关联（location_id→floor_id→floor→building），
   字符串解析（位置名 -XXF 后缀 / tag 前缀）仅作回退。
   修复：机柜/设备位置名不含楼层后缀时不再"丢失"在系统图。 */
function assetSysLocation(a) {
  const byTag = parseAssetTagFloor(a.asset_tag);
  const locName = a.location_name || refName('locations', a.location_id) || '';
  /* ① 数据库关联：location → floor → building（最可靠） */
  const loc = (refs.locations || []).find((x) => String(x.id) === String(a.location_id));
  const fl = loc && loc.floor_id ? (refs.floors || []).find((x) => String(x.id) === String(loc.floor_id)) : null;
  const bldObj = fl && fl.building_id ? (refs.buildings || []).find((x) => String(x.id) === String(fl.building_id)) : null;
  /* ② 字符串解析回退（位置名 -XXF 后缀 / tag 前缀） */
  const mLoc = /-([A-Za-z0-9]+F|夹层|商业\d+F)$/.exec(locName);
  const mLocBld = /^(?:南区|北区)?([A-Za-z0-9]+D)/.exec(locName);
  const floor = (fl ? normalizeFloor(fl.name) : null) || (mLoc ? normalizeFloor(mLoc[1]) : null) || (byTag ? byTag.floor : null);
  const bld = bldObj ? bkey(bldObj.name) : (byTag ? bkey(byTag.bld) : (mLocBld ? bkey(mLocBld[1]) : null));
  return { bld, floor, locName };
}
/* 位置 → 楼栋 id（位置悬空/楼层悬空时返回 0）。供系统图与统计页共用。 */
function locBldId(locId) {
  const loc = (refs.locations || []).find((x) => String(x.id) === String(locId));
  if (!loc) return 0;
  const fl = loc.floor_id ? (refs.floors || []).find((x) => String(x.id) === String(loc.floor_id)) : null;
  return Number(fl && fl.building_id) || 0;
}
/* 设备的归属楼栋 id（口径唯一实现，系统图与统计页共用）。
   顺序：自有位置 → 所属机柜 → 所在容器 → 编号解析；都解析不出 = 未归属(0)。
   assetsById 可选：传了才能走「所在容器」回退（容器=机柜/箱体资产）。 */
function assetBldId(a, assetsById) {
  const bid = locBldId(a.location_id);
  if (bid) return bid;
  if (a.cabinet_id) {
    const cb = (refs.cabinets || []).find((c) => String(c.id) === String(a.cabinet_id));
    if (cb) return locBldId(cb.location_id);
  }
  if (assetsById && a.parent_asset_id) {
    const p = assetsById.get ? assetsById.get(String(a.parent_asset_id)) : null;
    if (p) return assetBldId(p, assetsById);
  }
  const info = assetSysLocation(a);
  if (info.bld) {
    const b = (refs.buildings || []).find((x) => bkey(x.name) === info.bld);
    if (b) return Number(b.id);
  }
  return 0;
}
/* 系统图布局常量：LINE_H=单行行高；PER_LINE=每行设备数上限（超出换行）；
   LOC_* = 安装位置块：HEAD_H=标题栏高、PAD=块内边距、GAP=块间距。
   ICON_W/H=设备图标框（加宽容纳标签自动换行）；CAB_W=机柜块宽。 */
const SYS_LINE_H = 100, SYS_PER_LINE = 6, SYS_ICON_W = 96, SYS_ICON_H = 82, SYS_GAP = 10, SYS_CAB_W = 72;
/* 「占 N U」角标：模型 rack_height>1 时标在设备块右下角。
   系统图是等大小图标网格（换行/行高按固定尺寸算），不能按 U 高度改块高，
   真实占位看「机柜 U 位图」—— 那里按 rh×UH 跨 N 格。角标只负责别漏掉高度信息。 */
function uHeightBadge(a, x, y) {
  const rh = Math.max(1, Number(a && a.model_rack_height) || 1);
  if (rh <= 1) return '';
  const bx = x + SYS_ICON_W - 28, by = y + SYS_ICON_H - 15;
  return `<rect x="${bx}" y="${by}" width="26" height="13" rx="3" fill="#1e293b" stroke="#3b82f6" stroke-width="0.8"/>
    <text x="${bx + 13}" y="${by + 9.5}" fill="#93c5fd" font-size="8" text-anchor="middle">${rh}U</text>`;
}
/* 网桥角标：摄像头「使用网桥」→ 图标右上角蓝圆「桥」字（系统图区分经网桥接入的摄像头） */
function viaBridgeBadge(a, x, y) {
  if (!viaBridgeOn(a) || !isCameraAsset(a)) return '';
  const bx = x + SYS_ICON_W - 8, by = y + 30;
  return `<circle cx="${bx}" cy="${by}" r="9" fill="#0ea5e9"/><text x="${bx}" y="${by + 3.5}" fill="#08101f" font-size="8" font-weight="bold" text-anchor="middle">桥</text>`;
}
const SYS_LOC_HEAD_H = 20, SYS_LOC_PAD = 8, SYS_LOC_GAP = 16;
/* 渲染机柜块序列（位置块内右侧）。cabH=块高、y0=顶部。点击打开机柜视图。
   折叠行里的机柜用 `_count`（区间内同名机柜台数）与 `_run`（点它展开区间）。 */
function cabBlocksHtml(cabs, assets, x0, y0, cabH) {
  let s = '';
  (cabs || []).forEach((cb, ci) => {
    const cx = x0 + ci * (SYS_CAB_W + SYS_GAP);
    const cN = (cb._count != null) ? cb._count
      : (assets || []).filter((a) => String(a.cabinet_id) === String(cb.id)).length;
    const gAttr = cb._run ? `data-run="${esc(cb._run)}"` : `data-cab="${cb.id}"`;
    s += `<g class="sd-cabblk${cb._run ? ' sd-agg' : ''}" role="button" tabindex="0" aria-label="机柜${esc(cb.name)}" ${gAttr}>
      <rect x="${cx}" y="${y0}" width="${SYS_CAB_W}" height="${cabH}" rx="4" fill="#0d1326" stroke="#7fd1a0" stroke-width="1.5"/>
      <line x1="${cx + 6}" y1="${y0 + cabH/3}" x2="${cx + SYS_CAB_W - 6}" y2="${y0 + cabH/3}" stroke="#1e2a44" stroke-width="1"/>
      <line x1="${cx + 6}" y1="${y0 + 2*cabH/3}" x2="${cx + SYS_CAB_W - 6}" y2="${y0 + 2*cabH/3}" stroke="#1e2a44" stroke-width="1"/>
      <text x="${cx + SYS_CAB_W/2}" y="${y0 + 14}" fill="#7fd1a0" font-size="8" text-anchor="middle">${cN}台</text>
      ${svgWrapTextCenter(cb.name, cx + SYS_CAB_W/2, y0 + cabH - 18, SYS_CAB_W - 4, 9, '#e2e8f0', 11)}
    </g>`;
  });
  return s;
}
/* 渲染一簇设备图标（自动换行 perLine 个/行）。返回 {html, cols, lines} */
function sysDevBlocks(items, containerCount, x0, y0, perLine, assetsById, cabList) {
  let html = '';
  let cols = 0;
  items.forEach((it, gi) => {
    const lineIdx = Math.floor(gi / perLine);
    const colIdx = gi % perLine;
    const x = x0 + colIdx * (SYS_ICON_W + SYS_GAP);
    const cy = y0 + lineIdx * SYS_LINE_H;
    cols = Math.max(cols, colIdx + 1);
    const a = it.a;
    const color = sysColor(a.system_id);
    /* 柜内形态：设备已在机柜/容器里（上架或装在箱体）时换 19" 上架图标，柜外的立式形态不变 */
    const inCab = isInCabinet(a, assetsById, cabList);
    const icon = modelIconKey(a);
    /* 折叠行聚合卡片：it.label=「名称 ×N」，点击=展开区间（不打开单台）；普通卡片照旧 */
    const agg = it.runKey ? true : false;
    const tag = (it.label != null) ? it.label : String(a.asset_tag || ('#' + a.id)).replace(/^THWTJ-/, '');
    /* 仅容器（机柜/箱体）右上角标注柜内设备数；非容器单独渲染不再叠数量角标 */
    const cabN = (it.cabN != null) ? it.cabN : (it.isCab ? (containerCount[a.id] || 0) : 0);
    const cabBadge = cabN > 0 ? `<circle cx="${x + SYS_ICON_W - 8}" cy="${cy + 10}" r="9" fill="#0ea5e9"/><text x="${x + SYS_ICON_W - 8}" y="${cy + 14}" fill="#08101f" font-size="11" font-weight="bold" text-anchor="middle">${cabN}</text>` : '';
    /* 图标放大 1.45 倍（框加宽后留白充足），绕图标中心缩放 */
    const icx = x + SYS_ICON_W / 2, icy = cy + 20, S = 1.45;
    /* 折叠行：行标签只剩区间「24-37」，每张卡末行标「楼层·安装位置」（占 IP 行位置） */
    const locLine = it.locLine ? svgWrapTextCenter(it.locLine, icx, cy + 72, SYS_ICON_W - 6, 8, '#93c5fd', 8) : '';
    const ipLine = (!it.locLine && !agg && a.ip_address) ? svgWrapTextCenter(a.ip_address, icx, cy + 72, SYS_ICON_W - 6, 8, '#7fd1a0', 9) : '';
    const act = agg
      ? `data-run="${esc(it.runKey)}" aria-label="${esc(tag)}（${it.count}台，点击展开该楼层区间）"`
      : `data-id="${a.id}" onmouseover="sdHover(event, ${a.id})" onmousemove="sdMove(event)" onmouseout="sdHide()"
        onclick="sdClick(${a.id})" ondblclick="sdDbl(${a.id})"
        onkeydown="if(event.key==='Enter'){sdClick(${a.id})}" aria-label="${esc(a.asset_tag)}${it.locLine ? '（' + esc(it.locLine) + '）' : ''}"`;
    html += `<g class="sd-dev${agg ? ' sd-agg' : ''}" tabindex="0" role="button"
        ${act}
        >
        <rect x="${x}" y="${cy}" width="${SYS_ICON_W}" height="${SYS_ICON_H}" rx="5" fill="#111a2e" stroke="${color}" stroke-width="1.5"/>
        <g transform="translate(${icx * (1 - S)} ${icy * (1 - S)}) scale(${S})">${devIconSvg(icon, icx, icy, color, inCab)}</g>
        ${svgWrapTextCenter(tag, icx, cy + 52, SYS_ICON_W - 6, 9, '#cbd5e1', 11)}
        ${ipLine}
        ${locLine}
        ${uHeightBadge(a, x, cy)}
        ${viaBridgeBadge(a, x, cy)}
        ${cabBadge}
      </g>`;
  });
  return { html, cols, lines: Math.max(1, Math.ceil(items.length / perLine)) };
}
/* 系统图图例：系统（色块+台数）与形态（图标+台数）两行。
   形态按「这一张图上实际用到的图标」统计，柜内形态单列——枪机/半球、柜内 PDU 在图例里也分得开。 */
function sysLegendHtml(sysIds, sysCount, scopeList, allAssets) {
  const ids = sysIds || [];
  /* 形态统计口径必须跟系统行一致：只数**当前系统图内**的设备（scopeList），
     不能拿全库 assets 数——否则每栋图的形态都变成全库台数（线上：1D 图里交换机×189=全库）。 */
  const list = scopeList || [];
  const full = allAssets || list;
  const sys = ids.map((sid) =>
    `<span class="sd-lg"><i style="background:${sysColor(sid)}"></i>${esc(Number(sid) === 0 ? '未分配系统' : refName('systems', sid))}<span class="sd-lg-n">×${sysCount[sid]}</span></span>`).join('');
  const cnt = {};
  const byId = new Map(full.map((a) => [String(a.id), a]));
  const idSet = new Set(ids.map((x) => String(x)));
  /* 网桥按「对」计入形态行（网桥成对使用）：真实网桥资产 is_bridge=1 两台=一对；
     勾「使用网桥」的摄像头每台代表一对桥接链路（发射端+接收端），每台按 1 对计。
     真实网桥不按模型形态重复计数（归入网桥项），摄像头仍照常计枪机/半球。 */
  let bridgeUnits = 0, viaPairs = 0;
  list.forEach((a) => {
    const sid = String(a.system_id || 0);
    if (idSet.size && !idSet.has(sid)) return;
    if (isBridgeAsset(a)) { bridgeUnits++; return; }
    if (viaBridgeOn(a)) viaPairs++;
    /* 形态 key = 图标 key + 柜内外（'#1' 后缀）。
       仅当该形态有独立 rack_ 标签（PDU/枪机/半球 → 柜内单列）时才分两列；
       否则柜内柜外图标与名称都相同，分列只会产生两条同名行（如「交换机×1」×2），
       应合并成一个真实台数（如「交换机×2」）。 */
    const base = modelIconKey(a);
    const inCab = isInCabinet(a, byId, refs.cabinets);
    const key = (inCab && ICON_LABEL['rack_' + base]) ? base + '#1' : base;
    cnt[key] = (cnt[key] || 0) + 1;
  });
  const bridgeN = Math.ceil(bridgeUnits / 2) + viaPairs;
  if (bridgeN) cnt.bridge = bridgeN;
  const forms = Object.keys(cnt).sort((x, y) => cnt[y] - cnt[x]).map((key) => {
    const inCab = key.endsWith('#1');
    const base = inCab ? key.slice(0, -2) : key;
    const name = ICON_LABEL[(inCab ? 'rack_' : '') + base] || ICON_LABEL[base] || base;
    /* 网桥显示「×N 对」（成对），其余形态仍「×N」台/个 */
    const n = base === 'bridge' ? `×${cnt[key]} 对` : `×${cnt[key]}`;
    return `<span class="sd-lg sd-lg-ic"><span class="sd-lg-ib">${legendIconSvg(base, '#9fb3d1')}</span>${esc(name)}<span class="sd-lg-icn">${n}</span></span>`;
  }).join('');
  return `<div class="sd-legend"><span class="muted">系统：</span>${sys}</div>` +
    (forms ? `<div class="sd-legend"><span class="muted">形态：</span>${forms}</div>` : '');
}
async function renderSysDiagram(buildingId) {
  const g = ++diagramGen;                 /* 楼栋切换/重绘代次：作废在途的旧楼栋图 */
  const gen = viewGen;
  const bld = (refs.buildings || []).find((b) => String(b.id) === String(buildingId));
  const [assets, cabs] = await Promise.all([getAssetsCached(), apiGet('/api/cabinets?limit=100000').catch(() => [])]);
  const box = $('#sd-diagram'); if (!box || gen !== viewGen || g !== diagramGen) return;
  /* 配线架/理线架不进系统图（2026-12-10）：无源附件，图上只占位无逻辑连接。
     S = 系统图渲染口径（排除这两类）；assetById 仍用全量（父链回退可指向机柜/箱体）。 */
  const S = (assets || []).filter((a) => !isCableRack(a));

  // 按楼层分组：先取该楼栋主数据楼层（即使无设备也可点击添加），再叠加设备解析
  const floorsMap = {};   // floorName -> [asset...]
  const bldName = bld ? bld.name : '';
  const isUnownedView = !Number(buildingId);   /* 楼栋下拉=「未归属设备」：不画楼栋图，只画未归属设备 */
  (refs.floors || []).filter((f) => String(f.building_id) === String(buildingId))
    .forEach((f) => { if (f.name && !floorsMap[f.name]) floorsMap[f.name] = []; });
  const unplaced = [];
  const unowned = [];    /* 归属不到任何楼栋的设备：只在「未归属设备」视图出现 */
  /* 柜内设备数：parent_asset_id → 数量（机柜 SVG 显示柜内几台）。
     仅统计指向**真实存在**的容器资产的 parent；孤儿 parent（如误填模型ID）视为柜外，单独渲染。 */
  const assetIds = new Set((assets || []).map((a) => a.id));
  const hasRealParent = (a) => !!a.parent_asset_id && assetIds.has(Number(a.parent_asset_id));
  /* cabinet_id 指向真实机柜的设备：不单独渲染楼层图标，计入所属机柜块台数（「上架」语义） */
  const cabIds = new Set((cabs || []).map((c) => String(c.id)));
  const inRealCabinet = (a) => !!a.cabinet_id && cabIds.has(String(a.cabinet_id));
  /* 设备在系统图里的归属楼栋：与统计页同一实现（assetBldId + 资产表做容器回退） */
  const assetById = new Map((assets || []).map((a) => [String(a.id), a]));
  const assetBld = (a) => assetBldId(a, assetById);
  const containerCount = {};
  S.forEach((a) => {
    if (hasRealParent(a)) containerCount[a.parent_asset_id] = (containerCount[a.parent_asset_id] || 0) + 1;
  });
  S.forEach((a) => {
    /* 柜内设备（parent 指向真实容器，或上架到真实机柜）不单独渲染，计入机柜 badge/台数；孤儿单独渲染 */
    if (hasRealParent(a) || inRealCabinet(a)) return;
    const info = assetSysLocation(a);
    /* 楼栋过滤：归属楼栋必须**等于**当前楼栋。
       解析不出楼栋的设备（无位置、位置/楼层悬空、tag 无楼栋信息）不再「默认归本栋」，
       否则它们会在**每一个**楼栋的图上重复出现（线上 29 台设备串进全部 22 栋）。
       buildingId=0 表示「未归属设备」视图，其余归 unowned。 */
    const bid = assetBld(a);
    if (bid && bid !== Number(buildingId)) return;
    if (!bid) { if (!Number(buildingId)) { unowned.push(a); } return; }
    if (!info.floor) { unplaced.push(a); return; }
    /* 设备名后录：tag/位置名写法可能不同（38F vs 38层），收敛到系统主数据楼层名，
       避免同一层拆成空的「38层」行 + 有设备的「38F」行（幽灵楼层行）。 */
    const floorKey = canonFloorName(info.floor, buildingId);
    (floorsMap[floorKey] = floorsMap[floorKey] || []).push(a);
  });
  /* 机柜按楼层分组（location→floor→building）；孤儿位置机柜单独列（仍可管理）。
     关键：归属解析出**其他楼栋**的机柜必须整栋剔除——不能掉进「未定位机柜」行，
     否则每个楼栋的图上都会出现别栋的机柜（线上反馈：消控室机柜漏到其他栋）。
     只有「确实没有位置/位置悬空/位置无楼层」的才进 orphanCabs。 */
  const floorCabs = {};   // floorName -> [cabinet]
  const orphanCabs = [];
  const cabList = cabs || [];
  const locOf = (cb) => (refs.locations || []).find((x) => String(x.id) === String(cb.location_id));
  cabList.forEach((cb) => {
    const bid = locBldId(cb.location_id);
    if (bid && bid !== Number(buildingId)) return;   /* 其他楼栋的机柜 → 不出现在本栋图上 */
    /* 解析不出楼栋的机柜（无位置/位置悬空）不再复制到每一栋，只在「未归属设备」视图列 */
    if (!bid) { if (!Number(buildingId)) orphanCabs.push(cb); return; }
    const loc = locOf(cb);
    const fl = loc && loc.floor_id ? (refs.floors || []).find((x) => String(x.id) === String(loc.floor_id)) : null;
    if (fl && fl.name) (floorCabs[fl.name] = floorCabs[fl.name] || []).push(cb);
    else orphanCabs.push(cb);
  });

  const floorNames = Object.keys(floorsMap).sort(cmpFloor).reverse();
  /* 竖向=建筑剖面：从上到下=楼层由高到低（屋顶 → 普通层降序 → 商业 → 夹层 → 地下，
     地下按深度倒序 → 负一层 在 负二层 之上）。统计页文字列表另用 cmpFloorList（负一在负二前）。 */
  if (!floorNames.length && !unplaced.length && !unowned.length && !orphanCabs.length) {
    box.innerHTML = sysDiagramEmptyHtml(bld ? bldName : '', buildingId);
    return;
  }

  // 系统集合（用于着色与干线）+ 当前楼栋的设备计数。
  /* 计数口径必须和图上渲染一致，否则数字与所见对不上：
     柜外设备按自身位置归属；已上架设备随其机柜归属；装在容器（弱电箱/配电箱/机柜资产）内的设备随容器归属。
     原先 sysIds 直接用全库 assets 算，会把本栋并无设备的系统也列进图例。 */
  const inBld = (a) => Number(assetBld(a)) === Number(buildingId);
  const sysCount = {};
  S.forEach((a) => {
    /* 未分配系统的设备也计入图例（key 0 = 灰桶「未分配系统」）。
       它们在系统图上照常被渲染成图标，却不进任何系统桶 → 图例合计 < 统计页台数
       （线上 1栋：图 29 vs 统计 31，差 2 台无 system_id 的配线架/理线架）。 */
    if (!inBld(a)) return;
    const sid = a.system_id || 0;
    sysCount[sid] = (sysCount[sid] || 0) + 1;
  });
  const sysIds = Object.keys(sysCount).sort((x, y) => x - y);

  /* 「未归属设备」视图：楼栋下拉选它时只渲染这批设备（图标 + 机柜 + 图例），
     不混进任何楼栋的图。设备补齐安装位置后这里会随之减少。 */
  if (isUnownedView) {
    await renderUnownedView(box, unowned, orphanCabs, S, sysIds, sysCount, containerCount, assetById, cabs);
    return;
  }

  const ROW_H = SYS_LINE_H, LABEL_W = 76, PAD = 16, ICON_W = SYS_ICON_W, ICON_H = SYS_ICON_H, GAP = SYS_GAP, CAB_W = SYS_CAB_W;
  const LOC_HEAD_H = SYS_LOC_HEAD_H, LOC_PAD = SYS_LOC_PAD, LOC_GAP = SYS_LOC_GAP;
  /* 每层按「安装位置」分块（location → 该位置设备/机柜；未挂位置 →「未指定位置」块）。
     先测量块宽/高（独立于 y），用于算层高与总宽；渲染时再落位。 */
  const measureBlock = (b) => {
    b.items = b.devs.map((a) => ({ a, isCab: isContainerAsset(a) }));
    /* 具名安装位置：设备序列末位始终渲染一个「+」图块（在该位置直接添加设备/箱体/机柜）。
       图块占一个格子位，故设备数 +1 参与换行/列宽/块高测量，保证「+」永远在最后一位。 */
    b.hasPlus = !!b.loc;
    const nCells = b.items.length + (b.hasPlus ? 1 : 0);
    b.lines = Math.max(1, Math.ceil(nCells / SYS_PER_LINE));
    b.cols = Math.min(SYS_PER_LINE, nCells);
    const cabW = b.cabs.length ? (10 + b.cabs.length * (CAB_W + GAP)) : 0;
    b.innerW = b.cols * (ICON_W + GAP) + cabW;
    b.width = LOC_PAD * 2 + Math.max(LOC_HEAD_H, b.innerW) + 6;
    b.height = LOC_HEAD_H + b.lines * ROW_H + LOC_PAD + 4;
    return b;
  };
  const floorBlocksOf = (fl) => {
    const floorEnt = (refs.floors || []).find((x) => String(x.building_id) === String(buildingId) && x.name === fl);
    const locs = (refs.locations || []).filter((l) => String(l.floor_id) === String(floorEnt && floorEnt.id));
    const devs = floorsMap[fl] || [];
    const flCabs = floorCabs[fl] || [];
    const locIdSet = new Set(locs.map((l) => String(l.id)));
    const devByLoc = {}, cabByLoc = {};
    devs.forEach((a) => { const k = String(a.location_id); (devByLoc[k] = devByLoc[k] || []).push(a); });
    flCabs.forEach((cb) => { const k = String(cb.location_id); (cabByLoc[k] = cabByLoc[k] || []).push(cb); });
    const blocks = locs.map((l) => ({ loc: l, devs: devByLoc[String(l.id)] || [], cabs: cabByLoc[String(l.id)] || [] }));
    const unDev = devs.filter((a) => !locIdSet.has(String(a.location_id)));
    const unCab = flCabs.filter((cb) => !locIdSet.has(String(cb.location_id)));
    if (unDev.length || unCab.length) blocks.push({ loc: null, devs: unDev, cabs: unCab });
    if (!blocks.length) blocks.push({ loc: null, devs: devs, cabs: flCabs });
    blocks.forEach(measureBlock);
    return { fl, blocks, rowH: Math.max(ROW_H, ...blocks.map((b) => b.height)) };
  };
  const floorBlocks = floorNames.map(floorBlocksOf);
  const blockByFloor = {};
  floorBlocks.forEach((fb) => { blockByFloor[fb.fl] = fb; });

  /* ---------- 相同楼层折叠 ----------
     用户 2026-12-16：连续的相同楼层（如 27~37 层都是「弱电井 · 非可视对讲接入交换机」）
     折叠成一行，楼层显示 27-37，内容聚合显示「非可视对讲 ×6」。
     指纹口径 = 位置名集合 + 设备（**去掉楼层前缀的名称** / 系统 / 柜内形态 / 图标）+ 机柜名。
     必须剥掉「27层」这类前缀，否则每层名字都不同、永远折不起来；IP 与资产 id 不进指纹。
     空楼层（无设备无机柜）可被区间吸收——线上 1栋 只有 27/29/31/33/35/37 有对讲机，
     折叠后显示 27-37、×6，正是用户要的样子。 */
  const stripFloorPrefix = (t) => {
    const s = String(t || '');
    const out = s.replace(/^\s*(?:\d+\s*[层楼Ff]|屋顶层|屋面层|夹层|地下\s*[\d一二三四五六七八九十]{0,3}\s*层|负\s*[\d一二三四五六七八九十]{0,3}\s*层|B\d+[Ff]?|LG\d+|L\d+)\s*[-·_、 ]*/i, '');
    return out.trim() ? out.trim() : s;
  };
  const devSig = (a) => [stripFloorPrefix(a.asset_tag), a.system_id || 0, isContainerAsset(a) ? 'C' : 'D', modelIconKey(a)].join('\u0001');
  const sigCache = {};
  const sigOf = (fl) => {
    if (fl in sigCache) return sigCache[fl];
    const devs = (floorsMap[fl] || []).map(devSig).sort();
    const cbs = (floorCabs[fl] || []).map((c) => String(c.name || '')).sort();
    if (!devs.length && !cbs.length) return (sigCache[fl] = '');   /* 空楼层 */
    const locs = (blockByFloor[fl].blocks || []).filter((b) => b.loc).map((b) => String(b.loc.name || '')).sort();
    return (sigCache[fl] = locs.join('\u0002') + '\u0003' + devs.join('\u0002') + '\u0003' + cbs.join('\u0002'));
  };
  const runKey = (a, b) => buildingId + '|' + a + '|' + b;
  const rangeLabel = (a, b) => {
    if (a === b) return a;
    const m1 = /^(\d+)(\D*)$/.exec(a), m2 = /^(\d+)(\D*)$/.exec(b);
    if (m1 && m2 && m1[2] === m2[2]) {
      const n1 = Number(m1[1]), n2 = Number(m2[1]);
      return Math.min(n1, n2) + '-' + Math.max(n1, n2);   /* 27层..37层 → 27-37（升序，与楼层号读法一致） */
    }
    return a + '-' + b;
  };
  /* 分组：向后扫，同指纹的楼层收进一段，中间的空楼层一并吸收（27/29/31 之间的 28/30） */
  const groups = [];
  for (let i = 0; i < floorNames.length; ) {
    const sig = sigOf(floorNames[i]);
    if (!sig) { groups.push({ blank: true, floors: [floorNames[i]] }); i++; continue; }
    let j = i + 1, last = i, same = 1;
    while (j < floorNames.length) {
      const s2 = sigOf(floorNames[j]);
      if (s2 === sig) { same++; last = j; j++; continue; }
      if (!s2) { j++; continue; }
      break;
    }
    if (same >= 2) {
      const floors = floorNames.slice(i, last + 1);
      groups.push({ sig, floors, content: floors.filter((f) => sigOf(f) === sig),
        key: runKey(floors[0], floors[floors.length - 1]),
        label: rangeLabel(floors[0], floors[floors.length - 1]) });
      i = last + 1;
    } else {
      groups.push({ sig, floors: [floorNames[i]], content: [floorNames[i]] });
      i++;
    }
  }
  /* 折叠行内容：区间内**每台设备各占一个图标**（用户 2026-12-16：折叠后要看到 7 个图标），
     因为行标签只剩区间「24-37」，每张卡另起一行标出「楼层·安装位置」，否则看不出这台设备在哪层。
     同名安装位置（每层一个「弱电井」）按名字合并成一个块，位置标题台数=区间合计。 */
  const locById = {};
  (refs.locations || []).forEach((l) => { locById[String(l.id)] = l; });
  const runBlocksOf = (g) => {
    const order = [];
    const byLoc = new Map();
    const slot = (n) => {
      if (!byLoc.has(n)) { byLoc.set(n, { name: n, items: [], cabs: new Map(), total: 0 }); order.push(n); }
      return byLoc.get(n);
    };
    const locNameOf = (a) => { const l = locById[String(a.location_id)]; return (l && l.name) ? String(l.name) : ''; };
    g.floors.forEach((fl) => {
      /* 按图示顺序（高→低）铺图标，卡上的「楼层·位置」与所在楼层行一一对应 */
      (floorsMap[fl] || []).slice().sort((a, b) => Number(a.id) - Number(b.id)).forEach((a) => {
        const s2 = slot(locNameOf(a));
        s2.items.push({ a, isCab: isContainerAsset(a), locLine: fl + '·' + (locNameOf(a) || '未指定位置') });
        s2.total++;
      });
      (floorCabs[fl] || []).forEach((cb) => {
        const l = locById[String(cb.location_id)];
        const s2 = slot(l && l.name ? String(l.name) : '');
        const k = String(cb.name || '');
        const cur = s2.cabs.get(k);
        if (cur) cur.count++;
        else s2.cabs.set(k, { cb, count: 1 });
      });
    });
    return order.map((n) => {
      const s2 = byLoc.get(n);
      const items = s2.items;
      const cabs = [...s2.cabs.values()].map((v) => Object.assign({}, v.cb, { _count: v.count, _run: g.key }));
      const b = { loc: n ? { name: n, id: null } : null, devs: items.map((i2) => i2.a), cabs, items, total: s2.total,
        /* 折叠行的位置块标题也要带楼层区间（「弱电井 · 24-37层 · 7台」），否则不知道是哪几层的弱电井 */
        locRange: /^\d+-\d+$/.test(g.label) ? g.label + '层' : '' };
      b.hasPlus = false;
      b.lines = Math.max(1, Math.ceil(items.length / SYS_PER_LINE));
      b.cols = Math.min(SYS_PER_LINE, Math.max(1, items.length));
      const cabW = cabs.length ? (10 + cabs.length * (CAB_W + GAP)) : 0;
      b.innerW = b.cols * (ICON_W + GAP) + cabW;
      b.width = LOC_PAD * 2 + Math.max(LOC_HEAD_H, b.innerW) + 6;
      b.height = LOC_HEAD_H + b.lines * ROW_H + LOC_PAD + 4;
      return b;
    });
  };
  /* 行序列：普通楼层行 / 折叠区间行 / 已展开区间的「区间头」行 */
  const RUN_HEAD_H = 20;
  const rows = [];
  groups.forEach((g) => {
    if (g.blank) { rows.push(Object.assign({ kind: 'floor' }, blockByFloor[g.floors[0]])); return; }
    const expanded = !g.key || !sysCollapseOn || sysExpandedRuns.has(g.key);
    if (expanded) {
      /* 只有「折叠功能开着」时才画区间头（关掉开关 = 完全回到逐层平铺，不留折叠痕迹） */
      if (g.key && sysCollapseOn) rows.push({ kind: 'runhead', key: g.key, label: g.label, content: g.content.length, h: RUN_HEAD_H });
      g.floors.forEach((fl) => rows.push(Object.assign({ kind: 'floor' }, blockByFloor[fl])));
    } else {
      const blocks = runBlocksOf(g);
      rows.push({ kind: 'run', key: g.key, label: g.label, floors: g.content, blocks,
        devTotal: blocks.reduce((n, b) => n + (b.total || 0), 0),
        rowH: Math.max(ROW_H, ...blocks.map((b) => b.height)) });
    }
  });
  rows.forEach((r) => { if (r.h == null) r.h = r.rowH; r.rowH = r.rowH || r.h; });
  /* 总宽 = 最大层宽（各块宽+间隙），至少容纳 4 列设备；
     未分层/未定位机柜两行也要参与定宽，否则它们会被挤到 W 之外（原先单行硬排 12 个就已经越界）。 */
  const EXTRA_X0 = LABEL_W + PAD + 22;
  const extraOff = EXTRA_X0 - (LABEL_W + PAD);
  const maxRowW = Math.max(0, ...rows.filter((r) => r.blocks).map((r) =>
    r.blocks.reduce((sum, b) => sum + b.width, 0) + Math.max(0, r.blocks.length - 1) * LOC_GAP));
  const contentMax = Math.max(4 * (ICON_W + GAP), maxRowW,
    unplaced.length ? extraOff + Math.min(unplaced.length, SYS_PER_LINE) * (ICON_W + GAP) : 0,
    orphanCabs.length ? extraOff + Math.min(orphanCabs.length, SYS_PER_LINE) * (CAB_W + GAP) : 0);
  const W = LABEL_W + PAD + contentMax + PAD + 20;
  /* 两行超长时按 W 自适应换行（每行 ≥ SYS_PER_LINE 列，由上面的 contentMax 保证），行数进入总高 */
  const colsFit = (w) => Math.max(1, Math.floor((W - EXTRA_X0 - PAD + GAP) / w));
  const unplCols = colsFit(ICON_W + GAP), orphanCols = colsFit(CAB_W + GAP);
  const unplLines = Math.max(1, Math.ceil((unplaced.length || 1) / unplCols));
  const orphanLines = Math.max(1, Math.ceil((orphanCabs.length || 1) / orphanCols));
  const CAB_ROW_H = 44;                      /* 机柜块高 30，行距略宽 */
  const unplRowH = unplLines * ROW_H;
  const orphanRowH = orphanLines * CAB_ROW_H;
  /* y 逐行累加（层高随位置块高自适应；折叠行与区间头各自有高度） */
  let _yy = PAD;
  const layout = rows.map((r) => { const y = _yy; _yy += r.h; return Object.assign(r, { y }); });
  const H = _yy + PAD + (unplaced.length ? unplRowH : 0) + (orphanCabs.length ? orphanRowH : 0);
  let s = `<svg class="sys-svg" width="${W}" height="${H}" viewBox="0 0 ${W} ${H}" role="img" aria-label="系统图 ${esc(bldName)}">`;
  s += `<rect x="0" y="0" width="${W}" height="${H}" fill="#0b1020"/>`;
  // 竖直主干线（左侧，贯穿所有层）
  const riserX0 = LABEL_W + PAD;
  s += `<line x1="${riserX0}" y1="${PAD}" x2="${riserX0}" y2="${H - PAD}" stroke="#3b82f6" stroke-width="2.5" opacity="0.85"/>`;
  /* 从拓扑图跳转的高亮目标（单次）：floorName 高亮楼层行 */
  const focus = ctx.topoFocus || null;
  const focusFloor = focus && focus.floorName ? String(focus.floorName) : '';
  /* 位置块渲染：普通楼层行与折叠行共用（折叠行的「+」已禁用、位置不可点编辑） */
  const blocksHtml = (blocks, y) => {
    let bx = riserX0 + 14 + 8;
    let out = '';
    blocks.forEach((b) => {
      const hx = bx, hy = y + 4;
      const name = b.loc ? (String(b.loc.name || '').slice(0, 10) || ('#' + b.loc.id)) : '未指定位置';
      const cabN = b.cabs.length;
      const devX0 = hx + LOC_PAD + b.cabs.length * (CAB_W + GAP) + 10;
      const devY0 = hy + LOC_HEAD_H + 6;
      const dev = sysDevBlocks(b.items, containerCount, devX0, devY0, SYS_PER_LINE, assetById, cabList);
      /* 「+」图块：设备序列末位（n 个设备占 0..n-1，+ 占第 n 格；满行则另起一行行首） */
      let devHtml = dev.html;
      if (b.hasPlus) {
        const n = b.items.length;
        devHtml += locAddSvg(b.loc.id,
          devX0 + (n % SYS_PER_LINE) * (SYS_ICON_W + SYS_GAP),
          devY0 + Math.floor(n / SYS_PER_LINE) * SYS_LINE_H);
      }
      const nDev = b.total != null ? b.total : b.devs.length;
      const locAttr = (b.loc && b.loc.id) ? b.loc.id : '';
      out += `<g class="sd-locblk" data-loc="${locAttr}">
        <g class="sd-lochead" role="button" tabindex="0" aria-label="编辑位置${esc(name)}" data-loc="${locAttr}">
          <rect x="${hx}" y="${hy}" width="${b.width - 6}" height="${LOC_HEAD_H}" rx="3" fill="#141d33" stroke="#2a3b5e" stroke-width="1"/>
          <text x="${hx + 6}" y="${hy + 14}" fill="#93b4d8" font-size="10">📍 ${esc(name)}${b.locRange ? ' · ' + esc(b.locRange) : ''} · ${nDev}台${cabN ? ' · ' + cabN + '柜' : ''}</text>
        </g>
        <rect x="${hx}" y="${hy + LOC_HEAD_H}" width="${b.width - 6}" height="${b.height - LOC_HEAD_H}" rx="3" fill="rgba(30,42,68,0.22)" stroke="#1e2a44" stroke-width="1"/>
        ${cabBlocksHtml(b.cabs, S, hx + LOC_PAD, hy + LOC_HEAD_H + 6, b.lines * ROW_H - 16)}
        ${devHtml}
      </g>`;
      bx += b.width + LOC_GAP;
    });
    return out;
  };
  layout.forEach((r) => {
    /* 已展开区间的「区间头」：点它重新折叠 */
    if (r.kind === 'runhead') {
      s += `<g class="sd-run" role="button" tabindex="0" aria-label="折叠 ${esc(r.label)} 区间" data-run="${esc(r.key)}">
        <rect x="2" y="${r.y + 2}" width="66" height="16" rx="3" fill="rgba(59,130,246,0.10)" stroke="#3b82f6" stroke-width="1"/>
        <text x="6" y="${r.y + 13}" fill="#93c5fd" font-size="10">${esc(r.label)} ▾ 折叠</text></g>`;
      return;
    }
    const isRun = r.kind === 'run';
    const fl = isRun ? null : r.fl;
    const isFocusFloor = !isRun && focusFloor && focusFloor === String(fl);
    const inRunFocus = isRun && focusFloor && (r.floors || []).some((f) => String(f) === focusFloor);
    s += `<line x1="0" y1="${r.y + r.rowH - 2}" x2="${W}" y2="${r.y + r.rowH - 2}" stroke="#1e2a44" stroke-width="1"/>`;
    if (isFocusFloor || inRunFocus) s += `<rect x="0" y="${r.y}" width="${W}" height="${r.rowH}" fill="rgba(59,130,246,0.07)" pointer-events="none"/>`;
    if (isRun) {
      /* 折叠行：楼层显示区间「27-37」，点击展开（内容已按同名设备聚合成「名称 ×N」） */
      s += `<g class="sd-run" role="button" tabindex="0" aria-label="展开 ${esc(r.label)} 区间（${r.devTotal}台设备）" data-run="${esc(r.key)}">
        <rect x="2" y="${r.y + 4}" width="66" height="22" rx="4" fill="rgba(59,130,246,0.14)" stroke="#3b82f6" stroke-width="1.2"/>
        <text x="7" y="${r.y + 19}" fill="#dbeafe" font-size="13">${esc(r.label)}</text>
        <text x="6" y="${r.y + 40}" fill="#7dd3fc" font-size="9">▸ ${r.devTotal}台</text></g>`;
    } else {
      /* 楼层标签可点击 → 编辑楼层（改名）；从拓扑跳转时高亮整行 */
      s += `<g class="sd-floor" role="button" tabindex="0" aria-label="编辑${esc(fl)}楼层" data-floor="${esc(fl)}">
        <rect x="2" y="${r.y + 4}" width="60" height="22" rx="4" fill="${isFocusFloor ? 'rgba(59,130,246,0.18)' : 'transparent'}" stroke="${isFocusFloor ? '#3b82f6' : 'transparent'}" stroke-width="1.5"/>
        <text x="8" y="${r.y + 19}" fill="#cbd5e1" font-size="13">${esc(fl)}</text></g>`;
      /* 该层「＋」：弹出添加菜单（机柜/箱体/设备/安装位置） */
      s += `<g class="sd-add" role="button" tabindex="0" aria-label="在${esc(fl)}添加" data-floor="${esc(fl)}">
        <circle cx="26" cy="${r.y + 38}" r="8" fill="#1e2a44" stroke="#3b82f6" stroke-width="1.5"/>
        <text x="26" y="${r.y + 42}" fill="#3b82f6" font-size="13" text-anchor="middle">+</text></g>`;
    }
    s += blocksHtml(r.blocks, r.y);
  });
  // 未分层行：超出宽度自动换行，全部渲染（不再截断）
  if (unplaced.length) {
    const y = _yy;
    s += `<line x1="0" y1="${y}" x2="${W}" y2="${y}" stroke="#f59e0b" stroke-width="1" stroke-dasharray="4 3"/>`;
    s += `<text x="8" y="${y + unplRowH / 2 + 5}" fill="#f59e0b" font-size="12">未分层</text>`;
    unplaced.forEach((a, i) => {
      const col = i % unplCols, line = Math.floor(i / unplCols);
      const x = EXTRA_X0 + col * (ICON_W + GAP);
      const color = sysColor(a.system_id);
      const cy2 = y + 8 + line * ROW_H;
      const tag2 = String(a.asset_tag || ('#' + a.id)).replace(/^THWTJ-/, '');
      const ipLine2 = a.ip_address ? svgWrapTextCenter(a.ip_address, x + ICON_W/2, cy2 + 72, ICON_W - 6, 8, '#7fd1a0', 9) : '';
      const icx = x + ICON_W/2, icy = cy2 + 20, S = 1.45;
      s += `<g class="sd-dev" data-id="${a.id}" onclick="sdClick(${a.id})" ondblclick="sdDbl(${a.id})" onmouseover="sdHover(event,${a.id})" onmousemove="sdMove(event)" onmouseout="sdHide()">
        <rect x="${x}" y="${cy2}" width="${ICON_W}" height="${ICON_H}" rx="5" fill="#111a2e" stroke="${color}" stroke-width="1.5"/>
        <g transform="translate(${icx * (1 - S)} ${icy * (1 - S)}) scale(${S})">${devIconSvg(modelIconKey(a), icx, icy, color, isInCabinet(a, assetById, cabList))}</g>
        ${svgWrapTextCenter(tag2, icx, cy2 + 52, ICON_W - 6, 9, '#cbd5e1', 11)}
        ${ipLine2}
        ${uHeightBadge(a, x, cy2)}</g>`;
    });
  }
  // 未定位机柜行（孤儿位置/无法归层）：仍可点击管理；同样换行全渲染
  if (orphanCabs.length) {
    const y = _yy + (unplaced.length ? unplRowH : 0);
    s += `<line x1="0" y1="${y}" x2="${W}" y2="${y}" stroke="#f59e0b" stroke-width="1" stroke-dasharray="4 3"/>`;
    s += `<text x="8" y="${y + orphanRowH / 2 + 5}" fill="#f59e0b" font-size="12">未定位机柜</text>`;
    orphanCabs.forEach((cb, i) => {
      const col = i % orphanCols, line = Math.floor(i / orphanCols);
      const cx = EXTRA_X0 + col * (CAB_W + GAP);
      const cy = y + 6 + line * CAB_ROW_H;
      const cN = (S || []).filter((a) => String(a.cabinet_id) === String(cb.id)).length;
      s += `<g class="sd-cabblk" role="button" tabindex="0" aria-label="机柜${esc(cb.name)}" data-cab="${cb.id}">
        <rect x="${cx}" y="${cy}" width="${CAB_W}" height="30" rx="4" fill="#0d1326" stroke="#f59e0b" stroke-width="1.5"/>
        ${svgWrapTextCenter(cb.name + (cN ? ' (' + cN + '台)' : ''), cx + CAB_W/2, cy + 18, CAB_W - 4, 9, '#e2e8f0', 11)}</g>`;
    });
  }
  s += '</svg>';
  // 图例（系统 + 当前楼栋台数；形态 = 枪机/半球/PDU 柜内外）
  const legend = sysLegendHtml(sysIds, sysCount, S.filter(inBld), assets);
  box.innerHTML = s + legend;
  /* 楼层标签=编辑楼层；「＋」=添加（机柜/箱体/设备/安装位置）；机柜块=打开机柜视图。
     委托到容器，楼层名走 data-floor（不拼 inline onclick，避免存储型 XSS） */
  box.onclick = (e) => {
    const rn = e.target.closest('[data-run]');
    if (rn && rn.dataset && rn.dataset.run) { sdRunToggle(rn.dataset.run); return; }
    const lh = e.target.closest('.sd-lochead');
    if (lh && lh.dataset && lh.dataset.loc) { locEdit(Number(lh.dataset.loc)); return; }
    const fl = e.target.closest('.sd-floor');
    if (fl && fl.dataset && fl.dataset.floor) { floorEdit(buildingId, fl.dataset.floor); return; }
    const ad = e.target.closest('.sd-add');
    if (ad && ad.dataset && ad.dataset.floor) floorMenu(buildingId, ad.dataset.floor);
    const cb = e.target.closest('.sd-cabblk');
    if (cb && cb.dataset && cb.dataset.cab) openCabinet(Number(cb.dataset.cab));
  };
  /* 键盘可达：楼层标签 Enter/空格=编辑；加号 Enter/空格=添加菜单；位置标题=编辑位置 */
  box.onkeydown = (e) => {
    if (e.key !== 'Enter' && e.key !== ' ') return;
    const rn = e.target.closest('[data-run]');
    if (rn && rn.dataset && rn.dataset.run) { e.preventDefault(); sdRunToggle(rn.dataset.run); return; }
    const lh = e.target.closest('.sd-lochead');
    if (lh && lh.dataset && lh.dataset.loc) { e.preventDefault(); locEdit(Number(lh.dataset.loc)); return; }
    const fl = e.target.closest('.sd-floor');
    if (fl && fl.dataset && fl.dataset.floor) { e.preventDefault(); floorEdit(buildingId, fl.dataset.floor); return; }
    const ad = e.target.closest('.sd-add');
    if (ad && ad.dataset && ad.dataset.floor) { e.preventDefault(); floorMenu(buildingId, ad.dataset.floor); }
    const cb = e.target.closest('.sd-cabblk');
    if (cb && cb.dataset && cb.dataset.cab) { e.preventDefault(); openCabinet(Number(cb.dataset.cab)); }
  };
}
/* 系统图空态：楼栋无楼层（可添加）/ 未归属设备为空（无需操作） */
function sysDiagramEmptyHtml(name, buildingId) {
  if (!buildingId) {
    return '<div class="empty">没有归属不到楼栋的设备，每台设备都已出现在所属楼栋的系统图里。<br><br>'
      + '<button class="btn" onclick="go(\'assets\')">📋 数据台账</button></div>';
  }
  return `<div class="empty">楼栋「${esc(name)}」暂无楼层。
    <button class="btn primary" onclick="floorAddFloor(${buildingId})">＋ 添加楼层</button></div>`;
}
/* 「未归属设备」视图：楼栋解析不出来的设备单独成图，不再复制到每一个楼栋的系统图。
   设备（含无楼层号的）+ 未定位机柜 + 图例，布局口径与楼栋图一致。 */
async function renderUnownedView(box, unowned, orphanCabs, assets, sysIds, sysCount, containerCount, assetsById, cabList) {
  const PAD = 16, ROW_H = SYS_LINE_H, ICON_W = SYS_ICON_W, GAP = SYS_GAP, CAB_W = SYS_CAB_W, LABEL_W = 76;
  const LIST = unowned || [], cabs = orphanCabs || [];
  const EXTRA_X0 = LABEL_W + PAD + 22, extraOff = EXTRA_X0 - (LABEL_W + PAD), CAB_ROW_H = 44;
  const contentMax = Math.max(4 * (ICON_W + GAP),
    LIST.length ? extraOff + Math.min(LIST.length, SYS_PER_LINE) * (ICON_W + GAP) : 0,
    cabs.length ? extraOff + Math.min(cabs.length, SYS_PER_LINE) * (CAB_W + GAP) : 0);
  const W = LABEL_W + PAD + contentMax + PAD + 20;
  const colsFit = (w) => Math.max(1, Math.floor((W - EXTRA_X0 - PAD + GAP) / w));
  const unplCols = colsFit(ICON_W + GAP), orphanCols = colsFit(CAB_W + GAP);
  const unplLines = Math.max(1, Math.ceil((LIST.length || 1) / unplCols));
  const orphanLines = Math.max(1, Math.ceil((cabs.length || 1) / orphanCols));
  const unplRowH = unplLines * ROW_H, orphanRowH = orphanLines * CAB_ROW_H;
  const H = PAD + (LIST.length ? unplRowH : 0) + (cabs.length ? orphanRowH : 0) + PAD;
  let s = `<svg class="sys-svg" width="${W}" height="${H}" viewBox="0 0 ${W} ${H}" role="img" aria-label="未归属设备">`;
  s += `<rect x="0" y="0" width="${W}" height="${H}" fill="#0b1020"/>`;
  let y = PAD;
  if (LIST.length) {
    s += `<line x1="0" y1="${y}" x2="${W}" y2="${y}" stroke="#f59e0b" stroke-width="1" stroke-dasharray="4 3"/>`;
    s += `<text x="8" y="${y + unplRowH / 2 + 5}" fill="#f59e0b" font-size="12">未归属</text>`;
    s += sysDevBlocks(LIST.map((a) => ({ a, isCab: isContainerAsset(a) })), containerCount || {}, EXTRA_X0, y + 8, SYS_PER_LINE, assetsById, cabList).html;
    y += unplRowH;
  }
  if (cabs.length) {
    s += `<line x1="0" y1="${y}" x2="${W}" y2="${y}" stroke="#f59e0b" stroke-width="1" stroke-dasharray="4 3"/>`;
    s += `<text x="8" y="${y + orphanRowH / 2 + 5}" fill="#f59e0b" font-size="12">未定位机柜</text>`;
    cabs.forEach((cb, i) => {
      const col = i % orphanCols, line = Math.floor(i / orphanCols);
      const cx = EXTRA_X0 + col * (CAB_W + GAP);
      const cy = y + 6 + line * CAB_ROW_H;
      const cN = (assets || []).filter((a) => String(a.cabinet_id) === String(cb.id)).length;
      s += `<g class="sd-cabblk" role="button" tabindex="0" aria-label="机柜${esc(cb.name)}" data-cab="${cb.id}">
        <rect x="${cx}" y="${cy}" width="${CAB_W}" height="30" rx="4" fill="#0d1326" stroke="#f59e0b" stroke-width="1.5"/>
        ${svgWrapTextCenter(cb.name + (cN ? ' (' + cN + '台)' : ''), cx + CAB_W / 2, cy + 18, CAB_W - 4, 9, '#e2e8f0', 11)}</g>`;
    });
  }
  s += '</svg>';
  const legend = sysLegendHtml(sysIds, sysCount, LIST, await getAssetsCached().catch(() => assets || []));
  box.innerHTML = `<div class="muted sm" style="margin:0 0 8px">📌 未归属设备 <b>${LIST.length}</b> 台 · 无安装位置、位置已删除或编号里解析不出楼栋。
    给设备补「安装位置」（设置 → 位置层级）后即归入对应楼栋。</div>` + s + legend;
  /* 图标/机柜沿用主图的 inline onclick（sdClick/openCabinet），这里只需委托机柜块 */
  box.onclick = (e) => {
    const cb = e.target.closest('.sd-cabblk');
    if (cb && cb.dataset && cb.dataset.cab) openCabinet(Number(cb.dataset.cab));
  };
  box.onkeydown = (e) => {
    if (e.key !== 'Enter' && e.key !== ' ') return;
    const cb = e.target.closest('.sd-cabblk');
    if (cb && cb.dataset && cb.dataset.cab) { e.preventDefault(); openCabinet(Number(cb.dataset.cab)); }
  };
}

/* 设备图标 key：优先模型 icon，否则按分类名推断 */
function modelIconKey(a) {
  const m = (refs.models || []).find((x) => String(x.id) === String(a.model_id));
  const t = String(a.device_type_name || '');
  /* 摄像机单独走形态判定：枪机/半球是两种安装形态，不能共用一个图标。
     型号名（…半球摄像机 / …枪式摄像机）比分类名「摄像头」更细，所以模型显式 icon=camera
     时也要再按型号名分一次；分类名直接写了枪机/半球则最高优先。 */
  if (/摄像|枪机|半球|枪式|筒型/.test(t)) return camFormKey(a);
  /* 框架式核心交换机：机箱=容器，业务板卡/主控板为其子资产。
     模型 kind=chassis 优先（分类名常含「核心交换」，须在 /交换/ 与「图标提前返回」之前判）；
     分类名含「框架式/机箱式」也可识别。 */
  if (m && m.kind === 'chassis') return 'chassis';
  /* 分类名含「框架式/机箱式」但同时也是板卡（如「框架式业务板卡」）→ 归板卡，不当机箱。
     板卡判定须先于 chassis 兜底正则，否则板卡被画成机箱图标。 */
  if (/框架式|机箱式|模块化机箱/.test(t) && !/板卡|线卡|主控|管理板/.test(t)) return 'chassis';
  /* 模型显式设了具体图标 → 用；默认「通用设备」icon=device 不覆盖分类推断
     （否则「非可视对讲」等设备类型被显示成芯片图标） */
  if (m && m.icon && m.icon !== 'device') {
    if (m.icon === 'camera') return camFormKey(a);
    return m.icon;
  }
  if (/交换/.test(t)) return 'switch';
  /* 光纤收发器（一光一电/一光四电、千兆/百兆）：独立形态 */
  if (/收发器|光电转换|光电收发/.test(t)) return 'transceiver';
  /* 框架式机箱内的板卡：业务板卡（光/电口）与主控板 */
  if (/主控板|主控|管理板|控制引擎|引擎板/.test(t)) return 'supervisor';
  if (/业务板|线卡|业务卡|板卡/.test(t)) return 'linecard';
  /* 无线AC（控制器）与无线AP（接入点）是两种形态，必须分开统计/显示 */
  if (/无线AC|AC控制器|无线控制器/.test(t)) return 'ac';
  if (/无线AP|无线接入|AP$/.test(t)) return 'wifi';
  if (/路由/.test(t)) return 'router';
  if (/摄像|枪机|半球|球机/.test(t)) return camFormKey(a);
  if (/门禁|读卡/.test(t)) return 'door';
  if (/对讲/.test(t)) return 'intercom';
  if (/配电箱|配电柜|强电箱/.test(t)) return 'panel';
  if (/DDC|控制箱|控制柜/.test(t)) return 'ddc';
  if (/PDU|电源|配电/.test(t)) return 'pdu';
  /* 配线架/理线架/开门按钮/门锁等：独立形态，统计页按分类分列 */
  if (/配线架/.test(t)) return 'patch';
  if (/理线架|理线/.test(t)) return 'cablemgr';
  if (/开门按钮|出门按钮|开门/.test(t)) return 'exitbtn';
  if (/门锁|电锁|磁力锁|锁/.test(t)) return 'lock';
  if (/解码|视频解码/.test(t)) return 'decoder';
  if (/光模块/.test(t)) return 'sfp';
  if (/机柜/.test(t)) return 'cabinet';
  if (/服务器|电脑|主机|NVR|存储/.test(t)) return 'server';
  /* 无分类名时按资产标签兜底识别（THWTJ-AC6508→无线AC、THWTJ-AR6121E→路由器、理线架/配线架/门锁…）。
     分类名为空的资产（常见：上架配件只填编号不填分类）按编号里的形态词归位，避免误落「其他设备」。 */
  if (!t) {
    const tag = String(a.asset_tag || '');
    if (/AC\d/.test(tag)) return 'ac';
    if (/AR\d/.test(tag)) return 'router';
    if (/AP[-\d]/.test(tag)) return 'wifi';
    if (/理线架|理线/.test(tag)) return 'cablemgr';
    if (/配线架/.test(tag)) return 'patch';
    if (/开门按钮|出门按钮/.test(tag)) return 'exitbtn';
    if (/门锁|电锁|磁力锁/.test(tag)) return 'lock';
    if (/收发器|光电转换/.test(tag)) return 'transceiver';
    if (/主控板|主控/.test(tag)) return 'supervisor';
    if (/业务板|板卡|线卡/.test(tag)) return 'linecard';
    if (/解码|视频解码/.test(tag)) return 'decoder';
  }
  /* 容器模型（机柜/配电箱/DDC箱）：无显式 icon 或分类名时按模型类型兜底 */
  if (m && m.kind === 'cabinet') return 'cabinet';
  if (m && m.kind === 'panel') return (m.icon === 'ddc' || /DDC|控制/i.test(String(m.name || ''))) ? 'ddc' : 'panel';
  return 'device';
}
/* 资产是否为容器（机柜/箱体）：系统图据此显示柜内设备数 */
/* 模型是否声明了回路组件（circuit）。
   回路容器有两类：配电箱/分电箱/楼层电箱（kind=panel）与 **PDU（kind=device）**。
   原先只按 kind==='panel' 判定，导致 PDU（kind=device 但声明 circuit 组件）在详情里
   仍然渲染「端口」区、看不到回路 —— 线上反馈。统一改为按组件声明判定。 */
function hasCircuitComp(m) {
  return !!(m && (modelComponents(m) || []).some((c) => c && c.type === 'circuit'));
}
/* 配电容器（配电箱/分电箱/楼层电箱）：用来分配回路，不是装设备的容器。
   判定：kind=panel 且模型 components 声明了 circuit 组件。 */
function isPowerPanel(a) {
  const m = (refs.models || []).find((x) => String(x.id) === String(a.model_id));
  return !!(m && m.kind === 'panel' && hasCircuitComp(m));
}
/* 回路资产：模型声明了 circuit 组件（配电箱 kind=panel、PDU kind=device 都算）。
   详情里显示「回路」表并隐藏「端口」区。 */
function isCircuitAsset(a) {
  const m = (refs.models || []).find((x) => String(x.id) === String(a.model_id));
  return hasCircuitComp(m);
}
/* 装设备的容器：机柜 / 弱电箱（kind=cabinet），以及未声明回路的 panel。
   配电容器不装设备，系统图按普通设备图标渲染，点开后管理其回路。 */
function isContainerAsset(a) {
  const m = (refs.models || []).find((x) => String(x.id) === String(a.model_id));
  if (!m) return false;
  if (m.kind === 'cabinet') return true;
  if (m.kind === 'chassis') return true;   /* 框架式机箱：可装业务板卡/主控板（板卡=子资产） */
  if (m.kind === 'panel') return !isPowerPanel(a);
  return false;
}
/* 设备是否为摄像头（枪机/半球/球机）：系统图网桥角标、拓扑图「摄像头与交换机之间渲染网桥」都用它。
   判定优先分类名（JOIN 字段），再按分类 id→名称、模型 icon/名、资产标签兜底。
   与 modelIconKey 的 camera_bullet/camera_dome 口径一致（这里不依赖图标，便于实时判断表单里刚选的模型）。 */
function isCameraAsset(a) {
  if (!a) return false;
  const CAM = /摄像|枪机|半球|枪式|筒型|球机/;
  /* 模型明确标识优先：icon=camera → 摄像头；icon 明确非 camera/device（switch/router/server…）
     且模型名无摄像特征 → 非摄像头（防止切换模型时分类字段残留「摄像头」造成误判） */
  if (a.model_id) {
    const m = (refs.models || []).find((x) => String(x.id) === String(a.model_id));
    if (m) {
      const name = String(m.name || '');
      if (m.icon === 'camera') return true;
      if (m.icon && m.icon !== 'device') return CAM.test(name) ? true : false;
      if (CAM.test(name)) return true;
    }
  }
  if (CAM.test(String(a.device_type_name || ''))) return true;
  if (a.device_type_id) {
    const dt = (refs.device_types || []).find((x) => String(x.id) === String(a.device_type_id));
    if (dt && CAM.test(String(dt.name || ''))) return true;
  }
  return CAM.test(String(a.asset_tag || ''));
}
/* 资产标记为「经无线网桥接入」（摄像头勾选使用网桥） */
function viaBridgeOn(a) {
  return Number(a && a.via_bridge) === 1;
}
/* 资产本身是无线网桥（勾选=网桥设备）：统计单独计为「网桥」，无需上下联端口管理 */
function isBridgeAsset(a) {
  return Number(a && a.is_bridge) === 1;
}
/* 矢量图标（居中 cx,cy，按颜色）。
   多库组合：
   - 交换机/机柜：vendor-neutral 专业设备矢量形状（扁盒+端口排 / 19"立式机柜），
     参考 bwks/network-icons-svg（README "use freely"）+ 按设备实物特征绘制。
   - 其余：Material Design Icons（https://materialdesignicons.com，MIT/Apache 双许可）。
   每个图标有独立 viewBox(vb) 与目标框(box)，按 box 内接、保持宽高比、中心对齐 (cx,cy)。 */
function devIconSvg(key, cx, cy, color, inCab) {
  const c = color || '#9fb3d1';
  const IC = {
    /* 交换机：扁平机箱 + 一排 RJ45 端口 + 状态灯（就是「交换机」的样子） */
    switch: { vb: [0, 0, 46, 20], box: [26, 12], body: `
      <rect x="1" y="1" width="44" height="18" rx="2.5" fill="none" stroke="${c}" stroke-width="1.7"/>
      <rect x="3.5" y="4.5" width="27" height="11" rx="1.2" fill="none" stroke="${c}" stroke-width="1"/>
      ${[0,1,2,3,4].map((i) => `<rect x="${5.6 + i * 5.2}" y="7" width="3.6" height="6" rx="0.6" fill="${c}"/>`).join('')}
      <circle cx="36.5" cy="8" r="1.3" fill="${c}"/><circle cx="40.5" cy="8" r="1.3" fill="${c}"/>
      <rect x="34.5" y="11.5" width="7.5" height="4" rx="0.8" fill="none" stroke="${c}" stroke-width="1"/>` },
    /* 机柜：19" 立式机柜（门 + 拉手 + 内部 U 位分隔） */
    cabinet: { vb: [0, 0, 22, 30], box: [13, 19], body: `
      <rect x="1" y="1" width="20" height="28" rx="2" fill="none" stroke="${c}" stroke-width="1.7"/>
      <line x1="11.5" y1="3" x2="11.5" y2="27" stroke="${c}" stroke-width="1"/>
      ${[0,1,2,3].map((i) => `<line x1="3" y1="${6 + i * 5.5}" x2="10" y2="${6 + i * 5.5}" stroke="${c}" stroke-width="0.9"/>`).join('')}
      <rect x="13.5" y="12" width="2.2" height="5" rx="1.1" fill="${c}"/>` },
    /* 摄像头：监控摄像机（枪机，支架+镜头）—— MDI cctv */
    camera_bullet: { d: 'M6.03 12.03L8.03 15.5L5.5 18.68L2 12.62L6.03 12.03M17 18V15.29C17.88 14.9 18.5 14.03 18.5 13C18.5 12.43 18.3 11.9 17.97 11.5L19.94 10.35C20.95 9.76 21.3 8.47 20.71 7.46L19.33 5.06C18.74 4.05 17.45 3.7 16.44 4.28L8.31 9C7.36 9.53 7.03 10.75 7.58 11.71L9.08 14.31C9.63 15.26 10.86 15.59 11.81 15.04L13.69 13.96C13.94 14.55 14.41 15.03 15 15.29V18C15 19.1 15.9 20 17 20H22V18H17Z' },
    /* 摄像头：半球（吸顶）—— 天花底盘 + 半球罩 + 镜头/红外。与枪机两种安装形态，图标分开。 */
    camera_dome: { vb: [0, 0, 24, 22], box: [21, 19], body: `
      <rect x="1.5" y="1.5" width="21" height="3" rx="1.5" fill="none" stroke="${c}" stroke-width="1.6"/>
      <path d="M4.5 5.5 h15 v1.5 a7.5 7.5 0 0 1 -15 0 z" fill="none" stroke="${c}" stroke-width="1.5"/>
      <circle cx="12" cy="9.5" r="2.1" fill="${c}"/>
      <circle cx="12" cy="9.5" r="0.7" fill="#0b1120"/>` },
    /* 门禁/读卡：开门 —— MDI door-open */
    door: { d: 'M12,3C10.89,3 10,3.89 10,5H3V19H2V21H22V19H21V5C21,3.89 20.11,3 19,3H12M12,5H19V19H12V5M5,11H7V13H5V11Z' },
    /* 对讲：电话听筒 —— MDI phone */
    intercom: { d: 'M6.62,10.79C8.06,13.62 10.38,15.94 13.21,17.38L15.41,15.18C15.69,14.9 16.08,14.82 16.43,14.93C17.55,15.3 18.75,15.5 20,15.5A1,1 0 0,1 21,16.5V20A1,1 0 0,1 20,21A17,17 0 0,1 3,4A1,1 0 0,1 4,3H7.5A1,1 0 0,1 8.5,4C8.5,5.25 8.7,6.45 9.07,7.57C9.18,7.92 9.1,8.31 8.82,8.59L6.62,10.79Z' },
    /* PDU/电源：电源插头 —— MDI power-plug */
    pdu: { d: 'M16,7V3H14V7H10V3H8V7H8C7,7 6,8 6,9V14.5L9.5,18V21H14.5V18L18,14.5V9C18,8 17,7 16,7Z' },
    /* PDU 柜内形态：19" 上架条纹 PDU（两侧安装耳 + 插槽 + 顶部电源插头）。
       与柜外的立式 PDU 插头图标区分开：同一台 PDU，装在机柜里和挂墙上不是一个样子。 */
    rack_pdu: { vb: [0, 0, 26, 15], box: [23, 13], body: `
      <rect x="4" y="4" width="18" height="9" rx="1.4" fill="none" stroke="${c}" stroke-width="1.4"/>
      <line x1="1" y1="5.6" x2="4" y2="5.6" stroke="${c}" stroke-width="1.4"/>
      <line x1="1" y1="11.4" x2="4" y2="11.4" stroke="${c}" stroke-width="1.4"/>
      <line x1="22" y1="5.6" x2="25" y2="5.6" stroke="${c}" stroke-width="1.4"/>
      <line x1="22" y1="11.4" x2="25" y2="11.4" stroke="${c}" stroke-width="1.4"/>
      <circle cx="2.5" cy="5.6" r="0.8" fill="${c}"/><circle cx="2.5" cy="11.4" r="0.8" fill="${c}"/>
      <circle cx="23.5" cy="5.6" r="0.8" fill="${c}"/><circle cx="23.5" cy="11.4" r="0.8" fill="${c}"/>
      ${[0,1,2,3].map((i) => `<rect x="${6 + i * 3.2}" y="6" width="1.8" height="5" rx="0.5" fill="${c}"/>`).join('')}
      <line x1="13" y1="1" x2="13" y2="4" stroke="${c}" stroke-width="1.4"/>` },
    /* 配电箱：电表箱（方形仪表）—— MDI meter-electric */
    panel: { d: 'M12 2C7.04 2 3 6.04 3 11C3 14.91 5.5 18.24 9 19.47V22H11V19.94C11.33 20 11.66 20 12 20S12.67 20 13 19.94V22H15V19.47C18.5 18.23 21 14.9 21 11C21 6.04 16.96 2 12 2M14.25 14L11.25 17L9.75 15.5L11 14.25L9.75 13L12.75 10L14.25 11.5L13 12.75L14.25 14M16 9H8V7H16V9Z' },
    /* DDC箱/控制箱：开关控制面板 —— MDI switch */
    ddc: { d: 'M13,18H14A1,1 0 0,1 15,19H22V21H15A1,1 0 0,1 14,22H10A1,1 0 0,1 9,21H2V19H9A1,1 0 0,1 10,18H11V16H8A1,1 0 0,1 7,15V3A1,1 0 0,1 8,2H16A1,1 0 0,1 17,3V15A1,1 0 0,1 16,16H13V18M13,6H14V4H13V6M9,4V6H11V4H9M9,8V10H11V8H9M9,12V14H11V12H9Z' },
    /* 光模块：内存条 —— MDI memory */
    sfp: { d: 'M17,17H7V7H17M21,11V9H19V7C19,5.89 18.1,5 17,5H15V3H13V5H11V3H9V5H7C5.89,5 5,5.89 5,7V9H3V11H5V13H3V15H5V17A2,2 0 0,0 7,19H9V21H11V19H13V21H15V19H17A2,2 0 0,0 19,17V15H21V13H19V11M13,13H11V11H13M15,9H9V15H15V9Z' },
    /* 光纤收发器：小型光电转换盒 —— 左侧 SC 光纤口 + 右侧一排 RJ45 电口 */
    transceiver: { vb: [0, 0, 34, 16], box: [30, 14], body: `
      <rect x="1" y="1" width="32" height="14" rx="1.6" fill="none" stroke="${c}" stroke-width="1.4"/>
      <rect x="3.5" y="3.5" width="6" height="9" rx="0.8" fill="none" stroke="${c}" stroke-width="1"/>
      <line x1="6.5" y1="5.5" x2="6.5" y2="10.5" stroke="${c}" stroke-width="1.2"/>
      ${[0,1,2,3].map((i) => `<rect x="${12.5 + i * 5}" y="4.5" width="3.4" height="7" rx="0.5" fill="${c}"/>`).join('')}
      <circle cx="31" cy="8" r="1" fill="${c}"/>` },
    /* 框架式核心交换机：机箱框架 + 多条横向板卡槽 */
    chassis: { vb: [0, 0, 30, 36], box: [24, 30], body: `
      <rect x="1" y="1" width="28" height="34" rx="2" fill="none" stroke="${c}" stroke-width="1.6"/>
      ${[0,1,2,3,4].map((i) => `<rect x="4" y="${5 + i * 6}" width="22" height="4.2" rx="0.8" fill="none" stroke="${c}" stroke-width="0.9"/>`).join('')}
      <circle cx="26.5" cy="3.5" r="0.9" fill="${c}"/>` },
    /* 业务板卡：横排卡 + 一排光/电口 */
    linecard: { vb: [0, 0, 40, 14], box: [36, 12], body: `
      <rect x="1" y="1" width="38" height="12" rx="1.2" fill="none" stroke="${c}" stroke-width="1.4"/>
      ${[0,1,2,3,4,5].map((i) => `<rect x="${4 + i * 5.5}" y="4" width="3.4" height="6" rx="0.5" fill="${c}"/>`).join('')}
      <line x1="37" y1="2.5" x2="39.5" y2="2.5" stroke="${c}" stroke-width="1"/>` },
    /* 主控板：方板 + 中央控制芯片 + 引脚 */
    supervisor: { vb: [0, 0, 26, 26], box: [22, 22], body: `
      <rect x="1" y="1" width="24" height="24" rx="2" fill="none" stroke="${c}" stroke-width="1.4"/>
      <rect x="8" y="8" width="10" height="10" rx="1" fill="none" stroke="${c}" stroke-width="1.2"/>
      ${[0,1,2].map((i) => `<line x1="${9 + i * 4}" y1="8" x2="${9 + i * 4}" y2="4" stroke="${c}" stroke-width="0.9"/>`).join('')}
      ${[0,1,2].map((i) => `<line x1="${9 + i * 4}" y1="22" x2="${9 + i * 4}" y2="18" stroke="${c}" stroke-width="0.9"/>`).join('')}
      <circle cx="4.5" cy="5" r="1.1" fill="${c}"/>` },
    /* 视频解码器：机箱 + 屏幕/输出接口 —— 一台将多路视频解码上墙的设备 */
    decoder: { vb: [0, 0, 34, 20], box: [30, 16], body: `
      <rect x="1" y="1" width="32" height="18" rx="2" fill="none" stroke="${c}" stroke-width="1.4"/>
      <rect x="4" y="4" width="14" height="10" rx="1" fill="none" stroke="${c}" stroke-width="1"/>
      <path d="M6 11 l3 -3 2 2 3 -4 3 5" fill="none" stroke="${c}" stroke-width="0.9"/>
      ${[0,1,2].map((i) => `<rect x="${21 + i * 3.6}" y="5" width="2.6" height="8" rx="0.5" fill="${c}"/>`).join('')}
      <circle cx="31" cy="9" r="0.9" fill="${c}"/>` },
    /* 服务器/NVR：机架服务器 —— MDI server */
    server: { d: 'M4,1H20A1,1 0 0,1 21,2V6A1,1 0 0,1 20,7H4A1,1 0 0,1 3,6V2A1,1 0 0,1 4,1M4,9H20A1,1 0 0,1 21,10V14A1,1 0 0,1 20,15H4A1,1 0 0,1 3,14V10A1,1 0 0,1 4,9M4,17H20A1,1 0 0,1 21,18V22A1,1 0 0,1 20,23H4A1,1 0 0,1 3,22V18A1,1 0 0,1 4,17M9,5H10V3H9V5M9,13H10V11H9V13M9,21H10V19H9V21M5,3V5H7V3H5M5,11V13H7V11H5M5,19V21H7V19H5Z' },
    /* 路由器：扁盒 + 双天线 + 端口（设备形状） */
    router: { vb: [0, 0, 46, 26], box: [26, 15], body: `
      <rect x="1" y="10" width="44" height="14" rx="2.5" fill="none" stroke="${c}" stroke-width="1.7"/>
      <rect x="3.5" y="13.5" width="25" height="7.5" rx="1.2" fill="none" stroke="${c}" stroke-width="1"/>
      ${[0,1,2,3].map((i) => `<rect x="${5.6 + i * 5.4}" y="15.4" width="3.6" height="3.6" rx="0.6" fill="${c}"/>`).join('')}
      <circle cx="36.5" cy="17" r="1.3" fill="${c}"/><circle cx="40.5" cy="17" r="1.3" fill="${c}"/>
      <line x1="10" y1="10" x2="8" y2="2" stroke="${c}" stroke-width="1.6" stroke-linecap="round"/>
      <line x1="24" y1="10" x2="22" y2="2" stroke="${c}" stroke-width="1.6" stroke-linecap="round"/>
      <circle cx="7.7" cy="1.6" r="1.3" fill="${c}"/><circle cx="21.7" cy="1.6" r="1.3" fill="${c}"/>` },
    /* 无线AC（控制器）：1U 机架盒 + 天线信号波 —— 与吸顶AP（圆盘）区分开 */
    ac: { vb: [0, 0, 30, 24], box: [26, 15], body: `
      <rect x="2" y="10" width="26" height="11" rx="1.6" fill="none" stroke="${c}" stroke-width="1.6"/>
      <rect x="4" y="13" width="18" height="5" rx="1" fill="none" stroke="${c}" stroke-width="1"/>
      <circle cx="25.5" cy="15.5" r="1.1" fill="${c}"/>
      <line x1="9" y1="10" x2="7.5" y2="2.5" stroke="${c}" stroke-width="1.6" stroke-linecap="round"/>
      <circle cx="7.2" cy="1.9" r="1.2" fill="${c}"/>
      <path d="M13 8.5 A6 6 0 0 1 17 8.5" fill="none" stroke="${c}" stroke-width="1.4" stroke-linecap="round"/>
      <path d="M10.5 5.5 A10 10 0 0 1 19.5 5.5" fill="none" stroke="${c}" stroke-width="1.4" stroke-linecap="round"/>` },
    /* 无线AP（接入点）：吸顶AP（圆盘+信号波） */
    wifi: { vb: [0, 0, 24, 24], box: [19, 19], body: `
      <circle cx="12" cy="12" r="4.6" fill="none" stroke="${c}" stroke-width="1.7"/>
      <circle cx="12" cy="12" r="1.4" fill="${c}"/>
      <path d="M6.9 8.9 A7.2 7.2 0 0 1 17.1 8.9" fill="none" stroke="${c}" stroke-width="1.5" stroke-linecap="round"/>
      <path d="M4.2 6.2 A11 11 0 0 1 19.8 6.2" fill="none" stroke="${c}" stroke-width="1.5" stroke-linecap="round"/>` },
    /* 无线网桥：两端对打的桥端 + 中间无线链路（点对点桥接，成对安装） */
    bridge: { vb: [0, 0, 24, 24], box: [22, 22], body: `
      <rect x="2.5" y="13.5" width="5" height="7.5" rx="1" fill="none" stroke="${c}" stroke-width="1.5"/>
      <rect x="16.5" y="13.5" width="5" height="7.5" rx="1" fill="none" stroke="${c}" stroke-width="1.5"/>
      <circle cx="5" cy="11.5" r="1.5" fill="${c}"/><circle cx="19" cy="11.5" r="1.5" fill="${c}"/>
      <path d="M8.5 9.5 a5.5 5.5 0 0 1 0 7" fill="none" stroke="${c}" stroke-width="1.3" stroke-linecap="round"/>
      <path d="M15.5 9.5 a5.5 5.5 0 0 0 0 7" fill="none" stroke="${c}" stroke-width="1.3" stroke-linecap="round"/>
      <line x1="7.5" y1="17.5" x2="16.5" y2="17.5" stroke="${c}" stroke-width="1.2" stroke-dasharray="2.2 2"/>` },
    /* 通用设备：网络设备框 —— MDI network-outline */
    device: { d: 'M15,20A1,1 0 0,0 14,19H13V17H17A2,2 0 0,0 19,15V5A2,2 0 0,0 17,3H7A2,2 0 0,0 5,5V15A2,2 0 0,0 7,17H11V19H10A1,1 0 0,0 9,20H2V22H9A1,1 0 0,0 10,23H14A1,1 0 0,0 15,22H22V20H15M7,15V5H17V15H7Z' },
  };
  const ico = IC[key] || (key === 'nvr' || key === 'cvr' ? IC.server : IC.device);
  const rack = inCab && IC['rack_' + key];   /* 柜内形态：上架变体（目前 PDU） */
  const shape = rack ? IC['rack_' + key] : ico;
  /* 统一为 vb [x,y,w,h] + body 片段 */
  const vb = shape.vb || [0, 0, 24, 24];
  const body = shape.body || `<path d="${shape.d}" fill="${c}"/>`;
  const box = shape.box || [22, 22];
  const sc = Math.min(box[0] / vb[2], box[1] / vb[3]);   /* 内接 box，保持宽高比 */
  const ox = cx - (vb[0] + vb[2] / 2) * sc;              /* 中心对齐 (cx,cy) */
  const oy = cy - (vb[1] + vb[3] / 2) * sc;
  return `<g transform="translate(${ox},${oy}) scale(${sc})">${body}</g>`;
}
/* 图标名 → 中文名（系统图图例用）。枪机/半球、PDU 柜内外形态各自成项，
   图例里出现的项就是这张图上实际用到的形态。 */
const ICON_LABEL = {
  camera_bullet: '枪机', camera_dome: '半球', rack_camera_dome: '半球(柜内)', rack_camera_bullet: '枪机(柜内)',
  pdu: 'PDU', rack_pdu: 'PDU(柜内)', switch: '交换机', router: '路由器', ac: '无线AC', wifi: '无线AP',
  door: '门禁', intercom: '对讲', panel: '配电箱', ddc: 'DDC箱', sfp: '光模块',
  patch: '配线架', cablemgr: '理线架', exitbtn: '开门按钮', lock: '门锁',
  transceiver: '光纤收发器', chassis: '框架式核心交换机', linecard: '业务板卡', supervisor: '主控板',
  decoder: '视频解码器', bridge: '网桥',
  cabinet: '机柜/箱体', server: '服务器/NVR', device: '其他设备',
};
/* 图例里的一枚小图标（18×18 视图框，与图上设备图标同形状） */
function legendIconSvg(key, color) {
  return `<svg viewBox="0 0 18 18" width="18" height="18" class="sd-lg-ico" aria-hidden="true">${devIconSvg(key, 9, 9, color)}</svg>`;
}

/* 在系统图某层添加设备：定位/创建楼栋→楼层→位置，预设到设备表单 */
/* 点击「＋」：弹出添加菜单（机柜 / 箱体 / 设备 / 安装位置） */
async function floorMenu(buildingId, floorName) {
  const bld = (refs.buildings || []).find((b) => String(b.id) === String(buildingId));
  const body = `<div class="floor-menu"><p class="muted">在「${esc(bld ? bld.name : '')} · ${esc(floorName)}」添加：</p>
    <button class="btn primary" data-fn="floorAddCab" data-name="${esc(floorName)}">🗄 机柜</button>
    <button class="btn" data-fn="floorAddBox" data-name="${esc(floorName)}">📦 箱体</button>
    <button class="btn" data-fn="floorAddDev" data-name="${esc(floorName)}">📱 设备</button>
    <button class="btn" data-fn="floorAddLoc" data-name="${esc(floorName)}">📍 安装位置</button></div>`;
  /* 楼层名同样不再拼进 inline onclick（存储型 XSS 面）：改 data-* + 委托 */
  showModal('添加到 ' + floorName, body, null, {
    cancelText: '关闭',
    afterOpen: () => {
      const box = $('#modal-body'); if (!box) return;
      box.onclick = (e) => {
        const b = e.target.closest('[data-fn]'); if (!b || !b.dataset.fn) return;
        const fn = window[b.dataset.fn];
        if (typeof fn === 'function') fn(buildingId, b.dataset.name);
      };
    },
  });
}
/* 共用：找楼层（无则建） */
async function ensureFloor(buildingId, floorName) {
  let floor = (refs.floors || []).find((f) => String(f.building_id) === String(buildingId) && f.name === floorName);
  if (!floor) { floor = await apiPost('/api/floors', { name: floorName, building_id: buildingId }); await loadRef('floors', true); }
  return floor;
}
/* 楼栋无楼层时：添加楼层（支持批量：多个名称用 ，或 , 分隔；可选同时建默认安装位置） */
async function floorAddFloor(buildingId) {
  const bld = (refs.buildings || []).find((b) => String(b.id) === String(buildingId));
  const body = `<div class="form-field"><label>楼层名称（多个用 ，或 , 分隔）</label>
    <input id="fl_name" value="" placeholder="如 38F, B1F, 夹层" autocomplete="off">
    <div class="muted sm">一次可填多个，用逗号（全角/半角均可）分隔；同楼栋已存在或本批重复的自动跳过</div></div>
    <div class="form-field"><label>同时为每个新楼层建默认安装位置</label>
    <label class="chk"><input type="checkbox" id="fl_mkloc" checked> 建一个安装位置，名称：</label>
    <input id="fl_loc" value="弱电井" placeholder="如 弱电井 / 设备间" autocomplete="off">
    <div class="muted sm">取消勾选则只建楼层、不建位置</div></div>`;
  showModal('添加楼层 · ' + (bld ? bld.name : ''), body, async () => {
    const raw = $('#fl_name').value || '';
    /* 全角逗号、半角逗号都算分隔符；去空白、去空、本批去重（精确匹配，与后端 dup_in_parent 一致） */
    const names = [...new Set(raw.split(/[,，]/).map((s) => s.trim()).filter(Boolean))];
    if (!names.length) { toast('请填楼层名称（多个用逗号分隔）', 'error'); return; }
    const exist = new Set((refs.floors || []).filter((f) => String(f.building_id) === String(buildingId)).map((f) => f.name));
    const fresh = names.filter((n) => !exist.has(n));
    const skipped = names.length - fresh.length;
    if (!fresh.length) { toast('所选楼层已全部存在（' + skipped + ' 个）', 'error'); return; }
    const mkLoc = $('#fl_mkloc') ? $('#fl_mkloc').checked : false;
    const locName = (($('#fl_loc') ? $('#fl_loc').value : '') || '').trim();
    const doLoc = mkLoc && !!locName;
    const okList = [], failList = [], locFail = [];
    for (const n of fresh) {
      try {
        const f = await apiPost('/api/floors', { name: n, building_id: buildingId });
        okList.push(n);
        if (doLoc && f && f.id) {
          try { await apiPost('/api/locations', { name: locName, floor_id: f.id }); }
          catch (le) { locFail.push(n + '·' + locName + '：' + ((le && le.message) || '失败')); }
        }
      } catch (e) { failList.push(n + '：' + ((e && e.message) || '失败')); }
    }
    if (!okList.length) { toast('添加失败：' + (failList[0] || '未知错误'), 'error'); return; }
    closeModal();
    await loadRef('floors', true);
    if (doLoc) await loadRef('locations', true);
    renderSysDiagram(buildingId);
    const skipTxt = skipped ? '（跳过已存在 ' + skipped + ' 个）' : '';
    const locTxt = doLoc ? '，每个含位置「' + locName + '」' : '';
    const allFail = failList.concat(locFail);
    if (!allFail.length) toast('已添加 ' + okList.length + ' 个楼层' + locTxt + skipTxt);
    else toast('已添加 ' + okList.length + ' 个楼层' + locTxt + skipTxt + '；失败 ' + allFail.length + ' 个：' + allFail[0], 'error');
  });
}
/* 点击楼层标签：编辑楼层（改名）+ 删除。仅限数据库里已有的楼层实体；
   标签解析出的楼层（无实体）提示先添加为正式楼层。 */
async function floorEdit(buildingId, floorName) {
  const bld = (refs.buildings || []).find((b) => String(b.id) === String(buildingId));
  const floor = (refs.floors || []).find((f) => String(f.building_id) === String(buildingId) && f.name === floorName);
  if (!floor) { toast('该楼层是标签解析出的，请先「＋ 添加楼层」创建后再编辑', 'error'); return; }
  const body = `<div class="form-field"><label>楼层名称</label><input id="fl_name" value="${esc(floorName)}" placeholder="如 38F / B1F / 夹层"></div>
    <div class="form-actions"><button class="btn danger" id="fl_del" type="button">🗑 删除楼层</button></div>`;
  showModal('编辑楼层 · ' + (bld ? bld.name : ''), body, async () => {
    const name = $('#fl_name').value.trim();
    if (!name) { toast('请填楼层名称', 'error'); return; }
    if (name === floorName) { closeModal(); return; }
    try {
      await apiPut('/api/floors/' + floor.id, { name, building_id: floor.building_id });
      closeModal(); toast('已更新楼层'); await loadRef('floors', true); renderSysDiagram(buildingId);
    } catch (e) { toast(e.message, 'error'); }
  }, {
    /* 删除按钮走委托（不拼 inline onclick，楼层名是用户数据） */
    afterOpen: () => { const d = $('#fl_del'); if (d) d.addEventListener('click', () => floorDelete(buildingId, floor.id, floorName)); },
  });
}
/* 删除楼层：位置的 floor_id 由外键 SET NULL，位置/资产保留但脱离该楼层 */
async function floorDelete(buildingId, floorId, floorName) {
  const locs = (refs.locations || []).filter((l) => String(l.floor_id) === String(floorId));
  let msg = '确认删除楼层「' + floorName + '」？';
  if (locs.length) msg += ' 该楼层下有 ' + locs.length + ' 个安装位置，删除后这些位置（及其资产）将保留、但脱离该楼层。';
  if (!confirm(msg)) return;
  try {
    await apiDel('/api/floors/' + floorId);
    closeModal(); toast('已删除楼层');
    await Promise.all([loadRef('floors', true), loadRef('locations', true)]);
    renderSysDiagram(buildingId);
  } catch (e) { toast(e.message, 'error'); }
}
/* 添加安装位置 */
async function floorAddLoc(buildingId, floorName) {
  const floor = await ensureFloor(buildingId, floorName);
  closeModal();
  await renderEntityForm('locations', null, { floor_id: floor.id });
}
/* 编辑安装位置（系统图位置标题栏点击） */
async function locEdit(locId) {
  await renderEntityForm('locations', locId);
}
/* 安装位置「+」图块（设备序列末位）：点击弹添加菜单，直接落在该位置 */
function locAddSvg(locId, x, y) {
  const cx = x + SYS_ICON_W / 2, cy = y + 20;   /* 与设备图标垂直中心对齐 */
  return `<g class="sd-locadd" role="button" tabindex="0" aria-label="在当前位置添加设备/箱体/机柜"
      data-loc="${locId}" onclick="locAddMenu(${locId})"
      onkeydown="if(event.key==='Enter'){locAddMenu(${locId})}">
    <rect x="${cx - 18}" y="${cy - 18}" width="36" height="36" rx="5" fill="#0e1a2f" stroke="#3b82f6" stroke-width="1.5" stroke-dasharray="4 3"/>
    <text x="${cx}" y="${cy + 6}" fill="#3b82f6" font-size="22" text-anchor="middle">+</text>
  </g>`;
}
/* 点安装位置「+」→ 弹添加菜单：设备 / 箱体 / 机柜（预填该位置，添加后即出现在该位置设备序列） */
function locAddMenu(locId) {
  const loc = (refs.locations || []).find((l) => String(l.id) === String(locId));
  const body = `<div class="floor-menu"><p class="muted">在「${esc(loc ? loc.name : '')}」添加：</p>
    <button class="btn primary" data-fn="locAddDev">📱 设备</button>
    <button class="btn" data-fn="locAddBox">📦 箱体</button>
    <button class="btn" data-fn="locAddCab">🗄 机柜</button></div>`;
  showModal('添加到 ' + (loc ? loc.name : ''), body, null, {
    cancelText: '关闭',
    afterOpen: () => {
      const box = $('#modal-body'); if (!box) return;
      box.onclick = (e) => {
        const b = e.target.closest('[data-fn]'); if (!b || !b.dataset.fn) return;
        const fn = window[b.dataset.fn];
        if (typeof fn === 'function') fn(locId);
      };
    },
  });
}
/* 直接在所选安装位置添加：设备 / 箱体 / 机柜（预填 location_id） */
async function locAddDev(locId) { closeModal(); await assetForm(null, { location_id: locId }, 'device'); }
async function locAddBox(locId) { closeModal(); await assetForm(null, { location_id: locId }, 'panel'); }
async function locAddCab(locId) { closeModal(); await renderEntityForm('cabinets', null, { location_id: locId }); }
/* 删除安装位置：该位置下设备/机柜保留、但脱离该位置（FK ON DELETE SET NULL）。
   与楼层删除（floorDelete）同语义。 */
async function locDelete(locId) {
  const all = await getAssetsCached().catch(() => []);
  const cabs = await apiGet('/api/cabinets?location_id=' + locId + '&limit=100000').catch(() => []);
  const nDev = (all || []).filter((a) => String(a.location_id) === String(locId)).length;
  let msg = '确认删除该安装位置？';
  if (nDev || (cabs || []).length) {
    msg += ` 该位置下有 ${nDev} 台设备${(cabs || []).length ? '、' + (cabs || []).length + ' 个机柜' : ''}，`
      + '删除后这些将保留、但脱离该位置。';
  }
  if (!confirm(msg)) return;
  try {
    await apiDel('/api/locations/' + locId);
    await loadRef('locations', true);
    invalidateAssetsCache();
    closeModal(); toast('已删除位置'); refreshCurrent();
  } catch (e) { toast(e.message || '删除失败', 'error'); }
}
/* 添加机柜：机柜=cabinets 表实体（机柜视图 U 位图用），挂在所选安装位置下 */
async function floorAddCab(buildingId, floorName) {
  closeModal();
  const floor = await ensureFloor(buildingId, floorName);
  // 找该楼层下的安装位置（默认首个或建一个「弱电井/设备间」）
  let loc = (await apiGet('/api/locations?floor_id=' + floor.id))[0];
  if (!loc) {
    loc = await apiPost('/api/locations', { name: '未分区', floor_id: floor.id });
    await loadRef('locations', true);
  }
  await renderEntityForm('cabinets', null, { location_id: loc.id });
}
/* 添加箱体：箱体=kind=panel（配电箱/分电箱/DDC箱/端子箱）的模型实例 */
async function floorAddBox(buildingId, floorName) {
  closeModal();
  await sysAddAt(buildingId, floorName, 'panel');
}

/* ---------- 机柜视图（位置子视图 · 只读 U 位图） ---------- */
/* 楼层 → 机柜视图：一层多位置时先选位置 */
async function showLocationCabinetsForFloor(buildingId, floorName) {
  const floor = (refs.floors || []).find((x) => String(x.building_id) === String(buildingId) && x.name === floorName);
  if (!floor) { toast('该楼层是标签解析出的，请先「＋ 添加楼层」创建后再查看', 'error'); return; }
  const locs = (refs.locations || []).filter((x) => String(x.floor_id) === String(floor.id));
  if (!locs.length) { toast('该楼层暂无安装位置，先「＋ → 安装位置」添加', 'error'); return; }
  if (locs.length === 1) { showLocationCabinets(locs[0].id); return; }
  const body = '<div class="floor-menu"><p class="muted">选择「' + esc(floorName) + '」的安装位置：</p>' +
    locs.map((l) => `<button class="btn" data-loc="${l.id}">📍 ${esc(l.name)}</button>`).join('') + '</div>';
  showModal('机柜视图 · ' + floorName, body, null, { cancelText: '关闭', afterOpen: () => {
    const box = $('#modal-body'); if (!box) return;
    box.onclick = (e) => { const b = e.target.closest('[data-loc]'); if (b) { closeModal(); showLocationCabinets(Number(b.dataset.loc)); } };
  } });
}
/* 位置详情：机柜列表 + 每个机柜可展开 U 位图 */
async function showLocationCabinets(locId) {
  const loc = (refs.locations || []).find((x) => String(x.id) === String(locId));
  const [cabs, assets] = await Promise.all([
    apiGet('/api/cabinets?location_id=' + locId + '&limit=100000').catch(() => []),
    apiGet('/api/assets?location_id=' + locId + '&limit=100000').catch(() => []),
  ]);
  let body = '<div class="loc-cab-view">';
  body += `<div class="loc-cab-head"><b>${esc(loc ? loc.name : ('#' + locId))}</b>
    <span class="muted sm">机柜 ${(cabs || []).length} · 设备 ${(assets || []).length} · 点击机柜展开 U 位图</span></div>`;
  if (!(cabs || []).length) {
    body += '<div class="muted">该位置暂无标准机柜。点下方「＋ 添加机柜」创建，U 位图自动生成。</div>';
  } else {
    body += (cabs || []).map((c) => cabCardHtml(c, assets)).join('');
  }
  body += `<div style="margin-top:12px"><button class="btn primary" data-cabadd="${locId}">＋ 添加机柜</button></div></div>`;
  showModal('机柜视图 · ' + (loc ? loc.name : ''), body, null, {
    cancelText: '关闭', saveText: null,
    afterOpen: () => {
      const box = $('#modal-body'); if (!box) return;
      /* 添加机柜按钮：data-cabadd=位置id，委托避免拼 inline onclick */
      const add = box.querySelector('[data-cabadd]');
      if (add) add.addEventListener('click', () => { closeModal(); renderEntityForm('cabinets', null, { location_id: Number(add.dataset.cabadd) }); });
      box.querySelectorAll('.cab-card-head').forEach((h) => {
        h.addEventListener('click', () => cabToggle(Number(h.dataset.cab)));
        h.addEventListener('keydown', (e) => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); cabToggle(Number(h.dataset.cab)); } });
      });
      /* 删除机柜：确认（柜内有设备则提示回退）→ 删 → 刷新该位置机柜视图 */
      box.querySelectorAll('[data-cabdel]').forEach((d) => {
        d.addEventListener('click', () => cabDel(Number(d.dataset.cabdel), locId, Number(d.dataset.cabn)));
      });
    },
  });
}
/* 删除机柜：柜内设备回退未上架（保留设备本体），机柜本身删除 */
async function cabDel(cabId, locId, n) {
  const msg = n > 0
    ? `机柜内有 ${n} 台设备。删除后这些设备将退回「未上架」（设备本身保留）。\n确认删除机柜？`
    : '确认删除该机柜？';
  if (!confirm(msg)) return;
  try {
    await apiDel('/api/cabinets/' + cabId);
    toast('已删除机柜');
    closeModal();
    await Promise.all([loadRef('cabinets', true), loadRef('assets', true)]);
    invalidateAssetsCache(); invalidateTopoCache();
    showLocationCabinets(locId);
  } catch (e) { toast(e.message || '删除失败', 'error'); }
}
/* 机柜卡片：名称/U数/设备数 + 可展开 U 位图 + 删除 */
function cabCardHtml(cab, assets) {
  const n = (assets || []).filter((a) => String(a.cabinet_id) === String(cab.id)).length;
  const sys = refName('systems', cab.system_id);
  return `<div class="cab-card"><div class="cab-card-head" role="button" tabindex="0" data-cab="${cab.id}"
      aria-expanded="false"><span class="cab-name"><b>${esc(cab.name)}</b>
      <span class="muted sm">${Number(cab.rack_units) || '?'}U · ${n} 台${sys ? ' · ' + esc(sys) : ''}</span></span>
      <span class="cab-toggle">▸</span></div>
    <div class="cab-body" id="cab-body-${cab.id}" hidden></div>
    <div class="cab-foot"><button class="btn danger sm" data-cabdel="${cab.id}" data-cabn="${n}">🗑 删除机柜</button></div></div>`;
}
/* 展开/收起机柜 U 位图（首次展开时拉数据） */
async function cabToggle(cabId) {
  const body = $('#cab-body-' + cabId);
  if (!body) return;
  const head = body.closest('.cab-card')?.querySelector('.cab-card-head');
  if (!body.hidden) { body.hidden = true; if (head) head.setAttribute('aria-expanded', 'false'); return; }
  const cab = (await apiGet('/api/cabinets?limit=100000').catch(() => [])).find((c) => String(c.id) === String(cabId));
  const assets = await apiGet('/api/assets?cabinet_id=' + cabId + '&limit=100000').catch(() => []);
  body.innerHTML = rackElevationHtml(cab, assets);
  body.hidden = false;
  if (head) head.setAttribute('aria-expanded', 'true');
  /* U 位「+」：直接打开「上架到机柜」弹窗（含 PDU/配线架/理线架 按钮）；「-」：快速下架该 U 位设备 */
  const total = Math.max(1, Number(cab && cab.rack_units) || 42);
  body.querySelectorAll('.rack-add').forEach((r) => r.addEventListener('click', () => mountCabinet(cabId, total, Number(r.dataset.u))));
  body.querySelectorAll('.rack-rm').forEach((r) => r.addEventListener('click', () => unmountAsset(Number(r.dataset.asset), cabId)));
}
/* 打开单个机柜管理视图：U位图 + 柜内设备（上/下架）+ 编辑/删除 */
async function openCabinet(cabId) {
  const cab = (await apiGet('/api/cabinets?limit=100000').catch(() => [])).find((c) => String(c.id) === String(cabId));
  if (!cab) { toast('机柜不存在', 'error'); return; }
  const assets = await apiGet('/api/assets?cabinet_id=' + cabId + '&limit=100000').catch(() => []);
  const total = Math.max(1, Number(cab.rack_units) || 42);
  let body = '<div class="loc-cab-view">';
  body += `<div class="loc-cab-head"><b>🗄 ${esc(cab.name)}</b>
    <span class="muted sm">${total}U · 柜内 ${(assets || []).length} 台</span></div>`;
  /* 双栏布局：U 位图左、柜内设备+操作按钮右侧空白处（避免纵向堆叠页面过长）；
     真手机（≤640px）放不下两栏时回到上下堆叠（见 style.css .cab-layout） */
  body += `<div class="cab-layout">
    <div class="cab-elev-wrap" style="overflow:auto;max-height:420px">${rackElevationHtml(cab, assets)}</div>
    <div class="cab-side">`;
  if ((assets || []).length) {
    body += '<div class="cab-dev-list"><div class="muted sm" style="margin-top:8px">柜内设备：</div>' +
      (assets || []).map((a) => `<div class="cab-dev-row" style="display:flex;align-items:center;gap:8px;margin-top:4px">
        <span class="cab-dev-ico"><svg viewBox="0 0 24 20" aria-hidden="true">${devIconSvg(modelIconKey(a), 12, 10, sysColor(a.system_id), true)}</svg></span>
        <span style="flex:1;min-width:0;white-space:nowrap;overflow:hidden;text-overflow:ellipsis">${esc(String(a.asset_tag || ('#' + a.id)))}</span>
        <span class="muted sm">U${esc(a.rack_unit || '—')}</span>
        <button class="btn sm" data-unmount="${a.id}">⬇ 下架</button></div>`).join('') + '</div>';
  } else {
    body += '<div class="muted sm" style="margin-top:8px">柜内暂无设备。点「上架设备」把设备放进来。</div>';
  }
  body += `<div class="cab-ops" style="margin-top:12px;display:flex;gap:8px;flex-wrap:wrap;align-items:center">
    <button class="btn primary" data-cabmenu>＋ 添加</button>
    <span class="cab-addmenu" hidden>
      <button class="btn" data-cabadd="mount">⬆ 上架设备</button>
      <button class="btn" data-cabadd="PDU">🔌 PDU</button>
      <button class="btn" data-cabadd="配线架">🗂 配线架</button>
      <button class="btn" data-cabadd="理线架">🧵 理线架</button>
    </span>
    <button class="btn" data-cabedit="${cabId}">✏️ 编辑机柜</button>
    <button class="btn danger" data-cabdel="${cabId}" data-cabn="${(assets || []).length}">🗑 删除机柜</button></div></div></div></div>`;
  showModal('机柜 · ' + cab.name, body, null, {
    cancelText: '关闭', saveText: null,
    afterOpen: () => {
      const box = $('#modal-body'); if (!box) return;
      const ed = box.querySelector('[data-cabedit]');
      if (ed) ed.addEventListener('click', () => { closeModal(); renderEntityForm('cabinets', cabId); });
      const del = box.querySelector('[data-cabdel]');
      if (del) del.addEventListener('click', () => cabDel(cabId, cab.location_id, Number(del.dataset.cabn)));
      const mo = box.querySelector('[data-cabmount]');
      if (mo) mo.addEventListener('click', () => mountCabinet(cabId, total));
      /* 「＋ 添加」下拉：上架设备 / PDU / 配线架 / 理线架（点击展开、选中收起） */
      const cm = box.querySelector('[data-cabmenu]');
      const am = box.querySelector('.cab-addmenu');
      if (cm && am) cm.addEventListener('click', () => { am.hidden = !am.hidden; });
      box.querySelectorAll('.cab-addmenu [data-cabadd]').forEach((b) => b.addEventListener('click', () => {
        const fn = b.dataset.cabadd;
        if (am) am.hidden = true;
        if (fn === 'mount') mountCabinet(cabId, total);
        else quickAddRackItem(cabId, fn);
      }));
      box.querySelectorAll('[data-unmount]').forEach((b) => b.addEventListener('click', () => unmountAsset(Number(b.dataset.unmount), cabId)));
      /* U 位「+」：直接打开「上架到机柜」弹窗（含 PDU/配线架/理线架 按钮）；「-」：快速下架该 U 位设备 */
      box.querySelectorAll('.rack-add').forEach((r) => r.addEventListener('click', () => mountCabinet(cabId, total, Number(r.dataset.u))));
      box.querySelectorAll('.rack-rm').forEach((r) => r.addEventListener('click', () => unmountAsset(Number(r.dataset.asset), cabId)));
    },
  });
}
/* 上架设备到机柜：选设备 + U位 → PUT cabinet_id/rack_unit。
   presetU=预选 U 位（点 U 位「+」时传）。设备默认按当前区域（机柜所在安装位置）过滤。 */
async function mountCabinet(cabId, total, presetU) {
  const cab = (await apiGet('/api/cabinets?limit=100000').catch(() => [])).find((c) => String(c.id) === String(cabId));
  const locId = cab && cab.location_id;
  const locName = refName('locations', locId) || ('#' + (locId || 0));
  const all = await getAssetsCached().catch(() => []);
  /* 机箱板卡/主控不能单独上架机柜：它们是机箱的子资产，上架会脱离机箱造成重复/矛盾 */
  const free = (all || []).filter((a) => !a.cabinet_id && !isBayCard(a, all));
  if (!free.length) { toast('没有可上架的设备（全部已上架或未添加设备）', 'error'); return; }
  /* 当前区域过滤：机柜所在安装位置的未上架设备 */
  const sameLoc = free.filter((a) => String(a.location_id) === String(locId));
  const list = sameLoc.length ? sameLoc : free;
  const fellBack = !sameLoc.length;
  const optsFor = (arr) => arr.map((a) => `<option value="${a.id}">${esc(String(a.asset_tag || ('#' + a.id)))}</option>`).join('');
  const preU = Math.max(1, Math.min(Number(presetU) || total, total));
  const body = `<div class="floor-menu"><p class="muted">选择要上架的设备<span class="muted sm">（当前区域：${esc(locName)}）</span></p>
    <select id="mount-dev" class="inp">${optsFor(list)}</select>
    ${fellBack ? '<div class="muted sm" style="margin-top:6px">当前区域暂无未上架设备，已显示全部。</div>' : ''}
    <div style="margin-top:8px"><label class="muted sm">U位（1-${total}，U1 在最底）</label><br>
    <input id="mount-u" class="inp" type="number" min="1" max="${total}" value="${preU}" style="width:90px"></div>
    ${free.length > sameLoc.length ? '<div style="margin-top:8px"><button class="btn sm" id="mount-all">显示全部设备</button><span class="muted sm" id="mount-all-hint" hidden>已切到全部 ${free.length} 台</span></div>' : ''}
    <div style="margin-top:10px;padding-top:8px;border-top:1px solid rgba(148,163,184,.2)">
      <p class="muted sm" style="margin:0 0 6px">或直接加配件到所选 U 位：</p>
      <div style="display:flex;gap:6px;flex-wrap:wrap">
        <button type="button" class="btn sm" data-rackadd="PDU">🔌 PDU</button>
        <button type="button" class="btn sm" data-rackadd="配线架">🗂 配线架</button>
        <button type="button" class="btn sm" data-rackadd="理线架">🧵 理线架</button>
      </div>
    </div>
  </div>`;
  showModal('上架到机柜', body, async () => {
    const sel = $('#modal-body').querySelector('#mount-dev'), uin = $('#modal-body').querySelector('#mount-u');
    if (!sel || !uin) return;
    if (!sel.value) { toast('请选择设备', 'error'); return; }
    const id = Number(sel.value), u = parseInt(String(uin.value), 10) || 1;
    /* B1：上架前校验目标 U 位区间不越界、不与柜内已占设备重叠
       （U 位「+」路径已规避，但手动改 U 位/「上架设备」按钮可写冲突） */
    const target = (all || []).find((a) => Number(a.id) === id);
    const rh = Math.max(1, Number(target && target.model_rack_height) || 1);
    if (u + rh - 1 > total) { toast(`U${u}-U${u + rh - 1} 超出机柜 ${total}U`, 'error'); return; }
    const occ = new Set();
    (all || []).forEach((a) => {
      if (String(a.cabinet_id) !== String(cabId) || Number(a.id) === id) return;
      const ru = Math.max(1, parseInt(String(a.rack_unit), 10) || 1);
      const rh2 = Math.max(1, Number(a.model_rack_height) || 1);
      for (let k = ru; k < ru + rh2; k++) occ.add(k);
    });
    for (let k = u; k < u + rh; k++) if (occ.has(k)) { toast(`U${k} 已被柜内设备占用`, 'error'); return; }
    try {
      /* 上架：入柜 + U位；同步安装位置到机柜所在位置（设备物理在柜处） */
      const upd = { cabinet_id: cabId, rack_unit: String(Math.max(1, Math.min(u, total))) };
      if (cab && cab.location_id) upd.location_id = cab.location_id;
      await apiPut('/api/assets/' + id, upd);
      invalidateAssetsCache();
      toast('已上架');
      closeModal();
      refreshCurrent();
      openCabinet(cabId);
    } catch (e) { toast(e.message || '上架失败', 'error'); }
  }, { saveText: '上架', afterOpen: () => {
    const box = $('#modal-body');
    /* 配件按钮：直接读当前 U 位输入框，把 PDU/配线架/理线架上架到该 U 位 */
    box.querySelectorAll('[data-rackadd]').forEach((b) => b.addEventListener('click', async () => {
      const uin = box.querySelector('#mount-u');
      const u = uin ? parseInt(String(uin.value), 10) || 1 : 1;
      if (u < 1 || u > total) { toast(`U位须在 1-${total} 之间`, 'error'); return; }
      const occ = new Set();
      (all || []).forEach((a) => {
        if (String(a.cabinet_id) !== String(cabId)) return;
        const ru = Math.max(1, parseInt(String(a.rack_unit), 10) || 1);
        const rh2 = Math.max(1, Number(a.model_rack_height) || 1);
        for (let k = ru; k < ru + rh2; k++) occ.add(k);
      });
      if (occ.has(u)) { toast(`U${u} 已被柜内设备占用，请换一个空 U 位`, 'error'); return; }
      await quickAddRackItem(cabId, b.dataset.rackadd, u);
    }));
    const btn = box.querySelector('#mount-all');
    if (btn) btn.addEventListener('click', () => {
      const sel = box.querySelector('#mount-dev');
      sel.innerHTML = optsFor(free);
      btn.hidden = true;
      const hint = box.querySelector('#mount-all-hint'); if (hint) hint.hidden = false;
    });
  } });
}
/* 下架设备：移出机柜（设备保留） */
async function unmountAsset(assetId, cabId) {
  if (!confirm('将该设备下架（移出机柜，设备保留）？')) return;
  try {
    await apiPut('/api/assets/' + assetId, { cabinet_id: null, rack_unit: '' });
    invalidateAssetsCache();
    toast('已下架');
    closeModal();
    refreshCurrent();
    openCabinet(cabId);
  } catch (e) { toast(e.message || '下架失败', 'error'); }
}
/* 快速加入机柜配件（PDU/配线架/理线架）：确保设备分类+默认模型存在，自动放到首个空 U 位 */
/* U 位「+」选择菜单：不光能上架设备，还能在该 U 位加入 PDU/配线架/理线架。 */
async function quickAddRackItem(cabId, typeName, prefU) {
  const cab = (await apiGet('/api/cabinets?limit=100000').catch(() => [])).find((c) => String(c.id) === String(cabId));
  if (!cab) { toast('机柜不存在', 'error'); return; }
  const total = Math.max(1, Number(cab.rack_units) || 42);
  const inCab = await apiGet('/api/assets?cabinet_id=' + cabId + '&limit=100000').catch(() => []);
  const occupied = new Set();
  (inCab || []).forEach((a) => {
    const ru = Math.max(1, parseInt(String(a.rack_unit), 10) || 1);
    const rh = Math.max(1, Number(a.model_rack_height) || 1);
    for (let u = ru; u < ru + rh; u++) occupied.add(u);
  });
  let u = prefU || 0;
  /* 优先落位在用户点的那个空 U（点「+」处必为空）；被占用/越界则回退找第一个空位 */
  if (!(u >= 1 && u <= total && !occupied.has(u))) { u = 1; while (u <= total && occupied.has(u)) u++; }
  if (u > total) { toast('机柜已满，无空 U 位', 'error'); return; }
  try {
    /* 机柜可能未挂系统（system_id=0/空）：system_id 有 FK REFERENCES systems，
       传 0 会 FOREIGN KEY 失败（修复：仅 >0 时携带） */
    const sysId = Number(cab.system_id) > 0 ? Number(cab.system_id) : 0;
    /* 确保设备分类（PDU/配线架/理线架）存在 */
    let dt = (await apiGet('/api/device_types?limit=100000').catch(() => [])).find((x) => String(x.name) === typeName);
    if (!dt) {
      const dtBody = { name: typeName, rack_mount: 1 };
      if (sysId > 0) dtBody.system_id = sysId;
      dt = await apiPost('/api/device_types', dtBody);
    }
    /* 确保该分类的默认模型存在（1U 机架式） */
    let model = (await apiGet('/api/models?device_type_id=' + dt.id + '&limit=100000').catch(() => [])).find((x) => String(x.kind) === 'device');
    if (!model) model = await apiPost('/api/models', { name: typeName, device_type_id: dt.id, kind: 'device', rack_height: 1, rack_units: 1, appearance: '1u-rack' });
    /* 生成不重复的资产编号 */
    const allA = await getAssetsCached().catch(() => []);
    const base = `${typeName}-${cab.name || ('柜' + cabId)}-U${u}`;
    let tag = base, n = 2;
    while ((allA || []).some((a) => a.asset_tag === tag)) tag = `${base}-${n++}`;
    const assetBody = {
      asset_tag: tag, model_id: model.id, device_type_id: dt.id,
      location_id: cab.location_id, cabinet_id: cabId, rack_unit: String(u),
      status: '在用',
    };
    if (sysId > 0) assetBody.system_id = sysId;
    await apiPost('/api/assets', assetBody);
    invalidateAssetsCache();
    toast('已加入 ' + typeName + ' @ U' + u);
    closeModal();
    refreshCurrent();
    openCabinet(cabId);
  } catch (e) { toast(e.message || ('加入 ' + typeName + ' 失败'), 'error'); }
}
/* U 位侧视图（rack elevation）：竖条机柜 + 按 rack_unit 定位的设备块。
   空 U 位右侧渲染「+」快速上架到该 U 位；点击设备块跳设备详情。U1 在底部。 */
function rackElevationHtml(cab, assets) {
  const total = Math.max(1, Number(cab && cab.rack_units) || 42);
  const UH = 20, W = 330, LBL = 36, PAD = 6;
  const H = PAD * 2 + total * UH;
  const devs = (assets || []).map((a) => {
    const ru = Math.max(1, parseInt(String(a.rack_unit), 10) || 1);
    const rh = Math.max(1, Number(a.model_rack_height) || 1);
    return { a, ru, rh };
  }).filter((d) => d.ru + d.rh - 1 <= total);
  /* 已占用的 U 位集合 + 占用者映射（下架「-」指向具体设备） */
  const occupied = new Set();
  const uOwner = {};
  devs.forEach((d) => { for (let u = d.ru; u < d.ru + d.rh; u++) { occupied.add(u); uOwner[u] = d.a.id; } });
  /* 多 U 设备只渲染一个「-」：取每台设备的最高 U 位（ru+rh-1）作为锚点，
     其余被占 U 位不再画「-」，避免 3U 设备出现 3 个下架按钮（用户反馈）。 */
  const uAnchor = new Set(devs.map((d) => d.ru + d.rh - 1));
  let s = `<div class="rack-wrap"><svg class="rack-svg" width="${W}" height="${H}" viewBox="0 0 ${W} ${H}" role="img" aria-label="机柜 ${esc(cab ? cab.name : '')} U位图">`;
  s += `<rect x="${LBL}" y="0" width="${W - LBL}" height="${H}" fill="#0d1326" stroke="#3b82f6" stroke-width="2" rx="4"/>`;
  for (let u = 1; u <= total; u++) {
    const yTop = (total - u) * UH;
    /* U 位刻度用 #94a3b8（原 #64748b 在 #0d1326 上仅 3.88:1，低于 WCAG AA 4.5:1） */
    s += `<text x="${LBL - 6}" y="${yTop + UH - 5}" fill="#94a3b8" font-size="10" text-anchor="end">U${u}</text>`;
    s += `<line x1="${LBL}" y1="${yTop + UH}" x2="${W - 2}" y2="${yTop + UH}" stroke="#1e2a44" stroke-width="0.5"/>`;
  }
  devs.forEach((d) => {
    const yTop = (total - (d.ru + d.rh - 1)) * UH;
    const h = d.rh * UH - 3;
    const color = sysColor(d.a.system_id);
    /* 名称完整渲染：不再 slice(-14) 掐头（只留后 14 位会把「THWTJ-S5735-」型号前缀丢掉）。
       手机端 SVG 被缩放（330px 宽图缩到屏宽），原先 10px 单行 + textLength 挤成一团几乎看不清。
       改为字号 12/11 + CSS 类 .rk-name/.rk-ip 在窄屏放大；2U+ 且带 IP 时分两行（块更高放得下），
       1U 设备仍单行「编号 · IP」，保证 IP 信息不丢。 */
    const fullName = String(d.a.asset_tag || ('#' + d.a.id));
    const ip = d.a.ip_address ? String(d.a.ip_address) : '';
    const twoLine = h >= 32 && !!ip;                 /* 2U 及以上且带 IP → 两行 */
    const avail = W - LBL - 24;
    const squeeze = (s) => s.length * 6.4 > avail ? ` textLength="${avail}" lengthAdjust="spacingAndGlyphs"` : '';
    let nameText;
    if (twoLine) {
      const cy = yTop + h / 2;
      nameText = `<text class="rk-name" x="${LBL + 10}" y="${cy - 3}" fill="#e2e8f0" font-size="12"${squeeze(fullName)}>${esc(fullName)}</text>`
        + `<text class="rk-ip" x="${LBL + 10}" y="${cy + 11}" fill="#94a3b8" font-size="10"${squeeze(ip)}>${esc(ip)}</text>`;
    } else {
      const label = fullName + (ip ? ' · ' + ip : '');
      nameText = `<text class="rk-name" x="${LBL + 10}" y="${yTop + h / 2 + 4}" fill="#e2e8f0" font-size="11"${squeeze(label)}>${esc(label)}</text>`;
    }
    s += `<g class="rack-dev" role="button" tabindex="0" aria-label="${esc(fullName)}" onclick="showDeviceView(${d.a.id})">
      <title>${esc(fullName)}${ip ? ' · ' + esc(ip) : ''}</title>
      <rect x="${LBL + 4}" y="${yTop + 1.5}" width="${W - LBL - 12}" height="${h}" rx="3"
        fill="${color}" fill-opacity="0.22" stroke="${color}" stroke-width="1.5"/>
      ${nameText}</g>`;
  });
  /* 「+」「-」按钮绘制在设备块之后（SVG 上层）：设备块 .rack-dev 有 onclick=showDeviceView，
     若按钮先画、设备块后画，设备块 rect 会覆盖按钮 → 点击进交换机视图而非下架（用户反馈）。
     透明热区 rect 扩大点击带（整条右侧），pointer-events=all 保证命中。 */
  for (let u = 1; u <= total; u++) {
    const yTop = (total - u) * UH;
    if (!occupied.has(u)) {
      s += `<g class="rack-add" role="button" tabindex="0" aria-label="在U${u}上架设备" data-u="${u}">
        <rect x="${W - 32}" y="${yTop}" width="30" height="${UH}" fill="transparent" pointer-events="all"/>
        <circle cx="${W - 15}" cy="${yTop + UH / 2}" r="7" fill="#0ea5e9"/>
        <text x="${W - 15}" y="${yTop + UH / 2 + 4}" fill="#08101f" font-size="12" font-weight="bold" text-anchor="middle">+</text></g>`;
    } else if (uAnchor.has(u)) {
      s += `<g class="rack-rm" role="button" tabindex="0" aria-label="下架U${u}设备" data-u="${u}" data-asset="${uOwner[u]}">
        <rect x="${W - 32}" y="${yTop}" width="30" height="${UH}" fill="transparent" pointer-events="all"/>
        <circle cx="${W - 15}" cy="${yTop + UH / 2}" r="7" fill="#ef4444"/>
        <text x="${W - 15}" y="${yTop + UH / 2 + 4}" fill="#08101f" font-size="12" font-weight="bold" text-anchor="middle">-</text></g>`;
    }
  }
  s += '</svg></div>';
  return s;
}

/* 添加设备：kind=device 的模型实例 */
async function floorAddDev(buildingId, floorName) {
  closeModal();
  await sysAddAt(buildingId, floorName, 'device');
}
async function sysAddAt(buildingId, floorName, kind) {
  const bld = (refs.buildings || []).find((b) => String(b.id) === String(buildingId));
  const floor = await ensureFloor(buildingId, floorName);
  // 找该楼层下的安装位置（默认首个或建一个「弱电井/设备间」）
  let loc = (await apiGet('/api/locations?floor_id=' + floor.id))[0];
  if (!loc) {
    loc = await apiPost('/api/locations', { name: '未分区', floor_id: floor.id });
    await loadRef('locations', true);
  }
  toast('已定位到：' + (bld ? bld.name : '') + ' ' + floorName + ' · ' + loc.name);
  /* 形态过滤：cabinet=机柜、panel=箱体、device=设备；null=不过滤 */
  const kf = (kind === 'cabinet' || kind === 'panel' || kind === 'device') ? kind : null;
  await assetForm(null, { location_id: loc.id }, kf);
}

/* ---------- 三态交互 ---------- */
/* 悬停 1 秒后才显示提示（移开取消） */
let sdHoverTimer = null;
async function sdHover(ev, id) {
  if (sdHoverTimer) clearTimeout(sdHoverTimer);
  const ex = ev && ev.clientX, ey = ev && ev.clientY;
  sdHoverTimer = setTimeout(() => { sdHoverTimer = null; sdShowTip(ex, ey, id); }, 1000);
}
async function sdShowTip(ex, ey, id) {
  let tip = $('#rack-tip'); if (!tip) return;
  const a = await apiGet('/api/assets/' + id).catch(() => null);
  if (!a) return;
  /* 悬停可能发生在 refs 未就绪时（如 go() 刚清缓存）：补加载，避免厂家/型号回退成「#编号」 */
  await Promise.all([loadRef('models'), loadRef('manufacturers')]);
  const m = (refs.models || []).find((x) => String(x.id) === String(a.model_id));
  const cmps = modelComponents(m);
  const hasCmp = (t) => cmps.some((c) => c.type === t);
  /* 厂家/型号：优先后端 JOIN 字段，refs 兜底（明确标注，不挤成一行难读） */
  const mfrName = a.manufacturer_name || refName('manufacturers', a.manufacturer_id);
  const modelName = a.model_name || (m && (m.friendly_name || m.name)) || '—';
  const modelNo = a.model_no || (m && m.model_no) || '—';
  /* 只显示该设备实际有效的信息（门禁不显示 U位、无IP不显示 IP…） */
  const lines = [
    `<b>${esc(a.asset_tag || ('#' + a.id))}</b>`,
    '厂家：' + esc(mfrName) + ' · 型号：' + esc(modelNo) + '（' + esc(modelName) + '）',
    '系统：' + esc(refName('systems', a.system_id)),
    '状态：' + esc(a.status || '—'),
  ];
  /* 安装位置：系统图按系统分行后不再画位置块，位置信息集中在这里显示 */
  const locN = a.location_name || refName('locations', a.location_id);
  if (locN) lines.push('安装位置：' + esc(locN));
  if (a.ip_address) lines.push('IP：' + esc(a.ip_address));
  /* U位：仅柜内设备且 U位>0（上架写 cabinet_id、弱电箱写 parent_asset_id，统一走 rackInfo）。
     模型占 N U 时标出区间（U10 占 3U → 至 U12），否则看不出这台设备压了几个 U。 */
  if (rackInfo(a).inRack && Number(a.rack_unit) > 0) {
    const rh = Math.max(1, Number(m && m.rack_height) || 1);
    lines.push(rh > 1
      ? 'U位：' + esc(a.rack_unit) + '（占' + rh + 'U，至U' + (Number(a.rack_unit) + rh - 1) + '）'
      : 'U位：' + esc(a.rack_unit));
  }
  /* POE：仅模型支持 */
  if (m && Number(m.poe)) lines.push('POE：支持');
  /* 门位：门禁控制器 */
  if (hasCmp('door_terminal')) {
    const dts = await apiGet('/api/door_terminals?asset_id=' + id).catch(() => []);
    if ((dts || []).length) lines.push('<b>门位：</b>' + dts.map((x) => `${esc(x.term_no)}→${esc(x.door_name || '—')}`).join('；'));
  }
  /* 硬盘已装：存储/NVR/CVR */
  if (hasCmp('disk')) {
    const ds = await apiGet('/api/disks?asset_id=' + id).catch(() => []);
    if ((ds || []).length) lines.push('已装硬盘：' + ds.length);
  }
  /* 防区数：防区模块 */
  if (hasCmp('zone_terminal')) {
    const zs = await apiGet('/api/zone_terminals?asset_id=' + id).catch(() => []);
    if ((zs || []).length) lines.push('防区数：' + zs.length);
  }
  lines.push('单击查看');
  tip.innerHTML = lines.join('<br>');
  tip.style.display = 'block'; sdMove({ clientX: ex, clientY: ey });
}
function sdMove(ev) {
  const t = $('#rack-tip'); if (!t || t.style.display === 'none') return;
  const r = t.getBoundingClientRect();
  let x = ev.clientX + 14, y = ev.clientY + 14;
  if (x + r.width > innerWidth - 8) x = ev.clientX - r.width - 14;
  if (y + r.height > innerHeight - 8) y = ev.clientY - r.height - 14;
  t.style.left = Math.max(4, x) + 'px'; t.style.top = Math.max(4, y) + 'px';
}
function sdHide() { if (sdHoverTimer) { clearTimeout(sdHoverTimer); sdHoverTimer = null; } const t = $('#rack-tip'); if (t) t.style.display = 'none'; }
/* 端口格子悬停：对端设备/IP/友好名称 */
function pmTip(ev, el) {
  const t = $('#rack-tip'); if (!t) return;
  const d = el.dataset || {};
  const lines = [
    `<b>${esc(d.name || '设备')}</b> · 端口 ${esc(d.port || '—')}${d.label ? '（' + esc(d.label) + '）' : ''}`,
    '状态：' + esc(d.status || '空闲'),
    d.link ? '类型：' + esc(d.link) : '',
    d.peer ? '对端设备：' + esc(d.peer) : '',
    d.peerip ? '对端IP：' + esc(d.peerip) : '',
  ].filter(Boolean);
  if (!d.peer && !d.peerip) lines.push('对端：—');
  t.innerHTML = lines.join('<br>');
  t.style.display = 'block'; sdMove(ev);
}
/* 单击进详情、双击进编辑：dblclick 前浏览器会先发两次 click，
   若 click 立即异步打开详情，晚到的详情请求会覆盖随后的编辑表单（实测双击后仍是详情）。
   单击延迟 220ms，双击时取消，保证「双击=编辑」稳定生效。 */
let _sdClickTimer = 0;
function sdClick(id) {
  clearTimeout(_sdClickTimer);
  _sdClickTimer = setTimeout(() => showDeviceView(id), 220);
}
function sdDbl(id) { clearTimeout(_sdClickTimer); closeModal(); assetForm(id); }

/* ============================================================
 * 交换机视图：端口前面板 SVG（上联/下联 × 光/电 分组）
 * ============================================================ */
/* 端口状态 → 明度+颜色双编码类名（色盲可辨；与 CSS .pm-port.pm-* 对应）。
   实际枚举 PORT_STATUSES=['空闲','在用','损坏','预留']；维修/报废/备用为历史遗留态，保留映射避免旧数据无色。 */
function pmStatusCls(t) {
  return t === '在用' ? 'pm-inuse' : t === '维修' ? 'pm-maint' : t === '报废' ? 'pm-dead' : t === '备用' ? 'pm-standby'
    : t === '损坏' ? 'pm-broken' : t === '预留' ? 'pm-reserve' : 'pm-free';
}
/* 端口号/回路号排序：先按数字前缀（1,2,10 而不是 1,10,2），同号再按字符串。
   此前前面板用数字、端口/回路表格用 localeCompare，同一批数据两种顺序，用户会以为漏了口。 */
function numNoCmp(x, y) {
  const ax = String(x == null ? '' : x), ay = String(y == null ? '' : y);
  const nx = parseInt((ax.match(/\d+/) || ['0'])[0], 10) || 0;
  const ny = parseInt((ay.match(/\d+/) || ['0'])[0], 10) || 0;
  return nx !== ny ? nx - ny : ax.localeCompare(ay);
}
function switchPortPanelHtml(a, ports) {
  const list = (ports || []).slice().sort((x, y) => numNoCmp(x.port_number, y.port_number));
  if (!list.length) return '';
  const groups = [
    { label: '下联光口', sel: (p) => !Number(p.is_uplink) && p.link_type === '光纤' },
    { label: '下联电口', sel: (p) => !Number(p.is_uplink) && p.link_type !== '光纤' },
    { label: '上联光口', sel: (p) => Number(p.is_uplink) && p.link_type === '光纤' },
    { label: '上联电口', sel: (p) => Number(p.is_uplink) && p.link_type !== '光纤' },
  ].filter((g) => list.some(g.sel));
  /* CSS 选择器是 .pm-port.pm-inuse（带连字符），类名必须带 pm- 前缀才生效 */
  const stCls = (s) => s === '在用' ? 'pm-inuse' : s === '维修' ? 'pm-maint' : s === '报废' ? 'pm-dead' : s === '备用' ? 'pm-standby'
    : s === '损坏' ? 'pm-broken' : s === '预留' ? 'pm-reserve' : 'pm-free';
  const CW = 44, CH = 40, GAP = 6, PAD = 12, LBL = 18;
  let y = PAD;
  let body = '';
  groups.forEach((g) => {
    const ps = list.filter(g.sel);
    const cols = Math.min(ps.length, 16);
    const W = PAD * 2 + cols * (CW + GAP);
    body += `<text class="pm-lbl" x="${PAD}" y="${y + 12}">${g.label} · ${ps.length}口</text>`;
    y += LBL;
    ps.forEach((p, i) => {
      const row = Math.floor(i / 16), col = i % 16;
      const x = PAD + col * (CW + GAP);
      const py = y + row * (CH + GAP);
      const peer = p.peer_asset_tag || p.connected_to || '';
      const color = stCls(p.status);
      /* 格子只表达状态；悬停显示对端/设备友好名称/IP。编辑走下方端口列表 */
      body += `<g class="pm-port ${color}" tabindex="0" role="button" data-pn="${esc(p.port_number)}" aria-label="端口 ${esc(p.port_number)}"
        onmouseover="pmTip(event,this)" onmousemove="sdMove(event)" onmouseout="sdHide()"
        data-name="${esc((refs.models || []).find((mm) => String(mm.id) === String(a.model_id))?.friendly_name || a.device_type_name || '')}"
        data-port="${esc(p.port_number || '')}" data-label="${esc(p.port_label || '')}"
        data-status="${esc(p.status || '空闲')}" data-peer="${esc(peer)}"
        data-peerip="${esc(p.peer_ip || '')}" data-link="${esc(p.link_type || '')}">
        <rect x="${x}" y="${py}" width="${CW}" height="${CH}" rx="5"/>
        ${p.link_type === '光纤' ? `<rect class="pm-sfp" x="${x + CW/2 - 9}" y="${py + 5}" width="18" height="12" rx="2"/>` : `<rect class="pm-rj" x="${x + CW/2 - 11}" y="${py + 6}" width="22" height="10" rx="2"/>`}
        ${peer ? `<circle class="pm-dot" cx="${x + 6}" cy="${py + 6}" r="3"/>` : ''}
        <text class="pm-no" x="${x + CW/2}" y="${py + CH - 4}" text-anchor="middle">${esc(p.port_number)}</text>
      </g>`;
    });
    y += Math.ceil(ps.length / 16) * (CH + GAP) + 8;
  });
  const W = PAD * 2 + 16 * (CW + GAP);
  return `<div class="pm-panel-wrap"><svg class="pm-panel" width="${W}" height="${y + PAD}" viewBox="0 0 ${W} ${y + PAD}">${body}</svg></div>`;
}

/* ============================================================
 * 详情：柜内/柜外区分
 * ============================================================ */
async function showDeviceView(id) {
  _detailAssetId = id;   /* 记录当前详情，供放入/取出机柜后刷新模态 */
  const g = ++_modalGen;
  /* go() 会清 refs：从数据台账直接打开详情时 refs.models 为空，型号名会回退成分类名 */
  await Promise.all([loadRef('models'), loadRef('manufacturers')]);
  const a = await apiGet('/api/assets/' + id);
  const ports = await apiGet('/api/ports?asset_id=' + id);
  const m = (refs.models || []).find((x) => String(x.id) === String(a.model_id));
  /* 回路容器（配电箱/分电箱/**PDU**）= 端口模型的复用：回路手动录入，无端口。
     按模型 components 声明判定（PDU 是 kind=device，不能只看 kind=panel），
     否则 PDU 详情会退化成「端口」区、看不到回路。 */
  /* 回路容器判定按模型 components 声明（PDU 是 kind=device，不能只看 kind=panel）。
     兜底：模型被删导致 model_id 悬空时，只要该资产已有回路，也按回路容器渲染——
     否则已录的回路会凭空消失（线上就发生过：删了模型 554，资产还指着它）。 */
  const circuits = await apiGet('/api/circuits?panel_asset_id=' + id).catch(() => []);
  /* 兜底只在**模型真的被删**（model_id 指向不存在的模型）且有回路时生效；
     模型存在但没声明 circuit 的普通设备仍然走端口区，不能靠「碰巧有回路记录」改形态。 */
  const modelMissing = !!a.model_id && !(refs.models || []).some((x) => String(x.id) === String(a.model_id));
  const isPanelCircuit = isCircuitAsset(a) || (modelMissing && (circuits || []).length > 0);
  /* 回路对端设备（前端设备 PDU/下级配电箱）标签解析：回路接口无 JOIN 字段 */
  const devTags = isPanelCircuit ? ((await getAssetsCached().catch(() => [])) || []) : [];
  const devTagOf = (aid) => (((devTags || []).find((x) => String(x.id) === String(aid)) || {}).asset_tag || '');
  /* 厂家/型号展示：优先后端 JOIN 字段，refs 兜底（refs 未加载时不回退成 #编号） */
  const mfrName = a.manufacturer_name || refName('manufacturers', a.manufacturer_id);
  const modelNo = a.model_no || (m && m.model_no) || '—';
  const parent = a.parent_asset_id ? await apiGet('/api/assets/' + a.parent_asset_id).catch(() => null) : null;
  const rack = rackInfo(a);   /* 柜内口径统一：cabinet_id（上架）或 parent_asset_id（弱电箱/配电箱） */
  let body = '<div class="dev-detail">';
  const modelLabel = m ? `${m.friendly_name || m.name || ''}${m.model_no ? ' ' + m.model_no : ''}` : (a.device_type_name || '');
  body += `<div class="dev-head"><span class="dev-ico"><svg viewBox="0 0 28 24" aria-hidden="true">${devIconSvg(modelIconKey(a), 14, 12, sysColor(a.system_id), rack.inRack)}</svg></span>
    <span class="badge" style="background:${sysColor(a.system_id)};color:#08101f">${esc(refName('systems', a.system_id))}</span>
    <b>${esc(a.asset_tag || ('#' + a.id))}</b> <span class="muted">${esc(modelLabel)}</span></div>`;
  body += `<div class="dev-meta">状态 ${esc(a.status || '—')} · IP ${esc(a.ip_address || '—')} ·
    厂家 ${esc(mfrName)} · 型号 ${esc(modelNo)}<br>安装位置 ${esc(a.location_name || refName('locations', a.location_id))}</div>`;
  if (rack.inRack) {
    /* 父是框架式机箱（板卡/主控）→ 按「机箱内·槽位」显示，不套机柜 U 位口径 */
    const pm = parent && (refs.models || []).find((x) => String(x.id) === String(parent.model_id));
    if (!a.cabinet_id && pm && pm.kind === 'chassis') {
      let slot = '—';
      try {
        const sibs = await apiGet('/api/assets?parent_asset_id=' + parent.id + '&limit=100000').catch(() => []);
        const idx = (sibs || []).findIndex((x) => String(x.id) === String(a.id));
        slot = idx >= 0 ? String(idx + 1) : '—';
      } catch { /* 槽位解析失败不影响详情 */ }
      body += `<div class="dev-place">▣ 机箱内 · 所属框架：<b>${esc(parent.asset_tag || '#' + parent.id)}</b> · 槽位 ${esc(slot)}</div>`;
    } else {
      /* 上架（cabinet_id）显示机柜名；弱电箱/配电箱（parent_asset_id）显示该资产标签 */
      const placeName = a.cabinet_id ? rack.label : (parent ? parent.asset_tag : rack.label);
      /* 占 N U 时把区间写全（U20 占 3U → 至 U22）；1U 设备保持原样不啰嗦 */
      const rh = Math.max(1, Number(m && m.rack_height) || 1);
      const uNo = parseInt(String(rack.u), 10);          /* rack_unit 存的是纯数字（'20'），显示补 U */
      const uSpan = uNo > 0
        ? (rh > 1 ? 'U' + uNo + '–U' + (uNo + rh - 1) + '（占' + rh + 'U）' : 'U' + uNo)
        : '—';
      body += `<div class="dev-place">▣ 柜内设备 · 所属容器：<b>${esc(placeName || '—')}</b> · U位 ${esc(uSpan)}</div>`;
    }
  } else {
    body += '<div class="dev-place">▢ 柜外设备（独立安装）</div>';
  }
  // 自定义参数（param_schema 定义 + 实例 params 值）
  let params = {}; try { params = JSON.parse(a.params || '{}'); } catch {}
  const schema = m && m.param_schema ? (() => { try { return JSON.parse(m.param_schema); } catch { return []; } })() : [];
  if (schema.length) {
    body += '<h4>自定义参数</h4><table class="info-tbl"><tbody>';
    schema.forEach((f) => {
      let val = params[f.key] != null ? params[f.key] : (f.default ?? '—');
      /* select 选项显示 label 而非原始 value */
      if (f.options && f.options.length) {
        const hit = f.options.find((o) => String(typeof o === 'object' ? o.value : o) === String(val));
        if (hit) val = typeof hit === 'object' ? hit.label : hit;
      }
      if (f.type === 'yesno') val = Number(val) ? '是' : '否';
      body += `<tr><td class="muted">${esc(f.label || f.key)}</td><td>${esc(val)}${f.unit ? ' ' + esc(f.unit) : ''}</td></tr>`;
    });
    body += '</tbody></table>';
  }
  // 端口（手动添加）+ 交换机视图（前面板 SVG）
  /* 机柜/箱体容器本身无端口（端口属于柜内设备），隐藏端口管理区。
     回路容器（配电箱/**PDU**）同样无端口：显示回路表、隐藏端口区。
     门禁控制器**保留端口区**：它有 RJ45 上行端口，与门端子并存（门端子是门禁回路，端口是网络上行）。 */
  const isContainer = m && (m.kind === 'cabinet' || m.kind === 'panel');
  const isDoorDevice = (modelComponents(m) || []).some((c) => c.type === 'door_terminal');
  if (!isContainer && !isPanelCircuit) {
    body += `<h4>端口（${(ports || []).length}） <button class="btn" onclick="closeModal();portForm(${id})">管理端口</button></h4>`;
    const panel = switchPortPanelHtml(a, ports);
    if (panel) body += '<div class="pm-hint">点按或回车选端口看对端/友好名称/IP · 编辑请用端口列表</div>'
      + '<div class="pm-lg"><span class="muted">状态：</span>'
      + ['在用', '空闲', '损坏', '预留'].map((t) => `<span class="pm-lg-item ${pmStatusCls(t)}">${t}</span>`).join(' ')
      + '<span class="muted sm"> · 绿点=有对端链路</span></div>'
      + '<div id="pm-tip" class="pm-tip" role="status" aria-live="polite"></div>' + panel;
    if (!(ports || []).length) body += '<div class="muted">暂无端口，点「管理端口」添加'
      + (isDoorDevice ? '（门禁控制器一般为 1 个 RJ45 上行端口）' : '。') + '</div>';
    else {
      body += '<table><thead><tr><th>口</th><th>标签</th><th>管理IP</th><th>类型</th><th>光模块</th><th>状态</th><th>对端设备</th><th>对端IP</th><th>备注</th><th></th></tr></thead><tbody>';
      let shownMgmt = false;   /* 设备管理IP只显示一次（首个上联口），其余上联口标「同上」，避免「多口同一IP」误读 */
      (ports || []).slice().sort((x, y) => numNoCmp(x.port_number, y.port_number)).forEach((p) => {
        const peer = p.peer_asset_tag ? `${esc(p.peer_asset_tag)}${p.peer_port_number ? ':' + esc(p.peer_port_number) : ''}` : (p.connected_to ? esc(p.connected_to) : '—');
        /* 管理IP = 本端IP（设备自身地址）：交换机经上联口上送；前端设备（非交换机）只有本端IP，恒显示。
           设备管理IP只显示一次（首个上联口），其余上联口显示「—」，避免「多口同一IP」误读。 */
        let mgmt = '—';
        if ((p.is_uplink || !isSwitchAsset(a)) && a.ip_address && !(p.is_uplink && shownMgmt)) {
          mgmt = `${esc(a.ip_address)} <span class="muted sm">${p.is_uplink ? '(上联)' : '(本端)'}</span>`;
          if (p.is_uplink) shownMgmt = true;
        }
        /* 光模块：光纤口上线（在用）时后端自动插入，端口接口带出 module_spec */
        const sfp = p.module_spec
          ? `<span class="badge 在用">🔌 ${esc(p.module_spec)}</span>`
          : ((p.link_type === '光纤') ? '<span class="muted">未上线</span>' : '<span class="muted">—</span>');
        body += `<tr><td>${esc(p.port_number)}</td><td>${esc(p.port_label || '—')}</td><td>${mgmt}</td>
          <td>${esc(p.link_type || '—')}</td>
          <td>${sfp}</td>
          <td>${esc(p.status)}</td><td>${peer}</td><td>${isSwitchAsset(a) ? (esc(p.peer_ip || '—')) : '—'}</td><td>${esc(p.description || '—')}</td>
          <td><button class="btn sm" onclick="closeModal();portForm(${id},${p.id})">编辑</button>
          <button class="btn sm" onclick="traceChain(${p.id},${id})" title="查看整条关联链路拓扑">链路</button>
          <button class="btn sm danger" onclick="portDel(${p.id},${id})" title="删除该端口">删</button></td></tr>`;
      });
      body += '</tbody></table>';
    }
  }
  /* 配电箱回路（= 交换机的端口）：手动录入、可编辑、点回路看整条配电链路。
     配电箱无网络端口（端口区已隐藏），回路区取代端口区；对端=前端设备（PDU/下级配电箱）。 */
  if (isPanelCircuit) {
    body += `<h4>回路（${(circuits || []).length}） <button class="btn" onclick="closeModal();circuitForm(${id})">＋ 添加回路</button></h4>`;
    if (!(circuits || []).length) body += '<div class="muted">暂无回路。配电箱内只有回路、没有设备，全靠手动录入；点「＋ 添加回路」添加。</div>';
    else {
      body += '<div class="pm-hint">点回路行看整条配电链路拓扑 ▸（上级配电箱在顶点、下级配电箱/PDU 在末端）；回路可指向上级（供电来源）或下级（被供电）</div>';
      body += '<table><thead><tr><th>回路号</th><th>用途</th><th>空开</th><th>线径</th><th>负载(kW)</th><th>方向</th><th>对端设备</th><th>对端回路</th><th></th></tr></thead><tbody>';
      (circuits || []).slice().sort((x, y) => numNoCmp(x.circuit_no, y.circuit_no)).forEach((c) => {
        const pr = c.peer_asset_id ? c.peer_asset_id : null;
        const prTag = pr ? (devTagOf(pr) || '#' + pr) : '—';
        const prCir = c.peer_circuit_id ? (((circuits || []).find((z) => String(z.id) === String(c.peer_circuit_id)) || {}).circuit_no || '') : '';
        /* peer_dir：'up'=对端是本回路的上级（供电来源），'down'=对端是本回路的下级（被供电） */
        const dirUp = String(c.peer_dir || 'up') !== 'down';
        body += `<tr onclick="traceCircuit(${c.id},${id})" style="cursor:pointer" title="点看整条配电链路拓扑">
          <td>${esc(c.circuit_no)}</td><td>${esc(c.name || '—')}</td><td>${esc(c.breaker || '—')}</td>
          <td>${esc(c.cable || '—')}</td><td>${c.load_kw != null ? esc(c.load_kw) : '—'}</td>
          <td>${pr ? (dirUp ? '<span class="dir-up">↑ 上级</span>' : '<span class="dir-down">↓ 下级</span>') : '—'}</td>
          <td>${esc(prTag)}</td>
          <td>${esc(prCir || '—')}</td>
          <td><button class="btn sm" onclick="event.stopPropagation();closeModal();circuitForm(${id},${c.id})">编辑</button>
          <button class="btn sm" onclick="event.stopPropagation();traceCircuit(${c.id},${id})" title="查看整条配电链路拓扑">链路</button>
          <button class="btn sm danger" onclick="event.stopPropagation();circuitDel(${c.id},${id})" title="删除该回路">删</button></td></tr>`;
      });
      body += '</tbody></table>';
    }
  }
  // 框架式核心交换机：机箱=容器，渲染「框架 + 实际板卡」（业务板卡/主控板子资产）。
  // 板卡各自带光/电口（走模型端口模板），可添加/取出/删除。
  if (m && m.kind === 'chassis') {
    const cards = await apiGet('/api/assets?parent_asset_id=' + id + '&limit=100000').catch(() => []);
    const cardList = (cards || []).filter((k) => Number(k.parent_asset_id) === Number(id));
    const cardPorts = (c) => { try {
      const t = JSON.parse(c.model_port_template || '[]');
      return (Array.isArray(t) ? t : []).reduce((s, g) => s + (Number(g.count) || 0), 0);
    } catch { return 0; } };
    body += `<h4>板卡（${cardList.length}）<button class="btn" onclick="chassisAddCard(${id})">＋ 添加板卡</button>
      <span class="muted sm">业务板卡（光/电口）/ 主控板；板卡各自带端口，可点卡看详情</span></h4>`;
    if (!cardList.length) {
      body += '<div class="muted">暂无板卡。点「＋ 添加板卡」加入业务板卡 / 主控板。</div>';
    } else {
      body += '<div class="chassis-frame">';
      cardList.forEach((c, i) => {
        const cm = (refs.models || []).find((x) => String(x.id) === String(c.model_id));
        const ck = modelIconKey(c);
        const cIco = ck === 'supervisor' ? '🛡' : '🔌';
        const cLabel = ck === 'supervisor' ? '主控板' : '业务板卡';
        body += `<div class="chassis-slot" role="button" tabindex="0" onclick="showDeviceView(${c.id})" title="点击查看板卡详情">
          <span class="chassis-slot-no">${i + 1}</span>
          <span class="chassis-slot-ico">${cIco}</span>
          <span class="chassis-slot-body"><b>${esc(c.asset_tag || ('#' + c.id))}</b>
            <span class="muted sm">${esc(cLabel)}${cm && cm.name ? ' · ' + esc(cm.name) : ''} · ${cardPorts(c)} 口</span></span>
          <span class="chassis-slot-acts">
            <button class="btn sm" onclick="event.stopPropagation();chassisTakeOut(${c.id})">取出</button>
            <button class="btn sm danger" onclick="event.stopPropagation();assetDel(${c.id})">删</button></span></div>`;
      });
      body += '</div>';
    }
  }
  // 机柜容器：同区域（同安装位置）设备，区分柜内/柜外
  if (m && isContainerAsset(a) && m.kind !== 'chassis') {
    /* 机柜型资产(kind=cabinet) 与 弱电箱容器(kind=panel 无回路) 都用 parent_asset_id 装设备；
       配电箱(kind=panel 含 circuit 组件) 是回路容器不装设备，此处不进入。 */
    const isBox = m.kind === 'panel';
    const isChassis = m.kind === 'chassis';
    const inT = isBox ? '箱内' : (isChassis ? '机箱内' : '柜内'), outT = isBox ? '箱外' : (isChassis ? '机箱外' : '柜外');
    const sameLoc = a.location_id ? await apiGet('/api/assets?location_id=' + a.location_id + '&limit=100000') : [];
    const kids = (sameLoc || []).filter((x) => Number(x.id) !== Number(id) && !isContainerAsset(x) && !isPowerPanel(x));
    const inN = kids.filter((x) => String(x.parent_asset_id) === String(id)).length;
    const outN = kids.length - inN;
    body += `<h4>同区域设备（${kids.length}）<span class="muted sm"> · 位置 ${esc(a.location_name || '—')} · ${inT} ${inN} / ${outT} ${outN}</span> <button class="btn" onclick="containerPutIn(${id})">＋ 放入设备</button></h4>`;
    body += (kids || []).length
      ? '<ul class="ledger-list">' + kids.map((k) => {
          const inCab = String(k.parent_asset_id) === String(id);
          return `<li><span class="ledger-name" onclick="showDeviceView(${k.id})">${esc(k.asset_tag)}</span>
            ${inCab ? '<span class="badge" style="background:#0ea5e9;color:#08101f">柜内</span>' : '<span class="muted sm">柜外</span>'}
            <button class="btn sm" onclick="${inCab ? `containerTakeOut(${k.id})` : `containerPutInOne(${k.id},${id})`}">${inCab ? '取出' : '放入'}</button></li>`;
        }).join('') + '</ul>'
      : '<div class="muted">本位置暂无设备。</div>';
  }
  // 结构化组件：按模型 components 声明，各自独立表（门禁端子/硬盘/防区端子/回路）
  body += await componentsHtml(id, m, params);
  /* 删除入口：系统图内完成增删改（原台账页已改为统计页） */
  body += `<div class="dev-actions" style="margin-top:16px;text-align:right">
    <button class="btn danger" onclick="closeModal();assetDel(${id})">🗑 删除设备</button></div>`;
  body += '</div>';
  /* 连点时旧请求晚到：不覆盖新模态（L2） */
  if (g !== _modalGen) return;
  showModal('设备详情', body, () => { closeModal(); assetForm(id); }, {
    cancelText: '关闭', saveText: '编辑',
    /* 设备在机柜内：关闭详情回到该机柜视图（用户反馈：从机柜点设备进详情，关掉应回机柜）。
       仅「关闭」/「X」触发（保存/删除走 closeModal 不触发）。 */
    onCancel: () => { if (a && a.cabinet_id) openCabinet(Number(a.cabinet_id)); },
    afterOpen: () => {
      const tip = $('#pm-tip'); if (!tip) return;
      const line = (p) => `<b>口 ${esc(p.port_number)}</b>${p.port_label ? '（' + esc(p.port_label) + '）' : ''} · ${esc(p.status || '—')} · ${esc(p.link_type || '—')}${p.vlan ? ' · VLAN ' + esc(p.vlan) : ''}<br>对端：${esc(p.peer_asset_tag || p.connected_to || '无')}${p.peer_port_number ? ':' + esc(p.peer_port_number) : ''}${p.peer_ip ? ' · IP ' + esc(p.peer_ip) : ''}<br><span class="muted sm">单击查看整条链路拓扑 ▸</span>`;
      const pick = (pn) => {
        const p = (ports || []).find((x) => String(x.port_number) === String(pn));
        if (!p) return;
        tip.innerHTML = line(p); tip.classList.add('show');
        setTimeout(() => tip.classList.remove('show'), 6000);
      };
      /* 悬停=看对端信息；单击=打开整条关联链路拓扑（拓扑图视图） */
      $$('#modal-body .pm-port').forEach((el) => {
        el.addEventListener('mouseover', () => pick(el.dataset.pn));
        el.addEventListener('click', () => {
          const p = (ports || []).find((x) => String(x.port_number) === String(el.dataset.pn));
          if (p) traceChain(Number(p.id), a.id);
        });
        el.addEventListener('keydown', (e) => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); traceChain(Number((ports || []).find((x) => String(x.port_number) === String(el.dataset.pn))?.id || 0), a.id); } });
      });
    },
  });
  const save = $('#modal-save'); if (save) save.textContent = '✎ 编辑';
}

/* ---------- 通用表单引擎（实体配置） ---------- */
const ENTITIES = {
  systems: { label: '系统', cols: [{ k: 'name', l: '名称', req: 1 }, { k: 'code', l: '编码' }, { k: 'description', l: '描述' }] },
  manufacturers: { label: '厂家', cols: [{ k: 'name', l: '名称', req: 1 }, { k: 'contact', l: '联系人' }, { k: 'phone', l: '电话' }] },
  device_types: { label: '设备分类', cols: [{ k: 'name', l: '名称', req: 1 }, { k: 'system_id', l: '所属系统', type: 'ref', ref: 'systems' }, { k: 'rack_mount', l: '可上架', type: 'yesno' }] },
  projects: { label: '项目', cols: [{ k: 'name', l: '名称', req: 1 }] },
  areas: { label: '区域', cols: [{ k: 'name', l: '名称', req: 1 }, { k: 'project_id', l: '项目', type: 'ref', ref: 'projects' }] },
  buildings: { label: '楼栋', cols: [{ k: 'name', l: '名称', req: 1 }, { k: 'area_id', l: '区域', type: 'ref', ref: 'areas' }] },
  floors: { label: '楼层', cols: [{ k: 'name', l: '名称', req: 1 }, { k: 'building_id', l: '楼栋', type: 'ref', ref: 'buildings' }] },
  locations: { label: '安装位置', cols: [{ k: 'name', l: '名称', req: 1 }, { k: 'floor_id', l: '楼层', type: 'ref', ref: 'floors' }] },
  cabinets: {
    label: '机柜',
    cols: [
      { k: 'name', l: '名称', req: 1, hint: '如「网络柜A」「弱电井1号柜」' },
      { k: 'location_id', l: '安装位置', type: 'ref', ref: 'locations' },
      { k: 'system_id', l: '系统', type: 'ref', ref: 'systems' },
      { k: 'rack_units', l: 'U数', type: 'num', def: 42, hint: '标准 42U 落地柜填 42；壁挂小柜填 6/9/12；留空按 42U' },
      { k: 'description', l: '描述', type: 'textarea', full: 1 },
    ],
  },
  models: {
    label: '设备模型',
    listCols: ['name', 'model_no', 'kind', 'manufacturer_id', 'icon'],
    cols: [
      { k: 'name', l: '名称', req: 1 },
      { k: 'friendly_name', l: '友好名称', hint: '系统图/下拉优先显示；如「四门控制器」' },
      { k: 'model_no', l: '型号' },
      { k: 'kind', l: '模型类型', type: 'select', options: [
        { value: 'device', label: '设备' }, { value: 'cabinet', label: '机柜' }, { value: 'panel', label: '配电箱' }, { value: 'chassis', label: '框架式机箱' }], def: 'device' },
      { k: 'icon', l: '图标', type: 'select', options: [
        { value: 'switch', label: '交换机' }, { value: 'router', label: '路由器' }, { value: 'ac', label: '无线AC' }, { value: 'wifi', label: '无线AP' },
        { value: 'camera', label: '摄像头' }, { value: 'door', label: '门禁' },
        { value: 'intercom', label: '对讲' }, { value: 'pdu', label: 'PDU电源' }, { value: 'panel', label: '配电箱' },
        { value: 'ddc', label: 'DDC控制箱' }, { value: 'cabinet', label: '机柜' },
        { value: 'server', label: '服务器' }, { value: 'nvr', label: 'NVR录像机' }, { value: 'cvr', label: 'CVR存储' },
        { value: 'sfp', label: 'SFP光模块' },
        { value: 'transceiver', label: '光纤收发器' }, { value: 'chassis', label: '框架式核心交换机' },
        { value: 'linecard', label: '业务板卡' }, { value: 'supervisor', label: '主控板' },
        { value: 'device', label: '通用设备' }] },
      { k: 'manufacturer_id', l: '厂家', type: 'ref', ref: 'manufacturers' },
      { k: 'device_type_id', l: '设备分类', type: 'ref', ref: 'device_types' },
      { k: 'door_count', l: '门数量', type: 'num', show: (r) => isDoorModel(r), hint: '门禁/对讲模型填门数（1/2/4）；会作为门端子默认数量。非门禁模型不显示' },
      { k: 'rack_height', l: '占U数', type: 'num', def: 1, show: (r) => !isDoorModel(r) && r.kind !== 'panel', hint: '机柜模型=柜体总U数（42U 落地柜填 42）；设备模型=该设备占几U（1U/2U）；留空按 1U，不必填' },
      { k: 'poe', l: '支持POE供电', type: 'yesno', show: (r) => isPortedModel(r) || r.icon === 'wifi' || r.icon === 'camera', hint: '交换机/AP/摄像头是否支持POE；设备添加时按此模型自动带出' },
      { k: 'down_count', l: '下行电口数', type: 'num', show: (r) => isPortedModel(r), hint: '交换机/收发器/板卡：下行（业务/设备侧）口数量；收发器一光一电=1、一光四电=4' },
      { k: 'down_media', l: '下行介质', type: 'select', show: (r) => isPortedModel(r), options: [
        { value: '光纤', label: '光口（SFP）' }, { value: '网线', label: '电口（双绞线）' }], def: '网线' },
      { k: 'up_count', l: '上行口数', type: 'num', show: (r) => isPortedModel(r), hint: '交换机/收发器/板卡：上行（上联侧）口数量；收发器=光口数（一光一电/一光四电=1）' },
      { k: 'up_media', l: '上行介质', type: 'select', show: (r) => isPortedModel(r), options: [
        { value: '光纤', label: '光口（SFP）' }, { value: '网线', label: '电口（双绞线）' }], def: '光纤' },
      { k: 'port_count', l: '端口数', type: 'num', show: (r) => !isPortedModel(r), hint: '设备端口总数；资产添加时按此自动生成 N 个端口（交换机类请用上面的「上行/下行口数」）' },
      { k: 'sfp_ports', l: '光口数(SFP)', type: 'num', show: (r) => !isPortedModel(r), hint: '从端口总数末尾起计为光纤口（交换机类请用「上行介质」选光口）' },
      { k: 'port_speed', l: '端口速率', type: 'text', hint: '如 千兆/万兆；仅记录，不参与端口生成' },
      { k: 'components', l: '内部组件', type: 'components', full: 1, hint: '门禁→门端子、存储→硬盘、配电→回路、BA箱→CCD/传感器。门端子数量自动取「门数量」' },
      { k: 'param_schema', l: '自定义参数(高级，一般不用填)', type: 'textarea', full: 1, hint: '仅当内置字段不够时用。JSON，如 [{"key":"comm","label":"通讯方式","type":"text"}]。不要与内置字段重名' },
      { k: 'description', l: '描述', type: 'textarea', full: 1 },
    ],
  },
};

/* 交换机模型：icon=switch 或分类/名称含「交换」。上下行光/电口配置只对交换机显示。
   框架式核心交换机（kind=chassis）虽为容器，但本质是交换机，归入交换机归类。 */
function isSwitchModel(m) {
  if (!m) return false;
  if (m.icon === 'switch') return true;
  if (m.kind === 'chassis') return true;
  const dt = (refs.device_types || []).find((x) => String(x.id) === String(m.device_type_id));
  return /交换/.test(String((dt && dt.name) || '')) || /交换/.test(String(m.name || ''));
}
/* 门禁/对讲类模型：只有它们需要「门数量 / 门端子」。判定口径与 isSwitchModel 一致
   （icon + 分类名 + 模型名），供 models 表单的条件字段 show() 使用。 */
function isDoorModel(m) {
  if (!m) return false;
  if (m.icon === 'door' || m.icon === 'intercom') return true;
  const dt = (refs.device_types || []).find((x) => String(x.id) === String(m.device_type_id));
  return /门禁|对讲|门控|门口机|梯控/.test(String((dt && dt.name) || '') + '|' + String(m.name || ''));
}
/* 带上下行光/电口配置的模型：交换机 + 光纤收发器 + 框架式机箱内的业务板卡/主控板。
   它们都按「下行（业务/设备侧）+ 上行（上联侧）光/电口」生成端口。 */
function isPortedModel(m) {
  if (!m) return false;
  if (isSwitchModel(m)) return true;
  if (m.icon === 'transceiver' || m.icon === 'linecard' || m.icon === 'supervisor') return true;
  const dt = (refs.device_types || []).find((x) => String(x.id) === String(m.device_type_id));
  const name = String((dt && dt.name) || '') + '|' + String(m.name || '');
  if (/收发器|光电转换|业务板|线卡|业务卡|板卡|主控板|主控|管理板/.test(name)) return true;
  return false;
}

/* 交换机「下行光/电口 + 上行光/电口」→ 端口模板（后端 assets_gen_ports_template 认 role/media）。
   顺序：下行在前、上行在后，端口号 1..N 连续；介质 光纤=光口、铜缆=电口。
   旧模型只有 port_count/sfp_ports 时按「无上行 + 下行总数=port_count」还原，
   总口数不变（口号顺序按新分组重排）。 */
function switchPortTemplate(row) {
  if (!isPortedModel(row)) return '';
  const n = (x) => { const v = parseInt(String(x), 10); return (Number.isFinite(v) && v > 0) ? v : 0; };
  let down = n(row.down_count), up = n(row.up_count);
  const dMedia = row.down_media === '光纤' ? '光纤' : '网线';
  const uMedia = row.up_media === '光纤' ? '光纤' : '网线';
  if (!down && !up) {                       /* 未填新字段 → 回退旧口径（总口数不变） */
    const total = n(row.port_count);
    if (!total) return '';
    down = total;
  }
  const groups = [];
  if (down > 0) groups.push({ kind: 'net', role: 'down', media: dMedia, count: down,
    label: (dMedia === '光纤' ? '下行光口' : '下行电口') });
  if (up > 0) groups.push({ kind: 'net', role: 'up', media: uMedia, count: up,
    label: (uMedia === '光纤' ? '上行光口' : '上行电口') });
  return groups.length ? JSON.stringify(groups) : '';
}

/* 字段 → HTML */
function refLabel(f, r) {
  if (f.ref === 'models')
    return `${r.friendly_name || r.name || ''}${r.model_no ? ' ' + r.model_no : ''}`;
  /* 安装位置：显示所属楼层前缀（如「B1F弱电井」），便于区分不同层的同名位置。
     位置名已含楼层（如 5D-B1F、夹层5D）则不重复前缀，避免「B1F5D-B1F」。 */
  if (f.ref === 'locations' && r.floor_id) {
    const fl = (refs.floors || []).find((x) => String(x.id) === String(r.floor_id));
    const nm = r.name || ('#' + r.id);
    const fn = fl ? String(fl.name || '') : '';
    const hasFloor = fn && nm.toLowerCase().includes(fn.toLowerCase());
    return (fn && !hasFloor) ? fn + nm : nm;
  }
  return (r.name || r.model_no || ('#' + r.id));
}
/* ---------- 表单校验：必填红框 + 字段级错误提示 ---------- */
function markErr(el, msg) {
  if (!el) return;
  const box = el.closest('.form-field');
  if (box) {
    box.classList.add('error');
    let tip = box.querySelector('.err-tip');
    if (!tip) { tip = document.createElement('div'); tip.className = 'err-tip'; box.appendChild(tip); }
    if (msg) tip.textContent = msg;
  }
  el.classList.add('error');
}
function clearErr() {
  $$('.form-field.error').forEach((b) => {
    b.classList.remove('error');
    const t = b.querySelector('.err-tip'); if (t) t.remove();
  });
  $$('.form-field input.error,.form-field select.error').forEach((e) => e.classList.remove('error'));
}
/* 按列定义的 req 标记校验必填；返回首个出错字段（null=通过） */
function checkRequired(cols) {
  clearErr();
  for (const f of cols) {
    if (!f.req) continue;
    const el = $('#f_' + f.k); if (!el) continue;
    if (String(el.value || '').trim() === '') { markErr(el, '必填'); return el; }
  }
  return null;
}
/* ---------- 内部组件：自由列表（类型下拉 + 自定义名称/参数 + 数量） ---------- */
const COMP_TYPES = [
  { type: 'door_terminal', label: '门端子' },
  { type: 'disk', label: '硬盘位' },
  { type: 'zone_terminal', label: '防区端子' },
  { type: 'ccd_module', label: 'CCD模块' },
  { type: 'sensor', label: '传感器' },
  { type: 'circuit', label: '回路' },
];
/* 组件行 HTML。c = {type, count, count_from, name, params} */
function compRowHtml(fieldKey, c) {
  c = c || {};
  const isCustom = c.type === 'custom_component' || !COMP_TYPES.some((t) => t.type === c.type);
  const typeVal = isCustom ? '__custom' : c.type;
  const typeOpts = COMP_TYPES.map((t) => `<option value="${t.type}" ${c.type === t.type ? 'selected' : ''}>${esc(t.label)}</option>`).join('')
    + `<option value="__custom" ${isCustom ? 'selected' : ''}>自定义组件…</option>`;
  const customStyle = isCustom ? '' : ' style="display:none"';
  /* 门端子数量自动取「门数量」→ 数量框禁用 */
  const cntDisabled = (c.type === 'door_terminal' || c.count_from === 'door_count') ? ' disabled' : '';
  const countV = (c.count != null && c.count !== '') ? c.count : '';
  return `<div class="comp-row" data-type="${esc(typeVal)}">
    <select class="comp-type" onchange="compRowType(this)">${typeOpts}</select>
    <input class="comp-name" placeholder="组件名（如 温度传感器）" value="${esc(c.name || '')}"${customStyle}>
    <input class="comp-params" placeholder="参数（如 12V 4路 / 双门）" value="${esc(c.params || '')}"${customStyle}>
    <input class="comp-count" type="number" min="0" value="${esc(countV)}" placeholder="${isCustom ? '默认数量（添加资产时可改）' : '数量'}"${cntDisabled}>
    <button class="btn danger" type="button" onclick="compRowDel(this)" title="删除该组件">✕</button>
  </div>`;
}
function compAddRow(fieldKey) {
  const box = $('#f_' + fieldKey + '_list');
  if (box) box.insertAdjacentHTML('beforeend', compRowHtml(fieldKey, {}));
}
/* 类型切换：自定义 → 显示名称/参数；门端子 → 数量取门数量（禁用） */
function compRowType(sel) {
  const row = sel.closest('.comp-row');
  if (!row) return;
  const custom = sel.value === '__custom';
  const nm = row.querySelector('.comp-name'), pr = row.querySelector('.comp-params');
  if (nm) nm.style.display = custom ? '' : 'none';
  if (pr) pr.style.display = custom ? '' : 'none';
  const cnt = row.querySelector('.comp-count');
  if (cnt) cnt.disabled = (sel.value === 'door_terminal');
}
function compRowDel(btn) {
  const row = btn.closest('.comp-row');
  if (row) row.remove();
}

function fieldHtml(f, val, row) {
  const v = val != null ? val : (f.def != null ? f.def : '');
  const id = 'f_' + f.k;
  /* 条件字段（模型表单专属）：按 show(row) 决定 hidden。控件始终渲染（不再返回空 div），
     这样改 icon/kind/分类后可由 refreshConditionalFields() 即时切换显隐而无需重建表单。 */
  const off = typeof f.show === 'function' && !f.show(row);
  const hid = off ? ' hidden' : '';
  const full = f.full ? ' full' : '';
  const lbl = esc(f.l) + (f.req ? ' <span class="req">*</span>' : '');
  const lblFor = (target) => `<label for="${target}">${lbl}</label>`;
  if (f.type === 'ref') {
    const hit = (refs[f.ref] || []).find((r) => String(r.id) === String(v));
    return `<div class="form-field${full}"${hid} data-k="${f.k}">${lblFor(id + '_q')}
      <input id="${id}_q" value="${esc(hit ? refLabel(f, hit) : '')}" placeholder="输入筛选，回车选第一项" autocomplete="off">
      <input type="hidden" id="${id}" value="${v != null ? v : ''}">
      <div id="${id}_list" class="peer-drop"></div></div>`;
  }
  if (f.type === 'select') {
    /* 支持 {value,label}：value 入库保持英文（如 cabinet），显示用中文 label（如 机柜） */
    return `<div class="form-field${full}"${hid} data-k="${f.k}">${lblFor(id)}<select id="${id}">` +
      f.options.map((o) => {
        const ov = typeof o === 'object' ? o.value : o;
        const ol = typeof o === 'object' ? o.label : o;
        return `<option value="${esc(ov)}" ${String(v) === String(ov) ? 'selected' : ''}>${esc(ol)}</option>`;
      }).join('') + '</select></div>';
  }
  if (f.type === 'yesno') {
    return `<div class="form-field"${hid} data-k="${f.k}">${lblFor(id)}<select id="${id}"><option value="0" ${!v ? 'selected' : ''}>否</option><option value="1" ${v ? 'selected' : ''}>是</option></select></div>`;
  }
  if (f.type === 'num') return `<div class="form-field"${hid} data-k="${f.k}">${lblFor(id)}<input id="${id}" type="number" value="${esc(v)}"></div>`;
  if (f.type === 'components') {
    /* 组件自由列表：每行 = 类型下拉(内置+自定义) + (自定义)名称/参数 + 数量 + 删除；「＋ 添加组件」。
       内置类型保留语义（驱动门端子/硬盘/回路等子表）；自定义存 type='custom_component' + name + params。 */
    let cur = []; try { cur = typeof v === 'string' ? JSON.parse(v) : (v || []); } catch { cur = []; }
    let h = `<div class="form-field full"${hid} data-k="${f.k}"><label>${lbl}</label><div class="comp-list" id="f_${f.k}_list">`;
    h += (cur || []).map((c) => compRowHtml(f.k, c)).join('');
    h += `</div><button class="btn" type="button" onclick="compAddRow('${f.k}')">＋ 添加组件</button>`;
    h += `<div class="muted sm">${esc(f.hint || '模型含有的组件；保存后在设备详情逐一添加实例')}</div></div>`;
    return h;
  }
  if (f.type === 'textarea') return `<div class="form-field full"${hid} data-k="${f.k}">${lblFor(id)}<textarea id="${id}" rows="3">${esc(v)}</textarea>${f.hint ? `<div class="muted sm">${esc(f.hint)}</div>` : ''}</div>`;
  return `<div class="form-field"${hid} data-k="${f.k}">${lblFor(id)}<input id="${id}" value="${esc(v)}"></div>`;
}
/* 模型表单条件字段即时显隐：icon/kind/device_type/name 变化时按当前表单值重算 show()。
   与 collectFields 同口径——都读 DOM 的 hidden 状态，避免「显示但没保存 / 保存了却没显示」。 */
function refreshConditionalFields(cols) {
  const probe = {};
  $$('#modal-body [data-k]').forEach((box) => {
    const k = box.dataset.k, el = $('#f_' + k);
    if (!el) return;
    probe[k] = (k.endsWith('_q') ? el.value : el.value);
  });
  /* show() 需要完整 row：icon/kind/device_type_id/name 都在表单里 */
  ['icon', 'kind', 'device_type_id', 'name'].forEach((k) => {
    const el = $('#f_' + k); if (el) probe[k] = el.value;
  });
  cols.forEach((f) => {
    if (typeof f.show !== 'function') return;
    const box = $('#modal-body .form-field[data-k="' + f.k + '"]');
    if (box) box.hidden = !f.show(probe);
  });
}
/* ref 字段 → 输入动态筛选（编号/名称/型号），点选或回车选中；onPick 联动 */
function bindRefSearch(f, opts) {
  const q = $('#f_' + f.k + '_q'), list = $('#f_' + f.k + '_list'), hid = $('#f_' + f.k);
  if (!q || !list || !hid) return null;
  let curBase = (refs[f.ref] || []).filter((opts && opts.filter) ? opts.filter : () => true);
  const show = (kw) => {
    const k = String(kw || '').trim().toLowerCase();
    const hits = (k ? curBase.filter((r) => refLabel(f, r).toLowerCase().includes(k) || (r.name || '').toLowerCase().includes(k)) : curBase).slice(0, 30);
    if (!hits.length) { list.innerHTML = '<div class="peer-empty">无匹配</div>'; list.style.display = 'block'; return; }
    list.innerHTML = hits.map((r) => `<div class="peer-item" data-id="${r.id}" data-label="${esc(refLabel(f, r))}">${esc(refLabel(f, r))}</div>`).join('');
    list.style.display = 'block';
    list.querySelectorAll('.peer-item').forEach((el) => el.addEventListener('click', () => {
      hid.value = el.dataset.id; q.value = el.dataset.label; list.style.display = 'none';
      if (opts && opts.onPick) opts.onPick(el.dataset.id);
    }));
  };
  q.addEventListener('input', () => show(q.value));
  q.addEventListener('focus', () => show(q.value));
  q.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') { e.preventDefault(); const fe = list.querySelector('.peer-item'); if (fe) fe.click(); }
    else if (e.key === 'Escape') {
      /* 同上：Esc 只收起筛选候选，不关闭模态 */
      e.stopPropagation();
      list.style.display = 'none';
    }
  });
  q.addEventListener('blur', () => setTimeout(() => { list.style.display = 'none'; }, 200));
  /* 联动可更新候选（如按系统过滤分类/模型） */
  return { setBase(list) { curBase = list || []; } };
}
function collectFields(cols, old) {
  const body = {};
  cols.forEach((f) => {
    /* 条件字段：按 DOM hidden 状态跳过——与 fieldHtml/refreshConditionalFields 同口径，
       用户改 icon 后即时显示/隐藏的字段，保存时也即时纳入/排除。 */
    const box = $('#modal-body .form-field[data-k="' + f.k + '"]');
    if (box && box.hidden) return;
    if (!box && typeof f.show === 'function' && !f.show(old)) return;   /* 无 DOM 时（如离线测试）回退旧口径 */
    if (f.type === 'components') {
      const out = [];
      document.querySelectorAll('#f_' + f.k + '_list .comp-row').forEach((row) => {
        const selEl = row.querySelector('.comp-type'); if (!selEl) return;
        const sel = selEl.value;
        if (sel === '__custom') {
          const nameEl = row.querySelector('.comp-name');
          const name = (nameEl && nameEl.value || '').trim();
          if (!name) return;   /* 自定义组件必须有名 */
          const cntEl = row.querySelector('.comp-count');
          const cnt = cntEl && cntEl.value !== '' ? parseInt(cntEl.value, 10) : null;
          const c = { type: 'custom_component', name };
          /* 数量留空按 1 写死：后端生成实例与前端 componentCount 都以「缺 count = 1」为口径，
             写进 JSON 免得两头各自兜底、模型定义看不出实际装了几个 */
          c.count = (cnt && cnt > 0) ? cnt : 1;
          const pEl = row.querySelector('.comp-params');
          const p = (pEl && pEl.value || '').trim();
          if (p) c.params = p;
          out.push(c);
        } else {
          const cntEl = row.querySelector('.comp-count');
          const cnt = cntEl && cntEl.value !== '' ? parseInt(cntEl.value, 10) : null;
          const c = { type: sel };
          if (sel === 'door_terminal') c.count_from = 'door_count';   /* 门端子数量自动取门数量 */
          else if (cnt && cnt > 0) c.count = cnt;
          out.push(c);
        }
      });
      body[f.k] = JSON.stringify(out);
      return;
    }
    const el = $('#f_' + f.k); if (!el) return;
    let v = el.value;
    if (f.type === 'num' || f.type === 'ref' || f.type === 'yesno') {
      if (v === '' ) v = (f.type === 'ref') ? null : 0;
      else {
        const n = Number(v);
        /* 外键主键从 1 开始，0 是「未选」而非有效引用：提交 0 会撞 SQLite 外键约束
           （如 models.manufacturer_id=0 → 「关联数据不存在或已被删除」）。统一转 null。 */
        v = Number.isNaN(n) ? (f.type === 'ref' ? null : 0) : (f.type === 'ref' && n <= 0 ? null : n);
      }
    }
    /* 柜内 U 位：库内是 TEXT（"42"），不能当 num 转 Number（会丢精度/变类型）。
       留空=入柜未占 U 位（后端合法），但已选机柜就补 U1 并夹到机柜 U 数内，
       否则 U 位图/上架位置不准。cabinet_id 的取值在同一循环里先收集，这里能读到。 */
    if (f.k === 'rack_unit') {
      const cabSel = $('#f_cabinet_id');
      const u = parseInt(String(v), 10);
      if (!Number.isFinite(u) || u < 1) { v = (cabSel && cabSel.value) ? '1' : ''; }
      else {
        const cab = (refs.cabinets || []).find((c) => String(c.id) === String(cabSel && cabSel.value));
        const total = Math.max(1, Number(cab && cab.rack_units) || 42);
        v = String(Math.min(u, total));
      }
    }
    body[f.k] = v;
  });
  return body;
}

async function renderEntityForm(name, id, preset) {
  const cfg = ENTITIES[name]; if (!cfg) return;
  const refNames = [...new Set(cfg.cols.filter((c) => c.type === 'ref').map((c) => c.ref))];
  await Promise.all(refNames.map((r) => loadRef(r)));
  let row = id ? await apiGet('/api/' + name + '/' + id) : {};
  if (!id && preset) Object.assign(row, preset);
  let body = cfg.cols.map((f) => fieldHtml(f, row[f.k], row)).join('');
  /* 位置编辑：提供删除入口（与楼层/机柜编辑一致）。
     删除后该位置下设备/机柜保留、但脱离该位置（FK ON DELETE SET NULL）。 */
  if (name === 'locations' && id) {
    body += `<div style="margin-top:14px"><button class="btn danger" data-locdel="${id}" type="button">🗑 删除位置</button></div>`;
  }
  showModal((id ? '编辑' : '新增') + cfg.label, body, async () => {
    /* 必填校验：设置页各实体（厂家/型号/项目/区域/楼栋/楼层/安装位置/机柜…）都要拦。
       原先只校验资产表单，空名称能存进库，后端唯一约束再抛 500
       （线上曾出现「UNIQUE constraint failed: manufacturers.name」+ 一条空记录）。 */
    const bad = checkRequired(cfg.cols);
    if (bad) {
      const f = (cfg.cols || []).find((x) => 'f_' + x.k === bad.id) || {};
      toast('请填写「' + (f.l || '必填项') + '」', 'error');
      bad.focus();
      return;
    }
    const b = collectFields(cfg.cols, row);
    /* 交换机/收发器/板卡：按上下行光/电口生成端口模板。
       只在用户**主动改动**四个上下行字段时才重算：旧实现无条件重算，
       而四个字段此前不落库，重新打开表单时回读为空 → 回退 port_count，
       把「24下电+4上光」重算成「28个下行电口」，普通编辑一次就毁掉模板。 */
    if (name === 'models') {
      const PORT_TPL_KEYS = ['down_count', 'down_media', 'up_count', 'up_media'];
      const changed = PORT_TPL_KEYS.some((k) => String(row[k] == null ? '' : row[k]) !== String(b[k] == null ? '' : b[k]));
      if (changed || !row.port_template) {
        const tpl = switchPortTemplate(Object.assign({}, row, b));
        if (tpl) b.port_template = tpl;   /* 存到模型：资产添加时按此自动生成端口 */
      }
    }
    /* 门禁模型智能带出：填了「门数量」>0 但未勾任何组件 → 自动生成门端子组件，
       避免新增四门控制器后详情页显示「端口」而非门端子（用户困惑） */
    if (name === 'models') {
      const dc = Number(b.door_count) || 0;
      let cmps = []; try { cmps = JSON.parse(b.components || '[]'); } catch {}
      if (dc > 0 && !cmps.some((c) => c.type === 'door_terminal')) {
        cmps.push({ type: 'door_terminal', count_from: 'door_count' });
        b.components = JSON.stringify(cmps);
      }
    }
    try {
      if (id) await apiPut('/api/' + name + '/' + id, b); else await apiPost('/api/' + name, b);
      /* 强制刷新该类引用：设置树与系统图共用 refs，改完切过去必须看到最新数据 */
      await loadRef(name, true);
      closeModal(); toast('已保存'); refreshCurrent();
    } catch (e) { toast(e.message, 'error'); }
  }, { afterOpen: () => {
    /* ref 字段 → 输入动态筛选 */
    cfg.cols.filter((f) => f.type === 'ref').forEach((f) => bindRefSearch(f, {
      onPick: (name === 'models') ? () => refreshConditionalFields(cfg.cols) : null,
    }));
    /* 模型条件字段：改 icon/kind/名称时即时显隐（门数量/端口字段只对相关模型显示） */
    if (name === 'models') {
      ['f_icon', 'f_kind', 'f_name'].forEach((sel) => {
        const el = $('#' + sel);
        if (el) { el.addEventListener('change', () => refreshConditionalFields(cfg.cols)); el.addEventListener('input', () => refreshConditionalFields(cfg.cols)); }
      });
      /* 首次按当前值校正（fieldHtml 已按 row 设 hidden，这里兜底联动） */
      refreshConditionalFields(cfg.cols);
    }
    /* 位置删除按钮（委托绑定，避免 inline onclick） */
    const ld = $('#modal-body') && $('#modal-body').querySelector('[data-locdel]');
    if (ld) ld.addEventListener('click', () => locDelete(Number(ld.dataset.locdel)));
  } });
}
/* 台账刷新保态：保存/删除设备后只重载数据，不把用户已选的楼栋/楼层/位置/搜索词和滚动位置清掉 */
let _lgPreserve = null;
function refreshCurrent() {
  if (currentView === 'sysdiagram') go('sysdiagram');
  else if (currentView === 'ledger') go('ledger');
  else if (currentView === 'assets') {
    const v = (id) => { const el = $('#' + id); return el ? el.value : ''; };
    const box = $('#lg-body');
    _lgPreserve = {
      bld: v('lg-bld') || (lgState ? lgState.bld : ''),
      floor: v('lg-floor') || (lgState ? lgState.floor : ''),
      loc: v('lg-loc') || (lgState ? lgState.loc : ''),
      q: v('lg-q'),
      scrollTop: box ? box.scrollTop : 0,
    };
    go('assets');
  }
  else if (currentView === 'settings') go('settings');
  else if (currentView === 'topology') go('topology');
}

/* ============================================================
 * 台账（数据管理后台）
 * ============================================================ */
async function renderLedgerHome() {
  const gen = viewGen;   /* go() 已自增，这里不再重复（重复会让过期检查落空） */
  view().innerHTML = `<div class="stats-wrap"><h2>📊 统计数据</h2>
    <div class="toolbar" id="stats-toolbar"></div>
    <div id="stats-body"><div class="skeleton-wrap"><div class="skeleton-line"></div><div class="skeleton-line"></div><div class="skeleton-line short"></div><div class="skeleton-line"></div></div></div></div>`;
  const box = $('#stats-body'); if (!box) return;
  const [assets, systems, blds, sfpMods] = await Promise.all([
    getAssetsCached(), apiGet('/api/systems?limit=100000'),
    apiGet('/api/buildings?limit=100000'), apiGet('/api/sfp_modules'),
  ]);
  if (gen !== viewGen) return;
  /* 归属口径与系统图一致：位置→楼层→楼栋，其次机柜/容器，其次标签解析。
     缺 floors/buildings 时 assetBldId 解析不出楼栋，会把全库设备误判成「未归属」。 */
  await Promise.all([loadRef('locations', true), loadRef('floors'), loadRef('buildings'), loadRef('cabinets')]);
  /* 数据缓存到 ctx：切换「仅当前楼栋」开关时直接重算，不必重新拉库 */
  ctx.statsData = { assets: assets || [], systems: systems || [], blds: blds || [], sfp: sfpMods || [] };
  renderStatsBody();
}
/* 「仅当前楼栋」开关：只用已缓存的数据重算，不重新拉库。
   楼栋本身在系统图选；这里只决定统计页的作用域。 */
function statsScopeToggle(el) {
  ctx.statsBldScope = !!(el && el.checked);
  renderStatsBody();
}
/* 统计页正文。默认统计**全部楼栋**；勾选「仅当前楼栋」时只统计系统图当前选中的楼栋
   （系统图停在「未归属设备」视图时 = 只统计未归属设备），使统计与系统图所见完全一致。
   作用域化后「按楼栋/楼层」「按系统」「光模块」三块都只算这批设备。 */
function renderStatsBody() {
  const box = $('#stats-body'); if (!box) return;
  const d = ctx.statsData; if (!d) return;
  const S = d.systems, B = d.blds;
  const byIdAll = new Map(d.assets.map((a) => [String(a.id), a]));
  const bidOf = (a) => Number(assetBldId(a, byIdAll)) || 0;
  const curBid = Number(ctx.buildingId) || 0;
  const curName = (() => {
    if (!curBid) return '未归属设备';
    const b = (refs.buildings || []).find((x) => String(x.id) === String(curBid));
    return b ? b.name : ('#' + curBid);
  })();
  const scoped = !!ctx.statsBldScope;
  const scopeBid = scoped ? curBid : -1;
  /* 配线架/理线架不进统计（2026-12-10）：它们已不进系统图/拓扑图，统计口径必须
     与图上一致，否则「系统图设备」KPI 与图例合计对不上。 */
  const A = scopeBid < 0
    ? d.assets.filter((a) => !isCableRack(a))
    : d.assets.filter((a) => !isCableRack(a) && bidOf(a) === scopeBid);

  const tb = $('#stats-toolbar');
  if (tb) tb.innerHTML = `<span class="muted">${scoped
      ? `仅统计「${esc(curName)}」（与系统图当前选中一致）· 设备添加/编辑请到「系统图」`
      : '按系统图口径统计各楼栋设备数量 · 设备添加/编辑请到「系统图」'}</span><span class="spacer"></span>
    <label class="stats-scope" title="只统计系统图当前选中的楼栋（当前是「未归属设备」时只统计未归属设备）">
      <input type="checkbox" id="stats-bld-scope" onchange="statsScopeToggle(this)"${scoped ? ' checked' : ''}>
      仅当前楼栋（${esc(curName)}）</label>
    <button class="btn primary" onclick="go('sysdiagram')">🗺 去系统图</button>`;

  /* 系统图口径：按楼栋→楼层归属设备（与系统图同一解析函数 + 同一回退链） */
  const byBld = {};   // 楼栋 id -> { name, floors: {floor: [asset]}, total }
  const other = [];   // 无法归属楼栋的设备
  A.forEach((a) => {
    const bid = bidOf(a);
    if (!bid) { other.push(a); return; }
    const bldObj = (refs.buildings || []).find((x) => String(x.id) === String(bid)) || {};
    const info = assetSysLocation(a);
    const b = byBld[bldObj.id] = byBld[bldObj.id] || { floors: {}, total: 0,
      name: bldObj.name || String(bid), realId: bid };
    /* 楼层只认「自己的位置」解析出的楼层：靠机柜/容器/编号回退归属的设备没有本栋楼层 → 未分层，
       否则会把别栋楼层名挂到本栋的楼层分布上。 */
    const ownBld = locBldId(a.location_id);
    const fl = (ownBld && String(ownBld) === String(bid)) ? (info.floor || '未分层') : '未分层';
    (b.floors[fl] = b.floors[fl] || []).push(a);
    b.total++;
  });
  // 楼栋名/真实 id 用 buildings 主数据补全
  B.forEach((b) => {
    const k = bkey(b.name);
    if (byBld[k]) { byBld[k].name = b.name; byBld[k].realId = b.id; }
  });

  let h = '';
  /* 总览 KPI：设备总数（系统图可归属）+ 楼栋数。
     卡片可点：未归属 → 系统图「未归属设备」视图（buildingId=0）。 */
  const totalInSys = Object.values(byBld).reduce((n, b) => n + b.total, 0);
  const bldCount = Object.keys(byBld).length;
  h += `<div class="cards">
    <div class="card accent"><div class="num">${totalInSys} 台</div><div class="lbl">系统图设备</div></div>
    <div class="card"><div class="num">${bldCount} 栋</div><div class="lbl">楼栋</div></div>
    <div class="card ${other.length ? 'clickable' : ''}" ${other.length ? 'onclick="goBuildingUnowned()"' : ''}
      role="button" tabindex="0" title="点击查看未归属设备（位置缺失/已删除/编号无楼栋信息）">
      <div class="num">${other.length} 台</div><div class="lbl">未归属 →</div></div></div>`;

  /* 按楼栋 → 楼层统计（点击进入系统图） */
  h += '<h3>按楼栋 / 楼层（点击进入系统图）</h3>';
  if (!Object.keys(byBld).length) h += '<div class="empty">' + (scoped ? '当前范围内没有可归属楼栋的设备。' : '暂无可归属楼栋的设备。') + '</div>';
  else {
    Object.keys(byBld).sort().forEach((k) => {
      const b = byBld[k];
      const goAttr = b.realId ? `onclick="goBuilding(${b.realId})"` : '';
      h += `<div class="bld-block ${b.realId ? 'clickable' : ''}" ${goAttr}>
        <div class="bld-head">🗄 ${esc(b.name)} <span class="dist-num">${b.total} 台</span></div>`;
      /* 文字列表用 cmpFloorList：地下层按深度由浅到深（负一层 在 负二层 之前） */
      Object.keys(b.floors).sort(cmpFloorList).forEach((fl) => {
        h += `<div class="dist-row"><span class="dist-name">　${esc(fl)}</span><span class="dist-num">${b.floors[fl].length} 台</span></div>`;
      });
      h += '</div>';
    });
  }
  if (other.length) h += `<div class="dist-row clickable" onclick="goBuildingUnowned()" role="button" tabindex="0"
      title="点击查看这批设备的系统图">
    <span class="dist-name">📌 未归属楼栋</span><span class="dist-num">${other.length} 台 →</span></div>`;

  /* 按系统统计（系统图配色） */
  const bySys = {};
  A.forEach((a) => { bySys[a.system_id || 0] = (bySys[a.system_id || 0] || 0) + 1; });
  h += '<h3>按系统</h3>';
  h += Object.keys(bySys).length
    ? '<div class="dist-list">' + Object.keys(bySys).sort((x, y) => bySys[y] - bySys[x]).map((sid) =>
        `<div class="dist-row"><span class="dist-bar" style="width:${Math.round(bySys[sid] / A.length * 100)}%;background:${sysColor(sid)}"></span>
          <span class="dist-name">${esc(refName('systems', sid))}</span><span class="dist-num">${bySys[sid]} 台</span></div>`).join('') + '</div>'
    : '<div class="empty">暂无设备</div>';

  /* 按形态/分类统计（PDU/配线架/理线架/网桥/门锁/开门按钮/摄像头/交换机…）：
     用 modelIconKey 分形态，中文名走 ICON_LABEL；网桥资产（is_bridge=1）单独归「网桥」。
     点行进入系统图，便于按形态核对。 */
  const byForm = {};
  let brUnits = 0, viaPairs = 0;
  A.forEach((a) => {
    if (isBridgeAsset(a)) { brUnits++; return; }        /* 真实网桥资产：两台=一对，不按模型形态重复计 */
    if (viaBridgeOn(a)) viaPairs++;                     /* 经网桥接入的摄像头：每台=一对桥接链路 */
    const key = modelIconKey(a);
    byForm[key] = (byForm[key] || 0) + 1;
  });
  /* 网桥按「对」计入形态行（网桥成对使用，用户口径：每台经网桥摄像头=1 对） */
  const bridgePairsN = Math.ceil(brUnits / 2) + viaPairs;
  if (bridgePairsN) byForm.bridge = bridgePairsN;
  const FORM_LABEL = { ...ICON_LABEL, bridge: '网桥' };
  /* 形态→单位：整机设备（摄像头/交换机/门禁/网桥等）按「台」，板卡/面板件（PDU/配线架/理线架/
     门锁/开门按钮/光模块）按「个」。网桥是点对点链路两端各一台、按「对」安装：偶数台=成对「N 对」，
     奇数台（含单个）按「台」计，避免出现「0 对 + 1 台」。 */
  const FORM_UNIT = {
    pdu: '个', rack_pdu: '个', patch: '个', cablemgr: '个',
    exitbtn: '个', lock: '个', sfp: '个',
  };
  const unitOf = (k, n) => {
    if (k === 'bridge') return (n > 0 && n % 2 === 0) ? `${n / 2} 对` : `${n} 台`;
    return `${n} ${FORM_UNIT[k] || '台'}`;
  };
  /* 网桥显示：有经网桥摄像头时统一按「对」（=ceil(真实桥/2)+摄像头数）；
     否则沿用真实桥资产的 台/对 规则（奇数台→台，避免出现「0 对 + 1 台」）。 */
  const bridgeDisp = viaPairs > 0 ? `${bridgePairsN} 对` : unitOf('bridge', brUnits);
  const dispOf = (k) => (k === 'bridge' ? bridgeDisp : unitOf(k, byForm[k]));
  h += '<h3>按形态 / 分类</h3>';
  h += Object.keys(byForm).length
    ? '<div class="dist-list">' + Object.keys(byForm).sort((x, y) => byForm[y] - byForm[x]).map((k) =>
        `<div class="dist-row" onclick="goBuilding(${curBid || 0})" role="button" tabindex="0"
            title="${esc(FORM_LABEL[k] || k)}：${esc(dispOf(k))}${k === 'bridge' && viaPairs > 0 ? '（经网桥接入的摄像头每台 1 对）' : ''}">
          <span class="dist-name">${esc(FORM_LABEL[k] || k)}</span><span class="dist-num">${esc(dispOf(k))}</span></div>`).join('') + '</div>'
    : '<div class="empty">暂无设备</div>';

  /* 网桥：is_bridge=1 资产（两台=一对）+ 勾「使用网桥」的摄像头（每台 1 对，成对使用）。
     台账未建网桥资产时，只要摄像头勾了「使用网桥」，这里也按对接出数量。 */
  const bridges = A.filter(isBridgeAsset);
  const viaCams = A.filter(viaBridgeOn);
  const bridgePairsAll = Math.ceil(bridges.length / 2) + viaCams.length;
  h += '<h3>网桥' + (bridgePairsAll ? `（${bridgePairsAll} 对）` : '') + '</h3>';
  if (!bridges.length && !viaCams.length) {
    h += '<div class="empty">无网桥设备（资产表单勾选「网桥设备」即计入；摄像头勾选「使用网桥」每台按 1 对计入）</div>';
  } else {
    h += '<div class="dist-list">'
      + viaCams.map((a) =>
        `<div class="dist-row" onclick="showDeviceView(${a.id})" role="button" tabindex="0" title="点击查看设备详情">
          <span class="dist-name">${esc(a.asset_tag || ('#' + a.id))}</span>
          <span class="dist-num">1 对 · 经无线网桥接入${a.ip_address ? ' · ' + esc(a.ip_address) : ''}</span></div>`).join('')
      + bridges.map((a) =>
        `<div class="dist-row" onclick="showDeviceView(${a.id})" role="button" tabindex="0" title="点击查看设备详情">
          <span class="dist-name">${esc(a.asset_tag || ('#' + a.id))}</span>
          <span class="dist-num">${a.status || ''}${a.ip_address ? ' · ' + esc(a.ip_address) : ''}</span></div>`).join('')
      + '</div>';
  }

  /* 光模块（在用）—— 项目无库存：模块只在光纤链路在线时存在，上线自动插入、下线即删除；
     收发器链路（任一端是收发器）不插。点设备行进详情看端口。
     作用域化：只统计当前范围内的设备（勾选「仅当前楼栋」时不含别栋的光模块）。 */
  const SFP = d.sfp || [];
  const inScopeIds = new Set(A.map((a) => String(a.id)));
  const inUseSfp = SFP.filter((x) => x.status === '在用' && inScopeIds.has(String(x.asset_id)));
  const sfpByDev = {};
  inUseSfp.forEach((m) => {
    const d = sfpByDev[m.asset_id] = sfpByDev[m.asset_id] || { n: 0, ports: [] };
    d.n++; d.ports.push(String(m.port_number || ''));
  });
  const atag = (id) => ((A.find((x) => String(x.id) === String(id)) || {}).asset_tag || ('#' + id));
  h += '<h3>光模块（在用）</h3>';
  if (!inUseSfp.length) {
    h += '<div class="muted sm">无在用光模块。光纤口上线自动插入、下线即删除；光纤收发器链路不插。</div>';
  } else {
    const mx = Math.max.apply(null, Object.keys(sfpByDev).map((k) => sfpByDev[k].n));
    h += `<div class="dist-list">` + Object.keys(sfpByDev).sort((x, y) => sfpByDev[y].n - sfpByDev[x].n).map((k) => {
      const d = sfpByDev[k];
      return `<div class="dist-row" onclick="showDeviceView(${k})" role="button" tabindex="0" title="点击查看设备详情">
        <span class="dist-bar" style="width:${Math.max(4, Math.round(d.n / mx * 100))}%;background:var(--accent)"></span>
        <span class="dist-name">${esc(atag(k))}</span>
        <span class="dist-num st-num">${d.n} 个 · 口 ${d.ports.join(', ')}</span></div>`;
    }).join('') + '</div>';
  }
  box.innerHTML = h;
}
async function goBuilding(bid, focus) {
  ctx.buildingId = bid;
  ctx.topoFocus = focus || null;   /* 从拓扑图跳转：高亮该楼层/位置/设备 */
  await go('sysdiagram');
}

/* ---------- 资产台账（虚拟滚动 + 服务端分页，不再全量拉取） ---------- */
const LG_PAGE = 100, LG_ROW_H = 44;
let lgState = null;
async function renderAssetTable() {
  const gen = viewGen;
  const prev = _lgPreserve; _lgPreserve = null;
  view().innerHTML = `<div class="lg-wrap"><h2>📋 数据台账</h2>
    <div class="toolbar">
      <select id="lg-bld" class="lg-filter" onchange="lgFilterChange()"><option value="">全部楼栋</option></select>
      <select id="lg-floor" class="lg-filter" onchange="lgFilterChange()"><option value="">全部楼层</option></select>
      <select id="lg-loc" class="lg-filter" onchange="lgFilterChange()"><option value="">全部位置</option></select>
      <input id="lg-q" class="lg-search" placeholder="搜索 标签/IP/模型/分类/型号…" value="" oninput="lgSearchInput()">
      <span id="lg-count" class="muted"></span><span class="spacer"></span>
      <button class="btn" onclick="go('sysdiagram')">🗺 系统图</button>
    </div>
    <div id="lg-body" class="lg-scroll"></div></div>`;
  lgState = {
    rows: [], offset: 0, loading: false, hasMore: true, gen,
    q: prev ? (prev.q || '') : '',
    bld: prev ? (prev.bld || '') : String(ctx.buildingId || ''),
    floor: prev ? (prev.floor || '') : '',
    loc: prev ? (prev.loc || '') : '',
  };
  await Promise.all(['models', 'systems', 'manufacturers', 'locations', 'floors', 'buildings', 'device_types'].map((n) => loadRef(n)));
  /* 视图已切换：旧调用的 DOM 副作用（fillBldFilter/滚动监听）不得作用到新视图 */
  if (gen !== viewGen) return;
  /* 位置筛选：楼栋/楼层/位置 三级联动，选中只显示该位置资产（避免拉全库）。
     默认继承系统图当前楼栋：只统计当前楼栋的数据 */
  fillBldFilter();
  if (lgState.bld) { const b = $('#lg-bld'); if (b) b.value = lgState.bld; }
  fillFloorFilter(lgState.bld);
  if (lgState.floor) { const f = $('#lg-floor'); if (f) f.value = lgState.floor; }
  fillLocFilter(lgState.floor);
  if (lgState.loc) { const l = $('#lg-loc'); if (l) l.value = lgState.loc; }
  const qi = $('#lg-q'); if (qi) qi.value = lgState.q;
  const box = $('#lg-body');
  if (box) box.addEventListener('scroll', lgOnScroll);
  await lgFetch();
  /* 刷新前若已滚到较后位置，补拉到对应页再恢复滚动，避免「停在原地却跳回顶部」 */
  if (prev && prev.scrollTop > 0) {
    const need = Math.floor(prev.scrollTop / LG_ROW_H) + 1;
    let guard = 0;
    while (lgState.rows.length < need && lgState.hasMore && guard++ < 20) await lgFetch();
  }
  lgRender();
  if (prev && prev.scrollTop > 0) { const b = $('#lg-body'); if (b) b.scrollTop = prev.scrollTop; }
}
function fillBldFilter() {
  const b = $('#lg-bld'); if (!b) return;
  b.innerHTML = '<option value="">全部楼栋</option>' +
    (refs.buildings || []).map((x) => `<option value="${x.id}">${esc(x.name)}</option>`).join('');
}
function fillFloorFilter(bid) {
  const f = $('#lg-floor'); if (!f) return;
  const list = bid ? (refs.floors || []).filter((x) => String(x.building_id) === String(bid)) : (refs.floors || []);
  f.innerHTML = '<option value="">全部楼层</option>' +
    list.map((x) => `<option value="${x.id}">${esc(x.name)}</option>`).join('');
}
function fillLocFilter(fid) {
  const l = $('#lg-loc'); if (!l) return;
  let list = fid ? (refs.locations || []).filter((x) => String(x.floor_id) === String(fid)) : (refs.locations || []);
  /* 楼层未选时也要限定在所选楼栋内：否则同名位置（如各栋都有「弱电井」）跨楼栋混入，
     用户选「1栋弱电井」却看到/选到别栋弱电井设备（反馈）。 */
  if (!fid && lgState && lgState.bld) {
    const bFloors = new Set((refs.floors || []).filter((f) => String(f.building_id) === String(lgState.bld)).map((f) => String(f.id)));
    list = list.filter((x) => bFloors.has(String(x.floor_id)));
  }
  l.innerHTML = '<option value="">全部位置</option>' +
    list.map((x) => `<option value="${x.id}">${esc(x.name)}</option>`).join('');
}
/* 位置筛选变化：联动刷新下级下拉 + 重载列表（只拉当前位置资产）。
   重建下拉会丢失当前选择 → 保留仍属于当前上级的楼层/位置选择。 */
function lgFilterChange() {
  if (!lgState) return;
  lgState.bld = $('#lg-bld').value;
  const fKeep = $('#lg-floor').value;
  fillFloorFilter(lgState.bld);
  const fSel = [...$('#lg-floor').options].some((o) => o.value === fKeep) ? fKeep : '';
  $('#lg-floor').value = fSel;
  lgState.floor = fSel;
  const lKeep = $('#lg-loc').value;
  fillLocFilter(lgState.floor);
  const lSel = [...$('#lg-loc').options].some((o) => o.value === lKeep) ? lKeep : '';
  $('#lg-loc').value = lSel;
  lgState.loc = lSel;
  lgReload();
}
/* 台账搜索防抖：每击键发 /api/assets 会高频打后端；300ms 合流。
   qGen 代次仍作废在途旧查询，防抖只降低请求频率，不改变最终一致性。 */
let _lgSearchT = 0;
function lgSearchInput() {
  clearTimeout(_lgSearchT);
  _lgSearchT = setTimeout(lgReload, 300);
}
function lgReload() {
  if (!lgState) return;
  lgState.q = ($('#lg-q') && $('#lg-q').value || '').trim();
  lgState.rows = []; lgState.offset = 0; lgState.hasMore = true;
  lgState.qGen = (lgState.qGen || 0) + 1;   /* 新查询代次：作废仍在途的旧查询响应 */
  const box = $('#lg-body'); if (box) box.scrollTop = 0;
  lgFetch(true).then(lgRender).catch(() => {});
}
async function lgFetch(force) {
  const st = lgState; if (!st || (!force && (st.loading || !st.hasMore))) return;
  const myQ = st.qGen || 0;
  st.loading = true;
  /* 楼栋筛选口径与系统图一致：位置→楼层→楼栋，其次机柜/容器，其次标签推断。
     后端 building_id 只按「位置直接归属」过滤（1D 楼栋系统图 12 台、台账只有 1 台），
     故仅选楼栋（未选楼层/位置）时改为客户端按 assetBldId 归属，一次取回再过滤。 */
  const bldOnly = !!(st.bld && !st.floor && !st.loc);
  let qs = bldOnly ? ('limit=100000') : ('limit=' + LG_PAGE + '&offset=' + st.offset);
  if (st.q) qs += '&q=' + encodeURIComponent(st.q);
  if (!bldOnly) {
    if (st.bld) qs += '&building_id=' + st.bld;
    if (st.floor) qs += '&floor_id=' + st.floor;
    if (st.loc) qs += '&location_id=' + st.loc;
  }
  let list;
  try {
    list = await apiGet('/api/assets?' + qs);
  } catch (e) {
    /* 失败必须复位 loading：否则一次网络错误即永久冻结列表（搜索/翻页全失效） */
    if (st.qGen === myQ) st.loading = false;
    toast(e.message || '加载失败', 'error');
    return;
  }
  /* 视图已切换，或查询已更新（新搜索发出）：丢弃过期响应，不污染当前列表 */
  if (st.gen !== viewGen || (st.qGen || 0) !== myQ) {
    if (st.qGen === myQ) st.loading = false;
    return;
  }
  let arr = list || [];
  if (bldOnly) {
    const all = await getAssetsCached().catch(() => []);
    const byId = new Map((all || []).map((x) => [String(x.id), x]));
    arr = arr.filter((x) => Number(assetBldId(x, byId)) === Number(st.bld));
    st.rows = arr; st.offset = arr.length; st.hasMore = false; st.loading = false;
    return;
  }
  st.rows = st.rows.concat(arr);
  st.offset = st.rows.length;
  st.hasMore = arr.length >= LG_PAGE;
  st.loading = false;
}
function lgOnScroll() {
  const box = $('#lg-body'); if (!box || !lgState) return;
  const st = lgState;
  if (box.scrollTop + box.clientHeight >= box.scrollHeight - 300 && st.hasMore && !st.loading) lgFetch().then(lgRender).catch(() => {});
  lgRender();
}
function lgRowHtml(a) {
  const m = (refs.models || []).find((x) => String(x.id) === String(a.model_id));
  const inCab = rackInfo(a).inRack;   /* 上架(cabinet_id) 与 弱电箱装设备(parent_asset_id) 都算柜内 */
  return `<td><a href="#" onclick="showDeviceView(${a.id});return false">${esc(a.asset_tag)}</a></td>
    <td>${esc(a.device_type_name || (m && m.name) || '—')}</td>
    <td>${esc(a.manufacturer_name || '')} ${esc(m && m.model_no || '')}</td>
    <td><span class="badge" style="background:${sysColor(a.system_id)};color:#08101f">${esc(refName('systems', a.system_id))}</span></td>
    <td>${esc(a.location_name || refName('locations', a.location_id))}</td>
    <td>${esc(a.status)}</td><td>${inCab ? '▣ 柜内 U' + esc(a.rack_unit || '—') : '▢ 柜外'}</td>
    <td><button class="btn" onclick="showDeviceView(${a.id})">查看</button>
      <button class="btn" onclick="assetForm(${a.id})">编辑</button>
      <button class="btn danger" onclick="assetDel(${a.id})">删</button></td>`;
}
function lgRender() {
  const box = $('#lg-body'); if (!box || !lgState) return;
  const st = lgState;
  if (st.gen !== viewGen) return;          /* 切页后不再渲染旧 promise 的结果 */
  const H = box.clientHeight || 500;
  const top = box.scrollTop;
  const start = Math.max(0, Math.floor(top / LG_ROW_H) - 8);
  const end = Math.min(st.rows.length, start + Math.ceil(H / LG_ROW_H) + 16);
  /* 可视行区间未变化就不重建（修滚动抖动：mousemove/scroll 频繁触发但内容不变） */
  if (st._ls === start && st._le === end && st._ln === st.rows.length) return;
  st._ls = start; st._le = end; st._ln = st.rows.length;
  let html = `<table class="lg-table"><thead><tr>
    <th>编号</th><th>分类/模型</th><th>厂家/型号</th><th>系统</th><th>位置</th><th>状态</th><th>柜内/柜外</th><th>操作</th></tr></thead><tbody>`;
  if (start > 0) html += `<tr class="lg-sp" style="height:${start * LG_ROW_H}px"><td colspan="8"></td></tr>`;
  for (let i = start; i < end; i++) html += `<tr>${lgRowHtml(st.rows[i])}</tr>`;
  if (end < st.rows.length) html += `<tr class="lg-sp" style="height:${(st.rows.length - end) * LG_ROW_H}px"><td colspan="8"></td></tr>`;
  html += '</tbody></table>';
  box.innerHTML = html;
  const cnt = $('#lg-count');
  if (cnt) cnt.textContent = `已载 ${st.rows.length} 台${st.hasMore ? ' · 滚动加载更多' : ' · 全部'}`;
}

/* ---------- 设备表单（手动端口、容器） ---------- */
const ASSET_COLS = [
  { k: 'asset_tag', l: '设备名称/资产编号', req: 1 },
  { k: 'system_id', l: '所属系统', type: 'ref', ref: 'systems' },
  { k: 'device_type_id', l: '设备分类', type: 'ref', ref: 'device_types' },
  { k: 'manufacturer_id', l: '厂家', type: 'ref', ref: 'manufacturers' },
  { k: 'model_id', l: '设备模型', type: 'ref', ref: 'models' },
  { k: 'location_id', l: '安装位置', type: 'ref', ref: 'locations' },
  { k: 'cabinet_id', l: '所属机柜', type: 'ref', ref: 'cabinets', hint: '放入标准机柜（机柜视图 U 位图显示）；弱电箱/配电箱用「所在容器」' },
  { k: 'rack_unit', l: '柜内U位', hint: '机柜内设备底部所在的 U 位（U1 在最底）；留空按 U1 处理' },
  { k: 'parent_asset_id', l: '所在容器(机柜/弱电箱/配电箱/框架式机箱)', type: 'ref', ref: 'containers' },
  { k: 'ip_address', l: 'IP地址' },
  { k: 'via_bridge', l: '使用网桥', type: 'yesno', hint: '摄像头经无线网桥接入交换机时勾选；系统图显示网桥角标，拓扑图在摄像头与交换机之间渲染网桥（选摄像头模型才显示）' },
  { k: 'is_bridge', l: '网桥设备', type: 'yesno', hint: '这台资产是无线网桥（点对点无线传输，无需上下联端口管理）；统计里单独计为「网桥」' },
  { k: 'status', l: '状态', type: 'select', options: STATUSES, def: '在库' },
  { k: 'notes', l: '备注', type: 'textarea', full: 1 },
];
/* 设备表单「当前区域」楼栋：优先当前视图楼栋（系统图），否则按设备自身位置楼栋。
   未分层设备无位置，回退当前视图楼栋。 */
function assetAreaBldId(row) {
  let bid = ctx.buildingId || 0;
  if (!bid && row && row.location_id) {
    const loc = (refs.locations || []).find((l) => String(l.id) === String(row.location_id));
    const fl = loc ? (refs.floors || []).find((f) => String(f.id) === String(loc.floor_id)) : null;
    bid = fl ? Number(fl.building_id) : 0;
  }
  return bid || 0;
}
/* 位置是否属于某楼栋 */
function locInBld(loc, bid) {
  if (!bid || !loc) return false;
  const fl = (refs.floors || []).find((f) => String(f.id) === String(loc.floor_id));
  return fl && String(fl.building_id) === String(bid);
}
/* 机柜是否属于某楼栋（经位置→楼层→楼栋） */
function cabInBld(cab, bid) {
  if (!bid || !cab) return false;
  const loc = (refs.locations || []).find((l) => String(l.id) === String(cab.location_id));
  return loc ? locInBld(loc, bid) : false;
}
async function assetForm(id, preset, kindFilter) {
  await Promise.all(['models', 'systems', 'manufacturers', 'device_types', 'locations', 'floors', 'cabinets'].map((n) => loadRef(n)));
  // 容器列表 = 装设备的容器（机柜/弱电箱）；配电容器（配电箱/分电箱）不装设备，排除
  const all = await getAssetsCached();
  refs.containers = (all || []).filter((a) => isContainerAsset(a));
  let row = id ? await apiGet('/api/assets/' + id) : {};
  if (!id && preset) Object.assign(row, preset);
  /* 当前区域楼栋：位置/机柜下拉按此过滤（含当前已选值） */
  const areaBldId = assetAreaBldId(row);
  let body = ASSET_COLS.map((f) => fieldHtml(f, row[f.k], row)).join('');
  /* POE 由模型决定：选模型自动带出，只读展示 */
  body += `<div class="form-field" id="poe-field"><label>POE供电（由模型决定）</label>
    <select id="f_poe_show" disabled><option value="0">不支持</option><option value="1">支持 POE</option></select></div>`;
  /* 通用动态参数：按模型的 param_schema 渲染要填/选的参数（门禁门数、存储规格等） */
  body += `<div id="dyn-params" class="dyn-params"></div>`;
  /* 组件提示：该模型带哪些结构化组件（保存后在详情页配置） */
  body += `<div id="comp-hint" class="comp-hint"></div>`;
  const initVals = (() => { try { return JSON.parse(row.params || '{}'); } catch { return {}; } })();
  /* 标题随形态变化：机柜/箱体/设备（原硬编码"设备"，添加机柜时误导用户） */
  const kindLabel = kindFilter === 'cabinet' ? '机柜' : kindFilter === 'panel' ? '箱体' : '设备';
  showModal((id ? '编辑' : '新增') + kindLabel, body, async () => {
    const bad = checkRequired(ASSET_COLS);
    if (bad) { toast('请填写「设备名称/资产编号」', 'error'); bad.focus(); return; }
    /* 机柜模式兜底：必须选了机柜模型（否则资产无 kind → 详情被当普通设备） */
    if (kindFilter === 'cabinet') {
      const mSel = $('#f_model_id');
      const mObj = mSel && mSel.value ? (refs.models || []).find((x) => String(x.id) === String(mSel.value)) : null;
      if (!mObj || mObj.kind !== 'cabinet') {
        toast('机柜必须选择「模型类型=机柜」的模型', 'error');
        if (mSel) markErr(mSel, '必选机柜模型');
        return;
      }
    }
    const b = collectFields(ASSET_COLS, row);
    const sel = $('#f_model_id');
    const m = sel ? (refs.models || []).find((x) => String(x.id) === String(sel.value)) : null;
    /* POE 以模型为准 */
    b.poe = m && Number(m.poe) ? 1 : 0;
    /* 端口模板：模型带 port_template 时自动生成分组端口（含上联 role=up） */
    if (m && (m.model_port_template || m.port_template)) {
      const tpl = m.model_port_template || m.port_template;
      if (typeof tpl === 'string' && tpl.trim()) b.gen_ports_template = tpl;
      else if (Array.isArray(tpl)) b.gen_ports_template = JSON.stringify(tpl);
    } else if (m && Number(m.port_count) > 0) {
      /* 简单端口数：模型无端口模板时按 port_count 生成端口（末 sfp_ports 个为光纤）。
         仅新增资产时后端生成；编辑（PUT）后端忽略 gen_ports，无副作用。 */
      b.gen_ports = Number(m.port_count);
      b.gen_sfp = Number(m.sfp_ports) || 0;
    }
    /* 动态参数值进 assets.params */
    b.params = JSON.stringify(collectDynParams(modelSchema(m)));
    /* 组件实例参数：按模型声明的组件数量逐实例填参数（门位置/自定义组件参数），
       随资产提交；后端按 type+组件名+序号 写入对应组件子表（门端子 door_name 等）。仅新增生效。 */
    if (!id) {
      const cp = [];
      document.querySelectorAll('#gen_cc_list .gen-cc-note').forEach((el) => {
        const v = (el.value || '').trim();
        if (!v) return;
        cp.push({ type: el.dataset.type, n: parseInt(el.dataset.n, 10) || 1, params: v, name: el.dataset.name || '' });
      });
      if (cp.length) b.gen_component_params = JSON.stringify(cp);
    }
    try {
      if (id) await apiPut('/api/assets/' + id, b); else await apiPost('/api/assets', b);
      invalidateAssetsCache();
      closeModal(); toast('已保存'); refreshCurrent();
    } catch (e) { toast(e.message, 'error'); }
  }, { afterOpen: () => {
    /* ref 字段 → 输入动态筛选；模型/系统选中触发联动；机柜模式模型只留 cabinet */
    const refSetters = {};
    ASSET_COLS.filter((f) => f.type === 'ref').forEach((f) => {
      refSetters[f.k] = bindRefSearch(f, {
        /* 区域过滤：位置/机柜按当前楼栋筛选（含当前已选值，避免回显丢失）；
           形态过滤：机柜只留 cabinet 模型、箱体只留 panel 模型、设备只留 device 模型 */
        filter: (f.ref === 'locations')
          ? ((l) => !areaBldId || locInBld(l, areaBldId) || String(l.id) === String(row.location_id))
          : (f.ref === 'cabinets')
          ? ((c) => !areaBldId || cabInBld(c, areaBldId) || String(c.id) === String(row.cabinet_id))
          : (f.ref === 'models' && (kindFilter === 'cabinet' || kindFilter === 'panel' || kindFilter === 'device' || kindFilter === 'chassis'))
          /* 设备形态同时放行 chassis（框架式机箱=机架式设备，核心交换机等只能从「设备」入口添加，
             否则 kind==='chassis' 模型被过滤成「无匹配」，UI 无法新增核心交换机） */
          ? ((m) => m.kind === kindFilter || (kindFilter === 'device' && m.kind === 'chassis')) : null,
        onPick: f.k === 'model_id' ? () => assetModelChange(initVals)
              : (f.k === 'system_id' ? () => assetSystemChange(initVals, refSetters, kindFilter)
              : (f.k === 'cabinet_id' ? () => assetCabinetChange()
              : (f.k === 'device_type_id' ? () => assetTypeChange(initVals, refSetters, kindFilter) : null))),
      });
    });
    /* 初始：按当前已选系统过滤一次（机柜模式下不再二次过滤掉 cabinet 模型） */
    if (kindFilter !== 'cabinet') assetSystemChange(initVals, refSetters, kindFilter);
    assetModelChange(initVals);
    /* 机柜模式：自动预选机柜模型（选 U 数最大的标准机柜，避免用户不选模型保存
       → 资产被当普通设备，详情显示交换机视图/端口管理区，而非机柜 U位视图） */
    if (kindFilter === 'cabinet' && !$('#f_model_id').value) {
      const cabModels = (refs.models || []).filter((mm) => mm.kind === 'cabinet')
        .sort((a, b) => (Number(b.rack_height) || 0) - (Number(a.rack_height) || 0));
      if (cabModels.length) {
        const fModel = ASSET_COLS.find((c) => c.k === 'model_id');
        const hid = $('#f_model_id'), q = $('#f_model_id_q');
        if (hid && q && fModel) {
          hid.value = cabModels[0].id;
          q.value = refLabel(fModel, cabModels[0]);
          assetModelChange(initVals);
        }
      }
    }
  } });
}
/* 解析模型的 param_schema（JSON 数组） */
function modelSchema(m) {
  if (!m || !m.param_schema) return [];
  try { const a = JSON.parse(m.param_schema); return Array.isArray(a) ? a : []; } catch { return []; }
}
/* 按 schema 渲染动态参数字段；values=已存值 */
function dynParamsHtml(schema, values) {
  if (!schema.length) return '<div class="muted sm" style="padding:6px 0">该模型未定义参数。</div>';
  let h = '<h4 style="margin:14px 0 8px">模型参数（按「' + esc(values.__modelName || '所选模型') + '」自动列出）</h4><div class="dyn-grid">';
  schema.forEach((f) => {
    const k = f.key, lbl = f.label || k, v = values[k] != null ? values[k] : (f.default != null ? f.default : '');
    /* key 进 id 属性必须白名单清洗：仅字母数字下划线，杜绝 param_schema 注入（XSS） */
    const id = 'dp_' + String(k).replace(/[^A-Za-z0-9_]/g, '_');
    if (f.type === 'select' || (f.options && f.options.length)) {
      const opts = (f.options || []).map((o) => {
        const ov = typeof o === 'object' ? o.value : o;
        const ol = typeof o === 'object' ? o.label : o;
        return `<option value="${esc(ov)}" ${String(v) === String(ov) ? 'selected' : ''}>${esc(ol)}</option>`;
      }).join('');
      h += `<div class="form-field"><label>${esc(lbl)}</label><select id="${id}">${opts}</select></div>`;
    } else if (f.type === 'yesno') {
      h += `<div class="form-field"><label>${esc(lbl)}</label><select id="${id}"><option value="0" ${!v ? 'selected' : ''}>否</option><option value="1" ${v ? 'selected' : ''}>是</option></select></div>`;
    } else if (f.type === 'num') {
      h += `<div class="form-field"><label>${esc(lbl)}${f.unit ? ' (' + esc(f.unit) + ')' : ''}</label><input id="${id}" type="number" step="any" value="${esc(v)}"></div>`;
    } else {
      h += `<div class="form-field"><label>${esc(lbl)}</label><input id="${id}" value="${esc(v)}" placeholder="${esc(f.placeholder || '')}"></div>`;
    }
  });
  return h + '</div>';
}
/* 收集动态参数值 */
function collectDynParams(schema) {
  const out = {};
  schema.forEach((f) => {
    const el = $('#dp_' + String(f.key).replace(/[^A-Za-z0-9_]/g, '_')); if (!el) return;
    let v = el.value;
    if (f.type === 'num') v = v === '' ? null : Number(v);
    out[f.key] = v;
  });
  return out;
}
/* 选/换所属机柜：U 位留空则补 U1 并夹到机柜 U 数内（U1 在最底）。
   后端允许 U 位留空（= 入柜未占 U 位），但空着提交时表单自动补上，U 位图/上架才准确。
   编辑已有 U 位的设备不覆盖 —— onPick 只在选择变化时触发。 */
function assetCabinetChange() {
  const cSel = $('#f_cabinet_id'), uIn = $('#f_rack_unit');
  if (!cSel || !uIn) return;
  if (!cSel.value) { uIn.value = ''; return; }
  const cab = (refs.cabinets || []).find((c) => String(c.id) === String(cSel.value));
  const total = Math.max(1, Number(cab && cab.rack_units) || 42);
  const u = parseInt(String(uIn.value), 10);
  if (!Number.isFinite(u) || u < 1) uIn.value = '1';
  else uIn.value = String(Math.min(u, total));
}
/* 选模型变化：刷新 POE 展示 + 动态参数字段 + 分类联动（模型作为分类下级） */
function assetModelChange(initVals) {
  const sel = $('#f_model_id'); if (!sel) return;
  const m = (refs.models || []).find((x) => String(x.id) === String(sel.value));
  const poeShow = $('#f_poe_show');
  if (poeShow) poeShow.value = (m && Number(m.poe)) ? '1' : '0';
  /* 摄像头「使用网桥」勾选：选摄像头模型才显示（添加时模型未选→隐藏；选了非摄像头→隐藏） */
  const vbField = $('#f_via_bridge');
  if (vbField) {
    const dtH = $('#f_device_type_id');
    const cam = isCameraAsset({ model_id: m && m.id, device_type_id: dtH ? Number(dtH.value) : 0 });
    const wrap = vbField.closest('.form-field');
    if (wrap) wrap.hidden = !cam;
  }
  /* 模型带分类 → 自动锁定分类为模型所属分类（下级关系：模型决定分类，不可矛盾）；
     模型无分类 → 分类保持可选手动。 */
  const dtH = $('#f_device_type_id'), dtQ = $('#f_device_type_id_q');
  if (dtH && dtQ) {
    const dt = m && m.device_type_id ? (refs.device_types || []).find((x) => String(x.id) === String(m.device_type_id)) : null;
    if (dt) {
      dtH.value = String(dt.id); dtQ.value = dt.name;
      dtQ.disabled = true; dtQ.title = '分类由所选模型决定'; dtQ.placeholder = '';
    } else {
      dtQ.disabled = false; dtQ.title = '';
    }
  }
  const box = $('#dyn-params');
  if (box) {
    /* 保留用户已填参数：新模型 schema 仍声明的 key 沿用当前输入（不抹掉），
       仅丢弃新模型不再声明的 key（避免脏值入库）。首次（未渲染 dp_ 字段）不收集。 */
    const schema = modelSchema(m);
    let cur = {};
    if (box.querySelector('[id^="dp_"]')) {
      try {
        const raw = collectDynParams(schema) || {};
        Object.entries(raw).forEach(([k, v]) => { if (v !== null && v !== '') cur[k] = v; });
      } catch { cur = {}; }
    }
    const merged = Object.assign({}, initVals || {}, cur);
    const keep = {};
    schema.forEach((f) => { if (f.key in merged) keep[f.key] = merged[f.key]; });
    const vals = Object.assign({}, m ? { __modelName: (m.name || '') + (m.model_no ? ' ' + m.model_no : '') } : {}, keep);
    box.innerHTML = m ? dynParamsHtml(schema, vals) : '<div class="muted sm">请先选择设备模型。</div>';
  }
  /* 组件实例参数：数量由模型 components 声明（模型里填 名称/参数/数量），
     添加资产时按数量逐实例填参数（门位置/防区名/传感器位置…），保存即生成实例并写入参数。 */
  const ch = $('#comp-hint');
  if (ch) {
    const cmps = modelComponents(m);
    if (!cmps.length) { ch.innerHTML = ''; return; }
    let h = `<div class="comp-tip">该模型包含组件：<b>${cmps.map((c) => esc(compDisplayLabel(c))).join('、')}</b>`;
    if (cmps.every((c) => c.type === 'circuit')) h += '；回路在配电箱详情页的「回路」区配置。';
    h += '</div>';
    /* 展开成逐实例参数行：componentCount 给数量，COMP_PARAM_HINT 给每实例的参数占位。
       只为「后端会自动生成实例」的类型展开（COMPONENT_AUTOGEN）：
       硬盘/防区/传感器实例要在详情页手动加，这里展开会让用户填了参数却没有实例可落。 */
    const insts = [];
    cmps.forEach((c) => {
      if (c.type === 'circuit' || !COMPONENT_DEFS[c.type] || !COMPONENT_AUTOGEN.has(c.type)) return;
      const n = componentCount(c, {}, m);
      for (let i = 1; i <= n; i++) insts.push({ type: c.type, name: compDisplayLabel(c), raw: c.name || compDisplayLabel(c), idx: i });
    });
    if (insts.length) {
      h += '<div class="comp-tip"><b>组件实例参数</b>：按模型声明的数量生成实例，逐个填参数（如门位置/防区名/传感器位置），保存后写入设备</div>';
      h += '<div id="gen_cc_list" class="comp-list">';
      insts.forEach((it) => {
        h += `<div class="comp-row"><span class="comp-row-name" data-type="${esc(it.type)}" data-n="${it.idx}">${esc(it.name)} ${it.idx}</span>`
          + `<input class="gen-cc-note" data-type="${esc(it.type)}" data-n="${it.idx}" data-name="${esc(it.raw)}" placeholder="${esc(COMP_PARAM_HINT[it.type] || '参数')}"></div>`;
      });
      h += '</div>';
    }
    ch.innerHTML = h;
  }
}
/* 按所属系统快速筛选：设备分类 + 模型下拉只显示该系统的 */
function assetSystemChange(initVals, setters, kindFilter) {
  const syEl = $('#f_system_id'); if (!syEl) return;
  const sid = syEl.value;
  // 该系统下的设备分类
  let dts = refs.device_types || [];
  if (sid) dts = dts.filter((x) => String(x.system_id) === String(sid));
  // 联动更新候选（搜索式）：设备分类只显示该系统下的
  if (setters && setters.device_type_id) setters.device_type_id.setBase(dts);
  /* 若已选分类不在新候选内，清除 */
  if (setters && setters.device_type_id) {
    const dtH = $('#f_device_type_id');
    if (dtH && dtH.value && !dts.some((x) => String(x.id) === String(dtH.value))) { dtH.value = ''; const q = $('#f_device_type_id_q'); if (q) q.value = ''; }
  }
  assetTypeChange(initVals, setters, kindFilter);
}
/* 选设备分类变化：模型下拉只显示该分类下的模型（模型作为分类的下级）。
   同时保留系统级过滤：未选分类时按系统分类联动；已选模型不属于新候选 → 清除。 */
function assetTypeChange(initVals, setters, kindFilter) {
  const dtH = $('#f_device_type_id'); if (!dtH) return;
  const dtid = dtH.value;
  const syEl = $('#f_system_id'); const sid = syEl ? syEl.value : '';
  /* 系统分类集合（未选系统=全部分类） */
  let dts = refs.device_types || [];
  if (sid) dts = dts.filter((x) => String(x.system_id) === String(sid));
  const dtIds = new Set(dts.map((x) => String(x.id)));
  /* 模型候选：属于选中分类，或（未选分类时）属于系统分类；通用模型（无分类）恒显示 */
  let mods = refs.models || [];
  mods = mods.filter((m) => !m.device_type_id
    || (dtid ? String(m.device_type_id) === String(dtid) : dtIds.has(String(m.device_type_id))));
  /* 形态过滤（机柜/箱体/设备）在分类联动后仍生效，否则被 setBase 覆盖。
     设备形态放行 chassis：框架式机箱（核心交换机）是机架式设备，从「设备」入口添加 */
  if (kindFilter === 'cabinet' || kindFilter === 'panel' || kindFilter === 'device' || kindFilter === 'chassis')
    mods = mods.filter((m) => m.kind === kindFilter || (kindFilter === 'device' && m.kind === 'chassis'));
  if (setters && setters.model_id) setters.model_id.setBase(mods);
  /* 若已选模型不在新候选内，清除 */
  if (setters && setters.model_id) {
    const mH = $('#f_model_id');
    if (mH && mH.value && !mods.some((x) => String(x.id) === String(mH.value))) { mH.value = ''; const q = $('#f_model_id_q'); if (q) q.value = ''; }
  }
  assetModelChange(initVals);
}
async function assetDel(id) {
  const a = await apiGet('/api/assets/' + id).catch(() => null);
  const tag = a ? (a.asset_tag || ('#' + id)) : ('#' + id);
  if (!confirm('确认删除设备「' + tag + '」？其端口/门端子/硬盘等将一并删除。')) return;
  try { await apiDel('/api/assets/' + id); invalidateAssetsCache(); invalidateTopoCache(); toast('已删除'); refreshCurrent(); } catch (e) { toast(e.message, 'error'); }
}
/* 容器：把同区域柜外设备放入机柜（设 parent_asset_id 标记进柜，系统图不再单独渲染） */
async function containerPutIn(cabId) {
  const cab = await apiGet('/api/assets/' + cabId);
  if (!cab || !cab.location_id) { toast('请先给容器设置安装位置', 'error'); return; }
  const cabM = (refs.models || []).find((x) => String(x.id) === String(cab.model_id));
  const t = cabM && cabM.kind === 'panel' ? '箱体' : (cabM && cabM.kind === 'chassis' ? '框架式机箱' : '机柜');
  const all = await getAssetsCached();
  /* 候选：容器同区域（同 location_id）未进柜设备；配电容器不参与 */
  const cand = (all || []).filter((x) => !isContainerAsset(x) && !isPowerPanel(x) && !isBayCard(x, all)
    && Number(x.id) !== Number(cabId)
    && String(x.location_id) === String(cab.location_id)
    && String(x.parent_asset_id) !== String(cabId));
  if (!cand.length) { toast(t + '同区域暂无未放入设备可放入', 'error'); return; }
  const opts = cand.map((x) => `<option value="${x.id}">${esc(x.asset_tag)}${x.parent_asset_id ? ' · 已在其他' + t : ''}</option>`).join('');
  const body = `<div class="form-field"><label>选择设备（放入${t}）</label><select id="pi_dev">${opts}</select></div>`;
  showModal('放入' + t, body, async () => {
    const devId = $('#pi_dev').value;
    try {
      await apiPut('/api/assets/' + devId, { parent_asset_id: cabId });
      closeModal(); toast('已放入' + t); refreshCurrent();
    } catch (e) { toast(e.message, 'error'); }
  }, { cancelText: '取消' });
}
/* 容器：一键把某台设备放入机柜 */
/* 容器操作后：若当前正打开某设备详情模态，重渲染它（否则列表刷新但模态内容 stale） */
function refreshDetailIfOpen() {
  if (!_detailAssetId) return;
  const m = $('#modal');
  if (!m || m.classList.contains('hidden')) return;
  showDeviceView(_detailAssetId);
}
async function containerPutInOne(devId, cabId) {
  try {
    await apiPut('/api/assets/' + devId, { parent_asset_id: cabId });
    invalidateAssetsCache();
    toast('已放入机柜'); refreshCurrent(); refreshDetailIfOpen();
  } catch (e) { toast(e.message, 'error'); }
}
/* 容器：从机柜取出设备（清 parent_asset_id，回到楼层渲染） */
async function containerTakeOut(devId) {
  if (!confirm('从机柜取出该设备（#' + devId + '）？')) return;
  try {
    await apiPut('/api/assets/' + devId, { parent_asset_id: null });
    invalidateAssetsCache();
    toast('已取出'); refreshCurrent(); refreshDetailIfOpen();
  } catch (e) { toast(e.message, 'error'); }
}

/* 框架式核心交换机：从机箱取出板卡（解除 parent_asset_id，板卡变独立设备） */
async function chassisTakeOut(cardId) {
  if (!confirm('从机箱取出该板卡（#' + cardId + '）？')) return;
  try {
    await apiPut('/api/assets/' + cardId, { parent_asset_id: null });
    invalidateAssetsCache();
    toast('已取出板卡'); refreshCurrent(); refreshDetailIfOpen();
  } catch (e) { toast(e.message, 'error'); }
}
/* 框架式核心交换机：选择添加板卡（业务板卡/主控板）。板卡=子资产，端口按模型端口模板生成。 */
/* 板卡候选模型判定：业务板卡（linecard）/ 主控板（supervisor）。
   弹窗初始候选与「板卡类型」切换必须用同一判定，否则切回「业务板卡」会把
   所有非主控板模型（交换机/摄像机/PDU…）误列为板卡候选（实测）。 */
/* 板卡类型判定：icon 优先、名称兜底，且两者互斥（同一模型不会同时落入两类）。
   旧实现「名称含主控 + icon=linecard」会同时满足两函数 → 同一模型在两类下拉里重复出现。 */
function isSupervisorModel(md) {
  if (md.icon === 'linecard') return false;            /* icon 明确业务板卡 → 不按名称兜底成主控 */
  return md.icon === 'supervisor' || /主控|管理板|控制引擎/.test(String(md.name || ''));
}
function isLinecardModel(md) {
  if (md.icon === 'supervisor') return false;          /* icon 明确主控 → 不按名称兜底成业务板 */
  if (md.icon === 'linecard') return true;
  return /业务板|线卡|业务卡|板卡/.test(String(md.name || ''));
}
let _chassisCardType = 'line';   /* 当前选中的板卡类型（业务板卡/主控板） */
async function chassisAddCard(chassisId) {
  await loadRef('models');
  const chassis = await apiGet('/api/assets/' + chassisId);
  if (!chassis) return;
  /* 板卡候选模型：业务板卡（光/电口）/ 主控板 */
  const isSup = isSupervisorModel, isLine = isLinecardModel;
  const cands = (refs.models || []).filter((md) => md.kind !== 'chassis' && (isSup(md) || isLine(md)));
  if (!cands.length) {
    toast('请先建「业务板卡/主控板」设备模型（模型类型=设备）', 'error');
    return;
  }
  const optHtml = (arr) => arr.map((md) => `<option value="${md.id}">${esc(isSup(md) ? '主控板' : '业务板卡')} · ${esc(md.name || md.id)}${md.model_no ? ' (' + esc(md.model_no) + ')' : ''}</option>`).join('');
  const typeOpts = (v) => cands.filter((md) => (v === 'supervisor') ? isSup(md) : isLine(md));
  /* 默认编号：机箱名-卡N，N=现有「-卡N」最大序号+1。
     旧实现用「现有数量+1」，删掉中间一张后再加会撞 asset_tag UNIQUE（如剩卡1、卡3，数量+1=3 冲突）。 */
  const cardsNow = await apiGet('/api/assets?parent_asset_id=' + chassisId + '&limit=100000').catch(() => []);
  let maxSeq = 0;
  ((cardsNow || []).length ? cardsNow : []).forEach((c) => {
    const m = /-卡(\d+)$/.exec(String(c.asset_tag || ''));
    if (m) maxSeq = Math.max(maxSeq, parseInt(m[1], 10) || 0);
  });
  const defTag = (chassis.asset_tag || '机箱') + '-卡' + (maxSeq + 1);
  const body = `<div class="form-field"><label>板卡类型</label>
      <select id="cc-type" onchange="chassisCardTypeChange(this.value)">
        <option value="line"${_chassisCardType === 'line' ? ' selected' : ''}>业务板卡（光/电口）</option>
        <option value="supervisor"${_chassisCardType === 'supervisor' ? ' selected' : ''}>主控板</option></select></div>
    <div class="form-field"><label>板卡模型</label><select id="cc-model">${optHtml(typeOpts(_chassisCardType))}</select></div>
    <div class="form-field"><label>资产编号/名称</label>
      <input id="cc-tag" placeholder="如 板卡-1 / 主控A" value="${esc(defTag)}"></div>
    <div class="muted sm">板卡端口按其模型的「下行/上行 光/电口」配置生成；板卡自动装入该机箱（框架内按添加顺序显示）。</div>`;
  showModal('添加板卡 → ' + esc(chassis.asset_tag || ('#' + chassisId)), body, async () => {
    const msel = $('#cc-model'), tag = $('#cc-tag');
    const md = (refs.models || []).find((x) => String(x.id) === String(msel && msel.value));
    if (!md) { toast('请选择板卡模型', 'error'); return; }
    const b = {
      asset_tag: (tag && String(tag.value).trim()) || (md.name || '板卡'),
      model_id: md.id,
      device_type_id: md.device_type_id || 0,
      parent_asset_id: chassisId,
      location_id: chassis.location_id || 0,
      system_id: chassis.system_id || 0,   /* 继承机箱系统：否则板卡落入「未分配系统」 */
      status: '在库',
    };
    /* 板卡端口：与常规添加设备同口径——模型有 port_template 先发模板，
       否则按 port_count/sfp_ports 让后端生成。旧实现两者都不发 → 旧式 port_count 板卡 0 端口。 */
    if (md.port_template) b.gen_ports_template = md.port_template;
    else if (Number(md.port_count) > 0) {
      b.gen_ports = Number(md.port_count);
      b.gen_sfp = Number(md.sfp_ports) || 0;
    }
    try {
      await apiPost('/api/assets', b);   /* 端口由模型 port_template 自动生成 */
      invalidateAssetsCache(); closeModal(); toast('已添加板卡'); refreshCurrent(); refreshDetailIfOpen();
    } catch (e) { toast(e.message, 'error'); }
  });
}
/* 板卡类型切换：重渲染板卡模型下拉（按类型过滤） */
function chassisCardTypeChange(v) {
  _chassisCardType = v === 'supervisor' ? 'supervisor' : 'line';
  const sel = $('#cc-model'); if (!sel) return;
  const cands = (refs.models || []).filter((md) => md.kind !== 'chassis'
    && ((_chassisCardType === 'supervisor') ? isSupervisorModel(md) : isLinecardModel(md)));
  const optHtml = (arr) => arr.map((md) => `<option value="${md.id}">${esc(_chassisCardType === 'supervisor' ? '主控板' : '业务板卡')} · ${esc(md.name || md.id)}${md.model_no ? ' (' + esc(md.model_no) + ')' : ''}</option>`).join('');
  sel.innerHTML = optHtml(cands);
}

/* ============================================================
 * 结构化组件：按模型 components 声明，独立表独立 CRUD
 * 门禁端子 / 硬盘 / 防区端子 各自字段结构不同，不能混在 params
 * ============================================================ */
const COMPONENT_DEFS = {
  door_terminal: {
    table: 'door_terminals', label: '门端子',
    fields: [
      { k: 'term_no', l: '端子号', type: 'num' },
      { k: 'door_name', l: '门位置' },
      { k: 'door_type', l: '门型', type: 'select', options: ['单门', '双门'] },
      { k: 'lock_type', l: '门锁类型', type: 'select', options: ['电磁锁', '电插锁', '阳极锁', '电控锁', '无锁'] },
      { k: 'reader_mode', l: '读卡器配置', type: 'select', options: ['双读卡器', '读卡器+开门按钮', '单读卡器', '无'] },
      { k: 'notes', l: '备注' },
    ],
  },
  disk: {
    table: 'disks', label: '硬盘',
    fields: [
      { k: 'slot_no', l: '槽位', type: 'num' },
      { k: 'model', l: '硬盘型号' },
      { k: 'capacity_tb', l: '容量(TB)', type: 'num' },
      { k: 'status', l: '状态', type: 'select', options: ['正常', '故障', '已更换'], def: '正常' },
      { k: 'notes', l: '备注' },
    ],
  },
  zone_terminal: {
    table: 'zone_terminals', label: '防区端子',
    fields: [
      { k: 'zone_no', l: '防区号', type: 'num' },
      { k: 'name', l: '名称/位置' },
      { k: 'zone_type', l: '防区类型', type: 'select', options: ['红外对射', '门磁', '紧急按钮', '烟感', '其它'] },
      { k: 'notes', l: '备注' },
    ],
  },
  ccd_module: {
    table: 'ccd_modules', label: 'CCD模块',
    fields: [
      { k: 'slot_no', l: '槽位', type: 'num' },
      { k: 'name', l: '模块名称' },
      { k: 'module_type', l: '模块类型', type: 'select',
        options: ['CCD模块', '数字量输入', '数字量输出', '模拟量输入', '模拟量输出', '通讯模块'] },
      { k: 'status', l: '状态', type: 'select', options: ['正常', '故障', '未启用'], def: '正常' },
      { k: 'notes', l: '备注' },
    ],
  },
  sensor: {
    table: 'sensors', label: '传感器',
    fields: [
      { k: 'sensor_no', l: '编号', type: 'num' },
      { k: 'name', l: '名称/位置' },
      { k: 'sensor_type', l: '传感器类型', type: 'select',
        options: ['温湿度', '烟感', '水浸', '门磁', '红外', 'CO2', '照度', '风速', '其它'] },
      { k: 'status', l: '状态', type: 'select', options: ['正常', '故障', '离线'], def: '正常' },
      { k: 'notes', l: '备注' },
    ],
  },
  circuit: {
    table: 'circuits', label: '回路',
    fields: [
      { k: 'circuit_no', l: '回路号' }, { k: 'name', l: '用途' },
      { k: 'breaker', l: '空开' }, { k: 'cable', l: '线径' },
      { k: 'load_kw', l: '负载(kW)', type: 'num' }, { k: 'notes', l: '备注' },
    ],
  },
  /* 自定义组件：模型声明里自由添加的名称+参数+数量；设备详情按此表存实例。 */
  custom_component: {
    table: 'custom_components', label: '自定义组件',
    fields: [
      { k: 'name', l: '组件名' },
      { k: 'params', l: '参数' },
      { k: 'count', l: '数量', type: 'num' },
      { k: 'peer_asset_id', l: '关联设备', type: 'asset' },
      { k: 'notes', l: '备注' },
    ],
  },
};
function modelComponents(m) {
  if (!m || !m.components) return [];
  try { const a = JSON.parse(m.components); return Array.isArray(a) ? a : []; } catch { return []; }
}
/* 添加资产时「组件实例参数」输入框的占位提示：数量由模型声明，这里只填位置/名称等参数 */
const COMP_PARAM_HINT = {
  door_terminal: '门位置（如 1楼大门 / 地下室车库门）',
  disk: '硬盘型号或盘位（如 ST8000 4号盘位）',
  zone_terminal: '防区名称/位置（如 周界东侧）',
  ccd_module: '模块名称/位置',
  sensor: '传感器名称/位置',
  custom_component: '参数（如 12V 4路）',
};
/* 组件显示名：自定义组件用 name（用户填的组件名），内置用 def.label */
function compDisplayLabel(cmp) {
  if (!cmp) return '';
  if (cmp.type === 'custom_component') return cmp.name || '自定义组件';
  const d = COMPONENT_DEFS[cmp.type];
  return cmp.label || (d ? d.label : cmp.type);
}
/* 资产显示名：assets 表没有 friendly_name（那是 models 的列），编号优先 */
function assetLabel(a, id) {
  if (!a) return '#' + id;
  return a.asset_tag || a.serial_number || ('#' + (a.id != null ? a.id : id));
}
/* 组件应配置数量：固定 count 或引用参数 count_from（如门数=双门→2） */
function componentCount(cmp, params, model) {
  if (cmp.count_from) {
    let v = params ? params[cmp.count_from] : null;
    // 参数无值时 fallback 到模型的直接字段（如 door_count）
    if (v == null && model && model[cmp.count_from] != null) v = model[cmp.count_from];
    if (v == null) return 0;
    const n = parseInt(v, 10);
    if (!isNaN(n) && n > 0) return n;
    const map = { '单门': 1, '双门': 2, '四门': 4, '1': 1, '2': 2, '4': 4 };
    return map[String(v)] || 0;
  }
  /* 自定义组件：后端 assets_ensure_doors 对缺 count 的声明兜底成 1 个实例，
     前端必须同口径（否则模型没写 count 时永不展开实例参数行，填了也白填） */
  const n = parseInt(cmp.count, 10) || 0;
  return cmp.type === 'custom_component' ? Math.max(n, 1) : n;
}
/* 添加资产时可填实例参数的组件类型：只有后端 assets_ensure_doors 会按模型数量
   自动生成实例的类型（门端子/CCD/自定义组件）。硬盘/防区/传感器实例需在详情页手动加，
   这里展开输入行会写出无实例可落的参数（静默丢弃），故排除。 */
const COMPONENT_AUTOGEN = new Set(['door_terminal', 'ccd_module', 'custom_component']);
async function componentForm(assetId, type, id, panelId) {
  const def = COMPONENT_DEFS[type]; if (!def) return;
  const row = id ? await apiGet('/api/' + def.table + '/' + id) : {};
  /* 关联设备下拉：像端口/回路那样把组件指到另一台设备（自定义组件的 peer_asset_id） */
  const allAssets = def.fields.some((f) => f.type === 'asset')
    ? (await getAssetsCached().catch(() => []) || []) : [];
  const v2 = (x) => (x === '' || x == null ? 0 : x);
  const assetOpts = (sel, excludeId) => `<option value="0">— 不关联 —</option>` + allAssets
    .filter((x) => !excludeId || String(x.id) !== String(excludeId))
    .map((x) => `<option value="${esc(x.id)}" ${String(Number(v2(sel))) === String(x.id) ? 'selected' : ''}>${esc(assetLabel(x, x.id))}</option>`).join('');
  const body = def.fields.map((f) => {
    const v = row[f.k] != null ? row[f.k] : (f.def != null ? f.def : '');
    const fid = 'cf_' + f.k;
    if (f.type === 'asset') return `<div class="form-field"><label>${esc(f.l)}</label><select id="${fid}">${assetOpts(v, assetId)}</select></div>`;
    if (f.type === 'select') return `<div class="form-field"><label>${esc(f.l)}</label><select id="${fid}">${f.options.map((o) => `<option ${String(v) === String(o) ? 'selected' : ''}>${esc(o)}</option>`).join('')}</select></div>`;
    if (f.type === 'num') return `<div class="form-field"><label>${esc(f.l)}</label><input id="${fid}" type="number" step="any" value="${esc(v)}"></div>`;
    return `<div class="form-field"><label>${esc(f.l)}</label><input id="${fid}" value="${esc(v)}"></div>`;
  }).join('');
  showModal((id ? '编辑' : '添加') + def.label, body, async () => {
    const b = {};
    def.fields.forEach((f) => {
      const el = $('#cf_' + f.k); if (!el) return;
      if (f.type === 'asset') { b[f.k] = el.value === '' ? 0 : Number(el.value); return; }
      b[f.k] = f.type === 'num' ? (el.value === '' ? null : Number(el.value)) : el.value;
    });
    if (type === 'circuit') b.panel_asset_id = panelId || assetId;
    else b.asset_id = assetId;
    try {
      if (id) await apiPut('/api/' + def.table + '/' + id, b); else await apiPost('/api/' + def.table, b);
      invalidateTopoCache();   /* 组件（尤其 peer_asset_id）是组件拓扑的数据源，改了必须失效 */
      closeModal(); toast('已保存'); showDeviceView(assetId);
    } catch (e) { toast(e.message, 'error'); }
  });
}
async function componentDel(assetId, type, id) {
  const def = COMPONENT_DEFS[type]; if (!def) return;
  if (!confirm('确认删除该' + def.label + '（#' + id + '）？')) return;
  try { await apiDel('/api/' + def.table + '/' + id); invalidateTopoCache(); toast('已删除'); showDeviceView(assetId); }
  catch (e) { toast(e.message, 'error'); }
}
/* 详情页：按 components 分区渲染组件列表（各自独立表） */
async function componentsHtml(assetId, m, params) {
  const cmps = modelComponents(m);
  if (!cmps.length) return '';
  let h = '';
  const aAll = await getAssetsCached().catch(() => []);
  const aMap = new Map((aAll || []).map((a) => [String(a.id), a]));
  /* 被其它设备的组件关联（对方填了「关联设备 = 本设备」）：双向可见，
     像端口链路两端都能看见对方，不打开对方详情也知道谁引用了我。
     直接按 peer_asset_id 过滤（后端 fm[] 白名单），不拉全表。 */
  try {
    const rev = await apiGet('/api/custom_components?peer_asset_id=' + assetId).catch(() => []);
    if (rev.length) {
      const txt = rev.map((r) => {
        const s = aMap.get(String(r.asset_id)) || {};
        return assetLabel(s, r.asset_id) + '·' + (r.name || '组件');
      }).join('，');
      h += `<div class="comp-tip">被其它设备的组件关联：${esc(txt)}</div>`;
    }
  } catch (e) { /* 关联提示失败不影响组件列表本身 */ }
  for (const cmp of cmps) {
    const type = cmp.type, def = COMPONENT_DEFS[type];
    if (!def) continue;
    /* 回路由配电箱详情「回路」区（= 端口区）专门渲染：CRUD + 点回路看配电拓扑。
       此处跳过，避免同一份回路出现两个入口。 */
    if (type === 'circuit') continue;
    const qparam = (type === 'circuit') ? 'panel_asset_id' : 'asset_id';
    const list = await apiGet('/api/' + def.table + '?' + qparam + '=' + assetId).catch(() => []);
    const want = componentCount(cmp, params, m);
    const capTxt = want ? ' · 支持 ' + want + ' · 已装 ' + (list || []).length : '（已装 ' + (list || []).length + '）';
    h += `<h4>${esc(compDisplayLabel(cmp))}${capTxt}
      <button class="btn" onclick="componentForm(${assetId},'${type}',null)">＋ 添加${esc(def.label)}</button></h4>`;
    if (!(list || []).length) { h += `<div class="muted">暂无${esc(def.label)}。</div>`; continue; }
    const cols = def.fields.map((f) => `<th>${esc(f.l)}</th>`).join('');
    h += '<table><thead><tr>' + cols + '<th>操作</th></tr></thead><tbody>';
    (list || []).forEach((r) => {
      h += '<tr>' + def.fields.map((f) => {
        let v = r[f.k];
        if (f.type === 'asset') {
          const p = aMap.get(String(v));
          v = Number(v) > 0 ? assetLabel(p, v) : '';
        }
        if (f.type === 'select' && f.options && f.options.length) {
          // 已在选项中通常存原文，直接显示
        }
        return `<td>${esc(v == null || v === '' ? '—' : v)}</td>`;
      }).join('') +
        `<td><button class="btn" onclick="componentForm(${assetId},'${type}',${r.id})">编辑</button>` +
          (type === 'custom_component'
            ? ` <button class="btn" onclick="traceComponent(${r.id},${assetId})">链路</button>` : '') +
          ` <button class="btn danger" onclick="componentDel(${assetId},'${type}',${r.id})">删</button></td></tr>`;
    });
    h += '</tbody></table>';
  }
  return h;
}

/* ---------- 端口表单（手动） ---------- */
async function portForm(assetId, portId) {
  const p = portId ? await apiGet('/api/ports/' + portId) : {};
  const all = await getAssetsCached().catch(() => []);
  const me = (all || []).find((x) => String(x.id) === String(assetId)) || {};
  const isSw = isSwitchAsset(me);
  const cand = (all || []).filter((x) => Number(x.id) !== Number(assetId));
  const hit = p.peer_asset_id ? cand.find((x) => String(x.id) === String(p.peer_asset_id)) : null;
  const peerTag = p.peer_asset_tag || (hit ? hit.asset_tag : '');
  const peerIp = p.peer_ip || (hit ? hit.ip_address : '');
  const body = `
    <div class="form-field"><label>端口号 *</label><input id="pf_no" value="${esc(p.port_number || '')}"></div>
    <div class="form-field"><label>标签</label><input id="pf_label" value="${esc(p.port_label || '')}"></div>
    <div class="form-field"><label>链路类型</label><select id="pf_type">${LINK_TYPES.map((t) => `<option ${p.link_type === t ? 'selected' : ''}>${t}</option>`).join('')}</select></div>
    <div class="form-field"><label>上联口（相对标记）</label><select id="pf_up"><option value="0" ${!p.is_uplink ? 'selected' : ''}>否</option><option value="1" ${p.is_uplink ? 'selected' : ''}>是</option></select>
      <div class="muted sm" style="margin-top:4px">仅作本端口的相对标记；拓扑图按设备层级自动定向，不受此项影响（选错也不会让拓扑异常）。</div></div>
    <div class="form-field"><label>状态</label><select id="pf_status">${PORT_STATUSES.map((t) => `<option ${(isSw ? '在用' : (p.status || '空闲')) === t ? 'selected' : ''}>${t}</option>`).join('')}</select></div>
    <div class="form-field"><label>VLAN</label><input id="pf_vlan" value="${esc(p.vlan || '')}"></div>
    <div class="form-field full"><label>对端设备（输入编号 / IP / 名称筛选）</label>
      <input id="pf_peer_q" value="${esc(peerTag)}" placeholder="输入筛选，回车选第一项" autocomplete="off">
      <input type="hidden" id="pf_peer_id" value="${esc(p.peer_asset_id || '')}">
      <div id="pf_peer_list" class="peer-drop"></div>
    </div>
    <div class="form-field full"><label>本端IP（本设备地址，可直接改）</label>
      <input id="pf_my_ip" value="${esc(me.ip_address || '')}" placeholder="${isSw ? '设备自身管理地址' : '前端设备只有本端IP'}">
      <div class="muted sm">本设备的 IP，不是端口属性：保存端口时一并写回设备</div></div>
    ${isSw ? `<div class="form-field full"><label>对端IP（选中设备自动带出）</label><input id="pf_peer_ip" readonly value="${esc(peerIp)}" placeholder="选择对端设备后自动显示"></div>` : ''}
    <div class="form-field full"><label>对端端口号（选中对端设备后自动带出；前端设备只有一个接入网口）</label>
      <input id="pf_peer_port" value="${esc(p.peer_port_number || '')}" placeholder="如 24（对端设备上的端口号）" list="pf_peer_ports" autocomplete="off">
      <datalist id="pf_peer_ports"></datalist>
      <div class="muted sm">前端设备（摄像头/门禁）只有一个接入网口：选中后自动带出；对端端口由系统按需自动创建并上线</div></div>
    <div class="form-field full"><label>备注</label><input id="pf_desc" value="${esc(p.description || '')}"></div>`;
  showModal(portId ? '编辑端口' : '添加端口', body, async () => {
    clearErr();
    const no = String($('#pf_no').value || '').trim();
    if (!no) { markErr($('#pf_no'), '必填'); toast('请填写端口号', 'error'); return; }
    const vlanS = String($('#pf_vlan').value || '').trim();
    if (vlanS !== '' && !(/^\d+$/.test(vlanS) && Number(vlanS) >= 1 && Number(vlanS) <= 4094)) {
      markErr($('#pf_vlan'), '1-4094'); toast('VLAN 需为 1-4094 的数字', 'error'); return;
    }
    /* 同设备端口号重复会直接导致连线/镜像错乱，保存前拦一道 */
    const exist = await apiGet('/api/ports?asset_id=' + assetId).catch(() => []);
    if ((exist || []).some((x) => String(x.port_number) === no && Number(x.id) !== Number(portId))) {
      markErr($('#pf_no'), '已存在'); toast('该设备已存在端口号「' + no + '」', 'error'); return;
    }
    /* 对端端口号 → peer_port_id：需查到对端设备上该端口号的端口 */
    let peerPortId = null;
    const peerAssetId = $('#pf_peer_id').value ? Number($('#pf_peer_id').value) : null;
    const peerPortNo = String($('#pf_peer_port').value || '').trim();
    /* 已选对端设备却不填对端端口号 → 存出「半截链路」（peer_asset 有、peer_port 无），
       追踪时该端口既连不到对端、又占着 peer_asset，正是线上端口 1 的坏数据根因。
       端口两端必有端口号，空 = 用户漏填，拦下并提示。 */
    if (peerAssetId && !peerPortNo) {
      markErr($('#pf_peer_port'), '必填');
      toast('已选对端设备，请填写对端端口号（若不需要连线请清空对端设备）', 'error');
      return;
    }
    if (peerPortNo) {
      if (!peerAssetId) { markErr($('#pf_peer_id'), '先选对端设备'); toast('请先选择对端设备', 'error'); return; }
      const pps = await apiGet('/api/ports?asset_id=' + peerAssetId).catch(() => []);
      const pp = (pps || []).find((x) => String(x.port_number) === peerPortNo);
      if (!pp) { markErr($('#pf_peer_port'), '未找到'); toast('对端设备上未找到端口号「' + peerPortNo + '」', 'error'); return; }
      peerPortId = pp.id;
    }
    const b = {
      asset_id: assetId,
      port_number: no,
      port_label: $('#pf_label').value,
      link_type: $('#pf_type').value,
      is_uplink: Number($('#pf_up').value),
      status: $('#pf_status').value,
      vlan: $('#pf_vlan').value,
      peer_asset_id: peerAssetId,
      peer_port_id: peerPortId,
      description: $('#pf_desc').value,
    };
    try {
      if (portId) await apiPut('/api/ports/' + portId, b); else await apiPost('/api/ports', b);
      /* 本端IP 在端口表单里可改（旧版 readonly，改 IP 得回设备表单，找不到入口）。
         存的是设备级地址，与端口无关 → 单独 PUT assets，失败不影响端口已保存的事实。 */
      const myIpEl = $('#pf_my_ip'), myIp = String(myIpEl ? myIpEl.value : me.ip_address || '');
      if (myIp !== String(me.ip_address || '')) {
        try { await apiPut('/api/assets/' + assetId, { ip_address: myIp }); invalidateAssetsCache(); }
        catch (e2) { toast('本端IP 未更新：' + (e2 && e2.message ? e2.message : e2), 'error'); }
      }
      invalidateTopoCache(); closeModal(); toast('已保存'); showDeviceView(assetId);
    } catch (e) { toast(e.message, 'error'); }
  }, { cancelText: '取消' });
  /* 对端候选默认限本楼栋；点「显示全部设备」再看跨楼栋（含每台详情） */
  setupPeerFilter(cand, { bldId: assetBldId(me, new Map((all || []).map((x) => [String(x.id), x]))), allById: new Map((all || []).map((x) => [String(x.id), x])) });
}
/* 对端设备类型 → 是否"前端设备"（只有 1 个接入网口：摄像头/门禁等）。
   模块级：供 setupPeerFilter 选中回调与 autoFillPeerPort 复用。 */
function isFrontEndAsset(asset) {
  const m = (refs.models || []).find((x) => String(x.id) === String(asset.model_id));
  const k = (m && m.kind) || '';
  return k === 'camera' || k === 'door' || /摄像|枪机|半球|球机|门禁|读卡/.test(String(asset.device_type_name || ''));
}
/* 交换机判定：网络汇聚设备才有「本端IP + 对端IP」（对端IP=选中对端设备的IP，自动带出）。
   前端设备（摄像头/存储/服务器/门禁控制器等）只有本端IP，不显示对端IP。 */
function isSwitchAsset(asset) {
  if (!asset) return false;
  const m = (refs.models || []).find((x) => String(x.id) === String(asset.model_id));
  if (m && m.icon === 'switch') return true;
  if (m && m.kind === 'chassis') return true;   /* 框架式核心交换机归类为交换机 */
  return /交换/.test(String(asset.device_type_name || ''));
}
/* 对端设备：输入动态筛选（编号/IP/名称），点选或回车选中。
   2026-12-15 用户「系统图交换机选择对端设备时默认只显示当前楼栋的设备，跨楼栋点显示全部设备，
   列表显示对应设备的全部信息」——默认候选限本楼栋，点「显示全部设备」后含跨楼栋并展示详情。 */
function setupPeerFilter(cand, opts) {
  opts = opts || {};
  const q = $('#pf_peer_q'), list = $('#pf_peer_list'), hid = $('#pf_peer_id'), ip = $('#pf_peer_ip');
  if (!q || !list) return;
  const allMap = opts.allById;
  const bldId = Number(opts.bldId) || 0;
  /* 默认只列当前楼栋；bldId=0（本设备无楼栋）时不限制 */
  const inBld = (x) => !bldId || (allMap && Number(assetBldId(x, allMap)) === bldId);
  let showAll = false;
  const base = () => showAll || !bldId ? cand : cand.filter(inBld);
  /* bldId=0（本设备无楼栋）时筛选是空操作，不该出现「显示全部设备」——否则文案误导 */
  const allBtn = () => {
    if (!bldId) return '';
    if (showAll) return '<div class="peer-all-hint muted sm">显示全部设备（含跨楼栋）</div>';
    const total = cand.length, here = cand.filter(inBld).length;
    return `<button type="button" class="peer-showall btn sm">显示全部设备（${total} 台，本楼栋 ${here} 台）</button>`;
  };
  /* 每项显示：标签 + IP + 分类/型号 + 安装位置（楼栋·楼层·位置）。
     楼层/楼栋经 refs.locations 反查（location_id → 楼层 → 楼栋）；
     注意不能用 allById（按资产 id 索引）去查 location_id，那是不同的 id 空间。 */
  const detail = (x) => {
    const bits = [];
    if (x.ip_address) bits.push(esc(x.ip_address));
    if (x.device_type_name) bits.push(esc(x.device_type_name));
    if (x.model_name) bits.push(esc(x.model_name));
    const loc = (refs.locations || []).find((y) => String(y.id) === String(x.location_id));
    const locName = x.location_name || (loc && loc.name) || '';
    if (locName) {
      const fl = loc && loc.floor_id
        ? (refs.floors || []).find((f) => String(f.id) === String(loc.floor_id)) : null;
      const bl = fl ? (refs.buildings || []).find((b) => String(b.id) === String(fl.building_id)) : null;
      bits.push([bl && bl.name, fl && fl.name, locName].filter(Boolean).map(esc).join('·'));
    }
    return bits.length ? ' <span class="muted sm">' + bits.join(' · ') + '</span>' : '';
  };
  const show = (kw) => {
    const k = String(kw || '').trim().toLowerCase();
    const pool = base();
    const hits = (k ? pool.filter((x) =>
        (x.asset_tag || '').toLowerCase().includes(k) || (x.ip_address || '').toLowerCase().includes(k) ||
        (x.device_type_name || '').toLowerCase().includes(k) || (x.model_name || '').toLowerCase().includes(k))
      : pool).slice(0, 30);
    if (!hits.length) { list.innerHTML = '<div class="peer-empty">无匹配设备' + (bldId && !showAll ? '（仅本楼栋，可点「显示全部设备」）' : '') + '</div>' + allBtn(); list.style.display = 'block'; return; }
    list.innerHTML = hits.map((x) =>
      `<div class="peer-item" data-id="${x.id}" data-ip="${esc(x.ip_address || '')}" data-tag="${esc(x.asset_tag)}">${esc(x.asset_tag)}${detail(x)}</div>`).join('') + allBtn();
    list.style.display = 'block';
    list.querySelectorAll('.peer-item').forEach((el) => el.addEventListener('click', async () => {
      const a = cand.find((x) => String(x.id) === el.dataset.id) || {};
      hid.value = el.dataset.id; q.value = el.dataset.tag;
      /* 选中对端设备：对端有IP则自动带出（仅交换机显示对端IP字段；前端设备只有本端IP） */
      if (ip) ip.value = el.dataset.ip || '';
      list.style.display = 'none';
      /* 选中对端设备：自动带出对端端口号。
         前端设备（摄像头/门禁，只有一个接入网口）——有 1 个端口直接带出；
         无端口则默认「1」（唯一接入网口，保存时后端按需自动创建）；
         多端口（如交换机对交换机）不自动带，填入候选让用户选。
         回路表单（配电箱）复用同一套对端筛选：改自动带出对端回路号。 */
      if ($('#cf_peer_circuit')) await autoFillPeerCircuit(hid.value);
      else autoFillPeerPort(a, hid.value);
    }));
  };
  q.addEventListener('input', () => show(q.value));
  q.addEventListener('focus', () => show(q.value));
  /* 「显示全部设备」：切换含跨楼栋的候选，并展示每台设备的完整信息 */
  list.addEventListener('click', (e) => {
    const b = e.target.closest('.peer-showall');
    if (!b) return;
    e.stopPropagation();
    showAll = true;
    show(q.value);
  });
  q.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') { e.preventDefault(); const f = list.querySelector('.peer-item'); if (f) f.click(); }
    else if (e.key === 'Escape') {
      /* Esc 只收起候选列表，不能冒泡到全局把整个表单关掉（用户会丢失已填内容） */
      e.stopPropagation();
      list.style.display = 'none';
    }
  });
  q.addEventListener('blur', () => setTimeout(() => { list.style.display = 'none'; }, 200));
}
/* 选中对端设备后：查其端口，自动带出对端端口号（前端设备只有一个接入网口） */
async function autoFillPeerPort(asset, peerId) {
  const pno = $('#pf_peer_port'), dl = $('#pf_peer_ports');
  if (!pno || !peerId) return;
  const pps = await apiGet('/api/ports?asset_id=' + peerId).catch(() => []);
  const arr = Array.isArray(pps) ? pps : [];
  /* 候选列表：对端设备所有端口号（多端口时用户可选） */
  if (dl) dl.innerHTML = arr.map((x) => `<option value="${esc(x.port_number)}">`).join('');
  /* 单端口 → 直接带出；前端设备无端口 → 唯一接入网口默认「1」；多端口 → 不自动 */
  if (arr.length === 1) { pno.value = arr[0].port_number; }
  else if (arr.length === 0) { pno.value = isFrontEndAsset(asset) ? '1' : ''; }
}

/* ---------- 回路表单（配电箱的「端口」） ----------
   与端口逻辑一致：回路号唯一性前置校验、上级设备=配电箱/上级 PDU、
   对端回路号自动查/建（后端 resolve_peer_circuit）、保存后双向镜像。 */
async function circuitForm(panelId, circuitId) {
  const c = circuitId ? await apiGet('/api/circuits/' + circuitId) : {};
  const all = await getAssetsCached().catch(() => []);
  /* 对端候选按方向：上级必须能供电（配电箱/PDU，有回路）；下级是被供电方，普通用电设备也合法。
     不能让交换机等普通设备被选成上级（否则它的回路号永远为空、链路断在那里——线上选成过交换机）。 */
  const buildCand = (dir) => (all || []).filter((x) => {
    if (Number(x.id) === Number(panelId)) return false;
    return String(dir) === 'down' ? true : isCircuitAsset(x);
  });
  const cand = buildCand(c.peer_dir === 'down' ? 'down' : 'up');
  const hit = c.peer_asset_id ? (all || []).find((x) => String(x.id) === String(c.peer_asset_id)) : null;
  const body = `
    <div class="form-field"><label>回路号 *</label><input id="cf_no" value="${esc(c.circuit_no || '')}" placeholder="如 L1"></div>
    <div class="form-field"><label>用途</label><input id="cf_name" value="${esc(c.name || '')}" placeholder="如 照明 / 插座 / PDU供电"></div>
    <div class="form-field"><label>空开规格</label><input id="cf_breaker" value="${esc(c.breaker || '')}" placeholder="如 C16"></div>
    <div class="form-field"><label>线径</label><input id="cf_cable" value="${esc(c.cable || '')}" placeholder="如 BV2.5"></div>
    <div class="form-field"><label>负载(kW)</label><input id="cf_load" type="number" step="0.1" value="${c.load_kw != null ? esc(c.load_kw) : ''}"></div>
    <div class="form-field full"><label>对端方向（决定该回路连向哪一级）</label>
      <select id="cf_peer_dir">
        <option value="up" ${String(c.peer_dir || 'up') === 'up' ? 'selected' : ''}>↑ 上级（供电来源：上级配电箱 / PDU）</option>
        <option value="down" ${String(c.peer_dir) === 'down' ? 'selected' : ''}>↓ 下级（被供电：下级配电箱 / PDU / 用电设备）</option>
      </select>
      <div class="muted sm">与交换机的上联/下联同理：选「上级」表示对端是给本回路供电的那一级；选「下级」表示对端由本回路供电</div>
    </div>
    <div class="form-field full"><label>对端设备（配电箱 / PDU；输入编号筛选）</label>
      <input id="pf_peer_q" value="${esc(hit ? hit.asset_tag : '')}" placeholder="输入筛选，回车选第一项" autocomplete="off">
      <input type="hidden" id="pf_peer_id" value="${esc(c.peer_asset_id || '')}">
      <div id="pf_peer_list" class="peer-drop"></div>
    </div>
    <div class="form-field full"><label>对端回路号（对端设备上的回路号）</label>
      <input id="cf_peer_circuit" value="${esc(c.peer_circuit_no || '')}" list="cf_peer_circuits" placeholder="如 L2（对端设备上的回路号）" autocomplete="off">
      <datalist id="cf_peer_circuits"></datalist>
      <div class="muted sm">对端设备上该回路不存在时由系统自动创建并双向镜像（方向自动取反）；末端设备确实没有回路时才留空</div>
    </div>
    <div class="form-field full"><label>备注</label><input id="cf_notes" value="${esc(c.notes || '')}"></div>`;
  showModal(circuitId ? '编辑回路' : '添加回路', body, async () => {
    clearErr();
    const no = String($('#cf_no').value || '').trim();
    if (!no) { markErr($('#cf_no'), '必填'); toast('请填写回路号', 'error'); return; }
    /* 同配电箱回路号重复会直接导致连线/镜像错乱，保存前拦一道（与端口一致） */
    const exist = await apiGet('/api/circuits?panel_asset_id=' + panelId).catch(() => []);
    if ((exist || []).some((x) => String(x.circuit_no) === no && Number(x.id) !== Number(circuitId))) {
      markErr($('#cf_no'), '已存在'); toast('该配电箱已存在回路「' + no + '」', 'error'); return;
    }
    const peerAssetId = $('#pf_peer_id').value ? Number($('#pf_peer_id').value) : null;
    const peerNo = String($('#cf_peer_circuit').value || '').trim();
    if (peerNo && !peerAssetId) { markErr($('#cf_peer_circuit'), '先选对端设备'); toast('填对端回路号需先选对端设备', 'error'); return; }
    /* 已选对端设备却不填对端回路号：只有对端确为末端（无回路）才合法；
       对端本身有回路（配电箱/PDU/下级箱）而漏填 → 半截回路，拦下。
       与端口「半截链路」同理，避免线上回路 9 那种「peer_asset 有、peer_circuit 无」的坏数据。 */
    if (peerAssetId && !peerNo) {
      const pcs = await apiGet('/api/circuits?panel_asset_id=' + peerAssetId).catch(() => []);
      if ((pcs || []).length) {
        markErr($('#cf_peer_circuit'), '必填');
        toast('该对端设备已有回路，请填写对端回路号（末端设备确实无回路才可留空）', 'error');
        return;
      }
    }
    const loadS = String($('#cf_load').value || '').trim();
    const b = {
      panel_asset_id: panelId,
      circuit_no: no,
      name: $('#cf_name').value,
      breaker: $('#cf_breaker').value,
      cable: $('#cf_cable').value,
      load_kw: loadS === '' ? null : Number(loadS),
      notes: $('#cf_notes').value,
      peer_asset_id: peerAssetId,
      peer_circuit_number: peerNo || null,
      peer_dir: $('#cf_peer_dir') ? $('#cf_peer_dir').value : 'up',
    };
    try {
      if (circuitId) await apiPut('/api/circuits/' + circuitId, b); else await apiPost('/api/circuits', b);
      invalidateTopoCache(); closeModal(); toast('已保存'); showDeviceView(panelId);
    } catch (e) { toast(e.message, 'error'); }
  }, { cancelText: '取消' });
  setupPeerFilter(cand);
  /* 切换对端方向 → 候选集合跟着变（上级=配电箱/PDU；下级=含普通用电设备），并清空已选对端 */
  const dirSel = $('#cf_peer_dir');
  if (dirSel) dirSel.addEventListener('change', () => {
    const d = dirSel.value;
    setupPeerFilter(buildCand(d));
    const q = $('#pf_peer_q'); if (q) q.value = '';
    const hid = $('#pf_peer_id'); if (hid) hid.value = '';
    const no = $('#cf_peer_circuit'); if (no) no.value = '';
    /* 重播输入事件让候选列表立即刷新为新方向集合（否则还显示旧方向列表） */
    if (q) q.dispatchEvent(new Event('input', { bubbles: true }));
  });
}
/* 选中前端设备后：查其回路，自动带出对端回路号（回路逻辑与端口的 autoFillPeerPort 一致） */
async function autoFillPeerCircuit(peerId) {
  const no = $('#cf_peer_circuit'), dl = $('#cf_peer_circuits');
  if (!no || !peerId) return;
  const cs = await apiGet('/api/circuits?panel_asset_id=' + peerId).catch(() => []);
  const arr = Array.isArray(cs) ? cs : [];
  if (dl) dl.innerHTML = arr.map((x) => `<option value="${esc(x.circuit_no)}">`).join('');
  /* 单回路 → 直接带出；无回路（PDU 等末端设备）→ 留空；多回路 → 填入候选让用户选 */
  if (arr.length === 1) no.value = arr[0].circuit_no;
  else if (arr.length === 0) no.value = '';
}
async function circuitDel(id, panelId) {
  if (!confirm('确认删除该回路（#' + id + '）？')) return;
  try { await apiDel('/api/circuits/' + id); invalidateTopoCache(); toast('已删除'); showDeviceView(panelId); } catch (e) { toast(e.message, 'error'); }
}
/* 删除端口：此前端口只能新增/编辑，录错一个端口无法移除，只能删整台设备 */
async function portDel(id, assetId) {
  if (!confirm('确认删除该端口（#' + id + '）？对端关联会一并解除。')) return;
  try {
    await apiDel('/api/ports/' + id);
    invalidateTopoCache(); toast('已删除'); showDeviceView(assetId);
  } catch (e) { toast(e.message, 'error'); }
}

/* ============================================================
 * 设置（数据与一次性清空）
 * ============================================================ */
async function renderSettingsHome() {
  const gen = viewGen;   /* go() 已自增 */
  view().innerHTML = `<div class="settings-wrap"><h2>⚙ 设置 · 基础数据</h2>
    <div id="set-body"><div class="skeleton-wrap"><div class="skeleton-line"></div><div class="skeleton-line"></div><div class="skeleton-line short"></div><div class="skeleton-line"></div></div></div></div>`;
  const box = $('#set-body'); if (!box) return;
  /* 设备模型/设备分类/系统 与 项目/区域/楼栋/楼层/安装位置 都由两棵树全覆盖（树内可增删改），
     平铺 tab 不再重复列出；ENTITIES 定义保留，供树里的 renderEntityForm/entityDel 使用。 */
  const tabs = ['hierarchy', 'places', 'manufacturers'];
  const legacyTab = { projects: 'places', areas: 'places', buildings: 'places', floors: 'places', locations: 'places' };
  let tab = ctx.settingsTab || 'hierarchy';
  if (!tabs.includes(tab)) tab = legacyTab[tab] || 'hierarchy';   /* 残留旧 tab 值兜底，不白屏 */
  ctx.settingsTab = tab;
  const tabLabel = (t) => (t === 'hierarchy' ? '📂 层级' : t === 'places' ? '📍 位置层级' : ENTITIES[t].label);
  let h = '<div class="tabs">' + tabs.map((t) => `<button class="tab ${t === tab ? 'active' : ''}" onclick="settingsTab('${t}')">${esc(tabLabel(t))}</button>`).join('') + '</div>';
  h += tab === 'hierarchy'
    ? '<div class="toolbar"><button class="btn primary" onclick="hierAdd(\'systems\')">＋ 添加系统</button></div>'
    : tab === 'places'
      ? '<div class="toolbar"><button class="btn primary" onclick="placeAdd(\'projects\')">＋ 添加项目</button></div>'
      : `<div class="toolbar"><button class="btn primary" onclick="renderEntityForm('${tab}',null)">＋ 新增${esc(ENTITIES[tab].label)}</button></div>`;
  h += '<div id="set-list"></div>';
  /* 数据安全：后端已有 /api/backup、/api/restore，此前没有任何入口，用户只能命令行备份 */
  h += `<div class="danger-zone"><h4>数据备份与恢复</h4>
    <div class="toolbar"><button class="btn" onclick="downloadBackup()">⬇ 下载数据库备份</button>
      <button class="btn" onclick="pickRestore()">⬆ 从备份恢复</button>
      <input type="file" id="restore-file" accept=".db,application/octet-stream" style="display:none" onchange="restoreBackup(this)">
    </div>
    <div class="muted sm">备份是完整数据库（设备/端口/回路/层级/设置），恢复会覆盖当前全部数据。</div>
    <h4 style="margin-top:16px">危险操作</h4>
    <button class="btn danger" onclick="resetAll()">⚠ 清空全部数据（V2 初始化）</button></div>`;
  box.innerHTML = h;
  if (tab === 'hierarchy') await renderHierarchy(gen);
  else if (tab === 'places') await renderPlaceHierarchy(gen);
  else await renderSettingsList(tab, gen);
}

/* ---------- 层级结构：系统 → 设备分类 → 模型 ----------
   树形管理：选系统可在其下加分类，选分类可在其下加模型。
   分类/模型的「下级」关系由外键承载（device_types.system_id / models.device_type_id），
   此处只负责把它们渲染成可就地增删的树，表单复用 renderEntityForm 的 preset。 */
async function renderHierarchy(gen) {
  await Promise.all(['systems', 'device_types', 'models', 'manufacturers'].map((n) => loadRef(n)));
  const box = $('#set-list'); if (!box || gen !== viewGen) return;
  const sys = refs.systems || [];
  const dts = refs.device_types || [];
  const mods = refs.models || [];
  const dtOf = (tid) => dts.filter((x) => String(x.system_id) === String(tid));
  const mOf = (dtid) => mods.filter((x) => String(x.device_type_id) === String(dtid));
  /* 模型行参数摘要：平铺表格原可一屏速览的字段，删表格后在树里补回。
     只显示非空项，避免每行拖着一串「—」。 */
  const kindLabel = (m) => ({ device: '设备', cabinet: '机柜', panel: '配电箱' }[m.kind] || '设备');
  const mMeta = (m) => {
    const mfr = m.manufacturer_id ? ((refs.manufacturers || []).find((x) => String(x.id) === String(m.manufacturer_id)) || {}) : {};
    const p = [kindLabel(m), mfr.name, m.port_count ? '端口 ' + m.port_count : '',
      m.port_speed ? '速率 ' + m.port_speed : '',
      Number(m.poe) ? 'POE' : '', m.rack_height ? m.rack_height + 'U' : '', m.door_count ? '门 ' + m.door_count : ''];
    return p.filter((x) => x && x !== '—').join(' · ');
  };
  /* 模型行（参数摘要 + 编辑/删） */
  const mRow = (m) => `<div class="hier-row">
      <span class="hier-name">📦 ${esc(m.friendly_name || m.name)}</span>
      ${m.model_no ? `<span class="muted sm">${esc(m.model_no)}</span>` : ''}
      <span class="hier-meta">${esc(mMeta(m))}</span>
      <span class="hier-acts">
        <button class="btn sm" onclick="renderEntityForm('models',${m.id})">编辑</button>
        <button class="btn sm danger" onclick="entityDel('models',${m.id})">删</button>
      </span></div>`;

  /* 分类行（含其下模型） */
  const dtRow = (dt) => {
    const kids = mOf(dt.id);
    let h = `<details class="hier-l1"${kids.length ? ' open' : ''}>
      <summary class="hier-head">
        <span class="hier-name">📁 ${esc(dt.name)}</span>
        <span class="hier-meta">${(dt.rack_mount == null || dt.rack_mount === '' ? 1 : Number(dt.rack_mount)) ? '可上架' : '不可上架'}</span>
        <span class="hier-acts">
          <button class="btn sm" onclick="event.stopPropagation();hierAdd('models',{device_type_id:${dt.id}})">＋ 模型</button>
          <button class="btn sm" onclick="event.stopPropagation();renderEntityForm('device_types',${dt.id})">编辑</button>
          <button class="btn sm danger" onclick="event.stopPropagation();entityDel('device_types',${dt.id})">删</button>
        </span>
      </summary><div class="hier-kids">`;
    h += kids.length
      ? kids.map(mRow).join('')
      : '<div class="hier-empty">该分类下暂无模型</div>';
    h += '</div></details>';
    return h;
  };
  /* 系统节点：展开即见其分类，分类行内再挂模型 */
  const sysRow = (s) => {
    const kids = dtOf(s.id);
    let h = `<details class="hier-l0" open>
      <summary class="hier-head">
        <span class="hier-name">🔌 ${esc(s.name)}</span>
        <span class="hier-acts">
          <button class="btn sm" onclick="event.stopPropagation();hierAdd('device_types',{system_id:${s.id}})">＋ 分类</button>
          <button class="btn sm" onclick="event.stopPropagation();renderEntityForm('systems',${s.id})">编辑</button>
          <button class="btn sm danger" onclick="event.stopPropagation();entityDel('systems',${s.id})">删</button>
        </span>
      </summary><div class="hier-kids">`;
    h += kids.length
      ? kids.map(dtRow).join('')
      : '<div class="hier-empty">该系统下暂无设备分类</div>';
    h += '</div></details>';
    return h;
  };

  /* 孤儿分组：未归属系统的分类 / 未归属分类的模型，避免树外丢失 */
  const orphansDt = dts.filter((x) => !x.system_id);
  const orphansM = mods.filter((x) => !x.device_type_id);
  let h = '';
  sys.forEach((s) => { h += sysRow(s); });
  if (orphansDt.length || orphansM.length) {
    h += `<details class="hier-l0 hier-orphan"><summary class="hier-head">
      <span class="hier-name">🗂 未归属</span>
      <span class="hier-acts"><button class="btn sm" onclick="event.stopPropagation();hierAdd('device_types')">＋ 分类</button></span>
    </summary><div class="hier-kids">`;
    h += orphansDt.map(dtRow).join('');
    h += orphansM.length
      ? orphansM.map(mRow).join('')
      : '';
    h += '</div></details>';
  }
  if (!h) h = '<div class="empty">暂无系统，点上方「＋ 添加系统」开始建层级。</div>';
  box.innerHTML = h;
}
/* 在节点下直接添加：系统下加分类、分类下加模型（preset 预填外键，表单里仍可改） */
function hierAdd(tab, preset) { return renderEntityForm(tab, null, preset || {}); }

/* ---------- 位置层级树：项目 → 区域 → 楼栋 → 楼层 → 安装位置 ----------
   外键链 areas.project_id / buildings.area_id / floors.building_id / locations.floor_id。
   任意节点可增删改；点节点名跳系统图定位（楼栋选中、楼层高亮、位置提示）。
   进入时强制 loadRef，确保系统图里的增删改立刻反映到树上。 */
function placeAdd(tab, preset) { return renderEntityForm(tab, null, preset || {}); }
async function placeToSys(kind, id) {
  /* 只接数字 id：节点名是用户数据，不拼进 onclick（避免存储型 XSS） */
  await Promise.all(['areas', 'buildings', 'floors', 'locations'].map((n) => loadRef(n)));
  const areas = refs.areas || [], buildings = refs.buildings || [], floors = refs.floors || [], locs = refs.locations || [];
  const nid = Number(id);
  let bld = null, fl = null, locName = '';
  if (kind === 'project') {
    bld = buildings.find((b) => areas.some((a) => String(a.id) === String(b.area_id) && Number(a.project_id) === nid));
  } else if (kind === 'area') {
    bld = buildings.find((b) => Number(b.area_id) === nid);
  } else if (kind === 'building') {
    bld = buildings.find((b) => Number(b.id) === nid);
  } else if (kind === 'floor') {
    fl = floors.find((f) => Number(f.id) === nid);
    bld = fl && buildings.find((b) => String(b.id) === String(fl.building_id));
  } else if (kind === 'location') {
    const lc = locs.find((x) => Number(x.id) === nid);
    fl = lc && floors.find((f) => String(f.id) === String(lc.floor_id));
    bld = fl && buildings.find((b) => String(b.id) === String(fl.building_id));
    locName = lc ? lc.name : '';
  }
  if (!bld) { toast('该节点下没有楼栋，无法定位到系统图', 'error'); return; }
  ctx.buildingId = Number(bld.id);
  ctx.topoFocus = fl ? { floorName: fl.name } : null;   /* renderSysDiagram 用它高亮整层 */
  await go('sysdiagram');
  if (locName) toast('已定位到：' + bld.name + ' ' + (fl ? fl.name : '') + ' · ' + locName);
}
async function renderPlaceHierarchy(gen) {
  await Promise.all(['projects', 'areas', 'buildings', 'floors', 'locations'].map((n) => loadRef(n, true)));
  const box = $('#set-list'); if (!box || gen !== viewGen) return;
  const pr = refs.projects || [], ar = refs.areas || [], bd = refs.buildings || [], fl = refs.floors || [], lc = refs.locations || [];
  const kids = (list, key, id) => list.filter((x) => String(x[key]) === String(id));
  const has = (list, id) => list.some((x) => String(x.id) === String(id));
  const acts = (arr) => `<span class="hier-acts">${arr.join('')}</span>`;
  const eBtn = (tab, id) => `<button class="btn sm" onclick="event.stopPropagation();renderEntityForm('${tab}',${id})">编辑</button>`;
  const dBtn = (tab, id) => `<button class="btn sm danger" onclick="event.stopPropagation();entityDel('${tab}',${id})">删</button>`;
  /* preset 只放 id（数字），拼进 onclick 无注入风险 */
  const aBtn = (tab, preset, label) => {
    const p = Object.keys(preset).map((k) => `${k}:${Number(preset[k])}`).join(',');
    return `<button class="btn sm" onclick="event.stopPropagation();placeAdd('${tab}',{${p}})">＋ ${label}</button>`;
  };
  const jump = (kind, id, icon, name, meta) =>
    `<span class="hier-name place-jump" onclick="placeToSys('${kind}',${id})" title="点此在系统图查看">${icon} ${esc(name)}</span>${meta || ''}`;

  const locRow = (l) => `<div class="hier-row">${jump('location', l.id, '📌', l.name)}
    ${acts([eBtn('locations', l.id), dBtn('locations', l.id)])}</div>`;
  const flRow = (f) => {
    const cs = kids(lc, 'floor_id', f.id);
    return `<details class="hier-l3" open><summary class="hier-head">
      ${jump('floor', f.id, '📄', f.name, `<span class="hier-meta">${cs.length} 个安装位置</span>`)}
      ${acts([aBtn('locations', { floor_id: f.id }, '安装位置'), eBtn('floors', f.id), dBtn('floors', f.id)])}
      </summary><div class="hier-kids">${cs.length ? cs.map(locRow).join('') : '<div class="hier-empty">该楼层下暂无安装位置</div>'}</div></details>`;
  };
  const bldRow = (b) => {
    const cs = kids(fl, 'building_id', b.id);
    return `<details class="hier-l2" open><summary class="hier-head">
      ${jump('building', b.id, '🏢', b.name, `<span class="hier-meta">${cs.length} 个楼层</span>`)}
      ${acts([aBtn('floors', { building_id: b.id }, '楼层'), eBtn('buildings', b.id), dBtn('buildings', b.id)])}
      </summary><div class="hier-kids">${cs.length ? cs.map(flRow).join('') : '<div class="hier-empty">该楼栋下暂无楼层</div>'}</div></details>`;
  };
  const areaRow = (a) => {
    const cs = kids(bd, 'area_id', a.id);
    return `<details class="hier-l1" open><summary class="hier-head">
      ${jump('area', a.id, '📍', a.name, `<span class="hier-meta">${cs.length} 个楼栋</span>`)}
      ${acts([aBtn('buildings', { area_id: a.id }, '楼栋'), eBtn('areas', a.id), dBtn('areas', a.id)])}
      </summary><div class="hier-kids">${cs.length ? cs.map(bldRow).join('') : '<div class="hier-empty">该区域下暂无楼栋</div>'}</div></details>`;
  };
  const prRow = (p) => {
    const cs = kids(ar, 'project_id', p.id);
    return `<details class="hier-l0" open><summary class="hier-head">
      ${jump('project', p.id, '📁', p.name, `<span class="hier-meta">${cs.length} 个区域</span>`)}
      ${acts([aBtn('areas', { project_id: p.id }, '区域'), eBtn('projects', p.id), dBtn('projects', p.id)])}
      </summary><div class="hier-kids">${cs.length ? cs.map(areaRow).join('') : '<div class="hier-empty">该项目下暂无区域</div>'}</div></details>`;
  };

  let h = pr.map(prRow).join('');
  /* 孤儿分组：外键指向已删父节点的数据不能凭空消失，仍给编辑/删除入口 */
  const oa = ar.filter((x) => !has(pr, x.project_id)), ob = bd.filter((x) => !has(ar, x.area_id));
  const of = fl.filter((x) => !has(bd, x.building_id)), ol = lc.filter((x) => !has(fl, x.floor_id));
  if (oa.length || ob.length || of.length || ol.length) {
    const chunk = (title, rows) => rows.length
      ? `<details class="hier-l0 hier-orphan"><summary class="hier-head"><span class="hier-name">⚠ ${title}（${rows.length}）</span></summary><div class="hier-kids">${rows.join('')}</div></details>` : '';
    h += chunk('未归属区域的楼栋', ob.map((x) => `<div class="hier-row">${jump('building', x.id, '🏢', x.name)}${acts([eBtn('buildings', x.id), dBtn('buildings', x.id)])}</div>`))
      + chunk('未归属楼栋的楼层', of.map((x) => `<div class="hier-row">${jump('floor', x.id, '📄', x.name)}${acts([eBtn('floors', x.id), dBtn('floors', x.id)])}</div>`))
      + chunk('未归属楼层的安装位置', ol.map((x) => `<div class="hier-row">${jump('location', x.id, '📌', x.name)}${acts([eBtn('locations', x.id), dBtn('locations', x.id)])}</div>`))
      + chunk('未归属项目的区域', oa.map((x) => `<div class="hier-row">${jump('area', x.id, '📍', x.name)}${acts([eBtn('areas', x.id), dBtn('areas', x.id)])}</div>`));
  }
  if (!h) h = '<div class="empty">暂无项目，点上方「＋ 添加项目」开始建层级。</div>';
  box.innerHTML = h;
}

async function settingsTab(t) { ctx.settingsTab = t; renderSettingsHome(); }
async function renderSettingsList(tab, gen) {
  const cfg = ENTITIES[tab];
  /* 列表列可能是 ref（如型号列表的厂家列）：先加载对应引用表，否则 refName 回退成「#编号」 */
  const refTables = [...new Set((cfg.cols || []).filter((c) => c.type === 'ref').map((c) => c.ref))];
  await Promise.all(refTables.map((r) => loadRef(r)));
  const list = await apiGet('/api/' + tab + '?limit=100000');
  const box = $('#set-list'); if (!box || gen !== viewGen) return;
  const cols = cfg.listCols || cfg.cols.map((c) => c.k);
  let h = '<table><thead><tr>' + cols.map((k) => {
    const f = cfg.cols.find((c) => c.k === k); return `<th>${esc(f ? f.l : k)}</th>`;
  }).join('') + '<th>操作</th></tr></thead><tbody>';
  (list || []).forEach((r) => {
    h += '<tr>' + cols.map((k) => {
      const f = cfg.cols.find((c) => c.k === k);
      let v = r[k];
      if (f && f.type === 'ref') v = refName(f.ref, v);
      if (f && f.type === 'yesno') v = Number(v) ? '是' : '否';
      if (f && f.type === 'select' && f.options && f.options.length) {
        const hit = f.options.find((o) => String(typeof o === 'object' ? o.value : o) === String(v));
        if (hit) v = typeof hit === 'object' ? hit.label : hit;
      }
      return `<td>${esc(v == null || v === '' ? '—' : v)}</td>`;
    }).join('') +
      `<td><button class="btn" onclick="renderEntityForm('${tab}',${r.id})">编辑</button>
        <button class="btn danger" onclick="entityDel('${tab}',${r.id})">删</button></td></tr>`;
  });
  h += '</tbody></table>';
  if (!(list || []).length) h = '<div class="empty">暂无数据，点上方新增。</div>';
  box.innerHTML = h;
}
async function entityDel(tab, id) {
  const def = ENTITIES[tab] || { label: tab };
  if (!confirm('确认删除' + def.label + '（#' + id + '）？')) return;
  try { await apiDel('/api/' + tab + '/' + id); await loadRef(tab, true); toast('已删除'); refreshCurrent(); } catch (e) { toast(e.message, 'error'); }
}
function downloadBackup() { window.location = '/api/backup'; }
function pickRestore() { const f = $('#restore-file'); if (f) { f.value = ''; f.click(); } }
async function restoreBackup(input) {
  const file = input && input.files && input.files[0];
  if (!file) return;
  if (!confirm('将用「' + file.name + '」覆盖当前数据库（全部数据），且不可撤销。确认恢复？')) { input.value = ''; return; }
  try {
    const buf = await file.arrayBuffer();
    /* 复用 api()：opts.headers 覆盖默认 JSON 头，body 直接传二进制；错误解析统一由 api() 负责 */
    await api('/api/restore', { method: 'POST', headers: { 'Content-Type': 'application/octet-stream' }, body: buf });
    toast('恢复完成，正在重新加载…');
    setTimeout(() => location.reload(), 800);
  } catch (e) { toast('恢复失败：' + e.message, 'error'); input.value = ''; }
}
async function resetAll() {
  if (!confirm('⚠ 将清空全部数据（设备/端口/回路/模型/系统/厂家/项目/区域/楼栋/楼层/位置/机柜），且不可恢复！确认？')) return;
  if (!confirm('再次确认：真的要清空全部数据吗？')) return;
  try { await apiPost('/api/reset_all', {}); invalidateAssetsCache(); toast('已清空全部数据'); Object.keys(refs).forEach((k) => delete refs[k]); go('sysdiagram'); }
  catch (e) { toast(e.message, 'error'); }
}

/* ---------- 搜索 ---------- */
async function globalSearch() {
  const q = ($('#search-q') && $('#search-q').value || '').trim();
  if (!q) return;
  try {
    const r = await apiGet('/api/search?q=' + encodeURIComponent(q));
    const rows = Array.isArray(r) ? r : (r && r.results) || [];
    if (!rows.length) { toast('无匹配结果'); return; }
    /* 结果条目 → 进入对应视图：资产/端口→设备详情、机柜→机柜 U 位图、其余→提示 */
    const goHit = (x) => {
      closeModal();
      const t = x.type, id = Number(x.id);
      if (t === 'asset') showDeviceView(id);
      else if (t === 'cabinet') openCabinet(id);
      else if (t === 'port') showDeviceView(Number(x.asset_id) || id);
      else toast('已定位「' + (x.name || x.asset_tag || ('#' + id)) + '」，请到对应页面查看');
    };
    const lbl = (x) => x.type === 'asset'
      ? `${x.asset_tag || ('#' + x.id)}${x.model_name || x.device_type_name ? ' · ' + (x.model_name || x.device_type_name) : ''}${x.ip_address ? ' · ' + x.ip_address : ''}`
      : x.type === 'cabinet'
      ? `${x.name || ('#' + x.id)} · 机柜${x.building_name ? ' · ' + x.building_name : ''}${x.location_name ? ' · ' + x.location_name : ''}`
      : x.type === 'port'
      ? `端口 ${x.port_number || ''}${x.port_label ? '（' + x.port_label + '）' : ''} · ${x.asset_tag || ('#' + x.asset_id)}`
      : `${x.name || x.asset_tag || ('#' + x.id)} · ${x.type}`;
    /* 单条：直接进对应视图；多条：弹结果列表，点条目跳转（不再只 toast「找到 N 条」） */
    if (rows.length === 1) { goHit(rows[0]); return; }
    const body = '<div class="search-results">' +
      rows.map((x) => `<button class="btn search-hit" data-t="${esc(x.type)}" data-id="${x.id}" data-aid="${x.asset_id || ''}">${esc(lbl(x))}</button>`).join('') +
      '</div>';
    showModal('搜索结果（' + rows.length + ' 条）', body, null, {
      cancelText: '关闭',
      afterOpen: () => {
        const box = $('#modal-body'); if (!box) return;
        box.onclick = (e) => {
          const b = e.target.closest('.search-hit'); if (!b) return;
          goHit({ type: b.dataset.t, id: b.dataset.id, asset_id: b.dataset.aid });
        };
      },
    });
  } catch (e) { toast(e.message, 'error'); }
}

/* ---------- 启动 ---------- */
function boot() {
  $$('.nav-item[data-view]').forEach((n) => n.addEventListener('click', () => go(n.dataset.view)));
  const bs = $('#btn-search'); if (bs) bs.addEventListener('click', globalSearch);
  /* ---------- 导入设备清单（CSV） ----------
   数据实际来自 Excel（IP 规划 / 报价清单），手工录入 194 台不可行，
   故提供 CSV 导入：表头顺序无关，层级字段不存在时自动创建。 */
let _impText = '';

function importCsvWizard() {
  _impText = '';
  showModal('导入设备清单（CSV）', `
    <div class="form-group">
      <label>选择 CSV 文件</label>
      <input type="file" id="imp-file" accept=".csv,text/csv" style="width:100%">
    </div>
    <div id="imp-preview" class="muted">尚未选择文件。选好后这里显示列名与行数预览。</div>
    <div class="muted" style="margin-top:10px">
      <b>支持的列（表头顺序无关）</b>：系统、楼栋、楼层、位置、设备分类、厂家、型号、设备名称、IP地址、状态、备注
      <br>· 系统 / 楼栋 / 楼层 / 位置 / 分类 / 型号 不存在时自动创建
      <br>· 「设备名称」是唯一键：重复导入只更新，不新增
      <br>· 「系统」有值、「设备名称」为空的行 = 系统声明（建立空系统）
      <br>· 缺「楼栋」的行（如表格里的备用设备）会导入后单独列出
    </div>`, async () => { await importCsvDo(); }, { saveText: '开始导入' });
  const fi = $('#imp-file');
  if (fi) fi.addEventListener('change', async (e) => {
    const f = e.target.files && e.target.files[0];
    const box = $('#imp-preview');
    if (!f || !box) return;
    try {
      const t = await f.text();
      _impText = t;
      const lines = t.replace(/^\uFEFF/, '').split(/\r?\n/).filter((l) => l.trim());
      const cols = (lines[0] || '').split(',').map((s) => s.trim());
      const ti = cols.indexOf('设备名称');
      const nDev = lines.slice(1).filter((l) => ti >= 0 && ((l.split(',')[ti] || '').trim())).length;
      box.innerHTML =
        `<b>${esc(f.name)}</b>（${(f.size / 1024).toFixed(1)} KB）` +
        `<br>列：${cols.map(esc).join('、')}` +
        `<br>数据行 ${lines.length - 1} 行（设备行 ${nDev} 行）` +
        (ti < 0 ? '<br><span style="color:#d92d20">⚠ 缺少「设备名称」列，无法导入</span>' : '');
    } catch (err) { box.textContent = '读取失败：' + (err && err.message); }
  });
}

async function importCsvDo() {
  const box = $('#imp-preview');
  if (!_impText) { toast('请先选择 CSV 文件', 'error'); return; }
  if (box) box.innerHTML = '<span class="muted">导入中…</span>';
  /* 复用 api() 统一错误解析；opts.headers 覆盖默认 JSON 头 */
  const d = await api('/api/import.csv', {
    method: 'POST', headers: { 'Content-Type': 'text/csv' }, body: _impText,
  });
  const nol = d.no_location || [];
  $('#modal-body').innerHTML = `
    <div class="imp-result">
      <h3>✅ 导入完成</h3>
      <table class="imp-tbl"><tbody>
        <tr><td>新建资产</td><td>${d.assets_created}</td></tr>
        <tr><td>更新资产</td><td>${d.assets_updated}</td></tr>
        <tr><td>系统声明行</td><td>${d.systems_declared}</td></tr>
        <tr><td>跳过（无系统）</td><td>${d.skipped}</td></tr>
      </tbody></table>
      ${nol.length ? `<div style="color:#b54708;margin-top:10px">⚠ 无楼栋设备 ${nol.length} 台（已入库但未落位）：${nol.map(esc).join('、')}</div>` : ''}
      <p class="muted" style="margin-top:12px">关掉弹窗后请到「数据台账」查看。</p>
    </div>`;
  const save = $('#modal-save'); if (save) save.style.display = 'none';
  invalidateAssetsCache();
}

  const sq = $('#search-q'); if (sq) sq.addEventListener('keydown', (e) => { if (e.key === 'Enter') globalSearch(); });
  const mc = $('#modal-close'); if (mc) mc.addEventListener('click', cancelModal);
  const mcan = $('#modal-cancel'); if (mcan) mcan.addEventListener('click', cancelModal);
  const ms = $('#modal-save'); if (ms) ms.addEventListener('click', () => { if (_modalOnSave) _modalOnSave(); });
  /* 遮罩点击关闭：点模态内容框（.modal-box）以外的遮罩区即取消。
     用 e.target === 遮罩元素判断，避免点框内空白处误关。 */
  const md = $('#modal');
  if (md) md.addEventListener('click', (e) => { if (e.target === md) cancelModal(); });
  const bm = $('#btn-menu'); if (bm) bm.onclick = () => $('#app').classList.toggle('nav-open');
  const bd = $('#backdrop'); if (bd) bd.onclick = closeNav;
  const be = $('#btn-export'); if (be) be.addEventListener('click', () => { window.location = '/api/export.csv'; });
  const bi = $('#btn-import'); if (bi) bi.addEventListener('click', importCsvWizard);
  /* 全局快捷键：Esc 关闭模态、/ 聚焦搜索（搜索框 title 里一直这么承诺，但此前未实现）。
     Esc 走 cancelModal 而不是 closeModal：设备详情关闭后「回到机柜」的 onCancel 才能生效。 */
  document.addEventListener('keydown', (e) => {
    if (e.key === 'Escape') {
      const m = $('#modal');
      if (m && !m.classList.contains('hidden')) { e.preventDefault(); cancelModal(); }
      return;
    }
    /* 模态内 Tab 循环：把焦点锁在对话框内（可访问性） */
    if (trapModalFocus(e)) return;
    if (e.key !== '/' || e.ctrlKey || e.metaKey || e.altKey) return;
    const t = e.target, tag = (t && t.tagName || '').toLowerCase();
    if (tag === 'input' || tag === 'textarea' || tag === 'select' || (t && t.isContentEditable)) return;
    const m = $('#modal'); if (m && !m.classList.contains('hidden')) return;
    const sq = $('#search-q');
    if (sq) { e.preventDefault(); sq.focus(); sq.select(); }
  });
  /* 渲染入口的 apiGet 若抛错（断网/500），不再 unhandled rejection 静默卡在「加载中」 */
  window.addEventListener('unhandledrejection', (e) => {
    e.preventDefault();
    const msg = (e.reason && (e.reason.message || e.reason.error)) || '';
    toast('请求失败' + (String(msg).length ? '：' + String(msg).slice(0, 40) : '，请稍后重试'));
  });
  go('sysdiagram');
  /* 版本号：显示当前 app.js 构建号。线上/源码不一致时用户一眼看得出是缓存旧版，
     不用再猜「改了怎么没生效」（此前多次因此反复部署）。Makefile 编译时把占位符替换成短哈希。 */
  const bv = $('#build-v');
  if (bv && !bv.textContent && BUILD_ID && BUILD_ID !== '9bce4602') bv.textContent = ' · v' + BUILD_ID;
}
if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', boot);
else boot();
