const assert = require('node:assert/strict');
const path = require('node:path');
const {pathToFileURL} = require('node:url');
const {chromium} = require('playwright-core');

const url = pathToFileURL(path.resolve('tools/field.html')).href;

// 节点位置带符号，0 表示横向一致。逐时刻叠加一个周期，再比较均方声压。
function powers(f, node, position, gain, lag) {
  const w = 2*Math.PI*f, x = position/100, s = node/100;
  const r = Math.hypot(x, 0.55), delay = (s-x)/343, n = 128;
  let off = 0, on = 0;
  for (let i=0; i<n; i++) {
    const t = i/(n*f);
    const a = node === 0 ? Math.cos(w*t)
      : (Math.sin(w*(t+delay))-Math.sin(w*(t-delay)))/(2*Math.sin(w*s/343));
    const b = a - gain*0.55/r*Math.cos(w*(t-(r-0.55)/343) - lag*Math.PI/180);
    off += a*a/n;
    on += b*b/n;
  }
  return {off, on};
}

function expected(f, node, position, gain, lag) {
  const {off, on} = powers(f,node,position,gain,lag);
  let change = on === 0 ? '均为零，无可比dB' : '增噪，无法比较dB';
  if (off > 0 && on === off) change = '无变化';
  else if (off > 0) {
    const db = 10*Math.log10(off/on), magnitude = Math.abs(db);
    change = (db > 0 ? '降噪' : '增噪') + (magnitude < 0.01 ? '<0.01' : magnitude.toFixed(2)) + 'dB';
    if (change === '增噪3.00dB' && magnitude !== 3)
      change = magnitude > 3 ? '增噪略高于3dB' : '增噪略低于3dB';
  }
  return [Math.sqrt(2*off).toFixed(3), Math.sqrt(2*on).toFixed(3), change];
}

// Independently test both phase extremes on a 0.25 cm grid, including
// the node. If a lower level was chosen, one step higher must fail.
function checkGain(f, node, mode, radius, lag, gain) {
  if (mode === 'fixed') return assert.equal(gain,0.75);
  const ratio = mode === 'strict' ? 1 : 10**0.3;
  let tight = gain === 0.75;
  function exceeds(x, angle, g) {
    const {off, on} = powers(f,node,x,g,angle);
    return on > ratio*off + 1e-13;
  }
  for (let x=-radius; x<=radius; x+=0.25) {
    for (const d of [-lag,lag]) {
      assert(!exceeds(x,d,gain), 'limit exceeded at '+x+' cm');
      tight ||= exceeds(x,d,gain+0.001);
    }
  }
  assert(tight, 'a higher gain still meets the limit');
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

  async function check(f, node, position, mode='fixed', radius=20, lag=0) {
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
        limits:['#fixed','#strict','#allow'].map(id => get(id).getAttribute('aria-pressed')),
        gain:get('#gain').innerText, radius:get('#radius').valueAsNumber, lag:get('#lag').valueAsNumber,
        extent:get('#extent').innerText, degrees:get('#degrees').innerText,
        inside:get('#within').innerText, band:get('#plot .range').getBoundingClientRect().width,
        widthPlot:get('#plot').clientWidth, ear:get('#ear').innerText.replace(/\s/g,''),
        f:get('#freq').valueAsNumber, position:get('#position').valueAsNumber,
        node:get('#node').disabled ? 0 : get('#node').valueAsNumber,
        readings:['tr#PL','tr#P0','tr#PR','#selected'].map(read)
      };
    });
    const {band, widthPlot, ...data} = actual;
    assert(Math.abs(band-(widthPlot-60)*radius/40) < .1);
    const gain=Number(data.gain);
    assert(gain>=0 && gain<=.75);
    checkGain(f,node,mode,radius,lag,gain);
    assert.deepEqual(data, {
      width, overflow:false, modes:[node === 0,node < 0,node > 0].map(String),
      f, position, node:Math.abs(node),
      limits:['fixed','strict','allow'].map(name => String(mode===name)),
      gain:gain.toFixed(3), radius, lag, extent:radius+' cm', degrees:lag+'°',
      inside:Math.abs(position)<=radius?'范围内':'范围外',
      ear:'耳位'+expected(f,node,0,gain,lag)[2],
      readings:[-20,0,20,position].map(x => expected(f,node,x,gain,lag))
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

  // Near a node the longer descriptions should not displace the
  // buttons or the slider being adjusted on a phone.
  const layout = () => page.evaluate(() => ['fixed','radius','lag'].map(id =>
    document.getElementById(id).getBoundingClientRect().top + scrollY));
  const start = await layout();
  await page.fill('#position','25');
  await check(93,25,25);
  await page.fill('#radius','25');
  await check(93,25,25,'fixed',25);
  if (mobile) assert.deepEqual(await layout(),start);
  await activate('#reset');
  await activate('#strict');
  await check(93,25,20,'strict');
  assert.equal(await page.innerText('#gain'),'0.437');
  await page.press('#position','ArrowRight');
  await check(93,25,21,'strict');
  assert.match(await page.innerText('#selected'),/增噪 3\.41 dB/);
  await activate('#allow');
  await check(93,25,21,'allow');
  assert.equal(await page.innerText('#gain'),'0.527');
  assert.match(await page.innerText('#edge'),/右侧边界增噪 2\.97 dB/);
  await page.fill('#lag','15');
  await check(93,25,21,'allow',20,15);
  await activate('#left');
  await activate('#PL button');
  await check(93,-25,-20,'allow',20,15);
  await page.fill('#radius','25');
  await page.fill('#position','-25');
  await check(93,-25,-25,'allow',25,15);
  assert.match(await page.innerText('#edge'),/归零/);
  assert.equal(await page.locator('#plot polygon').count(),0);
  await activate('#fixed');
  await check(93,-25,-25,'fixed',25,15);
  await activate('#strict');
  await page.press('#radius','End');
  await page.press('#lag','End');
  await check(93,-25,-25,'strict',40,30);
  await page.press('#freq','End');
  await page.press('#node','End');
  await page.press('#radius','ArrowLeft');
  await check(110,-40,-25,'strict',39,30);
  await page.press('#radius','End');
  await activate('#plane');
  await check(110,0,-25,'strict',40,30);
  await activate('#right');
  await activate('#f93');
  await page.fill('#node','25');
  await page.press('#radius','Home');
  await check(93,25,-25,'strict',0,30);
  assert.match(await page.innerText('#coverage'),/范围外/);

  // A near-zero improvement and a 2.999 dB rise have distinct labels.
  await page.press('#freq','Home');
  await page.fill('#node','16');
  await page.fill('#radius','10');
  await page.fill('#position','10');
  await check(90,16,10,'strict',10,30);
  assert.match(await page.innerText('#edge'),/降噪 <0\.01 dB/);
  await activate('#allow');
  await page.press('#node','Home');
  await page.press('#lag','Home');
  await page.press('#lag','ArrowRight');
  await page.press('#radius','ArrowRight');
  await page.press('#position','ArrowRight');
  await check(90,15,11,'allow',11,1);
  assert.match(await page.innerText('#edge'),/略低于 3 dB/);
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
