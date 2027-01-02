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
  // Offline fallback: the published release the static links name, written by
  // tools/update_site_fallback.py (null until that release is out). Used only
  // with exactly matching static URLs.
  // BEGIN release fallback
  // GitHub release 506252519.
  const fallback={
    tag_name:'v0.6.7',published_at:'2027-01-01T07:58:48Z',
    assets:[
      ['Vellora-0.6.7-aarch64.AppImage',36837896,'09777b2dbed739713c9e0a543761888455ab7b77cc3d4cff78caf0686f4e8f65'],
      ['Vellora-0.6.7-macos.dmg',37209811,'3d3e6d51955e104bbcdf214b463dc37c1f812ecc3576d1931fb4885ac45f0b56'],
      ['Vellora-0.6.7-portable-x64.zip',25927822,'047b942b8b094ca418a73fa546525ac5f3726286685c098bd3bd96c6f9d312f6'],
      ['Vellora-0.6.7-x86_64.AppImage',38017528,'444824aaa603771d9386e284810fb5dfaaa2e036b2691e2610b4b8b254873931'],
      ['Vellora-0.6.7-x86_64.flatpak',3349320,'1873a1b4a90c2eaba3f30b5c90dd9123a47d2301ce333b41c620173cdbcd6463'],
      ['Vellora-Setup-0.6.7.exe',17860593,'0532faf1ff86b5269471acd9e9e92e96b776c4baad423c58eb56d53aa7b74a0e']
    ]
  };
  // END release fallback
  if(fallback) render({...fallback,assets:fallback.assets.map(([name,size,hash])=>
    ({name,size,digest:'sha256:'+hash,browser_download_url:prefix+fallback.tag_name+'/'+name}))},true);
  fetch('https://api.github.com/repos/mirad-tech/vellora/releases/latest',{headers:{Accept:'application/vnd.github+json'}})
    .then(r=>r.ok?r.json():null)
    .then(rel=>render(rel)).catch(()=>{ /* Offline or rate limited. */ });
})();
