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

  // Extract .can-summary into dedicated Vehicle State card in sidebar (keeping all 8 interlock prompts visible)
  const canSummary = canPanel.querySelector('.can-summary');
  if (canSummary) {
    const vehicleState = document.createElement('section');
    vehicleState.className = 'side-section vehicle-state';
    vehicleState.innerHTML = '<div class="section-heading"><h2>车辆状态</h2><span class="status-chip">VCU 门限监控</span></div>';
    vehicleState.appendChild(canSummary);
    const vcuPanel = document.getElementById('vcu-panel');
    if (vcuPanel && vcuPanel.parentElement === sidebar) vcuPanel.after(vehicleState);
    else sidebar.appendChild(vehicleState);
  }

  for (const [id, label] of [['vcu-connect', '开始握手'], ['vcu-disconnect', '断开握手']]) {
    const button = document.getElementById(id);
    if (button) {
      button.title = button.textContent;
      button.textContent = label;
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

  // Sync live link RTT / state into Driving Telemetry header tag
  const webrtcEl = document.getElementById('webrtc');
  const rttMetricEl = document.getElementById('metric-rtt');
  const linkTagEl = document.getElementById('cockpit-link-tag');
  function syncLinkTag() {
    if (!linkTagEl) return;
    const stateTxt = webrtcEl ? webrtcEl.textContent.trim() : '';
    const rttTxt = rttMetricEl ? rttMetricEl.textContent.trim() : '';
    linkTagEl.textContent = (rttTxt && rttTxt !== '未知') ? (stateTxt + ' · RTT ' + rttTxt) : (stateTxt || '等待连接');
  }
  if (webrtcEl) new MutationObserver(syncLinkTag).observe(webrtcEl, { childList: true, characterData: true, subtree: true });
  if (rttMetricEl) new MutationObserver(syncLinkTag).observe(rttMetricEl, { childList: true, characterData: true, subtree: true });
  syncLinkTag();

  // ---------------- Exact Native-Resolution Integer Pixel Camera Solver ----------------
  const HEADER_H = 24;
  const BORDER = 2;
  const CARD_EXTRA_H = HEADER_H + BORDER; // 26px total card overhead above pure video rect
  const GAP = 2;

  function detectNativeAspect(tiles) {
    for (const tile of tiles) {
      const fw = Number(tile.dataset.frameWidth);
      const fh = Number(tile.dataset.frameHeight);
      if (fw > 0 && fh > 0) return fw / fh;
      const vid = tile.querySelector('video');
      if (vid && vid.videoWidth > 0 && vid.videoHeight > 0) {
        return vid.videoWidth / vid.videoHeight;
      }
    }
    for (const tile of tiles) {
      const id = String(tile.dataset.cameraId || '');
      if (id.startsWith('isx031')) return 1920 / 1536;
      if (id.startsWith('ccg2') || id.startsWith('drive_') || id.startsWith('fish_')) return 16 / 9;
    }
    return 1920 / 1536;
  }

  function solveEqualMatrix(maxW, maxH, cols, rows, count, R, withInfill) {
    const hW = (((maxW - (cols - 1) * GAP) / cols) - BORDER) / R;
    const hH = ((maxH - (rows - 1) * GAP) / rows) - CARD_EXTRA_H;
    const vh = Math.floor(Math.min(hW, hH));
    if (vh < 44) return null;
    const vw = Math.max(44, Math.round(R * vh));
    const cw = vw + BORDER;
    const ch = vh + CARD_EXTRA_H;
    const rects = [];
    for (let i = 0; i < count; i++) {
      const r = Math.floor(i / cols);
      const c = i % cols;
      rects.push({ x: c * (cw + GAP), y: r * (ch + GAP), w: cw, h: ch });
    }
    const infillRect = (withInfill && count < cols * rows)
      ? { x: (cols - 1) * (cw + GAP), y: (rows - 1) * (ch + GAP), w: cw, h: ch }
      : null;
    return {
      stageW: cols * cw + (cols - 1) * GAP,
      stageH: rows * ch + (rows - 1) * GAP,
      area: count * vw * vh,
      rects,
      infillRect
    };
  }

  function pickBest(candidates) {
    let best = null;
    for (const c of candidates) {
      if (c && (!best || c.area > best.area)) best = c;
    }
    return best;
  }

  function solvePrimaryWithRightStack(maxW, maxH, auxCols, auxRows, auxCount, R, withInfill) {
    let best = null;
    for (let vhA = 44; vhA <= 600; vhA++) {
      const vwA = Math.round(R * vhA);
      const cwA = vwA + BORDER;
      const chA = vhA + CARD_EXTRA_H;
      const chPri = auxRows * chA + (auxRows - 1) * GAP;
      const vhPri = chPri - CARD_EXTRA_H;
      const vwPri = Math.round(R * vhPri);
      const cwPri = vwPri + BORDER;
      const stageW = cwPri + GAP + auxCols * cwA + (auxCols - 1) * GAP;
      const stageH = chPri;
      if (stageW <= maxW && stageH <= maxH) {
        const xR = cwPri + GAP;
        const rects = [{ x: 0, y: 0, w: cwPri, h: chPri }];
        for (let i = 0; i < auxCount; i++) {
          const r = Math.floor(i / auxCols);
          const c = i % auxCols;
          rects.push({ x: xR + c * (cwA + GAP), y: r * (chA + GAP), w: cwA, h: chA });
        }
        const infillRect = (withInfill && auxCount < auxCols * auxRows)
          ? { x: xR + (auxCols - 1) * (cwA + GAP), y: (auxRows - 1) * (chA + GAP), w: cwA, h: chA }
          : null;
        best = {
          stageW, stageH,
          area: vwPri * vhPri + auxCount * vwA * vhA,
          rects,
          infillRect
        };
      } else if (stageH > maxH && stageW > maxW) break;
    }
    return best;
  }

  function solveExactLayout(layout, count, maxW, maxH, R) {
    if (count <= 0) return null;
    if (count === 1) return solveEqualMatrix(maxW, maxH, 1, 1, 1, R, false);

    if (layout === 'b1') {
      if (count === 2) return pickBest([solveEqualMatrix(maxW, maxH, 2, 1, 2, R, false), solveEqualMatrix(maxW, maxH, 1, 2, 2, R, false)]);
      if (count === 3) return pickBest([solveEqualMatrix(maxW, maxH, 3, 1, 3, R, false), solveEqualMatrix(maxW, maxH, 2, 2, 3, R, false)]);
      if (count === 4) return pickBest([solveEqualMatrix(maxW, maxH, 2, 2, 4, R, false), solveEqualMatrix(maxW, maxH, 4, 1, 4, R, false)]);
      if (count === 5) return pickBest([solveEqualMatrix(maxW, maxH, 3, 2, 5, R, true), solveEqualMatrix(maxW, maxH, 5, 1, 5, R, false)]);
      if (count === 6) return pickBest([solveEqualMatrix(maxW, maxH, 3, 2, 6, R, false), solveEqualMatrix(maxW, maxH, 2, 3, 6, R, false)]);
      const cols = Math.ceil(Math.sqrt(count * 1.4));
      const rows = Math.ceil(count / cols);
      return solveEqualMatrix(maxW, maxH, cols, rows, count, R, false);
    }

    if (layout === 'a') {
      if (count === 2) {
        let best2 = null;
        for (let vhA = 50; vhA <= 650; vhA++) {
          const vwA = Math.round(R * vhA);
          const cwA = vwA + BORDER;
          const chA = vhA + CARD_EXTRA_H;
          const vhPri = Math.round(vhA * 1.32);
          const vwPri = Math.round(R * vhPri);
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
        return pickBest([best2, solveEqualMatrix(maxW, maxH, 2, 1, 2, R, false), solveEqualMatrix(maxW, maxH, 1, 2, 2, R, false)]);
      }

      if (count === 3) {
        return pickBest([
          solvePrimaryWithRightStack(maxW, maxH, 1, 2, 2, R, false),
          solveEqualMatrix(maxW, maxH, 3, 1, 3, R, false)
        ]);
      }

      if (count === 4) {
        let bestTall = null;
        for (let vhA = 44; vhA <= 420; vhA++) {
          const vwA = Math.round(R * vhA);
          const cwA = vwA + BORDER;
          const chA = vhA + CARD_EXTRA_H;
          const stageW = 3 * cwA + 2 * GAP;
          const cwPri = stageW;
          const vwPri = cwPri - BORDER;
          const vhPri = Math.round(vwPri / R);
          const chPri = vhPri + CARD_EXTRA_H;
          const stageH = chPri + GAP + chA;
          if (stageW <= maxW && stageH <= maxH) {
            bestTall = {
              stageW, stageH,
              area: vwPri * vhPri + 3 * vwA * vhA,
              infillRect: null,
              rects: [
                { x: 0, y: 0, w: cwPri, h: chPri },
                { x: 0, y: chPri + GAP, w: cwA, h: chA },
                { x: cwA + GAP, y: chPri + GAP, w: cwA, h: chA },
                { x: 2 * (cwA + GAP), y: chPri + GAP, w: cwA, h: chA }
              ]
            };
          } else if (stageH > maxH && stageW > maxW) break;
        }
        return pickBest([solvePrimaryWithRightStack(maxW, maxH, 1, 3, 3, R, false), bestTall]);
      }

      if (count === 5) {
        let bestTall = null;
        for (let vhR = 44; vhR <= 450; vhR++) {
          const vwR = Math.round(R * vhR);
          const cwR = vwR + BORDER;
          const chR = vhR + CARD_EXTRA_H;
          const topH = 2 * chR + GAP;
          const vhPri = topH - CARD_EXTRA_H;
          const vwPri = Math.round(R * vhPri);
          const cwPri = vwPri + BORDER;
          const topW = cwPri + GAP + cwR;
          if ((topW - GAP) % 2 !== 0) continue;
          const cwBot = (topW - GAP) / 2;
          const vwBot = cwBot - BORDER;
          const vhBot = Math.round(vwBot / R);
          const chBot = vhBot + CARD_EXTRA_H;
          const stageW = topW;
          const stageH = topH + GAP + chBot;
          if (stageW <= maxW && stageH <= maxH) {
            bestTall = {
              stageW, stageH,
              area: vwPri * vhPri + 2 * vwR * vhR + 2 * vwBot * vhBot,
              infillRect: null,
              rects: [
                { x: 0, y: 0, w: cwPri, h: topH },
                { x: cwPri + GAP, y: 0, w: cwR, h: chR },
                { x: cwPri + GAP, y: chR + GAP, w: cwR, h: chR },
                { x: 0, y: topH + GAP, w: cwBot, h: chBot },
                { x: cwBot + GAP, y: topH + GAP, w: cwBot, h: chBot }
              ]
            };
          } else if (stageH > maxH && stageW > maxW) break;
        }
        return pickBest([solvePrimaryWithRightStack(maxW, maxH, 2, 2, 4, R, false), bestTall]);
      }

      if (count === 6) {
        let bestWide = null;
        for (let cwBot = 96; cwBot <= 720; cwBot += 2) {
          const vwBot = cwBot - BORDER;
          const vhBot = Math.round(vwBot / R);
          const chBot = vhBot + CARD_EXTRA_H;
          const rw = 3 * cwBot + 2 * GAP;
          const cwTop = (rw - GAP) / 2;
          const vwTop = cwTop - BORDER;
          const vhTop = Math.round(vwTop / R);
          const chTop = vhTop + CARD_EXTRA_H;
          const chPri = chTop + GAP + chBot;
          const vhPri = chPri - CARD_EXTRA_H;
          const vwPri = Math.round(R * vhPri);
          const cwPri = vwPri + BORDER;
          const stageW = cwPri + GAP + rw;
          const stageH = chPri;
          if (stageW <= maxW && stageH <= maxH) {
            const xR = cwPri + GAP;
            bestWide = {
              stageW, stageH,
              area: vwPri * vhPri + 2 * vwTop * vhTop + 3 * vwBot * vhBot,
              infillRect: null,
              rects: [
                { x: 0, y: 0, w: cwPri, h: chPri },
                { x: xR, y: 0, w: cwTop, h: chTop },
                { x: xR + cwTop + GAP, y: 0, w: cwTop, h: chTop },
                { x: xR, y: chTop + GAP, w: cwBot, h: chBot },
                { x: xR + cwBot + GAP, y: chTop + GAP, w: cwBot, h: chBot },
                { x: xR + 2 * (cwBot + GAP), y: chTop + GAP, w: cwBot, h: chBot }
              ]
            };
          } else if (stageH > maxH && stageW > maxW) break;
        }

        let bestTall = null;
        for (let vhR = 44; vhR <= 450; vhR++) {
          const vwR = Math.round(R * vhR);
          const cwR = vwR + BORDER;
          const chR = vhR + CARD_EXTRA_H;
          const topH = 2 * chR + GAP;
          const vhPri = topH - CARD_EXTRA_H;
          const vwPri = Math.round(R * vhPri);
          const cwPri = vwPri + BORDER;
          const topW = cwPri + GAP + cwR;
          if ((topW - 2 * GAP) % 3 !== 0) continue;
          const cwBot = (topW - 2 * GAP) / 3;
          const vwBot = cwBot - BORDER;
          const vhBot = Math.round(vwBot / R);
          const chBot = vhBot + CARD_EXTRA_H;
          const stageW = topW;
          const stageH = topH + GAP + chBot;
          if (stageW <= maxW && stageH <= maxH) {
            bestTall = {
              stageW, stageH,
              area: vwPri * vhPri + 2 * vwR * vhR + 3 * vwBot * vhBot,
              infillRect: null,
              rects: [
                { x: 0, y: 0, w: cwPri, h: topH },
                { x: cwPri + GAP, y: 0, w: cwR, h: chR },
                { x: cwPri + GAP, y: chR + GAP, w: cwR, h: chR },
                { x: 0, y: topH + GAP, w: cwBot, h: chBot },
                { x: cwBot + GAP, y: topH + GAP, w: cwBot, h: chBot },
                { x: 2 * (cwBot + GAP), y: topH + GAP, w: cwBot, h: chBot }
              ]
            };
          } else if (stageH > maxH && stageW > maxW) break;
        }
        return pickBest([bestWide, bestTall]);
      }

      const auxCount = count - 1;
      const auxCols = Math.ceil(auxCount / 2);
      return pickBest([
        solvePrimaryWithRightStack(maxW, maxH, auxCols, 2, auxCount, R, false),
        solveEqualMatrix(maxW, maxH, Math.ceil(count / 2), 2, count, R, false)
      ]);
    }

    if (layout === 'b2') {
      let bestDual = null;
      if (count >= 4) {
        const auxCount = count - 2;
        const auxCols = Math.ceil(auxCount / 2);
        for (let vhA = 44; vhA <= 450; vhA++) {
          const vwA = Math.round(R * vhA);
          const cwA = vwA + BORDER;
          const chA = vhA + CARD_EXTRA_H;
          const chMain = 2 * chA + GAP;
          const vhMain = chMain - CARD_EXTRA_H;
          const vwMain = Math.round(R * vhMain);
          const cwMain = vwMain + BORDER;
          const stageW = 2 * cwMain + 2 * GAP + auxCols * cwA + (auxCols - 1) * GAP;
          const stageH = chMain;
          if (stageW <= maxW && stageH <= maxH) {
            const rects = [
              { x: 0, y: 0, w: cwMain, h: chMain },
              { x: cwMain + GAP, y: 0, w: cwMain, h: chMain }
            ];
            const xAux0 = 2 * (cwMain + GAP);
            for (let i = 0; i < auxCount; i++) {
              const r = Math.floor(i / auxCols);
              const c = i % auxCols;
              rects.push({ x: xAux0 + c * (cwA + GAP), y: r * (chA + GAP), w: cwA, h: chA });
            }
            const infillRect = (auxCount < auxCols * 2)
              ? { x: xAux0 + (auxCols - 1) * (cwA + GAP), y: chA + GAP, w: cwA, h: chA }
              : null;
            bestDual = {
              stageW, stageH,
              area: 2 * vwMain * vhMain + auxCount * vwA * vhA,
              rects,
              infillRect
            };
          } else if (stageH > maxH && stageW > maxW) break;
        }
      }
      const bestHorizon = solveEqualMatrix(maxW, maxH, count, 1, count, R, false);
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

    const metaTag = labelEl.querySelector('.cam-meta-tag');
    if (metaTag) {
      const fw = Number(tile.dataset.frameWidth);
      const fh = Number(tile.dataset.frameHeight);
      const vid = tile.querySelector('video');
      if (fw > 0 && fh > 0) metaTag.textContent = fw + '×' + fh;
      else if (vid && vid.videoWidth > 0 && vid.videoHeight > 0) metaTag.textContent = vid.videoWidth + '×' + vid.videoHeight;
      else metaTag.textContent = '';
    }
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
    const R = detectNativeAspect(tiles);

    if (state.layout === 'a' || state.layout === 'b1') {
      const minSideW = W >= 2100 ? 760 : (W >= 1560 ? 480 : 432);
      const maxStageW = Math.max(380, W - minSideW - 2);
      const solved = solveExactLayout(state.layout, count, maxStageW, upperH, R);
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
      const maxCamH = Math.max(180, upperH - 210);
      const solved = solveExactLayout('b2', count, W, maxCamH, R);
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
