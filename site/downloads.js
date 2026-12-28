/* Keep the versioned HTML links usable if the GitHub API is unavailable. */
(function(){
  'use strict';
  const menu=document.querySelector('.compact-nav');
  document.addEventListener('click',e=>{
    if(!menu.contains(e.target)||e.target.closest('a')) menu.open=false;
  });
  document.addEventListener('keydown',e=>{
    if(e.key==='Escape'&&menu.open){
      menu.open=false;
      menu.querySelector('summary').focus();
    }
  });

  const mine=document.querySelector('.os-card.mine');
  const lang=()=>document.documentElement.lang==='en'?'en':'zh';
  const label=(el,zh,en)=>{
    el.dataset.zh=zh; el.dataset.en=en;
    el.textContent=el.dataset[lang()];
  };
  const primary=document.querySelector('.hero .cta .primary');
  const assets=Array.from(document.querySelectorAll('.os-card [data-asset]'));
  if(mine){
    const os={win:'Windows',mac:'macOS',linux:'Linux'}[mine.dataset.os];
    label(primary.querySelector('span'),'下载 '+os+' 版','Download for '+os);
    if(mine.dataset.os==='win'){
      const portable=mine.querySelector('[data-asset*="portable"]').cloneNode(true);
      primary.after(portable);
      assets.push(portable);
    }
  }

  function addChecksum(link,file){
    const row=document.createElement('div');
    row.className='asset-info';
    const size=document.createElement('span');
    size.textContent=file.name+' · '+(file.size/1048576).toFixed(1)+' MiB';
    row.append(size);
    if(/^sha256:[0-9a-f]{64}$/i.test(file.digest)){
      const copy=document.createElement('button'), hash=file.digest.slice(7);
      label(copy,'复制 SHA256','Copy SHA256');
      copy.setAttribute('aria-live','polite');
      copy.title=file.name;
      copy.onclick=async()=>{
        try{
          await navigator.clipboard.writeText(hash);
          label(copy,'已复制','Copied');
          setTimeout(()=>label(copy,'复制 SHA256','Copy SHA256'),1600);
        }catch(err){
          const field=document.createElement('input');
          field.readOnly=true; field.value=hash; field.setAttribute('aria-label','SHA256 '+file.name);
          copy.replaceWith(field); field.select();
        }
      };
      row.append(copy);
    }
    link.closest('.os-card').append(row);
  }
  const prefix='https://github.com/mirad-tech/vellora/releases/download/';
  const date=document.createElement('time');
  function render(rel,offline=false){
    if(!rel||!/^v\d+\.\d+\.\d+$/.test(rel.tag_name)||!Array.isArray(rel.assets)||!rel.published_at) return;
    const files=assets.map(a=>rel.assets.find(x=>new RegExp(a.dataset.asset).test(x.name)));
    if(files.some((f,i)=>!f||f.browser_download_url!==prefix+rel.tag_name+'/'+f.name||
      (offline&&assets[i].href!==f.browser_download_url))) return;
    document.querySelectorAll('.ver').forEach(e=>e.textContent=rel.tag_name.slice(1));
    document.querySelectorAll('.asset-info').forEach(e=>e.remove());
    assets.forEach((a,i)=>{
      a.href=files[i].browser_download_url;
      if(a.closest('.os-card')) addChecksum(a,files[i]);
    });
    date.dateTime=rel.published_at;
    const day=rel.published_at.slice(0,10);
    label(date,'发布于 '+day,'Released '+day);
    document.querySelector('#download .sub').after(date);
  }
  // GitHub release 500876413. Use only with exactly matching static URLs.
  render({
    tag_name:'v0.6.2',published_at:'2026-12-28T12:58:58Z',
    assets:[
      ['Vellora-Setup-0.6.2.exe',17627582,'c765538720a247333d0437781ed4e2ee95309ca0aa4d5851ec8ace01ba5e7338'],
      ['Vellora-0.6.2-portable-x64.zip',25591071,'9ab1d9cdb89aed5db02b0cec1d0de901708ab7be0acf1a763595c2a186c25d58'],
      ['Vellora-0.6.2-macos.dmg',36427751,'b0dd3ef10f9a60285f138b6f7385a12124e17480eda213fc590f2d9340eceed7'],
      ['Vellora-0.6.2-x86_64.AppImage',37657080,'88419b3312bd629a66c1494e447aaadede4177bc5d54dadb3403164a78cae679'],
      ['Vellora-0.6.2-aarch64.AppImage',36485640,'33a42319049501649900597c56c55872ff1ddbb4f3caf311ce98206cc205d5ff'],
      ['Vellora-0.6.2-x86_64.flatpak',3048088,'dbc538db1aae9c33e0b12c5f28ff7e9a5d17ee8e8d8c81e27403c37e20487a88']
    ].map(([name,size,hash])=>({name,size,digest:'sha256:'+hash,browser_download_url:prefix+'v0.6.2/'+name}))
  },true);
  fetch('https://api.github.com/repos/mirad-tech/vellora/releases/latest',{headers:{Accept:'application/vnd.github+json'}})
    .then(r=>r.ok?r.json():null)
    .then(rel=>render(rel)).catch(()=>{ /* Offline or rate limited. */ });
})();
