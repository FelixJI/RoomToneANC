const assert = require('node:assert/strict');
const path = require('node:path');
const {pathToFileURL} = require('node:url');
const {chromium} = require('playwright-core');

const url = pathToFileURL(path.resolve('tools/field.html')).href;

// 节点位置带符号，0 表示横向一致。逐时刻叠加一个周期，再比较均方声压。
function expected(f, node, position) {
  const w = 2*Math.PI*f, x = position/100, s = node/100;
  const r = Math.hypot(x, 0.55), delay = (s-x)/343, n = 128;
  let off = 0, on = 0;
  for (let i=0; i<n; i++) {
    const t = i/(n*f);
    const a = node === 0 ? Math.cos(w*t)
      : (Math.sin(w*(t+delay))-Math.sin(w*(t-delay)))/(2*Math.sin(w*s/343));
    const b = a - 0.75*0.55/r*Math.cos(w*(t-(r-0.55)/343));
    off += a*a/n;
    on += b*b/n;
  }
  let change = '增噪，无法比较dB';
  if (off > 0) {
    const db = 10*Math.log10(off/on), magnitude = Math.abs(db);
    change = (db > 0 ? '降噪' : '增噪') + (magnitude < 0.01 ? '<0.01' : magnitude.toFixed(2)) + 'dB';
    if (change === '增噪3.00dB' && magnitude !== 3)
      change = magnitude > 3 ? '增噪略高于3dB' : '增噪略低于3dB';
  }
  return [Math.sqrt(2*off).toFixed(3), Math.sqrt(2*on).toFixed(3), change];
}

async function replay(browser, width) {
  const mobile = width < 500, errors = [];
  const page = await browser.newPage({viewport:{width,height:800}, hasTouch:mobile,
    isMobile:mobile, offline:true, serviceWorkers:'block'});
  page.setDefaultTimeout(5000);
  page.on('pageerror', error => errors.push(error.message));
  page.on('websocket', socket => errors.push(socket.url()));
  page.on('console', msg => {if (msg.type() === 'error') errors.push(msg.text());});
  await page.addInitScript(() => {
    for (const [obj, keys] of [[navigator, ['mediaDevices','usb','serial','bluetooth']],
      [window, ['localStorage','sessionStorage','indexedDB','AudioContext','Audio']]]) {
      for (const key of keys) Object.defineProperty(obj,key,{
        get(){console.error('Unexpected access to '+key); throw new Error(key);}
      });
    }
  });
  await page.context().route('**/*', route => {
    if (route.request().url() === url) return route.continue();
    errors.push(route.request().url());
    return route.abort();
  });
  await page.goto(url);

  async function check(f, node, position) {
    const actual = await page.evaluate(async () => {
      await new Promise(requestAnimationFrame);
      const get = selector => document.querySelector(selector);
      const read = selector => ['.off','.on','.change'].map(name => {
        const el = get(selector+' '+name);
        return el.getClientRects().length ? el.innerText.replace(/\s/g,'') : null;
      });
      return {
        width:innerWidth, overflow:document.documentElement.scrollWidth > innerWidth,
        modes:['#plane','#left','#right'].map(id => get(id).getAttribute('aria-pressed')),
        f:get('#freq').valueAsNumber, position:get('#position').valueAsNumber,
        node:get('#node').disabled ? 0 : get('#node').valueAsNumber,
        readings:['tr#PL','tr#P0','tr#PR','#selected'].map(read)
      };
    });
    assert.deepEqual(actual, {
      width, overflow:false, modes:[node === 0,node < 0,node > 0].map(String),
      f, position, node:Math.abs(node),
      readings:[-20,0,20,position].map(x => expected(f,node,x))
    });
    assert.deepEqual(errors, []);
  }

  const activate = selector => mobile ? page.tap(selector) : page.press(selector,'Enter');
  await check(93,25,20);
  assert.match(await page.innerText('#finding'),/右邻点.*超过 3 dB/);
  if (mobile) await page.tap('#plot');
  else await page.click('#plot');
  await check(93,25,0);
  await activate('#PL button');
  await check(93,25,-20);
  if (mobile) {
    const plot = await page.locator('#plot').boundingBox();
    assert(plot.y >= 0 && plot.y + plot.height <= 800);
  }
  await activate('#left');
  await check(93,-25,-20);
  await activate('#f996');
  await check(99.6,-25,-20);
  await page.fill('#node','20');
  await check(99.6,-20,-20);
  await page.press('#position','ArrowRight');
  await check(99.6,-20,-19);
  await activate('#P0 button');
  await check(99.6,-20,0);
  assert.match(await page.innerText('#finding'),/左邻点.*节点/);
  await activate('#plane');
  await activate('#PR button');
  await check(99.6,0,20);
  await activate('#f93');
  await check(93,0,20);
  await activate('#right');
  for (const [key,f,node,x] of [['Home',90,15,-40], ['End',110,40,40]]) {
    for (const id of ['#freq','#node','#position']) await page.press(id,key);
    await check(f,node,x);
  }
  // Both amplitudes and the two-decimal change round identically across 3 dB.
  await page.fill('#node','33');
  await page.fill('#position','24');
  await page.fill('#freq','90');
  await check(90,33,24);
  await page.press('#freq','ArrowRight');
  await check(90.1,33,24);
  await page.fill('#freq','101.9');
  await page.fill('#node','38');
  await page.fill('#position','26');
  await check(101.9,38,26);
  await activate('#left');
  await check(101.9,-38,26);
  await activate('#reset');
  await check(93,25,20);
  await page.close();
  assert.deepEqual(errors, []);
  console.log(width, '离线声场读数与交互通过');
}

(async () => {
  const browser = await chromium.launch({headless:true, executablePath:process.env.CHROME_BIN});
  try {
    for (const width of [1280,320,360]) await replay(browser,width);
  } finally { await browser.close(); }
})().catch(error => { console.error(error); process.exitCode = 1; });
