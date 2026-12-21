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

async function replay(browser,width) {
  const page=await browser.newPage({viewport:{width,height:844}});
  let token=crypto.randomBytes(24).toString('hex');
  const pin=String(crypto.randomInt(10000000,100000000));
  const calls=[];
  let uploads=0;
  let offline=false, delay=false, sendLate, signalHeld;
  const held = new Promise(resolve=>{signalHeld=resolve;});
  const s={board:'Cardputer ADV',variant:width<500?'Launcher':'Standalone',version:'lnc-'+'X'.repeat(27),
    mode:'listen',cal:true,output:false,valid:true,hz:99.6,db:-26,confidence:.97,
    events:3,duration:28,drops:0,faults:0,limit:0,reason:'ok',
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
      return route.fulfill({body:'restart'});
    }
    if (url.pathname==='/state') {
      if (s.reboot) return route.fulfill({status:403});
      const json={...s,next:calls.length+1};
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
    s.pending=req.postData()==='single';
    if (!s.pending) s.mode='locked';
    return route.fulfill({status:204});
  });
  page.setDefaultTimeout(5500);
  await page.goto('https://room.test/');
  await page.fill('#code',pin);
  await page.click('#pair button');
  await page.waitForSelector('#freq path',{state:'attached'});
  assert.equal(await page.locator('#level path').count(),15);
  assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
  delay=true;
  await Promise.race([held, page.waitForTimeout(2200)]);
  assert(sendLate);
  await page.click('[data-cmd=single]');
  await page.locator('#notice').filter({hasText:'确认'}).waitFor();
  sendLate();
  await page.waitForTimeout(180);
  await page.click('[data-cmd=stop]');
  await page.locator('#notice').filter({hasText:'已送达'}).waitFor();
  assert.deepEqual(calls,['single','stop']);
  s.mode='listen';
  await page.click('[data-cmd=single]');
  await page.locator('#notice').filter({hasText:'确认'}).waitFor();
  assert.equal(await page.textContent('#output'),'否');
  s.mode='wait'; s.single=true; s.pending=false; // simulated physical confirmation
  await page.locator('#mode').filter({hasText:'单次'}).waitFor();
  offline=true;
  await page.waitForSelector('#stale');
  offline=false;
  await page.waitForSelector('#stale',{state:'hidden'});
  await page.click('[data-cmd=stop]');
  await page.locator('#mode').filter({hasText:'锁止'}).waitFor();
  assert.deepEqual(calls,['single','stop','single','stop']);
  const download=page.waitForEvent('download');
  await page.click('#export');
  const summary=JSON.parse(fs.readFileSync(await (await download).path(),'utf8'));
  assert.deepEqual(Object.keys(summary).sort(),['drops','duration','events','faults','history']);
  if (process.env.PREVIEW) await page.screenshot({path:'build/web-'+width+'.png',fullPage:true});
  if (width===360) {
    assert.equal(await page.locator('#maintenance').isVisible(),false);
  } else {
    s.mode='listen';
    s.target='adv-'+'Y'.repeat(27);
    await page.waitForSelector('#maintenance');
    await page.setInputFiles('#image',{name:'fixture.bin',mimeType:'application/octet-stream',buffer:Buffer.alloc(4096)});
    await page.click('#prepare');
    await page.locator('#notice').filter({hasText:'确认'}).waitFor();
    assert.equal(uploads,0);
    s.maintenance=true;
    await page.locator('#mode').filter({hasText:'维护静音'}).waitFor();
    assert.equal(await page.locator('.cmds button:disabled').count(),5);
    s.reboot=true;
    await page.waitForSelector('#pair');
    token=crypto.randomBytes(24).toString('hex');
    calls.length=0;
    s.reboot=s.maintenance=false;
    await page.fill('#code',pin);
    await page.click('#pair button');
    await page.waitForSelector('#maintenance');
    assert.equal(await page.locator('.cmds button:enabled').count(),5);
    await page.click('[data-cmd=stop]');
    await page.locator('#mode').filter({hasText:'锁止'}).waitFor();
    assert.deepEqual(calls,['stop']);
    s.mode='listen';
    await page.setInputFiles('#image',{name:'fixture.bin',mimeType:'application/octet-stream',buffer:Buffer.alloc(4096)});
    await page.click('#prepare');
    await page.locator('#notice').filter({hasText:'确认'}).waitFor();
    s.maintenance=true;
    await page.click('#upload');
    await page.locator('#progress').filter({hasText:'启动槽已提交'}).waitFor();
    assert.equal(uploads,1);
  }
  await page.close();
  console.log(width,'pair, graphs, confirmation, disconnect, stop, anonymous export passed');
}
(async()=>{
  await tls();
  const browser=await chromium.launch({headless:true,executablePath:process.env.CHROME_BIN});
  try { for (const width of [360,1280]) await replay(browser,width); }
  finally { await browser.close(); }
})().catch(err=>{console.error(err.message); process.exitCode=1;});
