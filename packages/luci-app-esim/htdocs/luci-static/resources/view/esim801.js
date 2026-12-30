'use strict';
'require view';
'require rpc';
'require ui';

const call = (method, params) => rpc.declare({object:'esim801', method, params:params || []});
const statusCall=call('status'), refresh=call('refresh'), enable=call('enable',['id']), rename=call('rename',['id','nick']);
const removeProfile=call('delete',['id','eid']);
const installProfile=call('download',['code','cc','eid']);
function tlvs(hex){
 const fields={}; let i=0;
 function byte(){
  if(i+2>hex.length)throw Error('TLV');
  i+=2;return parseInt(hex.slice(i-2,i),16);
 }
 while(i<hex.length){
  let a=i;if((byte()&31)===31)while(byte()&128){}
  const tag=hex.slice(a,i);let n=byte();
  if(n>=128){
   let k=n-128;if(!k||k>3)throw Error('length');
   n=0;while(k--)n=n*256+byte();
  }
  if(i+2*n>hex.length)throw Error('truncated');
  fields[tag]=hex.slice(i,i+2*n);i+=2*n;
 }
 return fields;
}
function freeBytes(hex){
 try{
  const r=tlvs(tlvs(tlvs(hex).BF22)['84']);
  const v=r['82'];
  if(v&&v.length<=12)return parseInt(v,16);
 }catch(_){}
 return null;
}
function maskedEid(eid){
 return eid&&eid.length===32?eid.slice(0,12)+'••••••••••••••••••••':'未读取';
}
function activation(value){
 const code=value.trim().replace(/^(?:LPA:)?1\$/i,'LPA:1$'), p=code.split('$');
 if(p.length<3||p.length>5||p[0]!=='LPA:1')throw Error('请输入 LPA:1$地址$匹配码 格式的激活码。');
 if(p[1].length>253||!/^([a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?\.)+[a-z]{2,63}$/i.test(p[1]))throw Error('请检查 SM-DP+ 域名，不要填写网址路径。');
 if(!/^[A-Za-z0-9._~-]{0,255}$/.test(p[2]))throw Error('请检查匹配码，不能包含空格。');
 if(p[3]&&!/^[0-2](\.\d+)+$/.test(p[3]))throw Error('请检查 SM-DP+ OID。');
 if(p.length===5&&p[4]!=='1')throw Error('不支持此确认码标志。');
 return {code,host:p[1],match:p[2],need:p[4]==='1'};
}
async function imageCode(file){
 if(!file||file.size>12*1024*1024)throw Error('请选择不超过 12 MB 的二维码图片。');
 if(!window.jsQR)await new Promise((ok,no)=>{
  const el=document.createElement('script');
  el.src=L.resource('esim801/jsQR.js');el.onload=ok;
  el.onerror=()=>no(Error('无法加载本地二维码组件。'));document.head.appendChild(el);
 });
 const img=await createImageBitmap(file);
 try{
  const canvas=document.createElement('canvas'),ctx=canvas.getContext('2d',{willReadFrequently:true});
  for(const edge of [1600,2600]){
   const ratio=Math.min(1,edge/Math.max(img.width,img.height));
   canvas.width=Math.max(1,Math.round(img.width*ratio));canvas.height=Math.max(1,Math.round(img.height*ratio));
   ctx.fillStyle='#fff';ctx.fillRect(0,0,canvas.width,canvas.height);
   ctx.drawImage(img,0,0,canvas.width,canvas.height);
   const pixels=ctx.getImageData(0,0,canvas.width,canvas.height);
   const qr=window.jsQR(pixels.data,canvas.width,canvas.height);
   if(qr)return activation(qr.data);
   if(ratio===1)break;
  }
  throw Error('未识别到二维码，请裁剪至单个清晰的二维码。');
 }finally{img.close();}
}

const messages={
 dl_auth:'正在验证卡片与 SM-DP+ 服务…',dl_fetch:'正在获取加密套餐…',dl_install:'正在写入 eSIM，请勿断电…',dl_notify:'已安装，正在向运营商回传结果…',
 dl_net:'连接失败，请检查网络、系统时间与运营商证书。',dl_card:'卡片通信中断，请先刷新核对。',dl_oid:'服务器证书与激活码中的 OID 不匹配。',dl_input:'激活信息或目标卡已变化，请刷新后核对。',dl_device:'未读到设备 IMEI，请检查 ModemManager。',dl_init:'下载组件初始化失败。',
 dl_auth_error:'认证失败，请核对激活码、卡片及运营商限制。',dl_fetch_error:'未取得套餐，请核对确认码与服务端状态。',dl_cc:'运营商要求提供确认码。',dl_space:'卡片存储空间不足。',dl_unknown:'安装结果未确认，请先检查列表，勿重复提交。',dl_pending:'套餐已安装，回执待处理。请勿重复下载。',dl_done:'下载完成，已确认卡内新增套餐。',dl_verify:'卡片报告安装完成，列表待核实。请刷新，勿重复下载。',

 deleting:'正在删除套餐，请保持通电…',deleted:'已确认从卡片删除套餐',delete_active:'套餐已启用，无法删除。',card_changed:'卡片信息不匹配，已取消删除，请刷新。',
 delete_rejected:'卡片拒绝删除，请核对套餐状态及运营商限制。',delete_unknown:'删除结果未确认。请刷新套餐核对，勿重复提交。',
 idle:'等待刷新',reading:'正在读取卡片…',ready:'已读取卡片',switching:'正在请求启用，请保持设备通电…',
 verifying:'正在核对当前 ICCID，请勿重复切换',
 switched:'切换成功，已核对目标 ICCID。',
 unknown:'未能确认目标卡号。请先刷新核对，勿重复切换。',already:'目标套餐已经启用',missing:'卡内未找到目标套餐，请刷新。',
 rejected:'卡片拒绝了切换请求，请刷新核对。',renamed:'已读回并确认新昵称',rename_unknown:'未确认新昵称，请刷新核对。',
 rename_error:'卡片拒绝了昵称修改',channel:'无法打开管理通道，请检查 SIM 卡和 QMI 接口。',
 list_error:'未能读出完整套餐列表，请刷新重试。',interrupted:'操作中断，请刷新核对。'
};
function decode(hex){
 return new TextDecoder().decode(Uint8Array.from(hex.match(/../g)||[],x=>parseInt(x,16)));
}
function profiles(rows){
 return (rows||'').split(';').filter(Boolean).map(row=>{
  const [id,state,nick,sp,name,size]=row.split('|');
  const number=id.replace(/(.)(.)/g,'$2$1').replace(/F$/,'');
  return {id,number,bytes:size?parseInt(size,16):null,on:state==='01',nick:decode(nick),provider:decode(sp),name:decode(name)};
 });
}
return view.extend({
 handleSave:null,handleSaveApply:null,handleReset:null,
 render:function(){
  const box=E('div',{'class':'es801'}), info=E('p',{'role':'status','aria-live':'polite'});
  let busy=false, reveal=false, timer, last={}, failures=0;
  const button=(label,click,primary,disabled)=>E('button',{'type':'button','class':'btn '+(primary?'cbi-button-action':'cbi-button-neutral'),click,disabled:disabled?'disabled':null},[label]);
  const reload=button('刷新套餐',()=>run(refresh),true);
  const add=button('下载 eSIM',openDownload,true,true);
  const privacy=button('显示隐藏信息',()=>{
   reveal=!reveal;
   privacy.textContent=reveal?'隐藏敏感信息':'显示隐藏信息';
   if(last.phase)draw(last);
  });
  const showEid=value=>reveal&&value?value:maskedEid(value);
  function openDownload(){
   if(busy||!last.eid)return;
   const eid=last.eid;
   const input=(label,placeholder,type='text')=>E('input',{type,'aria-label':label,placeholder,autocomplete:'off',spellcheck:'false',style:'display:block;width:100%;box-sizing:border-box;min-width:0;margin:5px 0 13px'});
   const field=(text,el)=>E('label',{style:'display:block'},[text,el]);
   const whole=input('完整激活码','LPA:1$smdp.example.com$…','password'),host=input('SM-DP+ 地址','smdp.example.com'),
    match=input('匹配码','Matching ID','password'),oid=input('OID','可选，例如 1.2.3.4'),
    cc=input('确认码','仅在运营商要求时填写','password'),file=input('二维码图片','','file');
   file.accept='image/png,image/jpeg,image/webp,image/gif,image/bmp';
   const content=E('div'),status=E('p',{'role':'status',style:'overflow-wrap:anywhere'}),tabs=E('div',{'class':'es-tabs',style:'display:flex;flex-wrap:wrap;gap:6px;margin-bottom:16px'});
   let mode,reading=false,seq=0,confirmed=false;
   const next=button('核对信息',proceed,true);
   function changed(){
    confirmed=false;next.textContent='核对信息';status.textContent='';
   }
   function select(i){
    if(reading)return;
    mode=i;changed();seq++;content.replaceChildren();file.value='';whole.value='';cc.value='';host.value='';match.value='';oid.value='';
    Array.from(tabs.children).forEach((el,j)=>{el.className='btn '+(i===j?'cbi-button-action':'cbi-button-neutral');el.setAttribute('aria-pressed',String(i===j));});
    if(i===0)content.append(field('选择二维码截图或照片',file),E('p',{},['图片仅在浏览器本地识别。']));
    if(i===1)content.append(field('完整激活码',whole));
    if(i===2)content.append(field('SM-DP+ 地址',host),field('匹配码（Matching ID）',match),field('SM-DP+ OID（可选）',oid));
   }
   for(const el of [whole,host,match,oid,cc])el.addEventListener('input',changed);
   file.addEventListener('change',async()=>{
    changed();whole.value='';if(!file.files.length)return;
    const stamp=++seq;next.disabled=reading=true;status.textContent='正在本地识别…';
    try{
     const r=await imageCode(file.files[0]);if(stamp!==seq)return;
     whole.value=r.code;status.textContent='识别成功 · '+r.host+(r.need?' · 需要确认码':'');
    }catch(e){status.textContent=e.message||'图片无法读取。';}
    finally{next.disabled=reading=false;}
   });
   function parse(){
    const h=host.value.trim().replace(/^https:\/\//i,'').replace(/\/$/,'');
    const parts=['LPA:1',h,match.value.trim()];if(oid.value.trim())parts.push(oid.value.trim());
    if(mode===0&&!whole.value)throw Error('请先选择二维码图片。');
    return activation(mode===2?parts.join('$'):whole.value);
   }
   function proceed(){
    if(busy||reading)return;
    try{
     const r=parse(),secret=cc.value.trim();
     if(r.need&&!secret)throw Error('此激活码要求输入运营商确认码。');
     if(secret.length>64)throw Error('确认码过长。');
     if(!confirmed||confirmed.code!==r.code||confirmed.secret!==secret){
      confirmed={code:r.code,secret};
      status.textContent='服务器 '+r.host+' · 匹配码 '+(r.match?'••••'+(r.match.length>4?r.match.slice(-4):''):'空')+' · 目标卡 EID '+showEid(eid)+'。请核对后确认，激活码可能只能使用一次。';
      next.textContent='确认下载并安装';return;
     }
     next.disabled=true;ui.hideModal();run(()=>installProfile(r.code,secret,eid));
    }catch(e){changed();status.textContent=e.message;}
   }
   ['二维码图片','完整激活码','分段输入'].forEach((label,i)=>tabs.append(button(label,()=>select(i))));
   select(0);
   ui.showModal('下载 eSIM',[tabs,content,field('确认码（可选）',cc),E('p',{},['请使用可信局域网并保持设备联网。仅安装，不自动切换。']),status,
    E('div',{style:'display:flex;gap:10px;justify-content:flex-end'},[button('取消',()=>{seq++;ui.hideModal();}),next])]);
  }
  const mask=s=>!s?'未读取':reveal?s:'•••• '+s.slice(-4);
  const title=p=>p.nick||p.name||p.provider||'未命名';
  function removeDialog(p,eid){
   if(busy||p.on||!eid)return;
   const suffix=p.number.slice(-4);
   const input=E('input',{type:'text',maxlength:4,inputmode:'numeric',autocomplete:'off',placeholder:'输入 ICCID 末四位'});
   const submit=button('永久删除',()=>{
    if(busy||input.value!==suffix)return;
    submit.disabled=true;ui.hideModal();run(()=>removeProfile(p.id,eid));
   },false,true);
   submit.className='btn cbi-button-negative';
   input.addEventListener('input',()=>{submit.disabled=input.value!==suffix;});
   ui.showModal('删除 eSIM 套餐',[
    E('strong',{},[title(p)+' · '+p.provider+' · ICCID '+mask(p.number)]),
    E('p',{},['此操作会从卡片永久删除该套餐，原激活码可能无法再次使用。删除不会自动退订。']),
    E('label',{},['输入 ICCID 末四位确认删除 ',input]),
    E('div',{'class':'right',style:'margin-top:1em'},[button('取消',()=>ui.hideModal()),' ',submit])
   ]);
  }
  function confirm(p,edit){
   const input=E('input',{type:'text',value:p.nick,placeholder:'输入新昵称',style:'width:100%'});
   const msg=E('p',{},[edit?'昵称将写入实体卡，限 1–64 个 UTF-8 字节。':'当前蜂窝连接会中断。请通过 USB 或本地 Wi-Fi 操作，请保持设备通电。']);
   const submit=()=>{
    if(busy)return;
    if(edit){
     const bytes=new TextEncoder().encode(input.value.trim());
     if(!bytes.length||bytes.length>64){msg.textContent='请输入 1–64 个 UTF-8 字节。';return;}
     const hex=Array.from(bytes,b=>b.toString(16).padStart(2,'0')).join('').toUpperCase();
     ui.hideModal();run(()=>rename(p.id,hex));
    }else{ui.hideModal();run(()=>enable(p.id));}
   };
   ui.showModal(edit?'修改昵称':'确认切换套餐',[
    E('strong',{},[title(p)+' · '+p.provider+' · ICCID '+mask(p.number)]),msg,
    edit?input:E('p',{},['系统会自动核对卡号，无需先停用当前套餐。']),
    E('div',{'class':'right',style:'margin-top:1em'},[button('取消',()=>ui.hideModal()),' ',button(edit?'写入昵称':'确认切换',submit,true)])
   ]);
  }
  function draw(s){
   last=s;reload.disabled=busy;add.disabled=busy||!s.eid;
   const items=profiles(s.rows);
   info.textContent=(messages[s.phase]||'请刷新核对当前状态')+(s.elapsed?' · '+s.elapsed+' 秒':'');
   box.replaceChildren();
   if(!s.rows && !s.chip && s.phase!=='ready')return;
   const free=freeBytes(s.chip);
   box.append(E('div',{'class':'es-summary'},[
    E('div',{},[E('small',{},['剩余容量']),E('strong',{},[free==null?'未读取':(free/1024).toFixed(1)+' KiB'])]),
    E('div',{},[E('small',{},['EID']),E('div',{'class':'es-id'},[showEid(s.eid)])])
   ]),E('h3',{},['已安装套餐（'+items.length+'）']));
   const sizes=items.some(p=>p.bytes!=null);
   for(const p of items){
    const unavailable=busy||p.on;
    box.append(E('div',{'class':'es-row'+(sizes?' es-sized':''),'aria-current':p.on?'true':null},[
     E('div',{'class':'es-name'},[E('strong',{},[title(p)]),E('small',{},[[p.provider,p.name!==p.provider?p.name:''].filter(Boolean).join(' · ')])]),
     E('div',{'class':'es-id'},['ICCID '+mask(p.number)]),
     ...(sizes?[E('div',{'class':'es-size',title:'卡片估算的套餐占用'},[p.bytes==null?'—':(p.bytes/1024).toFixed(1)+' KiB'])]:[]),
     E('div',{'class':'es-buttons'},[
      button('改昵称',()=>confirm(p,true),false,busy),
      button('切换',()=>{if(!p.on)confirm(p,false);},true,unavailable),
      E('button',{type:'button','class':'btn cbi-button-negative',disabled:unavailable||!s.eid?'disabled':null,click:()=>removeDialog(p,s.eid)},['删除'])
     ])
    ]));
   }
  }
  function later(){clearTimeout(timer);timer=setTimeout(()=>{if(box.isConnected)watch();},1800);}
  async function watch(){
   try{
    const s=await statusCall();
    failures=0;busy=['deleting','dl_auth','dl_fetch','dl_install','dl_notify','reading','switching','verifying'].includes(s.phase);
    draw(s);if(busy)later();
   }catch(e){
    info.textContent='暂时无法读取进度，请检查本地连接。操作不会重发。';
    if(++failures<8)later();else{busy=false;reload.disabled=false;}
   }
  }
  async function run(fn){
   if(busy)return;
   busy=true;failures=0;add.disabled=reload.disabled=true;info.textContent='正在提交请求…';
   try{
    const r=await fn();
    if(r.error && r.error!=='busy'){busy=false;reload.disabled=false;info.textContent='请求参数无效。';return;}
   }catch(e){ui.addNotification(null,E('p',{},['未收到提交确认，请检查权限及连接，刷新核对后再操作。']));}
   watch();
  }
  const root=E('div',{},[E('style',{},[
   `
   .es801-tools{display:flex;align-items:center;gap:10px;flex-wrap:wrap;margin-bottom:12px}
   .es801-tools>.btn:last-child{margin-left:auto}
   .es801{container-type:inline-size}
   .es801 .es-summary{display:flex;align-items:center;gap:12px clamp(24px,4vw,64px);flex-wrap:wrap;padding:16px;background:#168b8210;border-radius:10px;margin-bottom:22px}
   .es801 .es-summary>div,.es801 .es-row>*{min-width:0;max-width:100%;overflow-wrap:anywhere;white-space:normal}
   .es801 h3{margin:6px 0}
   .es801 small{display:block;opacity:.78;margin-top:4px}
   .es801 .es-id{font:14px/1.5 monospace;overflow-wrap:anywhere}
   .es801 .es-row{display:grid;grid-template-columns:minmax(0,1fr) 244px 245px;align-items:center;gap:12px 24px;padding:16px;border-bottom:1px solid #8883}
   .es801 .es-sized{grid-template-columns:minmax(0,1fr) 244px 96px 245px}
   .es801 .es-size{font-variant-numeric:tabular-nums;text-align:right}
   .es801 .es-buttons{display:flex;align-items:center;gap:10px;flex-wrap:wrap;justify-content:flex-end}
   .es801 .es-buttons .btn{margin:0;white-space:nowrap}
   .es801 .es-buttons .btn:disabled{background:#80808035!important;border-color:#8884!important;color:#929292!important;opacity:1!important;box-shadow:none!important;cursor:not-allowed}
   @container (max-width:900px){
    .es801 .es-row{grid-template-columns:minmax(0,1fr) auto;gap:8px 12px;padding:14px 8px}
    .es801 .es-name,.es801 .es-buttons{grid-column:1/-1}
    .es801 .es-buttons{justify-content:flex-start}
   }
   @media(max-width:560px){
    .es801-tools{gap:5px}
    .es801-tools>.btn{font-size:12px!important;padding:6px 7px!important;margin-top:0;margin-bottom:0}
    .es801 .es-row{display:flex;flex-wrap:wrap;gap:8px;padding:12px 4px}
    .es801 .es-name,.es801 .es-buttons{width:100%}
    .es801 .es-size{margin-left:auto}
    .es801 .es-id{font-size:13px}
   }
   `
  ]),E('h2',{},['eSIM 管理']),E('div',{'class':'es801-tools'},[reload,add,privacy]),info,box]);
  run(refresh);return root;
 }
});
