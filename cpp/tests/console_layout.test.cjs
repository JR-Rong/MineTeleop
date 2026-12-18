'use strict';

const assert = require('assert').strict;
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const layoutJsPath = path.resolve(__dirname, '../web/console_layout.js');
const assetJsPath = path.resolve(__dirname, '../web/assets/console-layout.js');
const layoutCssPath = path.resolve(__dirname, '../web/console_layout.css');
const assetCssPath = path.resolve(__dirname, '../web/assets/console-layout.css');

const layoutJs = fs.readFileSync(layoutJsPath, 'utf8');
const layoutCss = fs.readFileSync(layoutCssPath, 'utf8');

// 1. Source and built assets must stay byte-identical.
assert.equal(layoutJs, fs.readFileSync(assetJsPath, 'utf8'), 'assets/console-layout.js is out of sync with console_layout.js');
assert.equal(layoutCss, fs.readFileSync(assetCssPath, 'utf8'), 'assets/console-layout.css is out of sync with console_layout.css');

// 2. Verify JS syntax parses cleanly.
new vm.Script(layoutJs);

// 3. Verify all 3 user-selectable layout modes, localStorage persistence, blur-on-click safety, and prompt preservation contracts.
assert.ok(layoutJs.includes('data-set-layout="a"') && layoutJs.includes('主副聚焦'), 'missing Layout A button');
assert.ok(layoutJs.includes('data-set-layout="b1"') && layoutJs.includes('等比矩阵'), 'missing Layout B1 button');
assert.ok(layoutJs.includes('data-set-layout="b2"') && layoutJs.includes('环视视墙'), 'missing Layout B2 button');
assert.ok(layoutJs.includes("window.localStorage.setItem(STORAGE_KEY, state.layout)"), 'layout preference is not persisted to localStorage');
assert.ok(layoutJs.includes('e.currentTarget.blur()'), 'layout/pin buttons must blur on click to avoid stealing Space/WASD driving keys');
assert.ok(layoutJs.includes('__mineTeleopDesktopSyncLayout'), 'layout updates must notify native video sublayer bridge');

// 4. Verify CSS preserves operator hints/prompts, enforces single-page zero-scroll (.sidebar overflow: hidden), and enforces object-fit: contain + 0px camera radius.
assert.ok(layoutCss.includes('body .sidebar .key-help {\n  display: block;'), '.key-help prompt must remain visible');
assert.ok(layoutCss.includes('body .sidebar {') && layoutCss.includes('overflow: hidden;'), '.sidebar must stay flat on one page without scrollbars');
assert.equal((layoutCss.match(/overflow-y:\s*auto/g) || []).length, 1, 'only modal dialog may use overflow-y: auto; main cockpit must have zero scrollbars');
assert.ok(layoutCss.includes('body .cockpit-main > #can-feedback-panel'), '8-wheel CAN panel must stay permanently mounted in cockpit-main');
assert.ok(layoutCss.includes('object-fit: contain;'), 'camera video must use object-fit: contain without cropping');
assert.ok(!layoutCss.includes('object-fit: cover'), 'camera video must never crop source frames with object-fit: cover');
assert.ok(layoutCss.includes('top: -24px;'), 'camera label header must sit outside .camera bounding box to survive Win32 SetWindowRgn punch-through');

// 5. Extract and verify solveExactLayout across dynamic resolution switches (5:4 -> 16:9 -> 4:3) AND mixed per-camera aspect ratios.
const fnStart = layoutJs.indexOf('const HEADER_H = 24;');
const fnEnd = layoutJs.indexOf('function enhanceCameraTile');
assert.ok(fnStart > 0 && fnEnd > fnStart, 'could not locate solver block in console_layout.js');
const solverSandbox = {};
vm.runInNewContext(layoutJs.slice(fnStart, fnEnd) + '\nthis.solveExactLayout = solveExactLayout;', solverSandbox);

// 5a. Dynamic resolution transitions (e.g. 1920x1536 -> 1280x720 -> 640x480)
for (const R of [1920 / 1536, 1280 / 720, 640 / 480]) {
  for (const [maxW, maxH] of [[960, 660], [1380, 840], [1800, 760]]) {
    for (const layout of ['a', 'b1', 'b2']) {
      for (const count of [1, 2, 3, 4, 5, 6]) {
        const solved = solverSandbox.solveExactLayout(layout, count, maxW, maxH, R);
        assert.ok(solved && solved.rects.length === count, `solver failed for layout=${layout} count=${count} R=${R}`);
        assert.ok(solved.stageW <= maxW && solved.stageH <= maxH, `stage exceeded bounding box for layout=${layout} count=${count}`);
        for (const rc of solved.rects) {
          const vw = rc.w - 2;
          const vh = rc.h - 26;
          const err = Math.abs((vw / vh) - R);
          assert.ok(err < 0.018, `aspect ratio drift ${(vw / vh).toFixed(4)} vs ${R.toFixed(4)} in layout=${layout} count=${count}`);
        }
      }
    }
  }
}

// 5b. Heterogeneous mixed-resolution cameras (2x 1920x1080 + 4x 1920x1536, and 16:9 + 5:4 + 4:3)
const presets = [
  [1920 / 1080, 1920 / 1080, 1920 / 1080, 1920 / 1080, 1920 / 1080, 1920 / 1080],
  [1920 / 1080, 1920 / 1080, 1920 / 1536, 1920 / 1536, 1920 / 1536, 1920 / 1536],
  [1920 / 1536, 1920 / 1536, 1920 / 1536, 1920 / 1536, 1920 / 1536, 1920 / 1536]
];
for (const preset of presets) {
  for (const layout of ['a', 'b1', 'b2']) {
    for (const [maxW, maxH] of [[960, 660], [1750, 760]]) {
      const solved = solverSandbox.solveExactLayout(layout, 6, maxW, maxH, preset);
      assert.ok(solved && solved.rects.length === 6, `preset failed for layout=${layout}`);
      solved.rects.forEach((rc, i) => {
        const vw = rc.w - 2, vh = rc.h - 26;
        assert.ok(Math.abs((vw / vh) - preset[i]) < 0.018, `preset slot ${i} drift in ${layout}`);
      });
    }
  }
}
const mixed6 = [1920 / 1080, 1920 / 1080, 1920 / 1536, 1920 / 1536, 1280 / 960, 1280 / 960];
for (const layout of ['a', 'b1', 'b2']) {
  const solved = solverSandbox.solveExactLayout(layout, 6, 1750, 760, mixed6);
  assert.ok(solved && solved.rects.length === 6, `mixed-aspect solver failed for layout=${layout}`);
  solved.rects.forEach((rc, i) => {
    const vw = rc.w - 2;
    const vh = rc.h - 26;
    const err = Math.abs((vw / vh) - mixed6[i]);
    assert.ok(err < 0.018, `slot ${i} aspect drift ${(vw / vh).toFixed(4)} vs ${mixed6[i].toFixed(4)} in layout=${layout}`);
  });
}

console.log('[PASS] console_layout.test.cjs (3 layouts, exact native aspect ratios, native sublayer safety, and full prompt preservation)');
