'use strict';
const el = id => document.getElementById(id);
const show = (id, text) => { el(id).textContent = text; };
const bandLow = 90, bandHigh = 110;
const recurrenceSeconds = 30;
const inBand = hz => Number.isFinite(hz) && hz >= bandLow && hz <= bandHigh;
const modes = {muted:'静音自检',listen:'仅监听',calibrate:'校准',control:'控制',locked:'保护锁止',
               wait:'等待',withdraw:'撤出',recur:'复现窗口'};
function graph(id, history, axis, low, high) {
  const svg = el(id);
  svg.replaceChildren();
  let prev;
  history.forEach((point,i) => {
    if (!point) { prev = null; return; }
    if (prev && !axis && history[i-1][2]!==point[2]) prev=null;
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

const lockReasons = {
  frequency:'主频与控制条件不符', verify:'校准复核异常', stop:'收到停止信号',
  panel:'本机按键或显示未就绪', transport:'采放通道异常', sequence:'音频块序号中断',
  deadline:'音频块未按时完成', clock:'时钟异常', changed:'配置已变化', config:'配置无效',
  lost_lock:'控制确认未通过', clipping:'输入出现削波', amplification:'检测到异常放大',
  weak_path:'校准响应超出可信范围', unstable_probe:'校准响应不稳定', background:'校准时背景发生变化',
  mismatch:'声路或外源不再匹配', output:'输出许可失效', nonfinite:'采样值异常',
  gap:'数据流中断', invalid_sample:'无效采样', probe_index:'校准探测顺序异常', invalid:'输出值异常',
  stale_model:'校准模型已失效', invalid_path:'声路模型无效', enable:'控制启动失败', mode:'控制状态不一致',
  history:'输出历史不一致', stale:'读数已失效'
};

const reasons = {
  ...lockReasons,
  warmup:'正在积累样本', silence:'当前未检出目标嗡声', weak_tone:'带内信号太弱',
  low_prominence:'主峰与背景不够分明', ambiguous:'证据不足，无法确认唯一主峰',
  unstable:'主频还不稳定', out_of_band:`主峰超出 ${bandLow}–${bandHigh} Hz`, stabilizing:'正在确认稳定性',
  peak_check:'正在排查相近双音', ok:'已锁定主峰', uncalibrated:'缺少有效校准', frequency:'主频与校准不匹配',
  retry_level:'幅度初筛短暂中断，正在重新取样。请勿调高音量',
  retry_peak:'上轮主峰不突出，正在重新采样', retry_range:'上轮主峰超出范围，正在重新采样',
  retry_unstable:'上轮主频不稳，正在重新采样', retry_ambiguous:'上轮无法确认单峰，正在重新采样',
  cal_frequency:'主频与校准不匹配', event_frequency:'主频与上次控制频率不符',
  low_level:'当前幅度未过初筛，保持静音', low_cal:'幅度未过初筛，主峰与校准不符',
  low_event:'幅度未过初筛，主峰与上次控制频率不符',
  low_check:'幅度未过初筛，仍在检查主峰', low_peaks:'幅度未过初筛，正在排查相近双音',
  probe:'本机已确认校准探测', verify:'正在静音核验校准', relock:'正在重新锁定',
  wait:'等待符合条件的嗡声', recheck:'正在重新核对主频', control:'已进入控制',
  source_lost:'外源可能已消失', quiet:'已检测到停声', recur:'等待同一事件复现',
  expired:'单次复现窗口已结束', cancel:'已收到撤销请求',
  boot:'正在自检', reset:'正在重新自检', listen:'当前仅监听'
};
const localKeys = '本机急停或退出等待：ADV 按 Esc，Atom 短按屏幕键。见 Lockout 勿确认复位';
const exitAdvice = '若本机仍在运行或等待，请立即用本机键退出。';
let session, pairing;

function notice(text, warn=false) {
  show('notice',text);
  el('notice').toggleAttribute('data-warn',warn);
}

// Only the device knows whether a confirmed action actually ran. Keep the
// short-lived result separate from both the HTTP receipt and the live reading.
function outcomeText(s) {
  if (s.mode!=='listen' || s.pending || s.output || !Object.hasOwn(reasons,s.reason) ||
      typeof s.verifying!=='boolean') return '';
  const mode=s.outcome==='continuous_no_cal' || s.outcome==='continuous_frequency'?'持续':'单次';
  switch (s.outcome) {
    case 'cal_no_peak':
      return '校准未启动。确认时没有锁定主峰。'+(s.verifying?'请等复核完成。':s.reason==='frequency'?'原校准与当前主频不匹配。':s.cal?'原校准仍有效。':s.valid?'请核对当前主频。':'请先等主峰稳定。');
    case 'single_no_cal': case 'continuous_no_cal':
      if (s.reason==='frequency') return mode+'未启动。确认时校准尚未完成，当前主频与校准不符。';
      return mode+'未启动。'+(s.cal?'确认时校准尚未完成。现在已就绪，需要时请重新选择。':
        s.verifying?'校准仍在复核，请稍候。':'确认时没有有效校准，请先在本机核对。');
    case 'single_frequency': case 'continuous_frequency':
      return mode+'未启动。确认时主频与校准不符，请核对声源和配置。';
    case 'cancelled': return '已取消等待。再次启用需在本机确认。';
    case 'expired': return '单次已结束。未能在时限内确认复现，不会自动重启控制。';
    default: return '';
  }
}

function clearOutcome(c) {
  clearTimeout(c?.outcomeTimer);
  show('outcome','');
}

function showOutcome(c,s,requested) {
  const text=outcomeText(s);
  if (!text || c.stopNotice || c.stopUncertain || c.superseded ||
      !Number.isInteger(s.outcomeMs) || s.outcomeMs>3000) return clearOutcome(c);
  // Subtract the entire round trip. A late response cannot restart the timer.
  const left=s.outcomeMs-(performance.now()-requested);
  if (!(left>0)) return clearOutcome(c);
  const message='刚才 · '+text;
  if (el('outcome').textContent!==message) show('outcome',message);
  clearTimeout(c.outcomeTimer);
  c.outcomeTimer=setTimeout(()=>{if (session===c) clearOutcome(c);},left);
}

// Durations are counts of 8 ms observation blocks, independent of polling.
function knownDuration(value) {
  if (!Number.isFinite(value) || value<0) return false;
  const ms=Math.round(value*1000);
  return Number.isSafeInteger(ms) && ms%8===0 && ms/1000===value;
}

function seconds(value) {
  return knownDuration(value) ? value.toFixed(2)+' 秒' : '—';
}

function lockoutHint(reason) {
  switch (reason) {
    case 'weak_path': return '响应可能偏高或偏低。核对麦克风、音箱和声路，不要调高音量。';
    case 'unstable_probe': return '检查探测时声音或设备位置是否有变化。';
    case 'background': return '检查校准时周围的声音是否有变化。';
    case 'mismatch': return '核对嗡声和声路，另行确认音箱是否已停声。';
    case 'lost_lock': return '检查嗡声是否稳定，留意是否有两个相近的峰。';
    case 'frequency': return '核对嗡声主频与本次校准频率。';
    case 'amplification': return '保持音箱静音，检查麦克风和音箱的位置及连接。';
    case 'clipping': return '检查麦克风输入增益，不要调高音量。';
    case 'transport': return '检查采放通道与接线。';
    case 'deadline': case 'clock': return '检查音频时序和任务负载。';
    case 'stop': return '请独立确认音箱已停声。';
    default: return '请在本机核对原因码。';
  }
}

function explain(s) {
  if (s.mode==='locked') return '保持停测。'+lockoutHint(s.reason)+'排除异常后才可在本机手动复位并自检，再次启用前须重新校准。';
  if (s.mode==='muted') return '静音自检中。等待本机完成检查，不能据此判断环境是否安静。';
  if (s.mode==='calibrate') return '校准可能有短暂探测输出。异常时立即按本机键停止。';
  if (s.mode==='control') return '控制时跟踪推定外源。麦克风测到的是残差，不能据此确认耳位降噪。';
  if (s.mode==='withdraw') return '正在撤出并复核停声。若仍有异常声音，立即用本机键停止。';
  if (s.mode==='recur') {
    if (s.remaining>0)
      return '单次复现窗口还剩 '+s.remaining+' 秒。同频复核通过后可能自动渐入，可随时取消。';
    if (!s.candidate || belowTrigger.includes(s.reason) || (s.valid && s.reason==='recur'))
      return s.deadlineCheck==='unmatched'
        ? '单次复现窗口已到期，不再接受新候选。本次不会恢复控制，可随时取消。'
        : '单次复现窗口已到期，不再接受新候选。可随时取消。';
    if (s.deadlineCheck==='late')
      return '截止前同频检查通过，但已来不及完成静音复核。本次不会恢复控制，可随时取消。';
    if (s.deadlineCheck==='unmatched')
      return '复现窗口已到期，截止前同频证据不足。仅继续静音复核，本次不会恢复控制，可随时取消。';
    if (s.deadlineCheck==='checking')
      return '复现窗口已到期，截止前同频检查通过。静音复核通过后可能自动渐入，可随时取消。';
    return '复现窗口已到期，仅截止前的候选可继续静音复核。能否恢复还要看截止前同频证据，可随时取消。';
  }
  if (s.mode==='wait') {
    const history=s.afterQuiet?'信号曾减弱，已撤出控制。':'';
    const check=s.reason==='frequency' || s.reason==='low_cal'?'可取消后核对主频与校准。':
      s.reason==='peak_check'?'仍在分辨主峰，暂不输出。':'';
    return history+check+(s.single?'单次已就绪。':'持续等待中。')+'复核通过后可能自动渐入，可随时取消。';
  }
  if (s.reason==='frequency') return s.calibrationHz===undefined
    ? '保持仅监听。未报告校准频率，请核对声源和配置。'
    : '保持仅监听。先核对声源和配置，请勿反复确认。';
  if (s.pending) return '设备正在等待本机确认。请核对动作与设备，不确定时按取消。';
  if (checkingCalibration(s)) return '校准探测已结束，正在静音复核。请等待结果，无需再次探测。';
  if (s.reason==='peak_check') return s.cal
    ? '校准有效。已听到候选音，暂不能确认只有一个主峰。请继续静默监听，等复核完成。'
    : '已听到候选音，暂不能确认只有一个主峰。请继续静默监听，等复核完成再校准。';
  if (s.reason==='ambiguous') return '可能存在竞争峰，也可能是噪声干扰。继续监听，等主峰稳定后再核对校准。';
  if (!Object.hasOwn(reasons,s.reason)) return '原因未知。保持仅监听，查看本机和下方状态原因码。';
  if (s.reason==='silence' && !s.valid && !s.candidate && !s.events && !s.current && !s.duration &&
      s.history.every(point=>point===null) && knownDuration(s.candidateOnly) && s.candidateOnly>0)
    return '曾有候选音，尚未锁定主峰。证据不足以判断降噪效果，请继续静默监听。';
  if (!s.cal) return '保持仅监听。需稳定锁定并在本机单独确认校准，才可申请控制。';
  if (s.valid) return '保持仅监听。锁频只表示识别到主峰。';
  return '继续静默监听。没有稳定锁定的读数时，无法判断降噪效果。';
}

function clearReadings() {
  el('desk').removeAttribute('data-alert');
  for (const id of ['hz','db','output','cal','confidence','peak','events','current','duration','candidateOnly','faults','drops','limit','raw'])
    show(id,'—');
  show('source','主频');
  for (const id of ['freq','level']) el(id).replaceChildren();
}

const belowTrigger=['low_level','low_cal','low_event','low_check','low_peaks'];
const levelOnly=['warmup','retry_level','weak_tone','silence','retry_peak','retry_range','retry_unstable','retry_ambiguous'];
const waitingDetector=[...levelOnly,'low_prominence','out_of_band','unstable','stabilizing'];

function sourceText(s,waiting) {
  if (s.mode==='locked') return /^[a-z][a-z0-9_]{0,15}$/.test(s.reason)?'原因码 '+s.reason:'原因码待核对';
  if (belowTrigger.includes(s.reason)) return s.valid?'最近锁定的麦克风主频':'主峰未确认';
  if (s.valid) return s.external?'推定外源主频':'麦克风主频';
  if (!s.candidate) return '尚无锁定读数';
  if (waiting && levelOnly.includes(s.reason)) return '仅过幅度初筛 · 主峰未确认';
  if (waiting && ['wait','recur'].includes(s.reason)) return '候选信号 · 主峰未确认';
  if (['low_prominence','out_of_band','unstable','ambiguous'].includes(s.reason)) return '主峰未确认';
  return '候选主峰 · 复核中';
}

function calibrationText(s) {
  if (!s.cal) return checkingCalibration(s)?'复核中':'无效';
  if (!s.valid && ['wait','recur'].includes(s.mode)) return '已有，待锁定';
  if (s.reason==='low_level' || s.reason==='low_event') return '与最近主峰相符';
  if (s.reason==='low_cal') return '已有，与最近主峰不符';
  if (s.reason==='event_frequency') return '与当前主频相符';
  if (['cancel','expired','listen'].includes(s.reason) ||
      (s.valid && ['wait','recur'].includes(s.reason))) return '已有，待核对';
  if (s.reason==='frequency' && s.mode==='recur') return '已有，待核对';
  if (s.reason==='frequency' || s.reason==='cal_frequency') return '已有，当前不适用';
  return '有效';
}

// Keep the reported thousandths, with at least two places for whole Hz.
const formatHz = hz => hz.toFixed(3).replace(/0$/,'')+' Hz';

function showState(s) {
  // At the deadline older firmware could still report the spectrum
  // preceding a fresh trigger. Preserve cancellation and the mode,
  // never attribute that old lock or mismatch to the new candidate.
  const oldLock=s.mode==='recur' && !s.remaining && s.deadlineCheck===undefined &&
    s.valid && ['frequency','recur'].includes(s.reason);
  // On older builds expiry or cancellation can discard the run
  // before clearing its last peak. A new session can also receive
  // "listen" in place of that instantaneous exit reason.
  const ended=s.mode==='listen' && ['expired','cancel','listen'].includes(s.reason) &&
    (s.valid || s.candidate);
  if (oldLock || ended) s={...s,valid:false,candidate:!ended,current:null};
  const atom=s.board==='AtomS3R V1B + A166';
  const launcher=s.variant==='Launcher';
  const waiting=['wait','recur'].includes(s.mode);
  const locked=s.mode==='locked';
  show('exit',locked?'请核实音箱已停声，查看本机':
    atom?(waiting?'本机按屏幕键取消等待':'本机急停请按屏幕键'):
    s.board!=='Cardputer ADV'?localKeys:!waiting?'本机急停请按 Esc':
    launcher?'本机 Esc 急停并锁止':'本机按 Esc 取消等待');
  for (const key of ['board','variant','version','events','drops','faults']) show(key,s[key]);
  const kind=['control','wait','withdraw','recur'].includes(s.mode) ? (s.single?'单次 · ':'持续 · '):'';
  show('mode',kind+modes[s.mode]);
  show('raw',s.reason || '—');
  // Older snapshots use one code for both recurrence references.
  const reference=s.calibrationHz ?? s.previousHz;
  const labels=locked?lockReasons:reasons;
  const reason=oldLock?'正核对截止前的候选，当前主峰未知':
    waiting && s.reason==='warmup'?'正在积累样本。幅度初筛若中断，将重新取样':
    s.mode==='recur' && s.reason==='frequency'?'主频与校准或上次控制频率不符':
    s.afterQuiet && s.reason==='quiet'?'停声复核完成':
    Object.hasOwn(labels,s.reason)?labels[s.reason]:'请在本机核对原因';
  show('reason',reference===undefined?reason:reason+'（'+formatHz(reference)+'）');
  show('explain',explain(s)+(reference===undefined?'':'频差超过 0.05 Hz。'));
  el('desk').toggleAttribute('data-alert',locked);
  show('output',s.output?'是':'否');
  show('cal',oldLock?'已有，待核对':calibrationText(s));
  show('hz',s.valid?formatHz(s.hz):'—');
  show('source',oldLock || ended?'上段读数未沿用':sourceText(s,waiting));
  show('db',s.valid?s.db.toFixed(1)+' dBFS':'—');
  show('confidence',s.valid?(s.confidence*100).toFixed(1).replace(/\.0$/,'')+'%':'—');
  show('peak',s.valid && Number.isFinite(s.prominence)?s.prominence.toFixed(1)+' dB':'—');
  for (const id of ['duration','current','candidateOnly']) show(id,seconds(s[id]));
  show('limit',(s.limit*100).toFixed(1)+'%');
  show('update',launcher?'返回 Launcher 的 SD 或 WebUI 换版':s.target?'需在本机确认':'未启用，请核对签名与 USB 布局');
  graph('freq',s.history,0,bandLow,bandHigh);
  graph('level',s.history,1,-96,0);
  el('maintenance').hidden = !s.target || launcher;
  show('target',s.target && !launcher ? s.board+' · 目标 '+s.target:'');
  show('confirm',s.mode==='listen' && s.reason==='frequency'?'主频与校准不符，暂不确认单次或持续。不确定时请取消。':
    locked?'仅监听和取消都不能解除锁止，请在本机排查。勿确认旧请求。':
    s.pending?'只确认本机显示且符合预期的操作。若不确定，请取消。':
    s.mode!=='listen'?'停止可撤销控制，进入监听后才可申请新模式。':
    checkingCalibration(s)?'正在复核校准，结果出来后再选择模式。':
    !s.cal?'未校准，单次与持续不可用。':
    '单次和持续须在本机限时确认。'+(atom?'看清选项后另长按屏幕键 800 毫秒。':'看清选项后另按 Enter。'));
}

function consistentLocks(s,priorControl) {
  if (!knownDuration(s.current) || !knownDuration(s.duration) || s.valid!==(s.current>0)) return false;
  const ended=s.events-(s.valid?1:0);
  const elapsed=Math.round(s.duration*1000)-Math.round(s.current*1000);
  // An active lock can be one block old. Each ended lock took at least
  // one block. Before withdrawal, one also covered enable and its first
  // successful reply. Counts can contradict a claim, never establish it.
  if (!ended) return !priorControl && elapsed===0;
  return ended>0 && elapsed>=(ended+(priorControl?1:0))*8;
}

function possibleRecurrenceTime(s) {
  // Withdrawal resets the tracker. The first spectrum takes 1 s and
  // 40 more 100 ms reports are needed to lock (Tracker::analyze).
  // Rounded-up seconds give an exclusive upper bound. Past zero a
  // surviving run is itself limited to 751 blocks, well below 30 s.
  const upper=Math.min(recurrenceSeconds,recurrenceSeconds+1-s.remaining);
  if (s.reason==='quiet') return s.remaining===recurrenceSeconds;
  if (s.valid || ['peak_check','low_peaks','out_of_band','retry_range'].includes(s.reason))
    return s.current+5<upper;
  if (['recheck','low_check','stabilizing','ambiguous','low_prominence','unstable',
       'retry_ambiguous','retry_peak','retry_unstable'].includes(s.reason)) return upper>1;
  return true;
}

function validDeadline(s) {
  // Older firmware did not report the pre-deadline decision.
  const check=s.deadlineCheck;
  if (check===undefined) return true;
  if (s.mode!=='recur' || s.remaining!==0) return false;
  if (belowTrigger.includes(s.reason) || (s.reason==='recur' && !s.candidate)) return check==='unmatched';
  if (!s.candidate) return false;
  // After one second the guard revokes a rejected spectrum. A weak
  // report clears the tracker and cannot finish a fresh check in time.
  if (check==='unmatched') return !s.valid && ['warmup','retry_level','weak_tone','peak_check','recheck'].includes(s.reason);
  if (check==='late') return ['peak_check','recheck'].includes(s.reason);
  // A run with time left has at most 749 tracked blocks. Even the
  // earliest possible lock (block 625) covers at most one second.
  return check==='checking' && s.current<=1 && ['warmup','retry_level','peak_check','recheck'].includes(s.reason);
}

function validWaiting(s) {
  // Never infer a withdrawal from a previous connection or the lock count.
  if (s.afterQuiet!==undefined && typeof s.afterQuiet!=='boolean') return false;
  const recur=s.mode==='recur';
  if (s.afterQuiet && (s.mode!=='wait' || s.single)) return false;
  if (recur && !possibleRecurrenceTime(s)) return false;
  if (!validDeadline(s)) return false;
  if (!recur && s.mode!=='wait')
    return !s.reason.startsWith('retry_') && !belowTrigger.includes(s.reason) &&
      !['event_frequency','cal_frequency'].includes(s.reason);
  // A confirmed peak cannot fail the tracker's original thresholds.
  if (s.valid && (s.prominence<10 || s.confidence<.85)) return false;
  if (!s.cal || s.output || s.external || s.pending || s.outcome!==undefined ||
      (s.verifying!==undefined && s.verifying!==false) || (recur?!s.single:s.remaining!==0) ||
      !consistentLocks(s,recur || s.afterQuiet===true)) return false;
  switch (s.reason) {
    case 'quiet': return !s.candidate && !s.valid && (recur || (!s.single && s.afterQuiet!==false));
    case 'wait': case 'recur': return s.reason===s.mode && (!s.valid || s.candidate);
    case 'recheck': return s.candidate;
    // Without a level trigger the previous lock may still be visible
    // for the final block. No new recurrence can start at that point.
    case 'low_level': case 'low_cal': return s.candidate && s.valid;
    case 'low_event': return recur && s.candidate && s.valid;
    case 'frequency': return s.candidate && s.valid;
    case 'cal_frequency': case 'event_frequency': return recur && s.remaining>0 && s.candidate && s.valid;
    case 'low_check': case 'low_peaks':
    case 'ambiguous': case 'peak_check': return s.candidate && !s.valid;
    default: return waitingDetector.includes(s.reason) && s.candidate && !s.valid;
  }
}

function validReference(s) {
  // Older snapshots have neither field. Never infer one from history or an action.
  const prior=s.previousHz!==undefined;
  const cal=s.calibrationHz!==undefined;
  if (!prior && !cal) return true;
  if ((prior && cal) || !s.valid || !s.candidate || !s.cal || s.output || s.external ||
      s.verifying!==false || s.prominence<10 || s.confidence<.85) return false;
  if (s.mode==='listen' && (s.remaining!==0 || !consistentLocks(s,false))) return false;
  const ref=prior?s.previousHz:s.calibrationHz;
  if (![s.hz,ref].every(h=>inBand(h) && Math.round(h*1000)/1000===h)) return false;
  const gap=Math.abs(Math.round(s.hz*1000)-Math.round(ref*1000));
  if (gap<=50) return false;
  // Both peaks must fit the same calibration for a previous-only rejection.
  if (prior) return s.mode==='recur' && ['event_frequency','low_event'].includes(s.reason) && gap<=100;
  return (s.reason==='frequency' && ['listen','wait'].includes(s.mode)) ||
    (s.reason==='low_cal' && ['wait','recur'].includes(s.mode)) ||
    (s.reason==='cal_frequency' && s.mode==='recur');
}

function matchingBuild(s) {
  // A first response can contradict its own board or exit keys. Compare
  // known build prefixes only, keeping older version formats readable.
  if (s.variant==='Launcher' && s.target) return false;
  const prefix=s.variant==='Launcher'?'lnc-':s.board==='Cardputer ADV'?'adv-':'a16-';
  return [s.version,s.target].every(v=>!/^(adv|lnc|a16)-/i.test(v) || v.slice(0,4).toLowerCase()===prefix);
}

function validState(s) {
  return s && typeof s.mode==='string' && Object.hasOwn(modes,s.mode) &&
    (s.board==='Cardputer ADV' || (s.board==='AtomS3R V1B + A166' && s.variant==='Standalone')) &&
    ['Standalone','Launcher'].includes(s.variant) &&
    [s.version,s.reason,s.target].every(v=>typeof v==='string') && matchingBuild(s) &&
    [s.valid,s.output,s.cal,s.pending,s.single,s.external,s.candidate].every(v=>typeof v==='boolean') &&
    [s.events,s.drops,s.faults].every(v=>Number.isInteger(v) && v>=0) &&
    [s.duration,s.current,s.limit].every(v=>Number.isFinite(v) && v>=0) &&
    (s.output ? ['calibrate','control'].includes(s.mode) : s.limit===0) &&
    validWaiting(s) && validReference(s) && (s.reason!=='ok' || s.valid) &&
    (s.reason!=='peak_check' || (['listen','wait','recur'].includes(s.mode) && s.candidate && !s.valid && !s.output)) &&
    (!['muted','locked'].includes(s.mode) || (!s.cal && !s.valid)) &&
    Number.isInteger(s.remaining) && s.remaining>=0 && s.remaining<=recurrenceSeconds &&
    (!s.valid || (inBand(s.hz) && [s.db,s.confidence,s.prominence].every(Number.isFinite) && s.confidence>=0 && s.confidence<=1)) &&
    Number.isInteger(s.next) && s.next>0 && s.next<=10001 && Array.isArray(s.history) && s.history.length<=16 &&
    s.history.every(point=>point===null || (Array.isArray(point) && point.length===3 &&
      inBand(point[0]) && Number.isFinite(point[1]) && [0,1].includes(point[2])));
}

function checkingCalibration(s) {
  // Older firmware has only the instantaneous reason.
  return s.mode==='listen' && (s.verifying===true || s.reason==='verify');
}

function listeningConflict(s) {
  if (s.mode!=='listen') return '';
  // The worker verifies against a quiet background before starting the
  // tracker. A pending peak is possible later, once tracking has resumed.
  const needsCal=['frequency','relock','expired'].includes(s.reason);
  const afterCal=['single_frequency','continuous_frequency','cancelled','expired'].includes(s.outcome);
  if ((s.verifying!==undefined && typeof s.verifying!=='boolean') ||
      (s.reason==='verify' && s.verifying===false) ||
      (s.cal && s.reason==='uncalibrated') || (!s.cal && (needsCal || afterCal)) ||
      (checkingCalibration(s) && (s.cal || s.valid || s.candidate ||
        !['verify','uncalibrated','cancel','listen'].includes(s.reason))))
    return '校准读数冲突，请核对本机';
  // Only instantaneous action codes must agree with a simultaneous result.
  // Later live detector reasons may differ from the reason for the action.
  if (s.outcome && ((s.reason==='expired' && s.outcome!=='expired') ||
      (s.reason==='cancel' && s.outcome!=='cancelled') ||
      (s.reason==='uncalibrated' && !['single_no_cal','continuous_no_cal'].includes(s.outcome))))
    return '操作结果冲突，请核对本机';
  // Unknown reasons already disable arming. A known protection or control
  // reason paired with listening cannot confirm that the device is idle.
  const live=['listen','warmup','silence','weak_tone','low_prominence','ambiguous','unstable',
    'out_of_band','stabilizing','peak_check','ok','uncalibrated','frequency','verify','relock','expired','cancel'];
  return Object.hasOwn(reasons,s.reason) && !live.includes(s.reason)
    ? reasons[s.reason]+'，与监听模式冲突' : '';
}

function controls() {
  const c=session;
  const s=c?.report;
  const ready=c?.fresh && s && !c.command && !c.exclusive && !c.stopUncertain && !c.superseded;
  const listening=ready && s.mode==='listen' && !s.pending && Object.hasOwn(reasons,s.reason);
  for (const b of document.querySelectorAll('.choices button'))
    b.disabled=['single','continuous'].includes(b.dataset.cmd) ? !(listening && s.cal) : !ready;
  document.querySelector('[data-cmd=stop]').disabled=!c || c.command==='stop' || !!c.exclusive;
  el('export').disabled=!ready;
  el('prepare').disabled=!(listening && s.target && s.variant==='Standalone');
  el('image').disabled=!ready || s.pending;
  el('upload').disabled=!(c?.fresh && c.exclusive==='maintenance' && !c.uploading && el('image').files.length);
}

// A normal response may straddle local confirmation: the service checks
// exclusive before reading the pending flag. A second ordinary poll requires
// the protection clock to advance, after that tick has published its result.
const maintenanceReads=2;
const maintenanceWarning='请核对本机维护状态。请勿断电、重启、清网或重复上传。';
const mayStart='已授权时仍可能自动开始。';

function recovery(c) {
  // A lost maintenance request might still reach the owner. This caution
  // cannot enable maintenance, make a command retry, or disable Stop.
  const unclear=c.checkMaintenance && !c.exclusive;
  el('check-maintenance').hidden=!unclear;
  el('recovery').hidden=!!c.exclusive || !!unclear;
}

function reset() {
  const c=session;
  pairing=undefined;
  el('code').value=el('image').value='';
  el('pair').querySelector('button').disabled=false;
  // A second pagehide must not erase the last stop or maintenance warning.
  if (!c) return;
  clearOutcome(c);
  clearTimeout(c.timer);
  clearTimeout(c.expiry);
  session=undefined;
  el('desk').hidden=el('quick').hidden=el('maintenance').hidden=el('stale').hidden=true;
  el('pair').hidden=false;
  el('desk').removeAttribute('data-stale');
  el('link').removeAttribute('data-live');
  clearReadings();
  for (const id of ['board','variant','version','update','target','reason','explain','confirm']) show(id,'');
  show('progress','');
  show('link','局域网 · 未配对');
  show('mode','等待读数');
  show('exit',localKeys);
  const pendingStop=c.command==='stop' || c.stopNotice || c.stopUncertain;
  const maintenance=!!c.exclusive || !!c.uploading;
  el('pair-exit').hidden=true;
  el('local-stop').hidden=maintenance;
  recovery(c);
  el('recovery').open=!el('recovery').hidden;
  const uncertain=pendingStop?'停止未确认，请勿确认旧请求。':'';
  const update=c.uploading?'更新未确认。':'';
  notice('本页会话已结束，输出未知。手机无法停止。'+(maintenance?update+maintenanceWarning:
    uncertain+mayStart),true);
  window.scrollTo(0,0);
  controls();
}

function clearLockout() {
  if (!el('desk').hasAttribute('data-alert')) return;
  el('desk').removeAttribute('data-alert');
  show('source','等待读数');
  show('raw','—');
  show('reason','等待更新');
  show('explain','请查看本机。');
}

function stale(c) {
  clearLockout();
  clearOutcome(c);
  c.fresh=false;
  el('stale').hidden=false;
  el('desk').setAttribute('data-stale','');
  el('link').removeAttribute('data-live');
  show('link','读数已过期');
  show('candidateOnly','—');
  show('mode','状态未知');
  show('source','上次读数 · 已过期');
  // The notice may change as an outstanding stop succeeds or times out.
  show('exit',localKeys+'。'+mayStart);
  show('output','未知');
  show('cal','未知');
  show('reason','无法确认当前状态');
  const stopping=c.command==='stop';
  show('explain',stopping || c.stopNotice?'输出状态待核对，请勿确认此前的操作。':'请查看本机。断网不会自动停止已确认的控制。');
  show('confirm','连接恢复后只同步状态，不会重发操作。');
  recovery(c);
  if (c.exclusive) {
    show('explain',maintenanceWarning);
    notice('读数失效，输出未知。'+maintenanceWarning,true);
  } else if (!stopping) notice(c.stopNotice || '读数失效，输出未知。请立即核对本机。',true);
  controls();
}

function receive(c,s,requested) {
  if (s?.maintenance===true || s?.expired===true) {
    if (Object.keys(s).length!==1 || !c.maintenanceRequested ||
        !c.report?.target || c.report.variant!=='Standalone' ||
        (c.exclusive==='expired' && s.maintenance)) throw Error();
    clearOutcome(c);
    c.exclusive=s.expired?'expired':'maintenance';
    el('quick').hidden=true;
    clearReadings();
    show('mode','维护静音');
    show('output','否');
    show('cal','无效');
    show('reason','已退出监听');
    show('explain','维护期间控制不可用，请核对本机和下方上传状态。');
    show('confirm','请查看下方维护区。');
    notice(s.expired?'上传已过期，请核对本机恢复指引':'本机已确认，请核对选定的应用镜像');
  } else {
    if (c.exclusive || !validState(s) || s.next<=c.consumed) throw Error();
    // Local stop keys depend on the hardware and build. Only a new pairing
    // can switch devices, even while waiting or recovering from a stale read.
    if (c.report && (s.board!==c.report.board || s.variant!==c.report.variant ||
        s.version!==c.report.version)) throw Error();
    // A pending action after a stop is unsafe to confirm. Its sequence still lets
    // the user retry a lost stop explicitly, without replaying any command.
    // A superseded command may still be on its way to the device. A stop
    // may skip that one sequence, but an ordinary command must never reuse it.
    c.consumed=s.next-1;
    if (s.next>c.superseded) c.superseded=0;
    c.seq=Math.max(c.consumed,c.superseded);
    c.retryStop=0;
    if (c.stopNotice && s.pending) throw Error();
    const conflict=listeningConflict(s);
    if (conflict) {
      clearTimeout(c.expiry);
      stale(c);
      show('reason',conflict);
      return;
    }
    if (c.checkMaintenance)
      c.checkMaintenance=s.pending || c.superseded?maintenanceReads:c.checkMaintenance-1;
    c.report=s;
    showState(s);
    showOutcome(c,s,requested);
    if (s.mode==='locked' && !c.superseded) {
      c.stopNotice='';
      c.stopUncertain=false;
    }
    if (c.stopUncertain) show('confirm','停止未确认，请勿确认此前的操作。请在本机停止，或再次点击停止。');
    if (c.stopNotice) notice(c.stopNotice,true);
    else if (c.superseded) {
      show('confirm','先核对本机。旧请求仍可能到达，请勿确认此前的操作。');
      notice('请求结果未知，可点击停止撤销旧请求。',true);
    } else notice(s.mode==='locked'?'已报告锁止，请在本机核对。':
      s.pending?'仅在本机核对并确认预期的操作。不确定时取消。':'已连接 · 约每秒更新一次');
  }
  el('check-maintenance').hidden=el('recovery').hidden=el('stale').hidden=true;
  el('recovery').open=false;
  el('desk').removeAttribute('data-stale');
  el('link').setAttribute('data-live','');
  show('link','已连接');
  c.fresh=true;
  clearTimeout(c.expiry);
  c.expiry=setTimeout(()=>{if (session===c) stale(c);},2500);
  controls();
}

async function request(path, body, headers={}) {
  if (session) headers['X-Session']=session.token;
  return fetch(path,{method:body===undefined?'GET':'POST',body,headers,cache:'no-store',
    credentials:'omit',redirect:'error',mode:'same-origin',signal:AbortSignal.timeout(2500)});
}

async function poll(c) {
  // Commands invalidate reads begun before or during the write. Keep checking for revocation.
  const revision=c.revision, requested=performance.now();
  const current=()=>c===session && !c.uploading && c.revision===revision && !c.command;
  try {
    const response=await request('/state');
    if (c!==session || c.uploading) return;
    if (response.status===403) return reset();
    if (!response.ok) throw Error();
    const state=await response.json();
    if (current()) receive(c,state,requested);
  } catch {
    if (current()) stale(c);
  } finally {
    if (c===session && !c.uploading) c.timer=setTimeout(()=>poll(c),1000);
  }
}

el('pair').onsubmit=async event=>{
  event.preventDefault();
  if (pairing || session) return;
  show('pair-error','');
  const attempt=pairing={};
  const code=el('code').value;
  el('code').value='';
  el('pair').querySelector('button').disabled=true;
  try {
    const res=await request('/pair',code);
    if (!res.ok) throw Error();
    const token=await res.text();
    if (pairing!==attempt) return;
    if (!/^[a-f0-9]{48}$/.test(token)) throw Error();
    session={token,seq:0,consumed:0,superseded:0,revision:0};
    el('check-maintenance').hidden=el('local-stop').hidden=el('recovery').hidden=el('pair').hidden=true;
    el('recovery').open=false;
    window.scrollTo(0,0);
    el('desk').hidden=el('quick').hidden=false;
    show('exit',localKeys);
    show('progress','');
    show('link','等待读数');
    notice('已配对，等待首份状态。当前输出未知。');
    controls();
    poll(session);
  } catch {
    if (pairing===attempt) show('pair-error','配对未确认。核对设备地址和证书，不要重用旧码。');
  } finally {
    if (pairing===attempt) {
      pairing=undefined;
      el('pair').querySelector('button').disabled=false;
    }
  }
};

for (const button of document.querySelectorAll('[data-cmd]')) {
  button.onclick=async()=>{
    const c=session, cmd=button.dataset.cmd;
    if (!c || button.disabled) return;
    if (cmd==='maintain' && !el('image').files.length) {
      show('progress','请先选择签名应用镜像');
      return;
    }
    const revision=++c.revision;
    const current=()=>c===session && revision===c.revision;
    clearOutcome(c);
    c.command=cmd;
    if (cmd==='maintain') c.checkMaintenance=maintenanceReads;
    c.maintenanceRequested=false;
    show('progress','');
    c.stopNotice='';
    c.fresh=false;
    clearLockout();
    controls();
    show('confirm','等待更新，请核对本机。');
    show('link','等待更新');
    el('link').removeAttribute('data-live');
    const stop=cmd==='stop';
    if (stop) {
      show('mode','停止请求中');
      show('output','未知');
      show('explain','输出状态待核对，请勿确认此前的操作。');
    }
    notice(stop?'正在请求停止。'+exitAdvice+'见 Lockout 勿确认复位。':'请求已发出，等待设备响应。',stop);
    try {
      // A lost stop may not have consumed a sequence. Until a valid state
      // or an acknowledgement arrives, repeat its number only on another click.
      const seq=stop && c.retryStop ? c.retryStop : ++c.seq;
      if (stop) c.retryStop=seq;
      // A browser timeout does not cancel a packet already in transit.
      else c.superseded=seq;
      const res=await request('/command',cmd,{'X-Sequence':String(seq)});
      if (!current()) return;
      // A denied maintenance request can return 403 on a live session.
      // Only the state endpoint can invalidate the session here.
      if (res.status!==204) throw Error();
      c.consumed=seq;
      c.superseded=0;
      c.maintenanceRequested=cmd==='maintain';
      if (stop) {
        c.retryStop=0;
        c.stopUncertain=false;
        c.stopNotice='停止请求已送达，尚未确认静音。请查看本机。';
        notice(c.stopNotice,true);
      } else if (['single','continuous','maintain'].includes(cmd)) {
        if (!el('stale').hidden) notice('读数已过期，请勿确认此前的操作。等待新状态并查看本机。',true);
        else notice('已送达，尚未确认操作。请核对本机，15 秒内有效。');
      } else notice('请求已送达，请查看本机状态。');
    } catch {
      if (!current()) return;
      if (stop) {
        c.stopUncertain=true;
        c.stopNotice='停止结果未知。'+exitAdvice;
      }
      stale(c);
      notice(c.stopNotice || '执行结果未知，请在设备上核对。'+exitAdvice,true);
    } finally {
      if (current()) {
        c.command='';
        ++c.revision;
        controls();
      }
    }
  };
}

el('export').onclick=()=>{
  if (!session || el('export').disabled) return;
  const {events,duration,drops,faults,history}=session.report;
  const blob=new Blob([JSON.stringify({events,duration:Math.round(duration),drops,faults,history})],
                      {type:'application/json'});
  const link=document.createElement('a');
  link.href=URL.createObjectURL(blob);
  link.download='roomtone.json';
  link.click();
  setTimeout(()=>URL.revokeObjectURL(link.href),1000);
};

el('upload').onclick=()=>{
  const c=session, file=el('image').files[0];
  if (!c || !file || el('upload').disabled) return;
  c.uploading=true;
  el('link').removeAttribute('data-live');
  show('link','等待更新结果');
  show('mode','正在上传校验');
  show('output','未知');
  show('reason','已暂停读取状态');
  show('explain','正在等待设备返回校验结果。请勿断电或重启。');
  show('progress','上传中，请勿断电或重启。');
  notice('正在上传校验，请勿断电或重启。',true);
  clearTimeout(c.timer);
  clearTimeout(c.expiry);
  controls();
  const xhr=new XMLHttpRequest();
  xhr.open('POST','/firmware');
  xhr.timeout=120000;
  xhr.setRequestHeader('X-Session',c.token);
  xhr.upload.onprogress=e=>{
    if (session===c) show('progress','上传 '+Math.round(100*e.loaded/file.size)+'% · 等待签名校验');
  };
  xhr.onloadend=()=>{
    if (session!==c) return;
    const ok=xhr.status===200 && xhr.responseText==='restart';
    reset();
    // A lost reply does not end maintenance. Keep the warning from reset().
    if (ok) notice('签名已通过，请手动重启并核对首启自检。重新使用时需再次配对。');
    show('progress',ok?'启动槽已提交，首启失败时尝试回滚，请核对本机结果':'请先在本机核对更新和引导结果。');
  };
  xhr.send(file);
};
document.addEventListener('visibilitychange',()=>{
  if (!document.hidden && session && !session.uploading) {
    if (!session.command) ++session.revision;
    stale(session);
  }
});
window.addEventListener('pagehide',reset);
