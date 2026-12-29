const assert = require('node:assert/strict');
const path = require('node:path');
const {pathToFileURL} = require('node:url');
const {chromium} = require('playwright-core');

const url = pathToFileURL(path.resolve('tools/hum.html')).href;
const sine = (hz,t,phase=0) => .1*Math.sin(2*Math.PI*hz*t+phase);

// Independent integer samples, including both rails and odd-length RIFF chunks.
function chunk(id, body) {
  const head = Buffer.alloc(8);
  head.write(id);
  head.writeUInt32LE(body.length,4);
  return Buffer.concat([head,body,Buffer.alloc(body.length%2)]);
}

function wave(signal,{rate=16000,bits=16,channels=1,seconds=6,extended=false}={}) {
  const bytes = bits/8, align = bytes*channels, scale = 2**(bits-1);
  const fmt = Buffer.alloc(extended?40:16);
  fmt.writeUInt16LE(extended?0xfffe:1);
  fmt.writeUInt16LE(channels,2);
  fmt.writeUInt32LE(rate,4);
  fmt.writeUInt32LE(rate*align,8);
  fmt.writeUInt16LE(align,12);
  fmt.writeUInt16LE(bits,14);
  if (extended) {
    fmt.writeUInt16LE(22,16);
    fmt.writeUInt16LE(bits,18);
    fmt.writeUInt32LE(channels===1?4:3,20);
    Buffer.from('0100000000001000800000aa00389b71','hex').copy(fmt,24);
  }
  const frames = Math.round(seconds*rate), pcm = Buffer.alloc(frames*align);
  for (let i=0; i<frames; ++i) for (let channel=0; channel<channels; ++channel) {
    const sample = Math.round(scale*signal(i/rate,channel));
    pcm.writeIntLE(Math.max(-scale,Math.min(scale-1,sample)),i*align+channel*bytes,bytes);
  }
  return chunk('RIFF',Buffer.concat([Buffer.from('WAVE'),chunk('fmt ',fmt),
    chunk('JUNK',Buffer.from('xyz')),chunk('data',pcm)]));
}

async function replay(browser,width) {
  const mobile = width<500, errors = [];
  const page = await browser.newPage({viewport:{width,height:800},hasTouch:mobile,
    isMobile:mobile,offline:true,serviceWorkers:'block'});
  page.setDefaultTimeout(8000);
  page.on('pageerror',error => errors.push(error.message));
  page.on('websocket',socket => errors.push(socket.url()));
  page.on('console',message => {if (message.type()==='error') errors.push(message.text());});
  await page.context().route('**/*',route => {
    if (route.request().url()===url) return route.continue();
    errors.push(route.request().url());
    return route.abort();
  });
  await page.addInitScript(() => {
    for (const [obj,keys] of [[navigator,['mediaDevices','usb','serial','bluetooth']],
        [window,['localStorage','sessionStorage','indexedDB','AudioContext','Audio']]]) {
      for (const key of keys) Object.defineProperty(obj,key,{
        get(){console.error('Unexpected access to '+key); throw new Error(key);}
      });
    }
    const slice = File.prototype.slice;
    window.reads = [];
    File.prototype.slice = function(start,end) {
      window.reads.push([start,end]);
      const data = slice.call(this,start,end);
      if (window.pauseRead && data.size>10000) {
        window.pauseRead = false;
        data.arrayBuffer = async () => {
          const bytes = await Blob.prototype.arrayBuffer.call(data);
          return new Promise((resolve,reject) => {
            window.finishRead = fail => {
              window.finishRead = null;
              delete document.documentElement.dataset.pending;
              if (fail) reject(new Error('stale'));
              else resolve(bytes);
            };
            document.documentElement.dataset.pending = 'true';
          });
        };
      }
      return data;
    };
  });
  await page.goto(url);
  const activate = selector => mobile ? page.tap(selector) : page.press(selector,'Enter');
  const choose = async buffer => {
    const event = page.waitForEvent('filechooser');
    await activate('#choose');
    await (await event).setFiles({name:'private-sample.wav',mimeType:'audio/wav',buffer});
  };
  async function reading() {
    await page.locator('#result:not([hidden]), #notice[data-error=true]:not([hidden])').waitFor();
    const r = await page.evaluate(() => {
      const get = sel => document.querySelector(sel);
      return {
        kind:get('#result').dataset.kind, metric:get('#metric').textContent,
        detail:get('#detail').textContent, message:get('#notice').textContent,
        span:get('#span').textContent, source:get('#source').textContent,
        spoken:get('#spoken').textContent, caption:get('#spectrum').getAttribute('aria-label'),
        labels:[...document.querySelectorAll('#spectrum text')].map(e=>e.textContent),
        parts:[...document.querySelectorAll('#parts dd')].map(e=>e.textContent),
        dots:[...document.querySelectorAll('#spectrum circle')].map(e=>e.cx.baseVal.value),
        overflow:document.documentElement.scrollWidth>innerWidth,
        private:document.body.textContent.includes('private-sample.wav')
      };
    });
    assert(!r.overflow && !r.private);
    assert.deepEqual(errors,[]);
    return r;
  }
  function checkPeaks(r,first,second) {
    assert.equal(r.kind,second?'pair':'repeat',JSON.stringify(r));
    const observed = r.metric.match(/[\d.]+/g).map(Number);
    const expected = second?[first,second]:[first];
    assert.equal(observed.length,expected.length);
    expected.forEach((hz,i) => assert(Math.abs(observed[i]-hz)<=.05,r.metric));
    if (second) {
      assert.equal(r.detail.split(' · ')[0],'相差 '+(observed[1]-observed[0]).toFixed(2)+' Hz');
      assert(r.caption.endsWith(r.metric));
      assert(r.spoken.includes(r.metric) && r.spoken.includes(r.detail));
      for (const peak of observed) assert(r.labels.includes(peak.toFixed(2)));
      const period = Number(r.detail.match(/([\d.]+) 秒一轮/)[1]);
      assert(Math.abs(period*(second-first)-1)<=.05,r.detail);
      assert(r.dots[1]-r.dots[0]>=10,JSON.stringify(r.dots));
    } else {
      for (const part of r.parts) assert(Math.abs(parseFloat(part)-first)<=.05,part);
    }
  }
  function checkError(r,pattern) {
    assert.match(r.message,pattern);
    assert.deepEqual([r.kind,r.metric,r.dots,r.parts],[undefined,'',[],['','','']]);
  }
  const demo = async name => {
    const selector = '[data-example="'+name+'"]';
    await activate(selector);
    const r = await reading();
    assert.equal(await page.getAttribute(selector,'aria-pressed'),'true');
    assert(await page.isHidden('#filebar'));
    assert.match(r.source,/合成/);
    return r;
  };

  checkPeaks(await reading(),93,94);
  checkPeaks(await demo('near'),99.6,100);
  await activate('#zoom');
  assert.match(await page.getAttribute('#spectrum','aria-label'),/86 到 114/);
  await activate('#zoom');
  checkPeaks(await reading(),99.6,100);
  checkPeaks(await demo('single'),99.6);
  assert.equal((await demo('am')).kind,'unsure');

  const stereo = wave((t,ch) => {
    if (t<6) return (ch?-1:1)*sine(93,t);
    return ch && t===6 ? 1 : sine(110,t);
  },{rate:44100,bits:24,channels:2,extended:true,seconds:12});
  await choose(stereo);
  let r = await reading();
  checkPeaks(r,93);
  assert.match(r.source,/左声道/);
  assert.equal(r.span,'0.000 – 6.000 秒');
  assert.equal(await page.locator('[aria-pressed=true]').count(),0);
  assert(await page.isDisabled('#prev'));
  // Do not read JUNK contents, the second half or a complete copy of the file.
  const pcm = stereo.indexOf('data')+8;
  assert.deepEqual(await page.evaluate(()=>window.reads),[
    [0,12],[12,20],[20,60],[60,68],[72,80],[pcm,pcm+6*44100*6]
  ]);
  await page.selectOption('#channel','1');
  r = await reading();
  checkPeaks(r,93);
  assert.match(r.source,/右声道/);
  await activate('#next');
  r = await reading();
  checkError(r,/削波/);
  assert.equal(r.span,'6.000 – 12.000 秒');
  assert(await page.isDisabled('#next'));
  await page.selectOption('#channel','0');
  checkPeaks(await reading(),110);
  await activate('#prev');
  checkPeaks(await reading(),93);
  await activate('#clear');
  assert(await page.isHidden('#filebar'));
  assert.equal(await page.evaluate(()=>document.activeElement.id),'choose');
  assert.equal(await page.textContent('#spoken'),'');
  assert.equal(await page.textContent('#metric'),'');
  checkPeaks(await demo('fan'),93,94);

  // The last window starts off the 100 ms grid. Preserve the file phase.
  await choose(wave((t,ch)=>ch || t<6.13 ? 0 : sine(99.6,t,.95)+sine(100,t,2.5),
    {rate:32000,bits:24,channels:2,seconds:12.13}));
  assert.equal((await reading()).kind,'none');
  await page.press('#position','End');
  r = await reading();
  assert.equal(r.span,'6.130 – 12.130 秒');
  assert.equal(r.metric,'99.60 / 100.00 Hz');
  assert.equal(r.detail,'相差 0.40 Hz · 约 2.50 秒一轮');
  checkPeaks(r,99.6,100);
  await page.selectOption('#channel','1');
  assert.equal((await reading()).kind,'none');
  await activate('#clear');

  if (!mobile) {
    // Rounded endpoints differ by 0.39 Hz. Power varies at about 0.397 Hz.
    await choose(wave(t=>.098*Math.cos(2*Math.PI*90.037*t+1.137)+
                        .069*Math.cos(2*Math.PI*90.434*t+2.4),{rate:12000}));
    r = await reading();
    assert.equal(r.metric,'90.04 / 90.43 Hz');
    assert.equal(r.detail,'相差 0.39 Hz · 约 2.53 秒一轮');
    checkPeaks(r,90.037,90.434);

    await choose(wave(t=>sine(99.6,t),{rate:48000,seconds:6.25}));
    checkPeaks(await reading(),99.6);
    assert(await page.isHidden('#channel'));
    await page.press('#position','ArrowRight');
    assert.equal((await reading()).span,'0.100 – 6.100 秒');
    await page.press('#position','End');
    assert.equal((await reading()).span,'0.250 – 6.250 秒');
    assert.deepEqual(await page.evaluate(()=>window.reads.at(-1)),[56+24000,56+600000]);

    // One extra 24-bit frame needs padding. The two end positions are distinct.
    await choose(wave(t=>sine(93,t),{rate:48000,bits:24,seconds:6+1/48000}));
    checkPeaks(await reading(),93);
    await activate('#next');
    assert.equal((await reading()).span,'0.00002 – 6.00002 秒');
    await activate('#prev');
    assert.equal((await reading()).span,'0.000 – 6.000 秒');
    for (const hz of [90,93.05,110]) {
      await choose(wave(t=>sine(hz,t),{bits:24}));
      checkPeaks(await reading(),hz);
      assert(await page.isHidden('#position'));
    }
    // The raw interpolation pulls both outer peaks into the target band.
    for (const lo of [89.989,90,109.6,109.611]) {
      await choose(wave(t=>.1*(Math.cos(2*Math.PI*lo*t)+Math.cos(2*Math.PI*(lo+.4)*t+5.2)),
        {rate:8000}));
      r = await reading();
      if (lo<90 || lo>109.6) assert.equal(r.kind,'unsure');
      else checkPeaks(r,lo,lo+.4);
    }
    let seed=621;
    const noise = () => ((seed=(Math.imul(seed,1664525)+1013904223)>>>0)/2**31-1)*.03;
    for (const [lo,hi,rate,bits] of [[93,94,16000,16],[99.6,100,48000,24]]) {
      for (const phase of [0,1.4,3.1]) {
        await choose(wave(t=>sine(lo,t)+sine(hi,t,phase)+noise(),{rate,bits}));
        checkPeaks(await reading(),lo,hi);
      }
    }
    for (const [name,fn,rate] of [
      ['silence',()=>0],['noise',noise],['off band',t=>sine(110.25,t)],
      ['alias',t=>sine(1907,t)],['alias 48k',t=>sine(15907,t),48000],
      ['AM',t=>sine(99.6,t)*(1+.8*Math.sin(2*Math.PI*.4*t))],
      ['overlap',t=>sine(93,t)+sine(93.3,t)],
      // Raw peaks 0.382 Hz apart and 0.37 Hz power pass. Refined gap is below 0.37.
      ['edge',t=>.1*(Math.cos(2*Math.PI*91.15*t+.35)+Math.cos(2*Math.PI*91.518*t+2)),8000],
      ['third peak',t=>sine(93,t)+sine(94,t)+sine(95,t)],
      ['drift',t=>sine(93+t/30,t)],['gap',t=>t<2?0:sine(93,t)],
      ['sequential',t=>sine(t<3?93:94,t)]
    ]) {
      await choose(wave(fn,{rate}));
      const uncertain = await reading();
      assert(['none','unsure'].includes(uncertain.kind),name+JSON.stringify(uncertain));
      assert.doesNotMatch(uncertain.detail,/秒一轮/);
      assert(await page.isHidden('#zoom'));
    }

    // At 20 Hz separation, the 100 ms power check alone misses the rival.
    for (const [outside,inside] of [[88,93],[86,106],[114,94],[86.01,106],[113.99,94]]) {
      await choose(wave(t=>2*sine(outside,t)+sine(inside,t)));
      const refused = await reading();
      assert.equal(refused.kind,'none',JSON.stringify(refused));
      assert.deepEqual(refused.parts,Array(3).fill('无明确候选'));
      assert(await page.isVisible('#spectrum path'));
      assert.equal(await page.locator('#trend path').count(),0);
    }

    const ok = wave(t=>sine(93,t));
    function corrupt(offset,value) {
      const b = Buffer.from(ok);
      b.writeUInt32LE(value,offset);
      return b;
    }
    for (const invalid of [
      ok.subarray(0,9), ok.subarray(0,-2), corrupt(8,0), corrupt(20,0x10003),
      corrupt(28,0), corrupt(32,0x100004), corrupt(40,0xffffffff),
      corrupt(52,ok.length-57), // odd data size has padding but not a whole frame
      chunk('RIFF',Buffer.concat([ok.subarray(8),chunk('data',Buffer.alloc(0))])),
      chunk('RIFF',Buffer.concat([ok.subarray(8),ok.subarray(12,36)]))
    ]) {
      await choose(invalid);
      checkError(await reading(),/完整|PCM/);
      assert(await page.isHidden('#filebar'));
    }
    await choose(wave(()=>0,{seconds:5.999}));
    checkError(await reading(),/不足/);
    await choose(wave(t=>t===0?-1:sine(93,t)));
    checkError(await reading(),/削波/);

    // A pending old success or failure must not overwrite a newer selection.
    for (const action of ['replace','demo','clear']) {
      await page.evaluate(()=>{window.pauseRead=true;});
      await choose(ok);
      await page.locator('html[data-pending]').waitFor();
      assert(await page.isHidden('#result'));
      if (action==='replace') {
        await choose(ok.subarray(0,-1));
        checkError(await reading(),/不完整/);
      } else if (action==='demo') checkPeaks(await demo('single'),99.6);
      else await activate('#clear');
      await page.evaluate(async fail=>{
        window.finishRead(fail);
        await new Promise(requestAnimationFrame);
      },action==='demo');
      if (action==='replace') checkError(await reading(),/不完整/);
      else if (action==='demo') checkPeaks(await reading(),99.6);
      else assert.match(await page.textContent('#notice'),/已清除/);
      assert(await page.isHidden('#filebar'));
    }
  }
  assert.deepEqual(errors,[]);
  await page.close();
}

(async () => {
  const browser = await chromium.launch({executablePath:process.env.CHROME_BIN,headless:true});
  try {
    for (const width of [1280,320]) await replay(browser,width);
    console.log('Offline WAV, spectral and power checks passed on desktop and touch.');
  } finally { await browser.close(); }
})().catch(error=>{console.error(error);process.exitCode=1;});
