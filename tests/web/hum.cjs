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
        companions:[...document.querySelectorAll('#companions dl div')].map(row=>
          [...row.children].map(e=>e.textContent)),
        dots:[...document.querySelectorAll('#spectrum circle')].map(e=>e.cx.baseVal.value),
        overflow:document.documentElement.scrollWidth>innerWidth,
        private:document.body.textContent.includes('private-sample.wav')
      };
    });
    if (r.kind!=='repeat') {
      assert.deepEqual(r.companions,[]);
      assert.doesNotMatch(r.spoken,/半频附近|二倍频附近/);
    }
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
  function checkCompanions(r,half,twice) {
    assert.equal(r.kind,'repeat');
    assert.match(r.spoken,/图外伴随峰.*相对主峰/);
    assert.deepEqual(r.companions.map(c=>c[0]),['半频附近','二倍频附近']);
    for (const [i,[label,value]] of r.companions.entries()) {
      assert(r.spoken.includes(label+' '+value),r.spoken);
      const expected = i ? twice : half;
      if (!expected) {
        assert.equal(value,'未见匹配峰');
        continue;
      }
      const match = value.match(/^([\d.]+) Hz · ([−+]?[\d.]+) dB$/);
      assert(match && !value.includes('−0.0 dB'),value);
      assert(Math.abs(Number(match[1])-expected[0])<=.02,value);
      const db = Number(match[2].replace('−','-'));
      assert(Math.abs(db-20*Math.log10(expected[1]))<=.2,value);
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
  const related = await demo('related');
  checkPeaks(related,99.6);
  checkCompanions(related,[49.8,.25],[199.2,.05]);
  await activate('#zoom');
  assert.match(await page.getAttribute('#spectrum','aria-label'),/86 到 114/);
  checkCompanions(await reading(),[49.8,.25],[199.2,.05]);
  const shifted = await demo('offset');
  checkPeaks(shifted,99.6);
  checkCompanions(shifted);
  assert.equal((await demo('am')).kind,'unsure');

  // The right channel alone has companions, and only in the first window.
  const layered = wave((t,ch)=>sine(93,t,.48)+(ch && t<6 ? .25*sine(46.5,t,.2)+.05*sine(186,t,1.4) : 0),
    {rate:48000,bits:24,extended:true,channels:2,seconds:12});
  await choose(layered);
  checkCompanions(await reading());
  await page.selectOption('#channel','1');
  const both = await reading();
  checkPeaks(both,93);
  checkCompanions(both,[46.5,.25],[186,.05]);
  assert.match(both.spoken,/半频附近.*46\.50 Hz.*−12\.0 dB.*二倍频附近.*186\.00 Hz.*−26\.0 dB/);
  await activate('#next');
  checkCompanions(await reading());
  await activate('#prev');
  checkCompanions(await reading(),[46.5,.25],[186,.05]);
  const firstFrame = layered.indexOf('data')+8, partBytes = 6*48000*6;
  const companionReads = await page.evaluate(()=>window.reads.filter(([a,b])=>b-a>10000));
  const firstPart = [firstFrame,firstFrame+partBytes];
  assert.deepEqual(companionReads,[firstPart,firstPart,[firstFrame+partBytes,firstFrame+2*partBytes],firstPart]);
  await activate('#clear');
  await page.evaluate(()=>{window.reads=[];});
  assert.equal(await page.textContent('#companions'),'');
  assert.equal(await page.textContent('#spoken'),'');

  // A quiet first view should not require paging through the whole recording.
  let seed=119211;
  function intermittent(t){
    seed=(Math.imul(seed,1664525)+1013904223)>>>0;
    const air = .003*(seed/2147483648-1) + .08*sine(140,t);
    const pulse = t>=27.4 && t<27.7 ? .8*sine(176,t) : 0;
    const tone = t>=63.4 && t<81.4 ? sine(93,t)
               : t>=124 && t<135 ? .8*(sine(93,t)+sine(94,t))
               : t>=168.8 ? .55*sine(99.6,t) : 0;
    return air+tone+pulse;
  }
  const buffer = wave(intermittent,{seconds:180});
  const pcmReads = () => page.evaluate(()=>window.reads.filter(([a,b])=>b-a>10000));
  const matches = page.locator('#matches button');
  async function locate() {
    await page.evaluate(()=>{window.reads=[];});
    await activate('#find');
    await page.locator('#findProgress').waitFor({state:'hidden',timeout:20000});
    return page.textContent('#findStatus');
  }
  const slots = (offset,bytes,count)=>Array.from({length:count},(_,i)=>
    [offset+i*bytes,offset+(i+1)*bytes]);
  await choose(buffer);
  const base = buffer.indexOf('data')+8;
  assert.equal((await reading()).kind,'none');
  assert.deepEqual(await pcmReads(),[[base,base+192000]]);
  assert.match(await page.textContent('#findSpan'),/单声道.*0–180 秒/);
  await locate();
  assert.deepEqual(await pcmReads(),slots(base,64000,90));
  assert.equal((await reading()).kind,'none');
  assert.equal(await matches.count(),3);
  for (const [i,begin,end,at,first,second] of [[0,62,82,69,93],[1,124,136,127,93,94],[2,168,180,171,99.6]]) {
    const cell = matches.nth(i);
    const label = await cell.textContent();
    assert(label.includes(begin+'–'+end+' 秒') && label.includes(at+'–'+(at+6)+' 秒'),label);
    if (mobile) await cell.tap();
    else {
      if (i) await matches.nth(i-1).focus();
      await page.keyboard.press('Tab');
      assert(await cell.evaluate(e=>e===document.activeElement));
      await page.keyboard.press('Enter');
    }
    const selected = await reading();
    checkPeaks(selected,first,second);
    assert.equal(selected.span,at+'.000 – '+(at+6)+'.000 秒');
    assert.equal(await cell.getAttribute('aria-current'),'true');
    assert.equal(await page.evaluate(()=>document.activeElement.id),'position');
    assert.deepEqual((await pcmReads()).slice(90+i),[[base+at*32000,base+(at+6)*32000]]);
  }
  await activate('#prev');
  await reading();
  assert.equal(await matches.count(),3);
  assert.equal(await page.locator('#matches [aria-current=true]').count(),0);
  await activate('#powerMode');
  assert(await page.isHidden('#finder'));
  assert.equal(await matches.count(),0);
  await activate('#toneMode');
  await reading();
  assert.equal(await page.textContent('#findStatus'),'');
  await activate('#clear');

  // Preserve a one-frame last step even when the first frame clips.
  const edge = wave(t=>t===0?-1:sine(110,t),{rate:48000,bits:24,seconds:6+1/48000});
  await choose(edge);
  checkError(await reading(),/削波/);
  assert.match(await locate(),/1 格.*削波/);
  assert.equal(await matches.count(),0);
  await page.press('#position','End');
  checkPeaks(await reading(),110);
  await locate();
  assert.match(await matches.first().textContent(),/0\.00002–6\.00002 秒/);
  await activate('#matches button');
  const lastRead = await reading();
  assert.equal(lastRead.span,'0.00002 – 6.00002 秒');
  checkPeaks(lastRead,110);
  const startByte = edge.indexOf('data')+8+3;
  assert.deepEqual(await pcmReads(),[
    ...slots(startByte,48000*6,3),[startByte,startByte+48000*18]
  ]);

  if (!mobile) {
    // An isolated hit before a clipped frame and two hits after it cannot join.
    const sides = wave((t,ch)=>ch ?
      sine(93,t)+.7*sine(100,t)+(t>=6 && t<8 ? 2*sine(114,t) : 0) :
      t===2 ? 1 : t<8 ? sine(90,t) : 0,{channels:2,rate:8000,seconds:16});
    await choose(sides);
    checkError(await reading(),/削波/);
    assert.match(await locate(),/1 格.*削波/);
    assert.equal(await matches.count(),0);
    await page.selectOption('#channel','1');
    await reading();
    assert.match(await locate(),/右声道.*0–16 秒/);
    assert.deepEqual(await matches.allTextContents(),['连续 3 格看 0–6 秒','8–16 秒看 9–15 秒']);
    await activate('#matches button:nth-child(2)');
    const multi = await reading();
    assert.equal(multi.span,'9.000 – 15.000 秒');
    assert.match(multi.source,/右声道/);
    assert.deepEqual(multi.parts,Array(3).fill('多峰待核'));
    const sideStart = sides.indexOf('data')+8;
    assert.deepEqual(await pcmReads(),[
      ...slots(sideStart,64000,8),[sideStart+32000*9,sideStart+32000*15]
    ]);
    await page.selectOption('#channel','0');
    await reading();
    assert.equal(await matches.count(),0);

    // A trailing chunk can make the file long enough for a sixth slot, but the
    // PCM payload is one frame short. Only its successor's header may be read.
    const shortPCM = wave(t=>t<6?0:sine(90,t),{seconds:12-1/8000,rate:8000});
    const withTail = chunk('RIFF',Buffer.concat([
      shortPCM.subarray(8),chunk('JUNK',Buffer.alloc(32001,0x55))
    ]));
    await page.evaluate(()=>{window.reads=[];});
    await choose(withTail);
    await reading();
    const endPCM = shortPCM.length;
    assert.deepEqual(await page.evaluate(end=>window.reads.filter(([,b])=>b>end),endPCM),
      [[endPCM,endPCM+8]]);
    assert.match(await locate(),/未找到/);
    assert.equal(await matches.count(),0);
    assert.deepEqual(await page.evaluate(()=>window.reads),slots(shortPCM.indexOf('data')+8,32000,5));
    await choose(wave(t=>t<180?0:t===186?1:sine(90,t),{seconds:190,rate:8000}));
    await reading();
    await activate('#next');
    await reading();
    assert.match(await locate(),/6–186 秒/);
    assert.deepEqual(await pcmReads(),slots(base+6*16000,32000,90));
    assert.deepEqual(await matches.allTextContents(),['连续 3 格看 180–186 秒']);

    // Simulate the previous read settling after the user has taken another action.
    const short = wave(t=>sine(93,t),{rate:8000,channels:2,seconds:8});
    await choose(short);
    await reading();
    for (const action of ['cancel','retry','retryFail','channel','seek','mode','replace','demo','clear','error']) {
      await page.evaluate(()=>{window.pauseRead=true; window.reads=[];});
      await activate('#find');
      await page.locator('html[data-pending]').waitFor();
      assert(await page.isVisible('#findProgress'));
      assert.match(await page.textContent('#find'),/取消/);
      const retry = action.startsWith('retry');
      if (action==='cancel' || retry) {
        await activate('#find');
        assert.match(await page.textContent('#findStatus'),/已取消/);
        if (retry) await locate();
      } else if (action==='channel') await page.selectOption('#channel','1');
      else if (action==='seek') await activate('#next');
      else if (action==='mode') await activate('#powerMode');
      else if (action==='replace') await choose(short);
      else if (action==='demo') await demo('fan');
      else if (action==='clear') await activate('#clear');
      if (action!=='clear') await reading();
      const count = (await pcmReads()).length;
      await page.evaluate(async fail=>{
        window.finishRead(fail);
        await new Promise(requestAnimationFrame);
      },['retryFail','mode','demo','error'].includes(action));
      assert.equal((await pcmReads()).length,count);
      assert(await page.isHidden('#findProgress'));
      assert.equal(await matches.count(),retry?1:0);
      const status = await page.textContent('#findStatus');
      if (action==='error') assert.match(status,/中断.*读取/);
      else if (action==='cancel') assert.match(status,/已取消/);
      else if (retry) assert.match(status,/找到 1 处/);
      else assert.equal(status,'');
      if (action==='mode') await activate('#toneMode');
      if (action==='demo' || action==='clear') await choose(short);
      checkPeaks(await reading(),93);
    }
    await activate('#clear');
  }
  await page.evaluate(()=>{window.reads=[];});

  const stereo = wave((t,ch) => {
    if (t<6) return (ch?-1:1)*sine(93,t);
    return ch && t===6 ? 1 : sine(110,t);
  },{rate:44100,bits:24,channels:2,extended:true,seconds:12});
  await choose(stereo);
  let r = await reading();
  checkPeaks(r,93);
  assert.match(r.source,/左声道/);
  assert.equal(r.span,'0.000 – 6.000 秒');
  assert.equal(await page.locator('[data-example][aria-pressed=true]').count(),0);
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
    // Actual offsets, not just 0.5 and 2 times the rounded main peak.
    for (const [rate,bits,f,half,twice] of [
      [8000,16,90,[45,1.25]], [12000,24,110,null,[220,.2]],
      [16000,16,99.6,[49.88,.4],[199.12,.25]],
      [22050,24,100,[50,1],[200,.3]], [24000,16,93,[46.43,.4],[186.07,.3]],
      [32000,24,94.95,null,[189.9,.3]], [44100,16,108,[54,.05]]
    ]) {
      const tone = (t,p,phase) => p ? p[1]*sine(p[0],t,phase) : 0;
      await choose(wave(t=>sine(f,t,.71)+tone(t,half,.23)+tone(t,twice,1.9),{rate,bits}));
      const read = await reading();
      checkPeaks(read,f);
      checkCompanions(read,half,twice);
    }
    // Reject a misleading 2x independently of the good half-frequency.
    for (const other of [
      t=>.03*sine(186,t), t=>.4*sine(186.15,t),
      t=>.4*sine(186,t)+.25*sine(187,t),
      t=>.25*sine(186,t)*(t<2 ? .45 : 1),
      t=>.4*sine(186,t)*(t>=4 ? -1 : 1),
      t=>.4*sine(186,t)*Math.cos(2*Math.PI*.2*(t-3)),
      ...[0,1,2].map(k=>t=>Math.floor(t/2)===k ? 0 : .4*sine(186,t))
    ]) {
      await choose(wave(t=>sine(93,t)+.2*sine(46.5,t,.57)+other(t),{rate:8000}));
      checkCompanions(await reading(),[46.5,.2]);
    }
    // High tones would fold onto both expected peaks if decimated to 2 kHz.
    await choose(wave(t=>sine(110,t)+sine(1945,t)+sine(1780,t),{rate:48000}));
    checkCompanions(await reading());
    await choose(wave(t=>(.4+2.7*Math.sin(2*Math.PI*96*t))/32768));
    checkCompanions(await reading());
    await choose(wave(t=>sine(93,t)+sine(94,t)+.5*sine(46.5,t)+.4*sine(186,t)));
    checkPeaks(await reading(),93,94);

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
      await choose(wave(t=>sine(93,t)+.25*sine(186,t)));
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
      else if (action==='demo') checkCompanions(await reading());
      else assert.match(await page.textContent('#notice'),/已清除/);
      assert(await page.isHidden('#filebar'));
    }
  }
  await demo('related');
  await activate('#powerMode');
  assert.equal(await page.textContent('#companions'),'');
  // The same recording can get quieter in the chosen band and louder overall.
  async function comparison() {
    await page.locator('#comparison:not([hidden]), #notice[data-error=true]:not([hidden])').waitFor();
    const result = await page.evaluate(() => ({
      labels:[...document.querySelectorAll('#bands h3')].map(e=>e.textContent),
      changes:[...document.querySelectorAll('#bands strong')].map(e=>e.textContent),
      rows:[...document.querySelectorAll('#comparison tr')].slice(1).map(row=>
        [...row.querySelectorAll('td')].map(e=>e.textContent)),
      positions:Array.from(document.querySelectorAll('#positions button'),el=>el.textContent),
      windows:document.querySelectorAll('#trace input').length,
      visible:!document.querySelector('#comparison').hidden,
      message:document.querySelector('#notice').textContent,
      spoken:document.querySelector('#spoken').textContent,
      warnings:document.querySelector('#warnings').textContent,
      overflow:document.documentElement.scrollWidth>innerWidth,
      private:document.body.textContent.includes('private-sample.wav')
    }));
    assert(!result.overflow && !result.private);
    assert.deepEqual(errors,[]);
    return result;
  }
  const compare = async () => { await activate('#compare'); return comparison(); };
  function changes(result,first,second) {
    assert(result.visible,JSON.stringify(result));
    assert.deepEqual(result.changes,[first,second]);
    for (const item of [first,second,...result.labels])
      assert(result.spoken.includes(item),result.spoken);
  }
  function refused(result,pattern) {
    assert(!result.visible);
    assert.match(result.message,pattern);
    assert.deepEqual([result.rows,result.spoken],[[],'']);
    assert.equal(result.windows,0);
    assert.deepEqual(result.positions,[]);
  }
  changes(await comparison(),'+6.02 dB','−4.22 dB');
  assert.equal(await page.textContent('#span4'),'中段 · 28–32 秒');
  assert.match(await page.innerText('#scan'),/九格均有/);
  await activate('[data-power="both"]');
  const stable = await comparison();
  changes(stable,'+6.02 dB','+5.31 dB');
  assert.deepEqual(stable.positions.map(p=>p.match(/[\d.]+ Hz/)?.[0]),Array(3).fill('93.00 Hz'));
  assert.doesNotMatch(stable.warnings,/频移|换峰|目标带外/);
  await activate('[data-power="shift"]');
  const shiftExample = await comparison();
  assert(Math.abs(parseFloat(shiftExample.changes[0])-30.47)<.02);
  assert.equal(shiftExample.changes[1],'+0.04 dB');
  assert.match(shiftExample.warnings,/中段.*目标带外/);
  assert(shiftExample.spoken.includes(shiftExample.warnings));
  assert.match(shiftExample.spoken,/前段.*93\.00 Hz.*中段.*95\.00 Hz.*后段.*93\.00 Hz/);
  assert(await page.isHidden('#inspect'));
  await activate('[data-power="drift"]');
  const drift = await comparison();
  changes(drift,'+3.98 dB','+3.98 dB');
  assert.match(drift.warnings,/前后.*6\.02 dB/);
  assert(drift.spoken.includes(drift.warnings));
  const cells = page.locator('#trace input');
  const selected = () => page.locator('#trace input:checked').getAttribute('aria-label');
  const pick = i => mobile ? cells.nth(i).tap() : cells.nth(i).press('Space');
  async function cleared() {
    assert.equal(await cells.count(),0);
    assert.equal(await page.textContent('#positions'),'');
    assert.equal(await page.textContent('#levels4'),'');
    assert.equal(await page.textContent('#span4'),'');
    assert.equal(await page.textContent('#scan'),'');
    assert(await page.isHidden('#inspect'));
  }
  const range = page.locator('#scan input[type=range]');
  const hold = page.locator('#scan input[type=checkbox]');
  const scan = () => page.locator('#scan [role=status]').innerText();
  const suggestions = page.locator('#scan button:visible');
  const unlock = () => mobile ? hold.tap() : hold.press('Space');
  // The steady 93 Hz line is still stronger than the short 176 Hz increase.
  await activate('[data-power="side"]');
  assert.equal((await comparison()).windows,27);
  assert.equal(await page.textContent('#span4'),'中段 · 32–36 秒');
  assert.equal(await suggestions.count(),2);
  assert.match(await scan(),/175–177 Hz.*29\.2%.*0\.0021084.*参考线 3\.1999\de-5/s);
  assert(!(await hold.isChecked()));
  await activate('#scan button:first-child');
  assert.match(await scan(),/92–94 Hz.*69\.1%/s);
  assert(await hold.isChecked());
  await activate('#focusBand');
  assert.equal(await range.inputValue(),'93');
  await activate('#scan button:nth-child(2)');
  await pick(0);
  assert.match(await scan(),/175–177 Hz.*0\.6%/s);
  assert.doesNotMatch(await scan(),/参考/);
  await unlock();
  assert.match(await scan(),/92–94 Hz.*99\.4%/s);
  await pick(15);
  assert.equal(await range.inputValue(),'176');
  if (mobile) {
    await page.tap('#scan svg');
    assert.match(await scan(),/139–141 Hz.*本格过弱.*参考线取底限/s);
    assert.doesNotMatch(await scan(),/%/);
  } else {
    for (const [key,band] of [['Home','80–82'],['End','198–200'],['ArrowLeft','197–199']]) {
      await range.press(key);
      assert.equal(await range.getAttribute('aria-valuetext'),band+' Hz');
      assert((await scan()).includes(band));
    }
  }
  assert(await hold.isChecked());
  await activate('[data-power="mix"]');
  const mix = await comparison();
  changes(mix,'+6.61 dB','+2.23 dB');
  assert.match(mix.warnings,/目标带.*中段.*5.*过弱/);
  assert.match(mix.warnings,/宽带.*26–30 秒.*前后.*高 4\.91 dB/);
  assert(mix.spoken.includes(mix.warnings));
  assert.equal(await suggestions.count(),1);
  assert(!(await hold.isChecked()));
  assert.match(await scan(),/175–177 Hz.*92\.0%/s);
  assert.equal(await cells.count(),27);
  assert.equal(await page.getAttribute('#fullBand','aria-pressed'),'true');
  assert.match(await selected(),/中段.*26–30 秒.*目标.*过弱.*宽带.*FS²/);
  assert(await page.isHidden('#inspect'));
  const sizes = await cells.evaluateAll(inputs=>inputs.map(el=>el.getBoundingClientRect().width));
  assert(Math.min(...sizes)>=24);
  await activate('#focusBand');
  assert.equal(await page.getAttribute('#focusBand','aria-pressed'),'true');
  assert.equal(await page.locator('#trace [data-weak]').count(),5);
  assert.equal(await page.textContent('#span4'),'中段 · 26–30 秒');
  assert.match(await page.textContent('#levels4'),/目标.*过弱/);
  await pick(0);
  assert.match(await selected(),/前段.*0–4 秒.*0\.004999.*FS²/);
  if (!mobile) {
    await page.keyboard.press('ArrowRight');
    assert.equal(await page.textContent('#span4'),'前段 · 2–6 秒');
    await page.keyboard.press('Tab');
    assert.equal(await page.locator('#trace :focus').count(),0);
  }
  // Left has a full-scale frame only in the gap. Right clips at the very end.
  const rate = 8000, frames = rate*20;
  const long = wave((t,ch) => {
    if ((t>=20 && t<21) || (ch && t>=61-1/rate)) return 1;
    const middle = t>=21 && t<41;
    return (middle ? .5 : 1)*sine(99.6,t)+(middle?1.6:.25)*sine(140,t,.31);
  },{rate,bits:24,channels:2,seconds:61});
  const start = long.indexOf('data')+8;
  await page.evaluate(()=>{window.reads=[];});
  await choose(long);
  await page.locator('#powerForm:visible').waitFor();
  const chunks = () => page.evaluate(()=>window.reads.filter(([a,b])=>b-a>10000));
  assert.deepEqual(await chunks(),[]);
  for (const value of ['','89.999','110.001']) {
    await page.fill('#center',value);
    refused(await compare(),/90.*110/);
  }
  await page.fill('#center','99.6');
  await page.fill('#mid','19.9');
  refused(await compare(),/重叠/);
  await page.fill('#mid','21');
  await page.fill('#post','41.1');
  refused(await compare(),/长度|超出/);
  assert.deepEqual(await chunks(),[]);
  await page.fill('#post','41');
  const local = await compare();
  changes(local,'+6.02 dB','−4.22 dB');
  assert.match(local.spoken,/左声道.*99\.6 Hz.*升高/);
  assert.match(local.spoken,/不能据此判断降噪/);
  assert.match(await scan(),/139–141 Hz.*91\.1%/s);
  await range.press('ArrowLeft');
  await pick(23);
  assert.equal(await range.inputValue(),'139');
  await unlock();
  assert.match(await scan(),/99–101 Hz/);
  assert.deepEqual(await chunks(),[0,21,41].map(t=>[start+t*rate*6,start+(t*rate+frames)*6]));
  assert.equal(local.rows.length,4);
  const expected = [[.005,.0053125],[.00125,.01405],[.005,.0053125],[.005,.0053125]];
  local.rows.forEach((row,i) => {
    assert.equal(row.length,2);
    row.forEach((value,j)=>assert(Math.abs(Number(value)/expected[i][j]-1)<.0001,value));
    assert(Number(row[0])<=Number(row[1]));
  });
  // Move just the analysis band away. The same wide-band increase must remain.
  await page.fill('#center','93');
  assert(await page.isHidden('#comparison'));
  await cleared();
  changes(await compare(),'暂不比较','−4.22 dB');
  await page.selectOption('#channel','1');
  assert(await page.isHidden('#comparison'));
  assert.equal(await page.textContent('#spoken'),'');
  refused(await compare(),/第 3 段.*41 秒.*削波/);
  await page.selectOption('#channel','0');
  await activate('#toneMode');
  assert.equal((await reading()).kind,'repeat');
  await activate('#powerMode');
  assert.equal(await page.inputValue('#post'),'41');
  assert(await page.isHidden('#comparison'));

  // A level drop and a shift look very different in the six-second view.
  // Jump from the peak hints without reading another byte until inspection.
  const moved = wave((t,ch)=>ch ? sine(t>=20&&t<40?95:93,t,.3)+.25*sine(140,t,.15)+
    .03*sine(92.5,t,.08) : sine(100,t),{rate:16000,channels:2,seconds:60});
  await choose(moved);
  await page.locator('#powerForm:visible').waitFor();
  await page.selectOption('#channel','1');
  await page.fill('#center','93');
  await page.evaluate(()=>{window.reads=[];});
  const movedPower = await compare();
  changes(movedPower,'+30.47 dB','+0.04 dB');
  assert.match(movedPower.warnings,/中段.*目标带外/);
  for (const [i,name] of [[1,'前段'],[3,'后段'],[2,'中段']]) {
    await activate('#positions button:nth-child('+i+')');
    assert.equal(await page.locator('#trace input:checked:focus').count(),1);
    assert((await selected()).startsWith(name));
  }
  assert.match(await selected(),/峰位 95\.00 Hz/);
  await activate('#focusBand');
  assert.match(await page.textContent('#levels4'),/峰位 95\.00 Hz/);
  assert.equal((await chunks()).length,3);
  await activate('#inspect');
  const inspected = await reading();
  checkPeaks(inspected,95);
  assert.match(inspected.spoken,/右声道/);
  assert.equal((await chunks()).length,4);
  assert.equal(await page.textContent('#positions'),'');
  await activate('#powerMode');
  await cleared();

  // Start in power mode so the six-second slider has no previous maximum.
  const fractions = wave((t,ch)=>sine(ch ? 93 : 100,t),{rate,channels:2,seconds:64.7});
  await choose(fractions);
  await page.locator('#powerForm:visible').waitFor();
  await page.selectOption('#channel','1');
  const times = ['0.1','21.2','44.7'];
  const fields = ['#pre','#mid','#post','#center'];
  for (const [i,s] of fields.entries()) await page.fill(s,[...times,'93.051'][i]);
  const offset = fractions.indexOf('data')+8;
  for (const [i,from,to] of [[0,.1,.1],[13,29.2,28.2],[26,60.7,58.7]]) {
    await page.evaluate(()=>{window.reads=[];});
    changes(await compare(),'0.00 dB','0.00 dB');
    await pick(i);
    assert((await selected()).includes(from+'–'+(from+4)+' 秒'));
    await activate('#fullBand');
    assert((await selected()).includes(from+'–'+(from+4)+' 秒'));
    assert.equal((await chunks()).length,3);
    await activate('#inspect');
    if (!mobile) assert(await page.locator('#position').evaluate(el=>document.activeElement===el));
    const viewed = await reading();
    checkPeaks(viewed,93);
    assert.match(viewed.spoken,/右声道/);
    const startByte = offset+Math.round(to*rate)*4;
    assert.deepEqual((await chunks()).slice(3),[[startByte,startByte+6*rate*4]]);
    assert.equal(await page.textContent('#span'),to.toFixed(3)+' – '+(to+6).toFixed(3)+' 秒');
    await activate('#powerMode');
    await cleared();
    for (const [j,s] of fields.entries())
      assert.equal(await page.inputValue(s),[...times,'93.051'][j]);
  }
  await compare();
  await page.evaluate(()=>{window.reads=[];});
  await activate('[data-power="mix"]');
  await comparison();
  assert(await page.isHidden('#inspect') && await page.isHidden('#filebar'));
  assert.deepEqual(await chunks(),[]);

  // Leave the six-second read in flight, then return to the power form.
  await choose(fractions);
  await page.locator('#powerForm:visible').waitFor();
  await page.fill('#center','100');
  changes(await compare(),'0.00 dB','0.00 dB');
  await page.evaluate(()=>{window.pauseRead=true;});
  await activate('#inspect');
  await page.locator('html[data-pending]').waitFor();
  await activate('#powerMode');
  await page.evaluate(async fail=>{
    window.finishRead(fail);
    await new Promise(requestAnimationFrame);
  },mobile);
  await cleared();
  assert(await page.isHidden('#result'));
  assert.equal(await page.textContent('#spoken'),'');
  assert.equal(await page.getAttribute('#notice','data-error'),'false');

  if (!mobile) {
    const actual = async (buffer,center='93') => {
      await choose(buffer);
      await page.locator('#powerForm:visible').waitFor();
      await page.fill('#center',center);
      return compare();
    };
    await choose(wave(t=>sine(93,t),{rate,seconds:60-1/rate}));
    refused(await comparison(),/60 秒/);
    await activate('#toneMode');
    checkPeaks(await reading(),93);
    await activate('#powerMode');
    const drifting = await actual(wave(t=>sine(93+.25*Math.floor(t/20),t),{rate,seconds:60}));
    assert.match(drifting.warnings,/前后峰位.*0\.50 Hz/);
    const excursion = hz => actual(wave(t=>sine(t>=20&&t<40?hz:93,t),{rate,seconds:60}));
    assert.doesNotMatch((await excursion(93.2)).warnings,/频移|换峰/);
    assert.match((await excursion(93.21)).warnings,/中段峰位.*频移或换峰/);
    // Instantaneous frequency changes by 0.10, 0.11 and 0.09 Hz between
    // the first and last window centres of the respective segments.
    const ramp = await actual(wave(t=>{
      const s = t%20, change = [.10,.11,.09][Math.floor(t/20)];
      return sine(93+change*s/32,s,.215);
    },{rate,bits:24,seconds:60}));
    assert.match(ramp.positions[0],/93\.06 Hz/);
    assert.match(ramp.positions[1],/段内变化/);
    assert.match(ramp.positions[2],/93\.06 Hz/);
    const limits = await actual(wave(t=>sine(t<20?90:t<40?110:89,t),{rate,seconds:60}));
    assert.match(limits.positions[0],/90\.00 Hz/);
    assert.match(limits.positions[1],/110\.00 Hz/);
    assert.match(limits.positions[2],/带外/);
    const changing = await actual(wave(t=>sine(92+.02*t,t),{rate,seconds:60}));
    assert.match(changing.positions[0],/段内变化/);
    // Two unresolved equal tones in quadrature can repeat one broad peak
    // in all nine windows. The third segment challenges the scan boundary.
    const mixed = await actual(wave(t=>t<20 ? sine(93,t)+sine(94,t) :
      t<40 ? sine(93,t)+sine(93.25,t,Math.PI/2) : sine(86,t),{rate:44100,seconds:60}));
    assert.match(mixed.positions[0],/多峰/);
    assert.match(mixed.positions[1],/峰顶偏宽/);
    assert(mixed.positions.every(p=>!p.includes('Hz')));
    await activate('#positions button:nth-child(2)');
    assert.match(await selected(),/中段.*峰顶偏宽/);
    const impulse = wave(t=>t%20===10 ? .5 : 0,{rate,bits:24,seconds:60});
    const flat = await actual(impulse,'93.051');
    assert.equal(flat.rows.length,4);
    for (const row of flat.rows.slice(0,3)) {
      for (const [j,bandwidth] of [2,120].entries())
        assert(Math.abs(Number(row[j])*27*rate*rate/bandwidth-1)<.0001);
    }
    // A half-scale impulse at 5 s sees Hann weights 1/2 twice. The one at
    // 14 s hits a single window at its peak. Check absolute units, not ratios.
    for (const bits of [16,24]) {
      const pulses = await actual(wave(t=>t%20===5 ? .5 : t%20===14 ? -.5 : 0,
        {rate,bits,seconds:60}),'93.051');
      const labels = await cells.evaluateAll(all=>all.map(el=>el.getAttribute('aria-label')));
      assert.equal(labels.length,27);
      // A half-scale impulse has flat power density. 2 Hz is 1/60 of the wide band.
      await pick(15);
      assert.match(await scan(),/1\.7%/);
      await range.press('End');
      const value = (await scan()).match(/本格 ([.e+\d-]+) FS²/);
      assert(value && Math.abs(Number(value[1])*3*rate*rate/2-1)<.0001);
      await activate('#scan summary');
      assert.match(await page.innerText('#scan details'),/上限 .* FS²/);
      await pick(9);
      assert(await range.isHidden());
      assert.doesNotMatch(await page.innerText('#scan'),/FS²/);
      assert.equal(await suggestions.count(),0);
      assert.equal(await page.textContent('#scan [role=status]'),'');
      await pick(15);
      assert.equal(await range.inputValue(),'199');
      assert.match(await page.innerText('#scan details'),/上限 .* FS²/);
      for (const [j,bw] of [2,120].entries()) {
        const unit = bw/(3*rate*rate);
        for (const [i,label] of labels.entries()) {
          const k = i%9, weight = k===6 ? 1 : k===1||k===2 ? .25 : 0;
          const match = label.match(/目标 (过弱|[.e+\d-]+).*宽带 (过弱|[.e+\d-]+)/);
          assert(match,label);
          if (weight) assert(Math.abs(Number(match[1+j])/(weight*unit)-1)<.0001,label);
          else assert.equal(match[1+j],'过弱');
        }
        for (const row of pulses.rows.slice(0,3)) {
          if (bits===16 && !j) assert.equal(row[j],'过弱');
          else assert(Math.abs(Number(row[j])*6/unit-1)<.0001);
        }
      }
    }
    const transient = weak => wave(t=>{
      if (weak && t<5) return 0;
      if (t<20 || t>=40) return sine(93,t);
      return sine(93,t)*(t>=28&&t<29 ? 2.6 : .5);
    },{rate,bits:24,seconds:60});
    const jump = await actual(transient(false));
    assert.match(jump.warnings,/目标带.*26–30 秒/);
    const missing = await actual(transient(true));
    assert.match(missing.changes[0],/^\+/);
    assert.match(missing.warnings,/前段.*过弱/);
    assert.doesNotMatch(missing.positions[0],/Hz/);
    assert.doesNotMatch(missing.warnings,/高 [0-9.]+ dB/);
    await pick(12);
    assert.match(await page.innerText('#scan'),/过弱，暂不比较/);
    assert.doesNotMatch(await scan(),/参考线/);
    const floor = await actual(wave(t=>sine(140,t)*(t>=20&&t<40?2:1),
      {rate,seconds:60}));
    changes(floor,'暂不比较','−6.02 dB');
    assert.match(floor.spoken,/升高/);
    assert(floor.positions.every(p=>p.includes('峰不明显')));
    const silence = await actual(wave(t=>t<40?0:.02,{rate,seconds:60}));
    changes(silence,'暂不比较','暂不比较');
    assert.doesNotMatch(JSON.stringify(silence),/NaN|Infinity/);
    assert(await range.isHidden());
    assert.doesNotMatch(await page.innerText('#scan'),/Hz|FS²|%|NaN|Infinity/);
    // One code step produces a non-zero spectrum, with no readable band.
    await actual(wave(t=>t===30 ? 1/32768 : 0,{rate,seconds:60}));
    await activate('#scan summary');
    assert(await range.isHidden());
    assert.doesNotMatch(await page.innerText('#scan'),/FS²|NaN|Infinity/);
    // If folded to 8 kHz without filtering, this strong tone would land at 93 Hz.
    const high = await actual(wave(t=>sine(7907,t),{rate:16000,bits:24,seconds:60}));
    changes(high,'暂不比较','暂不比较');
    const edge = await actual(wave(t=>sine(t>=20&&t<40?91.875:92.125,t),{rate,seconds:60}));
    assert.match(edge.warnings,/边缘/);
    assert.equal(edge.changes[1],'0.00 dB');
    assert(Math.abs(parseFloat(edge.changes[0])-5.92)<.06);
    assert.match(await page.innerText('#scan'),/未达到提示门槛/);
    // A one-Hz move alone clears the same-band threshold. Include both neighbours.
    for (const offset of [-1,1]) {
      await actual(wave(t=>sine(t>=20&&t<40 ? 93+offset : 93,t),{rate,seconds:60}));
      assert.match(await page.innerText('#scan'),/未达到提示门槛/);
      assert.equal(await range.inputValue(),String(93+offset));
    }
    // A larger absolute burst in a louder window falls short of its own 10% gate.
    await actual(wave(t=>{
      const amp = t<28 || t>=40 ? .3 : t<32 ? .2+.1*Math.cos(Math.PI*(t-28)/4) : .1;
      return amp*Math.sin(2*Math.PI*93*t) +
        (t>=20 && t<24 ? .08*Math.sin(2*Math.PI*176*t) :
         t>=36 && t<40 ? .06*Math.sin(2*Math.PI*140*t) : 0);
    },{rate,bits:24,seconds:60}));
    assert.equal(await page.textContent('#span4'),'中段 · 36–40 秒');
    assert.match(await scan(),/139–141 Hz.*26\.5%/s);
    assert.match(await page.innerText('#scan'),/达到提示门槛.*增量最大/);
    await pick(9);
    assert.equal(await suggestions.count(),1);
    assert.match(await page.innerText('#scan'),/未达到提示门槛/);
    await range.press('End');
    for (let i=199; i>176; --i) await range.press('ArrowLeft');
    assert.match(await scan(),/175–177 Hz.*6\.6%/s);
    // These bursts lie just outside the range. The window still leaks into it.
    for (const f of [79.95,200.05]) {
      await actual(wave(t=>sine(93,t)+(t>=33.4 && t<34.6 ? 1.5*sine(f,t) : 0),
        {rate,bits:24,seconds:60}));
      assert.equal(await page.textContent('#span4'),'中段 · 32–36 秒');
      assert.match(await scan(),/边界.*漏入/);
      assert.equal(await range.inputValue(),f<80?'81':'199');
    }
    for (const [selector,value] of [['#center','110'],['#pre','0.1']]) {
      await page.evaluate(()=>{window.pauseRead=true;});
      await activate('#compare');
      await page.locator('html[data-pending]').waitFor();
      await page.fill(selector,value);
      await page.evaluate(async fail=>{
        window.finishRead(fail);
        await new Promise(requestAnimationFrame);
      },selector==='#pre');
      assert(await page.isHidden('#comparison'));
      await cleared();
      assert.equal(await page.textContent('#spoken'),'');
      assert.equal(await page.getAttribute('#notice','data-error'),'false');
    }
  }
  await activate('#clear');
  await cleared();
  assert.equal(await page.textContent('#spoken'),'');
  await activate('#toneMode');
  checkPeaks(await reading(),93,94);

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
