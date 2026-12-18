const frame = document.querySelector('#frame');
const screen = document.querySelector('#screen');
const deviceWrap = document.querySelector('#deviceWrap');
const status = document.querySelector('#status');
const events = document.querySelector('#events');
const captureApi = document.querySelector('#captureApi');
const captureStatus = document.querySelector('#captureStatus');
const eventStatus = document.querySelector('#eventStatus');
const boardSel = document.querySelector('#boardSel');
const deviceMirrorFrame = document.querySelector('#deviceMirrorFrame');
const deviceMirrorCanvas = document.querySelector('#deviceMirrorCanvas');
const deviceMirrorStatus = document.querySelector('#deviceMirrorStatus');
const deviceMirrorOffline = document.querySelector('#deviceMirrorOffline');

const LOCALE_KEY = 'mosaico.gsp.review-locale';
const ZOOM_KEY = 'mosaico.gsp.review-zoom';
const CALIBRATION_KEY = 'mosaico.gsp.life-size-calibration';
const stage = document.querySelector('.stage');
const DEVICE_PX_PER_MM = 480 / 38.8;
const REAL_SIZE_ZOOM = (96 / 25.4) / DEVICE_PX_PER_MM;
const SLOT_ASSETS = Object.freeze({
  camera: '/assets/camera-module.png',
  sensor: '/assets/multifunction-module.png'
});

const COPY = Object.freeze({
  'zh-CN': Object.freeze({
    documentTitle: 'Mosaico · 设备模拟器', stageLabel: 'Mosaico 设备模拟器', screenLabel: '480×480 显示屏',
    topKeyAria: '顶部按键：返回或主页', bootKeyAria: '左侧 Boot 按键', bottomPowerKeyAria: '右侧 Power 按键：接通电源', frameAlt: 'Mosaico 当前屏幕',
    leftSlotAria: '左侧扩展槽位', rightSlotAria: '右侧扩展槽位', panelLabel: 'Mosaico 设备模拟器', reviewLanguage: '界面语言', boardSelectLabel: '扩展板类型',
    chinese: '中文', english: 'English', consoleTitle: '设备模拟器', consoleSub: '实时设备系统场景',
    displaySize: '显示尺寸', pixelPreview: '像素级预览', pixelPreviewSub: '480 px', lifeSize: '实物尺寸', lifeSizeSub: '2.16″ · 可校准', calibrateSize: '校准实物尺寸', calibrateHelp: '用尺子量下方线段，调整到 38.8 mm，与屏幕可视宽度一致。更换显示器或浏览器缩放后请重新校准.', deviceMirror: '设备实时显示', simulatorOnly: '仅模拟器', deviceMirrorToggle: '设备实时镜像', wideLayout: '横向并排', stackLayout: '纵向排列', deviceMirrorHelp: '按需开启，默认 5 FPS；画面来自 ESP-Iris 设备镜像。', deviceMirrorUnavailable: '当前项目没有可用设备镜像', deviceMirrorStarting: '正在连接设备镜像…', deviceMirrorConnected: '设备镜像已连接', deviceMirrorStopped: '设备镜像已停止', deviceMirrorDisconnected: '设备已断开，请插入设备后重试', simulatorMode: '模拟器', deviceMode: '实时', deviceMirrorOffline: '离线', deviceMirrorOfflineHelp: '插入设备才能继续显示',
    pixelPreviewTitle: '480×480 屏幕；窄窗口自动适配', lifeSizeTitle: '依据 2.16 英寸面板的 38.8 mm 可视区域显示实物尺寸',
    goToScreen: '跳转屏幕', setup: '初始设置', system: '系统', claw: 'CLAW', boards: '扩展板', sysApps: '系统应用', extensions: '产品扩展', noRoutes: '暂无可用产品扩展',
    reviewOnly: '仅评审', externalResult: '外界/结果', insertBoard: '插入扩展板', left: '◀ 左侧', right: '右侧 ▶', eject: '弹出',
    deviceEvents: '外界事件', deviceEventsSub: '充电 · 通知', plugIn: '⚡ 接通电源', unplug: '拔出电源', simNotify: '收到通知',
    mediaInput: '媒体输入', mediaInputSub: '相机 / 语音', mock: '模拟', mockSub: '合成输入', thisMachine: '本机', thisMachineSub: '摄像头 + 麦克风',
    mockTitle: '合成输入：不访问硬件，也不会触发权限请求', webTitle: '记录本机摄像头和麦克风输入模式；不会调用浏览器设备',
    statusBar: '状态栏', statusBarSub: '高亮表示断开', cloudOffline: 'AI 服务离线', cellOffline: '4G 离线', wifiOffline: 'Wi-Fi 离线', btOff: '蓝牙关闭',
    battery100: '电量 100%', charging: '⚡ 充电中', aiCredit: 'AI 额度', aiCreditSub: 'S8 AI 模型额度四态', aiTrial: '试用中', aiSpent: '试用用完',
    aiBound: '已绑定 + 赠送', aiBoundOnly: '已绑定 · 赠送耗尽', screenshot: '480×480 内屏截图', screenshotSub: 'PNG · DPR 1',
    downloadCurrent: '下载当前内屏', copyApi: '复制 API 地址', screenshotHelp: '当前 PNG 来自真实 Mosaico runtime；每次捕获保持 480×480 坐标空间。',
    apiCopied: 'API 地址已复制', copyFailed: '无法复制 API 地址', captureStarting: '正在截图…', captureReady: '已下载 480×480 PNG', captureFailed: '截图失败，请重试',
    reset: '重置', restart: '↻ 从首次设置重新开始', runtime: '运行时', starting: '正在启动 Mosaico runtime…', ready: 'Mosaico runtime 就绪',
    runtimeInput: 'Mosaico runtime 已收到输入', powerRecorded: '已记录电源路径事件', powerInRecorded: '已接通电源，充电状态已开启', powerOutRecorded: '已拔出电源，充电状态已关闭', notificationRecorded: '已收到通知，事件已记录', eventIdle: '点击按钮注入外界事件', restartStarting: '正在重启 Mosaico runtime…', restartReady: 'Mosaico runtime 已重启',
    captureFrame: '捕获 480×480 PNG', slotUpdated: '扩展槽位已更新', routeSelected: '已选择屏幕：{route}', hostCommands: '主机命令', noEvents: '暂无事件。',
    rendererNote: '渲染器', runtimeSource: '真实 Mosaico runtime / 480×480', stageHint: '在 设备屏幕上拖拽或点击交互；左侧摄像头和右侧多功能模块为真实扩展板素材 · 顶部按键为返回，底部按键分别为 Boot / Power',
    leftModule: '左侧模块', rightModule: '右侧模块', empty: '空', sensor: '多功能模块', led: 'LED 模块', camera: '摄像头模块', cameraModule: '摄像头模块', sensorModule: '多功能传感器模块'
  }),
  en: Object.freeze({
    documentTitle: 'Mosaico · Device Simulator', stageLabel: 'Mosaico device simulator', screenLabel: '480×480 display',
    topKeyAria: 'Top key: back or home', bootKeyAria: 'Left Boot key', bottomPowerKeyAria: 'Right Power key: connect power', frameAlt: 'Current Mosaico screen', leftSlotAria: 'Left expansion slot', rightSlotAria: 'Right expansion slot', panelLabel: 'Mosaico device simulator', reviewLanguage: 'Interface language',
    chinese: '中文', english: 'English', consoleTitle: 'Device simulator', consoleSub: 'Live device system scene', displaySize: 'Display size', pixelPreview: 'Pixel preview', pixelPreviewSub: '480 px', lifeSize: 'Life size', lifeSizeSub: '2.16″ · calibratable', calibrateSize: 'Calibrate life size', calibrateHelp: 'Measure the line below and adjust it to 38.8 mm, the screen’s viewable width. Recalibrate after changing monitors or browser zoom.', deviceMirrorDisconnected: 'Device disconnected. Plug it in and try again.', simulatorMode: 'Simulator', deviceMode: 'Live', deviceMirrorOffline: 'Offline', deviceMirrorOfflineHelp: 'Plug in the device to continue',
    pixelPreviewTitle: '480×480 screen; fits automatically in narrow windows', lifeSizeTitle: 'Life size based on the 38.8 mm viewable width of the 2.16-inch panel', deviceMirror: 'Device live display', simulatorOnly: 'Simulator only', deviceMirrorToggle: 'Live device mirror', wideLayout: 'Side by side', stackLayout: 'Stacked', deviceMirrorHelp: 'On demand, 5 FPS by default; frames come from the ESP-Iris device mirror.', deviceMirrorUnavailable: 'No device mirror is configured for this project', deviceMirrorStarting: 'Connecting to device mirror…', deviceMirrorConnected: 'Device mirror connected', deviceMirrorStopped: 'Device mirror stopped', goToScreen: 'Go to screen', setup: 'Initial setup', system: 'System', claw: 'CLAW', boards: 'Boards', sysApps: 'System apps', extensions: 'Product extensions', noRoutes: 'No product extensions available.', reviewOnly: 'Review only', externalResult: 'External/result',
    insertBoard: 'Insert board', left: '◀ Left', right: 'Right ▶', eject: 'Eject', deviceEvents: 'External events', deviceEventsSub: 'charging · notifications', plugIn: '⚡ Plug in power', unplug: 'Unplug', simNotify: 'Notification', eventIdle: 'Click a button to inject an external event', powerInRecorded: 'Power connected; charging is on', powerOutRecorded: 'Power disconnected; charging is off', notificationRecorded: 'Notification received and recorded', mediaInput: 'Media input', mediaInputSub: 'Camera / Voice', mock: 'Mock', mockSub: 'synthetic', thisMachine: 'This machine', thisMachineSub: 'camera + mic',
    mockTitle: 'Synthetic input: no hardware access and no permission prompt', webTitle: 'Record the local camera/microphone input mode; no browser device is opened', statusBar: 'Status bar', statusBarSub: 'lit = disconnected', cloudOffline: 'AI service offline', cellOffline: '4G offline', wifiOffline: 'Wi-Fi offline', btOff: 'Bluetooth off', battery100: 'Batt 100%', charging: '⚡ Charging', aiCredit: 'AI credit', aiCreditSub: 'the four AI model credit states', aiTrial: 'On trial', aiSpent: 'Trial spent', aiBound: 'Bound + trial', aiBoundOnly: 'Bound · trial spent', screenshot: '480×480 screenshot', screenshotSub: 'PNG · DPR 1', downloadCurrent: 'Download current screen', copyApi: 'Copy API address', screenshotHelp: 'PNG comes from the real Mosaico runtime and keeps the 480×480 coordinate space.', apiCopied: 'API address copied', copyFailed: 'Could not copy API address', captureStarting: 'Capturing…', captureReady: '480×480 PNG downloaded', captureFailed: 'Screenshot failed — try again', reset: 'Reset', restart: '↻ Start from first-run setup', runtime: 'Runtime', starting: 'Starting the Mosaico runtime…', ready: 'Mosaico runtime ready', runtimeInput: 'Mosaico runtime input delivered', powerRecorded: 'Power path event recorded', restartStarting: 'Restarting the Mosaico runtime…', restartReady: 'Mosaico runtime restarted', captureFrame: 'Capture 480×480 PNG', slotUpdated: 'Expansion slot updated', routeSelected: 'Selected screen: {route}', hostCommands: 'Host commands', noEvents: 'No events yet.', rendererNote: 'Renderer', runtimeSource: 'Real Mosaico runtime / 480×480', stageHint: 'Drag or tap the device screen; the left camera and right multi-function module use real product assets · top is Back, bottom keys are Boot / Power', leftModule: 'Left module', rightModule: 'Right module', boardSelectLabel: 'Expansion board type', empty: 'Empty', sensor: 'Multi-function module', led: 'LED module', camera: 'Camera module', cameraModule: 'Camera module', sensorModule: 'Multi-function sensor module'
  })
});

/* Product routes are absent until a product registers a real navigation callback. */
let productRoutes = [];
let frameworkRoutes = [];
globalThis.registerMosaicoSimulatorRoutes = routes => {
  productRoutes = Array.isArray(routes) ? routes.filter(route =>
    route && typeof route.id === 'string' && route.id.trim() &&
    typeof route.label === 'string' && route.label.trim() &&
    typeof route.onSelect === 'function') : [];
  renderNavigation();
};

let frameUrl = null;
let pointerActive = false;
let locale = initialLocale();
let zoomMode = initialZoom();
let mediaMode = 'mock';
let controlQueue = Promise.resolve();
let pointerQueue = Promise.resolve();
const statusState = { cloud: 'off', cell: 'off', wifi: 'off', bt: 'off', battery: 100, charging: false };
let lastExternalEvent = null;
let mirrorSocket = null;
let simulatorFrameTimer = null;
let simulatorFrameBusy = false;
let mirrorHealthTimer = null;
let mirrorConnecting = false;
let mirrorModeActive = false;
let mirrorGeneration = 0;

function readPreference(key) { try { return localStorage.getItem(key); } catch { return null; } }
function writePreference(key, value) { try { localStorage.setItem(key, value); } catch { /* unavailable */ } }
function normalizeLocale(value) { return value === 'en' ? 'en' : 'zh-CN'; }
function initialLocale() { const query = new URLSearchParams(location.search).get('lang'); return normalizeLocale(query || readPreference(LOCALE_KEY)); }
function initialZoom() { return readPreference(ZOOM_KEY) === 'real' ? 'real' : 'pixel'; }
function t(key, values = {}) { let text = COPY[locale][key] || COPY.en[key] || key; for (const [name, value] of Object.entries(values)) text = text.replaceAll(`{${name}}`, String(value)); return text; }
function setStatus(keyOrText, error = false) { const isKey = Object.hasOwn(COPY.en, keyOrText) || Object.hasOwn(COPY['zh-CN'], keyOrText); status.dataset.statusKey = isKey ? keyOrText : ''; status.textContent = isKey ? t(keyOrText) : keyOrText; status.classList.toggle('error', error); }
function setCaptureStatus(keyOrText) { const isKey = Object.hasOwn(COPY.en, keyOrText) || Object.hasOwn(COPY['zh-CN'], keyOrText); captureStatus.dataset.statusKey = isKey ? keyOrText : ''; captureStatus.textContent = isKey ? t(keyOrText) : keyOrText; }
function applyLocale() {
  document.documentElement.lang = locale;
  document.title = t('documentTitle');
  document.querySelectorAll('[data-i18n]').forEach(node => { node.textContent = t(node.dataset.i18n); });
  document.querySelectorAll('[data-i18n-aria]').forEach(node => { node.setAttribute('aria-label', t(node.dataset.i18nAria)); });
  document.querySelectorAll('[data-i18n-alt]').forEach(node => { node.alt = t(node.dataset.i18nAlt); });
  document.querySelectorAll('[data-i18n-title]').forEach(node => { node.title = t(node.dataset.i18nTitle); });
  document.querySelectorAll('[data-board-option]').forEach(node => { node.textContent = t(node.dataset.boardOption); });
  document.querySelectorAll('[data-review-locale]').forEach(button => { button.setAttribute('aria-pressed', String(button.dataset.reviewLocale === locale)); });
  if (captureStatus.dataset.statusKey) captureStatus.textContent = t(captureStatus.dataset.statusKey);
  syncStatusChips();
  syncExternalEvent(lastExternalEvent);
  renderCaptureApi();
  renderNavigation();
}
function applyPreviewScale() {
  const stored = Number(readPreference(CALIBRATION_KEY));
  const calibration = Number.isFinite(stored) && stored >= 50 && stored <= 200 ? stored : 100;
  // Only the pixel preview fits the window. Life size never receives a second responsive scale.
  const scale = zoomMode === 'real' ? REAL_SIZE_ZOOM * calibration / 100 : Math.min(1, stage.clientWidth / deviceWrap.offsetWidth);
  stage.style.setProperty('--fixture-width', `${deviceWrap.offsetWidth}px`);
  stage.style.setProperty('--preview-scale', String(scale));
  document.querySelector('#sizeCalibration').hidden = zoomMode !== 'real';
  document.querySelector('#sizeCalibrationRange').value = String(calibration);
  document.querySelector('#sizeCalibrationValue').textContent = `${calibration}%`;
  document.querySelector('.size-ruler').style.setProperty('--ruler-width', `${480 * REAL_SIZE_ZOOM * calibration / 100}px`);
}
function applyZoom(mode = zoomMode) {
  zoomMode = mode === 'real' ? 'real' : 'pixel';
  applyPreviewScale();
  document.querySelectorAll('[data-zoom]').forEach(button => {
    const on = button.dataset.zoom === zoomMode;
    button.classList.toggle('on', on);
    button.setAttribute('aria-pressed', String(on));
  });
  writePreference(ZOOM_KEY, zoomMode);
}
new ResizeObserver(applyPreviewScale).observe(stage);
document.querySelector('#sizeCalibrationRange').addEventListener('input', event => {
  writePreference(CALIBRATION_KEY, event.target.value);
  applyPreviewScale();
});

function renderNavigation() {
  for (let group = 1; group <= 5; group++) {
    const box = document.querySelector(`#nav${group}`);
    const routes = frameworkRoutes.filter(route => Number(route.group) === group);
    box.replaceChildren();
    for (const route of routes) { const button = document.createElement('button'); button.type = 'button'; button.dataset.frameworkRoute = route.id; button.textContent = locale === 'en' ? route.en : route.zh; box.append(button); }
    const tab = document.querySelector(`[data-route-tab="${group}"]`); if (tab) tab.querySelector('.cnt').textContent = routes.length;
  }
  const section = document.querySelector('#productRoutes');
  section.hidden = productRoutes.length === 0;
  const box = document.querySelector('#productNav');
  box.replaceChildren();
  for (const route of productRoutes) { const button = document.createElement('button'); button.type = 'button'; button.dataset.productRoute = route.id; button.textContent = route.label; box.append(button); }
}
function renderCaptureApi() { if (captureApi) captureApi.textContent = `${location.origin}/api/frame`; }
function syncStatusChips() {
  const stateKeys = { cloud: 'cloud', cell: 'cell', wifi: 'wifi', bt: 'bt' };
  document.querySelectorAll('[data-stc]').forEach(chip => { const key = chip.dataset.stc; const on = key === 'chg' ? statusState.charging : statusState[stateKeys[key]] === 'off'; chip.classList.toggle('is-on', on); chip.setAttribute('aria-pressed', String(on)); });
  document.querySelectorAll('[data-batt]').forEach(chip => chip.classList.toggle('is-on', Number(chip.dataset.batt) === statusState.battery));
  const batteryLabels = { 100: 'battery100', 55: 'battery55', 30: 'battery30', 8: 'battery8' };
  document.querySelectorAll('[data-batt]').forEach(chip => { const key = batteryLabels[chip.dataset.batt]; if (key && COPY[locale][key]) chip.textContent = t(key); });
}
function syncExternalEvent(event) {
  lastExternalEvent = event && typeof event === 'object' ? event : null;
  document.querySelectorAll('[data-action="powerIn"],[data-action="powerOut"],[data-action="notify"]').forEach(button => {
    const type = button.dataset.action === 'powerIn' ? 'power_in' : button.dataset.action === 'powerOut' ? 'power_out' : 'notification';
    const on = Boolean(lastExternalEvent && lastExternalEvent.type === type);
    button.classList.toggle('is-on', on);
    button.setAttribute('aria-pressed', String(on));
  });
  if (!eventStatus) return;
  const key = event?.type === 'power_in' ? 'powerInRecorded' : event?.type === 'power_out' ? 'powerOutRecorded' : event?.type === 'notification' ? 'notificationRecorded' : 'eventIdle';
  eventStatus.dataset.eventType = event?.type || '';
  eventStatus.dataset.statusKey = key;
  eventStatus.textContent = t(key);
}
async function state() {
  const controller = new AbortController();
  const timeout = setTimeout(() => controller.abort(), 1500);
  let response;
  try {
    response = await fetch('/api/state', { cache: 'no-store', signal: controller.signal });
  } finally {
    clearTimeout(timeout);
  }
  if (!response.ok) throw new Error((await response.json()).error || response.statusText);
  const value = await response.json();
  if (typeof value.screen_stream === 'string') connectScreenStream(value.screen_stream);
  frameworkRoutes = Array.isArray(value.routes) ? value.routes : [];
  renderNavigation();
  const hostCommands = Array.isArray(value.host_events) ? value.host_events.join('\n') : '';
  events.textContent = `${value.runtime_events || ''}\n\n${t('hostCommands')}:\n${hostCommands}`.trim() || t('noEvents');
  // The runtime is the source of truth for the top chrome. Mirror the same
  // snapshot into the lower review controls after every request/refresh.
  if (value.status && typeof value.status === 'object') {
    for (const key of ['cloud', 'cell', 'wifi', 'bt']) {
      if (value.status[key] === 'on' || value.status[key] === 'off') statusState[key] = value.status[key];
    }
    if (Number.isFinite(Number(value.status.battery))) statusState.battery = Number(value.status.battery);
    if (typeof value.status.charging === 'boolean') statusState.charging = value.status.charging;
    syncStatusChips();
  }
  syncExternalEvent(value.last_external_event);
  const slots = value.slots && typeof value.slots === 'object' ? value.slots : {};
  for (const slot of ['left', 'right']) {
    const board = slots[slot] && typeof slots[slot] === 'object' ? slots[slot] : null;
    const card = document.querySelector(`[data-slot-card="${slot}"]`);
    const rail = card?.parentElement;
    const image = card?.querySelector('[data-slot-image]');
    const empty = card?.querySelector('[data-slot-empty]');
    if (!card || !rail || !image || !empty) continue;
    const asset = board ? SLOT_ASSETS[board.type] : null;
    const present = Boolean(board && asset);
    deviceWrap.dataset[`${slot}Board`] = present ? board.type : 'empty';
    rail.dataset.present = String(present); card.dataset.present = String(present); card.dataset.board = board ? board.type : 'empty';
    const valueNode = card.querySelector('[data-slot-value]'); if (valueNode) valueNode.textContent = t(board ? board.type : 'empty');
    empty.textContent = t(board ? board.type : 'empty'); image.hidden = !asset; empty.hidden = Boolean(asset);
    if (asset && image.getAttribute('src') !== asset) image.src = asset;
    const altKey = board?.type === 'camera' ? 'cameraModule' : board?.type === 'sensor' ? 'sensorModule' : 'empty';
    image.alt = t(altKey);
  }
  applyPreviewScale();
  return value;
}
function mirrorRawTile(d, data) { const w=d.width||0,h=d.height||0,stride=d.stride||w*(d.format===1?2:3),bpp=d.format===1?2:3; if(!w||!h||data.length!==stride*h)return; const ctx=deviceMirrorCanvas.getContext('2d'),p=ctx.createImageData(w,h),out=p.data; for(let y=0;y<h;y++)for(let x=0;x<w;x++){const s=y*stride+x*bpp,o=(y*w+x)*4;if(d.format===1){const v=data[s]|data[s+1]<<8,r=(v>>11)&31,g=(v>>5)&63,b=v&31;out[o]=(r<<3)|(r>>2);out[o+1]=(g<<2)|(g>>4);out[o+2]=(b<<3)|(b>>2);}else{out[o]=data[s];out[o+1]=data[s+1];out[o+2]=data[s+2];}out[o+3]=255;} ctx.putImageData(p,d.x||0,d.y||0); }
function mirrorMessage(event) { const b=new Uint8Array(event.data); if(b.length<4)return; const n=new DataView(b.buffer).getUint32(0,true); if(n>b.length-4)return; let m; try{m=JSON.parse(new TextDecoder().decode(b.slice(4,4+n)));}catch{return;} const d=m.description; if(!d)return; /* The device sends the 480x480 screen as sequential 4-row tiles. Keep a full-size canvas; resizing per tile discarded every previous tile. */ if(deviceMirrorCanvas.width!==480)deviceMirrorCanvas.width=480; if(deviceMirrorCanvas.height!==480)deviceMirrorCanvas.height=480; const payload=b.slice(4+n); if(d.format===1||d.format===2)mirrorRawTile(d,payload); else if(d.format===3||d.format===4){const blob=URL.createObjectURL(new Blob([payload],{type:d.format===3?'image/jpeg':'image/png'})),img=new Image();img.onload=()=>{deviceMirrorCanvas.getContext('2d').drawImage(img,d.x||0,d.y||0);URL.revokeObjectURL(blob);};img.src=blob;} }
function startSimulatorAnimation() { if(simulatorFrameTimer||screenLive)return; simulatorFrameTimer=setInterval(async()=>{if(simulatorFrameBusy||deviceMirrorFrame.hidden===false)return; simulatorFrameBusy=true; try{await refreshFrame();}catch{} finally{simulatorFrameBusy=false;}},250); }
function stopSimulatorAnimation() { if(simulatorFrameTimer){clearInterval(simulatorFrameTimer);simulatorFrameTimer=null;} }
function stopMirrorHealth() { if(mirrorHealthTimer){clearInterval(mirrorHealthTimer);mirrorHealthTimer=null;} }
function startMirrorHealth() { stopMirrorHealth(); mirrorHealthTimer=setInterval(async()=>{ try { const response=await fetch('/api/device-mirror/health',{cache:'no-store'}); const value=await response.json(); if(!value.online){ closeMirrorSocket(); if(mirrorModeActive){deviceMirrorStatus.textContent=t('deviceMirrorDisconnected'); setMirrorOffline(true);} } else if(mirrorModeActive && !mirrorSocket && !mirrorConnecting){ setMirrorMode('device'); } } catch {} },2000); }
function mirrorErrorText(error) { const message=String(error?.message||error||''); return /offline|404|Not Found|断开/i.test(message) ? t('deviceMirrorDisconnected') : message || t('deviceMirrorUnavailable'); }
function setMirrorOffline(offline) { deviceMirrorOffline.hidden=!offline; deviceMirrorStatus.hidden=!mirrorModeActive; }
function closeMirrorSocket() {
  const socket = mirrorSocket;
  mirrorSocket = null;
  if (!socket) return;
  socket.onopen = socket.onclose = socket.onerror = socket.onmessage = null;
  socket.close();
}

async function setMirrorMode(mode) {
  const on = mode === 'device', generation = ++mirrorGeneration;
  mirrorModeActive = on;
  closeMirrorSocket();
  document.querySelectorAll('[data-mirror-mode]').forEach(button => {
    const active = button.dataset.mirrorMode === mode;
    button.classList.toggle('on', active);
    button.setAttribute('aria-pressed', String(active));
  });
  deviceMirrorFrame.hidden = !on;
  deviceMirrorStatus.hidden = !on;
  setMirrorOffline(false);
  if (!on) {
    stopMirrorHealth();
    mirrorConnecting = false;
    try {
      await fetch('/api/device-mirror/stop', {method: 'POST',
        headers: {'Content-Type': 'application/json'}, body: '{"channel":"screen"}'});
    } catch {}
    if (generation !== mirrorGeneration) return;
    deviceMirrorStatus.textContent = t('deviceMirrorStopped');
    startSimulatorAnimation();
    return;
  }
  stopSimulatorAnimation();
  startMirrorHealth();
  deviceMirrorStatus.textContent = t('deviceMirrorStarting');
  mirrorConnecting = true;
  try {
    const response = await fetch('/api/device-mirror/start', {method: 'POST',
      headers: {'Content-Type': 'application/json'}, body: '{"channel":"screen"}'});
    const value = await response.json();
    if (generation !== mirrorGeneration) return;
    if (!response.ok) throw new Error(value.error || t('deviceMirrorUnavailable'));
    const socket = new WebSocket(`${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}/api/device-mirror/ws`);
    mirrorSocket = socket;
    socket.binaryType = 'arraybuffer';
    const current = () => mirrorModeActive && mirrorSocket === socket;
    socket.onopen = () => {
      if (!current()) return;
      setMirrorOffline(false);
      deviceMirrorStatus.textContent = `${t('deviceMirrorConnected')} · ${value.mirror?.device_id || ''}`;
    };
    socket.onmessage = event => { if (current()) mirrorMessage(event); };
    socket.onerror = () => {
      if (!current()) return;
      setMirrorOffline(true);
      deviceMirrorStatus.textContent = t('deviceMirrorDisconnected');
    };
    socket.onclose = () => {
      if (!current()) return;
      mirrorSocket = null;
      setMirrorOffline(true);
      deviceMirrorStatus.textContent = t('deviceMirrorDisconnected');
    };
  } catch (error) {
    if (generation !== mirrorGeneration) return;
    setMirrorOffline(true);
    deviceMirrorStatus.textContent = mirrorErrorText(error);
  } finally {
    if (generation === mirrorGeneration) mirrorConnecting = false;
  }
}
/* The simulator pushes every repaint as GSPF dirty rectangles over its preview
 * socket, so the screen follows the runtime at its own frame rate. The PNG
 * capture remains the fallback while that stream is down. */
const screenCanvas = document.createElement('canvas');
screenCanvas.width = 480; screenCanvas.height = 480; screenCanvas.hidden = true;
screenCanvas.setAttribute('aria-hidden', 'true');
frame.after(screenCanvas);
const screenCtx = screenCanvas.getContext('2d', { alpha: false, desynchronized: true });
const screenImage = screenCtx.createImageData(480, 480);
const screenPixels = new Uint32Array(screenImage.data.buffer);
const RGB565 = new Uint32Array(65536);
for (let v = 0; v < 65536; v++) {
  const r = Math.round(((v >> 11) & 31) * 255 / 31), g = Math.round(((v >> 5) & 63) * 255 / 63), b = Math.round((v & 31) * 255 / 31);
  RGB565[v] = (0xff000000 | (b << 16) | (g << 8) | r) >>> 0;
}
let screenSocket = null, screenStreamUrl = null, screenLive = false, screenRetry = null;
/* Repaints can outrun the display: they land in the pixel buffer at once and
 * reach the canvas once per display frame, as one dirty rectangle. */
let dirtyX1 = 480, dirtyY1 = 480, dirtyX2 = 0, dirtyY2 = 0, screenFlush = 0, screenFlushTimer = 0;
function flushScreen() {
  if (!screenFlush) return;
  cancelAnimationFrame(screenFlush); clearTimeout(screenFlushTimer);
  screenFlush = screenFlushTimer = 0;
  if (dirtyX2 <= dirtyX1 || dirtyY2 <= dirtyY1) return;
  screenCtx.putImageData(screenImage, 0, 0, dirtyX1, dirtyY1, dirtyX2 - dirtyX1, dirtyY2 - dirtyY1);
  dirtyX1 = dirtyY1 = 480; dirtyX2 = dirtyY2 = 0;
}
function drawScreenStream(buffer) {
  const bytes = new Uint8Array(buffer);
  if (bytes.length < 36 || bytes[0] !== 0x47 || bytes[1] !== 0x53 || bytes[2] !== 0x50 || bytes[3] !== 0x46) return;
  const view = new DataView(buffer);
  if (view.getUint8(5) !== 0 || view.getUint32(16, true) !== 480 || view.getUint32(20, true) !== 480) return;
  const rectCount = view.getUint32(28, true), payloadBytes = view.getUint32(32, true);
  let offset = 36;
  if (offset + rectCount * 16 + payloadBytes > bytes.length) return;
  const rects = [];
  for (let i = 0; i < rectCount; i++, offset += 16) rects.push([view.getInt32(offset, true), view.getInt32(offset + 4, true), view.getInt32(offset + 8, true), view.getInt32(offset + 12, true)]);
  const source = new Uint16Array(buffer, offset, payloadBytes >> 1);
  let pos = 0, minX = 480, minY = 480, maxX = 0, maxY = 0;
  for (const [x1, y1, x2, y2] of rects) {
    if (x2 <= x1 || y2 <= y1 || x1 < 0 || y1 < 0 || x2 > 480 || y2 > 480) return;
    for (let y = y1; y < y2; y++) {
      let dst = y * 480 + x1;
      for (let x = x1; x < x2; x++) screenPixels[dst++] = RGB565[source[pos++]];
    }
    minX = Math.min(minX, x1); minY = Math.min(minY, y1); maxX = Math.max(maxX, x2); maxY = Math.max(maxY, y2);
  }
  if (maxX > minX) {
    dirtyX1 = Math.min(dirtyX1, minX); dirtyY1 = Math.min(dirtyY1, minY);
    dirtyX2 = Math.max(dirtyX2, maxX); dirtyY2 = Math.max(dirtyY2, maxY);
    /* Some embedded browser panes throttle animation frames while on screen;
     * the timer bounds the wait. */
    if (!screenFlush) {
      screenFlush = requestAnimationFrame(flushScreen);
      screenFlushTimer = setTimeout(flushScreen, 20);
    }
  }
  if (!screenLive) {
    screenLive = true; screenCanvas.hidden = false; frame.hidden = true; stopSimulatorAnimation();
  }
}
function connectScreenStream(url) {
  if (!url || (screenSocket && screenStreamUrl === url)) return;
  if (screenSocket) { screenSocket.onclose = null; screenSocket.close(); }
  clearTimeout(screenRetry);
  screenStreamUrl = url;
  const socket = new WebSocket(url);
  socket.binaryType = 'arraybuffer';
  socket.onmessage = event => { if (typeof event.data !== 'string') drawScreenStream(event.data); };
  socket.onclose = () => {
    if (screenSocket !== socket) return;
    screenSocket = null; screenLive = false; screenCanvas.hidden = true; frame.hidden = false;
    if (!mirrorModeActive) startSimulatorAnimation();
    screenRetry = setTimeout(() => { state().catch(() => {}); connectScreenStream(screenStreamUrl); }, 1000);
  };
  screenSocket = socket;
}
async function refreshFrame() {
  const response = await fetch(`/api/frame?ts=${Date.now()}`, { cache: 'no-store' });
  if (!response.ok) throw new Error((await response.json()).error || response.statusText);
  const blob = await response.blob(); if (frameUrl) URL.revokeObjectURL(frameUrl); frameUrl = URL.createObjectURL(blob); frame.src = frameUrl;
}
async function send(payload, { refresh = true, refreshState = true } = {}) {
  /* A frame capture and an input command share the simulator's runtime lock.
   * Pause the ambient capture while an interaction is in flight so controls
   * cannot be starved by the preview refresh loop. */
  const wasAnimating = simulatorFrameTimer !== null;
  if (wasAnimating) stopSimulatorAnimation();
  try {
    const response = await fetch('/api/input', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(payload) });
    const value = await response.json(); if (!response.ok || !value.ok) throw new Error(value.error || response.statusText);
    if (refresh && !screenLive) await refreshFrame(); if (refreshState) await state(); return value;
  } finally {
    if (wasAnimating && !mirrorModeActive) startSimulatorAnimation();
  }
}
function point(event) { const rect = screen.getBoundingClientRect(); return { x: Math.max(0, Math.min(479, Math.round((event.clientX - rect.left) * 480 / rect.width))), y: Math.max(0, Math.min(479, Math.round((event.clientY - rect.top) * 480 / rect.height))) }; }
async function record(event) { try { await send({ action: 'review', event }, { refresh: false, refreshState: true }); } catch { /* a review event must not block the real runtime */ } }
async function setSlot(slot, board) { await send({ action: 'slot', slot, board }); setStatus('slotUpdated'); }
async function insertBoard(slot) { await setSlot(slot, boardSel.value); }
async function clearSlots() { await setSlot('left', 'empty'); await setSlot('right', 'empty'); }
async function updateStatus(kind, value) {
  if (kind === 'charging') statusState.charging = value;
  else if (kind === 'battery') statusState.battery = value;
  else statusState[kind] = statusState[kind] === 'off' ? 'on' : 'off';
  syncStatusChips();
  await send({ action: 'status', status: { ...statusState } }, { refresh: true, refreshState: true });
  setStatus('runtimeInput');
}
async function restart() { setStatus('restartStarting'); await send({ action: 'restart' }); setStatus('restartReady');  }
async function downloadCurrent() { setCaptureStatus('captureStarting'); const response = await fetch(`/api/frame?ts=${Date.now()}`, { cache: 'no-store' }); if (!response.ok) throw new Error('capture failed'); const blob = await response.blob(); const url = URL.createObjectURL(blob); const link = document.createElement('a'); link.href = url; link.download = 'esp-gsp-480x480.png'; link.click(); setTimeout(() => URL.revokeObjectURL(url), 0); setCaptureStatus('captureReady'); }
async function copyCaptureApi() { if (!navigator.clipboard?.writeText) throw new Error('clipboard unavailable'); await navigator.clipboard.writeText(captureApi.textContent); setCaptureStatus('apiCopied'); }
function sendPointer(payload, options) {
  // A down/up seals the preceding move batch before a new gesture can queue.
  queuedMove = null;
  const task = pointerQueue.then(() => send(payload, options));
  pointerQueue = task.catch(() => {});
  return task;
}

/* A move not yet sent takes the newest position instead of queueing behind
 * it, so a slow request never leaves the runtime replaying old samples. */
let queuedMove = null;
function sendMove(payload) {
  if (queuedMove) { queuedMove.x = payload.x; queuedMove.y = payload.y; return pointerQueue; }
  const move = queuedMove = payload;
  const task = pointerQueue.then(() => {
    if (queuedMove === move) queuedMove = null;
    return send(move, { refresh: !screenLive, refreshState: false });
  });
  pointerQueue = task.catch(() => {});
  return task;
}
screen.addEventListener('pointerdown', async event => { event.preventDefault(); pointerActive = true; screen.setPointerCapture(event.pointerId); try { await sendPointer({ action: 'down', ...point(event) }, { refresh: true, refreshState: false }); } catch (error) { setStatus(error.message, true); } });
screen.addEventListener('pointermove', async event => { if (!pointerActive) return; event.preventDefault(); try { await sendMove({ action: 'move', ...point(event) }); } catch (error) { setStatus(error.message, true); } });
screen.addEventListener('pointerup', async event => { if (!pointerActive) return; event.preventDefault(); pointerActive = false; try { await sendPointer({ action: 'up', ...point(event) }); } catch (error) { setStatus(error.message, true); } });

// Physical keys keep their press/release edges, so holds reach the real runtime.
// Visual feedback starts locally and never waits for a capture or HTTP response.
let deviceKeyPress = null;
const keyVisualTimers = new WeakMap();
function pressKeyVisual(button) {
  clearTimeout(keyVisualTimers.get(button));
  button.classList.remove('is-releasing');
  button.classList.add('is-pressed');
}
function releaseKeyVisual(button, started) {
  clearTimeout(keyVisualTimers.get(button));
  keyVisualTimers.set(button, setTimeout(() => {
    button.classList.remove('is-pressed');
    button.classList.add('is-releasing');
    keyVisualTimers.set(button, setTimeout(() => button.classList.remove('is-releasing'), 220));
  }, Math.max(0, 90 - (performance.now() - started))));
}
function queueDeviceKey(payload, released = false) {
  controlQueue = controlQueue.then(async () => {
    await send(payload, { refresh: released, refreshState: released });
    if (released) setStatus(payload.action === 'power' ? 'powerInRecorded' : 'runtimeInput');
  }).catch(error => setStatus(error.message, true));
}
function beginDeviceKey(button, source) {
  if (deviceKeyPress) return false;
  deviceKeyPress = { button, source, started: performance.now() };
  pressKeyVisual(button);
  if (button.dataset.key) queueDeviceKey({ action: 'key', name: button.dataset.key, pressed: true });
  return true;
}
function endDeviceKey(cancelled = false) {
  const press = deviceKeyPress;
  if (!press) return;
  deviceKeyPress = null;
  releaseKeyVisual(press.button, press.started);
  if (press.button.dataset.key) queueDeviceKey({ action: 'key', name: press.button.dataset.key, pressed: false }, true);
  else if (!cancelled) queueDeviceKey({ action: 'power', connected: true }, true);
}
document.querySelectorAll('.key').forEach(button => {
  button.addEventListener('pointerdown', event => {
    if (event.button !== 0 || event.isPrimary === false) return;
    event.preventDefault();
    if (beginDeviceKey(button, event.pointerId)) {
      button.setPointerCapture(event.pointerId);
    }
  });
  button.addEventListener('pointerup', event => {
    if (deviceKeyPress?.button !== button || deviceKeyPress.source !== event.pointerId) return;
    endDeviceKey();
  });
  for (const type of ['pointercancel', 'lostpointercapture']) {
    button.addEventListener(type, event => {
      if (deviceKeyPress?.button === button && deviceKeyPress.source === event.pointerId) endDeviceKey(true);
    });
  }
  button.addEventListener('keydown', event => {
    if (event.key !== ' ' && event.key !== 'Enter') return;
    event.preventDefault();
    if (!event.repeat) beginDeviceKey(button, event.key);
  });
  button.addEventListener('keyup', event => {
    if (event.key !== ' ' && event.key !== 'Enter') return;
    event.preventDefault();
    if (deviceKeyPress?.button === button && deviceKeyPress.source === event.key) endDeviceKey();
  });
  button.addEventListener('blur', () => { if (deviceKeyPress?.button === button) endDeviceKey(true); });
  button.addEventListener('click', event => {
    event.stopPropagation();
    // Pointer and keyboard edges already delivered this action. A click with
    // no detail still supports assistive technology's activation path.
    if (event.detail !== 0 || deviceKeyPress) return;
    const started = performance.now();
    pressKeyVisual(button);
    releaseKeyVisual(button, started);
    queueDeviceKey(button.dataset.key ? { action: 'key', name: button.dataset.key, click: true } : { action: 'power', connected: true }, true);
  });
});
window.addEventListener('blur', () => endDeviceKey(true));
document.addEventListener('visibilitychange', () => { if (document.hidden) endDeviceKey(true); });

async function handleButton(button) {
  if (button.dataset.reviewLocale) {
    locale = normalizeLocale(button.dataset.reviewLocale);
    writePreference(LOCALE_KEY, locale);
    applyLocale();
    // Language switching is local UI work. Do not hold the global control
    // queue on a runtime snapshot that may be unavailable while a device is
    // reconnecting or a mirror stream is being restarted.
    state().catch(() => {});
    return;
  }
  if (button.dataset.zoom) { applyZoom(button.dataset.zoom); return; }
  if (button.dataset.mirrorMode) { await setMirrorMode(button.dataset.mirrorMode); return; }
  if (button.dataset.layout) { document.body.classList.toggle('stack-layout', button.dataset.layout === 'stack'); document.querySelectorAll('[data-layout]').forEach(control => { const on = control.dataset.layout === button.dataset.layout; control.classList.toggle('on', on); control.setAttribute('aria-pressed', String(on)); }); return; }
  if (button.dataset.frameworkRoute) {
    const route = frameworkRoutes.find(item => item.id === button.dataset.frameworkRoute);
    if (route?.href === "/claw") { window.open("/claw", "mosaico-claw-preview"); return; }
    if (mirrorModeActive) await setMirrorMode('simulator');
    await send({ action: 'navigate', route: button.dataset.frameworkRoute });
    setStatus('runtimeInput');
    return;
  }
  if (button.dataset.productRoute) {
    const route = productRoutes.find(item => item.id === button.dataset.productRoute);
    if (route) await route.onSelect();
    return;
  }
  if (button.dataset.media) { mediaMode = button.dataset.media; document.querySelectorAll('[data-media]').forEach(control => { const on = control.dataset.media === mediaMode; control.classList.toggle('on', on); control.setAttribute('aria-pressed', String(on)); }); await record(`media ${mediaMode}`); setStatus('runtimeInput'); return; }
  if (button.dataset.captureAction === 'download') { await downloadCurrent(); return; }
  if (button.dataset.captureAction === 'copy') { await copyCaptureApi(); return; }
  if (button.dataset.action === 'insertL') { await insertBoard('left'); return; }
  if (button.dataset.action === 'insertR') { await insertBoard('right'); return; }
  if (button.dataset.action === 'clearSlots') { await clearSlots(); return; }
  if (button.dataset.action === 'powerIn') { await send({ action: 'power', connected: true }); setStatus('powerInRecorded'); return; }
  if (button.dataset.action === 'powerOut') { await send({ action: 'power', connected: false }); setStatus('powerOutRecorded'); return; }
  if (button.dataset.action === 'notify') { await record('notification received'); setStatus('notificationRecorded'); return; }
  if (button.dataset.action === 'restart') { await restart(); return; }
  if (button.dataset.action === 'stCloud') { await updateStatus('cloud'); return; }
  if (button.dataset.action === 'stCell') { await updateStatus('cell'); return; }
  if (button.dataset.action === 'stWifi') { await updateStatus('wifi'); return; }
  if (button.dataset.action === 'stBt') { await updateStatus('bt'); return; }
  if (button.dataset.action === 'battChg') { await updateStatus('charging', !statusState.charging); return; }
  if (button.dataset.action?.startsWith('batt')) { await updateStatus('battery', Number(button.dataset.action.slice(4))); return; }
  if (button.dataset.action?.startsWith('ai')) { await record(button.dataset.action); setStatus('runtimeInput'); return; }
}
document.addEventListener('click', event => {
  const button = event.target.closest('button'); if (!button) return;
  if (button.dataset.routeTab) { document.querySelectorAll('[data-route-tab]').forEach(tab => tab.classList.toggle('on', tab === button)); document.querySelectorAll('#frameworkRoutes .tab-b').forEach(box => box.classList.toggle('on', box.id === `nav${button.dataset.routeTab}`)); return; }
  controlQueue = controlQueue.then(() => handleButton(button)).catch(error => { setStatus(error.message, true); if (button.dataset.captureAction) setCaptureStatus('captureFailed'); });
});

applyLocale(); applyZoom(); renderNavigation(); renderCaptureApi();
(async () => { try { setStatus('starting'); await refreshFrame(); await state(); setStatus('ready'); startSimulatorAnimation(); } catch (error) { setStatus(error.message, true); } })();
