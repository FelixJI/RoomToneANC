const assert = require('node:assert/strict');
const path = require('node:path');
const {pathToFileURL} = require('node:url');
const {chromium} = require('playwright-core');

const url = pathToFileURL(path.resolve('tools/room.html')).href;

// Independently superpose the eight reflected waves at the observation point.
function amplitude([i,j,k],x,y,z) {
  let p = 0;
  for (const a of [-i,i]) for (const b of [-j,j]) for (const c of [-k,k]) {
    p += Math.cos(Math.PI*(a*x + b*y + c*z));
  }
  return 100*Math.abs(p/8);
}

async function pixel(page,x,y) {
  return page.locator('#plan').evaluate((canvas,[u,v])=>{
    const ctx = canvas.getContext('2d');
    const sample = ctx.getImageData(Math.floor(canvas.width*u),Math.floor(canvas.height*v),1,1);
    return [...sample.data];
  },[x,y]);
}

async function replay(browser,width) {
  const touch = width === 320;
  const page = await browser.newPage({offline:true, serviceWorkers:'block',
    viewport:{width,height:840}, hasTouch:touch, isMobile:touch});
  page.setDefaultTimeout(8000);
  const errors = [];
  page.on('pageerror', error=>errors.push(error.message));
  page.on('request', request=>{if (request.url() !== url) errors.push(request.url())});
  page.on('websocket', socket=>errors.push(socket.url()));
  page.on('console', event=>{if (event.type()==='error') errors.push(event.text())});
  await page.addInitScript(()=>{
    for (const [obj,keys] of [[navigator,['mediaDevices','usb','serial','bluetooth']],
      [window,['localStorage','sessionStorage','indexedDB','AudioContext','Audio']]]) {
      for (const key of keys) Object.defineProperty(obj,key,{
        get() {console.error('Unexpected access to '+key); throw new Error(key)}
      });
    }
  });
  await page.goto(url);
  const activate = selector=>touch ? page.tap(selector) : page.click(selector);
  const modes = page.locator('#patterns input');
  const chosen = ()=>page.inputValue('#patterns input:checked');
  const level = id=>page.innerText('#'+id);

  const plan = page.locator('#plan');
  const hz = ()=>page.locator('#patterns b').allTextContents();
  const inputs = async values=>{
    for (const [key,val] of Object.entries(values)) await page.fill('#'+key,String(val));
  };
  const readings = ()=>Promise.all(['west','at','east'].map(level));
  const status = ()=>page.getByRole('status').textContent();
  const layout = async()=>{
    assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth),width);
    const box = await plan.boundingBox();
    const ratio = Number(await page.inputValue('#length'))/Number(await page.inputValue('#width'));
    assert(Math.abs(box.width-ratio*box.height)<.3);
    assert(box.height<=391);
  };
  const empty = async pattern=>{
    assert.equal(await modes.count(),0);
    assert.match(await status(),pattern);
    assert.equal(await page.isVisible('#empty'),true);
    assert.equal(await plan.isVisible(),false);
    assert.equal(await page.getByRole('slider').count(),0);
    assert.equal(await plan.getAttribute('aria-label'),null);
    assert.deepEqual(await readings(),['','','']);
  };

  await layout();
  assert.equal(await page.getByRole('radiogroup',{name:'选择房间模态'}).count(),1);
  assert.equal(await page.getByRole('slider').count(),3);
  assert.deepEqual(await hz(),['92.95 Hz','94.85 Hz','99.71 Hz','105.48 Hz']);
  assert.deepEqual(await readings(),['33.4%','0%','33.4%']);
  assert.equal(await page.getAttribute('#x','aria-valuetext'),'25% · 0.9225 m');
  await inputs({tone:99.6});
  assert.equal(await chosen(),'0,2,0');
  assert.deepEqual(await hz(),['99.71 Hz','94.85 Hz','105.48 Hz','92.95 Hz']);
  assert.match(await status(),/99\.71 Hz.*\+0\.11 Hz.*当前 100%/);
  await inputs({tone:99.709});
  assert.match(await status(),/99\.71 Hz.*高 <0\.01 Hz/);
  await inputs({tone:99.710});
  assert.match(await status(),/99\.71 Hz.*低 <0\.01 Hz/);

  // The two axial modes have the same frequency but perpendicular nodes.
  await activate('#twins');
  assert.equal(await modes.count(),3);
  assert.equal(await chosen(),'2,0,0');
  assert.match(await level('selectedHz'),/^100\.00 Hz$/);
  assert.equal(await level('at'),'0%');
  assert((await pixel(page,.22,.5))[0]>170);
  await page.press('#patterns input:checked','ArrowDown');
  assert.equal(await chosen(),'0,2,0');
  assert.equal(await level('selectedHz'),'100.00 Hz');
  assert.equal(await level('at'),'100%');
  assert.equal(await level('west'),'100%');
  assert.equal(await level('east'),'100%');
  assert((await pixel(page,.22,.5))[0]<20);
  assert.match(await status(),/沿宽 .*长 25%，宽 50%/);
  if (touch) assert.equal(await level('live'),'测点 100%');

  // The horizontal slice through the middle floor height is a node for all k=1 modes.
  // See the 5 x 4 x 2.6 m empty room table linked in docs/resonance.md.
  await activate('#layer');
  assert.deepEqual((await hz()).sort(),['102.90 Hz','104.38 Hz','108.18 Hz','109.81 Hz','92.36 Hz','95.17 Hz']);
  assert.equal(await chosen(),'2,0,1');
  assert.match(await plan.getAttribute('aria-label'),/离地 1\.300 m。此层峰值 0%/);
  assert.deepEqual(await readings(),['0%','0%','0%']);
  assert.equal(await page.isVisible('#plane'),true);
  const pale = await pixel(page,.11,.15);
  assert.deepEqual(pale,await pixel(page,.5,.7));
  assert(pale[0]>245 && pale[3]===255);
  await page.press('#z','Home');
  assert.equal(await level('at'),'100%');
  assert.equal(await page.isVisible('#plane'),false);
  const peak = await pixel(page,.5,.7);
  await inputs({z:33});
  const halfway = await pixel(page,.5,.7);
  assert(peak[0]+40<halfway[0] && halfway[0]+40<pale[0],'use the same reference across heights');
  assert.equal(await level('at'),'50.9%');

  // Touch/click a true off-center location, then step vertically by keyboard.
  const box = await plan.boundingBox();
  const options = {position:{x:box.width*.31,y:box.height*.23}};
  if (touch) await plan.tap(options);
  else await plan.click(options);
  const x = Number(await page.inputValue('#x')), y = Number(await page.inputValue('#y'));
  assert(Math.abs(x-31)<=1 && Math.abs(y-77)<=1);
  await page.press('#y','ArrowUp');
  assert.equal(Number(await page.inputValue('#y')),y+1);
  for (const mode of ['2,0,1','1,2,0','2,1,1','0,2,1','2,2,0','3,0,0']) {
    await activate('#patterns input[value="'+mode+'"]');
    const values = await readings();
    for (const [n,dx] of [-.2,0,.2].entries()) {
      const expected = amplitude(mode.split(',').map(Number),x/100+dx/5,(y+1)/100,.33);
      assert(Math.abs(parseFloat(values[n])-expected)<.051,mode+' '+values[n]+' vs '+expected);
    }
  }
  await page.press('#x','Home');
  assert.equal(await level('west'),'超出房间');
  assert.equal(await page.isVisible('#wPin'),false);
  await inputs({x:4});
  assert.equal(await level('west'),'100%'); // left neighbor exactly on the wall
  await inputs({x:96});
  assert.equal(await level('east'),'100%');
  await page.press('#x','End');
  assert.equal(await level('east'),'超出房间');
  assert.match(await status(),/右 20 厘米 超出房间/);

  // Neither near-nodes nor near-peaks should be rounded to exact extrema.
  await activate('#near');
  await inputs({x:45});
  assert.equal(await level('east'),'>99.9%');
  await activate('#patterns input[value="1,1,1"]');
  await inputs({x:49,y:49,z:0});
  assert.equal(await level('at'),'<0.1%');

  // Frequencies on opposite sides of the cutoff appear identical to two decimals.
  for (const [length,w,tone,mode,inside] of [
    [3.82,4.12,90,'1,1,1',false], [3.78,4.17,90,'1,1,1',true],
    [3.12,3.60,110,'1,2,0',true], [3.36,3.52,110,'1,2,0',false],
  ]) {
    await inputs({length,width:w,tone});
    assert.equal(await page.locator('#patterns input[value="'+mode+'"]').count(),Number(inside));
    if (inside) {
      assert.equal(await chosen(),mode);
      assert.equal(await level('selectedHz'),tone+'.00 Hz');
    }
  }
  await inputs({length:12,width:12,height:6});
  await layout();
  assert.equal(await modes.count(),73);
  assert.equal(await page.isVisible('#more'),true);
  const last = await modes.last().inputValue();
  await modes.last().click();
  assert.equal(await chosen(),last);
  assert.match(await level('help'),/只标当前点/);
  await inputs({width:1});
  await layout();
  await inputs({width:12,length:1});
  await layout();

  await inputs({width:1,height:3.43});
  assert.equal(await chosen(),'0,0,2');
  assert.match(await level('cue'),/本层各处/);
  assert.equal(await page.isVisible('#more'),false);
  await inputs({length:2,width:2,height:2});
  await empty(/没有匹配.*仍可能/);
  for (const invalid of [{length:''},{width:12.01},{height:6.01},{height:0},{length:2.001},
    {tone:89.999},{tone:110.001},{tone:93.0001}]) {
    await activate('#reset');
    assert.equal(await level('selectedHz'),'92.95 Hz');
    await inputs(invalid);
    await empty(/请核对/);
  }
  await activate('#reset');
  await layout();
  assert.deepEqual(await readings(),['33.4%','0%','33.4%']);

  assert.deepEqual(errors,[]);
  await page.close();
  console.log(width,'房间模态和测点复核通过');
}

(async()=>{
  const browser = await chromium.launch({headless:true,executablePath:process.env.CHROME_BIN});
  try {
    for (const width of [1280,320]) await replay(browser,width);
  } finally {await browser.close()}
})().catch(error=>{console.error(error);process.exitCode=1});
