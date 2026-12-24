// Linux only. Isolate NSS from the user's profile. No ignored TLS errors,
// route interception, access to a real station or persisted application data.
'use strict';
const {chromium}=require('playwright-core');
const assert=require('node:assert/strict');
const {execFileSync,spawn}=require('node:child_process');
const fs=require('node:fs');
const https=require('node:https');
const os=require('node:os');
const path=require('node:path');
const readline=require('node:readline');
const {once}=require('node:events');

function identity(home) {
  const db=path.join(home,'.pki/nssdb');
  fs.mkdirSync(db,{recursive:true});
  function run(tool,...args) {
    return execFileSync(tool,args,{cwd:home,stdio:['ignore','pipe','ignore']});
  }
  run('certutil','-N','--empty-password','-d','sql:'+db);
  const req=['req','-newkey','rsa:2048','-nodes'];
  run('openssl',...req,'-x509','-days','1','-subj','/CN=Loop Test CA','-keyout','ca.key',
      '-addext','basicConstraints=critical,CA:TRUE','-out','ca.pem');
  run('openssl',...req,'-subj','/CN=127.0.0.1','-keyout','site.key','-out','site.csr');
  fs.writeFileSync(path.join(home,'ext'),'subjectAltName=IP:127.0.0.1\nextendedKeyUsage=serverAuth\nbasicConstraints=CA:FALSE\n');
  run('openssl','x509','-req','-in','site.csr','-days','1','-CA','ca.pem','-CAkey','ca.key',
      '-CAcreateserial','-extfile','ext','-out','site.pem');
  run('certutil','-A','-d','sql:'+db,'-n','loop','-t','C,,','-i','ca.pem');
  return {key:fs.readFileSync(path.join(home,'site.key')),cert:fs.readFileSync(path.join(home,'site.pem'))};
}
function bridge(origin) {
  const child=spawn(process.argv[2],[origin],{stdio:['pipe','pipe','inherit']});
  const queue=[];
  const lines=readline.createInterface({input:child.stdout});
  lines.on('line',line=>queue.shift().resolve(line));
  child.on('exit',()=>queue.splice(0).forEach(p=>p.reject(Error('handler exited'))));
  function call(...fields) {
    return new Promise((resolve,reject)=>{
      assert(child.exitCode===null && !fields.some(s=>/[\r\n\t]/.test(s)));
      queue.push({resolve,reject});
      child.stdin.write(fields.join('\t')+'\n');
    });
  }
  return {call,close:()=>child.stdin.end()};
}
async function test(home) {
  const tls=identity(home);
  const server=https.createServer(tls);
  const foreign=https.createServer(tls,(_req,res)=>res.end('<title>second origin</title>'));
  server.listen(0,'127.0.0.1');
  await once(server,'listening');
  const origin='https://127.0.0.1:'+server.address().port;
  const {call,close}=bridge(origin);
  let id=0, browser;
  server.on('secureConnection',socket=>{
    socket.number=++id;
    socket.once('close',()=>call('lost',socket.number).catch(()=>{}));
  });
  server.on('request',async(req,res)=>{
    try {
      const url=req.url;
      res.setHeader('Cache-Control','no-store');
      if(req.method==='GET' && ['/', '/app.js'].includes(url)) {
        res.setHeader('Content-Type',url==='/'?'text/html; charset=utf-8':'application/javascript');
        return res.end(fs.readFileSync('firmware/web/'+(url==='/'?'index.html':'app.js')));
      }
      if(!['/pair','/state','/command','/firmware'].includes(url)) return res.writeHead(404).end();
      let body='';
      for await(const chunk of req) {
        body+=url==='/firmware'?chunk.toString('hex'):chunk.toString();
        assert(body.length<=(url==='/firmware'?8192:32));
      }
      const h=req.headers;
      const [code,data]= (await call('http',req.socket.number,req.method,url,h.origin||'',
        h['x-sequence']||'',h['x-session']||'',body)).split('\t');
      res.writeHead(Number(code),{'Content-Type':url==='/state'?'application/json':'text/plain'});
      res.end(data);
    } catch {res.writeHead(500).end();}
  });
  try {
    await call('start');
    await assert.rejects(new Promise((ok,fail)=>https.get(origin,{ca:[],agent:false},ok).once('error',fail)),
      e=>['UNABLE_TO_VERIFY_LEAF_SIGNATURE','UNABLE_TO_GET_ISSUER_CERT_LOCALLY'].includes(e.code));
    browser=await chromium.launch({executablePath:process.env.CHROME_BIN,
      env:{...process.env,HOME:home,XDG_CONFIG_HOME:home,XDG_DATA_HOME:path.join(home,'.local/share')},
      args:['--no-proxy-server','--disable-background-networking','--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1']});
    const page=await browser.newPage({viewport:{width:360,height:740}});
    page.setDefaultTimeout(6000);
    await page.goto(origin);
    const other=await browser.newPage();
    await other.goto(origin);
    other.setDefaultTimeout(6000);
    async function press(client,path,selector,status) {
      const [response]=await Promise.all([client.waitForResponse(origin+path),client.click(selector)]);
      assert.equal(response.status(),status);

    }
    async function pair(current) {
      const pin=current || await call('pair');
      await page.fill('#code',pin);
      await press(page,'/pair','button[type=submit]',200);
      await page.waitForSelector('#desk');
      return pin;
    }
    const prefix=process.argv[3], atom=prefix==='A16-', launcher=prefix==='LNC-';
    assert(['ADV-','A16-','LNC-'].includes(prefix));
    const command=cmd=>press(page,'/command','[data-cmd='+cmd+']',204);
    async function checkActions() {
      await page.waitForSelector('[data-cmd=single]:enabled');
      assert.equal(await page.textContent('#mode'),'仅监听');
      assert.equal(await page.textContent('#board'),atom?'AtomS3R V1B + A166':'Cardputer ADV');
      assert.equal(await page.textContent('#variant'),launcher?'Launcher':'Standalone');
      assert.equal(await page.textContent('#candidateOnly'),'0.01 秒');
      assert.equal(await page.textContent('#events'),'0');
      assert.match(await page.textContent('#explain'),/曾有候选音.*尚未锁定/);
      assert((await page.textContent('#version')).startsWith(prefix));
      assert.match(await page.textContent('#confirm'),atom?/长按屏幕键/:/Enter/);
      await command('single');
      await call('prompt');
      await call('mismatch');
      await page.locator('#outcome').filter({hasText:'单次未启动'}).waitFor();
      assert.match(await page.textContent('#outcome'),/主频与校准不符/);
      assert.equal(await page.textContent('#mode'),'仅监听');
      assert.equal(await page.textContent('#output'),'否');
      await command('continuous');
      assert.equal(await page.textContent('#outcome'),'');
      await call('prompt');
      await call('confirm');
      await page.locator('#mode').filter({hasText:'持续 · 等待'}).waitFor();
      assert.match(await page.textContent('#exit'),atom?/屏幕键.*取消/:launcher?/Esc.*锁止/:/Esc.*取消/);
      const stop=await page.locator('[data-cmd=stop]').boundingBox();
      assert(stop && stop.y>=0 && stop.y+stop.height<=740);
    }
    if(!launcher) {
      await pair();
      await checkActions();
      await command('cancel');
      await call('listen');
      await page.locator('#outcome').filter({hasText:'已取消等待'}).waitFor();
      assert.equal(await page.textContent('#mode'),'仅监听');
      await page.waitForSelector('#prepare:enabled');
      const buffer=Buffer.alloc(4096);
      buffer[0]=0xe9;
      buffer[1]=2;
      buffer.writeUInt32LE(256,28);
      buffer.writeUInt32LE(0xabcd5432,32);
      buffer.writeUInt32LE(8,36);
      buffer.write(prefix+'b'.repeat(27),48);
      buffer.write('roomtone',80);
      buffer[4095]=86;
      await page.setInputFiles('#image',{name:'trial.bin',mimeType:'application/octet-stream',buffer});
      await press(page,'/command','#prepare',204);
      assert(await page.isDisabled('#upload'));
      await call('maintain');
      await press(page,'/firmware','#upload',200);
      await page.waitForFunction(()=>document.querySelector('#notice').textContent.includes('手动重启'));
      await call('boot');
      console.log(prefix,'TLS maintenance, physical confirmation, audio drain, RAM upload and trial boot');
      return;
    }
    const code=await call("pair");
    // Different port, same loopback address space. Chromium need not grant
    // public-to-private network permission before the Origin check can run.
    foreign.listen(0,'127.0.0.1');
    await once(foreign,'listening');
    await other.goto('https://127.0.0.1:'+foreign.address().port);
    const [cross]=await Promise.all([other.waitForResponse(origin+'/pair'),
      other.evaluate(([url,body])=>fetch(url,{method:'POST',mode:'no-cors',body}).then(()=>true),[origin+'/pair',code])]);
    assert.equal(cross.status(),403);
    await pair(code);
    await page.waitForFunction(()=>document.querySelector('#mode').textContent==='仅监听');
    await other.goto(origin);
    await other.fill('#code',code);
    await press(other,'/pair','button[type=submit]',403);
    await command('listen');
    await call('listen');
    const replay=()=>page.evaluate(async()=> (await request('/command','listen',{'X-Sequence':'1'})).status);
    assert.equal(await replay(),409);
    await checkActions();
    await command('stop');
    await call('stop');
    await call('revoke');
    assert.equal(await replay(),403);
    await page.reload();
    await pair();
    for (const change of ['renumber','disconnect']) {
      await command('listen');
      assert.equal(await replay(),409); // live session, duplicate sequence
      await call(change);
      await call('start');
      assert.equal(await replay(),403); // old authorization cannot recover
      await page.reload();
      await pair();
    }
    await call('expire');
    assert.equal(await replay(),403);
    assert(await page.evaluate(()=>!localStorage.length && !sessionStorage.length && !document.cookie));
    console.log('Verified loopback TLS, firmware handler, two clients, replay, physical confirmation, stop, revoke, address change, reconnect and expiry');
  } finally {
    if(browser) await browser.close();
    foreign.close();
    foreign.closeAllConnections();
    server.close();
    server.closeAllConnections();
    close();
  }
}
const home=fs.mkdtempSync(path.join(os.tmpdir(),'roomtone-tls-'));
test(home).catch(e=>{console.error(e.name,e.stack.split('\n').filter(l=>l.includes('loop.cjs')).slice(-2));process.exitCode=1;})
  .finally(()=>fs.rmSync(home,{recursive:true,force:true}));
