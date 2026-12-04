'use strict';
const $=id=>document.getElementById(id);
let token=sessionStorage.getItem('stick.session')||'',seq=Number(sessionStorage.getItem('stick.seq')||0);
let ws=null,wanted=false,reconnect=null,queue=Promise.resolve(),samples=[],lastAt=0,lastSeq=0,boot=null,received=0,rateAt=performance.now(),stale=false;
const logs=[];let polling=false;
function log(text){logs.unshift(`${new Date().toLocaleTimeString()}  ${text}`);logs.length=Math.min(logs.length,8);$('log').textContent=logs.slice(0,8).join('\n');}
function notice(text){$('notice').textContent=text;}
function state(text){$('connection').textContent=text;}
function authUI(){ $('pair').classList.toggle('hidden',!!token);$('paired').classList.toggle('hidden',!token);for(const id of ['start','stop','configure'])$(id).disabled=!token; otaControls(); }
function clearAuth(){token='';wanted=false;sessionStorage.removeItem('stick.session');sessionStorage.removeItem('stick.seq');seq=0;if(ws)ws.close();authUI();state('需要授权');}
async function request(path,body,headers={}){
 const response=await fetch(path,{method:'POST',headers:{'Content-Type':'application/json',...headers},body:JSON.stringify(body),signal:AbortSignal.timeout(6000)});
 const data=await response.json();if(response.status===401){clearAuth();throw Error('授权已失效，请在设备上重新获取授权码');}
 if(!response.ok||data.ok===false)throw Error(data.error||`HTTP ${response.status}`);return data;
}
function command(op,fields={}){
 const run=async()=>{if(!token)throw Error('请先授权');const n=++seq;sessionStorage.setItem('stick.seq',String(seq));
 const payload={v:1,id:n,op,...fields},headers={Authorization:`Bearer ${token}`,'X-Command-Seq':String(n)};
 // A transport retry uses exactly the same sequence and bytes; never retry a
 // mutation with a new identity after losing its response.
 try{return await request('/api/v1/control',payload,headers);}catch(e){if(e instanceof TypeError||e.name==='TimeoutError')return request('/api/v1/control',payload,headers);throw e;}};
 const next=queue.then(run,run);queue=next.catch(()=>{});return next;
}
function connect(){
 clearTimeout(reconnect);if(!token||!wanted)return;
 if(ws&&(ws.readyState===0||ws.readyState===1))return;
 state('连接数据通道…');const socket=new WebSocket(`ws://${location.host}/api/v1/stream`);ws=socket;
 socket.onopen=()=>socket.send(JSON.stringify({op:'subscribe',session:token}));
 socket.onmessage=e=>{let data;try{data=JSON.parse(e.data);}catch{return;}
  if(data.event==='subscribed'){lastAt=performance.now();state('实时连接');notice('采集已开启');log('实时通道已连接');return;}
  if(data.event==='stream.status'){if(wanted&&!data.valid){state('等待有效传感器数据');notice('传感器正在启动或暂时不可用');}return;}
  if(data.event!=='motion')return;
  if(boot!==data.boot){boot=data.boot;lastSeq=0;samples=[];}
  for(const row of data.samples){if(lastSeq&&row[0]!==lastSeq+1)log(`检测到数据缺口：${row[0]-lastSeq-1} 个样本`);lastSeq=row[0];samples.push(row);received++;}
  if(samples.length>600)samples.splice(0,samples.length-600);lastAt=performance.now();stale=false;
  const latest=samples.at(-1);if(latest)for(let i=0;i<3;i++)$(['roll','pitch','yaw'][i]).textContent=latest[i+2].toFixed(1);
  $('loss').textContent=`设备丢样 ${data.lost}`;state(data.valid?'实时连接':'传感器数据无效');if(data.valid)notice('采集已开启');
 };
 socket.onclose=()=>{if(ws!==socket)return;ws=null;if(wanted&&token){state('连接中断，正在恢复');reconnect=setTimeout(connect,1500);}else state(token?'已暂停':'等待授权');};
 socket.onerror=()=>socket.close();
}
$('pair').onsubmit=async e=>{e.preventDefault();try{const d=await request('/api/v1/session',{code:Number($('code').value)});token=d.session;seq=0;sessionStorage.setItem('stick.session',token);sessionStorage.setItem('stick.seq','0');$('code').value='';authUI();log('已获得临时授权');wanted=true;connect();}catch(e){notice(e.message);}};
$('revoke').onclick=async()=>{try{await request('/api/v1/session',{op:'revoke'},{Authorization:`Bearer ${token}`});clearAuth();notice('授权已撤销');}catch(e){notice(e.message);}};
$('start').onclick=()=>{wanted=true;connect();};
$('stop').onclick=()=>{wanted=false;clearTimeout(reconnect);if(ws)ws.close();state('已暂停');notice('采集订阅已释放');};
$('wifi').onsubmit=async e=>{e.preventDefault();try{notice('正在提交连接请求…');const d=await command('wifi.connect',{ssid:$('ssid').value,password:$('password').value});$('password').value='';log(`配网命令已接收：${d.ticket}`);notice('已提交，等待设备连接网络');for(let i=0;i<12;i++){await new Promise(r=>setTimeout(r,500));const result=await command('command.result',{ticket:d.ticket});if(result.state==='failed')throw Error(result.error_name);if(result.state==='applied'){notice('设备已应用配置，正在连接。请查看设备 IP；取得地址后才会保存。');break;}}}catch(e){notice(e.message);}};
setInterval(async()=>{if(!token||polling)return;polling=true;try{const d=await command('status');$('device').textContent=JSON.stringify(d,null,2);if(!wanted)state('已授权 · 已暂停');}catch(e){notice(e.message);}finally{polling=false;}},5000);
setInterval(()=>{const now=performance.now();$('rate').textContent=`${(received*1000/(now-rateAt)).toFixed(0)} 样本/秒`;rateAt=now;received=0;if(wanted&&lastAt&&now-lastAt>1500&&!stale){stale=true;state('数据已过期');notice('暂未收到新样本，请检查设备状态');}},1000);
const canvas=$('chart'),ctx=canvas.getContext('2d');
function draw(){const w=canvas.clientWidth,h=canvas.clientHeight,dpr=devicePixelRatio||1;if(canvas.width!==Math.round(w*dpr)||canvas.height!==Math.round(h*dpr)){canvas.width=Math.round(w*dpr);canvas.height=Math.round(h*dpr);}ctx.setTransform(dpr,0,0,dpr,0,0);ctx.clearRect(0,0,w,h);ctx.font='11px system-ui';ctx.strokeStyle='#324139';ctx.fillStyle='#a4b6a8';for(const degree of [-180,-90,0,90,180]){let y=12+(180-degree)/360*(h-24);ctx.beginPath();ctx.moveTo(35,y);ctx.lineTo(w,y);ctx.stroke();ctx.fillText(String(degree),0,y+4);}const colors=['#c4f18b','#85c9f2','#efb899'];for(let axis=0;axis<3;axis++){ctx.strokeStyle=colors[axis];ctx.lineWidth=1.5;ctx.beginPath();let previous=0;const latest=samples.at(-1)?.[1]||0;for(const s of samples){const x=35+(1-(latest-s[1])/6000000)*(w-35),y=12+(180-s[axis+2])/360*(h-24);if(x<35)continue;if(!previous||s[0]!==previous+1||!s[5])ctx.moveTo(x,y);else ctx.lineTo(x,y);previous=s[0];}ctx.stroke();}}
setInterval(()=>{if(!document.hidden)draw();},40);
if(token){wanted=true;connect();}log('设备本地页面已就绪');

// Web Crypto digest is unavailable on a plain HTTP device address in several browsers.
// SHA-256 identifies the transferred file. The ESP verifies its publisher's RSA signature.
function fileSha256(bytes) {
    const k = [0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2];
    const h = new Uint32Array([0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
        0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19]);
    const padded = new Uint8Array(Math.ceil((bytes.length + 9) / 64) * 64);
    const view = new DataView(padded.buffer);
    padded.set(bytes); padded[bytes.length] = 128;
    view.setUint32(padded.length - 4, bytes.length * 8);
    const w = new Uint32Array(64);
    const rot = (x, n) => (x >>> n) | (x << (32 - n));
    for (let start = 0; start < padded.length; start += 64) {
        for (let i = 0; i < 16; i++) w[i] = view.getUint32(start + 4 * i);
        for (let i = 16; i < 64; i++) {
            const x = w[i - 15], y = w[i - 2];
            w[i] = w[i - 16] + (rot(x,7) ^ rot(x,18) ^ (x >>> 3)) +
                w[i - 7] + (rot(y,17) ^ rot(y,19) ^ (y >>> 10));
        }
        let [a,b,c,d,e,f,g,t] = h;
        for (let i = 0; i < 64; i++) {
            const t1 = t + (rot(e,6) ^ rot(e,11) ^ rot(e,25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            const t2 = (rot(a,2) ^ rot(a,13) ^ rot(a,22)) + ((a & b) ^ (a & c) ^ (b & c));
            t=g; g=f; f=e; e=(d+t1)>>>0; d=c; c=b; b=a; a=(t1+t2)>>>0;
        }
        [a,b,c,d,e,f,g,t].forEach((x,i) => { h[i] += x; });
    }
    return Array.from(h, x => x.toString(16).padStart(8,'0')).join('');
}
let otaImage = null, otaActive = false, otaCanceled = false;
const otaMessage = text => { $('otaMessage').textContent = text; };
function otaControls() {
    $('otaStart').disabled = !token || !otaImage || otaActive;
    $('otaFile').disabled = otaActive;
    if (!$('otaPanel').open || otaActive) return;
    if (!token) otaMessage('请先授权此浏览器。');
    else if ($('otaMessage').textContent === '请先授权此浏览器。') otaMessage('');
}
const otaErrors = {
    invalid_version: '请选择高于设备运行版本的固件。',
    invalid_size: '固件大小超出应用槽容量。',
    image_metadata: '固件机型、版本或长度不符。',
    image_verification: '固件校验失败，请使用本设备信任的密钥签名的固件。',
    sha256_mismatch: '文件摘要校验失败，请重新选择完整文件。',
    ota_job_conflict: '设备正在处理另一个升级任务，或当前任务已经失效。'
};
async function otaApi(path, method = 'GET', payload) {
    const headers = {};
    let body;
    if (method === 'POST') headers.Authorization = 'Bearer ' + token;
    if (payload instanceof Uint8Array) {
        headers['Content-Type'] = 'application/octet-stream';
        body = payload;
    } else if (payload !== undefined) {
        headers['Content-Type'] = 'application/json';
        body = JSON.stringify(payload);
    }
    const response = await fetch('/api/v1/ota/' + path, {
        method, headers, body, cache: 'no-store', signal: AbortSignal.timeout(35000)
    });
    const result = await response.json();
    if (response.status === 401) {
        clearAuth();
        throw Error('授权已失效，请重新输入设备上的 Web code。');
    }
    if (!response.ok) throw Error(otaErrors[result.error] || result.error || 'HTTP ' + response.status);
    return result;
}
async function otaStatus() {
    const status = await otaApi('status');
    $('otaRunning').textContent = '当前版本 ' + status.running + ' · ' + status.slot + ' · ' + status.state;
    return status;
}
$('otaPanel').ontoggle = () => {
    if ($('otaPanel').open) {
        otaControls();
        otaStatus().catch(() => { $('otaRunning').textContent = '设备连接中断。'; });
    }
};
$('otaFile').onchange = async () => {
    const file = $('otaFile').files[0];
    otaImage = null;
    $('otaTarget').textContent = '';
    otaControls();
    if (!file) return;
    try {
        if (file.size < 288 || file.size > 8 * 1024 * 1024) throw Error('文件大小无效。');
        const bytes = new Uint8Array(await file.arrayBuffer());
        const view = new DataView(bytes.buffer);
        const field = at => String.fromCharCode(...bytes.subarray(at, at + 32)).split('\0')[0];
        const version = field(48);
        if (bytes[0] !== 0xe9 || view.getUint16(12, true) !== 9 ||
            view.getUint32(32, true) !== 0xabcd5432 || field(80) !== 'm5_sticks3' ||
            !/^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$/.test(version))
            throw Error('请选择本工程生成的 ESP32-S3 应用固件。');
        if ($('otaFile').files[0] !== file) return;
        otaImage = {bytes, version, sha256: fileSha256(bytes)};
        $('otaTarget').textContent = '待安装版本 ' + version + ' · ' + bytes.length + ' 字节';
        otaMessage(token ? '' : '请先授权此浏览器。');
    } catch (error) {
        if ($('otaFile').files[0] === file) otaMessage(error.message);
    }
    otaControls();
};
async function waitForBoot(job, version) {
    const deadline = Date.now() + 90000;
    while (Date.now() < deadline) {
        await new Promise(done => setTimeout(done, 2000));
        let status;
        try { status = await otaStatus(); } catch { continue; }
        if (status.job !== job) continue;
        if (status.state === 'confirmed' && status.running === version) return;
        if (['rolled_back', 'failed', 'canceled'].includes(status.state))
            throw Error('升级结果 ' + status.state + ' · ' + (status.error || status.running));
    }
    throw Error('尚未收到重启确认，请重新连接设备 Wi-Fi 并查看当前版本。');
}
$('otaCancel').onclick = () => { otaCanceled = true; $('otaCancel').disabled = true; };
$('otaForm').onsubmit = async event => {
    event.preventDefault();
    if ($('otaStart').disabled) return;
    otaActive = true;
    otaCanceled = false;
    otaControls();
    const progress = $('otaProgress');
    const {bytes, sha256, version} = otaImage;
    progress.value = 0;
    progress.hidden = false;
    let job, finishing = false;
    try {
        otaMessage('正在准备升级…');
        ({job} = await otaApi('begin', 'POST', {size: bytes.length, sha256, version}));
        $('otaCancel').disabled = false;
        for (let offset = 0; offset < bytes.length;) {
            if (otaCanceled) throw Error('上传已取消。');
            const chunk = bytes.subarray(offset, offset + 16384);
            const result = await otaApi('chunk?job=' + job + '&offset=' + offset, 'POST', chunk);
            if (result.received !== offset + chunk.length) throw Error('设备确认的进度有误。');
            offset = result.received;
            progress.value = Math.floor(offset * 100 / bytes.length);
            otaMessage('正在上传 ' + progress.value + '%');
        }
        if (otaCanceled) throw Error('上传已取消。');
        $('otaCancel').disabled = true;
        otaMessage('传输完成，正在等待验签和重启确认…');
        finishing = true;
        try { await otaApi('finish?job=' + job, 'POST'); }
        catch (error) { if (!(error instanceof TypeError) && error.name !== 'TimeoutError') throw error; }
        await waitForBoot(job, version);
        clearAuth();
        otaMessage('升级成功，设备已确认运行 ' + version + '。');
    } catch (error) {
        if (job && !finishing) await otaApi('cancel?job=' + job, 'POST').catch(() => {});
        otaMessage(error.message);
    } finally {
        otaActive = false;
        $('otaFile').disabled = false;
        $('otaCancel').disabled = true;
        $('otaStart').disabled = !token || !otaImage;
    }
};
authUI();
if (location.pathname === '/ota') {
    $('otaPanel').open = true;
    $('otaPanel').scrollIntoView();
}
