'use strict';
const el = id => document.getElementById(id);
const show = (id, text) => { el(id).textContent = text; };
const modes = {muted:'静音自检',listen:'仅监听',calibrate:'校准',control:'控制',locked:'保护锁止',
               wait:'等待',withdraw:'撤出',recur:'复现窗口'};
let token = '', seq = 0, report, busy = false, timer, epoch = 0, writing = 0, stopping = false;

function graph(id, history, axis, low, high) {
  const svg = el(id);
  svg.replaceChildren();
  let prev;
  history.forEach((point,i) => {
    if (!point) { prev = null; return; }
    const x = 5 + 310*(16-history.length+i)/15;
    const y = Math.max(4, Math.min(76, 76 - 72*(point[axis]-low)/(high-low)));
    const line = document.createElementNS(svg.namespaceURI, 'path');
    line.setAttribute('d', 'M'+(prev || [x,y])+' L'+[x,y]);
    line.setAttribute('stroke', axis ? '#89bbff' : '#6fe3c2');
    line.setAttribute('stroke-width', '3');
    line.setAttribute('stroke-linecap', 'round');
    svg.append(line);
    prev = [x,y];
  });
}
function paint(s, sync) {
  if (s.maintenance || s.expired) {
    el('upload').disabled = !s.maintenance;
    el('prepare').disabled = true;
    for (const button of document.querySelectorAll('.cmds button')) button.disabled = true;
    el('stale').hidden = true;
    show('mode','维护静音');
    show('output','否');
    show('cal','无效');
    show('notice',s.expired?'上传已过期，请重启':'本机已确认，请上传选定的应用镜像');
    return;
  }
  for (const button of document.querySelectorAll('.cmds button')) button.disabled=false;
  el('maintenance').hidden = !s.target || s.variant==='Launcher';
  el('upload').disabled = true;
  el('prepare').disabled = s.mode!=='listen' || s.pending;
  show('target',s.board+' · 目标 '+(s.target || '不可用'));
  report = s;
  if (sync && Number.isInteger(s.next)) seq = s.next - 1;
  for (const key of ['board','variant','version','events','drops','reason']) show(key, s[key]);
  show('mode', (['control','wait','recur'].includes(s.mode) ? (s.single?'单次 · ':'持续 · '):'') + modes[s.mode]);
  show('output',s.output?'是':'否');
  show('cal',s.cal?'有效':'无效');
  show('hz',s.valid?s.hz.toFixed(2)+' Hz':'—');
  show('db',s.valid?s.db.toFixed(1)+' dBFS':'—');
  show('confidence',s.valid?Math.round(s.confidence*100)+'%':'—');
  show('duration',s.duration.toFixed(1)+' 秒');
  show('limit',(s.limit*100).toFixed(1)+'%');
  show('update',s.variant==='Launcher'?'返回 Launcher 的 SD 或 WebUI 换版':s.target?'本机确认后更新':'未启用，请核对签名与 USB 布局');
  graph('freq',s.history,0,95,105);
  graph('level',s.history,1,-96,0);
  el('stale').hidden = true;
  show('notice',s.pending?'请在设备上核对动作并确认':'已连接 · 每秒更新');
}
function reset() {
  ++epoch;
  uploading=false;
  for (const button of document.querySelectorAll('.cmds button')) button.disabled=false;
  el('upload').disabled=true;
  el('maintenance').hidden=true;
  el('image').value='';
  token = '';
  clearTimeout(timer);
  el('desk').hidden = true;
  el('pair').hidden = false;
  report = undefined;
  show('notice','会话已失效，请在设备上重新配对');
}
async function request(path, body, headers={}) {
  if (token) headers['X-Session'] = token;
  return fetch(path,{method:body===undefined?'GET':'POST',body,headers,cache:'no-store',
    credentials:'omit',redirect:'error',mode:'same-origin',signal:AbortSignal.timeout(2500)});
}
async function poll() {
  const session = token, revision = epoch, idle = !writing;
  try {
    const response = await request('/state');
    if (session !== token || uploading) return;
    if (response.status===403) return reset();
    if (!response.ok) throw Error();
    const data = await response.json();
    if (session === token && revision === epoch) paint(data,idle && !writing);
  } catch {
    el('stale').hidden = false;
    show('notice','状态已过期，请查看本机');
  }
  if (!uploading && token && session === token) timer=setTimeout(poll,1000);
}
el('pair').onsubmit = async event => {
  event.preventDefault();
  if (busy || token) return;
  busy = true;
  const code = el('code').value;
  el('code').value = '';
  try {
    const res = await request('/pair',code);
    if (!res.ok) throw Error();
    const value = await res.text();
    if (!/^[a-f0-9]{48}$/.test(value)) throw Error();
    token = value;
    seq = 0;
    el('pair').hidden = true;
    el('desk').hidden = false;
    poll();
  } catch { show('notice','配对失败，请核对设备地址与限时配对码'); }
  finally { busy=false; }
};
for (const button of document.querySelectorAll('[data-cmd]')) {
  button.onclick = async () => {
    const cmd = button.dataset.cmd;
    if (!token || stopping || (writing && cmd !== 'stop') || (!el('stale').hidden && cmd !== 'stop')) return;
    if (cmd==='maintain' && !el('image').files.length) {
      show('progress','请先选择签名应用镜像');
      return;
    }
    ++epoch;
    ++writing;
    if (cmd === 'stop') stopping=true;
    try {
      const res = await request('/command',cmd,{'X-Sequence':String(++seq)});
      if (!res.ok) throw Error();
      show('notice',button.classList.contains('needs')?'请在 15 秒内在本机确认':'请求已送达，请查看本机状态');
    } catch {
      show('notice','执行结果未知，请在设备上核对。需要停机时请用实体按键');
    } finally { --writing; ++epoch; if (cmd==='stop') stopping=false; }
  };
}
el('export').onclick=()=>{
  if (!report || !el('stale').hidden) return;
  const {events,duration,drops,faults,history}=report;
  const blob = new Blob([JSON.stringify({events,duration:Math.round(duration),drops,faults,history})],
                        {type:'application/json'});
  const link=document.createElement('a');
  link.href=URL.createObjectURL(blob);
  link.download='roomtone.json';
  link.click();
  setTimeout(()=>URL.revokeObjectURL(link.href),1000);
};
let uploading=false;
el('upload').onclick=async()=>{
  const file=el('image').files[0];
  if (!file || !token || !report?.target || uploading || !el('stale').hidden) return;
  uploading=true;
  ++epoch;
  clearTimeout(timer);
  el('upload').disabled=true;
  const xhr=new XMLHttpRequest();
  xhr.open('POST','/firmware');
  xhr.timeout=120000;
  xhr.setRequestHeader('X-Session', token);
  xhr.upload.onprogress=e=>show('progress','上传 '+Math.round(100*e.loaded/file.size)+'% · 等待签名校验');
  xhr.onloadend=()=>{
    token='';
    const ok=xhr.status===200 && xhr.responseText==='restart';
    show('notice',ok?'签名已通过，请手动重启并核对首启自检':'更新未确认，请在本机核对，不要重复提交');
    show('progress',ok?'启动槽已提交，首启失败时回滚':'保留静音。核对旧版本和备份，必要时使用已核实的 USB 恢复流程。');
  };
  xhr.send(file);
};
window.addEventListener('pagehide',reset);
