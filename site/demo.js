function motionBehavior(){return matchMedia('(prefers-reduced-motion: reduce)').matches?'auto':'smooth';}
(function(){
'use strict';
var root=document.documentElement;
var version=document.querySelector('meta[name="vellora-version"]').content;
function siteLang(){ return root.lang==='en'?'en':'zh'; }
function esc(s){ return String(s).replace(/[&<>"]/g,function(c){return {'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c];}); }
function el(html){ var t=document.createElement('template'); t.innerHTML=html.trim(); return t.content.firstElementChild; }
var isMac=/Mac/.test(navigator.platform||navigator.userAgent);

/* 工具栏使用 Qt 的 20 × 20 路径，其余图标使用 24 × 24。 */
function chromeIcon(d){ return '<svg class="i" viewBox="0 0 20 20">'+d+'</svg>'; }
function ic(d){ return '<svg class="i" viewBox="0 0 24 24">'+d+'</svg>'; }
var I={
  open:chromeIcon("<path d='M2.5 6V4.5a1 1 0 0 1 1-1h4l2 2h6a1 1 0 0 1 1 1V8M3.5 16.5h12l2-8h-12l-2 8-1-10'/>"),
  save:chromeIcon("<path d='M5 3.5h8.5l3 3v8.5a1.5 1.5 0 0 1-1.5 1.5H5A1.5 1.5 0 0 1 3.5 15V5A1.5 1.5 0 0 1 5 3.5Z'/><path d='M7 3.5v4h5.5v-4M7 16.5v-5h6v5'/>"),
  search:chromeIcon("<circle cx='8.5' cy='8.5' r='5.25'/><path d='m12.5 12.5 4 4'/>"),
  panel:chromeIcon("<rect x='2.5' y='3.5' width='15' height='13' rx='2'/><path d='M7.5 3.5v13M10.5 7h4M10.5 10h4M10.5 13h2'/>"),
  gear:chromeIcon("<circle cx='10' cy='10' r='2.5'/><path d='M8.31 2.69h3.38l-.05 1.95 2.18 1.26 1.67-1.01 1.68 2.92-1.71.93v2.52l1.71.93-1.68 2.92-1.67-1.01-2.18 1.26.05 1.95H8.31l.05-1.95-2.18-1.26-1.67 1.01-1.68-2.92 1.71-.93V8.74l-1.71-.93 1.68-2.92 1.67 1.01 2.18-1.26Z'/>"),
  x:chromeIcon("<path d='M5.5 5.5l9 9M14.5 5.5l-9 9'/>"),
  plus:ic('<path d="M12 5v14M5 12h14"/>'),
  folderOpen:chromeIcon("<path d='M2.5 5.5a1 1 0 0 1 1-1h4l2 2h7a1 1 0 0 1 1 1v8a1 1 0 0 1-1 1h-13a1 1 0 0 1-1-1Z'/><path d='M10 9v5M7.5 11.5h5'/>"),
  folder:chromeIcon("<path d='M2.5 15V5.5a1 1 0 0 1 1-1h4l2 2h6a1 1 0 0 1 1 1V9'/><path d='M2.5 15.5 5 9.5h13l-2.5 6Z'/>"),
  collapse:chromeIcon("<path d='M6 8l4-4 4 4M6 16l4-4 4 4'/>"),
  file:chromeIcon("<path d='M5.5 2.5h6l4 4v10a1 1 0 0 1-1 1h-9a1 1 0 0 1-1-1v-13a1 1 0 0 1 1-1Z'/><path d='M11.5 2.5v4h4'/>"),
  chevR:ic('<path d="m9 18 6-6-6-6"/>'),
  chevD:ic('<path d="m6 9 6 6 6-6"/>'),
  up:ic('<path d="M12 19V5M5 12l7-7 7 7"/>'),
  down:ic('<path d="M12 5v14M19 12l-7 7-7-7"/>'),
  replace:ic('<path d="m16 3 4 4-4 4"/><path d="M20 7H4"/><path d="m8 21-4-4 4-4"/><path d="M4 17h16"/>'),
  back:ic('<path d="M19 12H5M12 19l-7-7 7-7"/>'),
  sun:ic('<circle cx="12" cy="12" r="9"/><path d="M12 3a9 9 0 0 1 0 18z" fill="currentColor"/>'),
  pen:ic('<path d="M21.17 6.81a1 1 0 0 0-3.99-3.99L3.84 16.17a2 2 0 0 0-.5.83l-1.32 4.35a.5.5 0 0 0 .62.62l4.35-1.32a2 2 0 0 0 .83-.5z"/>'),
  layout:ic('<rect x="3" y="3" width="18" height="18" rx="2"/><path d="M3 9h18M9 21V9"/>'),
  keyboard:ic('<rect x="2" y="5" width="20" height="14" rx="2"/><path d="M6 9h.01M10 9h.01M14 9h.01M18 9h.01M6 13h.01M18 13h.01M8 16h8M10 13h4"/>'),
  refresh:ic('<path d="M21 12a9 9 0 1 1-3-6.7L21 8"/><path d="M21 3v5h-5"/>'),
  info:ic('<circle cx="12" cy="12" r="10"/><path d="M12 16v-4M12 8h.01"/>'),
  ext:ic('<path d="M7 17 17 7M7 7h10v10"/>'),
  pin:ic('<path d="M12 17v5"/><path d="M9 10.76a2 2 0 0 1-1.11 1.79l-1.78.9A2 2 0 0 0 5 15.24V16a1 1 0 0 0 1 1h12a1 1 0 0 0 1-1v-.76a2 2 0 0 0-1.11-1.79l-1.78-.9A2 2 0 0 1 15 10.76V7a1 1 0 0 1 1-1 2 2 0 0 0 0-4H8a2 2 0 0 0 0 4 1 1 0 0 1 1 1z"/>')
};
/* Callout 图标：Lucide info / lightbulb / message-square-warning / triangle-alert / octagon-alert（与 md/src/html.rs 相同） */
var CALLOUT={
  NOTE:[1,'Note','<circle cx="12" cy="12" r="10"/><path d="M12 16v-4"/><path d="M12 8h.01"/>'],
  TIP:[2,'Tip','<path d="M15 14c.2-1 .7-1.7 1.5-2.5 1-.9 1.5-2.2 1.5-3.5A6 6 0 0 0 6 8c0 1 .2 2.2 1.5 3.5.7.7 1.3 1.5 1.5 2.5"/><path d="M9 18h6"/><path d="M10 22h4"/>'],
  IMPORTANT:[3,'Important','<path d="M21 15a2 2 0 0 1-2 2H7l-4 4V5a2 2 0 0 1 2-2h14a2 2 0 0 1 2 2z"/><path d="M12 7v2"/><path d="M12 13h.01"/>'],
  WARNING:[4,'Warning','<path d="m21.73 18-8-14a2 2 0 0 0-3.48 0l-8 14A2 2 0 0 0 4 21h16a2 2 0 0 0 1.73-3"/><path d="M12 9v4"/><path d="M12 17h.01"/>'],
  CAUTION:[5,'Caution','<path d="M12 16h.01"/><path d="M12 8v4"/><path d="M15.312 2a2 2 0 0 1 1.414.586l4.688 4.688A2 2 0 0 1 22 8.688v6.624a2 2 0 0 1-.586 1.414l-4.688 4.688a2 2 0 0 1-1.414.586H8.688a2 2 0 0 1-1.414-.586l-4.688-4.688A2 2 0 0 1 2 15.312V8.688a2 2 0 0 1 .586-1.414l4.688-4.688A2 2 0 0 1 8.688 2z"/>']
};

/* ---------- 迷你 TeX → MathML（只覆盖演示用到的写法） ---------- */
function tex2mml(tex){
  var i=0;
  function atom(){
    while(tex[i]===' ') i++;
    var c=tex[i]; if(c===undefined) return null;
    if(c==='{'){ i++; var g=seq('}'); i++; return '<mrow>'+g+'</mrow>'; }
    if(c==='\\'){ var m=/^\\([a-zA-Z]+|.)/.exec(tex.slice(i)); i+=m[0].length; var n=m[1];
      if(n==='sum') return '<mo>∑</mo>'; if(n==='int') return '<mo>∫</mo>'; if(n==='infty') return '<mi>∞</mi>';
      if(n==='frac'){ var a=atom(), b=atom(); return '<mfrac>'+a+b+'</mfrac>'; }
      if(n==='sqrt'){ return '<msqrt>'+atom()+'</msqrt>'; }
      if(n==='cdot') return '<mo>⋅</mo>'; if(n==='pm') return '<mo>±</mo>'; if(n==='mp') return '<mo>∓</mo>'; if(n==='times') return '<mo>×</mo>'; if(n==='pi') return '<mi>π</mi>'; if(n==='alpha') return '<mi>α</mi>'; if(n==='leq'||n==='le') return '<mo>≤</mo>'; if(n==='geq'||n==='ge') return '<mo>≥</mo>'; if(n==='neq'||n==='ne') return '<mo>≠</mo>'; if(n==='approx') return '<mo>≈</mo>'; if(n==='beta') return '<mi>β</mi>'; if(n==='theta') return '<mi>θ</mi>'; if(n==='lambda') return '<mi>λ</mi>'; if(n==='to'||n==='rightarrow') return '<mo>→</mo>'; if(n==='cdots'||n==='ldots') return '<mo>…</mo>';
      return '<mi>'+esc(n)+'</mi>'; }
    i++;
    if(/[a-zA-Z]/.test(c)) return '<mi>'+c+'</mi>';
    if(/[0-9]/.test(c)){ var d=c; while(/[0-9.]/.test(tex[i]||'')) d+=tex[i++]; return '<mn>'+d+'</mn>'; }
    return '<mo>'+esc(c)+'</mo>';
  }
  function seq(end){
    var out='';
    while(i<tex.length && tex[i]!==end){
      var base=atom(); if(base===null) break;
      var sub=null, sup=null;
      for(var k=0;k<2;k++){ while(tex[i]===' ') i++; if(tex[i]==='_'){ i++; sub=atom(); } else if(tex[i]==='^'){ i++; sup=atom(); } }
      var big=base==='<mo>∑</mo>'||base==='<mo>∫</mo>';
      if(sub&&sup) out+=(big?'<munderover>':'<msubsup>')+base+sub+sup+(big?'</munderover>':'</msubsup>');
      else if(sub) out+=(big?'<munder>':'<msub>')+base+sub+(big?'</munder>':'</msub>');
      else if(sup) out+=(big?'<mover>':'<msup>')+base+sup+(big?'</mover>':'</msup>');
      else out+=base;
    }
    return out;
  }
  return seq();
}

/* ---------- 代码高亮：与 code_highlight.cpp 一样只用字重与灰度 ---------- */
var KW={
  rust:'fn let mut pub use mod struct enum impl trait for in if else match return loop while break continue as ref self Self crate super where const static unsafe async await move dyn true false Some None Ok Err',
  python:'def class return if elif else for while in not and or is import from as with try except finally raise lambda yield pass break continue None True False global nonlocal async await',
  java:'public private protected class interface extends implements static final void int long double float boolean char new return if else for while switch case break continue try catch finally throw throws import package this super null true false var String',
  go:'package import func var const type struct interface map chan go defer return if else for range switch case default break continue select nil true false string int error',
  cpp:'#include int long double float char bool void auto const constexpr static struct class public private protected return if else for while switch case break continue namespace using template typename new delete nullptr true false std',
  javascript:'function const let var return if else for while of in new class extends import from export default async await try catch finally throw null undefined true false this typeof'
};
var KWS={}; Object.keys(KW).forEach(function(k){ KWS[k]=new Set(KW[k].split(' ')); });
function highlight(code,lang){
  lang=(lang||'').toLowerCase(); if(lang==='c'||lang==='c++') lang='cpp'; if(lang==='js'||lang==='ts'||lang==='typescript') lang='javascript'; if(lang==='py') lang='python'; if(lang==='rs') lang='rust';
  var kw=KWS[lang]; if(!kw) return esc(code);
  var out='', i=0, n=code.length;
  var lineC = lang==='python'?'#':'//';
  while(i<n){
    var c=code[i];
    if(code.startsWith(lineC,i) && !(lang==='cpp'&&code.startsWith('#include',i))){ var e=code.indexOf('\n',i); if(e<0) e=n; out+='<span class="c">'+esc(code.slice(i,e))+'</span>'; i=e; continue; }
    if(code.startsWith('/*',i)&&lang!=='python'){ var e2=code.indexOf('*/',i+2); e2=e2<0?n:e2+2; out+='<span class="c">'+esc(code.slice(i,e2))+'</span>'; i=e2; continue; }
    if(code.startsWith('"""',i)){ var e3=code.indexOf('"""',i+3); e3=e3<0?n:e3+3; out+='<span class="s">'+esc(code.slice(i,e3))+'</span>'; i=e3; continue; }
    if(c==='"'||c==="'"||c==='`'){ var j=i+1; while(j<n&&code[j]!==c&&code[j]!=='\n'){ if(code[j]==='\\') j++; j++; } j=Math.min(n,j+1); out+='<span class="s">'+esc(code.slice(i,j))+'</span>'; i=j; continue; }
    if(/[0-9]/.test(c)){ var j2=i; while(j2<n&&/[0-9a-fA-Fx._]/.test(code[j2])) j2++; out+='<span class="n">'+esc(code.slice(i,j2))+'</span>'; i=j2; continue; }
    if(/[A-Za-z_#]/.test(c)){ var j3=i+1; while(j3<n&&/[A-Za-z0-9_]/.test(code[j3])) j3++; var w=code.slice(i,j3);
      if(code[j3]==='!'&&lang==='rust'){ out+='<span class="s">'+esc(w)+'!</span>'; i=j3+1; continue; }
      if(kw.has(w)||code[j3]==='(') out+='<span class="k">'+esc(w)+'</span>'; else out+=esc(w);
      i=j3; continue; }
    out+=esc(c); i++;
  }
  return out;
}

/* ---------- 迷你 Markdown 渲染（演示用的子集） ---------- */
function cjkStart(s){ return /^[\u3000-\u303f\u3400-\u9fff\uff00-\uffef]/.test(String(s).replace(/^\s+/,'')); }
function inline(s,ctx){
  var out='', i=0;
  while(i<s.length){
    var r=s.slice(i), m;
    if((m=/^`([^`]+)`/.exec(r))){ out+='<code>'+esc(m[1])+'</code>'; i+=m[0].length; continue; }
    if((m=/^\[\[([^\]|]+)(?:\|([^\]]+))?\]\]/.exec(r))){
      var target=m[1].trim(), alias=m[2], note=target.split('#')[0];
      var ok=!note || (ctx&&ctx.exists?ctx.exists(note):true);
      out+='<span class="wl'+(ok?'':' missing')+'" data-t="'+esc(target)+'"'+(alias?' data-a="1"':'')+'>'+esc(alias||target)+'</span>'; i+=m[0].length; continue; }
    if((m=/^!\[([^\]]*)\]\(([^)]+)\)/.exec(r))){ out+='<img data-src="'+esc(m[2])+'" alt="'+esc(m[1])+'">'; i+=m[0].length; continue; }
    if((m=/^\[([^\]]+)\]\(([^)]+)\)/.exec(r))){ out+='<a data-href="'+esc(m[2])+'">'+inline(m[1],ctx)+'</a>'; i+=m[0].length; continue; }
    if((m=/^\*\*([^*]+)\*\*/.exec(r))){ out+='<strong>'+inline(m[1],ctx)+'</strong>'; i+=m[0].length; continue; }
    if((m=/^~~([^~]+)~~/.exec(r))){ out+='<s>'+inline(m[1],ctx)+'</s>'; i+=m[0].length; continue; }
    if((m=/^\*([^*]+)\*/.exec(r))){ out+='<em>'+inline(m[1],ctx)+'</em>'; i+=m[0].length; continue; }
    if((m=/^\$([^$]+)\$/.exec(r))){ out+='<math data-tex="'+esc(m[1])+'">'+tex2mml(m[1])+'</math>'; i+=m[0].length; continue; }
    out+=esc(s[i]); i++;
  }
  return out;
}
function listHtml(items,ctx){
  var p=0;
  function list(d){ var tag=items[p].o?'ol':'ul', h='<'+tag+'>';
    while(p<items.length&&items[p].d===d){ var it=items[p++]; h+='<li>'+inline(it.t,ctx); if(p<items.length&&items[p].d>d) h+=list(items[p].d); h+='</li>'; }
    return h+'</'+tag+'>'; }
  var out=''; while(p<items.length) out+=list(items[p].d); return out;
}
/* 原样保留的 HTML 块：只预览安全的部分 */
function safeHtml(src){
  var doc=new DOMParser().parseFromString('<body>'+src+'</body>','text/html'), b=doc.body;
  b.querySelectorAll('script,style,iframe,object,embed,link,meta,form,input,button,textarea').forEach(function(x){ x.remove(); });
  b.querySelectorAll('*').forEach(function(x){ [].slice.call(x.attributes).forEach(function(a){ if(/^on/i.test(a.name)||/^(src|srcset|href|style)$/i.test(a.name)) x.removeAttribute(a.name); }); });
  b.querySelectorAll('img').forEach(function(x){ x.replaceWith(doc.createTextNode(x.getAttribute('alt')||'')); });
  var empty=!b.textContent.trim();
  return {html:empty?esc(siteLang()==='en'?'This content can’t be previewed. Switch to Source to view it.':'此内容无法预览，请切换源码查看。'):b.innerHTML,empty:empty};
}
/* 文件开头的 front matter：简单的「键: 值」排成表格，其他写法按原文显示 */
function frontMatter(L){
  if(L[0]!=='---') return null; var end=-1; for(var k=1;k<L.length;k++) if(L[k]==='---'){ end=k; break; } if(end<0) return null;
  var lines=L.slice(1,end), rows=[], simple=lines.length>0;
  lines.forEach(function(x){ var m=/^([A-Za-z_][\w-]*):[ ]+([^\[{|>&*!#].*)$/.exec(x); if(m) rows.push([m[1],m[2]]); else simple=false; });
  var html=simple?'<table class="tbl fm"><tbody>'+rows.map(function(r){ return '<tr><td class="k">'+esc(r[0])+'</td><td>'+esc(r[1])+'</td></tr>'; }).join('')+'</tbody></table>'
    :'<pre class="fmraw"><code>'+esc(L.slice(0,end+1).join('\n'))+'</code></pre>';
  return {html:html,next:end+1};
}
function render(md,ctx){
  var L=md.replace(/\r/g,'').split('\n'), html='', i=0, fm=frontMatter(L);
  if(fm){ html+=fm.html; i=fm.next; }
  while(i<L.length){
    var l=L[i], m;
    if(!l.trim()){ i++; continue; }
    if((m=/^```(\w*)/.exec(l))){ var lang=m[1], buf=[]; i++; while(i<L.length&&!/^```/.test(L[i])) buf.push(L[i++]); i++;
      var src=buf.join('\n'); html+='<pre data-lang="'+esc(lang)+'" data-src="'+esc(src)+'"><code>'+highlight(src,lang)+'</code></pre>'; continue; }
    if(/^\$\$/.test(l)){ var tb=[]; i++; while(i<L.length&&!/^\$\$/.test(L[i])) tb.push(L[i++]); i++; var tex=tb.join(' ');
      html+='<div class="mathd" contenteditable="false" data-tex="'+esc(tex)+'"><math display="block">'+tex2mml(tex)+'</math></div>'; continue; }
    if((m=/^(#{1,6}) (.*)$/.exec(l))){ var lv=Math.min(4,m[1].length); html+='<h'+lv+'>'+inline(m[2],ctx)+'</h'+lv+'>'; i++; continue; }
    if((m=/^> \[!(\w+)\][+-]?\s*(.*)$/.exec(l)) && CALLOUT[m[1].toUpperCase()]){
      var k=m[1].toUpperCase(), spec=CALLOUT[k], title=m[2], body=[]; i++;
      while(i<L.length&&/^>/.test(L[i])){ body.push(L[i].replace(/^> ?/,'')); i++; }
      html+='<div class="callout co'+spec[0]+'" data-k="'+k+'" data-title="'+esc(title)+'"><div class="ct" contenteditable="false"><svg viewBox="0 0 24 24">'+spec[2]+'</svg><span class="tt">'+(title?inline(title,ctx):spec[1])+'</span><span class="mk">[!'+esc(m[1])+']'+(title?' '+esc(title):'')+'</span></div>'+
        body.filter(function(x){return x.trim();}).map(function(x){return '<p>'+inline(x,ctx)+'</p>';}).join('')+'</div>'; continue; }
    if(/^>/.test(l)){ var q=[]; while(i<L.length&&/^>/.test(L[i])){ q.push(L[i].replace(/^> ?/,'')); i++; } html+='<blockquote><p>'+inline(q.join(' '),ctx)+'</p></blockquote>'; continue; }
    if(/^- \[[ xX]\] /.test(l)){ html+='<ul class="task">'; while(i<L.length&&(m=/^- \[([ xX])\] (.*)$/.exec(L[i]))){ html+='<li><span class="cb'+(m[1]===' '?'':' on')+'" role="checkbox" tabindex="0" aria-checked="'+(m[1]!==' ')+'" aria-label="'+esc(m[2])+'" contenteditable="false"></span><span>'+inline(m[2],ctx)+'</span></li>'; i++; } html+='</ul>'; continue; }
    if(/^([-*]|\d+\.) /.test(l)){ var items=[]; while(i<L.length&&(m=/^(\s*)([-*]|\d+\.) (.*)$/.exec(L[i]))&&!/^\s*- \[[ xX]\] /.test(L[i])){ items.push({d:m[1].length,o:/\d/.test(m[2]),t:m[3]}); i++; } html+=listHtml(items,ctx); continue; }
    if(/^<(div|p|details|center|table|section|figure|h[1-6])\b/i.test(l)){ var hb=[]; while(i<L.length&&L[i].trim()){ hb.push(L[i]); i++; } var hs=hb.join('\n'), pv=safeHtml(hs);
      html+='<div class="rawh" contenteditable="false" data-src="'+esc(hs)+'"><div class="rv'+(pv.empty?' muted':'')+'">'+pv.html+'</div></div>'; continue; }
    if(/^\|/.test(l)){ var rows=[]; while(i<L.length&&/^\|/.test(L[i])){ rows.push(L[i]); i++; }
      var cells=function(r){ return r.replace(/^\||\|$/g,'').split(/(?<!\\)\|/).map(function(c){return c.trim().replace(/\\\|/g,'|');}); };
      html+='<table class="tbl"><thead><tr>'+cells(rows[0]).map(function(c){return '<th>'+inline(c,ctx)+'</th>';}).join('')+'</tr></thead><tbody>'+
        rows.slice(2).map(function(r){ return '<tr>'+cells(r).map(function(c){return '<td>'+inline(c,ctx)+'</td>';}).join('')+'</tr>'; }).join('')+'</tbody></table>'; continue; }
    var p=[l]; i++; while(i<L.length&&L[i].trim()&&!/^(#|>|- |\* |\d+\. |\||```|\$\$)/.test(L[i])) p.push(L[i++]);
    var txt=p.join(' ');
    html+='<p class="b'+(cjkStart(txt)?' cjk':'')+'">'+inline(txt,ctx)+'</p>';
  }
  return html;
}
/* 文档视图 → Markdown（演示里在文档视图改过后切到源码用） */
function inl(node){
  var s='';
  node.childNodes.forEach(function(n){
    if(n.nodeType===3){ s+=n.nodeValue; return; }
    if(n.nodeType!==1) return;
    var t=n.tagName.toLowerCase();
    if(n.classList.contains('wl')){ var tg=n.dataset.t||n.textContent; s+='[['+tg+(n.dataset.a||n.textContent!==tg?'|'+n.textContent:'')+']]'; return; }
    if(t==='math'){ s+='$'+(n.dataset.tex||n.textContent)+'$'; return; }
    if(t==='strong'||t==='b') s+='**'+inl(n)+'**';
    else if(t==='em'||t==='i') s+='*'+inl(n)+'*';
    else if(t==='code') s+='`'+n.textContent+'`';
    else if(t==='s'||t==='strike'||t==='del') s+='~~'+inl(n)+'~~';
    else if(t==='a') s+='['+inl(n)+']('+(n.dataset.href||'')+')';
    else if(t==='img'||n.classList.contains('img-off')) s+='!['+(n.getAttribute('alt')||n.dataset.alt||'')+']('+(n.dataset.src||'')+')';
    else if(t==='br') s+=' ';
    else s+=inl(n);
  });
  return s.replace(/\u00a0/g,' ');
}
function listMd(n,ind){
  var ord=n.tagName==='OL', k=0, out=[], last='  ';
  [].forEach.call(n.children,function(c){
    if(c.tagName==='UL'||c.tagName==='OL'){ out.push(listMd(c,ind+last)); return; }
    var mark=ord?(++k)+'. ':'- '; last=' '.repeat(mark.length);
    var cl=c.cloneNode(true); [].slice.call(cl.children).forEach(function(x){ if(x.tagName==='UL'||x.tagName==='OL') x.remove(); });
    out.push(ind+mark+inl(cl).trim());
    [].forEach.call(c.children,function(x){ if(x.tagName==='UL'||x.tagName==='OL') out.push(listMd(x,ind+last)); });
  });
  return out.join('\n');
}
function serialize(md){
  var out=[];
  md.childNodes.forEach(function(n){
    if(n.nodeType===3){ if(n.nodeValue.trim()) out.push(n.nodeValue.trim()); return; }
    if(n.nodeType!==1) return;
    var t=n.tagName.toLowerCase();
    if(/^h[1-6]$/.test(t)) out.push('#'.repeat(+t[1])+' '+inl(n));
    else if(t==='ul'&&n.classList.contains('task')) out.push([].map.call(n.children,function(li){ var cb=li.querySelector('.cb'); var sp=li.querySelector('span:not(.cb)')||li; return '- ['+(cb&&cb.classList.contains('on')?'x':' ')+'] '+inl(sp); }).join('\n'));
    else if(t==='ul'||t==='ol') out.push(listMd(n,''));
    else if(t==='table'&&n.classList.contains('fm')) out.push('---\n'+[].map.call(n.querySelectorAll('tr'),function(tr){ return tr.children[0].textContent.trim()+': '+tr.children[1].textContent.trim(); }).join('\n')+'\n---');
    else if(n.classList.contains('fmraw')) out.push(n.textContent);
    else if(n.classList.contains('rawh')) out.push(n.dataset.src);
    else if(t==='blockquote') out.push('> '+inl(n));
    else if(n.classList.contains('callout')){ var k=n.dataset.k, ti=n.dataset.title; out.push(['> [!'+k+']'+(ti?' '+ti:'')].concat([].filter.call(n.children,function(c){return !c.classList.contains('ct');}).map(function(c){return '> '+inl(c);})).join('\n')); }
    else if(t==='table'){ var rows=[].map.call(n.querySelectorAll('tr'),function(tr){ return '| '+[].map.call(tr.children,function(c){return inl(c).replace(/\|/g,'\\|');}).join(' | ')+' |'; }); rows.splice(1,0,'|'+rows[0].split(' | ').map(function(){return '---';}).join('|')+'|'); out.push(rows.join('\n')); }
    else if(t==='pre') out.push('```'+(n.dataset.lang||'')+'\n'+(n.dataset.src!=null?n.dataset.src:n.textContent)+'\n```');
    else if(n.classList.contains('mathd')) out.push('$$\n'+n.dataset.tex+'\n$$');
    else out.push(inl(n));
  });
  return out.join('\n\n')+'\n';
}

/* ---------- 示例笔记 ---------- */
var BADGE='data:image/svg+xml;utf8,'+encodeURIComponent('<svg xmlns="http://www.w3.org/2000/svg" width="96" height="20"><rect rx="3" width="96" height="20" fill="#555"/><rect rx="3" x="44" width="52" height="20" fill="#1a7f37"/><rect x="44" width="6" height="20" fill="#1a7f37"/><g fill="#fff" font-family="Verdana,sans-serif" font-size="11"><text x="7" y="14">build</text><text x="51" y="14">passing</text></g></svg>');
function sampleNotes(lang){
  if(lang==='en') return [
    {name:'Welcome',md:'# Welcome to Vellora\n\nOpen a file and it is already a formatted document. Click where you want to change it, with no flipping between source and preview. See [[Chapter 3]] and [[Reading notes#Excerpts]].\n\n## Writing list\n\n- [x] Tidy the reading notes\n- [x] Add a table to chapter 3\n- [ ] Send the first draft by Friday\n\n> [!NOTE]\n> Writing is rewriting.\n\n## Shortcuts\n\n| Action | Shortcut |\n|---|---|\n| Source mode | F6 |\n| Find | Ctrl+F |\n| Sidebar | Ctrl+\\ |\n| Settings | Ctrl+, |\n'},
    {name:'Chapter 3',md:'# Chapter 3\n\nThis chapter is about structure. Back to [[Welcome]].\n\n## Structure\n\nBody text.\n'},
    {name:'Reading notes',md:'# Reading notes\n\n## Excerpts\n\nGood writing is rewritten. See [[Welcome]], and [[A note not written yet]].\n'}
  ];
  return [
    {name:'欢迎使用',md:'# 欢迎使用 Vellora\n\n打开就是排版好的文档。想改哪里，直接点进去改，不用在源码和预览之间来回切。参考 [[第三章]] 和 [[读书笔记#摘录]]。\n\n## 写作清单\n\n- [x] 整理读书笔记\n- [x] 给第三章补一张表格\n- [ ] 周五前交初稿\n\n> [!NOTE]\n> 文章不是写出来的，是改出来的。\n\n## 常用快捷键\n\n| 操作 | 快捷键 |\n|---|---|\n| 切换源码模式 | F6 |\n| 搜索 | Ctrl+F |\n| 侧栏 | Ctrl+\\ |\n| 设置 | Ctrl+, |\n'},
    {name:'第三章',md:'# 第三章\n\n这一章讲结构。回到 [[欢迎使用]]。\n\n## 结构\n\n正文段落。\n'},
    {name:'读书笔记',md:'# 读书笔记\n\n## 摘录\n\n好文章是改出来的。见 [[欢迎使用]]，还有 [[还没写的笔记]]。\n'}
  ];
}

/* 侧边栏里的第二个文件夹 */
function blogNotes(lang){
  if(lang==='en') return [
    {name:'Year in review',md:'# 2026 in review\n\nThe biggest change this year: writing became a daily habit.\n\n## Numbers\n\n- Wrote **48** posts\n- Finished **31** books\n'},
    {name:'Drafts',md:'# Drafts\n\n- On slow reading\n- Traveling alone\n'}
  ];
  return [
    {name:'年终总结',md:'# 2026 年终总结\n\n今年最大的变化，是把写作变成了每天的习惯。\n\n## 数字\n\n- 写了 **48** 篇文章\n- 读完 **31** 本书\n'},
    {name:'草稿箱',md:'# 草稿箱\n\n- 关于慢阅读\n- 一个人的旅行\n'}
  ];
}

/* ---------- 快捷键（shortcuts.h 默认值） ---------- */
var ACTIONS=[
  ['FileAndWindow','open','打开文件','Open file','Ctrl+O'],
  ['FileAndWindow','save','保存','Save','Ctrl+S'],
  ['FileAndWindow','export','导出为 HTML、PDF 或 PNG','Export as HTML, PDF or PNG','Ctrl+Shift+E'],
  ['FileAndWindow','settings','打开设置','Open settings','Ctrl+,'],
  ['FileAndWindow','toggleMode','切换文档 / 源码','Switch document / source','F6'],
  ['FileAndWindow','toggleSidebar','显示或隐藏侧边栏','Show or hide sidebar','Ctrl+\\'],
  ['FileAndWindow','revealFile','在侧边栏显示文件','Show file in sidebar','Ctrl+Shift+R'],
  ['FileAndWindow','backlinks','查看反向链接','Show backlinks','Ctrl+Shift+L'],
  ['Find','find','查找','Find','Ctrl+F'],
  ['Find','replace','替换','Replace','Ctrl+H'],
  ['Format','bold','粗体','Bold','Ctrl+B'],
  ['Format','italic','斜体','Italic','Ctrl+I'],
  ['Format','inlineCode','行内代码','Inline code','Ctrl+E'],
  ['Format','strike','删除线','Strikethrough','Ctrl+Shift+X'],
  ['Format','math','公式','Formula','Ctrl+Shift+M'],
  ['Format','quote','引用','Quote','Ctrl+Shift+B'],
  ['Format','codeBlock','代码块','Code block','Ctrl+Alt+C'],
  ['Format','orderedList','有序列表','Numbered list','Ctrl+Shift+7'],
  ['Format','bulletList','无序列表','Bulleted list','Ctrl+Shift+8'],
  ['Format','paragraph','正文','Body text','Ctrl+Alt+0'],
  ['Format','heading1','一级标题','Heading 1','Ctrl+Alt+1'],
  ['Format','heading2','二级标题','Heading 2','Ctrl+Alt+2'],
  ['Format','heading3','三级标题','Heading 3','Ctrl+Alt+3'],
  ['Files','rename','重命名','Rename','F2'],
  ['Files','delete','删除','Delete','Del'],
  ['Tabs','nextTab','下一个标签','Next tab','Ctrl+Tab'],
  ['Tabs','previousTab','上一个标签','Previous tab','Ctrl+Shift+Tab'],
  ['Tabs','closeTab','关闭标签','Close tab','Ctrl+W'],
  ['Tabs','reopenTab','重新打开关闭的标签','Reopen closed tab','Ctrl+Shift+T'],
  ['Tabs','back','后退','Back','Alt+Left'],
  ['Tabs','forward','前进','Forward','Alt+Right']
];
/* macOS binds Back / Forward to Cmd+[ / Cmd+] (qt-app/src/shortcuts.h). */
if(isMac) ACTIONS.forEach(function(a){ if(a[1]==='back') a[4]='Ctrl+['; else if(a[1]==='forward') a[4]='Ctrl+]'; });
var GROUPS={FileAndWindow:['文件与窗口','Files and window'],Find:['查找','Find'],Format:['文本格式','Text formatting'],Files:['侧边栏文件','Sidebar files'],Tabs:['标签页','Tabs']};
var SYSTEM=[['撤销','Undo','Ctrl+Z'],['重做','Redo','Ctrl+Y'],['复制 / 剪切 / 粘贴','Copy / cut / paste','Ctrl+C'],['全选','Select all','Ctrl+A'],['关闭面板或取消','Close panel or cancel','Esc'],['显示顶部栏','Show top bar','Alt']];
function comboOf(e){
  var k=e.key; if(['Control','Shift','Alt','Meta'].indexOf(k)>=0) return null;
  if(k===' ') k='Space'; else if(k.indexOf('Arrow')===0) k=k.slice(5); else if(k==='Delete') k='Del'; else if(k==='Escape') k='Esc'; else if(k.length===1) k=k.toUpperCase();
  if(e.shiftKey && /^[!@#$%^&*()]$/.test(e.key)) k='1234567890'['!@#$%^&*()'.indexOf(e.key)];
  if(e.code&&/^Digit\d$/.test(e.code)) k=e.code.slice(5);
  if(e.code==='Backslash') k='\\'; if(e.code==='Comma') k=',';
  var p=[]; if(e.ctrlKey||e.metaKey) p.push('Ctrl'); if(e.altKey) p.push('Alt'); if(e.shiftKey) p.push('Shift'); p.push(k);
  return p.join('+');
}
function keycaps(c){ if(!c) return ''; return c.split('+').map(function(x){ return '<span class="kc">'+esc(isMac&&x==='Ctrl'?'⌘':x)+'</span>'; }).join(''); }

/* ============================================================
   App：一个可交互的 Vellora 窗口
   ============================================================ */
var instances=[];
function App(host,opt){
  this.host=host; this.o=opt||{}; instances.push(this);
  this.lang=this.o.lang||siteLang(); this.langMode='system';
  this.themeMode='system';
  this.s={scale:'std',width:'std',lineSpacing:'std',cjkIndent:true,autosave:'pause',pause:3,external:'ask',view:'doc',openTarget:'current',trash:true,confirmMove:true,tabWidth:2,srcWrap:true,paper:'A4',margin:'std',pngScale:2,embedImages:true,printLight:true,netImages:false,autoHide:false,reopen:false,checkStartup:false};
  this.keys={}; var self=this; ACTIONS.forEach(function(a){ self.keys[a[1]]=a[4]; });
  this.s.remember=true;
  this.build();
}
App.prototype.t=function(zh,en){ return this.lang==='en'?en:zh; };
App.prototype.destroy=function(){
  clearInterval(this.expT); clearTimeout(this.saveT); clearTimeout(this.failT);
  if(this.sideObserver) this.sideObserver.disconnect();
  instances=instances.filter(function(a){return a!==this;},this);
};
App.prototype.build=function(){
  var o=this.o, self=this;
  if(this.sideObserver) this.sideObserver.disconnect();
  clearTimeout(this.saveT); clearTimeout(this.failT); clearInterval(this.expT);
  this.find=null; this.settingsOpen=false; this.comp=null;
  this.notes=(o.notes&&o.notes(this.lang))||sampleNotes(this.lang);
  if(o.extraNotes) this.notes=this.notes.concat(o.extraNotes(this.lang));
  this.folders=o.folders?o.folders(this.lang):[];
  /* 侧边栏可放多个文件夹：docs 之外，侧边栏打开的演示再放一个「博客」 */
  this.rootName=o.rootName?o.rootName(this.lang):'docs';
  this.roots=[{name:this.rootName,collapsed:false,main:true}];
  if(o.roots!==false&&(o.side||o.roots)&&!o.oneRoot){ var bl=this.lang==='en'?'Blog':'博客'; this.roots.push({name:bl,collapsed:false}); this.notes=this.notes.concat(blogNotes(this.lang).map(function(n){ n.root=bl; return n; })); }
  this.tabs=[]; this.closed=[];
  this.cur=null; this.mode='doc'; this.dirty=false;
  this.host.innerHTML='';
  var a=this.app=el('<div class="app" tabindex="0" role="application" aria-label="Vellora" style="--h:'+(o.h||440)+'px"></div>');
  if(this.themeMode!=='system') a.classList.add(this.themeMode==='dark'?'force-dark':'force-light');
  this.host.appendChild(a);
  a.innerHTML=this.toolbarHtml()+'<div class="body"><div class="side closed"></div><div class="col"><div class="tabsbar" role="tablist" aria-label="'+this.t('标签页','Tabs')+'"></div><div class="page"></div></div></div>';
  this.tb=a.querySelector('.tb'); this.side=a.querySelector('.side'); this.page=a.querySelector('.page'); this.body=a.querySelector('.body'); this.tabsEl=a.querySelector('.tabsbar');
  // 普通演示只在能停靠时自动展开；文件树等专题需要直接展示浮动侧栏。
  this.toggleSide(false,true);
  if(o.side){
    var fitSide=function(){ self.toggleSide(a.clientWidth>=(o.side==='docked'?1024:640),true); };
    fitSide();
    this.sideObserver=new ResizeObserver(fitSide);
    this.sideObserver.observe(a);
  }
  this.sideTab=o.sideTab||'files';
  this.applyReading();
  this.wireToolbar(); this.wireKeys(); this.wirePage();
  this.wireStats();
  this.renderSide();
  var start=o.note; if(typeof start==='string'&&start[0]==='@') start=(this.notes[+start.slice(1)]||this.notes[0]).name;
  if(o.tabs) o.tabs(this.lang).forEach(function(nm){ self.open(nm,true,true); });
  this.open(start||this.notes[0].name,true);
  if(o.mode==='src') this.setMode('src');
  if(o.init) o.init(this);
};
App.prototype.toolbarHtml=function(){
  var t=this.t.bind(this);
  return '<div class="tb">'+
    '<button class="tbtn open" title="'+t('打开文件','Open file')+'">'+I.open+'<span>'+t('打开','Open')+'</span></button>'+
    '<div class="ttl"><b class="fn"></b><small><span class="st"></span><span class="rf"></span></small></div>'+
    '<div class="mid"><div class="aseg" role="group" aria-label="'+t('视图','View')+'"><button data-m="doc" class="on" aria-pressed="true">'+t('文档','Doc')+'</button><button data-m="src" aria-pressed="false">'+t('源码','Source')+'</button></div></div>'+
    '<div class="right"><button class="tbtn save" disabled title="'+t('保存','Save')+'">'+I.save+'<span>'+t('保存','Save')+'</span></button>'+
    '<button class="tbtn b-find" title="'+t('查找','Find')+'">'+I.search+'</button>'+
    '<button class="tbtn b-side" title="'+t('显示或隐藏侧边栏','Show or hide sidebar')+'">'+I.panel+'</button>'+
    '<button class="tbtn b-gear" title="'+t('设置','Settings')+'">'+I.gear+'</button></div></div>';
};
App.prototype.applyReading=function(){
  var sc={small:.875,std:1,large:1.125,larger:1.25}[this.s.scale], w={narrow:680,std:800,wide:960}[this.s.width];
  this.app.style.setProperty('--a-scale',sc); this.app.style.setProperty('--a-width',w+'px');
  /* 行距：紧凑 24 px、标准 28 px、宽松 32 px（16 px 字号时，app_settings.cpp） */
  this.app.style.setProperty('--a-lh',{compact:24/28,std:1,relaxed:32/28}[this.s.lineSpacing]);
  this.app.style.setProperty('--a-tab',this.s.tabWidth);
  this.app.classList.toggle('nowrap',!this.s.srcWrap);
  this.app.classList.toggle('noindent',!this.s.cjkIndent);
};
App.prototype.note=function(n){ for(var i=0;i<this.notes.length;i++) if(this.notes[i].name.toLowerCase()===String(n).toLowerCase()) return this.notes[i]; return null; };
App.prototype.ctx=function(){ var self=this; return {exists:function(n){ return !!self.note(n); }}; };
App.prototype.refsTo=function(name){
  var self=this, list=[];
  this.notes.forEach(function(n){ if(n.name===name) return; var re=/\[\[([^\]|#]*)(#[^\]|]*)?(\|[^\]]*)?\]\]/g, m, c=0, line='';
    while((m=re.exec(n.md))){ if(m[1].trim().toLowerCase()===name.toLowerCase()){ c++; if(!line){ var s=n.md.lastIndexOf('\n',m.index)+1, e=n.md.indexOf('\n',m.index); line=n.md.slice(s,e<0?undefined:e); } } }
    if(c) list.push({note:n,count:c,line:line}); });
  return list;
};
App.prototype.updateTitle=function(){
  var t=this.t.bind(this), fn=this.tb.querySelector('.fn'), st=this.tb.querySelector('.st'), rf=this.tb.querySelector('.rf');
  fn.textContent=this.cur?this.cur.name+'.md':t('未打开文件','No file open');
  if(this.status==='saving') st.textContent=t('正在保存','Saving…');
  else if(this.status&&this.status.text) st.textContent=this.status.text;
  else if(this.dirty&&this.cur&&this.cur._paused) st.textContent=t('文件已被删除或移动，自动保存已暂停','File deleted or moved. Auto-save paused');
  else if(this.status==='saved') st.textContent=t('已保存','Saved');
  else if(!this.cur) st.textContent=t('未打开文件','No file open');
  else if(this.dirty) st.textContent='● '+t('有未保存更改','Unsaved changes');
  else st.textContent=t('Markdown 文档','Markdown document');
  var refs=this.cur?this.refsTo(this.cur.name).reduce(function(a,b){return a+b.count;},0):0;
  rf.innerHTML=refs?' &nbsp;•&nbsp; <span class="refs" title="'+t('查看反向链接','Show backlinks')+'">'+(this.lang==='en'?refs+(refs>1?' links':' link'):refs+' 处引用')+'</span>':'';
  var sv=this.tb.querySelector('.save'); sv.disabled=!this.dirty; sv.classList.toggle('dirty',this.dirty);
  this.renderTabs();
};
App.prototype.fail=function(text){ var self=this; this.status={text:text}; this.updateTitle(); clearTimeout(this.failT); this.failT=setTimeout(function(){ if(self.status&&self.status.text===text){ self.status=null; self.updateTitle(); } },4000); };
App.prototype.segSync=function(){ var m=this.mode; this.tb.querySelectorAll('.aseg button').forEach(function(b){ b.classList.toggle('on',b.dataset.m===m); b.setAttribute('aria-pressed',b.dataset.m===m); }); };
App.prototype.rememberPosition=function(){
  if(!this.cur||!this.s.remember) return;
  var pos=this.cur._positions||(this.cur._positions={});
  pos[this.mode]=this.page.scrollTop;
};
App.prototype.restorePosition=function(){
  var pos=this.cur&&this.cur._positions;
  this.page.scrollTop=pos&&pos[this.mode]||0;
};
App.prototype.open=function(name,first,newTab){
  var n=this.note(name); if(!n) return;
  this.rememberPosition();
  this.closePops(); this.closeFind();
  var at=this.tabs.indexOf(this.cur), prev=this.cur;
  /* 已经开着就切过去；Ctrl+点击、固定的标签或设置为新标签时开新标签，否则在当前标签打开 */
  if(this.tabs.indexOf(n)<0){
    if(newTab||at<0||this.s.openTarget==='newTab'||(prev&&prev._pinned)) this.tabs.splice(at<0?this.tabs.length:at+1,0,n);
    else {
      this.tabs[at]=n;
      /* 同一个标签里换了文档：记进这个标签自己的后退记录（最多 50 条） */
      var h=prev._hist||{back:[],fwd:[]}; delete prev._hist; h.back.push(prev); if(h.back.length>50) h.back.shift(); h.fwd=[]; n._hist=h;
    }
  }
  /* 每个标签各自记着有没有未保存的更改 */
  if(this.cur&&this.cur!==n) this.cur._dirty=this.dirty;
  this.cur=n; this.dirty=!!n._dirty; this.status=null;
  if(!this.dirty) n._saved=n.md;
  if(this.settingsOpen) this.closeSettings();
  /* 默认查看方式：文档、源码，或记住上次 */
  if(!first){ var want=this.s.view==='src'?'src':this.s.view==='doc'?'doc':this.mode; if(want!==this.mode){ this.mode=want; this.segSync(); } }
  this.renderDoc();
  this.updateTitle(); this.renderSide();
  this.restorePosition();
};
/* 后退 / 前进：每个标签各有一份记录 */
App.prototype.goHist=function(d){
  var self=this, t=this.t.bind(this), cur=this.cur; if(!cur||!cur._hist) return true;
  var h=cur._hist, from=d<0?h.back:h.fwd, to=d<0?h.fwd:h.back;
  while(from.length&&this.notes.indexOf(from[from.length-1])<0) from.pop();
  if(!from.length) return true;
  var target=from[from.length-1];
  if(this.tabs.indexOf(target)>=0){ from.pop(); this.open(target.name); return true; }
  function go(){ from.pop(); to.push(cur); var at=self.tabs.indexOf(cur); cur._dirty=false; delete cur._hist; self.tabs[at]=target; target._hist=h; self.dirty=false; self.cur=null; self.open(target.name); }
  if(this.dirty){
    this.syncFromDoc();
    if(this.s.autosave!=='off'){ this.commitSave(); go(); return true; }
    this.dialog(t('未保存更改','Unsaved Changes'),t('当前文档有未保存更改。切换前要保存吗？','This document has unsaved changes. Save before switching?'),[
      {label:t('继续编辑','Keep Editing')},
      {label:t('放弃更改','Discard Changes'),run:function(){ cur.md=cur._saved!=null?cur._saved:cur.md; self.dirty=false; go(); }},
      {label:t('保存并切换','Save and Switch'),primary:true,run:function(){ self.commitSave(); go(); }}]);
    return true;
  }
  go(); return true;
};
App.prototype.renderTabs=function(){
  var self=this, t=this.t.bind(this), bar=this.tabsEl; if(!bar) return;
  bar.innerHTML='';
  this.tabs.forEach(function(n){
    var on=n===self.cur, d=on?self.dirty:!!n._dirty, pin=!!n._pinned;
    var tab=el('<div class="tab'+(on?' on':'')+(d?' dirty':'')+(pin?' pinned':'')+'" draggable="true" role="tab" aria-selected="'+on+'" title="'+esc(n.root||self.rootName)+'/'+esc(n.folder?n.folder+'/':'')+esc(n.name)+'.md">'+(pin?I.pin.replace('class="i"','class="i pin"'):'')+'<span>'+esc(n.name)+'.md</span>'+(pin?(d?'<span class="pdot"></span>':''):'<button class="tx" title="'+t('关闭标签','Close Tab')+'">'+I.x+'</button>')+'</div>');
    tab.onmousedown=function(e){ if(e.button===1){ e.preventDefault(); if(!n._pinned) self.closeTab(n); } };
    tab.onclick=function(e){ if(e.target.closest('.tx')){ self.closeTab(n); return; } if(n!==self.cur) self.switchTo(n.name); };
    tab.oncontextmenu=function(e){ e.preventDefault(); self.tabMenu(e,n); };
    /* 拖动排序：固定的标签始终排在最前 */
    tab.addEventListener('dragstart',function(e){ self.tabDrag=n; tab.classList.add('dragging'); e.dataTransfer.effectAllowed='move'; e.dataTransfer.setData('text/plain',n.name); });
    tab.addEventListener('dragend',function(){ self.tabDrag=null; self.renderTabs(); });
    tab.addEventListener('dragover',function(e){ if(!self.tabDrag||self.tabDrag===n) return; e.preventDefault(); var r=tab.getBoundingClientRect(), after=e.clientX>r.left+r.width/2; tab.classList.toggle('dropl',!after); tab.classList.toggle('dropr',after); });
    tab.addEventListener('dragleave',function(){ tab.classList.remove('dropl','dropr'); });
    tab.addEventListener('drop',function(e){ e.preventDefault(); var m=self.tabDrag; if(!m||m===n) return; var r=tab.getBoundingClientRect(), after=e.clientX>r.left+r.width/2;
      self.tabs.splice(self.tabs.indexOf(m),1); var to=self.tabs.indexOf(n)+(after?1:0), pins=self.tabs.filter(function(x){return x._pinned;}).length;
      to=m._pinned?Math.min(to,pins):Math.max(to,pins); self.tabs.splice(to,0,m); self.tabDrag=null; self.renderTabs(); });
    bar.appendChild(tab);
  });
  if(this.tabs.length){ var lb=el('<button class="tlist" title="'+t('全部标签','All Tabs')+'">'+I.chevD+'</button>'); lb.onclick=function(){ self.tabList(lb); }; bar.appendChild(lb); }
  // A lazy demo can be below the fold. Only move its own tab strip.
  var on=bar.querySelector('.tab.on');
  if(on){
    var tab=on.getBoundingClientRect(), bounds=bar.getBoundingClientRect();
    if(tab.left<bounds.left) bar.scrollLeft+=tab.left-bounds.left;
    else if(tab.right>bounds.right-32) bar.scrollLeft+=tab.right-bounds.right+32;
  }
};
/* 通用菜单：[文字, 提示, 动作, 不可用, 悬停说明]，null 是分隔线 */
App.prototype.menu=function(x,y,items,width){
  var self=this, opener=this.app.contains(document.activeElement)?document.activeElement:null;
  this.closePops();
  var ar=this.app.getBoundingClientRect(), pop=el('<div class="pop" role="menu" style="min-width:'+(width||150)+'px"></div>');
  items.forEach(function(it){
    if(!it){ pop.appendChild(el('<div class="sep"></div>')); return; }
    var d=el('<div class="it'+(it[3]?' off':'')+'" role="menuitem"'+(it[3]?' aria-disabled="true"':' tabindex="0"')+(it[4]?' title="'+esc(it[4])+'"':'')+'>'+it[0]+(it[1]?'<small>'+esc(it[1])+'</small>':'')+'</div>');
    d.onclick=function(){ self.closePops(); if(it[2]) it[2](); };
    if(!it[3]) d.onkeydown=function(e){
      if(e.key==='Enter'||e.key===' '){ e.preventDefault(); d.click(); }
      else if(e.key==='ArrowDown'||e.key==='ArrowUp'){
        e.preventDefault(); var list=[].slice.call(pop.querySelectorAll('.it[tabindex="0"]')), idx=list.indexOf(d);
        if(idx>=0) list[(idx+(e.key==='ArrowDown'?1:list.length-1))%list.length].focus({preventScroll:true});
      }
    };
    pop.appendChild(d); });
  pop.addEventListener('keydown',function(e){
    if(e.key==='Escape'){ e.preventDefault(); e.stopPropagation(); self.closePops(); if(opener&&opener.isConnected) opener.focus({preventScroll:true}); }
  });
  this.app.appendChild(pop);
  var w=pop.offsetWidth, h=pop.offsetHeight, left=x-ar.left, top=y-ar.top;
  pop.style.left=Math.max(8,Math.min(left,ar.width-w-8))+'px'; pop.style.top=Math.max(8,Math.min(top,ar.height-h-8))+'px';
  var first=pop.querySelector('.it[tabindex="0"]');
  if(opener&&first) first.focus({preventScroll:true});
  setTimeout(function(){ document.addEventListener('mousedown',function hdl(ev){ if(!pop.contains(ev.target)) pop.remove(); document.removeEventListener('mousedown',hdl); }); });
  return pop;
};
App.prototype.tabMenu=function(e,n){
  var self=this, t=this.t.bind(this), i=this.tabs.indexOf(n), en=this.lang==='en';
  function unpinned(keep){ return self.tabs.filter(function(x,k){ return !x._pinned&&keep(x,k); }); }
  this.menu(e.clientX,e.clientY,[
    [n._pinned?t('取消固定','Unpin'):t('固定标签','Pin Tab'),'',function(){ self.setPinned(n,!n._pinned); }],
    null,
    [en?'Close':'关闭',this.keys.closeTab,function(){ self.closeTab(n); },n._pinned],
    [t('关闭其他标签','Close Other Tabs'),'',function(){ self.closeTabs(unpinned(function(x){ return x!==n; })); }],
    [t('关闭右侧标签','Close Tabs to the Right'),'',function(){ self.closeTabs(unpinned(function(x,k){ return k>i; })); },i>=this.tabs.length-1],
    [t('关闭已保存的标签','Close Saved Tabs'),'',function(){ self.closeTabs(unpinned(function(x){ return !(x===self.cur?self.dirty:x._dirty); })); }],
    null,
    [t('重新打开关闭的标签','Reopen Closed Tab'),this.keys.reopenTab,function(){ self.reopenTab(); },!this.closed.some(function(x){ return self.notes.indexOf(x)>=0; })],
    null,
    [t('复制路径','Copy Path'),'',function(){ self.copyPath(n); }],
    [t('在侧边栏显示','Reveal in Sidebar'),this.keys.revealFile,function(){ self.reveal(n); }]
  ],200);
};
App.prototype.setPinned=function(n,pin){
  /* 固定的标签按固定的先后排在最前 */
  n._pinned=pin; this.tabs.splice(this.tabs.indexOf(n),1);
  var pins=this.tabs.filter(function(x){ return x._pinned; }).length; this.tabs.splice(pins,0,n); this.renderTabs();
};
App.prototype.tabList=function(btn){
  var self=this, r=btn.getBoundingClientRect();
  var pop=this.menu(r.right,r.bottom+4,this.tabs.map(function(n){ var d=n===self.cur?self.dirty:n._dirty;
    return ['<span class="ck">'+(n===self.cur?'✓':'')+'</span>'+(d?'● ':'')+esc(n.name)+'.md','',function(){ self.switchTo(n.name); }]; }),180);
  var ar=this.app.getBoundingClientRect(); pop.style.left=Math.max(8,r.right-ar.left-pop.offsetWidth)+'px';
};
App.prototype.copyPath=function(n){ var p=(n.root||this.rootName)+'/'+(n.folder?n.folder+'/':'')+n.name+'.md'; try{ navigator.clipboard.writeText(p); }catch(e){} this.toast((this.lang==='en'?'Copied: ':'已复制：')+p); };
App.prototype.reveal=function(n){
  if(!n) return true; var self=this; this.toggleSide(true); this.sideTab='files';
  this.roots.forEach(function(r){ if(n.root?r.name===n.root:r.main) r.collapsed=false; });
  if(n.folder) this.folders.forEach(function(f){ if(f.name===n.folder) f.collapsed=false; });
  this.renderSide();
  var row=[].filter.call(this.side.querySelectorAll('.row'),function(x){ return x._note===n; })[0];
  if(row){ row.scrollIntoView({block:'nearest'}); row.focus({preventScroll:true}); this.focusRow=row; if(row.animate&&motionBehavior()==='smooth') row.animate([{background:'var(--a-pressed)'},{background:'transparent'}],{duration:1200,easing:'cubic-bezier(.165,.84,.44,1)'}); }
  return true;
};
App.prototype.closeTab=function(n,done){
  var self=this, i=this.tabs.indexOf(n); if(i<0){ if(done) done(); return; }
  function rm(){
    i=self.tabs.indexOf(n); self.tabs.splice(i,1); self.closed.push(n); delete n._hist; n._pinned=false;
    if(n===self.cur){
      var next=self.tabs[Math.min(i,self.tabs.length-1)];
      if(next){ self.cur=null; self.open(next.name); }
      else { self.cur=null; self.dirty=false; self.closeFind(); self.page.innerHTML=''; self.md=null; self.updateTitle(); self.renderSide(); }
    } else self.renderTabs();
    if(done) done();
  }
  /* 有未保存更改的标签先切过去再问（与 0.6.2 一致）；自动保存开着时直接保存 */
  if(n!==this.cur&&n._dirty){ this.open(n.name); }
  if(n===this.cur&&this.dirty){
    this.syncFromDoc();
    if(this.s.autosave==='off'){ var t=this.t.bind(this);
      this.dialog(t('未保存更改','Unsaved Changes'),t('当前文档有未保存更改。关闭前要保存吗？','The current document has unsaved changes. Save before closing?'),[
        {label:t('继续编辑','Keep Editing')},
        {label:t('不保存','Don’t Save'),run:function(){ self.dirty=false; n._dirty=false; n.md=n._saved!=null?n._saved:n.md; rm(); }},
        {label:t('保存并关闭','Save and Close'),primary:true,run:function(){ self.dirty=false; n._dirty=false; n._saved=n.md; rm(); }}]);
      return;
    }
    this.dirty=false; n._saved=n.md;
  }
  n._dirty=false;
  rm();
};
App.prototype.closeTabs=function(list){ var self=this; (function next(){ var n=list.shift(); if(n) self.closeTab(n,next); })(); };
App.prototype.stepTab=function(d){ if(this.tabs.length<2) return true; var i=this.tabs.indexOf(this.cur); this.switchTo(this.tabs[(i+d+this.tabs.length)%this.tabs.length].name); return true; };
App.prototype.reopenTab=function(){ while(this.closed.length){ var n=this.closed.pop(); if(this.notes.indexOf(n)>=0){ this.open(n.name,false,true); return true; } } return true; };
App.prototype.renderDoc=function(){
  var self=this; if(!this.cur){ this.page.innerHTML=''; this.md=null; return; }
  if(this.mode==='src'){
    this.page.innerHTML='<div class="src" contenteditable="plaintext-only" spellcheck="false"></div>';
    var src=this.page.firstChild; src.textContent=this.cur.md;
    src.addEventListener('input',function(){ self.markDirty(); });
  } else {
    this.page.innerHTML='<div class="md indent" contenteditable="true" spellcheck="false">'+render(this.cur.md,this.ctx())+'</div>';
    this.md=this.page.firstChild; this.decorate();
  }
};
App.prototype.decorate=function(){
  var self=this;
  /* 宽公式：最多缩到 75%，其余横向滚动（与 0.5.1 一致） */
  requestAnimationFrame(function(){ if(!self.md) return; self.md.querySelectorAll('.mathd').forEach(function(m){ var mm=m.firstChild; mm.style.fontSize=''; var r=m.clientWidth/mm.scrollWidth; if(r<1) mm.style.fontSize=(Math.max(.75,r)*100)+'%'; }); });
  this.md.querySelectorAll('img[data-src]').forEach(function(img){
    if(self.s.netImages){ img.src=img.dataset.src==='badge'?BADGE:img.dataset.src; img.style.height='20px'; }
    else { var ph=el('<span class="img-off" contenteditable="false" data-src="'+esc(img.dataset.src)+'" data-alt="'+esc(img.alt)+'">'+I.layout+esc(img.alt||'')+'</span>'); img.replaceWith(ph); }
  });
};
App.prototype.syncFromDoc=function(){ if(this.cur&&this.mode==='doc'&&this.md&&this.md.isConnected){ this.unmark(); this.cur.md=serialize(this.md); } };
App.prototype.setMode=function(m){
  if(this.settingsOpen) this.closeSettings();
  if(this.mode===m) return;
  this.syncFromDoc(); this.closeFind(); this.closePops();
  this.rememberPosition();
  this.mode=m; this.segSync();
  this.renderDoc(); this.restorePosition(); this.renderSide();
  if(this.o.animateMode&&this.page.animate&&motionBehavior()==='smooth'){
    this.page.animate([{opacity:.4,transform:'translateY('+(m==='doc'?6:-6)+'px)'},{opacity:1,transform:'none'}],{duration:220,easing:'cubic-bezier(.22,1,.36,1)'});
  }
};
App.prototype.markDirty=function(){
  if(this.mode==='src'&&this.cur){
    // Chromium 的多行输入既可能是纯文本，也可能逐行生成 <p>。innerText 会把段间距算成额外空行。
    var src=this.page.firstChild;
    this.cur.md=Array.from(src.childNodes,function(n,i){
      if(n.nodeName==='P'||n.nodeName==='DIV') return (i?'\n':'')+n.textContent;
      if(n.nodeName==='BR') return n.nextSibling?'\n':'';
      return n.textContent;
    }).join('');
  }
  var self=this; this.dirty=true; this.status=null; this.updateTitle(); this.renderSideOutline&&this.renderSide();
  clearTimeout(this.saveT);
  if(this.s.autosave==='pause') this.saveT=setTimeout(function(){ self.save(true); },this.s.pause*1000);
};
App.prototype.save=function(auto){
  if(!this.dirty||!this.cur) return; var n=this.cur; this.syncFromDoc();
  /* 文件被删除或移走：自动保存暂停，手动保存时问怎么办 */
  if(n._missing){ if(auto){ n._paused=true; this.updateTitle(); return; } this.missingDialog(); return; }
  if(n._conflict){ this.conflictDialog(); return; }
  this.commitSave();
};
App.prototype.commitSave=function(){
  var self=this; if(!this.cur) return; this.syncFromDoc(); this.dirty=false; this.cur._dirty=false; this.cur._saved=this.cur.md; this.cur._paused=false; this.status='saving'; this.updateTitle();
  setTimeout(function(){ self.status='saved'; self.updateTitle(); setTimeout(function(){ if(self.status==='saved'){ self.status=null; self.updateTitle(); } },2500); },320);
};
App.prototype.reloadFromDisk=function(){
  var n=this.cur; if(!n||n._disk==null) return; clearTimeout(this.saveT);
  n.md=n._disk; n._saved=n.md; n._disk=null; n._conflict=false; this.dirty=false; n._dirty=false; this.status=null;
  var st=this.page.scrollTop; this.renderDoc(); this.page.scrollTop=st; this.updateTitle(); this.renderSide();
};
/* 演示：另一个程序改了当前文件 */
App.prototype.simExternalEdit=function(){
  var self=this, t=this.t.bind(this), n=this.cur, en=this.lang==='en';
  if(!n||n._missing){ this.toast(t('先在侧边栏打开一篇笔记。','Open a note from the sidebar first.')); return; }
  this.syncFromDoc(); this.closePops();
  var base=n._disk!=null?n._disk:(n._saved!=null?n._saved:n.md);
  n._disk=base.replace(/\n*$/,'\n\n')+t('另一个程序在 '+new Date().toTimeString().slice(0,5)+' 加上了这一段。','Another program added this paragraph at '+new Date().toTimeString().slice(0,5)+'.')+'\n';
  if(!this.dirty&&this.s.external==='reload'){ this.reloadFromDisk(); return; }
  var file=n.name+'.md', dirty=this.dirty;
  var msg=dirty?(en?'"'+file+'" was changed by another program.\n\nYou have unsaved changes. Reloading will discard them.':'“'+file+'”已被其他程序修改。\n\n你还有未保存的更改，重新加载会丢失这些更改。')
    :(en?'"'+file+'" was changed by another program. Reload it?':'“'+file+'”已被其他程序修改。要重新加载吗？');
  this.dialog(t('文件已在别处修改','File Changed Elsewhere'),msg,[
    {label:t('保留当前内容','Keep Current Version'),run:function(){ n._conflict=true; }},
    {label:dirty?t('放弃更改并重新加载','Discard Changes and Reload'):t('重新加载','Reload'),primary:true,danger:dirty,run:function(){ self.reloadFromDisk(); }}]);
};
/* 保存时发现磁盘上的版本变了：继续编辑、重新加载，或覆盖（覆盖和重新加载都要再确认一次） */
App.prototype.conflictDialog=function(step){
  var self=this, t=this.t.bind(this), n=this.cur; step=step||0;
  var title=t('文件已被外部修改','File Changed on Disk');
  if(step===0) this.dialog(title,t('文件已被其他程序修改。','The file was changed by another program.'),[
    {label:t('继续编辑','Keep Editing')},
    {label:t('重新加载','Reload'),run:function(){ self.conflictDialog(2); }},
    {label:t('覆盖外部版本','Overwrite'),primary:true,danger:true,run:function(){ self.conflictDialog(1); }}],{sticky:true});
  else if(step===1) this.dialog(title,t('确认用当前草稿覆盖检测到的外部版本？','Overwrite the version on disk with your current draft?'),[
    {label:t('继续编辑','Keep Editing')},
    {label:t('确认覆盖','Confirm Overwrite'),primary:true,danger:true,run:function(){ n._conflict=false; n._disk=null; self.commitSave(); }}],{sticky:true});
  else this.dialog(title,t('重新加载将放弃当前草稿，确认继续？','Reloading discards your current draft. Continue?'),[
    {label:t('继续编辑','Keep Editing')},
    {label:t('放弃草稿并重新加载','Discard and Reload'),primary:true,danger:true,run:function(){ self.reloadFromDisk(); }}],{sticky:true});
};
/* 演示：另一个程序删除了当前文件 */
App.prototype.simExternalDelete=function(){
  var t=this.t.bind(this), n=this.cur;
  if(!n||n._missing){ this.toast(t('先在侧边栏打开一篇笔记。','Open a note from the sidebar first.')); return; }
  this.syncFromDoc(); n._missing=true; this.renderSide(); this.updateTitle();
  this.toast(t('演示：文件已从磁盘上删除，标签和草稿还在。','Demo: the file is gone from disk; the tab and draft remain.'));
};
App.prototype.missingDialog=function(){
  var self=this, t=this.t.bind(this), n=this.cur, en=this.lang==='en', file=n.name+'.md';
  this.dialog(t('文件已不存在','File No Longer Exists'),en?'"'+file+'" was deleted or moved, and your changes aren’t saved yet.\n\nYou can recreate the file where it was, or save it as another file.':'“'+file+'”已被删除或移动，更改还没有保存。\n\n可以在原位置重新创建这个文件，或者另存为其他文件。',[
    {label:t('另存为…','Save As…'),run:function(){ var nm=n.name+t(' 副本',' copy'); while(self.note(nm)) nm+=' 2'; n.name=nm; n._missing=false; self.commitSave(); self.renderSide(); self.toast(t('演示：另存为“','Demo: saved as “')+nm+'.md”'); }},
    {label:t('继续编辑','Keep Editing')},
    {label:t('在原位置重新创建','Recreate File'),primary:true,run:function(){ n._missing=false; self.commitSave(); self.renderSide(); }}]);
};
App.prototype.wireStats=function(){
  var self=this, t=this.t.bind(this), fn=this.tb.querySelector('.fn');
  var title=t('文档统计','Document Statistics');
  function selection(){
    var s=getSelection();
    return s&&self.page.contains(s.anchorNode)&&self.page.contains(s.focusNode)?s.toString():'';
  }
  function stats(selected){
    if(!self.cur) return;
    self.closePops();
    var text=selected||self.page.innerText;
    var cjk=(text.match(/[\p{Script=Han}\p{Script=Hiragana}\p{Script=Katakana}\p{Script=Hangul}]/gu)||[]).length;
    var words=(text.match(/[a-z]+(?:['-][a-z]+)*/gi)||[]).length;
    var minutes=cjk/300+words/200, rounded=Math.ceil(minutes);
    var reading=!minutes?t('0 分钟','0 min'):minutes<1?t('不足 1 分钟','< 1 min'):t('约 '+rounded+' 分钟','~'+rounded+' min');
    var rows=[
      [t('中文字数','CJK characters'),cjk],
      [t('英文单词','English words'),words],
      [t('预计阅读','Reading time'),reading]
    ];
    if(selected) rows.push([t('字符数','Characters'),Array.from(text).length]);
    else {
      var raw=self.mode==='doc'&&self.dirty?serialize(self.md):self.cur.md;
      var bytes=new TextEncoder().encode(raw).length, kb=bytes/1024;
      var size=bytes<1024?bytes+' B':kb<1024?kb.toFixed(kb<10?2:1)+' KB':(kb/1024).toFixed(2)+' MB';
      rows.push([t('标题数量','Headings'),(raw.match(/^#{1,6} /gm)||[]).length],
        [t('任务进度','Tasks'),(raw.match(/^\s*[-*+] \[x\]/gim)||[]).length+' / '+(raw.match(/^\s*[-*+] \[[ x]\]/gim)||[]).length],
        [t('文件大小','File size'),size]);
    }
    var heading=selected?t('选区统计','Selection Statistics'):title;
    var pop=el('<div class="pop stats" role="dialog" tabindex="-1" aria-label="'+heading+'"><h4>'+heading+'</h4><dl></dl></div>');
    pop.querySelector('dl').innerHTML=rows.map(function(row){return '<dt>'+esc(row[0])+'</dt><dd>'+esc(row[1])+'</dd>';}).join('');
    if(!selected) pop.querySelector('dd:last-child').title=bytes+' B';
    var anchor=fn.parentElement.getBoundingClientRect(), bounds=self.app.getBoundingClientRect();
    pop.style.setProperty('--stats-x',anchor.left-bounds.left+'px');
    pop.style.setProperty('--stats-y',Math.max(8,self.tb.getBoundingClientRect().bottom-bounds.top+6)+'px');
    self.app.appendChild(pop);
    fn.setAttribute('aria-expanded','true');
    pop.onblur=function(){fn.setAttribute('aria-expanded','false');pop.remove();};
    pop.onkeydown=function(e){
      if(e.key==='Escape'){e.preventDefault();e.stopPropagation();fn.focus({preventScroll:true});}
    };
    pop.focus({preventScroll:true});
  }
  fn.tabIndex=0; fn.setAttribute('role','button'); fn.title=title;
  fn.setAttribute('aria-haspopup','dialog'); fn.setAttribute('aria-expanded','false');
  fn.onmousedown=function(e){e.preventDefault();};
  fn.onclick=function(){if(self.app.querySelector('.pop.stats')) fn.focus({preventScroll:true}); else stats(selection());};
  fn.onkeydown=function(e){if(e.key==='Enter'||e.key===' '){e.preventDefault();fn.click();}};
  this.page.oncontextmenu=function(e){
    var formula=e.target.closest('[data-tex]'), selected=selection();
    if(!formula&&!self.cur) return;
    e.preventDefault();
    var items=[[title,'',function(){stats(selected);}]];
    if(formula) items.unshift([t('复制 LaTeX','Copy LaTeX'),'',async function(){
      try{await navigator.clipboard.writeText(formula.dataset.tex);self.toast(t('已复制 LaTeX','LaTeX copied'));}
      catch(err){self.dialog('LaTeX',formula.dataset.tex,[{label:t('关闭','Close'),primary:true}]);}
    }]);
    self.menu(e.clientX,e.clientY,items);
  };
};
App.prototype.toast=function(text,ms){
  var old=this.app.querySelector('.toast'); if(old) old.remove();
  var tt=el('<div class="toast" role="status">'+esc(text)+'</div>'); this.app.appendChild(tt); setTimeout(function(){ tt.remove(); },ms||2600);
  return tt;
};
App.prototype.dialog=function(title,text,buttons,opts){
  var self=this; this.closePops();
  var sc=el('<div class="scrim"><div class="dlg" role="dialog"><h4>'+esc(title)+'</h4><p>'+esc(text)+'</p><div class="acts"></div></div></div>');
  var acts=sc.querySelector('.acts');
  buttons.forEach(function(b,i){ var bt=el('<button class="'+(b.primary?'pbtn':'sbtn')+(b.danger?' pbtn danger':'')+'">'+esc(b.label)+'</button>'); bt.onclick=function(){ sc.remove(); self.app.focus({preventScroll:true}); if(b.run) b.run(); }; acts.appendChild(bt); });
  sc.addEventListener('mousedown',function(e){ if(e.target===sc&&!(opts&&opts.sticky)){ sc.remove(); } });
  this.app.appendChild(sc); var pb=acts.querySelector('.pbtn'); if(pb&&!this.initializing) pb.focus({preventScroll:true});
  this.dlgEl=sc;
};
App.prototype.closePops=function(){ this.app.querySelectorAll('.pop').forEach(function(p){ p.remove(); }); this.comp=null; };

/* 演示：退出再启动。开着「启动时打开上次的文件」会恢复标签（含固定）和上次看的那篇 */
App.prototype.restart=function(){
  var self=this, t=this.t.bind(this);
  this.closePops(); this.closeFind(); if(this.settingsOpen) this.closeSettings(); this.syncFromDoc();
  function go(){
    var tabs=self.tabs.slice(), active=self.cur, last=self.mode;
    motionBehavior()==='smooth'&&self.app.animate&&self.app.animate([{opacity:1},{opacity:.25},{opacity:1}],{duration:500,easing:'cubic-bezier(.165,.84,.44,1)'});
    tabs.forEach(function(n){ n._dirty=false; delete n._hist; }); self.closed=[]; self.dirty=false; self.status=null;
    if(!self.s.reopen||!active){ tabs.forEach(function(n){ n._pinned=false; }); self.tabs=[]; self.cur=null; self.md=null; self.page.innerHTML=''; self.updateTitle(); self.renderSide();
      self.toast(t('演示：已重新启动，没有打开上次的文件。','Demo: restarted without reopening the last file.')); return; }
    self.cur=null; self.mode=self.s.view==='src'?'src':self.s.view==='doc'?'doc':last; self.segSync();
    self.tabs=tabs; self.open(active.name,true);
    self.toast(t('演示：已重新启动，恢复了上次的 ','Demo: restarted and restored ')+tabs.length+t(' 个标签。',tabs.length>1?' tabs.':' tab.'));
  }
  if(this.dirty&&this.s.autosave==='off'){
    this.dialog(t('未保存更改','Unsaved Changes'),t('当前文档有未保存更改。','This document has unsaved changes.'),[{label:t('继续编辑','Keep Editing')},{label:t('不保存并退出','Don’t Save'),run:function(){ if(self.cur) self.cur.md=self.cur._saved!=null?self.cur._saved:self.cur.md; go(); }},{label:t('保存并退出','Save and Quit'),primary:true,run:function(){ if(self.cur) self.cur._saved=self.cur.md; go(); }}]);
    return;
  }
  if(this.cur) this.cur._saved=this.cur.md; go();
};

/* ---------- 顶部栏 ---------- */
App.prototype.wireToolbar=function(){
  var self=this, tb=this.tb;
  tb.querySelector('.open').onclick=function(){ self.toast(self.t('演示里不能打开本地文件。也可以把文件或文件夹拖进窗口。','Local files can’t be opened in this demo. You can also drop a file or folder here.')); };
  tb.querySelectorAll('.aseg button').forEach(function(b){ b.onclick=function(){ self.setMode(b.dataset.m); }; });
  tb.querySelector('.save').onclick=function(){ self.save(); };
  tb.querySelector('.b-find').onclick=function(){ self.find ? self.closeFind() : self.openFind(false); };
  tb.querySelector('.b-side').onclick=function(){ self.act('toggleSidebar'); };
  tb.querySelector('.b-gear').onclick=function(){ self.settingsOpen ? self.closeSettings() : self.openSettings(); };
  tb.addEventListener('click',function(e){ if(e.target.closest('.refs')) self.showBacklinks(); });
};
App.prototype.toggleSide=function(force,automatic){
  if(!automatic&&this.sideObserver) this.sideObserver.disconnect();
  var open=force!=null?force:this.side.classList.contains('closed');
  this.side.inert=!open;
  this.side.classList.toggle('closed',!open);
  var button=this.tb.querySelector('.b-side');
  button.classList.toggle('on',open); button.setAttribute('aria-expanded',open);
};
App.prototype.dismissFloatingSide=function(){
  if(!this.side.inert&&getComputedStyle(this.side).position==='absolute') this.toggleSide(false);
};

/* ---------- 键盘 ---------- */
App.prototype.act=function(id){
  switch(id){
    case 'toggleMode': this.setMode(this.mode==='doc'?'src':'doc'); return true;
    case 'find': this.openFind(false); return true;
    case 'replace': this.openFind(true); return true;
    case 'toggleSidebar': if(this.settingsOpen) this.closeSettings(); this.toggleSide(); return true;
    case 'settings': this.settingsOpen?this.closeSettings():this.openSettings(); return true;
    case 'save': this.save(); return true;
    case 'backlinks': this.showBacklinks(); return true;
    case 'export': this.exportMenu(); return true;
    case 'open': this.tb.querySelector('.open').click(); return true;
    case 'revealFile': return this.reveal(this.cur);
    case 'bold': return this.fmt('bold');
    case 'italic': return this.fmt('italic');
    case 'strike': return this.fmt('strikeThrough');
    case 'inlineCode': return this.wrapCode();
    case 'heading1': case 'heading2': case 'heading3': return this.block('h'+id.slice(-1));
    case 'paragraph': return this.block('p');
    case 'quote': return this.block('blockquote');
    case 'orderedList': return this.fmt('insertOrderedList');
    case 'bulletList': return this.fmt('insertUnorderedList');
    case 'codeBlock': return this.codeBlock();
    case 'math': return this.insertMath();
    case 'rename': return this.renameCurrent();
    case 'delete': return this.deleteFocused();
    case 'nextTab': return this.stepTab(1);
    case 'previousTab': return this.stepTab(-1);
    case 'closeTab': if(this.cur&&!this.cur._pinned) this.closeTab(this.cur); return true;
    case 'reopenTab': return this.reopenTab();
    case 'back': return this.goHist(-1);
    case 'forward': return this.goHist(1);
  }
  return false;
};
App.prototype.wireKeys=function(){
  var self=this;
  this.app.addEventListener('keydown',function(e){
    if(e.key==='Control'||e.key==='Meta') self.app.classList.add('ctrl');
    if(self.recording) return;
    var exportCancel=self.app.querySelector('.exp-scrim .exp-cancel');
    if(exportCancel){
      if(e.key==='Escape'){ e.preventDefault(); exportCancel.click(); }
      return;
    }
    if(e.key==='F3'&&!e.altKey&&!e.ctrlKey&&!e.metaKey&&self.cur&&!self.settingsOpen){
      e.preventDefault();
      if(!self.find){
        self.openFind(false);
        if(!self.lastQuery) return;
        self.find.querySelector('.q').value=self.lastQuery;
        self.search(self.lastQuery); self.hi=self.lastHit;
      }
      self.step(e.shiftKey?-1:1); return;
    }
    if(self.comp && self.compKey(e)) return;
    if(e.key==='Escape'){
      if(self.app.querySelector('.scrim')){ self.app.querySelector('.scrim').remove(); e.preventDefault(); return; }
      if(self.app.querySelector('.pop')){ self.closePops(); e.preventDefault(); return; }
      if(self.find){ self.closeFind(); e.preventDefault(); return; }
      if(self.settingsOpen){ self.closeSettings(); e.preventDefault(); return; }
      if(!self.side.classList.contains('closed')&&getComputedStyle(self.side).position==='absolute'){ self.toggleSide(false); e.preventDefault(); return; }
      return;
    }
    var c=comboOf(e); if(!c) return;
    var inField=e.target.closest('input,select,textarea');
    for(var id in self.keys){ if(self.keys[id]&&self.keys[id]===c){
      if(inField && !/^(Ctrl|F\d)/.test(c)) return;
      if((id==='rename'||id==='delete') && !e.target.closest('.side')) return;
      if(self.act(id)){ e.preventDefault(); e.stopPropagation(); }
      return; } }
  });
  this.app.addEventListener('keyup',function(e){ if(!e.ctrlKey&&!e.metaKey) self.app.classList.remove('ctrl'); });
  this.app.addEventListener('blur',function(){ self.app.classList.remove('ctrl'); },true);
};
App.prototype.fmt=function(cmd){ if(this.mode!=='doc'||!this.md.contains(document.activeElement)&&document.activeElement!==this.md) return false; document.execCommand(cmd); this.markDirty(); return true; };
App.prototype.wrapCode=function(){
  if(this.mode!=='doc') return false; var sel=getSelection(); if(!sel.rangeCount||!this.md.contains(sel.anchorNode)) return false;
  var r=sel.getRangeAt(0); var anc=r.commonAncestorContainer; var inCode=(anc.nodeType===1?anc:anc.parentNode).closest('code');
  if(inCode&&this.md.contains(inCode)){ inCode.replaceWith(document.createTextNode(inCode.textContent)); }
  else { var c=document.createElement('code'); c.textContent=r.toString()||'code'; r.deleteContents(); r.insertNode(c); sel.removeAllRanges(); var nr=document.createRange(); nr.selectNodeContents(c); sel.addRange(nr); }
  this.markDirty(); return true;
};
/* 代码块：把当前段落变成代码块，光标留在里面 */
App.prototype.codeBlock=function(){
  if(this.mode!=='doc'||!this.md) return false; var sel=getSelection(); if(!sel.rangeCount||!this.md.contains(sel.anchorNode)) return false;
  var b=this.blockOf(sel.anchorNode); if(!b||b.parentNode!==this.md||b.tagName==='PRE') return true;
  var pre=el('<pre data-lang=""><code></code></pre>'); pre.firstChild.textContent=b.textContent; b.replaceWith(pre);
  var r=document.createRange(); r.selectNodeContents(pre.firstChild); r.collapse(false); sel.removeAllRanges(); sel.addRange(r); this.markDirty(); return true;
};
App.prototype.block=function(tag){ if(this.mode!=='doc') return false; document.execCommand('formatBlock',false,tag); this.markDirty(); return true; };

/* ---------- 文档区：编辑、双链、补全、callout、复选框 ---------- */
App.prototype.wirePage=function(){
  var self=this, page=this.page;
  this.body.addEventListener('pointerdown',function(e){
    if(!self.settingsOpen&&!e.target.closest('.side,.scrim,.pop')) self.dismissFloatingSide();
  });
  function check(cb){
    cb.setAttribute('aria-checked',cb.classList.toggle('on'));
    if(cb.animate&&motionBehavior()==='smooth') cb.animate([{scale:'.82'},{scale:'1.18'},{scale:'1'}],{duration:260});
    self.markDirty();
  }
  page.addEventListener('keydown',function(e){
    if(e.target.matches('.cb')&&(e.key===' '||e.key==='Enter')){
      e.preventDefault(); e.stopImmediatePropagation(); check(e.target);
    }
  });
  try{ document.execCommand('defaultParagraphSeparator',false,'p'); }catch(e){}
  page.addEventListener('input',function(e){
    if(self.mode!=='doc') return;
    var an=getSelection().anchorNode, ap=an&&(an.nodeType===1?an:an.parentNode), pre=ap&&ap.closest&&ap.closest('pre[data-src]'); if(pre) pre.dataset.src=pre.textContent;
    self.markDirty();
    var p=self.blockOf(getSelection().anchorNode); if(p&&p.tagName==='P'&&p.closest('.md')===self.md&&!p.closest('.callout,blockquote,li')){ p.classList.add('b'); p.classList.toggle('cjk',cjkStart(p.textContent)); }
    self.checkCompletion();
  });
  page.addEventListener('keydown',function(e){
    if(self.mode!=='doc'||!self.md||e.defaultPrevented||self.comp) return; var sel=getSelection(); if(!sel.rangeCount) return;
    var n=sel.anchorNode, at=n&&(n.nodeType===1?n:n.parentNode); if(!at||!self.md.contains(at)) return;
    if(e.key==='Tab'&&!e.ctrlKey&&!e.altKey){
      var li=at.closest('li'), cell=at.closest('td,th');
      if(li&&!li.closest('.task')){ e.preventDefault(); document.execCommand(e.shiftKey?'outdent':'indent'); self.markDirty(); return; }
      if(cell){ e.preventDefault(); var cells=[].slice.call(cell.closest('table').querySelectorAll('td,th')), next=cells[cells.indexOf(cell)+(e.shiftKey?-1:1)];
        if(next){ var r=document.createRange(); r.selectNodeContents(next); sel.removeAllRanges(); sel.addRange(r); } return; }
    }
    if(e.key==='Enter'&&(e.ctrlKey||e.metaKey)&&at.closest('pre')){ e.preventDefault(); e.stopPropagation(); var pre=at.closest('pre'), p=el('<p class="b"><br></p>'); pre.after(p); var r2=document.createRange(); r2.setStart(p,0); r2.collapse(true); sel.removeAllRanges(); sel.addRange(r2); self.markDirty(); return; }
    if(e.key==='Enter'&&!e.shiftKey&&at.closest('table.fm')){ e.preventDefault(); var row=at.closest('tr'), nx=row.nextElementSibling, dest=nx?nx.lastElementChild:row.closest('table').nextElementSibling;
      if(dest){ var r3=document.createRange(); r3.selectNodeContents(dest); r3.collapse(!!nx?false:true); sel.removeAllRanges(); sel.addRange(r3); } }
  });
  page.addEventListener('click',function(e){
    if(self.mode!=='doc'||!self.md||e.ctrlKey||e.metaKey||e.shiftKey||e.altKey) return;
    var cb=e.target.closest('.cb'); if(cb){ check(cb); return; }
    if(self.mathMoved){ self.mathMoved=false; return; }
    var rh=e.target.closest('.rawh'); if(rh&&self.md.contains(rh)){ self.editRaw(rh); return; }
    var m=e.target.closest('.mathd')||e.target.closest('math'); if(!m||!self.md.contains(m)) return;
    self.editMath(m,false);
  });
  page.addEventListener('mousedown',function(e){
    var wl=e.target.closest('.wl,a');
    if(wl&&(e.ctrlKey||e.metaKey)){ e.preventDefault(); self.follow(wl); return; }
    if(e.target.closest('.cb')){ e.preventDefault(); return; }
    var ct=e.target.closest('.callout > .ct');
    self.md&&self.md.querySelectorAll('.callout.rev').forEach(function(c){ if(!ct||c!==ct.parentNode) c.classList.remove('rev'); });
    if(ct){ ct.parentNode.classList.add('rev'); }
    if(self.comp&&!e.target.closest('.pop')) self.closePops();
  });
  var lastY=0;
  page.addEventListener('scroll',function(){
    var y=page.scrollTop;
    if(self.s.autoHide){ if(y>lastY+4&&y>40) self.tb.classList.add('hidden'); else if(y<lastY-4) self.tb.classList.remove('hidden'); }
    lastY=y; if(self.sideTab==='outline') self.markOutline();
  },{passive:true});
  this.app.addEventListener('mousemove',function(e){ if(self.s.autoHide&&self.tb.classList.contains('hidden')){ var r=self.app.getBoundingClientRect(); if(e.clientY-r.top<10) self.tb.classList.remove('hidden'); } });
  // 宽公式：拖动或 Shift+滚轮横向浏览
  page.addEventListener('pointerdown',function(e){ var m=e.target.closest('.mathd'); self.mathMoved=false; if(!m) return; var x=e.clientX, s=m.scrollLeft; m.setPointerCapture(e.pointerId);
    function mv(ev){ if(Math.abs(ev.clientX-x)>4) self.mathMoved=true; m.scrollLeft=s-(ev.clientX-x); } function up(){ m.removeEventListener('pointermove',mv); m.removeEventListener('pointerup',up); }
    m.addEventListener('pointermove',mv); m.addEventListener('pointerup',up); });
  page.addEventListener('wheel',function(e){ var m=e.target.closest('.mathd'); if(m&&e.shiftKey){ m.scrollLeft+=e.deltaY||e.deltaX; e.preventDefault(); } },{passive:false});
};
App.prototype.blockOf=function(n){ while(n&&n!==this.md&&!(n.nodeType===1&&/^(P|H\d|LI|DIV|PRE|BLOCKQUOTE|TD|TH)$/.test(n.tagName))) n=n.parentNode; return n===this.md?null:n; };
App.prototype.follow=function(wl){
  var self=this, t=this.t.bind(this);
  if(wl.tagName==='A'){
    var href=(wl.dataset.href||'').trim(), p=/^([a-z][a-z0-9+.-]*):/i.exec(href);
    if(p){
      var pr=p[1].toLowerCase()+':';
      if(['javascript:','data:','vbscript:','file:'].indexOf(pr)>=0){ this.fail(t('已阻止不安全链接。','Blocked an unsafe link.')); return; }
      if(pr==='http:'||pr==='https:'){ this.dialog(t('安全提示','Security Notice'),t('您即将访问外部链接，确认离开此应用程序吗？\n\n','You’re about to open an external link outside this app. Continue?\n\n')+href,[{label:t('取消','Cancel')},{label:t('继续访问','Open Link'),primary:true,run:function(){ self.openUrl(href); }}]); return; }
      this.fail(t('只能打开 Markdown 链接或安全外部链接。','Only Markdown links or safe external links can be opened.')); return;
    }
    if(href[0]==='#'){ this.scrollToHeading(decodeURIComponent(href.slice(1)),true); return; }
    var file=decodeURIComponent(href.split('#')[0]), hd=href.indexOf('#')>=0?decodeURIComponent(href.split('#')[1]):'';
    var target=/\.(md|markdown)$/i.test(file)?this.note(file.replace(/\.(md|markdown)$/i,'').split('/').pop()):null;
    if(target){ this.switchTo(target.name,function(){ if(hd) self.scrollToHeading(hd,true); }); return; }
    this.fail(t('只能打开 Markdown 链接或安全外部链接。','Only Markdown links or safe external links can be opened.')); return;
  }
  var tg=wl.dataset.t||wl.textContent, note=tg.split('#')[0].trim(), head=tg.split('#')[1];
  if(!note){ this.scrollToHeading(head); return; }
  if(this.note(note)){ this.switchTo(note,function(){ if(head) self.scrollToHeading(head); }); return; }
  this.dialog(t('新建笔记','New Note'),this.lang==='en'?'“'+note+'” doesn’t exist yet. Create it in “docs”?':'“'+note+'”还不存在。要在“docs”里新建这篇笔记吗？',[
    {label:t('取消','Cancel')},
    {label:t('新建','New'),primary:true,run:function(){ self.notes.push({name:note,md:'# '+note+'\n\n'}); self.switchTo(note); }}]);
};
/* 系统打开链接；没有默认浏览器时提供复制 */
App.prototype.openUrl=function(href){
  var t=this.t.bind(this);
  if(this.s.noBrowser){ this.dialog(t('无法打开链接','Can’t Open Link'),t('系统没能打开这个链接，可能没有设置默认浏览器。可以复制链接后在浏览器中打开：','The system couldn’t open this link. A default browser may not be set. Copy the link and open it in a browser:')+'\n'+href,[{label:t('取消','Cancel')},{label:t('复制链接','Copy Link'),primary:true,run:function(){ try{ navigator.clipboard.writeText(href); }catch(e){} }}]); return; }
  window.open(href,'_blank','noopener');
};
App.prototype.scrollToHeading=function(h,slug){
  if(!this.md||!h) return; var hs=this.md.querySelectorAll('h1,h2,h3,h4'), key=h.trim().toLowerCase();
  for(var i=0;i<hs.length;i++){ var tx=hs[i].textContent.trim().toLowerCase(); if(tx===key||(slug&&tx.replace(/\s+/g,'-')===key)){ this.page.scrollTo({top:hs[i].offsetTop-16,behavior:motionBehavior()}); return; } }
};
App.prototype.switchTo=function(name,after,newTab){
  var self=this, t=this.t.bind(this);
  function go(){ self.open(name,false,newTab); if(after) after(); }
  if(this.cur&&this.cur.name===name){ if(after) after(); return; }
  if(this.dirty){
    this.syncFromDoc();
    if(this.s.autosave!=='off'){ this.dirty=false; go(); return; }
    /* 有未保存更改的标签不会被替换：文档开在新标签，草稿留在原标签 */
    newTab=true; go(); return;
  }
  go();
};
/* 公式：点公式打开 LaTeX 编辑框，下面实时预览；Ctrl+Shift+M 插入 */
function texError(s,en){
  var d=0; for(var i=0;i<s.length;i++){ var c=s[i]; if(c==='\\'){ i++; continue; } if(c==='{') d++; else if(c==='}'){ d--; if(d<0) break; } }
  if(d!==0) return en?'Unbalanced braces in formula':'公式的花括号不配对';
  if((s.match(/\\begin\{/g)||[]).length!==(s.match(/\\end\{/g)||[]).length) return en?'Unmatched \\begin and \\end in formula':'公式的 \\begin 与 \\end 不配对';
  if(/\\(newcommand|renewcommand|def|let)(?![a-zA-Z])/.test(s)) return en?'Custom commands aren’t supported':'公式里不支持自定义命令';
  return '';
}
App.prototype.insertMath=function(){
  if(this.mode!=='doc'||!this.md) return false; var sel=getSelection(); if(!sel.rangeCount||!this.md.contains(sel.anchorNode)) return false;
  var b=this.blockOf(sel.anchorNode), node;
  /* 空的一行插入块级公式，其他位置插入行内公式 */
  if(b&&b.tagName==='P'&&b.parentNode===this.md&&!b.textContent.trim()){ node=el('<div class="mathd" contenteditable="false" data-tex=""><math display="block"></math></div>'); b.replaceWith(node); }
  else { node=document.createElementNS('http://www.w3.org/1998/Math/MathML','math'); node.setAttribute('data-tex',''); var r=sel.getRangeAt(0); r.collapse(false); r.insertNode(node); }
  this.editMath(node,true); return true;
};
App.prototype.editMath=function(node,inserted){
  var self=this, t=this.t.bind(this), display=node.classList.contains('mathd'), en=this.lang==='en';
  this.closePops();
  var pop=el('<div class="pop mathed" role="dialog" aria-label="'+t('公式','Math')+'"><textarea rows="1" spellcheck="false" aria-label="'+t('公式','Math')+'"></textarea><div class="pv"></div></div>');
  var ta=pop.querySelector('textarea'), pv=pop.querySelector('.pv'), orig=node.getAttribute('data-tex')||'';
  ta.value=orig; ta.placeholder=display?t('输入 LaTeX 公式，Ctrl+Enter 完成','LaTeX formula; Ctrl+Enter to finish'):t('输入 LaTeX 公式，Enter 完成','LaTeX formula; Enter to finish');
  function place(){ var r=node.getBoundingClientRect(), ar=self.app.getBoundingClientRect(), w=Math.min(Math.max(360,r.width+24),ar.width-16);
    pop.style.width=w+'px'; pop.style.left=Math.max(8,Math.min(r.left-ar.left,ar.width-w-8))+'px';
    var top=r.bottom-ar.top+6; if(top+pop.offsetHeight>ar.height-8&&r.top-ar.top-pop.offsetHeight-6>=8) top=r.top-ar.top-pop.offsetHeight-6; pop.style.top=top+'px'; }
  function refresh(){ var v=ta.value, e=texError(v,en);
    pv.className='pv'+(!v.trim()?' ph':e?' err':'');
    if(!v.trim()) pv.textContent=t('输入 LaTeX 公式','Type a LaTeX formula'); else if(e) pv.textContent=e; else pv.innerHTML='<math'+(display?' display="block"':'')+'>'+tex2mml(v)+'</math>';
    ta.style.height='auto'; ta.style.height=Math.min(6*20+10,ta.scrollHeight)+'px'; place(); }
  var done=false;
  function commit(apply){ if(done) return; done=true; pop.remove(); var tex=ta.value;
    if(!tex.trim()&&(apply||inserted)){ if(display) node.replaceWith(el('<p class="b"><br></p>')); else node.remove(); self.markDirty(); }
    else if(apply&&tex!==orig){ node.setAttribute('data-tex',tex); (display?node.firstChild:node).innerHTML=tex2mml(tex); self.markDirty();
      if(display) requestAnimationFrame(function(){ var mm=node.firstChild; mm.style.fontSize=''; var r=node.clientWidth/mm.scrollWidth; if(r<1) mm.style.fontSize=(Math.max(.75,r)*100)+'%'; }); }
    if(self.md&&self.md.isConnected) self.md.focus({preventScroll:true}); }
  ta.addEventListener('input',refresh);
  ta.addEventListener('keydown',function(e){ e.stopPropagation(); if(e.key==='Escape'){ e.preventDefault(); commit(false); return; }
    if(e.key==='Enter'&&(e.ctrlKey||e.metaKey||(!display&&!e.shiftKey))){ e.preventDefault(); commit(true); } });
  ta.addEventListener('blur',function(){ setTimeout(function(){ if(!pop.contains(document.activeElement)) commit(true); },0); });
  this.app.appendChild(pop); refresh(); ta.focus({preventScroll:true}); ta.setSelectionRange(ta.value.length,ta.value.length);
};
/* 原样保留的 HTML：平时显示预览，点进去改源码，离开后再预览 */
App.prototype.editRaw=function(box){
  var self=this; if(box.querySelector('pre.rs')) return;
  var pre=el('<pre class="rs" contenteditable="plaintext-only" spellcheck="false"></pre>'); pre.textContent=box.dataset.src;
  box.innerHTML=''; box.appendChild(pre); box.setAttribute('contenteditable','false'); pre.focus();
  pre.addEventListener('blur',function(){ var src=pre.textContent; if(src!==box.dataset.src){ box.dataset.src=src; self.markDirty(); } var pv=safeHtml(src); box.innerHTML='<div class="rv'+(pv.empty?' muted':'')+'">'+pv.html+'</div>'; });
  pre.addEventListener('keydown',function(e){ if(e.key==='Escape'){ e.preventDefault(); e.stopPropagation(); pre.blur(); } });
};
/* 链接补全：输入 [[ 弹出笔记与标题 */
App.prototype.checkCompletion=function(){
  var sel=getSelection(); if(!sel.rangeCount||!sel.isCollapsed){ this.closePops(); return; }
  var n=sel.anchorNode; if(n.nodeType!==3){ this.closePops(); return; }
  var before=n.nodeValue.slice(0,sel.anchorOffset), m=/\[\[([^\[\]|]*)$/.exec(before);
  if(!m){ if(this.comp) this.closePops(); return; }
  var q=m[1], self=this, items=[];
  var note=q.split('#')[0], hq=q.indexOf('#')>=0?q.split('#')[1]:null;
  if(hq===null){ this.notes.forEach(function(x){ if(!self.cur||x.name!==self.cur.name) if(!q||x.name.toLowerCase().indexOf(q.toLowerCase())>=0) items.push({label:x.name,insert:x.name}); }); }
  else { var nn=note?this.note(note):this.cur; if(nn){ (nn.md.match(/^#{1,6} .*$/gm)||[]).forEach(function(h){ var ht=h.replace(/^#+ /,''); if(!hq||ht.toLowerCase().indexOf(hq.toLowerCase())>=0) items.push({label:(note?nn.name:'')+'#'+ht,insert:(note?nn.name:'')+'#'+ht,head:'H'+h.match(/^#+/)[0].length}); }); } }
  this.closePops();
  if(!items.length) return;
  var r=document.createRange(); r.setStart(n,sel.anchorOffset-m[0].length); r.setEnd(n,sel.anchorOffset);
  var rect=r.getBoundingClientRect(), ar=this.app.getBoundingClientRect();
  var pop=el('<div class="pop comp" role="listbox" aria-label="'+this.t('链接补全','Link suggestions')+'" style="min-width:300px"></div>');
  items.slice(0,8).forEach(function(it,i){ var d=el('<div class="it'+(i?'':' sel')+'">'+esc(it.label)+(it.head?'<small>'+it.head+'</small>':'')+'</div>'); d.onmousedown=function(e){ e.preventDefault(); self.compPick(i); }; pop.appendChild(d); });
  pop.style.left=Math.max(8,Math.min(rect.left-ar.left,ar.width-320))+'px'; pop.style.top=(rect.bottom-ar.top+6)+'px';
  this.app.appendChild(pop);
  this.comp={pop:pop,items:items.slice(0,8),idx:0,node:n,start:sel.anchorOffset-m[0].length,end:sel.anchorOffset};
};
App.prototype.compKey=function(e){
  var c=this.comp, n=c.items.length;
  if(e.key==='ArrowDown'||e.key==='ArrowUp'){ c.idx=(c.idx+(e.key==='ArrowDown'?1:n-1))%n; c.pop.querySelectorAll('.it').forEach(function(x,i){ x.classList.toggle('sel',i===c.idx); }); e.preventDefault(); return true; }
  if(e.key==='Enter'||e.key==='Tab'){ e.preventDefault(); this.compPick(c.idx); return true; }
  if(e.key==='Escape'){ this.closePops(); e.preventDefault(); return true; }
  return false;
};
App.prototype.compPick=function(i){
  var c=this.comp, it=c.items[i]; if(!c) return;
  var node=c.node, before=node.nodeValue.slice(0,c.start), after=node.nodeValue.slice(c.end);
  var span=document.createElement('span'); span.className='wl'; span.dataset.t=it.insert; span.textContent=it.insert;
  var tail=document.createTextNode('\u00a0'+after.replace(/^\]\]/,''));
  node.nodeValue=before; node.parentNode.insertBefore(span,node.nextSibling); span.parentNode.insertBefore(tail,span.nextSibling);
  var sel=getSelection(), r=document.createRange(); r.setStart(tail,1); r.collapse(true); sel.removeAllRanges(); sel.addRange(r);
  this.closePops(); this.markDirty();
};
/* 反向链接 */
App.prototype.showBacklinks=function(){
  var self=this; this.closePops(); if(!this.cur) return;
  var list=this.refsTo(this.cur.name), ar=this.app.getBoundingClientRect(), refEl=this.tb.querySelector('.refs');
  var pop=el('<div class="pop bl" role="dialog" aria-label="'+this.t('反向链接','Backlinks')+'" style="width:330px;padding:6px"></div>');
  if(!list.length) pop.innerHTML='<div class="hd">'+this.t('没有其他笔记链接到这里。','No other notes link here.')+'</div>';
  list.forEach(function(x){
    var line=esc(x.line.replace(/^#+ /,'')).replace(/\[\[[^\]]*\]\]/g,function(s){ return '<span style="color:var(--a-accent)">'+s+'</span>'; });
    var d=el('<div class="it" role="button" tabindex="0" style="display:block;height:auto;padding:8px 10px;white-space:normal"><div style="font-size:13.5px">'+esc(x.note.name)+'</div><div style="font-size:12px;color:var(--a-muted);margin-top:2px;line-height:1.5">'+line+'</div></div>');
    d.onclick=function(e){ self.closePops(); self.switchTo(x.note.name,null,e.ctrlKey||e.metaKey); };
    d.onkeydown=function(e){ if(e.key==='Enter'||e.key===' '){ e.preventDefault(); d.click(); } };
    pop.appendChild(d); });
  var r=(refEl||this.tb.querySelector('.ttl')).getBoundingClientRect();
  pop.style.left=Math.max(8,r.left-ar.left-60)+'px'; pop.style.top=(r.bottom-ar.top+8)+'px';
  this.app.appendChild(pop);
};

/* ---------- 侧边栏：文件树与大纲 ---------- */
App.prototype.renderSide=function(){
  var self=this, t=this.t.bind(this), s=this.side;
  s.innerHTML='<div class="sh"><button class="stab'+(this.sideTab==='files'?' on':'')+'" data-t="files">'+t('文件','Files')+'</button><button class="stab'+(this.sideTab==='outline'?' on':'')+'" data-t="outline">'+t('大纲','Outline')+'</button><button class="tbtn x" title="'+t('关闭侧边栏','Close Sidebar')+'">'+I.x+'</button></div>';
  s.querySelectorAll('.stab').forEach(function(b){ b.onclick=function(){ self.syncFromDoc(); self.sideTab=b.dataset.t; self.renderSide(); }; });
  s.querySelector('.x').onclick=function(){ self.toggleSide(false); };
  if(this.sideTab==='files'){
    var allFolded=this.roots.length&&this.roots.every(function(r){ return r.collapsed; });
    s.insertAdjacentHTML('beforeend','<div class="fh"><span>'+t('文件夹','Folders')+'</span><button class="tbtn" data-a="folder" title="'+t('添加文件夹','Add Folder')+'">'+I.folderOpen+'</button><button class="tbtn" data-a="collapse" title="'+(allFolded?t('全部展开','Expand All'):t('全部折叠','Collapse All'))+'">'+I.collapse+'</button></div><div class="tree" role="tree"></div>');
    var tree=s.querySelector('.tree'), byName=function(a,b){ return a.name.localeCompare(b.name,'zh'); };
    this.roots.forEach(function(r,ri){
      var main=!!r.main, rr=el('<div class="row folder root'+(r.collapsed?' collapsed':'')+(r.temp?' temp':'')+'" tabindex="-1" role="treeitem"'+(r.temp?' title="'+esc(t('临时显示：右键可保留在侧边栏。','Shown for the open file. Right-click to keep it in the sidebar.'))+'"':'')+'>'+I.chevD.replace('class="i"','class="i chev"')+I.folder+'<span>'+esc(r.name)+'</span></div>');
      rr.onclick=function(){ r.collapsed=!r.collapsed; self.renderSide(); };
      var add=el('<button class="tbtn new-note" title="'+t('新建笔记','New Note')+'">'+I.plus+'</button>');
      add.onclick=function(e){ e.stopPropagation(); self.newNote(main?undefined:r.name); };
      rr.appendChild(add);
      rr.oncontextmenu=function(e){ e.preventDefault(); self.rootMenu(e,r); };
      self.dropTarget(rr,null,main?undefined:r.name); tree.appendChild(rr);
      if(r.collapsed) return;
      var inRoot=self.notes.filter(function(n){ return !n._missing&&(main?!n.root:n.root===r.name); });
      if(main) self.folders.forEach(function(f){
        var row=el('<div class="row folder'+(f.collapsed?' collapsed':'')+'" data-folder="'+esc(f.name)+'" tabindex="-1" style="padding-left:26px">'+I.chevD.replace('class="i"','class="i chev"')+I.folder+'<span>'+esc(f.name)+'</span></div>');
        row.onclick=function(){ f.collapsed=!f.collapsed; self.renderSide(); };
        self.dropTarget(row,f.name); tree.appendChild(row);
        if(!f.collapsed) inRoot.filter(function(n){return n.folder===f.name;}).sort(byName).forEach(function(n){ tree.appendChild(self.fileRow(n,2)); });
      });
      inRoot.filter(function(n){return !n.folder;}).sort(byName).forEach(function(n){ tree.appendChild(self.fileRow(n,1)); });
    });
    s.querySelector('[data-a=folder]').onclick=function(){ self.addFolder(); };
    s.querySelector('[data-a=collapse]').onclick=function(){ self.folders.forEach(function(f){ f.collapsed=!allFolded; }); self.roots.forEach(function(r){ r.collapsed=!allFolded; }); self.renderSide(); };
  } else {
    s.insertAdjacentHTML('beforeend','<div class="tree outline"></div>');
    var o=s.querySelector('.outline'), md=this.cur?this.cur.md:'';
    (md.match(/^#{1,6} .*$/gm)||[]).forEach(function(h,i){ var lv=Math.min(3,h.match(/^#+/)[0].length), txt=h.replace(/^#+ /,'').replace(/\[\[([^\]|]+)\|?([^\]]*)\]\]/g,function(a,b,c){return c||b;});
      var r=el('<div class="row l'+lv+'" data-i="'+i+'">'+esc(txt)+'</div>'); r.onclick=function(){ if(self.mode!=='doc') return; var hs=self.md.querySelectorAll('h1,h2,h3,h4'); if(hs[i]) self.page.scrollTo({top:hs[i].offsetTop-12,behavior:motionBehavior()}); }; o.appendChild(r); });
    if(!o.children.length) o.innerHTML='<div class="row" style="color:var(--a-faint)">'+t('没有标题','No headings')+'</div>';
    this.markOutline();
  }
};
/* 添加文件夹（演示里固定加一个「素材」） */
App.prototype.addFolder=function(){
  var t=this.t.bind(this), nm=t('素材','Assets');
  if(this.roots.some(function(r){ return r.name===nm&&!r.temp; })){ this.toast(this.lang==='en'?'“Assets” is already in the sidebar.':'“素材”已经在侧边栏里了。'); return; }
  this.roots=this.roots.filter(function(r){ return r.name!==nm; });
  this.roots.push({name:nm,collapsed:false});
  if(!this.notes.some(function(n){ return n.root===nm; })) this.notes.push({name:t('配图清单','Image list'),root:nm,md:t('# 配图清单\n\n- 封面\n- 第三章插图\n','# Image list\n\n- Cover\n- Chapter 3 figure\n')});
  this.toggleSide(true); this.sideTab='files'; this.renderSide();
  this.toast(this.lang==='en'?'Demo: added the folder “Assets”.':'演示：添加了文件夹“素材”。');
};
/* 打开侧边栏以外的文件：它所在的文件夹临时显示（斜体），同时只有一个 */
App.prototype.openOutside=function(){
  var t=this.t.bind(this), nm=t('下载','Downloads'), note=t('会议纪要','Meeting notes');
  if(this.roots.some(function(r){ return r.name===nm&&!r.temp; })){ this.switchTo(note); return; }
  this.roots=this.roots.filter(function(r){ return !r.temp; });
  this.roots.push({name:nm,collapsed:false,temp:true});
  if(!this.note(note)) this.notes.push({name:note,root:nm,md:t('# 会议纪要\n\n这个文件不在侧边栏的文件夹里，打开时它所在的「下载」临时显示在侧边栏。\n\n右键「下载」选「保留在侧边栏」就会一直留着。\n','# Meeting notes\n\nThis file isn’t in a sidebar folder, so its folder, Downloads, shows in the sidebar for now.\n\nRight-click Downloads and choose Keep in Sidebar to keep it there.\n')});
  this.toggleSide(true); this.sideTab='files'; this.switchTo(note,null,true); this.renderSide();
};
App.prototype.rootMenu=function(e,r){
  var self=this, t=this.t.bind(this), i=this.roots.indexOf(r);
  function move(d){ self.roots.splice(i,1); self.roots.splice(i+d,0,r); self.renderSide(); }
  var items=[[t('新建','New'),'',function(){ self.newNote(r.main?undefined:r.name); }],[r.collapsed?t('展开','Expand'):t('折叠','Collapse'),'',function(){ r.collapsed=!r.collapsed; self.renderSide(); }],[t('复制路径','Copy Path'),'',function(){ var p='~/'+r.name; try{ navigator.clipboard.writeText(p); }catch(x){} self.toast((self.lang==='en'?'Copied: ':'已复制：')+p); }]];
  if(r.temp) items.push(null,[t('保留在侧边栏','Keep in Sidebar'),'',function(){ r.temp=false; self.renderSide(); }]);
  items.push(null,[t('上移','Move Up'),'',function(){ move(-1); },i<=0],[t('下移','Move Down'),'',function(){ move(1); },i>=this.roots.length-1],null,
    [t('从侧边栏移除','Remove from Sidebar'),'',function(){ self.roots.splice(self.roots.indexOf(r),1); self.renderSide(); },false,t('只是不再显示，文件夹里的文件不会删除。','Only hides it here; nothing in the folder is deleted.')]);
  this.menu(e.clientX,e.clientY,items,170);
};
App.prototype.markOutline=function(){
  if(this.mode!=='doc'||!this.md) return; var hs=this.md.querySelectorAll('h1,h2,h3,h4'), y=this.page.scrollTop+40, idx=0;
  hs.forEach(function(h,i){ if(h.offsetTop<=y) idx=i; });
  this.side.querySelectorAll('.outline .row').forEach(function(r,i){ r.classList.toggle('cur',i===idx); });
};
App.prototype.fileRow=function(n,depth){
  var self=this, t=this.t.bind(this);
  var row=el('<div class="row'+(this.cur===n?' cur':'')+'" draggable="true" tabindex="-1" role="treeitem" style="padding-left:'+(depth*18)+'px">'+I.file+'<span class="nm">'+esc(n.name)+'<span class="ext">.md</span></span></div>');
  row._note=n;
  row.onclick=function(e){
    self.dismissFloatingSide();
    self.switchTo(n.name,null,e.ctrlKey||e.metaKey);
    if(!self.side.inert&&!self.app.querySelector('.scrim')){
      var current=self.side.querySelector('.row.cur');
      if(current) current.focus({preventScroll:true});
    }
  };
  row.ondblclick=function(){ self.inlineRename(row,n); };
  row.oncontextmenu=function(e){ e.preventDefault(); self.focusRow=row; self.contextMenu(e,row,n); };
  row.addEventListener('focus',function(){ self.focusRow=row; });
  row.addEventListener('dragstart',function(e){ self.drag=n; row.classList.add('dragging'); e.dataTransfer.setData('text/plain',n.name); e.dataTransfer.effectAllowed='move'; });
  row.addEventListener('dragend',function(){ row.classList.remove('dragging'); self.drag=null; self.side.querySelectorAll('.drop').forEach(function(x){x.classList.remove('drop');}); });
  return row;
};
App.prototype.dropTarget=function(elm,folder,root){
  var self=this;
  elm.addEventListener('dragover',function(e){ if(!self.drag) return; e.preventDefault(); elm.classList.add('drop'); });
  elm.addEventListener('dragleave',function(){ elm.classList.remove('drop'); });
  elm.addEventListener('drop',function(e){ e.preventDefault(); elm.classList.remove('drop'); var n=self.drag; if(!n) return; if((n.folder||null)===(folder||null)&&n.root===root) return; self.moveNote(n,folder,root); });
};
/* 拖动移动：先确认（可在设置里关掉）；相对路径的图片和链接、会失效的双链另外提醒 */
App.prototype.moveNote=function(n,folder,root){
  var self=this, t=this.t.bind(this), en=this.lang==='en', to=folder||root||this.rootName, file=n.name+'.md', steps=[];
  function apply(){ n.folder=folder||undefined; n.root=root; if(folder) self.folders.forEach(function(f){ if(f.name===folder) f.collapsed=false; }); self.renderSide(); self.renderTabs(); self.updateTitle(); }
  var lost=0;
  if((n.root||null)!==(root||null)) this.notes.forEach(function(o){ if(o!==n&&(o.root||null)===(n.root||null)){ var re=/\[\[([^\]|#]*)/g, m; while((m=re.exec(o.md))) if(m[1].trim().toLowerCase()===n.name.toLowerCase()) lost++; } });
  var rel=(n.md.match(/\]\((?![a-z][a-z0-9+.-]*:|#)[^)]+\)/gi)||[]).map(function(x){ return x.slice(2,-1); });
  if(lost) steps.push([t('移动文件','Move File'),en?lost+' links in this folder point to "'+file+'". Links only find notes in the same sidebar folder, so after the move to "'+to+'" they will no longer work.\n\nMove anyway?':'这个文件夹里有 '+lost+' 处链接指向“'+file+'”。链接只在同一个侧边栏文件夹里查找，移到“'+to+'”后，这些链接会失效。\n\n要继续移动吗？',t('仍然移动','Move Anyway')]);
  if(this.s.confirmMove&&!lost&&!rel.length) steps.push([t('移动文件','Move File'),(en?'Move “'+file+'” to “'+to+'”?':'要把“'+file+'”移到“'+to+'”吗？')+'\n\n'+t('可以在设置里关闭移动前的确认。','You can turn off this confirmation in Settings.'),t('移动','Move')]);
  if(rel.length) steps.push([t('移动文件','Move File'),en?'"'+file+'" has images or links with relative paths ('+rel.length+' in total, e.g. '+rel.slice(0,2).join(', ')+'). After the move to "'+to+'", they may no longer be found.\n\nMove anyway?':'“'+file+'”里有 '+rel.length+' 处用相对路径写的图片或链接，例如 '+rel.slice(0,2).join('、')+'。移到“'+to+'”后，它们可能找不到。\n\n要继续移动吗？',t('仍然移动','Move Anyway')]);
  (function next(){ var st=steps.shift(); if(!st){ apply(); return; } self.dialog(st[0],st[1],[{label:t('取消','Cancel')},{label:st[2],primary:true,run:next}]); })();
};
App.prototype.contextMenu=function(e,row,n){
  var self=this, t=this.t.bind(this);
  this.menu(e.clientX,e.clientY,[
    [t('新建','New'),'',function(){ self.newNote(n.root); }],
    [t('重命名','Rename'),this.keys.rename,function(){ self.inlineRename(row,n); }],
    [t('删除','Delete'),this.keys['delete'],function(){ self.deleteNote(n); }],
    null,[t('复制路径','Copy Path'),'',function(){ self.copyPath(n); }]
  ],130);
};
App.prototype.renameCurrent=function(){ var row=this.focusRow&&this.side.contains(this.focusRow)?this.focusRow:this.side.querySelector('.row.cur'); if(!row||!row._note) return false; this.inlineRename(row,row._note); return true; };
App.prototype.deleteFocused=function(){ var row=this.focusRow&&this.side.contains(this.focusRow)?this.focusRow:null; if(!row||!row._note) return false; this.deleteNote(row._note); return true; };
App.prototype.inlineRename=function(row,n,isNew){
  var self=this, nm=row.querySelector('.nm'); if(!nm) return;
  var inp=el('<input value="'+esc(n.name)+'.md" spellcheck="false">'); nm.replaceWith(inp); inp.focus(); inp.setSelectionRange(0,n.name.length);
  var done=false;
  function finish(ok){ if(done) return; done=true; var v=inp.value.replace(/\.md$/i,'').trim();
    if(!ok||!v||v===n.name){ self.renderSide(); return; }
    if(/[#\[\]|]/.test(v)){ self.renderSide(); self.dialog(self.t('重命名笔记','Rename Note'),self.lang==='en'?'“'+v+'” contains #, [, ] or |, which a link can’t spell.':'“'+v+'”含有 #、[、] 或 |，链接里写不出这个名称。',[{label:self.t('知道了','OK'),primary:true}]); return; }
    self.renameNote(n,v); }
  inp.addEventListener('keydown',function(e){ e.stopPropagation(); if(e.key==='Enter'){ e.preventDefault(); finish(true); } if(e.key==='Escape'){ e.preventDefault(); finish(false); } });
  inp.addEventListener('blur',function(){ finish(true); });
  inp.addEventListener('click',function(e){ e.stopPropagation(); });
};
App.prototype.renameNote=function(n,v){
  var self=this, t=this.t.bind(this), old=n.name, refs=this.refsTo(old);
  this.syncFromDoc();
  function apply(update){
    n.name=v;
    if(update) refs.forEach(function(r){ r.note.md=r.note.md.replace(/\[\[([^\]|#]*)((?:#[^\]|]*)?)((?:\|[^\]]*)?)\]\]/g,function(all,a,h,al){ return a.trim().toLowerCase()===old.toLowerCase()?'[['+v+h+al+']]':all; }); });
    self.renderSide(); if(self.cur) self.renderDoc(); self.updateTitle();
  }
  if(!refs.length){ apply(false); return; }
  var total=refs.reduce(function(a,b){return a+b.count;},0);
  var files=this.lang==='en'?refs.length+(refs.length>1?' files':' file'):refs.length+' 个文件', cnt=this.lang==='en'?total+(total>1?' links':' link'):total+' 处引用';
  this.renderSide();
  this.dialog(t('重命名笔记','Rename Note'),(this.lang==='en'?'Other notes link to “'+old+'”.\n\nUpdate '+cnt+' in '+files+':\n':'其他笔记里有指向“'+old+'”的链接。\n\n将更新 '+files+'中的 '+cnt+'：\n')+refs.map(function(r){return '· '+r.note.name+'.md';}).join('\n'),[
    {label:t('取消','Cancel')},{label:t('仍然重命名','Rename Anyway'),run:function(){ apply(false); }},{label:t('更新链接','Update Links'),primary:true,run:function(){ apply(true); }}]);
};
App.prototype.newNote=function(root){
  var base=this.t('未命名','Untitled'), name=base, i=2; while(this.note(name)) name=base+' '+(i++);
  var n={name:name,md:'# '+name+'\n\n',root:root}; this.notes.push(n); this.roots.forEach(function(r){ if(root?r.name===root:r.main) r.collapsed=false; }); this.renderSide();
  var row=[].filter.call(this.side.querySelectorAll('.row'),function(r){return r._note===n;})[0]; if(row) this.inlineRename(row,n,true);
};
App.prototype.deleteNote=function(n){
  var self=this, t=this.t.bind(this), en=this.lang==='en', file=n.name+'.md', closes=this.cur===n, unsaved=closes&&this.dirty, perm=!this.s.trash;
  function rm(){ self.notes.splice(self.notes.indexOf(n),1); var ti=self.tabs.indexOf(n); if(ti>=0&&self.cur!==n) self.tabs.splice(ti,1);
    if(self.cur===n){ self.dirty=false; self.closeTab(n); if(!self.cur&&self.notes.length) self.open(self.notes[0].name); } self.renderSide(); self.renderTabs(); }
  /* 删除前总会确认：移到回收站，或者永久删除 */
  var msg=perm?(en?'Permanently delete "'+file+'"? This can’t be undone.':'要永久删除“'+file+'”吗？删除后无法恢复。'):(en?'Move "'+file+'" to the Trash? You can restore it later.':'要把“'+file+'”移到回收站吗？之后可以从回收站还原。');
  if(unsaved) msg+=t('\n\n当前文档有未保存的更改，删除后这些更改会丢失。','\n\nIts unsaved changes will be lost.'); else if(closes) msg+=t('\n\n当前打开的文档会被关闭。','\n\nThe open document will be closed.');
  this.dialog(t('删除文件','Delete File'),msg,[{label:t('取消','Cancel')},{label:unsaved?t('放弃更改并删除','Discard and Delete'):perm?t('永久删除','Delete Permanently'):t('删除','Delete'),primary:true,danger:true,run:rm}]);
};
/* ---------- 查找替换 ---------- */
App.prototype.openFind=function(withReplace){
  var self=this, t=this.t.bind(this);
  if(this.settingsOpen) this.closeSettings();
  if(this.find){ if(withReplace) this.setReplace(true); this.find.querySelector('.q').focus(); this.find.querySelector('.q').select(); return; }
  var selection=getSelection(), sel=this.page.contains(selection.anchorNode)?selection.toString().trim():'';
  var f=this.find=el('<div class="find" role="search">'+
    '<div class="fr"><div class="pre"><button class="tbtn sm tg-r" title="'+t('替换','Replace')+'">'+I.chevR+'</button><span style="width:20px;display:grid;place-items:center">'+I.search+'</span></div><input class="q" placeholder="'+t('查找','Find')+'" aria-label="'+t('搜索当前文档','Search Document')+'"><button class="tbtn sm cl" title="'+t('关闭查找','Close Find')+'">'+I.x+'</button></div>'+
    '<div class="fr rrow" hidden><div class="pre r">'+I.replace+'</div><input class="rp" placeholder="'+t('替换为','Replace with')+'"><span style="width:28px"></span></div>'+
    '<div class="nav"><button class="tbtn sm pv" title="'+t('上一个匹配项','Previous match')+'">'+I.up+'</button><button class="tbtn sm nx" title="'+t('下一个匹配项','Next match')+'">'+I.down+'</button><span class="cnt"></span><span class="fb" style="color:var(--a-muted)"></span><span class="rule" hidden></span><button class="tbtn tx r1" hidden>'+t('替换','Replace')+'</button><button class="tbtn tx ra" hidden>'+t('全部替换','Replace All')+'</button></div></div>');
  this.body.appendChild(f); this.tb.querySelector('.b-find').classList.add('on');
  var q=f.querySelector('.q');
  if(sel&&sel.length<40) q.value=sel;
  q.addEventListener('input',function(){ self.search(q.value); });
  q.addEventListener('keydown',function(e){ if(e.key==='Enter'){ e.preventDefault(); self.step(e.shiftKey?-1:1); } });
  f.querySelector('.rp').addEventListener('keydown',function(e){ if(e.key==='Enter'){ e.preventDefault(); self.replaceOne(); } });
  f.querySelector('.nx').onclick=function(){ self.step(1); }; f.querySelector('.pv').onclick=function(){ self.step(-1); };
  f.querySelector('.cl').onclick=function(){ self.closeFind(); };
  f.querySelector('.tg-r').onclick=function(){ self.setReplace(f.querySelector('.rrow').hidden); };
  f.querySelector('.r1').onclick=function(){ self.replaceOne(); }; f.querySelector('.ra').onclick=function(){ self.replaceAll(); };
  this.setReplace(!!withReplace);
  if(!this.initializing) q.focus({preventScroll:true});
  if(q.value) this.search(q.value); else this.updateCount();
};
App.prototype.setReplace=function(on){
  var f=this.find; f.querySelector('.rrow').hidden=!on; f.querySelector('.r1').hidden=!on; f.querySelector('.ra').hidden=!on; f.querySelector('.rule').hidden=!on;
  f.querySelector('.tg-r').innerHTML=on?I.chevD:I.chevR; f.querySelector('.tg-r').title=on?this.t('收起替换','Hide Replace'):this.t('展开替换','Show Replace');
};
App.prototype.closeFind=function(){
  if(!this.find) return;
  this.lastQuery=this.find.querySelector('.q').value; this.lastHit=this.hi||0;
  this.unmark(); this.find.remove(); this.find=null; this.tb.querySelector('.b-find').classList.remove('on');
  this.app.focus({preventScroll:true});
};
App.prototype.unmark=function(){ this.page.querySelectorAll('mark.hit').forEach(function(m){ m.replaceWith(document.createTextNode(m.textContent)); }); this.page.normalize(); this.hits=[]; };
App.prototype.search=function(q){
  this.unmark(); this.hits=[]; this.hi=0; if(this.find) this.find.querySelector('.fb').textContent='';
  if(!q||!this.cur){ this.updateCount(); return; }
  var walker=document.createTreeWalker(this.page.firstChild,NodeFilter.SHOW_TEXT,{acceptNode:function(n){ return n.parentNode.closest('.ct,math,.mathd')?NodeFilter.FILTER_REJECT:NodeFilter.FILTER_ACCEPT; }});
  var nodes=[], n; while((n=walker.nextNode())) nodes.push(n);
  var ql=q.toLowerCase(), self=this;
  nodes.forEach(function(node){
    var s=node.nodeValue, low=s.toLowerCase(), idx=low.indexOf(ql); if(idx<0) return;
    var frag=document.createDocumentFragment(), last=0;
    while(idx>=0){ frag.appendChild(document.createTextNode(s.slice(last,idx))); var m=document.createElement('mark'); m.className='hit'; m.textContent=s.slice(idx,idx+q.length); frag.appendChild(m); self.hits.push(m); last=idx+q.length; idx=low.indexOf(ql,last); }
    frag.appendChild(document.createTextNode(s.slice(last))); node.replaceWith(frag);
  });
  this.step(0);
};
App.prototype.step=function(d){
  if(!this.hits||!this.hits.length){ this.updateCount(); return; }
  this.hi=(this.hi+d+this.hits.length)%this.hits.length;
  this.hits.forEach(function(m,i){ m.classList.toggle('cur',i===this.hi); },this);
  var m=this.hits[this.hi], pr=this.page.getBoundingClientRect(), r=m.getBoundingClientRect();
  if(r.top<pr.top+60||r.bottom>pr.bottom-20) this.page.scrollTo({top:this.page.scrollTop+r.top-pr.top-pr.height/3,behavior:motionBehavior()});
  this.updateCount();
};
App.prototype.updateCount=function(){ if(!this.find) return; var n=this.hits?this.hits.length:0, q=this.find.querySelector('.q').value; this.find.querySelector('.cnt').textContent=n?(this.hi+1)+' / '+n:(q?'0 / 0':''); };
App.prototype.replaceOne=function(){
  if(!this.hits||!this.hits.length) return; var rp=this.find.querySelector('.rp').value, m=this.hits[this.hi];
  m.replaceWith(document.createTextNode(rp)); this.markDirty(); var q=this.find.querySelector('.q').value, keep=this.hi; this.search(q); if(this.hits.length){ this.hi=Math.min(keep,this.hits.length-1); this.step(0); }
  this.find.querySelector('.fb').textContent=this.lang==='en'?'1 replaced':'已替换 1 处';
};
App.prototype.replaceAll=function(){
  if(!this.hits||!this.hits.length) return; var rp=this.find.querySelector('.rp').value, n=this.hits.length;
  this.hits.forEach(function(m){ m.replaceWith(document.createTextNode(rp)); }); this.page.normalize(); this.hits=[]; this.markDirty(); this.updateCount();
  this.find.querySelector('.cnt').textContent='0 / 0'; this.find.querySelector('.fb').textContent=this.lang==='en'?n+' replaced':'已替换 '+n+' 处';
};

/* ---------- 导出（预览窗口模拟，非真实文件） ---------- */
App.prototype.exportMenu=function(){
  var self=this, t=this.t.bind(this), s=this.s;
  if(!this.cur || this.app.querySelector('.scrim')) return;
  this.closePops(); this.syncFromDoc();
  var fmt='HTML';
  var opts={
    embedImages:!!s.embedImages,
    printLight:!!s.printLight,
    paper:s.paper==='Letter'?'Letter':'A4',
    margin:s.margin||'std',
    pngScale:s.pngScale||2,
    remember:false
  };
  var margins={narrow:['12.7',t('窄（12.7 毫米）','Narrow (12.7 mm)')],std:['20',t('标准（20 毫米）','Standard (20 mm)')],wide:['25.4',t('宽（25.4 毫米）','Wide (25.4 mm)')]};
  var docName=this.cur.name||'document';
  var previewHtml=render(this.cur.md,this.ctx());
  var isDark=function(){
    if(self.themeMode==='dark') return true;
    if(self.themeMode==='light') return false;
    var siteTheme=root.dataset.theme;
    return siteTheme==='dark'||(!siteTheme&&!!(window.matchMedia&&window.matchMedia('(prefers-color-scheme:dark)').matches));
  };

  var sc=el('<div class="scrim exp-scrim"><div class="dlg exp-dlg" role="dialog" aria-label="'+esc(t('导出预览','Export preview'))+'">'+
    '<div class="exp-prev">'+
      '<div class="exp-prev-hd"><span class="exp-meta"></span><span class="exp-note">'+esc(t('交互模拟 · 不会生成真实文件','Simulated preview · no real file'))+'</span></div>'+
      '<div class="exp-scroll"><div class="exp-paper md"></div></div>'+
    '</div>'+
    '<div class="exp-side">'+
      '<div class="exp-side-scroll">'+
        '<div class="exp-title"><h4>'+esc(t('导出','Export'))+'</h4><div class="exp-doc">'+esc(docName+'.md')+'</div></div>'+
        '<div class="exp-tabs" role="tablist">'+
          ['HTML','PDF','PNG'].map(function(f){ return '<button type="button" role="tab" class="exp-tab" data-fmt="'+f+'" aria-selected="false">'+f+'</button>'; }).join('')+
        '</div>'+
        '<div class="exp-card"></div>'+
        '<div class="exp-target"><label>'+esc(t('导出位置','Destination'))+'</label><div class="exp-target-row"><input type="text" class="exp-path" readonly><button type="button" class="sbtn exp-browse">'+esc(t('浏览…','Browse…'))+'</button></div></div>'+
      '</div>'+
      '<div class="exp-foot">'+
        '<div class="exp-remember"><span>'+esc(t('记住为默认导出设置','Remember as default export settings'))+'</span><button type="button" class="tg exp-rem-tg" role="switch" aria-checked="false"></button></div>'+
        '<div class="acts"><button type="button" class="sbtn exp-cancel">'+esc(t('取消','Cancel'))+'</button><button type="button" class="pbtn exp-confirm"></button></div>'+
      '</div>'+
    '</div>'+
  '</div></div>');

  var metaEl=sc.querySelector('.exp-meta');
  var paperEl=sc.querySelector('.exp-paper');
  var cardEl=sc.querySelector('.exp-card');
  var pathEl=sc.querySelector('.exp-path');
  var remTg=sc.querySelector('.exp-rem-tg');
  var confirmBtn=sc.querySelector('.exp-confirm');
  remTg.setAttribute('aria-label',remTg.previousElementSibling.textContent);
  pathEl.setAttribute('aria-label',t('导出位置','Destination'));
  paperEl.innerHTML=previewHtml;

  function renderOptions(){
    if(fmt==='HTML'){
      cardEl.innerHTML=
        '<div class="exp-opt"><div class="l"><b>'+esc(t('HTML 内嵌本地图片','Embed local images in HTML'))+'</b><small>'+esc(t('关闭时只写图片的相对路径，HTML 文件需和图片放在一起。','When off, only relative image paths are written; keep the HTML file next to the images.'))+'</small></div><button type="button" class="tg'+(opts.embedImages?' on':'')+'" data-k="embedImages" role="switch" aria-checked="'+opts.embedImages+'"></button></div>'+
        '<div class="exp-opt"><div class="l"><b>'+esc(t('深色 HTML 打印为浅色','Print dark HTML in light colors'))+'</b><small>'+esc(t('深色主题导出的 HTML 打印或另存为 PDF 时换成浅色；关闭则保持深色。','HTML exported from the dark theme switches to light colors when printed or saved as PDF.'))+'</small></div><button type="button" class="tg'+(opts.printLight?' on':'')+'" data-k="printLight" role="switch" aria-checked="'+opts.printLight+'"></button></div>';
    } else if(fmt==='PDF'){
      cardEl.innerHTML=
        '<div class="exp-opt"><div class="l"><b>'+esc(t('PDF 纸张','PDF paper size'))+'</b></div><select class="dd" data-k="paper"><option value="A4"'+(opts.paper==='A4'?' selected':'')+'>A4</option><option value="Letter"'+(opts.paper==='Letter'?' selected':'')+'>Letter</option></select></div>'+
        '<div class="exp-opt"><div class="l"><b>'+esc(t('PDF 页边距','PDF margins'))+'</b></div><select class="dd" data-k="margin">'+Object.keys(margins).map(function(k){ return '<option value="'+k+'"'+(opts.margin===k?' selected':'')+'>'+esc(margins[k][1])+'</option>'; }).join('')+'</select></div>';
    } else {
      cardEl.innerHTML=
        '<div class="exp-opt"><div class="l"><b>'+esc(t('PNG 清晰度','PNG resolution'))+'</b><small>'+esc(t('倍数越高图片越清晰，文件也越大。','Higher is sharper, and the file is larger.'))+'</small></div><select class="dd" data-k="pngScale">'+[1,2,3].map(function(n){ return '<option value="'+n+'"'+(opts.pngScale===n?' selected':'')+'>'+n+'×</option>'; }).join('')+'</select></div>';
    }
    cardEl.querySelectorAll('[data-k]').forEach(function(control){
      control.setAttribute('aria-label',control.closest('.exp-opt').querySelector('b').textContent);
    });
    cardEl.querySelectorAll('.tg').forEach(function(b){
      b.onclick=function(){ var k=b.dataset.k; opts[k]=!opts[k]; b.classList.toggle('on',opts[k]); b.setAttribute('aria-checked',String(opts[k])); updatePreview(); };
    });
    cardEl.querySelectorAll('.dd').forEach(function(sel){
      sel.onchange=function(){ var k=sel.dataset.k; opts[k]=k==='pngScale'?+sel.value:sel.value; updatePreview(); };
    });
  }

  function updatePreview(){
    sc.querySelectorAll('.exp-tab').forEach(function(b){
      var on=b.dataset.fmt===fmt; b.classList.toggle('on',on); b.setAttribute('aria-selected',String(on));
    });
    pathEl.value='~/'+self.rootName+'/'+docName+'.'+fmt.toLowerCase();
    confirmBtn.textContent=t('导出 '+fmt,'Export '+fmt);
    paperEl.classList.toggle('is-html',fmt==='HTML');
    paperEl.classList.toggle('is-pdf',fmt==='PDF');
    paperEl.classList.toggle('is-png',fmt==='PNG');
    paperEl.classList.toggle('is-dark-html',fmt==='HTML'&&isDark()&&!opts.printLight);
    paperEl.classList.toggle('is-letter',fmt==='PDF'&&opts.paper==='Letter');
    var pad=fmt==='PDF'?({narrow:10,std:16,wide:22}[opts.margin]||16):16;
    paperEl.style.padding=pad+'px';
    if(fmt==='HTML'){
      var imgMode=opts.embedImages?t('内嵌本地图片','Embedded local images'):t('相对路径图片','Relative image paths');
      var themeMode=isDark()?(opts.printLight?t('打印切换浅色','Print in light theme'):t('打印保持深色','Print in dark theme')):t('浅色排版','Light layout');
      metaEl.textContent='HTML · '+imgMode+' · '+themeMode;
    } else if(fmt==='PDF'){
      var mm=margins[opts.margin]?margins[opts.margin][0]:'20';
      var pages=opts.margin==='wide'||opts.paper==='Letter'?Math.max(1,Math.ceil(previewHtml.length/900)):Math.max(1,Math.ceil(previewHtml.length/1100));
      metaEl.textContent='PDF · '+opts.paper+' · '+mm+' mm · '+pages+(self.lang==='en'?(pages>1?' pages':' page'):' 页');
    } else {
      var w=800*opts.pngScale, h=Math.round((previewHtml.length>600?1080:720)*opts.pngScale);
      metaEl.textContent='PNG '+opts.pngScale+'× · '+t('约 ','~')+w+' × '+h+' px';
    }
  }

  function onTheme(){ if(!sc.isConnected){ document.removeEventListener('vellora:theme',onTheme); return; } updatePreview(); }
  function close(){ document.removeEventListener('vellora:theme',onTheme); sc.remove(); self.dlgEl=null; self.app.focus({preventScroll:true}); }

  sc.querySelectorAll('.exp-tab').forEach(function(b){ b.onclick=function(){ fmt=b.dataset.fmt; renderOptions(); updatePreview(); }; });
  remTg.onclick=function(){ opts.remember=!opts.remember; remTg.classList.toggle('on',opts.remember); remTg.setAttribute('aria-checked',String(opts.remember)); };
  sc.querySelector('.exp-browse').onclick=function(){ self.toast(t('演示环境不会打开文件对话框或生成真实文件','Demo mode does not open a file picker or write real files'),2800); };
  sc.querySelector('.exp-cancel').onclick=close;
  confirmBtn.onclick=function(){
    if(opts.remember){ s.embedImages=opts.embedImages; s.printLight=opts.printLight; s.paper=opts.paper; s.margin=opts.margin; s.pngScale=opts.pngScale; }
    close(); self.runExport(fmt);
  };
  sc.addEventListener('mousedown',function(e){ if(e.target===sc) close(); });
  sc.addEventListener('keydown',function(e){ if(e.key==='Escape'){ e.preventDefault(); e.stopPropagation(); close(); } });

  renderOptions(); updatePreview();
  this.app.appendChild(sc); this.dlgEl=sc;
  document.addEventListener('vellora:theme',onTheme);
  if(this.app.contains(document.activeElement)) confirmBtn.focus({preventScroll:true});
};
App.prototype.runExport=function(fmt){
  var self=this, p=0, file=this.cur.name+'.'+fmt.toLowerCase();
  clearInterval(this.expT);
  this.expT=setInterval(function(){ p=Math.min(100,p+7+Math.round(Math.random()*12));
    self.status={text:self.lang==='en'?'Exporting '+fmt+'… '+p+'%':'正在导出 '+fmt+'… '+p+'%'}; self.updateTitle();
    if(p>=100){ clearInterval(self.expT); self.status=null; self.updateTitle();
      var done=self.toast(self.t('已模拟导出 · 打开所在文件夹','Simulated export · Show in folder'),5000);
      done.tabIndex=0; done.setAttribute('role','button');
      done.onclick=function(){done.remove();self.dialog(self.t('模拟文件夹','Simulated folder'),'~/'+self.rootName+'/'+file+' ('+self.t('非真实文件','not a real file')+')',[{label:self.t('关闭','Close'),primary:true}]);};
      done.onkeydown=function(e){if(e.key==='Enter'||e.key===' ') done.click();};
      if(fmt==='HTML'&&self.o.onExport) self.o.onExport(serialize(self.md||document.createElement('div')),self); }
  },110);
};

/* ---------- 设置页 ---------- */
App.prototype.openSettings=function(cat){
  var self=this, t=this.t.bind(this);
  if(this.settingsOpen){ this.showCat(cat||this.cat); return; }
  this.closeFind(); this.closePops(); this.syncFromDoc();
  this.settingsOpen=true; this.tb.querySelector('.b-gear').classList.add('on');
  var cats=[['appearance',I.sun,t('外观','Appearance')],['editing',I.pen,t('编辑','Editing')],['interface',I.layout,t('界面','Interface')],['shortcuts',I.keyboard,t('快捷键','Shortcuts')],['updates',I.refresh,t('更新','Updates')],['about',I.info,t('关于','About')]];
  var set=el('<div class="set"><nav aria-label="'+t('设置分类','Settings Categories')+'"><div class="back" role="button" tabindex="0">'+I.back+'<b style="font-size:15px;color:var(--a-text);font-weight:600;margin-left:6px">'+t('设置','Settings')+'</b></div></nav><div class="pane"></div></div>');
  var nav=set.querySelector('nav');
  var onKey=function(elm){ elm.onkeydown=function(e){ if(e.key==='Enter'||e.key===' '){ e.preventDefault(); elm.click(); } }; };
  cats.forEach(function(c){ var r=el('<div class="row" role="button" tabindex="0" data-c="'+c[0]+'">'+c[1]+'<span>'+c[2]+'</span></div>'); r.onclick=function(){ self.showCat(c[0]); }; onKey(r); nav.appendChild(r); });
  nav.insertAdjacentHTML('beforeend','<div class="foot"><div class="rs" role="button" tabindex="0" style="font-size:13.5px;cursor:pointer;padding:4px 0">'+t('恢复默认设置','Reset All Settings')+'</div><div style="font-size:12px;color:var(--a-faint);margin-top:6px">Vellora '+esc(version)+'</div></div>');
  nav.querySelector('.back').onclick=function(){ self.closeSettings(); }; onKey(nav.querySelector('.back'));
  nav.querySelector('.rs').onclick=function(){ self.dialog(t('恢复默认设置','Reset All Settings'),t('所有设置都会恢复为默认值，包括自定义的快捷键和界面语言。此操作无法撤销。','All settings, including custom shortcuts and the interface language, will be reset to their defaults. This can’t be undone.'),[{label:t('取消','Cancel')},{label:t('恢复默认','Restore Defaults'),primary:true,run:function(){ var fresh=new App(document.createElement('div'),{}); instances.pop(); self.s=fresh.s; self.keys=fresh.keys; self.themeMode='system'; self.langMode='system'; self.lang=siteLang(); self.applyTheme(); self.applyReading(); self.rebuildChrome(); self.openSettings(self.cat); }}]); }; onKey(nav.querySelector('.rs'));
  this.setEl=set; this.body.appendChild(set);
  this.showCat(cat||this.cat||'appearance');
};
App.prototype.closeSettings=function(){
  if(!this.settingsOpen) return;
  var restoreFocus=this.setEl.contains(document.activeElement);
  this.settingsOpen=false; this.recording=null; this.setEl.remove();
  var gear=this.tb.querySelector('.b-gear');
  gear.classList.remove('on'); this.renderDoc(); this.updateTitle();
  if(restoreFocus) gear.focus({preventScroll:true});
};
function opt(label,desc,control){ return '<div class="opt"><div class="l"><b>'+label+'</b>'+(desc?'<small>'+desc+'</small>':'')+'</div>'+control+'</div>'; }
function dd(name,value,items){ return '<select class="dd" data-s="'+name+'">'+items.map(function(i){ return '<option value="'+i[0]+'"'+(String(i[0])===String(value)?' selected':'')+'>'+i[1]+'</option>'; }).join('')+'</select>'; }
function tg(name,on){ return '<button class="tg'+(on?' on':'')+'" data-s="'+name+'" role="switch" aria-checked="'+(on?'true':'false')+'"></button>'; }
App.prototype.showCat=function(c){
  var self=this, t=this.t.bind(this), s=this.s, pane=this.setEl.querySelector('.pane');
  this.cat=c; this.recording=null;
  this.setEl.querySelectorAll('nav .row').forEach(function(r){ r.classList.toggle('cur',r.dataset.c===c); });
  var h='';
  function head(title,lead){ return '<div style="max-width:584px;margin:0 auto"><h5>'+title+'</h5><div class="lead">'+lead+'</div>'; }
  function label(x){ return '<div style="font-size:12px;font-weight:600;margin:16px 4px 6px">'+x+'</div>'; }
  if(c==='appearance'){
    var th=function(mode,name){ var on=self.themeMode===mode;
      var pv=(mode==='dark'?'':'<i></i>')+(mode==='light'?'':'<i class="night"></i>');
      return '<button class="thc" data-mode="'+mode+'" aria-pressed="'+on+'"><span>'+pv+'</span>'+name+'</button>'; };
    h=head(t('外观','Appearance'),t('主题、字号、行距和阅读宽度。改动立即生效。','Theme, text size, line spacing and reading width. Changes apply right away.'))+label(t('主题','Theme'))+
      '<div class="card themes">'+th('system',t('跟随系统','System'))+th('light',t('浅色','Light'))+th('dark',t('深色','Dark'))+'</div>'+label(t('阅读','Reading'))+
      '<div class="card">'+opt(t('字号','Text size'),t('文档正文的文字大小','Size of the document text'),dd('scale',s.scale,[['small',t('小','Small')],['std',t('标准','Default')],['large',t('大','Large')],['larger',t('特大','Larger')]]))+
      opt(t('阅读宽度','Reading width'),t('正文每行的最大宽度','Widest a line of text gets'),dd('width',s.width,[['narrow',t('窄','Narrow')],['std',t('标准','Default')],['wide',t('宽','Wide')]]))+
      opt(t('行距','Line spacing'),t('正文行与行之间的距离','Space between lines of text'),dd('lineSpacing',s.lineSpacing,[['compact',t('紧凑','Compact')],['std',t('标准','Default')],['relaxed',t('宽松','Relaxed')]]))+
      opt(t('中文段首缩进','Indent Chinese paragraphs'),t('中文段落开头空两格，只影响显示，不改动文件。','Chinese paragraphs start two characters in. Display only; the file is unchanged.'),tg('cjkIndent',s.cjkIndent))+
      '<div style="padding:10px 0 14px"><div style="display:flex;justify-content:space-between;font-size:13.5px"><span>'+t('预览','Preview')+'</span><span class="pvm" style="font-size:12px;color:var(--a-muted)"></span></div><div class="pvb" style="margin-top:8px;border-radius:8px;box-shadow:0 0 0 1px var(--a-border);background:var(--a-code);overflow:hidden;display:flex;justify-content:center"><div class="pvt" style="background:var(--a-surface);padding:10px 18px;text-indent:2em"></div></div></div></div></div>';
  } else if(c==='editing'){
    h=head(t('编辑','Editing'),t('保存、打开方式、源码视图、文件操作和导出。','Saving, opening, the source view, file operations and export.'))+label(t('保存','Saving'))+
      '<div class="card">'+opt(t('自动保存','Auto-save'),{pause:t('停止输入一段时间后自动保存。','Saves automatically once you stop typing for a moment.'),leave:t('切换文件、切到别的窗口或关闭时保存。','Saves when you switch files, switch to another window or close.'),off:(this.lang==='en'?'Saves only when you press '+this.keys.save+'.':'只能按 '+this.keys.save+' 手动保存。')}[s.autosave],dd('autosave',s.autosave,[['pause',t('输入停顿后','After a pause')],['leave',t('离开时','On leave')],['off',t('关闭','Off')]]))+
      (s.autosave==='pause'?opt('<span style="padding-left:14px">'+t('停顿时长','Pause length')+'</span>','',dd('pause',s.pause,[[1,t('1 秒','1 s')],[3,t('3 秒','3 s')],[10,t('10 秒','10 s')]])):'')+
      opt(t('文件被其他程序修改时','When another program changes the file'),t('有未保存的更改时总会先询问，不会覆盖你的草稿。','With unsaved changes Vellora always asks first and never overwrites your draft.'),dd('external',s.external,[['ask',t('询问','Ask')],['reload',t('自动重新加载','Reload automatically')]]))+'</div>'+
      label(t('打开、移动与删除','Opening, moving and deleting'))+'<div class="card">'+opt(t('默认查看方式','Default view'),(this.lang==='en'?'The view documents open in. Press '+this.keys.toggleMode+' to switch at any time.':'打开文档时使用的视图，可随时按 '+this.keys.toggleMode+' 切换。'),dd('view',s.view,[['doc',t('文档','Doc')],['src',t('源码','Source')],['last',t('记住上次','Remember last')]]))+
      opt(t('点击打开文档','Open documents'),t('当前标签有未保存更改或已固定时，总会在新标签页打开。','Pinned tabs and tabs with unsaved changes always open documents in a new tab.'),dd('openTarget',s.openTarget,[['current',t('在当前标签页','In this tab')],['newTab',t('在新标签页','In a new tab')]]))+
      opt(t('删除文件时移到回收站','Move deleted files to the Trash'),s.trash?t('在侧边栏删除的文件和文件夹可以从回收站找回。','Files and folders deleted in the sidebar can be restored from the Trash.'):t('删除会立即永久生效，删除前会再确认一次。','Deleting is immediate and permanent. You’ll be asked to confirm first.'),tg('trash',s.trash))+
      opt(t('移动文件和文件夹前确认','Confirm before moving files and folders'),t('在侧边栏拖动文件或文件夹时，先确认一次再移动。','When you drag a file or folder in the sidebar, you’ll be asked before it moves.'),tg('confirmMove',s.confirmMove))+'</div>'+
      label(t('源码视图','Source view'))+'<div class="card">'+opt(t('Tab 宽度','Tab width'),t('一个制表符显示为几个空格的宽度','How many spaces wide a tab character looks'),dd('tabWidth',s.tabWidth,[[2,t('2 个空格','2 spaces')],[4,t('4 个空格','4 spaces')]]))+
      opt(t('自动换行','Wrap lines'),t('关闭时，长行可以横向滚动查看。','Off: long lines scroll sideways.'),tg('srcWrap',s.srcWrap))+'</div>'+
      label(t('导出','Export'))+'<div class="card">'+opt(t('PDF 纸张','PDF paper size'),'',dd('paper',s.paper,[['A4','A4'],['Letter','Letter']]))+
      opt(t('PDF 页边距','PDF margins'),'',dd('margin',s.margin,[['narrow',t('窄（12.7 毫米）','Narrow (12.7 mm)')],['std',t('标准（20 毫米）','Standard (20 mm)')],['wide',t('宽（25.4 毫米）','Wide (25.4 mm)')]]))+
      opt(t('PNG 清晰度','PNG resolution'),t('倍数越高图片越清晰，文件也越大。','Higher is sharper, and the file is larger.'),dd('pngScale',s.pngScale,[[1,'1×'],[2,'2×'],[3,'3×']]))+
      opt(t('HTML 内嵌本地图片','Embed local images in HTML'),t('关闭时只写图片的相对路径，HTML 文件需和图片放在一起。','When off, only the images’ relative paths are written; keep the HTML file next to the images.'),tg('embedImages',s.embedImages))+
      opt(t('深色 HTML 打印为浅色','Print dark HTML in light colors'),t('深色主题导出的 HTML 打印或另存为 PDF 时换成浅色；关闭则保持深色。','HTML exported from the dark theme switches to light colors when printed or saved as PDF. When off, it stays dark.'),tg('printLight',s.printLight))+'</div></div>';
  } else if(c==='interface'){
    h=head(t('界面','Interface'),t('阅读时的行为、启动方式和界面语言。','Reading behaviour, startup and interface language.'))+label(t('阅读','Reading'))+
      '<div class="card">'+opt(t('显示网络图片','Show network images'),t('从网络下载文档里的在线图片（如徽章）。关闭时不发出任何请求。','Loads web images, such as badges. Off sends no requests.'),tg('netImages',s.netImages))+
      opt(t('阅读时自动隐藏顶部栏','Auto-hide top bar while reading'),t('向下滚动时隐藏；向上滚动、指针移到顶部或按 Alt 时显示。','Hides as you scroll down; shows when you scroll up, point at the top or press Alt.'),tg('autoHide',s.autoHide))+'</div>'+
      label(t('启动与语言','Startup and language'))+'<div class="card">'+opt(t('启动时打开上次的文件','Reopen last file at startup'),'',tg('reopen',s.reopen))+
      opt(t('记住阅读位置','Remember reading positions'),t('关闭会清除记录。','Turning this off clears saved positions.'),tg('remember',s.remember))+
      opt(t('界面语言','Interface language'),'',dd('langMode',this.langMode,[['system',t('跟随系统','System')],['zh','简体中文'],['en','English']]))+'</div></div>';
  } else if(c==='shortcuts'){
    h=head(t('快捷键','Shortcuts'),t('点击快捷键即可修改。按 Esc 取消，按 Backspace 清除。','Click a shortcut to change it. Esc cancels, Backspace clears.'))+
      '<div style="display:flex;gap:8px;align-items:center;margin-bottom:6px"><div style="flex:1;display:flex;align-items:center;gap:8px;height:34px;padding:0 12px;border-radius:14px;background:var(--a-raised);box-shadow:0 0 0 1px var(--a-border);color:var(--a-faint)">'+I.search+'<input class="ks" placeholder="'+t('搜索操作或按键','Search shortcuts')+'" style="flex:1;border:0;color:var(--a-text);font:13px var(--a-ui);outline:none"></div><button class="sbtn rsk">'+t('全部恢复默认','Reset All')+'</button></div><div class="klist"></div></div>';
  } else if(c==='updates'){
    h=head(t('更新','Updates'),t('从 GitHub Releases 获取新版本。','Get new versions from GitHub Releases.'))+
      '<div class="card"><div class="opt"><div class="l"><b>Vellora '+esc(version)+'</b><small class="ust">● '+t('尚未检查','Not checked yet')+'</small><div class="bar" hidden><i></i></div></div><button class="sbtn ubt">'+t('检查更新','Check for Updates')+'</button></div>'+
      opt(t('启动时自动检查更新','Check for updates at startup'),t('只在有新版本时提示，不会自动下载或安装。','Only tells you about new versions. Never downloads or installs.'),tg('checkStartup',s.checkStartup))+'</div></div>';
  } else if(c==='about'){
    h=head(t('关于','About'),t('版本、设置保存位置和项目链接。','Version, where settings are kept, and project links.'))+
      '<div class="card"><div class="opt"><img src="assets/icon.png" alt="" style="width:32px;height:32px;border-radius:7px"><div class="l"><b style="font-weight:600">Vellora '+esc(version)+'</b><small>'+t('安装版','Installer')+' · Qt 6.12.1</small></div></div>'+
      '<div class="opt wn" style="cursor:pointer"><div class="l"><b>'+t('更新内容','What’s new')+'</b></div>'+I.chevR+'</div>'+
      '<div class="opt" style="display:block;padding:12px 0"><b style="font-weight:400;font-size:13.5px">'+t('设置保存位置','Settings stored in')+'</b><div style="margin-top:8px;font:12px var(--a-mono);color:var(--a-muted);background:var(--a-surface);box-shadow:0 0 0 1px var(--a-border);border-radius:8px;padding:7px 10px">~/.config/Vellora Contributors/Vellora.conf</div></div></div>'+
      label(t('链接','Links'))+'<div class="card">'+[[t('项目主页','Project page'),'https://github.com/mirad-tech/vellora'],[t('问题反馈','Feedback'),'https://github.com/mirad-tech/vellora/issues'],[t('许可证 (MIT)','License (MIT)'),'https://github.com/mirad-tech/vellora/blob/main/LICENSE']].map(function(x){ return '<a class="opt" href="'+x[1]+'" target="_blank" rel="noopener" style="min-height:44px;color:inherit;text-decoration:none"><div class="l"><b>'+x[0]+'</b></div>'+I.ext+'</a>'; }).join('')+'</div></div>';
  }
  pane.innerHTML=h;
  pane.querySelectorAll('.thc').forEach(function(x){
    x.onclick=function(){
      self.themeMode=x.dataset.mode; self.applyTheme();
      pane.querySelectorAll('.thc').forEach(function(tile){ tile.setAttribute('aria-pressed',tile===x); });
    };
    x.onkeydown=function(e){
      var next=e.key==='ArrowLeft'?x.previousElementSibling:e.key==='ArrowRight'?x.nextElementSibling:null;
      if(next){ e.preventDefault(); next.focus(); next.click(); }
    };
  });
  pane.querySelectorAll('select.dd').forEach(function(x){ x.onchange=function(){ var k=x.dataset.s, v=x.value;
    if(k==='langMode'){ self.langMode=v; self.lang=v==='system'?siteLang():v; self.rebuildChrome(); self.openSettings('interface'); return; }
    s[k]=(k==='pause'||k==='tabWidth'||k==='pngScale')?+v:v; self.applyReading(); self.showCat(c); }; });
  pane.querySelectorAll('button.tg').forEach(function(x){ x.onclick=function(){
    s[x.dataset.s]=!s[x.dataset.s];
    if(x.dataset.s==='remember'&&!s.remember) self.notes.forEach(function(n){delete n._positions;});
    if(x.dataset.s==='autoHide'&&!s.autoHide) self.tb.classList.remove('hidden');
    self.applyReading(); self.showCat(c);
  }; });
  if(c==='appearance'){ var sc={small:14,std:16,large:18,larger:20}[s.scale], w={narrow:680,std:800,wide:960}[s.width]; pane.querySelector('.pvm').textContent=sc+' px  •  '+w+' px';
    var pt=pane.querySelector('.pvt'); pt.style.fontSize=sc+'px'; pt.style.lineHeight=(28*sc/16*{compact:24/28,std:1,relaxed:32/28}[s.lineSpacing])+'px'; pt.style.textIndent=s.cjkIndent?'2em':'0'; pt.style.width=Math.round(w*0.5)+'px'; pt.textContent=t('Vellora 是一个原生的 Markdown 编辑器：用简单的符号就能写出标题、列表、表格和链接，打开就是排版好的文档，直接在上面编辑。','Vellora is a native Markdown editor: simple symbols give you headings, lists, tables and links, and it opens as a formatted document you edit in place.'); if(self.lang==='en') pt.style.textIndent='0'; }
  if(c==='shortcuts') this.renderKeys('');
  if(c==='updates') this.wireUpdate(pane);
  if(c==='about') pane.querySelector('.wn').onclick=function(){ self.whatsNew(); };
};
App.prototype.renderKeys=function(filter){
  var self=this, t=this.t.bind(this), pane=this.setEl.querySelector('.pane'), list=pane.querySelector('.klist'), html='';
  var f=filter.toLowerCase();
  Object.keys(GROUPS).forEach(function(g){
    var rows=ACTIONS.filter(function(a){ return a[0]===g && (!f || (self.lang==='en'?a[3]:a[2]).toLowerCase().indexOf(f)>=0 || (self.keys[a[1]]||'').toLowerCase().indexOf(f)>=0); });
    if(!rows.length) return;
    html+='<div style="font-size:12px;font-weight:600;margin:16px 4px 6px">'+(self.lang==='en'?GROUPS[g][1]:GROUPS[g][0])+'</div><div class="card">';
    rows.forEach(function(a){ var k=self.keys[a[1]], def=k===a[4];
      html+='<div class="opt" style="min-height:44px"><div class="l"><b>'+(self.lang==='en'?a[3]:a[2])+'</b><div class="warn" data-w="'+a[1]+'"></div></div><button class="kbd'+(def?'':' def')+'" data-a="'+a[1]+'" title="'+(def?'':(self.lang==='en'?'Default '+a[4]:'默认 '+a[4]))+'">'+(k?keycaps(k):'<span style="color:var(--a-faint)">'+t('未设置','Not set')+'</span>')+'</button></div>'; });
    html+='</div>';
  });
  if(!f||SYSTEM.some(function(x){return (self.lang==='en'?x[1]:x[0]).toLowerCase().indexOf(f)>=0;})){
    html+='<div style="font-size:12px;font-weight:600;margin:16px 4px 6px">'+t('系统快捷键（不可修改）','System shortcuts (fixed)')+'</div><div class="card">'+SYSTEM.map(function(x){ return '<div class="opt" style="min-height:44px"><div class="l"><b>'+(self.lang==='en'?x[1]:x[0])+'</b></div><span style="display:flex;gap:3px;opacity:.6">'+keycaps(x[2])+'</span></div>'; }).join('')+'</div>';
  }
  if(!html) html='<div style="padding:30px;text-align:center;color:var(--a-faint)">'+t('没有匹配的快捷键','No matching shortcuts')+'</div>';
  list.innerHTML=html;
  var ks=pane.querySelector('.ks'); if(!ks._w){ ks._w=1; ks.addEventListener('input',function(){ self.renderKeys(ks.value); }); pane.querySelector('.rsk').onclick=function(){ ACTIONS.forEach(function(a){ self.keys[a[1]]=a[4]; }); self.renderKeys(ks.value); }; }
  list.querySelectorAll('.kbd').forEach(function(b){ b.onclick=function(){ self.record(b); }; });
};
App.prototype.record=function(btn){
  var self=this, t=this.t.bind(this), id=btn.dataset.a, warn=this.setEl.querySelector('.warn[data-w="'+id+'"]');
  this.setEl.querySelectorAll('.kbd.rec').forEach(function(b){ b.classList.remove('rec'); });
  btn.classList.add('rec'); btn.innerHTML=t('按下新快捷键…','Press new shortcut…'); this.recording=id; warn.textContent='';
  function name(a){ return self.lang==='en'?a[3]:a[2]; }
  function stop(){ document.removeEventListener('keydown',h,true); self.recording=null; self.renderKeys(self.setEl.querySelector('.ks').value); }
  function h(e){
    if(!self.setEl||!self.setEl.isConnected){ document.removeEventListener('keydown',h,true); return; }
    e.preventDefault(); e.stopPropagation();
    if(e.key==='Escape'){ stop(); return; }
    if(e.key==='Backspace'){ self.keys[id]=''; stop(); return; }
    var c=comboOf(e); if(!c) return;
    var plain=!/Ctrl|Alt/.test(c) && !/^(Shift\+)?(F\d{1,2}|Del|Insert)$/.test(c);
    if(plain){ warn.textContent=self.lang==='en'?c+' can’t be a shortcut on its own. Add Ctrl or Alt, or use a function key.':c+' 不能单独用作快捷键，请加上 Ctrl 或 Alt，或使用功能键。'; return; }
    var sys=SYSTEM.filter(function(x){return x[2]===c;})[0];
    if(sys){ warn.textContent=self.lang==='en'?c+' is the system shortcut for “'+sys[1]+'” and can’t be used.':c+' 是系统快捷键「'+sys[0]+'」，不能占用。'; return; }
    var other=ACTIONS.filter(function(a){ return a[1]!==id && self.keys[a[1]]===c; })[0];
    if(other){ warn.textContent=self.lang==='en'?c+' is already used for “'+other[3]+'”.':c+' 已用于「'+other[2]+'」。'; return; }
    self.keys[id]=c; stop();
  }
  document.addEventListener('keydown',h,true);
};
App.prototype.wireUpdate=function(pane){
  var self=this, t=this.t.bind(this), btn=pane.querySelector('.ubt'), st=pane.querySelector('.ust'), bar=pane.querySelector('.bar'), stage=this.upd||'idle';
  function show(){
    if(stage==='idle'){ st.textContent='● '+t('尚未检查','Not checked yet'); btn.textContent=t('检查更新','Check for Updates'); bar.hidden=true; }
    if(stage==='checking'){ st.textContent=t('正在检查…','Checking…'); btn.disabled=true; }
    if(stage==='found'){ st.innerHTML='<span style="color:var(--a-accent)">●</span> '+t('发现新版本（模拟）','Update available (demo)'); btn.disabled=false; btn.textContent=t('下载并安装','Download and Install'); btn.className='pbtn ubt'; }
    if(stage==='dl'){ btn.disabled=true; bar.hidden=false; }
    if(stage==='ready'){ st.textContent=t('新版本已下载并通过校验，重新启动 Vellora 即可完成更新。','The new version is downloaded and verified. Restart Vellora to finish updating.'); bar.hidden=true; btn.disabled=false; btn.textContent=t('重新启动并更新','Restart and Update'); btn.className='pbtn ubt'; }
  }
  btn.onclick=function(){
    if(stage==='idle'){ stage=self.upd='checking'; show(); setTimeout(function(){ stage=self.upd='found'; if(btn.isConnected) show(); },1100); }
    else if(stage==='found'){ stage=self.upd='dl'; show(); var p=0; var iv=setInterval(function(){ p=Math.min(100,p+4+Math.random()*9|0); if(btn.isConnected){ st.textContent=self.lang==='en'?'Downloading the new version… '+p+'%':'正在下载新版本… '+p+'%'; bar.firstChild.style.width=p+'%'; } if(p>=100){ clearInterval(iv); stage=self.upd='ready'; if(btn.isConnected) show(); } },120); }
    else if(stage==='ready'){ self.upd='idle'; self.toast(t('演示：真实软件会在这里重新启动并完成更新。','Demo: the real app restarts here to finish updating.')); stage='idle'; show(); btn.className='sbtn ubt'; }
  };
  show();
};
App.prototype.whatsNew=function(){
  var en=this.lang==='en';
  var notes={
  "zh": {
    "title": "676767\n元旦快乐！",
    "items": [
      {
        "title": "对比和恢复旧稿",
        "description": "右键打开「历史版本」。文件在别处被修改时，也可以先查看差异。"
      },
      {
        "title": "把图片放进文档",
        "description": "右键内嵌图片或批量提取。源码模式会折叠长串 Base64。"
      },
      {
        "title": "生成分享卡片",
        "description": "选中文字后右键生成卡片，添加署名，复制或保存为 PNG。"
      },
      {
        "title": "导出前预览",
        "description": "按 Ctrl+Shift+E 预览 HTML、PDF 或 PNG 长图。"
      }
    ],
    "extra": "本地历史默认开启，旧稿以明文保存在本机。可在「设置 → 编辑」中关闭或清除。"
  },
  "en": {
    "title": "676767\nHappy New Year!",
    "items": [
      {
        "title": "Compare and restore drafts",
        "description": "Right-click to browse local history or compare changes when another app edits your file."
      },
      {
        "title": "Keep images in your document",
        "description": "Embed images or extract them in bulk. Source view folds long Base64 strings."
      },
      {
        "title": "Create a share card",
        "description": "Right-click selected text, add a byline, then copy the card or save it as a PNG."
      },
      {
        "title": "Preview before exporting",
        "description": "Press Ctrl+Shift+E to preview HTML, PDF or a tall PNG."
      }
    ],
    "extra": "Local history saves drafts as plain text on this device by default. Turn it off or clear it in Settings → Editing."
  }
}[en?'en':'zh'];
  var sc=el('<div class="scrim"><div class="dlg release-notes"><small>'+(en?'What’s new in Vellora '+esc(version):'Vellora '+esc(version)+' 更新内容')+'</small><h4>'+esc(notes.title)+'</h4>'+
    notes.items.map(function(x){return '<b>'+esc(x.title)+'</b><p>'+esc(x.description)+'</p>';}).join('')+
    '<p>'+esc(notes.extra)+'</p>'+
    '<div class="acts"><button class="sbtn">'+(en?'View full release notes':'查看完整更新日志')+'</button><button class="pbtn">'+(en?'Close':'知道了')+'</button></div></div></div>');
  sc.querySelectorAll('button').forEach(function(b,i){ b.onclick=function(){ if(i===0) window.open('https://github.com/mirad-tech/vellora/releases/tag/v'+version,'_blank','noopener'); sc.remove(); }; });
  sc.addEventListener('mousedown',function(e){ if(e.target===sc) sc.remove(); });
  this.app.appendChild(sc);
};
App.prototype.applyTheme=function(){ this.app.classList.toggle('force-dark',this.themeMode==='dark'); this.app.classList.toggle('force-light',this.themeMode==='light'); };
App.prototype.rebuildChrome=function(){
  var wasSet=this.settingsOpen, cat=this.cat; this.syncFromDoc();
  var old=this.tb; var nt=el(this.toolbarHtml()); old.replaceWith(nt); this.tb=nt; this.wireToolbar(); this.wireStats();
  this.segSync();
  this.toggleSide(!this.side.classList.contains('closed'),true);
  if(wasSet){ this.settingsOpen=false; this.setEl.remove(); }
  this.renderSide(); this.updateTitle();
  if(wasSet) this.openSettings(cat);
};
App.prototype.relang=function(){ if(this.langMode==='system'){ this.lang=siteLang(); var keepTheme=this.themeMode; this.build(); this.themeMode=keepTheme; this.applyTheme(); } };

document.addEventListener('vellora:lang',function(){ instances.slice().forEach(function(a){ if(a.host.isConnected) a.relang(); else a.destroy(); }); });

window.VelloraApp=App;
window.VelloraKit={render:render,highlight:highlight,tex2mml:tex2mml,serialize:serialize,ACTIONS:ACTIONS,keycaps:keycaps,I:I};
})();
