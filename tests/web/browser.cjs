// Entirely intercepted browser fixture. No radio, device, remote assets or real secrets.
const {chromium} = require('playwright-core');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const crypto = require('node:crypto');
const https = require('node:https');
const {execFileSync} = require('node:child_process');

async function tls() {
  // Generate an ephemeral test identity in memory. Never modify the trust store.
  const pem = execFileSync(process.env.OPENSSL || 'openssl',
    ['req','-x509','-newkey','rsa:2048','-nodes','-days','1','-subj','/CN=localhost',
     '-addext','subjectAltName=IP:127.0.0.1','-keyout','-','-out','-'],
    {encoding:'utf8',stdio:['ignore','pipe','ignore']});
  const cert=pem.slice(pem.indexOf('-----BEGIN CERTIFICATE'));
  const server=https.createServer({cert,key:pem},(req,res)=>res.end('fixture'));
  await new Promise(resolve=>server.listen(0,'127.0.0.1',resolve));
  const get=ca=>new Promise((resolve,reject)=>{
    https.get({host:'127.0.0.1',port:server.address().port,ca,agent:false},res=>{
      res.resume(); resolve(res.socket.authorized);
    }).on('error',reject);
  });
  try {
    assert.equal(await get(cert),true);
    await assert.rejects(get(undefined));
  } finally { server.close(); }
}

async function replay(browser,width,failedUpload=false) {
  const page=await browser.newPage({viewport:{width,height:844}});
  let token=crypto.randomBytes(24).toString('hex');
  const pin=String(crypto.randomInt(10000000,100000000));
  const calls=[];
  let uploads=0, finishUpload, loseMaintenance=false;
  const uploading=new Promise(resolve=>{finishUpload=resolve;});
  let offline=false, delay=false, sendLate, signalHeld;
  const held = new Promise(resolve=>{signalHeld=resolve;});
  const s={board:'Cardputer ADV',variant:width<500?'Launcher':'Standalone',version:(width<500?'lnc-':'adv-')+'X'.repeat(27),
    single:false,current:4,pending:false,target:'',external:false,candidate:true,prominence:12.5,remaining:0,
    mode:'listen',cal:true,output:false,valid:true,hz:99.6,db:-26,confidence:.97,
    events:3,duration:28,candidateOnly:8,drops:0,faults:0,limit:0,reason:'ok',
    history:Array.from({length:16},(_,i)=>i===3?null:[99+Math.cos(i),-28+i/2,0])};
  await page.route('**/*',route=>{
    const req=route.request();
    const url=new URL(req.url());
    assert.equal(url.origin,'https://room.test');
    assert.equal(url.search,'');
    if (url.pathname==='/') return route.fulfill({path:'firmware/web/index.html'});
    if (url.pathname==='/app.js') return route.fulfill({path:'firmware/web/app.js'});
    if (url.pathname==='/pair') {
      assert.equal(req.postData(),pin);
      return route.fulfill({body:token});
    }
    if (url.pathname==='/favicon.ico') return route.fulfill({status:204});
    assert.equal(req.headers()['x-session'],token);
    if (offline) return route.abort();
    if (url.pathname==='/firmware') {
      assert.equal(width,1280);
      assert.equal(req.postDataBuffer().length,4096);
      ++uploads;
      return uploading.then(()=>route.fulfill({status:failedUpload?503:200,body:'restart'}));
    }
    if (url.pathname==='/state') {
      if (s.reboot) return route.fulfill({status:403});
      // An in-flight normal read can observe pending=false just as the
      // local owner grants exclusive maintenance. Lose the following poll.
      if (loseMaintenance && calls.includes('maintain')) s.reboot=true;
      const json=s.maintenance?{maintenance:true}:s.expired?{expired:true}:{...s,next:calls.length+1};
      if (delay) {
        delay=false;
        signalHeld();
        return new Promise(resolve=>{sendLate=()=>resolve(route.fulfill({json}));});
      }
      return route.fulfill({json});
    }
    assert.equal(url.pathname,'/command');
    calls.push(req.postData());
    assert.equal(Number(req.headers()['x-sequence']),calls.length);
    if (loseMaintenance && failedUpload && req.postData()==='maintain') {
      s.reboot=true;
      return route.abort();
    }
    s.pending=req.postData()==='single';
    if (req.postData()==='stop') Object.assign(s,{mode:'locked',valid:false,candidate:false,cal:false,current:0,reason:'stop'});
    return route.fulfill({status:204});
  });
  page.setDefaultTimeout(5500);
  await page.goto('https://room.test/');
  assert(await page.isVisible('#local-stop') && !await page.isVisible('#recovery ol'));
  const good={...s};
  Object.assign(s,{mode:'wait',reason:'wait',candidate:false,valid:false,current:0,afterQuiet:true,
                   history:Array(16).fill(null)},
                width<500?{target:'adv-update'}:{version:failedUpload?'a16-test':'LNC-fixture'});
  await page.fill('#code',pin);
  await page.click('#pair button');
  await page.waitForSelector('#stale');
  assert.equal(await page.textContent('#mode'),'状态未知');
  assert.doesNotMatch(await page.textContent('#explain'),/已撤出/);
  assert(await page.isDisabled('[data-cmd=cancel]') && await page.isEnabled('[data-cmd=stop]'));
  // First accepted response on this page, with no prior live state.
  Object.assign(s,{version:good.version,target:good.target});
  await page.locator('#explain').filter({hasText:'已撤出控制'}).waitFor();
  assert.match(await page.textContent('#exit'),width<500?/锁止/:/取消等待/);
  assert(await page.isEnabled('[data-cmd=cancel]') && await page.isEnabled('[data-cmd=stop]'));
  Object.assign(s,good);
  delete s.afterQuiet;
  await page.waitForSelector('#freq path',{state:'attached'});
  assert.equal(await page.locator('#level path').count(),15);
  assert.equal(await page.textContent('#peak'),'12.5 dB');
  assert.equal(await page.textContent('#candidateOnly'),'8.00 秒');
  assert.equal(await page.textContent('#events'),'3');
  const history=await page.textContent('[aria-label="监听趋势"]');
  assert.match(history,/连续锁定段数/);
  assert.match(history,/同一次嗡声可能有多段锁定/);
  const stop=page.locator('[data-cmd=stop]');
  const inView=async(exit=/Esc/)=>{
    const rect=await stop.boundingBox();
    assert(rect && rect.y>=0 && rect.y+rect.height<=844 && rect.height>=44);
    assert(await stop.isEnabled());
    assert.match(await page.textContent('#exit'),exit);
  };
  await inView();
  if (s.variant==='Launcher') {
    const listening={...s};
    Object.assign(s,{mode:'recur',single:true,remaining:9,valid:false,current:0,reason:'peak_check'});
    await page.locator('#exit').filter({hasText:'锁止'}).waitFor();
    assert.match(await page.textContent('#explain'),/9 秒/);
    assert(await page.locator('[data-cmd=cancel]').isEnabled());
    await inView();
    Object.assign(s,listening);
  }
  Object.assign(s,{verifying:false,outcome:'single_no_cal',outcomeMs:2500});
  await page.locator('#outcome').filter({hasText:'重新选择'}).waitFor();
  assert.equal(await page.textContent('#hz'),'99.60 Hz');
  await page.evaluate(()=>scrollTo(0,document.body.scrollHeight));
  await inView();
  assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
  delay=true;
  await Promise.race([held, page.waitForTimeout(2200)]);
  assert(sendLate);
  delete s.outcome;
  await page.click('[data-cmd=single]');
  assert.equal(await page.textContent('#outcome'),'');
  await page.locator('#notice').filter({hasText:'确认'}).waitFor();
  sendLate();
  await page.waitForTimeout(180);
  assert.equal(await page.textContent('#outcome'),'');
  await page.click('[data-cmd=stop]');
  await page.locator('#notice').filter({hasText:'已送达'}).waitFor();
  assert.deepEqual(calls,['single','stop']);
  Object.assign(s,{mode:'listen',reason:'ok',valid:true,candidate:true,cal:true,
                   events:good.events+1,current:.008,duration:good.duration+.008});
  await page.click('[data-cmd=single]');
  await page.locator('#notice').filter({hasText:'确认'}).waitFor();
  assert.equal(await page.textContent('#output'),'否');
  s.mode='wait'; s.reason='wait'; s.single=true; s.pending=false; // simulated physical confirmation
  await page.locator('#mode').filter({hasText:'单次'}).waitFor();
  offline=true;
  await page.waitForSelector('#stale');
  assert.equal(await page.textContent('#candidateOnly'),'—');
  await inView();
  offline=false;
  await page.waitForSelector('#stale',{state:'hidden'});
  assert.equal(await page.textContent('#candidateOnly'),'8.00 秒');
  await page.click('[data-cmd=stop]');
  await page.locator('#mode').filter({hasText:'锁止'}).waitFor();
  // A compatible snapshot can report either side of the calibration limit.
  // Real lockout can instead end the session. Do not depend on another command.
  for (const [reason,advice] of [['weak_path',/不要调高音量/],['mismatch',/声路/],
                                 ['lost_lock',/嗡声/],['control',/核对原因码/],['quiet',/核对原因码/],
                                 ['unknown_fault',/核对原因码/],['stop',/音箱/]]) {
    Object.assign(s,{reason,pending:reason==='control'});
    await page.locator('#raw').filter({hasText:reason}).waitFor({state:'attached'});
    assert.equal(await page.textContent('#source'),'原因码 '+reason);
    assert(await page.isVisible('#source') && !await page.isVisible('#hz') && !await page.isVisible('#peak'));
    const help=await page.textContent('#explain');
    assert.match(help,advice);
    assert.match(help,/本机.*复位/);
    if (reason==='weak_path') {
      assert.match(await page.textContent('#reason'),/超出可信范围/);
      assert.doesNotMatch(await page.textContent('#reason'),/太弱/);
    } else assert.doesNotMatch(help,/不要调高音量/);
    if (reason==='lost_lock') assert.match(await page.textContent('#reason'),/控制确认未通过/);
    if (['quiet','control','unknown_fault'].includes(reason)) {
      assert.match(await page.textContent('#reason'),/请在本机核对原因/);
      assert.match(await page.textContent('#confirm'),/勿确认旧请求/);
      assert.doesNotMatch(await page.textContent('#notice'),/确认预期/);
    }
    assert(await page.isDisabled('[data-cmd=single]') && await page.isDisabled('[data-cmd=continuous]'));
    await inView(/核实音箱/);
  }
  offline=true;
  await page.waitForSelector('#stale');
  assert.doesNotMatch(await page.textContent('#source'),/原因码/);
  assert.equal(await page.textContent('#raw'),'—');
  assert.match(await page.textContent('#exit'),/急停.*Esc.*短按屏幕键.*Lockout.*勿确认复位/);
  assert.equal(await page.textContent('#output'),'未知');
  await inView();
  offline=false;
  await page.waitForSelector('#stale',{state:'hidden'});
  assert.equal(await page.textContent('#source'),'原因码 stop');
  assert.deepEqual(calls,['single','stop','single','stop']);
  const download=page.waitForEvent('download');
  await page.click('#export');
  const summary=JSON.parse(fs.readFileSync(await (await download).path(),'utf8'));
  assert.deepEqual(Object.keys(summary).sort(),['drops','duration','events','faults','history']);
  if (process.env.PREVIEW) await page.screenshot({path:'build/web-'+width+'.png',fullPage:true});
  if (width===360) {
    assert.equal(await page.locator('#maintenance').isVisible(),false);
  } else {
    Object.assign(s,{mode:'listen',reason:'ok',valid:true,candidate:true,cal:true});
    s.target='adv-'+'Y'.repeat(27);
    await page.waitForSelector('#maintenance');
    assert(await page.isVisible('#hz') && await page.isVisible('#peak'));
    assert.doesNotMatch(await page.textContent('#source'),/原因码/);
    await page.setInputFiles('#image',{name:'fixture.bin',mimeType:'application/octet-stream',buffer:Buffer.alloc(4096)});
    await page.click('#prepare');
    await page.locator('#notice').filter({hasText:'确认'}).waitFor();
    assert.equal(uploads,0);
    s.maintenance=true;
    await page.locator('#mode').filter({hasText:'维护静音'}).waitFor();
    assert.equal(await page.locator('.cmds button:disabled').count(),5);
    assert.equal(await page.textContent('#hz'),'—');
    assert.equal(await page.locator('#level path').count(),0);
    assert(await page.isDisabled('#export'));
    assert(await page.isEnabled('#upload'));
    offline=true;
    await page.waitForSelector('#stale');
    assert.match(await page.innerText('#guard'),/维护.*请勿断电/);
    assert(!await page.isVisible('#recovery') && await page.isDisabled('#upload'));
    offline=false;
    s.maintenance=false;
    s.expired=true;
    await page.locator('#notice').filter({hasText:'过期'}).waitFor();
    assert(await page.isDisabled('#upload'));
    s.expired=false;
    s.reboot=true;
    await page.waitForSelector('#pair');
    await page.evaluate(()=>window.dispatchEvent(new Event('pagehide')));
    assert.match(await page.innerText('#guard'),/会话.*输出未知.*维护.*请勿断电/);
    assert.doesNotMatch(await page.locator('body').innerText(),/Clear network|USB setup|手动重启|本机退出/);
    token=crypto.randomBytes(24).toString('hex');
    calls.length=0;
    s.reboot=s.maintenance=false;
    Object.assign(s,{mode:'listen',reason:'ok',valid:true,candidate:true,cal:true});
    await page.fill('#code',pin);
    await page.click('#pair button');
    await page.waitForSelector('#maintenance');
    assert.equal(await page.inputValue('#image'),'');
    assert.equal(await page.locator('.cmds button:enabled').count(),5);
    await page.click('[data-cmd=stop]');
    await page.locator('#mode').filter({hasText:'锁止'}).waitFor();
    assert.deepEqual(calls,['stop']);
    Object.assign(s,{mode:'listen',reason:'ok',valid:true,candidate:true,cal:true});
    await page.setInputFiles('#image',{name:'fixture.bin',mimeType:'application/octet-stream',buffer:Buffer.alloc(4096)});
    await page.click('#prepare');
    await page.locator('#notice').filter({hasText:'确认'}).waitFor();
    s.maintenance=true;
    await page.click('#upload');
    await page.locator('#notice').filter({hasText:'请勿断电'}).waitFor();
    assert.equal(await page.textContent('#output'),'未知');
    assert.doesNotMatch(await page.textContent('#desk'),/手动重启/);
    finishUpload();
    if (failedUpload) {
      await page.locator('#notice').filter({hasText:'更新未确认'}).waitFor();
      assert.doesNotMatch(await page.innerText('#guard'),/手动重启|启动槽已提交|签名已通过/);
      assert.match(await page.innerText('#guard'),/会话.*输出未知.*手机无法停止.*更新未确认.*请勿断电、重启、清网或重复上传/);
      assert(await page.isDisabled('#upload'));
    } else {
      await page.locator('#progress').filter({hasText:'启动槽已提交，首启失败时尝试回滚'}).waitFor();
      assert.match(await page.textContent('#notice'),/手动重启/);
    }
    assert(!await page.isVisible('#recovery') && !await page.isVisible('#local-stop'));
    assert.equal(uploads,1);
    assert(await page.isVisible('#pair') && !await page.isVisible('#desk'));
    assert.equal(await page.inputValue('#image'),'');
    assert.equal(await page.textContent('#board'),'');
    assert.equal(await page.textContent('#target'),'');
    // Fresh session. Lose access before the first maintenance state, with
    // and without the receipt. Neither proves entry nor safe teardown.
    token=crypto.randomBytes(24).toString('hex');
    calls.length=0;
    s.maintenance=false;
    await page.fill('#code',pin);
    await page.click('#pair button');
    await page.waitForSelector('#prepare:enabled');
    await page.setInputFiles('#image',{name:'fixture.bin',mimeType:'application/octet-stream',buffer:Buffer.alloc(4096)});
    loseMaintenance=true;
    await page.click('#prepare');
    await page.waitForSelector('#pair');
    assert.match(await page.innerText('#guard'),/输出未知.*维护结果未知.*请勿断电/s);
    assert(await page.isVisible('#local-stop') && !await page.isVisible('#recovery'));
    assert.deepEqual(calls,['maintain']);
    assert.equal(uploads,1);
  }
  await page.close();
  console.log(width,'pair, graphs, confirmation, disconnect, stop, anonymous export passed');
}
// The browser must be safe to operate even when replies arrive out of order.
async function delayedReplies(browser) {
  const page = await browser.newPage({viewport:{width:360,height:740}});
  page.setDefaultTimeout(6000);
  const commands = [];
  const s = {board:'Cardputer ADV',variant:'Standalone',version:'adv-test',target:'adv-update',
    pending:false,external:false,candidate:true,prominence:14,remaining:0,
    mode:'listen',single:false,cal:true,output:false,valid:true,hz:100,db:-22,confidence:.97,
    events:2,duration:31,current:8,drops:0,faults:0,limit:0,reason:'ok',history:[[100,-22,0]]};
  let session = 0, revoke = false, offline = false, holdState, holdCommand, conflict = false;
  let upload=false, dropped=false, unavailable=false, next=1, beforeArrival, heldStop, timedOut;
  // Waiting for the next request proves the prior poll finished handling the response.
  async function consumePending() {
    const reply=await page.waitForResponse(r=>r.url().endsWith('/state') && r.status()===200);
    assert.equal((await reply.json()).pending,true);
    await page.waitForRequest(r=>r.url().endsWith('/state'));
  }
  const errors=[];
  page.on('pageerror',error=>errors.push(error.message));
  function gate() {
    let hold, release;
    const started = new Promise(resolve=>{hold=resolve;});
    const done = new Promise(resolve=>{release=resolve;});
    const timeout=page.waitForTimeout(4500).then(()=>{throw Error('Expected intercepted request');});
    return {started:Promise.race([started,timeout]),release,wait(){hold();return done;}};
  }
  await page.route('**/*',async route=>{
    const req=route.request(), url=new URL(req.url());
    assert.equal(url.origin,'https://room.test');
    assert.equal(url.search,'');
    if(url.pathname==='/') return route.fulfill({path:'firmware/web/index.html'});
    if(url.pathname==='/app.js') return route.fulfill({path:'firmware/web/app.js'});
    if(url.pathname==='/favicon.ico') return route.fulfill({status:204});
    if(url.pathname==='/pair') {
      if (revoke) return route.fulfill({status:403});
      next=1;
      return route.fulfill({body:String(++session).repeat(48)});
    }
    assert.equal(req.headers()['x-session'],String(session).repeat(48));
    if(url.pathname==='/state') {
      if (revoke) return route.fulfill({status:403});
      if (offline) return route.abort();
      if (unavailable) return route.fulfill({status:503});
      const json={...s,next};
      if (holdState) { const hold=holdState; holdState=null; await hold.wait(); }
      return route.fulfill({json});
    }
    if(url.pathname==='/firmware') {upload=true;return route.abort();}
    assert.equal(url.pathname,'/command');
    const cmd=req.postData();
    commands.push({session,cmd,seq:Number(req.headers()['x-sequence'])});
    if (timedOut && cmd==='single') {
      const seq=commands.at(-1).seq;
      timedOut=()=>{
        if (seq!==next) return 409;
        ++next;
        s.pending=true;
        return 204;
      };
      return route.abort('timedout');
    }
    if (beforeArrival && cmd==='single') {
      const entry=beforeArrival;
      beforeArrival=null;
      await entry.wait();
      const seen=Number(req.headers()['x-sequence']);
      if (seen!==next) return route.fulfill({status:409});
      ++next;
      s.pending=true;
      return route.fulfill({status:204});
    }
    if (dropped) return route.abort();
    if (heldStop && cmd==='stop') {
      const entry=heldStop;
      heldStop=null;
      const seq=Number(req.headers()['x-sequence']);
      assert(seq===next || seq===next+1);
      next=seq+1;
      s.pending=false;
      await entry.wait();
      return route.fulfill({status:204});
    }
    if (conflict) return route.fulfill({status:409});
    assert.equal(commands.at(-1).seq,next++);
    if (holdCommand && cmd!=='stop') {
      const hold=holdCommand;
      holdCommand=null;
      return route.fulfill({status:await hold.wait()});
    }
    return route.fulfill({status:204});
  });
  const button=cmd=>page.locator('[data-cmd='+cmd+']');
  const stop=button('stop');
  async function pair(){
    await page.fill('#code','12345678');
    await page.click('#pair button');
    await page.waitForSelector('#desk');
  }
  async function visibleStop(){
    const rect=await stop.boundingBox();
    assert(rect && rect.y>=0 && rect.y+rect.height<=740 && rect.height>=44, 'stop outside viewport');
    assert(await stop.isEnabled());
  }
  await page.goto('https://room.test/');
  await pair();
  await page.locator('#hz').filter({hasText:'100.00'}).waitFor();
  await visibleStop();
  const prior={...s};
  // Each bad snapshot follows a fresh good one. A valid 93 Hz reading
  // must survive validation and plot inside the axis, not at its floor.
  s.history=[[90,-19,0],[93,-21,0],[110,-23,0]];
  s.hz=93;
  await page.locator('#hz').filter({hasText:'93.00 Hz'}).waitFor();
  assert.match(await page.textContent('[aria-label="监听趋势"]'),/90–110 Hz/);
  const points=page.locator('#freq path');
  assert.equal(await points.count(),3);
  assert.match(await points.nth(0).getAttribute('d'),/,76$/);
  assert.match(await points.nth(1).getAttribute('d'),/,65\.2/);
  assert.match(await points.nth(2).getAttribute('d'),/,4$/);
  // Same station readings on opposite sides of the 50 mHz calibration boundary.
  for (const [hz,shown] of [[93.045,'93.045'],[93.049,'93.049'],[93.050,'93.05'],
                            [93.051,'93.051'],[109.999,'109.999']]) {
    Object.assign(s,{hz,confidence:.995,history:[[hz,-19,0]]});
    await page.locator('#hz').filter({hasText:shown+' Hz'}).waitFor();
    assert.equal(await page.textContent('#confidence'),'99.5%');
    assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
    await visibleStop();
  }
  s.confidence=prior.confidence;
  for (const [bad,edge] of [[89.999,90],[110.001,110]]) {
    for (const history of [false,true]) {
      s.hz=history?93:bad;
      s.history=history?[[bad,-19,0]]:[];
      await page.waitForSelector('#stale');
      assert(await button('single').isDisabled() && await page.isDisabled('#export'));
      await visibleStop();
      s.hz=edge;
      s.history=[[edge,-19,0]];
      await page.waitForSelector('#stale',{state:'hidden'});
      assert.equal(await page.textContent('#hz'),edge.toFixed(2)+' Hz');
    }
  }
  Object.assign(s,{valid:false,candidate:false,reason:'out_of_band'});
  await page.locator('#reason').filter({hasText:'主峰超出 90–110 Hz'}).waitFor();
  assert.equal(await page.textContent('#hz'),'—');
  Object.assign(s,prior);
  await page.locator('#hz').filter({hasText:'100.00'}).waitFor();
  // A short burst has rolled out of the ring. Only an observation duration remains.
  const cand=page.locator('#candidateOnly');
  assert.equal(await cand.textContent(),'—'); // older firmware
  Object.assign(s,{cal:false,reason:'silence',events:0,current:0,duration:0,valid:false,
                   candidate:false,candidateOnly:25.248,history:Array(16).fill(null)});
  await cand.filter({hasText:'25.25 秒'}).waitFor();
  assert.match(await page.textContent('#explain'),/曾有候选音.*尚未锁定.*证据不足/);
  assert.equal(await page.textContent('#source'),'尚无锁定读数');
  assert.equal(await page.textContent('#events'),'0');
  assert.equal(await page.textContent('#hz'),'—');
  assert.equal(await page.locator('#freq path').count(),0);
  assert(await button('single').isDisabled());
  await visibleStop();
  for (const invalid of ['25.248',-1,.009,1e16]) {
    s.candidateOnly=invalid;
    await cand.filter({hasText:'—'}).waitFor();
    assert.doesNotMatch(await page.textContent('#explain'),/曾有候选/);
    await visibleStop();
    s.candidateOnly=.008;
    await cand.filter({hasText:'0.01 秒'}).waitFor();
  }
  // A surviving confirmed point contradicts an empty lock summary.
  s.history=[[100,-22,0]];
  await page.waitForSelector('#freq path',{state:'attached'});
  assert.doesNotMatch(await page.textContent('#explain'),/尚未锁定/);
  await visibleStop();
  s.history=[];
  s.candidateOnly=0;
  await cand.filter({hasText:'0.00 秒'}).waitFor();
  assert.doesNotMatch(await page.textContent('#explain'),/曾有候选/);
  Object.assign(s,prior);
  delete s.candidateOnly;
  await page.locator('#hz').filter({hasText:'100.00'}).waitFor();
  assert.equal(await cand.textContent(),'—');
  // A recent action is independent of what is being heard right now.
  const outcome=page.locator('#outcome');
  const recent=async text=>{
    await outcome.filter({hasText:text}).waitFor();
    assert(!await page.isVisible('#stale'));
    assert.equal(await page.textContent('#output'),'否');
    assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
    await visibleStop();
  };
  assert.equal(await outcome.textContent(),''); // older device without feedback fields
  Object.assign(s,{outcome:'single_no_cal',outcomeMs:2300,verifying:false,cal:false});
  await recent(/单次未启动.*没有有效校准/);
  assert.equal(await page.textContent('#hz'),'100.00 Hz');
  assert.equal(await page.textContent('#reason'),'已锁定主峰');
  assert(await button('single').isDisabled());
  Object.assign(s,{verifying:true,outcome:'continuous_no_cal',reason:'uncalibrated',valid:false,candidate:false});
  await recent(/持续未启动.*仍在复核/);
  assert.equal(await page.textContent('#cal'),'复核中');
  assert.doesNotMatch(await page.textContent('#explain'),/先校准|再校准|确认校准/);
  Object.assign(s,{verifying:false,cal:true,reason:'ok',valid:true,candidate:true});
  await recent(/持续未启动.*现在已就绪.*重新选择/);
  assert(await button('continuous').isEnabled());
  s.outcome='cal_no_peak';
  await recent(/校准未启动.*原校准仍有效/);
  Object.assign(s,{outcome:'continuous_frequency',reason:'frequency'});
  await recent(/持续未启动.*主频与校准不符/);
  assert.match(await page.textContent('#explain'),/未报告校准频率/);
  Object.assign(s,{hz:93.051,calibrationHz:93,outcome:'continuous_no_cal'});
  await recent(/确认时校准尚未完成.*当前主频与校准不符/);
  assert.doesNotMatch(await outcome.textContent(),/已就绪|重新选择/);
  assert.equal(await page.textContent('#hz'),'93.051 Hz');
  assert.match(await page.textContent('#reason'),/校准不匹配.*93\.00 Hz/);
  assert.match(await page.textContent('#explain'),/保持仅监听.*0\.05 Hz/);
  assert.match(await page.textContent('#confirm'),/暂不确认.*取消/);
  const referenceSnapshot={...s};
  for (const bad of [{current:0},{duration:0},{remaining:1},{events:0},{current:.009},
                     {calibrationHz:93.001},{calibrationHz:89.999},{calibrationHz:110.001},
                     {calibrationHz:null},{calibrationHz:'93'},{calibrationHz:92.9999},{hz:93.0511},
                     {previousHz:92.96},{cal:false},{reason:'ok'},{external:true},{valid:false},
                     {candidate:false},{verifying:true},{prominence:9.9},{confidence:.84}]) {
    assert(!await page.evaluate(snapshot=>validState(snapshot),{...s,next,...bad}));
  }
  s.calibrationHz=93.001; // the reported 0.050 Hz cannot explain this denial
  await page.waitForSelector('#stale');
  assert.doesNotMatch(await page.textContent('#reason'),/93/);
  assert(await button('single').isDisabled() && await page.isDisabled('#export'));
  await visibleStop();
  Object.assign(s,referenceSnapshot,{calibrationHz:110});
  await page.locator('#reason').filter({hasText:'110.00 Hz'}).waitFor();
  await visibleStop();
  delete s.calibrationHz;
  s.hz=100;
  Object.assign(s,{outcome:'expired',reason:'expired',valid:true});
  await page.locator('#reason').filter({hasText:'单次复现窗口已结束'}).waitFor();
  await recent(/单次已结束.*不会自动/);
  assert.equal(await page.textContent('#cal'),'已有，待核对');
  assert.equal(await page.textContent('#hz'),'—');
  assert.equal(await page.textContent('#current'),'—');
  assert.equal(await page.textContent('#source'),'上段读数未沿用');
  Object.assign(s,{outcome:'cancelled',reason:'cancel'});
  await page.locator('#reason').filter({hasText:'已收到撤销请求'}).waitFor();
  await recent(/已取消等待/);
  assert.equal(await page.textContent('#hz'),'—');
  assert.equal(await page.textContent('#current'),'—');
  Object.assign(s,{outcome:'expired',reason:'peak_check',valid:false});
  await page.locator('#reason').filter({hasText:'相近双音'}).waitFor();
  await recent(/单次已结束.*不会自动/);
  assert.equal(await page.textContent('#hz'),'—');
  assert.match(await page.textContent('#reason'),/相近双音/);
  s.pending=true;
  await page.locator('#confirm').filter({hasText:'不确定'}).waitFor();
  assert.equal(await outcome.textContent(),'');
  Object.assign(s,{pending:false,outcome:'unknown_action',valid:true,reason:'ok'});
  await page.locator('#reason').filter({hasText:'已锁定主峰'}).waitFor();
  assert.equal(await outcome.textContent(),'');
  Object.assign(s,{outcome:'cancelled',verifying:true});
  await page.locator('#reason').filter({hasText:'校准读数冲突'}).waitFor();
  assert(await button('single').isDisabled() && await page.isDisabled('#export'));
  assert.equal(await outcome.textContent(),'');
  await visibleStop();
  Object.assign(s,{verifying:false,reason:'transport'});
  await page.locator('#reason').filter({hasText:'采放通道'}).waitFor();
  assert(await page.isVisible('#stale') && await button('continuous').isDisabled());
  assert.equal(await page.textContent('#output'),'未知');
  assert.equal(await outcome.textContent(),'');
  await visibleStop();
  Object.assign(s,{reason:'expired',valid:false,candidate:false,outcome:'cancelled'});
  await page.locator('#reason').filter({hasText:'操作结果冲突'}).waitFor();
  assert.equal(await outcome.textContent(),'');
  assert(await button('single').isDisabled());
  await visibleStop();
  Object.assign(s,{reason:'verify',cal:false,verifying:false,outcome:'single_no_cal'});
  await page.locator('#reason').filter({hasText:'校准读数冲突'}).waitFor();
  assert.equal(await outcome.textContent(),'');
  assert.equal(await page.textContent('#cal'),'未知');
  await visibleStop();
  for (const bad of [
    {candidate:true}, {reason:'frequency',candidate:true,outcome:'single_frequency'},
    {verifying:false,reason:'frequency'}, {outcome:'expired'}
  ]) {
    // Each bad snapshot must invalidate a fresh, usable reading.
    Object.assign(s,{reason:'verify',verifying:true,candidate:false,outcome:'single_no_cal'});
    await recent(/仍在复核/);
    Object.assign(s,bad);
    await page.locator('#reason').filter({hasText:'校准读数冲突'}).waitFor();
    assert.equal(await outcome.textContent(),'');
    assert(await page.isDisabled('#export') && await page.isDisabled('#prepare'));
    await visibleStop();
  }
  Object.assign(s,{mode:'locked',reason:'stop',verifying:42,cal:false,valid:false,candidate:false});
  await page.locator('#mode').filter({hasText:'锁止'}).waitFor();
  assert.match(await page.textContent('#reason'),/停止/);
  assert.equal(await outcome.textContent(),'');
  Object.assign(s,{mode:'listen',reason:'ok',cal:true,valid:true,candidate:true,verifying:false,outcomeMs:3001});
  await page.locator('#reason').filter({hasText:'已锁定主峰'}).waitFor();
  assert.equal(await outcome.textContent(),'');
  // The device's remaining display time can run out on the network.
  const delayed=holdState=gate();
  Object.assign(s,{outcome:'cancelled',outcomeMs:100,reason:'frequency'});
  await delayed.started;
  await page.waitForTimeout(160);
  delayed.release();
  await page.locator('#reason').filter({hasText:'不匹配'}).waitFor();
  assert.equal(await outcome.textContent(),'');
  Object.assign(s,{outcomeMs:2300,reason:'ok'});
  await recent(/已取消等待/);
  assert.equal(await page.textContent('#hz'),'100.00 Hz'); // later live lock
  assert.equal(commands.length,0);
  await page.locator('#export').scrollIntoViewIfNeeded();
  await visibleStop();
  await page.locator('#exit').filter({hasText:'Esc'}).waitFor();
  for (const status of [204,409]) {
    const held=holdCommand=gate();
    await button('single').click();
    await held.started;
    assert.equal(await outcome.textContent(),'');
    await stop.click();
    await page.locator('#notice').filter({hasText:'已送达'}).waitFor();
    const late=page.waitForResponse(r=>r.url().endsWith('/command') && r.request().postData()==='single');
    held.release(status);
    await late;
    await page.waitForTimeout(80);
    assert.doesNotMatch(await page.textContent('#notice'),/15 秒|结果未知/);
    assert.match(await page.textContent('#notice'),/尚未确认静音/);
    assert.equal(await outcome.textContent(),'');
  }
  delete s.outcome;
  assert.deepEqual(commands.map(c=>[c.cmd,c.seq]),[['single',1],['stop',2],['single',3],['stop',4]]);
  Object.assign(s,{mode:'control',output:true,limit:.12,reason:'control',external:true});
  await page.locator('#output').filter({hasText:'是'}).waitFor();
  await page.locator('#explain').filter({hasText:'推定'}).waitFor();
  assert.equal(await page.textContent('#source'),'推定外源主频');
  assert.match(await page.textContent('#notice'),/尚未确认静音/);
  Object.assign(s,{mode:'withdraw',valid:false,output:false,limit:0,reason:'source_lost'});
  await page.locator('#mode').filter({hasText:'撤出'}).waitFor();
  assert.equal(await page.textContent('#hz'),'—');
  assert.match(await page.textContent('#reason'),/外源/);
  Object.assign(s,{mode:'recur',single:true,external:false,remaining:9,current:0,reason:'recur'});
  await page.locator('#explain').filter({hasText:'9 秒'}).waitFor();
  assert.match(await page.textContent('#source'),/候选/);
  assert(await button('cancel').isEnabled());
  assert.match(await page.textContent('#exit'),/Esc.*取消等待/);
  Object.assign(s,{variant:'Launcher',version:'lnc-test',reason:'peak_check',target:''});
  await page.waitForSelector('#stale');
  assert.doesNotMatch(await page.textContent('#exit'),/取消等待|锁止/);
  assert(await button('cancel').isDisabled());
  await visibleStop();
  Object.assign(s,{variant:'Standalone',version:'adv-test',target:'adv-update',mode:'control',valid:true,current:8,output:true,external:true,reason:'control'});
  await page.locator('#mode').filter({hasText:'单次 · 控制'}).waitFor();
  // Reject a mixed exclusive/active response even after requesting maintenance.
  Object.assign(s,{mode:'listen',output:false,reason:'ok',single:false,external:false});
  await page.waitForSelector('#prepare:enabled');
  await page.setInputFiles('#image',{name:'fixture.bin',mimeType:'application/octet-stream',buffer:Buffer.alloc(64)});
  await page.click('#prepare');
  Object.assign(s,{maintenance:true,mode:'control',output:true,reason:'control',external:true});
  await page.waitForSelector('#stale');
  await visibleStop();
  assert(await page.isDisabled('#upload'));
  delete s.maintenance;
  Object.assign(s,{mode:'listen',output:false,reason:'ok',external:false});
  await page.waitForSelector('#prepare:enabled');
  // The device has left listening since the last read. A denied request consumes
  // its sequence but does not end this session or its ability to stop.
  const denied=holdCommand=gate();
  await page.click('#prepare');
  await denied.started;
  Object.assign(s,{mode:'control',output:true,reason:'control',external:true});
  denied.release(403);
  await page.locator('#output').filter({hasText:'是'}).waitFor();
  await visibleStop();
  await stop.click();
  await page.locator('#notice').filter({hasText:'已送达'}).waitFor();
  assert.deepEqual(commands.slice(-2).map(c=>[c.cmd,c.seq]),[['maintain',6],['stop',7]]);
  const previous=holdCommand=gate();
  await button('listen').click();
  await previous.started;
  revoke=true;
  await page.waitForSelector('#pair');
  assert(await page.isVisible('#recovery ol') && !await stop.isVisible());
  assert.match(await page.innerText('#guard'),/本机退出.*Esc.*屏幕键.*输出未知.*可能自动开始/s);
  revoke=false;
  Object.assign(s,{board:'AtomS3R V1B + A166',version:'a16-test',mode:'listen',output:false,valid:false,
    cal:false,limit:0,reason:'ambiguous',history:[],target:'',single:false,external:false,candidate:false,remaining:0});
  const first=holdState=gate();
  await pair();
  await first.started;
  assert(!await page.isVisible('#recovery') && !await page.isVisible('#local-stop'));
  assert.doesNotMatch(await page.textContent('#desk'),/Cardputer|adv-test|100\.00 Hz|持续 · 控制/);
  assert.equal(await page.locator('#freq path').count(),0);
  assert(await button('continuous').isDisabled() && await page.isDisabled('#export'));
  await visibleStop();
  const late=page.waitForResponse(r=>r.url().endsWith('/command'));
  previous.release(204);
  await late;
  first.release();
  await page.locator('#board').filter({hasText:'Atom'}).waitFor();
  await page.locator('#exit').filter({hasText:'屏幕键'}).waitFor();
  assert.match(await page.textContent('#explain'),/多|竞争/);
  assert.equal(await page.textContent('#hz'),'—');
  assert(await button('single').isDisabled());
  assert.equal(await page.isVisible('#maintenance'),false);
  Object.assign(s,{reason:'peak_check',candidate:true});
  await page.locator('#reason').filter({hasText:'相近双音'}).waitFor();
  assert.match(await page.textContent('#explain'),/候选音/);
  s.cal=true;
  await page.locator('#cal').filter({hasText:'有效'}).waitFor();
  assert.doesNotMatch(await page.textContent('#explain'),/再校准/);
  s.mode='wait'; s.current=0;
  await page.locator('#explain').filter({hasText:'暂不输出'}).waitFor();
  assert.match(await page.textContent('#explain'),/自动渐入.*取消/);
  assert.match(await page.textContent('#exit'),/屏幕键.*取消等待/);
  assert.equal(await page.textContent('#hz'),'—');
  assert.equal(await page.textContent('#output'),'否');
  assert(await button('continuous').isDisabled());
  await visibleStop();
  assert.doesNotMatch(await page.textContent('#explain'),/已撤出/); // legacy snapshot
  const priorWait={...s};
  s.afterQuiet=true;
  const paused=page.locator('#explain').filter({hasText:'已撤出控制'});
  await paused.waitFor();
  assert.match(await paused.textContent(),/信号曾减弱.*暂不输出.*自动渐入.*取消/);
  assert.match(await page.textContent('#reason'),/双音/);
  assert(await button('cancel').isEnabled());
  await visibleStop();
  for (const [reason,label] of [['weak_tone','带内信号太弱'],['retry_peak','上轮主峰不突出'],
                                 ['retry_range','上轮主峰超出范围'],['retry_level','幅度初筛短暂中断'],
                                 ['warmup','正在积累样本']]) {
    s.reason=reason;
    await page.locator('#reason').filter({hasText:label}).waitFor();
    assert.match(await page.textContent('#source'),/幅度初筛.*主峰未确认/);
    assert.match(await paused.textContent(),/自动渐入.*取消/);
    assert.equal(await page.textContent('#hz'),'—');
    assert.equal(await page.textContent('#confidence'),'—');
    await visibleStop();
  }
  Object.assign(s,{reason:'frequency',valid:true,current:.008,hz:93});
  await page.locator('#reason').filter({hasText:'主频与校准不匹配'}).waitFor();
  assert.match(await paused.textContent(),/取消.*核对.*自动渐入/);
  assert.equal(await page.textContent('#hz'),'93.00 Hz');
  assert.equal(await page.textContent('#current'),'0.01 秒');
  assert.equal(await page.textContent('#cal'),'已有，当前不适用');
  Object.assign(s,{reason:'low_cal',calibrationHz:90,verifying:false});
  await page.locator('#reason').filter({hasText:'初筛，主峰与校准不符'}).waitFor();
  assert.match(await page.textContent('#source'),/最近锁定/);
  assert.match(await page.textContent('#cal'),/与最近主峰不符/);
  assert.match(await page.textContent('#reason'),/90\.00 Hz/);
  delete s.calibrationHz;
  assert.match(await paused.textContent(),/自动渐入.*取消/);
  await visibleStop();
  Object.assign(s,{reason:'wait',candidate:false,valid:false,current:0,hz:0});
  await page.locator('#reason').filter({hasText:'等待符合'}).waitFor();
  assert.equal(await page.textContent('#current'),'0.00 秒');
  assert.equal(await page.textContent('#source'),'尚无锁定读数');
  const waiting={...s};
  const locked={reason:'frequency',candidate:true,valid:true,hz:93,current:.008};
  for (const bad of [{afterQuiet:1},{single:true},{cal:false},{mode:'withdraw',reason:'source_lost'},
                     {board:'Cardputer ADV',version:'ADV-test'},{board:'Cardputer ADV',version:'adv-test',afterQuiet:false},
                     {version:'a16-other'},{target:'ADV-other'},
                     {remaining:3},{reason:'frequency'},{reason:'recheck'},{reason:'retry_peak'},
                     {reason:'retry_level'},{...locked,reason:'retry_level'},
                     {mode:'listen',candidate:true,afterQuiet:false,reason:'retry_level'},
                     {...locked,reason:'weak_tone'},{...locked,reason:'event_frequency'},
                     {...locked,reason:'ambiguous'},{...locked,reason:'quiet'},{...locked,candidate:false},
                     {current:8},{events:0,duration:0},{events:0},{duration:0},{duration:.009},
                     {events:1,duration:.008},{events:2,duration:.016},{...locked,duration:.016},
                     {...locked,current:0},{...locked,duration:.008},{...locked,events:1},{events:4000}]) {
    Object.assign(s,bad);
    await page.waitForSelector('#stale');
    assert.doesNotMatch(await page.textContent('#explain'),/已撤出/);
    assert(await button('cancel').isDisabled());
    await visibleStop();
    Object.assign(s,waiting);
    await paused.waitFor();
  }
  offline=true;
  await page.waitForSelector('#stale');
  assert.doesNotMatch(await page.textContent('#explain'),/已撤出/);
  offline=false;
  await paused.waitFor();
  await visibleStop();
  s.afterQuiet=false;
  await page.locator('#explain').filter({hasText:/^持续等待中/}).waitFor();
  assert.doesNotMatch(await page.textContent('#explain'),/已撤出/);
  Object.assign(s,priorWait,{mode:'recur',single:true,remaining:7});
  await page.locator('#explain').filter({hasText:'7 秒'}).waitFor();
  Object.assign(s,{valid:true,hz:93.04,current:1,remaining:17});
  for (const [reason,label,cal] of [['event_frequency','与上次控制频率不符','与当前主频相符'],
                                    ['cal_frequency','与校准不匹配','已有，当前不适用'],
                                    ['frequency','与校准或上次控制频率不符','已有，待核对']]) {
    s.reason=reason;
    await page.locator('#reason').filter({hasText:label}).waitFor();
    assert.equal(await page.textContent('#cal'),cal);
    assert.equal(await page.textContent('#hz'),'93.04 Hz');
    assert.match(await page.textContent('#explain'),/17 秒.*自动渐入.*取消/);
    assert(await button('cancel').isEnabled());
    await visibleStop();
  }
  Object.assign(s,{reason:'low_event',previousHz:92.96,verifying:false});
  await page.locator('#reason').filter({hasText:'初筛，主峰与上次控制频率不符'}).waitFor();
  assert.match(await page.textContent('#cal'),/与最近主峰相符/);
  assert.match(await page.textContent('#reason'),/上次控制频率不符.*92\.96 Hz/);
  for (const bad of [{previousHz:92.939},{previousHz:92.99},{reason:'frequency'},
                     {reason:'cal_frequency'},{reason:'low_cal'},{calibrationHz:100}]) {
    assert(!await page.evaluate(snapshot=>validState(snapshot),{...s,next,...bad}));
  }
  Object.assign(s,{reason:'event_frequency',previousHz:92.94});
  await page.locator('#reason').filter({hasText:'92.94 Hz'}).waitFor();
  delete s.previousHz;
  assert.match(await page.textContent('#explain'),/17 秒.*自动渐入.*取消/);
  await visibleStop();
  s.reason='event_frequency';
  const mismatch={...s};
  for (const bad of [{current:0},{events:0},{events:1},{duration:.008},{duration:1.008,events:2},
                     {reason:'ambiguous'},{reason:'peak_check',valid:false,current:4},
                     {reason:'recheck',candidate:false},{reason:'wait'},{reason:'recur',single:false},
                     {reason:'recur',cal:false},{remaining:0},{reason:'cal_frequency',remaining:0},
                     {reason:'frequency',remaining:0,deadlineCheck:'checking'},{reason:'low_level',valid:false,current:0},
                     {remaining:30,current:1},{remaining:23,current:8},{deadlineCheck:'checking'},
                     {remaining:30,current:.008},{remaining:25,current:1},{confidence:0},{prominence:9.9},
                     {remaining:26,current:0,valid:false,reason:'peak_check'},
                     {remaining:30,current:0,valid:false,reason:'recheck'},
                     {remaining:29,current:0,valid:false,candidate:false,reason:'quiet'},
                     {remaining:0,reason:'low_level',deadlineCheck:'checking'},
                     {remaining:0,reason:'recheck',deadlineCheck:'unmatched'},
                     {remaining:0,reason:'warmup',valid:false,current:0,deadlineCheck:1},
                     {remaining:0,reason:'warmup',valid:false,current:0,deadlineCheck:'late'},
                     {remaining:0,reason:'weak_tone',valid:false,current:0,deadlineCheck:'checking'},
                     {remaining:0,reason:'recheck',current:1.008,duration:3,deadlineCheck:'checking'},
                     {remaining:0,reason:'retry_peak',valid:false,current:0,deadlineCheck:'checking'},
                     {remaining:0,reason:'retry_level',valid:false,current:0,deadlineCheck:'late'},
                     {remaining:0,reason:'ambiguous',valid:false,current:0,deadlineCheck:'unmatched'},
                     {remaining:0,reason:'recheck',current:40,duration:41,deadlineCheck:'checking'}]) {
    Object.assign(s,bad,{hz:97});
    await page.waitForSelector('#stale');
    assert.equal(await page.textContent('#cal'),'未知');
    assert.equal(await page.textContent('#hz'),'93.04 Hz');
    assert.match(await page.textContent('#source'),/上次读数.*已过期/);
    assert.doesNotMatch(await page.textContent('#reason'),/主频与/);
    await visibleStop();
    delete s.deadlineCheck;
    Object.assign(s,mismatch);
    await page.locator('#reason').filter({hasText:'与上次控制频率不符'}).waitFor();
  }
  // A real prior build could report the last lock on the trigger
  // block at zero. Keep exit available but discard its attribution.
  Object.assign(s,{remaining:0,reason:'frequency',hz:100});
  await page.locator('#reason').filter({hasText:'当前主峰未知'}).waitFor();
  assert.equal(await page.textContent('#hz'),'—');
  assert.equal(await page.textContent('#current'),'—');
  assert.equal(await page.textContent('#cal'),'已有，待核对');
  assert.doesNotMatch(await page.textContent('#explain'),/自动渐入|本次不会恢复/);
  assert.match(await page.textContent('#exit'),/屏幕键.*取消等待/);
  assert(await button('cancel').isEnabled() && await button('single').isDisabled());
  await visibleStop();
  Object.assign(s,mismatch,{remaining:25,current:.008,prominence:10,confidence:.85});
  await page.locator('#explain').filter({hasText:'25 秒'}).waitFor();
  assert.equal(await page.textContent('#hz'),'93.04 Hz');
  Object.assign(s,{remaining:30,current:0,valid:false,reason:'warmup'});
  await page.locator('#explain').filter({hasText:'30 秒'}).waitFor();
  assert.equal(await page.textContent('#hz'),'—');
  await visibleStop();
  assert.match(await page.textContent('#reason'),/正在积累样本.*若中断/);
  s.reason='retry_level'; // possible even before the first one-second spectrum
  await page.locator('#reason').filter({hasText:'幅度初筛短暂中断'}).waitFor();
  assert.match(await page.textContent('#explain'),/30 秒.*自动渐入.*取消/);
  assert.match(await page.textContent('#reason'),/重新取样.*勿调高音量/);
  for (const [deadlineCheck,cue] of [['checking',/同频检查通过.*自动渐入/],['unmatched',/同频证据不足.*不会恢复/]]) {
    Object.assign(s,{remaining:0,deadlineCheck});
    await page.locator('#explain').filter({hasText:cue}).waitFor();
    assert.equal(await page.textContent('#hz'),'—');
    assert(await button('cancel').isEnabled());
    await visibleStop();
  }
  delete s.deadlineCheck;
  Object.assign(s,mismatch,{remaining:0,reason:'low_level'});
  await page.locator('#reason').filter({hasText:'当前幅度未过初筛'}).waitFor();
  assert.match(await page.textContent('#explain'),/已到期.*不再接受/);
  assert.doesNotMatch(await page.textContent('#explain'),/自动渐入/);
  await visibleStop();
  for (const [reason,label] of [['low_check','仍在检查主峰'],['low_peaks','正在排查相近双音']]) {
    Object.assign(s,{current:0,valid:false,reason});
    await page.locator('#reason').filter({hasText:label}).waitFor();
    assert.equal(await page.textContent('#hz'),'—');
    assert.equal(await page.textContent('#source'),'主峰未确认');
    assert.doesNotMatch(await page.textContent('#explain'),/自动渐入/);
    await visibleStop();
  }
  s.deadlineCheck='unmatched';
  await page.locator('#explain').filter({hasText:'本次不会恢复控制'}).waitFor();
  assert.match(await page.textContent('#explain'),/不再接受新候选.*本次不会恢复控制.*取消/);
  assert(await button('cancel').isEnabled());
  await visibleStop();
  delete s.deadlineCheck;
  s.reason='warmup';
  await page.locator('#explain').filter({hasText:'截止前'}).waitFor();
  assert.match(await page.textContent('#explain'),/已到期/);
  assert.match(await page.textContent('#explain'),/截止前.*复核.*取消/);
  assert.doesNotMatch(await page.textContent('#explain'),/自动渐入|本次不会恢复/); // old firmware
  assert.equal(await page.textContent('#hz'),'—');
  Object.assign(s,{deadlineCheck:'unmatched',reason:'peak_check'});
  await page.locator('#explain').filter({hasText:'本次不会恢复'}).waitFor();
  assert.match(await page.textContent('#explain'),/同频证据不足.*静音复核.*取消/);
  assert.equal(await page.textContent('#cal'),'已有，待锁定');
  assert.match(await page.textContent('#reason'),/双音/);
  await visibleStop();
  s.deadlineCheck='checking';
  await page.locator('#explain').filter({hasText:'同频检查通过'}).waitFor();
  assert.match(await page.textContent('#explain'),/复核通过后可能自动渐入.*取消/);
  assert(await button('cancel').isEnabled());
  await visibleStop();
  s.deadlineCheck='late';
  await page.locator('#explain').filter({hasText:'已来不及完成静音复核'}).waitFor();
  assert.match(await page.textContent('#explain'),/同频检查通过.*本次不会恢复.*取消/);
  assert.doesNotMatch(await page.textContent('#explain'),/可能自动渐入/);
  assert.match(await page.textContent('#reason'),/双音/);
  assert(await button('cancel').isEnabled());
  await visibleStop();
  delete s.deadlineCheck;
  Object.assign(s,priorWait,{mode:'recur',single:true,remaining:7,valid:true});
  await page.waitForSelector('#stale');
  assert.doesNotMatch(await page.textContent('#exit'),/取消等待/);
  assert.match(await page.textContent('#exit'),/急停/);
  assert(await page.isDisabled('#export'));
  await visibleStop();
  Object.assign(s,{mode:'listen',single:false,remaining:0,valid:false,cal:false,candidate:false,reason:'ambiguous'});
  await page.waitForSelector('#stale',{state:'hidden'});
  Object.assign(s,{cal:true,outcome:'cancelled',outcomeMs:2200});
  await recent(/已取消等待/);
  offline=true;
  await page.waitForSelector('#stale');
  assert.equal(await outcome.textContent(),'');
  delete s.outcome;
  assert(await button('continuous').isDisabled() && await page.isDisabled('#export'));
  await visibleStop();
  await stop.click();
  await page.locator('#notice').filter({hasText:'已送达'}).waitFor();
  offline=false;
  await page.waitForSelector('#stale',{state:'hidden'});
  assert.deepEqual(commands.filter(c=>c.session===2),[{session:2,cmd:'stop',seq:1}]);
  // A malformed reading after recovery must not allow exporting the previous sample.
  Object.assign(s,{mode:'listen',output:'false',cal:true,valid:true,reason:'ok'});
  await page.waitForSelector('#stale');
  assert.equal(await page.textContent('#output'),'未知');
  assert(await button('single').isDisabled() && await page.isDisabled('#export'));
  Object.assign(s,{output:false,reason:'future_reason'});
  await page.waitForSelector('#stale',{state:'hidden'});
  assert.match(await page.textContent('#explain'),/未知/);
  assert(await button('single').isDisabled());
  // The service rounds limit to four decimals, so a tiny positive command
  // can round to zero. The inverse and a lock without a valid peak are invalid.
  for (const bad of [{limit:.12,valid:true},{limit:0,valid:false}]) {
    Object.assign(s,{...bad,reason:'ok',target:'atom-update'});
    await page.waitForSelector('#stale');
    assert(await button('single').isDisabled() && await page.isDisabled('#prepare'));
    assert(await page.isDisabled('#export'));
    await visibleStop();
    Object.assign(s,{mode:'control',valid:true,output:true,limit:0,reason:'control'});
    await page.locator('#output').filter({hasText:'是'}).waitFor();
    Object.assign(s,{mode:'listen',output:false,reason:'ok'});
    await page.waitForSelector('#prepare:enabled');
  }
  await page.waitForSelector('#prepare:enabled');
  // A reply after returning to the foreground cannot invite an old approval.
  const slow=holdCommand=gate();
  await button('single').click();
  await slow.started;
  await page.evaluate(()=>document.dispatchEvent(new Event('visibilitychange')));
  await page.waitForSelector('#stale');
  slow.release(204);
  await page.locator('#notice').filter({hasText:'请勿确认'}).waitFor();
  await page.waitForSelector('#stale',{state:'hidden'});
  // A conflicting stop must never replay itself or invite approval of a previous action.
  conflict=true;
  await stop.click();
  await page.locator('#notice').filter({hasText:'停止结果未知'}).waitFor();
  conflict=false;
  s.pending=true;
  await consumePending();
  assert(await page.isVisible('#stale'));
  assert(await page.isDisabled('#prepare') && await page.isDisabled('#export'));
  assert.doesNotMatch(await page.textContent('#notice'),/确认预期操作/);
  dropped=offline=true;
  for (let attempt=0;attempt<2;++attempt) {
    await stop.click();
    await page.locator('#notice').filter({hasText:'停止结果未知'}).waitFor();
  }
  dropped=offline=false;
  await consumePending();
  assert(await page.isVisible('#stale'));
  assert(await page.isDisabled('#export'));
  await visibleStop();
  await stop.click();
  await page.locator('#notice').filter({hasText:'已送达'}).waitFor();
  Object.assign(s,{pending:false,mode:'locked',reason:'clipping',cal:false,valid:false,faults:1});
  await page.locator('#reason').filter({hasText:'削波'}).waitFor();
  assert.match(await page.textContent('#explain'),/排除异常/);
  assert.equal(await page.textContent('#faults'),'1');
  assert.deepEqual(commands.filter(c=>c.session===2).map(c=>[c.cmd,c.seq]),
    [['stop',1],['single',2],['stop',3],['stop',3],['stop',3],['stop',3]]);
  assert.equal(await page.textContent('#source'),'原因码 clipping');
  assert.match(await page.textContent('#exit'),/核实音箱/);
  assert.doesNotMatch(await page.textContent('#exit'),/屏幕键/);
  const modeHelp=page.locator('[aria-label="模式请求"] .note');
  assert(!await modeHelp.isVisible());
  await visibleStop();
  const stopWhileLocked=heldStop=gate();
  await stop.click();
  await stopWhileLocked.started;
  assert.equal(await page.textContent('#mode'),'停止请求中');
  const conditional=/仍在运行或等待.*Lockout.*勿确认复位/;
  assert.match(await page.textContent('#notice'),conditional);
  assert.doesNotMatch(await modeHelp.innerText(),/按本机键/);
  assert.doesNotMatch(await page.textContent('#source'),/原因码/);
  assert.equal(await page.textContent('#raw'),'—');
  stopWhileLocked.release();
  await page.locator('#source').filter({hasText:'原因码 clipping'}).waitFor();
  // A lost stop cannot tell us whether the local panel is still on Reset.
  dropped=offline=true;
  await stop.click();
  await page.locator('#notice').filter({hasText:'停止结果未知'}).waitFor();
  assert.match(await page.textContent('#notice'),/仍在运行或等待/);
  assert.match(await page.textContent('#exit'),/Esc.*短按屏幕键.*Lockout.*勿确认复位/);
  await visibleStop();
  dropped=offline=false;
  await page.locator('#source').filter({hasText:'原因码 clipping'}).waitFor();
  // Delay delivery (not the response) of single#1 and lose stop#2.
  // The device is still advertising next:1. No new mode may reuse it.
  for (const arrivesFirst of [true,false]) {
    revoke=true;
    await page.waitForSelector('#pair');
    assert.match(await page.innerText('#local-stop'),/仍在运行或等待.*Esc.*短按屏幕键.*Lockout.*勿确认复位/s);
    revoke=false;
    Object.assign(s,{mode:'listen',cal:true,reason:'ok',pending:false,valid:true});
    await pair();
    const order=beforeArrival=gate();
    await button('single').click();
    await order.started;
    dropped=true;
    await stop.click();
    await page.locator('#notice').filter({hasText:'停止结果未知'}).waitFor();
    dropped=false;
    await page.waitForSelector('#stale',{state:'hidden'});
    assert(await button('continuous').isDisabled());
    assert(await page.isDisabled('#prepare') && await page.isDisabled('#export'));
    await button('continuous').evaluate(b=>b.click());
    assert.equal(commands.filter(c=>c.session===session).length,2);
    async function deliver() {
      const old=page.waitForResponse(r=>r.url().endsWith('/command') && r.request().postData()==='single');
      order.release();
      assert.equal((await old).status(),arrivesFirst?204:409);
    }
    if (arrivesFirst) {
      await deliver();
      await page.waitForSelector('#stale');
      assert.match(await page.textContent('#notice'),/停止结果未知/);
    }
    const again=heldStop=gate();
    await stop.click();
    await again.started;
    if (!arrivesFirst) await deliver();
    again.release();
    await page.locator('#notice').filter({hasText:'停止请求已送达'}).waitFor();
    assert.deepEqual(commands.filter(c=>c.session===session).map(c=>[c.cmd,c.seq]),
      [['single',1],['stop',2],['stop',2]]);
  }

  // An ordinary command has already timed out in the browser. A fresh
  // next=1 cannot rule out arrival on the other socket just before a stop.
  for (const arrivesFirst of [true,false]) {
    revoke=true;
    await page.waitForSelector('#pair');
    revoke=false;
    Object.assign(s,{mode:'listen',output:false,valid:true,cal:true,reason:'ok',pending:false});
    await pair();
    timedOut=true;
    await button('single').click();
    await page.locator('#notice').filter({hasText:'执行结果未知'}).waitFor();
    await page.waitForSelector('#stale',{state:'hidden'});
    assert.equal(next,1);
    assert(await button('continuous').isDisabled() && await button('listen').isDisabled());
    assert(await page.isDisabled('#prepare') && await page.isDisabled('#export'));
    assert.match(await page.textContent('#confirm'),/请勿确认/);
    await visibleStop();
    unavailable=true;
    if (arrivesFirst) assert.equal(timedOut(),204);
    const finalStop=heldStop=gate();
    await stop.click();
    await finalStop.started;
    if (!arrivesFirst) assert.equal(timedOut(),409);
    assert(!s.pending);
    timedOut=null;
    finalStop.release();
    await page.locator('#notice').filter({hasText:'停止请求已送达'}).waitFor();
    assert.deepEqual(commands.filter(c=>c.session===session).map(c=>[c.cmd,c.seq]),
      [['single',1],['stop',2]]);
    unavailable=false;
    await page.waitForSelector('#stale',{state:'hidden'});
  }

  // Commands can recover while state reads are still returning 503. A new
  // click must be deliverable both with an earlier request and without it.
  for (const inFlight of [true,false]) {
    revoke=true;
    await page.waitForSelector('#pair');
    revoke=false;
    Object.assign(s,{mode:inFlight?'listen':'control',output:!inFlight,reason:inFlight?'ok':'control',pending:false});
    await pair();
    await page.waitForSelector('#export:enabled');
    let delayed;
    if (inFlight) {
      delayed=beforeArrival=gate();
      await button('single').click();
      await delayed.started;
    }
    dropped=unavailable=true;
    const failedRead=page.waitForResponse(r=>r.url().endsWith('/state') && r.status()===503);
    for (let i=0;i<2;++i) {
      await stop.click();
      await page.locator('#notice').filter({hasText:'停止结果未知'}).waitFor();
    }
    await failedRead;
    assert(await page.isVisible('#stale'));
    assert.match(await page.innerText('#guard'),/可能自动开始/);
    dropped=false;
    const finalStop=heldStop=gate();
    await stop.click();
    await finalStop.started;
    if (inFlight) {
      const late=page.waitForResponse(r=>r.url().endsWith('/command') && r.request().postData()==='single');
      delayed.release();
      assert.equal((await late).status(),409);
    }
    finalStop.release();
    await page.locator('#notice').filter({hasText:'停止请求已送达'}).waitFor();
    assert.deepEqual(commands.filter(c=>c.session===session && c.cmd==='stop').map(c=>c.seq),
      inFlight?[2,2,2]:[1,1,1]);
    unavailable=false;
    await page.waitForSelector('#stale',{state:'hidden'});
  }

  // Hold the next read and stop across the 2.5 s expiry of the last valid read.
  const oldRead=holdState=gate();
  await oldRead.started;
  const slowStop=heldStop=gate();
  await stop.click();
  await slowStop.started;
  await page.waitForSelector('#stale');
  assert.match(await page.textContent('#notice'),/正在请求停止/);
  assert.match(await page.innerText('#guard'),/可能自动开始/);
  assert.match(await page.textContent('#explain'),/请勿确认/);
  slowStop.release();
  oldRead.release();
  await page.locator('#notice').filter({hasText:'停止请求已送达'}).waitFor();
  assert.match(await page.innerText('#guard'),/可能自动开始/);
  // The stop receipt is not proof of silence. Expiry must not replace the
  // uncertainty with a generic prompt or clear it on a failed new pairing.
  const previousCount=commands.length;
  revoke=true;
  await page.waitForSelector('#pair');
  for (const reject of [false,true]) {
    if (reject) {
      await page.evaluate(()=>window.dispatchEvent(new Event('pagehide')));
      await page.fill('#code','12345678');
      await page.click('#pair button');
      await page.waitForSelector('#pair-error:not(:empty)');
    }
    assert.match(await page.innerText('#notice'),/会话.*输出未知.*手机无法停止.*停止未确认.*可能自动开始/);
    assert.match(await page.innerText('#local-stop'),/Esc.*屏幕键/);
    const bounds=await page.locator('#guard').boundingBox();
    assert(bounds && bounds.y>=0 && bounds.y+bounds.height<=740);
    assert(!await stop.isVisible() && await page.isDisabled('#export'));
    assert.equal(await page.textContent('#hz'),'—');
    assert.equal(await page.inputValue('#code'),'');
    assert(await page.isVisible('#recovery ol'));
    assert.match(await page.innerText('#recovery'),/Listening.*Web: no code.*Clear network.*Web closing.*Web off.*USB setup/s);
    assert.equal(commands.length,previousCount);
  }
  assert(!upload);
  assert.deepEqual(errors,[]);
  await page.close();
}

(async()=>{
  await tls();
  const browser=await chromium.launch({headless:true,executablePath:process.env.CHROME_BIN});
  try {
    await delayedReplies(browser);
    for (const width of [360,1280]) await replay(browser,width);
    await replay(browser,1280,true);
  }
  finally { await browser.close(); }
})().catch(err=>{console.error(err.message); process.exitCode=1;});
