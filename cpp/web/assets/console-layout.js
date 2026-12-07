(() => {
  const shell = document.querySelector('.app-shell');
  const workspace = document.querySelector('.workspace');
  const topbar = document.querySelector('.topbar');
  const visualStage = document.querySelector('.visual-stage');
  const camerasEl = document.getElementById('cameras');
  const statusStrip = document.getElementById('operator-status-strip');
  const canPanel = document.getElementById('can-feedback-panel');
  const sidebar = workspace ? workspace.querySelector('.sidebar') : null;
  const statusLine = document.getElementById('status');
  const estopBanner = document.getElementById('estop-status');
  const recoveryBanner = document.getElementById('control-recovery-status');
  if (!shell || !workspace || !topbar || !visualStage || !camerasEl || !statusStrip || !canPanel || !sidebar) {
    return;
  }

  const STORAGE_KEY = 'mine_teleop_cockpit_layout';
  const params = new URLSearchParams(window.location.search);
  let initialLayout = params.get('layout') || '';
  if (!['a', 'b1', 'b2'].includes(initialLayout)) {
    try {
      const saved = window.localStorage.getItem(STORAGE_KEY);
      if (saved === 'a' || saved === 'b1' || saved === 'b2') initialLayout = saved;
    } catch (_) {}
  }
  if (!['a', 'b1', 'b2'].includes(initialLayout)) initialLayout = 'a';

  const state = {
    layout: initialLayout,
    pinnedCameraId: null,
    autoReverseCameraId: null
  };

  shell.dataset.cockpitLayout = state.layout;
  shell.dataset.wideRight = 'false';

  // Dynamic stylesheet for exact integer pixel camera coordinates (zero inline style attributes)
  let dynStyleEl = document.getElementById('dynamic-optical-vars');
  if (!dynStyleEl) {
    dynStyleEl = document.createElement('style');
    dynStyleEl.id = 'dynamic-optical-vars';
    document.head.appendChild(dynStyleEl);
  }

  // 1. Topbar User-Selectable Layout Switcher ([主副聚焦] [等比矩阵] [环视视墙])
  const switcher = document.createElement('div');
  switcher.className = 'layout-switcher';
  switcher.setAttribute('role', 'group');
  switcher.setAttribute('aria-label', '视图布局选择');
  switcher.innerHTML =
    '<span class="layout-switch-label">视图布局</span>' +
    '<button class="layout-btn" type="button" data-set-layout="a" aria-pressed="true">' +
      '<svg width="14" height="14" viewBox="0 0 14 14" fill="none" aria-hidden="true">' +
        '<rect x="1" y="1.5" width="7.2" height="11" stroke="currentColor" stroke-width="1.4"/>' +
        '<rect x="9.8" y="1.5" width="3.2" height="4.8" stroke="currentColor" stroke-width="1.4"/>' +
        '<rect x="9.8" y="7.7" width="3.2" height="4.8" stroke="currentColor" stroke-width="1.4"/>' +
      '</svg><span>主副聚焦</span>' +
    '</button>' +
    '<button class="layout-btn" type="button" data-set-layout="b1" aria-pressed="false">' +
      '<svg width="14" height="14" viewBox="0 0 14 14" fill="none" aria-hidden="true">' +
        '<rect x="1" y="1.5" width="5.2" height="4.8" stroke="currentColor" stroke-width="1.4"/>' +
        '<rect x="7.8" y="1.5" width="5.2" height="4.8" stroke="currentColor" stroke-width="1.4"/>' +
        '<rect x="1" y="7.7" width="5.2" height="4.8" stroke="currentColor" stroke-width="1.4"/>' +
        '<rect x="7.8" y="7.7" width="5.2" height="4.8" stroke="currentColor" stroke-width="1.4"/>' +
      '</svg><span>等比矩阵</span>' +
    '</button>' +
    '<button class="layout-btn" type="button" data-set-layout="b2" aria-pressed="false">' +
      '<svg width="14" height="14" viewBox="0 0 14 14" fill="none" aria-hidden="true">' +
        '<rect x="1" y="1.5" width="12" height="5.4" stroke="currentColor" stroke-width="1.4"/>' +
        '<line x1="5" y1="1.5" x2="5" y2="6.9" stroke="currentColor" stroke-width="1.4"/>' +
        '<line x1="9" y1="1.5" x2="9" y2="6.9" stroke="currentColor" stroke-width="1.4"/>' +
        '<rect x="1" y="8.4" width="12" height="4.1" stroke="currentColor" stroke-width="1.4"/>' +
      '</svg><span>环视视墙</span>' +
    '</button>';
  const brandEl = topbar.querySelector('.brand');
  if (brandEl && brandEl.nextSibling) topbar.insertBefore(switcher, brandEl.nextSibling);
  else topbar.appendChild(switcher);

  // 2. Full-Width Safety & Recovery Alert Banner Stack right below Topbar
  const bannerStack = document.createElement('div');
  bannerStack.className = 'alert-banner-stack';
  if (estopBanner) bannerStack.appendChild(estopBanner);
  if (recoveryBanner) bannerStack.appendChild(recoveryBanner);
  topbar.after(bannerStack);

  // 3. Reorganize Main Cockpit Workspace (preserving 100% of existing nodes, IDs, and event listeners)
  workspace.classList.add('cockpit-main');
  workspace.id = 'cockpit-main';

  const cockpitSide = document.createElement('div');
  cockpitSide.className = 'cockpit-side';
  cockpitSide.id = 'cockpit-side';

  // Wrap #operator-status-strip with Driving Telemetry Card Header
  const driveWrap = document.createElement('section');
  driveWrap.className = 'drive-card-wrap';
  driveWrap.setAttribute('aria-label', '行车遥测与控车指令');
  const driveHead = document.createElement('div');
  driveHead.className = 'cockpit-card-head';
  driveHead.innerHTML = '<h2>行车遥测 · 控车指令</h2><span class="cockpit-card-tag" id="cockpit-link-tag">等待连接</span>';
  driveWrap.append(driveHead, statusStrip);

  // 3D Haul Truck Scene Panel (exact DOM contract expected by scene.mjs)
  const scenePanel = document.createElement('section');
  scenePanel.className = 'scene-panel';
  scenePanel.setAttribute('aria-label', '自车三维场景');
  scenePanel.innerHTML =
    '<div class="scene-heading">' +
      '<h2>3D 场景</h2>' +
      '<div class="scene-heading-right">' +
        '<span class="scene-view-status">等待模型</span>' +
        '<button class="scene-resume" type="button" disabled>恢复自动</button>' +
      '</div>' +
    '</div>' +
    '<div class="scene-canvas"></div>' +
    '<div class="scene-status" role="status">正在初始化 3D…</div>';
  scenePanel.querySelector('.scene-resume').addEventListener('click', (e) => e.currentTarget.blur());

  // Streamline #keyboard-panel into compact horizontal single-page layout (zero duplicate prose)
  const kbPanel = document.getElementById('keyboard-panel');
  if (kbPanel) {
    const kbHead = kbPanel.querySelector('.section-heading');
    const keyHelp = kbPanel.querySelector('.key-help');
    const readiness = document.getElementById('input-readiness');
    if (kbHead && keyHelp) {
      keyHelp.title = keyHelp.textContent.trim();
      keyHelp.textContent = 'D/R锁存 · 松键归零 · E急停';
      if (readiness && readiness.parentElement === kbHead) kbHead.insertBefore(keyHelp, readiness);
      else kbHead.appendChild(keyHelp);
    }
    const kbGrid = kbPanel.querySelector('.keyboard-grid');
    const brakeKeys = kbPanel.querySelector('.brake-keys');
    const lastInput = document.getElementById('last-keyboard-event');
    if (kbGrid && brakeKeys && lastInput) {
      const compactRow = document.createElement('div');
      compactRow.className = 'keyboard-compact-row';
      const rightStack = document.createElement('div');
      rightStack.className = 'keyboard-right-stack';
      kbGrid.before(compactRow);
      rightStack.append(brakeKeys, lastInput);
      compactRow.append(kbGrid, rightStack);
    }
  }

  // Streamline #vcu-panel: inline handshake actions + auto-collapse redundant unsupported-adapter copy
  const vcuPanel = document.getElementById('vcu-panel');
  for (const [id, label] of [['vcu-connect', '开始握手'], ['vcu-disconnect', '断开握手']]) {
    const button = document.getElementById(id);
    if (button) {
      button.title = button.textContent;
      button.textContent = label;
    }
  }
  if (vcuPanel) {
    const vcuHead = vcuPanel.querySelector('.section-heading');
    const vcuStatusEl = document.getElementById('vcu-status');
    const sideActions = vcuPanel.querySelector('.side-actions');
    if (vcuHead && vcuStatusEl && sideActions) {
      const headRight = document.createElement('div');
      headRight.className = 'vcu-head-right';
      headRight.append(vcuStatusEl, sideActions);
      vcuHead.appendChild(headRight);
    }
    const limitLabel = vcuPanel.querySelector('.limit-inline > span');
    if (limitLabel) limitLabel.textContent = '限幅';
  }

  // Extract .can-summary into compact 4x2 Vehicle State card (deduplicating Speed, Gear, and VCU status)
  const canSummary = canPanel.querySelector('.can-summary');
  if (canSummary) {
    const vehicleState = document.createElement('section');
    vehicleState.className = 'side-section vehicle-state';
    vehicleState.innerHTML = '<div class="section-heading"><h2>车辆门限</h2><span class="status-chip">CAN 互锁</span></div>';
    vehicleState.appendChild(canSummary);
    if (vcuPanel && vcuPanel.parentElement === sidebar) vcuPanel.after(vehicleState);
    else sidebar.appendChild(vehicleState);
  }

  // Deduplicate #monitor-panel: hide 8 redundant metrics already shown in topbar/telemetry/footer, keep 4 unique signals
  const monitorPanel = document.getElementById('monitor-panel');
  if (monitorPanel) {
    const monH2 = monitorPanel.querySelector('.section-heading h2');
    if (monH2) monH2.textContent = '链路诊断';
    for (const dupId of [
      'metric-vehicle', 'metric-session', 'metric-video', 'metric-rtt',
      'metric-cloud-ack', 'metric-vehicle-result', 'metric-network', 'metric-turn'
    ]) {
      const el = document.getElementById(dupId);
      const box = el ? el.closest('.metric') : null;
      if (box) box.dataset.dupMetric = 'true';
    }
    const labelMap = {
      'metric-authority': '控制权',
      'metric-vehicle-accepted': '车端接受',
      'metric-transient-hold': '链路保持',
      'metric-time': '时间同步'
    };
    for (const [id, shortLabel] of Object.entries(labelMap)) {
      const el = document.getElementById(id);
      const span = el && el.parentElement ? el.parentElement.querySelector('span') : null;
      if (span) span.textContent = shortLabel;
    }
  }

  cockpitSide.append(driveWrap, scenePanel, sidebar);
  workspace.append(cockpitSide, canPanel);

  // Ensure 8-wheel & 4-steering-axle CAN cards exist immediately (idempotent with console_page.html ensureCanFeedbackCards)
  if (typeof window.ensureCanFeedbackCards === 'function') {
    try { window.ensureCanFeedbackCards(); } catch (_) {}
  }
  const wheelGrid = document.getElementById('wheel-feedback-grid');
  const steeringGridInit = document.getElementById('steering-feedback-grid');
  if (wheelGrid && !wheelGrid.childElementCount) {
    for (let index = 0; index < 8; index++) {
      const card = document.createElement('article');
      card.className = 'wheel-feedback';
      const title = document.createElement('div');
      title.className = 'feedback-title';
      const name = document.createElement('strong');
      name.textContent = '轮端 ' + (index + 1);
      const mode = document.createElement('span');
      mode.id = 'can-wheel-mode-' + index;
      mode.textContent = 'M— / B—';
      title.append(name, mode);
      const values = document.createElement('div');
      values.className = 'feedback-values';
      for (const [label, key] of [['扭矩', 'torque'], ['转速', 'speed'], ['制动压力', 'brake']]) {
        const item = document.createElement('div');
        item.className = 'feedback-value';
        const caption = document.createElement('span');
        caption.textContent = label;
        const value = document.createElement('strong');
        value.id = 'can-wheel-' + key + '-' + index;
        value.textContent = '—';
        item.append(caption, value);
        values.appendChild(item);
      }
      card.append(title, values);
      wheelGrid.appendChild(card);
    }
  }
  if (steeringGridInit && !steeringGridInit.childElementCount) {
    for (let index = 0; index < 4; index++) {
      const card = document.createElement('article');
      card.className = 'steering-feedback';
      const title = document.createElement('div');
      title.className = 'feedback-title';
      const name = document.createElement('strong');
      name.textContent = '转向轴 ' + (index + 1);
      title.appendChild(name);
      const values = document.createElement('div');
      values.className = 'feedback-values';
      for (const [label, key] of [['转角', 'angle'], ['模式', 'mode']]) {
        const item = document.createElement('div');
        item.className = 'feedback-value';
        const caption = document.createElement('span');
        caption.textContent = label;
        const value = document.createElement('strong');
        value.id = 'can-steering-' + key + '-' + index;
        value.textContent = '—';
        item.append(caption, value);
        values.appendChild(item);
      }
      card.append(title, values);
      steeringGridInit.appendChild(card);
    }
  }
  const canHeading = canPanel.querySelector('.can-feedback-heading');
  const steeringGrid = document.getElementById('steering-feedback-grid');
  const canStatusChip = document.getElementById('can-feedback-status');
  if (canHeading && steeringGrid && canStatusChip) {
    canHeading.insertBefore(steeringGrid, canStatusChip);
  }
  canPanel.hidden = false;

  // Place #status live connection & blocking prompt bar at bottom of .app-shell
  if (statusLine) {
    workspace.after(statusLine);
  }

  // Sync compact RTT into Driving Telemetry header tag (avoiding duplication of #webrtc badge text)
  const webrtcEl = document.getElementById('webrtc');
  const rttMetricEl = document.getElementById('metric-rtt');
  const linkTagEl = document.getElementById('cockpit-link-tag');
  function syncLinkTag() {
    if (!linkTagEl) return;
    const rttTxt = rttMetricEl ? rttMetricEl.textContent.trim() : '';
    const stateTxt = webrtcEl ? webrtcEl.textContent.trim() : '';
    linkTagEl.textContent = (rttTxt && rttTxt !== '未知') ? ('RTT ' + rttTxt) : (stateTxt || '等待连接');
  }
  if (webrtcEl) new MutationObserver(syncLinkTag).observe(webrtcEl, { childList: true, characterData: true, subtree: true });
  if (rttMetricEl) new MutationObserver(syncLinkTag).observe(rttMetricEl, { childList: true, characterData: true, subtree: true });
  syncLinkTag();

  // Sync VCU unsupported-state collapsing & hover tooltips for single-line truncated fields
  const vcuStatusNode = document.getElementById('vcu-status');
  const vcuGateNode = document.getElementById('vcu-gate');
  const limitsSummaryNode = document.getElementById('control-limits-summary');
  const alertsNode = document.getElementById('alerts');
  const canAgeNode = document.getElementById('can-age');
  function syncSidebarCompactState() {
    if (vcuPanel) {
      const sTxt = vcuStatusNode ? vcuStatusNode.textContent.trim() : '';
      const gTxt = vcuGateNode ? vcuGateNode.textContent.trim() : '';
      const isCrit = vcuGateNode ? vcuGateNode.classList.contains('critical') : false;
      const isStatusOk = vcuStatusNode ? vcuStatusNode.classList.contains('ok') : false;
      const isGateOk = vcuGateNode ? vcuGateNode.classList.contains('ok') : false;
      const nextUnsup = sTxt.includes('不支持') ? 'true' : 'false';
      const nextRedund = (!isCrit && (gTxt.includes('不需要 VCU') || (isStatusOk && isGateOk))) ? 'true' : 'false';
      if (vcuPanel.dataset.vcuUnsupported !== nextUnsup) vcuPanel.dataset.vcuUnsupported = nextUnsup;
      if (vcuPanel.dataset.gateRedundant !== nextRedund) vcuPanel.dataset.gateRedundant = nextRedund;
    }
    for (const el of [vcuGateNode, limitsSummaryNode, alertsNode, canAgeNode, statusLine]) {
      if (el) {
        const nextTitle = el.textContent.trim();
        if (el.title !== nextTitle) el.title = nextTitle;
      }
    }
  }
  for (const el of [vcuStatusNode, vcuGateNode, limitsSummaryNode, alertsNode, canAgeNode, statusLine]) {
    if (el) {
      new MutationObserver(syncSidebarCompactState).observe(el, {
        childList: true,
        characterData: true,
        subtree: true,
        attributes: true,
        attributeFilter: ['class']
      });
    }
  }
  syncSidebarCompactState();

  // Sync live per-camera FPS & latency from #stream-metrics onto each camera tile header badge
  const streamStatsByCam = new Map();
  const streamMetricsBody = document.getElementById('stream-metrics');
  function syncStreamStatsFromTable() {
    streamStatsByCam.clear();
    if (streamMetricsBody) {
      for (const row of streamMetricsBody.querySelectorAll('tr')) {
        const cells = row.querySelectorAll('td');
        if (cells.length >= 5) {
          const camId = cells[0].textContent.trim();
          const fps = cells[1].textContent.trim();
          const lat = cells[4].textContent.trim();
          const parts = [];
          if (fps && fps !== '—' && fps !== '-') parts.push(/fps/i.test(fps) ? fps : (fps + 'fps'));
          if (lat && lat !== '—' && lat !== '-' && lat !== '未知') parts.push(lat);
          if (camId && parts.length) streamStatsByCam.set(camId, parts.join(' · '));
        }
      }
    }
    for (const tile of camerasEl.querySelectorAll(':scope > .camera')) {
      updateCameraMetaTag(tile);
    }
  }
  if (streamMetricsBody) {
    new MutationObserver(syncStreamStatsFromTable).observe(streamMetricsBody, { childList: true, characterData: true, subtree: true });
  }

  // ---------------- Per-Camera Dynamic Native-Resolution Integer Pixel Solver ----------------
  const HEADER_H = 24;
  const BORDER = 2;
  const CARD_EXTRA_H = HEADER_H + BORDER; // 26px total card overhead above pure video rect
  const GAP = 2;

  function detectTileAspect(tile, fallback) {
    const fw = Number(tile.dataset.frameWidth);
    const fh = Number(tile.dataset.frameHeight);
    if (fw > 0 && fh > 0) return fw / fh;
    const vid = tile.querySelector('video');
    if (vid && vid.videoWidth > 0 && vid.videoHeight > 0) {
      return vid.videoWidth / vid.videoHeight;
    }
    const id = String(tile.dataset.cameraId || '');
    if (id.startsWith('isx031')) return 1920 / 1536;
    if (id.startsWith('ccg2') || id.startsWith('drive_') || id.startsWith('fish_')) return 16 / 9;
    return fallback || (1920 / 1536);
  }

  function detectTileAspects(tiles) {
    let known = 0;
    for (const tile of tiles) {
      const fw = Number(tile.dataset.frameWidth);
      const fh = Number(tile.dataset.frameHeight);
      if (fw > 0 && fh > 0) { known = fw / fh; break; }
      const vid = tile.querySelector('video');
      if (vid && vid.videoWidth > 0 && vid.videoHeight > 0) {
        known = vid.videoWidth / vid.videoHeight;
        break;
      }
    }
    return tiles.map((t) => detectTileAspect(t, known));
  }

  function normalizeAspects(count, aspectOrArray) {
    if (Array.isArray(aspectOrArray) && aspectOrArray.length > 0) {
      const out = [];
      for (let i = 0; i < count; i++) {
        const v = Number(aspectOrArray[i]);
        out.push(Number.isFinite(v) && v > 0.2 && v < 6 ? v : Number(aspectOrArray[0]) || 1.25);
      }
      return out;
    }
    const r = (Number.isFinite(Number(aspectOrArray)) && Number(aspectOrArray) > 0.2) ? Number(aspectOrArray) : 1.25;
    return Array.from({ length: count }, () => r);
  }

  // Row-aligned matrix supporting both uniform and mixed per-camera aspect ratios
  function solveRowMatrix(maxW, maxH, cols, rows, count, aspects, withInfill) {
    const totalSlots = count + (withInfill && count < cols * rows ? 1 : 0);
    const actualRows = Math.max(rows, Math.ceil(totalSlots / cols));
    let maxVhByW = Infinity;
    for (let r = 0; r < actualRows; r++) {
      const i0 = r * cols;
      const i1 = Math.min(totalSlots, i0 + cols);
      const m = i1 - i0;
      if (m <= 0) continue;
      let sumR = 0;
      for (let i = i0; i < i1; i++) {
        sumR += i < count ? aspects[i] : aspects[count - 1];
      }
      const availVW = maxW - m * BORDER - (m - 1) * GAP;
      maxVhByW = Math.min(maxVhByW, availVW / sumR);
    }
    const maxVhByH = ((maxH - (actualRows - 1) * GAP) / actualRows) - CARD_EXTRA_H;
    const vhStart = Math.floor(Math.min(maxVhByW, maxVhByH));
    if (!Number.isFinite(vhStart) || vhStart < 44) return null;

    let vh = vhStart;
    let ch = 0;
    let rowBoxes = [];
    let stageW = 0;
    let stageH = 0;
    let fitted = false;
    for (let candVh = vhStart; candVh >= Math.max(44, vhStart - 3); candVh--) {
      const candCh = candVh + CARD_EXTRA_H;
      const candRows = [];
      let candW = 0;
      for (let r = 0; r < actualRows; r++) {
        const i0 = r * cols;
        const i1 = Math.min(totalSlots, i0 + cols);
        const widths = [];
        let rw = 0;
        for (let i = i0; i < i1; i++) {
          const ratio = i < count ? aspects[i] : aspects[count - 1];
          const vw = Math.max(44, Math.round(ratio * candVh));
          const cw = vw + BORDER;
          widths.push({ idx: i, cw, vw });
          rw += cw;
        }
        if (widths.length > 1) rw += (widths.length - 1) * GAP;
        candW = Math.max(candW, rw);
        candRows.push({ r, rw, widths });
      }
      const candH = actualRows * candCh + (actualRows - 1) * GAP;
      if (candW <= maxW && candH <= maxH) {
        vh = candVh;
        ch = candCh;
        rowBoxes = candRows;
        stageW = candW;
        stageH = candH;
        fitted = true;
        break;
      }
    }
    if (!fitted) return null;

    const rects = [];
    let infillRect = null;
    let area = 0;
    for (const row of rowBoxes) {
      let x = Math.floor((stageW - row.rw) / 2);
      const y = row.r * (ch + GAP);
      for (const item of row.widths) {
        const box = { x, y, w: item.cw, h: ch };
        if (item.idx < count) {
          rects.push(box);
          area += item.vw * vh;
        } else {
          infillRect = box;
        }
        x += item.cw + GAP;
      }
    }
    return { stageW, stageH, area, rects, infillRect };
  }

  // Flush-edge multi-row solver where each row chooses its own exact native height to share a common stage width
  function solveFlushRows(maxW, maxH, rowCounts, aspects) {
    let best = null;
    for (let tw = 240; tw <= maxW; tw += 2) {
      let offset = 0;
      let totalH = 0;
      let actualStageW = 0;
      const rowsOut = [];
      let valid = true;
      for (let r = 0; r < rowCounts.length; r++) {
        const m = rowCounts[r];
        let sumR = 0;
        for (let k = 0; k < m; k++) sumR += aspects[offset + k];
        const availVW = tw - m * BORDER - (m - 1) * GAP;
        const vh = Math.round(availVW / sumR);
        if (vh < 44) { valid = false; break; }
        const ch = vh + CARD_EXTRA_H;
        const items = [];
        let rw = 0;
        for (let k = 0; k < m; k++) {
          const vw = Math.round(aspects[offset + k] * vh);
          const cw = vw + BORDER;
          items.push({ cw, ch, vw, vh });
          rw += cw;
        }
        if (m > 1) rw += (m - 1) * GAP;
        actualStageW = Math.max(actualStageW, rw);
        rowsOut.push({ ch, rw, items });
        totalH += ch;
        offset += m;
      }
      if (!valid) continue;
      if (rowCounts.length > 1) totalH += (rowCounts.length - 1) * GAP;
      if (actualStageW <= maxW && totalH <= maxH) {
        const rects = [];
        let area = 0;
        let y = 0;
        for (const row of rowsOut) {
          let x = Math.floor((actualStageW - row.rw) / 2);
          for (const it of row.items) {
            rects.push({ x, y, w: it.cw, h: it.ch });
            area += it.vw * it.vh;
            x += it.cw + GAP;
          }
          y += row.ch + GAP;
        }
        best = { stageW: actualStageW, stageH: totalH, area, rects, infillRect: null };
      } else if (totalH > maxH && actualStageW > maxW) break;
    }
    return best;
  }

  function pickBest(candidates) {
    let best = null;
    for (const c of candidates) {
      if (c && (!best || c.area > best.area)) best = c;
    }
    return best;
  }

  // Left full-height Primary (aspects[0]) + Right multi-row Aux groups (aspects[1..])
  function solvePrimaryWithRightRows(maxW, maxH, rowCounts, aspects) {
    let best = null;
    for (let rw = 100; rw <= maxW; rw += 2) {
      let offset = 1;
      const rowData = [];
      let valid = true;
      let totalRightH = 0;
      for (let r = 0; r < rowCounts.length; r++) {
        const m = rowCounts[r];
        let sumR = 0;
        for (let k = 0; k < m; k++) sumR += aspects[offset + k];
        const availVW = rw - m * BORDER - (m - 1) * GAP;
        const vh = Math.round(availVW / sumR);
        if (vh < 44) { valid = false; break; }
        const ch = vh + CARD_EXTRA_H;
        const items = [];
        let actualRW = 0;
        for (let k = 0; k < m; k++) {
          const vw = Math.round(aspects[offset + k] * vh);
          const cw = vw + BORDER;
          items.push({ cw, ch, vw, vh });
          actualRW += cw;
        }
        if (m > 1) actualRW += (m - 1) * GAP;
        rowData.push({ ch, actualRW, items });
        totalRightH += ch;
        offset += m;
      }
      if (!valid) continue;
      totalRightH += (rowCounts.length - 1) * GAP;
      const vhPri = totalRightH - CARD_EXTRA_H;
      if (vhPri < 44) continue;
      const vwPri = Math.round(aspects[0] * vhPri);
      const cwPri = vwPri + BORDER;
      const maxActualRW = Math.max(...rowData.map((d) => d.actualRW));
      const stageW = cwPri + GAP + maxActualRW;
      const stageH = totalRightH;
      if (stageW <= maxW && stageH <= maxH) {
        const rects = [{ x: 0, y: 0, w: cwPri, h: totalRightH }];
        let area = vwPri * vhPri;
        let y = 0;
        for (const rd of rowData) {
          let x = cwPri + GAP + Math.floor((maxActualRW - rd.actualRW) / 2);
          for (const it of rd.items) {
            rects.push({ x, y, w: it.cw, h: it.ch });
            area += it.vw * it.vh;
            x += it.cw + GAP;
          }
          y += rd.ch + GAP;
        }
        best = { stageW, stageH, area, rects, infillRect: null };
      } else if (stageH > maxH && stageW > maxW) break;
    }
    return best;
  }

  // Top [Left Primary (aspects[0]) + Right Stacked Aux (aspects[1..topAuxCount])] + Bottom [Aux Row]
  function solvePrimaryTopWithBottomRow(maxW, maxH, rightStackCount, aspects) {
    let best = null;
    const botCount = aspects.length - 1 - rightStackCount;
    for (let cwR = 90; cwR <= maxW; cwR += 2) {
      let topH = 0;
      const rightBoxes = [];
      let ok = true;
      for (let i = 0; i < rightStackCount; i++) {
        const vw = cwR - BORDER;
        const vh = Math.round(vw / aspects[1 + i]);
        if (vh < 44) { ok = false; break; }
        const ch = vh + CARD_EXTRA_H;
        rightBoxes.push({ cw: cwR, ch, vw, vh });
        topH += ch;
      }
      if (!ok) continue;
      if (rightStackCount > 1) topH += (rightStackCount - 1) * GAP;
      const vhPri = topH - CARD_EXTRA_H;
      const vwPri = Math.round(aspects[0] * vhPri);
      const cwPri = vwPri + BORDER;
      const topW = rightStackCount > 0 ? (cwPri + GAP + cwR) : cwPri;

      let sumBotR = 0;
      for (let j = 0; j < botCount; j++) sumBotR += aspects[1 + rightStackCount + j];
      const availBotVW = topW - botCount * BORDER - (botCount - 1) * GAP;
      const vhBot = Math.round(availBotVW / sumBotR);
      if (vhBot < 44) continue;
      const chBot = vhBot + CARD_EXTRA_H;
      const botItems = [];
      let botW = 0;
      for (let j = 0; j < botCount; j++) {
        const vwB = Math.round(aspects[1 + rightStackCount + j] * vhBot);
        const cwB = vwB + BORDER;
        botItems.push({ cw: cwB, ch: chBot, vw: vwB, vh: vhBot });
        botW += cwB;
      }
      if (botCount > 1) botW += (botCount - 1) * GAP;

      const stageW = Math.max(topW, botW);
      const stageH = topH + GAP + chBot;
      if (stageW <= maxW && stageH <= maxH) {
        const xTop0 = Math.floor((stageW - topW) / 2);
        const rects = [{ x: xTop0, y: 0, w: cwPri, h: topH }];
        let area = vwPri * vhPri;
        let ry = 0;
        for (const rb of rightBoxes) {
          rects.push({ x: xTop0 + cwPri + GAP, y: ry, w: rb.cw, h: rb.ch });
          area += rb.vw * rb.vh;
          ry += rb.ch + GAP;
        }
        let bx = Math.floor((stageW - botW) / 2);
        for (const bi of botItems) {
          rects.push({ x: bx, y: topH + GAP, w: bi.cw, h: bi.ch });
          area += bi.vw * bi.vh;
          bx += bi.cw + GAP;
        }
        best = { stageW, stageH, area, rects, infillRect: null };
      } else if (stageH > maxH && stageW > maxW) break;
    }
    return best;
  }

  function solveExactLayout(layout, count, maxW, maxH, aspectOrArray) {
    if (count <= 0) return null;
    const aspects = normalizeAspects(count, aspectOrArray);
    if (count === 1) return solveRowMatrix(maxW, maxH, 1, 1, 1, aspects, false);

    if (layout === 'b1') {
      if (count === 2) return pickBest([solveRowMatrix(maxW, maxH, 2, 1, 2, aspects, false), solveFlushRows(maxW, maxH, [1, 1], aspects)]);
      if (count === 3) return pickBest([solveRowMatrix(maxW, maxH, 3, 1, 3, aspects, false), solveFlushRows(maxW, maxH, [1, 2], aspects)]);
      if (count === 4) return pickBest([solveFlushRows(maxW, maxH, [2, 2], aspects), solveRowMatrix(maxW, maxH, 2, 2, 4, aspects, false), solveRowMatrix(maxW, maxH, 4, 1, 4, aspects, false)]);
      if (count === 5) return pickBest([solveFlushRows(maxW, maxH, [2, 3], aspects), solveRowMatrix(maxW, maxH, 3, 2, 5, aspects, true), solveRowMatrix(maxW, maxH, 5, 1, 5, aspects, false)]);
      if (count === 6) return pickBest([
        solveRowMatrix(maxW, maxH, 3, 2, 6, aspects, false),
        solveFlushRows(maxW, maxH, [2, 4], aspects),
        solveFlushRows(maxW, maxH, [3, 3], aspects),
        solveRowMatrix(maxW, maxH, 2, 3, 6, aspects, false)
      ]);
      const cols = Math.ceil(Math.sqrt(count * 1.4));
      const rows = Math.ceil(count / cols);
      return solveRowMatrix(maxW, maxH, cols, rows, count, aspects, false);
    }

    if (layout === 'a') {
      if (count === 2) {
        let best2 = null;
        for (let vhA = 50; vhA <= 650; vhA++) {
          const vwA = Math.round(aspects[1] * vhA);
          const cwA = vwA + BORDER;
          const chA = vhA + CARD_EXTRA_H;
          const vhPri = Math.round(vhA * 1.32);
          const vwPri = Math.round(aspects[0] * vhPri);
          const cwPri = vwPri + BORDER;
          const chPri = vhPri + CARD_EXTRA_H;
          const stageW = cwPri + GAP + cwA;
          const stageH = chPri;
          if (stageW <= maxW && stageH <= maxH) {
            best2 = {
              stageW, stageH,
              area: vwPri * vhPri + vwA * vhA,
              infillRect: null,
              rects: [
                { x: 0, y: 0, w: cwPri, h: chPri },
                { x: cwPri + GAP, y: Math.floor((chPri - chA) / 2), w: cwA, h: chA }
              ]
            };
          } else if (stageH > maxH && stageW > maxW) break;
        }
        return pickBest([best2, solveRowMatrix(maxW, maxH, 2, 1, 2, aspects, false), solveRowMatrix(maxW, maxH, 1, 2, 2, aspects, false)]);
      }

      if (count === 3) {
        return pickBest([
          solvePrimaryWithRightRows(maxW, maxH, [1, 1], aspects),
          solvePrimaryTopWithBottomRow(maxW, maxH, 0, aspects),
          solveRowMatrix(maxW, maxH, 3, 1, 3, aspects, false)
        ]);
      }

      if (count === 4) {
        return pickBest([
          solvePrimaryWithRightRows(maxW, maxH, [1, 1, 1], aspects),
          solvePrimaryTopWithBottomRow(maxW, maxH, 0, aspects)
        ]);
      }

      if (count === 5) {
        return pickBest([
          solvePrimaryWithRightRows(maxW, maxH, [2, 2], aspects),
          solvePrimaryTopWithBottomRow(maxW, maxH, 2, aspects)
        ]);
      }

      if (count === 6) {
        return pickBest([
          solvePrimaryWithRightRows(maxW, maxH, [2, 3], aspects),
          solvePrimaryTopWithBottomRow(maxW, maxH, 2, aspects)
        ]);
      }

      const auxCount = count - 1;
      const row1 = Math.floor(auxCount / 2);
      const row2 = auxCount - row1;
      return pickBest([
        solvePrimaryWithRightRows(maxW, maxH, [row1, row2], aspects),
        solveRowMatrix(maxW, maxH, Math.ceil(count / 2), 2, count, aspects, false)
      ]);
    }

    if (layout === 'b2') {
      let bestDual = null;
      if (count >= 4) {
        const auxCount = count - 2;
        const auxCols = Math.ceil(auxCount / 2);
        for (let vhA = 44; vhA <= 450; vhA++) {
          const chA = vhA + CARD_EXTRA_H;
          const chMain = 2 * chA + GAP;
          const vhMain = chMain - CARD_EXTRA_H;
          const vwMain0 = Math.round(aspects[0] * vhMain);
          const cwMain0 = vwMain0 + BORDER;
          const vwMain1 = Math.round(aspects[1] * vhMain);
          const cwMain1 = vwMain1 + BORDER;

          const auxRowRects = [[], []];
          let auxArea = 0;
          for (let i = 0; i < auxCount; i++) {
            const r = Math.floor(i / auxCols);
            const vwA = Math.round(aspects[2 + i] * vhA);
            auxRowRects[r].push({ cw: vwA + BORDER, vw: vwA });
            auxArea += vwA * vhA;
          }
          let infillW = 0;
          if (auxCount < auxCols * 2) {
            const vwInf = Math.round(aspects[count - 1] * vhA);
            infillW = vwInf + BORDER;
          }
          const rw0 = auxRowRects[0].reduce((s, x) => s + x.cw, 0) + Math.max(0, auxRowRects[0].length - 1) * GAP;
          const r1Count = auxRowRects[1].length + (infillW > 0 ? 1 : 0);
          const rw1 = auxRowRects[1].reduce((s, x) => s + x.cw, 0) + infillW + Math.max(0, r1Count - 1) * GAP;
          const auxBlockW = Math.max(rw0, rw1);
          const stageW = cwMain0 + GAP + cwMain1 + GAP + auxBlockW;
          const stageH = chMain;

          if (stageW <= maxW && stageH <= maxH) {
            const rects = [
              { x: 0, y: 0, w: cwMain0, h: chMain },
              { x: cwMain0 + GAP, y: 0, w: cwMain1, h: chMain }
            ];
            const xAux0 = cwMain0 + GAP + cwMain1 + GAP;
            for (let r = 0; r < 2; r++) {
              let x = xAux0;
              const y = r * (chA + GAP);
              for (const it of auxRowRects[r]) {
                rects.push({ x, y, w: it.cw, h: chA });
                x += it.cw + GAP;
              }
            }
            const infillRect = infillW > 0
              ? { x: xAux0 + rw1 - infillW, y: chA + GAP, w: infillW, h: chA }
              : null;
            bestDual = {
              stageW, stageH,
              area: vwMain0 * vhMain + vwMain1 * vhMain + auxArea,
              rects,
              infillRect
            };
          } else if (stageH > maxH && stageW > maxW) break;
        }
      }
      const bestHorizon = solveRowMatrix(maxW, maxH, count, 1, count, aspects, false);
      return pickBest([bestDual, bestHorizon]);
    }

    return null;
  }

  function enhanceCameraTile(tile) {
    const labelEl = tile.querySelector(':scope > .label');
    if (!labelEl) return;
    const id = String(tile.dataset.cameraId || tile.id.replace(/^camera-/, ''));
    if (!tile.dataset.enhancedLabel) {
      const baseText = (labelEl.textContent || id).trim();
      tile.dataset.enhancedLabel = 'true';
      tile.dataset.baseLabel = baseText;
      labelEl.textContent = '';

      const leftWrap = document.createElement('span');
      leftWrap.className = 'cam-label-left';
      const dot = document.createElement('span');
      dot.className = 'cam-dot';
      const nameSpan = document.createElement('span');
      nameSpan.className = 'cam-name';
      nameSpan.textContent = baseText === id ? id : (baseText + ' · ' + id);
      leftWrap.append(dot, nameSpan);

      const rightWrap = document.createElement('span');
      rightWrap.className = 'cam-label-right';
      const metaTag = document.createElement('span');
      metaTag.className = 'cam-meta-tag';
      const pinBtn = document.createElement('button');
      pinBtn.type = 'button';
      pinBtn.className = 'cam-pin-btn';
      pinBtn.hidden = true;
      pinBtn.addEventListener('click', (e) => {
        e.stopPropagation();
        e.currentTarget.blur();
        state.pinnedCameraId = id;
        refreshCockpitLayout();
      });
      rightWrap.append(metaTag, pinBtn);
      labelEl.append(leftWrap, rightWrap);

      const vid = tile.querySelector('video');
      if (vid && !vid.dataset.layoutBound) {
        vid.dataset.layoutBound = 'true';
        vid.addEventListener('loadedmetadata', refreshCockpitLayout);
        vid.addEventListener('resize', refreshCockpitLayout);
      }
    }

    updateCameraMetaTag(tile);
  }

  function updateCameraMetaTag(tile) {
    const labelEl = tile.querySelector(':scope > .label');
    const metaTag = labelEl ? labelEl.querySelector('.cam-meta-tag') : null;
    if (!metaTag) return;
    const id = String(tile.dataset.cameraId || tile.id.replace(/^camera-/, ''));
    const fw = Number(tile.dataset.frameWidth);
    const fh = Number(tile.dataset.frameHeight);
    const vid = tile.querySelector('video');
    const parts = [];
    if (fw > 0 && fh > 0) parts.push(fw + '×' + fh);
    else if (vid && vid.videoWidth > 0 && vid.videoHeight > 0) parts.push(vid.videoWidth + '×' + vid.videoHeight);
    const liveStat = streamStatsByCam.get(id);
    if (liveStat) parts.push(liveStat);
    metaTag.textContent = parts.join(' · ');
  }

  function currentGearText() {
    const actual = document.getElementById('operator-actual-gear');
    const cmd = document.getElementById('operator-control-gear');
    const a = actual ? actual.textContent.trim() : '';
    const c = cmd ? cmd.textContent.trim() : '';
    if (a === 'R' || c === 'R') return 'R';
    return a || c || 'N';
  }

  function findRearCameraId(ids) {
    for (const candidate of ['drive_rear', 'fish_rear', 'isx031_1']) {
      if (ids.includes(candidate)) return candidate;
    }
    return null;
  }

  function syncInfillCard(infillRect, totalCount) {
    let infill = camerasEl.querySelector(':scope > .infill-card');
    if (!infillRect) {
      if (infill) infill.remove();
      return;
    }
    if (!infill) {
      infill = document.createElement('aside');
      infill.className = 'infill-card';
      camerasEl.appendChild(infill);
    }
    infill.innerHTML =
      '<div class="cockpit-card-head"><h2>环视通道状态</h2><span class="cockpit-card-tag">' + totalCount + ' 路在线</span></div>' +
      '<div class="vehicle-state"><div class="can-summary">' +
        '<div class="can-summary-item"><span>比例模式</span><strong>原分辨率等比</strong></div>' +
        '<div class="can-summary-item"><span>画面裁切</span><strong>0% 无裁切</strong></div>' +
      '</div></div>';
  }

  function refreshCockpitLayout() {
    const tiles = [...camerasEl.querySelectorAll(':scope > .camera')];
    const count = tiles.length;
    camerasEl.dataset.cameraCount = String(count);

    for (const btn of switcher.querySelectorAll('[data-set-layout]')) {
      btn.setAttribute('aria-pressed', btn.dataset.setLayout === state.layout ? 'true' : 'false');
    }

    if (count === 0) {
      syncInfillCard(null, 0);
      const wsRect = workspace.getBoundingClientRect();
      const fallbackStageW = Math.max(420, Math.round((wsRect.width || 1280) * 0.58));
      const sideW = (wsRect.width || 1280) - fallbackStageW;
      shell.dataset.wideRight = (state.layout !== 'b2' && sideW >= 760) ? 'true' : 'false';
      dynStyleEl.textContent =
        ':root { --stage-col-w: ' + fallbackStageW + 'px; --b2-row-h: 320px; }';
      if (typeof window.__mineTeleopDesktopSyncLayout === 'function') {
        window.__mineTeleopDesktopSyncLayout();
      }
      return;
    }

    tiles.forEach(enhanceCameraTile);

    const ids = tiles.map((t) => String(t.dataset.cameraId || t.id.replace(/^camera-/, '')));
    const gear = currentGearText();
    const rearId = findRearCameraId(ids);
    if (gear === 'R' && rearId && !state.pinnedCameraId) {
      state.autoReverseCameraId = rearId;
    } else if (gear !== 'R') {
      state.autoReverseCameraId = null;
    }

    let primaryId = state.pinnedCameraId && ids.includes(state.pinnedCameraId)
      ? state.pinnedCameraId
      : (state.autoReverseCameraId && ids.includes(state.autoReverseCameraId) ? state.autoReverseCameraId : ids[0]);

    const orderedTiles = state.layout === 'a'
      ? [tiles[ids.indexOf(primaryId)], ...tiles.filter((_, i) => ids[i] !== primaryId)]
      : tiles;

    orderedTiles.forEach((tile, slotIdx) => {
      const id = String(tile.dataset.cameraId || tile.id.replace(/^camera-/, ''));
      const isPrimary = state.layout === 'a' && slotIdx === 0;
      const isReverseCam = gear === 'R' && id === rearId;
      tile.dataset.layoutSlot = String(slotIdx);
      tile.dataset.highlight = (isPrimary || isReverseCam) ? 'true' : 'false';
      const pinBtn = tile.querySelector('.cam-pin-btn');
      if (pinBtn) {
        pinBtn.hidden = !(state.layout === 'a' && count > 1);
        pinBtn.dataset.active = isPrimary ? 'true' : 'false';
        pinBtn.textContent = isPrimary ? '主屏' : '置顶';
      }
    });

    const wsRect = workspace.getBoundingClientRect();
    const W = Math.max(640, Math.floor(wsRect.width) - 4);
    const H = Math.max(400, Math.floor(wsRect.height) - 4);
    const canH = Math.ceil(canPanel.getBoundingClientRect().height) || 104;
    const upperH = Math.max(240, H - canH - 2);
    const slotAspects = detectTileAspects(orderedTiles);

    if (state.layout === 'a' || state.layout === 'b1') {
      const minSideW = W >= 2100 ? 760 : (W >= 1560 ? 480 : 432);
      const maxStageW = Math.max(380, W - minSideW - 2);
      const solved = solveExactLayout(state.layout, count, maxStageW, upperH, slotAspects);
      if (!solved) return;

      const sideW = W - solved.stageW - 2;
      shell.dataset.wideRight = sideW >= 740 ? 'true' : 'false';

      const cssLines = [
        ':root {',
        '  --stage-col-w: ' + solved.stageW + 'px;',
        '  --stage-w: ' + solved.stageW + 'px;',
        '  --stage-h: ' + solved.stageH + 'px;',
        '}'
      ];
      solved.rects.forEach((rc, idx) => {
        const vw = Math.max(1, rc.w - BORDER);
        const vh = Math.max(1, rc.h - CARD_EXTRA_H);
        cssLines.push(
          'body .visual-stage > #cameras > .camera[data-layout-slot="' + idx + '"] { left: ' +
          (rc.x + 1) + 'px; top: ' + (rc.y + HEADER_H + 1) + 'px; width: ' + vw + 'px; height: ' + vh + 'px; }'
        );
      });
      if (solved.infillRect) {
        const ir = solved.infillRect;
        cssLines.push(
          'body .visual-stage > #cameras > .infill-card { left: ' +
          ir.x + 'px; top: ' + ir.y + 'px; width: ' + ir.w + 'px; height: ' + ir.h + 'px; }'
        );
      }
      syncInfillCard(solved.infillRect, count);
      dynStyleEl.textContent = cssLines.join('\n');
    } else if (state.layout === 'b2') {
      const maxCamH = Math.max(160, upperH - 192);
      const solved = solveExactLayout('b2', count, W, maxCamH, slotAspects);
      if (!solved) return;
      shell.dataset.wideRight = 'false';

      const cssLines = [
        ':root {',
        '  --b2-row-h: ' + solved.stageH + 'px;',
        '  --stage-w: ' + solved.stageW + 'px;',
        '  --stage-h: ' + solved.stageH + 'px;',
        '}'
      ];
      solved.rects.forEach((rc, idx) => {
        const vw = Math.max(1, rc.w - BORDER);
        const vh = Math.max(1, rc.h - CARD_EXTRA_H);
        cssLines.push(
          'body .visual-stage > #cameras > .camera[data-layout-slot="' + idx + '"] { left: ' +
          (rc.x + 1) + 'px; top: ' + (rc.y + HEADER_H + 1) + 'px; width: ' + vw + 'px; height: ' + vh + 'px; }'
        );
      });
      if (solved.infillRect) {
        const ir = solved.infillRect;
        cssLines.push(
          'body .visual-stage > #cameras > .infill-card { left: ' +
          ir.x + 'px; top: ' + ir.y + 'px; width: ' + ir.w + 'px; height: ' + ir.h + 'px; }'
        );
      }
      syncInfillCard(solved.infillRect, count);
      dynStyleEl.textContent = cssLines.join('\n');
    }

    if (typeof window.__mineTeleopDesktopSyncLayout === 'function') {
      window.__mineTeleopDesktopSyncLayout();
    }
  }

  for (const btn of switcher.querySelectorAll('[data-set-layout]')) {
    btn.addEventListener('click', (e) => {
      e.currentTarget.blur();
      const next = btn.dataset.setLayout;
      if (!['a', 'b1', 'b2'].includes(next)) return;
      state.layout = next;
      shell.dataset.cockpitLayout = state.layout;
      try { window.localStorage.setItem(STORAGE_KEY, state.layout); } catch (_) {}
      refreshCockpitLayout();
    });
  }

  // Re-layout on camera additions/removals, native dimension updates, gear shifts, or window resize
  new MutationObserver((mutations) => {
    let needsRefresh = false;
    for (const m of mutations) {
      if (m.type === 'childList') {
        for (const node of [...m.addedNodes, ...m.removedNodes]) {
          if (node.nodeType === 1 && (node.classList.contains('camera') || node.id === 'empty-stage')) {
            needsRefresh = true;
          }
        }
      } else if (m.type === 'attributes') {
        needsRefresh = true;
      }
    }
    if (needsRefresh) refreshCockpitLayout();
  }).observe(camerasEl, {
    childList: true,
    subtree: true,
    attributes: true,
    attributeFilter: ['data-frame-width', 'data-frame-height', 'data-state']
  });

  const actualGearEl = document.getElementById('operator-actual-gear');
  const controlGearEl = document.getElementById('operator-control-gear');
  if (actualGearEl) new MutationObserver(refreshCockpitLayout).observe(actualGearEl, { childList: true, characterData: true, subtree: true });
  if (controlGearEl) new MutationObserver(refreshCockpitLayout).observe(controlGearEl, { childList: true, characterData: true, subtree: true });

  new ResizeObserver(refreshCockpitLayout).observe(workspace);
  refreshCockpitLayout();

  // Mount Production Three.js Haul Truck 3D Scene
  fetch('/api/scene-config')
    .then((response) => {
      if (!response.ok) throw Error('无法读取 3D 配置');
      return response.json();
    })
    .then(async (config) => {
      if (!config.enabled) {
        scenePanel.querySelector('.scene-status').textContent = '3D 已在配置中关闭';
        return;
      }
      const { mountScene } = await import('./scene.js');
      await mountScene(scenePanel, config.manifest);
    })
    .catch((error) => {
      scenePanel.querySelector('.scene-status').textContent = '3D 不可用：' + error.message;
    });
})();